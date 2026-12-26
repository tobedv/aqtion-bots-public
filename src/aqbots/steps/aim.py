"""Step "aimh": how a player's hand moves the view while an enemy is in sight.

From the third frame of a sighting on: the size of each frame's turn sideways and up or down (seven classes up to 5 degrees, scaled by the zoom)
and how often two turns in a row go to the same side, for automatic weapons, the sniper rifle and the rest. At the start of a sighting: how much
of the way to the enemy the first real turn covers. Row: id, 3 x (7 + 7 + 1) numbers, then 8 classes of that first turn.
A row is pulled to everybody's with 400 frames (40 first turns), then moved to K times its distance from it. The row "_bot" is what the bots did
before the table; it comes from bot matches and is taken over from the bots' folder (--bots).
"""
import numpy as np
import pandas as pd

COLUMNS = ["game", "round", "client", "frame", "round_t", "player", "team", "yaw", "pitch", "fov", "enemy_vis_n", "vis_enemy_off", "gun"]
EDGES = np.array([0, 0.05, 0.2, 0.5, 1, 2, 3.5, 5])
COVERED = np.array([0.3, 0.5, 0.7, 0.85, 1, 1.15, 1.4])
SIDE, UP, FIRST = [f"y{i}" for i in range(7)], [f"p{i}" for i in range(7)], [f"f{i}" for i in range(8)]
COUNTS = [*SIDE, *UP, "pairs", "same", *FIRST]
AUTOMATIC = ("m4", "mp5", "akimbo", "dual")
K, PRIOR, PRIOR_FIRST = 3.0, 400.0, 40.0


def turns(d: pd.DataFrame) -> pd.DataFrame:
    """one game's frames -> counts per player and weapon group (0 automatic, 1 sniper, 2 other)"""
    d = d[d.player.notna() & d.team.isin((1, 2)) & (d["round"] != d["round"].min())].sort_values(["client", "round", "frame"], kind="stable")
    n = len(d)
    if n < 2:
        return pd.DataFrame(columns=["player", "weapon", *COUNTS])
    rnd, client, frame, t, yaw, pitch, fov, seen, off = (d[c].to_numpy(float) for c in (
        "round", "client", "frame", "round_t", "yaw", "pitch", "fov", "enemy_vis_n", "vis_enemy_off"))
    who, names = pd.factorize(d.player.astype(str))
    gun = d.gun.astype(str).to_numpy(object)
    weapon = np.where(np.isin(gun, AUTOMATIC), 0, np.where(gun == "sniper", 1, 2))
    follows = np.zeros(n, bool)
    follows[1:] = (np.diff(rnd) == 0) & (np.diff(client) == 0) & (np.diff(frame) == 1) & (np.diff(who) == 0)
    sees = (np.nan_to_num(seen) > 0) & np.isfinite(off)
    start = sees & ~(np.r_[False, sees[:-1]] & follows)
    at = np.arange(n)
    settled = sees & (at - np.maximum.accumulate(np.where(start, at, 0)) >= 2)
    side, up = np.full(n, np.nan), np.full(n, np.nan)
    side[1:] = np.where(follows[1:], (np.diff(yaw) + 180) % 360 - 180, np.nan)
    up[1:] = np.where(follows[1:], np.diff(pitch), np.nan)
    ok = np.isfinite(side) & np.isfinite(up) & (t >= 0.3)
    zoom = np.clip(np.nan_to_num(fov, nan=90.0), 1, 180) / 90
    size_side, size_up, sign = np.abs(np.nan_to_num(side)) / zoom, np.abs(np.nan_to_num(up)) / zoom, np.sign(np.nan_to_num(side))
    key = who * 3 + weapon
    out = np.zeros((len(names) * 3, len(COUNTS)))

    def add(column, mask):
        out[:, COUNTS.index(column)] += np.bincount(key[mask], minlength=len(out))

    for columns, size in ((SIDE, size_side), (UP, size_up)):
        c = np.searchsorted(EDGES, size, side="right") - 1
        for i, column in enumerate(columns):
            add(column, ok & settled & (c == i))
    hand = ok & (size_side >= 0.05) & (size_side < 5)
    pair = np.r_[False, hand[1:] & hand[:-1] & follows[1:]]
    add("pairs", pair & settled)
    add("same", pair & settled & np.r_[False, sign[1:] == sign[:-1]])
    begin = np.flatnonzero(start & (np.abs(np.nan_to_num(off)) >= 5))
    for step in range(1, 6):      # the first turn of a degree or more, within half a second and while the enemy stays in sight
        begin = begin[begin + step < n]
        begin = begin[follows[begin + step] & sees[begin + step]]
        turned = size_side[begin + step] >= 1
        a = begin[turned]
        c = np.searchsorted(COVERED, 1 - np.abs(off[a + step]) / np.abs(off[a]), side="right")
        np.add.at(out, (key[a], COUNTS.index("f0") + c), 1)
        begin = begin[~turned]
    x = pd.DataFrame(out, columns=COUNTS)
    x.insert(0, "weapon", np.arange(len(out)) % 3)
    x.insert(0, "player", np.asarray(names, object)[np.arange(len(out)) // 3])
    return x[x[COUNTS].sum(axis=1) > 0].reset_index(drop=True)


def aimh(c: pd.DataFrame, players, old_rows: list[str]) -> list[str]:
    def shares(x, everyone, prior):
        pool = everyone / max(everyone.sum(), 1)
        low = np.log(np.maximum(pool, 1e-6))
        y = np.exp(low + K * (np.log(np.maximum((x + prior * pool) / (x.sum() + prior), 1e-6)) - low))
        return y / y.sum()

    def odds(v):
        return np.log(v / (1 - v))

    everyone = c.groupby("weapon")[COUNTS].sum().reindex(range(3), fill_value=0)
    g = c.groupby(["player", "weapon"])[COUNTS].sum()
    known, out = set(c.player), [x for x in old_rows if x.startswith("_bot ")]
    for p in players:
        if p not in known:
            continue
        x, row = g.loc[p].reindex(range(3), fill_value=0), []
        for w in range(3):
            a, b = x.loc[w], everyone.loc[w]
            row += [*shares(a[SIDE].to_numpy(float), b[SIDE].to_numpy(float), PRIOR), *shares(a[UP].to_numpy(float), b[UP].to_numpy(float), PRIOR)]
            pool = b.same / max(b.pairs, 1)
            row.append(1 / (1 + np.exp(-(odds(pool) + K * (odds((a.same + PRIOR * pool) / (a.pairs + PRIOR)) - odds(pool))))))
        row += list(shares(x[FIRST].sum().to_numpy(float), everyone[FIRST].sum().to_numpy(float), PRIOR_FIRST))
        out.append(f"{p} " + " ".join(f"{v:.5f}" for v in row))
    return out
