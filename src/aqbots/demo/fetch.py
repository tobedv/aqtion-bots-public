"""aqbots demos: a few recorded matches from the public archive of the community. Their file names and contents hold real names: they stay under data/private.

The archive is run by volunteers, so: one file after the other, a pause in between, MOST at a time. It holds pickup matches from January 2021 to December 2022;
recordings from elsewhere work as well, put them into the same folder.
"""
import calendar
import re
import time
import urllib.parse
import urllib.request
import xml.etree.ElementTree as ET
from pathlib import Path

HOST = "https://aq2world.s3.amazonaws.com/"
FOLDER = "demos/aqtion/vrol/pickup"
NAME = re.compile(r"(?:pickup_)?(\d{4}-\d{2})-\d{2}_\d{4,6}_.+")
MOST, PAUSE = 20, 3


def get(url: str) -> bytes:
    with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "aqbots"}), timeout=60) as r:
        return r.read()


def map_of(name: str) -> str:
    """the last word of a recording's name, some have a number after it"""
    words = name.removesuffix(".gz").removesuffix(".mvd2").split("_")
    return (words[-2] if len(words) > 1 and re.fullmatch(r"\d{4,}", words[-1]) else words[-1]).lower()


def listed(month: str) -> list[str]:
    if not re.fullmatch(r"\d{4}-(0[1-9]|1[0-2])", month):
        raise ValueError(f"a month looks like 2022-05, not {month}")
    year, m = month.split("-")
    ask = dict(prefix=f"{FOLDER}/{year}/{m}.{calendar.month_name[int(m)]}/")
    out = []
    while True:
        r = ET.fromstring(get(HOST + "?" + urllib.parse.urlencode({"list-type": 2, **ask})))
        ns = r.tag.split("}")[0] + "}"
        out += [k for c in r.iter(ns + "Key") if (k := c.text or "").endswith(".mvd2.gz")]
        if r.findtext(ns + "IsTruncated") != "true":
            return out
        ask["continuation-token"] = r.findtext(ns + "NextContinuationToken") or ""
        time.sleep(1)


def fetch(map_name: str, month: str, n: int, to: Path, say=print) -> int:
    if not 0 < n <= MOST:
        raise ValueError(f"1 to {MOST} at a time, the archive is run by volunteers")
    keys = [k for k in listed(month) if map_of(k.rsplit("/", 1)[1]) == map_name]
    if not keys:
        raise ValueError(f"no match on {map_name} in {month} there")
    to.mkdir(parents=True, exist_ok=True)
    got = 0
    for k in keys[:n]:
        f = to / Path(k).name
        if f.exists():
            continue
        time.sleep(PAUSE)
        part = f.with_suffix(".part")
        part.write_bytes(get(HOST + urllib.parse.quote(k)))
        part.rename(f)
        got += 1
    say(f"{len(keys)} matches on {map_name} in {month}, {got} fetched, {min(n, len(keys)) - got} were here already -> {to}")
    return got
