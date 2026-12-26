"""What the network of a map (<map>.bm) gets to see: the file itself, a player's situation at each frame, what they did next, and the tables per zone.

A map is cut into 19 to 33 zones. For each frame the network is told how the player has moved, what they know of the others, the free way in five directions, what people
do in this spot, and where people go from this zone. It learns where the player is a second later, the next zone, whether they stop, walk, run or hop, whether
they hold, the zone 5 s later, the zone of their next contact, and how long a hold lasts.
Zones, starts and the 16 classes of movement come from an older network of the map, or from blank() and the map's .zones.
"""
import struct
import zlib

import numpy as np
import pandas as pd

COLUMNS = ["game", "round", "client", "frame", "round_t", "player", "team", "x", "y", "z", "speed", "yaw", "dyaw", "fov", "health", "gun", "mates_alive", "enemies_alive",
           "enemy_vis_n", "vis_enemy_d", "since_vis"]
CELL, OFFSET, FLAT = 32.0, 2048, 2.0      # a cell's side; the cells' numbers start below zero; height counts double for the nearest zone
MOVES, EXITS, GOALS, PHASES = 16, 6, 16, 5
# where a player is a second later, in units ahead and to the left, for a network that starts from nothing: standing, and four speeds with their directions
FIRST_MOVES = [(0, 0), *((r * np.cos(np.radians(a)), r * np.sin(np.radians(a))) for r, turns in ((130, (0, 72, -72, 144, -144)), (240, (0, 40, -40, 85, -85)), (330, (0, 25, -25)), (490, (10, -10))) for a in turns)]
# the numbers the game knows our inputs by, in the order of inputs()
IDS = [1, 0, 2, 3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 14, 18, 20, 24, 22, 23, 25, 26, 28, 30, 31, 32, 35, 34, 45, 46, 55, 50, 56, 54, 53, 51, 52, 59, 64, 65, 71, 70, 66, 73, 74, 77, 75, 78, 76,
       79, 72, 87, 90, 93, 88, 89, 92, 91, 95, 94, 83, 82, 84, 80, 81, *range(138, 214), *range(130, 138)]
HEADS = dict(joint=2 * MOVES, next=EXITS + 1, mode=4, hold=1, goal=GOALS + 1, contact=GOALS + 1, hold_len=3)
FIRST_GUNS = {"m4": 0, "machn": 0, "sniper": 1, "dual": 3, "blast": 3}
HEAD = struct.Struct("<4sIII32s32s2i5i4i3i3i3i3i4i")


def tree(points):
    from scipy.spatial import cKDTree      # comes with the extras; reading a file works without
    return cKDTree(points)


# ---- the file

def parts(zones: int, starts: int, runs: int, cells, layers, count: int) -> list[tuple[str, str, tuple]]:
    """the file's sections in order: name, kind, shape"""
    per_zone = (starts + 1, PHASES, zones + 1, zones)
    out = [("ids", "<i4", (count,)), ("mean", "<f4", (count,)), ("std", "<f4", (count,))]
    for k, (a, b) in enumerate(zip(layers[:-1], layers[1:])):
        out += [(f"w{k}", "<f4", (a, b)), (f"b{k}", "<f4", (b,))]
    out += [("moves", "<f4", (MOVES, 2)), ("hold_of", "<f4", (2 * MOVES,)), ("mode_of", "<f4", (2 * MOVES, 4)), ("starts", "<f8", (starts, 3)), ("middles", "<f8", (zones, 3)),
            ("runs", "<i2", (runs, 5)), ("exit_rank", "<i2", (zones, EXITS)), ("exit_p", "<f4", (*per_zone, EXITS + 1)), ("cell", "<f4", (2, *cells, 8)), ("cell_else", "<f4", (2, 8))]
    for k in ("goal", "contact"):
        out += [(f"{k}_rank", "<i2", (zones, GOALS)), (f"{k}_p", "<f4", (*per_zone, GOALS + 1))]
    return out


