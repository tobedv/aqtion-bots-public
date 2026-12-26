"""Step "fight-moves": how each player moves in a fight, from the shared tables.

Target of a frame = the nearest enemy with a line of sight either way. lat = speed across the line to him, 10 Hz central difference.
cells  sums per game, player, gun class, range, firing (own shot within 0.3 s), under fire (an enemy in sight shot within 0.5 s with the
       crosshair within 10 deg, or a hit in the last 1 s), first second of contact
legs   sideways legs (|lat| >= 60 u/s, one sign): length in 0.1 s and how it ended (0 other, 1 turned round, 2 stopped, 3 cut)
Only full 5 v 5 rounds count; a game needs three.
"""
import warnings

import numpy as np
import pandas as pd

EYE, CHEST = 22.0, 11.0
GUNS = {"m4": 1, "sniper": 2, "machn": 3, "shotg": 4, "cannon": 5, "blast": 6, "dual": 7, "knife": 8, "handgr": 9}
SHOT_GUNS = {"m4": 1, "sniper": 2, "mp5": 3, "m3": 4, "hc": 5, "mk23": 6, "dual": 7}
GUN_CLASS = np.array([3, 0, 1, 0, 3, 3, 2, 2, 3, 3])  # 0 spray, 1 sniper, 2 pistol, 3 other
RANGES = (400, 800)
KEY = ["p", "gc", "rb", "fire", "uf", "c1"]


def off3(dx, dy, dz, yaw, pitch):
    """angle between the view and the line to a point, degrees"""
    vy, vp = np.radians(yaw), np.radians(-((pitch + 180) % 360 - 180))
    ty, tp = np.arctan2(dy, dx), np.arctan2(dz, np.hypot(dx, dy))
    return np.degrees(np.arccos(np.clip(np.cos(vp) * np.cos(tp) * np.cos(vy - ty) + np.sin(vp) * np.sin(tp), -1, 1)))


def runs(m):
    d = np.diff(np.r_[False, m, False].astype(np.int8))
    return np.flatnonzero(d == 1), np.flatnonzero(d == -1)


def dilate(a, before, after):
    """any of a in [f - before, f + after] along axis 0"""
    s = np.concatenate([np.zeros((1,) + a.shape[1:], np.int32), np.cumsum(a, 0, dtype=np.int32)])
    i = np.arange(len(a))
    return s[np.minimum(i + after + 1, len(a))] - s[np.maximum(i - before, 0)] > 0


def velocity(a):
    v = np.full(a.shape, np.nan, np.float32)
    v[1:-1] = (a[2:] - a[:-2]) / 0.2
    one = np.full(a.shape, np.nan, np.float32)
    one[1:] = (a[1:] - a[:-1]) / 0.1
    v = np.where(np.isfinite(v), v, one)
    v[np.abs(v) > 1500] = np.nan
    return v


