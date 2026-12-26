"""The test bench itself, on invented numbers."""
import gzip
import json
from pathlib import Path

import numpy as np
import pandas as pd
import pytest

from aqbots.test import compare, count, lineups, run, versions


@pytest.fixture
def bots(tmp_path):
    d = tmp_path / "bots"
    (d / "settings").mkdir(parents=True)
    for v, x in (("1.0", "0.1"), ("2.0", "0.9")):
        (d / "tables" / v / "route").mkdir(parents=True)
        (d / "tables" / v / "band.tsv").write_text(f"p p0001 band {x}\np p0002 band {x}\n")
        (d / "tables" / v / "route" / "urban2.lanep").write_text(f"p0001 {x}\n")
        (d / "tables" / v / "route" / "wizs.lanep").write_text("shared 1\n")
        (d / "settings" / f"{v}.cfg").write_text(f"bot_band 7\nbot_band_file @tables/{v}/band.tsv\nbot_route_dir @tables/{v}/route\n")
    (d / "roster.txt").write_text("".join(f"p{i:04d} p{i:04d} {i / 10:.2f} 0.1 0.2\n" for i in range(1, 13)))
    (d / "zones.txt").write_text("p0001 urban2 1:0.7\n")
    return d


def test_a_version_needs_its_files(bots):
    assert versions.load(bots, "2.0")["bot_band"] == "7"
    (bots / "tables/2.0/band.tsv").unlink()
    with pytest.raises(FileNotFoundError):
        versions.load(bots, "2.0")


def test_head_to_head_files_hold_both_versions(bots, tmp_path):
    for v, x in (("1.0", "0.1"), ("2.0", "0.9")):
        (bots / "tables" / v / "route" / "urban.gapj").write_text(f"own 0 p0001 {x}\nend\n\n")
    s = versions.merge(bots, "2.0", "1.0", tmp_path / "both")
    t = open(s["bot_band_file"]).read()
    assert "p p0001 band 0.9" in t and "p p0001o band 0.1" in t
    r = open(s["bot_route_dir"] + "/urban2.lanep").read()
    assert open(s["bot_route_dir"] + "/urban.gapj").read() == "own 0 p0001 0.9\nown 0 p0001o 0.1\nend\n"
    assert "p0001 0.9" in r and "p0001o 0.1" in r
    f = versions.roster_for(bots, ["p0001o", "p0002"], tmp_path / "r.txt")
    assert f.read_text().startswith("p0001o p0001o 0.10") and "p0001o urban2" in open(f"{f}.zones").read()


def test_lineups_are_fair_and_repeatable():
    skill = {f"p{i:04d}": i / 10 for i in range(20)}
    a = lineups.draw(skill, ["urban2", "wizs"], 6, 3)
    assert a == lineups.draw(skill, ["urban2", "wizs"], 6, 3) and len(a) == 12
    used = pd.Series([p for x in a for p in x["t1"] + x["t2"]]).value_counts()
    assert used.max() - used.min() <= 1
    assert all(abs(sum(skill[p] for p in x["t1"]) - sum(skill[p] for p in x["t2"])) < 0.5 for x in a)
    ms = lineups.matches(a, "h2h", versions.OLD)
    assert len(ms) == 24 and all(p.endswith("o") for p in ms[0]["t2"]) and not any(p.endswith("o") for p in ms[0]["t1"])


def write_match(d, console="ok\n==== ShutdownGame\n", want=None, frames=600):
    d.mkdir()
    (d / "match.json").write_text(json.dumps(dict(match="m", pair="0|urban2", map="urban2", line="A", mode="mirror", node="here", ended="ok", t1=["p0001"], t2=["p0002"], want=want or {}, minutes=1)))
    (d / "console.log").write_text(console)
    with gzip.open(d / "x.players.csv.gz", "wt") as f:
        f.write("frame,round,name,team,pm_type,round_t\n" + "".join(f"{i},1,{n},{t},0,1.0\n" for i in range(1, frames + 1) for n, t in (("p0001", 1), ("p0002", 2))))
    with gzip.open(d / "x.events.csv.gz", "wt") as f:
        f.write("kind,text\nkill,p0002|p0001|a|b|m4\nround_win,1\nround_end,\n")
    return d


def test_counts_of_a_match(tmp_path):
    rows, m = count.match(write_match(tmp_path / "m", "p0002 STUCK #3 at [1 2 3]\np0001 plummets to his death\n==== ShutdownGame\n"))
    r = {x["player"]: x for x in rows}
    assert m["counts"], m["why"]
    assert (r["p0001"]["kills"], r["p0001"]["wins"], r["p0001"]["fall"], r["p0002"]["deaths"], r["p0002"]["stuck"]) == (1, 1, 1, 1, 1)
    assert r["p0001"]["alive_min"] == 1