def read_bm(data: bytes) -> dict:
    h = HEAD.unpack_from(data)
    count, layers = h[6], [n for n in h[8:13] if n]
    if h[:2] != (b"AQBM", 2) or h[2] != len(data) or h[3] != zlib.crc32(data[16:]) or h[-4:] != (GOALS + 1, GOALS + 1, 3, GOALS):
        raise ValueError("not a whole map network of version 2")
    m = dict(map=h[4].rstrip(b"\0").decode(), id=h[5].rstrip(b"\0").decode(), low=h[20:23], shape=h[23:26])
    at = HEAD.size
    for name, kind, shape in parts(h[18], h[17], h[19], h[26:29], layers, count):
        n, size = int(np.prod(shape)), np.dtype(kind).itemsize
        at += -at % size
        m[name] = np.frombuffer(data, kind, n, at).reshape(shape).copy()
        at += n * size
    return m


def blank(name: str) -> dict:
    """a file for a map that has none yet; with_zones gives it zones, and learning the rest"""
    return dict(map=name, id="own", ids=np.array(IDS, np.int32), moves=np.array(FIRST_MOVES, np.float32))


def write_bm(m: dict) -> bytes:
    layers = [m["w0"].shape[0], *(m[f"b{k}"].shape[0] for k in range(3))]
    zones, starts, cells = len(m["middles"]), len(m["starts"]), m["cell"].shape[1:4]
    body = HEAD.pack(b"AQBM", 2, 0, 0, m["map"].encode(), m["id"].encode()[:31], layers[0], 3, *layers, 0, MOVES, EXITS + 1, 4, sum(HEADS.values()), starts, zones, len(m["runs"]),
                     *m["low"], *m["shape"], *cells, GOALS + 1, GOALS + 1, 3, GOALS)
    for name, kind, shape in parts(zones, starts, len(m["runs"]), cells, layers, layers[0]):
        a = np.asarray(m[name], kind).reshape(shape)
        body += bytes(-len(body) % a.itemsize) + a.tobytes()
    body = body[:8] + struct.pack("<I", len(body)) + body[12:]
    return body[:12] + struct.pack("<I", zlib.crc32(body[16:])) + body[16:]


class Map:
    """a file's zones, starts and movement classes, ready to look positions up in"""

    def __init__(self, m: dict):
        r = m["runs"].astype(int)
        n = r[:, 3] - r[:, 2] + 1
        z, y, zone = (np.repeat(r[:, k], n) for k in (0, 1, 4))
        x = np.concatenate([np.arange(a, b + 1) for a, b in zip(r[:, 2], r[:, 3])])
        self.file, self.low, self.zones, self.starts, self.middles = m, np.array(m["low"]), len(m["middles"]), m["starts"], m["middles"]
        self.grid = np.full(m["shape"], -1, np.int16)
        self.grid[x - self.low[0], y - self.low[1], z - self.low[2]] = zone
        floor = self.grid >= 0
        self.floor = floor.copy()      # the free way is walked level, over ramps and steps
        for k in (1, 2):
            self.floor[:, :, k:] |= floor[:, :, :-k]
            self.floor[:, :, :-k] |= floor[:, :, k:]
        self.cell_zone, self.tree = zone, tree(((np.c_[x, y, z] - OFFSET + 0.5) * CELL) * (1, 1, FLAT))

    def cell(self, x, y, z):
        i = [np.floor(v / CELL).astype(int) + OFFSET - low for v, low in zip((x, y, z), self.low)]
        return i, np.all([(k >= 0) & (k < s) for k, s in zip(i, self.grid.shape)], axis=0)

    def zone(self, x, y, z):
        i, ok = self.cell(x, y, z)
        out = np.full(len(x), -1)
        out[ok] = self.grid[tuple(k[ok] for k in i)]
        away = out < 0
        if away.any():
            out[away] = self.cell_zone[self.tree.query(np.c_[x, y, z * FLAT][away])[1]]
        return out


# ---- a player's situation

def since(event, first):
    """frames since the last event of the stretch, nan before it"""
    i = np.arange(len(event))
    last = np.maximum.accumulate(np.where(event, i, -1))
    return np.where(last < first, np.nan, i - last)


