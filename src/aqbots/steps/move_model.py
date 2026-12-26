"""Model "mover": what a player's legs do in the next tenth of a second, given what they did before and the situation (bot_mover_file).

Three logistic models, each knowing the one before: how the player moves (10 classes: standing, or one of 3 speeds x forwards, sideways, backwards against
the view), whether they are in the air, whether they crouch. Inputs are yes-or-no columns: the state before, two before, how long since the last jump, enemy in
sight, health, time, numbers, gun, shots. Every player has a number per class of their own, and one more per class and speed before.
The file holds the shared weights ("w"), how much a player differs from match to match ("lat") and each player's own numbers ("p").
"""
import numpy as np
import pandas as pd

COLUMNS = ["game", "round", "client", "frame", "round_t", "player", "team", "yaw", "vx", "vy", "vz", "speed", "ducked", "enemy_vis_n", "vis_enemy_d", "since_vis",
           "fired", "gun", "health", "mates_alive", "enemies_alive", "dmg_in"]
SITUATION = dict(vis=4, since=5, hp=3, rt=4, man=5, gun=3, fire=2, hit=2)      # and how many classes each has
SHARED = (122, 132, 134)      # columns every player shares: the move, + the move drawn for the air, + the air drawn for the crouch
NOW, BEFORE = ("move", "air", "duck"), ("move1", "air1", "duck1", "speed2", "jump")
CODES = [*NOW, *BEFORE, *SITUATION]
SHARES = ["rows", *(f"move{k}" for k in range(10)), "airs", "ducks"]      # per player and match, for "lat"


