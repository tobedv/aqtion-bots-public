"""One match on a dedicated server: bots only, recorded, then read back from the recording. Needs the built engine and the game's maps."""
import json
import os
import shutil
import socket
import subprocess
import sys
import time
from pathlib import Path

# rounds of 1:30, and teams that start at the farthest spawns (512 in dmflags), as in pickup matches
BASE = {
    "deathmatch": 1, "teamplay": 1, "roundtimelimit": 1.5, "timelimit": 0, "maxclients": 16, "dmflags": 8976, "ff_afterround": 1,
    "bot_enable": 1, "bot_countashuman": 1, "bot_navautogen": 1, "bot_humandata": 1, "bot_humangoals": 1, "bot_aim": 1, "bot_debug": 1,
    "bot_chat": 0, "bot_cleannames": 1, "bot_reportasclient": 0, "ltk_loadbots": 0, "bot_telemetry": 0, "public": 0,
    "sv_mvd_enable": 1, "sv_mvd_suspend_time": 0, "sv_mvd_disconnect_time": 0, "sv_mvd_nomsgs": 0, "sv_mvd_maxsize": 0, "sv_mvd_maxtime": 0,
}
NAMES = "Alder Aspen Birch Bramble Cedar Clover Fern Heather Juniper Larch Laurel Linden Maple Nettle Poplar Rowan Sorrel Spruce Thistle Willow".split()      # of plain bots
WORDS = {"females.txt": NAMES, "males.txt": NAMES, "other.txt": NAMES, "prefix.txt": ["a"], "postfix.txt": ["z"], "clans.txt": ["bots"], "team_names.txt": ["bots"]}


def engine_files(engine: Path) -> tuple[Path, Path]:
    build = engine / "build"
    server, lib = build / "q2proded", next(iter([*build.glob("game*.so"), *build.glob("game*.dylib")]), None)
    if not server.exists() or lib is None:
        raise FileNotFoundError(f"no built engine in {build}: run ./bootstrap.sh --engine")
    return server, lib


def free_port(slot: int) -> int:
    """another game server may run on this machine; each slot looks at its own row of ports"""
    for port in range(28000 + slot, 29900, 100):
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            try:
                s.bind(("127.0.0.1", port))
                return port
            except OSError:
                pass
    raise RuntimeError("no free port")


def home(root: Path, slot: int, bots: Path | None, lib: Path) -> Path:
    """a slot's own game folder. The map files are links, but .learn is a fresh copy: the game writes to it"""
    h = root / f"slot{slot}"
    b = h / "action" / "bots"
    if h.exists():
        shutil.rmtree(h)
    for d in (b / "nav", b / "human", b / "model", h / "action" / "demos", h / "action" / "telemetry"):
        d.mkdir(parents=True)
    shutil.copy2(lib, h / "action" / lib.name)
    for f, w in WORDS.items():
        (b / f).write_text(("\n".join(w) + "\n") * 200)      # the game draws one line too far now and then: with one line always
    if bots:
        for f in (bots / "maps" / "nav").glob("*.nav"):
            shutil.copy2(f, b / "nav" / f.name)
        for f in (bots / "maps" / "human").glob("*"):
            (shutil.copyfile if f.suffix == ".learn" else os.symlink)(f.resolve(), b / "human" / f.name)
    return h


