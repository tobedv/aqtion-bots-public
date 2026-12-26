import http.server
import json
import socketserver
import threading
import traceback

import pytest

from aqbots.fetch import FetchError, Source, fetch_package, sha256


class Handler(http.server.BaseHTTPRequestHandler):
    root = None
    cut = 0        # bytes after which the first answers break off
    seen = []

    def do_GET(self):
        if self.headers.get("Authorization") != "Basic bWU6c2VjcmV0":
            self.send_response(401)
            self.end_headers()
            return
        b = (self.root / self.path[1:]).read_bytes()
        start = int((self.headers.get("Range") or "bytes=0-")[6:-1])
        type(self).seen.append((self.path, start))
        self.send_response(206 if start else 200)
        self.send_header("Content-Length", str(len(b) - start))
        self.end_headers()
        self.wfile.write(b[start:start + self.cut] if self.cut and len(b) > self.cut else b[start:])

    def log_message(self, *a):
        pass


@pytest.fixture
def pkg(tmp_path):
    d = tmp_path / "srv/sample/1"
    d.mkdir(parents=True)
    (d / "a.bin").write_bytes(bytes(range(256)) * 4000)
    (d / "manifest.json").write_text(json.dumps(dict(files=[dict(path="a.bin", bytes=1024000, sha256=sha256(d / "a.bin"))])))
    return tmp_path, {"sample": dict(version="1", manifest_sha256=sha256(d / "manifest.json"))}


def cfg(tmp, base, token="secret"):
    return {"data": dict(base_url=str(base), dir=str(tmp / "got"), user="me", token=token)}


def test_folder(pkg):
    tmp, lock = pkg
    home = fetch_package("sample", cfg(tmp, tmp / "srv"), lock)
    assert (home / "a.bin").stat().st_size == 1024000


def test_http_resumes_a_broken_download(pkg, monkeypatch):
    tmp, lock = pkg
    monkeypatch.setattr("time.sleep", lambda s: None)
    Handler.root, Handler.cut, Handler.seen = tmp / "srv", 300000, []
    s = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=s.serve_forever, daemon=True).start()
    base = f"http://127.0.0.1:{s.server_port}"
    home = fetch_package("sample", cfg(tmp, base), lock)
    starts = [x for p, x in Handler.seen if p.endswith("a.bin")]
    assert starts == [0, 300000, 600000, 900000] and sha256(home / "a.bin") == sha256(tmp / "srv/sample/1/a.bin")
    with pytest.raises(FetchError, match="access refused"):
        fetch_package("sample", cfg(tmp / "b", base, "wrong"), lock)
    s.shutdown()


def test_a_changed_file_or_manifest_is_refused(pkg):
    tmp, lock = pkg
    (tmp / "srv/sample/1/a.bin").write_bytes(b"x" * 1024000)
    with pytest.raises(FetchError, match="checksum"):
        fetch_package("sample", cfg(tmp, tmp / "srv"), lock)
    lock["sample"]["manifest_sha256"] = "0" * 64
    with pytest.raises(FetchError):
        fetch_package("sample", cfg(tmp / "c", tmp / "srv"), lock)


def test_a_path_out_of_the_package_is_refused(pkg):
    tmp, lock = pkg
    m = tmp / "srv/sample/1/manifest.json"
    m.write_text(json.dumps(dict(files=[dict(path="../../../x", bytes=1, sha256="0")])))
    lock["sample"]["manifest_sha256"] = sha256(m)
    with pytest.raises(FetchError, match="leaves the package"):
        fetch_package("sample", cfg(tmp, tmp / "srv"), lock)


def test_the_source_brings_its_own_list(pkg, monkeypatch):
    tmp, lock = pkg
    monkeypatch.setattr("aqbots.fetch.config.ROOT", tmp)
    with pytest.raises(FetchError, match="can't read"):
        fetch_package("sample", cfg(tmp, tmp / "srv"))
    (tmp / "srv/data.lock.json").write_text(json.dumps(lock))
    assert (fetch_package("sample", cfg(tmp, tmp / "srv")) / "a.bin").exists()
    (tmp / "config").mkdir()
    (tmp / "config/data.lock.json").write_text("{}")
    with pytest.raises(FetchError, match="has no sample"):
        fetch_package("sample", cfg(tmp, tmp / "srv"))


def test_there_is_no_address_of_its_own():
    with pytest.raises(FetchError, match="local.toml"):
        fetch_package("sample", {"data": dict(base_url="", dir="x", user="", token="")})


