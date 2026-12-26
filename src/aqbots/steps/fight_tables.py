"""Step "fight-habits", second half: from a player's three habits to the settings of the bot (bot_fdodge_file, bot_fstop_file).

A setting isn't a habit: a bot told to go sideways more often does so only a little more. How much a setting moves each habit was measured on 46 bots in three
lines of test matches; here that is solved the other way round. It starts from what the bot does without a row (tables/common/fight-levels.tsv in the
bots' folder, counted in test matches), so a bot that is new or changed has to be measured first.
"""
import pandas as pd

PEOPLE = dict(side=.5415, stop=.1628, len=.3361)      # everybody's mean
UP, DOWN, STAND, WALK, LESS_SIDE = .0667, .67, .7145, .0279, .4062      # what one unit of a setting does; standing shots cost sideways ones
CAP = .95
FILES = ("fd-93.tsv", "fs-93.tsv")


def solve(habits: pd.DataFrame, levels: pd.DataFrame, longest: float) -> pd.DataFrame:
    """habits: side, stop, len per player; levels: side, stop of their bot without a row. longest: the longest legs any row there asks for"""
    t = habits.join(levels.rename(columns=lambda c: "now_" + c), how="inner")
    off = t.stop - PEOPLE["stop"] + .0405 - .2365 * (t.now_stop - PEOPLE["stop"])
    out = pd.DataFrame(dict(stand=(off / STAND).clip(0, .5), walk=(-off / WALK).clip(0, CAP)))
    off = t.side - .01 - PEOPLE["side"] + .0022 - .4896 * (t.now_side - PEOPLE["side"]) + LESS_SIDE * out.stand
    out["more"], out["less"] = (off / UP).clip(0, CAP), (-off / DOWN).clip(0, CAP)
    # legs hardly answer: the differences between players are asked for 2.2 times as big, and all of them as much longer as the longest row there allows
    legs = (PEOPLE["len"] + 2.2 * (t.len - PEOPLE["len"]) + .24).clip(.1, 1.5)
    out["legs"] = (legs + max(0, longest - legs.max())).clip(upper=longest)
    return out


def rows(text: str) -> dict[str, str]:
    return {x.split("\t")[0]: x for x in text.splitlines() if x[:1] == "p"}


def tables(habits: pd.DataFrame, levels: pd.DataFrame, fd: str, fs: str) -> tuple[str, str]:
    """habits: as fight_habits.habits gives them. fd, fs: the files there are; a bot whose player has too few matches here keeps its row"""
    old_fd, old_fs = rows(fd), rows(fs)
    own = habits[habits.own].rename(columns=dict(side_fire="side", shot_still="stop", leg_len="len"))[["side", "stop", "len"]]
    new = solve(own, levels, max(float(x.split("\t")[3]) for x in old_fd.values()))
    old_fd |= {p: "%s\t%.3f\t%.3f\t%.4f" % (p, r.more, r.less, r.legs) for p, r in new.iterrows()}
    old_fs |= {p: "%s\t%.4f\t%.3f" % (p, r.stand, r.walk) for p, r in new.iterrows()}
    return tuple("\n".join(v for _, v in sorted(d.items())) + "\n" for d in (old_fd, old_fs))