def play(m: dict, slot: int, root: Path, engine: Path, game: Path, bots: Path | None, settings: dict[str, str], minutes: float, keep_demo: bool = False) -> dict:
    """m: id, map, t1, t2 (player ids; empty lists = plain bots). Returns the record of the match; its files lie in root/matches/<id>"""
    server, lib = engine_files(engine)
    h = home(root, slot, bots, lib)
    out = root / "matches" / m["id"]
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    ids = m["t1"] + m["t2"]
    kv = {**{k: str(v) for k, v in BASE.items()}, **settings}
    after = []
    if ids:
        from aqbots.test.versions import roster_for
        kv |= {"bot_persona_file": str(roster_for(bots, ids, h / "roster.txt").resolve())}
        if len(ids) == 10:
            kv["bot_teamfill"] = "5"
        for x, y in zip(m["t1"], m["t2"], strict=True):
            after += ["+sv", "addbot", x, "1", "+sv", "addbot", y, "2"]
    else:
        after = ["+sv", "bots", str(m.get("bots", 10))]
    name = "match"
    cmd = [str(server.resolve()), "+set", "basedir", str(game.resolve()), "+set", "homedir", str(h.resolve()), "+set", "net_ip", "127.0.0.1", "+set", "net_port", str(free_port(slot))]
    for k, v in kv.items():
        cmd += ["+set", k, v]
    cmd += ["+" + k for k in sorted(settings) if k.startswith("bot_") and "/" not in settings[k]]      # prints each value back into the log
    cmd += ["+map", m["map"], "+mvdrecord", name] + after
    t0 = time.time()
    log = out / "console.log"
    with open(log, "w") as f:
        p = subprocess.Popen(cmd, cwd=h, stdin=subprocess.PIPE, stdout=f, stderr=subprocess.STDOUT, text=True)
        try:
            demo = h / "action" / "demos" / f"{name}.mvd2"
            while not demo.exists() and p.poll() is None and time.time() - t0 < 60:      # the clock starts with the recording, not with loading
                time.sleep(0.1)
            p.wait(timeout=minutes * 60)
            ended = "early"
        except subprocess.TimeoutExpired:
            ended = "ok"
            try:
                p.stdin.write("quit\n")
                p.stdin.flush()
                p.wait(timeout=60)
            except (BrokenPipeError, subprocess.TimeoutExpired):
                p.kill()
                p.wait()
                ended = "killed"
    r = dict(match=m["id"], pair=m["pair"], map=m["map"], line=m["line"], mode=m["mode"], node="here", ended=ended, play_s=round(time.time() - t0, 1), t1=m["t1"], t2=m["t2"], new_side=m.get("new_side"))
    if demo.exists() and demo.stat().st_size:
        x = subprocess.run([sys.executable, "-I", str(Path(__file__).parents[1] / "demo" / "extract.py"), "--out", str(out), str(demo)], capture_output=True, text=True)
        (out / "extract.log").write_text(x.stdout + x.stderr)
        if keep_demo:
            shutil.copy2(demo, out)
    r["want"] = {k: v for k, v in settings.items() if k.startswith("bot_") and "/" not in v}
    r["minutes"] = minutes
    lanes = settings.get("bot_route_dir")
    r["no_lanes"] = bool(lanes) and not (Path(lanes) / f"{m['map']}.lanep").exists()      # not every version has lanes for every map
    (out / "match.json").write_text(json.dumps(r))
    return r


def host(name: str, root: Path, engine: Path, game: Path, bots: Path | None, settings: dict[str, str], ids: list[str]) -> tuple[list[str], Path]:
    """the command line of a server you can join from your own AQtion, on this machine only, and the folder to start it in: the game looks for ./action there. No ids: ten plain bots that need no data"""
    server, lib = engine_files(engine)
    h, port = home(root, 0, bots, lib), free_port(0)
    kv = {**{k: str(v) for k, v in BASE.items() if not k.startswith("sv_mvd")}, "timelimit": "20", "bot_debug": "0", "auto_join": "1", "use_balancer": "0", **settings}
    if ids:
        from aqbots.test.versions import roster_for
        kv |= {"bot_persona_file": str(roster_for(bots, ids, h / "roster.txt").resolve()), "bot_teamfill": "5"}
    cmd = [str(server.resolve()), "+set", "basedir", str(game.resolve()), "+set", "homedir", str(h.resolve()), "+set", "net_ip", "127.0.0.1", "+set", "net_port", str(port)]
    for k, v in kv.items():
        cmd += ["+set", k, v]
    cmd += ["+map", name]
    for i, x in enumerate(ids):
        cmd += ["+sv", "addbot", x, str(i % 2 + 1)]
    print(f"{name}, port {port}. In your AQtion's console: connect 127.0.0.1:{port}. Stop with Ctrl-C", flush=True)
    if bots and (miss := [f for f in (f"nav/{name}.nav", f"human/{name}.hum") if not (h / "action" / "bots" / f).exists()]):
        print(f"not in {bots}/maps: {' '.join(miss)}; without them the bots find their own way", flush=True)
    return cmd if ids else [*cmd, "+sv", "bots", "10"], h
