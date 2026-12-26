"""aqbots COMMAND. Test bots: game, host, play, compare. Learn from people: demos, read, fetch-data, fight-habits, tables, maps, train. check: does a folder hold names?"""
import argparse
import importlib.util
import json
import sys
from pathlib import Path

from aqbots import config
from aqbots.fetch import FetchError, fetch_package


def cmd_fetch(a, cfg):
    for name in a.package:
        fetch_package(name, cfg)


def own(a, cfg) -> Path:
    return Path(a.data) if a.data else config.path(cfg, "out") / "own"


def folder(a) -> Path | None:
    """a bots' folder of your own, laid out as docs/DATA.md says"""
    if a.bots and not Path(a.bots).is_dir():
        raise FileNotFoundError(f"no folder {a.bots}")
    return Path(a.bots) if a.bots else None


def cmd_demos(a, cfg):
    from aqbots.demo import fetch
    fetch.fetch(a.map, a.month, a.n, Path(a.to) if a.to else config.path(cfg, "data") / "private" / "demos")


def cmd_read(a, cfg):
    from aqbots.demo import read
    private = config.path(cfg, "data") / "private"
    gd = Path(cfg["engine"]["gamedir"])
    read.read(Path(a.folder) if a.folder else private / "demos", private, config.path(cfg, "engine"), gd if gd.is_absolute() else config.ROOT / gd, config.path(cfg, "out") / "own")


def cmd_habits(a, cfg):
    import pandas as pd
    from aqbots.steps import fight_habits, fight_moves, fight_tables
    home = own(a, cfg)
    games, parts = pd.read_parquet(home / "games.parquet"), []
    fight_moves.quiet()
    for m, g in games.groupby("map"):
        F, E, S = (pd.read_parquet(home / k / f"{m}.parquet") for k in ("frames", "events", "sight"))
        for gid in g.game:
            p = fight_moves.game(F[F.game == gid], E[E.game == gid], S[S.game == gid], m, not a.of_bots)
            if p:
                parts.append(p)
        print(f"{m}: {len(g)} games read", flush=True)
    if not parts:
        raise ValueError(f"none of the {len(games)} matches has three full rounds of five against five")
    cells, legs = (pd.concat([p[i] for p in parts], ignore_index=True) for i in (0, 1))
    out = config.path(cfg, "out") / "fight-habits"
    out.mkdir(parents=True, exist_ok=True)
    cells.to_parquet(out / "cells.parquet")
    legs.to_parquet(out / "legs.parquet")
    t = fight_habits.habits(cells, legs)
    t.round(4).to_csv(out / "habits.tsv", sep="\t")
    print(f"{len(parts)} of {len(games)} games had three full 5v5 rounds; {len(t)} players, {int(t.own.sum())} with {fight_habits.OWN_FROM}+ games")
    print(f"-> {out}/habits.tsv")
    bots = folder(a)
    if bots and t.own.any() and (levels := bots / "tables" / "common" / "fight-levels.tsv").exists():
        from aqbots.steps.tables import older
        old = [older(bots, f).read_text() for f in fight_tables.FILES]
        now = pd.read_csv(levels, sep="\t", header=None, names=["player", "side", "stop"], index_col=0)
        to = config.path(cfg, "out") / "tables"
        to.mkdir(parents=True, exist_ok=True)
        for f, text in zip(fight_tables.FILES, fight_tables.tables(t, now, *old)):
            (to / f).write_text(text)
        print(f"{len(t[t.own].index.intersection(now.index))} bots' fight settings -> {to}/{' '.join(fight_tables.FILES)}")


def cmd_tables(a, cfg):
    from aqbots.steps import tables
    if unknown := set(a.table) - set(tables.FILES):
        raise ValueError(f"no such table: {' '.join(sorted(unknown))}; there are {' '.join(tables.FILES)}")
    out, bots = config.path(cfg, "out"), folder(a)
    tables.make(list(dict.fromkeys(a.table)) or list(tables.FILES), own(a, cfg), bots, out / "tables", lanes=None if bots else out / "maps" / "model", own_from=a.matches)