class KeyHandler(http.server.BaseHTTPRequestHandler):
    root = None
    seen = []

    def do_GET(self):
        path, _, query = self.path.partition("?")
        type(self).seen.append((query, self.headers.get("Authorization")))
        if query != "key=s3cret%2Bkey":
            self.send_response(403)
            self.end_headers()
            return
        b = (self.root / path[1:]).read_bytes()[int((self.headers.get("Range") or "bytes=0-")[6:-1]):]
        self.send_response(206 if self.headers.get("Range") else 200)
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b[:300000])

    def log_message(self, *a):
        pass


@pytest.fixture
def link(pkg, monkeypatch):
    monkeypatch.setattr("time.sleep", lambda s: None)
    KeyHandler.root, KeyHandler.seen = pkg[0] / "srv", []
    s = http.server.ThreadingHTTPServer(("127.0.0.1", 0), KeyHandler)
    threading.Thread(target=s.serve_forever, daemon=True).start()
    yield f"http://127.0.0.1:{s.server_port}"
    s.shutdown()


@pytest.mark.parametrize("slash", ["", "/"])
def test_a_link_with_a_key_opens_every_file(pkg, link, slash, capsys):
    tmp, lock = pkg
    home = fetch_package("sample", cfg(tmp, f"{link}{slash}?key=s3cret%2Bkey"), lock)
    assert sha256(home / "a.bin") == sha256(tmp / "srv/sample/1/a.bin")
    assert len(KeyHandler.seen) == 5 and set(KeyHandler.seen) == {("key=s3cret%2Bkey", None)}      # the manifest and four pieces; no login beside the key
    out = capsys.readouterr()
    assert "s3cret" not in out.out + out.err and not any("s3cret" in str(f) or b"s3cret" in f.read_bytes() for f in (tmp / "got").rglob("*") if f.is_file())


def test_a_link_taken_back_says_so_and_never_shows_the_key(pkg, link, capsys):
    (tmp, lock), key = pkg, "0ld" + "key"      # in two pieces: a traceback quotes this file
    with pytest.raises(FetchError, match="isn't valid any more, ask whoever gave it to you") as ex:
        fetch_package("sample", cfg(tmp, f"{link}?key={key}"), lock)
    out = capsys.readouterr()
    assert key not in "".join(traceback.format_exception(ex.value)) + out.out + out.err and not list((tmp / "got").rglob("*.part"))


def test_a_key_is_only_sent_over_https(pkg):
    tmp, lock = pkg
    with pytest.raises(FetchError, match="only sent over https") as ex:
        fetch_package("sample", cfg(tmp, "http://data.example.com?key=s3cret"), lock)
    assert "s3cret" not in str(ex.value)


@pytest.mark.parametrize("base", ["https://127.0.0.1:1?key=s3cret", "https://127.0.0.1:1/a b\x7f?key=s3cret x"])
def test_no_error_shows_the_key(pkg, base, monkeypatch):
    tmp, lock = pkg
    monkeypatch.setattr("time.sleep", lambda s: None)
    with pytest.raises(Exception) as ex:
        fetch_package("sample", cfg(tmp, base), lock)
    assert "s3cret" not in "".join(traceback.format_exception(ex.value))


def test_a_link_without_https_in_front_is_no_folder(pkg):
    tmp, lock = pkg
    with pytest.raises(FetchError, match="start with https") as ex:
        fetch_package("sample", cfg(tmp, "data.example.com?key=s3cret"), lock)
    assert "s3cret" not in str(ex.value)


def test_only_a_key_takes_the_place_of_the_login():
    s = Source("https://data.example.com/x?lang=en", "me", "secret")
    assert "Authorization" in s.headers and s.query == ""
    s = Source("https://data.example.com/x?lang=en&key=abc", "me", "secret")
    assert "Authorization" not in s.headers and s.query == "key=abc" and s.base == "https://data.example.com/x"


@pytest.mark.parametrize("answer", [b"HTTP/1.1 200 OK\r\nContent-Length: 9000\r\n\r\nno such page: PATH", b"PATH is no answer\r\n\r\n"])
def test_a_server_that_repeats_the_link_leaves_no_trace(pkg, answer, monkeypatch):
    (tmp, lock), key = pkg, "0ld" + "key"
    monkeypatch.setattr("time.sleep", lambda s: None)

    class Echo(socketserver.BaseRequestHandler):
        def handle(self):
            self.request.sendall(answer.replace(b"PATH", self.request.recv(4096).split()[1]))
    s = socketserver.ThreadingTCPServer(("127.0.0.1", 0), Echo)
    threading.Thread(target=s.serve_forever, daemon=True).start()
    with pytest.raises(FetchError) as ex:
        fetch_package("sample", cfg(tmp, f"http://127.0.0.1:{s.server_address[1]}?key={key}"), lock)
    s.shutdown()
    assert key not in "".join(traceback.format_exception(ex.value)) and not any(key.encode() in f.read_bytes() for f in (tmp / "got").rglob("*") if f.is_file())
