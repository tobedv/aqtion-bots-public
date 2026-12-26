# A port of C code from q2pro, Copyright (C) 2003-2006 Andrey Nazarov, and under its licence: GNU General Public License,
# version 2 or (at your option) any later version. See engine/LICENSE.
"""
mvd2.py -- streaming parser for q2pro MVD2 demo files (AQtion/Action Quake 2).

A faithful Python port of the wire format in q2pro's src/server/mvd/parse.c and
src/common/msg.c (MSG_ParseEntityBits / MSG_ParseDeltaEntity /
MSG_ParseDeltaPlayerstate_Packet), including the Q2PRO extended-limits
protocol variants (MVF_EXTLIMITS / MVF_EXTLIMITS_2 / PLAYERFOG).

MVD2 files are server-side recordings: every player is present every frame
(no PVS culling), which is what makes them usable for positioning analysis.

File layout:  b'MVD2' then repeated [uint16 LE msglen][msglen bytes]; a zero
length terminates.  Each block is a sequence of mvd_* commands.

Usage:
    for ev in parse_file(path):       # yields Frame / Print / ConfigString / ServerData
        ...
"""
import gzip
import struct
from dataclasses import dataclass, field
from typing import Dict, Iterator, List, Tuple

# ---------------------------------------------------------------- constants

MVD_MAGIC = b'MVD2'
PROTOCOL_VERSION_MVD = 37
MVD_VER_EXTENDED_LIMITS = 2011
MVD_VER_EXTENDED_LIMITS_2 = 2012
MVD_VER_PLAYERFOG = 2013

SVCMD_BITS = 5
SVCMD_MASK = (1 << SVCMD_BITS) - 1

# mvd_ops_t
MVD_BAD, MVD_NOP, MVD_DISCONNECT, MVD_RECONNECT, MVD_SERVERDATA, MVD_CONFIGSTRING, \
    MVD_FRAME, MVD_FRAME_NODELTA, MVD_UNICAST, MVD_UNICAST_R, \
    MVD_MULTICAST_ALL, MVD_MULTICAST_PHS, MVD_MULTICAST_PVS, \
    MVD_MULTICAST_ALL_R, MVD_MULTICAST_PHS_R, MVD_MULTICAST_PVS_R, \
    MVD_SOUND, MVD_PRINT, MVD_STUFFTEXT = range(19)

# mvd flags
MVF_NOMSGS, MVF_SINGLEPOV, MVF_EXTLIMITS, MVF_EXTLIMITS_2 = 1, 2, 4, 8

# svc_ops_t (subset we care about inside multicast/unicast payloads)
SVC_MUZZLEFLASH = 1
SVC_TEMP_ENTITY = 3
SVC_LAYOUT = 4
SVC_SOUND = 9
SVC_PRINT = 10
SVC_STUFFTEXT = 11
SVC_CONFIGSTRING = 13
SVC_CENTERPRINT = 15
MZ_SILENCED = 128

# entity bits (U_*)
U_ORIGIN1 = 1 << 0
U_ORIGIN2 = 1 << 1
U_ANGLE2 = 1 << 2
U_ANGLE3 = 1 << 3
U_FRAME8 = 1 << 4
U_EVENT = 1 << 5
U_REMOVE = 1 << 6
U_MOREBITS1 = 1 << 7
U_NUMBER16 = 1 << 8
U_ORIGIN3 = 1 << 9
U_ANGLE1 = 1 << 10
U_MODEL = 1 << 11
U_RENDERFX8 = 1 << 12
U_ANGLE16 = 1 << 13
U_EFFECTS8 = 1 << 14
U_MOREBITS2 = 1 << 15
U_SKIN8 = 1 << 16
U_FRAME16 = 1 << 17
U_RENDERFX16 = 1 << 18
U_EFFECTS16 = 1 << 19
U_MODEL2 = 1 << 20
U_MODEL3 = 1 << 21
U_MODEL4 = 1 << 22
U_MOREBITS3 = 1 << 23
U_OLDORIGIN = 1 << 24
U_SKIN16 = 1 << 25
U_SOUND = 1 << 26
U_SOLID = 1 << 27
U_MODEL16 = 1 << 28
U_MOREFX8 = 1 << 29
U_ALPHA = 1 << 30
U_MOREBITS4 = 1 << 31
U_SCALE = 1 << 32
U_MOREFX16 = 1 << 33
U_SKIN32 = U_SKIN8 | U_SKIN16
U_EFFECTS32 = U_EFFECTS8 | U_EFFECTS16
U_RENDERFX32 = U_RENDERFX8 | U_RENDERFX16
U_MOREFX32 = U_MOREFX8 | U_MOREFX16

