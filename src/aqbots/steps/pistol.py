"""Step "weap": how patiently a player fires the MK23 with an enemy in sight: the share of pauses between two shots of half a second or more.

Matches from 2024 on, pauses of 0.3 to 2 seconds. A player's share is pulled towards SHARED with 30 pauses; SHARED is the one that belongs to
the table's first row. The two rows of id "*" (the pauses' lengths, how often people change from the rifle to the pistol) were counted from
finer recordings and are taken over from the bots' folder (--bots).
"""
import numpy as np
import pandas as pd

COLUMNS = ["game", "round", "client", "frame", "round_t", "player", "team", "gun", "fired", "enemy_vis_n"]
FROM_MONTH, PRIOR = "2024-01", 30.0


def pauses(d: pd.DataFrame) -> pd.DataFrame:
    """one game's frames -> how many pauses each player made, and how many of them were long"""
    d = d[(d.round_t >= 0) & d.team.isin((1, 2)) & d.player.notna()].sort_values(["round", "client", "frame"], kind="stable")
    rnd, client, frame = (d[c].to_numpy().astype(int) for c in ("round", "client", "frame"))
    gun = d.gun.to_numpy(object) == "blast"
    cut = np.ones(len(d), bool)      # another player, a frame missing, or another weapon in hand
    cut[1:] = (np.diff(rnd) != 0) | (np.diff(client) != 0) | (np.diff(frame) != 1) | ~gun[1:] | ~gun[:-1]
    held = np.cumsum(cut)
    shot = np.flatnonzero(gun & (d.fired.fillna(0).to_numpy(float) > 0))
    a, b = shot[:-1], shot[1:]
    ok = (held[a] == held[b]) & (d.enemy_vis_n.fillna(0).to_numpy(float)[b] > 0)
    gap = (frame[b[ok]] - frame[a[ok]]) / 10
    ok2 = (gap >= 0.25) & (gap <= 2)
    q = pd.DataFrame(dict(player=d.player.to_numpy(object)[b[ok]][ok2], pauses=1, long=(gap[ok2] >= 0.45).astype(int)))
    return q.groupby("player").sum().reset_index()


def weap(c: pd.DataFrame, players, old_rows: list[str]) -> list[str]:
    common = [x for x in old_rows if x.startswith("* ")]
    shared = float(next(x for x in common if x.startswith("* pis")).split()[2])
    g = c.groupby("player")[["pauses", "long"]].sum()
    return common + [f"{p} pis {(g.long[p] + PRIOR * shared) / (g.pauses[p] + PRIOR):.4f}" for p in players if p in g.index]
