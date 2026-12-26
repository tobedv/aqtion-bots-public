"""Step "habu": how a player moves with an enemy in sight, when they reload the sniper rifle and how deep they zoom.

legs    fired within the last second: standing still, forwards, backwards, how often a sidestep turns round, how long one lasts; each as a
        multiple of what the bots do without the table
ulegs   not firing: the chance of a sidestep in place of the bot's own move, and of turning round
snl     rounds left when reloading the sniper rifle: 0, up to 1, 2, 3, more (running sum)
zoom    share of the deep zoom levels of all zoomed time
duck    how much more they crouch than the bot does. It needs matches of that very bot, so these lines are taken over from the bots' folder; a
        player without one plays as without the table
Everything is pulled to the average of the bots' players, then moved to K times its distance from it.
"""
import numpy as np
import pandas as pd

COLUMNS = ["game", "round", "client", "frame", "round_t", "player", "team", "health", "vx", "vy", "vz", "speed", "yaw", "fov", "gun", "ammo",
           "weaponstate", "enemy_vis_n", "fired"]
COUNTS = [f"{w}_{k}" for w in ("fire", "calm") for k in ("n", "still", "side", "fwd", "back", "legs", "turned")] + [f"left{i}" for i in range(5)] + ["zoomed", "deep"]
K = 1.5
# the bots without this table, from their test matches: the five "legs" numbers, and the share of sidesteps when not firing
BOTS, BOTS_SIDE = (0.144656, 0.199344, 0.183747, 0.388510, 2.687481), 0.547038


def habits(d: pd.DataFrame) -> pd.DataFrame:
    """one game's frames -> counts per known player; the match's first round is left out"""
    d = d[d.player.astype(str).str.startswith("p") & d.team.isin((1, 2)) & (d["round"] != d["round"].min())].sort_values(["client", "round", "frame"], kind="stable")
    n = len(d)
    if not n:
        return pd.DataFrame(columns=["player", *COUNTS])
    rnd, client, frame, t, health, vx, vy, vz, speed, yaw, fov, ammo, seen, fired = (d[c].to_numpy(float) for c in (
        "round", "client", "frame", "round_t", "health", "vx", "vy", "vz", "speed", "yaw", "fov", "ammo", "enemy_vis_n", "fired"))
    who, names = pd.factorize(d.player.astype(str))
    follows = np.r_[False, (np.diff(rnd) == 0) & (np.diff(client) == 0) & (np.diff(frame) == 1) & (np.diff(who) == 0)]
    ok = (np.nan_to_num(health) > 0) & (t >= 0.3)
    at = np.arange(n)
    life = np.maximum.accumulate(np.where(follows, 0, at))
    shot = np.maximum.accumulate(np.where(np.nan_to_num(fired) > 0, at, -10**9))
    firing = (at - shot <= 10) & (shot >= life)
    out = np.zeros((len(names), len(COUNTS)))

    def add(column, m):
        out[:, COUNTS.index(column)] += np.bincount(who[m], minlength=len(names))

    a = np.radians(yaw)
    ahead, left = vx * np.cos(a) + vy * np.sin(a), -vx * np.sin(a) + vy * np.cos(a)
    moves, sign = np.nan_to_num(speed) >= 40, np.sign(np.nan_to_num(left))
    side = moves & (np.abs(left) > np.abs(ahead))
    here = (np.nan_to_num(seen) > 0) & ok & (np.abs(np.nan_to_num(vz)) < 30)      # an enemy in sight, on the ground
    goes_on = np.r_[False, here[:-1]] & follows
    leg = here & side & ~(np.r_[False, side[:-1]] & goes_on & np.r_[False, sign[1:] == sign[:-1]])
    stretch, begin = np.cumsum(~(here & goes_on)), np.flatnonzero(leg)
    turned = np.zeros(n, bool)
    turned[begin[1:][(np.diff(stretch[begin]) == 0) & (np.diff(sign[begin]) != 0)]] = True
    for w, m in (("fire", here & firing), ("calm", here & ~firing)):
        for k, x in dict(n=m, still=m & ~moves, side=m & side, fwd=m & moves & ~side & (ahead > 0), back=m & moves & ~side & (ahead <= 0),
                         legs=m & leg, turned=(firing if w == "fire" else ~firing) & turned).items():
            add(f"{w}_{k}", x)
    rifle = ok & (d.gun.astype(str).to_numpy(object) == "sniper")
    fov = np.nan_to_num(fov, nan=90.0)
    add("zoomed", rifle & (fov < 80))
    add("deep", rifle & (fov <= 20))
    reloads = d.weaponstate.astype(str).to_numpy(object) == "reloading"
    before = np.r_[np.nan, ammo[:-1]]
    starts = rifle & np.r_[False, reloads[1:] & ~reloads[:-1]] & follows & np.isfinite(before)
    rounds = np.clip(np.nan_to_num(before), 0, 4).astype(int)
    for i in range(5):
        add(f"left{i}", starts & (rounds == i))
    x = pd.DataFrame(out, columns=COUNTS)
    x.insert(0, "player", np.asarray(names, object))
    return x


def habu(c: pd.DataFrame, players, old_rows: list[str]) -> list[str]:
    g = c.groupby("player")[COUNTS].sum().astype(float)
    g = g.loc[[p for p in players if p in g.index]]
    moved = {w: g[f"{w}_n"] - g[f"{w}_still"] for w in ("fire", "calm")}

    def target(a, b, prior=200.0, pool=None):
        """a player's a/b, pulled to the players' mean and spread"""
        if pool is None:
            pool = np.nanmean(a / b.where(b > 0))
        return pool + K * ((a + prior * pool) / (b + prior) - pool), pool

    legs = [target(g[a], b)[0] / bots for (a, b), bots in zip((("fire_still", g["fire_n"]), ("fire_fwd", moved["fire"]), ("fire_back", moved["fire"]),
                                                              ("fire_turned", g["fire_legs"]), ("fire_side", g["fire_legs"])), BOTS)]
    side, _ = target(g["calm_side"], moved["calm"])
    turn, turn_all = target(g["calm_turned"], g["calm_legs"])
    left = g[[f"left{i}" for i in range(5)]].to_numpy()
    left_all = left.sum(axis=0) / left.sum()
    left = np.clip(left_all + K * ((left + 8 * left_all) / (left.sum(axis=1, keepdims=True) + 8) - left_all), 0, None)
    left = np.cumsum(left / left.sum(axis=1, keepdims=True), axis=1)
    zoom, _ = target(g["deep"], g["zoomed"], 300.0, g["deep"].sum() / g["zoomed"].sum())
    duck = {x.split()[1]: x for x in old_rows if x.startswith("p ") and x.split()[2] == "duck"}
    out = []
    for i, p in enumerate(g.index):
        if g.fire_n[p] > 0:
            out.append(f"p {p} legs " + " ".join(f"{np.clip(v[p], 0.4, 2.5):.3f}" for v in legs))
        if p in duck:
            out.append(duck[p])
        out.append(f"p {p} snl " + " ".join(f"{v:.3f}" for v in left[i]))
        if g.calm_n[p] > 0:
            out.append(f"p {p} ulegs {np.clip(2 * (side[p] - BOTS_SIDE) / (1 - BOTS_SIDE), 0, 0.85):.3f} {np.clip(0.72 * turn[p] / turn_all, 0.1, 0.95):.3f}")
        out.append(f"p {p} zoom {np.clip(zoom[p], 0, 1):.3f}")
    return out
