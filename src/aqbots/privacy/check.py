"""Looks for names in a folder in three independent ways; clean means none of them found one. Reports file, column and count, never the value.

1 allow list   every column is known and every text value fits its pattern or closed word list (schema.py). Needs no list of names.
2 names        no file, file name or metadata holds a known name (a private list, one a line).
3 raw bytes    the decompressed bytes are searched too, so left-over parquet dictionaries, footers and comments count.
"""
import base64
import gzip
import re
import sys
import zlib
from functools import cache
from itertools import groupby
from pathlib import Path

import pyarrow as pa
import pyarrow.compute as pc
import pyarrow.parquet as pq

from aqbots import config, schema
from aqbots.privacy import binary

TOKEN = re.compile(rb"[^\x00-\x20\"'`,;:()<>{}=|/\\]{4,}")


def table_rule(rel: str) -> dict | None:
    """frames/urban2.parquet, games.parquet: the file name itself comes from a closed list"""
    p = Path(rel).parts
    if len(p) == 1:
        return schema.TABLES.get(Path(rel).stem)
    return schema.TABLES.get(p[0]) if len(p) == 2 and Path(rel).stem in schema.MAPS else None


def known(token: bytes, names: set[bytes]) -> bool:
    t = token.lower()
    return t in names or any(x in names for x in re.split(rb"[._\-]", t))


def open_table(f: Path) -> pq.ParquetFile:
    """texts are read as dictionaries, so that entries no row uses are seen too"""
    s = pq.ParquetFile(f).schema_arrow
    return pq.ParquetFile(f, read_dictionary=sorted({c.name for c in s if pa.types.is_string(c.type) or pa.types.is_large_string(c.type) or pa.types.is_dictionary(c.type)}))


def check_parquet(f: Path, rel: str) -> list[str]:
    bad, rules, p = [], table_rule(rel), open_table(f)
    if rules is None:
        return ["a table whose file name is not listed"]
    if len(set(p.schema_arrow.names)) != len(p.schema_arrow.names):
        return [f"{rel}: two columns with one name"]
    kept = (p.metadata.metadata or {}).get(b"ARROW:schema")
    if kept and any(c.metadata for c in pa.ipc.read_schema(pa.BufferReader(base64.b64decode(kept)))):
        bad.append(f"{rel}: column metadata in the footer")
    if p.metadata.metadata and set(p.metadata.metadata) - {b"ARROW:schema"}:
        bad.append(f"{rel}: extra metadata in the footer")
    for col in p.schema_arrow:
        if any(k != b"PARQUET:field_id" or not v.isdigit() or len(v) > 3 for k, v in (col.metadata or {}).items()):
            bad.append(f"{rel}:{col.name}: column metadata")
        if col.name not in rules:
            bad.append(f"{rel}: unknown column")
            continue
        rule = rules[col.name]
        text = pa.types.is_string(col.type) or pa.types.is_large_string(col.type) or pa.types.is_dictionary(col.type)
        if not text:
            if rule != "number" or not (pa.types.is_integer(col.type) or pa.types.is_floating(col.type) or pa.types.is_boolean(col.type)):
                bad.append(f"{rel}:{col.name}: type {col.type} is not what the rule says")
            continue
        n = 0
        for i in range(p.num_row_groups):
            c = p.read_row_group(i, columns=[col.name]).column(0)
            values = set()
            for ch in c.chunks:
                values |= set((ch.dictionary if isinstance(ch, pa.DictionaryArray) else pc.unique(ch)).to_pylist())
            n += sum(not schema.allowed(rule, v) for v in values)
        if n:
            bad.append(f"{rel}:{col.name}: {n} values outside the rule")
    if rules is schema.PLAYER_COLUMNS and "strength" in p.schema_arrow.names:
        t = pq.read_table(f, columns=["player", "games", "strength"]).to_pylist()
        n = sum(r["strength"] is not None and (not str(r["player"]).startswith("p") or (r["games"] or 0) < schema.STRENGTH_FROM) for r in t)
        if n:
            bad.append(f"{rel}:strength: given for {n} players with too few matches or without a number")
    return bad


NUMBER = r"(?:-?(?:\d+\.?\d*|\.\d+)(?:e[-+]?\d+)?|nan|-?inf)"


def token(t: str) -> str:
    if re.fullmatch(r"p\d{4,5}", t):
        return "ID"
    if t in schema.MAPS:
        return "MAP"
    if re.fullmatch(r"(v4p|v3style|own)-[0-9a-f]{8}", t):
        return "NET"
    return re.sub(NUMBER, "n", t) if re.fullmatch(f"{NUMBER}([:/]{NUMBER})*", t) else t


def row_ok(x: str, f: Path) -> bool:
    """has the row one of the forms listed for its file? So no word, id or number too many, and no player without an id"""
    runs = [(k, len(list(g))) for k, g in groupby(token(t) for t in x.split())]
    known = schema.SHAPES.get(f.name if f.suffix in (".tsv", ".txt") else f.suffix, set())
    if x.lstrip().startswith(("#", "//")):      # a listed comment, word for word
        return x in known
    if f.suffix == ".cdxa":      # the head, three numbers, how many points, then the points of four numbers each
        t = x.split()
        if len(t) < 5 or not t[4].isdigit() or len(t) != 5 + 4 * int(t[4]):
            return False
    exact = " ".join(k if n == 1 else f"{k}*{n}" for k, n in runs)
    k, _ = runs[-1]
    return exact in known or " ".join([*(k if n == 1 else f"{k}*{n}" for k, n in runs[:-1]), f"{k}+"]) in known


