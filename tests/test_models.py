import json

import numpy as np
import pandas as pd
import pytest
from test_tables import frames

from aqbots.steps import map_state as ms
from aqbots.steps import move_model, train, view_model


def test_the_moves_know_what_came_before():
    d = frames(n=100)
    me = 100 + np.arange(20, 40)
    d.loc[me, ["speed", "vx"]] = 250.0      # runs forwards, middle speed
    d.loc[100 + 30, "vz"] = 200.0
    x = move_model.coded(d)
    x = x[len(x) - 97:].reset_index(drop=True)      # round 1 from 0.3 s on
    assert x.move[17:37].eq(4).all() and x.move[:17].eq(0).all()
    assert (x.move1[17], x.move1[18], x.speed2[18], x.speed2[19]) == (0, 4, 0, 2)
    assert list(x.jump[[26, 28, 29, 32, 36, 37]]) == [3, 0, 1, 2, 3, 3] and x.air.sum() == 1
    assert move_model.columns(x, 0).max() < 122 and move_model.columns(x, 2).max() < 134


def test_a_turn_back_is_not_a_turn_on():
    d = frames(n=100)
    d.loc[100 + np.arange(50, 100), "yaw"] = 10.0
    d.loc[100 + np.arange(51, 100), "yaw"] = 20.0
    d.loc[100 + np.arange(52, 100), "yaw"] = 17.0
    x, sizes, s = view_model.coded(d)
    x = x[len(x) - 96:].reset_index(drop=True)
    assert list(x.side[46:50]) == [4, 4, 3, 0] and list(x.side1[47:50]) == [4, 4, 3]
    assert list(x.ahead[[45, 46, 47]]) == [3, 3, 2]      # 17 degrees ahead, then 7, then 3 back
    assert sizes[view_model.SIZES].to_numpy().sum() == 2 * (2 * 97 - 2) and s.rows.sum() == 2 * 97


def test_a_draw_is_the_same_every_time_and_no_larger_than_asked():
    x = pd.DataFrame(dict(player=["p0001"] * 50 + ["p0002"] * 5, v=range(55)))
    a, b = (train.draw(x, {"p0001": 10, "p0002": 10}, 7) for _ in range(2))
    assert a.equals(b) and a.player.value_counts().to_dict() == {"p0001": 10, "p0002": 5}


def test_a_learned_model_makes_a_file_of_the_right_shape():
    pytest.importorskip("sklearn")
    rng = np.random.default_rng(1)
    d = pd.concat([frames(n=400, player=p).assign(client=j, speed=rng.choice([0.0, 150, 280, 350], 800), vx=1.0, yaw=rng.uniform(-180, 180, 800).cumsum() % 360, pitch=rng.uniform(-30, 30, 800), vz=rng.choice([0, 100.0], 800),
                   ducked=rng.integers(0, 2, 800)) for j, p in enumerate(("p0001", "p0002"))], ignore_index=True)
    x = move_model.coded(d)
    rows = train.learn("mover", [[x], [move_model.shares(x)]], say=lambda *a, **k: None)
    own = [r.split() for r in rows if r[:2] == "p "]
    assert rows[0] == "mover 1 10 122 132 134" and [len(r) for r in own] == [2 + 12 * 5] * 2
    turns = [0, 0.5, 3, -3, 10, -10, 40, -40, 90]
    y = [[z] for z in view_model.coded(d.assign(yaw=rng.choice(turns, 1600).cumsum(), pitch=np.tile([0, 0.5, 3, 1, 12, 2, 2, 2], 200)))]
    own = [r.split() for r in train.learn("vhead", y, say=lambda *a, **k: None) if r[:2] == "p "]
    assert [len(r) for r in own] == [2 + 9 * 8 + 6 * 12 + 15 * 9] * 2


