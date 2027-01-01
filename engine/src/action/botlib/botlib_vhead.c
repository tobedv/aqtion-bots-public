// botlib_vhead.c -- bot_vhead (bits, default 0 = off; v5 clone track round 8, v5clone8): the learned view head out of
// view.
//
// One shared model with a player vector (an/view8.py) draws at 10 Hz the yaw step class a person would make next: still, micro
// (< 1 deg), 1-5, 5-20, 20-60 deg (each in the direction of the last 1 deg+ step or reversed against it), 60+. It is conditioned
// on the angle to the look target HLDecide (or the writer the arbiter chose) has set, against the last step's direction: the head
// shapes how the turn toward today's target is covered (one snap, steps, micro corrections, overshoot, rests); where the bot looks
// stays today's. A second head draws the pitch step class (still, micro, 1-5 / 5+ up or down) from the pitch band, the yaw class
// drawn this sample and the player's own band and stillness habits. Sizes come from the player's own quantiles in the class.
//
// A draw is executed as the step of this sample, past the HL filter's turn mechanics and the clone hand (bot_clone 1, 32, 64, 128
// and bit 2's pitch): people's classes are realized steps, so what the head commands is what comes out (BOTLIB_VHeadNote counts
// commanded against realized). The history the head reads is the realized view, whoever moved it.
//
// Vetoes that always win: the head acts only with no enemy in sight, the trigger up (0.3 s after a shot), bot_vhead_react s after
// the last sight, off ladders, water and links that are not plain moves, unscoped. A step may not take the view more than
// bot_vhead_tcone deg off a threat bearing (the last-seen spot, a sound, the team call, a believed enemy, the sight placement's
// bearings, the damage look; the path look with a corner within bot_vhead_corner u) or bot_vhead_cone deg off any other target;
// outside the cone only steps toward the target are executed, and after bot_vhead_lag samples outside it today's filter brings the
// view in. Pitch stays within bot_vhead_pcone of today's pitch target.
//
//  1 = yaw head      2 = pitch head      4 = per-game latent (people's between-game spread x bot_vhead_lat)
//  8 = the writer's look (hold watch, sniper hold) and unknown sources count as threat bearings: only the path look with no
//      corner within bot_vhead_corner u is a free target (q8v1 / q8v2c: with the hold watch under the free cone the first-sight
//      offset rose 3-5 deg for standing bots as much as for running ones)
// 32 = without the pitch head: when the yaw head draws a rest the pitch rests too, at bot_vhead_prest (people: 87% of yaw rests
//      are joint rests); returned to the HL filter as axis bit 4 (joint stillness -0.16 -> -1.01 SD without it)
// 16 = off a threat bearing by more than bot_vhead_tcone only steps back toward it are drawn (no rest, no micro step); offline it
//      took the rests away (identity 0.050 -> 0.033 at a 10 deg cone): not used
// 64 = water: no draw while the bot is in water at all (waterlevel 1+), in its first dry second after it (the escape's
//      was_in_water), on a water exit or blind swim, or standing on a water node. Tropical's lake (v55int): with the head the
//      water-link STUCKs went from 1.6 to 3.5 a match against the same line without it. The counters count these frames
//      ("water") with or without the bit.
//  128 = counters (a VHEAD console line a minute: draws, vetoes, commanded against realized, cost)
// bot_vhead_fs 1 (telemetry, any bot_vhead, also 0): a VHFS console line at each first sight (an enemy in line of sight after 1 s+
//   of none, as the gate's first sight: eye 22 u to eye or chest, walls only) with the view's offset and, for the 6 samples before,
//   the look source, why the head did or did not draw, the threat flag, the angle to the HL target and the target's angle to the
//   enemy (v56int step 1: where the head's first-sight cost sits)
// Near the reveal (v56int), all off by default; src = the look source (VS_ of botlib_aim.c), bit 15 of a mask = any source while
// the path turns 45 deg+ within the distance named:
//   bot_vhead_tlag (-1 = bot_vhead_lag): samples outside the cone of a threat bearing before today's filter takes the view back
//   bot_vhead_tjump (deg, 0 = off): a threat bearing more than this off the view (the target jumped) is handed back at once; the
//     lag stays for the small excursions out of the cone (tlag 0 handed those back too: the head's share fell from 0.41 to 0.23)
//   bot_vhead_tcc (deg, 0 = off): the threat cone for sources in bot_vhead_tccsrc (bit 15: path turn within bot_vhead_corner u)
//   bot_vhead_yield (s, 0 = off): on a threat bearing whose source is in bot_vhead_ysrc (bit 15: the path turns within yield s
//     at the current speed) the head does not draw: today's filter brings the view onto the bearing before the reveal
// bot_vhead_lag: samples outside the cone before today's filter takes the view back (round 9: 8 keeps the turn after a target jump
// the head's)
// Round 9 (v5clone9; the table bot_vhead_file2, an/vt9.py):
// 8192 = (round 9's bit 64; 64 is the water veto here) the turn after a target jump: when the target is bot_vhead_tmin deg+ off
//        (and outside the cone) the head turns the view there itself, step by step, each step a share of the remaining angle drawn from the player's own turns of that size (size
//        20-45 / 45-90 / 90+ deg x step 1, 2, 3, 4+: a rest share and the quantiles of the share), until the view is inside its cone
//        (the corner pre-aim of the threat cone then wins as before); after bot_vhead_tlen steps today's filter takes over
//  256 = scoped (sniper, fov < 80): the head draws the rests and micro corrections from the player's own scoped rows (class by the
//        last class, sizes; shrunk to a pooled prior) instead of handing the scoped view to today's filter
// 1024 = with 32: the pitch rests with the yaw only when it is within bot_vhead_prerr deg of today's pitch target
// 4096 = with 32: no joint rest while the bot stands (under 40 u/s) out of cover
// 16384 = with 32 (v5look): no joint rest within 1 s of being in or at water (waterlevel 1+, a water node, the escape's
//        was_in_water, a water exit) nor with a water node among the next two path nodes. v57int: the joint-rest arms raised
//        tropical's lake STUCKs (+1.18 a match pooled); bit 64 vetoes the head itself only in and at the water
//  512 = with 2: the pitch class is drawn around the expected enemy height of the held look (the sight table's bearing nearest the
//        yaw target, within bot_vhead_pyaw deg), within bot_vhead_pcone2 deg of it, the pitch band read relative to it; with no
//        bearing near the look today's filter keeps the pitch
// v62spread (all default off = V61): bot_vhead_pvks (-1 = off) the player-vector gain on the 5-20, 20-60 and 60+ yaw classes
// alone (bot_vhead_pvksm: which classes, bits; 336 = the same-direction ones); bot_vhead_qk (1 = as fit) the gain on the player's log yaw size quantiles against the pool's; bot_vhead_qtr 1 draws a
// size that would pass the cone's cap below it along the player's own curve (off: set to the cap, the same size for everyone)
#include <time.h>
#include "../g_local.h"
#include "botlib.h"

#define VH_YAW 1
#define VH_PITCH 2
#define VH_LATENT 4
#define VH_BACK 16
#define VH_JOINT 32
#define VH_WATER 64
#define VH_STATS 128
#define VH_TURN 8192
#define VH_SCOPE 256
#define VH_JGATE 1024
#define VH_JOPEN 4096
#define VH_JWATER 16384
#define VH_PTGT 512
#define V9_NT 12
#define V9_TW 10
#define V9_NS (4 * VH_KY + VH_KY * VH_NQ)

