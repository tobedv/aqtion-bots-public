"""aqbots maps: what people's matches say about a map itself. Four files each:

zones    <map>.zones   19 to 33 zones people stay within for a while, and where rounds start; `aqbots train maps --zones` learns on them
lanes    <map>.lanes   the ways people take from each start, second by second until 8 s into the round
sniper   <map>.snz     the zones people with a sniper rifle stay in more than others; made for one network file, the game refuses it with another
sight    <map>.sight   per spot of 64 units where enemies come into view, early, in the middle and late in a round
"""
import json
import time
import zlib
from pathlib import Path

import numpy as np
import pandas as pd
import pyarrow.parquet as pq
from scipy.cluster.hierarchy import fcluster, linkage
from scipy.sparse import coo_matrix, diags
from scipy.sparse.csgraph import connected_components
from scipy.sparse.linalg import eigsh
from scipy.spatial import cKDTree

from aqbots.steps.map_state import CELL, FLAT, OFFSET, Map, read_bm

FILES = {"zones": "zones/{}.zones", "lanes": "model/{}.lanes", "sniper": "model/{}.snz", "sight": "human/{}.sight"}
COLUMNS = ["game", "round", "client", "frame", "round_t", "team", "x", "y", "z", "gun"]


# ---- zones: spots people walk between often belong together

def walked(d: pd.DataFrame) -> tuple | None:
    """one game -> cells and the frames in them, steps between cells and how often, and where players stood when a round began"""
    n = d[d.team.isin((1, 2))].groupby(["round", "team"]).client.nunique().unstack(fill_value=0).reindex(columns=[1, 2], fill_value=0)
    d = d[d["round"].isin(n.index[(n >= 3).all(axis=1)])].sort_values(["round", "client", "frame"], kind="stable")
    if d.empty:
        return None
    p, r, c = d[["x", "y", "z"]].to_numpy(float), d["round"].to_numpy(), d.client.to_numpy()
    i = np.floor(p / CELL).astype(np.int64) + OFFSET
    k = (i[:, 0] << 24) | (i[:, 1] << 12) | i[:, 2]
    same = (np.diff(r) == 0) & (np.diff(c) == 0)
    step = same & (np.diff(d.frame.to_numpy()) == 1) & (np.sqrt((np.diff(p, axis=0) ** 2).sum(axis=1)) <= 128) & (np.diff(k) != 0)
    steps = pd.DataFrame(dict(a=np.minimum(k[:-1], k[1:])[step], b=np.maximum(k[:-1], k[1:])[step], n=1)).groupby(["a", "b"], as_index=False).n.sum()
    first = np.r_[True, ~same] & (d.round_t.to_numpy(float) <= -3.9)
    return *np.unique(k, return_counts=True), steps, p[first]


def middle(k) -> np.ndarray:
    return (np.c_[(k >> 24) & 0xFFF, (k >> 12) & 0xFFF, k & 0xFFF] - OFFSET + 0.5) * CELL


def nearest(to, of) -> np.ndarray:
    flat = np.array([1.0, 1.0, FLAT])
    return cKDTree(middle(to) * flat).query(middle(of) * flat)[1]


def joined(a, b, n: int) -> tuple[int, np.ndarray]:
    return connected_components(coo_matrix((np.ones(len(a)), (a, b)), shape=(n, n)), directed=False)