def cmd_maps(a, cfg):
    if not importlib.util.find_spec("sklearn"):
        raise ValueError("more to install first, start with uv run --extra train")
    from aqbots.steps import map_files
    if unknown := set(a.file) - set(map_files.FILES):
        raise ValueError(f"no such map file: {' '.join(sorted(unknown))}; there are {' '.join(map_files.FILES)}")
    out = config.path(cfg, "out")
    nets = Path(a.nets) if a.nets else out / "tables" / "model" if (out / "tables" / "model").is_dir() else None
    only = a.map.split(",") if a.map else None
    map_files.make(list(dict.fromkeys(a.file)) or list(map_files.FILES), own(a, cfg), nets, out / "maps", only, rounds=a.rounds)


def cmd_train(a, cfg):
    from aqbots.steps import train

    if unknown := set(a.model) - set(train.MODELS):
        raise ValueError(f"no such model: {' '.join(sorted(unknown))}; there are {' '.join(train.MODELS)}")
    want = list(dict.fromkeys(a.model)) or list(train.MODELS)
    for library, extra, needs in (("sklearn", "train", {"mover", "vhead", "adv"}), ("torch", "network", {"view", "maps"})):
        if needs & set(want) and not importlib.util.find_spec(library):
            raise ValueError(f"{' and '.join(sorted(needs & set(want)))}: more to install first, start with uv run --extra {extra}")
    out, bots = config.path(cfg, "out"), folder(a)
    zones = Path(a.zones) if a.zones else None if bots else out / "maps" / "zones"
    if "maps" in want and zones and not zones.is_dir():
        raise FileNotFoundError("the networks per map need zones first: uv run --extra train aqbots maps zones")
    if "adv" in want and "maps" not in want and not bots and not (out / "tables" / "model").is_dir():
        raise FileNotFoundError("adv needs the networks per map: train maps first")
    train.make(want, own(a, cfg), bots, out / "tables", zones=zones, own_from=a.matches)


def cmd_game(a, cfg):
    from aqbots.test import game
    to = Path(cfg["engine"]["gamedir"]) if Path(cfg["engine"]["gamedir"]).is_absolute() else config.ROOT / cfg["engine"]["gamedir"]
    if a.maps:
        game.maps_from(to, Path(a.maps))
    else:
        game.from_release(to, Path(a.archive) if a.archive else None)
    m = game.have(to)
    print(f"{len(m)} of {len(game.MAPS)} maps: {' '.join(m)}")
    if len(m) < len(game.MAPS):
        print("the others: aqbots game --maps FOLDER_OF_YOUR_AQTION")
    if x := game.other_version(to):
        print(f"another version than the one the project uses: {' '.join(x)}")


def _setup(a, cfg, maps):
    from aqbots.test import game, match
    engine, gd = config.path(cfg, "engine"), config.ROOT / cfg["engine"]["gamedir"]
    match.engine_files(engine)
    have = game.have(gd)
    maps = maps or have
    if not maps or (miss := [m for m in maps if m not in have]):
        raise FileNotFoundError(f"maps not there: {' '.join(miss) if maps else 'all'}: aqbots game")
    return engine, gd, maps


def cmd_host(a, cfg):
    import random
    import subprocess
    from aqbots.test import lineups, match, versions
    engine, gd, _ = _setup(a, cfg, [a.map])
    bots, ids = folder(a), []
    settings = versions.switched(versions.load(bots, a.version), a.set)
    if a.version != versions.PLAIN:
        x = lineups.draw({k: float(v.split()[2]) for k, v in versions.roster(bots).items()}, [a.map], 1, random.randrange(10**6))[0]
        ids = [k for pair in zip(x["t1"], x["t2"], strict=True) for k in pair]
    cmd, home = match.host(a.map, config.path(cfg, "out") / "host", engine, gd, bots if ids else None, settings, ids)
    try:
        subprocess.run(cmd, cwd=home, stdin=None if sys.stdin.isatty() else subprocess.PIPE)
    except KeyboardInterrupt:
        pass


