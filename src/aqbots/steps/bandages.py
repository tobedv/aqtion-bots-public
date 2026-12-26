"""Step "band": does a player stand still or keep running while bandaging, with no enemy in sight.

Row: the share of bandages spent standing, and the share at full speed. A player's shares are pulled to everybody's with 20 and 60 bandages, then
scaled so that the average player gets the bots' 0.22 and 0.49. Only rounds that start five against five, without a match's last round.
"""
import numpy as np
import pandas as pd

COLUMNS = ["game", "round", "client", "frame", "round_t", "player", "team", "x", "y", "gun", "weaponstate", "enemy_vis_n", "hits", "dies"]
COUNTS = ["bandages", "stood", "ran"]
BLEEDS = {"m4": 33, "blast": 31, "dual": 31, "sniper": 37}      # frames from the start until the bleeding stops, by the gun put away; others 33


def full_rounds(d: pd.DataFrame) -> pd.DataFrame:
    """rounds five against five, not started twice, not the last; cut where one side is dead"""
    d = d.sort_values(["round", "client", "frame"], kind="stable")
    g = d.groupby(["round", "client"])
    bad = set(d.loc[(g.round_t.diff() < -1) | (g.frame.diff() < 0), "round"]) | {d["round"].max()}
    d = d[~d["round"].isin(bad)]
    n = d[(d.round_t >= 0) & (d.round_t < 0.5)].groupby(["round", "team"]).client.nunique().unstack().reindex(columns=[1, 2])
    d = d[d["round"].isin(n.index[(n[1] == 5) & (n[2] == 5)])]
    g = d[(d.dies.fillna(0) > 0) & (d.round_t >= 0)].groupby(["round", "team"])
    over = g.round_t.max()[g.client.nunique() >= 5].groupby(level=0).min()
    end = d["round"].map(over)
    return d[(d.round_t >= 0) & ~(end.notna() & (d.round_t > end))]


def bandages(d: pd.DataFrame) -> pd.DataFrame:
    """one game's frames -> bandages per player, how many standing (under 60 units a second) and how many running (260 or more)"""
    empty = pd.DataFrame(columns=["player", *COUNTS])
    d = d[d.team.isin((1, 2))]
    if d.empty or not d.hits.fillna(0).sum():
        return empty
    d = full_rounds(d)
    n = len(d)
    if not n:
        return empty
    x, y = d.x.to_numpy(float), d.y.to_numpy(float)
    follows = (d.groupby(["round", "client"], sort=False).frame.diff() == 1).to_numpy()
    speed = np.r_[np.nan, np.hypot(np.diff(x), np.diff(y)) * 10]
    speed[~follows | (speed > 1200)] = np.nan
    usable = np.isfinite(speed) & ~(d.enemy_vis_n.fillna(0).to_numpy() > 0)
    down, player, gun = d.weaponstate.astype(str).to_numpy() == "dropping", d.player.astype(str).to_numpy(), d.gun.astype(str).to_numpy()
    begins = np.flatnonzero(down & follows & ~np.r_[False, down[:-1]])      # one that was already going on after a gap has no known start
    ends = np.flatnonzero(np.r_[(down[:-1] & (~down[1:] | ~follows[1:])), down[-1]]) + 1
    rows = []
    for a in begins:
        b = ends[np.searchsorted(ends, a, side="right")]
        if b - a >= 16:
            v = speed[a:min(b, a + BLEEDS.get(gun[a], 33))][usable[a:min(b, a + BLEEDS.get(gun[a], 33))]]
            if len(v) >= 5:
                rows.append((player[a], 1, v.mean() < 60, v.mean() >= 260))
    return pd.DataFrame(rows, columns=["player", *COUNTS]).groupby("player").sum().astype(int).reset_index() if rows else empty


def band(c: pd.DataFrame, players) -> list[str]:
    g = c.groupby("player")[COUNTS].sum().astype(float)
    stands, runs = g.stood.sum() / g.bandages.sum(), g.ran.sum() / g.bandages.sum()
    out = []
    for p in players:
        if p in g.index:
            n, s, r = g.loc[p]
            stand = min(0.22 * (s + 20 * stands) / (n + 20) / stands, 0.6)
            out.append(f"p {p} band {stand:.3f} {min(0.49 * (r + 60 * runs) / (n + 60) / runs, 0.9 - stand):.3f}")
    return out