def fall(z) -> tuple[float, float]:
    """a free flight fitted to heights -> speed upwards at its start (units a frame) and how far off the fit is"""
    t = np.arange(len(z), dtype=float)
    y = z + 4.0 * t * t
    a, b = t - t.mean(), y - y.mean()
    up = (a * b).sum() / (a ** 2).sum()
    left = y - (y.mean() - up * t.mean() + up * t)
    return up, float(np.sqrt((left * left).mean()))


def flights(z, run, same, live: bool) -> list[tuple[int, int, bool]]:
    """(first, last, a jump) of each free flight. live: as the game can tell at the time, where a shaky sample can end a flight early"""
    n = len(z)
    if n < 4:
        return []
    inside = np.r_[False, same[1:-1] & same[2:], False]
    step = np.where(same, np.r_[0.0, np.diff(z)], 0.0)
    bend = np.r_[np.nan, z[2:] - 2 * z[1:-1] + z[:-2], np.nan]
    edge = np.diff(np.r_[0, (inside & (bend >= -15) & (bend <= -3)).astype(int), 0])
    found, out = [], []
    for s, e in zip(np.flatnonzero(edge == 1) - 1, np.flatnonzero(edge == -1)):
        s, e = int(s), int(e)
        if found and found[-1][1] >= s - 1 and run[found[-1][0]] == run[s] and (not live or e < 60 + found[-1][0]) and fall(z[found[-1][0]:e + 1])[1] < 4:
            s = found[-1][0]
            if not live:
                found.pop()
        found.append((s, e))
    for s, e in found:
        if e - s < 3 or (live and e - s >= 60) or (np.abs(step[s + 1:e + 1]) > 150).any():
            continue
        up, off = fall(z[s:e + 1])
        if off > 4:
            continue
        up, climbed = up * 10, max(0.0, z[s] - z[s - 1]) if s > 0 and same[s] else 0.0
        speed = -abs(up) if up <= 0 and climbed == 0 else np.sqrt(up * up + 1600 * climbed)
        push = sum(bend[k] for k in (s, s - 1, s - 2) if 0 < k < n - 1 and inside[k] and bend[k] > 0 and (not live or run[k] == run[s]))
        out.append((s, e, bool(200 <= speed <= 450 and push >= 15)))
    return out


def ways(v, step, still, run, same):
    """per frame 0 stands, 1 slow, 2 runs, 3 faster; and whether it is part of a chain of jumps"""
    pace, speed = np.where(np.isnan(v["speed"]), step, v["speed"]), np.nan_to_num(v["speed"])
    kind = np.where(still | (np.isnan(v["speed"]) & (step < 40)), 0, np.where(pace < 230, 1, np.where(pace < 330, 2, 3)))
    kind[np.isnan(pace)] = 3
    air = np.where(speed < 230, 1, np.where(speed < 330, 2, 3))
    chains, hop = [], np.zeros(len(kind), bool)
    for s, e, jump in flights(v["z"], run, same, live=False):
        kind[s + 1:e] = air[s + 1:e]
        if jump:
            if chains and run[chains[-1][-1][0]] == run[s] and s - chains[-1][-1][1] <= 3:
                chains[-1].append((s, e))
            else:
                chains.append([(s, e)])
    for c in chains:
        far = sum(np.hypot(v["x"][e] - v["x"][s], v["y"][e] - v["y"][s]) for s, e in c)
        if len(c) > 1 and far / (0.1 * sum(e - s for s, e in c)) >= 200:
            hop[c[0][0]:c[-1][1] + 1] = True
    kind[hop] = 3
    return kind, hop


def visits(zone, starts):
    """per frame the next zone (-1: none in this life) and the one before (-1); a way out and back within two frames is no visit"""
    nxt, prev = np.full(len(zone), -1), np.full(len(zone), -1)
    for a, b in zip(starts, [*starts[1:], len(zone)]):
        z, seen = zone[a:b], []
        cut = np.flatnonzero(np.diff(z)) + 1
        for u, w in zip([0, *cut], [*cut, b - a]):
            if len(seen) >= 2 and seen[-2][0] == z[u] and seen[-1][2] - seen[-1][1] <= 2:
                seen.pop()
                seen[-1][2] = w
            else:
                seen.append([int(z[u]), u, w])
        for k, (here, u, w) in enumerate(seen):
            if k + 1 < len(seen):
                nxt[a + u:a + w] = seen[k + 1][0]
            if k:
                prev[a + u:a + w] = seen[k - 1][0]
            prev[a + u:a + w][z[u:w] != here] = here
    return np.where(nxt == zone, -1, nxt), prev