def cmd_play(a, cfg):
    from aqbots.test import compare, run, versions
    engine, gd, maps = _setup(a, cfg, a.maps.split(",") if a.maps else [])
    out, bots = config.path(cfg, "out") / a.run, folder(a)
    modes = {"both": ["mirror", "h2h"]}.get(a.mode, [a.mode])
    if versions.PLAIN in (a.a, a.b):
        if a.a != a.b or a.lineups:
            raise ValueError("plain bots have no players to put into line-ups: compare plain with plain, and change one side with --set NAME=VALUE")
        if a.mode == "h2h":
            raise ValueError("a setting holds for the whole server, so plain bots can't meet each other with different ones: --mode mirror")
        bots, modes = None, ["mirror"]
    elif a.set and "h2h" in modes:
        raise ValueError("a setting holds for the whole server: use --set with --mode mirror")
    if "h2h" in modes and (both := versions.for_all(bots, a.a, a.b)):
        print(f"head to head shows only what differs from player to player; these hold for the whole server, there both sides play with {a.b}'s: {' '.join(both)}")
    s = run.settings_for(bots, out, a.a, a.b, modes, a.set)
    ms = run.plan(out, bots, a.a, a.b, maps, a.reps, a.seed, modes, Path(a.lineups) if a.lineups else None, a.minutes, a.set)
    if miss := {m["map"] for m in ms} - set(maps):
        raise FileNotFoundError(f"the plan needs maps that aren't here: {' '.join(sorted(miss))}")
    run.play_all(ms, out, engine, gd, bots, s, a.minutes, a.at_once or int(cfg["run"]["jobs"]), a.keep)
    print(compare.report(*run.collect(out), a.a, run.title(a.b, a.set)))


def cmd_compare(a, cfg):
    import pandas as pd
    from aqbots.test import compare, run
    d = Path(a.result) if Path(a.result).exists() else config.path(cfg, "out") / a.result
    if (d / "matches.parquet").exists() and not (d / "plan.json").exists():      # finished tables, from another place
        return print(compare.report(pd.read_parquet(d / "matches.parquet"), pd.read_parquet(d / "bots.parquet"), "the older version", "the newer version"))
    p = json.loads((d / "plan.json").read_text())
    print(compare.report(*run.collect(d), p["a"], run.title(p["b"], p.get("set", []))))


def cmd_check(a, cfg):
    from aqbots.privacy.check import check
    r = check(Path(a.folder), Path(a.names) if a.names else None)
    print("\n".join(r["problems"][:50]))
    print(f"{r['files']} files, {r['names_checked']} known names looked for, {r['name_hits']} found: {'CLEAN' if r['clean'] else 'NOT CLEAN'}")
    return 0 if r["clean"] else 1


