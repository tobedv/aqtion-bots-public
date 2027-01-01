// botlib_mover.c -- bot_mover (bits, default 0 = off; v5 clone track round 7, v5clone7): the learned mover.
//
// One shared model with a player vector (round 6's offline mover, an/mover7.py) picks at 10 Hz, from what the bot honestly has,
// the move a person would make next: still, or a speed class (40-230, 230-330, 330+ u/s) times a direction against the view
// (forward, sideways, back), whether it is airborne, and whether it crouches. The draw is a choice among moves the directors can
// already ask for (stop, walk, run, hop, the fight legs); it never writes velocities. It runs after the rule and model directors
// and before the arbiter, so bot_fightmove's hit dodge, bot_cover, the edge strafe, and after them the ledge, link, water, stuck
// and fall guards still overrule it. Links that are not plain walking, ladders, water, the countdown, sniper and bandage holds
// stay with today's code.
//
// The table (bot_mover_file, built outside git from the roster: an/mover7.py export) holds three logistic heads over one-hot
// inputs and, per persona id, the player vector: a bias per class and its interaction with the last move (still / walk / run /
// fast). A persona without a row plays the shared model. Inputs: the last two drawn moves, the last drawn air and crouch, samples
// since the last drawn airborne sample, the nearest enemy in view (none, <500, 500-1000, 1000+ u), time since sight, health,
// round time, mates against enemies alive, gun class, the trigger this sample, a hit in the last second.
//
//  1 = alone (no enemy in view): still (a stop of one sample, renewed while the draw stays still), walk, run or hop chain, crouch
//  2 = enemy in view: the fight legs; still holds a sample, forward / back / sideways legs at the drawn speed (sideways keeps its
//      side while the draw stays sideways, reversing on today's leg timing), crouch; a hop chain when not shooting
//  4 = the mover owns the directors' holds: a moving draw lifts a hold of the rule or model director (not a sniper's or a
//      bandage's); without it the mover only adds its stops to theirs
//  8 = a per-game latent: at map start each class's bias moves by a draw from people's between-game spread (x bot_mover_lat)
// 16 = the classes are outcomes, not commands: people's walk and still samples are mostly the slowing into and out of their runs,
//      which the bot's own physics already makes. A walk becomes a walk command after bot_mover_walkn walk draws in a row (3), a
//      stop after bot_mover_stilln still draws (2); a lone one keeps the command before it. A chain under way is not ended. A crouch on the ground needs a stop, or 3 crouched walk draws (people's
//      moving crouch is mostly in the air)
// 32 = while the trigger is down (or in the 0.7 s after) the burst crouch stays the directors' (people crouch on 67% of M4
//      firing frames; the gate of bit 16 took the bots' burst crouch away and M4 hits per shot fell 0.144 -> 0.136)
// 64 = only the player's own difference from the average person: every sample the same random numbers draw from the shared
//      model alone (no player vector, no latent). Where the two agree the directors' choice stands (today's bots are tuned
//      to people's average); where the player's draw differs, the mover asks for the player's move, and keeps asking while the
//      player's draw stays in that class (a stop lasts as long as the player's still run). The same for the crouch, the fight
//      legs' direction and hop starts (a crouch on the ground only standing or walking: people's moving crouch is mostly in
//      the air). Bit 16's gates are not used with it
// 256 = with 64: the bots already stand more than people (still_frac +1.0 SD) and the player's differences only came on top
//      (still20 +0.008, speed alone -16 u/s). A hold of the directors' (not a sniper's, a bandage's or the edge's) is lifted
//      whenever the player's draw is moving; a walk episode acts after bot_mover_walkn walk draws; a crouch on the ground only
//      standing
// 128 = counters (a BOTMOVER console line a minute)
// 512 = with 64 (v64fit): a stop's length is drawn per player, apart from the still class. A still episode starts as with 64 (the
//      player's draw still where the shared one moves); its length in samples is a geometric draw whose mean is the mean natural
//      episode length (the player's still draws in a row from its start, over every bot so far; bot_mover_stoplen until 30 are
//      seen) times the player's multiplier from bot_mover_stopfile ("p <persona id> <multiplier>", built outside git from
//      people's stop durations per player, shrunk), raised to bot_mover_stopk and normalized to a mean of 1 over the file. The
//      stop holds for the drawn length whatever the draws, and a new one waits until the player's draw has left still. With 64
//      alone the still class set both how often and how long, and acted 2-3 times stronger than measured, longer more than shorter
// 1024 = with 512: the directors' holds too. With 256 a hold was lifted at the player's first moving draw, so the still class
//      set how long every director's stop lasted (the mover's own stops are about 5% of the standing). Here each sample of a hold
//      is lifted with the shared model's chance of a moving draw divided by the player's multiplier (the same file and power),
//      and a moving difference episode does not override a hold that was not lifted. Out of view only: in view, held stops
//      kept bots exposed (exposed 2 s+ +1.3% in 54 matches), so there the holds stay bit 256's
// 2048 = with 64 (v95bundle): in view, a forward draw the shared model makes too also asks the forward leg, with chance
//      bot_mover_fwdk (0.5). With 64 alone a leg comes only where the player's draw differs from the shared one, and the forward
//      draws agree 88% of the time; there the directors' move stood, and in view it is mostly not forward (bots 14 u/s along the
//      view with the enemy ahead, people 26). A player who goes forward less than the shared model could never show it, and the
//      per-player forward leg barely bound (spread 0.18 against 0.68 back and 0.78 sideways)
#include <time.h>
#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

#define MV_ALONE 1
#define MV_FIGHT 2
#define MV_HOLDS 4
#define MV_LATENT 8
#define MV_GATE 16
#define MV_FIREKEEP 32
#define MV_DEV 64
#define MV_STATS 128
#define MV_LIFT 256
#define MV_STOPLEN 512
#define MV_HOLDLEN 1024
#define MV_FWDAGREE 2048

#define MV_K 10
#define MV_N0 122
#define MV_N1 132
#define MV_N2 134
#define MV_NLAT 12
#define MV_NP 60	// per persona: move 10 x (bias + 4), air 5, crouch 5
#define MV_MAXP 256

static cvar_t *bot_mover, *bot_mover_file, *bot_mover_lat, *bot_mover_walkn, *bot_mover_stilln, *bot_mover_pvk;
static cvar_t *bot_mover_stopfile, *bot_mover_stopk, *bot_mover_stoplen, *bot_mover_fwdk;
static float mw0[MV_K][MV_N0], mb0[MV_K], mw1[MV_N1], mb1, mw2[MV_N2], mb2, mlat[MV_NLAT];
static float mpv[MV_MAXP + 1][MV_NP];
static qboolean mset[MV_MAXP + 1], mloaded;
static char mpath[MAX_OSPATH];
static qboolean mread;

typedef struct
{
	int mv, mv2, air, duck, since_air;	// the last drawn move class, the collapsed one before it, air, crouch, samples since drawn air
	int side, side_until;				// the sideways leg's side and when today's leg timing would reverse it
	int still_run, walk_run, duck_run;	// draws in a row of still, walk and crouch (bit 16)
	int last_speed;						// the speed the mover last asked for (bit 16: a lone still or walk draw keeps it)
	int dev, dev_dir, dev_duck;			// bit 64: the class (+1) / leg direction (+1) / crouch (+1) of a running difference episode
	int stop_left, nat_len;				// bit 512: samples left of the drawn stop; the natural episode's length so far
	qboolean stop_refr, nat_on;			// bit 512: no new stop until the player's draw leaves still; a natural run being counted
	float lat[MV_NLAT];
	int lat_frame;						// level frame the latent was drawn at (a lower frame now: a new map)
	qboolean lat_set, live;
	const char *tag;					// bot_tele_own: what the mover did on its last sample
	int tag_frame;
	int leg_ask, leg_frame;				// MV_STATS: the fight leg the mover asked for (direction + 1) and when
} mv_state_t;
static mv_state_t ms[MAX_CLIENTS + 1];
SEAT_STATE(ms, 0)

