// botlib_lp.c -- bot_lp (bits, default 0 = off; v68lp): the learned realization model of the view. One small network with a
// per-player embedding draws, at 10 Hz, the next view step (yaw class, then pitch class given the yaw class; sizes from per-class
// quantiles) from what the bot's own code already knows: where its look or aim target is against the view, the enemy in line of
// sight, where the last one was seen, its own movement, weapon, health, and its own last six view steps. Where the bot looks
// stays the writers' (HLDecide, the arbiter, the aim); how the view gets there is drawn from the persona's player. The model is
// trained on people's 10 Hz frames (v68lp/an/lpmodel.py) and exported by lpexport.py; its twin in python is
// lpmodel.features / Net.sample, and lpexport.py's parity check compares this file's logits with it.
//
//  1 = out of view (no enemy in line of sight): the step replaces the filter's (HLFilter, the nav writer)
//  2 = in view as well (the aim's pursuit); the reaction onset, the fire gate and every target choice stay the bot's
// 128 = counters (an LP console line a minute: frames drawn, guarded, cost)
// Guards that always win: dead, ladders, water and the forced view, the onset of a turn toward a new enemy (reaction time),
// a zoomed scope, no model for the persona (the pooled embedding is used instead when bot_lp_pooled 1).
// bot_lp_file: the exported model (text); bot_lp_temp: sampling temperature (1).
// v69lp (stage 2), all off by default:
//  4 = with 2: in view the aim's spring keeps the view while the trigger is down (a shot this frame or within bot_lp_trig s) and
//      for every sample but the first bot_lp_ilen after a burst; on those the model draws rests and corrections inside
//      bot_lp_icone deg of the aim point
//  8 = the pitch stays the bot's (the model draws the yaw only)
// 16 = the route input is the path 1 s ahead (the node list walked at the current speed), as the model was trained, not the velocity
// 256 = the learned head's own draws (bot_vhead, per player) stay the head's: the model takes only the samples the filter would
//      make (lag hand-backs, vetoes, the HL turns); v67real's budget: the head's draws already carry the player (rho +0.8)
// 64 = an LPX console line for 1 in bot_lp_xn draws: player row, calibration state, the drawn classes and steps, the 53 features
// bot_lp_fix (deg, 0 = off): out of view the model's look target holds where it was set until the filter's target has moved this far
//   from it (a fixation, as the training targets are: they hold until the person looks elsewhere)
// bot_lp_dwell (samples, 0 = off): with bot_lp_fix, a held target is not replaced sooner than this after it was set unless the
//   filter's target moves bot_lp_big deg (30) from it: the filter's target jumps 10 deg+ on 23% of samples (node changes,
//   source switches), a person's fixation target far less often
// v70lt:
// 512 = a learned look target (bot_lp_tfile, the look-target model): out of view it draws, as people's fixations go, whether the look
//      target moves on and where the next one is against the view; the filter, the head and the model then steer to it, held within
//      bot_lp_tanch deg of yaw / bot_lp_tanchp of pitch of the writers' target. Only on samples that are not threat bearings unless
//      bot_lp_tthr 1. bot_lp_tmode 0: the learned target is dragged along with the writers' target to stay in range; 1: it stays put, and
//      when the writers' target leaves the range a new fixation starts on the writers' target (their target jumps 10 deg+ on a third
//      of samples in the game, so dragging keeps the view from ever arriving)
// 1024 = in a turn the model's target is the decided bearing (HLDecide's hl_yaw / hl_pitch), not the turn's moving point (vw_tgt, which
//      steps 15 or 45 deg a frame toward it; the model then only followed the bot's own ramp). Also the anchor of bit 512.
// bot_lp_escale (1 = off): every player's embedding is moved away from the players' mean by this factor at load (parity is checked
//   before, on the file's own embedding)
// bot_lp_tcone / bot_lp_cone (deg, 0 = off): out of view a draw may not take the view further than this off the filter's target
//   when it is a threat bearing (bot_vhead 8's rule) / any other target; classes that would are masked, sizes are capped at the
//   cone's edge, and after bot_lp_lag samples outside it the filter brings the view back (bot_vhead's cone)

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

#define LP_NF 53
#define LP_HIST 6
#define LP_MAXE 32
#define LP_MAXH 512
#define LP_NY 55
#define LP_NYT (LP_NY + 1)	// the look-target model's yaw head: the next target's offset class, or "stay" (last)
#define LP_NP 27
#define LP_NQ 32
#define LP_NST 8
#define LP_MAXP 256
#define LP_P1 128

static cvar_t *bot_lp, *bot_lp_file, *bot_lp_temp, *bot_lp_pooled, *bot_lp_fix, *bot_lp_tcone, *bot_lp_cone, *bot_lp_lag, *bot_lp_icone,
	*bot_lp_trig, *bot_lp_ilen, *bot_lp_xn, *bot_lp_dwell, *bot_lp_big, *bot_lp_escale, *bot_lp_tfile, *bot_lp_tanch, *bot_lp_tanchp,
	*bot_lp_tthr, *bot_lp_tmode;
static const float lp_ye[28] = { 0.05f, 0.15f, 0.3f, 0.5f, 0.75f, 1.f, 1.5f, 2.f, 3.f, 4.f, 5.f, 6.f, 7.5f, 9.f, 11.f, 13.f, 15.f, 18.f, 20.f, 25.f,
	30.f, 40.f, 50.f, 60.f, 80.f, 100.f, 130.f, 180.f };	// lpmodel.YE: yaw class k > 0 is |step| in [ye[(k-1)/2], ye[(k-1)/2+1]), sign by k's parity
