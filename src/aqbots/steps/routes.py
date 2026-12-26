"""Step "route": which of a map's opening lanes each player takes from each starting spot (<map>.lanep in bot_route_dir).

A map's .lanes file (aqbots maps lanes) has the starting spots and the ways people leave them: where they are every second from 3 s before the round to
8 s into it. A player's round counts for the lane nearest to their path, at the spot nearest to their team's start.
Row: player, spot, lane, rounds. The game mixes them with everybody's shares itself.
The folder's persona.tsv has how a player travels while no enemy sees them or is seen: the middle of their speed, and of the frames over 150 units a
second the share looking sideways and backwards; then the frames behind it.
"""
from pathlib import Path

import numpy as np
import pandas as pd

COLUMNS = ["game", "round", "client", "round_t", "player", "team", "x", "y", "z"]
SECONDS = np.arange(-3, 9)
NEAR = 384.0      # a team further than this from every spot counts nowhere; height counts double


def read_lanes(f: Path) -> list[tuple[np.ndarray, np.ndarray]]:
    """per spot: where it is, and its lanes' ways (lane x second x 2)"""
    spots, skip = [], 5
    for x in f.read_text().splitlines():
        t = x.split()
        if t == ["AQLANES", "1"]:
            skip = 3      # older files say less about a lane before its way
        elif t[:1] == ["spot"]:
            spots.append((np.array(t[1:4], float), []))
        elif t[:1] == ["lane"]:
            spots[-1][1].append(np.array(t[skip:], float).reshape(-1, 3)[:, :2])
    return [(at, np.stack(ways)) for at, ways in spots]


def rounds(d: pd.DataFrame, spots) -> pd.DataFrame:
    """one game's frames -> one row per player, spot and lane, with the rounds"""
    d = d[d.team.isin((1, 2))].assign(t=lambda q: q.round_t.astype(float).round(1))
    key = ["round", "team", "client"]
    start = d[d.t <= -3.5].sort_values("t", kind="stable").groupby(key)[["x", "y", "z"]].first().astype(float)
    at = d[d.t.isin(SECONDS)]
    way = at.pivot_table(index=key, columns="t", values=["x", "y"], aggfunc="last").reindex(columns=pd.MultiIndex.from_product([("x", "y"), SECONDS.astype(float)])).dropna()
    way = way[way.index.isin(start.index)]
    names, rows = at.groupby(key).player.last(), []
    for k, q in way.groupby(level=["round", "team"]):
        if len(q) < 3 or not spots:
            continue
        middle = start.loc[q.index].to_numpy().mean(axis=0)
        away = [((middle - s) * (1, 1, 2)) @ ((middle - s) * (1, 1, 2)) for s, _ in spots]
        s = int(np.argmin(away))
        if away[s] < NEAR ** 2 and spots[s][1].shape[1] == len(SECONDS):
            p = q.to_numpy(float).reshape(len(q), 2, -1).transpose(0, 2, 1)
            lane = np.hypot(*np.moveaxis(p[:, None] - spots[s][1][None], -1, 0)).mean(axis=2).argmin(axis=1)
            rows += zip(names.loc[q.index], [s] * len(q), lane)
    return pd.DataFrame(rows, columns=["player", "spot", "lane"]).groupby(["player", "spot", "lane"]).size().rename("rounds").reset_index()


def route(c: pd.DataFrame, players) -> list[str]:
    g = c[c.player.isin(players)].groupby(["player", "spot", "lane"]).rounds.sum()
    return [f"{p} {s} {n} {k}" for (p, s, n), k in g.items()]


ALONE = ["game", "round_t", "player", "team", "speed", "vx", "vy", "yaw", "enemy_vis_n", "seen_by_n"]
TRAVELS = [*(f"at{i}" for i in range(50)), "moving", "sideways", "backwards"]      # frames per 10 units of speed


def travels(d: pd.DataFrame) -> pd.DataFrame:
    """one game's frames -> frames alone per player and speed"""
    d = d[d.team.isin((1, 2)) & (d.round_t >= 0) & ~(d.enemy_vis_n.fillna(0) > 0) & ~(d.seen_by_n.fillna(0) > 0) & np.isfinite(d.speed.astype(float))]
    speed, who, names = d.speed.to_numpy(float), *pd.factorize(d.player.astype(str))
    off = np.abs((d.yaw.to_numpy(float) - np.degrees(np.arctan2(d.vy.to_numpy(float), d.vx.to_numpy(float))) + 180) % 360 - 180)
    out, fast = np.zeros((len(names), len(TRAVELS)), int), speed > 150
    np.add.at(out, (who, np.clip((speed / 10).astype(int), 0, 49)), 1)
    for k, m in enumerate((fast, fast & (off >= 45) & (off <= 135), fast & (off > 135)), 50):
        out[:, k] = np.bincount(who[m], minlength=len(names))
    return pd.DataFrame(out, columns=TRAVELS).assign(player=np.asarray(names, object))


def travel(c: pd.DataFrame, players) -> list[str]:
    g, rows = c.groupby("player")[TRAVELS].sum(), []
    for p in players:
        n = g.loc[p, TRAVELS[:50]].sum() if p in g.index else 0
        if n >= 600:
            x, moving = g.loc[p], max(g.loc[p, "moving"], 1)
            rows.append(f"{p} {(np.searchsorted(x.iloc[:50].cumsum(), n / 2) + 0.5) * 10:.0f} {x.sideways / moving:.4f} {x.backwards / moving:.4f} {n}")
    return rows