enum { MS_DRAWS, MS_STILL, MS_WALK, MS_RUN, MS_FAST, MS_STOPS, MS_LIFTS, MS_HOPREQ, MS_CROUCH, MS_LEGS, MS_SKIP_LINK, MS_SKIP_KEEP, MS_NOVEC,
	MS_SIDE, MS_BACK, MS_FWD, MS_DEV, MS_DEVDUCK, MS_DEVDIR, MS_NUM };
static unsigned long mstat[MS_NUM];
static double mcost_ns;
static int mnext;
// MV_STATS: where the mover's fight legs go in the arbiter, per direction (fwd, side, back): in-fight draws of the player against
// the shared model's, and per arbiter frame of an asked leg the branch that wrote the move and the speed along the view
enum { LO_AIR, LO_FIGHTMOVE, LO_PRESS, LO_COVER, LO_HOLD, LO_CHANGED, LO_WALK, LO_RUN, LO_BLOCKED, LO_NUM };
static unsigned long lg_draw[4][4], lg_ask[3], lg_out[3][LO_NUM];
static double lg_vel[3];
static unsigned long lg_veln[3];

int BOTLIB_MoverBits(void)
{
	if (!bot_mover)
	{
		bot_mover = gi.cvar("bot_mover", "0", 0);
		bot_mover_file = gi.cvar("bot_mover_file", "", 0);
		bot_mover_lat = gi.cvar("bot_mover_lat", "1", 0);
		bot_mover_walkn = gi.cvar("bot_mover_walkn", "3", 0);	// bit 16: walk draws in a row before a walk command
		bot_mover_stilln = gi.cvar("bot_mover_stilln", "2", 0);	// bit 16: still draws in a row before a stop
		bot_mover_pvk = gi.cvar("bot_mover_pvk", "1", 0);	// the scale on the player vector (1 = as fit)
		bot_mover_stopfile = gi.cvar("bot_mover_stopfile", "", 0);	// bit 512: per-player stop-length multipliers
		bot_mover_stopk = gi.cvar("bot_mover_stopk", "1", 0);	// bit 512: the power on the multiplier
		bot_mover_stoplen = gi.cvar("bot_mover_stoplen", "4", 0);
		bot_mover_fwdk = gi.cvar("bot_mover_fwdk", "0.5", 0);	// bit 2048: the chance an agreeing forward draw asks the leg	// bit 512: mean stop in samples until 30 natural ones are seen
	}
	return (int)bot_mover->value;
}

static int mv_readf(const char *s, float *v, int max)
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

static void mv_load(void)
{
	if (mread && !strcmp(mpath, bot_mover_file->string))
		return;
	mread = true;
	mloaded = false;
	Q_strlcpy(mpath, bot_mover_file->string, sizeof(mpath));
	memset(mset, 0, sizeof(mset));
	if (!mpath[0])
		return;
	FILE *f = fopen(mpath, "r");
	if (!f)
	{
		gi.dprintf("BOTMOVER: can't open %s\n", mpath);
		return;
	}
	static char line[16384];
	int rows = 0, np = 0, layout = 0;
	float v[MV_N2 + 2];
	while (fgets(line, sizeof(line), f))
	{
		char key[16];
		int used = 0;
		if (line[0] == '#' || sscanf(line, "%15s%n", key, &used) != 1)
			continue;
		const char *s = line + used;
		if (!strcmp(key, "mover"))
		{
			const int k = mv_readf(s, v, 5);
			layout = k == 5 && (int)v[0] == 1 && (int)v[1] == MV_K && (int)v[2] == MV_N0 && (int)v[3] == MV_N1 && (int)v[4] == MV_N2;
		}
		else if (!strcmp(key, "w0") && mv_readf(s, v, MV_N0 + 2) == MV_N0 + 2 && (int)v[0] >= 0 && (int)v[0] < MV_K)
		{
			mb0[(int)v[0]] = v[1];
			memcpy(mw0[(int)v[0]], v + 2, sizeof(mw0[0]));
			rows++;
		}
		else if (!strcmp(key, "w1") && mv_readf(s, v, MV_N1 + 2) == MV_N1 + 2)
		{
			mb1 = v[1];
			memcpy(mw1, v + 2, sizeof(mw1));
			rows++;
		}
		else if (!strcmp(key, "w2") && mv_readf(s, v, MV_N2 + 2) == MV_N2 + 2)
		{
			mb2 = v[1];
			memcpy(mw2, v + 2, sizeof(mw2));
			rows++;
		}
		else if (!strcmp(key, "lat") && mv_readf(s, v, MV_NLAT) == MV_NLAT)
			memcpy(mlat, v, sizeof(mlat));
		else if (!strcmp(key, "p"))
		{
			char id[64];
			int u = 0;
			if (sscanf(s, "%63s%n", id, &u) != 1 || mv_readf(s + u, v, MV_NP) != MV_NP)
				continue;
			const int p = BOTLIB_PERSONA_Find(id);
			if (p <= 0 || p > MV_MAXP)
				continue;
			memcpy(mpv[p], v, sizeof(mpv[p]));
			mset[p] = true;
			np++;
		}
	}
	fclose(f);
	mloaded = layout && rows == MV_K + 2;
	gi.dprintf("BOTMOVER: %s: layout %s, heads %s, player vectors of %d personas\n", mpath, layout ? "ok" : "WRONG", rows == MV_K + 2 ? "ok" : "MISSING", np);
}

// bit 512: the per-player stop-length multipliers, normalized to a mean of 1 over the file at the current power
static float sl_mult[MV_MAXP + 1];
static char sl_path[MAX_OSPATH];
static float sl_k = -1.f;
static double sl_nat_sum;
static unsigned long sl_nat_n, sl_draws, sl_samples;

static void sl_load(void)
{
	if (sl_k == bot_mover_stopk->value && !strcmp(sl_path, bot_mover_stopfile->string))
		return;
	sl_k = bot_mover_stopk->value;
	Q_strlcpy(sl_path, bot_mover_stopfile->string, sizeof(sl_path));
	for (int p = 0; p <= MV_MAXP; p++)
		sl_mult[p] = 1.f;
	FILE *f = sl_path[0] ? fopen(sl_path, "r") : NULL;
	if (!f)
	{
		if (sl_path[0])
			gi.dprintf("BOTMOVER: can't open %s\n", sl_path);
		return;
	}
	static float raw[MV_MAXP + 1];
	static qboolean have[MV_MAXP + 1];
	memset(have, 0, sizeof(have));
	char line[256], key[8], id[64];
	float m;
	int n = 0;
	double sum = 0.0;
	while (fgets(line, sizeof(line), f))
	{
		if (line[0] == '#' || sscanf(line, "%7s %63s %f", key, id, &m) != 3 || strcmp(key, "p") || m <= 0.f)
			continue;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p <= 0 || p > MV_MAXP)
			continue;
		raw[p] = powf(m, sl_k);
		have[p] = true;
		sum += raw[p];
		n++;
	}
	fclose(f);
	for (int p = 1; p <= MV_MAXP; p++)
		if (have[p])
			sl_mult[p] = (float)(raw[p] * n / sum);
	gi.dprintf("BOTMOVER: %s: stop-length multipliers of %d personas, power %.2f\n", sl_path, n, sl_k);
}

static int sl_draw(int p)
{
	const float base = sl_nat_n >= 30 ? (float)(sl_nat_sum / sl_nat_n) : bot_mover_stoplen->value;
	const float mean = fmaxf(base * (p > 0 && p <= MV_MAXP ? sl_mult[p] : 1.f), 1.f);
	int len = 1;
	if (mean > 1.f)
		len = 1 + (int)floorf(logf(fmaxf(random(), 1e-6f)) / logf(1.f - 1.f / mean));
	len = len < 1 ? 1 : len > 300 ? 300 : len;
	sl_draws++;
	sl_samples += len;
	return len;
}

static int collapse(int mv)
{
	return mv == 0 ? 0 : 1 + (mv - 1) / 3;
}