static int lp_v2[8];	// v69lp counters: held-target jumps, cone-cut draws, cone hand-backs, in-view between bursts, trigger, route ahead, pitch kept, LPX
typedef struct
{
	char path[MAX_OSPATH];
	qboolean read, ok;
	float escale_at;	// bot_lp_escale the loaded embedding was scaled with
	int ne, nh, np, ny;	// embedding size, hidden, players (the pooled row is np), yaw classes
	float *emb, *w1, *b1, *w2, *b2, *w3, *b3, *wy, *by, *wp1, *bp1, *wp, *bp;
	float *qy, *ytab;	// ny x LP_NQ; LP_NST x 3 x ny
	float qp[LP_NP][LP_NQ], ptab[LP_NST][LP_NP];
	int pers[LP_MAXP + 1];	// persona -> player row (-1 none)
} lp_net_t;
static lp_net_t lp_vn, lp_tn;	// the view model (bot_lp_file), the look-target model (bot_lp_tfile, bit 512)
static int lp_t2[4];	// v70lt counters: target draws, target moves, targets applied, anchor clamps
static int lp_drawn, lp_guarded, lp_inview, lp_next, lp_g[5];	// guards: no model / no player row, the filter's, scope, dead, view bits
static double lp_cost;

typedef struct
{
	int frame;			// last frame seen
	float yaw, pitch;		// the view at that frame
	float hy[LP_HIST], hp[LP_HIST];
	int hn;
	float ty, tp;			// last look target
	int fsw;			// samples since it moved 1 deg+
	int tgt;			// client of the last LOS enemy (-1)
	float ey;			// its bearing last sample
	vec3_t mem;			// where the last LOS enemy was seen
	int mem_frame;			// -1: none
	qboolean held;			// bot_lp_fix: a held target (hy_, hp_)
	float hty, htp;
	int out;			// samples outside the cone
	int trig_frame;			// last frame the trigger was down (bit 4)
	float lty;			// the filter's (live) target yaw last frame (LPX: how fast it moves)
	int held_frame;			// frame the held target was last set (bot_lp_dwell)
	int seen_frame, seen_n;		// v70mv: this frame's enemies in line of sight and the nearest one's bearing (BOTLIB_LPSeen)
	float seen[3];
	qboolean lt_on;			// bit 512: a learned look target (lt_y, lt_p), set lt_age samples ago
	float lt_y, lt_p;
	int lt_age, lt_frame;		// lt_frame: last frame the target model ran
} lp_state_t;
static lp_state_t lp_st[MAX_CLIENTS + 1];
SEAT_STATE(lp_st, 0)

void BOTLIB_LPLogits(const lp_net_t *n, const float F[LP_NF], int row, int ycls_fixed, float *ly, float lpch[LP_NP], int *ycls_out, float temp,
	const float *ybias);
static void lp_parity(const lp_net_t *n);

int BOTLIB_LPBits(void)
{
	if (!bot_lp)
	{
		bot_lp = gi.cvar("bot_lp", "0", 0);
		bot_lp_file = gi.cvar("bot_lp_file", "", 0);
		bot_lp_temp = gi.cvar("bot_lp_temp", "1", 0);
		bot_lp_pooled = gi.cvar("bot_lp_pooled", "0", 0);
		bot_lp_fix = gi.cvar("bot_lp_fix", "0", 0);
		bot_lp_tcone = gi.cvar("bot_lp_tcone", "0", 0);
		bot_lp_cone = gi.cvar("bot_lp_cone", "0", 0);
		bot_lp_lag = gi.cvar("bot_lp_lag", "3", 0);
		bot_lp_icone = gi.cvar("bot_lp_icone", "4", 0);
		bot_lp_trig = gi.cvar("bot_lp_trig", "0.3", 0);
		bot_lp_ilen = gi.cvar("bot_lp_ilen", "3", 0);
		bot_lp_xn = gi.cvar("bot_lp_xn", "20", 0);
		bot_lp_dwell = gi.cvar("bot_lp_dwell", "0", 0);
		bot_lp_big = gi.cvar("bot_lp_big", "30", 0);
		bot_lp_escale = gi.cvar("bot_lp_escale", "1", 0);
		bot_lp_tfile = gi.cvar("bot_lp_tfile", "", 0);
		bot_lp_tanch = gi.cvar("bot_lp_tanch", "30", 0);
		bot_lp_tanchp = gi.cvar("bot_lp_tanchp", "15", 0);
		bot_lp_tthr = gi.cvar("bot_lp_tthr", "0", 0);
		bot_lp_tmode = gi.cvar("bot_lp_tmode", "0", 0);
	}
	return (int)bot_lp->value;
}

static float lp_wrap(float d)
{
	d = fmodf(d + 180.f, 360.f);
	return (d < 0.f ? d + 360.f : d) - 180.f;
}

static float lp_slog(float x)
{
	return (x < 0.f ? -1.f : 1.f) * log1pf(fabsf(x)) / 3.f;
}

static float *lp_alloc(int n)
{
	return calloc((size_t)n, sizeof(float));
}

static int lp_readn(FILE *f, float *dst, int n)
{
	for (int i = 0; i < n; i++)
		if (fscanf(f, "%f", &dst[i]) != 1)
			return 0;
	return 1;
}

static void lp_free(lp_net_t *n)
{
	float **all[] = { &n->emb, &n->w1, &n->b1, &n->w2, &n->b2, &n->w3, &n->b3, &n->wy, &n->by, &n->wp1, &n->bp1, &n->wp, &n->bp, &n->qy, &n->ytab };
	for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++)
	{
		free(*all[i]);
		*all[i] = NULL;
	}
}

