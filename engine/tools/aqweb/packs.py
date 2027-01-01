#!/usr/bin/env python3
"""Builds the browser client's packs from a full copy of the game: common, items, voices, more, aq2pro, fine, one a sky, one a map.

usage: python3 -I packs.py --game AQTION_DIR [--base PAK0_DIR] [--more DIR [--fetch URL]] --src REPO --out DIR --list packs.json [--only NAME,..] MAP...

--game  the installed game (read only)       --base  a folder with pak0 taken apart, if pak0 is not in the game
--more  files a joining client would fetch   --list  written: name, size and checksum of every pack; it belongs in git
--fetch the game's download server: what is not in DIR is asked for there, in the map's own spelling, and kept in DIR
Fails, and writes no list, when something asked for is neither found nor in not-there.txt."""
import argparse, fnmatch, glob, hashlib, io, json, os, re, struct, sys, time, urllib.error, urllib.parse, urllib.request, wave, zipfile

PICTURES = (".png", ".jpg", ".tga")     # r_texture_formats of our build
SIDES = ("rt", "bk", "lf", "ft", "up", "dn")


class Source:
    def __init__(self, path):
        self.files, self.zip = {}, None
        if os.path.isdir(path):
            for d, _, fs in os.walk(path):
                for f in fs:
                    p = os.path.join(d, f)
                    self.files[os.path.relpath(p, path).lower()] = p
        else:
            self.zip = zipfile.ZipFile(path)
            for i in self.zip.infolist():
                if not i.is_dir():
                    self.files[i.filename.lower()] = i

    def read(self, name):
        f = self.files[name]
        if self.zip:
            return self.zip.read(f)
        with open(f, "rb") as h:
            return h.read()


ap = argparse.ArgumentParser()
for o in ("game", "base", "more", "src", "out", "list", "only", "fetch"):
    ap.add_argument("--" + o)
ap.add_argument("maps", nargs="+")
A = ap.parse_args()
base = ([Source(A.base)] if A.base else []) + [Source(p) for p in sorted(glob.glob(A.game + "/baseaq/*.pkz"))]
addon = Source(A.game + "/action/aq2pro.pkz")
sources = base + ([Source(A.more)] if A.more else []) + [Source(A.game + "/action")] + \
    [Source(p) for p in sorted(glob.glob(A.game + "/action/*.pkz")) if "aq2pro" not in p]
if A.more:
    # the desktop client asks a server for the .jpg and the .wal of a texture, never for these
    more = next(s for s in sources if s not in base).files
    for k in [k for k in more if k.startswith("textures/") and k.endswith((".png", ".tga"))]:
        if any(os.path.splitext(k)[0] + e in more for e in (".jpg", ".wal")):
            del more[k]
os.makedirs(A.out, exist_ok=True)
only = set(A.only.split(",")) if A.only else None
had = json.load(open(A.list)) if only and os.path.exists(A.list) else {}
packs, sounds = had.get("packs", {}), had.get("sounds", {})


# what nobody has: NAME, or NAME = what stands in for it; * is any text
ABSENT = {}
for line in open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "not-there.txt")):
    if line.split("#")[0].strip():
        k, _, v = line.split("#")[0].partition("=")
        ABSENT[k.strip()] = v.strip()
missing = {}
# the code names these, but no mode we serve shows or plays them
UNUSED = ["sound/weapons/grapple/*", "sound/world/hum1.wav", "sound/player/u_breath?.wav", "models/items/healing/medium/skin.*"]


def unused(name):
    return any(fnmatch.fnmatchcase(name.lower(), k) for k in UNUSED)


def lacks(who, name):
    """Notes what was asked for and not found, unless the list has it."""
    if not any(fnmatch.fnmatchcase(name.lower(), k) for k in ABSENT):
        missing.setdefault(who, set()).add(name)


def fetch(*names):
    """Asks the download server as a joining client does: it tells capitals apart, and a bare + is a space to it."""
    if not A.fetch:
        return None
    for name in names:
        if name.startswith("/") or ".." in name:
            continue
        url = A.fetch.rstrip("/") + "/" + urllib.parse.quote(name)
        try:
            data = urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "q2pro"}), timeout=15).read()
        except urllib.error.HTTPError as e:
            if e.code not in (403, 404):
                raise
            continue
        finally:
            time.sleep(0.1)
        k = name.lower()
        p = os.path.join(A.more, k)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as h:
            h.write(data)
        print("   fetched %s, %d bytes" % (name, len(data)))
        more = next(s for s in sources if s not in base)
        more.files[k] = p
        return more, k
    return None


