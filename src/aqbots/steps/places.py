"""Step "place": where a player spends the round, against where the others do, per map and cell of 256 x 256 x 192 units.

Row: id, map, then cell:value, the value being the log of the player's share of time over the shared one. The shared one is the mean of the
players' own shares, everyone counting the same. A player's share is pulled towards it with the weight of eight of their own games.
"""
import numpy as np
import pandas as pd

COLUMNS = ["game", "player", "round_t", "x", "y", "z"]
XY, Z = 256.0, 192.0
PRIOR_GAMES, MIN_GAMES, MAX_GAMES, LEAST_TIME, LEAST_VALUE, PER_ROW = 8.0, 3, 80, 1e-5, 0.05, 300


def cells(d: pd.DataFrame) -> pd.DataFrame:
    """one game's frames -> rows per player and cell"""
    d = d[(d.round_t >= 0) & np.isfinite(d.x) & np.isfinite(d.y) & np.isfinite(d.z) & d.player.notna()]
    x, y, z = (np.floor(d[c].astype(float) / s).astype(np.int64) + 64 for c, s in (("x", XY), ("y", XY), ("z", Z)))
    return pd.DataFrame(dict(player=d.player.astype(str), game=d.game.astype(str), cell=(x * 128 + y) * 128 + z, n=1)).groupby(["player", "game", "cell"]).n.sum().reset_index()


def some(c: pd.DataFrame) -> pd.DataFrame:
    """at most MAX_GAMES a player: those with the smallest ids, and the ids are random"""
    g = c[["player", "game"]].drop_duplicates().sort_values("game")
    g = g[g.groupby("player").cumcount() < MAX_GAMES]
    return c.merge(g, on=["player", "game"])


def place(c: pd.DataFrame, map_name: str) -> list[str]:
    """one map's cells of the players who are bots -> the table's rows"""
    a = c.pivot_table(index="player", columns="cell", values="n", aggfunc="sum", fill_value=0).sort_index().sort_index(axis=1)
    games, time = c.groupby("player").game.nunique().reindex(a.index), a.sum(axis=1)
    if (games >= MIN_GAMES).sum() < 5:
        return []
    shared = a.div(time, axis=0)[games >= MIN_GAMES].mean(axis=0).to_numpy()
    out = []
    for p in a.index:
        w = PRIOR_GAMES * time[p] / games[p]
        with np.errstate(divide="ignore"):
            v = np.log((a.loc[p].to_numpy() + w * shared) / (time[p] + w) / np.maximum(shared, 1e-12))
        use = (shared >= LEAST_TIME) & (np.abs(v) >= LEAST_VALUE)
        pairs = [f"{k}:{x:.3f}" for k, x in zip(a.columns[use], v[use])]
        out += [f"{p} {map_name} {' '.join(pairs[i:i + PER_ROW])}" for i in range(0, len(pairs), PER_ROW)]
    return out
