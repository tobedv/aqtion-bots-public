#!/usr/bin/env python3
# Works on mvd2.py, a port of q2pro's reader, and holds tables from AQtion's source (p_client.c, p_weapon.c): under their licence, GPL-2, see engine/LICENSE.
"""
extract.py -- MVD2 demo -> tabular CSV for positioning analysis.

Per demo, writes two files into --out:
  <name>.players.csv.gz : one row per (frame, player)
      frame, t, round, round_t, client, name, team, pm_type, x, y, z, pitch, yaw, health, gun, fov
  <name>.events.csv.gz  : one row per event
      frame, t, round, kind, client, text, round_t
      kinds: map, round_start (spawn, "lights" sound), round_action ("ACTION!" sound),
             round_end, kill ("victim|killer|vx,vy,vz|kx,ky,kz|weapon"),
             print, connect, disconnect

Players come from MVD playerstates when present (real clients). Bots are not
server clients, so they only appear as entities: for a client slot without a
playerstate the player entity (modelindex 255) is used, with solid != 0 as the
alive test (corpses are non-solid). The MVD dummy spectator is dropped.

Team comes from the forced team skin: known patterns (ctf_r/ctf_b, team1/team2,
red/blue) first, otherwise the two skins are numbered by order of appearance.
Round boundaries come from the "The round is over:" broadcast. Each round has
one round_start (the atl/lights.wav sound at spawn) and one round_action (the
atl/action.wav sound, 4.1 s later, when firing is allowed; bots time the round
from here). round_t is seconds since ACTION: negative during the countdown
(players already walk then; -4.1 at spawn) and -99 between rounds.
Without those sounds (old servers) the start is detected from the alive
players and ACTION is assumed ACTION_DELAY later. Kills come from obituaries,
which some servers broadcast and others unicast per client (deduped per frame);
the weapon is parsed from the text. A zoomed sniper hides the weapon model
(gunindex 0), so fov < 90 marks scoped time and is reported as gun "sniper".

Extractor v2 (EXTRACTOR_VER) appends to players.csv: ducked, items (bitmask 1 vest 2 helmet 4 laser
8 silencer 16 slippers 32 bandolier, empty without a playerstate), ammo (rounds in the current
clip), weaponstate (ready firing reloading activating dropping lastround), clips (spare magazines),
and adds events.csv kinds hit, fire, dmg, round_win, score, chat, item.

Usage: extract.py [--out DIR] [--fps 10] demo.mvd2[.gz] ...
"""
import argparse
import csv
import gzip
import math
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mvd2  # noqa: E402

EXTRACTOR_VER = 'v2'   # bump when the extract format or its semantics change
ROUND_OVER = 'The round is over:'
SND_LIGHTS = 'atl/lights.wav'
SND_ACTION = 'atl/action.wav'
SND_SILENCER = 'misc/silencer.wav'
OUT_OF_ROUND = -99.0    # round_t between rounds / before the demo's first spawn
ACTION_DELAY = 4.1      # s from spawn (LIGHTS) to ACTION, measured on 2021 and 2026 demos
FALLBACK_LOCKOUT = 5.0  # s after round end before a fallback start may trigger (survivors stay alive)
TELEPORT = 200.0        # u per frame: a jump this big marks a respawn
MODELINDEX_PLAYER = 255

_skin_teams = {}


def team_from_skin(skin: str) -> int:
    s = skin.lower()
    if not s:
        return 0
    if s.endswith('_r') or 'team1' in s or '/red' in s:
        return 1
    if s.endswith('_b') or 'team2' in s or '/blue' in s:
        return 2
    if s not in _skin_teams:
        if len(_skin_teams) >= 2:
            return 0
        _skin_teams[s] = len(_skin_teams) + 1
    return _skin_teams[s]


