"""Network "view": how the view moves, a tenth of a second at a time, towards where the bot wants to look (bot_lp_file, lp-n1.txt).

A small network with 16 numbers of its own per player. In: the last six turns, where the view is headed and for how long, the enemy in sight, the last place one was
seen, the way ahead, the body, the gun. Out: the size class of the next turn sideways, then of the one up or down given that. The size within a class is drawn
from people's own. Half of what it learns from has its past turns shaken and three in ten a target a little off, as the game never follows it exactly.
A table on top (calibrate) corrects what adds up when the network lives off its own turns: too many turns back, too little rest.
"""
import time

import numpy as np
import pandas as pd
import torch
import torch.nn.functional as F
from torch import nn

COLUMNS = ["game", "round", "client", "frame", "round_t", "player", "team", "x", "y", "z", "vx", "vy", "vz", "speed", "ducked", "yaw", "pitch", "health",
           "enemy_vis_n", "vis_enemy_d", "fired", "gun"]
GUNS = {"m4": 0, "sniper": 1, "machn": 2, "shotg": 3, "cannon": 3}
SIDE = np.array([0.05, 0.15, 0.3, 0.5, 0.75, 1, 1.5, 2, 3, 4, 5, 6, 7.5, 9, 11, 13, 15, 18, 20, 25, 30, 40, 50, 60, 80, 100, 130, 180.0])
UP = np.array([0.05, 0.15, 0.3, 0.6, 1, 1.5, 2.5, 4, 6, 9, 13, 20, 30, 90.0])
SIDES, UPS = 2 * len(SIDE) - 1, 2 * len(UP) - 1      # rest, then each size to the left and to the right
PAST, INPUTS, OWN, WIDTH, MIDDLE, SIZES, STATES = 6, 53, 16, 384, 128, 32, 8
EYE, CHEST = 22.0, 11.0
CONTEXT = ["to_side", "to_up", "held", "sees", "enemy_side", "enemy_up", "enemy_far", "enemy_turn", "seen_side", "seen_up", "seen_ago", "way", "way_speed",
           "vx", "vy", "vz", "speed", "ducked", "gun", "fired", "health", "round_t", "yaw", "pitch"]


def wrap(x):
    return (x + 180.0) % 360.0 - 180.0


def full_rounds(d: pd.DataFrame) -> pd.DataFrame:
    """without the first round and those whose clock was set back"""
    d = d.sort_values(["client", "round", "frame"], kind="stable")
    back = d.groupby(["client", "round"], observed=True).round_t.diff() < -0.5
    return d[~d["round"].isin([d["round"].min(), *d["round"][back].unique()])]


def rests(yaw, pitch, small) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """stretches where the view stays within 3 degrees in steps under 1.5 -> which one each row is in (-1: none), and their middles"""
    of, middles, i, n = np.full(len(yaw), -1), [], 0, len(yaw)
    y, p, s = yaw.tolist(), pitch.tolist(), [*small.tolist(), False]
    while i < n:
        if not s[i + 1]:
            i += 1
            continue
        j, a, b = i + 1, y[i], p[i]
        while s[j] and abs(y[j] - y[i]) < 3.0 and abs(p[j] - p[i]) < 3.0:
            a, b, j = a + y[j], b + p[j], j + 1
        of[i:j] = len(middles)
        middles.append((a / (j - i), b / (j - i)))
        i = j
    m = np.array(middles).reshape(-1, 2)
    return of, m[:, 0], m[:, 1]


