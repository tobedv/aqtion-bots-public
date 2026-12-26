"""aqbots train: people's frames -> the learned models of the bots' legs and view: "mover", "vhead" and the network "view"; "adv", how much each goes forward;
and "maps", the networks per map.

Every match is read once. For mover and vhead ROWS rows of each player are drawn, spread evenly over all their matches, so nobody's best day decides.
The network needs whole stretches of play: it learns from MATCHES of each player's matches, drawn at random, and is checked on HELD more.
"""
import importlib
import time
import zlib
from pathlib import Path

import numpy as np
import pandas as pd
import pyarrow.parquet as pq

from aqbots.steps import move_model, view_model
from aqbots.steps.tables import OWN_FROM, compare, older, people, roster

FILES = {"mover": "mover-1.tsv", "vhead": "vhead-2.tsv", "view": "lp-n1.txt"}
MODELS = (*FILES, "adv", "maps")
MODULES = {"mover": "move_model", "vhead": "view_model", "view": "view_net", "maps": "map_net"}      # the last two need torch, so only when asked for
ROWS = 60_000
MATCHES, HELD = 60, 2


def module(name: str):
    return importlib.import_module("aqbots.steps." + MODULES[name])


def lot(game: str, player: str) -> float:
    """0-1, always the same for a player in a match"""
    return zlib.crc32(f"{game} {player}".encode()) / 2 ** 32


def stretches(d: pd.DataFrame, games: dict[str, int]) -> pd.DataFrame:
    """what the network sees in one match, for the players whose lot it is (a quarter more than needed)"""
    g = str(d.game.iloc[0])
    lots = {p: v for p in d.player.unique() if p in games and (v := lot(g, p)) < 1.25 * (MATCHES + HELD) / games[p]}
    if not lots:
        return pd.DataFrame()
    x = module("view").context(d, lots)
    f = x.select_dtypes("number").columns.drop("run")
    return x.astype(dict.fromkeys(f, np.float32)).assign(game=g, lot=x.player.map(lots))


def draw(x: pd.DataFrame, share: dict[str, int], seed: int) -> pd.DataFrame:
    """up to share[player] rows of each player, at random but the same every time"""
    order = np.random.default_rng(seed).permutation(len(x))
    place = pd.Series(np.zeros(len(x))).groupby(x.player.to_numpy()[order]).cumcount()
    return x.iloc[np.sort(order[place.to_numpy() < x.player.map(share).to_numpy()[order]])]


def read(home: Path, games: dict[str, int], want: list[str], say=print) -> dict[str, list]:
    """per model: the drawn rows, and what else it counts per match"""
    share = {p: int(np.ceil(1.25 * ROWS / n)) for p, n in games.items()}      # a quarter more, as some matches are too short for their share
    columns, start = list(dict.fromkeys(c for w in want for c in module(w).COLUMNS)), time.time()
    got = {w: [[], [], []] for w in want}
    for m, q in pd.read_parquet(home / "games.parquet").groupby("map"):
        f, known = pq.ParquetFile(home / "frames" / f"{m}.parquet"), set(q.game)
        for i in range(f.num_row_groups):
            for g, d in f.read_row_group(i, columns=columns).to_pandas().groupby("game", observed=True):
                d = d.assign(player=d.player.astype(str).str.split("~").str[0])
                if g not in known or not d.player.isin(games).any():
                    continue
                if "view" in want and len(x := stretches(d, games)):
                    got["view"][0].append(x)
                d = d[d.player.isin(games)]
                for w in want:
                    if w == "view":
                        continue
                    x, *more = view_model.coded(d) if w == "vhead" else (y := move_model.coded(d), move_model.shares(y) if len(y) else y)
                    if len(x):
                        for part, z in zip(got[w], (draw(x, share, zlib.crc32(str(g).encode())), *more)):
                            part.append(z)
        say(f"{m}: {len(known)} matches read, {time.time() - start:.0f} s", flush=True)
    return got


