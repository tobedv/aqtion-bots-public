# Tables and folders

## Matches: `out/own`, `sample/matches`

- `frames/MAP.parquet`: one row per living player and 0.1 s: place, speed, view, weapon, health, what they can see, shots, hits, kills.
  `vx vy vz speed` are central differences and hold half of the next 100 ms: use differences of past places in anything that predicts.
- `events/MAP.parquet`: shots, hits, kills, damage, items, round start, action and end. In matches of people the shot row comes one
  frame after the shot; in bot matches it is on time. `hit` rows without `player`: the recording doesn't say who shot.
- `sight/MAP.parquet`: changes of line of sight between two clients (`bits`: 1 = the eyes, 2 = the chest, 0 = nothing).
- `games.parquet`: map, month, split. `players.parquet`: numbers and how many games, and if you like a column `strength` (low, mid or high) for `pers`, `cv` and `adv`.

`src/aqbots/schema.py` lists every column and what it may hold.

`p` + five digits is a player, `g..` a game. The numbers are drawn on your computer; `data/private` holds the recordings, your key and the list of names: keep it out of git and to yourself.

**This is pseudonymous, not anonymous.** The recordings are public. Whoever parses one can recognise the match by its tracks. Keep that in mind before you pass on what you read.

## The sample

- `sample/bots`: ten invented players with made-up numbers, and two versions, 1.0 and 1.1 (without strafe jumps).
- `sample/matches`: twelve matches of these ten on `wfall` and `wizs`, 12 minutes each, read like any other recording. No person played in them, and the bots had learned nothing.
  One thing was filled in: a recording doesn't hold a bot's health (it reads -1), and the steps skip rows without it, so `health` is 100 everywhere here. Do the same if you learn from bot matches of your own.
- `sample/result`: the counts of a finished test, `matches.parquet` with one row a match and `bots.parquet` with one row a team (`node`: which machine, for the intervals).
  `rounds` counts the rounds begun in the first table and the rounds finished in the second.

## A bots' folder

What `--bots` takes. Only the first two are needed; whatever a settings file names must be there.

| Path | What |
|---|---|
| `roster.txt` | a line a player: number twice, skill (-3 to 3), aim, reaction, movement (-1 to 1), spread, the shares of M4, MP5, M3 and sniper rifle, eight numbers of style |
| `settings/NAME.cfg` | a version: lines `name value`; `@x` is a path in this folder. `bot_persona 2` makes the bots read the roster |
| `zones.txt` | what zones a player likes, a line a player and map |
| `tables/VERSION/`, `tables/common/` | the tables, see `docs/PIPELINE.md` |
| `maps/nav/MAP.nav` | places to walk and the links between them; without one the game makes it at the start |
| `maps/human/MAP.hum`, `.tac`, `.sight` | where people run, stand and die; what can be seen from where |
| `maps/model/MAP.bm`, `.snz`, `.lanes` | the map's network, its sniper places, its opening lanes (`bot_model_dir @maps/model`) |
| `tables/VERSION/gapj/MAP.gapj` | jumps over gaps, and links to shut (`bot_gapj_dir @tables/VERSION/gapj`), see below |
| `tables/common/climbs/MAP.climbs` | double jumps up to high places (`bot_dclimb_dir @tables/common/climbs`), see below |

In a `.nav` file a ladder is a row of points, one about every 30 units of height, joined by ladder links. The game misses some ladders that people use. One can be added by hand: new points go at the end,
so that the old ones keep their numbers. The ladder at the north window on `tokyo` came into 5.6 this way.

Jump files hold the jumps over gaps that people make on a map (`bot_gapj`, `bot_gapj_dir`). A file may also have no jump and only lines `shut`: each takes out the links between two points that bots fail at.
The word `keep` leaves all other links of the map alone; without it (and with 512 in `bot_gapj`) a jump file
also closes the map's own links over deadly holes and checks a bot's moves near them.

Climb files hold the double jumps people use to get up high, a row each. `bot_dclimb` 61 reads them; its bit 32 plans and checks a climb with the jump the bot really makes, and ends it when the bot is hit.
Four words can stand on a line of their own:
- `loose`: the rows below it may use a looser check of the take-off.
- `old`: this map stays on the check without bit 32.
- `spot`: a group of climbs around one place starts here.
- `cut x y z X Y Z`, after such a group: takes out the straight jump between these two points, which bots fail at, if a climb of the group works and another way up remains.

Two tables that no step here makes yet, a row a player with an id and one number, where 1 is like everybody:
- `loot.tsv` (`bot_loot`, `bot_loot_file`): how often a player goes for a dead player's gun, against everybody in the same spot.
- `rifar.tsv` (`bot_rifar`, `bot_rifar_file`): how quickly a player fires the sniper rifle at long range. Above 1 is quicker: the bot fires with its aim further off the enemy. It grows in from 600 units, is
  whole at 800 and does nothing nearer. Measured: how often the first shot comes within half a second of the view coming within 5 degrees of an enemy 600 to 4,000 units away, against everybody
  else on the same map, at the same distance and starting angle. A player needs 20 such moments for a row, and few moments draw it towards 1.

## How names are kept out: `aqbots check FOLDER`

`aqbots read` checks its own result with the names it met; `aqbots check FOLDER --names LIST` does the same for a folder with matches or bots (not for results).

1. Allow list: only known tables, columns and file names; every text value must be a number like the ones above or stand in a closed word list. A setting's name must stand in the game's source, the binary files
   (`.bm`, `.nav`) are read to the last byte, and every row of a bot table must have one of the forms in `src/aqbots/privacy/shapes.txt`.
2. The list of names is searched in values, file names, footers and left-over dictionaries. It skips names under four letters, numbers and dictionary words. The dictionary is `/usr/share/dict/words`
   (Debian, Ubuntu: `apt install wamerican-huge`); without it everyday words that are also a nick stop a clean folder, and the check says so.

Tests plant names in all these places. This lowers the risk; it is no proof. Chat, server prints, connects (they hold addresses) and obituary texts don't get into the tables;
the files `read` makes on the way still have names and chat. They stay in `data/private/parsed`: never pass those on.