static float mv_gauss(void)
{
	const float u = fmaxf(random(), 1e-6f), w = random();
	return sqrtf(-2.f * logf(u)) * cosf(2.f * (float)M_PI * w);
}

static int mv_man(edict_t *self)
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

static int mv_gun(edict_t *self)
{
	const gitem_t *w = self->client->weapon;
	return w == FindItemByNum(M4_NUM) ? 0 : w == FindItemByNum(SNIPER_NUM) ? 1 : 2;
}

static void mv_stats(void)
{
	if (!(BOTLIB_MoverBits() & MV_STATS) || level.framenum < mnext)
		return;
	if (mnext && mstat[MS_DRAWS])
		gi.dprintf("BOTMOVER: map %s draws %lu still %lu walk %lu run %lu fast %lu | stops %lu holds lifted %lu hop asks %lu crouch %lu fight legs %lu (fwd %lu side %lu back %lu) | "
			"left to the path code: link %lu kept hold %lu | no vector %lu | differing: move %lu crouch %lu legs %lu | cost %.2f us a draw\n", level.mapname, mstat[MS_DRAWS], mstat[MS_STILL], mstat[MS_WALK],
			mstat[MS_RUN], mstat[MS_FAST], mstat[MS_STOPS], mstat[MS_LIFTS], mstat[MS_HOPREQ], mstat[MS_CROUCH], mstat[MS_LEGS], mstat[MS_FWD], mstat[MS_SIDE],
			mstat[MS_BACK], mstat[MS_SKIP_LINK], mstat[MS_SKIP_KEEP], mstat[MS_NOVEC], mstat[MS_DEV], mstat[MS_DEVDUCK], mstat[MS_DEVDIR],
			mcost_ns / 1000.0 / mstat[MS_DRAWS]);
	if (mnext && (BOTLIB_MoverBits() & MV_STOPLEN))
		gi.dprintf("BOTMOVER stoplen cum: natural episodes %lu mean %.2f samples | drawn stops %lu mean %.2f samples\n", sl_nat_n,
			sl_nat_n ? sl_nat_sum / sl_nat_n : 0.0, sl_draws, sl_draws ? (double)sl_samples / sl_draws : 0.0);
	if (mnext && lg_ask[0] + lg_ask[1] + lg_ask[2])
	{
		static const char *dn[3] = { "fwd", "side", "back" };
		gi.dprintf("BOTMOVER LEGS: draws in view (player x shared: none fwd side back) %lu %lu %lu %lu | %lu %lu %lu %lu | %lu %lu %lu %lu | %lu %lu %lu %lu\n",
			lg_draw[0][0], lg_draw[0][1], lg_draw[0][2], lg_draw[0][3], lg_draw[1][0], lg_draw[1][1], lg_draw[1][2], lg_draw[1][3],
			lg_draw[2][0], lg_draw[2][1], lg_draw[2][2], lg_draw[2][3], lg_draw[3][0], lg_draw[3][1], lg_draw[3][2], lg_draw[3][3]);
		for (int d = 0; d < 3; d++)
		{
			unsigned long nf = 0;
			for (int k = 0; k < LO_NUM; k++)
				nf += lg_out[d][k];
			gi.dprintf("BOTMOVER LEGS %s: asked %lu frames %lu: air %lu fightmove %lu press %lu cover %lu hold %lu changed %lu walk %lu run %lu blocked %lu; speed along view on the next frame %.1f\n",
				dn[d], lg_ask[d], nf, lg_out[d][LO_AIR], lg_out[d][LO_FIGHTMOVE], lg_out[d][LO_PRESS], lg_out[d][LO_COVER], lg_out[d][LO_HOLD],
				lg_out[d][LO_CHANGED], lg_out[d][LO_WALK], lg_out[d][LO_RUN], lg_out[d][LO_BLOCKED], lg_veln[d] ? lg_vel[d] / lg_veln[d] : 0.0);
		}
	}
	memset(lg_draw, 0, sizeof(lg_draw));
	memset(lg_ask, 0, sizeof(lg_ask));
	memset(lg_out, 0, sizeof(lg_out));
	memset(lg_vel, 0, sizeof(lg_vel));
	memset(lg_veln, 0, sizeof(lg_veln));
	memset(mstat, 0, sizeof(mstat));
	mcost_ns = 0.0;
	mnext = level.framenum + 60 * HZ;
}

// The three heads at this sample; returns the drawn class, *air and *duck. With sh != NULL the same draws are also made from the
// shared model alone (no player vector, no latent) on common random numbers: sh[0] class, sh[1] air, sh[2] crouch (bit 64)
static float mv_pstill0;	// the shared model's chance of a still draw at the last sample (bit 1024)

static int mv_draw(mv_state_t *s, const float *pv, const int *ctx, int *air, int *duck, int *sh)
{
	const int pc = collapse(s->mv);
	const float pvk = bot_mover_pvk->value;
	int c[16], n = 0;
	c[n++] = s->mv;
	c[n++] = 10 + s->air;
	c[n++] = 12 + s->duck;
	c[n++] = 14 + s->mv * 2 + (ctx[0] > 0);
	c[n++] = 34 + s->mv2 * 4 + pc;
	const int sa = s->since_air <= 1 ? 0 : s->since_air <= 4 ? 1 : s->since_air <= 8 ? 2 : 3;
	c[n++] = 74 + sa;
	c[n++] = 78 + sa * 4 + pc;
	static const int sizes[8] = { 4, 5, 3, 4, 5, 3, 2, 2 };
	int off = 94;
	for (int k = 0; k < 8; k++)
	{
		c[n++] = off + ctx[k];
		off += sizes[k];
	}
	float lg[MV_K], lg0[MV_K], top = -1e30f, top0 = -1e30f;
	for (int k = 0; k < MV_K; k++)
	{
		float z = mb0[k];
		for (int j = 0; j < n; j++)
			z += mw0[k][c[j]];
		lg0[k] = z;
		top0 = z > top0 ? z : top0;
		if (pv)
			z += pvk * (pv[k * 5] + pv[k * 5 + 1 + pc]);
		z += s->lat_set ? s->lat[k] : 0.f;
		lg[k] = z;
		top = z > top ? z : top;
	}
	float sum = 0.f, sum0 = 0.f;
	for (int k = 0; k < MV_K; k++)
	{
		sum += (lg[k] = expf(lg[k] - top));
		sum0 += (lg0[k] = expf(lg0[k] - top0));
	}
	mv_pstill0 = lg0[0] / sum0;
	const float r = random();
	float u = r * sum;
	int mv = 0;
	for (; mv < MV_K - 1 && u >= lg[mv]; mv++)
		u -= lg[mv];
	int mv0 = 0;
	u = r * sum0;
	for (; mv0 < MV_K - 1 && u >= lg0[mv0]; mv0++)
		u -= lg0[mv0];
	float zs = 0.f;
	for (int j = 0; j < n; j++)
		zs += mw1[c[j]];
	const float ra = random(), rd = random();
	float z = mb1 + zs + mw1[122 + mv] + (pv ? pvk * (pv[50] + pv[51 + pc]) : 0.f) + (s->lat_set ? s->lat[10] : 0.f);
	*air = ra < 1.f / (1.f + expf(-z));
	const int air0 = ra < 1.f / (1.f + expf(-(mb1 + zs + mw1[122 + mv0])));
	zs = 0.f;
	for (int j = 0; j < n; j++)
		zs += mw2[c[j]];
	z = mb2 + zs + mw2[122 + mv] + mw2[132 + *air] + (pv ? pvk * (pv[55] + pv[56 + pc]) : 0.f) + (s->lat_set ? s->lat[11] : 0.f);
	*duck = rd < 1.f / (1.f + expf(-z));
	if (sh)
	{
		sh[0] = mv0;
		sh[1] = air0;
		sh[2] = rd < 1.f / (1.f + expf(-(mb2 + zs + mw2[122 + mv0] + mw2[132 + air0])));
	}
	return mv;
}