#define VH_KY 9
#define VH_KP 6
#define VH_NY 104
#define VH_NP 73
#define VH_NQ 9
#define VH_PY 8	// per yaw class: bias, 4 x last class, 3 x intent
#define VH_PP 12	// per pitch class: bias, 7 x band, 4 x yaw class
#define VH_NV (VH_KY * VH_PY + VH_KP * VH_PP + 15 * VH_NQ)
#define VH_MAXP 256

static cvar_t *bot_vhead_prest, *bot_vhead_fs, *bot_vhead_tlag, *bot_vhead_tcc, *bot_vhead_tccsrc, *bot_vhead_yield, *bot_vhead_ysrc, *bot_vhead_tjump;
static cvar_t *bot_vhead_file2, *bot_vhead_tmin, *bot_vhead_tlen, *bot_vhead_prerr, *bot_vhead_pyaw, *bot_vhead_pcone2;
static float v9t0[V9_NT][V9_TW], v9s0[4][VH_KY], v9q0[VH_KY][VH_NQ], tpv[VH_MAXP + 1][V9_NT * V9_TW], spv[VH_MAXP + 1][V9_NS];
static qboolean tset[VH_MAXP + 1], sset[VH_MAXP + 1], v9loaded, v9read;
static char v9path[MAX_OSPATH];
static cvar_t *bot_vhead, *bot_vhead_file, *bot_vhead_lat, *bot_vhead_cone, *bot_vhead_tcone, *bot_vhead_pcone, *bot_vhead_react,
	*bot_vhead_corner, *bot_vhead_lag, *bot_vhead_pvk, *bot_vhead_pvkt, *bot_vhead_pvks, *bot_vhead_qk, *bot_vhead_qtr, *bot_vhead_pvksm;
static float wy[VH_KY][VH_NY], by_[VH_KY], wp[VH_KP][VH_NP], bp[VH_KP], vlat[VH_KY + VH_KP], mq0[15][VH_NQ];
static float vpv[VH_MAXP + 1][VH_NV];
static qboolean vset[VH_MAXP + 1], vloaded, vread;
static char vpath[MAX_OSPATH];

// bot_vhead_fs: why the head did or did not draw on a sample
enum { VR_NONE, VR_DRAW, VR_SEEN, VR_FIRE, VR_REACT, VR_LINK, VR_ZOOM, VR_WATER, VR_LAG, VR_OFF, VR_YIELD };
typedef struct { signed char src, rsn, thr, own; float e, tgt; } vh_fsrec_t;
#define VH_FSN 6

typedef struct
{
	vh_fsrec_t fr[VH_FSN], fcur;	// bot_vhead_fs: the last VH_FSN samples, and this one's
	int fcur_frame, last_draw, fs_vis_frame, fs_prev_frame;
	int tag_frame, tag;			// bot_tele_own: this sample's draw (1 free, 2 under a threat cone, 3 outside the cone; +4 masked)
	qboolean fs_vis;
	int p1, p2c4, q1;			// realized: last yaw class, the one before it collapsed, last pitch class
	float last_sign;			// sign of the last realized 1 deg+ yaw step
	float prev_yaw, prev_pitch;
	int prev_frame;
	int cmd_y, exec_y, cmd_frame;	// the head's class last sample (commanded / after the veto) for the counters
	int out_run;				// samples in a row the view was outside its cone
	int water_frame;			// bit 16384: the last frame in or at water
	float lat[VH_KY + VH_KP];
	int lat_frame;
	qboolean lat_set;
	int turn_k;				// bit 64: steps into the present turn (0 = none)
	float turn_d, turn_tgt;		// its size at the start and its target yaw
} vh_state_t;
static vh_state_t vs[MAX_CLIENTS + 1];
SEAT_STATE(vs, 0)

enum { VHS_FRAMES, VHS_DRAWS, VHS_PDRAWS, VHS_SEEN, VHS_FIRE, VHS_REACT, VHS_LINK, VHS_ZOOM, VHS_WATER, VHS_THREAT, VHS_CUT, VHS_HOLDOUT, VHS_LAG, VHS_NOVEC,
	VHS_EXEC_EQ, VHS_REAL_EQ, VHS_REAL_N, VHS_YIELD, VHS_TCC, VHS_TURN, VHS_TURNS, VHS_TLONG, VHS_SCOPED, VHS_JREST, VHS_JGATED, VHS_PNOTGT, VHS_NUM };
static unsigned long vstat[VHS_NUM], vconf[VH_KY][VH_KY], vcls[3][VH_KY], vscl[2][VH_KY], vzlag, vzreal[VH_KY];
static double vcost_ns, vmasked;
static int vnext;

int BOTLIB_VHeadBits(void)
{
	if (!bot_vhead)
	{
		bot_vhead = gi.cvar("bot_vhead", "0", 0);
		bot_vhead_file = gi.cvar("bot_vhead_file", "", 0);
		bot_vhead_lat = gi.cvar("bot_vhead_lat", "0.5", 0);
		bot_vhead_cone = gi.cvar("bot_vhead_cone", "30", 0);
		bot_vhead_tcone = gi.cvar("bot_vhead_tcone", "10", 0);
		bot_vhead_pcone = gi.cvar("bot_vhead_pcone", "25", 0);
		bot_vhead_react = gi.cvar("bot_vhead_react", "1", 0);
		bot_vhead_corner = gi.cvar("bot_vhead_corner", "400", 0);
		bot_vhead_lag = gi.cvar("bot_vhead_lag", "3", 0);
		bot_vhead_pvk = gi.cvar("bot_vhead_pvk", "1", 0);
		bot_vhead_pvkt = gi.cvar("bot_vhead_pvkt", "-1", 0);	// v61acct: pvk under a threat bearing (-1 = bot_vhead_pvk)
		bot_vhead_pvks = gi.cvar("bot_vhead_pvks", "-1", 0);	// v62spread: pvk on the 5-20, 20-60 and 60+ classes (-1 = the pvk in force)
		bot_vhead_pvksm = gi.cvar("bot_vhead_pvksm", "496", 0);	// v62spread: the yaw classes bot_vhead_pvks acts on (bits; 496 = 4..8)
		bot_vhead_qk = gi.cvar("bot_vhead_qk", "1", 0);	// v62spread: gain on the player's yaw size quantiles against the pool's (log)
		bot_vhead_qtr = gi.cvar("bot_vhead_qtr", "0", 0);	// v62spread: 1 = a yaw size past the cap is drawn below it, not set to it
		bot_vhead_prest = gi.cvar("bot_vhead_prest", "0.87", 0);
		bot_vhead_fs = gi.cvar("bot_vhead_fs", "0", 0);
		bot_vhead_tlag = gi.cvar("bot_vhead_tlag", "-1", 0);
		bot_vhead_tcc = gi.cvar("bot_vhead_tcc", "0", 0);
		bot_vhead_tccsrc = gi.cvar("bot_vhead_tccsrc", "0", 0);
		bot_vhead_yield = gi.cvar("bot_vhead_yield", "0", 0);
		bot_vhead_ysrc = gi.cvar("bot_vhead_ysrc", "0", 0);
		bot_vhead_tjump = gi.cvar("bot_vhead_tjump", "0", 0);
		bot_vhead_file2 = gi.cvar("bot_vhead_file2", "", 0);
		bot_vhead_tmin = gi.cvar("bot_vhead_tmin", "20", 0);
		bot_vhead_tlen = gi.cvar("bot_vhead_tlen", "20", 0);
		bot_vhead_prerr = gi.cvar("bot_vhead_prerr", "3", 0);
		bot_vhead_pyaw = gi.cvar("bot_vhead_pyaw", "30", 0);
		bot_vhead_pcone2 = gi.cvar("bot_vhead_pcone2", "5", 0);
	}
	return (int)bot_vhead->value;
}

