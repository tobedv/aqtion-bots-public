"""Step "cx": how many rounds are left in the M4 when a player reloads, with an enemy in sight and in the second after losing them.

Row "reload": 10 + 10 shares (rounds left 0, 1, 2, 3, 4, 5, 6-7, 8-10, 11-15, more), pulled to everybody's with 10 reloads, then moved to K times
their distance from the rows' mean. The file's other lines (glance, trail, ahead, fast) compare a player with matches of their own bot; they are
taken over from the bots' folder (--bots). The game skips a player without a glance line, so somebody new gets one that does nothing.
"""
import numpy as np
import pandas as pd

COLUMNS = ["game", "round", "client", "frame", "player", "gun", "weaponstate", "ammo", "enemy_vis_n", "since_vis"]
LEFT = np.array([0, 1, 2, 3, 4, 5, 6, 8, 11, 16])
COUNTS = [f"{w}{i}" for w in ("seen", "lost") for i in range(10)]
K, PRIOR = 2.5, 10.0


def reloads(d: pd.DataFrame) -> pd.DataFrame:
    """one game's frames -> reloads per known player"""
    d = d.sort_values(["round", "client", "frame"], kind="stable")
    rnd, client = d["round"].to_numpy(), d.client.to_numpy()
    busy = d.weaponstate.astype(str).to_numpy(object) == "reloading"
    left, sees, since = d.ammo.to_numpy(float), d.enemy_vis_n.fillna(0).to_numpy(float) > 0, d.since_vis.fillna(99).to_numpy(float)
    player = d.player.astype(str).to_numpy(object)
    i = np.flatnonzero((np.diff(rnd) == 0) & (np.diff(client) == 0) & busy[1:] & ~busy[:-1] & (d.gun.astype(str).to_numpy(object)[:-1] == "m4") & np.isfinite(left[:-1]))
    known = np.array([player[j + 1].startswith("p") for j in i], bool)
    i = i[known & (sees[i] | (since[i] < 1))]      # i = the frame before the reload
    column = np.where(sees[i], 0, 10) + np.clip(np.searchsorted(LEFT, left[i], side="right") - 1, 0, 9)
    x = pd.DataFrame(np.eye(20, dtype=int)[column], columns=COUNTS)
    x.insert(0, "player", player[i + 1])
    return x.groupby("player").sum().reset_index()


def cx(c: pd.DataFrame, players, old_rows: list[str]) -> list[str]:
    g = c.groupby("player")[COUNTS].sum()
    g_all, own = g.sum().to_numpy(float), g.reindex(players, fill_value=0).to_numpy(float)
    out = []
    for w in (slice(0, 10), slice(10, 20)):
        pool = g_all[w] / g_all[w].sum()
        x = ((own[:, w] + PRIOR * pool) / (own[:, w].sum(axis=1, keepdims=True) + PRIOR)).round(4)      # rounded as the older two-stage build did
        low = np.log(np.maximum(x, 1e-5))
        low -= low.mean(axis=1, keepdims=True)
        y = np.exp(low.mean(axis=0) + K * (low - low.mean(axis=0)))
        out.append(y / y.sum(axis=1, keepdims=True) * x.sum(axis=1, keepdims=True))
    rows, kept = [], {}
    for x in old_rows:
        t = x.split()
        if len(t) > 2 and t[1] in ("glance", "trail", "ahead", "fast"):
            kept.setdefault(t[0], {})[t[1]] = x
    for i, p in enumerate(players):
        k = kept.get(p, {"glance": f"{p} glance 0 0" + " 0.125" * 8})
        reload = f"{p} reload " + " ".join(f"{v:.4f}" for v in np.r_[out[0][i], out[1][i]])
        rows += [x for x in (k.get("glance"), k.get("trail"), reload, k.get("ahead"), k.get("fast")) if x]
    return rows