def context(d: pd.DataFrame, players) -> pd.DataFrame:
    """one game's frames -> what the network sees at each of these players' frames, and the turn that followed (side, up; nan at a stretch's end)"""
    d = full_rounds(d)
    v = {c: d[c].to_numpy(float) for c in COLUMNS if c not in ("game", "player", "gun")}
    n, i = len(d), np.arange(len(d))
    if not n:
        return pd.DataFrame(columns=["player", "run", "side", "up", *CONTEXT])
    same = np.r_[False, (np.diff(v["client"]) == 0) & (np.diff(v["round"]) == 0) & (np.diff(v["frame"]) == 1)]
    run, first = np.cumsum(~same) - 1, np.maximum.accumulate(np.where(same, 0, i))
    last = (np.r_[np.flatnonzero(~same)[1:], n] - 1)[run]
    yaw, pitch = v["yaw"], wrap(v["pitch"])
    turn, nod = (np.where(same, np.r_[0.0, x], 0.0) for x in (wrap(np.diff(yaw)), np.diff(pitch)))
    total = np.cumsum(turn)
    whole = yaw[first] + (total - total[first])      # yaw without the jump at 180
    of, mid_side, mid_up = rests(whole, pitch, same & (np.abs(np.r_[0.0, np.diff(whole)]) < 1.5) & (np.abs(nod) < 1.5))
    # the view is headed for the next rest of the stretch, else for where the stretch ends
    nxt = np.minimum.accumulate(np.where(of >= 0, i, n)[::-1])[::-1]
    nxt = np.r_[nxt[1:], n]
    rest = nxt <= last
    k = of[np.minimum(nxt, n - 1)]
    to_side, to_up = (np.where(i == last, np.nan, np.where(rest, m[k] if len(m) else np.nan, end[last])) for m, end in ((mid_side, whole), (mid_up, pitch)))
    to_side = wrap(to_side)
    new = ~same | np.r_[True, np.abs(wrap(np.diff(to_side))) > 1.0]
    held = i - np.maximum.accumulate(np.where(new, i, 0))
    # the enemy in sight is the one at the distance the frames give
    frames, f = np.unique(v["frame"], return_inverse=True)
    clients, c = np.unique(v["client"], return_inverse=True)
    at = np.full((4, len(frames), len(clients)), np.nan)
    for a, col in zip(at, ("x", "y", "z", "team")):
        a[f, c] = v[col]
    dx, dy = at[0][f] - v["x"][:, None], at[1][f] - v["y"][:, None]
    far = np.sqrt(dx * dx + dy * dy)
    enemy = np.isin(at[3][f], (1, 2)) & (at[3][f] != v["team"][:, None]) & np.isfinite(far)
    sees = np.nan_to_num(v["enemy_vis_n"])
    match = enemy & (np.abs(far - np.nan_to_num(v["vis_enemy_d"], nan=-1e9)[:, None]) < 0.5)
    ok, who = match.any(axis=1) & (sees > 0), match.argmax(axis=1)

    def aim(row):
        """from each row's eyes to the enemy as they stood at row"""
        x, y, z = (a[f[row], who[row]] for a in at[:3])
        flat = np.hypot(x - v["x"], y - v["y"])
        return np.degrees(np.arctan2(y - v["y"], x - v["x"])), -np.degrees(np.arctan2(z + CHEST - (v["z"] + EYE), flat)), flat

    enemy_side, enemy_up, enemy_far = (np.where(ok, x, np.nan) for x in aim(i))
    seen = np.maximum.accumulate(np.where(ok, i, -1))
    had = (seen >= first) & (seen >= 0)
    seen_side, seen_up, _ = (np.where(had, x, np.nan) for x in aim(np.maximum(seen, 0)))
    kept = same & ok & np.r_[False, ok[:-1]] & (who == np.r_[-1, who[:-1]])
    then = np.minimum(i + 10, last)
    wx, wy = v["x"][then] - v["x"], v["y"][then] - v["y"]
    way_speed = np.where(then > i, np.hypot(wx, wy) / np.maximum(then - i, 1) * 10.0, 0.0)
    x = pd.DataFrame({
        "player": d.player.astype(str).to_numpy(), "run": run, "side": np.where(i == last, np.nan, np.r_[turn[1:], 0.0]), "up": np.where(i == last, np.nan, np.r_[nod[1:], 0.0]),
        "to_side": to_side, "to_up": to_up, "held": held, "sees": sees, "enemy_side": enemy_side, "enemy_up": enemy_up, "enemy_far": enemy_far,
        "enemy_turn": np.where(kept, wrap(enemy_side - np.r_[0.0, enemy_side[:-1]]), 0.0), "seen_side": seen_side, "seen_up": seen_up,
        "seen_ago": np.where(had, (v["frame"] - v["frame"][np.maximum(seen, 0)]) / 10.0, np.nan), "way": np.where(way_speed > 1.0, np.degrees(np.arctan2(wy, wx)), np.nan),
        "way_speed": way_speed, **{k: v[k] for k in ("vx", "vy", "vz", "speed", "ducked", "fired", "health", "round_t")}, "yaw": yaw, "pitch": pitch,
        "gun": d.gun.astype(str).map(GUNS).fillna(4).to_numpy(float)})
    return x[x.player.isin(players)].reset_index(drop=True)