int BOTLIB_VHeadFs(void)
{
	BOTLIB_VHeadBits();
	return (int)bot_vhead_fs->value;
}

static int vh_readf(const char *s, float *v, int max)
{
	int k = 0;
	for (; k < max; k++)
	{
		int u = 0;
		if (sscanf(s, "%f%n", &v[k], &u) != 1)
			break;
		s += u;
	}
	return k;
}

static void vh_load(void)
{
	if (vread && !strcmp(vpath, bot_vhead_file->string))
		return;
	vread = true;
	vloaded = false;
	Q_strlcpy(vpath, bot_vhead_file->string, sizeof(vpath));
	memset(vset, 0, sizeof(vset));
	if (!vpath[0])
		return;
	FILE *f = fopen(vpath, "r");
	if (!f)
	{
		gi.dprintf("VHEAD: can't open %s\n", vpath);
		return;
	}
	static char line[32768];
	static float v[VH_NV + 8];
	int rows = 0, np = 0, layout = 0, have_lat = 0, have_mq = 0;
	while (fgets(line, sizeof(line), f))
	{
		char key[16];
		int used = 0;
		if (line[0] == '#' || sscanf(line, "%15s%n", key, &used) != 1)
			continue;
		const char *s = line + used;
		if (!strcmp(key, "vhead"))
		{
			const int k = vh_readf(s, v, 7);
			layout = k == 7 && (int)v[0] == 1 && (int)v[1] == VH_KY && (int)v[2] == VH_NY && (int)v[3] == VH_KP && (int)v[4] == VH_NP &&
				(int)v[5] == VH_NQ && (int)v[6] == 0;
		}
		else if (!strcmp(key, "wy") && vh_readf(s, v, VH_NY + 2) == VH_NY + 2 && (int)v[0] >= 0 && (int)v[0] < VH_KY)
		{
			by_[(int)v[0]] = v[1];
			memcpy(wy[(int)v[0]], v + 2, sizeof(wy[0]));
			rows++;
		}
		else if (!strcmp(key, "wp") && vh_readf(s, v, VH_NP + 2) == VH_NP + 2 && (int)v[0] >= 0 && (int)v[0] < VH_KP)
		{
			bp[(int)v[0]] = v[1];
			memcpy(wp[(int)v[0]], v + 2, sizeof(wp[0]));
			rows++;
		}
		else if (!strcmp(key, "lat") && vh_readf(s, v, VH_KY + VH_KP) == VH_KY + VH_KP)
		{
			memcpy(vlat, v, sizeof(vlat));
			have_lat = 1;
		}
		else if (!strcmp(key, "mq0") && vh_readf(s, v, 15 * VH_NQ) == 15 * VH_NQ)
		{
			memcpy(mq0, v, sizeof(mq0));
			have_mq = 1;
		}
		else if (!strcmp(key, "p"))
		{
			char id[64];
			int u = 0;
			if (sscanf(s, "%63s%n", id, &u) != 1 || vh_readf(s + u, v, VH_NV) != VH_NV)
				continue;
			const int p = BOTLIB_PERSONA_Find(id);
			if (p <= 0 || p > VH_MAXP)
				continue;
			memcpy(vpv[p], v, sizeof(vpv[p]));
			vset[p] = true;
			np++;
		}
	}
	fclose(f);
	vloaded = layout && rows == VH_KY + VH_KP && have_lat && have_mq;
	gi.dprintf("VHEAD: %s: layout %s, heads %s, player vectors of %d personas\n", vpath, layout ? "ok" : "WRONG",
		rows == VH_KY + VH_KP && have_lat && have_mq ? "ok" : "MISSING", np);
}

// bot_vhead_file2: the turn (bit 64) and scoped (bit 256) tables
static void vh9_load(void)
{
	if (v9read && !strcmp(v9path, bot_vhead_file2->string))
		return;
	v9read = true;
	v9loaded = false;
	Q_strlcpy(v9path, bot_vhead_file2->string, sizeof(v9path));
	memset(tset, 0, sizeof(tset));
	memset(sset, 0, sizeof(sset));
	if (!v9path[0])
		return;
	FILE *f = fopen(v9path, "r");
	if (!f)
	{
		gi.dprintf("VHEAD: can't open %s\n", v9path);
		return;
	}
	static char line[16384];
	static float v[V9_NT * V9_TW + V9_NS + 8];
	int layout = 0, nt0 = 0, ns0 = 0, nq0 = 0, nt = 0, ns = 0;
	while (fgets(line, sizeof(line), f))
	{
		char key[16];
		int used = 0;
		if (line[0] == '#' || sscanf(line, "%15s%n", key, &used) != 1)
			continue;
		const char *s = line + used;
		if (!strcmp(key, "vh9"))
		{
			const int k = vh_readf(s, v, 6);
			layout = k == 6 && (int)v[0] == 1 && (int)v[1] == V9_NT && (int)v[2] == V9_TW && (int)v[3] == 4 && (int)v[4] == VH_KY && (int)v[5] == VH_NQ;
		}
		else if (!strcmp(key, "t0") && vh_readf(s, v, V9_TW + 1) == V9_TW + 1 && (int)v[0] >= 0 && (int)v[0] < V9_NT)
		{
			memcpy(v9t0[(int)v[0]], v + 1, sizeof(v9t0[0]));
			nt0++;
		}
		else if (!strcmp(key, "s0") && vh_readf(s, v, VH_KY + 1) == VH_KY + 1 && (int)v[0] >= 0 && (int)v[0] < 4)
		{
			memcpy(v9s0[(int)v[0]], v + 1, sizeof(v9s0[0]));
			ns0++;
		}
		else if (!strcmp(key, "q0") && vh_readf(s, v, VH_NQ + 1) == VH_NQ + 1 && (int)v[0] >= 0 && (int)v[0] < VH_KY)
		{
			memcpy(v9q0[(int)v[0]], v + 1, sizeof(v9q0[0]));
			nq0++;
		}
		else if (!strcmp(key, "t") || !strcmp(key, "s"))
		{
			char id[64];
			int u = 0;
			const qboolean t = key[0] == 't';
			const int need = t ? V9_NT * V9_TW : V9_NS;
			if (sscanf(s, "%63s%n", id, &u) != 1 || vh_readf(s + u, v, need) != need)
				continue;
			const int p = BOTLIB_PERSONA_Find(id);
			if (p <= 0 || p > VH_MAXP)
				continue;
			if (t)
			{
				memcpy(tpv[p], v, sizeof(tpv[p]));
				tset[p] = true;
				nt++;
			}
			else
			{
				memcpy(spv[p], v, sizeof(spv[p]));
				sset[p] = true;
				ns++;
			}
		}
	}
	fclose(f);
	v9loaded = layout && nt0 == V9_NT && ns0 == 4 && nq0 == VH_KY;
	gi.dprintf("VHEAD: %s: layout %s, pooled %s, turn tables of %d personas, scoped tables of %d\n", v9path, layout ? "ok" : "WRONG",
		nt0 == V9_NT && ns0 == 4 && nq0 == VH_KY ? "ok" : "MISSING", nt, ns);
}

static float vh_wrap(float d)
{
	return anglemod(d + 180.f) - 180.f;
}

static int col4(int c)
{
	return c == 0 ? 0 : c == 1 ? 1 : c <= 5 ? 2 : 3;
}