def check_bot_file(f: Path, rel: str) -> list[str]:
    """settings, tables and map files: a listed path, and nothing in it but numbers, ids, maps and listed words, comments included.
    The two binary kinds are read to the last byte."""
    if not schema.bot_file(rel):
        return ["a file of the bots whose name is not listed"]
    if f.suffix in schema.BINARY:
        p = binary.problem(f.suffix, f.read_bytes())
        return [f"{rel}: not a clean {f.suffix[1:]} file: {p}"] if p else []
    lines = f.read_text(encoding="utf-8", errors="replace").splitlines()
    if f.suffix == ".cfg":
        n = sum(not schema.SETTING.fullmatch(x) for x in lines if x)
        n += sum(x.split()[0] not in switches() for x in lines if x)
        for x in (x.split()[1][1:] for x in lines if " @" in x):
            to = f.parent.parent / x
            n += ".." in x or not (to.is_file() or to.is_dir() and any(y.is_file() for y in to.iterdir()))
        return [f"{rel}: {n} lines that are no setting of the game, or name a file that isn't there"] if n else []
    if rel == "roster.txt":       # id twice, no name; the skill in quarter steps, the exact one points at a place in a public ranking
        r = [x.split() for x in lines if x.strip() and x[0] != "#"]
        n = sum(len(x) < 3 or not re.fullmatch(r"p\d{4,5}", x[0]) or x[1] != x[0] or float(x[2]) * 4 % 1 != 0 for x in r)
        if n:
            return [f"{rel}: {n} rows with another name than the id, or a skill that isn't rounded"]
    n = sum(1 for x in lines for t in re.split(r"[\s:,/|=]+", x) if t and t not in schema.MAPS and t not in schema.WORDS and not schema.FIELD.fullmatch(t))
    n += sum(not row_ok(x, Path(rel)) for x in lines if x.strip())
    return [f"{rel}: {n} rows or fields of a kind that isn't listed"] if n else []


@cache
def switches() -> set[str]:
    """every setting the game's source knows"""
    src = config.ROOT / "engine" / "src" / "action"
    return {w for f in src.rglob("*.c") for w in re.findall(r'"([a-z0-9_]+)"', f.read_text(encoding="latin1"))}


COMMON = Path("/usr/share/dict/words")      # macOS has it; Debian and Ubuntu: apt install wamerican-huge


def load_names(names_file: Path) -> set[bytes]:
    """the names that aren't also an everyday word. Without a word list on the machine those count as names too, so clean files may be stopped"""
    words = {w.strip().lower() for w in COMMON.open()} if COMMON.exists() else set()
    words |= {str(v).lower() for r in vars(schema).values() if isinstance(r, set) for v in r}
    names = {n.strip().lower() for n in names_file.read_text().splitlines()}
    return {n.encode() for n in names if len(n) >= 4 and not n.isdigit() and n not in words}


def raw_bytes(f: Path) -> list[bytes]:
    b = f.read_bytes()
    if f.suffix == ".gz":
        return [gzip.decompress(b)]
    if f.suffix == ".nav" and not binary.problem(".nav", b):
        return [zlib.decompress(b[9:])]
    if f.suffix == ".parquet":
        p, out = open_table(f), [b[-int.from_bytes(b[-8:-4], "little") - 8:]]
        for i in range(p.num_row_groups):
            for col in p.schema_arrow:
                if not (pa.types.is_integer(col.type) or pa.types.is_floating(col.type) or pa.types.is_boolean(col.type)):
                    for ch in p.read_row_group(i, columns=[col.name]).column(0).chunks:
                        d = ch.dictionary if isinstance(ch, pa.DictionaryArray) else pc.unique(ch)
                        out.append("\n".join(str(v) for v in d.to_pylist()).encode())
        return out
    return [b]


def check(folder: Path, names_file: Path | None = None) -> dict:
    files = sorted(p for p in folder.rglob("*") if p.is_file())
    bad: list[str] = []
    for f in files:
        rel = f.relative_to(folder).as_posix()
        if f.is_symlink():
            bad.append(f"{rel}: a link, not a file")
        elif f.suffix == ".parquet":
            bad += check_parquet(f, rel)
        elif rel.startswith(("tables/", "maps/", "settings/")) or rel in ("roster.txt", "zones.txt"):
            bad += check_bot_file(f, rel)
        else:
            bad.append(f"{f.suffix or 'no suffix'}: a kind of file that isn't listed")
    hits = 0
    if names_file:
        if not COMMON.exists():
            print(f"WARNING: no word list at {COMMON}. Everyday words that are also a nick now count as known names, so clean files may be stopped. "
                  "Debian, Ubuntu: apt install wamerican-huge", file=sys.stderr, flush=True)
        names = load_names(names_file)
        for f in files:
            rel = f.relative_to(folder).as_posix()
            for blob in [rel.encode(), *raw_bytes(f)]:
                n = sum(known(t, names) for t in set(TOKEN.findall(blob)))
                if n:
                    hits += n
                    bad.append(f"{rel}: {n} known names")
    return dict(files=len(files), problems=bad, names_checked=len(names) if names_file else 0, name_hits=hits, clean=not bad and bool(files))