def whole(zone, a, b, flow, weight) -> np.ndarray:
    """each zone keeps its biggest piece; the others go to the zone they trade most with"""
    for _ in range(8):
        same = zone[a] == zone[b]
        _, piece = joined(a[same], b[same], len(zone))
        mass, of = np.bincount(piece, weights=weight), zone[np.unique(piece, return_index=True)[1]]
        kept = np.zeros(len(mass), bool)
        for z in np.unique(of):
            q = np.flatnonzero(of == z)
            kept[q[np.argmax(mass[q])]] = True
        if kept.all():
            break
        pa, pb = piece[a], piece[b]
        trade = pd.DataFrame(dict(a=np.r_[pa, pb], b=np.r_[pb, pa], n=np.r_[flow, flow]))
        trade = trade[(trade.a != trade.b) & ~kept[trade.a]].groupby(["a", "b"], as_index=False).n.sum()
        to = trade.loc[trade.groupby("a").n.idxmax()]
        new = of.copy()
        new[to.a] = of[to.b]
        zone = new[piece]
    return np.unique(zone, return_inverse=True)[1]


def zones(cells, counts, steps: pd.DataFrame) -> np.ndarray:
    """per cell its zone, the busiest is 0. Cells hardly anybody was in follow the nearest one"""
    from sklearn.cluster import KMeans
    total, often = counts.sum(), counts >= max(3, 2e-6 * counts.sum())
    nodes, n = cells[often], counts[often]
    steps = steps[steps.a.isin(nodes) & steps.b.isin(nodes) & (steps.n >= max(2, 2e-7 * total))]
    a, b, flow = np.searchsorted(nodes, steps.a), np.searchsorted(nodes, steps.b), steps.n.to_numpy(float)
    count, part = joined(a, b, len(nodes))
    share = np.bincount(part, weights=n, minlength=count) / n.sum()
    main = share[part] >= 0.002      # smaller islands join the nearest zone
    new, both = np.cumsum(main) - 1, main[a] & main[b]
    a, b, flow, nodes, n = new[a[both]], new[b[both]], flow[both], nodes[main], n[main]
    area = len(np.unique(nodes >> 12)) * CELL * CELL
    many = max(int(np.clip(round(area / 200_000), 15, 40)), int((share >= 0.002).sum()))
    w = coo_matrix((np.r_[flow, flow], (np.r_[a, b], np.r_[b, a])), shape=(len(nodes),) * 2).tocsr()
    root, weight = diags(1 / np.sqrt(np.maximum(np.asarray(w.sum(axis=1)).ravel(), 1.0))), np.sqrt(n)
    v = eigsh(root @ w @ root, k=many, which="LA", v0=np.ones(len(nodes)), tol=1e-4)[1]
    zone = KMeans(many, n_init=4, random_state=0).fit_predict(v / np.maximum(np.linalg.norm(v, axis=1, keepdims=True), 1e-9), sample_weight=weight)
    zone = whole(zone, a, b, flow, weight)
    rank = np.argsort(np.argsort(-np.bincount(zone, weights=n), kind="stable"), kind="stable")
    return rank[zone][nearest(nodes, cells)]


def starts(p) -> np.ndarray:
    """where rounds begin, the commonest first"""
    u, n = np.unique(np.round(p / 16.0).astype(int), axis=0, return_counts=True)
    often = n >= max(2, 0.001 * len(p))
    u, n = u[often] * 16.0, n[often]
    if not len(u):
        return np.zeros((0, 3))
    of = fcluster(linkage(u, "single"), 160.0, "distance") if len(u) > 1 else np.ones(1, int)
    found = [(n[of == k].sum(), u[of == k][np.argmax(n[of == k])]) for k in np.unique(of)]
    found = sorted((f for f in found if f[0] >= 0.01 * len(p)), key=lambda f: -f[0])
    return np.array([at for _, at in found]).reshape(-1, 3)


def runs(cells, zone) -> np.ndarray:
    """cells next to each other in x with the same zone as one row: z, y, first x, last x, zone"""
    x, y, z = (cells >> 24) & 0xFFF, (cells >> 12) & 0xFFF, cells & 0xFFF
    o = np.lexsort((x, y, z))
    x, y, z, zone = x[o], y[o], z[o], zone[o]
    new = np.r_[True, (np.diff(z) != 0) | (np.diff(y) != 0) | (np.diff(x) != 1) | (np.diff(zone) != 0)]
    s = np.flatnonzero(new)
    return np.c_[z[s], y[s], x[s], x[np.r_[s[1:], len(x)] - 1], zone[s]]