static int pc3(int c)
{
	return c <= 1 ? 0 : c <= 3 ? 1 : 2;
}

static int yclass(float dy, float last)
{
	const float a = fabsf(dy);
	int v = a < 0.05f ? 0 : a < 1.f ? 1 : a < 5.f ? 2 : a < 20.f ? 4 : a < 60.f ? 6 : 8;
	if (v >= 2 && v <= 6 && last != 0.f && (dy > 0.f ? 1.f : -1.f) != last)
		v++;
	return v;
}

static int pclass(float dp)
{
	const float a = fabsf(dp);
	const int c = a < 0.05f ? 0 : a < 1.f ? 1 : a < 5.f ? 2 : 4;
	return c >= 2 ? c + (dp > 0.f) : c;
}

static int pband(float p)
{
	static const float e[6] = { -20.f, -10.f, -3.f, 3.f, 10.f, 20.f };
	int b = 0;
	while (b < 6 && p > e[b])
		b++;
	return b;
}

static int ibin(float e, float last)
{
	const float a = fabsf(e);
	const int m = a < 1.f ? 0 : a < 5.f ? 1 : a < 20.f ? 3 : a < 60.f ? 5 : 7;
	return m > 0 && last != 0.f && (e > 0.f ? 1.f : -1.f) != last ? m + 1 : m;
}

static float vh_gauss(void)
{
	const float u = fmaxf(random(), 1e-6f), w = random();
	return sqrtf(-2.f * logf(u)) * cosf(2.f * (float)M_PI * w);
}

static int vh_draw(const float *lg, int k)
{
	float top = -1e30f, p[VH_KY], sum = 0.f;
	for (int i = 0; i < k; i++)
		top = lg[i] > top ? lg[i] : top;
	for (int i = 0; i < k; i++)
		sum += (p[i] = expf(lg[i] - top));
	float u = random() * sum;
	int c = 0;
	for (; c < k - 1 && u >= p[c]; c++)
		u -= p[c];
	return c;
}

// a step size in class k (0..8 yaw, 9..14 pitch) from the quantile points q (log-linear between them)
static float vh_mag(const float *q)
{
	const float u = random() * (VH_NQ - 1);
	int j = (int)u;
	if (j > VH_NQ - 2)
		j = VH_NQ - 2;
	const float f = u - j, lo = logf(fmaxf(q[j], 1e-3f)), hi = logf(fmaxf(q[j + 1], 1e-3f));
	return expf(lo + f * (hi - lo));
}

// v62spread: a yaw step size in class k from the player's quantiles q (pool q0), at most cap. bot_vhead_qk scales the player's
// log deviation from the pool (kept monotone and inside the class); bot_vhead_qtr 1 draws below the cap along the player's own
// curve instead of setting every draw past it to the cap (the same size for every player)
static float vh_ymag(const float *q, const float *q0, int k, float cap)
{
	static const float lo[VH_KY] = { 0.f, 0.05f, 1.f, 1.f, 5.f, 5.f, 20.f, 20.f, 60.f };
	static const float hi[VH_KY] = { 0.f, 1.f, 5.f, 5.f, 20.f, 20.f, 60.f, 60.f, 180.f };
	float qq[VH_NQ];
	const float g = bot_vhead_qk->value;
	if (g != 1.f && q != q0 && k > 0)
	{
		for (int j = 0; j < VH_NQ; j++)
		{
			const float l0 = logf(fmaxf(q0[j], 1e-3f));
			qq[j] = Q_clipf(expf(l0 + g * (logf(fmaxf(q[j], 1e-3f)) - l0)), lo[k], hi[k] * 0.999f);
			if (j && qq[j] < qq[j - 1])
				qq[j] = qq[j - 1];
		}
		q = qq;
	}
	if (bot_vhead_qtr->value <= 0.f || cap >= q[VH_NQ - 1])
		return fminf(vh_mag(q), cap);
	if (cap <= q[0])
		return cap;
	int j = 0;
	while (j < VH_NQ - 2 && q[j + 1] <= cap)
		j++;
	const float a = logf(fmaxf(q[j], 1e-3f)), b = logf(fmaxf(q[j + 1], 1e-3f));
	const float umax = j + (b > a ? Q_clipf((logf(cap) - a) / (b - a), 0.f, 1.f) : 0.f);
	const float u = random() * umax;
	int i = (int)u;
	if (i > VH_NQ - 2)
		i = VH_NQ - 2;
	const float f = u - i, l1 = logf(fmaxf(q[i], 1e-3f)), l2 = logf(fmaxf(q[i + 1], 1e-3f));
	return fminf(expf(l1 + f * (l2 - l1)), cap);
}

static void vh_stats(void)
{
	if (!(BOTLIB_VHeadBits() & VH_STATS) || level.framenum < vnext)
		return;
	if (vnext && vstat[VHS_FRAMES])
	{
		gi.dprintf("VHEAD: map %s frames %lu draws %lu pitch %lu | off: seen %lu fire %lu react %lu link %lu zoom %lu water %lu | threat-cone %lu masked-away %lu outside-cone %lu lag-handback %lu | "
			"no vector %lu yield %lu narrow %lu | commanded=executed %.3f executed=realized %.3f (n %lu) | masked %.3f | cost %.2f us a draw\n", level.mapname, vstat[VHS_FRAMES], vstat[VHS_DRAWS], vstat[VHS_PDRAWS],
			vstat[VHS_SEEN], vstat[VHS_FIRE], vstat[VHS_REACT], vstat[VHS_LINK], vstat[VHS_ZOOM], vstat[VHS_WATER], vstat[VHS_THREAT], vstat[VHS_CUT], vstat[VHS_HOLDOUT], vstat[VHS_LAG],
			vstat[VHS_NOVEC], vstat[VHS_YIELD], vstat[VHS_TCC], vstat[VHS_DRAWS] ? (double)vstat[VHS_EXEC_EQ] / vstat[VHS_DRAWS] : 0.0, vstat[VHS_REAL_N] ? (double)vstat[VHS_REAL_EQ] / vstat[VHS_REAL_N] : 0.0,
			vstat[VHS_REAL_N], vstat[VHS_DRAWS] ? vmasked / vstat[VHS_DRAWS] : 0.0, vstat[VHS_DRAWS] ? vcost_ns / 1000.0 / vstat[VHS_DRAWS] : 0.0);
		char b[3][160];
		for (int r = 0; r < 3; r++)
		{
			int n = 0;
			for (int k = 0; k < VH_KY; k++)
				n += Q_scnprintf(b[r] + n, sizeof(b[r]) - n, " %lu", vcls[r][k]);
		}
		gi.dprintf("VHEAD classes: commanded%s | executed%s | realized%s\n", b[0], b[1], b[2]);
		char c[VH_KY * 80];
		int n = 0;
		for (int i = 0; i < VH_KY; i++)
		{
			n += Q_scnprintf(c + n, sizeof(c) - n, " [");
			for (int k = 0; k < VH_KY; k++)
				n += Q_scnprintf(c + n, sizeof(c) - n, k ? " %lu" : "%lu", vconf[i][k]);
			n += Q_scnprintf(c + n, sizeof(c) - n, "]");
		}
		gi.dprintf("VHEAD executed->realized:%s\n", c);
		if (BOTLIB_VHeadBits() & (VH_TURN | VH_SCOPE | VH_JGATE | VH_JOPEN | VH_PTGT))
			gi.dprintf("VHEAD9: map %s turn steps %lu turns %lu long %lu | scoped draws %lu | water %lu | joint rests %lu gated %lu | pitch no bearing %lu\n", level.mapname,
				vstat[VHS_TURN], vstat[VHS_TURNS], vstat[VHS_TLONG], vstat[VHS_SCOPED], vstat[VHS_WATER], vstat[VHS_JREST], vstat[VHS_JGATED], vstat[VHS_PNOTGT]);
		if (BOTLIB_VHeadBits() & VH_SCOPE)
		{
			char z[3][160];
			const unsigned long *zr[3] = { vscl[0], vscl[1], vzreal };
			for (int r = 0; r < 3; r++)
			{
				int n = 0;
				for (int k = 0; k < VH_KY; k++)
					n += Q_scnprintf(z[r] + n, sizeof(z[r]) - n, " %lu", zr[r][k]);
			}
			gi.dprintf("VHEAD9 scoped: lag-handback %lu | commanded%s | executed%s | realized, every scoped sample%s\n", vzlag, z[0], z[1], z[2]);
		}
	}
	memset(vstat, 0, sizeof(vstat));
	memset(vconf, 0, sizeof(vconf));
	memset(vcls, 0, sizeof(vcls));
	memset(vscl, 0, sizeof(vscl));
	memset(vzreal, 0, sizeof(vzreal));
	vzlag = 0;
	vcost_ns = vmasked = 0.0;
	vnext = level.framenum + 60 * HZ;
}

