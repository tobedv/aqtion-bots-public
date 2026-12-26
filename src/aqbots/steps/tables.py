"""aqbots tables: people's frames -> tables the bots read, one match in memory at a time. With a bots' folder it compares each with the file there."""
import time
from pathlib import Path

import numpy as np
import pandas as pd
import pyarrow.parquet as pq

from aqbots.steps import aim, bandages, habits, looks, personal, pistol, places, pushes, reloads, routes, shot_tails, turn_bursts, view

# table -> its file, the columns it needs, what is counted per match, and whether only players who get a row are counted
STEPS = {
    "ktail": ("ktail-k2m12.tsv", shot_tails.COLUMNS, shot_tails.runs, False),
    "ltail": ("ltail-k2m19.tsv", shot_tails.COLUMNS, shot_tails.runs, False),
    "place": ("place-g8.tsv", places.COLUMNS, places.cells, True),
    "fstep": ("fstep-2.tsv", turn_bursts.COLUMNS, turn_bursts.counts, True),
    "weap": ("weap-a30.tsv", pistol.COLUMNS, pistol.pauses, False),
    "aimh": ("aimh-k3.tsv", aim.COLUMNS, aim.turns, False),
    "look": ("lk-k30.tsv", looks.COLUMNS, looks.looks, True),
    "pers": ("pers-k20.tsv", personal.COLUMNS, personal.timing, False),
    "habu": ("habu-k1.5.tsv", habits.COLUMNS, habits.habits, False),
    "cv": ("cv-k30r.tsv", view.COLUMNS, view.view, False),
    "cx": ("cx-k25.tsv", reloads.COLUMNS, reloads.reloads, False),
    "react": ("react-persona.tsv", pushes.COLUMNS, pushes.pushes, False),
    "band": ("band.tsv", bandages.COLUMNS, bandages.bandages, False),
    "route": ("route-data-pooled", routes.COLUMNS, routes.rounds, False),      # a folder, one file a map
    "travel": ("route-data-pooled/persona.tsv", routes.ALONE, routes.travels, False),
}
ALSO = {"pers": ("react",)}      # tables made from another one's counts too
WITH_EVENTS = {pushes.pushes: pushes.EVENTS}      # these get the match's events of those kinds as well
WITH_LANES = (routes.rounds,)      # and these the map's lanes
SINCE = {pistol.pauses: pistol.FROM_MONTH, personal.timing: personal.FROM_MONTH}      # these count only matches from that month on
FILES = {k: v[0] for k, v in STEPS.items()}
WITH_OLD = ("weap", "aimh", "habu", "cv", "cx")      # some of their rows come from bot matches or other recordings
WITH_BOT_ROW = ("weap", "aimh", "cv")      # their first row says what the bots do without the table
WITH_STRENGTH = ("pers", "cv")
TAKEN_OVER = {"habu": ("duck",), "cx": ("glance", "trail", "ahead", "fast")}      # lines copied from the older file: no use comparing them
OWN_FROM = 40      # matches a player needs before a bot gets an own row


def roster(bots: Path) -> list[str]:
    return [x.split()[0] for x in (bots / "roster.txt").read_text().splitlines() if x.strip() and x[0] != "#"]


def people(home: Path, own_from: int) -> list[str]:
    """without a bots' folder everybody with enough matches gets a row"""
    d = pd.read_parquet(home / "players.parquet")
    return sorted(d.player[d.games >= own_from])


def older(bots: Path | None, name: str) -> Path | None:
    """that table in the bots' folder: the newest version's, or the one in common"""
    found = sorted((bots / "tables").glob(f"*/{name}"), key=lambda f: [int(x) for x in f.parent.name.split(".") if x.isdigit()]) if bots else []
    return found[-1] if found else None


def bot_row(name: str, c: pd.DataFrame) -> list[str]:
    """without a bots' folder everybody in the data stands in for the bots: enough to see the step run, not for the game"""
    if name == "weap":
        share = c.long.sum() / max(c.pauses.sum(), 1)
        return [f"* pis {share:.4f} {share:.4f}"]
    return aim.aimh(c.assign(player="_bot"), ["_bot"], []) if name == "aimh" else view.cv(c.assign(player="_bot"), ["_bot"], {}, [])


