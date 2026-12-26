"""The networks per map (<map>.bm in bot_model_dir): one network for all maps, then its last layer once more for each.

First it learns from everybody, then two rounds more with the bots' own players counted three times, then only the last layer on each map's own matches. A quarter
of the matches makes the tables per zone instead (map_state.py), so the network can't learn to trust those too much.
"""
import time
import zlib
from pathlib import Path

import numpy as np
import pandas as pd
import pyarrow.parquet as pq
import torch
import torch.nn.functional as F
from torch import nn

from aqbots.steps import map_state as ms
from aqbots.steps.map_files import with_zones

WIDTH, BATCH, TIMES = 256, 1024, 3
ROWS, HELD_ROWS, HELD = 800_000, 50_000, 50      # rows a map to learn from and to check on, and the matches those come from at most
WEIGHT = {"joint": 0.5}
AT = dict(zip(ms.HEADS, np.cumsum([0, *ms.HEADS.values()])))


def network(count: int) -> nn.Sequential:
    net = nn.Sequential(nn.Linear(count, WIDTH), nn.ReLU(), nn.Linear(WIDTH, WIDTH), nn.ReLU(), nn.Linear(WIDTH, sum(ms.HEADS.values())))
    for k in (0, 2, 4):
        nn.init.normal_(net[k].weight, std=(2 / net[k].in_features) ** 0.5 if k < 4 else 0.01 / WIDTH ** 0.5)
        nn.init.zeros_(net[k].bias)
    return net


def wrong(out, y: dict) -> dict:
    """per question how badly it guessed, summed over the rows, and how many rows had an answer"""
    got = {}
    for k, n in ms.HEADS.items():
        z, a = out[:, AT[k]:AT[k] + n], y[k]
        if n == 1:
            got[k] = F.binary_cross_entropy_with_logits(z[:, 0], a.float(), reduction="sum"), len(a)
        else:
            got[k] = F.cross_entropy(z, a.long(), ignore_index=-1, reduction="sum"), int((a >= 0).sum())
    return got