// bot_vhead_fs: line of sight as the gate's LOS replay has it (eye at origin + 22 to the other's eye or chest, walls only)
static qboolean vh_los(edict_t *self, const vec3_t eye, const edict_t *e)
{
	vec3_t to;
	for (int k = 0; k < 2; k++)
	{
		VectorCopy(e->s.origin, to);
		to[2] += k ? 11.f : 22.f;
		const trace_t tr = gi.trace(eye, NULL, NULL, to, self, CONTENTS_SOLID | CONTENTS_WINDOW);
		if (tr.fraction >= 1.f)
			return true;
	}
	return false;
}

// bot_vhead_fs: keeps the last samples' records; at a first sight prints them with the view's offset from the enemy
static void vh_fs(edict_t *self, vh_state_t *s)
{
	vh_fsrec_t r = s->fcur;
	if (s->fcur_frame != level.framenum - 1)
	{
		memset(&r, 0, sizeof(r));
		r.rsn = -1;	// the HL filter did not run on the last sample (a fight, the onset, a ladder, water)
		r.src = -1;
	}
	memmove(s->fr, s->fr + 1, sizeof(s->fr[0]) * (VH_FSN - 1));
	s->fr[VH_FSN - 1] = r;
	const int prev = s->fs_prev_frame;
	s->fs_prev_frame = level.framenum;
	const int rf = BOTLIB_RoundFrames();
	if (!IS_ALIVE(self) || !team_round_going || lights_camera_action > 0 || rf <= 0)
	{
		s->fs_vis = false;
		return;
	}
	const int team = self->client->resp.team;
	vec3_t eye;
	VectorCopy(self->s.origin, eye);
	eye[2] += 22.f;
	const edict_t *best = NULL;
	float bd = 1e9f;
	for (int i = 1; i <= game.maxclients; i++)
	{
		const edict_t *e = g_edicts + i;
		if (e == self || !e->inuse || !e->client || e->client->resp.team == NOTEAM || e->client->resp.team == team || !IS_ALIVE(e))
			continue;
		if (!vh_los(self, eye, e))
			continue;
		const float d = sqrtf((e->s.origin[0] - eye[0]) * (e->s.origin[0] - eye[0]) + (e->s.origin[1] - eye[1]) * (e->s.origin[1] - eye[1]));
		if (d < bd)
		{
			bd = d;
			best = e;
		}
	}
	const qboolean vis = best != NULL, was = s->fs_vis && prev == level.framenum - 1;
	const int start = level.framenum - rf;
	const qboolean long_gap = s->fs_vis_frame < start || (level.framenum - 1 - s->fs_vis_frame) >= HZ;
	if (vis && !was && long_gap && rf * FRAMETIME >= 0.1f && prev == level.framenum - 1)
	{
		const float dx = best->s.origin[0] - eye[0], dy = best->s.origin[1] - eye[1], dz = best->s.origin[2] + 11.f - eye[2];
		const float ty = RAD2DEG(atan2f(dy, dx)), tp = RAD2DEG(atan2f(dz, sqrtf(dx * dx + dy * dy)));
		const float vy = self->s.angles[YAW], vp = -vh_wrap(self->client->v_angle[PITCH]);
		const float c = cosf(DEG2RAD(vp)) * cosf(DEG2RAD(tp)) * cosf(DEG2RAD(vy - ty)) + sinf(DEG2RAD(vp)) * sinf(DEG2RAD(tp));
		const float off = RAD2DEG(acosf(Q_clipf(c, -1.f, 1.f)));
		const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
		char h[VH_FSN * 40];
		int n = 0;
		for (int k = 0; k < VH_FSN; k++)
		{
			const vh_fsrec_t *q = &s->fr[k];
			n += Q_scnprintf(h + n, sizeof(h) - n, " %d/%d/%d/%d/%.1f/%.1f", q->src, q->rsn, q->thr, q->own, q->e,
				q->rsn >= 0 ? fabsf(vh_wrap(q->tgt - ty)) : -1.f);
		}
		gi.dprintf("VHFS %s cl %d rt %.1f off %.2f ye %.2f pe %.2f d %.0f sp %.0f z %d see %d ld %d |%s\n", level.mapname, (int)(self - g_edicts),
			rf * FRAMETIME, off, fabsf(vh_wrap(vy - ty)), fabsf(vp - tp), bd, sp, self->client->ps.fov < 80.f, self->bot.see_enemies ? 1 : 0,
			s->last_draw > 0 ? level.framenum - s->last_draw : -1, h);
	}
	s->fs_vis = vis;
	if (vis)
		s->fs_vis_frame = level.framenum;
}

// HL filter, every sample it runs (bot_vhead_fs): the look source, the threat flag and what the head did
void BOTLIB_VHeadFsMark(edict_t *self, int src, const float target[2], qboolean threat, int own)
{
	const int cn = (int)(self - g_edicts);
	if (cn <= 0 || cn > MAX_CLIENTS || !self->client)
		return;
	vh_state_t *s = &vs[cn];
	if (s->fcur_frame != level.framenum)
		s->fcur.rsn = VR_OFF;	// the head did not run (bot_vhead 0)
	s->fcur.src = (signed char)src;
	s->fcur.thr = threat ? 1 : 0;
	s->fcur.own = (signed char)own;
	s->fcur.e = vh_wrap(target[0] - self->s.angles[YAW]);
	s->fcur.tgt = target[0];
	s->fcur_frame = level.framenum;
}

// Every frame before the view filter: the realized view change of the last sample feeds the history
int BOTLIB_VHeadFsVis(edict_t *self, int *vis_frame)
{
	const int cn = (int)(self - g_edicts);
	if (!bot_vhead_fs || !bot_vhead_fs->value || cn <= 0 || cn > MAX_CLIENTS || vs[cn].fs_prev_frame != level.framenum)
		return -1;
	*vis_frame = vs[cn].fs_vis_frame;
	return vs[cn].fs_vis ? 1 : 0;
}