def states(d: pd.DataFrame, m: Map) -> pd.DataFrame | None:
    """one game's frames -> per frame what the player knows and what they did next. Rounds with three or more on each side"""
    n = d[d.team.isin((1, 2))].groupby(["round", "team"]).client.nunique().unstack(fill_value=0).reindex(columns=[1, 2], fill_value=0)
    d = d[d["round"].isin(n.index[(n >= 3).all(axis=1)])].sort_values(["client", "round", "frame"], kind="stable")
    n = len(d)
    if not n:
        return None
    v = {c: d[c].to_numpy(float) for c in COLUMNS if c not in ("game", "player", "gun")}
    x, y, z, t, i = v["x"], v["y"], v["z"], v["round_t"], np.arange(n)
    life = np.r_[False, (np.diff(v["client"]) == 0) & (np.diff(v["round"]) == 0)]
    same = life & np.r_[False, np.diff(v["frame"]) == 1]
    run, first = np.cumsum(~same) - 1, np.maximum.accumulate(np.where(same, 0, i))
    at = lambda k: np.minimum(i + k, n - 1)  # noqa: E731
    stays = lambda k: (i + k < n) & (run[at(k)] == run)  # noqa: E731
    moved = np.r_[0.0, np.hypot(np.diff(x), np.diff(y))]
    jumped = same & (moved > 128)      # put somewhere else
    step = np.where(same & ~jumped, moved / 0.1, np.nan)
    still = step < 40

    # what they did next
    kind, hop = ways(v, step, still, run, same)

    def ahead(a, k=10):
        c = np.r_[0, np.cumsum(a)]
        return c[np.minimum(i + 1 + k, n)] - c[i + 1]

    s = {"dx": x[at(10)] - x, "dy": y[at(10)] - y, "good": stays(10) & (ahead(jumped) == 0), "mode": np.stack([ahead(kind == k) for k in range(4)], 1).argmax(1), "hop": ahead(hop) > 0}
    far = np.zeros(n)
    for k in range(1, 31):
        far = np.maximum(far, np.where(stays(k) | (k <= 10), np.hypot(x[at(k)] - x, y[at(k)] - y), 0.0))
        if k == 10:
            s["hold"] = far < 64
    s["hold_len"] = np.where(~s["hold"], 0, np.where(~stays(30), -1, np.where(far < 64, 2, 1)))
    zone = m.zone(x, y, z)
    s["next"], s["prev"] = visits(zone, np.flatnonzero(~same))
    s["goal"] = np.where(stays(50), zone[at(50)], -1)
    sees = np.nan_to_num(v["enemy_vis_n"]) > 0
    meets = np.r_[np.flatnonzero(sees & ~np.r_[False, sees[:-1] & same[1:]]), n]
    k = meets[np.searchsorted(meets[:-1], i, side="right")]
    s["contact"] = np.where((k < n) & (run[np.minimum(k, n - 1)] == run) & (k - i <= 100), zone[np.minimum(k, n - 1)], -1)

    # where they started
    new = np.flatnonzero(~life)
    side = np.full(len(new), len(m.starts))
    if len(m.starts):
        away = np.linalg.norm(np.c_[x, y, z][new][:, None] - m.starts[None], axis=2)
        side = np.where((t[new] <= -3.9) & (away.min(1) <= 200), away.argmin(1), side)
    s["side"] = side[np.cumsum(~life) - 1]

    # the others
    frames, f = np.unique(v["frame"], return_inverse=True)
    clients, c = np.unique(v["client"], return_inverse=True)
    px, py, pz, team = np.full((4, len(frames), len(clients)), np.nan, np.float32)
    for a, b in ((px, x), (py, y), (pz, z), (team, v["team"])):
        a[f, c] = b
    here = ~np.isnan(px)[f]
    here[i, c] = False
    mate, enemy = here & (team[f] == v["team"][:, None]), here & (team[f] != v["team"][:, None])
    with np.errstate(invalid="ignore", divide="ignore"):
        s["mates_x"], s["mates_y"] = (np.where(mate, a[f], 0).sum(1) / mate.sum(1) for a in (px, py))
    with np.errstate(invalid="ignore"):      # nobody there and nobody seen
        off = np.abs(np.where(enemy, np.hypot(px[f, c][:, None] - px[f], py[f, c][:, None] - py[f]), np.inf) - np.nan_to_num(v["vis_enemy_d"], nan=np.inf)[:, None])
    who = np.where(np.isnan(off), np.inf, off).argmin(1)
    for a, b in (("enemy_x", px), ("enemy_y", py)):
        s[a] = np.where(sees, b[f, who], np.nan)

    # what they did before
    back = lambda k: np.maximum(i - k, first)  # noqa: E731
    for k in (1, 2, 5, 10):
        j = back(k)
        s |= {f"x{k}": x[j], f"y{k}": y[j], f"z{k}": z[j], f"n{k}": i - j}
    landed = np.zeros(n, bool)
    for a, b, jump in flights(z, run, same, live=True):
        if jump and b + 1 < n and run[b + 1] == run[b]:
            landed[b + 1] = True
    health = np.where(v["health"] < 0, 100.0, v["health"])
    s |= {"x": x, "y": y, "z": z, "yaw": v["yaw"], "dyaw": np.nan_to_num(v["dyaw"]), "t": t, "gun": d.gun.astype(str).map(FIRST_GUNS).fillna(9).to_numpy(int), "zoom": v["fov"] < 90,
          "health": health, "hurt": np.maximum(health[back(10)] - health, 0), "mates": np.nan_to_num(v["mates_alive"]), "enemies": np.nan_to_num(v["enemies_alive"]), "sees": sees,
          "since_vis": v["since_vis"], "since_jump": since(landed, first), "stood": since(~still, first), "zone": zone, "age": since(~same | np.r_[True, np.diff(zone) != 0], first)}
    s["won"] = (t >= 0) & (s["enemies"] == 0)
    return pd.DataFrame(s).assign(player=d.player.astype(str).to_numpy(), frame=v["frame"].astype(int), client=v["client"].astype(int))