// bot_fdodge (bits, default 0 = off; v178moves): the player's sideways legs in a fight. Two habits of people while they shoot at an
// enemy in sight, both reliable from 20 games to the next 20 and nearly independent of each other: the share of moving samples
// that go sideways (0.92) and how long a sideways leg lasts (0.86; 0.34 s in the mean). V522's bots followed their player's share
// at slope 0.3 and the length not at all (0.04; 0.29 s): the length the rule director draws is overruled by the mover's draw of
// every 0.1 s, which also ends the director's timer.
//
// bot_fdodge_file, built outside git (an/mktab.py), per persona id:
//   <persona id> <up> <down> <len>	chance that a leg that is not sideways becomes one, that a sideways one does not stay one, and
//									the mean length of a sideways leg in s
//
//  1 = with an enemy in sight, a drawn leg runs its length: the directors and the mover choose the next one only when it is over.
//      A stop, a hit dodge, a cover move, a wall and the fall checks still end it. A sideways leg that ran out turns
//      three times in four, as the directors' do
//  2 = the player's length from the file, and while shooting his chances; without it (or a row) the directors' choice stands
//
//  4 = with the sniper, a share of the shots (bot_fdodge_rw) is prepared at a walk: with the rifle ready and the view within
//      FD_RIFLE_DEG of the enemy the sideways leg has the walk cap, up to one command after the shot (people: 215 u/s 0.3-0.5 s before a
//      shot, 181 at it, 231 after it). Speed across the line costs a scoped shot its aim (hits -.16 above
//      225 u/s against under 60); people fire at 141 u/s across, the legs of bit 1 took the bots from 133 past them
//  8 = no legs of this kind with the enemy in view under FD_NEAR_U: the mover's own dodge as without bit 1. Head to head (864 matches) the
//      side with bits 1 and 2 hit 2.7% less with the M4 there and killed 6.5% less, beyond it nothing was lost
// bot_fdodge_b: team 2's bot_fdodge for the head-to-head form (-1 = bot_fdodge)
static cvar_t *bot_fdodge, *bot_fdodge_b;
static cvar_t *bot_fdodge_file, *bot_fdodge_rw;
#define FD_HOLD 1
#define FD_OWN 2
#define FD_RIFLE 4
#define FD_RIFLE_DEG 8.f
#define FD_NEAR 8
#define FD_NEAR_U 400.f
static float fd_tab[MV_MAXP + 1][3];
static qboolean fd_has[MV_MAXP + 1];
static char fd_for[MAX_OSPATH + 2];
static struct { int dir, until, last, start, rifle, walked; } fd[MAX_CLIENTS + 1];	// the running leg (INTENT_DODGE_*, none = the route), its end, its last frame, its first; the next rifle shot: 0 not drawn, 1 run, 2 walk; its last walked frame
SEAT_STATE(fd, 0)

static int fd_bits(edict_t *self)
{
	if (!bot_fdodge)
	{
		bot_fdodge = gi.cvar("bot_fdodge", "0", 0);
		bot_fdodge_b = gi.cvar("bot_fdodge_b", "-1", 0);
		bot_fdodge_file = gi.cvar("bot_fdodge_file", "", 0);
		bot_fdodge_rw = gi.cvar("bot_fdodge_rw", "1", 0);
	}
	if (bot_fdodge_b->value >= 0.f && self->client && self->client->resp.team == TEAM2)
		return (int)bot_fdodge_b->value;
	return (int)bot_fdodge->value;
}

static void fd_load(void)
{
	if (!strcmp(fd_for, bot_fdodge_file->string))
		return;
	Q_strlcpy(fd_for, bot_fdodge_file->string, sizeof(fd_for));
	memset(fd_has, 0, sizeof(fd_has));
	FILE *f = fd_for[0] ? fopen(fd_for, "r") : NULL;
	if (!f)
	{
		gi.dprintf("BOTFDODGE: can't open %s\n", fd_for);
		return;
	}
	char line[256], id[64];
	float v[3];
	int n = 0;
	while (fgets(line, sizeof(line), f))
	{
		if (line[0] == '#' || sscanf(line, "%63s %f %f %f", id, &v[0], &v[1], &v[2]) != 4)
			continue;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p <= 0 || p > MV_MAXP)
			continue;
		fd_tab[p][0] = Q_clipf(v[0], 0.f, 0.95f);
		fd_tab[p][1] = Q_clipf(v[1], 0.f, 0.95f);
		fd_tab[p][2] = Q_clipf(v[2], 0.1f, 1.5f);
		fd_has[p] = true;
		n++;
	}
	fclose(f);
	gi.dprintf("BOTFDODGE: %d personas from %s\n", n, fd_for);
}

static qboolean fd_side(int d)
{
	return d == INTENT_DODGE_LEFT || d == INTENT_DODGE_RIGHT;
}

// people's sideways legs have a long tail; a leg under 0.2 s is not seen as one (it goes on turning round)
static int fd_frames(float mean)
{
	const float len = 0.2f + fmaxf(mean - 0.2f, 0.f) * fminf(-logf(fmaxf(random(), 1e-4f)), 4.f);
	return (int)(len * HZ + random());
}

static int fd_other(void)
{
	return (int)((0.3f + 0.35f * random()) * HZ);
}

// After the mover's draw: one leg at a time, each for its own length
static void fd_legs(edict_t *self, const bot_intent_input_t *in, bot_intent_t *out)
{
	const int bits = fd_bits(self), cn = (int)(self - g_edicts), now = in->frame, p = self->bot.skill.persona;
	if (!(bits & FD_HOLD))
		return;
	const qboolean shooting = in->firing || in->since_fire < 0.7f;
	if (fd[cn].last > now)
		memset(&fd[cn], 0, sizeof(fd[cn]));	// a new map
	const qboolean running = now < fd[cn].until && now - fd[cn].last <= 2 && fd_side(fd[cn].dir) && in->since_sight < 0.5f;
	const qboolean near = (bits & FD_NEAR) && in->enemy_visible && in->enemy_dist < FD_NEAR_U;
	if (near && fd[cn].until > now)
		self->bot.director.dodge_until = now;	// the leg's length is not the director's
	if (near || ((!in->enemy_visible || !in->link_plain) && !running) || in->chain_active || in->bandaging || in->gun == INTENT_GUN_CLOSE || out->edge ||
		out->hold_until > now || out->speed == INTENT_STOP || self->bot.touching_ladder || self->waterlevel > 1 || BOTLIB_FightMoveNearLadder(self))
	{
		fd[cn].until = 0;
		if (TELE_OwnOn() && fd[cn].last == now - 1)
			TELE_Own(self, TOWN_MREQ, "-");
		return;
	}
	if (!in->on_ground)
		return;
	const float *t = NULL;
	if (bits & FD_OWN)
	{
		fd_load();
		t = p > 0 && p <= MV_MAXP && fd_has[p] ? fd_tab[p] : NULL;
	}
	if (now >= fd[cn].until)
	{
		const int was = now - fd[cn].last <= 2 ? fd[cn].dir : INTENT_DODGE_NONE;
		int d = out->dodge;
		const int left = self->bot.director.dodge_until - now;
		if (t && shooting && fd_side(d) && random() < t[1])
			d = random() < 0.5f ? INTENT_DODGE_FORWARD : INTENT_DODGE_BACK;
		else if (t && shooting && !fd_side(d) && random() < t[0])
		{
			vec3_t r, ya = { 0, self->s.angles[YAW], 0 };
			AngleVectors(ya, NULL, r, NULL);
			const float lat = DotProduct(self->velocity, r);
			d = fabsf(lat) > 60.f ? (lat > 0.f ? INTENT_DODGE_RIGHT : INTENT_DODGE_LEFT) : random() < 0.5f ? INTENT_DODGE_LEFT : INTENT_DODGE_RIGHT;
		}
		if (fd_side(d) && fd_side(was))
			d = random() < (BOTLIB_HandQuick(self) ? 0.1f : 0.25f) ? was : was == INTENT_DODGE_LEFT ? INTENT_DODGE_RIGHT : INTENT_DODGE_LEFT;
		fd[cn].dir = d;
		fd[cn].start = now;
		const int len = fd_side(d) && t ? fd_frames(t[2]) : left > 1 ? left : fd_other();
		fd[cn].until = now + (fd_side(d) ? BOTLIB_HandLeg(self, len) : len);
	}
	fd[cn].last = now;
	out->dodge = fd[cn].dir;
	self->bot.director.dodge = out->dodge;
	self->bot.director.dodge_until = fd[cn].until;
	if (fd_side(out->dodge))
		self->bot.director.side = ms[cn].side = out->dodge == INTENT_DODGE_LEFT ? -1 : 1;
	if (TELE_OwnOn())
	{
		static const char *const nm[5] = { "route", "left", "right", "back", "forward" };
		TELE_Own(self, TOWN_MREQ, nm[out->dodge]);
	}
}