def learn_view(got: list, say=print) -> list[str]:
    vn = module("view")
    q = pd.concat([x[["player", "game", "lot"]].drop_duplicates() for x in got], ignore_index=True)
    q["place"] = q.groupby("player").lot.rank(method="first")
    q = q[q.groupby("player").place.transform("max") > HELD]
    place, players = q.set_index(["game", "player"]).place, sorted(q.player.unique())
    parts, turns = ([], []), 0
    while got:      # frees each match as it goes
        x = got.pop(0)
        x["run"] += turns
        turns = x.run.max() + 1
        k = pd.MultiIndex.from_frame(x[["game", "player"]]).map(place).to_numpy(float)
        for part, m in zip(parts, (k <= HELD, (k > HELD) & (k <= HELD + MATCHES))):
            if m.any():
                part.append(x[m].drop(columns=["game", "lot"]))
    if not all(parts):
        raise ValueError(f"too few matches for the network: a player needs more than {HELD}")
    held, rows = (vn.Rows(pd.concat(x, ignore_index=True), players) for x in parts)
    say(f"view: {rows.good.sum()} turns of {len(players)} players to learn from, {held.good.sum()} held back", flush=True)
    net = vn.learn(rows, held, len(players), say=say)
    sizes = vn.sizes(rows.side[rows.good], vn.SIDE), vn.sizes(rows.up[rows.good], vn.UP)
    return vn.lines(net, *sizes, vn.calibrate(net, held, *sizes, say=say), players)


def learn(name: str, got: list, say=print) -> list[str]:
    if name == "view":
        return learn_view(got[0], say)
    x = pd.concat(got[0], ignore_index=True)
    x = draw(x, dict.fromkeys(x.player.unique(), ROWS), 1)
    players = sorted(x.player.unique())
    if name == "mover":
        s = pd.concat(got[1], ignore_index=True)
        return move_model.lines(move_model.fit(x, players, say), move_model.between_matches(s, move_model.SHARES[1:]), players)
    sizes, s = (pd.concat(p, ignore_index=True) for p in got[1:])
    return view_model.lines(view_model.fit(x, players, say), view_model.lat_of(s), sizes, players)


def learn_adv(home: Path, bots: Path | None, out: Path, say=print, own_from: int = OWN_FROM) -> None:
    from aqbots.steps import advance
    z, shipped = advance.drive(advance.count(home, bots / "maps" / "model" if bots else out / "model", say), say, own_from), older(bots, "adv.tsv")
    if z.empty:
        return say(f"adv: too few players with {own_from}+ matches in this data, no file written")
    players = roster(bots) if bots else list(z.index)
    rows = advance.lines(z, players, shipped.read_text().splitlines() if shipped else [])
    out.mkdir(parents=True, exist_ok=True)
    (out / "adv.tsv").write_text("\n".join(rows) + "\n")
    say(f"adv: {len(rows)} rows, {len(z.index.intersection(players))} of them learned here -> {out / 'adv.tsv'}" + (f"\n  {compare([x.rpartition(' ')[0] for x in rows if x.split()[0] in z], shipped)}" if shipped else ""))


def make(want: list[str], home: Path, bots: Path | None, out: Path, say=print, zones: Path | None = None, own_from: int = OWN_FROM) -> None:
    if "maps" in want:
        module("maps").make(home, bots, out, say=say, zones=zones)
        want = [w for w in want if w != "maps"]
    if "adv" in want:
        learn_adv(home, bots, out, say, own_from)
        want = [w for w in want if w != "adv"]
    if not want:
        return
    known = pd.read_parquet(home / "players.parquet").set_index("player").games
    games = {p: int(known[p]) for p in (roster(bots) if bots else people(home, own_from)) if known.get(p, 0) >= own_from}
    say(f"{len(games)} players have {own_from}+ matches in this data; only those are learned")
    if not games:
        return
    got = read(home, games, want, say)
    out.mkdir(parents=True, exist_ok=True)
    for name in want:
        if not got[name][0]:
            say(f"{name}: nothing to learn from in this data")
            continue
        rows, shipped = learn(name, got[name], say), older(bots, FILES[name])
        (out / FILES[name]).write_text("\n".join(rows) + "\n")
        # a network's numbers mean nothing next to another's; its lines above say how good it is
        say(f"{name}: -> {out / FILES[name]}" + (f"\n  {compare([x for x in rows if x[:2] == 'p '], shipped)}" if shipped and name != "view" else ""))