# ---- what people do in a zone

def phase(t):
    return np.searchsorted((0.0, 5.0, 15.0, 30.0), t, side="right")


def ranks(zone, to, zones: int, most: int, itself: bool):
    """per zone the zones people go to, most common first (-1: no more), and each zone's place in that list (most: not in it)"""
    n = np.zeros((zones, zones))
    np.add.at(n, (zone[to >= 0], to[to >= 0]), 1)
    if not itself:
        np.fill_diagonal(n, 0)
    order = np.argsort(-n, axis=1, kind="stable")[:, :most]
    rank = np.full((zones, most), -1)
    rank[:, :order.shape[1]] = np.where(np.take_along_axis(n, order, 1) > 0, order, -1)
    place = np.full((zones, zones), most)
    for a, r in enumerate(rank):
        place[a, r[r >= 0]] = np.flatnonzero(r >= 0)
    return rank, place


def chances(s, y, zones: int, starts: int, many: int) -> np.ndarray:
    """how often each place in the list, by start, phase, zone before and zone; thin cases lean on the wider ones"""
    n = np.zeros((starts + 1, PHASES, zones + 1, zones, many), np.float32)
    s, y = s[y >= 0], y[y >= 0]
    np.add.at(n, (s.side, phase(s.t), s.prev + 1, s.zone, y), 1)
    p = n.sum(axis=(0, 1, 2))
    p = (p + 0.5 / many) / (p.sum(-1, keepdims=True) + 0.5)
    for k in (n.sum(axis=(0, 2)), n.sum(axis=0), n):
        p = p[None] if k.ndim != 4 else p[:, None]
        p = (k + 20.0 * p) / (k.sum(-1, keepdims=True) + 20.0)
        if k.ndim == 4:
            unknown = p
    p[starts] = unknown
    return p.astype(np.float32)


