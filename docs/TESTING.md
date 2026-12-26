# Testing a change

Everything here needs the built game and its files: `./bootstrap.sh --engine` and `uv run aqbots game`.

A test compares two versions of the bots on one build. What differs is settings, and the files they name.

## A switch, with plain bots

1. Change the code in `engine/` behind a new switch that is off by default, and build: `ninja -C engine/build`.
2. `uv run aqbots play --run mytest --set bot_mynew=1 --reps 20`: A is plain, B is plain with the switch. Every map is played 20 times with each. `--set` can stand there more than once.
3. Read the report at the end, or again later with `uv run aqbots compare mytest`.

A run that was stopped goes on where it was: use the same command. Without `--maps`, `play` takes every map you have.

## Two versions with players of their own

A version is a file `settings/NAME.cfg` in a bots' folder (`docs/DATA.md`). `sample/bots` has two, 1.0 and 1.1, with ten invented players:

```sh
uv run aqbots play --run two --bots sample/bots --a 1.0 --b 1.1 --maps wfall,wizs
```

Copy the folder to `data/` to try versions of your own. 1.0 and 1.1 differ in a setting for the whole server, so here only the mirror matches show the difference; head to head both sides play with 1.1's.

## The two kinds of match

- **mirror**: the same map (and the same ten players, if they have names) once with each version. Shows faults: STUCK (a bot walks against something), BOTFALL (a fall that hurts),
  fall deaths, per hour alive.
- **h2h**: both versions on one server, five a side, every line-up from both sides. Shows strength. It needs players with rows of their own (`--bots`): each side reads its own rows.
  A plain setting holds for the whole server, so for that there is only mirror.

The rules are those of pickup matches: rounds of 1:30, and teams that start as far apart as the map allows (`BASE` in `src/aqbots/test/match.py`).

## Reading the result

Every number comes with a 95% interval, from draws of whole pairs. The verdict on B (`judge` and `h2h` in `src/aqbots/test/compare.py`):

| | FAIL | PASS |
|---|---|---|
| a fault, mirror | more than 12.5% up, and the whole interval above 0 | otherwise, if the whole interval is below +25% |
| head to head | rounds won: under 49% and the whole interval under 50%; or half the gap in kills minus deaths a round: under -0.017 and the whole interval under 0 | otherwise, if the interval of the rounds starts at 48% or more and that of the gap above -0.034 |

INCONCLUSIVE is everything else: play more, don't guess. TOO FEW means: fewer than 30 pairs, or for a fault fewer than 20 of them; the numbers say nothing yet.

| Matches a version | What it can show |
|---|---|
| 8 | crashes, missing files |
| 100 | a fault that doubles |
| 650 | a change of about 10% in STUCK, 15% in BOTFALL, 26% in fall deaths |
| 1,942 | as many as in `sample/result` |

Write down the rule and the number of matches before the first match, and read once. A test that is stopped when it looks good is worth nothing.

`sample/result` is a finished test: 5,184 matches of two versions on 18 maps, one row a match and one row a team. `uv run aqbots compare sample/result` reads it in a second.
It was played with rounds of 3 minutes and the game's usual starts, so don't put its numbers beside yours.

## When a match doesn't count

The report says why: no clean end, other bots than written, settings not taken (the `bot_` values are read back from the server's log), a file the game says it misses, or slower
than real time (the machine was too busy: lower `--at-once`). Its partner is then left out too. A match that ends without a result is tried once more.

## Time

A match is 8 minutes in real time and needs about a tenth of a core. Twelve at once: about 80 matches an hour.
