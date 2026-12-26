"""Step "fstep": how a player's view moves while firing at somebody in sight.

A burst is a stretch of frames in which the view turns more than 6 degrees a frame (a tenth of a second) to the same side. Counted when an enemy
is in sight and the player fired within the last second. Row: id, bursts a minute, share that last one frame, shares that start 5-15 and 15-45
degrees off the nearest enemy in sight. Rates are pulled to everybody's with two minutes, shares with 50 bursts.
"""
import numpy as np
import pandas as pd

COLUMNS = ["game", "round", "client", "frame", "round_t", "player", "team", "health", "yaw", "enemy_vis_n", "fired", "vis_enemy_off"]
COUNTS = ["minutes", "bursts", "one", "off5", "off15"]
TURN, MEMORY, LEAST_MINUTES, PRIOR_MINUTES, PRIOR_BURSTS = 6.0, 10, 3.0, 2.0, 50.0


def counts(d: pd.DataFrame) -> pd.DataFrame:
    """one game's frames of the wanted players -> their counts"""
    d = d.sort_values(["round", "client", "frame"], kind="stable")
    n = len(d)
    if not n:
        return pd.DataFrame(columns=["player", *COUNTS])
    num = {c: d[c].to_numpy(float) for c in ("round", "client", "frame", "round_t", "team", "health", "yaw", "enemy_vis_n", "fired", "vis_enemy_off")}
    follows = np.zeros(n, bool)
    follows[1:] = (np.diff(num["round"]) == 0) & (np.diff(num["client"]) == 0) & (np.diff(num["frame"]) == 1)
    ok = (np.nan_to_num(num["health"]) > 0) & (num["round_t"] >= 0.3) & np.isin(num["team"], (1, 2)) & np.isfinite(num["yaw"])
    at = np.arange(n)
    life = np.maximum.accumulate(np.where(follows, 0, at))      # first row of this unbroken stretch
    shot = np.maximum.accumulate(np.where(np.nan_to_num(num["fired"]) > 0, at, -10**9))
    busy = ok & (np.nan_to_num(num["enemy_vis_n"]) > 0) & (shot >= life) & (at - shot <= MEMORY)
    turn = np.zeros(n)
    turn[1:] = np.where(follows[1:], (np.diff(num["yaw"]) + 180) % 360 - 180, 0)
    start, length = [], []
    for side in (1, -1):
        edge = np.diff(np.r_[0, (np.nan_to_num(turn * side) > TURN) & ok & follows, 0].astype(np.int8))
        start.append(np.flatnonzero(edge == 1))
        length.append(np.flatnonzero(edge == -1) - start[-1])
    start, length = np.concatenate(start), np.concatenate(length)
    start, length = start[busy[start]], length[busy[start]]
    off = np.abs(num["vis_enemy_off"])[np.maximum(start - 1, 0)]      # where the burst came from
    player = d.player.to_numpy(object)
    a = pd.DataFrame(dict(player=player[busy], minutes=1 / 600))
    b = pd.DataFrame(dict(player=player[start], bursts=1, one=length == 1, off5=(off >= 5) & (off < 15), off15=(off >= 15) & (off < 45)))
    return pd.concat([a, b]).fillna(0).groupby("player")[COUNTS].sum().reset_index()


def fstep(c: pd.DataFrame, players) -> list[str]:
    g = c.groupby("player")[COUNTS].sum()
    g = g[g.minutes > LEAST_MINUTES].astype(float)
    all_ = g.sum()
    pool = all_.bursts / all_.minutes
    out = ["fstep 2 4", f"pool {pool:.2f} " + " ".join(f"{all_[k] / all_.bursts:.4f}" for k in COUNTS[2:])]
    for p in players:
        if p in g.index:
            x = g.loc[p]
            rate = (x.bursts + PRIOR_MINUTES * pool) / (x.minutes + PRIOR_MINUTES)
            out.append(f"p {p} {rate:.2f} " + " ".join(f"{(x[k] + PRIOR_BURSTS * all_[k] / all_.bursts) / (x.bursts + PRIOR_BURSTS):.4f}" for k in COUNTS[2:]))
    return out
