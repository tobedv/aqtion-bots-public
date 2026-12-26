import numpy as np
import pandas as pd
import pytest

from aqbots.demo import fetch, frames, read


def recording():
    """two against one for 6 s from the start signal on; walker runs 200 units a second, the bot is written down as bots are"""
    rows, names = [], ["walker one", "stander", "a|bot"]
    for f in range(0, 101):
        t = f / 10 - 4
        for c, n in enumerate(names):
            bot, dead = c == 2, c == 1 and f >= 60
            rows.append(dict(frame=f, t=f / 10, round=1, round_t=round(t, 1), client=c, name=n, team=1 + (c == 2), pm_type=2 if dead or bot and t < 0 else 0, x=20.0 * f if c == 0 else 1000 * (c == 2), y=0, z=0,
                             pitch=5, yaw=0 if c < 2 else 180, health=-1 if bot else 100, fov=90, ducked=0, items="" if bot else 0, ammo="", gun="m4", weaponstate="ready"))
    ev = [(50, "fire", 0, "walker one|m4"), (50, "hit", 0, "walker one|a|bot|chest|m4"), (51, "dmg", 2, "a|bot|30|walker one"), (60, "kill", -1, "stander|a|bot|0,0,0|0,0,0|m4"), (70, "chat", 0, "walker one: hi")]
    return pd.DataFrame(rows).astype(str), pd.DataFrame([dict(frame=f, t=f / 10, round=1, kind=k, client=c, text=x, round_t=f / 10 - 4) for f, k, c, x in ev]).astype(str)


def test_from_a_recording_to_frames():
    p, e = recording()
    sight = pd.DataFrame([(45, 0, 2, 3), (55, 0, 2, 0)], columns=["frame", "a", "b", "bits"])
    d = frames.table(p, e, sight, "2022-05-01_2000_x_wizs")
    me, bot, dead = (d[d.client == c].set_index("frame") for c in (0, 2, 1))
    assert len(me) == len(bot) == 101 and len(dead) == 60      # a bot counts before the signal, a dead player doesn't
    assert np.allclose(me.speed, 200) and (bot.pitch == 15).all() and (me.pitch == 5).all()
    assert me.enemy_vis_n.sum() == 10 and me.vis_enemy_d[45] == 100 and me.since_vis[60] == pytest.approx(.6) and np.isnan(me.since_vis[44])
    assert bot.seen_by_n[45] == 1 and bot.enemy_vis_n.sum() == 0
    assert (me.fired[50], me.hits[50], bot.dmg_in[51]) == (1, 1, 0)      # a name with | in it: damage goes by the client's own row, the number can't be read
    assert dead.dies[59] == 1 and me.mates_alive[59] == 1 and me.mates_alive[60] == 0
    assert frames.table(p, e, None, "g").enemy_vis_n.isna().all()


def test_a_newcomer_has_ids_of_their_own(tmp_path):
    p, e = recording()
    ids = read.own_ids(tmp_path, set(p.name))
    again = read.own_ids(tmp_path, {"stander", "somebody new"})
    assert again.key == ids.key and all(again.by_name[n] == v for n, v in ids.by_name.items()) and len(set(again.by_name.values())) == 4
    assert all(len(v) == 6 for v in again.by_name.values())      # p and five digits
    assert (tmp_path / "ids.key").stat().st_mode & 0o77 == (tmp_path / "players.tsv").stat().st_mode & 0o77 == 0
    d, known = read.anonymise.frames(frames.table(p, e, None, "x"), ids, ids.game("x"))
    t = read.typed("frames", d).to_pandas()
    assert set(t.player) == set(ids.by_name.values()) and t.enemy_vis_n.isna().all() and t.game.iloc[0] != "x"
    ev = read.typed("events", read.anonymise.events(e, known, ids.game("x"))).to_pandas()
    assert list(ev.kind) == ["fire", "hit", "dmg", "kill"] and "walker" not in ev.to_csv()


def test_the_archive_is_asked_politely(tmp_path, monkeypatch):
    asked = []
    page = '<r xmlns="u"><IsTruncated>false</IsTruncated>' + "".join(f"<Contents><Key>demos/x/2022-05-0{i}_2000_a_b_{m}.mvd2.gz</Key></Contents>" for i, m in ((1, "wizs"), (2, "wfall"), (3, "WIZS_12345"), (4, "wizs"))) + "</r>"
    monkeypatch.setattr(fetch, "get", lambda url: asked.append(url) or (page.encode() if "list-type" in url else b"demo"))
    monkeypatch.setattr(fetch.time, "sleep", lambda s: asked.append(s))
    assert fetch.fetch("wizs", "2022-05", 2, tmp_path, say=lambda x: None) == 2
    assert "05.May" in asked[0] and asked.count(fetch.PAUSE) == 2 and len(list(tmp_path.glob("*.mvd2.gz"))) == 2
    assert fetch.fetch("wizs", "2022-05", 2, tmp_path, say=lambda x: None) == 0
    for wrong in (("wizs", "2022-05", 21), ("wizs", "May", 1), ("tokyo", "2022-05", 1)):
        with pytest.raises(ValueError):
            fetch.fetch(*wrong, tmp_path)
