"""Model "vhead": how a player's view gets to where they want to look, with no enemy in sight (bot_vhead_file).

Two logistic models for the next tenth of a second: the turn sideways (9 classes: rest, under 1 degree, then 1-5, 5-20 and 20-60 degrees each going on
or turning back, and over 60) and the turn up or down (6: rest, under 1, 1-5 up and down, more up and down). Inputs are yes-or-no columns: the turns before,
speed, view against the way they run, the situation, and where the view will be half a second later, which in the game is the bot's own target.
Every player has numbers of their own per class, and the sizes their turns have within each class.
"""
import numpy as np
import pandas as pd

from aqbots.steps.move_model import between_matches, logistic, ordered, situation

COLUMNS = ["game", "round", "client", "frame", "round_t", "player", "team", "yaw", "pitch", "vx", "vy", "speed", "enemy_vis_n", "vis_enemy_d", "since_vis", "fired",
           "gun", "health", "mates_alive", "enemies_alive"]
SITUATION = dict(since=5, rt=4, man=5, hp=3, gun=3, fire=2)
SIDE, UP = 9, 6      # classes
SHARED_SIDE, SHARED_UP = 37 + sum(SITUATION.values()) + 45, 73
CODES = ["side", "up", "side1", "side2", "up1", "band1", "ahead", "speed", "head", *SITUATION]
BINS = np.logspace(-2, np.log10(180.0), 41)
SIZES = [f"s{k}_{i}" for k in range(SIDE + UP) for i in range(40)]      # turns per class and size
SHARES = ["rows", *(f"side{k}" for k in range(SIDE)), *(f"up{k}" for k in range(UP))]
POINTS = np.array([0, 0.05, 0.15, 0.3, 0.5, 0.7, 0.85, 0.95, 1])
LOW = np.array([0.01, 0.05, 1, 1, 5, 5, 20, 20, 60, 0.01, 0.05, 1, 1, 5, 5])
HIGH = np.array([0.05, 1, 5, 5, 20, 20, 60, 60, 180, 0.05, 1, 5, 5, 60, 60])


def four(side):
    return np.where(side <= 1, side, np.where(side <= 5, 2, 3))


def three(x, middle):
    """0; 1 up to middle; 2"""
    return np.where(x == 0, 0, np.where(x <= middle, 1, 2))


def coded(d: pd.DataFrame):
    """one game's frames -> codes of the rows to learn from (no enemy in sight), turn sizes per player, rows per class per player"""
    d, starts = ordered(d)
    n = len(d)
    if not n:
        return (pd.DataFrame(columns=["player", *c]) for c in (CODES, SIZES, SHARES))
    v = {k: np.nan_to_num(d[k].to_numpy(float)) for k in ("vx", "vy", "speed")}
    yaw, pitch, i = d.yaw.to_numpy(float), (d.pitch.to_numpy(float) + 180) % 360 - 180, np.arange(n)
    first, run = np.maximum.accumulate(np.where(starts, i, 0)), np.cumsum(starts) - 1
    side, up = np.r_[0, (np.diff(yaw) + 180) % 360 - 180], np.r_[0, np.diff(pitch)]
    side, up = (np.where(~starts & np.isfinite(x), x, 0.0) for x in (side, up))
    step = np.where(np.abs(side) >= 1, np.sign(side), 0)
    last = np.r_[-1, np.maximum.accumulate(np.where(step != 0, i, -1))[:-1]]
    last = np.where(last >= first, step[np.maximum(last, 0)], 0)

    def sized(x, cuts):
        """0 under the first cut, then 1, 3, 5 ..., one more if it goes back against the last turn"""
        k = np.digitize(np.abs(x), cuts)
        return np.where(k == 0, 0, 2 * k - 1 + ((last != 0) & (np.sign(x) != last)))

    a, b = np.abs(side), np.abs(up)
    side_class = np.where(a < 0.05, 0, np.where(a < 1, 1, np.where(a < 60, 1 + sized(side, [1, 5, 20]), 8)))
    up_class = np.where(b < 0.05, 0, np.where(b < 1, 1, np.where(b < 5, 2, 4) + (up > 0)))
    end = np.minimum(i + 5, (np.r_[np.flatnonzero(starts)[1:], n] - 1)[run])
    total = np.cumsum(side)
    band = np.searchsorted([-20, -10, -3, 3, 10, 20], np.nan_to_num(pitch))
    one = np.where(starts, i, i - 1)
    two = np.where(starts | starts[np.maximum(i - 1, 0)], one, np.maximum(i - 2, 0))
    off = np.abs((np.degrees(np.arctan2(v["vy"], v["vx"])) - yaw + 180) % 360 - 180)
    s = situation(d)
    x = dict(side=side_class, up=up_class, side1=side_class[one], side2=four(side_class)[two], up1=up_class[one], band1=band[one], ahead=sized(total[end] - total, [1, 5, 20, 60]),
             speed=np.digitize(v["speed"], [40, 230, 330]), head=np.where(v["speed"] < 40, 0, np.digitize(off, [30, 90])), **{k: s[k] for k in SITUATION})
    x = pd.DataFrame({k: np.asarray(x[k]).astype(np.int8) for k in CODES}).assign(player=d.player.astype(str).to_numpy())
    unseen = s["vis"] == 0
    who, names = pd.factorize(x.player)
    sizes = np.zeros((len(names), SIDE + UP, 40), np.int64)
    for size, k in ((a, side_class), (b, SIDE + up_class)):
        np.add.at(sizes, (who[~starts], k[~starts], np.clip(np.searchsorted(BINS, size) - 1, 0, 39)[~starts]), 1)
    t = pd.DataFrame({"rows": 1, **{f"side{k}": side_class == k for k in range(SIDE)}, **{f"up{k}": up_class == k for k in range(UP)}}).astype(int)
    t = t[unseen].groupby(x.player[unseen]).sum().rename_axis("player").reset_index()
    return x[unseen & ~starts].reset_index(drop=True), pd.DataFrame(sizes.reshape(len(names), -1), columns=SIZES).assign(player=np.asarray(names, object)), t