# playerstate packet bits (PPS_*)
PPS_M_TYPE = 1 << 0
PPS_M_ORIGIN = 1 << 1
PPS_M_ORIGIN2 = 1 << 2
PPS_VIEWOFFSET = 1 << 3
PPS_VIEWANGLES = 1 << 4
PPS_VIEWANGLE2 = 1 << 5
PPS_KICKANGLES = 1 << 6
PPS_BLEND = 1 << 7
PPS_FOV = 1 << 8
PPS_WEAPONINDEX = 1 << 9
PPS_WEAPONFRAME = 1 << 10
PPS_GUNOFFSET = 1 << 11
PPS_GUNANGLES = 1 << 12
PPS_RDFLAGS = 1 << 13
PPS_STATS = 1 << 14
PPS_MOREBITS = 1 << 15
PPS_REMOVE = 1 << 16
PPS_FOG = 1 << 17

# msgEsFlags_t / msgPsFlags_t (only the ones MVD uses)
MSG_ES_LONGSOLID = 1 << 3
MSG_ES_SHORTANGLES = 1 << 6
MSG_ES_EXTENSIONS = 1 << 7
MSG_ES_EXTENSIONS_2 = 1 << 8
MSG_PS_EXTENSIONS = 1 << 6
MSG_PS_EXTENSIONS_2 = 1 << 7
MSG_PS_MOREBITS = 1 << 8

# sound flags
SND_VOLUME, SND_ATTENUATION, SND_POS, SND_ENT, SND_OFFSET, SND_INDEX16 = 1, 2, 4, 8, 16, 32

# fog bits
FOG_BIT_COLOR, FOG_BIT_DENSITY, FOG_BIT_HEIGHT_DENSITY, FOG_BIT_HEIGHT_FALLOFF, \
    FOG_BIT_HEIGHT_START_COLOR, FOG_BIT_HEIGHT_END_COLOR, \
    FOG_BIT_HEIGHT_START_DIST, FOG_BIT_HEIGHT_END_DIST = [1 << i for i in range(8)]

MAX_CLIENTS = 256
CLIENTNUM_NONE = MAX_CLIENTS - 1
MAX_STATS_OLD, MAX_STATS_NEW = 32, 64

# pm_type
PM_NORMAL, PM_SPECTATOR, PM_DEAD, PM_GIB, PM_FREEZE = 0, 1, 2, 3, 4

# stats indices (shared.h, AQtion layout)
STAT_HEALTH = 1
STAT_FRAGS = 14


class CsRemap:
    def __init__(self, extended: bool):
        self.extended = extended
        if extended:
            self.max_edicts, max_models, max_sounds, max_images = 8192, 8192, 2048, 2048
            self.airaccel, self.maxclients, self.mapchecksum = 59, 60, 61
            self.models = 62
        else:
            self.max_edicts, max_models, max_sounds, max_images = 1024, 256, 256, 256
            self.airaccel, self.maxclients, self.mapchecksum = 29, 30, 31
            self.models = 32
        self.sounds = self.models + max_models
        self.images = self.sounds + max_sounds
        self.lights = self.images + max_images
        self.items = self.lights + 256          # MAX_LIGHTSTYLES
        self.playerskins = self.items + 256     # MAX_ITEMS
        self.general = self.playerskins + MAX_CLIENTS
        self.end = self.general + MAX_CLIENTS * 2  # MAX_GENERAL


