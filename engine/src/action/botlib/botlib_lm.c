// botlib_lm.c -- bot_lm (bits, default 0 = off; v70mv): the learned realization model of the movement. One small network with a
// per-player embedding draws, at 10 Hz, the next sample's speed class, heading change class (against the current heading when
// moving, else against the route wish) and crouch, from what the bot already knows: its own speed, heading and crouch now and over
// the last six samples, the view, the route (the bearing and speed of the path 1 s ahead), the enemy in line of sight, weapon,
// health and the round clock. Where the bot goes stays the bot's (the route, the arbiter's walk / run / hold); how it moves there
// is drawn from the persona's player. Trained on people's 10 Hz frames (v68lp/an/lpmove.py), exported by
// v70mv/an/lmexport.py; its python twin is lpmove.mfeatures / MNet.sample.
//
// It runs after the arbiter, the guards, the persona pace and the stuck watchdog have chosen the move and the command is built,
// before the strafe-jump executor (and its fall / lip / ladder guards, which still act on the model's command). A controller turns
// the drawn velocity into one 100 ms command through pmove's ground friction and acceleration (friction 6, stop speed 100,
// accelerate 10, max speed 300 / 100 ducked): the wish vector that brings the velocity to the drawn one in one frame.
//
//  1 = the arbiter's route run / walk samples out of view (no enemy seen)
//  2 = route samples with an enemy in view as well
//  4 = crouch: the model's draw replaces the bot's on its samples (else the bot's crouch stands)
//  8 = holds and stops out of view (the arbiter's hold / stop): the model draws there too, with no route wish
// 32 = hop legs out of view: on the arbiter's hop legs (on the ground, no chain running) the model draws too; a draw at or above
//      bot_lm_hop u/s (330: people's speeds above it come from hops) lets the executor plan its chain (the bot's command stands this
//      frame), a lower one holds the chain off for the next frame and the model's command runs
// 256 = on every leg, a draw at or above bot_lm_hop u/s leaves the frame to the bot's own command (people reach those speeds only
//      off hops; the model on the ground stops at 300 u/s): the bot's run, hops and chains keep the top end, the model the rest
// 512 = on route legs the speed stays the bot's (what its command asks for); the model draws the heading wiggle and crouch
// 16 = the corridor trace: a drawn velocity whose hull path bot_lm_ahead s ahead is blocked or has no floor under its end
//      falls back to the bot's own direction at the drawn speed
// 64 = an LMX console line for 1 in bot_lm_xn draws: row, owner, state, classes, targets, the last target against what pmove
//      gave, the command, and the 52 features
// 128 = counters (an LM console line a minute)
// Guards that always win: dead, no model / no row, ladders, water, in the air, a jump or a non-plain link (anything but a walk,
// step, item or spawn link) within the path 1 s ahead, the strafe-jump executor's chain, the stuck watchdog's and the ledge /
// link / water guards' changes this frame, fight legs (dodge, cover, fight moves, fight sense), and a bot jump in the command.
// bot_lm_cone (deg, 0 = off): the heading may not leave the route wish's bearing by more than this; classes that would are masked,
//   sizes capped at the edge, and after bot_lm_lag samples outside the bot's own command takes back
// bot_lm_still (samples, 0 = off): after this many samples drawn under 40 u/s while the route wants to move, the bot takes back
//   (the link-progress and stuck guards read a stall as a blocked link)
// bot_lm_file: the exported model (text); bot_lm_temp: sampling temperature (1); bot_lm_cal 0: no calibration biases
// bot_lm_vmin (u/s, 0 = off): while the route moves, speed classes wholly under this are masked
// bot_lm_rtmax (s, 0 = off): the round clock input is held here (people's rounds: p50 5 s, p99 45 s; the bots' run longer)
// bot_lm_escale (1 = off; v71mv): every player's embedding moved away from the players' mean by this factor (bot_lp_escale's lever for
//   the view, which spread the personas from 0.6x people's to about 1x); bot_lm_eheads (bits, 7) says which draws use the scaled
//   embedding: 1 speed, 2 heading, 4 crouch, 8 only the share of stop classes (under 40 u/s) in the speed draw, the moving classes'
//   shares staying the file embedding's. A head on the other embedding runs the trunk a second time.

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

#define LM_NF 52
#define LM_HIST 6
#define LM_MAXE 32
#define LM_MAXH 512
#define LM_NS 17
#define LM_NH 55
#define LM_NQ 32
#define LM_NST 8
#define LM_MAXP 256
#define LM_H1 128
#define LM_D1 32

static cvar_t *bot_lm, *bot_lm_file, *bot_lm_temp, *bot_lm_cone, *bot_lm_lag, *bot_lm_still, *bot_lm_ahead, *bot_lm_xn, *bot_lm_cal, *bot_lm_rtmax, *bot_lm_hop, *bot_lm_vmin, *bot_lm_escale, *bot_lm_eheads;
static const float lm_ye[28] = { 0.05f, 0.15f, 0.3f, 0.5f, 0.75f, 1.f, 1.5f, 2.f, 3.f, 4.f, 5.f, 6.f, 7.5f, 9.f, 11.f, 13.f, 15.f, 18.f, 20.f, 25.f,
	30.f, 40.f, 50.f, 60.f, 80.f, 100.f, 130.f, 180.f };	// lpmodel.YE: heading class k > 0 is |change| in [ye[(k-1)/2], ye[(k-1)/2+1]), sign by k's parity