class Scale(nn.Module):
    def __init__(self, x):
        super().__init__()
        x = x[::max(1, len(x) // 500_000)]
        std = x.std(axis=0)
        self.mean, self.std = torch.from_numpy(x.mean(axis=0)), torch.from_numpy(np.where(std < 1e-3, 1, std).astype(np.float32))

    def forward(self, x):
        return ((x - self.mean) / self.std).clip(-10, 10)


def check(net, scale, x, y) -> dict:
    sums = {k: [0.0, 0] for k in ms.HEADS}
    with torch.no_grad():
        for i in range(0, len(x), 65536):
            for k, (a, n) in wrong(net(scale(torch.from_numpy(x[i:i + 65536]))), {k: torch.from_numpy(v[i:i + 65536]) for k, v in y.items()}).items():
                sums[k][0] += a.item()
                sums[k][1] += n
    return {k: a / max(n, 1) for k, (a, n) in sums.items()}


def total(v: dict) -> float:
    return sum(WEIGHT.get(k, 1.0) * x for k, x in v.items())


def learn(net, scale, x, y, held, rounds: int, rate: float, rows=None, last_only=False, seed=1, say=print, name=""):
    """keeps the best round on the matches held back. rows: which to learn from, some of them more than once"""
    rows, rng, start = np.arange(len(x)) if rows is None else rows, np.random.default_rng(seed), time.time()
    layers = [net[4]] if last_only else [net[0], net[2], net[4]]
    opt = torch.optim.Adam([dict(params=[k.weight for k in layers], weight_decay=1e-6), dict(params=[k.bias for k in layers])], lr=rate)
    steps, step = max(1, rounds * len(rows) // BATCH), 0
    best, kept = (total(check(net, scale, *held)) if last_only else np.inf), {k: v.clone() for k, v in net.state_dict().items()}
    for r in range(rounds):
        order = rng.permutation(rows)
        for i in range(0, len(order) - BATCH + 1, BATCH):
            j = np.sort(order[i:i + BATCH])
            for g in opt.param_groups:
                g["lr"] = rate * 0.5 * (1 + np.cos(np.pi * min(step / steps, 1)))
            z = scale(torch.from_numpy(x[j]))
            if last_only:
                with torch.no_grad():
                    z = net[:4](z)
            out = net[4](z) if last_only else net(z)
            bad = sum(WEIGHT.get(k, 1.0) * a for k, (a, _) in wrong(out, {k: torch.from_numpy(v[j]) for k, v in y.items()}).items()) / BATCH
            opt.zero_grad()
            bad.backward()
            opt.step()
            step += 1
        v = check(net, scale, *held)
        say(f"{name} round {r + 1} of {rounds}: {total(v):.4f} on matches held back ({', '.join(f'{k} {a:.3f}' for k, a in v.items())}), {time.time() - start:.0f} s", flush=True)
        if total(v) < best:
            best, kept = total(v), {k: a.clone() for k, a in net.state_dict().items()}
    net.load_state_dict(kept)
    return net


def by_move(y: dict) -> dict:
    """what a movement class means for mode and hold in the rows learned from, so that a draw can't contradict itself"""
    n = 2 * ms.MOVES
    hold = (np.bincount(y["joint"], y["hold"], n) + 0.5) / (np.bincount(y["joint"], minlength=n) + 1)
    mode = np.zeros((n, 4))
    np.add.at(mode, (y["joint"], y["mode"]), 1)
    return dict(hold_of=hold, mode_of=(mode + 0.25) / (mode.sum(axis=1, keepdims=True) + 1))


def file(m: ms.Map, net, scale, tab: dict, y: dict, name="own") -> bytes:
    """zones, starts and movement classes stay as in m"""
    w = {f"{a}{k}": getattr(net[2 * k], b).detach().numpy() for k in range(3) for a, b in (("w", "weight"), ("b", "bias"))}
    w = {k: v.T if k[0] == "w" else v for k, v in w.items()}
    mark = zlib.crc32(b"".join(np.ascontiguousarray(v).tobytes() for v in w.values()))
    return ms.write_bm({**m.file, **{k: v for k, v in tab.items() if not k.endswith("_place")}, **w, **by_move(y), "mean": scale.mean.numpy(), "std": scale.std.numpy(), "id": f"{name}-{mark:08x}"})


class TooFew(ValueError):
    pass


def lot(game: str, what: str) -> float:
    return zlib.crc32(f"{what} {game}".encode()) / 2 ** 32


def some(s: pd.DataFrame, most: int) -> pd.DataFrame:
    return s if len(s) <= most else s.iloc[np.sort(np.random.default_rng(1).choice(len(s), most, replace=False))]


def read(home: Path, games: pd.DataFrame, m: ms.Map, styles: dict) -> tuple:
    """one map's matches -> the tables per zone, and inputs, answers and players of the rows to learn from and of those held back"""
    split, f = dict(zip(games.game, games.split)), pq.ParquetFile(home / "frames" / f"{m.file['map']}.parquet")
    checked = set(sorted((g for g, v in split.items() if v == "val"), key=lambda g: lot(g, "held"))[:HELD])
    got = {"tables": [], "learn": [], "held": []}
    for i in range(f.num_row_groups):
        for g, d in f.read_row_group(i, columns=ms.COLUMNS).to_pandas().groupby("game", observed=True):
            use = "held" if g in checked else ("tables" if lot(g, "tables") < 0.25 else "learn") if split.get(g) == "train" else None
            if use and (s := ms.states(d, m)) is not None:
                often = {"tables": s.frame % 2, "learn": (s.frame + 7 * s.client) % 10, "held": (s.frame + 7 * s.client) % 5}[use]
                got[use].append(s[s.good & ~s.won & (often == 0)])
    if not all(got.values()):
        raise TooFew("too few matches: none " + " and none ".join({"tables": "for its tables", "learn": "to learn from", "held": "to check on"}[k] for k, v in got.items() if not v))
    tab, out = ms.tables(pd.concat(got.pop("tables"), ignore_index=True), m), []
    for k, most in (("learn", ROWS), ("held", HELD_ROWS)):
        s = some(pd.concat(got.pop(k), ignore_index=True), most)
        who = s.player.str.split("~").str[0]
        style = np.array([styles.get(p, [0.0] * 8) for p in who.unique()])[pd.factorize(who)[0]]
        out.append((ms.inputs(s, m, tab, style), ms.answers(s, m, tab), who.isin(styles).to_numpy()))
    return tab, *out


def joined(got: dict, k: int) -> tuple:
    """all maps' rows in one block; each map keeps a view into it, so nothing is held twice"""
    x, at = np.empty((sum(len(v[k][0]) for v in got.values()), next(iter(got.values()))[k][0].shape[1]), np.float32), 0
    for name, v in got.items():
        a, y, own = v[k]
        x[at:at + len(a)] = a
        got[name] = *v[:k], (x[at:at + len(a)], y, own), *v[k + 1:]
        at += len(a)
        del a, v
    return x, {q: np.concatenate([v[k][1][q] for v in got.values()]) for q in ms.HEADS}, np.concatenate([v[k][2] for v in got.values()])


def twice_more(own):
    """rows of the bots' own players TIMES times, the others once"""
    return np.r_[np.arange(len(own)), np.tile(np.flatnonzero(own), TIMES - 1)]


def make(home: Path, bots: Path | None, out: Path, rounds=(6, 2, 2), say=print, zones: Path | None = None) -> None:
    """zones: a folder with own zone files (map_files.py); without it the zones of the networks in bots stay. Without bots a network starts from its zones alone"""
    torch.manual_seed(1)
    start, got, roster = time.time(), {}, [x.split() for x in ((bots / "roster.txt").read_text().splitlines() if bots else []) if x and x[0] != "#"]
    styles = {x[0]: [float(v) for v in x[-8:]] for x in roster}
    for name, games in pd.read_parquet(home / "games.parquet").groupby("map"):
        m = ms.read_bm((bots / "maps" / "model" / f"{name}.bm").read_bytes()) if bots else ms.blank(name)
        m = ms.Map(with_zones(m, zones / f"{name}.zones") if zones else m)
        try:
            got[name] = m, *read(home, games, m, styles)
        except TooFew as e:
            say(f"{name}: left out, {e}", flush=True)
            continue
        say(f"{name}: {len(got[name][2][0])} rows to learn from, {len(got[name][3][0])} held back, {time.time() - start:.0f} s", flush=True)
    if not got:
        return
    (x, y, own), held = joined(got, 2), joined(got, 3)[:2]
    scale = Scale(x)
    net = learn(network(x.shape[1]), scale, x, y, held, rounds[0], 2e-3, say=say, name="all maps")
    net = learn(net, scale, x, y, held, rounds[1], 2e-4, rows=twice_more(own), seed=2, say=say, name="the bots' players")
    (out / "model").mkdir(parents=True, exist_ok=True)
    everybody = {k: v.clone() for k, v in net.state_dict().items()}
    for name, (m, tab, (x, y, own), held) in got.items():
        net.load_state_dict(everybody)
        rows = twice_more(own)
        learn(net, scale, x, y, held[:2], rounds[2], 5e-4, rows=rows, last_only=True, seed=3, say=say, name=name)
        (out / "model" / f"{name}.bm").write_bytes(file(m, net, scale, tab, {k: v[rows] for k, v in y.items()}))
    say(f"{len(got)} maps -> {out / 'model'}")