def side_columns(x: pd.DataFrame, who: np.ndarray | None = None, players: int = 0) -> np.ndarray:
    v = {k: x[k].to_numpy(np.int64) for k in CODES}
    before = four(v["side1"])
    c, at = [v["side1"], 9 + v["side2"] * 4 + before, 25 + v["speed"] * 3 + v["head"]], 37
    for k, n in SITUATION.items():
        c.append(at + v[k])
        at += n
    c += [at + v["ahead"], at + 9 + v["ahead"] * 4 + before]
    if who is not None:
        c += [SHARED_SIDE + who, SHARED_SIDE + players + who * 4 + before, SHARED_SIDE + 5 * players + who * 3 + three(v["ahead"], 4)]
    return np.stack(c, axis=1)


def up_columns(x: pd.DataFrame, who: np.ndarray | None = None, players: int = 0) -> np.ndarray:
    v = {k: x[k].to_numpy(np.int64) for k in CODES}
    turned, before = four(v["side"]), np.where(v["up1"] <= 1, 0, np.where(v["up1"] <= 3, 1, 2))
    c = [v["up1"], 6 + v["band1"], 13 + v["band1"] * 3 + before, 34 + turned * 3 + before, 46 + v["side"], 55 + v["speed"], 59 + v["since"], 64 + v["gun"], 67 + v["fire"], 69 + v["rt"]]
    if who is not None:
        c += [SHARED_UP + who, SHARED_UP + players + who * 7 + v["band1"], SHARED_UP + 8 * players + who * 4 + turned]
    return np.stack(c, axis=1)


def turn_sizes(h: np.ndarray) -> np.ndarray:
    """turns per class and size -> each class's sizes at POINTS"""
    out = np.zeros((SIDE + UP, len(POINTS)))
    for k, x in enumerate(h.reshape(SIDE + UP, 40) + 1e-9):
        q = np.interp(POINTS, np.r_[0, np.cumsum(x)] / x.sum(), np.log(BINS))
        out[k] = np.exp(np.clip(q, np.log(LOW[k]), np.log(HIGH[k])))
    return out


def fit(x: pd.DataFrame, players: list[str], say=print):
    who, n, out = x.player.map({p: i for i, p in enumerate(players)}).to_numpy(), len(players), []
    for name, c, width in (("side", side_columns(x, who, n), SHARED_SIDE + 8 * n), ("up", up_columns(x, who, n), SHARED_UP + 12 * n)):
        out.append(logistic(c, width, x[name].to_numpy(), SIDE if name == "side" else UP))
        say(f"vhead: turns {'sideways' if name == 'side' else 'up and down'} learned from {len(x)} rows of {n} players", flush=True)
    return out


def lines(model, lat: list[float], sizes: pd.DataFrame, players: list[str]) -> list[str]:
    """the file botlib_vhead.c reads; sizes: turns per class and size, a row a player"""
    (ws, bs), (wu, bu) = model
    out = [f"vhead 1 {SIDE} {SHARED_SIDE} {UP} {SHARED_UP} {len(POINTS)} 0"]
    out += [f"wy {k} {bs[k]:.5f} " + " ".join(f"{v:.5f}" for v in ws[k, :SHARED_SIDE]) for k in range(SIDE)]
    out += [f"wp {k} {bu[k]:.5f} " + " ".join(f"{v:.5f}" for v in wu[k, :SHARED_UP]) for k in range(UP)]
    out.append("lat " + " ".join(f"{v:.4f}" for v in lat))
    g = sizes.groupby("player")[SIZES].sum()
    everybody = turn_sizes(g.to_numpy(float).sum(axis=0))
    out.append("mq0 " + " ".join(f"{v:.4f}" for v in everybody.ravel()))
    n = len(players)
    for i, p in enumerate(players):
        own = [v for r in ws for v in (r[SHARED_SIDE + i], *r[SHARED_SIDE + n + 4 * i:][:4], *r[SHARED_SIDE + 5 * n + 3 * i:][:3])]
        own += [v for r in wu for v in (r[SHARED_UP + i], *r[SHARED_UP + n + 7 * i:][:7], *r[SHARED_UP + 8 * n + 4 * i:][:4])]
        q = turn_sizes(g.loc[p].to_numpy(float)) if p in g.index else everybody
        out.append(f"p {p} " + " ".join(f"{v:.5f}" for v in own) + " " + " ".join(f"{v:.4f}" for v in q.ravel()))
    return out


def lat_of(s: pd.DataFrame) -> list[float]:
    return between_matches(s, SHARES[1:])
