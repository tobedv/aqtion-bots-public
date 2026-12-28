"""What a file without names may hold. An allow list: a column or a text value that is not described here is a problem."""
import re
from pathlib import Path

PLAYER = re.compile(r"p\d{4,5}(~\d)?|x[0-9a-f]{10}(~\d)?")
GAME = re.compile(r"g[0-9a-f]{12}")
OLD_MAPS = "airport campsite cliff2 cloud2 countryside crossfire gangsta hazel oyea revolution rok terminal time tokyo tropical urban2 wfall wizs".split()
NEW_MAPS = """
187city adriatic2 airport2 aqnitrop backyard barnyard beach beer bloodspa bomba2 boxfactory bwcity bwcity2 cloud country country2 deepjungle derailed
district dose epictown2 facility2 factory ferron fever ff forest grad grad2 hazelxmas hidden3 hydro industrial jungle1 junglecity junkke2 kingslanding
mesto mokum murky neocity newrok nightwalk other plaza ragetown rantasauna rcity rexro riot roadtrip rooftops sector7 serebryanka silitex2 slaught
sludge1 spaceoddity summah summerplace2 templeofdoom tiny tjt torabora uphill urban urban2r wfall2 wfall3
""".split()
MAPS = {*OLD_MAPS, *NEW_MAPS}
GUNS = {"", "m4", "sniper", "machn", "shotg", "cannon", "blast", "dual", "knife", "handgr"}
FIRE_GUNS = {"", "m4", "sniper", "mp5", "m3", "hc", "mk23", "dual", "knife", "kick", "punch", "grenade", "legs", "other"}
WEAPON_STATE = {"", "activating", "ready", "firing", "dropping", "reloading", "lastround", "bursting", "nan", "None"}
SPLITS = {"train", "val", "test"}
HIT_AREAS = {"head", "chest", "stomach", "legs", "kevlar_vest", "kevlar_helmet"}

FRAME_COLUMNS = {
    "game": GAME, "split": SPLITS, "player": PLAYER, "gun": GUNS, "weaponstate": WEAPON_STATE,
    **dict.fromkeys(
        "round frame round_t client team x y z vx vy vz speed ducked yaw pitch dyaw dpitch fov health ammo items mates_alive enemies_alive "
        "mate_d enemy_d enemy_vis_n seen_by_n vis_enemy_d vis_enemy_off since_vis fired hits dmg_in kills dies".split(), "number"),
}
EVENT_COLUMNS = {
    "game": GAME, "player": PLAYER, "other": PLAYER, "gun": FIRE_GUNS, "area": HIT_AREAS,
    "kind": {"fire", "hit", "kill", "dmg", "item", "round_start", "round_action", "round_end", "round_win", "score"},
    **dict.fromkeys("frame t round round_t client amount team score1 score2".split(), "number"),
}
SIGHT_COLUMNS = {"game": GAME, **dict.fromkeys(("frame", "a", "b", "bits"), "number")}
GAME_COLUMNS = {"game": GAME, "map": MAPS, "month": re.compile(r"\d{4}-\d{2}"), "split": SPLITS, "rows": "number"}
PLAYER_COLUMNS = {"player": PLAYER, "games": "number", "strength": {"low", "mid", "high"}}      # strength: only from STRENGTH_FROM matches on
STRENGTH_FROM = 40
TABLES = {"frames": FRAME_COLUMNS, "events": EVENT_COLUMNS, "sight": SIGHT_COLUMNS, "games": GAME_COLUMNS, "players": PLAYER_COLUMNS}

# a bots' folder: which files may be there, and the words their text may hold (words.txt was read by a person, line by line)
WORDS = set((Path(__file__).parent / "privacy" / "words.txt").read_text().split("\n")) - {""}
FIELD = re.compile(r"-?(?:\d+\.?\d*|\.\d+)(e[-+]?\d+)?|nan|-?inf|p\d{4,5}|(v4p|v3style|own)-[0-9a-f]{8}")
_MAP = "(?:" + "|".join(sorted(MAPS)) + ")"
SETTING = re.compile(r"(bot_[a-z0-9_]+|tgren) (-?(?:\d+\.?\d*|\.\d+)|@(tables|maps)/[A-Za-z0-9_./-]+)" + rf"|bot_(?:laddertop|steady_off)_maps {_MAP}(?:,{_MAP})*")
TABLE_NAMES = {w for w in WORDS if w.endswith((".tsv", ".txt"))} | {"persona.tsv"}
MAP_FILES = {"human": {".hum", ".tac", ".sight", ".learn", ".uplinks"}, "nav": {".nav"}, "model": {".bm", ".cdx", ".cdxa", ".lanes", ".snz", ".jumps"}, "climbs": {".climbs"}, "pdrop": {".pdrop"}, "gapj": {".gapj"}, "height": {".hgt"}, "route-data-pooled": {".lanep"}}
# every row of a table has one of these forms, and every comment is one of these, word for word (file or ending, tab, form): ID a player, MAP a map, NET a network's build, n a number, *5 five of them, + one or more
SHAPES: dict[str, set[str]] = {}
for _row in (Path(__file__).parent / "privacy" / "shapes.txt").read_text().splitlines():
    SHAPES.setdefault(_row.split("\t")[0], set()).add(_row.split("\t")[1])
BINARY = {".bm", ".nav"}      # read by privacy/binary.py


def bot_file(rel: str) -> bool:
    """is this path one that a bots' folder may hold?"""
    p = rel.split("/")
    if rel in ("roster.txt", "zones.txt", "maps/model/cddial.txt") or (p[0] == "settings" and len(p) == 2 and re.fullmatch(r"\d+(\.\d+)+\.cfg", p[1])):
        return True
    if p[0] == "tables" and len(p) == 3:
        return re.fullmatch(r"common|\d+(\.\d+)+", p[1]) is not None and p[2] in TABLE_NAMES
    if (p[0] == "maps" and len(p) == 3) or (p[0] == "tables" and len(p) == 4 and re.fullmatch(r"common|\d+(\.\d+)+", p[1])):
        stem, dot, ext = p[-1].rpartition(".")
        return p[-1] == "persona.tsv" and p[-2] == "route-data-pooled" or stem in MAPS and dot + ext in MAP_FILES.get(p[-2], ())
    return False


def allowed(rule, value: str) -> bool:
    if value is None:
        return True
    if rule == "number":
        return False
    return value in rule if isinstance(rule, set) else rule.fullmatch(value) is not None