def pictures(data):
    """The pictures a model or a sprite names. Its first bytes say what it is; the game has new models under old names."""
    text = lambda at, n: data[at:at + n].split(b"\0")[0].decode("latin1")
    at = lambda o: struct.unpack_from("<i", data, o)[0]
    if data[:4] == b"IDP2":
        return [text(at(44) + 64 * i, 64) for i in range(at(20))]
    if data[:4] == b"IDS2":
        return [text(12 + 80 * i + 16, 64) for i in range(at(8))]
    if data[:4] == b"IDP3":
        out, mesh = [], at(100)
        for _ in range(at(84)):
            out += [text(mesh + at(mesh + 92) + 68 * i, 64) for i in range(at(mesh + 76))]
            mesh += at(mesh + 104)
        return out
    return []


def find(name, among=None):
    k = re.sub("/+", "/", name.lower().replace("\\", "/"))
    return next(((s, k) for s in among or sources if k in s.files), None)


def picture(name, among=None):
    return next(filter(None, (find(name + e, among) for e in PICTURES)), None)


class Pack(dict):
    beside = None       # where the pictures of the newer models and of sprites go, if not in here

    def add(self, ref, name=None):
        """One file. A model brings its skins, and a small old picture the large one that is shown instead."""
        if not ref:
            return False
        s, k = ref
        name = name or k
        if name in self:
            return True
        self[name] = data = s.read(k)
        stem, ext = os.path.splitext(k)
        if ext in (".pcx", ".wal"):
            self.add(picture(stem))
        to = self if self.beside is None or data[:4] == b"IDP2" else self.beside
        for skin in filter(None, pictures(data)):
            if not unused(skin) and not to.add(find(skin) or picture(os.path.splitext(skin)[0])):
                lacks(k, skin)
        return True

    def write(self, name):
        if only and name not in only:
            return
        # the same content gives the same file, whenever it is built
        b = io.BytesIO()
        with zipfile.ZipFile(b, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
            for k in sorted(self):
                z.writestr(zipfile.ZipInfo(k, (2026, 1, 1, 0, 0, 0)), self[k], zipfile.ZIP_DEFLATED, 9)
        data = b.getvalue()
        sum_ = hashlib.sha256(data).hexdigest()
        file = "%s-%s.pkz" % (name, sum_[:12])
        with open(os.path.join(A.out, file), "wb") as h:
            h.write(data)
        packs[name] = {"file": file, "size": len(data), "sha256": sum_}
        print("%-14s %5d files %6.1f MB, packed %6.2f MB" % (name, len(self), sum(map(len, self.values())) / 1e6, len(data) / 1e6))


def web_menu(text):
    """The game's menu without what a page cannot do or does itself."""
    def block(name, body):
        nonlocal text
        text, n = re.subn(r"(?ms)^begin %s$.*?^end$" % name, "begin %s\n%s\nend" % (name, body), text)
        assert n == 1, (name, n)

    inside = """    action " Back to the game " popmenu
    blank
    action " Settings  " pushmenu settings
    action " AQ2PRO " pushmenu aq2pro
    action " Help " pushmenu helpmenu
    blank
    action " Leave the game " disconnect"""
    block("game", "    background #0000ff20\n    style --compact\n" + inside)
    block("main", '    title "Main Menu"\n' + inside)
    for line in (r'values "fullscreen resolution" vid_fullscreen .*', r'field "windowed size" vid_geometry',
                 r'toggle "vertical sync" gl_swapinterval', r'toggle "hardware gamma" vid_hwgamma'):
        text, n = re.subn(r"(?m)^\s*%s\n" % line, "", text)
        assert n == 1, line
    return text


def lines(ref):
    return ref[0].read(ref[1]).decode("latin1").replace("\r\n", "\n")


def named():
    """What the game's own code asks for by name, and what the servers of recorded games did, some of it for their maps."""
    asked = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "names.txt")).read().split("\n")
    out = {n for n in asked if n and not OF_MAPS.match(n)}
    for d in ("action", "client", "refresh", "shared"):
        for f in glob.glob("%s/src/%s/**/*.[ch]" % (A.src, d), recursive=True):
            for n in re.findall(r'"([\w\-/.%]+\.(?:wav|md2|sp2|pcx))"', open(f, encoding="latin1").read()):
                if n.startswith(("models/", "sprites/", "pics/", "players/")):
                    out.add(n)
                elif n.endswith(".wav"):
                    out.add("sound/" + n)
    # %i and %s stand for what comes there
    every = {k for s in base for k in s.files}
    for n in [n for n in out if "%" in n]:
        out.remove(n)
        if n.startswith(("sound/weapons", "sound/player", "sound/hitsounds")):
            p = re.compile(re.escape(n).replace("%i", r"\d+").replace("%s", r"\w+") + "$")
            out |= {k for k in every if p.match(k)}
    return out


