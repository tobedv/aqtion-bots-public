"""aqbots fetch-data NAME..: downloads data from a source you were given a link to ([data] in config/local.toml), resumes, verifies, never half-installs.

A source is an https:// address or a folder: NAME/VERSION/ with a manifest.json that holds the sha256 of every file, and beside them a list data.lock.json that gives
each name's version and the sha256 of its manifest. A copy of that list in config/ is used instead, so the source doesn't have to be trusted.
A file is written as NAME.part and renamed once its checksum is right. The way in is a key in the link (https://ADDRESS?key=KEY), or user and token.
"""
import base64
import hashlib
import http.client
import json
import shutil
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

from aqbots import config

BLOCK, LIST = 1 << 20, "data.lock.json"


GONE = "this link isn't valid any more, ask whoever gave it to you"


class FetchError(Exception):
    pass


def sha256(f: Path) -> str:
    h = hashlib.sha256()
    with f.open("rb") as s:
        while b := s.read(BLOCK):
            h.update(b)
    return h.hexdigest()


def inside(root: Path, rel: str) -> Path:
    p = (root / rel).resolve()
    if not p.is_relative_to(root.resolve()):
        raise FetchError(f"path leaves the package: {rel}")
    return p


class NoRedirect(urllib.request.HTTPRedirectHandler):
    """a redirect would take the login along to another host"""

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        raise FetchError(f"the server answered with a redirect ({code}); not followed, so that your login stays where it belongs")


OPEN = urllib.request.build_opener(NoRedirect).open


class Source:
    def __init__(self, base: str, user: str = "", token: str = ""):
        if not base:
            raise FetchError("no data source set: if you were given a link to one, put it as base_url under [data] in config/local.toml")
        self.web = base.startswith(("http://", "https://"))
        if not self.web and "key=" in base:
            raise FetchError("the link in base_url has to start with https://")
        # a link with a key: the key goes along as the query of every request, and never into a message
        key = dict(urllib.parse.parse_qsl(urllib.parse.urlsplit(base).query)).get("key", "") if self.web else ""
        self.query = urllib.parse.urlencode({"key": key}) if key else ""
        self.base = urllib.parse.quote(base.split("#")[0].split("?")[0].rstrip("/"), safe=":/@%[];=,+~!$&'()*") if self.web else Path(base.removeprefix("file://")).expanduser()
        self.headers = {"User-Agent": "aqbots-fetch/1"}
        self.refused = GONE if self.query else "access refused: check [data] user and token"
        if (token or self.query) and base.startswith("http://") and urllib.parse.urlsplit(base).hostname not in ("127.0.0.1", "localhost"):
            raise FetchError("a key or token is only sent over https")
        if token and not self.query:
            self.headers["Authorization"] = "Basic " + base64.b64encode(f"{user}:{token}".encode()).decode()

    def get(self, rel: str, to: Path, size: int | None = None) -> None:
        """appends to `to` from where it stopped"""
        have = to.stat().st_size if to.exists() else 0
        if size is not None and have >= size:
            if have > size:
                to.unlink()
                have = 0
            else:
                return
        if not self.web:
            with (self.base / rel).open("rb") as s, to.open("ab") as o:
                s.seek(have)
                shutil.copyfileobj(s, o, BLOCK)
            return
        q = urllib.request.Request(f"{self.base}/{urllib.parse.quote(rel)}" + (f"?{self.query}" if self.query else ""), headers=self.headers | ({"Range": f"bytes={have}-"} if have else {}))
        with OPEN(q, timeout=60) as r:
            with to.open("ab" if r.status == 206 else "wb") as o:
                while b := r.read(BLOCK):
                    o.write(b)

    def fetch(self, rel: str, to: Path, digest: str, size: int | None = None, tries: int = 6) -> None:
        part = to.with_name(to.name + ".part")
        to.parent.mkdir(parents=True, exist_ok=True)
        for n in range(tries):
            try:
                self.get(rel, part, size)
            except urllib.error.HTTPError as ex:
                if ex.code in (401, 403):
                    raise FetchError(self.refused) from None
                if ex.code == 404:
                    raise FetchError(f"not on the server: {rel}") from None
                if ex.code == 416:
                    part.unlink(missing_ok=True)
                time.sleep(min(2 ** n, 30))
                continue
            except http.client.HTTPException:      # its text may be what the server sent
                time.sleep(min(2 ** n, 30))
                continue
            except (urllib.error.URLError, OSError) as ex:
                if not self.web:
                    raise FetchError(f"not in the folder: {rel}") from ex
                time.sleep(min(2 ** n, 30))
                continue
            if size is not None and part.stat().st_size < size:
                continue
            if sha256(part) == digest:
                part.replace(to)
                return
            part.unlink()
        if self.query and part.exists() and part.stat().st_size < BLOCK and self.query[4:].encode() in part.read_bytes():
            part.unlink()      # an error page that repeats the link
        raise FetchError(f"{rel}: not complete or wrong checksum after {tries} tries; run the command again to go on")


def listed(src: Source, to: Path) -> dict:
    own = config.ROOT / "config" / LIST
    if own.exists():
        return json.loads(own.read_text())
    to.mkdir(parents=True, exist_ok=True)
    f = to / f"{LIST}.part"
    f.unlink(missing_ok=True)
    try:
        src.get(LIST, f)
        return json.loads(f.read_text())
    except urllib.error.HTTPError as ex:
        raise FetchError(src.refused if ex.code in (401, 403) else f"the source has no {LIST}: ask whoever gave you the link, and put it into config/") from None
    except (OSError, ValueError, http.client.HTTPException):
        raise FetchError(f"can't read {LIST} from the source") from None
    finally:
        f.unlink(missing_ok=True)


def fetch_package(name: str, cfg: dict, lock: dict | None = None, say=print) -> Path:
    src = Source(cfg["data"]["base_url"], cfg["data"]["user"], cfg["data"]["token"])
    lock = lock or listed(src, config.path(cfg, "data"))
    if name not in lock:
        raise FetchError(f"the source has no {name}; it has {', '.join(sorted(lock))}")
    want = lock[name]
    rel, home = f"{name}/{want['version']}", config.path(cfg, "data") / name / want["version"]
    man = home / "manifest.json"
    if not man.exists() or sha256(man) != want["manifest_sha256"]:
        src.fetch(f"{rel}/manifest.json", man, want["manifest_sha256"])
    files = json.loads(man.read_text())["files"]
    need = sum(f["bytes"] for f in files)
    if shutil.disk_usage(home).free < need * 1.05:
        raise FetchError(f"{name} needs {need / 1e9:.1f} GB of free disk")
    new = 0
    for f in files:
        to = inside(home, f["path"])
        if to.exists() and to.stat().st_size == f["bytes"] and sha256(to) == f["sha256"]:
            continue
        src.fetch(f"{rel}/{f['path']}", to, f["sha256"], f["bytes"])
        new += 1
    say(f"{name} {want['version']}: {len(files)} files, {need / 1e6:.1f} MB, {new} downloaded, all checksums right -> {home}")
    return home