def main() -> int:
    p = argparse.ArgumentParser(prog="aqbots", description=__doc__)
    s = p.add_subparsers(required=True)
    q = s.add_parser("fetch-data", help="download and verify data from a data source you were given a link to (config/local.toml)")
    q.add_argument("package", nargs="+")
    q.set_defaults(f=cmd_fetch)
    q = s.add_parser("demos", help="a few recorded matches from the community's public archive, into data/private")
    q.add_argument("--map", required=True)
    q.add_argument("--month", required=True, help="2022-05; the archive has 2021-01 to 2022-12")
    q.add_argument("-n", type=int, default=3, help="how many, 20 at most (default: 3)")
    q.add_argument("--to", help="another folder; the names in it are real, keep it out of git")
    q.set_defaults(f=cmd_demos)
    q = s.add_parser("read", help="recorded matches -> frames, events and sight with your own ids, into out/own")
    q.add_argument("folder", nargs="?", help="folder with .mvd2 or .mvd2.gz files (default: where aqbots demos puts them)")
    q.set_defaults(f=cmd_read)
    q = s.add_parser("fight-habits", help="frames -> fight movement -> three habits per player")
    q.add_argument("--data", help="folder with frames/ events/ sight/ games.parquet players.parquet (default: out/own, from aqbots read)")
    q.add_argument("--bots", help="a bots' folder of your own, see docs/DATA.md")
    q.add_argument("--of-bots", action="store_true", help="the matches are of bots: their shot rows are on time, those of people one frame late")
    q.set_defaults(f=cmd_habits)
    q = s.add_parser("tables", help="frames -> tables the bots read")
    q.add_argument("table", nargs="*", help="ktail, ltail, place, fstep, weap, aimh, look, pers, habu, cv, cx, react, band, route, travel (default: all)")
    q.add_argument("--data", help="folder with frames/ events/ sight/ games.parquet players.parquet (default: out/own, from aqbots read)")
    q.add_argument("--bots", help="a bots' folder of your own, see docs/DATA.md")
    q.add_argument("--matches", type=int, default=40, help="how many a player needs to get a row (default: 40; fewer is only good to see it run)")
    q.set_defaults(f=cmd_tables)
    q = s.add_parser("maps", help="frames -> a map's zones, lanes, sniper places and sight lines (uv run --extra train aqbots maps)")
    q.add_argument("file", nargs="*", help="zones, lanes, sniper, sight (default: all)")
    q.add_argument("--map", help="cliff2,urban2,.. (default: all)")
    q.add_argument("--nets", help="for sniper: folder with the .bm files it is made for (default: your own, out/tables/model)")
    q.add_argument("--data", help="folder with frames/ events/ sight/ games.parquet players.parquet (default: out/own, from aqbots read)")
    q.add_argument("--rounds", type=int, default=20, help="for lanes: how many whole openings from a start before it gets any (default: 20)")
    q.set_defaults(f=cmd_maps)
    q = s.add_parser("train", help="frames -> the learned models of the bots' legs and view (uv run --extra train --extra network aqbots train)")
    q.add_argument("model", nargs="*", help="mover, vhead, view, adv, maps (default: all)")
    q.add_argument("--zones", help="for maps: folder with own .zones files (default: out/maps/zones, or with --bots the zones of the networks there)")
    q.add_argument("--data", help="folder with frames/ events/ sight/ games.parquet players.parquet (default: out/own, from aqbots read)")
    q.add_argument("--bots", help="a bots' folder of your own, see docs/DATA.md")
    q.add_argument("--matches", type=int, default=40, help="how many a player needs to get a row (default: 40; fewer is only good to see it run)")
    q.set_defaults(f=cmd_train)
    q = s.add_parser("game", help="get the game's own files: the public release, or the maps of your own AQtion")
    q.add_argument("--maps", help="folder of an installed AQtion, to copy the maps from")
    q.add_argument("--archive", help="the release's zip, if you have it already")
    q.set_defaults(f=cmd_game)

    q = s.add_parser("host", help="a server with ten bots on this machine, to play against them yourself")
    q.add_argument("--map", default="wfall")
    q.add_argument("--version", default="plain", help="plain: bots by rules alone (default), or a version in --bots")
    q.add_argument("--set", action="append", default=[], metavar="NAME=VALUE", help="a setting of the game, bot_strafejump=0 for example; more than once if you like")
    q.add_argument("--bots", help="a bots' folder of your own, see docs/DATA.md")
    q.set_defaults(f=cmd_host)

    q = s.add_parser("play", help="play two versions of the bots on this machine and compare them")
    q.add_argument("--run", required=True, help="name of the result folder under out/")
    q.add_argument("--set", action="append", default=[], metavar="NAME=VALUE", help="what B does differently: a setting of the game, bot_strafejump=0 for example")
    q.add_argument("--a", default="plain", help="the version to beat (default: plain, bots by rules alone)")
    q.add_argument("--b", default="plain", help="the version under test")
    q.add_argument("--mode", choices=("mirror", "h2h", "both"), default="both", help="h2h needs --bots: both versions on one server")
    q.add_argument("--maps", help="wfall,wizs,.. (default: all you have)")
    q.add_argument("--reps", type=int, default=1, help="pairs of matches a map")
    q.add_argument("--seed", type=int, default=1)
    q.add_argument("--lineups", help="a file with written line-ups instead of a draw")
    q.add_argument("--minutes", type=float, default=8)
    q.add_argument("--bots", help="a bots' folder of your own, see docs/DATA.md")
    q.add_argument("--at-once", type=int, help="matches at the same time (default: [run] jobs)")
    q.add_argument("--keep", action="store_true", help="keep recordings and tables of every match")
    q.set_defaults(f=cmd_play)
    q = s.add_parser("compare", help="read a result again: a run under out/, or a folder with matches.parquet and bots.parquet")
    q.add_argument("result")
    q.set_defaults(f=cmd_compare)
    q = s.add_parser("check", help="look for names left in a folder")
    q.add_argument("folder")
    q.add_argument("--names", help="private list, one name a line")
    q.set_defaults(f=cmd_check)
    a = p.parse_args()
    try:
        return a.f(a, config.load()) or 0
    except (FetchError, FileNotFoundError, ValueError, KeyError) as ex:
        missing = isinstance(ex, FileNotFoundError) and (ex.filename or (" " not in str(ex) and str(ex)))      # a bare path
        print("aqbots:", f"{missing} is not there" if missing else ex, file=sys.stderr)
        return 2
