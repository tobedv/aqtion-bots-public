"""Step "react" and the push lines of "pers": how often a player leaves a hold and pushes, compared with everybody else in the same position.

A hold: alive, two seconds or more into the round, and within 200 units of the present spot for the last three seconds. A push out of it: in the next
four seconds the player gets 350 units closer to the enemies' start along the line between the two starts, 120 of them in the first two seconds.
What everybody does is counted by how many are alive on each side, by the time in the round, and by what happened in the last three seconds.
A player's rate against that is pulled to 1 the more, the fewer pushes were to be expected.
"""
import numpy as np
import pandas as pd

COLUMNS = ["game", "round", "client", "frame", "round_t", "player", "team", "x", "y", "enemy_vis_n", "dies"]
EVENTS = ["round_start", "round_action", "round_end", "dmg"]
RECENT = ("mate", "enemy", "hit", "lost", "none")      # a mate died, an enemy died, was hit, lost sight of an enemy
AHEAD, TIMES = (-2, -1, 0, 1, 2), 5      # own side's number alive less the enemies'; the round's parts, cut at 10, 20, 30 and 45 s
SIZE = (len(AHEAD), len(RECENT), TIMES)
COUNTS = [f"{w}{a + 2}{r}{t}" for w in ("hold", "push") for a in AHEAD for r in RECENT for t in range(TIMES)]      # hold: tenths of a second
BETWEEN = 0.18 ** 2      # how much players differ in the logarithm of their rate


def lately(m, k=30):
    """was it so now or in the k frames before"""
    c = np.r_[np.zeros((1, m.shape[1]), np.int32), np.cumsum(m, axis=0, dtype=np.int32)]
    i = np.arange(len(m))
    return c[i + 1] > c[np.maximum(i - k, 0)]


def pushes(d: pd.DataFrame, e: pd.DataFrame) -> pd.DataFrame:
    """one game's frames and events -> tenths of a second held and pushes per player and position"""
    twice = e[e.kind == "round_start"].groupby("round").size()
    d = d[d.team.isin((1, 2)) & ~d["round"].isin(twice.index[twice >= 2])]
    empty = pd.DataFrame(columns=["player", *COUNTS])
    if d.empty:
        return empty
    first, n = int(d.frame.min()), int(d.frame.max() - d.frame.min()) + 2
    clients, c = np.unique(d.client.to_numpy(), return_inverse=True)
    f, many = d.frame.to_numpy(int) - first, len(clients)
    alive, sees, falls = (np.zeros((n, many), bool) for _ in range(3))
    team = np.zeros((n, many), np.int8)
    x, y = (np.full((n, many), np.nan, np.float32) for _ in range(2))
    alive[f, c], team[f, c], sees[f, c], falls[f, c], x[f, c], y[f, c] = True, d.team, d.enemy_vis_n.fillna(0) > 0, d.dies.fillna(0) > 0, d.x, d.y
    team = np.take_along_axis(team, np.maximum.accumulate(np.where(team > 0, np.arange(n)[:, None], 0), axis=0), axis=0)
    clock, rnd = np.full(n, np.nan, np.float32), d["round"].to_numpy()
    clock[f] = d.round_t
    starts = e[e.kind == "round_action"].groupby("round").frame.min()
    ends = e[e.kind == "round_end"].groupby("round").frame.min()
    here, last_frame, along = np.full(n, -1), np.full(n, -1), np.full((n, many), np.nan, np.float32)
    spots = d[d.round_t >= -4.3].sort_values("frame", kind="stable").groupby(["round", "client"])[["team", "x", "y"]].first().astype(float)
    spots = spots.groupby(["round", "team"])[["x", "y"]].mean()
    for r in np.unique(rnd):
        if r not in starts.index:
            continue
        a = int(starts[r]) - first
        b = min(int(ends[r]) - first if r in ends.index else int(f[rnd == r].max()), n - 1)
        if a < 0 or b <= a + 10:
            continue
        here[a:b + 1], last_frame[a:b + 1] = r, b
        if b > 1 and not alive[b].any():      # the frames stop one short of the round's end: whoever lives stands there one frame longer
            lives = alive[b - 1] & ~falls[b - 1]
            alive[b], sees[b], clock[b] = lives, sees[b - 1] & lives, clock[b - 1] + 0.1
            for v in (x, y):
                v[b, lives] = np.where(alive[b - 2], 2 * v[b - 1] - v[b - 2], v[b - 1])[lives]
        if (r, 1) not in spots.index or (r, 2) not in spots.index:
            continue
        one, two = spots.loc[(r, 1)].to_numpy(), spots.loc[(r, 2)].to_numpy()
        way = np.hypot(*(two - one))
        if way < 1:
            continue
        s = slice(max(a - 45, 0), b + 1)
        for j in range(many):
            if team[a, j]:
                own, u = (one, (two - one) / way) if team[a, j] == 1 else (two, (one - two) / way)
                along[s, j] = (x[s, j] - own[0]) * u[0] + (y[s, j] - own[1]) * u[1]
    plays = here >= 0
    side = [(alive & (team == t) & plays[:, None]).sum(axis=1)[:, None] for t in (1, 2)]
    ahead = np.where(team == 1, side[0] - side[1], side[1] - side[0])

    hold = np.ones((n, many), bool)
    hold[:30] = False
    for k in range(1, 31):
        away = np.full((n, many), np.inf, np.float32)
        away[k:] = np.hypot(x[k:] - x[:-k], y[k:] - y[:-k])
        hold &= np.nan_to_num(away, nan=np.inf) < 200
    i = np.arange(n)
    in2, in4 = np.minimum(i + 20, n - 1), np.minimum(i + 40, n - 1)
    lived = np.r_[np.zeros((1, many), np.int32), np.cumsum(alive, axis=0, dtype=np.int32)]
    hold &= (lived[in4 + 1] - lived[i] == 41) & ((last_frame[in4] == last_frame) & (i + 40 <= last_frame) & plays & (clock >= 2))[:, None]
    push, held = np.zeros((n, many), bool), hold.copy()
    could = hold & (along[in4] - along >= 350) & (along[in2] - along >= 120)
    for j in range(many):
        before = -99
        for k in np.flatnonzero(could[:, j]):
            if k - before >= 40:
                push[k, j], before = True, k
        for k in np.flatnonzero(push[:, j]):
            held[k + 1:k + 41, j] = False      # the push itself is no hold

    died = np.zeros((n, many), bool)
    died[1:] = alive[:-1] & ~alive[1:] & plays[1:, None] & (here[1:] == here[:-1])[:, None]
    mate, enemy, hit, lost = (np.zeros((n, many), bool) for _ in range(4))
    for k, j in zip(*np.nonzero(died)):
        mate[k] |= team[k] == team[k - 1, j]
        enemy[k] |= team[k] != team[k - 1, j]
    h = e[(e.kind == "dmg") & (e.amount >= 3) & e.other.notna() & e.client.isin(clients) & e.frame.between(first, first + n - 1)]
    hit[h.frame.to_numpy(int) - first, np.searchsorted(clients, h.client)] = True
    lost[1:] = sees[:-1] & ~sees[1:]
    what = np.full((n, many), 4)
    for k, m in reversed(list(enumerate((mate, enemy, hit, lost)))):
        what[lately(m)] = k

    k, j = np.nonzero(held | push)
    if not len(k):
        return empty
    cell = np.ravel_multi_index((np.clip(ahead[k, j], -2, 2) + 2, what[k, j], np.digitize(clock[k], [10, 20, 30, 45])), SIZE)
    names = np.full((n, many), "", object)
    names[f, c] = d.player.astype(str)
    out = pd.DataFrame(0, index=range(len(k)), columns=["cell"]).assign(cell=cell, player=names[k, j], hold=held[k, j].astype(int), push=push[k, j].astype(int))
    out = out.groupby(["player", "cell"])[["hold", "push"]].sum().unstack(fill_value=0).reindex(columns=pd.MultiIndex.from_product([("hold", "push"), range(np.prod(SIZE))]), fill_value=0)
    out.columns = COUNTS
    return out.reset_index()