def test_what_the_network_sees():
    vn = pytest.importorskip("aqbots.steps.view_net", exc_type=ImportError)
    d = pd.concat([frames(n=60, player=p).assign(client=j, team=j + 1, x=100.0 * j, y=0.0, z=0.0) for j, p in enumerate(("p0001", "p0002"))], ignore_index=True)
    d["round_t"], d["enemy_vis_n"], d["vis_enemy_d"] = d.groupby(["client", "round"]).cumcount() / 10, 0, np.nan
    me = np.flatnonzero((d.client == 0) & (d["round"] == 1))
    d.loc[me[20:30], ["enemy_vis_n", "vis_enemy_d"]] = 1, 100.0
    d.loc[me[40:], "yaw"] = 30.0
    x = vn.context(d, {"p0001"})
    assert len(x) == 60 and x.player.eq("p0001").all()      # the first round is left out
    assert x.enemy_side.notna().sum() == 10 and x.enemy_side[25] == 0 and x.enemy_far[25] == 100
    assert (x.seen_ago[29], x.seen_ago[35]) == (0, 0.6) and np.isnan(x.seen_side[19])
    assert (x.to_side[38], x.to_side[39], x.side[39], x.held[39], x.held[45]) == (0, 30, 30, 0, 6) and np.isnan(x.side[59])
    r = vn.Rows(x, ["p0001"])
    assert r.good.sum() == 59 and r.draw(np.arange(60)).shape == (60, vn.INPUTS)
    k = np.arange(vn.SIDES)
    assert vn.against(k, np.ones(vn.SIDES, int)).tolist() == k.tolist() and vn.against(np.array([1, 2]), np.array([-1, -1])).tolist() == [2, 1]


def test_the_network_makes_a_file_of_the_right_shape(monkeypatch):
    vn = pytest.importorskip("aqbots.steps.view_net", exc_type=ImportError)
    rng, got = np.random.default_rng(1), []
    monkeypatch.setattr(vn.learn, "__defaults__", (1, 64, 2e-3, print))
    for g in range(4):
        d = pd.concat([frames(n=100, player=p).assign(client=j, x=0.0, y=0.0, z=0.0, yaw=rng.uniform(-5, 5, 200).cumsum()) for j, p in enumerate(("p0001", "p0002"))], ignore_index=True)
        got.append(train.stretches(d.assign(game=f"g{g}"), {"p0001": 4, "p0002": 4}))
    said = []
    rows = train.learn("view", [got], say=lambda x, **k: said.append(x))
    assert rows[0] == "LP1 53 16 384 55 27 32 8 128 2" and rows[-2:] == ["p p0001 0", "p p0002 1"]
    assert said[0] == f"view: {2 * 2 * 99} turns of 2 players to learn from, {2 * 2 * 99} held back" and "without knowing who" in said[1] and len(said) == 2 + 6
    n = {r.split()[0]: int(r.split()[1]) for r in rows[1:-2] if r[0].isalpha()}
    assert n == dict(emb=48, w1=69 * 384, b1=384, w2=400 * 384, b2=384, w3=384 * 384, b3=384, wy=384 * 55, by=55, wp1=439 * 128, bp1=128, wp=128 * 27, bp=27,
                     qy=55 * 32, qp=27 * 32, ytab=8 * 3 * 55, ptab=8 * 27)


def small_map(ms):
    """a floor of 20 x 20 cells in two zones, left and right of x = 0, with a start in each"""
    rng, count = np.random.default_rng(1), 148
    m = dict(map="a", id="test-1", low=(2038, 2038, 2048), shape=(20, 20, 1), ids=np.arange(count), mean=np.zeros(count), std=np.ones(count), moves=rng.normal(0, 100, (16, 2)),
             hold_of=np.full(32, .5), mode_of=np.full((32, 4), .25), starts=np.array([[-200, 0, 0], [200, 0, 0.0]]), middles=np.array([[-160, 0, 0], [160, 0, 0.0]]),
             runs=np.array([[2048, y, a, a + 9, z] for y in range(2038, 2058) for z, a in ((0, 2038), (1, 2048))]), exit_rank=np.array([[1, *[-1] * 5], [0, *[-1] * 5]]),
             cell=np.zeros((2, 8, 8, 2, 8)), cell_else=np.zeros((2, 8)))
    for k, n in (("exit", 7), ("goal", 17), ("contact", 17)):
        m[f"{k}_p"] = np.full((3, 5, 3, 2, n), 1 / n)
        m.setdefault(f"{k}_rank", np.full((2, 16), -1))
    for k, (a, b) in enumerate(((count, 8), (8, 8), (8, 81))):
        m[f"w{k}"], m[f"b{k}"] = rng.normal(size=(a, b)), np.zeros(b)
    return m