static char lm_path[MAX_OSPATH];
static qboolean lm_read, lm_ok;
static int lm_ne, lm_nh, lm_np;
static float *lm_embs;	// bot_lm_escale's copy of lm_emb (NULL when off)
static const float *lm_erow;	// the embedding row the next trunk call uses (NULL: the file's row)
static float lm_escale_at = 1.f;
static float *lm_emb, *lm_w1, *lm_b1, *lm_w2, *lm_b2, *lm_w3, *lm_b3, *lm_ws, *lm_bs, *lm_wh1, *lm_bh1, *lm_wh, *lm_bh, *lm_wd1, *lm_bd1, *lm_wd, *lm_bd;
static float lm_qs[LM_NS][LM_NQ], lm_qh[LM_NH][LM_NQ], lm_stab[LM_NST][LM_NS], lm_htab[LM_NST][LM_NH];
static int lm_pers[LM_MAXP + 1];
static int lm_next, lm_c[16];	// counters: drawn, guards (see lm_stats), cone cuts, trace cuts, crouch drawn, stop drawn
static double lm_cost;
static struct { int frame, kind; float cap; } lm_kind[MAX_CLIENTS + 1];
SEAT_STATE(lm_kind, 0)

typedef struct
{
	int frame;				// last frame seen
	float hs[LM_HIST], hh[LM_HIST], hd[LM_HIST];
	int hn;
	float spd, hdg;				// last sample's realized speed and heading
	int duck;
	int out;				// samples outside the cone
	int still;				// samples drawn under 40 u/s while the route moves
	float tsp, thd;				// last target (speed, heading) and the frame it was set
	int tframe;
} lm_state_t;
static lm_state_t lm_st[MAX_CLIENTS + 1];
SEAT_STATE(lm_st, 0)

void BOTLIB_LMLogits(const float F[LM_NF], int row, int scls, float ls[LM_NS], float lh[LM_NH], float ld[2]);
static void lm_parity(void);

int BOTLIB_LMBits(void)
{
	if (!bot_lm)
	{
		bot_lm = gi.cvar("bot_lm", "0", 0);
		bot_lm_file = gi.cvar("bot_lm_file", "", 0);
		bot_lm_temp = gi.cvar("bot_lm_temp", "1", 0);
		bot_lm_cone = gi.cvar("bot_lm_cone", "0", 0);
		bot_lm_lag = gi.cvar("bot_lm_lag", "3", 0);
		bot_lm_still = gi.cvar("bot_lm_still", "8", 0);
		bot_lm_ahead = gi.cvar("bot_lm_ahead", "0.3", 0);
		bot_lm_xn = gi.cvar("bot_lm_xn", "20", 0);
		bot_lm_cal = gi.cvar("bot_lm_cal", "1", 0);
		bot_lm_rtmax = gi.cvar("bot_lm_rtmax", "0", 0);
		bot_lm_hop = gi.cvar("bot_lm_hop", "330", 0);
		bot_lm_vmin = gi.cvar("bot_lm_vmin", "0", 0);
		bot_lm_escale = gi.cvar("bot_lm_escale", "1", 0);
		bot_lm_eheads = gi.cvar("bot_lm_eheads", "7", 0);
	}
	return (int)bot_lm->value;
}

// The arbiter's branch this frame (LMK_*) and its speed cap
void BOTLIB_LMKind(edict_t *self, int kind, float cap)
{
	const int cl = (int)(self - g_edicts);
	if (cl < 0 || cl > MAX_CLIENTS)
		return;
	lm_kind[cl].frame = level.framenum;
	lm_kind[cl].kind = kind;
	lm_kind[cl].cap = cap;
}

static float lm_wrap(float d)
{
	d = fmodf(d + 180.f, 360.f);
	return (d < 0.f ? d + 360.f : d) - 180.f;
}

static float lm_slog(float x)
{
	return (x < 0.f ? -1.f : 1.f) * log1pf(fabsf(x)) / 3.f;
}

static int lm_readn(FILE *f, float *dst, int n)
{
	for (int i = 0; i < n; i++)
		if (fscanf(f, "%f", &dst[i]) != 1)
			return 0;
	return 1;
}

static void lm_free(void)
{
	float **all[] = { &lm_emb, &lm_w1, &lm_b1, &lm_w2, &lm_b2, &lm_w3, &lm_b3, &lm_ws, &lm_bs, &lm_wh1, &lm_bh1, &lm_wh, &lm_bh, &lm_wd1, &lm_bd1,
		&lm_wd, &lm_bd };
	for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++)
	{
		free(*all[i]);
		*all[i] = NULL;
	}
	free(lm_embs);
	lm_embs = NULL;
}

