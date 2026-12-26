"""aqbots read: recorded matches -> frames, events, sight, games and players, with numbers in place of names.

Real names stay in data/private (not in git): the recordings, what was read from them, and
  ids.key       drawn once; makes the ids of matches
  players.tsv   name, tab, number. Drawn at random, one for each name, with five digits. Two names of one person: give both the same number and read again
Whoever has these two files knows who is who. What goes to out/own holds numbers only, and is checked for the names.
"""
import os
import re
import secrets
import subprocess
import sys
from pathlib import Path

import numpy as np
import pandas as pd
import pyarrow as pa
import pyarrow.parquet as pq

from aqbots import schema
from aqbots.demo import frames, sight
from aqbots.demo.fetch import NAME
from aqbots.privacy import anonymise
from aqbots.privacy.check import check

OWN = range(10000, 100000)
TYPES = {kind: {k: getattr(pa, t)() for t, names in groups.items() for k in names.split()} for kind, groups in dict(
    frames=dict(string="game split player gun weaponstate", int8="client team ducked items mates_alive enemies_alive enemy_vis_n seen_by_n fired hits kills dies", int16="round fov health ammo dmg_in", int32="frame",
                float32="round_t x y z vx vy vz speed yaw pitch dyaw dpitch mate_d enemy_d vis_enemy_d vis_enemy_off since_vis"),
    events=dict(string="game kind player other gun area", int32="client amount team score1 score2", int64="frame round", float64="t round_t"),
    sight=dict(string="game", int64="frame a b bits")).items()}


def typed(kind: str, d: pd.DataFrame) -> pa.Table:
    """the same types for every match"""
    out = {}
    for k in schema.TABLES[kind]:
        t = TYPES[kind][k]
        if t == pa.string():
            out[k] = pa.array([None if pd.isna(v) else str(v) for v in d[k]], t)
        else:
            v = pd.to_numeric(d[k], errors="coerce").to_numpy(float, na_value=np.nan)
            out[k] = pa.array(np.trunc(v) if pa.types.is_integer(t) else v, from_pandas=True).cast(t)
    return pa.table(out)


def parsed(demo: Path, to: Path) -> Path:
    """the reader runs by itself: a recording is somebody else's file"""
    base = to / re.sub(r"\.mvd2(\.gz)?$", "", demo.name)
    if not base.with_name(base.name + ".events.csv.gz").exists():
        r = subprocess.run([sys.executable, "-I", str(Path(__file__).parent / "extract.py"), "--out", str(to), str(demo)], capture_output=True, text=True)
        if r.returncode:
            raise ValueError(f"a recording can't be read: {r.stderr.strip().splitlines()[-1] if r.stderr.strip() else r.returncode}")
    return base


def text(base: Path, kind: str) -> pd.DataFrame:
    return pd.read_csv(base.with_name(f"{base.name}.{kind}.csv.gz"), dtype=str, keep_default_na=False)


def own_ids(private: Path, names: set[str]) -> anonymise.Ids:
    key, people = private / "ids.key", private / "players.tsv"
    if not key.exists():
        with open(os.open(key, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "wb") as f:
            f.write(secrets.token_bytes(32))
    have = dict(x.rsplit("\t", 1) for x in people.read_text().splitlines() if x) if people.exists() else {}
    have = anonymise.draw_numbers(sorted(names), have, OWN)
    with open(os.open(people, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600), "w") as f:
        f.write("".join(f"{n}\t{v}\n" for n, v in sorted(have.items())))
    return anonymise.Ids(key.read_bytes(), have)


def read(demos: Path, private: Path, engine: Path, game: Path, out: Path, ids: anonymise.Ids | None = None, say=print) -> dict:
    files = sorted(p for p in demos.glob("*.mvd2*") if p.name.endswith((".mvd2", ".mvd2.gz")))
    if not files:
        raise FileNotFoundError(f"no recordings in {demos}: aqbots demos")
    for p in (private / "parsed", out):
        p.mkdir(parents=True, exist_ok=True)
    matches, names = {}, set()
    for f in files:
        base = parsed(f, private / "parsed")
        e = text(base, "events")
        maps = [t.lower() for t in e.text[e.kind == "map"]]
        if len(set(maps)) != 1 or maps[0] not in schema.MAPS:
            say(f"one recording left out: {'more than one map' if len(set(maps)) > 1 else 'its map is not one of the ' + str(len(schema.MAPS))}")
            continue
        matches.setdefault(maps[0], []).append((base, e))
        names |= set(text(base, "players").name) - {""}
    ids = ids or own_ids(private, names)
    games, played = [], {}
    for m, todo in sorted(matches.items()):
        players = [text(base, "players") for base, _ in todo]
        seen = sight.look(m, players, engine, game, private / "server")
        parts = {k: [] for k in ("frames", "events", "sight")}
        for (base, e), p, s in zip(todo, players, seen):
            d = frames.table(p, e, s, base.name)
            if d.empty:
                say(f"{m}: one recording without a round left out")
                continue
            g = ids.game(base.name)
            d, known = anonymise.frames(d, ids, g)
            e = anonymise.events(e, known, g)
            for kind, x in (("frames", d), ("events", e), ("sight", s.assign(game=g))):
                parts[kind].append(typed(kind, x))
            date = NAME.fullmatch(base.name)
            games.append(dict(game=g, map=m, month=date[1] if date else None, split=d.split.iloc[0], rows=len(d)))
            for q in d.player.str.split("~").str[0].unique():
                played[q] = played.get(q, 0) + 1
        for kind, x in parts.items():
            if x:
                (out / kind).mkdir(exist_ok=True)
                with pq.ParquetWriter(out / kind / f"{m}.parquet", x[0].schema, compression="zstd") as w:
                    for t in x:
                        w.write_table(t, row_group_size=len(t) or 1)
        say(f"{m}: {len(parts['frames'])} matches, {sum(map(len, parts['frames']))} rows", flush=True)
    if not games:
        raise ValueError("no match could be used")
    anonymise.write(pd.DataFrame(games), out / "games.parquet")
    anonymise.write(pd.DataFrame(sorted(played.items()), columns=["player", "games"]), out / "players.parquet")
    (private / "names.txt").write_text("\n".join(sorted(names)) + "\n")
    r = check(out, private / "names.txt")
    if not r["clean"]:
        raise ValueError("names or unknown words in the result, don't pass it on:\n  " + "\n  ".join(r["problems"][:20]))
    say(f"{len(games)} matches, {len(played)} players, checked against {r['names_checked']} names -> {out}")
    return r