// Text file: "LP1 nf ne nh ny np nq nst np1 players", then blocks "<tag> <count>" followed by count floats (row-major, input-major
// for weights: w[i * out + j]), then "p <persona id> <row>" lines. ny is LP_NY for the view model, LP_NYT for the look-target model.
static void lp_load(lp_net_t *n, const char *file, int ny_want, float escale)
{
	if (n->read && !strcmp(n->path, file) && n->escale_at == escale)
		return;
	n->read = true;
	n->ok = false;
	n->escale_at = escale;
	lp_free(n);
	Q_strlcpy(n->path, file, sizeof(n->path));
	for (int i = 0; i <= LP_MAXP; i++)
		n->pers[i] = -1;
	if (!n->path[0])
		return;
	FILE *f = fopen(n->path, "r");
	if (!f)
	{
		gi.dprintf("LP: can't open %s\n", n->path);
		return;
	}
	char tag[32];
	int nf, ny, np, nq, nst, np1, players;
	if (fscanf(f, "%31s %d %d %d %d %d %d %d %d %d", tag, &nf, &n->ne, &n->nh, &ny, &np, &nq, &nst, &np1, &players) != 10 || strcmp(tag, "LP1") ||
		nf != LP_NF || ny != ny_want || np != LP_NP || nq != LP_NQ || nst != LP_NST || np1 != LP_P1 || n->ne < 1 || n->ne > LP_MAXE ||
		n->nh < 8 || n->nh > LP_MAXH || players < 1)
	{
		gi.dprintf("LP: %s: wrong layout\n", n->path);
		fclose(f);
		return;
	}
	n->np = players;
	n->ny = ny;
	const int NE = n->ne, NH = n->nh;
	struct { const char *tag; float **dst; int n; } blk[] = {
		{ "emb", &n->emb, (players + 1) * NE },
		{ "w1", &n->w1, (LP_NF + NE) * NH }, { "b1", &n->b1, NH },
		{ "w2", &n->w2, (NH + NE) * NH }, { "b2", &n->b2, NH },
		{ "w3", &n->w3, NH * NH }, { "b3", &n->b3, NH },
		{ "wy", &n->wy, NH * ny }, { "by", &n->by, ny },
		{ "wp1", &n->wp1, (NH + ny) * LP_P1 }, { "bp1", &n->bp1, LP_P1 },
		{ "wp", &n->wp, LP_P1 * LP_NP }, { "bp", &n->bp, LP_NP },
		{ "qy", &n->qy, ny * LP_NQ },
	};
	int ok = 1;
	for (size_t b = 0; b < sizeof(blk) / sizeof(blk[0]) && ok; b++)
	{
		int cnt;
		ok = fscanf(f, "%31s %d", tag, &cnt) == 2 && !strcmp(tag, blk[b].tag) && cnt == blk[b].n;
		if (ok)
		{
			*blk[b].dst = lp_alloc(cnt);
			ok = lp_readn(f, *blk[b].dst, cnt);
		}
	}
	n->ytab = lp_alloc(LP_NST * 3 * ny);
	struct { const char *tag; float *dst; int n; } tab[] = {
		{ "qp", &n->qp[0][0], LP_NP * LP_NQ }, { "ytab", n->ytab, LP_NST * 3 * ny }, { "ptab", &n->ptab[0][0], LP_NST * LP_NP },
	};
	for (size_t b = 0; b < sizeof(tab) / sizeof(tab[0]) && ok; b++)
	{
		int cnt;
		ok = fscanf(f, "%31s %d", tag, &cnt) == 2 && !strcmp(tag, tab[b].tag) && cnt == tab[b].n && lp_readn(f, tab[b].dst, cnt);
	}
	int npers = 0;
	char id[64];
	int row;
	while (ok && fscanf(f, "%31s", tag) == 1)
	{
		if (strcmp(tag, "p") || fscanf(f, "%63s %d", id, &row) != 2)
			break;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p > 0 && p <= LP_MAXP && row >= 0 && row < players)
		{
			n->pers[p] = row;
			npers++;
		}
	}
	fclose(f);
	n->ok = ok;
	gi.dprintf("LP: %s: %s, hidden %d, embedding %d, %d yaw classes, %d players, %d personas with their player\n", n->path, ok ? "ok" : "BROKEN",
		NH, NE, ny, players, npers);
	if (n->ok)
		lp_parity(n);
	if (n->ok && escale != 1.f)
	{
		// bot_lp_escale: each player's embedding moved away from the players' mean by this factor (the model's samples spread the
		// personas 0.6x as far apart as people are; v69lp's budget)
		float c[LP_MAXE] = { 0 };
		for (int p = 0; p < players; p++)
			for (int j = 0; j < NE; j++)
				c[j] += n->emb[p * NE + j] / players;
		for (int p = 0; p < players; p++)
			for (int j = 0; j < NE; j++)
				n->emb[p * NE + j] = c[j] + escale * (n->emb[p * NE + j] - c[j]);
	}
}

static float lp_gelu(float x)
{
	return 0.5f * x * (1.f + erff(x * 0.70710678f));
}

// out[j] = b[j] + sum_i in[i] * w[i * no + j]
static void lp_dense(const float *in, int ni, const float *w, const float *b, int no, float *out)
{
	for (int j = 0; j < no; j++)
		out[j] = b[j];
	for (int i = 0; i < ni; i++)
	{
		const float a = in[i];
		if (a == 0.f)
			continue;
		const float *restrict row = w + (size_t)i * no;
		for (int j = 0; j < no; j++)
			out[j] += a * row[j];
	}
}