def zone_file(name: str, parts: list) -> str:
    cells, inv = np.unique(np.concatenate([p[0] for p in parts]), return_inverse=True)
    counts = np.bincount(inv, weights=np.concatenate([p[1] for p in parts])).astype(np.int64)
    zone = zones(cells, counts, pd.concat([p[2] for p in parts]).groupby(["a", "b"], as_index=False).n.sum())
    at = [np.round(np.average(middle(cells[zone == z]), axis=0, weights=counts[zone == z])).astype(int).tolist() for z in range(zone.max() + 1)]
    return json.dumps(dict(map=name, middles=at, starts=starts(np.concatenate([p[3] for p in parts])).tolist(), runs=runs(cells, zone).tolist())) + "\n"


def with_zones(m: dict, f: Path) -> dict:
    """a network file's contents, with the zones of another file; everything learned has to be learned again"""
    z = json.loads(f.read_text())
    r = np.array(z["runs"])
    low = r[:, [2, 1, 0]].min(axis=0)
    return m | dict(map=z["map"], runs=r, low=tuple(low.tolist()), shape=tuple((r[:, [3, 1, 0]].max(axis=0) - low + 1).tolist()), middles=np.array(z["middles"], float),
                    starts=np.array(z["starts"], float).reshape(-1, 3))


# ---- lanes: the ways from a start

SECONDS = np.arange(-3, 9)
GUNS = {"m4": 1, "sniper": 2, "machn": 3, "shotg": 4, "cannon": 5}


def ways(d: pd.DataFrame) -> list[tuple]:
    """one game -> per team and round with 4 or 5 whole ways: where the team began, each one's way and main gun"""
    t = d.round_t.to_numpy(float)
    d = d.assign(t=t.round(1))[((t <= -3.5) | (np.abs(t - np.round(t)) <= 0.01) & (np.round(t) >= -3) & (np.round(t) <= 8)) & d.team.isin((1, 2)).to_numpy()]
    if d.empty:
        return []
    u, who = np.unique(d[["round", "team", "client"]].to_numpy(int), axis=0, return_inverse=True)
    who, p, t = who.ravel(), d[["x", "y", "z"]].to_numpy(float), d.t.to_numpy()
    way, begin, held = np.full((len(u), len(SECONDS), 3), np.nan), np.full((len(u), 3), np.nan), np.zeros((len(u), len(GUNS) + 1), int)
    early = np.flatnonzero(t <= -3.5)
    early = early[np.lexsort((-t[early], who[early]))]      # the last one written is the first frame
    begin[who[early]] = p[early]
    on = np.flatnonzero(np.isin(t, SECONDS))
    way[who[on], t[on].astype(int) + 3] = p[on]
    np.add.at(held, (who[on], d.gun.astype(str).map(GUNS).fillna(0).to_numpy(int)[on]), 1)
    held[:, 0] = 0
    ok = ~np.isnan(way[:, :, 0]).any(axis=1) & ~np.isnan(begin[:, 0])
    out = []
    for k in np.unique(u[:, :2], axis=0):
        i = np.flatnonzero((u[:, :2] == k).all(axis=1) & ok)
        if len(i) in (4, 5):
            out.append((begin[i].mean(axis=0), way[i], held[i].argmax(axis=1)))
    return out


def leaders(p) -> tuple[list[int], np.ndarray]:
    """the way with the most others within 320 units leads a lane, then the same with what is left; and each way's lane"""
    far = np.stack([np.hypot(p[..., 0] - q[:, 0], p[..., 1] - q[:, 1]).mean(axis=-1) for q in p])
    left, out = np.ones(len(p), bool), []
    while left.any() and len(out) < 16:
        n = ((far < 320) & left).sum(axis=1) * left
        k = int(np.argmax(n))
        if n[k] < max(3, 0.03 * len(p)):
            break
        out.append(k)
        left &= far[k] >= 320
    return out, np.argmin(far[out], axis=0) if out else np.zeros(0, int)