void BOTLIB_VHeadNote(edict_t *self)
{
	const int bits = BOTLIB_VHeadBits();
	const int cn = (int)(self - g_edicts);
	if (cn <= 0 || cn > MAX_CLIENTS || !self->client)
		return;
	vh_state_t *s = &vs[cn];
	if (bot_vhead_fs->value)
		vh_fs(self, s);
	if (bits & VH_JWATER)
	{
		const bot_aim_state_t *a = &self->bot.aim;
		const int cur = self->bot.current_node;
		if (self->waterlevel >= 1 || a->was_in_water || a->water_exit_valid || a->water_blind || (cur >= 0 && cur < numnodes && nodes[cur].type == NODE_WATER))
			s->water_frame = level.framenum;
	}
	if (!(bits & (VH_YAW | VH_PITCH)))
		return;
	const float yaw = self->s.angles[YAW], pitch = vh_wrap(self->client->v_angle[PITCH]);
	if (IS_ALIVE(self) && s->prev_frame == level.framenum - 1)
	{
		const float dy = vh_wrap(yaw - s->prev_yaw);
		const int yc = yclass(dy, s->last_sign);
		if (s->cmd_frame == level.framenum - 1)
		{
			vstat[VHS_REAL_N]++;
			vstat[VHS_REAL_EQ] += yc == s->exec_y;
			vconf[s->exec_y][yc]++;
			vcls[2][yc]++;
		}
		if (self->client->ps.fov < 80.f && !self->bot.see_enemies)
			vzreal[yc]++;	// bit 256's counters: every scoped out-of-sight sample, whoever moved the view
		s->p2c4 = col4(s->p1);
		s->p1 = yc;
		s->q1 = pclass(pitch - s->prev_pitch);
		if (fabsf(dy) >= 1.f)
			s->last_sign = dy > 0.f ? 1.f : -1.f;
	}
	else
	{
		s->p1 = 0;
		s->p2c4 = 0;
		s->q1 = 0;
		s->last_sign = 0.f;
		s->out_run = 0;
	}
	s->prev_yaw = yaw;
	s->prev_pitch = pitch;
	s->prev_frame = level.framenum;
}

static int vh_man(edict_t *self)
{
	int mates = 0, foes = 0;
	const int team = self->client->resp.team;
	for (int i = 1; i <= game.maxclients; i++)
	{
		edict_t *e = g_edicts + i;
		if (e == self || !e->inuse || !e->client || e->client->resp.team == NOTEAM || e->deadflag != DEAD_NO || e->health <= 0)
			continue;
		if (e->client->resp.team == team)
			mates++;
		else
			foes++;
	}
	const int m = mates + 1 - foes;
	return (m < -2 ? -2 : m > 2 ? 2 : m) + 2;
}

// The HL filter's target (yaw, pitch) this sample; threat: the target is a bearing an enemy may come from. Returns the axes the
// head owns this sample (1 yaw, 2 pitch) and their steps.
// a source mask (bits 0-14 VS_, 15 the path turns within `within` u, not tested when within is 0) names this sample
static qboolean vh_srcmask(edict_t *self, int mask, int src, float within)
{
	if (src >= 0 && src < 15 && (mask & (1 << src)))
		return true;
	return (mask & (1 << 15)) && within > 0.f && BOTLIB_CloneXCornerNear(self, Q_clipf(within, 32.f, 1200.f));
}

// bit 16384: water within 1 s behind or two path nodes ahead
static qboolean vh_water_near(edict_t *self, vh_state_t *s)
{
	const int nn = self->bot.next_node;
	if (s->water_frame > 0 && level.framenum - s->water_frame < HZ)
		return true;
	if (nn >= 0 && nn < numnodes && nodes[nn].type == NODE_WATER)
		return true;
	const bot_t *b = &self->bot;
	for (int i = b->node_list_current; i >= 0 && i < b->node_list_count && i < b->node_list_current + 2 && i < MAX_NODELIST; i++)
	{
		const int nd = b->node_list[i];
		if (nd >= 0 && nd < numnodes && nodes[nd].type == NODE_WATER)
			return true;
	}
	return false;
}

