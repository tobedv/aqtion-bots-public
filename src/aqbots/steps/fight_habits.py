"""Step "fight-habits": three habits per player (sideways share while firing, share of shots fired standing, length of sideways legs).

A habit is read against what all people do in the same situation (gun, range, firing, under fire, first second), the map's own level taken
out, and pulled towards the mean by how repeatable it is: value = mean + own * games / (games + n0), n0 = 20 (1 - r) / r with r the
correlation of 20 games with 20 others. A small set can't tell r, so the full set's r is the default.
These targets are what the fight tables (bot_fdodge_file, bot_fstop_file) are solved from.
"""
import pandas as pd

RELIABILITY = {"side_fire": .92, "shot_still": .93, "leg_len": .82}  # measured on 81-83 players with 40+ games
OWN_FROM = 20  # games a player needs before a bot gets an own row


def _code(q):
    c = 0
    for k in q.columns:
        c = c * 10 + q[k].astype(int)
    return c


def situations(cells: pd.DataFrame, legs: pd.DataFrame) -> dict[str, pd.DataFrame]:
    def f(q, num, den, by):
        return pd.DataFrame(dict(game=q.game, map=q["map"], p=q.p, cell=_code(q[by]), num=num.astype(float), den=den.astype(float)))
    a = cells[cells.fire]
    s = cells[cells.gc.isin((0, 2)) & (cells.shot > 0)]
    g = legs[~legs["cut"] & (legs.end < 3) & ~legs.air]
    return {"side_fire": f(a, a.side, a.n, ["gc", "rb", "fire", "uf", "c1"]),
            "shot_still": f(s, s.shotstill, s.shot, ["gc", "rb", "uf"]),
            "leg_len": f(g, g.len / 10, 0 * g.len + 1, ["gc", "rb", "fire", "uf"])}


def residuals(q: pd.DataFrame) -> pd.DataFrame:
    level = q.num.sum() / q.den.sum()
    g = q.groupby("cell")[["num", "den"]].sum()
    want = q.cell.map((g.num + 50 * level) / (g.den + 50))
    off = (q.num - q.den * want).groupby(q["map"]).sum() / q.den.groupby(q["map"]).sum()
    want = want + q["map"].map(off).astype(float)
    return pd.DataFrame(dict(game=q.game, p=q.p, r=q.num - q.den * want, d=q.den)).groupby(["p", "game"], sort=False).sum().reset_index()


def habits(cells: pd.DataFrame, legs: pd.DataFrame, reliability: dict[str, float] = RELIABILITY) -> pd.DataFrame:
    out = {}
    for name, q in situations(cells, legs).items():
        r = residuals(q)
        r = r[r.d > 0]
        level, n0 = q.num.sum() / q.den.sum(), 20 * (1 - reliability[name]) / reliability[name]
        s, games = r.groupby("p")[["r", "d"]].sum(), r.groupby("p").game.nunique()
        out[name] = level + s.r / s.d * games / (games + n0)
        out["games"] = games.reindex(out[name].index) if "games" not in out else out["games"].combine(games, max)
    t = pd.DataFrame(out)
    t["own"] = t.games >= OWN_FROM
    return t.rename_axis("player").sort_index()[["games", "own", "side_fire", "shot_still", "leg_len"]]