// bot_fstop: a sideways leg of bot_fdodge is under way (begun before this frame), so a stop waits for its end
qboolean BOTLIB_MoverLegRunning(edict_t *self)
{
	const int cn = (int)(self - g_edicts), now = level.framenum;
	return (fd_bits(self) & FD_HOLD) && cn > 0 && cn <= MAX_CLIENTS && fd[cn].last == now && fd[cn].start < now && fd_side(fd[cn].dir);
}

// bot_fdodge 4, from the arbiter: a sideways leg with the rifle about to fire, and the coming shot is one of those to walk
qboolean BOTLIB_MoverRifleWalk(edict_t *self)
{
	const int cn = (int)(self - g_edicts);
	if (!(fd_bits(self) & FD_RIFLE) || cn <= 0 || cn > MAX_CLIENTS || self->client->weapon != FindItemByNum(SNIPER_NUM))
		return false;
	const qboolean leg = fd[cn].last == level.framenum && fd_side(fd[cn].dir) && self->bot.see_enemies && self->enemy;
	if (self->client->weaponstate != WEAPON_READY)
	{
		const qboolean out = fd[cn].rifle == 2 && level.framenum - fd[cn].walked == 1;
		fd[cn].rifle = 0;
		return leg && out;
	}
	if (!leg)
		return false;
	const float yaw = RAD2DEG(atan2f(self->enemy->s.origin[1] - self->s.origin[1], self->enemy->s.origin[0] - self->s.origin[0]));
	if (fabsf(remainderf(yaw - self->s.angles[YAW], 360.f)) > FD_RIFLE_DEG)
		return false;
	if (!fd[cn].rifle)
		fd[cn].rifle = random() < bot_fdodge_rw->value ? 2 : 1;
	if (fd[cn].rifle != 2)
		return false;
	fd[cn].walked = level.framenum;
	return true;
}

// The fight checks turn a leg 40 u before a wall; people run up to it. The fall, water and predicted-run checks are unchanged
float BOTLIB_MoverLegWall(edict_t *self)
{
	const int cn = (int)(self - g_edicts);
	return (fd_bits(self) & FD_HOLD) && cn > 0 && cn <= MAX_CLIENTS && fd[cn].last == level.framenum && fd_side(fd[cn].dir) ? 14.f : 40.f;
}

// From the arbiter: what a leg's frame came to. A wall or a fall check that turned it round starts a leg that way; one that stopped it
// gives the route the next stretch
static void fd_outcome(edict_t *self, int cn, int out)
{
	const int now = level.framenum;
	if (fd[cn].last != now || fd[cn].until <= now || !fd_side(fd[cn].dir) || !out)
		return;
	const int went = out == 6 || out == 7 ? BOTLIB_AIM_DodgeSide(self) : INTENT_DODGE_NONE;
	if (went == fd[cn].dir)
		return;
	const int p = self->bot.skill.persona;
	fd[cn].dir = went;
	fd[cn].until = now + (fd_side(went) ? BOTLIB_HandLeg(self, (fd_bits(self) & FD_OWN) && p > 0 && p <= MV_MAXP && fd_has[p] ? fd_frames(fd_tab[p][2]) : fd_other()) : (int)((0.2f + 0.2f * random()) * HZ));
	if (!went && BOTLIB_HandLegShut(self, 0) && BOTLIB_HandQuick(self))
		fd[cn].until = now + 1;	// bot_hand 2: the pause is the route's stretch, no second one after it
	self->bot.director.dodge = went;
	self->bot.director.dodge_until = fd[cn].until;
}