int BOTLIB_VHeadStep(edict_t *self, const float target[2], qboolean threat, int src, float step[2])
{
	const int bits = BOTLIB_VHeadBits();
	const int cn = (int)(self - g_edicts);
	step[0] = step[1] = 0.f;
	if (!(bits & (VH_YAW | VH_PITCH)) || cn <= 0 || cn > MAX_CLIENTS || !self->client || !IS_ALIVE(self) || !team_round_going || lights_camera_action > 0)
		return 0;
	vh_state_t *s = &vs[cn];
	s->fcur.rsn = VR_OFF;
	s->fcur_frame = level.framenum;
	vh_load();
	if (!vloaded)
		return 0;
	if (bits & (VH_TURN | VH_SCOPE))
		vh9_load();
	vh_stats();
	bot_aim_state_t *a = &self->bot.aim;
	vstat[VHS_FRAMES]++;
	if (self->bot.see_enemies)
	{
		vstat[VHS_SEEN]++;
		s->fcur.rsn = VR_SEEN;
		return 0;
	}
	if ((self->client->buttons & BUTTON_ATTACK) || self->client->weaponstate == WEAPON_FIRING ||
		(a->last_fire_frame > 0 && (level.framenum - a->last_fire_frame) * FRAMETIME < 0.3f))
	{
		vstat[VHS_FIRE]++;
		s->fcur.rsn = VR_FIRE;
		return 0;
	}
	const float since = a->last_seen_frame > 0 ? (level.framenum - a->last_seen_frame) * FRAMETIME : 1e9f;
	if (since < bot_vhead_react->value)
	{
		vstat[VHS_REACT]++;
		s->fcur.rsn = VR_REACT;
		return 0;
	}
	const int nn = self->bot.next_node, cur = self->bot.current_node;
	if (self->bot.touching_ladder || self->waterlevel > 1 || (nn >= 0 && nn < numnodes && nodes[nn].type != NODE_MOVE) ||
		(cur >= 0 && cur < numnodes && nodes[cur].type == NODE_LADDER))
	{
		vstat[VHS_LINK]++;
		s->fcur.rsn = VR_LINK;
		return 0;
	}
	const qboolean zoom = self->client->ps.fov < 80.f;
	if (zoom && !((bits & VH_SCOPE) && v9loaded && (bits & VH_YAW)))
	{
		vstat[VHS_ZOOM]++;
		s->turn_k = 0;
		s->fcur.rsn = VR_ZOOM;
		return 0;
	}
	if (self->waterlevel >= 1 || a->was_in_water || a->water_exit_valid || a->water_blind ||
		(cur >= 0 && cur < numnodes && nodes[cur].type == NODE_WATER))
	{
		vstat[VHS_WATER]++;	// counted with or without bit 64: how often the head draws in or at the water
		if (bits & VH_WATER)
		{
			s->turn_k = 0;
			s->fcur.rsn = VR_WATER;
			return 0;
		}
	}
	const float sp2d = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	if (threat && bot_vhead_yield->value > 0.f && (bits & VH_YAW) &&
		vh_srcmask(self, (int)bot_vhead_ysrc->value, src, sp2d >= 100.f ? sp2d * bot_vhead_yield->value : 0.f))
	{
		vstat[VHS_YIELD]++;
		s->fcur.rsn = VR_YIELD;
		s->out_run = 0;
		s->turn_k = 0;
		return 0;
	}
	struct timespec t0, t1;
	if (bits & VH_STATS)
		clock_gettime(CLOCK_MONOTONIC, &t0);
	const int p = self->bot.skill.persona;
	const float *pv = p > 0 && p <= VH_MAXP && vset[p] ? vpv[p] : NULL;
	vstat[VHS_NOVEC] += pv == NULL;
	if (!s->lat_set || level.framenum < s->lat_frame)
	{
		for (int k = 0; k < VH_KY + VH_KP; k++)
			s->lat[k] = (bits & VH_LATENT) ? vh_gauss() * vlat[k] * bot_vhead_lat->value : 0.f;
		s->lat_set = true;
	}
	s->lat_frame = level.framenum;
	const float pvk = threat && bot_vhead_pvkt->value >= 0.f ? bot_vhead_pvkt->value : bot_vhead_pvk->value;

	// context, as an/rowsv8.py codes it
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1] + self->velocity[2] * self->velocity[2]);
	const float yaw = self->s.angles[YAW], pitch = vh_wrap(self->client->v_angle[PITCH]);
	const int spd = sp < 40.f ? 0 : sp < 230.f ? 1 : sp < 330.f ? 2 : 3;
	int head = 0;
	if (sp >= 40.f)
	{
		const float off = fabsf(vh_wrap(RAD2DEG(atan2f(self->velocity[1], self->velocity[0])) - yaw));
		head = off < 30.f ? 0 : off < 90.f ? 1 : 2;
	}
	const int sc = since < 1.f ? 1 : since < 3.f ? 2 : since < 10.f ? 3 : 4;
	const float rts = BOTLIB_RoundFrames() * FRAMETIME;
	const int rt = rts < 5.f ? 0 : rts < 15.f ? 1 : rts < 40.f ? 2 : 3;
	const int man = vh_man(self);
	const int hp = self->health <= 30 ? 0 : self->health <= 60 ? 1 : 2;
	const gitem_t *w = self->client->weapon;
	const int gun = w == FindItemByNum(M4_NUM) ? 0 : w == FindItemByNum(SNIPER_NUM) ? 1 : 2;
	int owned = 0;

	const float e = vh_wrap(target[0] - yaw);
	float cone = threat ? bot_vhead_tcone->value : bot_vhead_cone->value;
	if (threat && bot_vhead_tcc->value > 0.f && vh_srcmask(self, (int)bot_vhead_tccsrc->value, src, bot_vhead_corner->value))
	{
		cone = bot_vhead_tcc->value;
		vstat[VHS_TCC]++;
	}
	vstat[VHS_THREAT] += threat;
	int yc = s->p1;
	if (bits & VH_YAW)
	{
		if ((bits & VH_TURN) && v9loaded && !zoom)
		{
			// bit 64: a turn toward a target bot_vhead_tmin deg+ away, outside the cone, is the head's
			const float tmin = fmaxf(bot_vhead_tmin->value, cone);
			if (s->turn_k > 0 && (fabsf(e) <= cone || fabsf(vh_wrap(target[0] - s->turn_tgt)) > tmin))
				s->turn_k = 0;	// inside the cone (the regular head and its mask from here) or a new target (a new turn)
			if (s->turn_k == 0 && fabsf(e) >= tmin)
			{
				s->turn_k = 1;
				s->turn_d = fabsf(e);
				s->turn_tgt = target[0];
				vstat[VHS_TURNS]++;
			}
			if (s->turn_k > 0)
			{
				if (s->turn_k > (int)bot_vhead_tlen->value)
				{
					vstat[VHS_TLONG]++;	// too long: today's filter brings the view in
					goto pitch;
				}
				const float *tt = pv && tset[p] ? tpv[p] : v9t0[0];
				const int cell = (s->turn_d < 45.f ? 0 : s->turn_d < 90.f ? 1 : 2) * 4 + (s->turn_k > 4 ? 3 : s->turn_k - 1);
				const float *tc = tt + cell * V9_TW;
				float st = 0.f;
				if (random() >= tc[0])
				{
					const float u = random() * (VH_NQ - 1);
					int j = (int)u;
					if (j > VH_NQ - 2)
						j = VH_NQ - 2;
					const float c = tc[1 + j] + (u - j) * (tc[2 + j] - tc[1 + j]);
					st = Q_clipf(c * e, -180.f, 180.f);
				}
				s->turn_k++;
				s->out_run = 0;
				yc = yclass(st, s->last_sign);
				vstat[VHS_TURN]++;
				s->cmd_y = s->exec_y = yc;
				s->cmd_frame = level.framenum;
				step[0] = st;
				owned |= 1;
				goto pitch;
			}
		}
		if (fabsf(e) > cone)
			s->out_run++;
		else
			s->out_run = 0;
		const int lagv = threat && bot_vhead_tlag->value >= 0.f ? (int)bot_vhead_tlag->value : (int)bot_vhead_lag->value;
		if (s->out_run > lagv || (threat && bot_vhead_tjump->value > 0.f && fabsf(e) > bot_vhead_tjump->value))
		{
			vstat[VHS_LAG]++;	// today's filter brings the view into the cone
			s->fcur.rsn = VR_LAG;
			vzlag += zoom;
			goto pitch;
		}
		const int fi = ibin(e, s->last_sign);
		const int fi3 = fi == 0 ? 0 : fi <= 4 ? 1 : 2;
		int c[12], n = 0;
		c[n++] = s->p1;
		c[n++] = 9 + s->p2c4 * 4 + col4(s->p1);
		c[n++] = 25 + spd * 3 + head;
		c[n++] = 37 + sc;
		c[n++] = 42 + rt;
		c[n++] = 46 + man;
		c[n++] = 51 + hp;
		c[n++] = 54 + gun;
		c[n++] = 57;	// trigger up
		c[n++] = 59 + fi;
		c[n++] = 68 + fi * 4 + col4(s->p1);
		float lg[VH_KY], top = -1e30f;
		const float *sv = zoom ? (pv && sset[p] ? spv[p] : v9s0[0]) : NULL;
		for (int k = 0; k < VH_KY && sv; k++)
		{
			// bit 256: scoped, the player's own scoped classes given the last class
			lg[k] = logf(fmaxf(sv[col4(s->p1) * VH_KY + k], 1e-6f)) + s->lat[k];
			top = lg[k] > top ? lg[k] : top;
		}
		for (int k = 0; k < VH_KY && !sv; k++)
		{
			float z = by_[k];
			for (int j = 0; j < n; j++)
				z += wy[k][c[j]];
			if (pv)
				z += (bot_vhead_pvks->value >= 0.f && ((int)bot_vhead_pvksm->value & (1 << k)) ? bot_vhead_pvks->value : pvk) *
					(pv[k * VH_PY] + pv[k * VH_PY + 1 + col4(s->p1)] + pv[k * VH_PY + 5 + fi3]);
			lg[k] = z + s->lat[k];
			top = lg[k] > top ? lg[k] : top;
		}
		// each class's direction this sample: same / reversed against the last step, 60+ toward the target, micro either way
		const float tow = e != 0.f ? (e > 0.f ? 1.f : -1.f) : (random() < 0.5f ? 1.f : -1.f);
		const float lst = s->last_sign != 0.f ? s->last_sign : tow;
		const float rnd = random() < 0.5f ? 1.f : -1.f;
		const float sg[VH_KY] = { 1.f, rnd, lst, -lst, lst, -lst, lst, -lst, tow };
		static const float lo[VH_KY] = { 0.f, 0.05f, 1.f, 1.f, 5.f, 5.f, 20.f, 20.f, 60.f };
		// the veto as a mask: a class whose smallest step would take the view more than the cone off the target (or, outside the
		// cone, further off it) is not drawn; a size is capped at the cone's edge. So what is drawn is executed.
		const float off0 = -e, lc = fmaxf(cone, fabsf(off0));
		const float mmax_p = lc - off0, mmax_m = lc + off0;
		float pr[VH_KY], mm[VH_KY], sum = 0.f, sum_all = 0.f;
		for (int k = 0; k < VH_KY; k++)
		{
			mm[k] = sg[k] > 0.f ? mmax_p : mmax_m;
			// off a threat bearing by more than its cone (bit 8): no rest or micro step either, the view turns back now
			const qboolean back = (bits & VH_BACK) && threat && fabsf(e) > cone;
			const qboolean ok = back ? (k >= 2 && sg[k] == tow && mm[k] >= lo[k]) : (k == 0 || mm[k] >= fmaxf(lo[k], 0.05f));
			const float pk = expf(lg[k] - top);
			sum_all += pk;
			pr[k] = ok ? pk : 0.f;
			sum += pr[k];
		}
		if (sum <= 0.f)
		{
			vstat[VHS_LAG]++;
			s->fcur.rsn = VR_LAG;
			goto pitch;
		}
		const float u = random();
		int cmd = 0, yd = 0;
		{
			float w = u * sum_all, acc = 0.f;
			for (; cmd < VH_KY - 1; cmd++)
			{
				acc += expf(lg[cmd] - top);
				if (w < acc)
					break;
			}
			w = u * sum;
			acc = 0.f;
			for (; yd < VH_KY - 1; yd++)
			{
				acc += pr[yd];
				if (w < acc && pr[yd] > 0.f)
					break;
			}
		}
		while (yd > 0 && pr[yd] <= 0.f)
			yd--;	// float rounding at the top end: the last allowed class (still is always allowed)
		vmasked += 1.0 - sum / fmaxf(sum_all, 1e-20f);
		const float *q = sv ? (pv && sset[p] ? spv[p] + 4 * VH_KY + yd * VH_NQ : v9q0[yd]) : pv ? pv + VH_KY * VH_PY + VH_KP * VH_PP + yd * VH_NQ : mq0[yd];
		vstat[VHS_SCOPED] += sv != NULL;

		const float mag = sv ? fminf(vh_mag(q), fmaxf(mm[yd], 0.f)) : vh_ymag(q, mq0[yd], yd, fmaxf(mm[yd], 0.f));
		const float st = yd == 0 ? 0.f : mag * sg[yd];
		vstat[VHS_CUT] += yd != cmd;
		vstat[VHS_HOLDOUT] += fabsf(e) > cone;
		yc = yclass(st, s->last_sign);
		if (sv)
		{
			vscl[0][cmd]++;
			vscl[1][yc]++;
		}
		vstat[VHS_DRAWS]++;
		vstat[VHS_EXEC_EQ] += yc == cmd;	// the unmasked draw (same random number) against what is executed
		vcls[0][cmd]++;
		vcls[1][yc]++;
		s->cmd_y = cmd;
		s->exec_y = yc;
		s->cmd_frame = level.framenum;
		step[0] = st;
		owned |= 1;
		s->fcur.rsn = VR_DRAW;
		s->last_draw = level.framenum;
		s->tag_frame = level.framenum;
		s->tag = (fabsf(e) > cone ? 3 : threat ? 2 : 1) + (yd != cmd ? 4 : 0);
		if ((bits & VH_JOINT) && !(bits & VH_PITCH) && yd == 0 && random() < bot_vhead_prest->value)
		{
			// bit 1024: only with the pitch near today's target; bit 4096: not while standing out of cover
			if (((bits & VH_JGATE) && fabsf(vh_wrap(target[1] - pitch)) >= bot_vhead_prerr->value) ||
				((bits & VH_JOPEN) && sp < 40.f && !BOTLIB_AIM_CoverState(self)) || ((bits & VH_JWATER) && vh_water_near(self, s)))
				vstat[VHS_JGATED]++;
			else
			{
				owned |= 4;	// the pitch rests with the yaw this sample
				vstat[VHS_JREST]++;
			}
		}
	}
