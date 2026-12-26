"""Step "adv": how much a player goes forward, compared with what others do in the same spot, as one number.

Four kinds of moment, and going forward in each:
follow   an enemy they had noticed went out of sight: 75 units a second or more towards that place over the next 2 s
close    in a fight at a disadvantage (hurt, two in view and no mate near, the wrong gun for the distance): closing in at that speed over 1.5 s
push     an enemy comes into view: 150 units nearer 2 s later
quiet    nobody in view for 2 s, once a second: 150 units nearer the closest enemy 2 s later
What to expect comes from trees that learned on other people, map by map. The number is the mean of the measures, each weighted by how well half of
the matches foretells the other half.
"""
import time
import zlib
from pathlib import Path

import numpy as np
import pandas as pd
import pyarrow.parquet as pq

from aqbots.steps.map_state import read_bm
from aqbots.steps.tables import strengths

COLUMNS = ["game", "round", "frame", "round_t", "client", "player", "team", "x", "y", "z", "yaw", "health", "gun", "enemy_vis_n", "vis_enemy_d", "since_vis", "fired", "hits", "dmg_in"]
GUNS = {"m4": 1, "sniper": 2, "machn": 3, "shotg": 4, "cannon": 5}
STRENGTH = {"low": 0.0, "mid": 1.0, "high": 2.0}
SITUATION = ["own_start", "their_start", "gun", "main_gun", "hp", "mates", "foes", "t", "mates_level", "foes_level"]
PLACE = [*SITUATION, "x", "y", "z", "far", "bearing", "their_gun", "mate_far", "mates_near"]
KNOWS = {"follow": PLACE, "close": PLACE, "push": [*SITUATION, "way", "far", "first"], "quiet": [*SITUATION, "way", "far", "since"]}
CLASSES = {"own_start", "their_start", "gun", "main_gun", "their_gun"}
KEEP = ["player", "game", "kind", "forward", *dict.fromkeys(c for k in KNOWS.values() for c in k)]
MATCHES, CASES = 40, 20      # matches a player needs, and matches with such a moment for a measure to count
LIMIT = 2.5


def last_true(m: np.ndarray) -> np.ndarray:
    return np.maximum.accumulate(np.where(m, np.arange(len(m))[:, None], -9999), axis=0)