// After the directors (BOTLIB_IntentThink), at 10 Hz: the move a person would make next, as one of the intent's own choices
void BOTLIB_MoverIntent(edict_t *self, const bot_intent_input_t *in, bot_intent_t *out)
{
	const int bits = BOTLIB_MoverBits();
	const int cn = (int)(self - g_edicts);
	if (!(bits & (MV_ALONE | MV_FIGHT)) || cn <= 0 || cn > MAX_CLIENTS || !self->client)
		return;
	if (!IS_ALIVE(self))
	{
		ms[cn].live = false;
		return;
	}
	mv_load();
	if (!mloaded)
		return;
	mv_stats();
	mv_state_t *s = &ms[cn];
	if (in->countdown || !team_round_going)
	{
		s->live = false;
		return;
	}
	struct timespec t0, t1;
	if (bits & MV_STATS)
		clock_gettime(CLOCK_MONOTONIC, &t0);
	const int p = self->bot.skill.persona;
	const float *pv = p > 0 && p <= MV_MAXP && mset[p] ? mpv[p] : NULL;
	if (!s->lat_set || level.framenum < s->lat_frame)
	{
		for (int k = 0; k < MV_NLAT; k++)
			s->lat[k] = (bits & MV_LATENT) ? mv_gauss() * mlat[k] * bot_mover_lat->value : 0.f;
		s->lat_set = true;
	}
	s->lat_frame = level.framenum;
	if (!s->live)
	{
		// a new life: the first sample is the bot's own state
		const float sp = in->speed;
		s->mv = sp < 40.f ? 0 : 1 + 3 * (sp < 230.f ? 0 : sp < 330.f ? 1 : 2);
		s->mv2 = collapse(s->mv);
		s->air = !in->on_ground;
		s->duck = (self->client->ps.pmove.pm_flags & PMF_DUCKED) != 0;
		s->since_air = s->air ? 0 : 99;
		s->side = 0;
		s->side_until = 0;
		s->still_run = s->walk_run = s->duck_run = 0;
		s->dev = s->dev_dir = s->dev_duck = 0;
		s->stop_left = s->nat_len = 0;
		s->stop_refr = s->nat_on = false;
		s->last_speed = INTENT_RUN;
		s->live = true;
	}
	int ctx[8];
	ctx[0] = !in->enemy_visible ? 0 : in->enemy_dist < 500.f ? 1 : in->enemy_dist < 1000.f ? 2 : 3;
	ctx[1] = in->enemy_visible ? 0 : in->never_seen || in->since_sight >= 10.f ? 4 : in->since_sight < 1.f ? 1 : in->since_sight < 3.f ? 2 : 3;
	ctx[2] = in->health <= 30 ? 0 : in->health <= 60 ? 1 : 2;
	ctx[3] = in->round_s < 5.f ? 0 : in->round_s < 15.f ? 1 : in->round_s < 40.f ? 2 : 3;
	ctx[4] = mv_man(self);
	ctx[5] = mv_gun(self);
	ctx[6] = in->firing;
	ctx[7] = self->bot.aim.last_hit_frame > 0 && level.framenum - self->bot.aim.last_hit_frame < HZ;
	int air, duck;
	int sh[3];
	const int mv = mv_draw(s, pv, ctx, &air, &duck, sh);
	const int sc = collapse(mv), dir = mv ? (mv - 1) % 3 : -1, prev_dir = s->mv ? (s->mv - 1) % 3 : -1;
	const qboolean air_start = air && !s->air;
	s->mv2 = collapse(s->mv);
	s->mv = mv;
	s->air = air;
	s->duck = duck;
	s->since_air = air ? 0 : s->since_air + 1;
	s->still_run = sc == 0 ? s->still_run + 1 : 0;
	s->walk_run = sc == 1 ? s->walk_run + 1 : 0;
	s->duck_run = duck ? s->duck_run + 1 : 0;
	const qboolean gate = (bits & MV_GATE) != 0;
	const qboolean go_still = sc == 0 && (!gate || s->still_run >= (int)bot_mover_stilln->value);
	const qboolean go_walk = sc == 1 && (!gate || s->walk_run >= (int)bot_mover_walkn->value);
	mstat[MS_DRAWS]++;
	mstat[MS_STILL + sc]++;
	mstat[MS_NOVEC] += pv == NULL;

	const int now = in->frame, tick = in->hz / 10 > 0 ? in->hz / 10 : 1;
	const qboolean fight = in->enemy_visible;
	if (fight && (bits & MV_STATS))
		lg_draw[dir + 1][sh[0] ? (sh[0] - 1) % 3 + 1 : 0]++;
	const int spd_in = out->speed, hold_in = out->hold_until > now, dodge_in = out->dodge, crouch_in = out->crouch;
	s->tag = "off";
	s->tag_frame = level.framenum;
	if (!(bits & (fight ? MV_FIGHT : MV_ALONE)))
		goto done;
	s->tag = "skip_link";
	// What stays with today's code: links that are not plain walking, ladders, water, the air
	if (!in->link_plain || self->bot.touching_ladder || self->waterlevel > 1 || BOTLIB_FightMoveNearLadder(self))
	{
		mstat[MS_SKIP_LINK]++;
		goto done;
	}
	const qboolean held = out->hold_until > now || out->speed == INTENT_STOP;
	const qboolean keep_hold = held && (!(bits & MV_HOLDS) || in->bandaging || in->gun == INTENT_GUN_SNIPER || out->edge);
	s->tag = "keep_hold";
	if (keep_hold)
	{
		mstat[MS_SKIP_KEEP]++;
		goto done;
	}
	s->tag = NULL;
	const qboolean shooting = in->firing || in->since_fire < 0.7f;
	if (bits & MV_DEV)
	{
		const int sc0 = collapse(sh[0]), dir0 = sh[0] ? (sh[0] - 1) % 3 : -1;
		const qboolean sl = (bits & MV_STOPLEN) != 0;
		if (sl)
		{
			sl_load();
			if (s->nat_on && sc != 0)
			{
				sl_nat_sum += s->nat_len;
				sl_nat_n++;
				s->nat_on = false;
			}
			else if (s->nat_on)
				s->nat_len++;
			if (sc != 0)
				s->stop_refr = false;
			if (s->dev == 1 && s->stop_left <= 0)
				s->dev = 0;	// the drawn stop is over, whatever the draw
		}
		// episodes: start where the player's draw differs from the shared one, run while the player's draw stays put
		if (s->dev && s->dev != sc + 1 && !(sl && s->dev == 1 && s->stop_left > 0))
			s->dev = 0;
		if (!s->dev && sc != sc0 && !(sl && sc == 0 && s->stop_refr))
		{
			s->dev = sc + 1;
			if (sl && sc == 0)
			{
				s->stop_left = sl_draw(p);
				s->stop_refr = true;
				s->nat_on = true;
				s->nat_len = 1;
			}
		}
		if (sl && s->dev == 1)
			s->stop_left--;
		if (s->dev_duck && s->dev_duck != duck + 1)
			s->dev_duck = 0;
		if (!s->dev_duck && duck != sh[2])
			s->dev_duck = duck + 1;
		if (s->dev_dir && (dir < 0 || s->dev_dir != dir + 1))
			s->dev_dir = 0;
		if (!s->dev_dir && dir >= 0 && dir0 >= 0 && dir != dir0)
			s->dev_dir = dir + 1;
		qboolean hold_kept = false;
		const qboolean hl = sl && (bits & MV_HOLDLEN) && !fight;
		if (hl && held && !in->chain_active && s->dev != 1)
		{
			const float m = p > 0 && p <= MV_MAXP ? sl_mult[p] : 1.f;
			if (random() < (1.f - mv_pstill0) / fmaxf(m, 0.2f))
			{
				out->hold_until = 0;
				self->bot.director.hold_until = 0;
				if (out->speed == INTENT_STOP)
					out->speed = INTENT_RUN;
				mstat[MS_LIFTS]++;
			}
			else
				hold_kept = true;
		}
		else if ((bits & MV_LIFT) && sc > 0 && held && !in->chain_active && !s->dev && !hl)
		{
			out->hold_until = 0;
			self->bot.director.hold_until = 0;
			if (out->speed == INTENT_STOP)
				out->speed = INTENT_RUN;
			mstat[MS_LIFTS]++;
		}
		if (s->dev)
		{
			mstat[MS_DEV]++;
			if (s->dev == 1)
			{
				if (in->on_ground && !in->chain_active)
				{
					out->speed = INTENT_STOP;
					out->hop_allowed = false;
					out->dodge = INTENT_DODGE_NONE;
					out->hold_until = now + tick;
					mstat[MS_STOPS]++;
				}
			}
			else if (!in->chain_active && !hold_kept)
			{
				if (held && !hl)
				{
					out->hold_until = 0;
					self->bot.director.hold_until = 0;
					mstat[MS_LIFTS]++;
				}
				out->speed = sc == 1 && (!(bits & MV_LIFT) || s->walk_run >= (int)bot_mover_walkn->value) ? INTENT_WALK :
					sc == 1 && out->speed != INTENT_STOP ? out->speed : INTENT_RUN;
				out->hop_allowed = false;
				if (sc == 3 && !shooting)
				{
					out->speed = INTENT_HOP;
					out->hop_allowed = true;
					mstat[MS_HOPREQ]++;
				}
			}
		}
		if (air_start && !sh[1] && !shooting && !in->chain_active && sc > 0 && !(s->dev && sc <= 1) && !(sl && s->dev == 1))
		{
			out->speed = INTENT_HOP;
			out->hop_allowed = true;
			mstat[MS_HOPREQ]++;
		}
		if (fight && s->dev_dir && sc > 0 && !(out->hold_until > now))
		{
			if (dir == 1)
			{
				if (!s->side || (prev_dir != 1 && random() < 0.7f))
					s->side = s->side ? -s->side : (random() < 0.5f ? 1 : -1);
				out->dodge = s->side < 0 ? INTENT_DODGE_LEFT : INTENT_DODGE_RIGHT;
			}
			else
				out->dodge = dir == 0 ? INTENT_DODGE_FORWARD : INTENT_DODGE_BACK;
			self->bot.director.dodge = out->dodge;
			self->bot.director.dodge_until = now + tick;
			s->leg_ask = dir + 1;
			s->leg_frame = level.framenum;
			lg_ask[dir]++;
			mstat[MS_DEVDIR]++;
			mstat[MS_LEGS]++;
		}
		else if ((bits & MV_FWDAGREE) && fight && dir == 0 && dir0 == 0 && sc > 0 && s->dev != 1 && !(out->hold_until > now) &&
			random() < bot_mover_fwdk->value)
		{
			out->dodge = INTENT_DODGE_FORWARD;
			self->bot.director.dodge = out->dodge;
			self->bot.director.dodge_until = now + tick;
			s->leg_ask = 1;
			s->leg_frame = level.framenum;
			lg_ask[0]++;
			mstat[MS_LEGS]++;
			mstat[MS_FWD]++;
		}
		if (s->dev_duck && in->on_ground && !in->chain_active && (sc == 0 || (sc == 1 && !(bits & MV_LIFT)) || !duck) && !(shooting && (bits & MV_FIREKEEP) && out->crouch))
		{
			out->crouch = duck;
			mstat[MS_DEVDUCK]++;
			mstat[MS_CROUCH] += duck;
		}
		goto done;
	}
	if (go_still)
	{
		if (in->on_ground && !in->chain_active)
		{
			out->speed = INTENT_STOP;
			out->hop_allowed = false;
			out->dodge = INTENT_DODGE_NONE;
			out->hold_until = now + tick;
			mstat[MS_STOPS]++;
		}
	}
	else
	{
		if (held)
		{
			out->hold_until = 0;
			self->bot.director.hold_until = 0;
			mstat[MS_LIFTS]++;
		}
		if (gate && in->chain_active)
		{
			// a chain under way is the chain code's and the directors': the mover may keep it going, not end it
			if ((sc == 3 || air) && !shooting)
			{
				out->speed = INTENT_HOP;
				out->hop_allowed = true;
			}
		}
		else
		{
			out->speed = go_walk ? INTENT_WALK : sc <= 1 && gate ? (s->last_speed == INTENT_WALK ? INTENT_WALK : INTENT_RUN) : INTENT_RUN;
			out->hop_allowed = false;
			if ((sc == 3 || air_start || (air && in->chain_active)) && !shooting)
			{
				out->speed = INTENT_HOP;
				out->hop_allowed = true;
				mstat[MS_HOPREQ] += !in->chain_active;
			}
		}
		s->last_speed = out->speed == INTENT_HOP ? INTENT_RUN : out->speed;
		if (fight && sc > 0)
		{
			// the fight legs. Sideways: a new sideways run reverses the last side with today's 70%; within a run the side holds
			// for a leg of today's 0.3-0.65 s and then reverses with the same chance
			if (dir == 1)
			{
				if (!s->side)
					s->side = random() < 0.5f ? 1 : -1;
				else if ((prev_dir != 1 || now >= s->side_until) && random() < 0.7f)
					s->side = -s->side;
				if (prev_dir != 1 || now >= s->side_until)
					s->side_until = now + (int)((0.3f + 0.35f * random()) * in->hz);
				out->dodge = s->side < 0 ? INTENT_DODGE_LEFT : INTENT_DODGE_RIGHT;
				mstat[MS_SIDE]++;
			}
			else
			{
				out->dodge = dir == 0 ? INTENT_DODGE_FORWARD : INTENT_DODGE_BACK;
				mstat[dir == 0 ? MS_FWD : MS_BACK]++;
			}
			self->bot.director.dodge = out->dodge;
			self->bot.director.dodge_until = now + tick;
			s->leg_ask = dir + 1;
			s->leg_frame = level.framenum;
			lg_ask[dir]++;
			mstat[MS_LEGS]++;
		}
	}
	if (in->on_ground && !in->chain_active)
	{
		if (gate)
			duck = duck && ((sc == 0 && s->still_run >= 2) || (go_walk && s->duck_run >= 3));
		if ((bits & MV_FIREKEEP) && shooting)
			duck = duck || out->crouch;
		out->crouch = duck;
		mstat[MS_CROUCH] += duck;
	}
done:
	fd_legs(self, in, out);
	if (!s->tag)
	{
		// the mover acted when the directors' intent changed under it
		const qboolean hold_out = out->hold_until > now;
		s->tag = out->speed == INTENT_STOP && (spd_in != INTENT_STOP || !hold_in) ? "stop" :
			hold_in && !hold_out ? (out->speed == INTENT_WALK ? "lift_walk" : out->speed == INTENT_HOP ? "lift_hop" : "lift_run") :
			out->speed != spd_in ? (out->speed == INTENT_WALK ? "walk" : out->speed == INTENT_HOP ? "hop" : out->speed == INTENT_RUN ? "run" : "stop") :
			out->dodge != dodge_in ? "legs" : out->crouch != crouch_in ? "crouch" : hold_in ? "hold_kept" : "agree";
	}
	if (bits & MV_STATS)
	{
		clock_gettime(CLOCK_MONOTONIC, &t1);
		mcost_ns += (t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec);
	}
}

