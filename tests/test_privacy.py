import gzip
from pathlib import Path

import pandas as pd
import pyarrow as pa
import pyarrow.parquet as pq
import pytest

from aqbots.privacy import anonymise as an
from aqbots.privacy.check import check

NAMES = ["[AB]Planted|One", "PlantedTwo", "planted.three"]      # made up


@pytest.fixture
def ids():
    return an.Ids(b"0" * 32, {NAMES[0]: "p0003", NAMES[1]: "p0002"})


def frames_of(names):
    n = len(names)
    d = pd.DataFrame(dict(game="2020-01-01_PlantedTwo_urban2", split="train", name=names, round=1, frame=range(n), client=range(n), team=1,
                          x=1.0, y=2.0, z=3.0, gun="m4", weaponstate="ready", label="PlantedTwo"))
    return d.assign(name=d.name.astype("category"), gun=d.gun.astype("category"))


def events_of(rows):
    return pd.DataFrame([dict(frame=5, t=.5, round=1, kind=k, client=0, text=t, round_t=.1) for k, t in rows])


@pytest.fixture
def folder(tmp_path, ids):
    f, known = an.frames(frames_of(NAMES), ids, ids.game("2020-01-01_PlantedTwo_urban2"))
    e = an.events(events_of([("fire", NAMES[0] + "|m4"), ("hit", f"{NAMES[0]}|{NAMES[1]}|head|m4"), ("hit", f"|{NAMES[1]}|legs|sniper"),
                             ("kill", f"{NAMES[1]}|{NAMES[0]}|1,2,3|4,5,6|m4"), ("dmg", f"{NAMES[1]}|12|{NAMES[0]}"), ("chat", "PlantedTwo: hi"),
                             ("killtext", "PlantedTwo was shot"), ("connect", "PlantedTwo 1.2.3.4")]), known, f.game[0])
    an.write(f, tmp_path / "pkg/frames/urban2.parquet")
    an.write(e, tmp_path / "pkg/events/urban2.parquet")
    (tmp_path / "names.txt").write_text("\n".join(NAMES))
    return tmp_path


def test_names_become_ids_and_text_is_dropped(folder):
    e = pd.read_parquet(folder / "pkg/events/urban2.parquet")
    assert set(e.kind) == {"fire", "hit", "kill", "dmg"}
    assert e.player.tolist()[:2] == ["p0003", "p0003"] and e.other[1] == "p0002"
    assert e.other[2] == e.other[1] and pd.isna(e.player[2])        # shooter unknown in the recording, victim kept
    r = check(folder / "pkg", folder / "names.txt")
    assert r["clean"], r["problems"]


def test_ids_need_the_key(ids):
    other = an.Ids(b"1" * 32, {})
    assert ids.game("a") != other.game("a") and ids.person("nobody") != other.person("nobody")


def poison(folder, how):
    f = folder / "pkg/frames/urban2.parquet"
    t = pq.read_table(f)
    if how == "value":
        t = t.set_column(t.schema.get_field_index("player"), "player", pa.array(["p0003", "p0001", "PlantedTwo"]))
    elif how == "unused dictionary entry":      # what pandas categories leave behind after a filter
        d = pa.DictionaryArray.from_arrays(pa.array([0, 0, 0], pa.int32()), pa.array(["m4", "PlantedTwo"]))
        t = t.set_column(t.schema.get_field_index("gun"), "gun", d)
    elif how == "column":
        t = t.append_column("PlantedTwo", pa.array([1, 2, 3]))
    elif how == "footer":
        t = t.replace_schema_metadata({"source": "2020-01-01_PlantedTwo_urban2"})
    elif how == "file name":
        f = f.with_name("PlantedTwo.parquet")
    elif how == "table comment":
        (folder / "pkg/tables/5.4").mkdir(parents=True)
        (folder / "pkg/tables/5.4/band.tsv").write_text("# rows of PlantedTwo\np p0003 band 0.1 0.3\n")
    elif how == "gz":
        (folder / "pkg/x.csv.gz").write_bytes(gzip.compress(b"PlantedTwo"))
    pq.write_table(t, f)


