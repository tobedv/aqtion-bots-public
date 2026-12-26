"""the table steps on small made-up matches where the right answer can be counted by hand"""
import numpy as np
import pandas as pd
import pytest

from aqbots.steps import aim, bandages, habits, looks, personal, pistol, places, pushes, reloads, routes, shot_tails, tables, turn_bursts, view


def frames(game="g1", fired=(), kills=(), sees=(), player="p0001", x=0.0, n=400):
    """round 0 is left out by the step; round 1 has n frames"""
    d = pd.DataFrame(dict(game=game, round=np.repeat([0, 1], n), frame=np.arange(2 * n), round_t=np.tile(np.arange(n) / 10, 2), client=3, player=player,
                          team=1, health=100, yaw=0.0, pitch=0.0, fov=90.0, vis_enemy_off=0.0, vis_enemy_d=400.0, seen_by_n=0, ammo=20, weaponstate="ready", since_vis=99.0, speed=0.0, vx=0.0, vy=0.0, vz=0.0, fired=0, ducked=0, dmg_in=0, mates_alive=4, enemies_alive=5, gun="m4", kills=0, enemy_vis_n=0, x=x, y=0.0, z=0.0))
    for c, at in (("fired", fired), ("kills", kills), ("enemy_vis_n", sees)):
        d.loc[[n + i for i in at], c] = 1
    return d


def test_a_run_goes_on_past_the_kill():
    r = shot_tails.runs(frames(fired=[50, 51, 53, 54, 55], kills=[51], sees=[50, 51]))
    assert r.drop(columns="player").to_dict("records") == [dict(kills=1, kill_tail=3, kill_gap=4, seen=True, loss_tail=3, sees_after=0)]


def test_two_empty_frames_end_a_run_and_the_first_round_is_left_out():
    d = frames(fired=[50, 51, 54, 55])
    d.loc[[60, 61], "fired"] = 1
    assert len(shot_tails.runs(d)) == 2


def test_an_average_player_gets_the_average():
    one = pd.DataFrame(dict(kills=[1, 1, 0, 0], kill_tail=[0, 4, 0, 0], kill_gap=[0, 5, 0, 0], seen=[True] * 4, loss_tail=[0, 0, 0, 2], sees_after=[0] * 4))
    r = pd.concat([one.assign(player=p) for p in ("p0001", "p0002") for _ in range(10)])
    k, s = shot_tails.ktail(r, ["p0001"]), shot_tails.ltail(r, ["p0001"])
    assert k.share.item() == pytest.approx(0.5) and k["mean"].item() == pytest.approx(3.5 * shot_tails.KILL_LONGER)
    assert s.share.item() == pytest.approx(0.5) and s["mean"].item() == pytest.approx(2 * shot_tails.LOSS_LONGER)


def test_place_is_higher_where_a_player_stands_more():
    c = pd.concat([places.cells(frames(f"g{g}", player=f"p000{p}", x=600.0 if p == 1 and g % 2 else 0.0)) for p in range(1, 7) for g in range(4)])
    rows = {x.split()[0]: dict(y.split(":") for y in x.split()[2:]) for x in places.place(places.some(c), "urban2")}
    there = str((66 * 128 + 64) * 128 + 64)
    assert float(rows["p0001"][there]) > 0 > float(rows["p0002"][there])


def test_a_burst_counts_only_while_firing_at_somebody():
    d = frames(fired=[50], sees=range(45, 70))
    d.loc[400 + 52:, "yaw"] = 20.0      # one frame of turning, two frames after the shot, from 10 degrees off
    d.loc[400 + 51, "vis_enemy_off"] = -10.0
    d.loc[400 + 66:, "yaw"] = 50.0      # again, but the shot is more than a second ago
    x = turn_bursts.counts(d).iloc[0]
    assert (x.bursts, x.one, x.off5, x.off15) == (1, 1, 1, 0) and x.minutes == pytest.approx(11 / 600)


