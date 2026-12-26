"""Step "cv": how a player's view moves and rests while no enemy is in sight, running (100 units a second or more) and slower.

Row, 58 numbers: for each of the two, the size of a frame's turn sideways and up or down (7 + 7 classes up to 5 degrees), how often a turn goes on
to the same side, how high they look (5 quantiles, against the bots' middle); then the speed of flicks; for each of the two, how long the view waits
before it turns, flicks of 20-40 and 40-90 degrees done in one frame, overshoots, rests, same side again; hops, standing still; a share of the
rests twice, and rests with an enemy in sight.
A player's shares are mixed with their strength group's, matches / (matches + 5) of them their own; the rates are pulled to everybody's with 5
matches. Then nearly every column moves to K times its distance from the rows' mean.
Hops and standing still were fitted on matches of the player's own bot and are taken over from the bots' folder (1 for somebody new), and so is
the row "_bot". The gains in turns_of were fitted once on the bots' matches.
"""
import numpy as np
import pandas as pd

COLUMNS = ["game", "round", "client", "frame", "round_t", "player", "team", "yaw", "pitch", "speed", "enemy_vis_n"]
SIZE, LEVEL = np.array([0.05, 0.2, 0.5, 1, 2, 3.5, 5]), np.arange(-40, 41, 2.0)
SITUATIONS, RATES = ("run", "slow"), ("n", "bursts", "still", "flicks", "over", "mid", "mid_one", "big", "big_one")
COUNTS = (["games", "flick_sum", "flick_n", "seen_n", "seen_still"]
          + [f"{s}_{k}" for s in SITUATIONS for k in [*(f"y{i}" for i in range(8)), *(f"p{i}" for i in range(8)), "same", "pairs", *(f"at{i}" for i in range(42)), *RATES]])
K = 3.0
# the bots without this table, from their test matches: middle height of the view, degrees a flick, turn bursts a minute, 20-40 and 40-90 flicks in one frame,
# frames at rest, frames without a turn
BOTS_HEIGHT, BOTS_FLICK = (-0.6013068, 0.4991218), 26.72515
BOTS = ((59.0228, 0.571588, 0.0806805, 0.0108261, 0.638677), (40.1705, 0.625375, 0.151045, 0.147021, 0.746071))


def runs(m):
    edge = np.diff(np.r_[0, m.astype(np.int8), 0])
    return np.flatnonzero(edge == 1), np.flatnonzero(edge == -1)