static int lp_draw(const float *logit, int n, float temp, const float *bias)
{
	float m = -1e30f, p[LP_NYT], s = 0.f;
	for (int k = 0; k < n; k++)
	{
		p[k] = logit[k] / temp + (bias ? bias[k] : 0.f);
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

static float lp_mag(const float *q, int cls)
{
	int u = (int)(random() * LP_NQ);
	if (u >= LP_NQ)
		u = LP_NQ - 1;
	const float sign = cls == 0 ? (random() < 0.5f ? -1.f : 1.f) : (((cls - 1) % 2) == 1 ? -1.f : 1.f);
	return sign * q[u];
}

// The model's features at this sample (lpmodel.features, same order and scaling)
void BOTLIB_LPFeatures(const float hy[LP_HIST], const float hp[LP_HIST], int hn, float yaw, float pitch, const float look[2], int fsw,
	int vis_n, const float en[3], float er, qboolean has_mem, const float mem[3], const float route[2], const float vel[3], float speed,
	int ducked, int fired, int gun, float health, float rt, float F[LP_NF])
{
	int k = 0;
	for (int i = 0; i < LP_HIST; i++)
		F[k++] = lp_slog(hy[i]);
	for (int i = 0; i < LP_HIST; i++)
		F[k++] = lp_slog(hp[i]);
	for (int i = 0; i < LP_HIST; i++)
		F[k++] = i < hn ? 1.f : 0.f;
	const float rfy = lp_wrap(look[0] - yaw), rfp = look[1] - pitch;
	F[k++] = lp_slog(rfy); F[k++] = lp_slog(rfp); F[k++] = rfy / 90.f; F[k++] = 1.f;
	F[k++] = pitch / 45.f; F[k++] = fminf((float)fsw, 20.f) / 10.f;
	const qboolean vis = vis_n > 0;
	const float rey = vis ? lp_wrap(en[0] - yaw) : 0.f, rep = vis ? en[1] - pitch : 0.f;
	F[k++] = vis; F[k++] = fminf((float)vis_n, 3.f) / 3.f; F[k++] = lp_slog(rey); F[k++] = lp_slog(rep); F[k++] = rey / 90.f;
	F[k++] = vis ? logf(fmaxf(en[2], 50.f)) / 7.f : 0.f; F[k++] = vis ? lp_slog(er) : 0.f;
	F[k++] = has_mem; F[k++] = has_mem ? lp_slog(lp_wrap(mem[0] - yaw)) : 0.f; F[k++] = has_mem ? lp_slog(mem[1] - pitch) : 0.f;
	F[k++] = has_mem ? log1pf(mem[2]) / 3.f : 0.f;
	const qboolean hw = route[1] > 1.f;
	const float rwy = hw ? DEG2RAD(lp_wrap(route[0] - yaw)) : 0.f;
	F[k++] = hw ? cosf(rwy) : 0.f; F[k++] = hw ? sinf(rwy) : 0.f; F[k++] = fminf(route[1], 600.f) / 400.f;
	const float yr = DEG2RAD(yaw);
	F[k++] = (vel[0] * cosf(yr) + vel[1] * sinf(yr)) / 400.f;
	F[k++] = (-vel[0] * sinf(yr) + vel[1] * cosf(yr)) / 400.f;
	F[k++] = fmaxf(-2.f, fminf(2.f, vel[2] / 300.f)); F[k++] = speed / 400.f; F[k++] = ducked ? 1.f : 0.f; F[k++] = fired ? 1.f : 0.f;
	for (int g = 0; g < 5; g++)
		F[k++] = g == gun ? 1.f : 0.f;
	F[k++] = health / 100.f; F[k++] = log1pf(fmaxf(rt, 0.f)) / 5.f; F[k++] = 0.f; F[k++] = 1.f;
}

// Logits of the yaw head and, for a given yaw class, of the pitch head (the parity check calls this directly)
void BOTLIB_LPLogits(const lp_net_t *n, const float F[LP_NF], int row, int ycls_fixed, float *ly, float lpch[LP_NP], int *ycls_out, float temp,
	const float *ybias)
{
	static float in[LP_NF + LP_MAXE + LP_MAXH + LP_NYT], h1[LP_MAXH], h2[LP_MAXH], h3[LP_MAXH], p1[LP_P1];
	const int NE = n->ne, NH = n->nh, NY = n->ny;
	const float *e = n->emb + (size_t)row * NE;
	memcpy(in, F, sizeof(float) * LP_NF);
	memcpy(in + LP_NF, e, sizeof(float) * NE);
	lp_dense(in, LP_NF + NE, n->w1, n->b1, NH, h1);
	for (int j = 0; j < NH; j++)
		in[j] = lp_gelu(h1[j]);
	memcpy(in + NH, e, sizeof(float) * NE);
	lp_dense(in, NH + NE, n->w2, n->b2, NH, h2);
	for (int j = 0; j < NH; j++)
		h2[j] = lp_gelu(h2[j]);
	lp_dense(h2, NH, n->w3, n->b3, NH, h3);
	for (int j = 0; j < NH; j++)
		h3[j] = h2[j] + lp_gelu(h3[j]);
	lp_dense(h3, NH, n->wy, n->by, NY, ly);
	const int yc = ycls_fixed >= 0 ? ycls_fixed : lp_draw(ly, NY, temp, ybias);
	memcpy(in, h3, sizeof(float) * NH);
	for (int k = 0; k < NY; k++)
		in[NH + k] = k == yc ? 1.f : 0.f;
	lp_dense(in, NH + NY, n->wp1, n->bp1, LP_P1, p1);
	for (int j = 0; j < LP_P1; j++)
		p1[j] = lp_gelu(p1[j]);
	lp_dense(p1, LP_P1, n->wp, n->bp, LP_NP, lpch);
	if (ycls_out)
		*ycls_out = yc;
}

// <file>.test (lpexport.py): row, yaw class, features, torch's yaw and pitch logits; prints the largest difference
static void lp_parity(const lp_net_t *n)
{
	char path[MAX_OSPATH + 8];
	Q_snprintf(path, sizeof(path), "%s.test", n->path);
	FILE *f = fopen(path, "r");
	if (!f)
		return;
	float F[LP_NF], ty[LP_NYT], tp[LP_NP], ly[LP_NYT], lpc[LP_NP], worst = 0.f;
	int row, yc, cnt = 0;
	while (fscanf(f, "%d %d", &row, &yc) == 2 && lp_readn(f, F, LP_NF) && lp_readn(f, ty, n->ny) && lp_readn(f, tp, LP_NP))
	{
		if (row < 0 || row > n->np || yc < 0 || yc >= n->ny)
			break;
		BOTLIB_LPLogits(n, F, row, yc, ly, lpc, NULL, 1.f, NULL);
		for (int k = 0; k < n->ny; k++)
			worst = fmaxf(worst, fabsf(ly[k] - ty[k]));
		for (int k = 0; k < LP_NP; k++)
			worst = fmaxf(worst, fabsf(lpc[k] - tp[k]));
		cnt++;
	}
	fclose(f);
	gi.dprintf("LP parity: %s: %d vectors, largest logit difference %.6f\n", n->path, cnt, worst);
}

static int lp_gun(edict_t *self)
{
	const gitem_t *w = self->client->weapon;
	return w == FindItemByNum(M4_NUM) ? 0 : w == FindItemByNum(SNIPER_NUM) ? 1 : w == FindItemByNum(MP5_NUM) ? 2 :
		(w == FindItemByNum(M3_NUM) || w == FindItemByNum(HC_NUM)) ? 3 : 4;
}

static qboolean lp_los(edict_t *self, const vec3_t eye, const edict_t *e)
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

static void lp_bearing(const vec3_t eye, const vec3_t p, float out[3])
{
	const float dx = p[0] - eye[0], dy = p[1] - eye[1], dz = p[2] + 11.f - eye[2];
	const float h = sqrtf(dx * dx + dy * dy);
	out[0] = RAD2DEG(atan2f(dy, dx));
	out[1] = -RAD2DEG(atan2f(dz, fmaxf(h, 1e-3f)));
	out[2] = h;
}

static void lp_stats(void)
{
	if (!(BOTLIB_LPBits() & 128) || level.framenum < lp_next)
		return;
	lp_next = level.framenum + 60 * HZ;
	gi.dprintf("LP drawn %d (in view %d) guarded %d (no row %d, filter %d, scope %d, dead %d, bits %d), %.3f ms a draw\n", lp_drawn, lp_inview,
		lp_guarded, lp_g[0], lp_g[1], lp_g[2], lp_g[3], lp_g[4], lp_drawn ? lp_cost * 1000.0 / lp_drawn : 0.0);
	gi.dprintf("LP2 jumps %d conecut %d handback %d inview-between %d spring %d route-ahead %d pitch-kept %d lpx %d\n", lp_v2[0], lp_v2[1],
		lp_v2[2], lp_v2[3], lp_v2[4], lp_v2[5], lp_v2[6], lp_v2[7]);
	if (BOTLIB_LPBits() & 512)
		gi.dprintf("LT draws %d moves %d applied %d clamped %d\n", lp_t2[0], lp_t2[1], lp_t2[2], lp_t2[3]);
	memset(lp_t2, 0, sizeof(lp_t2));
	lp_drawn = lp_guarded = lp_inview = 0;
	memset(lp_g, 0, sizeof(lp_g));
	memset(lp_v2, 0, sizeof(lp_v2));
	lp_cost = 0.0;
}

// bit 16: the bearing and speed of the displacement 1 s ahead along the bot's path (lpdata's route: where the player is 1 s later)
static qboolean lp_route_ahead(edict_t *self, float sp, float route[2])
{
	if (sp < 100.f || self->bot.node_list_count <= self->bot.node_list_current)
		return false;
	vec3_t prev, ahead;
	VectorCopy(self->s.origin, prev);
	VectorCopy(self->s.origin, ahead);
	float dist = 0.f;
	const float reach = sp;
	for (int i = self->bot.node_list_current; i < self->bot.node_list_count && i < MAX_NODELIST && dist < reach; i++)
	{
		const int n = self->bot.node_list[i];
		if (n < 0 || n >= numnodes)
			break;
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
	route[1] = h;	// u in 1 s
	return true;
}

// v70mv (bot_lm): the enemies in line of sight this frame as BOTLIB_LPStep counted them (it runs for every bot every frame from the
// view filter); en: the nearest one's bearing (yaw, pitch) and horizontal distance. 0 when the view filter has not run this frame.
int BOTLIB_LPSeen(edict_t *self, float en[3])
{
	const int cl = (int)(self - g_edicts);
	if (cl < 0 || cl > MAX_CLIENTS || lp_st[cl].seen_frame != level.framenum)
		return 0;
	if (lp_st[cl].seen_n > 0)
		memcpy(en, lp_st[cl].seen, sizeof(float) * 3);
	return lp_st[cl].seen_n;
}

// bit 512, called by HLFilter before the head and the filter steer: the learned look target (drawn by BOTLIB_LPStep last frame)
// replaces the writers' target, held within bot_lp_tanch deg of yaw and bot_lp_tanchp of pitch from it. Returns true if replaced.
qboolean BOTLIB_LPTarget(edict_t *self, float target[2], int flags)
{
	if (!(BOTLIB_LPBits() & 512))
		return false;
	const int cl = (int)(self - g_edicts);
	if (cl < 0 || cl > MAX_CLIENTS || !self->client)
		return false;
	lp_state_t *s = &lp_st[cl];
	if (!s->lt_on || s->lt_frame != level.framenum - 1 || (flags & LPF_GUARDED) || ((flags & LPF_THREAT) && !bot_lp_tthr->value))
		return false;
	const float ty = anglemod(target[0]), tp = lp_wrap(target[1]);
	float dy = lp_wrap(s->lt_y - ty), dp = s->lt_p - tp;
	const float A = bot_lp_tanch->value, Ap = bot_lp_tanchp->value;
	if (fabsf(dy) > A || fabsf(dp) > Ap)
	{
		lp_t2[3]++;
		if (bot_lp_tmode->value >= 1.f)
		{
			// snap: the writers' target has left the range, a new fixation starts on it (the learned target stays put otherwise)
			dy = dp = 0.f;
			s->lt_age = 0;
		}
	}
	dy = fmaxf(-A, fminf(A, dy));
	dp = fmaxf(-Ap, fminf(Ap, dp));
	s->lt_y = anglemod(ty + dy);
	s->lt_p = tp + dp;
	target[0] = s->lt_y;
	target[1] = s->lt_p;
	lp_t2[2]++;
	return true;
}

// Called by the view filter once a frame, after it has computed its own view. look: the filter's target this frame; flags: LPF_GUARDED
// (the filter's own guards hold: the onset, a forced view), LPF_THREAT (the target is a threat bearing), LPF_PURSUIT (the aim's
// pursuit). Replaces want[] by the model's draw when bot_lp says so. Returns 0 (the filter's step stands), else 1 (yaw drawn) | 2 (pitch
// drawn too) | 4 (the cone cut the draw).
int BOTLIB_LPStep(edict_t *self, const float *look_in, int flags, float *want_yaw, float *want_pitch)
{
	const int bits = BOTLIB_LPBits();
	const int cl = (int)(self - g_edicts);
	if (cl < 0 || cl > MAX_CLIENTS || !self->client)
		return 0;
	lp_state_t *s = &lp_st[cl];
	const float yaw = self->s.angles[YAW], pitch = lp_wrap(self->client->v_angle[PITCH]);
	// realized history: the view's step since the last frame, whoever made it
	if (s->frame != level.framenum - 1)
	{
		memset(s, 0, sizeof(*s));
		s->tgt = -1;
		s->mem_frame = -1;
		s->ty = look_in[0];
		s->tp = look_in[1];
	}
	else
	{
		memmove(s->hy + 1, s->hy, sizeof(float) * (LP_HIST - 1));
		memmove(s->hp + 1, s->hp, sizeof(float) * (LP_HIST - 1));
		s->hy[0] = lp_wrap(yaw - s->yaw);
		s->hp[0] = pitch - s->pitch;
		s->hn = s->hn < LP_HIST ? s->hn + 1 : LP_HIST;
	}
	s->frame = level.framenum;
	s->yaw = yaw;
	s->pitch = pitch;
	// the nearest enemy in line of sight (eye to eye or chest, walls only), its bearing; the memory of where one was last seen
	vec3_t eye;
	VectorCopy(self->s.origin, eye);
	eye[2] += 22.f;
	const int team = self->client->resp.team;
	const edict_t *best = NULL;
	float bd = 1e9f;
	int vis_n = 0;
	for (int i = 1; i <= game.maxclients; i++)
	{
		const edict_t *e = g_edicts + i;
		if (e == self || !e->inuse || !e->client || e->client->resp.team == NOTEAM || e->client->resp.team == team || !IS_ALIVE(e))
			continue;
		if (!lp_los(self, eye, e))
			continue;
		vis_n++;
		const float d = sqrtf((e->s.origin[0] - eye[0]) * (e->s.origin[0] - eye[0]) + (e->s.origin[1] - eye[1]) * (e->s.origin[1] - eye[1]));
		if (d < bd)
		{
			bd = d;
			best = e;
		}
	}
	s->seen_frame = level.framenum;
	s->seen_n = vis_n;
	if (best)
		lp_bearing(eye, best->s.origin, s->seen);
	// the filter's targets come from vectoangles (pitch in 0..360): wrap to the view's -180..180, as the model was trained (stage 1's
	// wrapper fed a target pitch just above level as a ~360 deg offset)
	const float look_w[2] = { anglemod(look_in[0]), lp_wrap(look_in[1]) };
	look_in = look_w;
	const float dlive = lp_wrap(look_in[0] - s->lty);
	s->lty = look_in[0];
	// bot_lp_fix: out of view the model's target is a fixation, held until the filter's target moves bot_lp_fix deg from it
	float look[2] = { look_in[0], look_in[1] };
	const float fix = bot_lp_fix ? bot_lp_fix->value : 0.f;
	if (bits && fix > 0.f && !best && !(flags & LPF_PURSUIT))
	{
		const float dyh = fabsf(lp_wrap(look_in[0] - s->hty)), dph = fabsf(lp_wrap(look_in[1] - s->htp));
		const qboolean dwelt = level.framenum - s->held_frame >= (int)bot_lp_dwell->value || dyh > bot_lp_big->value;
		if (!s->held || ((dyh > fix || dph > fix) && dwelt))
		{
			s->held_frame = level.framenum;
			lp_v2[0] += s->held;
			s->held = true;
			s->hty = look_in[0];
			s->htp = look_in[1];
		}
		look[0] = s->hty;
		look[1] = s->htp;
	}
	else
		s->held = false;
	if (fabsf(lp_wrap(look[0] - s->ty)) > 1.f)
		s->fsw = 0;
	else
		s->fsw++;
	s->ty = look[0];
	s->tp = look[1];
	float en[3] = { 0, 0, 0 }, er = 0.f, mem[3] = { 0, 0, 0 };
	if (best)
	{
		lp_bearing(eye, best->s.origin, en);
		const int bi = (int)(best - g_edicts);
		er = bi == s->tgt ? lp_wrap(en[0] - s->ey) : 0.f;
		s->tgt = bi;
		s->ey = en[0];
		VectorCopy(best->s.origin, s->mem);
		s->mem_frame = level.framenum;
	}
	else
		s->tgt = -1;
	const qboolean has_mem = s->mem_frame >= 0;
	if (has_mem)
	{
		float b[3];
		lp_bearing(eye, s->mem, b);
		mem[0] = b[0];
		mem[1] = b[1];
		mem[2] = (level.framenum - s->mem_frame) * FRAMETIME;
	}
	// bit 4: the trigger
	const bot_aim_state_t *a = &self->bot.aim;
	if ((self->bot.bi.actionflags & ACTION_ATTACK) || (self->client->buttons & BUTTON_ATTACK) ||
		(a->last_fire_frame > 0 && level.framenum - a->last_fire_frame <= (int)(bot_lp_trig->value * HZ + 0.5f)))
		s->trig_frame = level.framenum;
	if (!bits)
		return 0;
	lp_load(&lp_vn, bot_lp_file->string, LP_NY, bot_lp_escale->value);
	if (bits & 512)
		lp_load(&lp_tn, bot_lp_tfile->string, LP_NYT, 1.f);
	lp_stats();
	const int persona = self->bot.skill.persona > 0 && self->bot.skill.persona <= LP_MAXP ? self->bot.skill.persona : 0;
	int row = persona ? lp_vn.pers[persona] : -1;
	if (row < 0 && bot_lp_pooled->value)
		row = lp_vn.np;
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	float route[2] = { sp > 1.f ? RAD2DEG(atan2f(self->velocity[1], self->velocity[0])) : 0.f, sp };
	if ((bits & 16) && lp_route_ahead(self, sp, route))
		lp_v2[5]++;
	const float vel[3] = { self->velocity[0], self->velocity[1], self->velocity[2] };
	const int ducked = (self->client->ps.pmove.pm_flags & PMF_DUCKED) ? 1 : 0, fired = (self->client->buttons & BUTTON_ATTACK) ? 1 : 0;
	const int gun = lp_gun(self);
	const float rt = BOTLIB_TAC_SecondsSinceAction();
	// bit 512: the look-target model draws whether the look target moves on and where the next one is; BOTLIB_LPTarget hands it to
	// the filter next frame (out of view; threat bearings only with bot_lp_tthr)
	if (bits & 512)
	{
		int trow = persona && lp_tn.ok ? lp_tn.pers[persona] : -1;
		if (trow < 0 && lp_tn.ok && bot_lp_pooled->value)
			trow = lp_tn.np;
		if (!lp_tn.ok || trow < 0 || best || (flags & (LPF_GUARDED | LPF_PURSUIT)) || !IS_ALIVE(self) || self->client->ps.fov < 80.f ||
			((flags & LPF_THREAT) && !bot_lp_tthr->value))
			s->lt_on = false;
		else
		{
			if (!s->lt_on)
			{
				s->lt_on = true;
				s->lt_y = look_in[0];
				s->lt_p = look_in[1];
				s->lt_age = 0;
			}
			const float lt[2] = { s->lt_y, s->lt_p };
			float FT[LP_NF], lyt[LP_NYT], lpt[LP_NP];
			BOTLIB_LPFeatures(s->hy, s->hp, s->hn, yaw, pitch, lt, s->lt_age, vis_n, en, er, has_mem, mem, route, vel, sp, ducked, fired, gun,
				(float)self->health, rt, FT);
			int tyc;
			BOTLIB_LPLogits(&lp_tn, FT, trow, -1, lyt, lpt, &tyc, 1.f, NULL);
			lp_t2[0]++;
			if (tyc != LP_NY)
			{
				const int tpc = lp_draw(lpt, LP_NP, 1.f, NULL);
				s->lt_y = anglemod(yaw + lp_mag(lp_tn.qy + tyc * LP_NQ, tyc));
				s->lt_p = fmaxf(-89.f, fminf(89.f, pitch + lp_mag(lp_tn.qp[tpc], tpc)));
				s->lt_age = 0;
				lp_t2[1]++;
			}
			else
				s->lt_age++;
			s->lt_frame = level.framenum;
		}
	}
	const qboolean zoomed = self->client->ps.fov < 80.f;
	const qboolean guarded = (flags & LPF_GUARDED) != 0;
	const qboolean headown = (bits & 256) && (flags & LPF_HEAD);
	if (!lp_vn.ok || row < 0 || guarded || zoomed || !IS_ALIVE(self) || (best && !(bits & 2)) || (!best && !(bits & 1)) || headown)
	{
		lp_guarded++;
		lp_g[!lp_vn.ok || row < 0 ? 0 : guarded ? 1 : zoomed ? 2 : !IS_ALIVE(self) ? 3 : 4]++;
		s->out = 0;
		return 0;
	}
	// the cone: around the filter's own target (not the held one), as bot_vhead's
	float cone = 0.f;
	const qboolean inview_aim = best && (flags & LPF_PURSUIT);
	if (inview_aim && (bits & 4))
	{
		const int since = level.framenum - s->trig_frame;
		if (s->trig_frame <= 0 || since <= 0 || since > (int)bot_lp_ilen->value)
		{
			lp_v2[4]++;	// the spring: the trigger is down, no burst yet, or the gap is past its first bot_lp_ilen samples
			lp_guarded++;
			lp_g[1]++;
			s->out = 0;
			return 0;
		}
		cone = bot_lp_icone->value;
	}
	else if (!inview_aim)
		cone = (flags & LPF_THREAT) ? bot_lp_tcone->value : bot_lp_cone->value;
	const float e = lp_wrap(look_in[0] - yaw);
	if (cone > 0.f)
	{
		s->out = fabsf(e) > cone ? s->out + 1 : 0;
		if (s->out > (int)bot_lp_lag->value)
		{
			lp_v2[2]++;
			lp_guarded++;
			lp_g[1]++;
			return 0;	// the filter brings the view back into the cone
		}
	}
	else
		s->out = 0;
	const clock_t c0 = clock();
	float F[LP_NF], ly[LP_NY], lpc[LP_NP];
	BOTLIB_LPFeatures(s->hy, s->hp, s->hn, yaw, pitch, look, s->fsw, vis_n, en, er, has_mem, mem, route, vel, sp, ducked, fired, gun,
		(float)self->health, rt, F);
	// calibration state: in view x the last step's size; the last 1 deg+ step's sign
	const float a0 = fabsf(s->hy[0]);
	const int st = (best ? 4 : 0) + (a0 < 1.f ? 0 : a0 < 5.f ? 1 : a0 < 15.f ? 2 : 3);
	int ls = 0;
	for (int i = 0; i < LP_HIST && !ls; i++)
		if (fabsf(s->hy[i]) >= 1.f)
			ls = s->hy[i] < 0.f ? -1 : 1;
	const float temp = bot_lp_temp->value > 0.05f ? bot_lp_temp->value : 1.f;
	// the cone as a mask on the yaw classes: a class whose smallest step would take the view further off than the cone (or, outside
	// it, further than it is) is not drawn; the drawn size is capped at the edge
	float ybias[LP_NY], mmax_p = 1e9f, mmax_m = 1e9f;
	const float *yb0 = lp_vn.ytab + (st * 3 + ls + 1) * LP_NY;
	int cut = 0;
	if (cone > 0.f)
	{
		const float off0 = -e, lc = fmaxf(cone, fabsf(off0));
		mmax_p = lc - off0;
		mmax_m = lc + off0;
	}
	for (int k = 0; k < LP_NY; k++)
	{
		ybias[k] = yb0[k];
		if (k > 0 && cone > 0.f)
		{
			const float lo = lp_ye[(k - 1) / 2], mx = ((k - 1) % 2) == 1 ? mmax_m : mmax_p;
			if (lo > mx)
				ybias[k] = -1e9f;
		}
	}
	int yc;
	BOTLIB_LPLogits(&lp_vn, F, row, -1, ly, lpc, &yc, temp, ybias);
	if (cone > 0.f)
	{
		// was the unmasked draw cut? (the mask moved probability: count draws where some mass was removed and the class differs)
		float m = -1e30f, sa = 0.f, sm = 0.f;
		for (int k = 0; k < LP_NY; k++)
			m = fmaxf(m, ly[k] / temp + yb0[k]);
		for (int k = 0; k < LP_NY; k++)
		{
			const float p = expf(ly[k] / temp + yb0[k] - m);
			sa += p;
			sm += ybias[k] > -1e8f ? p : 0.f;
		}
		cut = sm < 0.999f * sa;
	}
	const int pc = lp_draw(lpc, LP_NP, temp, lp_vn.ptab[st]);
	float dy = lp_mag(lp_vn.qy + yc * LP_NQ, yc);
	if (cone > 0.f && yc > 0)
		dy = dy > 0.f ? fminf(dy, fmaxf(mmax_p, 0.f)) : -fminf(-dy, fmaxf(mmax_m, 0.f));
	const float dp = lp_mag(lp_vn.qp[pc], pc);
	*want_yaw = anglemod(yaw + dy);
	int r = 1 | (cut ? 4 : 0);
	if (!(bits & 8))
	{
		*want_pitch = fmaxf(-89.f, fminf(89.f, pitch + dp));
		r |= 2;
	}
	else
		lp_v2[6]++;
	lp_v2[1] += cut;
	lp_v2[3] += inview_aim;
	lp_drawn++;
	lp_inview += best != NULL;
	lp_cost += (double)(clock() - c0) / CLOCKS_PER_SEC;
	if ((bits & 64) && bot_lp_xn->value >= 1.f && (int)(random() * bot_lp_xn->value) == 0)
	{
		// LPX row st ls yc pc dy dp flags cone e dlive | 53 features (dlive: the filter target's yaw step since the last frame) (persona ids and rows only, no names)
		char buf[1400];
		int n = Q_snprintf(buf, sizeof(buf), "LPX %d %d %d %d %d %.3f %.3f %d %.1f %.2f %.2f |", row, st, ls, yc, pc, dy, (r & 2) ? dp : 0.f,
			flags | (inview_aim ? 8 : 0) | (s->held ? 16 : 0), cone, e, dlive);
		for (int k = 0; k < LP_NF && n < (int)sizeof(buf) - 16; k++)
			n += Q_snprintf(buf + n, sizeof(buf) - n, " %.4g", F[k]);
		gi.dprintf("%s\n", buf);
		lp_v2[7]++;
	}
	return r;
}