// Text file: "LM1 nf ne nh ns nh nq nst players", then blocks "<tag> <count>" followed by count floats (input-major weights:
// w[i * out + j]), then "p <persona id> <row>" lines.
static void lm_load(void)
{
	if (lm_read && !strcmp(lm_path, bot_lm_file->string) && lm_escale_at == bot_lm_escale->value)
		return;
	lm_read = true;
	lm_escale_at = bot_lm_escale->value;
	lm_ok = false;
	lm_free();
	Q_strlcpy(lm_path, bot_lm_file->string, sizeof(lm_path));
	for (int i = 0; i <= LM_MAXP; i++)
		lm_pers[i] = -1;
	if (!lm_path[0])
		return;
	FILE *f = fopen(lm_path, "r");
	if (!f)
	{
		gi.dprintf("LM: can't open %s\n", lm_path);
		return;
	}
	char tag[32];
	int nf, ns, nhd, nq, nst, players;
	if (fscanf(f, "%31s %d %d %d %d %d %d %d %d", tag, &nf, &lm_ne, &lm_nh, &ns, &nhd, &nq, &nst, &players) != 9 || strcmp(tag, "LM1") ||
		nf != LM_NF || ns != LM_NS || nhd != LM_NH || nq != LM_NQ || nst != LM_NST || lm_ne < 1 || lm_ne > LM_MAXE || lm_nh < 8 || lm_nh > LM_MAXH ||
		players < 1)
	{
		gi.dprintf("LM: %s: wrong layout\n", lm_path);
		fclose(f);
		return;
	}
	lm_np = players;
	const int NE = lm_ne, NH = lm_nh;
	struct { const char *tag; float **dst; int n; } blk[] = {
		{ "emb", &lm_emb, (players + 1) * NE },
		{ "w1", &lm_w1, (LM_NF + NE) * NH }, { "b1", &lm_b1, NH },
		{ "w2", &lm_w2, (NH + NE) * NH }, { "b2", &lm_b2, NH },
		{ "w3", &lm_w3, NH * NH }, { "b3", &lm_b3, NH },
		{ "ws", &lm_ws, NH * LM_NS }, { "bs", &lm_bs, LM_NS },
		{ "wh1", &lm_wh1, (NH + LM_NS) * LM_H1 }, { "bh1", &lm_bh1, LM_H1 },
		{ "wh", &lm_wh, LM_H1 * LM_NH }, { "bh", &lm_bh, LM_NH },
		{ "wd1", &lm_wd1, (NH + LM_NS) * LM_D1 }, { "bd1", &lm_bd1, LM_D1 },
		{ "wd", &lm_wd, LM_D1 * 2 }, { "bd", &lm_bd, 2 },
	};
	int ok = 1;
	for (size_t b = 0; b < sizeof(blk) / sizeof(blk[0]) && ok; b++)
	{
		int n;
		ok = fscanf(f, "%31s %d", tag, &n) == 2 && !strcmp(tag, blk[b].tag) && n == blk[b].n;
		if (ok)
		{
			*blk[b].dst = calloc((size_t)n, sizeof(float));
			ok = lm_readn(f, *blk[b].dst, n);
		}
	}
	struct { const char *tag; float *dst; int n; } tab[] = {
		{ "qs", &lm_qs[0][0], LM_NS * LM_NQ }, { "qh", &lm_qh[0][0], LM_NH * LM_NQ },
		{ "stab", &lm_stab[0][0], LM_NST * LM_NS }, { "htab", &lm_htab[0][0], LM_NST * LM_NH },
	};
	for (size_t b = 0; b < sizeof(tab) / sizeof(tab[0]) && ok; b++)
	{
		int n;
		ok = fscanf(f, "%31s %d", tag, &n) == 2 && !strcmp(tag, tab[b].tag) && n == tab[b].n && lm_readn(f, tab[b].dst, n);
	}
	int npers = 0;
	char id[64];
	int row;
	while (ok && fscanf(f, "%31s", tag) == 1)
	{
		if (strcmp(tag, "p") || fscanf(f, "%63s %d", id, &row) != 2)
			break;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p > 0 && p <= LM_MAXP && row >= 0 && row < players)
		{
			lm_pers[p] = row;
			npers++;
		}
	}
	fclose(f);
	lm_ok = ok;
	gi.dprintf("LM: %s: %s, hidden %d, embedding %d, %d players, %d personas with their player\n", lm_path, ok ? "ok" : "BROKEN", NH, NE, players, npers);
	if (lm_ok)
		lm_parity();
	if (lm_ok && lm_escale_at != 1.f)
	{
		float c[LM_MAXE] = { 0 };
		lm_embs = calloc((size_t)(players + 1) * NE, sizeof(float));
		for (int p = 0; p < players; p++)
			for (int j = 0; j < NE; j++)
				c[j] += lm_emb[p * NE + j] / players;
		for (int p = 0; p < players; p++)
			for (int j = 0; j < NE; j++)
				lm_embs[p * NE + j] = c[j] + lm_escale_at * (lm_emb[p * NE + j] - c[j]);
		memcpy(lm_embs + (size_t)players * NE, lm_emb + (size_t)players * NE, sizeof(float) * NE);	// the pooled row as is
		gi.dprintf("LM: embedding scale %.2f, heads %d\n", lm_escale_at, (int)bot_lm_eheads->value);
	}
}

static float lm_gelu(float x)
{
	return 0.5f * x * (1.f + erff(x * 0.70710678f));
}

static void lm_dense(const float *in, int ni, const float *w, const float *b, int no, float *out)
{
	for (int j = 0; j < no; j++)
		out[j] = b[j];
	for (int i = 0; i < ni; i++)
	{
		const float a = in[i];
		if (a == 0.f)
			continue;
		const float *restrict r = w + (size_t)i * no;
		for (int j = 0; j < no; j++)
			out[j] += a * r[j];
	}
}

static int lm_draw(const float *logit, int n, float temp, const float *bias, const float *mask)
{
	float m = -1e30f, p[LM_NH], s = 0.f;
	for (int k = 0; k < n; k++)
	{
		p[k] = logit[k] / temp + (bias ? bias[k] : 0.f) + (mask ? mask[k] : 0.f);
		m = fmaxf(m, p[k]);
	}
	for (int k = 0; k < n; k++)
		s += (p[k] = expf(p[k] - m));
	float u = random() * s;
	for (int k = 0; k < n; k++)
		if ((u -= p[k]) <= 0.f)
			return k;
	return n - 1;
}

static float lm_mag(const float *q, int cls)
{
	int u = (int)(random() * LM_NQ);
	if (u >= LM_NQ)
		u = LM_NQ - 1;
	const float sign = cls == 0 ? (random() < 0.5f ? -1.f : 1.f) : (((cls - 1) % 2) == 1 ? -1.f : 1.f);
	return sign * q[u];
}

static float *lm_h;	// the trunk's output of the last BOTLIB_LMLogits call