def view(d: pd.DataFrame) -> pd.DataFrame:
    """one game's frames -> counts per known player; the match's first round is left out"""
    d = d[d.player.astype(str).str.startswith("p") & d.team.isin((1, 2)) & (d["round"] != d["round"].min())].sort_values(["client", "round", "frame"], kind="stable")
    n = len(d)
    if n < 300:
        return pd.DataFrame(columns=["player", *COUNTS])
    rnd, client, frame, t, yaw, pitch, speed, seen = (d[c].to_numpy(float) for c in ("round", "client", "frame", "round_t", "yaw", "pitch", "speed", "enemy_vis_n"))
    who, names = pd.factorize(d.player.astype(str))
    follows = np.r_[False, (np.diff(rnd) == 0) & (np.diff(client) == 0) & (np.diff(frame) == 1) & (np.diff(who) == 0)]
    side, up = np.r_[np.nan, (np.diff(yaw) + 180) % 360 - 180], np.r_[np.nan, np.diff(pitch)]
    ok = follows & (t >= 0.3) & np.isfinite(side) & np.isfinite(up)
    side, size, size_up = np.nan_to_num(side), np.abs(np.nan_to_num(side)), np.abs(np.nan_to_num(up))
    sees = np.nan_to_num(seen) > 0
    now = np.where(sees, 2, np.where(np.nan_to_num(speed) >= 100, 0, 1))
    out = np.zeros((len(names), len(COUNTS)))

    def add(column, rows, weight=None):
        out[:, COUNTS.index(column)] += np.bincount(who[rows], weights=weight, minlength=len(names))

    def classes(first, rows, which):
        np.add.at(out, (who[rows], COUNTS.index(first) + which[rows]), 1)

    out[np.unique(who[ok]), 0] = 1
    y, p = np.searchsorted(SIZE, size, side="right"), np.searchsorted(SIZE, size_up, side="right")
    height = (pitch + 180) % 360 - 180
    level = np.searchsorted(LEVEL, height, side="right")
    hand = ok & (size >= 0.05) & (size < 5)
    pair = hand & np.r_[False, hand[:-1]] & follows
    same = pair & np.r_[False, np.sign(side[1:]) == np.sign(side[:-1])]
    fast = ok & (size > 6)
    burst = fast & ~(np.r_[False, fast[:-1]] & follows)
    still = ok & (size < 0.05) & (size_up < 0.05)
    total = np.r_[0, np.cumsum(side)]
    one, two = (runs(ok & (size >= 15) & (np.sign(side) == s)) for s in (1, -1))
    begin, end = np.r_[one[0], two[0]], np.r_[one[1], two[1]]
    way = np.abs(total[end] - total[begin])
    begin, end, way = begin[way <= 180], end[way <= 180], way[way <= 180]
    then = np.minimum(end, n - 1)
    after = np.where((end < n) & follows[then], side[then], 0)
    over = (np.sign(after) == -np.sign(side[begin])) & (np.abs(after) >= np.maximum(3, 0.15 * way))
    for s, name in enumerate(SITUATIONS):
        m = now == s
        classes(f"{name}_y0", np.flatnonzero(ok & m), y)
        classes(f"{name}_p0", np.flatnonzero(ok & m), p)
        classes(f"{name}_at0", np.flatnonzero((t >= 0.3) & np.isfinite(height) & m), level)
        for k, x in dict(same=same, pairs=pair, n=ok, bursts=burst, still=still).items():
            add(f"{name}_{k}", np.flatnonzero(x & m))
        f = m[begin]
        mid, big, single = (way >= 20) & (way < 40), (way >= 40) & (way < 90), end - begin == 1
        for k, x in dict(flicks=f, over=f & over, mid=f & mid, mid_one=f & mid & single, big=f & big, big_one=f & big & single).items():
            add(f"{name}_{k}", begin[x])
    flick = np.flatnonzero(ok & (size >= 15) & (now < 2))
    add("flick_sum", flick, size[flick])
    add("flick_n", flick)
    add("seen_n", np.flatnonzero(ok & (now == 2)))
    add("seen_still", np.flatnonzero(still & (now == 2)))
    x = pd.DataFrame(out, columns=COUNTS)
    x.insert(0, "player", np.asarray(names, object))
    return x


def share(x):
    return x / np.maximum(x.sum(axis=-1, keepdims=True), 1)


def heights(hist):
    """the 10, 25, 50, 75 and 90 % points of a row of LEVEL's classes"""
    c = np.cumsum(hist) / max(hist.sum(), 1e-9)
    low, high, out = np.r_[LEVEL[0] - 2, LEVEL], np.r_[LEVEL, LEVEL[-1] + 2], []
    for q in (0.1, 0.25, 0.5, 0.75, 0.9):
        i = min(int(np.searchsorted(c, q)), len(hist) - 1)
        before = c[i - 1] if i else 0
        out.append(low[i] + (q - before) / max(c[i] - before, 1e-9) * (high[i] - low[i]))
    return np.array(out)


def turns_of(g: pd.DataFrame, x: pd.Series) -> list[float]:
    """columns 42-58 of one player (hops and standing still as 1): from their rates against the bots'"""
    everyone, matches = g.sum(), max(g.games.sum(), 1)

    def rate(a, b):
        k = 5 * everyone[b] / matches
        return (x[a] + k * everyone[a] / everyone[b]) / (x[b] + k)

    out, taken = [], []
    for s, (bursts, mid, big, still, calm), (dwell, gain_mid, gain_big, gain_rest, take) in zip(SITUATIONS, BOTS, ((0.8, 0.86, 0.68, 2.5, 0.33), (1.3, 1.0, 0.53, 2.3, 0.36))):
        rest = np.clip(gain_rest * (rate(f"{s}_still", f"{s}_n") - still) / (calm - still), 0, 0.9)
        out += [(bursts / (rate(f"{s}_bursts", f"{s}_n") * 600)) ** 1.5 * dwell,
                np.clip(gain_mid * (rate(f"{s}_mid_one", f"{s}_mid") - mid) / (1 - mid), 0, 0.95), np.clip(gain_big * (rate(f"{s}_big_one", f"{s}_big") - big) / (1 - big), 0, 0.95),
                0.4 * rate(f"{s}_over", f"{s}_flicks"), rest, min(rate(f"{s}_same", f"{s}_pairs") + 0.12, 0.97)]
        taken.append(take * rest)
    return [*out, 1, 1, *taken, min(0.06 * rate("seen_still", "seen_n") / (everyone.seen_still / everyone.seen_n), 0.2)]


