# From recording to bot

| Step | In -> out | Command |
|---|---|---|
| 1 fetch | public archive -> recordings | `aqbots demos`, 20 at a time |
| 2 read | recordings -> frames, events, who could see whom, numbers for names | `aqbots read` |
| 3 fight habits | frames -> three habits a player | `aqbots fight-habits` |
| 4 map files | frames and sight -> zones, opening lanes, sniper places, sight lines | `aqbots maps` |
| 5 tables | frames -> fifteen tables with a row a player | `aqbots tables` |
| 6 learned models | frames -> legs, view, a network a map, going forward | `aqbots train` |
| 7 a version | tables and map files -> a bots' folder | by hand, see the end |
| 8 matches | versions -> counts -> pass or not | `aqbots play`, `aqbots compare`; `aqbots host` to play against them yourself |

Steps 3 to 6 read `out/own`, what `aqbots read` made; `--data FOLDER` takes another. To see them run without recordings use the sample, twelve matches of ten invented bots:

```sh
uv run aqbots fight-habits --data sample/matches --of-bots
uv run --extra train aqbots maps --data sample/matches --rounds 8
uv run aqbots tables --data sample/matches --matches 10
uv run --extra train --extra network aqbots train --data sample/matches --matches 10
uv run --extra train aqbots maps sniper --data sample/matches
```

All four take about two minutes. There is nothing about people in what comes out, and four tables stay empty: `pers`, `habu`, `cx` and `band` need more matches, or things these bots don't do.

## Recordings

`read` needs the built engine and the game's files: `./bootstrap.sh --engine` and `uv run aqbots game` first.

```sh
uv run aqbots demos --map wizs --month 2022-05 -n 3
uv run aqbots read
```

That is three matches from the community's archive, 1.5 MB each, and then `out/own/` with frames, events, sight, games and players.

The server looks through the real map to say who could see whom. Fifteen of the 87 maps
come with the public release, `terminal`, `tropical`, `wfall` and `wizs` among them. The archive is run by volunteers, so take a few matches, not all. It has pickup matches from 2021 and 2022, too old for `weap` and `pers`; other
recordings (`.mvd2`, `.mvd2.gz`) go into the same folder, `data/private/demos`, named like the
archive's, `2024-05-31_201500_wizs.mvd2`: `weap` and most of `pers` leave out matches without a date.

It doesn't join the nicknames of one person; you can, in `data/private/players.tsv`.

## Tables

A player needs 40 matches before they get a row (`--matches`); with fewer a row says more about chance than about the player. `uv run aqbots tables fstep look` makes only those two;
with only the three matches from above, `uv run aqbots tables ktail react --matches 1` shows it running (`fstep` and `look` need more).

- `ktail`, `ltail`: how long a player keeps firing the M4 after a kill, and after losing sight of the last enemy (`bot_ktail_file`, `bot_ktail_lfile`)
- `place`: where a player spends the round compared with the others (`bot_place_file`)
- `fstep`: how often the view turns in bursts while firing at somebody (`bot_fstep_file`)
- `weap`: how patiently a player fires the pistol (`bot_weap_file`), from matches of 2024 and later
- `aimh`: how the hand moves the view with an enemy in sight (`bot_aimh_file`)
- `look`: where a player looks with no enemy in sight (`bot_look_file`)
- `pers`: a player's own timing: bursts, first shots, cover, reloads, bandages, and in which of six situations they push more than others (`bot_pers_file`), from matches of 2024 and later
- `habu`: sidesteps in a fight, rifle reloads, zoom (`bot_hab_file`)
- `cv`: how the view moves and rests with no enemy in sight (`bot_clone_file`)
- `cx`: rounds left at an M4 reload (`bot_clone_xfile`)
- `react`: how often a player pushes, against what everybody does in the same situation (`bot_react_file`)
- `band`: how much of a bandage a player stands still, and how much they run (`bot_band_file`)
- `route`, `travel`: which of a map's opening lanes a player takes from each start, and how they run while alone (the folder `bot_route_dir`); `route` needs `aqbots maps lanes` first

Some rows can't be learned from recordings of people: what the bots do without the table (`weap`, `aimh`, `cv`), and lines that compare a player with matches of their own bot (`habu`, `cx`, `cv`).
With `--bots FOLDER` they are taken over from the tables in that folder. Without it the first kind is counted from the data itself, which is enough to see the step run but not for the game, and the
second kind is left neutral.

The fight habits become settings (`bot_fdodge_file`, `bot_fstop_file`) in the same command, but only with `--bots FOLDER` and three files under `tables/` there: `common/fight-levels.tsv` (how much each bot
moves and stands without a row, counted in matches) and the settings so far, `fd-93.tsv` and `fs-93.tsv`. See `src/aqbots/steps/fight_tables.py`.

## Map files

| File | What it says |
|---|---|
| `zones` | the zones of a map and where rounds start; the network of the map is built on it |
| `lanes` | the ways people take from each start in the first 8 s; a start needs 20 openings in which four or five of a team lived that long (`--rounds`) |
| `sniper` | zones where people with a sniper rifle stay (`.snz`); made for one network, so train that first and run `aqbots maps sniper` again |
| `sight` | where enemies come into view, spot by spot |

They take about a minute a map. The other files a map can have (`.hum`, `.tac`, `.learn`, `.cdx`, `.cdxa`, climbs, drops) have no step here yet.

## Learned models

| Model | What it does |
|---|---|
| `mover` | the next tenth of a second of the legs (`bot_mover_file`) |
| `vhead` | the next turn of the view, no enemy in sight (`bot_vhead_file`) |
| `view` | a small network for the view, with numbers of its own per player (`bot_lp_file`) |
| `maps` | one network a map (`bot_model_dir`): where to in the next second, which zone next, stop or run, how long to hold; needs `aqbots maps zones` first |
| `adv` | how much a player goes forward compared with others in the same spot (`bot_adv_file`); needs `maps` |

The first extra is scikit-learn, the second torch (0.9 GB with everything on a Mac; more on Linux, where torch brings its GPU libraries). With thousands of matches a model takes 5 to 30 minutes
on 12 cores, and up to 12 GB of memory.

## Back into the game

A table does something once a version names it. With the sample, from the folder of this repo:

```sh
mkdir -p data && cp -R sample/bots data/mybots
mkdir -p data/mybots/tables/1.2 && cp out/tables/ktail-k2m12.tsv data/mybots/tables/1.2/
printf 'bot_persona 2\nbot_ktail 7\nbot_ktail_file @tables/1.2/ktail-k2m12.tsv\n' > data/mybots/settings/1.2.cfg
uv run aqbots play --run ktail --bots data/mybots --a 1.0 --b 1.2 --maps wfall,wizs
```

What each switch does, and what its numbers mean, stands in a comment in `engine/src/action/botlib/`: search for its name (`bot_ktail` is in `botlib_pers.c`). A new table is a change like any other:
it needs the test, however well it was made.