def strengths(home: Path) -> dict | None:
    """player -> low, mid or high; None if the data has no such column"""
    who = pd.read_parquet(home / "players.parquet") if (home / "players.parquet").exists() else pd.DataFrame()
    if "strength" not in who:
        return None
    who = who[who.strength.notna()]
    return dict(zip(who.player, who.strength))


def match_events(home: Path, m: str, kinds: list[str]) -> dict:
    """match -> its events of those kinds"""
    if not kinds:
        return {}
    d = pd.read_parquet(home / "events" / f"{m}.parquet", columns=["game", "round", "frame", "kind", "client", "other", "amount"], filters=[("kind", "in", kinds)])
    return dict(list(d.groupby("game", observed=True)))


def read(home: Path, bots: list[str], want: list[str], say=print, lanes: Path | None = None):
    """every match once -> what each step counted ({step: {map: rows}}), and how many matches each player has"""
    want = list(dict.fromkeys([*want, *(x for w in want for x in ALSO.get(w, ()))]))
    steps = {STEPS[w][2]: STEPS[w][3] for w in want}
    kinds = sorted({k for s in steps for k in WITH_EVENTS.get(s, ())})
    columns = list(dict.fromkeys(["game", "player", *(c for w in want for c in STEPS[w][1])]))
    found, games, start = {f: {} for f in steps}, {}, time.time()
    for m, q in pd.read_parquet(home / "games.parquet").groupby("map"):
        f, month, part = pq.ParquetFile(home / "frames" / f"{m}.parquet"), dict(zip(q.game, q.month)), {k: [] for k in steps}
        events = match_events(home, m, kinds)
        spots = routes.read_lanes(lanes / f"{m}.lanes") if any(s in WITH_LANES for s in steps) else None
        for i in range(f.num_row_groups):
            for g, d in f.read_row_group(i, columns=columns).to_pandas().groupby("game", observed=True):
                if g not in month:
                    continue
                d["player"] = d.player.str.split("~").str[0]      # ~1: the same person a second time in this match
                for p in d.player.dropna().unique():
                    games[p] = games.get(p, 0) + 1
                for step, only_bots in steps.items():
                    if step in SINCE and not (isinstance(month[g], str) and month[g] >= SINCE[step]):
                        continue
                    if step in WITH_EVENTS:
                        if g not in events:
                            continue
                        x = step(d, events[g])
                    elif step in WITH_LANES:
                        x = step(d, spots)
                    else:
                        x = step(d[d.player.isin(bots)] if only_bots else d)
                    if len(x):
                        part[step].append(x)
        for step, x in part.items():
            if x:
                found[step][m] = pd.concat(x, ignore_index=True)
        say(f"{m}: {len(month)} matches read, {time.time() - start:.0f} s", flush=True)
    return found, games


def compare(new: list[str], old: Path) -> str:
    """how close to the older file, over the players in both: one figure a column, for cell:value rows one over all cells"""
    def values(lines):
        """(player, name of the line or map, column or cell) -> number"""
        out = {}
        for x in lines:
            t = x.split()[1:] if x.startswith("p ") else x.split()
            if t and t[0][0] == "p" and t[0][1:].isdigit():
                word = t[1] if t[1][0] not in "-.0123456789" else ""
                for j, v in enumerate(t[2 if word else 1:]):
                    k, _, n = v.rpartition(":")
                    out[t[0], word, k or j + 1] = float(n)
        return out
    a, b = values(new), values(old.read_text().splitlines())
    both = sorted(a.keys() & b.keys(), key=str)
    text = f"{len({k[0] for k in both})} players also in the older file ({len({k[0] for k in b})})"
    found = {}
    groups = {}
    for k in both:
        groups.setdefault(None if isinstance(k[2], str) else f"{k[1]} {k[2]}".strip(), []).append(k)
    for j, keys in groups.items():
        x, y = (np.array([t[k] for k in keys]) for t in (a, b))
        if len(x) > 2 and x.std() and y.std():
            found[j] = np.corrcoef(x, y)[0, 1], np.median(np.abs(x - y))
    if len(found) > 6:
        r = sorted((v[0], str(j)) for j, v in found.items())
        return text + f"; {len(r)} columns: r {np.median([v[0] for v in r]):.3f} in the middle, lowest {r[0][0]:.3f} (column {r[0][1]})"
    return text + "".join(f"; {'all cells' if j is None else f'column {j}'}: r {r:.3f}, median difference {d:.4f}" for j, (r, d) in found.items())