def cv(c: pd.DataFrame, players, strength: dict, old_rows: list[str], rated_games: dict | None = None) -> list[str]:
    """rated_games: matches to weigh a player by, if not all of theirs"""
    g = c.groupby("player")[COUNTS].sum().astype(float)
    games = g.games if rated_games is None else pd.Series({p: rated_games.get(p, 0) for p in g.index}, dtype=float)
    group = pd.Series({p: strength.get(p) or "mid" for p in g.index})
    groups = {b: g[(games >= 10) & (group == b)].sum() for b in ("low", "mid", "high")}
    nobody, rows = pd.Series(0.0, index=COUNTS), []
    for p in players:
        x, b = g.loc[p] if p in g.index else nobody, groups[strength.get(p) or "mid"]
        n = min(games.get(p, 0), x.games)
        w = n / (n + 5) if n >= 10 else 0

        def mix(first, size):
            at = COUNTS.index(first)
            return w * share(x.iloc[at:at + size].to_numpy()) + (1 - w) * share(b.iloc[at:at + size].to_numpy())

        row = []
        for s, middle in zip(SITUATIONS, BOTS_HEIGHT):
            for k in "yp":
                hand = mix(f"{s}_{k}0", 8)[:7]
                row += list(hand / max(hand.sum(), 1e-9))
            row.append(w * x[f"{s}_same"] / max(x[f"{s}_pairs"], 1) + (1 - w) * b[f"{s}_same"] / max(b[f"{s}_pairs"], 1))
            row += list(heights(mix(f"{s}_at0", 42)) - middle)
        row.append((w * x.flick_sum / max(x.flick_n, 1) + (1 - w) * b.flick_sum / max(b.flick_n, 1)) / BOTS_FLICK)
        rows.append([float(f"{v:.4f}") for v in row] + [float(f"{v:.4g}") for v in turns_of(g, x)])      # rounded here, as the older builds did
    shipped = {x.split()[0]: x for x in old_rows if x and x[0] != "#"}
    m = spread(np.array(rows))
    for i, p in enumerate(players):
        m[i, 53:55] = [float(v) for v in shipped[p].split()[54:56]] if p in shipped else 1
    return [x for k, x in shipped.items() if k == "_bot"] + [f"{p} " + " ".join(f"{v:.4f}" for v in m[i]) for i, p in enumerate(players)]


def spread(m: np.ndarray) -> np.ndarray:
    def away(x, low=None, high=None):
        y = x.mean(axis=0) + K * (x - x.mean(axis=0))
        return y if low is None and high is None else np.clip(y, low, high)

    def odds(x):
        x = np.clip(x, 1e-3, 1 - 1e-3)
        return np.log(x / (1 - x))

    out = m.copy()
    for s in (0, 20):
        for a in (s, s + 7):
            low = np.log(np.maximum(m[:, a:a + 7], 1e-5))
            y = np.exp(away(low - low.mean(axis=1, keepdims=True)))
            out[:, a:a + 7] = y / y.sum(axis=1, keepdims=True) * m[:, a:a + 7].sum(axis=1, keepdims=True)
        out[:, s + 14] = 1 / (1 + np.exp(-away(odds(m[:, s + 14]))))
        out[:, s + 15:s + 20] = np.sort(away(m[:, s + 15:s + 20]), axis=1)
    out[:, 40] = np.clip(np.exp(away(np.log(np.maximum(m[:, 40], 1e-6)))), 0.75, 1.8)
    for b in (41, 47):
        out[:, b] = np.clip(np.exp(away(np.log(np.maximum(m[:, b], 1e-6)))), 0.3, 2)
        for j, high in enumerate((0.95, 0.95, 0.5, 0.9, 0.97), 1):
            out[:, b + j] = np.clip(1 / (1 + np.exp(-away(odds(m[:, b + j])))), 0, high)
    out[:, 55:57] = away(m[:, 55:57])
    out[:, 57] = away(m[:, 57], 0, 0.4)
    return out