def small(x):
    return np.sign(x) * np.log1p(np.abs(x))


def inputs(c: dict, yaw, pitch, past_side, past_up, known) -> np.ndarray:
    """c: CONTEXT columns; yaw, pitch: the view now; past_*: the last PAST turns, newest first, of which known are there"""
    zero = np.nan_to_num
    a, b, there = wrap(c["to_side"] - yaw), c["to_up"] - pitch, np.isfinite(c["to_side"])
    a, b, sees, seen, moves = zero(a), zero(b), c["sees"] > 0, np.isfinite(c["seen_side"]), np.isfinite(c["way"])
    es, eu = (np.where(sees, zero(x), 0.0) for x in (wrap(c["enemy_side"] - yaw), c["enemy_up"] - pitch))
    ss, su = (np.where(seen, zero(x), 0.0) for x in (wrap(c["seen_side"] - yaw), c["seen_up"] - pitch))
    w, r, vx, vy = np.radians(np.where(moves, zero(wrap(c["way"] - yaw)), 0.0)), np.radians(yaw), zero(c["vx"]), zero(c["vy"])
    one = np.ones(len(yaw))
    return np.column_stack([
        small(past_side) / 3, small(past_up) / 3, np.arange(PAST)[None] < known[:, None],
        small(a) / 3, small(b) / 3, a / 90, there, pitch / 45, np.minimum(c["held"], 20) / 10,
        sees, np.minimum(c["sees"], 3) / 3, small(es) / 3, small(eu) / 3, es / 90, np.where(sees, np.log(np.maximum(zero(c["enemy_far"]), 50)) / 7, 0),
        np.where(sees, small(c["enemy_turn"]) / 3, 0),
        seen, small(ss) / 3, small(su) / 3, np.where(seen, np.log1p(zero(c["seen_ago"])) / 3, 0),
        np.where(moves, np.cos(w), 0), np.where(moves, np.sin(w), 0), np.minimum(c["way_speed"], 600) / 400,
        (vx * np.cos(r) + vy * np.sin(r)) / 400, (-vx * np.sin(r) + vy * np.cos(r)) / 400, np.clip(zero(c["vz"]) / 300, -2, 2), zero(c["speed"]) / 400,
        zero(c["ducked"]), zero(c["fired"]), np.eye(5)[c["gun"].astype(int)],
        zero(c["health"]) / 100, np.log1p(np.maximum(zero(c["round_t"]), 0)) / 5, 0 * one, one]).astype(np.float32)


def size_class(x, cuts):
    """0 under the first cut, then 1 and 2 for the first size (up, down), 3 and 4 for the next ..."""
    k = np.clip(np.searchsorted(cuts, np.abs(x), side="right") - 1, 0, len(cuts) - 2)
    return np.where(np.abs(x) < cuts[0], 0, 1 + 2 * k + (x < 0)).astype(np.int64)