CS_REMAP_OLD = CsRemap(False)
CS_REMAP_NEW = CsRemap(True)


class ParseError(Exception):
    pass


# ---------------------------------------------------------------- reader

class Reader:
    """sizebuf_t equivalent over one message block."""
    __slots__ = ('data', 'pos', 'size')

    def __init__(self, data: bytes):
        self.data = data
        self.pos = 0
        self.size = len(data)

    def eof(self) -> bool:
        return self.pos >= self.size

    def byte(self) -> int:
        if self.pos + 1 > self.size:
            raise ParseError('read past end (byte)')
        v = self.data[self.pos]
        self.pos += 1
        return v

    def char(self) -> int:
        v = self.byte()
        return v - 256 if v > 127 else v

    def word(self) -> int:
        if self.pos + 2 > self.size:
            raise ParseError('read past end (word)')
        v = self.data[self.pos] | (self.data[self.pos + 1] << 8)
        self.pos += 2
        return v

    def short(self) -> int:
        v = self.word()
        return v - 65536 if v > 32767 else v

    def long(self) -> int:
        if self.pos + 4 > self.size:
            raise ParseError('read past end (long)')
        v = struct.unpack_from('<i', self.data, self.pos)[0]
        self.pos += 4
        return v

    def string(self) -> str:
        end = self.data.find(b'\x00', self.pos)
        if end < 0:
            end = self.size
        raw = self.data[self.pos:end]
        self.pos = min(end + 1, self.size)
        # Quake 2 "high-bit" colored text: strip bit 7 for readability
        return bytes(c & 0x7f for c in raw).decode('latin-1')

    def data_(self, n: int) -> bytes:
        if self.pos + n > self.size:
            raise ParseError('read past end (data %d)' % n)
        v = self.data[self.pos:self.pos + n]
        self.pos += n
        return v

    # ---- Q2 encodings
    def coord(self) -> float:
        return self.short() * 0.125

    def angle(self) -> float:
        return self.char() * (360.0 / 256)

    def angle16(self) -> float:
        return self.short() * (360.0 / 65536)

    @staticmethod
    def _sign_extend(v: int, bits: int) -> int:
        v &= (1 << bits) - 1
        if v & (1 << (bits - 1)):
            v -= 1 << bits
        return v

    def delta_int23(self, cur: int) -> int:
        v = self.word()
        if v & 1:
            v |= self.byte() << 16
            return self._sign_extend(v >> 1, 23)
        return cur + self._sign_extend(v >> 1, 15)

    def delta_coord(self, cur: float) -> float:
        v = self.word()
        if v & 1:
            v |= self.byte() << 16
            return self._sign_extend(v >> 1, 23) * 0.125
        return cur + self._sign_extend(v >> 1, 15) * 0.125

    def ext_coord(self) -> float:
        v = self.word()
        if v & 1:
            v |= self.byte() << 16
            return self._sign_extend(v >> 1, 23) * 0.125
        return self._sign_extend(v >> 1, 15) * 0.125

    def varint64(self) -> int:
        v = 0
        bits = 0
        while True:
            c = self.byte()
            v |= (c & 0x7f) << bits
            bits += 7
            if not (c & 0x80) or bits >= 64:
                break
        return v


# ---------------------------------------------------------------- state

