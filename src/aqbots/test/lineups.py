"""Written line-ups: which players meet on which map. Drawn once from a seed, then the same for every version, so a comparison is about the bots."""
import json
import re
import random
from pathlib import Path


def draw(skill: dict[str, float], maps: list[str], reps: int, seed: int) -> list[dict]:
    """five a side; each draw takes the players used least, and splits them so that the teams' mean skill is as close as possible"""
    from itertools import combinations
    rng, used, out = random.Random(seed), dict.fromkeys(sorted(skill), 0), []
    if len(skill) < 10:
        raise ValueError("ten players or more are needed")
    for rep in range(reps):
        for m in rng.sample(maps, len(maps)):
            ten = sorted(used, key=lambda k: (used[k], rng.random()))[:10]
            for k in ten:
                used[k] += 1
            total = sum(skill[k] for k in ten)
            t1 = min((c for c in combinations(ten, 5) if ten[0] in c), key=lambda c: abs(2 * sum(skill[k] for k in c) - total))
            a, b = list(t1), [k for k in ten if k not in t1]
            if rng.random() < 0.5:
                a, b = b, a
            out.append(dict(rep=rep, map=m, t1=a, t2=b))
    return out


def read(f: Path) -> list[dict]:
    out = json.loads(f.read_text())["matches"]
    if not all(re.fullmatch(r"p\d{4,5}", k) for x in out for k in x["t1"] + x["t2"]):
        raise ValueError(f"{f.name}: players are written as ids, p and four or five digits")
    return out


def matches(lineups: list[dict], mode: str, mark: str) -> list[dict]:
    """every line-up twice. mirror: once with each version. h2h: both versions on one server, each side once the new one"""
    out = []
    for x in lineups:
        pair = f"{x['rep']}|{x['map']}"
        base = dict(pair=pair, map=x["map"], mode=mode)
        if mode == "mirror":
            for line in "AB":
                out.append(base | dict(id=f"m{line}-{x['rep']}-{x['map']}", line=line, t1=x["t1"], t2=x["t2"]))
        else:
            for line, side in (("B1", 1), ("B2", 2)):
                old = lambda t, n: t if n == side else [k + mark for k in t]  # noqa: E731
                out.append(base | dict(id=f"h{line}-{x['rep']}-{x['map']}", line=line, new_side=side, t1=old(x["t1"], 1), t2=old(x["t2"], 2)))
    return out
