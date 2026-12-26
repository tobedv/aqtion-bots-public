"""One match as read from its recording -> the table everything learns from: a row per living player and 0.1 s.

- round_t counts from the start signal; players spawn 4.1 s before it. Time between rounds and dead players are left out.
- Bots are recorded with a third of their pitch and as dead before the signal (health -1 marks them); both are put right here.
- Speed is a central difference over 0.2 s, one-sided at the ends, empty across gaps and above MAX_SPEED (that's a respawn).
"""
import hashlib

import numpy as np
import pandas as pd

FPS = 10
MAX_SPEED = 1200.0
GAP = 3      # a bigger hole in a player's frames ends a stretch
EYE, CHEST = 22.0, 11.0
NUMBERS = ["frame", "round", "round_t", "client", "team", "x", "y", "z", "pitch", "yaw", "health", "fov", "ducked", "items", "ammo"]


def split_of(game: str) -> str:
    h = int(hashlib.sha1(game.encode()).hexdigest()[:8], 16) % 100
    return "train" if h < 80 else "val" if h < 90 else "test"


def turned(d):
    return (d + 180.0) % 360.0 - 180.0


def stretches(a, frames, rounds):
    """per client with two frames or more: which rows, how many frames to the next, and whether both belong together"""
    for c in range(a.shape[1]):
        i = np.flatnonzero(~np.isnan(a[:, c]))
        if len(i) > 1:
            yield c, i, np.diff(frames[i]), (np.diff(frames[i]) <= GAP) & (np.diff(rounds[i]) == 0)


def speed_of(a, frames, rounds):
    out = np.full(a.shape, np.nan, np.float32)
    for c, i, step, joined in stretches(a, frames, rounds):
        v = np.where(joined, np.diff(a[i, c]) / (step / FPS), np.nan)
        before, after = np.r_[np.nan, v], np.r_[v, np.nan]
        mean = (before + after) / 2.0
        out[i, c] = np.where(np.isnan(mean), np.where(np.isnan(before), after, before), mean)
    return out


def turn_of(a, frames, rounds):
    out = np.full(a.shape, np.nan, np.float32)
    for c, i, step, joined in stretches(a, frames, rounds):
        out[i[1:], c] = np.where(joined, turned(np.diff(a[i, c])) / (step / FPS), np.nan)
    return out


def nearest(d, m):
    d = np.where(m, d, np.inf).min(axis=2)
    return np.where(np.isinf(d), np.nan, d)


def happened(e: pd.DataFrame, frames, clients, by_name: dict) -> dict:
    """shots, hits, damage taken, kills and deaths per frame and client"""
    out = {k: np.zeros((len(frames), len(clients)), int) for k in ("fired", "hits", "dmg_in", "kills", "dies")}
    row, col = {int(f): i for i, f in enumerate(frames)}, {int(c): i for i, c in enumerate(clients)}

    def add(what, i, client, n=1):
        if client in col:
            out[what][i, col[client]] += n
    e = e[e.kind.isin(("fire", "hit", "dmg", "kill"))]
    for f, kind, client, text in zip(e.frame, e.kind, e.client, e.text):
        if (i := row.get(int(f))) is None:
            continue
        part, c = text.split("|"), int(client or -1)
        if kind == "fire":
            add("fired", i, c)
        elif kind == "hit":
            add("hits", i, c if c >= 0 else by_name.get(part[0]))
        elif kind == "dmg" and len(part) > 1:
            add("dmg_in", i, c, int(float(part[1])) if part[1].isdigit() else 0)
        elif kind == "kill" and len(part) > 1:
            victim, killer = by_name.get(part[0]), by_name.get(part[1])
            add("dies", i, victim)
            if killer != victim:
                add("kills", i, killer)
    return out


def in_view(sight: pd.DataFrame, frames, clients) -> np.ndarray:
    """[frame, a, b]: a can see b"""
    out, col = np.zeros((len(frames), len(clients), len(clients)), bool), {int(c): i for i, c in enumerate(clients)}
    for (a, b), q in sight.sort_values(["frame", "bits"]).groupby(["a", "b"]):
        if a in col and b in col:
            at = np.r_[np.searchsorted(frames, q.frame), len(frames)]
            for start, end, bits in zip(at, at[1:], q.bits):
                if bits:
                    out[start:end, col[a], col[b]] = True
    return out