// MV_STATS, from the arbiter: which branch wrote the move on a frame the mover's fight leg was asked (out: LO_*; dodge: the intent's)
void BOTLIB_MoverLegOutcome(edict_t *self, int out, int dodge)
{
	const int cn = (int)(self - g_edicts);
	if ((fd_bits(self) & FD_HOLD) && cn > 0 && cn <= MAX_CLIENTS)
		fd_outcome(self, cn, out);
	if (!(BOTLIB_MoverBits() & MV_STATS) || cn <= 0 || cn > MAX_CLIENTS)
		return;
	mv_state_t *s = &ms[cn];
	if (!s->leg_ask)
		return;
	const int d = s->leg_ask - 1;
	if (level.framenum == s->leg_frame + 1)
	{
		vec3_t f1, ya1 = { 0, self->s.angles[YAW], 0 };
		AngleVectors(ya1, f1, NULL, NULL);
		lg_vel[d] += self->velocity[0] * f1[0] + self->velocity[1] * f1[1];
		lg_veln[d]++;
		return;
	}
	if (level.framenum != s->leg_frame)
		return;
	const int want = d == 0 ? INTENT_DODGE_FORWARD : d == 2 ? INTENT_DODGE_BACK : -1;
	if (out >= LO_WALK && (d == 1 ? !(dodge == INTENT_DODGE_LEFT || dodge == INTENT_DODGE_RIGHT) : dodge != want))
		out = LO_CHANGED;
	lg_out[d][out]++;
}

// bot_tele_own: what the mover did on this sample's intent (NULL = it did not run)
const char *BOTLIB_MoverOwnTag(edict_t *self)
{
	const int cn = (int)(self - g_edicts);
	if (cn <= 0 || cn > MAX_CLIENTS || ms[cn].tag_frame != level.framenum)
		return NULL;
	return ms[cn].tag;
}

// bot_fightmove 1 lifts the model's stops and walks in view between shots; with bot_mover 2 the mover has that choice
qboolean BOTLIB_MoverOwnsFight(edict_t *self)
{
	return (BOTLIB_MoverBits() & MV_FIGHT) && mloaded && self->bot.see_enemies;
}

// A death or a new round: the next draw starts from the bot's own state
void BOTLIB_MoverReset(edict_t *self)
{
	const int cn = (int)(self - g_edicts);
	if (cn > 0 && cn <= MAX_CLIENTS)
		ms[cn].live = false;
}

// Step 4 of round 7: level corrections that are the same for every persona, for two of the bots' largest common offsets.
// bot_level_pitch: people's pitch out of fights spreads as their own quantiles (|pitch| 10-12 deg; looking 10+ deg down 26-28%
// of the time), the clone view's rest takes 0.3 of the player's spread (bots: |pitch| 6.3, 13%). bot_level_dwell: the bots turn
// fewer times a minute than people out of view (turn_pm -1.5 SD); a shorter dwell between look decisions adds turns.
static cvar_t *bot_level_pitch, *bot_level_dwell, *bot_level_novis;

float BOTLIB_LevelPitch(void)
{
	if (!bot_level_pitch)
		bot_level_pitch = gi.cvar("bot_level_pitch", "0.3", 0);
	return Q_clipf(bot_level_pitch->value, 0.f, 1.5f);
}

float BOTLIB_LevelDwell(void)
{
	if (!bot_level_dwell)
		bot_level_dwell = gi.cvar("bot_level_dwell", "1", 0);
	return Q_clipf(bot_level_dwell->value, 0.3f, 2.f);
}

// bot_level_novis (round 8): people fire 34% of their shots with no enemy in view, the bots 22% (fire_novis -4.0 SD for every
// persona alike). A factor on the corner burst's time after a loss (bot_view 8), 1 = before; the floor and the 8 deg cone stay
float BOTLIB_LevelNovis(void)
{
	if (!bot_level_novis)
		bot_level_novis = gi.cvar("bot_level_novis", "1", 0);
	return Q_clipf(bot_level_novis->value, 0.f, 4.f);
}

