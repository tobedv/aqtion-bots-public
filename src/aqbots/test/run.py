"""Plays written matches, several at once, and collects two tables: out/<run>/matches.parquet and bots.parquet. Run it again after a stop: finished matches stay."""
import json
import queue
import shutil
import threading
from pathlib import Path

import pandas as pd

from aqbots.test import count, lineups, match, versions


def plan(out: Path, bots: Path | None, a: str, b: str, maps: list[str], reps: int, seed: int, modes: list[str], written: Path | None, minutes: float, changes: list[str] | None = None) -> list[dict]:
    """draws or reads the line-ups and writes plan.json; a run that exists goes on with its own plan"""
    f = out / "plan.json"
    if f.exists():
        p = json.loads(f.read_text())
        if (p["a"], p["b"], p["minutes"], p.get("set", [])) != (a, b, minutes, changes or []):
            raise ValueError(f"{out} holds another run ({p['a']} and {title(p['b'], p.get('set', []))}, {p['minutes']} minutes): use another --run")
        return p["matches"]
    if written:
        lu = [x for x in lineups.read(written) if x["map"] in maps]
    elif bots is None:
        lu = [dict(rep=r, map=m, t1=[], t2=[]) for r in range(reps) for m in maps]
    else:
        skill = {k: float(v.split()[2]) for k, v in versions.roster(bots).items()}
        lu = lineups.draw(skill, maps, reps, seed)
    ms = [m for mode in modes for m in lineups.matches(lu, mode, versions.OLD)]
    order = {x["pair"]: i for i, x in enumerate(ms)}
    ms.sort(key=lambda m: (order[m["pair"]], m["id"]))      # both halves of a pair play next to each other
    out.mkdir(parents=True, exist_ok=True)
    f.write_text(json.dumps(dict(a=a, b=b, minutes=minutes, seed=seed, set=changes or [], matches=ms), indent=1) + "\n")
    return ms


def title(b: str, changes: list[str]) -> str:
    return " ".join([b, *(["with", *changes] if changes else [])])


def settings_for(bots: Path | None, out: Path, a: str, b: str, modes: list[str], changes: list[str] | None = None) -> dict[str, dict[str, str]]:
    """by line: A and B, and "both" for a head to head"""
    s = {"A": versions.load(bots, a), "B": versions.switched(versions.load(bots, b), changes or [])}
    if "h2h" in modes:
        s["both"] = versions.merge(bots, b, a, out / "both")
    return s


def play_all(ms: list[dict], out: Path, engine: Path, game: Path, bots: Path | None, settings: dict, minutes: float, at_once: int, keep: bool) -> None:
    def say(x):
        print(x, flush=True)

    todo: queue.Queue = queue.Queue()
    for m in ms:
        if not (out / "matches" / m["id"] / "counts.json").exists():
            todo.put(m)
    n, done, lock = todo.qsize(), [0], threading.Lock()
    say(f"{n} of {len(ms)} matches to play, {at_once} at once, {minutes:g} minutes each: about {n / at_once * (minutes + 0.7) / 60:.1f} hours")

    def worker(slot: int):
        while True:
            try:
                m = todo.get_nowait()
            except queue.Empty:
                return
            for attempt in (1, 2):
                try:
                    match.play(m, slot, out / "work", engine, game, bots, settings["both" if m["mode"] == "h2h" else m["line"]], minutes, keep)
                    d = out / "work" / "matches" / m["id"]
                    rows, r = count.match(d)
                except Exception as ex:      # one broken match must not stop the others
                    d, rows, r = None, [], dict(match=m["id"], pair=m["pair"], map=m["map"], line=m["line"], mode=m["mode"], node="here", counts=False, why=f"{type(ex).__name__}: {ex}", rounds=0, speed=0.0)
                if r["counts"]:
                    break
                if attempt == 1:
                    say(f"{m['id']}: once more, {r['why']}")
            to = out / "matches" / m["id"]
            to.mkdir(parents=True, exist_ok=True)
            if d and d.exists():
                for f in d.iterdir():
                    if keep or f.name in ("console.log", "match.json"):
                        shutil.move(f, to / f.name)
                shutil.rmtree(d)
            (to / "counts.json").write_text(json.dumps(dict(match=r, bots=rows)))
            with lock:
                done[0] += 1
                say(f"{done[0]}/{n} {m['id']}: {r.get('rounds', 0)} rounds" + ("" if r["counts"] else f"  DOESN'T COUNT, {r['why']}"))

    ts = [threading.Thread(target=worker, args=(i + 1,), daemon=True) for i in range(at_once)]
    for t in ts:
        t.start()
    for t in ts:
        t.join()


def table(records: list[dict]) -> tuple[pd.DataFrame, pd.DataFrame]:
    ms, bots = [], []
    for x in records:
        r = x["match"]
        ms.append({k: r.get(k) for k in "match mode line pair map node counts speed rounds why".split()})
        for q in x["bots"]:
            old = q["player"].endswith(versions.OLD)
            bots.append(q | dict(player=q["player"].removesuffix(versions.OLD), new=r["mode"] == "h2h" and not old, team=int(q["team"])))
    m = pd.DataFrame(ms)
    m["counts"] = m.counts.astype(bool)
    return m, pd.DataFrame(bots, columns=["match", "player", "team", "new", *count.BOT_COLUMNS[3:]])


def collect(out: Path) -> tuple[pd.DataFrame, pd.DataFrame]:
    order = {m["id"]: i for i, m in enumerate(json.loads((out / "plan.json").read_text())["matches"])}
    rec = [json.loads(f.read_text()) for f in (out / "matches").glob("*/counts.json")]
    if not rec:
        raise ValueError(f"no finished match in {out}")
    m, b = table(sorted(rec, key=lambda x: order[x["match"]["match"]]))
    m.to_parquet(out / "matches.parquet")
    b.to_parquet(out / "bots.parquet")
    return m, b