def speed_of(move):
    """0 standing, 1 to 3 the speeds"""
    return np.where(move == 0, 0, 1 + (move - 1) // 3)


def ordered(d: pd.DataFrame):
    """the rows of living, known players from 0.3 s into a round on, sorted, and where a player's run of joined frames starts"""
    d = d[d.player.astype(str).str.startswith("p") & (d.health.fillna(0) > 0) & d.team.isin((1, 2)) & (d.round_t >= 0.3)]
    d = d.sort_values(["round", "client", "frame"], kind="stable")
    key = d["round"].to_numpy(np.int64) * 256 + d.client.to_numpy(np.int64)
    return d, np.r_[True, (np.diff(key) != 0) | (np.diff(d.frame.to_numpy(np.int64)) != 1)][:len(d)]


def situation(d: pd.DataFrame) -> dict:
    """the codes both models share"""
    v = {k: np.nan_to_num(d[k].to_numpy(float)) for k in ("enemy_vis_n", "vis_enemy_d", "health", "round_t", "mates_alive", "enemies_alive", "fired")}
    sees, since, gun = v["enemy_vis_n"] > 0, np.nan_to_num(d.since_vis.to_numpy(float), nan=99.0), d.gun.astype(str).to_numpy()
    return dict(vis=np.where(sees, 1 + np.digitize(v["vis_enemy_d"], [500, 1000]), 0), since=np.where(sees, 0, 1 + np.digitize(since, [1, 3, 10])),
                hp=np.digitize(v["health"], [30, 60], right=True), rt=np.digitize(v["round_t"], [5, 15, 40]),
                man=np.clip(v["mates_alive"] + 1 - v["enemies_alive"], -2, 2) + 2, gun=np.where(gun == "m4", 0, np.where(gun == "sniper", 1, 2)), fire=v["fired"] > 0)


def coded(d: pd.DataFrame) -> pd.DataFrame:
    """one game's frames -> every row's codes, now and before"""
    d, starts = ordered(d)
    n = len(d)
    if not n:
        return pd.DataFrame(columns=["player", *CODES])
    v = {k: np.nan_to_num(d[k].to_numpy(float)) for k in ("vx", "vy", "vz", "speed", "ducked", "dmg_in")}
    i = np.arange(n)
    first = np.maximum.accumulate(np.where(starts, i, 0))
    turned = np.abs((np.degrees(np.arctan2(v["vy"], v["vx"])) - d.yaw.to_numpy(float) + 180) % 360 - 180)
    way = np.where(turned < 45, 0, np.where(turned <= 135, 1, 2))
    move = np.where(v["speed"] < 40, 0, 1 + 3 * np.digitize(v["speed"], [230, 330]) + way)
    air, duck = np.abs(v["vz"]) > 50, v["ducked"] > 0
    one = np.where(starts, i, i - 1)
    two = np.where(i - 2 >= first, i - 2, i)
    last = np.r_[-10**9, np.maximum.accumulate(np.where(air, i, -10**9))[:-1]]
    ago = np.where(last >= first, i - last, 99)
    hurt = np.r_[0, np.cumsum(v["dmg_in"] > 0)]
    x = dict(move=move, air=air, duck=duck, move1=move[one], air1=air[one], duck1=duck[one], speed2=speed_of(move)[two], jump=np.digitize(ago, [2, 5, 9]),
             **situation(d), hit=hurt[i + 1] > hurt[np.maximum(i - 9, first)])
    return pd.DataFrame({k: np.asarray(x[k]).astype(np.int8) for k in CODES}).assign(player=d.player.astype(str).to_numpy())


def shares(x: pd.DataFrame) -> pd.DataFrame:
    """rows per class of a match, one row a player"""
    t = pd.DataFrame({"rows": 1, **{f"move{k}": x.move == k for k in range(10)}, "airs": x.air, "ducks": x.duck}).astype(int)
    return t.groupby(x.player).sum().rename_axis("player").reset_index()


def columns(x: pd.DataFrame, head: int) -> np.ndarray:
    """the shared yes-columns of each row, in the order botlib_mover.c has them"""
    v = {k: x[k].to_numpy(np.int64) for k in CODES}
    before = speed_of(v["move1"])
    c = [v["move1"], 10 + v["air1"], 12 + v["duck1"], 14 + v["move1"] * 2 + (v["vis"] > 0), 34 + v["speed2"] * 4 + before, 74 + v["jump"], 78 + v["jump"] * 4 + before]
    at = 94
    for k, n in SITUATION.items():
        c.append(at + v[k])
        at += n
    c += [122 + v["move"]] * (head >= 1) + [132 + v["air"]] * (head >= 2)
    return np.stack(c, axis=1)


def between_matches(s: pd.DataFrame, names: list[str]) -> list[float]:
    """how far a player's share of each class moves from match to match (logit), without the noise of counting"""
    s = s[s.rows >= 1200]
    n = s.rows.to_numpy(float)
    out = []
    for k in names:
        p = np.clip(s[k] / n, 1e-3, 1 - 1e-3)
        g = pd.DataFrame(dict(player=s.player, x=np.log(p / (1 - p)), noise=1 / (np.maximum(n / 10, 1) * p * (1 - p)))).groupby("player")
        v = (g.x.var() - g.noise.mean())[g.size() >= 4].clip(lower=0)
        out.append(float(np.sqrt(v.mean())) if len(v) else 0.0)
    return out


def logistic(c: np.ndarray, width: int, y: np.ndarray, classes: int = 0):
    """yes-columns per row -> weights and offsets, one row a class (one row for a yes-or-no question). A class nobody showed, in little data, gets a row that is never drawn"""
    from scipy import sparse
    from sklearn.linear_model import LogisticRegression
    x = sparse.csr_matrix((np.ones(c.size, np.float32), c.ravel(), np.arange(0, c.size + 1, c.shape[1])), shape=(len(c), width))
    m = LogisticRegression(alpha=1.0, max_iter=300, tol=1e-4).fit(x, y)
    if classes in (0, len(m.classes_)):
        return m.coef_, m.intercept_
    w, b = np.zeros((classes, width)), np.full(classes, -30.0)
    w[m.classes_], b[m.classes_] = m.coef_, m.intercept_
    return w, b


def fit(x: pd.DataFrame, players: list[str], say=print):
    """drawn rows -> per model: weights (class x shared columns, then a column a player, then 4 a player) and offsets"""
    who = x.player.map({p: i for i, p in enumerate(players)}).to_numpy()
    before, out = speed_of(x.move1.to_numpy(np.int64)), []
    for head, y in enumerate(NOW):
        c = np.c_[columns(x, head), SHARED[head] + who, SHARED[head] + len(players) + who * 4 + before]
        out.append(logistic(c, SHARED[head] + 5 * len(players), x[y].to_numpy(), 10 if y == "move" else 0))
        say(f"mover: {y} learned from {len(x)} rows of {len(players)} players", flush=True)
    return out


def lines(model, lat: list[float], players: list[str]) -> list[str]:
    """the file botlib_mover.c reads"""
    out = ["mover 1 10 " + " ".join(map(str, SHARED))]
    for head, (w, b) in enumerate(model):
        out += [f"w{head} {k} {b[k]:.5f} " + " ".join(f"{v:.5f}" for v in w[k, :SHARED[head]]) for k in range(len(w))]
    out.append("lat " + " ".join(f"{v:.4f}" for v in lat))
    for i, p in enumerate(players):
        own = []
        for head, (w, _) in enumerate(model):
            at = SHARED[head] + len(players) + 4 * i
            own += [v for r in w for v in (r[SHARED[head] + i], *r[at:at + 4])]
        out.append(f"p {p} " + " ".join(f"{v:.5f}" for v in own))
    return out