// The trunk, the speed logits, and for a given speed class the heading and crouch logits (the parity check calls this directly)
void BOTLIB_LMLogits(const float F[LM_NF], int row, int scls, float ls[LM_NS], float lh[LM_NH], float ld[2])
{
	static float in[LM_NF + LM_MAXE + LM_MAXH + LM_NS], h1[LM_MAXH], h2[LM_MAXH], h3[LM_MAXH], z1[LM_H1], zd[LM_D1];
	const int NE = lm_ne, NH = lm_nh;
	if (scls < 0)
	{
		const float *e = lm_erow ? lm_erow : lm_emb + (size_t)row * NE;
		memcpy(in, F, sizeof(float) * LM_NF);
		memcpy(in + LM_NF, e, sizeof(float) * NE);
		lm_dense(in, LM_NF + NE, lm_w1, lm_b1, NH, h1);
		for (int j = 0; j < NH; j++)
			in[j] = lm_gelu(h1[j]);
		memcpy(in + NH, e, sizeof(float) * NE);
		lm_dense(in, NH + NE, lm_w2, lm_b2, NH, h2);
		for (int j = 0; j < NH; j++)
			h2[j] = lm_gelu(h2[j]);
		lm_dense(h2, NH, lm_w3, lm_b3, NH, h3);
		for (int j = 0; j < NH; j++)
			h3[j] = h2[j] + lm_gelu(h3[j]);
		lm_h = h3;
		lm_dense(h3, NH, lm_ws, lm_bs, LM_NS, ls);
		return;
	}
	memcpy(in, lm_h, sizeof(float) * NH);
	for (int k = 0; k < LM_NS; k++)
		in[NH + k] = k == scls ? 1.f : 0.f;
	lm_dense(in, NH + LM_NS, lm_wh1, lm_bh1, LM_H1, z1);
	for (int j = 0; j < LM_H1; j++)
		z1[j] = lm_gelu(z1[j]);
	lm_dense(z1, LM_H1, lm_wh, lm_bh, LM_NH, lh);
	lm_dense(in, NH + LM_NS, lm_wd1, lm_bd1, LM_D1, zd);
	for (int j = 0; j < LM_D1; j++)
		zd[j] = lm_gelu(zd[j]);
	lm_dense(zd, LM_D1, lm_wd, lm_bd, 2, ld);
}

// <bot_lm_file>.test (lmexport.py): row, speed class, features, torch's speed, heading and crouch logits
static void lm_parity(void)
{
	char path[MAX_OSPATH + 8];
	Q_snprintf(path, sizeof(path), "%s.test", lm_path);
	FILE *f = fopen(path, "r");
	if (!f)
		return;
	float F[LM_NF], ts[LM_NS], th[LM_NH], td[2], ls[LM_NS], lh[LM_NH], ld[2], worst = 0.f;
	int row, sc, n = 0;
	while (fscanf(f, "%d %d", &row, &sc) == 2 && lm_readn(f, F, LM_NF) && lm_readn(f, ts, LM_NS) && lm_readn(f, th, LM_NH) && lm_readn(f, td, 2))
	{
		if (row < 0 || row > lm_np || sc < 0 || sc >= LM_NS)
			break;
		BOTLIB_LMLogits(F, row, -1, ls, NULL, NULL);
		BOTLIB_LMLogits(F, row, sc, NULL, lh, ld);
		for (int k = 0; k < LM_NS; k++)
			worst = fmaxf(worst, fabsf(ls[k] - ts[k]));
		for (int k = 0; k < LM_NH; k++)
			worst = fmaxf(worst, fabsf(lh[k] - th[k]));
		for (int k = 0; k < 2; k++)
			worst = fmaxf(worst, fabsf(ld[k] - td[k]));
		n++;
	}
	fclose(f);
	gi.dprintf("LM parity: %d vectors, largest logit difference %.6f\n", n, worst);
}

static int lm_gun(edict_t *self)
{
	const gitem_t *w = self->client->weapon;
	return w == FindItemByNum(M4_NUM) ? 0 : w == FindItemByNum(SNIPER_NUM) ? 1 : w == FindItemByNum(MP5_NUM) ? 2 :
		(w == FindItemByNum(M3_NUM) || w == FindItemByNum(HC_NUM)) ? 3 : 4;
}

static const char *const lm_gname[] = { "no row", "owner", "air/ladder/water", "link", "guard", "chain", "jump", "dead", "cone", "still", "trace",
	"crouch", "stop", "conecut", "hop" };
enum { LG_ROW, LG_OWNER, LG_AIR, LG_LINK, LG_GUARD, LG_CHAIN, LG_JUMP, LG_DEAD, LG_CONE, LG_STILL, LG_TRACE, LG_CROUCH, LG_STOP };

static void lm_stats(void)
{
	if (!(BOTLIB_LMBits() & 128) || level.framenum < lm_next)
		return;
	lm_next = level.framenum + 60 * HZ;
	char buf[512];
	int n = Q_snprintf(buf, sizeof(buf), "LM drawn %d, %.3f ms a draw;", lm_c[15], lm_c[15] ? lm_cost * 1000.0 / lm_c[15] : 0.0);
	for (int k = 0; k <= 14 && n < (int)sizeof(buf) - 32; k++)
		n += Q_snprintf(buf + n, sizeof(buf) - n, " %s %d", lm_gname[k], lm_c[k]);
	gi.dprintf("%s\n", buf);
	memset(lm_c, 0, sizeof(lm_c));
	lm_cost = 0.0;
}

static qboolean lm_plain(int t)
{
	return t == NODE_MOVE || t == NODE_STEP || t == NODE_ITEM || t == NODE_SPAWNPOINT || t == NODE_POI;
}