# obituary keyword -> weapon, first match wins (phrases from p_client.c ClientObituary).
# 'legs' is a sniper kill: the akimbo pistols' leg obituary also names 'akimbo', which matches first.
# '.45 caliber' is really MOD_MK23, but tables made earlier say dual: move it to mk23 only with an EXTRACTOR_VER bump.
WEAPON_KEYWORDS = (
    ('sniped', 'sniper'), ('picked off', 'sniper'), ('sniper bullet', 'sniper'),
    ("John Woo", 'dual'), ('akimbo', 'dual'), ('pair of Mark', 'dual'), ('.45 caliber', 'dual'),
    ('trepanned', 'dual'), ('new kidneys', 'dual'),
    ('Mark 23', 'mk23'), ('MP5', 'mp5'), ('M4 Assault', 'm4'), ('M3 Super', 'm3'),
    ('handcannon', 'hc'), ('sawed', 'hc'), ('12 gauge', 'hc'), ('minched', 'hc'),
    ('flying', 'knife'), ('Combat Knife', 'knife'), ('throat slit', 'knife'), ('gutted', 'knife'),
    ('open heart', 'knife'), ('slashed', 'knife'), ('stabbed', 'knife'), ("in the legs by", 'legs'),
    ('kicked', 'kick'), ('boot', 'kick'), ('Bruce Lee', 'kick'),
)
KILLER_PREFIXES = (' by ', ' from ', ' thanks to ', ' to ', ' compliments of ')


def find_kill(text: str, names):
    """AQ2 obituaries: '<victim> <phrase> <killer>'s <weapon>', '... by <killer>',
    '... from|thanks to <killer>'. Returns (victim, killer, weapon) or None;
    killer '' for self/world deaths (weapon '' then), 'other' when unrecognised."""
    t = text.strip()
    names = sorted((n for n in names if n), key=len, reverse=True)
    victim = None
    for n in names:
        if t.startswith(n + ' ') or t.startswith(n + "'s "):
            victim = n
            break
    if victim is None:
        return None
    rest = t[len(victim):]
    killer, best = '', -1
    for n in names:
        k = rest.rfind(n + "'s ")
        if k > best and k > 0:
            killer, best = n, k
    if not killer:
        for n in names:
            for pre in KILLER_PREFIXES:
                if rest.endswith(pre + n) or (pre + n + ',') in rest:
                    killer = n
                    break
            if killer:
                break
    weapon = 'other' if killer else ''
    for kw, name in WEAPON_KEYWORDS if killer else ():
        if kw in rest:
            weapon = name
            break
    return (victim, killer, weapon)


# ShowGun: entity skinnum >> 8 is the item typeNum (g_local.h *_NUM); names match the
# v_<name> weapon model that real clients report through gunindex
VWEP_NAMES = {1: 'blast', 2: 'machn', 3: 'm4', 4: 'shotg', 5: 'cannon', 6: 'sniper',
              7: 'dual', 8: 'knife', 9: 'handgr'}


def vwep_name(e):
    if not e.modelindex2:
        return ''
    return VWEP_NAMES.get((e.skinnum >> 8) & 255, '')


# ---------------------------------------------------------------- v2 helpers

STAT_AMMO = 3           # rounds in the current weapon's clip (p_hud.c)
STAT_CLIP = 17          # spare magazines of the current weapon
STAT_ITEMS_ICON = 19    # cycles through the carried special items, one icon per hud_items_cycle (2 s)
PM_VIEWHEIGHT_DUCKED = 15.0   # viewoffset z: standing 22 (+bob), ducked 8
ITEM_BITS = {'i_jacketarmor': 1, 'p_rebreather': 2, 'p_laser': 4, 'p_silencer': 8, 'slippers': 16, 'p_bandolier': 32}
LIFE_MIN_ITEM_S = 1.5   # shorter lives emit no item event
FLUSH_ROWS = 60000      # safety flush for demos without round structure
HIT_WINDOW = 3          # frames: a health drop is attributed to a hit this recent (0.3 s)

# v_<model> name -> weapon vocabulary of the kill events
GUN_WEAPON = {'blast': 'mk23', 'machn': 'mp5', 'm4': 'm4', 'shotg': 'm3', 'cannon': 'hc', 'sniper': 'sniper',
              'dual': 'dual', 'knife': 'knife', 'handgr': 'grenade'}
# svc_muzzleflash MZ_* codes that identify a weapon on their own (llsound servers send the raw code,
# others send MZ_MACHINEGUN for mk23/mp5/m4/sniper); 0 and 1 are resolved from the shooter's gun
MZ_WEAPON = {2: 'm3', 7: 'm4', 13: 'hc', 14: 'sniper'}
# Weapon_Generic(ACTIVATE_LAST, FIRE_LAST, IDLE_LAST, DEACTIVATE_LAST, RELOAD_LAST, LASTRD_LAST) per weapon (p_weapon.c)
GUN_FRAMES = {'mk23': (9, 12, 37, 40, 61, 65), 'mp5': (10, 12, 47, 51, 69, 77), 'm4': (10, 12, 39, 44, 63, 71),
              'm3': (7, 15, 35, 41, 52, 60), 'hc': (6, 17, 57, 61, 82, 83), 'sniper': (8, 21, 41, 50, 81, 95),
              'dual': (6, 10, 32, 40, 65, 68)}

