"""Step "pers": a player's own timing: bursts, first shots, blind fire, cover, reloads and bandages, in full 5v5 matches from 2024 on.

A row's distribution is the player's own counts plus 10 to 20 (300 for blind fire) of the average of their strength group, so somebody with few
matches plays like the group. The group's average is of its players with 50 minutes alive; nobody's strength known counts as mid. Most lines are
then moved to K times their distance from the rows' mean. The meaning of each line stands in engine/src/action/botlib/botlib_pers.c.
The "push" lines come from pushes.py. A player without one gets six ones, everybody's rate: the game reads a missing line as nearly never pushing.
"""
import numpy as np
import pandas as pd

COLUMNS = ["game", "round", "frame", "round_t", "client", "player", "team", "x", "y", "health", "gun", "ammo", "weaponstate", "seen_by_n",
           "enemy_vis_n", "vis_enemy_d", "fired", "kills"]
SIZES = dict(burst=(4, 9), gap=(21,), sight=(3, 21), shots=(4,), trail=(21,), leave=(41,), dwell=(31,), repeek=(17,), rl_line=(2,), rl_left=(3, 31),
             bd_line=(2,), bd_delay=(41,), alive=(1,))
COUNTS = [f"{k}{i}" for k, s in SIZES.items() for i in range(int(np.prod(s)))]
FROM_MONTH, K, POOL_FRAMES, OWN_FRAMES = "2024-01", 2.0, 30000, 3000
SPRAY = ("m4", "machn", "blast")
NEVER = 10**6


def runs(m):
    edge = np.diff(np.r_[0, m.astype(np.int8), 0])
    return np.flatnonzero(edge == 1), np.flatnonzero(edge == -1)


def full(d: pd.DataFrame) -> bool:
    """five against five at the start of at least ten rounds and of half of them"""
    s = d[(d.round_t >= 0) & (d.round_t < 0.5) & d.team.isin((1, 2))]
    n = s.groupby(["round", "team"]).client.nunique().unstack().reindex(columns=[1, 2])
    five = (n[1] == 5) & (n[2] == 5)
    return len(five) > 0 and five.mean() >= 0.5 and five.sum() >= 10