def tables(s: pd.DataFrame, m: Map) -> dict:
    """rows of matches the network doesn't learn from -> the file's tables per zone and per spot of 96 units"""
    out, zone = {}, s.zone.to_numpy()
    for k, most in (("next", EXITS), ("goal", GOALS), ("contact", GOALS)):
        to, name = s[k].to_numpy(), "exit" if k == "next" else k
        out[f"{name}_rank"], place = ranks(zone, to, m.zones, most, itself=k != "next")
        out[f"{name}_place"] = place
        out[f"{name}_p"] = chances(s, np.where(to >= 0, place[zone, to], -1), m.zones, len(m.starts), most + 1)
    n = np.zeros((2, *(k // 3 + 2 for k in m.grid.shape), 7))
    i, ok = m.cell(s.x.to_numpy(), s.y.to_numpy(), s.z.to_numpy())
    at = ((s.t.to_numpy() < 0).astype(int)[ok], *(k[ok] // 3 for k in i))
    for k, w in enumerate((np.ones(len(s)), np.hypot(s.dx, s.dy), s.hop, s.hold, s["mode"] == 0, s.dx, s.dy)):
        np.add.at(n[..., k], at, np.asarray(w, float)[ok])
    everywhere = n.sum(axis=(1, 2, 3))
    everywhere = everywhere[:, 1:] / np.maximum(everywhere[:, :1], 1)
    scale = np.array([500, 1, 1, 1, 500, 500.0])
    mean = (n[..., 1:] + 20 * everywhere[:, None, None, None]) / (n[..., :1] + 20) / scale
    flow = np.hypot(n[..., 5], n[..., 6]) / np.maximum(n[..., 1], 1)
    out["cell"] = np.concatenate([np.log1p(n[..., :1]) / 10, mean, flow[..., None]], -1).astype(np.float32)
    out["cell_else"] = np.c_[np.zeros(2), everywhere / scale, np.zeros(2)].astype(np.float32)
    return out


# ---- the 148 inputs, in the files' order

def inputs(s: pd.DataFrame, m: Map, tab: dict, style: np.ndarray | None = None) -> np.ndarray:
    """style: 8 numbers a row about the player (roster.txt), or none known"""
    s = {k: s[k].to_numpy() for k in s if k != "player"}
    x, y, z, t, zone, n = s["x"], s["y"], s["z"], s["t"], s["zone"], len(s["x"])
    speed = lambda k: [(s[a] - s[f"{a}{k}"]) / np.maximum(s[f"n{k}"], 1) / 0.1 for a in ("x", "y")]  # noqa: E731
    v1, v2, v5, v10 = (speed(k) for k in (1, 2, 5, 10))
    pace, yaw = np.hypot(*v2), np.radians(s["yaw"])
    head = np.where(pace >= 40, np.arctan2(v2[1], v2[0]), yaw)
    c, sn = np.cos(head), np.sin(head)
    ahead = lambda a, b: (c * a + sn * b, -sn * a + c * b)  # noqa: E731
    clip = lambda a, b=3: np.clip(a, -b, b)  # noqa: E731
    bend = z - 2 * s["z1"] + s["z2"]
    (f5, l5), (f10, _) = ahead(*v5), ahead(*v10)
    lasts = lambda a, most: np.minimum(np.where(np.isnan(a), np.inf, a * 0.1), most) / most  # noqa: E731
    out = [np.hypot(*v1) / 500, pace / 500, np.hypot(*v5) / 500, np.hypot(*v10) / 500, f5 / 500, l5 / 500, f10 / 500, (z - s["z2"]) / 0.2 / 300, (bend >= -15) & (bend <= -3), (z - s["z10"]) / 100,
           np.sin(yaw - head), np.cos(yaw - head), clip(s["dyaw"] / 360, 2), np.clip(np.abs(s["dyaw"]) / 360, 0, 2), lasts(s["since_jump"], 3.0), np.minimum(np.nan_to_num(s["stood"]) * 0.1, 3.0) / 3,
           clip(t, 5) / 5, t < 0, np.clip(t / 30, -0.2, 2), s["gun"] == 0, s["gun"] == 1, s["gun"] == 3, s["zoom"], s["health"] / 100, np.minimum(s["hurt"], 100) / 50,
           (s["mates"] + 1 - s["enemies"]) / 3, s["enemies"] / 5, *(clip(a / 1000) for a in ahead(s["mates_x"] - x, s["mates_y"] - y))]
    ex, ey = s["enemy_x"] - x, s["enemy_y"] - y
    a, b = ahead(ex, ey)
    off = np.degrees(np.abs((np.arctan2(ey, ex) - yaw + np.pi) % (2 * np.pi) - np.pi))
    out += [np.minimum(np.nan_to_num(s["since_vis"], nan=5.0), 5) / 5, s["sees"], np.isnan(s["since_vis"]), off / 90, np.minimum(np.hypot(a, b), 4000) / 2000, clip(a / 1000), clip(b / 1000), lasts(s["age"], 5.0)]
    for turn in (0, 45, 315, 270, 90):
        way, free, far = head + np.radians(float(turn)), np.ones(n, bool), np.zeros(n)
        for k in range(1, 16):
            i, ok = m.cell(x + 32.0 * k * np.cos(way), y + 32.0 * k * np.sin(way), z)
            hit = np.zeros(n, bool)
            hit[ok] = m.floor[tuple(q[ok] for q in i)]
            free &= hit
            far += free
        out.append(far / 15)
    before = (t < 0).astype(int)
    i, ok = m.cell(x, y, z)
    spot = tab["cell_else"][before]
    spot[ok] = tab["cell"][(before[ok], *(k[ok] // 3 for k in i))]
    flow = ahead(spot[:, 5], spot[:, 6])
    out += [spot[:, 1], spot[:, 2], flow[0], spot[:, 3], flow[1], spot[:, 4], spot[:, 7], spot[:, 0]]

    def directions(rank, many):
        for q in range(many):
            a, b = ahead(*(m.middles[np.maximum(rank[zone, q], 0), k] - w for k, w in enumerate((x, y))))
            d, none = np.maximum(np.hypot(a, b), 1.0), rank[zone, q] < 0
            yield from (np.where(none, 0, w) for w in (a / d, b / d, np.minimum(d, 3000) / 1000))

    case = (s["side"], phase(t), s["prev"] + 1, zone)
    e, p = list(directions(tab["exit_rank"], 3)), np.log(tab["exit_p"][case] + 0.01)
    out += [e[k] for k in (0, 3, 6, 1, 2, 5, 4, 8, 7)] + [p[:, k] for k in (3, 2, 4, 0, 1)]
    out += [*np.log(tab["goal_p"][case] + 0.01).T, *np.log(tab["contact_p"][case] + 0.01).T, *directions(tab["goal_rank"], 8), *directions(tab["contact_rank"], 6)]
    out += list((np.zeros((n, 8)) if style is None else style).T)
    return np.nan_to_num(np.stack([np.asarray(a, np.float32) for a in out], axis=1), nan=0.0, posinf=0.0, neginf=0.0)


def answers(s: pd.DataFrame, m: Map, tab: dict) -> dict[str, np.ndarray]:
    """what the network should have said; -1 where nobody can know (the life ended first)"""
    head = np.where(np.hypot(vx := (s.x - s.x2) / np.maximum(s.n2, 1) / 0.1, vy := (s.y - s.y2) / np.maximum(s.n2, 1) / 0.1) >= 40, np.arctan2(vy, vx), np.radians(s.yaw))
    c, sn = np.cos(head), np.sin(head)
    moved = np.stack([c * s.dx + sn * s.dy, -sn * s.dx + c * s.dy], axis=1).astype(np.float32)
    out = {"joint": tree(m.file["moves"].astype(float)).query(moved)[1] + MOVES * s.hop.to_numpy(int), **{k: s[k].to_numpy(int, copy=True) for k in ("mode", "hold", "hold_len")}}
    for k in ("next", "goal", "contact"):
        to = s[k].to_numpy()
        out[k] = np.where(to >= 0, tab[("exit" if k == "next" else k) + "_place"][s.zone, to], -1)
    return out