class Match:
    """one match as grids [frame, client]"""

    def __init__(self, d: pd.DataFrame, starts: np.ndarray, level: dict):
        d = d[(d.round_t > -4.6) & (d["round"] > d["round"].min())]
        self.ok = len(d) >= 500 and d.enemy_vis_n.notna().any()
        if not self.ok:
            return
        first, clients = int(d.frame.min()), np.sort(d.client.unique())
        n, m = int(d.frame.max()) - first + 1, len(clients)
        f, c = d.frame.to_numpy() - first, np.searchsorted(clients, d.client.to_numpy())

        def grid(k, empty=np.nan):
            g = np.full((n, m), empty, np.float32)
            g[f, c] = d[k].to_numpy(float) if np.isnan(empty) else np.nan_to_num(d[k].to_numpy(float), nan=empty)
            return g
        self.x, self.y, self.z, self.yaw, self.hp, self.since, seen_far = (grid(k) for k in ("x", "y", "z", "yaw", "health", "since_vis", "vis_enemy_d"))
        self.seen, fired, hits, damage, team = (grid(k, 0) for k in ("enemy_vis_n", "fired", "hits", "dmg_in", "team"))
        self.team, self.lives = team.astype(int), np.isfinite(self.x)
        shot = np.zeros((n, m), bool)
        shot[:-1] = fired[1:] > 0      # a shot is written down one frame late
        self.gun = np.zeros((n, m), int)
        self.gun[f, c] = d.gun.astype(str).map(GUNS).fillna(0).astype(int)
        self.round, self.t = np.full(n, -1), np.full(n, np.nan, np.float32)
        self.round[f], self.t[f] = d["round"], d.round_t
        self.player = d.groupby("client").player.agg(lambda v: v.astype(str).mode().iloc[0]).to_numpy()
        self.known = np.array([p[:1] == "p" for p in self.player])
        levels = np.array([level.get(p, np.nan) for p in self.player])

        lives, team = self.lives, self.team
        self.sees = (self.seen > 0) & lives
        away = np.hypot(self.x[:, :, None] - self.x[:, None], self.y[:, :, None] - self.y[:, None])
        both, mate = lives[:, :, None] & lives[:, None], team[:, :, None] == team[:, None]
        self.to_mates = np.where(both & mate & ~np.eye(m, dtype=bool), away, np.inf)
        self.to_foes = np.where(both & ~mate, away, np.inf)
        off = np.abs(self.to_foes - seen_far[:, :, None])
        off[~np.isfinite(off)] = np.inf
        self.foe = np.where(self.sees & (off.min(axis=2) < 3), off.argmin(axis=2), -1)      # the one in view, known by the distance
        yaw = np.radians(self.yaw)[:, :, None]
        dx, dy = self.x[:, None] - self.x[:, :, None], self.y[:, None] - self.y[:, :, None]
        ahead = (np.cos(yaw) * dx + np.sin(yaw) * dy >= np.cos(np.pi / 4) * np.maximum(np.hypot(dx, dy), 1)) & np.isfinite(self.to_foes)
        self.ahead = ahead.sum(axis=2)
        self.facing = (self.foe >= 0) & np.take_along_axis(ahead, np.maximum(self.foe, 0)[:, :, None], 2)[:, :, 0]
        self.noticed = (self.foe >= 0) & (self.facing | shot)
        self.mates, self.foes, hurt = (np.zeros((n, m), t) for t in (int, int, bool))
        for t in (1, 2):
            there = (lives & (team == t)).sum(axis=1)[:, None]
            self.mates += np.where(team == t, there, 0)
            self.foes += np.where(team == 3 - t, there, 0)
            landed = ((hits > 0) & (team == 3 - t)).any(axis=1)
            landed[1:] |= landed[:-1].copy()
            hurt |= (damage >= 3) & lives & (team == t) & landed[:, None]
        self.mates -= lives
        self.fights = (self.sees & shot) | hurt
        self.run = np.arange(n)[:, None] - np.maximum(last_true(~self.sees), -1)      # frames in view without a break

        self.start, self.end = np.full(n, -1), np.full(n, -1)
        self.way = np.full((n, m), np.nan, np.float32)
        self.about = {}      # round -> per client: own start, theirs, main gun, mates' and enemies' level
        for r in np.unique(self.round[self.round >= 0]):
            a0 = np.flatnonzero(self.round == r)
            live = a0[self.t[a0] >= 0]
            if len(live) < 20:
                continue
            a, b = live[0], live[-1]
            side = np.array([(v[v > 0][0] if (v > 0).any() else 0) for v in team[a0[0]:b + 1].T])
            spot = {t: np.array([np.median(q[a0[0], (side == t) & lives[a0[0]]]) for q in (self.x, self.y, self.z)]) for t in (1, 2) if ((side == t) & lives[a0[0]]).any()}
            if len(spot) < 2 or min((side == 1).sum(), (side == 2).sum()) < 3:
                continue
            self.start[a:b + 1], self.end[a:b + 1] = a, b
            near = {t: int(((starts - p) ** 2).sum(axis=1).argmin()) for t, p in spot.items()}
            info = np.full((m, 5), np.nan)
            for j in np.flatnonzero(side > 0):
                own, their = spot[side[j]], spot[3 - side[j]]
                u = (their - own)[:2]
                self.way[a:b + 1, j] = ((self.x[a:b + 1, j] - own[0]) * u[0] + (self.y[a:b + 1, j] - own[1]) * u[1]) / max(float(u @ u), 1)
                g = self.gun[a:b + 1, j][lives[a:b + 1, j]]
                main = np.bincount(g[g > 0]).argmax() if (g > 0).sum() > 0.3 * len(g) else 0
                means = [q[np.isfinite(q)].mean() if np.isfinite(q).any() else np.nan for q in (levels[(side == side[j]) & (np.arange(m) != j)], levels[side == 3 - side[j]])]
                info[j] = near[side[j]], near[3 - side[j]], main, *means
            self.about[int(r)] = info

    def rows(self, kind, f, j, forward, far, **more) -> pd.DataFrame:
        i = np.array([self.about[int(r)][k] for r, k in zip(self.round[f], j)]).reshape(len(f), 5)
        hp = np.nan_to_num(self.hp[f, j]) if kind in ("push", "quiet") else np.clip(np.nan_to_num(self.hp[f, j], nan=100), 0, 100)
        return pd.DataFrame(dict(player=self.player[j], kind=kind, forward=forward, own_start=i[:, 0], their_start=i[:, 1], main_gun=i[:, 2], mates_level=i[:, 3], foes_level=i[:, 4],
                                 gun=self.gun[f, j], hp=hp, mates=self.mates[f, j], foes=self.foes[f, j], t=self.t[f], way=self.way[f, j], far=far, **more))

    def toward(self, f, j, x, y, wait, long):
        """from f + wait on for so many frames, or until death or the round's end: units a second towards a place, and whether that says something"""
        end, i = self.end[f], np.arange(len(f))
        a = np.minimum(f + wait, end)
        gone = ~self.lives[a, j] | (f + wait > end)
        a = np.where(self.lives[a, j], a, np.maximum(a - 2, 0))
        g = a[:, None] + np.arange(1, long + 1)
        fine = np.logical_and.accumulate((g <= end[:, None]) & self.lives[np.minimum(g, len(self.t) - 1), j[:, None]] & ~gone[:, None], axis=1)
        last = a + fine.sum(axis=1)
        g = np.minimum(g, len(self.t) - 1)
        reach = np.where(fine, np.hypot(self.x[g, j[:, None]] - self.x[a, j][:, None], self.y[g, j[:, None]] - self.y[a, j][:, None]), 0).max(axis=1)
        seconds = np.maximum((last - a) / 10, 1e-6)
        dx, dy = x - self.x[a, j], y - self.y[a, j]
        speed = ((self.x[last, j] - self.x[a, j]) * dx + (self.y[last, j] - self.y[a, j]) * dy) / np.maximum(np.hypot(dx, dy), 1) / seconds
        sane = reach <= 800 * seconds      # else they were moved, not walking
        return speed, fine[i, -1] & sane, (seconds >= 0.45) & sane

    def place(self, f, j, x, y, gun) -> dict:
        n = np.stack([((self.gun == g) & self.lives & (self.start >= 0)[:, None]).cumsum(axis=0) for g in range(1, 6)])
        had = n[:, f, j] - np.where(self.start[f] > 0, n[:, self.start[f] - 1, j], 0)
        main = np.where(had.sum(axis=0) > 0.3 * (f - self.start[f] + 1), had.argmax(axis=0) + 1, 0)      # up to now
        to = self.to_mates[f, j]
        return dict(x=self.x[f, j], y=self.y[f, j], z=self.z[f, j], bearing=np.degrees(np.arctan2(y - self.y[f, j], x - self.x[f, j])), their_gun=gun,
                    mate_far=np.minimum(to.min(axis=1), 4000), mates_near=(to <= 600).sum(axis=1), main=main)

    def follow(self) -> pd.DataFrame:
        s = self.sees
        gone = np.zeros_like(s)
        gone[1:] = ~s[1:] & s[:-1] & self.lives[1:] & (self.run[:-1] >= 3) & ((self.end[1:] >= 0) & (self.start[1:] == self.start[:-1]))[:, None]
        f, j = np.nonzero(gone & self.known)
        e = self.foe[f - 1, j]
        fine, knew = (e >= 0) & self.lives[f, e], np.zeros(len(f), bool)
        for k in range(1, 11):
            g = np.maximum(f - k, 0)
            knew |= self.noticed[g, j] & (self.foe[g, j] == e) & (f - k >= self.start[f])
        x, y = self.x[f - 1, e], self.y[f - 1, e]
        far = np.hypot(x - self.x[f, j], y - self.y[f, j])
        k = np.flatnonzero(fine & knew & (far >= 150))
        k = k[apart(f[k], j[k], 20)]
        f, j, e, x, y, far = (v[k] for v in (f, j, e, x, y, far))
        speed, whole, _ = self.toward(f, j, x, y, 1, 20)
        p = self.place(f, j, x, y, self.gun[f - 1, e])
        return self.rows("follow", f, j, speed >= 75, far, **p)[whole]

    def close(self) -> pd.DataFrame:
        n = len(self.t)
        at, start = np.arange(n), np.maximum(self.start, 0)
        c = np.vstack([np.zeros((1, self.fights.shape[1]), int), self.fights.cumsum(axis=0)])
        fight = self.sees & self.facing & (c[1:] - c[np.maximum(at - 9, start)] > 0) & (self.end >= 0)[:, None] & self.known
        hurt = (self.hp <= 50) & (self.hp > 0)
        alone = (np.maximum(self.seen + self.ahead - self.foes, 1) >= 2) & ((self.to_mates <= 600).sum(axis=2) == 0)
        f, j = np.nonzero(fight)
        e = self.foe[f, j]
        own, their, far, wrong = self.gun[f, j], self.gun[f, e], self.to_foes[f, j, e], np.zeros_like(fight)
        wrong[f, j] = ((own != 2) & (their == 2) & (far > 1000)) | ((own == 2) & (their != 2) & (far < 300)) | (np.isin(own, (0, 4, 5)) & (far > 700))
        bad = fight & (hurt | alone | wrong)
        c = np.vstack([np.zeros((1, bad.shape[1]), int), bad.cumsum(axis=0)])
        f, j = np.nonzero(bad & (c[at] - c[np.maximum(at - 30, start)] == 0))      # the first such frame in 3 s
        e = self.foe[f, j]
        x, y, end = self.x[f, e], self.y[f, e], self.end[f]
        stays = self.lives[np.minimum(f + 1, end), j] & self.lives[np.minimum(f + 2, end), j] & (f + 2 <= end)
        speed, _, some = self.toward(f, j, x, y, 2, 15)
        p = self.place(f, j, x, y, self.gun[f, e])
        return self.rows("close", f, j, speed >= 75, self.to_foes[f, j, e], **p)[stays & some]

    def nearer(self, f, j, e, far) -> np.ndarray:
        """150 units closer to where that enemy was, 2 s later and still in the round"""
        g = np.minimum(f + 20, self.end[f])
        way = ((self.x[g, j] - self.x[f, j]) * (self.x[f, e] - self.x[f, j]) + (self.y[g, j] - self.y[f, j]) * (self.y[f, e] - self.y[f, j])) / np.maximum(far, 1)
        return self.lives[g, j] & (f + 20 <= self.end[f]) & (way >= 150)

    def push(self) -> pd.DataFrame:
        s, before = self.sees, np.full_like(self.since, np.nan)
        before[1:] = self.since[:-1]
        new = np.zeros_like(s)
        new[1:] = s[1:] & ~s[:-1] & self.lives[:-1]
        f, j = np.nonzero(new & ((self.end >= 0) & (self.t >= 0.5))[:, None] & (np.isnan(before) | (before >= 1)) & self.known & (self.foe >= 0))
        e = self.foe[f, j]
        far = self.to_foes[f, j, e]
        return self.rows("push", f, j, self.nearer(f, j, e, far), far, first=np.isnan(before[f, j]))

    def quiet(self) -> pd.DataFrame:
        """only with as many alive on both sides"""
        since = np.minimum(np.nan_to_num(self.since, nan=99), 99)
        on = (self.end >= 0) & (np.abs(self.t - np.round(self.t)) < 0.05) & (np.round(self.t) >= 3)
        f, j = np.nonzero(on[:, None] & self.lives & self.known & ~(self.seen > 0) & (since >= 2) & (self.foes > 0) & (self.mates + 1 == self.foes))
        e = self.to_foes[f, j].argmin(axis=1)
        far = self.to_foes[f, j, e]
        return self.rows("quiet", f, j, self.nearer(f, j, e, far), far, since=since[f, j])