def lane_file(name: str, parts: list, most=400, least=20) -> str:
    spots, out = {}, []
    for r in (r for p in parts for r in p):
        spots.setdefault((int(np.floor(r[0][0] / 384)), int(np.floor(r[0][1] / 384))), []).append(r)
    for key, rs in spots.items():
        if len(rs) < least:
            continue
        if len(rs) > most:
            rs = [rs[i] for i in np.sort(np.random.default_rng(5 + zlib.crc32(repr(key).encode())).choice(len(rs), most, replace=False))]
        p, gun = (np.concatenate([r[k] for r in rs]) for k in (1, 2))
        lead, lane = leaders(p)
        if not lead:
            continue
        n = np.bincount(lane, minlength=len(lead))
        at = np.mean([r[0] for r in rs], axis=0)
        lines = ["spot %.1f %.1f %.1f %d %d" % (*at, len(lead), len(rs))]
        moved = np.hypot(p[:, 8:, 0] - p[:, 11:, 0], p[:, 8:, 1] - p[:, 11:, 1]).max(axis=1)      # from 5 to 8 s
        for j in np.argsort(-n, kind="stable"):
            mine = lane == j
            armed = mine & (gun > 0)
            sniper = (gun[armed] == GUNS["sniper"]).mean() if armed.any() else 0.0
            stays = np.median(moved[mine]) < 200 and sniper >= 0.35
            lines.append("lane %.4f %.3f %d %d %s" % (n[j] / len(lane), sniper, stays, len(SECONDS), " ".join("%.0f %.0f %.0f" % tuple(q) for q in p[lead[j]])))
        out.append((-len(rs), key, lines))
    return "\n".join(["AQLANES 2", f"map {name}", f"spots {len(out)}", *(x for s in sorted(out, key=lambda s: s[:2]) for x in s[2])]) + "\n"


# ---- sniper places

def seconds(d: pd.DataFrame) -> np.ndarray:
    """one game -> every whole second of everybody: x, y, z and whether it was a round with the sniper rifle"""
    d = d[(d.round_t >= 0) & d.team.isin((1, 2))]
    t = d.round_t.to_numpy(float).round(1)
    with_rifle = (d.gun.astype(str) == "sniper").where(t >= 0.3)
    often = with_rifle.astype(float).groupby([d["round"], d.client]).transform("mean").fillna(0).to_numpy() > 0.5
    return np.c_[d[["x", "y", "z"]].to_numpy(float), often][np.abs(t - np.round(t)) < 0.01]


def sniper_file(name: str, parts: list, m: Map) -> str:
    s = np.concatenate(parts)
    if len(s) > 400_000:
        s = s[np.sort(np.random.default_rng(5).choice(len(s), 400_000, replace=False))]
    zone, rifle = m.zone(*s[:, :3].T), s[:, 3] > 0
    everybody, n = np.bincount(zone, minlength=m.zones) / len(s), np.bincount(zone[rifle], minlength=m.zones)
    share = (n + 200 * everybody) / (n.sum() + 200)
    lift = np.where(everybody > 0, share / np.maximum(everybody, 1e-12), 1.0)
    return "\n".join(["AQSNZ 1", f"map {name}", f"model {m.file['id']}", f"zones {m.zones}", *("%d %.4f %.5f" % (z, lift[z], share[z]) for z in range(m.zones))]) + "\n"


# ---- where enemies come into view

# how much a neighbouring spot counts. Sums go through Python's own sum() in this order: a tie between two directions, or the last decimal, hangs on it
NEAR = {(0, 0, z): w for z, w in ((0, 1.0), (1, 0.3), (-1, 0.3))}
NEAR |= {(x, y, z): w for x in (-1, 0, 1) for y in (-1, 0, 1) if x or y for z, w in ((0, 0.5), (1, 0.15), (-1, 0.15))}