def test_pauses_need_the_pistol_in_hand_and_an_enemy_in_sight():
    d = frames(fired=[10, 13, 20, 30, 36], sees=[13, 20, 36]).assign(gun="blast")
    d.loc[400 + 33, "gun"] = "m4"
    assert pistol.pauses(d)[["pauses", "long"]].to_numpy().tolist() == [[2, 1]]


def test_a_player_without_pauses_of_their_own_gets_no_row():
    c = pd.DataFrame(dict(player=["p0001"], pauses=[30], long=[30]))
    assert pistol.weap(c, ["p0001", "p0002"], ["* pis 0.5 0.1", "* snr 0.1", "p0009 pis 0.3"]) == ["* pis 0.5 0.1", "* snr 0.1", "p0001 pis 0.7500"]


def test_the_hand_is_read_from_the_third_frame_of_a_sighting():
    d = frames(sees=range(20, 30))
    d.loc[20:30, "enemy_vis_n"] = 1      # a match's first round does not count
    d.loc[400 + 20:, "vis_enemy_off"] = -10.0
    d.loc[400 + 21:, ["yaw", "vis_enemy_off"]] = [8.0, -2.0]      # the first turn covers 80 % of the way
    d.loc[400 + 25:, "yaw"] = 8.3
    d.loc[400 + 26:, "yaw"] = 8.6
    x = aim.turns(d).set_index("weapon").loc[0]
    assert x[aim.SIDE].tolist() == [6, 0, 2, 0, 0, 0, 0] and x[aim.UP].tolist() == [8, 0, 0, 0, 0, 0, 0]
    assert (x.pairs, x.same) == (1, 1) and x[aim.FIRST].tolist() == [0, 0, 0, 1, 0, 0, 0, 0]


def test_looks_count_flicks_that_swing_back_and_how_long_a_look_lasts():
    d = frames(n=100)
    d = d[d["round"] == 1].reset_index(drop=True)
    d.loc[10:29, ["speed", "vx"]] = [200.0, 200.0]      # runs along x for two seconds
    d.loc[20:, "yaw"] = 30.0      # looks away halfway: one flick
    d.loc[21:, "yaw"] = 25.0      # and swings back by 5 of its 30 degrees
    d.loc[60:, "since_vis"] = 1.0
    x = looks.looks(d).iloc[0]
    assert (x.flicks_calm, x.back_calm, x.flicks_after, x.bursts_calm) == (1, 1, 0, 1)
    assert (x.running, x.on_way) == (20, 10) and x[looks.ALONG].tolist() == x[looks.AWAY].tolist() == [0, 0, 0, 0, 0, 1, 0, 0, 0, 0]
    assert x[looks.OFF[0]] == 10 and x.minutes_after == pytest.approx(40 / 600)


def life(**changes):
    d = frames(n=60)
    d = d[d["round"] == 1].reset_index(drop=True)
    for k, (rows, v) in changes.items():
        d.loc[rows, k] = v
    v = {c: d[c].to_numpy(float) for c in ("x", "y", "health", "ammo", "vis_enemy_d", "kills")}
    v |= dict(gun=d.gun.to_numpy(object), weaponstate=d.weaponstate.to_numpy(object), seen=d.seen_by_n.to_numpy() > 0, sees=d.enemy_vis_n.to_numpy() > 0, fired=d.fired.to_numpy() > 0)
    c = {k: np.zeros(s, int) for k, s in personal.SIZES.items()}
    personal.one_life(c, v)
    return c


def test_bursts_first_shot_and_what_follows_a_lost_enemy():
    c = life(enemy_vis_n=(range(20, 26), 1), fired=([23, 24, 26, 27], 1))
    assert c["burst"][0].tolist() == [0, 0, 0, 1, 0, 0, 0, 0, 0] and c["burst"].sum() == 1      # four shots, one gap of a frame
    assert c["sight"][0, 3] == 1 and c["trail"][2] == 1 and c["shots"].tolist() == [2, 2, 0, 0]


