"""small tests must not look like results, and small files must not hide names"""
import struct
import zlib
from pathlib import Path

import pandas as pd
import pyarrow as pa
import pyarrow.parquet as pq
import pytest

from aqbots.privacy import binary
from aqbots.test import compare


def tables(pairs, stuck=1):
    m, b = [], []
    for p in range(pairs):
        for line in "AB":
            m.append(dict(match=f"{line}{p}", mode="mirror", line=line, pair=f"{p}|wfall", map="wfall", node="n1", counts=True, speed=1.0, rounds=9, why=""))
            b.append(dict(match=f"{line}{p}", player="p0001", new=line == "B", alive_min=30.0, stuck=stuck if line == "A" else 0, botfall=0, fall=0))
    return pd.DataFrame(m), pd.DataFrame(b)


@pytest.mark.parametrize("pairs, stuck, want", [(4, 9, "TOO FEW"), (40, 0, "TOO FEW"), (40, 1, "PASS")])
def test_no_verdict_from_few(pairs, stuck, want):
    assert compare.mirror(*tables(pairs, stuck))[0]["verdict"] == want


def test_few_pairs_a_map_still_get_a_width():
    m, b = tables(8)
    m["map"] = m.pair
    b.loc[b.new, "stuck"] = [0, 1, 2, 3, 0, 1, 2, 3]
    r = compare.mirror(m, b)[0]
    assert r["hi"] - r["lo"] > 0.5


@pytest.mark.parametrize("roster, cfg, want", [
    ("p0001 p0001 0.25" + " 0.1" * 16 + "\n", "bot_nade 0\n", 0), ("p0001 Somebody 0.25" + " 0.1" * 16 + "\n", "", 1), ("p0001 p0001 0.27" + " 0.1" * 16 + "\n", "", 1),
    ("p0001 p0001 0.25" + " 0.1" * 16 + "\n", "bot_x p0001\n", 1),
    ("p0001 p0001 0.25" + " 0.1" * 16 + "\n", "bot_laddertop_maps rooftops,urban2\n", 0), ("p0001 p0001 0.25" + " 0.1" * 16 + "\n", "bot_laddertop_maps somebody\n", 1),
    ("p0001 p0001 0.25" + " 0.1" * 16 + "\n", "bot_steady_off_maps ff,rok\n", 0), ("p0001 p0001 0.25" + " 0.1" * 16 + "\n", "bot_steady_off_maps ff,somebody\n", 1)])
def test_a_bots_folder_names_nobody(tmp_path, roster, cfg, want):
    from aqbots.privacy.check import check
    (tmp_path / "settings").mkdir()
    (tmp_path / "roster.txt").write_text(roster)
    (tmp_path / "settings" / "5.6.cfg").write_text(cfg)
    assert len(check(tmp_path)["problems"]) == want


@pytest.mark.parametrize("line", ["bot_zorg 1", "bot_adv_file @tables/5.6/ed.tsv", "bot_adv_file @tables/../../names.txt"])
def test_settings_must_exist_in_the_game(tmp_path, line):
    from aqbots.privacy.check import check
    (tmp_path / "settings").mkdir()
    (tmp_path / "settings" / "1.0.cfg").write_text(line + "\n")
    assert "no setting" in check(tmp_path)["problems"][0]


def nav(text=b"", tail=b""):
    d = struct.pack("<H", 1) + struct.pack("<i3fBhiB", 0, 1.0, 2.0, 3.0, 1, 0, 1, 0) + text
    z = zlib.compress(d)
    return b"\x02" + struct.pack("<ii", len(d), len(z)) + z + tail


def test_nothing_hides_in_a_navigation_file():
    assert binary.problem(".nav", nav()) == ""
    assert binary.problem(".nav", nav(text=b"ed"))
    assert binary.problem(".nav", nav(tail=b"ed"))
    assert binary.problem(".bm", b"AQBM" + b"Zorgblatt" * 40)


def test_an_id_column_holds_only_ids(tmp_path):
    from aqbots.privacy.check import check_bot_file
    for row, bad in (("p p0002 band 0.1 0.3", 0), ("p max band 0.1 0.3", 1), ("p 1234 band 0.1 0.3", 1)):
        f = tmp_path / "band.tsv"
        f.write_text("p p0001 band 0.2 0.3\n" + row + "\n")
        assert bool(check_bot_file(f, "tables/5.6/band.tsv")) == bool(bad), row


def test_a_note_about_one_id_is_refused(tmp_path):
    from aqbots.privacy.check import check_bot_file
    f = tmp_path / "x.txt"
    for text, rel, bad in (("p p0001 band 0.2 0.3\n", "tables/5.6/band.tsv", 0), ("# drop <spawn spot x y z> 1234\np p0001 band 0.2 0.3\n", "tables/5.6/band.tsv", 1), ("# name: max\np p0001 band 0.2 0.3\n", "tables/5.6/band.tsv", 1), ("# p0001 max\np p0001 band 0.2 0.3\n", "tables/5.6/band.tsv", 1),
                           ("p p0001 band 0.2 0.3 # p0001 max\n", "tables/5.6/band.tsv", 1), ("p0001 0 1\nmax 0 1\n", "tables/5.6/adv.tsv", 1),
                           ("p0001 0 1\n1234 0 1 5\n", "tables/5.6/adv.tsv", 1), ("p0001 max 0 1\n", "tables/5.6/adv.tsv", 1), ("p0001 0 1\n", "tables/5.6/adv.tsv", 0),
                           ("p0001 0 1\ndrop 0 1\n", "tables/5.6/adv.tsv", 1), ("p0001 0 1 fast\n", "tables/5.6/adv.tsv", 1), ("p0001 0 1 1234\n", "tables/5.6/adv.tsv", 1),
                           ("p0001 0 p0002\n", "tables/5.6/adv.tsv", 1), ("p0001 0 192.0.2.7\n", "tables/5.6/adv.tsv", 1),
                           ("p0001 urban2 1:0.7\n", "zones.txt", 0), ("p0001 urban2 1:0.7\nmax urban2 1:0.9\n", "zones.txt", 1)):
        f.write_text(text)
        assert bool(check_bot_file(f, rel)) == bool(bad), text


def test_tables_with_hidden_texts(tmp_path):
    from aqbots.privacy.check import check_parquet
    ok, name = pa.array(["p0001"]), pa.array(["ed"])
    f = tmp_path / "players.parquet"
    pq.write_table(pa.Table.from_arrays([ok, name], names=["player", "player"]), f)
    assert check_parquet(f, "players.parquet")
    pq.write_table(pa.table({"player": pa.DictionaryArray.from_arrays(pa.array([0]), pa.array(["p0001", "ed"]))}), f, store_schema=False)
    assert check_parquet(f, "players.parquet")
    pq.write_table(pa.table({"player": ok}), f)
    assert not check_parquet(f, "players.parquet")


def test_a_map_of_another_version_is_named(tmp_path):
    from aqbots.test import game
    for m in ("wfall", "tiny"):
        (tmp_path / "action" / "maps").mkdir(parents=True, exist_ok=True)
        (tmp_path / "action" / "maps" / f"{m}.bsp").write_text("x")
    assert game.have(tmp_path) == game.other_version(tmp_path) == ["tiny", "wfall"]
    assert len((Path(game.__file__).parent / "map_files.txt").read_text().splitlines()) == len(game.MAPS) == 87
