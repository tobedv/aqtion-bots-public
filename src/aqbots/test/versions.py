"""A version of the bots = settings, and the tables and map files they name. "plain" has none: bots by rules alone. Any other name is a file settings/NAME.cfg in a
bots' folder: lines "name value", where @x is a path inside that folder."""
import shutil
from pathlib import Path


PLAIN = "plain"


def load(bots: Path | None, name: str) -> dict[str, str]:
    if name == PLAIN:
        return plain()
    if bots is None:
        raise ValueError(f"version {name!r} needs a folder with its files (--bots, see docs/DATA.md); without one there is only {PLAIN!r}")
    f = bots / "settings" / f"{name}.cfg"
    if not f.exists():
        raise FileNotFoundError(f"no version {name!r}; there are: {', '.join(sorted(p.stem for p in f.parent.glob('*.cfg')))}")
    out = {}
    for line in f.read_text().splitlines():
        if line.strip() and not line.startswith("#"):
            k, v = line.split(None, 1)
            if v.startswith("@"):
                p = bots / v[1:]
                if not p.exists():
                    raise FileNotFoundError(f"{f.name}: {k} names {v}, which isn't there")
                v = str(p.resolve())
            out[k] = v
    return out


def plain() -> dict[str, str]:
    """no learned files at all: the bots build their own navigation and play by rules"""
    return {}


def switched(settings: dict[str, str], changes: list[str]) -> dict[str, str]:
    """changes: NAME=VALUE, each a setting the game knows"""
    from aqbots.privacy.check import switches
    out = dict(settings)
    for x in changes:
        k, eq, v = x.partition("=")
        if not eq or not v or k not in switches():
            raise ValueError(f"--set {x}: " + ("write NAME=VALUE" if not eq or not v else f"the game has no setting {k}"))
        out[k] = v
    return out


def roster(bots: Path) -> dict[str, str]:
    """player id -> its line (skill, aim, reaction, ..)"""
    return {x.split()[0]: x for x in (bots / "roster.txt").read_text().splitlines() if x[:1] == "p"}


OLD = "o"      # p0123o = player p0123 with the older version's rows, for a head to head on one server


def roster_for(bots: Path, ids: list[str], out: Path) -> Path:
    """the ten lines of a match; ids may carry the OLD mark"""
    rows, zones = roster(bots), {}
    for z in (bots / "zones.txt").read_text().splitlines() if (bots / "zones.txt").exists() else []:
        if z and z[0] != "#":
            zones.setdefault(z.split(" ", 1)[0], []).append(z)
    a, b = [], []
    for i in ids:
        k = i.removesuffix(OLD)
        rest = rows[k].split(None, 2)[2]
        a.append(f"{i} {i} {rest}")
        b += [i + z[len(k):] for z in zones.get(k, [])]
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text("\n".join(a) + "\n")
    Path(f"{out}.zones").write_text("\n".join(b) + "\n")
    return out


def _id(line: str) -> str:
    """where a player's row has the id: first, after "p", or after "own N" (a jump file)"""
    p = line.split(None, 3)
    return p[{"p": 1, "own": 2}.get(p[0], 0)] if len(p) > 2 else p[0] if p else ""


def _is_row(line: str, ids: set[str]) -> bool:
    return _id(line) in ids


def _shared(f: Path, ids: set[str]):
    """what a file says for everybody"""
    b = f.read_bytes()
    return b if b"\0" in b[:4096] else [r for r in b.decode().splitlines() if not _is_row(r, ids)]


def for_all(bots: Path, old: str, new: str) -> list[str]:
    """what differs between two versions but not from player to player: settings without a file, files only the older one has, and files with
    lines or weights for everybody that differ or are new"""
    a, b, ids = load(bots, old), load(bots, new), set(roster(bots))
    out = [k for k in a.keys() | b.keys() if a.get(k) != b.get(k) and ("/" not in a.get(k, "") + b.get(k, "") or k not in b)]
    files = [k for k in a.keys() & b.keys() if a[k] != b[k] and "/" in a[k] and "/" in b[k]]
    folders = [k for k in files if Path(a[k]).is_dir() and Path(b[k]).is_dir()]
    out += [k for k in files if k not in folders and _shared(Path(a[k]), ids) != _shared(Path(b[k]), ids)]
    out += [k for k in folders if any(_shared(q, ids) != _shared(Path(b[k]) / q.name, ids) for q in Path(a[k]).iterdir() if q.is_file() and (Path(b[k]) / q.name).exists())]
    out += [f"{k}/{q.name}" for k in folders for q in Path(b[k]).iterdir()      # new, and with nothing in it that belongs to one player
            if q.is_file() and not (Path(a[k]) / q.name).exists() and (q.suffix == ".gapj" or b"\0" in (d := q.read_bytes())[:4096] or not any(_is_row(r, ids) for r in d.decode().splitlines()))]
    return sorted(out + [f"{k}/{q.name}" for k in folders for q in Path(a[k]).iterdir() if not (Path(b[k]) / q.name).exists()])


def merge(bots: Path, new: str, old: str, out: Path) -> dict[str, str]:
    """settings for a head to head: the new version's, with files that also hold the old version's rows under the OLD ids.
    Only rows of players can differ by side; every other setting and shared line is the new version's."""
    a, b, ids = load(bots, new), load(bots, old), set(roster(bots))
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)

    def one(f: Path, g: Path, to: Path) -> bool:
        if b"\0" in f.read_bytes()[:4096]:      # a network, not a table
            return False
        x, y = f.read_text().splitlines(), g.read_text().splitlines()
        rows = [r for r in y if _is_row(r, ids)]
        if rows and x and x[0].startswith("LP1 ") and [r for r in x if not _is_row(r, ids)] != [r for r in y if not _is_row(r, ids)]:
            raise ValueError("the two versions have different view networks (bot_lp_file), which can't share one server: --mode mirror, with a new name for --run")
        if not rows and not any(_is_row(r, ids) for r in x):
            return False
        marked = []
        for r in rows:
            k = _id(r)
            marked.append(r.replace(k, k + OLD, 1))
        to.parent.mkdir(parents=True, exist_ok=True)
        while x and not x[-1].strip():
            x.pop()
        end = x[-1:] if x and x[-1].strip() == "end" else []      # a jump file stops being read there
        to.write_text("\n".join(x[:len(x) - len(end)] + marked + end) + "\n")
        return True

    for k, v in a.items():
        w = b.get(k)
        if not w or "/" not in v or "/" not in w:      # a file both versions name is merged too: the older side needs its rows there as well
            continue
        f, g = Path(v), Path(w)
        if f.is_dir():
            d = out / k
            if any([one(q, g / q.name, d / q.name) for q in sorted(f.iterdir()) if q.is_file() and (g / q.name).exists()]):
                for q in f.iterdir():
                    if not (d / q.name).exists():
                        (d / q.name).symlink_to(q.resolve())
                a[k] = str(d)
        elif one(f, g, out / f"{k}{f.suffix}"):
            a[k] = str(out / f"{k}{f.suffix}")
    return a