def test_leaving_a_fight_reloading_and_bandaging():
    c = life(seen_by_n=([*range(10, 15), *range(20, 22)], 1), fired=([12], 1), x=(range(17, 60), 70.0), weaponstate=(range(30, 50), "dropping"), health=(range(25, 60), 60))
    assert c["leave"][5] == 1 and c["dwell"][5] == 1 and c["repeek"][2] == 1
    assert c["bd_line"].tolist() == [1, 0] and c["bd_delay"][1] == 1
    c = life(weaponstate=(range(30, 40), "reloading"), ammo=(range(20, 30), 7))
    assert c["rl_line"].tolist() == [1, 0] and c["rl_left"][0, 7] == 1


def test_only_full_matches_count_for_pers_and_a_missing_push_line_is_neutral():
    assert len(personal.timing(frames())) == 0
    rng = np.random.default_rng(1)
    c = pd.DataFrame(rng.integers(1, 50, (6, len(personal.COUNTS))), columns=personal.COUNTS).assign(alive0=40000)
    c.insert(0, "player", [f"p000{i}" for i in range(6)])
    group = dict(p0000="low", p0001="low", p0002="high", p0003="high")
    rows = personal.pers(c, ["p0000", "p0003", "p0005"], group, {"p0003": "p0003 push 1 2 1 1 1 1"})
    assert "p0000 push 1 1 1 1 1 1" in rows and "p0003 push 1 2 1 1 1 1" in rows and len(rows) == 3 * 23
    for x in rows:
        v = [float(y) for y in x.split()[2:]]
        assert np.isfinite(v).all() and (x.split()[1] not in ("gap", "leave", "burst0") or v == sorted(v) and v[-1] == 1)


def test_sidesteps_turning_round_and_rifle_reloads():
    d = frames(n=60, sees=range(10, 40), fired=[10, 20, 30]).assign(gun="sniper", ammo=6)
    d.loc[60 + np.arange(10, 40), "speed"] = 200.0
    d.loc[60 + np.arange(10, 40), "vy"] = np.repeat([200.0, -200.0, 200.0], 10)      # looks along x: left, right, left
    d.loc[60 + np.arange(45, 50), "weaponstate"], d.loc[60 + 44, "ammo"] = "reloading", 2
    d.loc[60 + np.arange(50, 55), "fov"] = 10.0
    x = habits.habits(d).iloc[0]
    assert (x.fire_side, x.fire_legs, x.fire_turned, x.left2, x.zoomed, x.deep) == (30, 3, 2, 1, 5, 5)


def test_an_m4_reload_belongs_to_the_moment_before_it():
    d = frames(n=60, sees=range(0, 11)).assign(ammo=4)
    d.loc[60 + np.arange(11, 20), "weaponstate"] = d.loc[60 + np.arange(30, 40), "weaponstate"] = d.loc[60 + np.arange(50, 55), "weaponstate"] = "reloading"
    d.loc[60 + 29, "since_vis"], d.loc[60 + 29, "ammo"] = 0.5, 9
    x = reloads.reloads(d).iloc[0]
    assert x.seen4 == 1 and x.lost7 == 1 and x[reloads.COUNTS].sum() == 2      # the third was long after


def test_somebody_new_gets_lines_the_game_reads_and_that_change_nothing_else():
    c = pd.DataFrame([[5] * 20, [1] * 20], columns=reloads.COUNTS).assign(player=["p0001", "p0002"])
    rows = reloads.cx(c, ["p0001", "p0002"], ["p0001 glance 1 2 0 0 0 0 0 0 0 0", "p0001 fast 1.5"])
    assert [x.split()[:2] for x in rows] == [["p0001", "glance"], ["p0001", "reload"], ["p0001", "fast"], ["p0002", "glance"], ["p0002", "reload"]]
    assert rows[3].split()[2:4] == ["0", "0"]


def test_the_view_counts_rests_turns_and_the_players_own_height():
    d = frames(n=400).assign(pitch=5.0, speed=200.0)
    d.loc[400 + np.arange(100, 400), "yaw"] = 30.0      # one flick of 30 degrees, done in one frame
    d.loc[400 + np.arange(101, 400), "yaw"] = 25.0      # and back by 5
    x = view.view(d).iloc[0]
    assert (x.games, x.run_flicks, x.run_mid, x.run_mid_one, x.run_over, x.run_bursts, x.flick_sum) == (1, 1, 1, 1, 1, 1, 30)
    assert x.run_n == 397 and x.run_y0 == x.run_still == 395 and x[[f"run_at{i}" for i in range(42)]].to_numpy().argmax() == 23