def game(d: pd.DataFrame, e: pd.DataFrame, sight: pd.DataFrame, map_name: str, people: bool = True):
    """cells and legs of one game, or None if it has fewer than three full rounds"""
    gid = d.game.iloc[0]
    d = d[d.team.isin([1, 2])]
    starts = e[e.kind == "round_start"].groupby("round").size()
    d = d[~d["round"].isin(starts[starts >= 2].index)]
    if not len(d):
        return None
    f0, f1 = int(d.frame.min()), int(d.frame.max())
    nf = f1 - f0 + 1
    clients = np.sort(d.client.unique())
    nc = len(clients)
    at = {int(c): k for k, c in enumerate(clients)}
    fi, cc = d.frame.to_numpy() - f0, np.searchsorted(clients, d.client.to_numpy())

    def grid(col, fill=np.nan, dt=np.float32):
        a = np.full((nf, nc), fill, dt)
        a[fi, cc] = d[col].to_numpy()
        return a

    X, Y, Z, YAW, PITCH, FOV, DUCK = (grid(k) for k in ("x", "y", "z", "yaw", "pitch", "fov", "ducked"))
    TEAM = grid("team", 0, np.int8)
    GUN = np.zeros((nf, nc), np.int8)
    GUN[fi, cc] = [GUNS.get(x, 0) for x in d.gun.astype(str)]
    A = np.isfinite(X)
    RND = np.full(nf, -1)
    RND[fi] = d["round"].to_numpy()
    player_of_row = d.player.astype(str).to_numpy()
    client_of, player = {}, []
    for k in range(nc):
        u, n = np.unique(player_of_row[cc == k], return_counts=True)
        player.append(u[n.argmax()])
        for q in u:
            client_of.setdefault(q, k)

    act = e[e.kind == "round_action"].groupby("round").frame.min() - f0
    end = e[e.kind == "round_end"].groupby("round").frame.min() - f0
    INR = np.zeros(nf, bool)
    full = 0
    for r in sorted(set(d["round"])):
        if r not in act.index:
            continue
        a, q = int(act[r]), np.flatnonzero(RND == r)
        en = min(int(end[r]) if r in end.index else int(q.max()), nf - 1)
        lv = np.flatnonzero(A[:en + 1].any(1) & (RND[:en + 1] == r))
        en = int(lv.max()) if len(lv) else en
        if en <= a + 20 or a < 0:
            continue
        al, tm = A[a:a + 5].any(0), TEAM[a:a + 5].max(0)
        if (al & (tm == 1)).sum() == 5 and (al & (tm == 2)).sum() == 5:
            INR[a:en + 1] = True
            full += 1
    if full < 3:
        return None

    VX, VY, VZ = velocity(X), velocity(Y), velocity(Z)
    SP = np.hypot(VX, VY)
    B = np.zeros((nf, nc, nc), bool)
    s = sight[sight.a.isin(at) & sight.b.isin(at)].sort_values("frame", kind="stable")
    for (a_, b_), q in s.groupby(["a", "b"]):
        fr, bt = np.clip(q.frame.to_numpy() - f0, 0, nf), q.bits.to_numpy()
        for k in range(len(fr)):
            if bt[k]:
                B[fr[k]:(fr[k + 1] if k + 1 < len(fr) else nf), at[a_], at[b_]] = True
    B &= A[:, :, None] & A[:, None, :] & (TEAM[:, :, None] != TEAM[:, None, :]) & INR[:, None, None]
    M = B | B.transpose(0, 2, 1)
    dx, dy = X[:, None, :] - X[:, :, None], Y[:, None, :] - Y[:, :, None]
    D = np.where(M, np.hypot(dx, dy), np.inf)
    OFF = np.where(M, off3(dx, dy, Z[:, None, :] + CHEST - Z[:, :, None] - EYE, YAW[:, :, None], PITCH[:, :, None]), 999)
    SEE = B & (OFF < (np.minimum(FOV, 100) / 2)[:, :, None])

    # the shot row of a recorded match comes one frame after the shot; bots' rows are in step
    FIRE = np.zeros((nf, nc), bool)
    fe = e[(e.kind == "fire") & e.client.isin(at)]
    fg = np.array([SHOT_GUNS.get(g, 0) for g in fe.gun.fillna("")], int)
    ff = fe.frame.to_numpy(int) - f0 - (1 if people else 0)
    ok = (ff >= 0) & (ff < nf) & (fg > 0)
    fc = np.array([at[int(c)] for c in fe.client], int)
    FIRE[ff[ok], fc[ok]] = True
    HIT = np.zeros((nf, nc), bool)
    for f, v in e[e.kind == "hit"][["frame", "other"]].itertuples(index=False):
        if 0 <= f - f0 < nf and v in client_of:
            HIT[f - f0, client_of[v]] = True
    FIRING = dilate(FIRE, 3, 3)
    UNDER = (dilate(FIRE, 5, 0)[:, None, :] & M & (OFF.transpose(0, 2, 1) < 10)).any(2) | dilate(HIT, 10, 0)

    T, has = D.argmin(2), np.isfinite(D.min(2))
    ff_, pp = np.nonzero(has)
    tt = T[ff_, pp]
    RG = np.full((nf, nc), np.nan, np.float32)
    RG[ff_, pp] = D[ff_, pp, tt]
    ux = (X[ff_, tt] - X[ff_, pp]) / np.maximum(RG[ff_, pp], 1)
    uy = (Y[ff_, tt] - Y[ff_, pp]) / np.maximum(RG[ff_, pp], 1)
    LAT, FWD = np.full((nf, nc), np.nan, np.float32), np.full((nf, nc), np.nan, np.float32)
    LAT[ff_, pp] = -VX[ff_, pp] * uy + VY[ff_, pp] * ux
    FWD[ff_, pp] = VX[ff_, pp] * ux + VY[ff_, pp] * uy
    AIR, STILL = np.abs(VZ) > 40, None
    STILL = (SP < 40) & ~AIR
    gc, RB = GUN_CLASS[GUN], np.digitize(RG, RANGES)

    seen = (SEE | SEE.transpose(0, 2, 1)).any(2)
    FIRST = np.zeros((nf, nc), bool)
    legs = []
    for p in range(nc):
        on = np.flatnonzero(seen[:, p])
        for t in (on[np.r_[True, np.diff(on) > 30]] if len(on) else []):
            w = np.arange(t, min(t + 11, nf))
            FIRST[w[A[w, p] & (RND[w] == RND[t])], p] = True
        la = LAT[:, p]
        for sign in (1, -1):
            for i, j in zip(*runs(np.nan_to_num(la * sign) >= 60)):
                k = j
                while k < nf and k - j < 3 and np.isfinite(la[k]) and abs(la[k]) < 60:
                    k += 1
                if j >= nf or not np.isfinite(la[j]):
                    kind = 3
                elif k < nf and np.isfinite(la[k]) and la[k] * sign <= -60:
                    kind = 1
                else:
                    kind = 2 if SP[j:j + 3, p].min() < 40 else 0
                legs.append((player[p], gc[i, p], RB[i, p], FIRING[i:j, p].mean() > .5, UNDER[i:j, p].mean() > .5, j - i, kind,
                             i == 0 or not np.isfinite(la[i - 1]), AIR[i:j, p].mean() > .3))
    f, p = np.nonzero(has & np.isfinite(SP) & np.isfinite(LAT))
    h = SP[f, p]
    cells = pd.DataFrame(dict(
        p=np.array(player, object)[p], gc=gc[f, p], rb=RB[f, p], fire=FIRING[f, p], uf=UNDER[f, p], c1=FIRST[f, p], n=1, gr=~AIR[f, p],
        still=STILL[f, p], duck=DUCK[f, p] > 0, alat=np.abs(LAT[f, p]), sp=h, side=(np.abs(LAT[f, p]) >= .7071 * h) & (h >= 40),
        shot=FIRE[f, p], shotstill=FIRE[f, p] & STILL[f, p])).groupby(KEY).sum().astype(np.float32).reset_index()
    out = [cells, pd.DataFrame(legs, columns="p gc rb fire uf len end cut air".split())]
    for q in out:
        q.insert(0, "map", map_name)
        q.insert(0, "game", gid)
    return out


def quiet():
    warnings.filterwarnings("ignore", "All-NaN|Mean of empty")