@pytest.mark.parametrize("how", ["value", "unused dictionary entry", "column", "footer", "file name", "table comment", "gz"])
def test_a_planted_name_is_found_with_and_without_the_list_of_names(folder, how):
    poison(folder, how)
    assert check(folder / "pkg", folder / "names.txt")["name_hits"]
    assert not check(folder / "pkg")["clean"]


def test_numbers_stay_and_say_nothing_about_order():
    one = an.draw_numbers(["a", "b", "c"], {})
    two = an.draw_numbers(["a", "b", "c", "d"], one)
    assert all(two[k] == v for k, v in one.items()) and len(set(two.values())) == 4


def bots_folder(d):
    for rel, text in {"settings/5.4.cfg": "bot_band 7\nbot_band_file @tables/5.4/band.tsv\n", "tables/5.4/band.tsv": "p p0003 band 0.2 0.3\n",
                      "maps/model/urban2.lanes": "AQLANES 2\nmap urban2\n", "roster.txt": "p0003 p0003 0.50" + " 0.1" * 16 + "\n", "zones.txt": "p0003 urban2 1:0.7\n"}.items():
        (d / rel).parent.mkdir(parents=True, exist_ok=True)
        (d / rel).write_text(text)
    return d


def test_a_bots_folder_and_what_it_refuses(tmp_path):
    d = bots_folder(tmp_path / "b")
    assert check(d)["clean"], check(d)["problems"]
    for rel, text in {"roster.txt": "p0003 PlantedTwo 0.5" + " 0.1" * 16 + "\n", "settings/5.4.cfg": "bot_dir /home/someone/x\n", "tables/5.4/other.tsv": "1\n", "tables/5.4/band.tsv": "p k3 band 0.2 0.3\n"}.items():
        old = (d / rel).read_text() if (d / rel).exists() else None
        (d / rel).write_text(text)
        assert not check(d)["clean"], rel
        (d / rel).unlink() if old is None else (d / rel).write_text(old)