@pytest.mark.parametrize("change,why", [(dict(console="x\n"), "no clean end"), (dict(want={"bot_x": "1"}), "settings not taken"), (dict(frames=300), "too slow")])
def test_a_faulty_match_does_not_count(tmp_path, change, why):
    _, m = count.match(write_match(tmp_path / "m", **change))
    assert not m["counts"] and why in m["why"]


@pytest.mark.parametrize("known, counts", [(True, True), (False, False)])
def test_lanes_a_version_never_had_are_no_fault(tmp_path, known, counts):
    d = write_match(tmp_path / "m", "BOTROUTE: no persona lanes for urban2 (urban2.lanep)\n==== ShutdownGame\n")
    m = json.loads((d / "match.json").read_text()) | {"no_lanes": known}
    (d / "match.json").write_text(json.dumps(m))
    assert count.match(d)[1]["counts"] is counts


def fake(ratio, share, n=300, seed=5):
    r = np.random.default_rng(seed)
    ms, bots = [], []
    for i in range(n):
        for mode, line in (("mirror", "A"), ("mirror", "B"), ("h2h", "B1"), ("h2h", "B2")):
            k = f"{mode}{line}{i}"
            ms.append(dict(match=k, mode=mode, line=line, pair=f"{i}|urban2", map="urban2", node="n1", counts=True, speed=1.0, rounds=10, why=""))
            w = r.binomial(10, share)
            for team in (1, 2):
                new = mode == "h2h" and (team == 1) == (line == "B1")
                for p in range(5):
                    bots.append(dict(match=k, player=f"p{team}{p}", team=team, new=new, rounds=10, wins=w if new else 10 - w, kills=5, deaths=5, alive_min=4.0, stuck=r.poisson(ratio if line == "B" else 1.0), botfall=r.poisson(1.0), fall=r.poisson(1.0)))
    return pd.DataFrame(ms), pd.DataFrame(bots)


def test_the_comparison_sees_what_is_there():
    m, b = fake(1.6, 0.5)
    r = {x["what"]: x["verdict"] for x in compare.mirror(m, b)}
    assert r == {"STUCK": "FAIL", "BOTFALL": "PASS", "fall deaths": "PASS"} and compare.h2h(m, b)["verdict"] == "PASS"
    m, b = fake(1.0, 0.44)
    assert compare.mirror(m, b)[0]["verdict"] == "PASS" and compare.h2h(m, b)["verdict"] == "FAIL"


def test_a_pair_counts_whole_or_not_at_all():
    m, b = fake(1.0, 0.5, 20)
    m.loc[m.match == "mirrorB3", "counts"] = False
    assert compare.mirror(m, b)[0]["pairs"] == 19


def test_a_run_keeps_its_plan(bots, tmp_path):
    a = run.plan(tmp_path / "r", bots, "1.0", "2.0", ["urban2"], 2, 1, ["mirror", "h2h"], None, 8)
    assert len(a) == 8 and [m["pair"] for m in a[:4]] == ["0|urban2"] * 4
    assert a == run.plan(tmp_path / "r", bots, "1.0", "2.0", ["urban2"], 99, 2, ["mirror"], None, 8)
    with pytest.raises(ValueError):
        run.plan(tmp_path / "r", bots, "1.0", "3.0", ["urban2"], 2, 1, ["mirror"], None, 8)


def test_plain_bots_need_no_data(tmp_path):
    ms = run.plan(tmp_path / "r", None, "plain", "plain", ["wfall", "wizs"], 2, 1, ["mirror"], None, 8, ["bot_strafejump=0"])
    assert [m["id"] for m in ms[:2]] == ["mA-0-wfall", "mB-0-wfall"] and len(ms) == 8 and not any(m["t1"] or m["t2"] for m in ms)
    s = run.settings_for(None, tmp_path / "r", "plain", "plain", ["mirror"], ["bot_strafejump=0"])
    assert s == {"A": {}, "B": {"bot_strafejump": "0"}}
    with pytest.raises(ValueError, match="another run"):
        run.plan(tmp_path / "r", None, "plain", "plain", ["wfall", "wizs"], 2, 1, ["mirror"], None, 8, ["bot_strafejump=1"])


@pytest.mark.parametrize("change", ["bot_strafejump", "bot_strafejump=", "bot_zorg=1"])
def test_a_switch_must_exist_in_the_game(change):
    with pytest.raises(ValueError, match="--set"):
        versions.switched({}, [change])


def test_other_versions_need_a_folder():
    with pytest.raises(ValueError, match="--bots"):
        versions.load(None, "1.0")