@dataclass
class EntityState:
    number: int = 0
    inuse: bool = False
    seen: bool = False
    modelindex: int = 0
    modelindex2: int = 0
    modelindex3: int = 0
    modelindex4: int = 0
    frame: int = 0
    skinnum: int = 0
    effects: int = 0
    renderfx: int = 0
    origin: List[float] = field(default_factory=lambda: [0.0, 0.0, 0.0])
    angles: List[float] = field(default_factory=lambda: [0.0, 0.0, 0.0])
    old_origin: List[float] = field(default_factory=lambda: [0.0, 0.0, 0.0])
    sound: int = 0
    event: int = 0
    solid: int = 0


@dataclass
class PlayerState:
    inuse: bool = False
    pm_type: int = 0
    origin: List[int] = field(default_factory=lambda: [0, 0, 0])   # 1/8 units
    viewoffset: List[float] = field(default_factory=lambda: [0.0, 0.0, 0.0])
    viewangles: List[float] = field(default_factory=lambda: [0.0, 0.0, 0.0])
    kick_angles: List[float] = field(default_factory=lambda: [0.0, 0.0, 0.0])
    gunindex: int = 0
    gunframe: int = 0
    fov: int = 90
    rdflags: int = 0
    stats: List[int] = field(default_factory=lambda: [0] * MAX_STATS_NEW)

    @property
    def pos(self) -> Tuple[float, float, float]:
        return (self.origin[0] * 0.125, self.origin[1] * 0.125, self.origin[2] * 0.125)


# ---------------------------------------------------------------- events

@dataclass
class ServerData:
    version: int
    flags: int
    gamedir: str
    clientnum: int
    configstrings: Dict[int, str]
    mapname: str
    maxclients: int


@dataclass
class ConfigString:
    framenum: int
    index: int
    value: str


@dataclass
class Print:
    """A text message. kind: 'print' (mvd_print), 'bprint' (multicast svc_print),
    'center' (multicast svc_centerprint), 'uprint' (unicast svc_print to client)."""
    framenum: int
    kind: str
    level: int
    text: str
    client: int = -1


@dataclass
class Sound:
    """An MVD sound (mvd_sound opcode, or a svc_sound inside a multicast).
    index is the sound configstring index (csr.sounds + index)."""
    framenum: int
    index: int
    entity: int
    channel: int
    kind: str = 'sound'


@dataclass
class MuzzleFlash:
    """svc_muzzleflash inside a multicast: entity number (client slot + 1), MZ_* code, silenced flag."""
    framenum: int
    entity: int
    weapon: int
    silenced: bool


@dataclass
class Frame:
    framenum: int
    players: Dict[int, PlayerState]     # only inuse players, by clientnum
    entities: Dict[int, EntityState]    # only inuse entities, by number


# ---------------------------------------------------------------- parser