def added(a) -> float:
    return sum(a.tolist())


def sightings(d: pd.DataFrame, s: pd.DataFrame) -> np.ndarray:
    """one game's frames and changes of sight -> x, y, z, part of the round, bearing, height angle and distance at each first sight.
    A sighting lasts half a second, comes after a second without one, and no other enemy was in view just before"""
    d = d[d.team.isin((1, 2))]
    if d.empty or s.empty:
        return np.zeros((0, 7))
    low, n = int(d.frame.min()), int(d.frame.max() - d.frame.min()) + 1
    clients = {int(c): k for k, c in enumerate(np.unique(d.client))}
    side = d.groupby("client").team.last().to_dict()
    at, f, c = np.full((len(clients), n, 4), np.nan), d.frame.to_numpy(int) - low, d.client.map(clients).to_numpy()
    at[c, f] = d[["x", "y", "z", "round_t"]].to_numpy(float)
    busy, pairs, out = np.zeros((len(clients), n + 5), bool), [], []
    for (a, b), q in s.groupby(["a", "b"]):
        if a not in clients or b not in clients or side[a] == side[b]:
            continue
        a, b = clients[a], clients[b]
        q = q.sort_values("frame", kind="stable")
        i = np.flatnonzero(~np.isnan(at[a, :, 0]) & ~np.isnan(at[b, :, 0]))
        way = at[b, i, :3] - at[a, i, :3] + (0, 0, -11)      # from the eyes to the chest
        far = np.sqrt((way ** 2).sum(axis=1))
        k = np.searchsorted(q.frame.to_numpy() - low, i, side="right") - 1
        bits = np.where(k >= 0, q.bits.to_numpy()[np.maximum(k, 0)], 0)
        i, way, far, bits = (v[far >= 1] for v in (i, way, far, bits))
        busy[a, i[(bits & 2) > 0]] = True
        pairs.append((a, i, way, far, bits))
    for a, i, way, far, bits in pairs:
        seen = np.flatnonzero(bits & 3)
        if not len(seen):
            continue
        part = np.cumsum(np.r_[True, np.diff(i) != 1])      # frames without a gap
        cut = np.r_[0, np.flatnonzero((np.diff(seen) > 2) | (np.diff(part[seen]) != 0)) + 1, len(seen)]
        last, tail = -1, 0
        for u, w in zip(cut[:-1], cut[1:]):
            j, e = seen[u], seen[w - 1]
            begins = last < 0 or part[last] != part[j] or j - last - 1 - tail >= 10
            last, tail = e, int(begins and e + 1 < len(i) and part[e + 1] == part[e])
            t = at[a, i[j], 3]
            if begins and e + tail - j + 1 >= 5 and t >= 0 and not busy[a, i[j] - np.arange(1, 6)].any():
                x, y, z = way[j]
                out.append((*at[a, i[j], :3], 1 if t < 20 else 2 if t < 60 else 3, np.degrees(np.arctan2(y, x)) % 360, np.degrees(np.arctan2(z, np.hypot(x, y))), far[j]))
    return np.array(out).reshape(-1, 7)