def make(want: list[str], home: Path, bots: Path | None, out: Path, say=print, lanes: Path | None = None, own_from: int | None = None) -> None:
    """bots: a folder laid out as docs/DATA.md says; without it the tables that take rows from there are left out"""
    own_from = OWN_FROM if own_from is None else own_from
    strength = strengths(home)
    if strength is None and (w := [w for w in want if w in WITH_STRENGTH]):
        say(f"{' and '.join(w)}: no column strength in players.parquet, everybody counts as mid")
        strength = {}
    if not bots and (w := [w for w in want if w in WITH_BOT_ROW]):
        say(f"{', '.join(w)}: the row that says what the bots do without the table is everybody's in this data: good to see the step run, not for the game (--bots)")
    lanes = lanes or (bots / "maps" / "model" if bots else None)
    if "route" in want and (lanes is None or not lanes.is_dir()):
        say("route left out: it needs the maps' lanes first, uv run --extra train aqbots maps lanes")
        want = [w for w in want if w != "route"]
        if not want:
            return
    players = roster(bots) if bots else people(home, own_from)
    found, games = read(home, players, want, say, lanes)
    own = [p for p in players if games.get(p, 0) >= own_from]
    say(f"{len(own)} players with {own_from}+ matches; only those get a row")
    if not own:
        return
    out.mkdir(parents=True, exist_ok=True)
    for name in want:
        shipped = older(bots, FILES[name])
        x = found[STEPS[name][2]]
        if bots and name in WITH_BOT_ROW and not shipped:
            raise FileNotFoundError(f"{name} takes a row from {FILES[name]}, which isn't in {bots}/tables")
        if not x:
            say(f"{name}: nothing to count in this data")
            continue
        if name == "route":
            (out / FILES[name]).mkdir(exist_ok=True)
            n = {m: routes.route(c, own) for m, c in x.items()}
            for m, rows in n.items():
                (out / FILES[name] / f"{m}.lanep").write_text("\n".join(rows) + "\n")
            old = sum(int(r.split()[3]) for m in n if shipped and (shipped / f"{m}.lanep").exists() for r in (shipped / f"{m}.lanep").read_text().splitlines() if r[:1] != "#")
            say(f"route: {len(n)} maps -> {out / FILES[name]}\n  {sum(int(r.split()[3]) for rows in n.values() for r in rows)} rounds" + (f", {old} in the older files of these maps" if old else ""))
            continue
        everything = pd.concat(x.values(), ignore_index=True)
        old = (shipped.read_text().splitlines() if shipped else bot_row(name, everything) if name in WITH_BOT_ROW else []) if name in WITH_OLD else []
        if name == "place":
            rows = [r for m in sorted(x) for r in places.place(places.some(x[m]), m) if r.split()[0] in own]
        elif name == "fstep":
            rows = turn_bursts.fstep(everything, own)
        elif name == "look":
            rows = looks.look(everything, own)
        elif name == "weap":
            rows = pistol.weap(everything, own, old)
        elif name == "aimh":
            rows = aim.aimh(everything, own, old)
        elif name == "habu":
            rows = habits.habu(everything, own, old)
        elif name == "cx":
            rows = reloads.cx(everything, own, old)
        elif name == "cv":
            rows = view.cv(everything, own, strength, old)
        elif name == "pers":
            pushed = found[pushes.pushes]
            rows = personal.pers(everything, own, strength, pushes.push_lines(pd.concat(pushed.values(), ignore_index=True), own) if pushed else {})
        elif name == "react":
            rows = pushes.react(everything, own)
        elif name == "band":
            rows = bandages.band(everything, own)
        elif name == "travel":
            rows = routes.travel(everything, own)
        else:
            rows = shot_tails.lines(getattr(shot_tails, name)(everything, own))
        if not rows or any(v.rpartition(":")[2] in ("nan", "inf", "-inf") for x in rows for v in x.split()):      # nan: a strength group without anybody
            say(f"{name}: too few matches for a row, no file written")
            continue
        counted = [x for x in rows if not set(TAKEN_OVER.get(name, ())) & set(x.split()[1:3])]
        (out / FILES[name]).parent.mkdir(exist_ok=True)
        (out / FILES[name]).write_text("\n".join(rows) + "\n")
        say(f"{name}: {len(rows)} rows -> {out / FILES[name]}" + (f"\n  {compare(counted, shipped)}" if shipped else ""))
