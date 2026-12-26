"""What a match's files say: one row per bot (rounds, wins, kills, deaths, minutes alive, stuck, falls) and whether the match counts."""
import csv
import gzip
import json
import re
from pathlib import Path

csv.field_size_limit(10**8)
STUCK, BOTFALL = re.compile(r"^(.*) STUCK #\d+ at \["), re.compile(r"^(.*) BOTFALL -?\d+ hp ")
FALL = re.compile(r"^(.+) (plummets to (his|her|its) death|was taught how to fly by .+)$")
BOT_COLUMNS = "match player team rounds wins kills deaths alive_min stuck botfall fall".split()


def same(a: str, b: str) -> bool:
    try:
        return abs(float(a) - float(b)) < 1e-6
    except ValueError:
        return a == b


def match(d: Path) -> tuple[list[dict], dict]:
    m = json.loads((d / "match.json").read_text())
    want, minutes = m.pop("want", {}), m.pop("minutes", None)
    m |= dict(speed=0.0, counts=False, why="")
    players, events = next(iter(d.glob("*.players.csv.gz")), None), next(iter(d.glob("*.events.csv.gz")), None)
    if not players or not events:
        log = (d / "console.log").read_text(encoding="latin1").splitlines() if (d / "console.log").exists() else []
        fatal = next((x for x in log if x.startswith("FATAL")), "")
        return [], m | dict(why="no recording" + (f" ({fatal})" if fatal else ""))
    team, alive, wins, rounds, last = {}, {}, {"1": 0, "2": 0}, 0, 0
    seen, rows_in = {}, {}
    with gzip.open(players, "rt") as f:
        for r in csv.DictReader(f):
            last = max(last, int(r["frame"]))
            if r["team"] not in ("1", "2"):
                continue
            n, q = r["name"], int(r["round"])
            c = seen.setdefault(q, {})
            c[n, r["team"]] = c.get((n, r["team"]), 0) + 1
            rows_in[q] = rows_in.get(q, 0) + 1
            team[n] = r["team"]
            try:
                alive[n] = alive.get(n, 0) + (r["pm_type"] == "0" and float(r["round_t"]) >= 0)
            except ValueError:
                pass
    kills, deaths = dict.fromkeys(team, 0), dict.fromkeys(team, 0)
    with gzip.open(events, "rt") as f:
        for r in csv.DictReader(f):
            if r["kind"] == "round_win" and r["text"] in wins:
                wins[r["text"]] += 1
            elif r["kind"] == "round_end":
                rounds += 1
            elif r["kind"] == "kill":
                p = r["text"].split("|")
                if len(p) > 1 and p[0] in team:
                    deaths[p[0]] += 1
                    if p[1] in team and team[p[1]] != team[p[0]]:
                        kills[p[1]] += 1
    # who stood where in each round; in duels the server can swap the two in the first frames, that is no team
    who = {q: {x for x, k in c.items() if k > 5 or not any(o[0] == x[0] and o[1] != x[1] and n > k for o, n in c.items())} for q, c in seen.items()}
    order = sorted(who)
    if len(order) > 1 and rows_in[order[-1]] < 400 and len(who[order[-1]]) < len(who[order[-2]]):
        order = order[:-1]      # a last round of a frame or two lists only some of the bots
    con = (d / "console.log").read_text(encoding="latin1")
    faults = {k: dict.fromkeys(team, 0) for k in ("stuck", "botfall", "fall")}
    for line in con.split("\n"):
        for k, e in (("stuck", STUCK), ("botfall", BOTFALL), ("fall", FALL)):
            g = e.match(line.rstrip())
            if g:
                x = g[1].strip()
                x = x if x in team else next((y for y in sorted(team, key=len, reverse=True) if x.endswith(y)), None)
                if x:
                    faults[k][x] += 1
    back = dict(re.findall(r'"(\w+)" is "([^"]*)"', con))
    wrong = sorted(k for k, v in want.items() if k not in back or not same(back[k], v))
    m["speed"] = round(last / (minutes * 600), 4) if minutes else 0.0
    m["rounds"] = rounds
    lineup = {(p, "1") for p in m["t1"]} | {(p, "2") for p in m["t2"]}
    swapped = {(p, "2" if t == "1" else "1") for p, t in lineup}
    why = []
    if m["ended"] != "ok" or "==== ShutdownGame" not in con:
        why.append(f"no clean end ({m['ended']})")
    if lineup and any(who[q] != lineup and not (len(lineup) == 2 and who[q] == swapped) for q in order):
        why.append("other bots or teams than written")
    if wrong:
        why.append("settings not taken: " + " ".join(wrong[:5]))
    if re.search(r"can't open|no persona" + (r"(?! lanes for)" if m.get("no_lanes") else "") + "|WRONG|MISSING|BROKEN", con) and lineup:
        why.append("the game missed a file")
    if minutes and minutes * 60 - last / 10 > max(0.01 * minutes * 60, 2):
        why.append(f"too slow ({m['speed']:.3f} of real time)")
    if not rounds:
        why.append("no round played")
    m |= dict(counts=not why, why="; ".join(why))
    bots = [dict(match=m["match"], player=n, team=t, rounds=rounds, wins=wins[t], kills=kills[n], deaths=deaths[n], alive_min=round(alive.get(n, 0) / 600, 3), **{k: faults[k][n] for k in faults}) for n, t in team.items()]
    return bots, m
