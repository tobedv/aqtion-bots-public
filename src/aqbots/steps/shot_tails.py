"""Steps "ktail" and "ltail": how long a player keeps firing the M4 after a kill, and after losing sight of the last enemy.

A run is M4 fire at ten frames a second with gaps of at most one frame, from 0.3 s into the round; the first round of a recording is left out.
Each player's figure is pulled towards everybody's with the weight of 30 runs. The bots showed less spread and shorter tails than their own
table asked for, so the table is spread (SPREAD, around everybody's figure) and lengthened (KILL_LONGER, LOSS_LONGER); those three numbers were
found in bot matches and belong to the bot code of 5.4 and 5.6.
"""
import numpy as np
import pandas as pd

COLUMNS = ["game", "round", "frame", "round_t", "client", "player", "team", "fired", "gun", "kills", "enemy_vis_n"]
PRIOR, SPREAD, KILL_LONGER, LOSS_LONGER = 30.0, 2.0, 1.2, 1.9


def runs(d: pd.DataFrame) -> pd.DataFrame:
    """one game's frames -> its M4 runs: kills, shots after the last kill, frames between that kill and the last shot, was an enemy in sight,
    shots after the last frame with one in sight, is one in sight on the frame after the run"""
    d = d[d.team.isin((1, 2)) & (d["round"] != d["round"].min()) & d.player.notna()]
    d = d.sort_values(["client", "round", "frame"], kind="stable")
    n = len(d)
    if n < 300:
        return pd.DataFrame()
    player, client, rnd, frame = d.player.to_numpy(object), d.client.to_numpy(), d["round"].to_numpy(), d.frame.to_numpy().astype(int)
    next_ = np.zeros(n, bool)      # does this row follow the one before it?
    next_[1:] = (client[1:] == client[:-1]) & (rnd[1:] == rnd[:-1]) & (np.diff(frame) == 1) & (player[1:] == player[:-1])
    fired, kills, sees = (np.nan_to_num(d[c].to_numpy(float)) for c in ("fired", "kills", "enemy_vis_n"))
    fired, sees = fired > 0, sees > 0
    m4 = fired & (d.gun.to_numpy(object) == "m4") & (d.round_t.to_numpy(float) >= 0.3)
    edge = np.diff(np.r_[False, m4, False].astype(np.int8))
    spans = []
    for a, b in zip(np.flatnonzero(edge == 1), np.flatnonzero(edge == -1)):
        if spans and a - spans[-1][1] <= 1 and next_[spans[-1][1]:a + 1].all():
            spans[-1][1] = b
        else:
            spans.append([a, b])
    out = []
    for a, b in spans:
        k, v = np.flatnonzero(kills[a:min(b + 1, n)] > 0), np.flatnonzero(sees[a:b])
        last_kill, last_seen = a + k[-1] if len(k) else None, a + v[-1] if len(v) else None
        out.append((player[a], len(k), 0 if last_kill is None else int(fired[last_kill + 1:b].sum()), 0 if last_kill is None else b - 1 - last_kill,
                    last_seen is not None, 0 if last_seen is None else int(fired[last_seen + 1:b].sum()), int(sees[b]) if b < n and next_[b] else -1))
    return pd.DataFrame(out, columns=["player", "kills", "kill_tail", "kill_gap", "seen", "loss_tail", "sees_after"])


def _spread(x, middle):
    """a share, SPREAD times as far from the middle on the log-odds scale"""
    odds = np.log(middle / (1 - middle))
    return 1 / (1 + np.exp(-(odds + SPREAD * (np.log(x / (1 - x)) - odds))))


def _table(players, share, share_all, mean, mean_all, longer) -> pd.DataFrame:
    mean = np.exp(np.log(mean_all) + SPREAD * (np.log(mean) - np.log(mean_all)))
    return pd.DataFrame(dict(share=_spread(share, share_all), mean=mean * longer)).reindex([p for p in players if p in share.index])


def ktail(r: pd.DataFrame, players) -> pd.DataFrame:
    """share of kill runs that go on two or more frames past the kill, and the shots after it when they do"""
    k = r[r.kills > 0]
    on = k.kill_gap > 1
    g = pd.DataFrame(dict(p=k.player, go=on, stop=~on, after=k.kill_tail)).groupby("p").sum()
    share_all = g.go.sum() / len(k)
    mean = ((g.after - 0.5 * g.stop) / g.go).where(g.go > 0)      # a run that stops at once has half a shot after the kill
    mean_all = (mean * g.go).sum() / g.go.sum()
    share = (g.go + PRIOR * share_all) / (g.go + g.stop + PRIOR)
    t = _table(players, share, share_all, (mean.fillna(0) * g.go + PRIOR * mean_all) / (g.go + PRIOR), mean_all, 1.0)
    t["mean"] = t["mean"].round(3) * KILL_LONGER
    return t


def ltail(r: pd.DataFrame, players) -> pd.DataFrame:
    """over the runs without a kill that lost the enemy: share that stop with the last frame in sight, and the shots after it when they go on"""
    q = r[(r.kills == 0) & r.seen & (r.sees_after == 0)]
    share_all, mean_all = (q.loss_tail == 0).mean(), q.loss_tail[q.loss_tail >= 1].mean()
    g = pd.DataFrame(dict(p=q.player, n=1, stop=q.loss_tail == 0, after=q.loss_tail)).groupby("p").sum()
    mean = (g.after + PRIOR * mean_all) / (g.n - g.stop + PRIOR)
    t = _table(players, (g.stop + PRIOR * share_all) / (g.n + PRIOR), share_all, mean, mean_all, 1.0)
    t["mean"] = t["mean"].round(3) * LOSS_LONGER
    return t


def lines(t: pd.DataFrame) -> list[str]:
    return [f"{p} {s:.4f} {m:.3f}" for p, s, m in t.itertuples()]