HIT_ATT = re.compile(r'^You hit (.+) in the (head|legs|stomach|chest)$')
KEV_ATT = re.compile(r'^(.+) has a Kevlar (Vest|Helmet)(?: - AIM FOR THE (?:HEAD|BODY)!|, too bad you have AP rounds\.\.\.)$')
HIT_VIC = re.compile(r'^(Head|Chest|Stomach|Leg) damage$')
KEV_VIC = re.compile(r"^Kevlar (Vest|Helmet) absorbed (?:most|some|a part) of (.+)'s (shot|AP sniper round|grenade)$")
WON = re.compile(r'^(.+) won!$')
SCORE = re.compile(r'^Current score is (.+?): (\d+) to (.+?): (\d+)(?: to (.+?): (\d+))?$')
TIE = 'It was a tie, no points awarded!'
CHAT_PREFIXES = ('', '[DEAD] ', '[ADMIN] ', '[PARTNER] ', '[DEAD PARTNER] ')
VIC_LOC = {'Head': 'head', 'Chest': 'chest', 'Stomach': 'stomach', 'Leg': 'legs'}


def weapon_state(weapon, frame):
    """Phase of the weapon animation from ps.gunframe, '' if the weapon has no table."""
    if weapon == 'knife':
        if frame <= 5 or frame >= 111:
            return 'activating'
        if frame <= 12 or 60 <= frame <= 63 or 103 <= frame <= 110:
            return 'firing'
        return 'dropping' if 53 <= frame <= 59 else 'ready'
    if weapon == 'grenade':
        if frame <= 3:
            return 'activating'
        return 'firing' if frame <= 9 or 72 <= frame <= 79 else 'ready'
    t = GUN_FRAMES.get(weapon)
    if t is None:
        return ''
    for limit, name in zip(t, ('activating', 'firing', 'ready', 'dropping', 'reloading', 'lastround')):
        if frame <= limit:
            return name
    return 'ready'


def parse_chat(text, names):
    """'name: text', '(name): text' (team), with [DEAD]/[ADMIN]/[PARTNER] prefixes. Returns (name, text)."""
    for n in sorted((n for n in names if n), key=len, reverse=True):
        for pre in CHAT_PREFIXES:
            for head, tail in (('(', '): '), ('', ': ')):
                k = pre + head + n + tail
                if text.startswith(k):
                    return n, text[len(k):]
    m = re.match(r'^(?:\[[A-Z ]+\] )?\(?([^:]+?)\)?: (.*)$', text, re.S)
    return (m.group(1), m.group(2)) if m else ('', text)


def gun_name(p, gun_names, gunindex):
    gun = gun_names.get(gunindex)
    if gun is None:
        gun = p.configstrings.get(p.csr.models + gunindex, '')
        gun = re.sub(r'^models/weapons/v_|/tris\.md2$', '', gun)
        gun_names[gunindex] = gun
    return gun