def apart(f, j, frames: int) -> np.ndarray:
    """one moment in so many frames per player"""
    keep, last = [], {}
    for i, (a, b) in enumerate(zip(f, j)):
        if a - last.get(b, -99) >= frames:
            keep.append(i)
            last[b] = a
    return np.array(keep, int)


def moments(d: pd.DataFrame, starts: np.ndarray, level: dict) -> pd.DataFrame:
    m = Match(d, starts, level)
    if not m.ok or not m.about:
        return pd.DataFrame(columns=KEEP)
    x = pd.concat([m.follow(), m.close(), m.push(), m.quiet()], ignore_index=True)
    if "main" in x:      # in follow and close: the main gun up to then
        x["main_gun"] = x.main.fillna(x.main_gun)
    x = x[x.own_start.notna()].assign(game=str(d.game.iloc[0])).reindex(columns=KEEP)
    x["forward"] = x.forward.astype(float)
    return x


def expected(x: pd.DataFrame, knows: list[str]) -> np.ndarray:
    """how often others go forward in the same spot: trees of four quarters of the players, each asked about the quarter it hasn't seen"""
    from sklearn.ensemble import HistGradientBoostingRegressor
    a, y, part = x[knows].to_numpy(np.float32), x.forward.to_numpy(float), x.player.str[1:].astype(int).to_numpy() % 4
    out, rng = np.full(len(x), y.mean()), np.random.default_rng(0)
    for i in range(4):
        rows = rng.permutation(np.flatnonzero(part != i))[:120_000]
        if len(rows) < 200 or not (part == i).any():
            continue
        trees = HistGradientBoostingRegressor(max_iter=80, learning_rate=0.12, max_leaf_nodes=15, min_samples_leaf=max(30, len(rows) // 800), l2_regularization=5.0,
                                              categorical_features=[k for k, c in enumerate(knows) if c in CLASSES], early_stopping=False, random_state=0).fit(a[rows], y[rows])
        out[part == i] = trees.predict(a[part == i])
    return out


def beyond(x: pd.DataFrame) -> pd.DataFrame:
    """one map's moments -> per player, match and measure: how many, and how much more often forward than expected"""
    out = []
    for kind, q in x.groupby("kind"):
        q = q.reset_index(drop=True)
        measure = kind + (" " + np.sign(q.mates + 1 - q.foes).map({-1: "behind", 0: "even", 1: "ahead"}) if kind == "follow" else "")
        out.append(q[["player", "game"]].assign(measure=measure, n=1.0, forward=q.forward, more=q.forward - expected(q, KNOWS[kind])))
    return pd.concat(out).groupby(["measure", "player", "game"], as_index=False)[["n", "forward", "more"]].sum()


def drive(c: pd.DataFrame, say=print, matches: int = MATCHES) -> pd.Series:
    """the one number, in standard deviations between players, pulled to 0 by how sure it is"""
    games = c.groupby("player").game.nunique()
    c = c[c.player.isin(games.index[games >= matches])]
    rng, value, sure = np.random.default_rng(2), {}, {}
    for m, q in c.groupby("measure"):
        per = {p: v[["more", "n"]].to_numpy() for p, v in q.groupby("player") if len(v) >= max(2, CASES * matches // MATCHES)}
        if len(per) < 3:
            continue
        r = []
        for _ in range(100):
            halves = [[v[k].sum(axis=0) for k in np.array_split(rng.permutation(len(v)), 2)] for v in per.values()]
            h = np.array(halves)
            r.append(np.corrcoef((h[..., 0] / h[..., 1]).T)[0, 1])
        r = max(float(np.mean(r)), 0)
        sure[m] = 2 * r / (1 + r)
        value[m] = pd.Series({p: v[:, 0].sum() / v[:, 1].sum() for p, v in per.items()})
        say(f"adv: {m:13} forward {q.forward.sum() / q.n.sum():.3f} of the time, half v half {r:.2f}, {len(per)} players")
    if not sure or not sum(sure.values()):
        return pd.Series(dtype=float)
    weight = pd.Series(sure)

    def one(v):
        z = (v - v.mean()) / v.std()
        return (z * weight).sum(axis=1) / (z.notna() * weight).sum(axis=1)
    half = c.game.map(lambda g: zlib.crc32(g.encode()) % 2)
    a, b = (one((s.more / s.n).unstack(0).reindex(columns=weight.index)) for s in (c[half == k].groupby(["measure", "player"])[["more", "n"]].sum() for k in (0, 1)))
    r = max(a.corr(b), 0)
    say(f"adv: all in one number, half v half {r:.2f}")
    t = one(pd.DataFrame(value))
    return ((t - t.mean()) / t.std() * 2 * r / (1 + r)).clip(-LIMIT, LIMIT)


def lines(z: pd.Series, players: list[str], shipped: list[str]) -> list[str]:
    """player, going forward, and the share of holding: that one comes from the older file, as it takes ways over the map that aren't here yet"""
    old = {x.split()[0]: x.split() for x in shipped if x[:1] == "p"}
    return [f"{p} {z[p] if p in z else float(old[p][1]):.3f} {float(old[p][2]) if p in old else 0:.3f}" for p in players if p in z or p in old]


def count(home: Path, nets: Path, say=print) -> pd.DataFrame:
    level, out, start = {p: STRENGTH[s] for p, s in (strengths(home) or {}).items()}, [], time.time()
    for m, q in pd.read_parquet(home / "games.parquet").groupby("map"):
        f, known, x = pq.ParquetFile(home / "frames" / f"{m}.parquet"), set(q.game), []
        if not (nets / f"{m}.bm").exists():
            say(f"{m}: left out, it has no network in {nets}")
            continue
        starts = read_bm((nets / f"{m}.bm").read_bytes())["starts"]
        for i in range(f.num_row_groups):
            for g, d in f.read_row_group(i, columns=COLUMNS).to_pandas().groupby("game", observed=True):
                if g in known:
                    x.append(moments(d.assign(player=d.player.astype(str).str.split("~").str[0]), starts, level))
        x = pd.concat([v for v in x if len(v)] or [pd.DataFrame(columns=KEEP)], ignore_index=True)
        if len(x):
            out.append(beyond(x))
        say(f"{m}: {len(known)} matches read, {len(x)} moments, {time.time() - start:.0f} s", flush=True)
    return pd.concat(out, ignore_index=True) if out else pd.DataFrame(columns=["measure", "player", "game", "n", "forward", "more"])