def one_match(n=100, game="g1"):
    """three on each side; the first runs from the left zone into the right one and back, the rest stand at their start"""
    d = pd.concat([frames(n=n, game=game, player=f"p000{j}").assign(client=j, team=1 + j // 3, x=-200.0 + 400 * (j // 3), y=10.0 * j, dyaw=0.0) for j in range(6)], ignore_index=True)
    d["frame"] += 100 * (d["round"] == 1)      # a gap between the rounds
    d["round_t"] = d.groupby(["client", "round"]).cumcount() / 10 - 4
    me = np.flatnonzero((d.client == 0) & (d["round"] == 1))
    d.loc[me, ["x", "speed"]] = np.c_[-200 + 30.0 * np.minimum(np.arange(n), 10), np.where(np.arange(n) <= 10, 300.0, 0.0)]
    d.loc[me[20], ["enemy_vis_n", "vis_enemy_d"]] = 1, 100 + 0.0
    return d


def test_a_map_file_survives_reading_and_writing():
    data = ms.write_bm(small_map(ms))
    assert ms.write_bm(ms.read_bm(data)) == data
    for bad in (data[:-1], data[:200] + b"x" + data[201:]):
        with pytest.raises(ValueError):
            ms.read_bm(bad)


def test_what_a_player_knows_and_does_next_on_a_map():
    pytest.importorskip("scipy")
    m = ms.Map(ms.read_bm(ms.write_bm(small_map(ms))))
    s = ms.states(one_match(), m)
    me = s[(s.client == 0)].iloc[100:].reset_index(drop=True)
    assert me.zone.tolist() == [0] * 7 + [1] * 93 and me.side.eq(0).all() and s[s.client == 4].side.eq(1).all()
    assert me.next[:7].eq(1).all() and me.next[7:].eq(-1).all() and me.prev[7:].eq(0).all()
    assert (me.dx[0], me["mode"][0], me["mode"][20], me.goal[0], me.goal[50]) == (300, 2, 0, 1, -1)
    assert not me.hold[0] and me.hold[20] and me.hold_len[20] == 2 and me.hold_len[80] == -1 and not me.good[90]
    assert me.contact[:20].eq(1).all() and me.contact[20:].eq(-1).all() and me.enemy_x[20] == 200
    tab = ms.tables(s[s.good], m)
    x, y = ms.inputs(s, m, tab), ms.answers(s, m, tab)
    assert x.shape == (len(s), 148) and np.isfinite(x).all() and x.any(axis=0).sum() > 40
    assert tab["exit_rank"][0].tolist() == [1, *[-1] * 5] and np.allclose(tab["exit_p"].sum(-1), 1) and y["next"][100] == 0 and y["next"][150] == -1
    assert ms.states(one_match().query("client != 5"), m) is None      # two against three


def test_a_jump_is_a_flight_with_a_push():
    t = np.arange(8.0)
    z = np.r_[np.zeros(5), np.maximum(27 * t - 4 * t * t, 0)[1:], np.zeros(5)]
    run, same = np.zeros(len(z), int), np.r_[False, np.ones(len(z) - 1, bool)]
    assert [j for _, _, j in ms.flights(z, run, same, live=False)] == [True] == [j for _, _, j in ms.flights(z, run, same, live=True)]
    assert not ms.flights(np.zeros(20), np.zeros(20, int), np.r_[False, np.ones(19, bool)], live=False)


def test_the_map_networks_from_matches_to_file(tmp_path):
    mn = pytest.importorskip("aqbots.steps.map_net", exc_type=ImportError)
    ms, names = mn.ms, [f"g{i}" for i in range(12)]
    (tmp_path / "frames").mkdir()
    (tmp_path / "maps" / "model").mkdir(parents=True)
    (tmp_path / "maps" / "model" / "a.bm").write_bytes(ms.write_bm(small_map(ms)))
    (tmp_path / "roster.txt").write_text("p0000 p0000 " + " ".join(["0.5"] * 15) + "\n")
    pd.concat([one_match(game=g) for g in names], ignore_index=True).to_parquet(tmp_path / "frames" / "a.parquet", index=False)
    pd.DataFrame(dict(game=names, map="a", split=["val"] * 2 + ["train"] * 10)).to_parquet(tmp_path / "games.parquet")
    said = []
    mn.make(tmp_path, tmp_path, tmp_path / "out", rounds=(1, 1, 1), say=lambda x, **k: said.append(x))
    b = ms.read_bm((tmp_path / "out" / "model" / "a.bm").read_bytes())
    assert b["w1"].shape == (256, 256) and b["id"].startswith("own-") and (b["starts"] == small_map(ms)["starts"]).all() and "a -> " not in said[-1] and "1 maps" in said[-1]
    own = dict(map="a", middles=[[-160, 0, 0], [160, 0, 0], [160, 200, 0]], starts=[[-200, 0, 0]], runs=[[2048, y, x, x + 9, 0 if x < 2048 else 1 + (y > 2050)] for y in range(2038, 2058) for x in (2038, 2048)])
    (tmp_path / "a.zones").write_text(json.dumps(own))
    mn.make(tmp_path, tmp_path, tmp_path / "out", rounds=(1, 1, 1), say=lambda x, **k: None, zones=tmp_path)
    b = ms.read_bm((tmp_path / "out" / "model" / "a.bm").read_bytes())
    assert len(b["middles"]) == 3 and len(b["starts"]) == 1 and b["exit_rank"].shape == (3, 6)
    pd.DataFrame(dict(game=names, map="a", split="train")).to_parquet(tmp_path / "games.parquet")
    said.clear()
    mn.make(tmp_path, tmp_path, tmp_path / "out", say=lambda x, **k: said.append(x))
    assert said == ["a: left out, too few matches: none to check on"]
    assert mn.twice_more(np.array([False, True])).tolist() == [0, 1, 1, 1]


def match_on_the_map(n=130, game="g1", seed=0):
    """five on each side, two rounds; everybody walks from their start on the left or right to the middle and stays there"""
    rng, out = np.random.default_rng(seed), []
    for r in (1, 2):
        for j in range(10):
            t, right = np.arange(n) / 10 - 4, j >= 5
            x = -300 + 25 * np.clip(np.arange(n) - 40, 0, 10) + rng.normal(0, 1, n)
            gun = "sniper" if j == 0 else "m4"
            out.append(pd.DataFrame(dict(game=game, round=r, client=j, frame=np.arange(n) + 200 * r, round_t=t, team=1 + right, x=-x if right else x, y=20.0 * (j % 5), z=0.0, gun=gun)))
    return pd.concat(out, ignore_index=True)


def test_lanes_and_sniper_places():
    mf = pytest.importorskip("aqbots.steps.map_files", exc_type=ImportError)
    games = [match_on_the_map(game=f"g{i}", seed=i) for i in range(10)]
    text = mf.lane_file("a", [mf.ways(d) for d in games]).splitlines()
    assert text[:3] == ["AQLANES 2", "map a", "spots 2"] and text[3].startswith("spot ") and text[3].endswith(" 1 20") and len(text) == 7
    lane = text[4].split()
    assert lane[1:5] == ["1.0000", "0.200", "0", "12"] and len(lane) == 5 + 36
    assert not mf.ways(games[0][games[0].client > 6])      # three aren't a team
    m = mf.Map(mf.read_bm(ms_bytes(mf)))
    rows = mf.sniper_file("a", [mf.seconds(d) for d in games], m).splitlines()
    assert rows[2:4] == ["model test-1", "zones 2"] and float(rows[4].split()[1]) > 1.2 > 0.8 > float(rows[5].split()[1])


def ms_bytes(mf):
    from aqbots.steps import map_state
    return map_state.write_bm(small_map(map_state))


def test_first_sights_and_where_they_point():
    mf = pytest.importorskip("aqbots.steps.map_files", exc_type=ImportError)
    d = match_on_the_map()
    d = d[(d["round"] == 1) & d.client.isin((0, 5))]
    sight = lambda *q: pd.DataFrame([dict(frame=200 + f, a=a, b=b, bits=bits) for f, a, b, bits in q])  # noqa: E731
    got = mf.sightings(d, sight((60, 0, 5, 3), (70, 0, 5, 0), (71, 0, 5, 3), (80, 0, 5, 0), (85, 0, 5, 3), (95, 0, 5, 0), (110, 5, 0, 1), (113, 5, 0, 0)))
    assert len(got) == 1 and got[0][3] == 1 and round(got[0][4]) % 360 == 0 and round(got[0][6]) in range(95, 107)      # one gap is no end, half a second is too soon, three frames are too few
    assert len(mf.sightings(d, sight((20, 0, 5, 3)))) == 0      # before the round starts
    many = np.tile([10.0, 10, 0, 1, 0, 0, 100], (5, 1))
    text = mf.sight_file("a", [many]).splitlines()
    assert text[0].startswith("SIGHT1 a 64 ") and text[0].endswith(" 5 1") and "C 0 0 0 0 5.0 1 0 0.0 100 1.000" in text and not any(x.startswith("C 1 0 0 ") for x in text)


def test_zones_from_steps_and_a_network_on_them(tmp_path):
    pytest.importorskip("sklearn")
    from aqbots.steps import map_files as mf
    from aqbots.steps import map_state as ms
    rng, blocks = np.random.default_rng(1), 16      # rooms of 5 x 5 cells in a row; people hardly ever change rooms
    cells = np.array([((2000 + 6 * b + i) << 24) | ((2048 + j) << 12) | 2048 for b in range(blocks) for i in range(5) for j in range(5)])
    room = np.repeat(np.arange(blocks), 25)
    steps = [(a, b, 100) for a in range(len(cells)) for b in range(a + 1, len(cells)) if room[a] == room[b] and cells[b] - cells[a] in (1 << 12, 1 << 24)]
    steps += [(25 * b + 22, 25 * b + 25 + 2, 3) for b in range(blocks - 1)]
    steps = pd.DataFrame(dict(a=[cells[a] for a, _, _ in steps], b=[cells[b] for _, b, _ in steps], n=[n for *_, n in steps]))
    counts = 100 + room
    zone = mf.zones(cells, counts, steps)
    assert set(zone) == set(range(15)) and max(len(set(zone[room == b])) for b in range(blocks)) <= 2
    p = np.r_[rng.normal((0, 0, 0), 5, (300, 3)), rng.normal((900, 0, 0), 5, (200, 3))]
    (tmp_path / "a.zones").write_text(mf.zone_file("a", [(cells, counts, steps, p)]))
    m = ms.Map(mf.with_zones(small_map(ms), tmp_path / "a.zones"))
    assert m.zones == 15 and len(m.starts) == 2 and abs(m.starts[0][0]) <= 16 and (m.zone(*mf.middle(cells).T) == zone).all()


def test_steps_between_cells():
    mf = pytest.importorskip("aqbots.steps.map_files", exc_type=ImportError)
    d = match_on_the_map()
    cells, n, steps, begin = mf.walked(d)
    assert n.sum() == len(d) and len(begin) == 20 and steps.n.sum() >= 20 * 7 and (steps.a < steps.b).all()
    assert mf.walked(d[d.client < 7]) is None      # two against five


def test_from_a_habit_to_a_setting():
    from aqbots.steps import fight_tables as ft
    mean = dict(side_fire=ft.PEOPLE["side"], shot_still=ft.PEOPLE["stop"], leg_len=ft.PEOPLE["len"])
    t = pd.DataFrame({"p0001": mean, "p0002": mean | dict(side_fire=.60, shot_still=.25), "p0003": mean | dict(side_fire=.45, shot_still=.05), "p0004": mean}).T
    t["own"] = [True, True, True, False]
    levels = pd.DataFrame(dict(side=.5415, stop=.1628), index=t.index)
    fd, fs = (ft.rows(x) for x in ft.tables(t, levels, "p0004\t0.1\t0\t0.7\np0009\t0.2\t0\t0.6\n", "p0004\t0\t0.5\n"))
    a, b, c = (np.array([float(v) for v in (fd[p] + "\t" + fs[p]).split("\t") if v[0] != "p"]) for p in ("p0001", "p0002", "p0003"))      # more, less, legs, stand, walk
    assert b[0] > a[0] and b[3] > a[3] and c[1] > a[1] == 0 and c[4] > 0 == a[4] and c[3] == 0
    assert a[2] == b[2] == .7 and fd["p0004"].endswith("0.7") and fd["p0009"] and fs["p0004"].endswith("0.5")      # too few matches: the row stays


def meeting(chases: bool) -> pd.DataFrame:
    """3 against 3 for 30 s; p0001 has an enemy in view 5 to 6 s into the round, who is then gone, and walks after them or stands"""
    out = []
    for rnd in (1, 2):
        for c in range(6):
            t = np.arange(-40, 300) / 10
            x = np.full(len(t), 0.0 if c < 3 else 1000.0)
            if c == 0 and chases:
                x += np.clip(t - 6, 0, 3) * 200
            see = (t >= 5) & (t < 6) & (c == 0)
            out.append(pd.DataFrame(dict(game="g", round=rnd, frame=rnd * 1000 + np.arange(len(t)), round_t=t, client=c, player=f"p000{c + 1}", team=1 + (c > 2), x=x, y=400.0 * (c % 3), z=0.0,
                                         yaw=0.0 if c < 3 else 180.0, health=100, gun="m4", enemy_vis_n=see.astype(int), vis_enemy_d=np.where(see, 1000.0, np.nan),
                                         since_vis=np.where(t < 5, np.nan, np.clip(t - 5.9, 0, None)) if c == 0 else np.nan, fired=0, hits=0, dmg_in=0)))
    return pd.concat(out, ignore_index=True)


def test_going_after_somebody_lost():
    from aqbots.steps import advance as ad
    starts = np.array([[0.0, 400, 0], [1000.0, 400, 0]])
    for chases in (True, False):
        x = ad.moments(meeting(chases), starts, {"p0002": 2.0, "p0003": 0.0})
        f, p = (x[(x.kind == k) & (x.player == "p0001")] for k in ("follow", "push"))
        assert len(f) == len(p) == 1 and f.forward.item() == p.forward.item() == chases      # one round: the first one of a match doesn't count
        assert abs(f.t.item() - 6) < .01 and f.far.item() == 1000 and (f.own_start.item(), f.their_start.item(), f.mates_level.item()) == (0, 1, 1)
        q = x[(x.kind == "quiet") & (x.player == "p0001")]
        assert q.forward.any() == chases and q.t.min() >= 3 and not q.t.between(4.9, 7.8).any()
    assert ad.moments(meeting(True).head(300), starts, {}).empty


def test_one_number_for_going_forward():
    from aqbots.steps import advance as ad
    rng, rows = np.random.default_rng(0), []
    for p in range(12):
        for g in range(60 if p else 10):
            for m in ("push", "quiet"):
                rows.append((m, f"p{p:04d}", f"g{g}", 10.0, 5.0, 10 * (p - 6) / 50 + rng.normal(0, .5)))
    z = ad.drive(pd.DataFrame(rows, columns=["measure", "player", "game", "n", "forward", "more"]), say=lambda x: None)
    assert "p0000" not in z and z.is_monotonic_increasing and abs(z.mean()) < .01 and .9 < z.std() <= 1
    assert ad.lines(z, ["p0011", "p0000", "p0050"], ["# x", "p0011 0.1 0.7", "p0050 0.2 0.3"]) == [f"p0011 {z['p0011']:.3f} 0.700", "p0050 0.200 0.300"]


def test_every_command_leads_somewhere(monkeypatch):
    from aqbots import cli
    asked, words = [], {"fetch-data": ["a"]} | dict(play=["--run", "a"], compare=["a"], check=["a"], demos=["--map", "a", "--month", "b"])
    names = [n for n in dir(cli) if n.startswith("cmd_")]
    for n in names:
        monkeypatch.setattr(cli, n, lambda a, cfg, n=n: asked.append(n))
    commands = ["fight-habits", "tables", "maps", "train", "game", "host", "read", *words]
    for c in commands:
        monkeypatch.setattr("sys.argv", ["aqbots", c, *words.get(c, [])])
        assert cli.main() == 0
    assert len(set(asked)) == len(commands) == len(names)


def test_a_class_nobody_showed_is_never_drawn():
    pytest.importorskip("sklearn")
    from aqbots.steps.move_model import logistic
    c, y = np.arange(60).reshape(-1, 1) % 3, np.arange(60) % 3 * 2      # classes 0, 2, 4 of 6
    w, b = logistic(c, 3, y, 6)
    assert w.shape == (6, 3) and set(np.flatnonzero(b == -30)) == {1, 3, 5} and all(np.argmax(w[:, k] + b) == 2 * k for k in range(3))


def test_a_network_starts_from_zones_alone(tmp_path):
    pytest.importorskip("scipy")
    import json
    from aqbots.privacy import binary
    from aqbots.steps import map_state as ms
    from aqbots.steps.map_files import with_zones
    f = tmp_path / "wfall.zones"
    f.write_text(json.dumps(dict(map="wfall", runs=[[2048, 2048, 2040, 2047, 0], [2048, 2048, 2048, 2055, 1]], middles=[[-100, 0, 0], [100, 0, 0]], starts=[[0, 0, 0]])))
    m = with_zones(ms.blank("wfall"), f)
    k = ms.Map(m)
    assert k.zone(np.array([-90.0, 90.0]), np.zeros(2), np.zeros(2)).tolist() == [0, 1]
    assert len(m["ids"]) == len(set(m["ids"].tolist())) == 148 and all(0 <= i < binary.INPUTS and not binary.USABLE <= i < binary.V2 for i in m["ids"]) and m["moves"].shape == (ms.MOVES, 2)
