"""Who could see whom: the players' places are played back to the game server, which looks from eye to eye and from eye to chest through the real map.

A row says that from this frame on player a sees b: bits 1 = the eyes, 2 = the chest, 0 = nothing. Eyes are always at standing height, crouching isn't counted.
"""
import subprocess
import time
from pathlib import Path

import pandas as pd

from aqbots.test.match import engine_files, free_port, home

PATIENCE = 300


def places(players: pd.DataFrame, to: Path) -> None:
    d = players[(players.pm_type == "0") & players.team.isin(("1", "2"))]
    to.write_text("".join(" ".join(r) + "\n" for r in zip(d.frame, d.client, d.team, d.x, d.y, d.z)))


def look(map_name: str, matches: list[pd.DataFrame], engine: Path, game: Path, work: Path) -> list[pd.DataFrame]:
    """one server for all matches of a map"""
    server, lib = engine_files(engine)
    if not (game / "action" / "maps" / f"{map_name}.bsp").exists():
        raise FileNotFoundError(f"the map {map_name} is not there: aqbots game")
    h = home(work, 0, None, lib).resolve()
    kv = dict(basedir=game.resolve(), homedir=h, net_ip="127.0.0.1", net_port=free_port(0), deathmatch=1, teamplay=1, bot_enable=0, maxclients=16, public=0)
    log, out = h / "console.log", []
    with open(log, "w") as f:
        p = subprocess.Popen([str(server.resolve()), *(v for k, x in kv.items() for v in ("+set", k, str(x))), "+map", map_name], cwd=h, stdin=subprocess.PIPE, stdout=f, stderr=subprocess.STDOUT, text=True)
        try:
            for i, d in enumerate(matches):
                places(d, h / f"in{i}.txt")
                p.stdin.write(f"sv botlos in{i}.txt out{i}.csv\n")
                p.stdin.flush()
                start = time.time()
                while f"botlos done out{i}.csv" not in log.read_text(errors="replace"):
                    if p.poll() is not None or time.time() - start > PATIENCE:
                        raise RuntimeError(f"the game server gave no answer on {map_name}; its words are in {log}")
                    time.sleep(0.2)
                out.append(pd.read_csv(h / f"out{i}.csv"))
            p.stdin.write("quit\n")
            p.stdin.flush()
            p.wait(timeout=30)
        except (BrokenPipeError, subprocess.TimeoutExpired) as ex:
            if len(out) < len(matches):
                raise RuntimeError(f"the game server stopped on {map_name}; its words are in {log}") from ex
        finally:
            if p.poll() is None:
                p.kill()
                p.wait()
    return out