def sizes(x, cuts) -> np.ndarray:
    k = size_class(x, cuts)
    return np.stack([np.quantile(np.abs(x[k == j]), (np.arange(SIZES) + 0.5) / SIZES) if (k == j).any() else np.zeros(SIZES) for j in range(2 * len(cuts) - 1)])


class Net(nn.Module):
    """row `players` of own stands for nobody in particular"""

    def __init__(self, players: int):
        super().__init__()
        self.own = nn.Embedding(players + 1, OWN)
        self.one, self.two, self.three = nn.Linear(INPUTS + OWN, WIDTH), nn.Linear(WIDTH + OWN, WIDTH), nn.Linear(WIDTH, WIDTH)
        self.side, self.middle, self.up = nn.Linear(WIDTH, SIDES), nn.Linear(WIDTH + SIDES, MIDDLE), nn.Linear(MIDDLE, UPS)

    def body(self, x, who):
        e = self.own(who)
        h = F.gelu(self.two(torch.cat([F.gelu(self.one(torch.cat([x, e], 1))), e], 1)))
        return h + F.gelu(self.three(h))

    def nod(self, h, side):
        return self.up(F.gelu(self.middle(torch.cat([h, F.one_hot(side, SIDES).float()], 1))))

    def forward(self, x, who, side):
        h = self.body(x, who)
        return self.side(h), self.nod(h, side)


class Rows:
    """the contexts of many matches, one after the other; draws inputs for any of the rows"""

    def __init__(self, x: pd.DataFrame, players: list[str]):
        """x: context() of the matches with `run` made unique, in order"""
        self.c = {k: x[k].to_numpy(np.float32) for k in CONTEXT}
        self.side, self.up = x.side.to_numpy(np.float32), x.up.to_numpy(np.float32)
        self.who = x.player.map({p: k for k, p in enumerate(players)}).to_numpy(np.int64)
        i, start = np.arange(len(x)), np.r_[True, np.diff(x.run.to_numpy()) != 0]
        self.starts, self.age = np.flatnonzero(start), i - np.maximum.accumulate(np.where(start, i, 0))
        self.good = np.isfinite(self.side) & np.isfinite(self.up) & (np.abs(np.nan_to_num(self.up)) < 90)
        self.side_class, self.up_class = size_class(np.nan_to_num(self.side), SIDE), size_class(np.nan_to_num(self.up), UP)

    def past(self, i):
        return *(np.stack([np.where(self.age[i] >= k, np.nan_to_num(t[np.maximum(i - k, 0)]), 0.0) for k in range(1, PAST + 1)], 1).astype(float) for t in (self.side, self.up)), \
            np.minimum(self.age[i], PAST)

    def draw(self, i, rng=None):
        side, up, known = self.past(i)
        c = {k: x[i].astype(float) for k, x in self.c.items()}
        if rng is not None:
            m = rng.random(len(i)) < 0.5
            for t, add in ((side, 0.3), (up, 0.2)):
                t[m] = t[m] * rng.lognormal(0, 0.25, (m.sum(), PAST)) + rng.normal(0, add, (m.sum(), PAST)) * (t[m] != 0)
            m = (rng.random(len(i)) < 0.3) & np.isfinite(c["to_side"])
            c["to_side"][m] += rng.normal(0, 1.0, m.sum())
            c["to_up"][m] += rng.normal(0, 0.5, m.sum())
            c["held"][m & (rng.random(len(i)) < 0.3)] = 0
        return inputs(c, c["yaw"], c["pitch"], side, up, known)