// The path 1 s ahead walked at the intended speed: bearing and length of the displacement (lpdata's route wish: where the
// player is 1 s later), and whether every link on it is plain. Returns false with no path.
static qboolean lm_route(edict_t *self, float reach, float route[2], qboolean *plain)
{
	*plain = true;
	if (self->bot.node_list_count <= self->bot.node_list_current)
		return false;
	vec3_t prev, ahead;
	VectorCopy(self->s.origin, prev);
	VectorCopy(self->s.origin, ahead);
	float dist = 0.f;
	int last = -1;
	for (int i = self->bot.node_list_current; i < self->bot.node_list_count && i < MAX_NODELIST && dist < reach; i++)
	{
		const int n = self->bot.node_list[i];
		if (n < 0 || n >= numnodes)
			break;
		if (last >= 0)
		{
			int t = -1;
			for (int k = 0; k < nodes[last].num_links; k++)
				if (nodes[last].links[k].targetNode == n)
				{
					t = nodes[last].links[k].targetNodeType;
					break;
				}
			if (t >= 0 && !lm_plain(t))
				*plain = false;
		}
		if (nodes[n].type == NODE_LADDER || nodes[n].type == NODE_WATER || nodes[n].type == NODE_JUMPPAD || nodes[n].type == NODE_CROUCH)
			*plain = false;
		last = n;
		const float seg = VectorDistance(prev, nodes[n].origin);
		if (dist + seg >= reach && seg > 1.f)
		{
			vec3_t step;
			VectorSubtract(nodes[n].origin, prev, step);
			VectorMA(prev, (reach - dist) / seg, step, ahead);
		}
		else
			VectorCopy(nodes[n].origin, ahead);
		dist += seg;
		VectorCopy(nodes[n].origin, prev);
	}
	const float dx = ahead[0] - self->s.origin[0], dy = ahead[1] - self->s.origin[1], h = sqrtf(dx * dx + dy * dy);
	if (h < 1.f)
		return false;
	route[0] = RAD2DEG(atan2f(dy, dx));
	route[1] = h;
	return true;
}