def test_a_setting_for_the_whole_server_is_named_before_a_head_to_head():
    bots = Path(__file__).parents[1] / "sample" / "bots"
    assert versions.for_all(bots, "1.0", "1.1") == ["bot_strafejump"] and versions.for_all(bots, "1.0", "1.0") == []


def test_a_table_both_versions_share_has_rows_for_both_sides(bots, tmp_path):
    (bots / "tables/common").mkdir()
    (bots / "tables/common/hab.tsv").write_text("p p0001 side 0.5\n")
    (bots / "maps").mkdir()
    (bots / "maps/urban2.bm").write_bytes(b"AQBM\0\xff\xfe")
    for v in ("1.0", "2.0"):
        with open(bots / f"settings/{v}.cfg", "a") as f:
            f.write("bot_hab_file @tables/common/hab.tsv\nbot_model_dir @maps\n")
    s = versions.merge(bots, "2.0", "1.0", tmp_path / "both")
    assert open(s["bot_hab_file"]).read() == "p p0001 side 0.5\np p0001o side 0.5\n" and Path(s["bot_model_dir"]) == bots / "maps"


def test_different_view_networks_cannot_share_a_server(bots, tmp_path):
    for v, w in (("1.0", 0.1), ("2.0", 0.2)):
        (bots / f"tables/{v}/lp.txt").write_text(f"LP1 1\n{w}\np p0001 0\n")
        with open(bots / f"settings/{v}.cfg", "a") as f:
            f.write(f"bot_lp_file @tables/{v}/lp.txt\n")
    with pytest.raises(ValueError, match="different view networks"):
        versions.merge(bots, "2.0", "1.0", tmp_path / "both")
    (bots / "tables/1.0/lp.txt").write_text("LP1 1\n0.2\np p0001 1\n")
    assert "p p0001 0\np p0001o 1\n" in open(versions.merge(bots, "2.0", "1.0", tmp_path / "both")["bot_lp_file"]).read()


def test_files_only_the_older_version_has_are_named(bots):
    with open(bots / "settings/1.0.cfg", "a") as f:
        f.write("bot_hab_file @tables/1.0/band.tsv\n")
    (bots / "tables/1.0/route/mesto.lanep").write_text("p0001 0.1\n")
    assert versions.for_all(bots, "1.0", "2.0") == ["bot_hab_file", "bot_route_dir/mesto.lanep"]
    (bots / "tables/2.0/route/beer.bm").write_bytes(b"AQBM\0")
    (bots / "tables/2.0/route/beer.lanep").write_text("p0001 0.1\n")
    assert versions.for_all(bots, "1.0", "2.0") == ["bot_hab_file", "bot_route_dir/beer.bm", "bot_route_dir/mesto.lanep"]
    (bots / "tables/1.0/band.tsv").write_text("shared 2\n" + (bots / "tables/1.0/band.tsv").read_text())
    assert "bot_band_file" in versions.for_all(bots, "1.0", "2.0")


def test_host_starts_where_the_game_finds_the_map_files(tmp_path, monkeypatch, capsys):
    from aqbots import cli
    from aqbots.test import match
    bots = tmp_path / "bots"
    for d, x in (("settings/9.cfg", "bot_persona 2\n"), ("maps/nav/wfall.nav", "n"), ("maps/human/wfall.hum", "h"), ("zones.txt", ""), ("roster.txt", "".join(f"p{i:04d} p{i:04d} {i / 10} 0 0\n" for i in range(12)))):
        (bots / d).parent.mkdir(parents=True, exist_ok=True)
        (bots / d).write_text(x)
    (tmp_path / "lib").write_text("")
    (tmp_path / "game").mkdir()
    monkeypatch.setattr(match, "engine_files", lambda e: (tmp_path / "server", tmp_path / "lib"))
    monkeypatch.setattr("aqbots.test.game.have", lambda g: ["wfall"])
    seen = {}
    monkeypatch.setattr("subprocess.run", lambda cmd, **k: seen.update(k, cmd=cmd))
    monkeypatch.setattr("sys.argv", ["aqbots", "host", "--map", "wfall", "--bots", str(bots), "--version", "9"])
    monkeypatch.setattr("aqbots.config.load", lambda: dict(out=dict(dir=str(tmp_path / "out")), engine=dict(dir=str(tmp_path), gamedir=str(tmp_path / "game")), data=dict(dir=str(tmp_path)), run=dict(jobs=1)))
    assert cli.main() == 0
    assert (seen["cwd"] / "action/bots/nav/wfall.nav").read_text() == "n" and (seen["cwd"] / "action/bots/human/wfall.hum").read_text() == "h"
    assert "find their own way" not in capsys.readouterr().out
    (bots / "maps/human/wfall.hum").unlink()
    assert cli.main() == 0 and "/maps: human/wfall.hum; without" in capsys.readouterr().out