def test_two_equal_players_get_the_same_view_row_and_new_ones_the_bots_moves():
    rng = np.random.default_rng(2)
    c = pd.DataFrame(np.tile(rng.integers(5, 90, len(view.COUNTS)), (2, 1)), columns=view.COUNTS).assign(games=50, player=["p0001", "p0002"])
    rows = view.cv(c, ["p0001", "p0002"], {"p0001": "mid"}, ["# a comment", "_bot 1 2", "p0001 " + " ".join(["0.5"] * 53 + ["1.7", "0.9"] + ["0"] * 3)])
    a, b = (x.split()[1:] for x in rows[1:])
    assert rows[0] == "_bot 1 2" and len(a) == 58 and a[:53] == b[:53] and a[53:55] == ["1.7000", "0.9000"] and b[53:55] == ["1.0000", "1.0000"]


def teams(n=400, **more):
    """five against five for two rounds, side 1 starts at x 0, side 2 at x 2000, everybody stands still"""
    d = pd.concat([frames(player=f"p000{j}", n=n).assign(client=j, team=1 + j // 5, x=2000.0 * (j // 5), dies=0, hits=0) for j in range(10)], ignore_index=True)
    d.loc[0, "hits"] = 1
    return d.assign(**more)


def rounds(n=400, *more):
    e = [(r, r * n + a, k, -1, None, np.nan) for r in (0, 1) for k, a in (("round_start", 0), ("round_action", 0), ("round_end", n))]
    return pd.DataFrame([*e, *more], columns=["round", "frame", "kind", "client", "other", "amount"])


def test_leaving_a_hold_towards_the_enemy_is_a_push():
    d = teams()
    me = (d.client == 0) & (d["round"] == 1)
    d.loc[me, "x"] = np.interp(np.arange(400), [100, 120, 400], [0, 400, 400])      # 400 units closer from frame 100 to 120
    x = pushes.pushes(d, rounds()).set_index("player")
    push = x[[c for c in pushes.COUNTS if c.startswith("push")]].sum(axis=1)
    assert push["p0000"] == 1 and push.drop("p0000").sum() == 0
    assert x.loc["p0001", [c for c in pushes.COUNTS if c.startswith("hold")]].sum() == 330 + 341      # three seconds after the first frame or two after the start, until four before the end
    assert pushes.pushes(d, rounds(400, (1, 410, "round_start", -1, None, np.nan))).set_index("player").loc["p0001", pushes.COUNTS].sum() == 331


def test_a_hold_after_a_mates_death_or_a_hit_counts_apart():
    d = teams()
    d = d[~((d.client == 1) & (d.frame > 500))]
    x = pushes.pushes(d, rounds(400, (1, 600, "dmg", 0, "p0007", 20))).set_index("player")
    mate, hit = ([c for c in pushes.COUNTS if c.startswith("hold") and c[5:-1] == r] for r in ("mate", "hit"))
    assert x.loc["p0000", mate].sum() == x.loc["p0002", mate].sum() == 31 and x.loc["p0006", mate].sum() == 0
    assert x.loc["p0000", hit].sum() == 31 and x.loc["p0002", hit].sum() == 0


def test_everybody_alike_pushes_at_one():
    c = pd.DataFrame(20, index=range(3), columns=pushes.COUNTS).assign(player=["p0001", "p0002", "p0003"])
    assert pushes.push_lines(c, ["p0002", "p0009"]) == {"p0002": "p0002 push 1 1 1 1 1 1"}
    assert [x.split()[:2] for x in pushes.react(c, ["p0001", "p0009"])] == [["p0001", "1.000"]]


def test_bandages_standing_and_running():
    d = teams()
    d = pd.concat([d, d[d["round"] == 1].assign(round=2, frame=lambda q: q.frame + 400)], ignore_index=True)      # the last round is left out
    for j, speed in ((0, 0.0), (1, 30.0), (2, 0.0)):
        me = (d.client == j) & (d["round"] == 1)
        d.loc[me, "x"] = np.arange(400) * speed
        d.loc[me & d.frame.between(500, 519 if j < 2 else 510), "weaponstate"] = "dropping"
    x = bandages.bandages(d).set_index("player")
    assert x.loc["p0000"].tolist() == [1, 1, 0] and x.loc["p0001"].tolist() == [1, 0, 1] and "p0002" not in x.index      # p0002: too short
    row = bandages.band(x.reset_index(), ["p0000", "p0001"])
    assert row[0].startswith("p p0000 band 0.") and float(row[0].split()[3]) > float(row[1].split()[3])


def test_a_round_belongs_to_the_nearest_lane(tmp_path):
    ways = [" ".join(f"{40 * k * (t + 3)} {500 * j} 0" for t in routes.SECONDS) for j, k in enumerate((1, 0))]
    (tmp_path / "a.lanes").write_text("AQLANES 2\nmap a\nspots 1\nspot 0 0 0 2 9\n" + "".join(f"lane 0.5 0 0 12 {w}\n" for w in ways))
    d = pd.concat([frames(n=130, player=f"p000{j}").assign(client=j, round_t=np.tile(np.arange(130) / 10 - 4, 2)) for j in range(3)], ignore_index=True)
    d["x"] = np.where((d.client == 0) & (d["round"] == 1), 40 * np.maximum(d.round_t + 3, 0), 0.0)
    d.loc[d.client == 2, "y"] = np.where(d.round_t[d.client == 2] < 0, 0.0, 500.0)
    x = routes.rounds(d, routes.read_lanes(tmp_path / "a.lanes"))
    assert x.set_index(["player", "lane"]).rounds.to_dict() == {("p0000", 0): 2, ("p0001", 0): 2, ("p0002", 1): 2}
    assert routes.route(x, ["p0002"]) == ["p0002 0 1 2"]
    (tmp_path / "old.lanes").write_text((tmp_path / "a.lanes").read_text().replace("AQLANES 2", "AQLANES 1").replace("0.5 0 0 12", "0.5 12"))
    assert routes.rounds(d, routes.read_lanes(tmp_path / "old.lanes")).equals(x)
    assert routes.rounds(d.assign(x=d.x + 1000), routes.read_lanes(tmp_path / "a.lanes")).empty      # too far from the spot


def test_how_a_player_travels_alone():
    d = frames(n=800, sees=range(700, 800)).assign(round_t=np.tile(np.arange(800) / 10, 2), speed=255.0, vx=0.0, vy=255.0)      # looks along x, runs along y
    x = routes.travels(d)
    assert routes.travel(x, ["p0001", "p0002"]) == ["p0001 255 1.0000 0.0000 1500"]


def test_the_command_reads_a_folder_and_writes_listed_rows(tmp_path):
    from aqbots.privacy.check import row_ok
    (tmp_path / "frames").mkdir()
    ids = [f"g{i:012x}" for i in range(40)]
    d = pd.concat([frames(g, fired=[50, 51, 60, 61, 62, 63], kills=[50, 61], sees=[50, 60], player=p, x=300.0 * k) for g in ids for k, p in enumerate(f"p000{j}" for j in range(1, 7))])
    d["client"] = d.player.str[-1].astype(int)
    d.to_parquet(tmp_path / "frames" / "urban2.parquet")
    pd.DataFrame(dict(game=ids, map="urban2", month="2025-01")).to_parquet(tmp_path / "games.parquet")
    (tmp_path / "roster.txt").write_text("".join(f"p000{j} p000{j} 0.5\n" for j in range(1, 8)))
    tables.make(["ktail", "place"], tmp_path, tmp_path, tmp_path / "out", say=lambda *a, **k: None)
    for name in ("ktail", "place"):
        rows = (tmp_path / "out" / tables.FILES[name]).read_text().splitlines()
        assert {x.split()[0] for x in rows} == {f"p000{j}" for j in range(1, 7)} and all(row_ok(x, tmp_path / tables.FILES[name]) for x in rows)


def test_without_strength_everybody_counts_as_mid(tmp_path):
    (tmp_path / "frames").mkdir()
    ids = [f"g{i:012x}" for i in range(40)]
    d = pd.concat([frames(g, fired=[50, 51, 60, 61, 62, 63], kills=[50, 61], sees=[50, 60], player=f"p000{j}", x=300.0 * j) for g in ids for j in range(1, 7)])
    d["client"] = d.player.str[-1].astype(int)
    d.to_parquet(tmp_path / "frames" / "urban2.parquet")
    pd.DataFrame(dict(game=ids, map="urban2", month="2025-01")).to_parquet(tmp_path / "games.parquet")
    pd.DataFrame(dict(player=["p0001"], games=[40])).to_parquet(tmp_path / "players.parquet")
    (tmp_path / "roster.txt").write_text("".join(f"p000{j} p000{j} 0.5\n" for j in range(1, 7)))
    said = []
    tables.make(["ktail", "cv"], tmp_path, None, tmp_path / "out", say=lambda *a, **k: said.append(" ".join(map(str, a))))
    assert (tmp_path / "out" / tables.FILES["ktail"]).exists() and any("everybody counts as mid" in x for x in said)


def test_a_table_with_gaps_is_not_written(tmp_path, monkeypatch):
    (tmp_path / "frames").mkdir()
    frames(fired=[50, 51, 60], kills=[50], sees=[50, 60]).to_parquet(tmp_path / "frames" / "urban2.parquet")
    pd.DataFrame(dict(game=["g000000000001"], map="urban2", month="2025-01")).to_parquet(tmp_path / "games.parquet")
    (tmp_path / "roster.txt").write_text("p0001 p0001 0.5\n")
    monkeypatch.setattr(tables, "OWN_FROM", 1)
    monkeypatch.setattr(tables, "read", lambda *a: ({shot_tails.runs: {"urban2": pd.DataFrame(dict(player=["p0001"]))}}, {"p0001": 50}))
    monkeypatch.setattr(shot_tails, "ktail", lambda c, own: None)
    monkeypatch.setattr(shot_tails, "lines", lambda x: ["p0001 nan 0.5"])
    said = []
    tables.make(["ktail"], tmp_path, tmp_path, tmp_path / "out", say=lambda *a, **k: said.append(a[0]))
    assert not list((tmp_path / "out").iterdir()) and "no file written" in said[-1]


def test_without_a_bots_folder_everybody_with_enough_matches_gets_a_row(tmp_path):
    (tmp_path / "frames").mkdir()
    ids = [f"g{i:012x}" for i in range(3)]
    d = pd.concat([frames(g, fired=[50, 51, 60, 61, 62, 63], kills=[50, 61], sees=[50, 60], player=f"p1000{j}", x=300.0 * j) for g in ids for j in range(1, 7)])
    d["client"] = d.player.str[-1].astype(int)
    d.to_parquet(tmp_path / "frames" / "urban2.parquet")
    pd.DataFrame(dict(game=ids, map="urban2", month="2022-05")).to_parquet(tmp_path / "games.parquet")
    pd.DataFrame(dict(player=[f"p1000{j}" for j in range(1, 7)], games=[3] * 5 + [1])).to_parquet(tmp_path / "players.parquet")
    said = []
    tables.make(["ktail", "weap"], tmp_path, None, tmp_path / "out", say=lambda *a, **k: said.append(a[0]), own_from=3)
    rows = (tmp_path / "out" / tables.FILES["ktail"]).read_text().splitlines()
    assert {x.split()[0] for x in rows} == {f"p1000{j}" for j in range(1, 6)} and "not for the game" in said[0]
    tables.make(["route"], tmp_path, None, tmp_path / "out", say=lambda *a, **k: said.append(a[0]), own_from=3)
    assert "aqbots maps lanes" in said[-1]