// The hull's path t s ahead at velocity v: blocked (not a step) or no floor under its end
static qboolean lm_trace_bad(edict_t *self, const float v[2], float t)
{
	vec3_t start, end, down;
	VectorCopy(self->s.origin, start);
	start[2] += 18.f;	// a step's height: stairs are not walls
	end[0] = start[0] + v[0] * t;
	end[1] = start[1] + v[1] * t;
	end[2] = start[2];
	trace_t tr = gi.trace(start, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
	if (tr.startsolid)
		return false;	// can't tell from here: leave it to pmove
	if (tr.fraction < 1.f)
		return true;
	VectorCopy(end, down);
	down[2] -= 18.f + 64.f;
	tr = gi.trace(end, self->mins, self->maxs, down, self, MASK_PLAYERSOLID);
	return tr.fraction >= 1.f;
}

// the model's features at this sample (lpmove.mfeatures, same order and scaling)
static void lm_features(const lm_state_t *s, float yaw, float spd, float hdg, int duck, const float route[2], qboolean hw, int vis_n,
	const float en[3], float vz, int fired, float health, float rt, int gun, float F[LM_NF])
{
	int k = 0;
	for (int i = 0; i < LM_HIST; i++)
		F[k++] = fminf(s->hs[i], 800.f) / 400.f;
	for (int i = 0; i < LM_HIST; i++)
		F[k++] = lm_slog(s->hh[i]);
	for (int i = 0; i < LM_HIST; i++)
		F[k++] = s->hd[i];
	for (int i = 0; i < LM_HIST; i++)
		F[k++] = i < s->hn ? 1.f : 0.f;
	const qboolean mv = spd >= 20.f;
	const float rh = mv ? DEG2RAD(lm_wrap(hdg - yaw)) : 0.f;
	F[k++] = mv ? cosf(rh) : 0.f; F[k++] = mv ? sinf(rh) : 0.f;
	F[k++] = fminf(spd, 800.f) / 400.f; F[k++] = mv;
	const float ref = mv ? hdg : yaw;
	const float rw = hw ? DEG2RAD(lm_wrap(route[0] - ref)) : 0.f, rwv = hw ? DEG2RAD(lm_wrap(route[0] - yaw)) : 0.f;
	F[k++] = hw ? cosf(rw) : 0.f; F[k++] = hw ? sinf(rw) : 0.f;
	F[k++] = hw ? cosf(rwv) : 0.f; F[k++] = hw ? sinf(rwv) : 0.f; F[k++] = fminf(route[1], 700.f) / 400.f;
	const qboolean vis = vis_n > 0;
	const float re = vis ? DEG2RAD(lm_wrap(en[0] - ref)) : 0.f;
	F[k++] = vis; F[k++] = vis ? cosf(re) : 0.f; F[k++] = vis ? sinf(re) : 0.f;
	F[k++] = fabsf(vz) > 50.f; F[k++] = fmaxf(-2.f, fminf(2.f, vz / 300.f)); F[k++] = duck ? 1.f : 0.f; F[k++] = fired ? 1.f : 0.f;
	F[k++] = vis ? logf(fmaxf(en[2], 50.f)) / 7.f : 0.f; F[k++] = 0.f;
	F[k++] = health / 100.f; F[k++] = log1pf(fmaxf(rt, 0.f)) / 5.f;
	for (int g = 0; g < 5; g++)
		F[k++] = g == gun ? 1.f : 0.f;
	F[k++] = 1.f; F[k++] = mv && hw; F[k++] = !mv && hw;
}

// V120, route preview. The selected mode uses the existing path directly.
// Keep three past positions and one second of continuity, even with bot_lm off.
static cvar_t *bot_route_preview;
typedef struct
{
	int frame, round_frame, count, last_seen;
	float xy[3][2];
} preview_history_t;
static preview_history_t preview_history[MAX_CLIENTS + 1];
SEAT_STATE(preview_history, 0)

static void preview_record(edict_t *self)
{
	if (!bot_route_preview)
		bot_route_preview = gi.cvar("bot_route_preview", "0", 0);
	const int id = (int)(self - g_edicts);
	if (!bot_route_preview->value || id < 1 || id > MAX_CLIENTS || !self->client)
		return;
	preview_history_t *s = &preview_history[id];
	const int rf = BOTLIB_RoundFrames();
	if (rf <= 0 || !IS_ALIVE(self))
	{
		s->count = 0;
		return;
	}
	if (!s->count || level.framenum != s->frame + 1 || rf <= s->round_frame)
	{
		s->count = 0;
		s->last_seen = 0;
	}
	s->frame = level.framenum;
	s->round_frame = rf;
	if (s->count < 10)
		s->count++;
	memmove(s->xy + 1, s->xy, 2 * sizeof(s->xy[0]));
	s->xy[0][0] = self->s.origin[0];
	s->xy[0][1] = self->s.origin[1];
	float enemy[3];
	if (BOTLIB_LPSeen(self, enemy) > 0 || self->bot.see_enemies)
		s->last_seen = level.framenum;
}

// Called before the normal turn filter. Only adjust the gaze target on ordinary paths.
void BOTLIB_RoutePreview(edict_t *self, float *target)
{
	if (!bot_route_preview || !bot_route_preview->value || !self->client || !IS_ALIVE(self) ||
		self->bot.see_enemies || self->bot.touching_ladder || self->waterlevel || self->bot.aim.water_exit_valid)
		return;
	const int id = (int)(self - g_edicts);
	if (id < 1 || id > MAX_CLIENTS)
		return;
	const preview_history_t *s = &preview_history[id];
	if (s->frame + 1 != level.framenum || s->count < 10 || BOTLIB_RoundFrames() < 10 ||
		(s->last_seen && level.framenum - s->last_seen < 10))
		return;

	const float dx = self->s.origin[0] - s->xy[2][0], dy = self->s.origin[1] - s->xy[2][1];
	const float travel = hypotf(dx, dy);
	if (travel < 54.f || travel > 195.f)
		return;
	float route[2];
	qboolean plain;
	if (!lm_route(self, 260.f, route, &plain) || !plain || route[1] < 100.f)
		return;
	const float theta = RAD2DEG(atan2f(dy, dx));
	const float diff = lm_wrap(route[0] - *target);
	if (fabsf(lm_wrap(route[0] - theta)) > 110.f || fabsf(diff) > 105.f ||
		fabsf(lm_wrap(route[0] - self->s.angles[YAW])) > 105.f)
		return;
	const float pull = fmaxf(-40.f, fminf(40.f, diff));
	if (fabsf(pull) > .05f)
		*target = anglemod(*target + pull);
}

// After the command is built, before the strafe-jump executor. guard_moved: the stuck watchdog or the ledge / link / water guards
// changed the move this frame. Returns 1 when the model wrote the move (forwardmove / sidemove, and upmove with bit 4).
int BOTLIB_LMCmd(edict_t *self, usercmd_t *ucmd, qboolean guard_moved)
{
	preview_record(self);
	const int bits = BOTLIB_LMBits();
	if (!bits)
		return 0;
	const int cl = (int)(self - g_edicts);
	if (cl < 0 || cl > MAX_CLIENTS || !self->client)
		return 0;
	lm_state_t *s = &lm_st[cl];
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	const float hdg = sp > 0.01f ? RAD2DEG(atan2f(self->velocity[1], self->velocity[0])) : s->hdg;
	const int duck = (self->client->ps.pmove.pm_flags & PMF_DUCKED) ? 1 : 0;
	// realized history: the last sample's speed, the heading change into this one, the last crouch (lpmove.mhistory)
	const float last_tsp = s->tsp, last_thd = s->thd;
	const qboolean had_t = s->tframe == level.framenum - 1;
	if (s->frame != level.framenum - 1 || !IS_ALIVE(self))
	{
		memset(s, 0, sizeof(*s));
		s->hdg = hdg;
	}
	else
	{
		memmove(s->hs + 1, s->hs, sizeof(float) * (LM_HIST - 1));
		memmove(s->hh + 1, s->hh, sizeof(float) * (LM_HIST - 1));
		memmove(s->hd + 1, s->hd, sizeof(float) * (LM_HIST - 1));
		s->hs[0] = s->spd;
		s->hh[0] = s->spd >= 20.f && sp >= 20.f ? lm_wrap(hdg - s->hdg) : 0.f;
		s->hd[0] = (float)s->duck;
		s->hn = s->hn < LM_HIST ? s->hn + 1 : LM_HIST;
	}
	s->frame = level.framenum;
	s->spd = sp;
	s->hdg = hdg;
	s->duck = duck;
	lm_load();
	lm_stats();
	int row = self->bot.skill.persona > 0 && self->bot.skill.persona <= LM_MAXP ? lm_pers[self->bot.skill.persona] : -1;
	// who owns this sample
	const int kind = lm_kind[cl].frame == level.framenum ? lm_kind[cl].kind : LMK_NONE;
	float vis_en[3] = { 0, 0, 0 };
	const int vis_n = BOTLIB_LPSeen(self, vis_en);
	int why = -1;
	qboolean hold = false;
	if (!lm_ok || row < 0)
		why = LG_ROW;
	else if (!IS_ALIVE(self))
		why = LG_DEAD;
	else if (self->bot.touching_ladder || self->waterlevel > 1 || !self->groundentity)
		why = LG_AIR;
	else if (BOTLIB_StrafeJumpActive(self))
		why = LG_CHAIN;
	else if (ucmd->upmove > 0 || (self->bot.bi.actionflags & (ACTION_JUMP | ACTION_BOXJUMP)))
		why = LG_JUMP;
	else if (guard_moved)
		why = LG_GUARD;
	else if ((kind == LMK_RUN || kind == LMK_WALK) && vis_n == 0 && !self->bot.see_enemies && (bits & 1))
		;
	else if (kind == LMK_VIS && (bits & 2))
		;
	else if (kind == LMK_HOP && vis_n == 0 && !self->bot.see_enemies && (bits & 32))
		;
	else if ((kind == LMK_HOLD || kind == LMK_STOP) && vis_n == 0 && !self->bot.see_enemies && (bits & 8))
		hold = true;
	else
		why = LG_OWNER;
	float route[2] = { 0.f, 0.f };
	qboolean hw = false, plain = true;
	if (why < 0 && !hold)
	{
		const float reach = fminf(fmaxf(lm_kind[cl].cap, 0.f), 300.f);
		hw = reach > 1.f && lm_route(self, reach, route, &plain);
		if (!hw && reach > 1.f && (self->bot.bi.dir[0] != 0.f || self->bot.bi.dir[1] != 0.f))
		{
			route[0] = RAD2DEG(atan2f(self->bot.bi.dir[1], self->bot.bi.dir[0]));
			route[1] = reach;
			hw = true;
		}
		if (!plain)
			why = LG_LINK;
	}
	if (why < 0 && hw && bot_lm_cone->value > 0.f && sp >= 20.f)
	{
		s->out = fabsf(lm_wrap(hdg - route[0])) > bot_lm_cone->value ? s->out + 1 : 0;
		if (s->out > (int)bot_lm_lag->value)
			why = LG_CONE;
	}
	else if (why >= 0)
		s->out = 0;
	if (why < 0 && hw && bot_lm_still->value > 0.f && s->still >= (int)bot_lm_still->value)
	{
		s->still = 0;
		why = LG_STILL;
	}
	if (why >= 0)
	{
		lm_c[why]++;
		s->tframe = 0;
		if (why != LG_STILL && why != LG_CONE)
			s->still = 0;
		return 0;
	}
	const clock_t c0 = clock();
	const float yaw = self->s.angles[YAW];
	float F[LM_NF], ls[LM_NS], lh[LM_NH], ld[2];
	lm_features(s, yaw, sp, hdg, duck, route, hw, vis_n, vis_en, self->velocity[2], (self->client->buttons & BUTTON_ATTACK) ? 1 : 0,
		(float)self->health, bot_lm_rtmax->value > 0.f ? fminf(BOTLIB_TAC_SecondsSinceAction(), bot_lm_rtmax->value) : BOTLIB_TAC_SecondsSinceAction(),
		lm_gun(self), F);
	const float temp = bot_lm_temp->value > 0.05f ? bot_lm_temp->value : 1.f;
	const int st = (vis_n > 0 ? 4 : 0) + (sp < 20.f ? 0 : sp < 230.f ? 1 : sp < 330.f ? 2 : 3);
	const qboolean cal = bot_lm_cal->value != 0.f;
	// bot_lm_escale / eheads: the embedding row each head reads
	const float *e0 = lm_emb + (size_t)row * lm_ne, *es = lm_embs ? lm_embs + (size_t)row * lm_ne : e0;
	const int eh = lm_embs ? (int)bot_lm_eheads->value : 0;
	lm_erow = (eh & 1) ? es : e0;
	BOTLIB_LMLogits(F, row, -1, ls, NULL, NULL);
	if ((eh & 8) && !(eh & 1))
	{
		// the stop classes' share from the scaled embedding, the moving classes' shares from the file's
		float l2[LM_NS], m1 = -1e30f, m2 = -1e30f, z1 = 0.f, z2 = 0.f, s1 = 0.f, s2 = 0.f;
		lm_erow = es;
		BOTLIB_LMLogits(F, row, -1, l2, NULL, NULL);
		for (int k = 0; k < LM_NS; k++)
		{
			m1 = fmaxf(m1, ls[k]);
			m2 = fmaxf(m2, l2[k]);
		}
		for (int k = 0; k < LM_NS; k++)
		{
			z1 += expf(ls[k] - m1);
			z2 += expf(l2[k] - m2);
			if (k < 2)
			{
				s1 += expf(ls[k] - m1);
				s2 += expf(l2[k] - m2);
			}
		}
		const float pu = fminf(s1 / z1, 0.999f), ps = fminf(s2 / z2, 0.999f);
		for (int k = 0; k < LM_NS; k++)
			ls[k] = k < 2 ? l2[k] - m2 - logf(z2) : ls[k] - m1 - logf(z1) - logf(1.f - pu) + logf(1.f - ps);
	}
	// bot_lm_vmin: while the route moves, speed classes wholly under this are not drawn (no stops or crawls mid-route)
	static const float lm_se[LM_NS] = { 20, 40, 80, 130, 180, 230, 260, 290, 310, 325, 340, 360, 390, 430, 500, 650, 1200 };
	float smask[LM_NS];
	const qboolean vmin = hw && bot_lm_vmin->value > 0.f;
	for (int k = 0; k < LM_NS; k++)
		smask[k] = vmin && lm_se[k] <= bot_lm_vmin->value ? -1e9f : 0.f;
	const int sc = lm_draw(ls, LM_NS, temp, cal ? lm_stab[st] : NULL, vmin ? smask : NULL);
	const float *eH = (eh & 2) ? es : e0, *eD = (eh & 4) ? es : e0;
	if (lm_erow != eH)
	{
		float lx[LM_NS];
		lm_erow = eH;
		BOTLIB_LMLogits(F, row, -1, lx, NULL, NULL);
	}
	BOTLIB_LMLogits(F, row, sc, NULL, lh, ld);
	if (eD != eH)
	{
		float lx[LM_NS], hx[LM_NH];
		lm_erow = eD;
		BOTLIB_LMLogits(F, row, -1, lx, NULL, NULL);
		BOTLIB_LMLogits(F, row, sc, NULL, hx, ld);
	}
	lm_erow = NULL;
	// the heading: classes against the reference (the current heading when moving, else the route wish, else the view)
	const float ref = sp >= 20.f ? hdg : hw ? route[0] : yaw;
	float mask[LM_NH], mmax_p = 1e9f, mmax_m = 1e9f;
	const float cone = hw ? bot_lm_cone->value : 0.f;
	if (cone > 0.f)
	{
		const float off0 = lm_wrap(ref - route[0]), lc = fmaxf(cone, fabsf(off0));
		mmax_p = lc - off0;
		mmax_m = lc + off0;
	}
	int cut = 0;
	for (int k = 0; k < LM_NH; k++)
	{
		mask[k] = 0.f;
		if (k > 0 && cone > 0.f)
		{
			const float lo = lm_ye[(k - 1) / 2], mx = ((k - 1) % 2) == 1 ? mmax_m : mmax_p;
			if (lo > mx)
				mask[k] = -1e9f;
		}
	}
	const int hc = lm_draw(lh, LM_NH, temp, cal ? lm_htab[st] : NULL, cone > 0.f ? mask : NULL);
	const int dc = lm_draw(ld, 2, temp, NULL, NULL);
	int u = (int)(random() * LM_NQ);
	if (u >= LM_NQ)
		u = LM_NQ - 1;
	float tsp = lm_qs[sc][u];
	if ((bits & 512) && hw)
	{
		// the bot's own pace on route legs: the speed its command asks for (pmove caps it at 300), the model's heading and crouch
		const float bf = ucmd->forwardmove, bs = ucmd->sidemove;
		tsp = fminf(sqrtf(bf * bf + bs * bs), 300.f);
	}
	float dh = lm_mag(lm_qh[hc], hc);
	if (cone > 0.f && hc > 0)
	{
		const float d0 = dh;
		dh = dh > 0.f ? fminf(dh, fmaxf(mmax_p, 0.f)) : -fminf(-dh, fmaxf(mmax_m, 0.f));
		cut = d0 != dh;
	}
	if (kind == LMK_HOP || (bits & 256))
	{
		if (tsp >= bot_lm_hop->value)
		{
			lm_c[14]++;	// a hop speed: the executor may plan its chain, the bot's command stands
			s->tframe = 0;
			s->still = 0;
			lm_cost += (double)(clock() - c0) / CLOCKS_PER_SEC;
			return 0;
		}
		if (kind == LMK_HOP)
			BOTLIB_StrafeJumpHold(self, level.framenum + 2);
	}
	float thd = tsp >= 20.f ? lm_wrap(ref + dh) : hdg;
	const qboolean crouch = (bits & 4) ? dc == 1 : (ucmd->upmove < 0);
	const float maxs = crouch || duck ? 100.f : 300.f;
	const qboolean stop = tsp < 40.f;
	if (hw && stop)
		s->still++;
	else
		s->still = 0;
	float tv[2] = { tsp >= 20.f ? tsp * cosf(DEG2RAD(thd)) : 0.f, tsp >= 20.f ? tsp * sinf(DEG2RAD(thd)) : 0.f };
	int tcut = 0;
	if ((bits & 16) && tsp >= 20.f && lm_trace_bad(self, tv, bot_lm_ahead->value))
	{
		// the drawn way is blocked or leaves the floor: the bot's own direction at the drawn speed
		const float bd = sqrtf(self->bot.bi.dir[0] * self->bot.bi.dir[0] + self->bot.bi.dir[1] * self->bot.bi.dir[1]);
		if (bd > 0.01f)
		{
			tv[0] = tsp * self->bot.bi.dir[0] / bd;
			tv[1] = tsp * self->bot.bi.dir[1] / bd;
			thd = RAD2DEG(atan2f(tv[1], tv[0]));
		}
		else
			tv[0] = tv[1] = 0.f;
		tcut = 1;
	}
	// the controller: ground friction first, then the wish vector that brings the velocity to tv in this frame
	const float dt = FRAMETIME;
	float vf[2] = { self->velocity[0], self->velocity[1] };
	if (sp > 0.01f)
	{
		const float ns = fmaxf(sp - fmaxf(sp, 100.f) * 6.f * dt, 0.f);
		vf[0] *= ns / sp;
		vf[1] *= ns / sp;
	}
	const float d[2] = { tv[0] - vf[0], tv[1] - vf[1] }, dn = sqrtf(d[0] * d[0] + d[1] * d[1]);
	float fm = 0.f, sm = 0.f;
	if (dn > 1.f)
	{
		const float w[2] = { d[0] / dn, d[1] / dn };
		const float cur = vf[0] * w[0] + vf[1] * w[1];
		float W = dn + fmaxf(cur, 0.f);	// pmove adds min(accelerate * dt * W, W - cur), accelerate * dt = 1 at 10 Hz
		W = fminf(W, maxs);
		const float pyaw = DEG2RAD(SHORT2ANGLE(ucmd->angles[YAW] + self->client->ps.pmove.delta_angles[YAW]));
		const float fw[2] = { cosf(pyaw), sinf(pyaw) }, rt[2] = { sinf(pyaw), -cosf(pyaw) };
		fm = W * (w[0] * fw[0] + w[1] * fw[1]);
		sm = W * (w[0] * rt[0] + w[1] * rt[1]);
	}
	ucmd->forwardmove = (short)roundf(fm);
	ucmd->sidemove = (short)roundf(sm);
	if (bits & 4)
		ucmd->upmove = crouch ? -SPEED_RUN : 0;
	s->tsp = tsp;
	s->thd = thd;
	s->tframe = level.framenum;
	lm_c[15]++;
	lm_c[LG_TRACE] += tcut;
	lm_c[LG_CROUCH] += crouch && (bits & 4);
	lm_c[LG_STOP] += stop;
	lm_c[13] += cut;
	lm_cost += (double)(clock() - c0) / CLOCKS_PER_SEC;
	if ((bits & 64) && bot_lm_xn->value >= 1.f && (int)(random() * bot_lm_xn->value) == 0)
	{
		// LMX row kind st sc hc dc tsp thd-route wd cut tcut | last target speed, realized speed, last target heading - realized heading |
		// fm sm um | 52 features (persona rows only, no names)
		char buf[1400];
		int n = Q_snprintf(buf, sizeof(buf), "LMX %d %d %d %d %d %d %.1f %.1f %.1f %d %d | %.1f %.1f %.1f | %.0f %.0f %d |", row, kind, st, sc, hc, dc, tsp,
			hw ? lm_wrap(thd - route[0]) : 999.f, hw ? route[1] : 0.f, cut, tcut, had_t ? last_tsp : -1.f, sp, had_t && sp >= 20.f ? lm_wrap(last_thd - hdg) : 999.f,
			fm, sm, ucmd->upmove);
		for (int k = 0; k < LM_NF && n < (int)sizeof(buf) - 16; k++)
			n += Q_snprintf(buf + n, sizeof(buf) - n, " %.4g", F[k]);
		gi.dprintf("%s\n", buf);
	}
	return 1;
}