def both(c: pd.DataFrame):
    """players, seconds held and pushes, each player x ahead x recent x time"""
    g = c.groupby("player")[COUNTS].sum()
    v = g.to_numpy(float).reshape(len(g), 2, *SIZE)
    return list(g.index), v[:, 0] / 10, v[:, 1]


def pulled(rate_of, expected):
    w = BETWEEN / (BETWEEN + 1 / np.maximum(expected, 1e-6))
    return 1 + w * (rate_of / np.maximum(expected, 1e-6) - 1)


def react(c: pd.DataFrame, players) -> list[str]:
    """row: how much more often than others in the same position, and the pushes that were to be expected"""
    names, held, pushed = both(c)
    with np.errstate(invalid="ignore", divide="ignore"):
        rate = pushed.sum(axis=(0, 3)) / (held.sum(axis=(0, 3)) / 60)
        expected = np.nan_to_num(rate)[None, :, :, None] * held / 60
        expected = expected * np.nan_to_num(pushed.sum(axis=(0, 1, 2)) / expected.sum(axis=(0, 1, 2)))
    expected, own = expected.sum(axis=(1, 2, 3)), pushed.sum(axis=(1, 2, 3))
    x = dict(zip(names, zip(np.clip(pulled(own, expected), 0.6, 1.6), expected)))
    return [f"{p} {x[p][0]:.3f} {x[p][1]:.0f}" for p in players if p in x]


def push_lines(c: pd.DataFrame, players) -> dict[str, str]:
    """the push line of pers: behind, even, ahead in number, each without and with a mate who just died"""
    names, held, pushed = both(c)
    held, pushed = (np.stack([v[:, a][:, :, r].sum(axis=(1, 2)) for a in (slice(0, 2), slice(2, 3), slice(3, 5)) for r in (slice(1, 5), slice(0, 1))], axis=1) for v in (held, pushed))
    expected = held * pushed.sum(axis=0) / np.maximum(held.sum(axis=0), 1e-6)      # per position and time
    whole = np.clip(pulled(pushed.sum(axis=(1, 2)), expected.sum(axis=(1, 2))), 0.6, 1.6)
    own, e = pushed.sum(axis=2), expected.sum(axis=2)
    w = BETWEEN / (BETWEEN + 1 / np.maximum(e, 1e-6))
    m = np.clip(whole[:, None] * (1 + w * (own / np.maximum(e, 1e-6) / whole[:, None] - 1)), 0.5, 2)
    m = np.where(held.sum(axis=2) > 0, m, whole[:, None])
    x = dict(zip(names, m))
    return {p: f"{p} push " + " ".join(f"{v:.4g}" for v in x[p]) for p in players if p in x}
