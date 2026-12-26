"""Version B against version A, from two tables: matches (which count, which pair) and bots (counts per bot).

mirror  the same line-ups once with each version: STUCK, BOTFALL and fall deaths an hour alive. Pass: B's rise is surely below 25%.
h2h     both versions on one server: rounds won and kills minus deaths. Pass: surely no worse than 48% of the rounds.
A pair with a match that doesn't count is out. Intervals: 95%, from 4,000 draws of pairs within map and machine (over all pairs, while a map has
fewer than 6 on a machine: drawing from one or two would make the interval too narrow). Below 30 pairs or 20 faults there is no verdict."""
import numpy as np
import pandas as pd

DRAWS = 4000
MIN_PAIRS, MIN_FAULTS, MIN_GROUP = 30, 20, 6
FAULTS = (("stuck", "STUCK"), ("botfall", "BOTFALL"), ("fall", "fall deaths"))


class Draw:
    def __init__(self, d: pd.DataFrame, seed: int = 1):
        u = d.drop_duplicates("pair").set_index("pair")
        self.pairs = u.index.to_numpy()
        k = (u["map"] + "|" + u.node).to_numpy()
        if u.groupby(k).size().min() < MIN_GROUP:
            k = np.full(len(u), "all")
        r = np.random.default_rng(seed)
        self.w = np.zeros((DRAWS + 1, len(self.pairs)), np.float32)
        self.w[0] = 1
        for x in np.unique(k):
            i = np.flatnonzero(k == x)
            self.w[1:, i] = r.multinomial(len(i), np.full(len(i), 1 / len(i)), DRAWS)

    def sums(self, t: pd.DataFrame, cols: list[str]) -> np.ndarray:
        return self.w @ t[cols].reindex(self.pairs).fillna(0).to_numpy(np.float64)


def interval(x: np.ndarray) -> tuple[float, float, float]:
    y = x[1:][np.isfinite(x[1:])]
    return x[0], *(np.percentile(y, [2.5, 97.5]) if len(y) else (np.nan, np.nan))


def judge(e: float, lo: float, hi: float, margin: float) -> str:
    return "FAIL" if lo > 0 and e > margin / 2 else "PASS" if hi < margin else "INCONCLUSIVE"


def whole(m: pd.DataFrame, lines: tuple[str, str]) -> pd.DataFrame:
    d = m[m.line.isin(lines) & m.counts]
    n = d.groupby("pair").line.nunique()
    d = d[d.pair.isin(n.index[n == 2])]
    if d.duplicated(["pair", "line"]).any():
        raise ValueError("a pair was played twice with the same version: one result folder a run")
    return d


def mirror(m: pd.DataFrame, bots: pd.DataFrame, a: str = "A", b: str = "B") -> list[dict]:
    d = whole(m, (a, b))
    if d.empty:
        return []
    q, w, out = bots.merge(d[["match", "pair", "line"]], on="match"), Draw(d), []
    for f, title in FAULTS:
        rate, n = [], []
        for line in (a, b):
            s = w.sums(q[q.line == line].groupby("pair")[[f, "alive_min"]].sum(), [f, "alive_min"])
            with np.errstate(divide="ignore", invalid="ignore"):
                rate.append(s[:, 0] / s[:, 1] * 60)
            n.append(int(s[0, 0]))
        with np.errstate(divide="ignore", invalid="ignore"):
            e, lo, hi = interval(np.where(rate[0] > 0, rate[1] / rate[0] - 1, np.nan))
        out.append(dict(what=title, pairs=len(w.pairs), a=rate[0][0], b=rate[1][0], a_n=n[0], b_n=n[1], change=e, lo=lo, hi=hi, verdict="TOO FEW" if len(w.pairs) < MIN_PAIRS or sum(n) < MIN_FAULTS or e != e else judge(e, lo, hi, 0.25)))
    return out


def h2h(m: pd.DataFrame, bots: pd.DataFrame, lines: tuple[str, str] = ("B1", "B2")) -> dict | None:
    d = whole(m, lines)
    if d.empty:
        return None
    q = bots.merge(d[["match", "pair", "line"]], on="match")
    q = q if "bots" in q else q.assign(bots=1)      # a table may hold one row a team instead of one a bot
    t = q.groupby(["pair", "line", "new"]).agg(w=("wins", "first"), r=("rounds", "first"), k=("kills", "sum"), d=("deaths", "sum"), n=("bots", "sum")).reset_index()
    x, y = (t[t.new == v].set_index(["pair", "line"]) for v in (True, False))
    z = pd.DataFrame(dict(wx=x.w, w=x.w + y.w, g=((x.k - x.d) - (y.k - y.d)) / 2, pr=x.r * x.n))
    v = Draw(d).sums(z.groupby("pair").sum(), ["wx", "w", "g", "pr"])
    s, g = interval(v[:, 0] / v[:, 1]), interval(v[:, 2] / v[:, 3])
    verdict = "FAIL" if (s[2] < 0.5 and s[0] < 0.49) or (g[2] < 0 and g[0] < -0.017) else "PASS" if s[1] >= 0.48 and g[1] > -0.034 else "INCONCLUSIVE"
    if d.pair.nunique() < MIN_PAIRS:
        verdict = "TOO FEW"
    return dict(share=s, kd=g, rounds=int(z.w.sum()), matches=len(d), verdict=verdict)


def report(m: pd.DataFrame, bots: pd.DataFrame, a: str, b: str) -> str:
    o = [f"B = {b}   against   A = {a}", f"{len(m)} matches, {int(m.counts.sum())} count" + ("" if m.counts.all() else ": " + "; ".join(f"{n} x {w}" for w, n in m.why[~m.counts].value_counts().head(5).items()))]
    r = mirror(m, bots)
    if r:
        o.append(f"\nsame line-ups with each version, {r[0]['pairs']} pairs; faults an hour alive")
        o += [f"  {x['what']:<12} A {x['a']:.3f} ({x['a_n']})  B {x['b']:.3f} ({x['b_n']}): " + (f"{100 * x['change']:+.1f}% [{100 * x['lo']:+.1f}, {100 * x['hi']:+.1f}]  " if x["change"] == x["change"] else "") + x["verdict"] for x in r]
    h = h2h(m, bots)
    if h:
        o.append(f"\nhead to head: B wins {100 * h['share'][0]:.1f}% [{100 * h['share'][1]:.1f}, {100 * h['share'][2]:.1f}] of {h['rounds']} rounds in {h['matches']} matches; "
                 f"half the gap in kills minus deaths a round {h['kd'][0]:+.4f} [{h['kd'][1]:+.4f}, {h['kd'][2]:+.4f}]  {h['verdict']}")
    if "TOO FEW" in "".join(o):
        o.append(f"\nTOO FEW: a verdict needs {MIN_PAIRS} pairs and {MIN_FAULTS} faults; until then these numbers only show that the test works")
    if not r and not h:
        o.append("no whole pair counts yet")
    return "\n".join(o)