def loss(net: Net, r: Rows, i, nobody=False) -> tuple[float, float]:
    """per turn, how badly the network guesses the class sideways and up (nats)"""
    out = np.zeros(2)
    net.eval()
    with torch.no_grad():
        for j in np.array_split(i, max(1, len(i) // 20_000)):
            a, b, who = torch.from_numpy(r.side_class[j]), torch.from_numpy(r.up_class[j]), torch.from_numpy(r.who[j])
            s, u = net(torch.from_numpy(r.draw(j)), torch.full_like(who, net.own.num_embeddings - 1) if nobody else who, a)
            out += [F.cross_entropy(s, a, reduction="sum").item(), F.cross_entropy(u, b, reduction="sum").item()]
    net.train()
    return tuple(out / max(len(i), 1))


def learn(r: Rows, held: Rows, players: int, epochs=5, batch=4096, rate=2e-3, say=print) -> Net:
    torch.manual_seed(1)
    net, rng, shake, start = Net(players), np.random.default_rng(3), np.random.default_rng(11), time.time()
    rows, check = np.flatnonzero(r.good), np.flatnonzero(held.good)
    check, steps = np.sort(rng.permutation(check)[:200_000]), len(rows) // batch
    if not steps or not len(check):
        raise ValueError(f"too little to learn from: {len(rows)} turns, {len(check)} held back")
    opt = torch.optim.AdamW(net.parameters(), lr=rate, weight_decay=1e-4)
    plan = torch.optim.lr_scheduler.OneCycleLR(opt, max_lr=rate, total_steps=epochs * steps, pct_start=0.05)
    for e in range(epochs):
        order = rng.permutation(rows)
        for k in range(steps):
            i = np.sort(order[k * batch:(k + 1) * batch])
            who, a = torch.from_numpy(r.who[i]), torch.from_numpy(r.side_class[i])
            s, u = net(torch.from_numpy(r.draw(i, shake)), torch.where(torch.rand(len(i)) < 0.1, players, who), a)
            bad = F.cross_entropy(s, a) + F.cross_entropy(u, torch.from_numpy(r.up_class[i]))
            opt.zero_grad()
            bad.backward()
            opt.step()
            plan.step()
        (s, u), (n, _) = loss(net, held, check), loss(net, held, check, nobody=True)
        say(f"round {e + 1} of {epochs}: on matches held back {s:.4f} sideways ({n:.4f} without knowing who), {u:.4f} up, {time.time() - start:.0f} s", flush=True)
    return net


def state(sees, turn):
    """enemy in sight or not, by the size of the turn before"""
    return (sees > 0) * 4 + np.digitize(np.abs(turn), (1, 5, 15))


def last_way(past):
    big = np.abs(past) >= 1.0
    return np.where(big.any(1), np.sign(past[np.arange(len(past)), big.argmax(1)]), 0).astype(int)


def against(k, way):
    """a class sideways told as going on or turning back"""
    s = np.where(k == 0, 0, np.where(k % 2 == 1, 1, -1))
    return np.where(k == 0, 0, 1 + 2 * ((k - 1) // 2) + ((way != 0) & (s != way)))


def by_way(t) -> np.ndarray:
    """state x (on, back) table -> state x way (-1, 0, 1) x class"""
    return np.stack([t[:, against(np.arange(SIDES), np.full(SIDES, w))] for w in (-1, 0, 1)], 1)


def live(net: Net, r: Rows, sizes_side, sizes_up, table, seed: int):
    """every stretch from its first view on, by the network's own turns -> state, class sideways (on, back) and up of each row"""
    gen, rng, n = torch.Generator().manual_seed(seed), np.random.default_rng(seed), len(r.who)
    long = np.diff(np.r_[r.starts, n])
    o = np.argsort(-long, kind="stable")
    starts, long, out = r.starts[o], long[o], np.zeros((3, n), int)
    yaw, pitch = r.c["yaw"][starts].astype(float), r.c["pitch"][starts].astype(float)
    side, up, lean, nod = np.zeros((len(starts), PAST)), np.zeros((len(starts), PAST)), by_way(table[0]), table[1]
    with torch.no_grad():
        for k in range(long[0]):
            m = int((long > k).sum())
            i, who = starts[:m] + k, torch.from_numpy(r.who[starts[:m]])
            c = {q: x[i].astype(float) for q, x in r.c.items()}
            h = net.body(torch.from_numpy(inputs(c, yaw[:m], pitch[:m], side[:m], up[:m], np.full(m, min(k, PAST)))), who)
            s, w = state(c["sees"], side[:m, 0]), last_way(side[:m])
            a = torch.multinomial(F.softmax(net.side(h) + torch.from_numpy(lean[s, w + 1].astype(np.float32)), 1), 1, generator=gen)[:, 0]
            b = torch.multinomial(F.softmax(net.nod(h, a) + torch.from_numpy(nod[s].astype(np.float32)), 1), 1, generator=gen)[:, 0]
            a, b = a.numpy(), b.numpy()
            out[:, i] = s, against(a, w), b
            for q, t, z in ((a, side, sizes_side), (b, up, sizes_up)):
                sign = np.where(q == 0, rng.choice([-1.0, 1.0], m), np.where(q % 2 == 1, 1.0, -1.0))
                t[:m] = np.column_stack([sign * z[q, rng.integers(0, SIZES, m)], t[:m, :-1]])
            yaw[:m], pitch[:m] = wrap(yaw[:m] + side[:m, 0]), np.clip(pitch[:m] + up[:m, 0], -89, 89)
    return out


def calibrate(net: Net, r: Rows, sizes_side, sizes_up, times=5, say=print) -> tuple[np.ndarray, np.ndarray]:
    """what to add per state so the network's own turns come as often as people's, on matches it did not learn from"""
    def shares(s, a, b):
        out = []
        for k, n in ((a, SIDES), (b, UPS)):
            t = np.full((STATES, n), 0.5)
            np.add.at(t, (s, k), 1)
            out.append(t / t.sum(1, keepdims=True))
        return out

    net.eval()
    i = np.arange(len(r.who))
    side, _, _ = r.past(i)
    g = np.isfinite(r.side) & np.isfinite(r.up)
    people = shares(state(r.c["sees"], side[:, 0])[g], against(r.side_class, last_way(side))[g], r.up_class[g])
    table = [np.zeros((STATES, SIDES)), np.zeros((STATES, UPS))]
    for k in range(times + 1):
        own = shares(*live(net, r, sizes_side, sizes_up, table, 7 + k))
        say(f"living off its own turns, {k} corrections: shares off by {np.abs(own[0] - people[0]).sum(1).mean():.3f} sideways, {np.abs(own[1] - people[1]).sum(1).mean():.3f} up", flush=True)
        if k < times:
            table = [t + 0.8 * (np.log(p) - np.log(o)) for t, p, o in zip(table, people, own)]
    return table[0], table[1]


def lines(net: Net, sizes_side, sizes_up, table, players: list[str]) -> list[str]:
    out = [f"LP1 {INPUTS} {OWN} {WIDTH} {SIDES} {UPS} {SIZES} {STATES} {MIDDLE} {len(players)}"]
    w = {k: v.detach().numpy().astype(float) for k, v in net.state_dict().items()}
    blocks = [("emb", w["own.weight"])]
    for tag, k in (("1", "one"), ("2", "two"), ("3", "three"), ("y", "side"), ("p1", "middle"), ("p", "up")):
        blocks += [("w" + tag, w[k + ".weight"].T), ("b" + tag, w[k + ".bias"])]
    for tag, a in [*blocks, ("qy", sizes_side), ("qp", sizes_up), ("ytab", by_way(table[0])), ("ptab", table[1])]:
        a = np.asarray(a, float).ravel()
        out += [f"{tag} {len(a)}", *(" ".join(f"{x:.7g}" for x in a[i:i + 16]) for i in range(0, len(a), 16))]
    return out + [f"p {p} {k}" for k, p in enumerate(players)]