def bearings(yaw, height, far, w) -> list[tuple]:
    """up to four directions enemies come from: bearing, height angle, distance, share"""
    total, left, out = added(w), np.ones(len(w), bool), []
    off = np.abs((yaw[:, None] - np.arange(0, 360, 6) + 180) % 360 - 180)
    near, wide = off <= 12, (off > 12) & (off <= 24)
    while left.any() and len(out) < 4 and added(w[left]) >= 0.05 * total:
        count = (w * left) @ (near + 0.5 * wide)
        best = np.flatnonzero(count > count.max() - 1e-9)
        if len(best) > 1:
            best = best[np.argmax([added(w[left & near[:, c]]) + 0.5 * added(w[left & wide[:, c]]) for c in best])]
        k = left & (off[:, int(np.ravel(best)[0])] <= 24)
        left &= ~k
        q, r, n = w[k], np.radians(yaw[k]), added(w[k])
        out.append((np.degrees(np.arctan2(added(q * np.sin(r)), added(q * np.cos(r)))) % 360, added(q * height[k]) / n, np.sort(far[k])[k.sum() // 2], n / total))
    return out


def sight_file(name: str, parts: list) -> str:
    n = [(p[:, 6] <= 2000).sum() for p in parts]
    s = np.concatenate(parts)
    s = s[s[:, 6] <= 2000]
    cells, lines = {}, []
    for k, q in pd.DataFrame(s).groupby([np.floor(s[:, j] / 64).astype(int) for j in range(3)]):
        cells[k] = q.to_numpy()[:, 3:]
    for c in sorted({tuple(a + b for a, b in zip(k, off)) for k in cells for off in NEAR}):
        around = [(cells[k], w) for off, w in NEAR.items() if (k := tuple(a + b for a, b in zip(c, off))) in cells]
        q, w = np.concatenate([a for a, _ in around]), np.concatenate([np.full(len(a), w) for a, w in around])
        for part in range(4):
            i = (q[:, 0] == part) | (part == 0)
            if (n_eff := added(w[i])) >= 4:
                found = bearings(*q[i, 1:].T, w[i])
                lines.append("C %d %d %d %d %.1f %d %s" % (*c, part, n_eff, len(found), " ".join("%.0f %.1f %.0f %.3f" % b for b in found)))
    return "\n".join([f"SIGHT1 {name} 64 {len(lines)} {len(s)} {sum(k > 0 for k in n)}", *lines]) + "\n"


def make(want: list[str], home: Path, nets: Path | None, out: Path, only=None, say=print, rounds: int = 20) -> None:
    """nets: the folder with the networks the sniper places are for. rounds: how many whole openings from a start before it gets lanes"""
    if nets is None and "sniper" in want:
        say("sniper left out: it is made for one network file, name its folder with --nets")
        want = [w for w in want if w != "sniper"]
    for name, games in pd.read_parquet(home / "games.parquet").groupby("map"):
        if only and name not in only:
            continue
        start, split, f, got = time.time(), dict(zip(games.game, games.split)), pq.ParquetFile(home / "frames" / f"{name}.parquet"), {w: [] for w in want}
        sight = dict(list(pq.read_table(home / "sight" / f"{name}.parquet").to_pandas().groupby("game"))) if "sight" in want else {}
        for i in range(f.num_row_groups):
            for g, d in f.read_row_group(i, columns=COLUMNS).to_pandas().groupby("game", observed=True, sort=False):
                if "zones" in want and split.get(g) == "train" and (p := walked(d)):
                    got["zones"].append(p)
                if "lanes" in want:
                    got["lanes"].append(ways(d))
                if "sniper" in want:
                    got["sniper"].append(seconds(d))
                if g in sight:
                    got["sight"].append(sightings(d, sight[g]))
        if "sniper" in want and not (nets / f"{name}.bm").exists():
            say(f"{name}: no sniper places, it has no network in {nets}")
            got.pop("sniper")
        for w, parts in got.items():
            text = sniper_file(name, parts, Map(read_bm((nets / f"{name}.bm").read_bytes()))) if w == "sniper" else {"zones": zone_file, "lanes": lambda n, p: lane_file(n, p, least=rounds), "sight": sight_file}[w](name, parts)
            to = out / FILES[w].format(name)
            to.parent.mkdir(parents=True, exist_ok=True)
            to.write_text(text)
        say(f"{name}: {' '.join(got)} from {len(games)} matches, {time.time() - start:.0f} s", flush=True)
    say(f"-> {out}")
