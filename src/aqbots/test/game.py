"""The game's own files (sounds, models, maps). They are not ours and not in this repo: they come from the public AQtion release or from your own install."""
import hashlib
import io
import shutil
import urllib.request
import zipfile
from pathlib import Path

from aqbots.schema import MAPS

URL = "https://github.com/actionquake/distrib/releases/download/v1.4.0-rc2/aqtion-v1.4.0-rc2-content-only.zip"
SHA256 = "8e5a950506509d2bb234ab16a6689823e9e55169bff8106fda92c86655a763d9"


def digest(f: Path) -> str:
    h = hashlib.sha256()
    with open(f, "rb") as o:
        while b := o.read(1 << 20):
            h.update(b)
    return h.hexdigest()


def have(game: Path) -> list[str]:
    return [m for m in sorted(MAPS) if (game / "action" / "maps" / f"{m}.bsp").exists()]


def other_version(game: Path) -> list[str]:
    """maps in another version than the one the project uses: walls and floors may be elsewhere"""
    want = {x.split("  ")[1]: x.split("  ")[0] for x in (Path(__file__).parent / "map_files.txt").read_text().splitlines()}
    return [m for m in have(game) if digest(game / "action" / "maps" / f"{m}.bsp") != want[f"action/maps/{m}.bsp"]]


def from_release(game: Path, archive: Path | None = None, say=print) -> None:
    """the public release, 497 MB; it holds a few of the maps"""
    if archive is None:
        archive = game.parent / "aqtion-content.zip"
        if not archive.exists():
            say(f"downloading {URL}")
            part = archive.with_suffix(".part")
            part.parent.mkdir(parents=True, exist_ok=True)
            with urllib.request.urlopen(URL, timeout=60) as r, open(part, "wb") as o:
                shutil.copyfileobj(r, o, 1 << 20)
            part.rename(archive)
    if digest(archive) != SHA256:
        raise ValueError(f"{archive} is not the release the project was tested with (checksum differs)")
    (game / "action" / "maps").mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(archive) as z:
        for n in z.namelist():
            p = n.split("/", 1)[1] if "/" in n else ""
            if p.startswith(("baseaq/", "action/tng/")) and not n.endswith("/") and ".." not in p:
                (game / p).parent.mkdir(parents=True, exist_ok=True)
                (game / p).write_bytes(z.read(n))
    for pak in sorted((game / "baseaq").glob("*.pkz")):
        with zipfile.ZipFile(io.BytesIO(pak.read_bytes())) as z:
            for m in MAPS:
                if f"maps/{m}.bsp" in z.namelist() and not (game / "action" / "maps" / f"{m}.bsp").exists():
                    (game / "action" / "maps" / f"{m}.bsp").write_bytes(z.read(f"maps/{m}.bsp"))


def maps_from(game: Path, install: Path) -> None:
    """the other maps, out of an AQtion you have installed (it fetches maps when you join a server that plays them)"""
    found = {p.name: p for p in install.rglob("*.bsp")}
    to = game / "action" / "maps"
    to.mkdir(parents=True, exist_ok=True)
    for m in MAPS:
        if f"{m}.bsp" in found and not (to / f"{m}.bsp").exists():
            shutil.copyfile(found[f"{m}.bsp"], to / f"{m}.bsp")