pitch:
	float ptp = vh_wrap(target[1]), ppc = bot_vhead_pcone->value, pref = 0.f;
	qboolean pown = (bits & VH_PITCH) && !zoom;
	if (pown && (bits & VH_PTGT))
	{
		bot_sight_t cand[BOT_SIGHT_K];
		const int nc = BOTLIB_SIGHT_Lookup(self->s.origin, 0, cand);
		int best = -1;
		float bd = bot_vhead_pyaw->value;
		for (int i = 0; i < nc; i++)
		{
			const float d = fabsf(vh_wrap(cand[i].yaw - target[0]));
			if (d < bd)
			{
				bd = d;
				best = i;
			}
		}
		if (best < 0)
		{
			vstat[VHS_PNOTGT]++;
			pown = false;
		}
		else
		{
			ptp = -Q_clipf(cand[best].elev, -20.f, 15.f);
			ppc = bot_vhead_pcone2->value;
			pref = ptp;
		}
	}
	if (pown)
	{
		const int pb = pband(pitch - pref);
		const int y4 = col4(yc);
		int c[10], n = 0;
		c[n++] = s->q1;
		c[n++] = 6 + pb;
		c[n++] = 13 + pb * 3 + pc3(s->q1);
		c[n++] = 34 + y4 * 3 + pc3(s->q1);
		c[n++] = 46 + yc;
		c[n++] = 55 + spd;
		c[n++] = 59 + sc;
		c[n++] = 64 + gun;
		c[n++] = 67;
		c[n++] = 69 + rt;
		float lg[VH_KP];
		for (int k = 0; k < VH_KP; k++)
		{
			float z = bp[k];
			for (int j = 0; j < n; j++)
				z += wp[k][c[j]];
			if (pv)
			{
				const float *pp = pv + VH_KY * VH_PY + k * VH_PP;
				z += pvk * (pp[0] + pp[1 + pb] + pp[8 + y4]);
			}
			lg[k] = z + s->lat[VH_KY + k];
		}
		const int q = vh_draw(lg, VH_KP);
		const float *qq = pv ? pv + VH_KY * VH_PY + VH_KP * VH_PP + (9 + q) * VH_NQ : mq0[9 + q];
		const float mag = q == 0 ? 0.f : vh_mag(qq);
		const float sgn = q == 1 ? (random() < 0.5f ? 1.f : -1.f) : (q % 2 == 1 ? 1.f : -1.f);
		float np_ = Q_clipf(pitch + mag * sgn, ptp - ppc, ptp + ppc);
		np_ = Q_clipf(np_, -89.f, 89.f);
		step[1] = np_ - pitch;
		vstat[VHS_PDRAWS]++;
		owned |= 2;
	}
	if (bits & VH_STATS)
	{
		clock_gettime(CLOCK_MONOTONIC, &t1);
		vcost_ns += (t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec);
	}
	return owned;
}

// bot_tele_own: why the head did or did not draw this sample (VR_, -1 = it did not run) and the draw's tag (0 = none)
int BOTLIB_VHeadOwnTag(edict_t *self, int *rsn)
{
	const int cn = (int)(self - g_edicts);
	*rsn = -1;
	if (cn <= 0 || cn > MAX_CLIENTS)
		return 0;
	const vh_state_t *s = &vs[cn];
	if (s->fcur_frame == level.framenum)
		*rsn = s->fcur.rsn;
	return s->tag_frame == level.framenum ? s->tag : 0;
}

// the path look with a corner on the path within bot_vhead_corner u ahead counts as a threat bearing
qboolean BOTLIB_VHeadCornerNear(edict_t *self)
{
	if (!(BOTLIB_VHeadBits() & VH_YAW) && !bot_vhead_fs->value)
		return false;
	return BOTLIB_CloneXCornerNear(self, Q_clipf(bot_vhead_corner->value, 0.f, 1200.f));
}