def extract(path: str, outdir: str, fps: float):
    base = os.path.basename(path)
    for suf in ('.gz', '.mvd2'):
        if base.endswith(suf):
            base = base[: -len(suf)]
    p = mvd2.MvdParser()
    players_f = gzip.open(os.path.join(outdir, base + '.players.csv.gz'), 'wt', newline='')
    events_f = gzip.open(os.path.join(outdir, base + '.events.csv.gz'), 'wt', newline='')
    pw = csv.writer(players_f, lineterminator='\n')
    ew = csv.writer(events_f, lineterminator='\n')
    pw.writerow(['frame', 't', 'round', 'round_t', 'client', 'name', 'team', 'pm_type',
                 'x', 'y', 'z', 'pitch', 'yaw', 'health', 'gun', 'fov',
                 'ducked', 'items', 'ammo', 'weaponstate', 'clips'])
    ew.writerow(['frame', 't', 'round', 'kind', 'client', 'text', 'round_t'])
    evbuf = []      # event rows, written sorted by frame at the end (some are emitted late)
    rowbuf = []     # player rows waiting for their life's item mask
    lives = {}      # client -> current life {fr, rnd, rt, rtv, mask, rows, name}

    rnd = 0
    action_fr = None        # frame of ACTION for the running round
    start_fr = None         # frame of spawn (LIGHTS) for the running round
    sound_mode = False      # demo carries the LCA sounds
    lockout_until = -1
    prev_alive = set()
    prev_pos = {}
    first_fr = -1           # first frame seen: its alive set is a baseline, not a round start
    mapname = ''
    gun_names = {}
    last_pos = {}
    seen_obits = set()
    seen_chat = set()
    cur_weapon = {}         # client -> weapon (kill vocabulary), scoped sniper included
    last_fire = {}          # client -> (frame, weapon)
    prev_health = {}
    pend_att, pend_vic, pend_fire = [], [], []
    pend_win = None
    hits_recent = []        # (frame, victim name, attacker name)
    last_round_end = -1000
    _skin_teams.clear()

    def rt_at(fr):
        if action_fr is not None and fr >= action_fr:
            return (fr - action_fr) / fps
        if start_fr is not None:
            return min((fr - start_fr) / fps - ACTION_DELAY, -1.0 / fps)  # countdown: players already move
        return OUT_OF_ROUND

    def mark_action(fr):
        nonlocal action_fr
        action_fr = fr
        evbuf.append([fr, '%.1f' % (fr / fps), rnd, 'round_action', -1, '', '0.0'])

    def close_life(i, emit=True):
        life = lives.pop(i)
        mask = life['mask']
        for r in life['rows']:
            r[17] = mask
        if emit and life['rtv'] > -90 and len(life['rows']) >= LIFE_MIN_ITEM_S * fps:
            evbuf.append([life['fr'], '%.1f' % (life['fr'] / fps), life['rnd'], 'item', i,
                          '%s|%d' % (life['name'], mask), life['rt']])

    def flush_rows(emit=True):
        for i in list(lives):
            close_life(i, emit)
        for r in rowbuf:
            pw.writerow(r)
        rowbuf.clear()

    def mark_start(fr, text):
        nonlocal start_fr, action_fr
        flush_rows()
        start_fr = fr
        action_fr = None
        evbuf.append([fr, '%.1f' % (fr / fps), rnd, 'round_start', -1, text, '%.1f' % rt_at(fr)])

    def emit_hit(fr, att, vname, loc, weapon):
        aname = p.player_name(att) if att >= 0 else ''
        evbuf.append([fr, '%.1f' % (fr / fps), rnd, 'hit', att, '%s|%s|%s|%s' % (aname, vname, loc, weapon),
                      '%.1f' % rt_at(fr)])
        hits_recent.append((fr, vname, aname))
        if len(hits_recent) > 200:
            del hits_recent[:100]

    def hit_weapon(att, fr):
        lf = last_fire.get(att)
        if lf and fr - lf[0] <= HIT_WINDOW:
            return lf[1]
        return cur_weapon.get(att, '')

    def flush_hits():
        """Attacker prints are the primary record; a victim print only becomes a row when no attacker
        print of the same frame explains it (attacker not a real client, so nothing was sent to it)."""
        nonlocal pend_att, pend_vic
        if not pend_att and not pend_vic:
            return
        used = [False] * len(pend_att)
        for fr, vslot, loc, aname, wpn in pend_vic:
            vname = p.player_name(vslot)
            for j, (afr, att, an_vname, aloc) in enumerate(pend_att):
                if not used[j] and an_vname == vname and aloc == loc and (not aname or p.player_name(att) == aname):
                    used[j] = True
                    break
            else:
                slot = next((k for k in range(p.maxclients) if aname and p.player_name(k) == aname), -1)
                emit_hit(fr, slot, vname, loc, wpn or (hit_weapon(slot, fr) if slot >= 0 else ''))
        for (afr, att, vname, loc) in pend_att:
            emit_hit(afr, att, vname, loc, hit_weapon(att, afr))
        pend_att, pend_vic = [], []

    def flush_fires(fr, snapshot):
        nonlocal pend_fire
        for kind, ent, mz in pend_fire:
            slot = ent - 1
            if slot < 0 or slot >= p.maxclients or slot == p.clientnum:
                continue
            name = p.player_name(slot)
            if not name or name == '[MVDSPEC]':
                continue
            w = MZ_WEAPON.get(mz) if kind == 'mz' else None
            if w is None:
                w = snapshot.get(slot) or cur_weapon.get(slot, '')
            last_fire[slot] = (fr, w)
            evbuf.append([fr, '%.1f' % (fr / fps), rnd, 'fire', slot, '%s|%s' % (name, w), '%.1f' % rt_at(fr)])
        pend_fire = []

    def emit_win(fr, team):
        r = rnd - 1 if fr - last_round_end <= 20 else rnd
        evbuf.append([fr, '%.1f' % (fr / fps), r, 'round_win', -1, str(team), '%.1f' % rt_at(fr)])

    def flush_win():
        nonlocal pend_win
        if pend_win is not None:
            wfr, name = pend_win
            pend_win = None
            m = re.search(r'(\d)\s*$', name)
            emit_win(wfr, m.group(1) if m else '')

    def handle_frame(ev):
        nonlocal prev_alive, prev_pos, first_fr
        fr = ev.framenum
        if first_fr < 0:
            first_fr = fr
        t = fr / fps
        flush_hits()
        flush_win()
        snapshot = dict(cur_weapon)
        if not sound_mode and start_fr is not None and action_fr is None and fr >= start_fr + int(ACTION_DELAY * fps):
            mark_action(fr)
        rt = rt_at(fr)
        alive = set()
        pos = {}
        seen_life = set()
        for i in range(p.maxclients):
            if i == p.clientnum:
                continue  # MVD dummy spectator
            name = p.player_name(i)
            if not name or name == '[MVDSPEC]':
                continue
            ps = ev.players.get(i)
            ducked, items, ammo, wstate, clips = 0, '', '', '', ''
            if ps is not None:
                if ps.pm_type == mvd2.PM_SPECTATOR:
                    continue
                x, y, z = ps.pos
                pm_type = ps.pm_type
                pitch, yaw = ps.viewangles[0], ps.viewangles[1]
                health = ps.stats[mvd2.STAT_HEALTH]
                gun = gun_name(p, gun_names, ps.gunindex)
                fov = ps.fov
                if not gun:
                    e = ev.entities.get(i + 1)
                    if e is not None and e.modelindex == MODELINDEX_PLAYER:
                        gun = vwep_name(e)
                if pm_type == mvd2.PM_NORMAL and fov < 90:
                    gun = 'sniper'  # zoomed: the game hides the weapon model
                weapon = GUN_WEAPON.get(gun, gun)
                if pm_type == mvd2.PM_NORMAL:
                    cur_weapon[i] = weapon
                    ducked = 1 if ps.viewoffset[2] < PM_VIEWHEIGHT_DUCKED else 0
                    ammo = ps.stats[STAT_AMMO]
                    clips = ps.stats[STAT_CLIP]
                    if ps.gunindex or fov < 90:   # old servers send neither gunindex nor gunframe
                        wstate = weapon_state(weapon, ps.gunframe)
            else:
                e = ev.entities.get(i + 1)
                if e is None or e.modelindex != MODELINDEX_PLAYER:
                    continue
                x, y, z = e.origin
                pm_type = mvd2.PM_NORMAL if e.solid else mvd2.PM_DEAD
                pitch, yaw = e.angles[0], e.angles[1]
                health = -1
                gun = vwep_name(e)
                fov = 90
                weapon = GUN_WEAPON.get(gun, gun)
                if e.solid:
                    cur_weapon[i] = weapon
                    if p.es_flags & mvd2.MSG_ES_LONGSOLID:   # q2pro MSG_PackSolid32_Ver1 (zu = maxs z + 32768) or Ver2
                        maxz = (e.solid >> 16) - 32768 if (e.solid >> 24) == 0x80 else ((e.solid >> 24) & 255) - 32
                    else:
                        maxz = ((e.solid >> 10) & 31) * 8 - 32
                    ducked = 1 if maxz < 24 else 0
            team = team_from_skin(p.player_skin(i))
            last_pos[name] = (x, y, z)
            if pm_type == mvd2.PM_NORMAL:
                alive.add(i)
                pos[i] = (x, y, z)
            row = [fr, '%.1f' % t, rnd, '%.1f' % rt, i, name, team, pm_type,
                   '%.1f' % x, '%.1f' % y, '%.1f' % z,
                   '%.1f' % pitch, '%.1f' % yaw, health, gun, fov,
                   ducked, items, ammo, wstate, clips]
            if ps is not None and pm_type == mvd2.PM_NORMAL:
                life = lives.get(i)
                if life is None:
                    life = lives[i] = {'fr': fr, 'rnd': rnd, 'rt': '%.1f' % rt, 'rtv': rt, 'mask': 0, 'rows': [], 'name': name}
                icon = ps.stats[STAT_ITEMS_ICON]
                if icon:
                    life['mask'] |= ITEM_BITS.get(p.configstrings.get(p.csr.images + icon, ''), 0)
                life['rows'].append(row)
                seen_life.add(i)
                row[17] = 0
            if ps is not None:
                prevh = prev_health.get(i)
                if prevh is not None and prevh > 0 and health < prevh:
                    victim_hits = [h for h in hits_recent if h[1] == name and 0 <= fr - h[0] <= HIT_WINDOW]
                    guess = victim_hits[-1][2] if victim_hits else ''
                    evbuf.append([fr, '%.1f' % t, rnd, 'dmg', i,
                                  '%s|%d|%s' % (name, prevh - max(health, 0), guess), '%.1f' % rt])
                prev_health[i] = health
            rowbuf.append(row)
        for i in [i for i in lives if i not in seen_life]:
            close_life(i)
        flush_fires(fr, snapshot)
        if len(rowbuf) > FLUSH_ROWS:
            flush_rows(emit=False)
        # fallback start (no LCA sounds): >=2 players newly alive or respawned at once
        if not sound_mode and start_fr is None and fr >= lockout_until and fr > first_fr:
            newly = alive - prev_alive
            jumped = [i for i in alive & prev_alive if math.dist(pos[i], prev_pos[i]) > TELEPORT]
            if len(newly) + len(jumped) >= 2:
                mark_start(fr, 'fallback %d' % len(alive))
        prev_alive = alive
        prev_pos = pos

    def handle_sound(ev):
        nonlocal sound_mode
        name = p.sound_name(ev.index)
        if name == SND_LIGHTS:
            sound_mode = True
            mark_start(ev.framenum, 'lights')
        elif name == SND_ACTION and action_fr is None:
            sound_mode = True
            mark_action(ev.framenum)
        elif name == SND_SILENCER:
            pend_fire.append(('sil', ev.entity, 0))

    def v2_print(ev, fr, text):
        """hit / chat / round_win / score from the prints."""
        nonlocal pend_win
        t = '%.1f' % (fr / fps)
        if ev.kind == 'uprint':
            m = HIT_ATT.match(text)
            if m:
                pend_att.append((fr, ev.client, m.group(1), m.group(2)))
                return
            m = KEV_ATT.match(text)
            if m:
                pend_att.append((fr, ev.client, m.group(1), 'kevlar_vest' if m.group(2) == 'Vest' else 'kevlar_helmet'))
                return
            m = HIT_VIC.match(text)
            if m:
                pend_vic.append((fr, ev.client, VIC_LOC[m.group(1)], None, ''))
                return
            m = KEV_VIC.match(text)
            if m:
                pend_vic.append((fr, ev.client, 'kevlar_vest' if m.group(1) == 'Vest' else 'kevlar_helmet', m.group(2),
                                 'sniper' if 'sniper' in m.group(3) else 'grenade' if m.group(3) == 'grenade' else ''))
                return
        if ev.level == 3 and ev.kind in ('print', 'bprint', 'uprint'):
            if (fr, text) in seen_chat:
                return
            seen_chat.add((fr, text))
            if len(seen_chat) > 64:
                seen_chat.difference_update([k for k in seen_chat if k[0] < fr - 5])
            names = [p.player_name(i) for i in range(p.maxclients)]
            who, msg = parse_chat(text, names)
            slot = names.index(who) if who in names else -1
            evbuf.append([fr, t, rnd, 'chat', slot, '%s|%s' % (who, msg), '%.1f' % rt_at(fr)])
        elif ev.kind in ('print', 'bprint') and ev.level == 2:
            if text == TIE:
                emit_win(fr, 0)
                return
            m = WON.match(text)
            if m:
                pend_win = (fr, m.group(1))
                return
            m = SCORE.match(text)
            if m:
                tn = [m.group(1), m.group(3)] + ([m.group(5)] if m.group(5) else [])
                sc = [m.group(2), m.group(4)] + ([m.group(6)] if m.group(6) else [])
                if pend_win is not None:
                    wfr, wname = pend_win
                    pend_win = None
                    emit_win(wfr, tn.index(wname) + 1 if wname in tn else '')
                r = rnd - 1 if fr - last_round_end <= 20 else rnd
                evbuf.append([fr, t, r, 'score', -1, '|'.join(sc), '%.1f' % rt_at(fr)])

    def handle_print(ev):
        nonlocal rnd, start_fr, action_fr, prev_alive, seen_obits, lockout_until, last_round_end
        fr = ev.framenum
        t = fr / fps
        text = ev.text.strip()
        rt = '%.1f' % rt_at(fr)
        v2_print(ev, fr, text)
        if ev.kind == 'print' and text == ROUND_OVER:
            flush_rows()
            evbuf.append([fr, '%.1f' % t, rnd, 'round_end', -1, '', rt])
            last_round_end = fr
            rnd += 1
            start_fr = action_fr = None
            lockout_until = fr + int(FALLBACK_LOCKOUT * fps)
        elif ev.kind in ('print', 'uprint') and ev.level == 1:
            if (fr, text) in seen_obits:
                return
            seen_obits.add((fr, text))
            if len(seen_obits) > 64:
                seen_obits = {k for k in seen_obits if k[0] >= fr - 5}
            names = [p.player_name(i) for i in range(p.maxclients)]
            k = find_kill(text, names)
            if k:
                vx, vy, vz = last_pos.get(k[0], (0, 0, 0))
                kx, ky, kz = last_pos.get(k[1], (0, 0, 0)) if k[1] else (0, 0, 0)
                evbuf.append([fr, '%.1f' % t, rnd, 'kill', -1,
                              '%s|%s|%.0f,%.0f,%.0f|%.0f,%.0f,%.0f|%s' %
                              (k[0], k[1], vx, vy, vz, kx, ky, kz, k[2]), rt])
                evbuf.append([fr, '%.1f' % t, rnd, 'killtext', -1, text, rt])
            else:
                evbuf.append([fr, '%.1f' % t, rnd, 'print', -1, text, rt])
        elif ev.kind == 'print':
            if text.endswith(' connected') or text.endswith(' entered the game'):
                evbuf.append([fr, '%.1f' % t, rnd, 'connect', -1, text, rt])
            elif text.endswith(' disconnected'):
                evbuf.append([fr, '%.1f' % t, rnd, 'disconnect', -1, text, rt])
            elif text.startswith('Team ') or text.startswith('Current score'):
                evbuf.append([fr, '%.1f' % t, rnd, 'print', -1, text, rt])

    def end_segment():
        flush_hits()
        flush_win()
        flush_rows()
        evbuf.sort(key=lambda r: r[0])
        ew.writerows(evbuf)
        evbuf.clear()
        for d in (cur_weapon, last_fire, prev_health):
            d.clear()
        hits_recent.clear()

    segments = 0
    try:
        with mvd2.open_demo(path) as fp:
            for blk in mvd2.iter_blocks(fp):
                for ev in p.parse_message(blk):
                    if isinstance(ev, mvd2.ServerData):
                        if segments:
                            end_segment()   # a new level restarts the frame counter
                        segments += 1
                        mapname = ev.mapname
                        evbuf.append([0, 0, 0, 'map', -1, mapname, '%.1f' % OUT_OF_ROUND])
                    elif isinstance(ev, mvd2.Frame):
                        handle_frame(ev)
                    elif isinstance(ev, mvd2.Sound):
                        handle_sound(ev)
                    elif isinstance(ev, mvd2.MuzzleFlash):
                        pend_fire.append(('mz', ev.entity, ev.weapon))
                    elif isinstance(ev, mvd2.Print):
                        handle_print(ev)
    except (mvd2.ParseError, EOFError, OSError, ValueError) as e:
        print('%s: WARNING partial demo (%s) at frame %d' % (os.path.basename(path), e, p.framenum), file=sys.stderr)
    finally:
        end_segment()
        players_f.close()
        events_f.close()
    return mapname, p.framenum, rnd


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', default='.')
    ap.add_argument('--fps', type=float, default=10.0)
    ap.add_argument('demos', nargs='+')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    for d in a.demos:
        m, nf, nr = extract(d, a.out, a.fps)
        print('%-70s map=%-12s frames=%6d rounds=%d' % (os.path.basename(d), m, nf, nr))


if __name__ == '__main__':
    main()