// Round 10 of the clone track (v5clone10): two out-of-view level corrections, both off by default.
// bot_pslope: people's pitch out of view follows the route's slope: looking down +0.31 deg a degree of descent over the next
// 0.5 s (V56 bots +0.1), and 1.5 deg lower on the level (3.9 against 2.4 deg down; LookLevel pins -15..+3 deg looks to ~2 deg
// down). The pitch target takes bot_pslope x the descent (deg, capped at 15) plus bot_pslope_lvl deg, while no enemy is in view;
// bot_pslope_up x the ascent (capped at 3 deg) lowers it going up too (people +4.3-4.8 deg there, V56 bots +1.2).
// bot_chainlook: in a strafe-jump chain people look 32 deg off the velocity at 330+ u/s in the air, V56 bots 57 (the look stays
// on the sight bearings); with it on, a chain's airborne samples look along the velocity, bot_chainlook deg off it (a side
// kept per chain, the size drawn from 0.4-1.6 of it), while no enemy has been in view for 1.5 s.
static cvar_t *bot_pslope, *bot_pslope_lvl, *bot_pslope_up, *bot_pslope_tau, *bot_chainlook;
static unsigned long lv10_n[6];	// out-of-view samples, slope applied, descents, chain-look samples, chains, sum of offsets x10
static int lv10_next;
static struct { int chain_frame; float off; int ps_frame; float ps_off; } lv10_s[MAX_CLIENTS + 1];
SEAT_STATE(lv10_s, 0)

static void lv10_cvars(void)
{
	if (!bot_pslope)
	{
		bot_pslope = gi.cvar("bot_pslope", "0", 0);
		bot_pslope_lvl = gi.cvar("bot_pslope_lvl", "0", 0);
		bot_pslope_up = gi.cvar("bot_pslope_up", "0", 0);
		bot_pslope_tau = gi.cvar("bot_pslope_tau", "0", 0);
		bot_chainlook = gi.cvar("bot_chainlook", "0", 0);
	}
}

static void lv10_stats(void)
{
	if (level.framenum < lv10_next)
		return;
	if (lv10_next && lv10_n[0])
		gi.dprintf("LVL10 out-of-view %lu slope %lu descents %lu mean-off %.2f | chainlook samples %lu chains %lu\n", lv10_n[0], lv10_n[1],
			lv10_n[2], lv10_n[1] ? lv10_n[5] / 10.0 / lv10_n[1] : 0.0, lv10_n[3], lv10_n[4]);
	memset(lv10_n, 0, sizeof(lv10_n));
	lv10_next = level.framenum + 60 * HZ;
}

// the route's slope over the next 0.5 s at the current speed (64-200 u), both ends on the node polyline: deg, < 0 = down
static qboolean lv10_route_slope(edict_t *self, float *deg)
{
	const bot_t *b = &self->bot;
	const int cur = b->current_node, nxt = b->next_node, k0 = b->node_list_current;
	if (cur < 0 || cur >= numnodes || nxt < 0 || nxt >= numnodes || k0 < 0 || k0 >= b->node_list_count || b->node_list[k0] != nxt)
		return false;
	const float *a = nodes[cur].origin, *c = nodes[nxt].origin;
	const float sx = c[0] - a[0], sy = c[1] - a[1], l2 = sx * sx + sy * sy;
	float t = l2 > 1.f ? ((self->s.origin[0] - a[0]) * sx + (self->s.origin[1] - a[1]) * sy) / l2 : 1.f;
	t = Q_clipf(t, 0.f, 1.f);
	vec3_t prev = { a[0] + sx * t, a[1] + sy * t, a[2] + (c[2] - a[2]) * t };
	const float z0 = prev[2];
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	const float L = Q_clipf(0.5f * sp, 64.f, 200.f);
	float left = L, z = z0;
	for (int i = k0; i < b->node_list_count && i < k0 + 12 && left > 0.f; i++)
	{
		const int nd = b->node_list[i];
		if (nd < 0 || nd >= numnodes)
			break;
		const float *q = nodes[nd].origin;
		const float d = sqrtf((q[0] - prev[0]) * (q[0] - prev[0]) + (q[1] - prev[1]) * (q[1] - prev[1]));
		if (d >= left)
		{
			z = prev[2] + (q[2] - prev[2]) * left / fmaxf(d, 1.f);
			left = 0.f;
			break;
		}
		left -= d;
		VectorCopy(q, prev);
		z = q[2];
	}
	const float run = L - left;
	if (run < 32.f)
		return false;
	*deg = RAD2DEG(atan2f(z - z0, run));
	return true;
}

// HL filter, out of view: the pitch target (Q2 sign, + = down) with the slope term and the level shift
float BOTLIB_PitchSlope(edict_t *self, float pitch)
{
	lv10_cvars();
	if ((!bot_pslope->value && !bot_pslope_lvl->value && !bot_pslope_up->value) || self->bot.see_enemies)
		return pitch;
	lv10_stats();
	lv10_n[0]++;
	float off = Q_clipf(bot_pslope_lvl->value, -5.f, 5.f), deg = 0.f;
	if ((bot_pslope->value > 0.f || bot_pslope_up->value > 0.f) && lv10_route_slope(self, &deg))
	{
		if (deg < -2.f && bot_pslope->value > 0.f)
		{
			off += fminf(bot_pslope->value * -deg, 15.f);
			lv10_n[2]++;
		}
		else if (deg > 2.f && bot_pslope_up->value > 0.f)	// going up people still look 4-5 deg down, the bots' look rises with the route
			off += fminf(bot_pslope_up->value * deg, 3.f);
	}
	// bot_pslope_tau (s): the slope term eases in and out (an exponential follow), so the route's corners do not add pitch motion
	// of their own (p2: pitch_rate +0.13 -> +0.81 SD, vf_pitch_up +0.22 -> -1.52 with the level shift and the ascent term)
	const int cn = (int)(self - g_edicts);
	if (bot_pslope_tau->value > 0.f && cn > 0 && cn <= MAX_CLIENTS)
	{
		const float dt = level.framenum - lv10_s[cn].ps_frame > HZ || level.framenum < lv10_s[cn].ps_frame ? 1e6f :
			(level.framenum - lv10_s[cn].ps_frame) * FRAMETIME;
		if (lv10_s[cn].ps_frame != level.framenum)
		{
			const float k = dt >= 1e5f ? 1.f : fminf(1.f, dt / bot_pslope_tau->value);
			lv10_s[cn].ps_off += (off - lv10_s[cn].ps_off) * k;
			lv10_s[cn].ps_frame = level.framenum;
		}
		off = lv10_s[cn].ps_off;
	}
	if (fabsf(off) < 0.05f)
		return pitch;
	lv10_n[1]++;
	lv10_n[5] += (unsigned long)(fabsf(off) * 10.f + 0.5f);
	return Q_clipf(anglemod(pitch + 180.f) - 180.f + off, -60.f, 60.f);
}

// HL filter, out of view: the yaw target in a strafe-jump chain's air time (true = *yaw set)
qboolean BOTLIB_ChainLook(edict_t *self, float *yaw)
{
	lv10_cvars();
	if (!bot_chainlook->value || self->bot.see_enemies || self->groundentity || !BOTLIB_StrafeJumpActive(self))
		return false;
	const bot_aim_state_t *a = &self->bot.aim;
	if (a->last_seen_frame > 0 && level.framenum - a->last_seen_frame < (int)(1.5f * HZ))
		return false;
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	if (sp < 250.f)
		return false;
	const int cn = (int)(self - g_edicts);
	if (cn <= 0 || cn > MAX_CLIENTS)
		return false;
	lv10_stats();
	const float head = RAD2DEG(atan2f(self->velocity[1], self->velocity[0]));
	if (level.framenum - lv10_s[cn].chain_frame > HZ / 2 || level.framenum < lv10_s[cn].chain_frame)
	{
		// a new chain: keep the side the view is on now, draw the size
		const float now = anglemod(self->s.angles[YAW] - head + 180.f) - 180.f;
		const float size = bot_chainlook->value * (0.4f + 1.2f * random());
		lv10_s[cn].off = now >= 0.f ? size : -size;
		lv10_n[4]++;
	}
	lv10_s[cn].chain_frame = level.framenum;
	lv10_n[3]++;
	*yaw = anglemod(head + lv10_s[cn].off);
	return true;
}
