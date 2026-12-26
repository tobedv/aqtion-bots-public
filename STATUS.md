# Status, December 2026

Version 5.6 of the bots is the one that plays on [aq.elva.land](https://aq.elva.land), on 86 maps. `engine/` is the code it runs on. Its settings, tables and networks aren't in this repo,
so what you start here are the plain bots: the same code without anybody's tables. A few averages over many people's matches, such as how long a bandage takes or how fast a view turns, stand in the code itself.

## What works

- Plain bots on any of the 86 maps the tools know: they build their own way through a map at the first start.
- In a fight the learned bots of 5.6 differ from each other as their players do. Correlation over the bots with matches of their player that were held back: .92 to .95 for how often they move sideways and
  how often they shoot while standing, .70 for how long they keep going one way. View, aim, weapon habits, bandaging, places and climbs come from about 20 tables per player.
- The test bench: `aqbots compare` gives a finished result the same way every time, and says when there are too few matches to tell.
- The learning steps here run on recordings you read yourself, see `docs/PIPELINE.md`. They were checked against the older code that made the files of 5.6.

## Known faults

- A bot gets stuck about four times an hour alive, on some maps more. `wizs` has rare matches with more than ten.
- The bots of 5.6 that move in a fight like their player fall to their death more often than before (+20% [6, 37]) and win slightly fewer rounds against the same bots without it (48.9% [48.0, 49.7]).
  It was kept as a choice for likeness. That test is `sample/result`.
- 68 of the 86 maps are new and little tried.

## What didn't work

- Learned movement, step by step (four attempts): good on recordings, worse in the game. The bots can't run at the speeds it draws.
- Looking at the right spot before an enemy shows up, more of a player's own opening ways, more space between team mates: no gain in fights or rounds.

## Lessons that cost days

- Read the settings back from finished matches. A match with the wrong ones looks like any other.
- Something that goes together in recordings isn't an effect in the game.
- Fix the rules before the first match, and read the result once.
- Count the matches that went in against the matches that were read.

## Where help would matter

| What | Needs | Why |
|---|---|---|
| Play on the 68 new maps and write down where bots get stuck, fall or stand still: map, place (`viewpos` in the console), what happened | the game | few people have played them with bots |
| Fall deaths, plain bots too: where and why? | the test bench | the one fault 5.6 shipped with knowingly |
| Jumps from roof to roof: the code follows a list of jumps per map (`bot_gapj`). Which ones do people make, and can the bots do them? | public recordings | people take ways the bots don't have |
| The map files no step here makes yet, see `docs/PIPELINE.md` | public recordings | with them anyone can prepare a map from recordings |
| Likeness as a number: does a bot play like its player? `aqbots compare` shows faults and strength only | recordings, bot matches | it is what the bots are for |
| Linux and other machines: try the set-up, say what was missing | nothing | it mostly runs on one kind of machine |

An idea, no more than that: one larger network that takes the decisions now spread over about 20 tables and a network a map, with the rules only as a safety layer.
Nothing of it is built. If you know this field, open an issue before you start.
