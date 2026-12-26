"""Step "look": where a player looks and how the view turns while no enemy is in sight.

Two states: "after" within three seconds of the last sight, "calm" later than that. Row: p id, then how often a flick (15 degrees a frame or
more) swings back in calm and after; calm and running: the share of looking along the way (less than 20 degrees off), how long such looks and the
looks away last (10 classes each), how far off the way (10 x 2 degrees); turn bursts a minute after and in calm.
Players with 3,000 running frames and 100 flicks in calm; every number is pulled to theirs together. The first two numbers are then moved to K
times their distance from the rows' mean.
"""
import numpy as np
import pandas as pd

COLUMNS = ["game", "round", "client", "frame", "round_t", "player", "team", "health", "speed", "vx", "vy", "yaw", "enemy_vis_n", "since_vis"]
LASTS = np.array([1, 2, 3, 4, 6, 8, 11, 16, 24, 40])
ALONG, AWAY, OFF = [f"along{i}" for i in range(10)], [f"away{i}" for i in range(10)], [f"off{i}" for i in range(10)]
COUNTS = ["minutes_calm", "minutes_after", "bursts_calm", "bursts_after", "flicks_calm", "flicks_after", "back_calm", "back_after",
          "running", "on_way", *ALONG, *AWAY, *OFF]
K = 3.0


def runs(m):
    edge = np.diff(np.r_[0, m.astype(np.int8), 0])
    start = np.flatnonzero(edge == 1)
    return start, np.flatnonzero(edge == -1)


def looks(d: pd.DataFrame) -> pd.DataFrame:
    """one game's frames of the wanted players -> their counts"""
    d = d.sort_values(["round", "client", "frame"], kind="stable")
    n = len(d)
    if not n:
        return pd.DataFrame(columns=["player", *COUNTS])
    rnd, client, frame, t, team, health, speed, vx, vy, yaw, seen, since = (d[c].to_numpy(float) for c in (
        "round", "client", "frame", "round_t", "team", "health", "speed", "vx", "vy", "yaw", "enemy_vis_n", "since_vis"))
    who, names = pd.factorize(d.player.astype(str))
    follows = np.r_[False, (np.diff(rnd) == 0) & (np.diff(client) == 0) & (np.diff(frame) == 1)]
    ok = (np.nan_to_num(health) > 0) & (t >= 0.3) & np.isin(team, (1, 2)) & np.isfinite(yaw)
    unseen = ~(np.nan_to_num(seen) > 0)
    after = unseen & (np.nan_to_num(since, nan=99.0) < 3)
    calm = unseen & ~after
    out = np.zeros((len(names), len(COUNTS)))

    def add(column, rows, weight=1.0):
        np.add.at(out, (who[rows], COUNTS.index(column)), weight)

    turn = np.where(follows, np.nan_to_num((np.diff(yaw, prepend=yaw[0]) + 180) % 360 - 180), 0)
    can = ok & follows
    fast = can & (np.abs(turn) > 6)
    first = fast & ~np.r_[False, fast[:-1]]
    total = np.r_[0, np.cumsum(turn)]
    one, two = runs(can & (turn > 15)), runs(can & (turn < -15))
    begin, end = np.r_[one[0], two[0]], np.r_[one[1], two[1]]
    size = np.abs(total[end] - total[begin])
    begin, end, size = begin[size <= 180], end[size <= 180], size[size <= 180]
    goes_on = np.minimum(end, n - 1)
    after_it = np.where((end < n) & follows[goes_on], turn[goes_on], 0)
    back = (np.sign(after_it) == -np.sign(turn[begin])) & (np.abs(after_it) >= np.maximum(3, 0.15 * size))
    for name, state in (("calm", calm), ("after", after)):
        add("minutes_" + name, np.flatnonzero(ok & state), 1 / 600)
        add("bursts_" + name, np.flatnonzero(first & state))
        add("flicks_" + name, begin[state[begin]])
        add("back_" + name, begin[state[begin] & back])
    off = np.abs((yaw - np.degrees(np.arctan2(np.nan_to_num(vy), np.nan_to_num(vx))) + 180) % 360 - 180)
    running = ok & calm & (np.nan_to_num(speed) >= 100) & np.isfinite(off)
    on_way = running & (off < 20)
    add("running", np.flatnonzero(running))
    add("on_way", np.flatnonzero(on_way))
    for columns, m in ((ALONG, on_way), (AWAY, running & ~on_way)):
        starts = np.flatnonzero(m & ~(np.r_[False, m[:-1]] & follows))
        last = np.bincount(np.cumsum(m & ~(np.r_[False, m[:-1]] & follows))[m] - 1, minlength=len(starts))
        np.add.at(out, (who[starts], COUNTS.index(columns[0]) + np.searchsorted(LASTS, last, side="right") - 1), 1)
    i = np.flatnonzero(on_way)
    np.add.at(out, (who[i], COUNTS.index(OFF[0]) + np.clip((off[i] / 2).astype(int), 0, 9)), 1)
    x = pd.DataFrame(out, columns=COUNTS)
    x.insert(0, "player", np.asarray(names, object))
    return x


def look(c: pd.DataFrame, players) -> list[str]:
    g = c.groupby("player")[COUNTS].sum()
    g = g[(g.running > 3000) & (g.flicks_calm > 100)]
    everyone = g.sum()

    def ratio(a, b, prior):
        pool = everyone[a] / everyone[b]
        return (g[a] + prior * pool) / (g[b] + prior), pool

    def shares(columns, prior):
        pool = everyone[columns].to_numpy(float) / everyone[columns].sum()
        x = g[columns].to_numpy(float)
        return (x + prior * pool) / (x.sum(axis=1, keepdims=True) + prior), pool

    parts = [ratio("back_calm", "flicks_calm", 200), ratio("back_after", "flicks_after", 200), ratio("on_way", "running", 2000),
             shares(ALONG, 100), shares(AWAY, 100), shares(OFF, 500), ratio("bursts_after", "minutes_after", 10), ratio("bursts_calm", "minutes_calm", 10)]
    # rounded as the older two-stage build did, so that the same counts give the same file
    m = pd.DataFrame(np.column_stack([np.asarray(p[0], float) for p in parts]), index=g.index).round({i: 2 if i > 32 else 4 for i in range(35)})
    m = m.reindex([p for p in players if p in g.index])
    m[[0, 1]] = (m[[0, 1]].mean() + K * (m[[0, 1]] - m[[0, 1]].mean())).clip(lower=0)
    pool = np.concatenate([np.atleast_1d(p[1]) for p in parts])
    return ["look 1 35", "pool " + " ".join(f"{v:.4f}" for v in pool[:33]) + " " + " ".join(f"{v:.2f}" for v in pool[33:])] + [
        f"p {p} " + " ".join(f"{v:.4f}" for v in row) for p, row in zip(m.index, m.to_numpy())]