class MvdParser:
    def __init__(self):
        self.version = 0
        self.flags = 0
        self.es_flags = 0
        self.ps_flags = 0
        self.csr = CS_REMAP_OLD
        self.configstrings: Dict[int, str] = {}
        self.maxclients = 0
        self.clientnum = -1
        self.gamedir = ''
        self.players: List[PlayerState] = []
        self.entities: List[EntityState] = []
        self.framenum = 0
        self.mapname = ''

    # ------------------------------------------------------------ helpers
    def player_name(self, i: int) -> str:
        s = self.configstrings.get(self.csr.playerskins + i, '')
        return s.split('\\', 1)[0]

    def player_skin(self, i: int) -> str:
        s = self.configstrings.get(self.csr.playerskins + i, '')
        return s.split('\\', 1)[1] if '\\' in s else ''

    # ------------------------------------------------------------ messages
    def parse_message(self, data: bytes) -> Iterator[object]:
        r = Reader(data)
        while not r.eof():
            cmd = r.byte()
            extrabits = cmd >> SVCMD_BITS
            cmd &= SVCMD_MASK
            if cmd == MVD_SERVERDATA:
                yield self._parse_serverdata(r, extrabits)
                yield self._parse_frame(r)  # baseline frame
            elif MVD_MULTICAST_ALL <= cmd <= MVD_MULTICAST_PVS_R:
                yield from self._parse_multicast(r, cmd - MVD_MULTICAST_ALL, extrabits)
            elif cmd in (MVD_UNICAST, MVD_UNICAST_R):
                yield from self._parse_unicast(r, extrabits)
            elif cmd == MVD_CONFIGSTRING:
                idx = r.word()
                s = r.string()
                self.configstrings[idx] = s
                yield ConfigString(self.framenum, idx, s)
            elif cmd == MVD_FRAME:
                yield self._parse_frame(r)
            elif cmd == MVD_SOUND:
                yield self._parse_sound(r)
            elif cmd == MVD_PRINT:
                level = r.byte()
                yield Print(self.framenum, 'print', level, r.string())
            elif cmd == MVD_NOP:
                pass
            else:
                raise ParseError('illegible mvd command %d at %d' % (cmd, r.pos - 1))

    def _parse_serverdata(self, r: Reader, extrabits: int) -> ServerData:
        protocol = r.long()
        if protocol != PROTOCOL_VERSION_MVD:
            raise ParseError('unsupported protocol %d' % protocol)
        self.version = r.word()
        if self.version >= MVD_VER_EXTENDED_LIMITS_2:
            self.flags = r.word()
        else:
            self.flags = extrabits
        _servercount = r.long()
        self.gamedir = r.string()
        self.clientnum = r.short()
        self.es_flags = 0
        self.ps_flags = 0
        self.csr = CS_REMAP_OLD
        if self.version >= MVD_VER_EXTENDED_LIMITS and self.flags & MVF_EXTLIMITS:
            self.es_flags |= MSG_ES_LONGSOLID | MSG_ES_SHORTANGLES | MSG_ES_EXTENSIONS
            self.ps_flags |= MSG_PS_EXTENSIONS
            self.csr = CS_REMAP_NEW
        if self.version >= MVD_VER_EXTENDED_LIMITS_2 and self.flags & MVF_EXTLIMITS_2:
            self.es_flags |= MSG_ES_EXTENSIONS_2
            self.ps_flags |= MSG_PS_EXTENSIONS_2
            if self.version >= MVD_VER_PLAYERFOG:
                self.ps_flags |= MSG_PS_MOREBITS

        self.configstrings = {}
        while True:
            idx = r.word()
            if idx == self.csr.end:
                break
            if idx > self.csr.end:
                raise ParseError('bad configstring index %d' % idx)
            self.configstrings[idx] = r.string()

        self.maxclients = int(self.configstrings.get(self.csr.maxclients, '0') or 0)
        if not 1 <= self.maxclients <= MAX_CLIENTS:
            raise ParseError('invalid maxclients %d' % self.maxclients)
        self.players = [PlayerState() for _ in range(self.maxclients)]
        self.entities = [EntityState(number=i) for i in range(self.csr.max_edicts)]
        self.framenum = 0
        world = self.configstrings.get(self.csr.models + 1, '')
        # "maps/foo.bsp" -> "foo"
        self.mapname = world.split('/')[-1].rsplit('.', 1)[0] if world else ''
        return ServerData(self.version, self.flags, self.gamedir, self.clientnum,
                          dict(self.configstrings), self.mapname, self.maxclients)

    def _parse_frame(self, r: Reader) -> Frame:
        length = r.byte()
        r.data_(length)  # portal bits
        self._parse_packet_players(r)
        self._parse_packet_entities(r)
        fr = Frame(self.framenum,
                   {i: p for i, p in enumerate(self.players) if p.inuse},
                   {e.number: e for e in self.entities if e.inuse})
        self.framenum += 1
        return fr

    def _parse_packet_players(self, r: Reader):
        while True:
            number = r.byte()
            if number == CLIENTNUM_NONE:
                break
            if number >= self.maxclients:
                raise ParseError('bad player number %d' % number)
            bits = r.word()
            if bits & PPS_MOREBITS:
                if self.ps_flags & MSG_PS_MOREBITS:
                    bits |= r.byte() << 16
                else:
                    bits |= PPS_REMOVE
            p = self.players[number]
            self._parse_delta_playerstate(r, p, bits)
            p.inuse = not (bits & PPS_REMOVE)

    def _parse_delta_playerstate(self, r: Reader, to: PlayerState, flags: int):
        psf = self.ps_flags
        if flags & PPS_M_TYPE:
            to.pm_type = r.byte()
        if psf & MSG_PS_EXTENSIONS_2:
            if flags & PPS_M_ORIGIN:
                to.origin[0] = r.delta_int23(to.origin[0])
                to.origin[1] = r.delta_int23(to.origin[1])
            if flags & PPS_M_ORIGIN2:
                to.origin[2] = r.delta_int23(to.origin[2])
        else:
            if flags & PPS_M_ORIGIN:
                to.origin[0] = r.short()
                to.origin[1] = r.short()
            if flags & PPS_M_ORIGIN2:
                to.origin[2] = r.short()
        if flags & PPS_VIEWOFFSET:
            to.viewoffset = [r.char() * 0.25 for _ in range(3)]
        if flags & PPS_VIEWANGLES:
            to.viewangles[0] = r.angle16()
            to.viewangles[1] = r.angle16()
        if flags & PPS_VIEWANGLE2:
            to.viewangles[2] = r.angle16()
        if flags & PPS_KICKANGLES:
            to.kick_angles = [r.char() * 0.25 for _ in range(3)]
        if flags & PPS_WEAPONINDEX:
            to.gunindex = r.word() if psf & MSG_PS_EXTENSIONS else r.byte()
        if flags & PPS_WEAPONFRAME:
            to.gunframe = r.byte()
        if flags & PPS_GUNOFFSET:
            r.data_(3)
        if flags & PPS_GUNANGLES:
            r.data_(3)
        if flags & PPS_BLEND:
            if psf & MSG_PS_EXTENSIONS_2:
                bflags = r.byte()
                for i in range(8):
                    if bflags & (1 << i):
                        r.byte()
            else:
                r.data_(4)
        if flags & PPS_FOG:
            self._read_fog(r)
        if flags & PPS_FOV:
            to.fov = r.byte()
        if flags & PPS_RDFLAGS:
            to.rdflags = r.byte()
        if flags & PPS_STATS:
            if psf & MSG_PS_EXTENSIONS_2:
                statbits = r.varint64()
                numstats = MAX_STATS_NEW
            else:
                statbits = r.long() & 0xffffffff
                numstats = MAX_STATS_OLD
            if statbits:
                for i in range(numstats):
                    if statbits & (1 << i):
                        to.stats[i] = r.short()

    @staticmethod
    def _read_fog(r: Reader):
        bits = r.byte()
        if bits & FOG_BIT_COLOR:
            r.data_(3)
        if bits & FOG_BIT_DENSITY:
            r.word(); r.word()
        if bits & FOG_BIT_HEIGHT_DENSITY:
            r.word()
        if bits & FOG_BIT_HEIGHT_FALLOFF:
            r.word()
        if bits & FOG_BIT_HEIGHT_START_COLOR:
            r.data_(3)
        if bits & FOG_BIT_HEIGHT_END_COLOR:
            r.data_(3)
        if bits & FOG_BIT_HEIGHT_START_DIST:
            r.ext_coord()
        if bits & FOG_BIT_HEIGHT_END_DIST:
            r.ext_coord()

    def _parse_entity_bits(self, r: Reader) -> Tuple[int, int]:
        total = r.byte()
        if total & U_MOREBITS1:
            total |= r.byte() << 8
        if total & U_MOREBITS2:
            total |= r.byte() << 16
        if total & U_MOREBITS3:
            total |= r.byte() << 24
        if self.es_flags & MSG_ES_EXTENSIONS and total & U_MOREBITS4:
            total |= r.byte() << 32
        number = r.word() if total & U_NUMBER16 else r.byte()
        return number, total

    def _parse_packet_entities(self, r: Reader):
        while True:
            number, bits = self._parse_entity_bits(r)
            if number >= self.csr.max_edicts:
                raise ParseError('bad entity number %d' % number)
            if number == 0:
                break
            e = self.entities[number]
            self._parse_delta_entity(r, e, bits)
            e.seen = True
            if bits & U_REMOVE:
                e.old_origin = list(e.origin)
                e.inuse = False
                continue
            e.inuse = True

    def _parse_delta_entity(self, r: Reader, to: EntityState, bits: int):
        esf = self.es_flags
        to.event = 0
        if not bits:
            return
        if esf & MSG_ES_EXTENSIONS and bits & U_MODEL16:
            if bits & U_MODEL: to.modelindex = r.word()
            if bits & U_MODEL2: to.modelindex2 = r.word()
            if bits & U_MODEL3: to.modelindex3 = r.word()
            if bits & U_MODEL4: to.modelindex4 = r.word()
        else:
            if bits & U_MODEL: to.modelindex = r.byte()
            if bits & U_MODEL2: to.modelindex2 = r.byte()
            if bits & U_MODEL3: to.modelindex3 = r.byte()
            if bits & U_MODEL4: to.modelindex4 = r.byte()
        if bits & U_FRAME8:
            to.frame = r.byte()
        if bits & U_FRAME16:
            to.frame = r.word()
        if (bits & U_SKIN32) == U_SKIN32:
            to.skinnum = r.long()
        elif bits & U_SKIN8:
            to.skinnum = r.byte()
        elif bits & U_SKIN16:
            to.skinnum = r.word()
        if (bits & U_EFFECTS32) == U_EFFECTS32:
            to.effects = r.long()
        elif bits & U_EFFECTS8:
            to.effects = r.byte()
        elif bits & U_EFFECTS16:
            to.effects = r.word()
        if (bits & U_RENDERFX32) == U_RENDERFX32:
            to.renderfx = r.long()
        elif bits & U_RENDERFX8:
            to.renderfx = r.byte()
        elif bits & U_RENDERFX16:
            to.renderfx = r.word()
        if esf & MSG_ES_EXTENSIONS_2:
            if bits & U_ORIGIN1: to.origin[0] = r.delta_coord(to.origin[0])
            if bits & U_ORIGIN2: to.origin[1] = r.delta_coord(to.origin[1])
            if bits & U_ORIGIN3: to.origin[2] = r.delta_coord(to.origin[2])
        else:
            if bits & U_ORIGIN1: to.origin[0] = r.coord()
            if bits & U_ORIGIN2: to.origin[1] = r.coord()
            if bits & U_ORIGIN3: to.origin[2] = r.coord()
        if esf & MSG_ES_SHORTANGLES and bits & U_ANGLE16:
            if bits & U_ANGLE1: to.angles[0] = r.angle16()
            if bits & U_ANGLE2: to.angles[1] = r.angle16()
            if bits & U_ANGLE3: to.angles[2] = r.angle16()
        else:
            if bits & U_ANGLE1: to.angles[0] = r.angle()
            if bits & U_ANGLE2: to.angles[1] = r.angle()
            if bits & U_ANGLE3: to.angles[2] = r.angle()
        if bits & U_OLDORIGIN:
            if esf & MSG_ES_EXTENSIONS_2:
                to.old_origin = [r.ext_coord() for _ in range(3)]
            else:
                to.old_origin = [r.coord() for _ in range(3)]
        if bits & U_SOUND:
            if esf & MSG_ES_EXTENSIONS:
                w = r.word()
                to.sound = w & 0x3fff
                if w & 0x4000:
                    r.byte()
                if w & 0x8000:
                    r.byte()
            else:
                to.sound = r.byte()
        if bits & U_EVENT:
            to.event = r.byte()
        if bits & U_SOLID:
            to.solid = r.long() if esf & MSG_ES_LONGSOLID else r.word()
        if esf & MSG_ES_EXTENSIONS:
            if (bits & U_MOREFX32) == U_MOREFX32:
                r.long()
            elif bits & U_MOREFX8:
                r.byte()
            elif bits & U_MOREFX16:
                r.word()
            if bits & U_ALPHA:
                r.byte()
            if bits & U_SCALE:
                r.byte()

    def _parse_multicast(self, r: Reader, to: int, extrabits: int) -> Iterator[object]:
        length = r.byte() | (extrabits << 8)
        if to >= 3:
            to -= 3
        if to:
            r.word()  # leafnum
        payload = r.data_(length)
        # Broadcast prints/centerprints are emitted one per multicast, so
        # peeking the first svc byte is enough to catch them.
        if length >= 4 and payload[0] == SVC_MUZZLEFLASH:
            mz = payload[3]
            yield MuzzleFlash(self.framenum, payload[1] | (payload[2] << 8), mz & ~MZ_SILENCED, bool(mz & MZ_SILENCED))
        elif length >= 2:
            svc = payload[0]
            if svc == SVC_PRINT:
                pr = Reader(payload[1:])
                level = pr.byte()
                yield Print(self.framenum, 'bprint', level, pr.string())
            elif svc == SVC_CENTERPRINT:
                pr = Reader(payload[1:])
                yield Print(self.framenum, 'center', 0, pr.string())

    def _parse_unicast(self, r: Reader, extrabits: int) -> Iterator[Print]:
        length = r.byte() | (extrabits << 8)
        clientnum = r.byte()
        payload = r.data_(length)
        if length >= 2 and payload[0] == SVC_PRINT:
            pr = Reader(payload[1:])
            level = pr.byte()
            yield Print(self.framenum, 'uprint', level, pr.string(), clientnum)
        elif length >= 2 and payload[0] == SVC_CENTERPRINT:
            pr = Reader(payload[1:])
            yield Print(self.framenum, 'ucenter', 0, pr.string(), clientnum)

    def _parse_sound(self, r: Reader) -> Sound:
        flags = r.byte()
        if self.csr.extended and flags & SND_INDEX16:
            index = r.word()
        else:
            index = r.byte()
        if flags & SND_VOLUME:
            r.byte()
        if flags & SND_ATTENUATION:
            r.byte()
        if flags & SND_OFFSET:
            r.byte()
        sendchan = r.word()
        return Sound(self.framenum, index, sendchan >> 3, sendchan & 7)

    def sound_name(self, index: int) -> str:
        return self.configstrings.get(self.csr.sounds + index, '')


# ---------------------------------------------------------------- file I/O

def iter_blocks(fp) -> Iterator[bytes]:
    magic = fp.read(4)
    if magic != MVD_MAGIC:
        raise ParseError('not an MVD2 file (magic %r)' % magic)
    while True:
        try:
            hdr = fp.read(2)
            if len(hdr) < 2:
                return
            n = hdr[0] | (hdr[1] << 8)
            if n == 0:
                return
            blk = fp.read(n)
        except (EOFError, OSError):
            # Truncated gzip stream (server died mid-recording): keep what we have
            return
        if len(blk) < n:
            return  # truncated final block: treat as end of demo
        yield blk


def open_demo(path: str):
    if path.endswith('.gz'):
        return gzip.open(path, 'rb')
    return open(path, 'rb')


def parse_file(path: str) -> Iterator[object]:
    """Yield ServerData / Frame / ConfigString / Print / Sound / MuzzleFlash events from a demo."""
    p = MvdParser()
    with open_demo(path) as fp:
        for blk in iter_blocks(fp):
            yield from p.parse_message(blk)
