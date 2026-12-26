"""The two binary kinds in a bots' folder, read to the last byte: only numbers in the ranges the game uses, no spare bytes, no text.
A name search can't do this: .nav is compressed, and short names occur by chance in any network."""
import re
import struct
import zlib

import numpy as np

from aqbots import schema

LAYERS, DISP, NEXT, MODE = 4, 16, 7, 4
JOINT = 2 * DISP
OUT = JOINT + NEXT + MODE + 1
MAX_IN, MAX_WIDTH, MAX_OUT, GOAL, HOLD, MAX_FILE = 192, 512, 128, 16, 3, 96 * 1024 * 1024      # botlib_model.h

INPUTS, USABLE, V2 = 214, 96, 105      # how many inputs there are; those from USABLE up to V2 are never exported


class Bad(Exception):
    pass


def need(ok, what: str) -> None:
    if not ok:
        raise Bad(what)


def numbers(a: np.ndarray, limit: float, what: str) -> None:
    need(np.isfinite(a).all() and (np.abs(a.astype(np.float64)) <= limit).all(), f"{what}: a number outside its range")


def nav(b: bytes) -> None:
    """version, two lengths, zlib: per node area, origin, type, number, in use, links (target, type, cost)"""
    need(len(b) > 9 and b[0] in (1, 2, 3), "version")
    size, packed = struct.unpack_from("<ii", b, 1)
    need(packed == len(b) - 9, "length")
    z = zlib.decompressobj()
    d = z.decompress(b[9:], size + 1)
    need(z.eof and not z.unused_data and len(d) == size, "compressed part")
    (n,), at = struct.unpack_from("<H", d, 0), 2
    for i in range(n):
        area, x, y, z_, kind, num, used, links = struct.unpack_from("<i3fBhiB", d, at)
        at += 24
        need(-1 <= area < 100000 and kind < 32 and num in (i, -1) and used in (0, 1) and links <= 32, "node")
        numbers(np.array([x, y, z_]), 8192, "place")
        for _ in range(links):
            target, what, cost = struct.unpack_from("<hBf", d, at)
            at += 7
            need(-1 <= target < n and what < 32, "link")
            numbers(np.array([cost]), 1e6, "cost")
    need(at == len(d), "bytes after the last node")


def ranks(a: np.ndarray, zones: int) -> None:
    need(a.size == 0 or a.min() >= -1 and a.max() < zones, "a rank that is no zone")


def bm(b: bytes) -> None:
    """the layout of BM_Load in engine/src/action/botlib/botlib_model.c"""
    need(b[:4] == b"AQBM" and 200 < len(b) <= MAX_FILE, "header")
    version, size, crc = struct.unpack_from("<III", b, 4)
    need(version in (1, 2) and size == len(b) and crc == zlib.crc32(b[16:]), "version, length or checksum")
    for at, ok in ((16, lambda s: s in schema.MAPS), (48, lambda s: re.fullmatch(r"(v4p|v3style|own)-[0-9a-f]{8}", s))):
        s, _, rest = b[at:at + 32].partition(b"\0")
        need(ok(s.decode("latin1")) and not rest.strip(b"\0"), "map or build number")
    h = struct.unpack_from(f"<2i{LAYERS + 1}i4i3i3i3i3i", b, 80)
    n_in, n_layers, sizes, rest = h[0], h[1], h[2:3 + LAYERS], h[3 + LAYERS:]
    disp, nxt, mode, n_out, s_, z_, runs, *box, c0, c1, c2 = rest
    need(len(box) == 6 and all(0 <= x <= 8192 for x in box[:3]) and all(1 <= x <= 2048 for x in (*box[3:], c0, c1, c2)) and 0 <= s_ <= 64 and 1 <= z_ <= 256 and 1 <= runs <= 4000000 and box[3] * box[4] * box[5] <= 64 * 1024 * 1024, "map box")
    need((disp, nxt, mode) == (DISP, NEXT, MODE) and 1 <= n_layers <= LAYERS and sizes[0] == n_in and sizes[n_layers] == n_out, "sizes")
    need(1 <= n_in <= MAX_IN and n_out <= MAX_OUT and all(0 < x <= MAX_WIDTH for x in sizes[:n_layers + 1]) and not any(sizes[n_layers + 1:]), "sizes")
    pos = 80 + 4 * len(h)

    def take(kind: str, count: int, limit: float, what: str) -> np.ndarray:
        nonlocal pos
        width = np.dtype(kind).itemsize
        start = (pos + width - 1) // width * width
        need(not b[pos:start].strip(b"\0") and start + width * count <= len(b), f"{what}: length")
        a = np.frombuffer(b, "<" + kind, count, start)
        pos = start + width * count
        numbers(a, limit, what)
        return a

    goal, extra = 0, [0, 0, 0]
    if version == 2:
        *extra, goal = (int(x) for x in take("i4", 4, 4096, "extra heads"))
        need(goal in (0, GOAL) and all(k in ((0, w) if goal else (0,)) for k, w in zip(extra, (goal + 1, goal + 1, HOLD))) and OUT + sum(extra) == n_out, "extra heads")
    else:
        need(n_out == OUT, "heads")
    x = take("i4", n_in, 4096, "inputs")
    need(((x >= 0) & (x < INPUTS) & ((x < USABLE) | (x >= V2))).all(), "inputs")
    take("f4", n_in, 1e5, "means")
    need((take("f4", n_in, 1e5, "spreads") > 0).all(), "spreads")
    for i in range(n_layers):
        take("f4", sizes[i] * sizes[i + 1], 1e3, "weights")
        take("f4", sizes[i + 1], 1e3, "weights")
    take("f4", DISP * 2, 1e4, "steps")
    take("f4", JOINT, 1e4, "holds")
    take("f4", JOINT * MODE, 1e4, "modes")
    take("f8", s_ * 3, 8192, "spawns")
    take("f8", z_ * 3, 8192, "zones")
    r = take("i2", runs * 5, 8192, "runs").reshape(-1, 5)      # two letters would be 12,000 and more
    lo, size3 = np.array(box[:3]), np.array(box[3:])      # a run is iz iy ix0 ix1 zone
    q = r[:, [2, 3, 1, 0]].astype(int) - lo[[0, 0, 1, 2]]
    need((q >= 0).all() and (q < size3[[0, 0, 1, 2]]).all() and (q[:, 0] <= q[:, 1]).all() and r[:, 4].min() >= 0 and r[:, 4].max() < z_, "runs outside the map")
    ranks(take("i2", z_ * 6, 256, "exits"), z_)
    take("f4", (s_ + 1) * 5 * (z_ + 1) * z_ * NEXT, 1e4, "exits")
    take("f4", 2 * c0 * c1 * c2 * 8, 1e4, "cells")
    take("f4", 16, 1e4, "cells")
    for q in (0, 1):
        if extra[q]:
            ranks(take("i2", z_ * goal, 256, "goals"), z_)
            take("f4", (s_ + 1) * 5 * (z_ + 1) * z_ * (goal + 1), 1e4, "goals")
    need(pos == len(b), "bytes after the last table")


def problem(suffix: str, b: bytes) -> str:
    try:
        {".nav": nav, ".bm": bm}[suffix](b)
    except (Bad, struct.error, zlib.error, ValueError) as ex:
        return str(ex) or type(ex).__name__
    return ""