# sounds that may come a few seconds later: talk, jokes, water, and what only quake maps have
LATER = re.compile(r"sound/(user|radio|insane|male|barbq|aqdt)/|sound/(world/(10_0|amb10)|infantry/inflies1|wizardext/mahadeva)\.|sound/player/(watr|lava|burn|fry|drown|u_breath|gasp)")
# what comes last: the music at the end of a round and of a match, and players who look like nobody in a match
LAST = re.compile(r"sound/tng/round_end|sound/world/xian1\.|players/(?!male/)|players/male/(?!ctf_vip)")
# sounds that belong to maps come with them, unless the code asks for them itself
OF_MAPS = re.compile(r"sound/(world|infantry|wizardext|atl|nrg|gengo|tome)/")


def loudness(data):
    """Highest sample and the loudest 50 ms (root of the mean square). lib/own-sounds.ts of the site measures the same way."""
    w = wave.open(io.BytesIO(data))
    n, ch, size, rate = w.getnframes(), w.getnchannels(), w.getsampwidth(), w.getframerate()
    raw = w.readframes(n)
    v = [(b - 128) / 128 for b in raw] if size == 1 else [int.from_bytes(raw[i:i + size], "little", signed=True) / 2 ** (8 * size - 1) for i in range(0, len(raw), size)]
    total = [0.0]
    for i in range(0, len(v) - ch + 1, ch):
        total.append(total[-1] + sum(x * x for x in v[i:i + ch]) / ch)
    span = min(max(1, rate // 20), len(total) - 1) or 1
    loud = max((total[i + span] - total[i]) / span for i in range(0, max(1, len(total) - span), max(1, rate // 100)))
    return [round(max(map(abs, v), default=0), 4), round(loud ** 0.5, 4)]


def common():
    # what came after the first release is in a small pack of its own: nobody has to fetch the large one again for it
    start, later, last, items = Pack(), Pack(), Pack(), Pack()
    start.beside = items
    want = named()
    for s in base:
        for k in s.files:
            if k.startswith("sound/") and (LATER.match(k) or re.match(r"sound/(tng|hitsounds)/", k)):
                want.add(k)
            elif k.startswith("pics/"):
                want.add(k)
            elif re.match(r"players/male/(tris\.md2|\w+\.wav|weapon\.\w+|w_[\w]+\.\w+|(grunt|ctf_[rbgy])\.\w+|(grunt|ctf_[rbgy])_i\.\w+)$", k):
                want.add(k)
            elif re.match(r"players/\w+/[^/]+$", k) and LAST.match(k):
                last.add((s, k))
            elif "/" not in k and k.endswith((".cfg", ".menu")):
                want.add(k)
    for n in sorted(want):
        if unused(n):
            continue
        ref = find(n, base) or find(n)
        if not ref:
            if not picture(os.path.splitext(n)[0]):
                lacks("the code", n)
            continue
        if ref[0] not in base and not n.startswith("models/"):
            items.add(ref)
            continue
        # the same picture as jpg, at a seventh of the size
        if n == "pics/conback.png" and find("pics/conback.jpg", base):
            continue
        (last if ref[1].startswith("sound/") and LAST.match(ref[1]) else later if LATER.match(ref[1]) else start).add(ref)
    for k in start:
        later.pop(k, None)
        last.pop(k, None)
    start["q2pro.menu"] = web_menu(start["q2pro.menu"].decode("latin1").replace("\r\n", "\n")).encode("latin1")
    # the word for those who turn the add-on on while they play
    start["pro.cfg"] = b'echo ""\necho "AQ2PRO is on from your next game."\necho ""\n'
    start.write("common")
    items.write("items")
    # a player's own sound may stand in for one of these, but no louder
    sounds.clear()
    sounds.update((k, loudness(start[k])) for k in sorted(start) if k.startswith("sound/") and k.endswith(".wav"))
    later.write("voices")
    last.write("more")


def add_on():
    pro, fine = Pack(), Pack()
    pro.beside = Pack()     # its sprites name the game's own pictures, which are in items
    for k in addon.files:
        if k.startswith("aq2pro/models/"):
            fine.add((addon, k))
        elif not k.startswith("aq2pro/env/"):
            # of the same picture only the one the game takes
            stem, ext = os.path.splitext(k)
            if ext in PICTURES and any(stem + e in addon.files for e in PICTURES[:PICTURES.index(ext)]):
                continue
            pro.add((addon, k))
    # finer models only where their pack is; a link to nothing would leave no weapon in the hand
    cfg, n = re.subn(r"(?m)^if 1 isin \$aq2pro then (link models/)", r"if 1 isin ${web_fine} then \1", lines((addon, "pro.cfg")))
    assert n == 2, n
    # what the player's config does not choose stays as the game has it: its own scope, numbers and icons, no extra text
    cfg, n = re.subn(r'(?m)^if \S+ == "" then seta #(scope|hudn|hudi) \d+\n', "", cfg)
    assert n == 3, n
    cfg, n = re.subn(r'(?m)^(if \S+ == "" then) seta (scr_streak|scr_map) \d+$', r"\1 set \2 0", cfg)
    assert n == 2, n
    pro["pro.cfg"] = cfg.encode("latin1")
    pro.write("aq2pro")
    fine.write("fine")
    skies = dict(re.findall(r'(?m)^alias sky_(\w+) "[^"]*?\bsky (\w+)', cfg))
    for name, env in sorted(skies.items()):
        p = Pack()
        got = [p.add(picture("aq2pro/env/" + env + x, [addon]) or picture("env/" + env + x), None) for x in SIDES]
        if name == "black":
            continue
        print("" if all(got) else "   sky %s: %d of 6 pictures" % (name, sum(got)), end="" if all(got) else "\n")
        if any(got):
            p.write("sky-" + name)


def one_map(name):
    ref = find("maps/%s.bsp" % name)
    if not ref:
        return lacks(name, "maps/%s.bsp" % name)
    p = Pack()
    p.add(ref)
    bsp = p[ref[1]]
    lump = lambda i: bsp[struct.unpack_from("<I", bsp, 8 + 8 * i)[0]:][:struct.unpack_from("<I", bsp, 12 + 8 * i)[0]]
    ents, info = lump(0).decode("latin1"), lump(5)
    seen = set()
    for i in range(len(info) // 76):
        flags = struct.unpack_from("<I", info, 76 * i + 32)[0]
        t = info[76 * i + 40:76 * i + 72].split(b"\0")[0].decode("latin1")
        if not t or t in seen:
            continue
        got = [p.add(r) for r in (find("textures/%s.wal" % t), picture("textures/" + t), picture("textures/%s_glow" % t))]
        if not any(got[:2]):
            if flags & 0x84:            # not drawn, or sky
                continue
            if not p.add(fetch("textures/%s.wal" % t, "textures/%s.jpg" % t)):
                lacks(name, "textures/" + t)
        seen.add(t)
    m = re.search(r'"sky"\s+"([^"]+)"', ents)
    sky = m.group(1) if m else "unit1_"
    for x in SIDES:
        k = "env/%s%s" % (sky.lower(), x)
        r = picture(k) or find(k + ".pcx")
        if not r:
            r = picture("aq2pro/" + k, [addon])     # where the add-on looks on the desktop
            if r:
                p.add(r, r[1][7:])
                continue
        k = "env/" + sky + x
        r = r or fetch(*(k + e for e in (".jpg", ".tga", ".png", ".pcx")))
        if not p.add(r):
            lacks(name, k)
            other = ABSENT.get(k.lower())
            if other:
                r = picture(other) or find(other + ".pcx")
                p.add(r, k.lower() + os.path.splitext(r[1])[1])
    for q in set(re.findall(r'"noise\w*"\s+"([^"]+)"', ents)):
        q = "sound/" + (q if q.lower().endswith(".wav") else q + ".wav")
        if not p.add(find(q) or fetch(re.sub("/+", "/", q))):
            lacks(name, q)
    for q in set(re.findall(r'"model\d*"\s+"([^"*][^"]+)"', ents)):
        if not p.add(find(q) or fetch(q)):
            lacks(name, q)
    for extra in ("maps/%s.ent", "maps/%s.loc", "locs/%s.loc"):
        p.add(find(extra % name))
    p.write(name)


if not only or only & {"common", "items", "voices", "more"}:
    common()
if not only or any(n in ("aq2pro", "fine") or n.startswith("sky-") for n in only):
    add_on()
for m in A.maps:
    if not only or m in only:
        one_map(m)
for who, names in sorted(missing.items()):
    print("%s: not found and not in not-there.txt: %s" % (who, " ".join(sorted(names))))
if missing:
    sys.exit(1)
with open(A.list, "w") as h:
    text = json.dumps({"sounds": sounds, "packs": dict(sorted(packs.items()))}, indent=1)
    h.write(re.sub(r"\[\s+([\d.]+),\s+([\d.]+)\s+\]", r"[\1, \2]", text) + "\n")
