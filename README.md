# aqtion-bots

Bots for AQtion (Action Quake 2 on q2pro) that learn from recorded matches of people: the game code, a test bench that compares two versions of the bots, and the tools
that turn recordings into the tables and networks the bots read.

**What isn't here:** version 5.6 of the bots, 93 of them, each modelled on a player. You can play against them on [aq.elva.land](https://aq.elva.land), not from this repo.
Their learned tables and the data they were made from aren't part of this repo. What you get here are plain bots that play by rules,
the code 5.6 runs on, and the learning steps, with a small sample to try them on.

## The first hour

macOS or Linux; the set-up takes about 15 minutes. You need git, [uv](https://docs.astral.sh/uv/), meson, ninja and a C compiler; `bootstrap.sh` says what is missing and how to get it.
On a Mac: `brew install git uv meson ninja pkgconf jansson ossp-uuid`. On Ubuntu 24.04: `sudo apt install git curl meson ninja-build build-essential pkg-config zlib1g-dev libcurl4-openssl-dev libjansson-dev uuid-dev libgl-dev`

**1. Build it and play.**

```sh
./bootstrap.sh --engine
uv run aqbots game
uv run aqbots host --map wfall
```

The first line builds the Python tools and the game server with the bots, and runs the tests. The second gets the game's own files from the public AQtion release (497 MB, with 15 maps).
The third starts a server with ten bots and prints the address to type into your AQtion's console; Ctrl-C stops it. The plain bots find their way and fight, but they aren't like anybody.

**2. Change something and see what it does.** Nearly everything the bots do hangs on a setting, so both versions run on one build:

```sh
uv run aqbots host --map wfall --set bot_strafejump=0
uv run aqbots play --run first --maps wfall,wizs --set bot_strafejump=0
uv run aqbots compare sample/result
```

`host` lets you play against bots that don't strafe jump. `play` lets bots with and without it play 4 matches, 9 minutes in all, and prints the report. The last line shows what a finished test
looks like: 5,184 matches of two versions. Four matches show that everything works, not which version is better: `docs/TESTING.md` says how many that takes.

**3. Try the learning steps** on the sample, twelve matches of ten invented bots:

```sh
uv run aqbots tables ktail fstep --data sample/matches --matches 10
uv run aqbots fight-habits --data sample/matches --of-bots
```

The first line counts how long each keeps firing after a kill and how the view moves in a fight, the second how they move in a fight.

**4. Go on with people.** `demos` gets a few recorded matches from the community's public archive, `read` turns them into the same tables with numbers in place of names:

```sh
uv run aqbots demos --map wizs --month 2022-05 -n 3
uv run aqbots read
```

The tables land in `out/own`, where every learning step looks by default. Three matches show that it works; a player gets a row of their own from 40 matches on (fight habits: 20). `docs/PIPELINE.md` has all steps, what each needs, and how what they learn gets back into a bot.

If you were given a link to a data source, put it into `config/local.toml` (`base_url` under `[data]`); `uv run aqbots fetch-data NAME` then downloads from there.

### Maps

The maps belong to their makers and aren't ours to hand out. The public release has 15 of the 87 the tools know. The others come from your own AQtion, which fetches a map when you
join a server that plays it: `uv run aqbots game --maps ~/path/to/AQtion` copies what is there and says when a map is another version than the one the project uses.

### If you have built it before 27 December

Pull and run `./bootstrap.sh --engine` again. Two faults are fixed: a server that plays several maps could stop at a map change, and on a nearly full server a bot could take the slot of
somebody who was still connecting.
New is the setting `bot_pools`: the bots' code takes all doors out of a map, and with them the pools that `sludge1` builds like doors. With `--set bot_pools=1` they stay.
`bot_water` has a new bit, 4: a bot in a current gets out to the side or downstream and no longer swims against it. `--set bot_water=5` turns it on together with bit 1, for a bot that is held under a ledge.

## Where things are

| Folder | What |
|---|---|
| `engine/` | q2pro/AQtion source with the bots (`engine/src/action/botlib/`), GPL-2 |
| `src/aqbots/test/` | the test bench: line-ups, matches, counts, comparison |
| `src/aqbots/demo/` | gets recorded matches (MVD2) and reads them into tables |
| `src/aqbots/steps/` | the learning steps, from matches to the files the bots read |
| `src/aqbots/privacy/` | takes names out of data and checks for left-overs |
| `sample/` | a finished result, ten invented bots, and twelve of their matches |
| `config/` | every path; your own values go into `config/local.toml` |
| `docs/TESTING.md` | how to test a change, and how to read the result |
| `docs/PIPELINE.md` | every step from recording to bot |
| `docs/DATA.md` | the tables and their columns, and the folder a version of the bots lives in |
| `STATUS.md` | what works, what failed, what would help |

Comments in the bot code often name the test a line comes from (`V102`, `v93climb`) or a script that isn't here. They are left from the project's own log; the reason stands beside them.

## How to propose a change

1. Make a branch. New behaviour goes behind a switch (a `bot_` setting) that is off by default, so that both versions run on one build.
2. Test it as in `docs/TESTING.md`: `uv run aqbots play --run NAME --set SWITCH=1` for a first look, then as many matches as the question needs. Write down the rule and the number before you start.
3. `uv run pytest` must pass.
4. Open a pull request. Say what changes for somebody who plays against the bots, paste the report of `aqbots compare` (read it first: an error in it can hold a path of your computer), and name the maps.
   A result that says no is welcome too: it saves the next one the time.

Not sure where to begin? `STATUS.md` lists what would help. For a bigger idea, open an issue before you build it.

## Rules

- No names of players in files, history, commit messages, test data or issues. Don't publish tables or networks of single players either: a number can be traced back to a person through the public recordings.
- `data/` and `out/` stay out of git, `data/private` above all: real names are in there once you read recordings.
- The public archive is run by volunteers: take a few matches, not all.

## Licence

Everything in this repository is free software under the GNU General Public License, version 2, see `LICENSE`. `engine/` is q2pro and AQtion source with changes, and two of the
tools, `src/aqbots/demo/mvd2.py` and `src/aqbots/demo/extract.py`, are ported from it. The game's files and the maps belong to their makers and are not in this repo.