def table(players: pd.DataFrame, events: pd.DataFrame, sight: pd.DataFrame | None, game: str) -> pd.DataFrame:
    """players, events: the reader's tables as text; without sight what was in view stays empty"""
    d = players.assign(**{k: pd.to_numeric(players[k], errors="coerce") for k in [*NUMBERS, "pm_type"]})
    before = (d.health == -1) & d.round_t.between(-4.2, 0)
    d = d[(d.round_t > -90) & d.team.notna() & (d.team != 0) & ((d.pm_type.fillna(0) == 0) | before) & (d.client >= 0)].reset_index(drop=True)
    if d.empty:
        return pd.DataFrame()
    frames, i = np.unique(d.frame.to_numpy(int), return_inverse=True)
    clients, j = np.unique(d.client.to_numpy(int), return_inverse=True)
    n, m = len(frames), len(clients)

    def grid(k):
        g = np.full((n, m), np.nan)
        g[i, j] = d[k]
        return g
    x, y, z, yaw, pitch, health, team = (grid(k) for k in ("x", "y", "z", "yaw", "pitch", "health", "team"))
    pitch = np.where(health == -1, pitch * 3.0, pitch)
    rounds = np.zeros(n)
    rounds[i] = d["round"]
    alive = ~np.isnan(x)
    c = {k: speed_of(a, frames, rounds) for k, a in (("vx", x), ("vy", y), ("vz", z))}
    c["speed"] = np.hypot(c["vx"], c["vy"])
    jump = c["speed"] > MAX_SPEED
    for a in c.values():
        a[jump] = np.nan
    c |= dict(pitch=pitch, dyaw=turn_of(yaw, frames, rounds), dpitch=turn_of(pitch, frames, rounds))

    what = happened(events, frames, clients, dict(zip(d.name, d.client.astype(int))))
    for a, b in zip(*np.nonzero(what["dies"] * ~alive)):      # written down when the victim is gone already: move it to their last living frame
        k = max(0, a - GAP)
        live = np.flatnonzero(alive[k:a + 1, b])
        if len(live):
            what["dies"][k + live[-1], b] += what["dies"][a, b]

    dx, dy = x[:, None] - x[:, :, None], y[:, None] - y[:, :, None]
    far, both = np.sqrt(dx * dx + dy * dy), alive[:, :, None] & alive[:, None]
    same = team[:, :, None] == team[:, None]
    mate, enemy = same & both & ~np.eye(m, dtype=bool), ~same & both
    c |= dict(mates_alive=mate.sum(axis=2), enemies_alive=enemy.sum(axis=2), mate_d=nearest(far, mate), enemy_d=nearest(far, enemy))
    if sight is None:
        c |= dict.fromkeys(("enemy_vis_n", "seen_by_n", "vis_enemy_d", "vis_enemy_off", "since_vis"), np.full((n, m), np.nan))
    else:
        seen = in_view(sight, frames, clients) & enemy
        near = np.where(seen, far, np.inf).argmin(axis=2)[:, :, None]
        tx, ty = (np.take_along_axis(a, near, 2)[:, :, 0] for a in (dx, dy))
        up = np.arctan2(z[np.arange(n)[:, None], near[:, :, 0]] + CHEST - (z + EYE), np.hypot(tx, ty))
        p, side = np.radians(-turned(pitch)), np.radians(yaw) - np.arctan2(ty, tx)
        off = np.degrees(np.arccos(np.clip(np.cos(p) * np.cos(up) * np.cos(side) + np.sin(p) * np.sin(up), -1.0, 1.0)))
        some = seen.any(axis=2)
        since = np.full((n, m), np.nan, np.float32)
        for b in range(m):
            k = np.flatnonzero(alive[:, b])
            last = pd.Series(np.where(some[k, b], frames[k], np.nan)).groupby((np.diff(rounds[k], prepend=rounds[k[0]]) != 0).cumsum()).ffill()
            since[k, b] = (frames[k] - last) / FPS
        c |= dict(enemy_vis_n=seen.sum(axis=2), seen_by_n=seen.sum(axis=1), vis_enemy_d=nearest(far, seen), vis_enemy_off=np.where(some, off, np.nan), since_vis=since)
    for k, a in {**c, **what}.items():
        d[k] = a[i, j]
    return d.assign(game=game, split=split_of(game))
