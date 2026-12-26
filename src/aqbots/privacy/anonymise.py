"""Turns named frames, events and line of sight into the shareable form. Needs a private key and a list of who is which number.

People:  p + digits = a person in that list; x + 10 hex = a name that isn't in it.
         The numbers are drawn once and kept in a private file, so they say nothing about rating, age or order, and never change.
Games:   g + 12 hex. Both hex ids are HMAC-SHA256 with the private key: without it a public demo's file name or a nick can't be turned into an id.
Events:  names are resolved within the game and replaced by columns; free text (chat, server prints, connects, obituaries) is never copied.
Not hidden: positions. Whoever parses the public demo of a match can recognise the match by its tracks. This is pseudonymous data, not anonymous.
"""
import hashlib
import hmac
import secrets
from pathlib import Path

import pandas as pd
import pyarrow as pa
import pyarrow.parquet as pq

from aqbots import schema


def draw_numbers(people: list[str], have: dict[str, str], numbers: range = range(1, 10000)) -> dict[str, str]:
    """a random free number for every person who has none yet; those given out stay"""
    out, free = dict(have), [f"p{i:04d}" for i in numbers]
    free = sorted(set(free) - set(out.values()))
    for p in sorted(set(people) - set(out)):
        out[p] = free.pop(secrets.randbelow(len(free)))
    return out


class Ids:
    def __init__(self, key: bytes, by_name: dict[str, str]):
        """by_name: every name of a known person -> the person's number (private)"""
        if len(key) < 32:
            raise ValueError("the key must have 32 bytes or more")
        bad = [v for v in by_name.values() if not schema.PLAYER.fullmatch(v)]
        if bad:
            raise ValueError(f"{len(bad)} numbers of a wrong form")
        self.key, self.by_name = key, by_name

    def _hex(self, text: str, n: int) -> str:
        return hmac.new(self.key, text.encode(), hashlib.sha256).hexdigest()[:n]

    def game(self, name: str) -> str:
        return "g" + self._hex("game:" + name, 12)

    def person(self, name: str) -> str:
        return self.by_name.get(name) or "x" + self._hex("name:" + name, 10)


def split_names(parts: list[str], known: dict[str, str], tail: int) -> tuple[str | None, str | None]:
    """first and second name of 'a|b|...' with `tail` fields after them; names may hold '|' themselves"""
    body = parts[: len(parts) - tail] if tail else parts
    if body[0] == "" and "|".join(body[1:]) in known:       # the recording does not say who shot
        return None, known["|".join(body[1:])]
    for i in range(1, len(body)):
        a, b = "|".join(body[:i]), "|".join(body[i:])
        if a in known and b in known:
            return known[a], known[b]
    whole = "|".join(body)
    return known.get(whole) or known.get(body[0]), None


def frames(d: pd.DataFrame, ids: Ids, gid: str) -> tuple[pd.DataFrame, dict[str, str]]:
    names = d["name"].astype(str)
    local, used = {}, {}
    for client, name in d.assign(n=names).groupby(["client", "n"], sort=True).size().index:
        if name in local:
            continue
        i = ids.person(name)
        k = used.setdefault(i, [])
        if client not in k:
            k.append(client)
        local[name] = i if k.index(client) == 0 else f"{i}~{k.index(client)}"
    out = d[[c for c in schema.FRAME_COLUMNS if c in d.columns]].copy()
    out["game"] = gid
    out["player"] = names.map(local)
    for c in ("gun", "weaponstate", "split"):
        out[c] = out[c].astype(str).where(d[c].notna(), "")
    return out[[c for c in schema.FRAME_COLUMNS if c in out.columns]], local


def events(e: pd.DataFrame, known: dict[str, str], gid: str) -> pd.DataFrame:
    rows = []
    for f, t, r, kind, client, text, rt in zip(e.frame, e.t, e["round"], e.kind, e.client, e.text, e.round_t):
        if kind not in schema.EVENT_COLUMNS["kind"]:
            continue
        p = text.split("|")
        o = dict(game=gid, frame=f, t=t, round=r, kind=kind, client=client, round_t=rt)
        if kind == "fire":
            o.update(player=known.get("|".join(p[:-1])), gun=p[-1])
        elif kind == "hit" and len(p) >= 4:
            a, b = split_names(p, known, 2)
            o.update(player=a, other=b, area=p[-2], gun=p[-1])
        elif kind == "kill" and len(p) >= 5:
            a, b = split_names(p, known, 3)
            o.update(player=a, other=b, gun=p[-1])
        elif kind == "dmg":
            for i in range(len(p) - 1, 0, -1):
                if "|".join(p[:i]) in known and p[i].isdigit():
                    o.update(player=known["|".join(p[:i])], amount=int(p[i]), other=known.get("|".join(p[i + 1:])))
                    break
        elif kind == "item":
            o.update(player=known.get("|".join(p[:-1])), amount=int(p[-1]) if p[-1].isdigit() else None)
        elif kind == "round_win":
            o.update(team=int(text) if text.isdigit() else None)
        elif kind == "score" and len(p) == 2 and all(x.isdigit() for x in p):
            o.update(score1=int(p[0]), score2=int(p[1]))
        rows.append(o)
    out = pd.DataFrame(rows, columns=list(dict.fromkeys(["game", "frame", "t", "round", "round_t", "kind", "client", "player", "other", "gun", "area", "amount", "team", "score1", "score2"])))
    for c in ("gun", "area"):       # a word outside the list is neither copied nor silently lost
        n = (out[c].notna() & ~out[c].isin(schema.EVENT_COLUMNS[c])).sum()
        if n:
            raise ValueError(f"{n} event rows with an unlisted word in {c}: look at them, then extend schema.py")
    for c in ("client", "amount", "team", "score1", "score2"):
        out[c] = pd.to_numeric(out[c], errors="coerce").astype("Int32")
    return out


def write(df: pd.DataFrame, f: Path) -> None:
    """a fresh table without pandas metadata, so no old dictionary or index travels along"""
    cols = {}
    for c in df.columns:
        v = df[c]
        if v.dtype == object or isinstance(v.dtype, (pd.StringDtype, pd.CategoricalDtype)):
            cols[c] = pa.array([None if pd.isna(x) else str(x) for x in v], pa.string())
        else:
            cols[c] = pa.array(v)
    f.parent.mkdir(parents=True, exist_ok=True)
    pq.write_table(pa.table(cols), f, compression="zstd", compression_level=9)