def one_life(c: dict, d: dict) -> None:
    """one unbroken stretch of one living player, ten frames a second, added to c"""
    n = len(d["fired"])
    if n < 10:
        return
    c["alive"][0] += n
    gun, fired, sees, seen, state, at = d["gun"], d["fired"], d["sees"], d["seen"], d["weaponstate"], np.arange(n)
    spray = np.isin(gun, SPRAY)
    far = np.where(~sees, 3, np.where(d["vis_enemy_d"] < 500, 0, np.where(d["vis_enemy_d"] < 1000, 1, 2)))

    shot = fired & (gun == "m4")      # bursts: one empty frame doesn't end them
    begin, end = runs(shot)
    if len(begin):
        new = np.r_[True, begin[1:] - end[:-1] > 1]
        begin, end = begin[new], end[np.r_[new[1:], True]]
        for i, (a, b) in enumerate(zip(begin, end)):
            if i and sees[end[i - 1] - 1] and sees[end[i - 1]:a + 1].all():
                c["gap"][min(20, a - end[i - 1])] += 1
            c["burst"][far[a], np.searchsorted((2, 3, 4, 5, 7, 10, 15, 21), shot[a:b].sum(), side="right")] += 1
            if sees[a:b].any() and not sees[b - 1]:      # went on after the enemy was out of sight
                c["trail"][min(20, b - 1 - a - np.flatnonzero(sees[a:b])[-1])] += 1

    last_seen = np.maximum.accumulate(np.where(sees, at, -100))
    fresh = np.flatnonzero(sees & (at - np.r_[-100, last_seen[:-1]] > 10) & spray)
    if len(fresh):      # first shot after a second or more without an enemy; 20 = none within two seconds
        next_shot = np.minimum.accumulate(np.where(fired, at, NEVER)[::-1])[::-1]
        np.add.at(c["sight"], (np.minimum(far[fresh], 2), np.minimum(next_shot[fresh] - fresh, 20)), 1)
    i = np.flatnonzero(fired & spray)
    if len(i):      # at somebody, just after, just before, at nobody
        next_seen = np.minimum.accumulate(np.where(sees, at, NEVER)[::-1])[::-1]
        np.add.at(c["shots"], np.where(sees[i], 0, np.where(i - last_seen[i] <= 3, 1, np.where(next_seen[i] - i <= 6, 2, 3))), 1)

    begin, end = runs(seen)      # time in an enemy's sight in which the player fired and which ended without a kill
    for i, (a, b) in enumerate(zip(begin, end)):
        if b >= n or not fired[a:b].any() or d["kills"][max(a, b - 5):b + 1].sum() > 0:
            continue
        c["leave"][min(40, b - a)] += 1
        away = begin[i + 1] - b if i + 1 < len(begin) else 30
        c["dwell"][min(30, away)] += 1
        if i + 1 < len(begin) and away <= 30:
            back = begin[i + 1]
            c["repeek"][min(16, int(np.hypot(d["x"][back] - d["x"][b - 1], d["y"][back] - d["y"][b - 1]) // 32))] += 1

    reloads = state == "reloading"
    for i in np.flatnonzero(reloads[1:] & ~reloads[:-1]) + 1:
        c["rl_line"][int(seen[i])] += 1
        g = {"m4": 0, "machn": 1, "sniper": 2}.get(gun[i - 1])
        if g is not None and np.isfinite(d["ammo"][i - 1]):
            c["rl_left"][g, int(min(30, max(0, d["ammo"][i - 1])))] += 1
    last_hit = np.maximum.accumulate(np.where(np.r_[False, d["health"][:-1] - d["health"][1:] >= 3], at, -1))
    for a, b in zip(*runs(state == "dropping")):
        if b - a >= 16:      # a bandage; shorter ones are weapon changes
            c["bd_line"][int(seen[a])] += 1
            if last_hit[a] >= 0:
                c["bd_delay"][min(40, int((a - last_hit[a]) / 5))] += 1


def timing(d: pd.DataFrame) -> pd.DataFrame:
    """one game's frames -> counts per known player; nothing for a match that wasn't five against five"""
    empty = pd.DataFrame(columns=["player", *COUNTS])
    if not full(d):
        return empty
    d = d[d.player.astype(str).str.startswith("p") & d.team.isin((1, 2)) & (d.round_t >= 0)].sort_values(["client", "round", "frame"], kind="stable")
    if len(d) < 50:
        return empty
    v = {c: d[c].to_numpy(float) for c in ("x", "y", "health", "ammo", "client", "round", "frame")}
    v |= {c: d[c].astype(str).to_numpy(object) for c in ("gun", "weaponstate", "player")}
    v |= dict(seen=d.seen_by_n.fillna(0).to_numpy(float) > 0, sees=d.enemy_vis_n.fillna(0).to_numpy(float) > 0, fired=d.fired.fillna(0).to_numpy(float) > 0,
              vis_enemy_d=d.vis_enemy_d.fillna(9999).to_numpy(float), kills=d.kills.fillna(0).to_numpy(float))
    alive = v["health"] > 0
    cut = np.r_[True, (np.diff(v["client"]) != 0) | (np.diff(v["round"]) != 0) | (np.diff(v["frame"]) != 1) | (v["player"][1:] != v["player"][:-1]) | (alive[1:] != alive[:-1])]
    begin, out = np.flatnonzero(cut), {}
    for a, b in zip(begin, np.r_[begin[1:], len(d)]):
        if alive[a]:
            one_life(out.setdefault(v["player"][a], {k: np.zeros(s, np.int64) for k, s in SIZES.items()}), {k: x[a:b] for k, x in v.items()})
    if not out:
        return empty
    x = pd.DataFrame([np.concatenate([c[k].ravel() for k in SIZES]) for c in out.values()], columns=COUNTS)
    x.insert(0, "player", list(out))
    return x


def pers(c: pd.DataFrame, players, strength: dict, push: dict[str, str]) -> list[str]:
    g = c.groupby("player")[COUNTS].sum()
    group = np.array([strength.get(p) or "mid" for p in g.index])
    values, at, where = g.to_numpy(float), 0, {}
    for k, s in SIZES.items():
        where[k] = slice(at, at + int(np.prod(s)))
        at += int(np.prod(s))
    often = values[:, where["alive"].start] >= POOL_FRAMES
    pools = {b: values[often & (group == b)].sum(axis=0) for b in ("low", "mid", "high")}

    def cdf(h):
        x = np.cumsum(h) / max(h.sum(), 1e-9)
        x[-1] = 1
        return x

    def mean(h, first=0):
        return (h * np.arange(first, first + len(h))).sum() / h.sum()

    lines = {}
    for p in players:
        pool = {k: pools[strength.get(p) or "mid"][w].reshape(SIZES[k]) for k, w in where.items()}
        own = g.loc[p].to_numpy(float) if p in g.index else np.zeros(len(COUNTS))
        if own[where["alive"].start] < OWN_FRAMES:
            own = own * 0
        own = {k: own[w].reshape(SIZES[k]) for k, w in where.items()}

        def mix(k, prior, part=()):
            return own[k][part] + prior * pool[k][part] / max(pool[k][part].sum(), 1e-9)

        out = {f"burst{i}": cdf(mix("burst", 20, i)) for i in range(3)}
        out["burstb"], out["gap"] = cdf(mix("burst", 20, 3)), cdf(mix("gap", 20, slice(0, 20)))
        near = [(i, slice(0, 20)) for i in range(3)]
        out |= {f"sight{i}": cdf(mix("sight", 20, s)) for i, s in enumerate(near)}
        out["sightd"] = np.array([0.1 * (mean(mix("sight", 20, s)) - mean(pool["sight"][s])) for s in near])
        s, b = mix("shots", 300), pool["shots"]
        out["blindm"] = np.array([((s[2] + s[3]) / s.sum()) / ((b[2] + b[3]) / b.sum())])
        out["trail"], out["leave"] = cdf(mix("trail", 20, slice(1, 21))), cdf(mix("leave", 20, slice(1, 41)))
        out["leavel"], out["dwell"] = cdf(mix("leave", 15, slice(10, 41))), cdf(mix("dwell", 20, slice(1, 30)))
        r = mix("repeek", 20)
        out["repeek"] = np.r_[r[:2].sum() / r.sum(), cdf(r[2:])]
        for k in ("rl_line", "bd_line"):
            s = mix(k, 10)
            out[k.replace("_", "")] = np.array([s[1] / s.sum(), pool[k][1] / pool[k].sum()])
        out |= {f"rlleft{i}": cdf(mix("rl_left", 10, i)) for i in range(3)}
        left = [(i, slice(1, 31)) for i in range(2)]
        out["rlm"] = np.array([mean(mix("rl_left", 10, s), 1) / mean(pool["rl_left"][s], 1) for s in left])
        out["bddelay"] = cdf(mix("bd_delay", 10))
        lines[p] = {k: np.array([float(f"{x:.4g}") for x in v]) for k, v in out.items()}      # rounded here, as the older two-stage build did
    return spread(lines, push)


def spread(lines: dict, push: dict) -> list[str]:
    """most lines to K times their distance from the mean of all rows"""
    def odds(x):
        x = np.clip(x, 1e-4, 1 - 1e-4)
        return np.log(x / (1 - x))

    def away(m):
        return m.mean(axis=0) + K * (m - m.mean(axis=0))

    def steps(m):
        x = np.maximum.accumulate(np.clip(away(m), 0, 1), axis=1)
        x[:, -1] = 1
        return x

    moved = {}
    for k in ("gap", "trail", "burstb", "blindm", "leave", "leavel", "dwell", "repeek", "bddelay", "bdline", "sightd"):
        m = np.array([x[k] for x in lines.values()])
        if k == "blindm":
            m = np.exp(away(np.log(np.maximum(m, 1e-6))))
        elif k == "sightd":
            m = np.clip(away(m), -0.3, 0.3)
        elif k in ("repeek", "bdline"):
            first = 1 / (1 + np.exp(-away(odds(m[:, :1]))))
            m = np.hstack([first, steps(m[:, 1:]) if k == "repeek" else m[:, 1:]])
        else:
            m = steps(m)
        moved[k] = m
    out = []
    for i, (p, x) in enumerate(lines.items()):
        out += [f"{p} {k} " + " ".join(f"{y:.6g}" if k in moved else f"{y:.4g}" for y in (moved[k][i] if k in moved else v)) for k, v in x.items()]
        out.append(push.get(p, f"{p} push 1 1 1 1 1 1"))
    return out