@pytest.mark.parametrize("rel, good, bad", [
    ("tables/5.6/gapj/rooftops.gapj", "plan " + "1 " * 12 + "\nend\n", "plan PlantedTwo " + "1 " * 11 + "\nend\n"),
    ("tables/5.6/empty.tsv", "p0003 e 0 1 0.1 0.2 0.7\n", "k3 e 0 1 0.1 0.2 0.7\n"),
    ("tables/5.6/loot.tsv", "p0003 0.84\n", "PlantedTwo 0.84\n"),
    ("tables/5.6/rifar.tsv", "p0003 1.154\n", "p0003 1.154 PlantedTwo\n"),
    ("tables/5.6/snfirst.tsv", "p0003 0.470\n", "PlantedTwo 0.470\n"),
    ("tables/5.6/gapj/rooftops.gapj", "twice 28\nrim 28\nend\n", "rim PlantedTwo\nend\n"),
    ("tables/5.6/height/rooftops.hgt", "high 640\n" + "".join(f"{w} 1 -2 3 4 0.5\n" for w in ("keep", "lift", "go", "move")), "high 640\nkeep 1 2 3 4 PlantedTwo\n"),
    ("tables/5.6/height/rooftops.hgt", "high 640\n", "PlantedTwo 1 2 3 4 5\n"),
    ("tables/5.6/height/rooftops.hgt", "high 640\n", "go 1 2 3 4 5 6\n"),
    ("tables/5.6/gapj/tropical.gapj", "shut 1 2 3 4 5 6 one\nkeep\nend\n", "keep PlantedTwo\nend\n"),
    ("tables/common/climbs/hazel.climbs", "loose\nspot\n1 2 3 4 5 6 7 8\ncut 1 2 3 4 5 6\n", "cut 1 2 3 4 5 PlantedTwo\n"),
    ("tables/common/climbs/campsite.climbs", "old\n1 2 3 4 5 6 7 8\n", "old PlantedTwo\n"),
    ("tables/common/climbs/tokyo.climbs", "new\n1 2 3 4 5 6 7 8\n", "new PlantedTwo\n"),
    ("tables/common/pdrop/ferron.pdrop", "1 " * 11 + "1\n", "1 " * 11 + "PlantedTwo\n"),
    ("tables/5.6/height/rooftops.hgt", "high 640\nlast 1\n", "high 640\nlast PlantedTwo\n"),
    ("tables/5.6/gapj/rooftops.gapj", "hold 1 2 3 4 5 6\nend\n", "hold 1 2 3 4 5 PlantedTwo\nend\n"),
    ("tables/5.6/gapj/mesto.gapj", "hold\nend\n", "hold PlantedTwo\nend\n"),
    ("tables/5.6/gapj/rooftops.gapj", "hold 1 2 3 4\nstep 3 40\npast 1 2\nshut 1 2 3 4 5 6\nshut 1 2 3 4 5 6 one\nrungs\nend\n", "shut 1 2 3 4 5 6 PlantedTwo\nend\n"),
    ("tables/5.6/gapj/rooftops.gapj", "rungs\nend\n", "rungs PlantedTwo\nend\n"),
    ("tables/5.6/gapj/mesto.gapj", "timed\nend\n", "timed PlantedTwo\nend\n"),
    ("tables/5.6/gapj/urban.gapj", "sill 21\nroll 22\nroll 21 3\nend\n", "sill PlantedTwo\nroll 22\nend\n"),
    ("tables/5.6/gapj/wizs.gapj", "view\nout 1\ncut 1 2 3 40\nend\n", "view PlantedTwo\nend\n"),
    ("tables/5.6/gapj/urban.gapj", "own 0 p0001 0.13\n", "own 0 PlantedTwo 0.13\n"),
    ("maps/model/wfall.jumps", "up 1 2 3 4 5 6\n", "# seen in a match of PlantedTwo\nup 1 2 3 4 5 6\n"),
    ("maps/model/mesto.snz", "model own-0123abcd\n", "model somebody-0123abcd\n"),
    ("maps/human/bwcity2.tac", "TAC1 bwcity2 1 2 3\n", "TAC1 nomap 1 2 3\n")])
def test_the_files_of_the_new_maps_hold_listed_rows_only(tmp_path, rel, good, bad):
    d = bots_folder(tmp_path / "b")
    (d / rel).parent.mkdir(parents=True, exist_ok=True)
    (d / rel).write_text(good)
    assert check(d)["clean"], check(d)["problems"]
    (d / rel).write_text(bad)
    assert not check(d)["clean"]


def test_a_missing_word_list_is_said_aloud(folder, monkeypatch, capsys):
    check(folder / "pkg", folder / "names.txt")
    monkeypatch.setattr("aqbots.privacy.check.COMMON", folder / "words")
    said = capsys.readouterr().err
    check(folder / "pkg", folder / "names.txt")
    assert "no word list" in capsys.readouterr().err and ("no word list" in said) is not Path("/usr/share/dict/words").exists()


@pytest.mark.parametrize("player, games, strength, clean", [
    ("p0001", 40, "low", True), ("p0001", 39, "low", False), ("x0123456789", 90, "mid", False), ("p0001", 90, "1250", False), ("p0001", 3, None, True)])
def test_a_strength_is_coarse_and_only_for_players_with_enough_matches(tmp_path, player, games, strength, clean):
    t = pa.table(dict(player=pa.array([player]), games=pa.array([games]), strength=pa.array([strength], pa.string())))
    pq.write_table(t, tmp_path / "players.parquet")
    assert check(tmp_path, None)["clean"] is clean
