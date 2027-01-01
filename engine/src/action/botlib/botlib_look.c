// botlib_look.c -- the look policy per player (v5 look track, v5look). Everything here is off by default.
//
// bot_look_tel 1 (telemetry; changes no decision and draws no random number): LOOKT console lines, cumulative over the match and
// printed every 60 s, one per persona id and state. States as the gate's frames count them: calm still (< 40 u/s) / calm moving
// (no enemy in line of sight now or in the last 3 s), after a sight (none now, one within 3 s), in view with the trigger idle
// for 1 s, in view firing. Line of sight is bot_vhead_fs's (eye 22 u to eye or chest, walls only); without bot_vhead_fs the
// bot's own sight stands in. Per state: samples, samples the bot itself sees an enemy, then per writer of the sample's view
// change (none, aim, forced, view head, clone snap, HL turn, HL idle, nav): turn bursts (a sample over 6 deg after one not
// over), flicks (runs of 15+ deg a sample in one direction), overshoots (the sample after a flick back by max(3, 0.15 x its
// amplitude), by the writer of that sample); then per look source (VS_ of botlib_aim.c): HL samples, look-target jumps
// (10 deg+ from the last sample's target), moving samples (100+ u/s) and their summed view angle off the heading. A LOOKX line
// per state adds flicks' overshoots by flick writer x back writer, the overshoots with a target jump in the 3 samples before,
// and bit 1's and bit 4's events.
//
// bot_look (bits, default 0) with bot_look_file (per persona id the player's own numbers from people's pickups; look_table.py):
//  1 = ping-pong hold: out of view, a jump of the HL filter's yaw target back to within bot_look_ppback deg of the target it left
//      less than bot_look_pp s ago is refused until then (the placement follow and the call cue swap bearings 2-4 times a second;
//      V56's view follows them with a flick and a flick back: overshoot 0.08 of flicks calm, 0.105 after a sight, people 0.048 /
//      0.056). Per persona the chance of a refusal is (bot_look_ovb - the player's overshoot) / bot_look_ovpp, 0-1 (after a sight
//      bot_look_ovbr in place of ovb). Only free and placement sources (head, near, place, cue, fixed, intel, writer, other); never
//      the damage look, the last-seen spot, a sound or suppression
//  4 = glance and return: alone and moving (100+ u/s, no enemy seen for 3 s, not holding), once the view has been 20+ deg off
//      the heading for the player's own away-run length (drawn when it leaves the 20 deg band, from their runs; + bot_look_turn s
//      to get there; the run spans look decisions: V56's decisions last about 0.5 s and chain similar bearings), a look on the
//      placement, a nearest bearing or the head goes back to the path (hl_head, the player's own path offsets) for the player's
//      own path-run length; then the next decision. People look within 20 deg of the heading 39% of that time, in runs of
//      0.57 s, away runs 0.51 s; V56 22%, 0.38 s and 0.68 s. Per persona the chance an away run is cut is bot_look_pgain x
//      (player's path share - bot_look_pbase) / (pool's - bot_look_pbase), 0-1. Not with the path turning 45 deg+ (or ending)
//      within bot_look_corner u (default 200, 0 = no gate; the corner's pre-aim stays), within 3 s of a sight, nor on the call
//      cue, a sound, intel or a fixed bearing; with bot_look_safe s (default 0 = off) only while no enemy could reach the bot's
//      node within that time (the team's threat map, BOTLIB_TAC_SafeTime)
//  2 = the look-decision rate after a sight: within 3 s of the bot's last sight of an enemy, a look decision's dwell times
//      (bot_look_rbase / the player's own turn bursts a minute after a sight)^bot_look_rk, 0.4-1.25 (people 72 a minute there,
//      V56 60, rho 0.66: the bots hold the placement and the call cue longer; the last-seen spot is the arbiter's and is kept)
//  8 = settle after a flick: out of view, a step that would turn the view straight back after a flick (15+ deg a sample, back
//      by max(3, 0.15 x its amplitude): the scorer's overshoot) is held for this sample at the player's chance
//      (bot_look_ovb - player's overshoot share) / bot_look_ovst (the share of flicks with a turn-back this hook sees), 0-1;
//      after a sight bot_look_ovbr, bot_look_ovstr and the player's share there; the HL filter's
//      turn and the view head both (V56: turn back after its own flick 0.022 of flicks alone, 0.035 after a sight; the head
//      0.017 / 0.014); the clone snap's own return stays
#include "../g_local.h"
#include "botlib.h"

#define LK_NST 5
#define LK_NW 8
#define LK_NS 15
#define LK_MAXP 256

static cvar_t *bot_look_tel;

typedef struct
{
	float n, see;
	float burst[LK_NW], flick[LK_NW], over[LK_NW];
	float hn[LK_NS], jump[LK_NS], mn[LK_NS], moff[LK_NS];
} lk_cnt_t;

typedef struct
{
	int prev_frame, writer, wframe, st, st_frame;
	float prev_yaw;
	// the flick run in progress
	int run_sign, run_st, run_len;
	float run_amp;
	int brun;			// the burst (6 deg+) run in progress
	float tgt;
	int tgt_frame;
	int jump_hist;		// bit k: a target jump k samples ago (LOOKX)
	int run_w;			// writer of the flick run's first sample
	// bit 1
	float pp_cur, pp_prev;
	int pp_frame, pp_jf, pp_hold_until;
	// bit 4
	int away_start, away_len, path_until;
	qboolean away_cut;
} lk_bot_t;

typedef struct
{
	float over2[LK_NW][LK_NW], over_tj, pp_refuse, pp_jumps, path_n, path_s, dec_n, dec_cut, aw_reach, aw_block, st_n, st_held;
} lk_x_t;
static lk_x_t lx[LK_MAXP + 1][LK_NST];

static lk_cnt_t lc[LK_MAXP + 1][LK_NST];
static qboolean lc_used[LK_MAXP + 1];
static lk_bot_t lb[MAX_CLIENTS + 1];
SEAT_STATE(lb, 0)
static int lk_next, lk_last;
static cvar_t *bot_look, *bot_look_file, *bot_look_pp, *bot_look_ppback, *bot_look_ovb, *bot_look_ovbr, *bot_look_ovpp, *bot_look_pgain,
	*bot_look_pbase, *bot_look_turn, *bot_look_corner, *bot_look_rbase, *bot_look_rk, *bot_look_ovst, *bot_look_ovstr, *bot_look_safe;
#define LK_NV 35
#define LK_OVC 0
#define LK_OVR 1
#define LK_PSH 2
#define LK_PRH 3
#define LK_ARH 13
#define LK_POH 23
static float lpv[LK_MAXP + 1][LK_NV], lpool[LK_NV];
static qboolean lset[LK_MAXP + 1], lloaded, lread;
static char lpath[MAX_OSPATH];
static const float lk_rlb[11] = { 1, 2, 3, 4, 6, 8, 11, 16, 24, 40, 60 };

static void lk_cvars(void)
{
	if (bot_look)
		return;
	bot_look = gi.cvar("bot_look", "0", 0);
	bot_look_file = gi.cvar("bot_look_file", "", 0);
	bot_look_pp = gi.cvar("bot_look_pp", "0.4", 0);
	bot_look_ppback = gi.cvar("bot_look_ppback", "12", 0);
	bot_look_ovb = gi.cvar("bot_look_ovb", "0.08", 0);
	bot_look_ovbr = gi.cvar("bot_look_ovbr", "0.105", 0);
	bot_look_ovpp = gi.cvar("bot_look_ovpp", "0.045", 0);
	bot_look_pgain = gi.cvar("bot_look_pgain", "0.8", 0);
	bot_look_pbase = gi.cvar("bot_look_pbase", "0.22", 0);
	bot_look_turn = gi.cvar("bot_look_turn", "0.15", 0);
	bot_look_corner = gi.cvar("bot_look_corner", "200", 0);
	bot_look_rbase = gi.cvar("bot_look_rbase", "60", 0);
	bot_look_rk = gi.cvar("bot_look_rk", "2", 0);
	bot_look_ovst = gi.cvar("bot_look_ovst", "0.055", 0);
	bot_look_ovstr = gi.cvar("bot_look_ovstr", "0.067", 0);
	bot_look_safe = gi.cvar("bot_look_safe", "0", 0);
}

int BOTLIB_LookBits(void)
{
	lk_cvars();
	return (int)bot_look->value;
}

static int lk_readf(const char *s, float *v, int n)
{
	int k = 0;
	for (; k < n; k++)
	{
		int u = 0;
		if (sscanf(s, "%f%n", &v[k], &u) != 1)
			break;
		s += u;
	}
	return k;
}

static void lk_load(void)
{
	if (lread && !strcmp(lpath, bot_look_file->string))
		return;
	lread = true;
	lloaded = false;
	Q_strlcpy(lpath, bot_look_file->string, sizeof(lpath));
	memset(lset, 0, sizeof(lset));
	if (!lpath[0])
		return;
	FILE *f = fopen(lpath, "r");
	if (!f)
	{
		gi.dprintf("LOOK: can't open %s\n", lpath);
		return;
	}
	static char line[4096];
	float v[LK_NV + 4];
	int layout = 0, pool = 0, np = 0;
	while (fgets(line, sizeof(line), f))
	{
		char key[16];
		int used = 0;
		if (line[0] == '#' || sscanf(line, "%15s%n", key, &used) != 1)
			continue;
		const char *s2 = line + used;
		if (!strcmp(key, "look"))
			layout = lk_readf(s2, v, 2) == 2 && (int)v[0] == 1 && (int)v[1] == LK_NV;
		else if (!strcmp(key, "pool") && lk_readf(s2, v, LK_NV) == LK_NV)
		{
			memcpy(lpool, v, sizeof(lpool));
			pool = 1;
		}
		else if (!strcmp(key, "p"))
		{
			char id[64];
			int u = 0;
			if (sscanf(s2, "%63s%n", id, &u) != 1 || lk_readf(s2 + u, v, LK_NV) != LK_NV)
				continue;
			const int p = BOTLIB_PERSONA_Find(id);
			if (p <= 0 || p > LK_MAXP)
				continue;
			memcpy(lpv[p], v, sizeof(lpv[p]));
			lset[p] = true;
			np++;
		}
	}
	fclose(f);
	lloaded = layout && pool;
	gi.dprintf("LOOK: %s: layout %s, pool %s, rows of %d personas\n", lpath, layout ? "ok" : "WRONG", pool ? "ok" : "MISSING", np);
}

static const float *lk_row(edict_t *self)
{
	lk_load();
	if (!lloaded)
		return NULL;
	const int p = self->bot.skill.persona;
	return p > 0 && p <= LK_MAXP && lset[p] ? lpv[p] : lpool;
}

// a run length (s) drawn from a 10-bin share histogram of samples
static float lk_draw_run(const float *h)
{
	float u = random(), c = 0.f;
	for (int i = 0; i < 10; i++)
	{
		c += h[i];
		if (u <= c || i == 9)
			return (lk_rlb[i] + (lk_rlb[i + 1] - lk_rlb[i]) * random()) * FRAMETIME;
	}
	return FRAMETIME;
}

int BOTLIB_LookTel(void)
{
	if (!bot_look_tel)
		bot_look_tel = gi.cvar("bot_look_tel", "0", 0);
	return (int)bot_look_tel->value;
}

static int lk_slot(edict_t *self)
{
	const int cn = (int)(self - g_edicts);
	return cn > 0 && cn <= MAX_CLIENTS && self->client ? cn : 0;
}

static int lk_pers(edict_t *self)
{
	const int p = self->bot.skill.persona;
	return p > 0 && p <= LK_MAXP ? p : 0;
}

static float lk_wrap(float a)
{
	a = fmodf(a + 180.f, 360.f);
	if (a < 0.f)
		a += 360.f;
	return a - 180.f;
}

// the writer of the view change this frame's filter commands (realized on the next sample)
void BOTLIB_LookMark(edict_t *self, int writer)
{
	const int cn = lk_slot(self);
	if (!cn || !BOTLIB_LookTel())
		return;
	lb[cn].writer = writer;
	lb[cn].wframe = level.framenum;
}

static void lk_print(void)
{
	for (int p = 1; p <= LK_MAXP; p++)
	{
		if (!lc_used[p])
			continue;
		const bot_persona_t *pe = BOTLIB_PERSONA_Get(p);
		for (int s = 0; s < LK_NST; s++)
		{
			const lk_cnt_t *c = &lc[p][s];
			char buf[2048];
			int o = snprintf(buf, sizeof(buf), "LOOKT %s %s %d %.0f %.0f |", level.mapname, pe ? pe->id : "-", s, c->n, c->see);
			const float *arr[] = { c->burst, c->flick, c->over };
			for (int k = 0; k < 3 && o < (int)sizeof(buf) - 64; k++)
			{
				for (int w = 0; w < LK_NW; w++)
					o += snprintf(buf + o, sizeof(buf) - o, " %.0f", arr[k][w]);
				o += snprintf(buf + o, sizeof(buf) - o, " |");
			}
			const float *arr2[] = { c->hn, c->jump, c->mn, c->moff };
			for (int k = 0; k < 4 && o < (int)sizeof(buf) - 64; k++)
			{
				for (int w = 0; w < LK_NS; w++)
					o += snprintf(buf + o, sizeof(buf) - o, " %.0f", arr2[k][w]);
				if (k < 3)
					o += snprintf(buf + o, sizeof(buf) - o, " |");
			}
			gi.dprintf("%s\n", buf);
			const lk_x_t *x = &lx[p][s];
			o = snprintf(buf, sizeof(buf), "LOOKX %s %s %d |", level.mapname, pe ? pe->id : "-", s);
			for (int i = 0; i < LK_NW; i++)
				for (int j = 0; j < LK_NW; j++)
					o += snprintf(buf + o, sizeof(buf) - o, " %.0f", x->over2[i][j]);
			snprintf(buf + o, sizeof(buf) - o, " | %.0f %.0f %.0f %.0f %.1f %.0f %.0f %.0f %.0f %.0f %.0f", x->over_tj, x->pp_jumps, x->pp_refuse, x->path_n, x->path_s, x->dec_n, x->dec_cut, x->aw_reach, x->aw_block, x->st_n, x->st_held);
			gi.dprintf("%s\n", buf);
		}
	}
}

// every frame at the top of the view filter, after BOTLIB_VHeadNote: the realized yaw change of the last sample
void BOTLIB_LookNote(edict_t *self)
{
	const int cn = lk_slot(self);
	if (!cn || (!BOTLIB_LookTel() && !(BOTLIB_LookBits() & 8)))
		return;
	lk_bot_t *b = &lb[cn];
	const int p = lk_pers(self);
	const float yaw = self->s.angles[YAW];
	if (level.framenum < lk_last)
	{
		memset(lc, 0, sizeof(lc));
		memset(lx, 0, sizeof(lx));
		memset(lc_used, 0, sizeof(lc_used));
		lk_next = level.framenum + 60 * HZ;
	}
	lk_last = level.framenum;
	if (lk_next <= 0)
		lk_next = level.framenum + 60 * HZ;
	if (level.framenum >= lk_next)
	{
		lk_next = level.framenum + 60 * HZ;
		if (BOTLIB_LookTel())
			lk_print();
	}
	const qboolean live = p && IS_ALIVE(self) && team_round_going && lights_camera_action <= 0 && BOTLIB_RoundFrames() * FRAMETIME >= 0.3f &&
		self->client->resp.team != NOTEAM;
	if (!live || b->prev_frame != level.framenum - 1)
	{
		b->prev_frame = live ? level.framenum : 0;
		b->prev_yaw = yaw;
		b->run_len = 0;
		b->brun = 0;
		b->st_frame = 0;
		return;
	}
	bot_aim_state_t *a = &self->bot.aim;
	int vis_frame = 0;
	int vis = BOTLIB_VHeadFsVis(self, &vis_frame);
	if (vis < 0)
	{
		vis = self->bot.see_enemies;
		vis_frame = a->last_seen_frame;
	}
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	int st;
	if (vis)
		st = (a->last_fire_frame > 0 && level.framenum - a->last_fire_frame <= HZ) ? 4 : 3;
	else if (vis_frame > 0 && (level.framenum - vis_frame) * FRAMETIME < 3.f)
		st = 2;
	else
		st = sp < 40.f ? 0 : 1;
	b->st = st;
	b->st_frame = level.framenum;
	lc_used[p] = true;
	lk_cnt_t *c = &lc[p][st];
	c->n++;
	c->see += self->bot.see_enemies ? 1.f : 0.f;
	const float dy = lk_wrap(yaw - b->prev_yaw);
	const int w = b->wframe == level.framenum - 1 ? b->writer : 0;
	const float ady = fabsf(dy);
	const int sg = dy > 0.f ? 1 : -1;
	// bursts
	if (ady > 6.f)
	{
		if (!b->brun)
			c->burst[w]++;
		b->brun = 1;
	}
	else
		b->brun = 0;
	// flicks and their overshoot
	if (ady >= 15.f && (b->run_len == 0 || sg == b->run_sign))
	{
		if (b->run_len == 0)
		{
			b->run_sign = sg;
			b->run_st = st;
			b->run_amp = 0.f;
			b->run_w = w;
			lc[p][st].flick[w]++;
		}
		b->run_len++;
		b->run_amp += ady;
	}
	else
	{
		if (b->run_len > 0)
		{
			if (sg == -b->run_sign && ady >= fmaxf(3.f, 0.15f * b->run_amp) && b->run_amp <= 180.f)
			{
				lc[p][b->run_st].over[w]++;
				lx[p][b->run_st].over2[b->run_w][w]++;
				if (b->tgt_frame == level.framenum - 1 && (b->jump_hist & 7))
					lx[p][b->run_st].over_tj++;
			}
			b->run_len = 0;
		}
		if (ady >= 15.f)
		{
			b->run_sign = sg;
			b->run_st = st;
			b->run_amp = ady;
			b->run_len = 1;
			b->run_w = w;
			lc[p][st].flick[w]++;
		}
	}
	b->prev_yaw = yaw;
	b->prev_frame = level.framenum;
}

// the HL filter's look target this sample and its source
void BOTLIB_LookTarget(edict_t *self, float tyaw, int src)
{
	const int cn = lk_slot(self);
	if (!cn || !BOTLIB_LookTel())
		return;
	lk_bot_t *b = &lb[cn];
	const int p = lk_pers(self);
	if (!p || b->st_frame != level.framenum || src < 0 || src >= LK_NS)
		return;
	lk_cnt_t *c = &lc[p][b->st];
	c->hn[src]++;
	const qboolean jumped = b->tgt_frame == level.framenum - 1 && fabsf(lk_wrap(tyaw - b->tgt)) >= 10.f;
	b->jump_hist = (b->tgt_frame == level.framenum - 1 ? b->jump_hist << 1 : 0) | (jumped ? 1 : 0);
	if (jumped)
		c->jump[src]++;
	b->tgt = tyaw;
	b->tgt_frame = level.framenum;
	const float sp2 = self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1];
	if (sp2 >= 100.f * 100.f)
	{
		c->mn[src]++;
		c->moff[src] += fabsf(lk_wrap(self->s.angles[YAW] - RAD2DEG(atan2f(self->velocity[1], self->velocity[0]))));
	}
}

// bit 1's sources (VS_ of botlib_aim.c): other, intel, head, fixed, writer, near, place, cue
#define LK_PPSRC ((1 << 0) | (1 << 7) | (1 << 8) | (1 << 9) | (1 << 10) | (1 << 11) | (1 << 12) | (1 << 14))

static qboolean lk_recent(edict_t *self)
{
	const bot_aim_state_t *a = &self->bot.aim;
	return a->last_seen_frame > 0 && (level.framenum - a->last_seen_frame) * FRAMETIME < 3.f;
}

// bit 1: the HL filter's yaw target after the ping-pong hold
float BOTLIB_LookHold(edict_t *self, float t, int src)
{
	const int cn = lk_slot(self);
	if (!cn || !(BOTLIB_LookBits() & 1))
		return t;
	lk_bot_t *b = &lb[cn];
	const int fr = level.framenum;
	if (b->pp_frame != fr - 1)
	{
		b->pp_cur = b->pp_prev = t;
		b->pp_jf = -100000;
		b->pp_hold_until = 0;
		b->pp_frame = fr;
		return t;
	}
	b->pp_frame = fr;
	if (fabsf(lk_wrap(t - b->pp_cur)) < 10.f)
	{
		b->pp_cur = t;
		return t;
	}
	const qboolean elig = src >= 0 && src < 31 && ((1 << src) & LK_PPSRC);
	const qboolean back = fabsf(lk_wrap(t - b->pp_prev)) <= bot_look_ppback->value && fr - b->pp_jf <= (int)(bot_look_pp->value * HZ + 0.5f);
	if (elig && back)
	{
		if (fr < b->pp_hold_until)
			return b->pp_cur;
		if (b->pp_hold_until != b->pp_jf + (int)(bot_look_pp->value * HZ + 0.5f))
		{
			// first sight of this flip back: refuse it at the player's chance
			const float *row = lk_row(self);
			const qboolean rec = lk_recent(self);
			const float ovp = row ? row[rec ? LK_OVR : LK_OVC] : 0.05f;
			const float pr = Q_clipf(((rec ? bot_look_ovbr->value : bot_look_ovb->value) - ovp) / fmaxf(bot_look_ovpp->value, 0.005f), 0.f, 1.f);
			const int p = lk_pers(self);
			if (p && b->st_frame == fr)
				lx[p][b->st].pp_jumps++;
			if (random() < pr)
			{
				b->pp_hold_until = b->pp_jf + (int)(bot_look_pp->value * HZ + 0.5f);
				if (p && b->st_frame == fr)
					lx[p][b->st].pp_refuse++;
				return b->pp_cur;
			}
			b->pp_hold_until = -1;
		}
	}
	b->pp_prev = b->pp_cur;
	b->pp_cur = t;
	b->pp_jf = fr;
	b->pp_hold_until = 0;
	return t;
}

// bit 4: a look decision was taken; the away run's clock runs on the view (below), so nothing is drawn here
void BOTLIB_LookDecided(edict_t *self, qboolean eligible, qboolean calm)
{
	const int cn = lk_slot(self);
	if (!cn || !(BOTLIB_LookBits() & 4))
		return;
	const int p = lk_pers(self);
	if (p && lb[cn].st_frame >= level.framenum - 1 && eligible && calm)
		lx[p][lb[cn].st].dec_n++;
}

// bit 4: every HL decision pass after the follows (eligible: the mode may be cut; calm: alone and moving); true = the look goes
// back to the path now (*off deg off hl_head, *dwell s). The away run starts when the view leaves the 20 deg band round the
// path; its length is drawn then from the player's own away runs, and the player's chance decides then whether it is cut
qboolean BOTLIB_LookPathNow(edict_t *self, qboolean eligible, qboolean calm, float *off, float *dwell)
{
	const int cn = lk_slot(self);
	if (!cn || !(BOTLIB_LookBits() & 4))
		return false;
	lk_bot_t *b = &lb[cn];
	const int fr = level.framenum;
	if (!calm || lk_recent(self))
	{
		b->away_start = 0;
		return false;
	}
	if (fr < b->path_until)
		return false;
	const float head = RAD2DEG(atan2f(self->velocity[1], self->velocity[0]));
	if (fabsf(lk_wrap(self->s.angles[YAW] - head)) < 20.f)
	{
		b->away_start = 0;
		return false;
	}
	const float *row = lk_row(self);
	if (!row)
		return false;
	const int p = lk_pers(self);
	const qboolean cnt = p && b->st_frame >= fr - 1;
	if (!b->away_start)
	{
		const float den = lpool[LK_PSH] - bot_look_pbase->value;
		const float q = den > 0.01f ? (row[LK_PSH] - bot_look_pbase->value) / den : 1.f;
		b->away_start = fr;
		b->away_cut = random() < Q_clipf(bot_look_pgain->value * q, 0.f, 1.f);
		b->away_len = (int)((lk_draw_run(row + LK_ARH) + bot_look_turn->value) * HZ + 0.5f);
		if (cnt && b->away_cut)
			lx[p][b->st].dec_cut++;
	}
	if (!b->away_cut || fr - b->away_start < b->away_len || !eligible)
		return false;
	if (cnt)
		lx[p][b->st].aw_reach++;
	if ((bot_look_corner->value > 0.f && BOTLIB_CloneXCornerNear(self, Q_clipf(bot_look_corner->value, 50.f, 1200.f))) ||
		(bot_look_safe->value > 0.f && BOTLIB_TAC_SafeTime(self->client->resp.team, self->bot.current_node) < bot_look_safe->value))
	{
		if (cnt)
			lx[p][b->st].aw_block++;
		return false;
	}
	float u = random(), c = 0.f, o = 0.f;
	for (int i = 0; i < 10; i++)
	{
		c += row[LK_POH + i];
		if (u <= c || i == 9)
		{
			o = 2.f * (i + random());
			break;
		}
	}
	*off = random() < 0.5f ? -o : o;
	*dwell = lk_draw_run(row + LK_PRH) + 0.1f;
	b->path_until = fr + (int)(*dwell * HZ + 0.5f);
	b->away_start = 0;
	if (cnt)
	{
		lx[p][b->st].path_n++;
		lx[p][b->st].path_s += *dwell;
	}
	return true;
}

// bit 8: this sample's yaw step out of view after the settle (0 = held: no straight turn back after a flick)
float BOTLIB_LookSettle(edict_t *self, float step)
{
	const int cn = lk_slot(self);
	if (!cn || !(BOTLIB_LookBits() & 8))
		return step;
	lk_bot_t *b = &lb[cn];
	if (b->prev_frame != level.framenum || b->run_len <= 0 || step == 0.f)
		return step;
	if ((step > 0.f ? 1 : -1) != -b->run_sign || fabsf(step) < fmaxf(3.f, 0.15f * b->run_amp))
		return step;
	const float *row = lk_row(self);
	const qboolean rec = lk_recent(self);
	const float ovp = row ? row[rec ? LK_OVR : LK_OVC] : 0.05f;
	const float base = rec ? bot_look_ovbr->value : bot_look_ovb->value, seen = rec ? bot_look_ovstr->value : bot_look_ovst->value;
	const float pr = seen > 0.001f ? Q_clipf((base - ovp) / seen, 0.f, 1.f) : 0.f;
	const int p = lk_pers(self);
	const qboolean cnt = p && b->st_frame == level.framenum;
	if (cnt)
		lx[p][b->st].st_n++;
	if (random() >= pr)
		return step;
	if (cnt)
		lx[p][b->st].st_held++;
	return 0.f;
}

// bit 2: the factor on a look decision's dwell (1 when off or calm)
float BOTLIB_LookDwell(edict_t *self)
{
	const int cn = lk_slot(self);
	if (!cn || !(BOTLIB_LookBits() & 2) || !lk_recent(self))
		return 1.f;
	const float *row = lk_row(self);
	if (!row || row[33] < 1.f)
		return 1.f;
	return Q_clipf(powf(bot_look_rbase->value / row[33], bot_look_rk->value), 0.4f, 1.25f);
}

// bot_fstep (v58int's screen; default 0 = off) with bot_fstep_file (per persona id the player's own numbers; fstep_table.py): in a
// fight, in the second after a shot with the trigger up, the view rests and then lands on the aim's point in one sample once that
// is bot_fstep_min..bot_fstep_max deg away (drawn per rest), when the trigger goes down, or after bot_fstep_hold s. People in view
// and firing make 77 turn bursts a minute, 54% of one sample, most from 5-15 deg off the enemy; V56 29 and 33%: the aim's spring
// moves the view 1-2 deg a sample. Rests start at the player's own rate: bot_fstep x (player's bursts a minute - bot_fstep_base)
// a minute of that time, / bot_fstep_up (the trigger-up share of it). Only within bot_fstep_range u of the enemy, where the M4's
// commit cone is 9 deg, so a resting view never leaves the cone the fire decision reads. In test matches the bots hold the
// trigger in 88% of those frames, so the rests seldom start. bot_fstep_land (deg, 0 = off) adds the other half: in view, with the
// pursuit bot_fstep_land deg+ behind the aim's point, the view lands on it in this sample at the player's chance (see below).
// FSTEP console lines every 60 s count rests, landings and the window's frames.
// v59fstep: bot_fstep_two (0 = off) spreads a landing over two samples at the player's own multi-sample share (file layout 2:
// rate, one-sample share, shares of bursts starting 5-15 and 15-45 deg off the enemy), bot_fstep_two x (1 - one-sample share);
// bot_fstep_thr 1 draws each landing's threshold from the player's own start offsets (5-15 or 15-45 deg) instead of bot_fstep_land.
// v60fs (all default 0 = V59): bot_fstep_fix bits: 1 = a landing keeps the spring's velocity (the view filter's and the aim's; a
// rest still zeroes them), 2 = out of view a pending two-sample landing (drawn mode, second step) is dropped. bot_fstep_nowait 1:
// in two-sample mode a lag too small to split lands now in one sample, and the bot owes a split (at most bot_fstep_owe): the next
// one-sample draws with a lag large enough to split split it instead, so the two-sample share stays near the player's without the
// up-to-bot_fstep_wait s wait. bot_fstep_pthr 1: the landing threshold per player between bot_fstep_plo and bot_fstep_phi deg by
// the player's share of bursts starting 5-15 deg off (the pool's share +- its SD over personas maps to phi..plo; unknown: midway).
// bot_fstep_lmin (deg, 0 = off): a landing's step is at least this (it passes the aim's point by the rest; turn_pm counts > 6 deg).
static cvar_t *bot_fstep, *bot_fstep_file, *bot_fstep_base, *bot_fstep_up, *bot_fstep_min, *bot_fstep_max, *bot_fstep_hold, *bot_fstep_range,
	*bot_fstep_land, *bot_fstep_two, *bot_fstep_thr, *bot_fstep_wait, *bot_fstep_vf, *bot_fstep_fix, *bot_fstep_nowait, *bot_fstep_owe,
	*bot_fstep_pthr, *bot_fstep_plo, *bot_fstep_phi, *bot_fstep_lmin;
static float fs_o1m, fs_o1sd;	// bot_fstep_pthr: the mean and SD of the 5-15 deg share over the file's personas
static float fs_rate[LK_MAXP + 1], fs_pool, fs_one[LK_MAXP + 1], fs_o1[LK_MAXP + 1], fs_o2[LK_MAXP + 1], fs_pone, fs_po1, fs_po2;
static qboolean fs_set[LK_MAXP + 1], fs_read, fs_loaded;
static char fs_path[MAX_OSPATH];
typedef struct
{
	int on, start;
	float thr;
	int mode, mstart, two;	// landing episode: 0 undrawn, 1 one sample, 2 two samples (since mstart); two = frame of a split's first step
	float lthr;	// bot_fstep_thr: this episode's landing threshold
	int owe;	// bot_fstep_nowait: splits owed for one-sample landings taken in two-sample mode
} fs_bot_t;
static fs_bot_t fsb[MAX_CLIENTS + 1];
SEAT_STATE(fsb, 0)
static int fs_stat[11], fs_next, fs_dbg[6];	// 7: split landings, 8: waits for a lag to split, 9: second steps, 10: owed
	// + landings: chances, taken	// rests, landed at the step, landed on the trigger, timed out or broken, frames in the window

float BOTLIB_FStep(void)
{
	if (!bot_fstep)
	{
		bot_fstep = gi.cvar("bot_fstep", "0", 0);
		bot_fstep_file = gi.cvar("bot_fstep_file", "", 0);
		bot_fstep_base = gi.cvar("bot_fstep_base", "29", 0);
		bot_fstep_up = gi.cvar("bot_fstep_up", "0.5", 0);
		bot_fstep_min = gi.cvar("bot_fstep_min", "6", 0);
		bot_fstep_max = gi.cvar("bot_fstep_max", "8.5", 0);
		bot_fstep_hold = gi.cvar("bot_fstep_hold", "0.6", 0);
		bot_fstep_range = gi.cvar("bot_fstep_range", "700", 0);
		bot_fstep_land = gi.cvar("bot_fstep_land", "0", 0);
		bot_fstep_two = gi.cvar("bot_fstep_two", "0", 0);
		bot_fstep_thr = gi.cvar("bot_fstep_thr", "0", 0);
		bot_fstep_wait = gi.cvar("bot_fstep_wait", "0.5", 0);
		bot_fstep_vf = gi.cvar("bot_fstep_vf", "0", 0);
		bot_fstep_fix = gi.cvar("bot_fstep_fix", "0", 0);
		bot_fstep_nowait = gi.cvar("bot_fstep_nowait", "0", 0);
		bot_fstep_owe = gi.cvar("bot_fstep_owe", "3", 0);
		bot_fstep_pthr = gi.cvar("bot_fstep_pthr", "0", 0);
		bot_fstep_plo = gi.cvar("bot_fstep_plo", "5", 0);
		bot_fstep_phi = gi.cvar("bot_fstep_phi", "6.5", 0);
		bot_fstep_lmin = gi.cvar("bot_fstep_lmin", "0", 0);
	}
	return bot_fstep->value;
}

static void fs_load(void)
{
	if (fs_read && !strcmp(fs_path, bot_fstep_file->string))
		return;
	fs_read = true;
	fs_loaded = false;
	Q_strlcpy(fs_path, bot_fstep_file->string, sizeof(fs_path));
	memset(fs_set, 0, sizeof(fs_set));
	if (!fs_path[0])
		return;
	FILE *f = fopen(fs_path, "r");
	if (!f)
	{
		gi.dprintf("FSTEP: can't open %s\n", fs_path);
		return;
	}
	static char line[512];
	float v[4];
	int layout = 0, pool = 0, np = 0, nv = 2;
	while (fgets(line, sizeof(line), f))
	{
		char key[16];
		int used = 0;
		if (line[0] == '#' || sscanf(line, "%15s%n", key, &used) != 1)
			continue;
		const char *s2 = line + used;
		if (!strcmp(key, "fstep"))
		{
			layout = lk_readf(s2, v, 2) == 2 && (((int)v[0] == 1 && (int)v[1] == 2) || ((int)v[0] == 2 && (int)v[1] == 4));
			nv = layout ? (int)v[1] : 2;
		}
		else if (!strcmp(key, "pool") && lk_readf(s2, v, nv) == nv)
		{
			fs_pool = v[0];
			fs_pone = v[1];
			fs_po1 = nv == 4 ? v[2] : 0.f;
			fs_po2 = nv == 4 ? v[3] : 0.f;
			pool = 1;
		}
		else if (!strcmp(key, "p"))
		{
			char id[64];
			int u = 0;
			if (sscanf(s2, "%63s%n", id, &u) != 1 || lk_readf(s2 + u, v, nv) != nv)
				continue;
			const int p = BOTLIB_PERSONA_Find(id);
			if (p <= 0 || p > LK_MAXP)
				continue;
			fs_rate[p] = v[0];
			fs_one[p] = v[1];
			fs_o1[p] = nv == 4 ? v[2] : 0.f;
			fs_o2[p] = nv == 4 ? v[3] : 0.f;
			fs_set[p] = true;
			np++;
		}
	}
	fclose(f);
	fs_loaded = layout && pool;
	double s1 = 0.0, s2 = 0.0;
	int n1 = 0;
	for (int i = 1; i <= LK_MAXP; i++)
		if (fs_set[i])
		{
			s1 += fs_o1[i];
			s2 += (double)fs_o1[i] * fs_o1[i];
			n1++;
		}
	fs_o1m = n1 ? (float)(s1 / n1) : 0.f;
	fs_o1sd = n1 > 1 ? (float)sqrt(fmax(0.0, (s2 - s1 * s1 / n1) / (n1 - 1))) : 0.f;
	gi.dprintf("FSTEP: %s: layout %s (%d values), pool %s, rows of %d personas\n", fs_path, layout ? "ok" : "WRONG", nv, pool ? "ok" : "MISSING", np);
}

// the fight path's yaw step for this frame: rest (0), land on the aim's point (its whole error), or the pursuit's own step
float BOTLIB_FStepYaw(edict_t *self, float step, float cur, qboolean *reset)
{
	const int cn = lk_slot(self);
	*reset = false;
	if (!cn || BOTLIB_FStep() <= 0.f)
		return step;
	fs_load();
	fs_bot_t *b = &fsb[cn];
	bot_aim_state_t *a = &self->bot.aim;
	if (level.framenum >= fs_next)
	{
		if (fs_next > 0 && fs_stat[4] > 0)
			gi.dprintf("FSTEP: rests %d, landed at the step %d, on the trigger %d, timed out or broken %d | window frames %d | fight frames %d, seen %d, recent shot %d, in range %d, trigger up %d | landings %d of %d chances, split %d, waits %d, second steps %d, owed %d\n", fs_stat[0],
				fs_stat[1], fs_stat[2], fs_stat[3], fs_stat[4], fs_dbg[0], fs_dbg[1], fs_dbg[2], fs_dbg[3], fs_dbg[4], fs_stat[6], fs_stat[5], fs_stat[7], fs_stat[8], fs_stat[9], fs_stat[10]);
		fs_next = level.framenum + 60 * HZ;
	}
	const qboolean trig = (self->bot.bi.actionflags & ACTION_ATTACK) || self->client->weaponstate == WEAPON_FIRING;
	const qboolean win = a->cmd_valid && self->bot.see_enemies && a->percept_enemy && a->last_fire_frame > 0 &&
		level.framenum - a->last_fire_frame <= HZ && VectorDistance(self->s.origin, a->percept_enemy->s.origin) <= bot_fstep_range->value;
	const float err = lk_wrap(a->cmd_yaw - cur);
	fs_dbg[0]++;
	if (a->cmd_valid && self->bot.see_enemies && a->percept_enemy)
	{
		fs_dbg[1]++;
		if (a->last_fire_frame > 0 && level.framenum - a->last_fire_frame <= HZ)
		{
			fs_dbg[2]++;
			if (win)
			{
				fs_dbg[3]++;
				fs_dbg[4] += !trig;
			}
		}
	}
	if (b->on)
	{
		const qboolean hold = level.framenum - b->start >= (int)(bot_fstep_hold->value * HZ);
		if (!win || hold || trig || fabsf(err) >= b->thr)
		{
			b->on = 0;
			fs_stat[!win || hold ? 3 : trig ? 2 : 1]++;
			*reset = true;
			return win ? err : step;
		}
		*reset = true;
		return 0.f;
	}
	const int p = self->bot.skill.persona;
	const float rate = !fs_loaded ? 0.f : p > 0 && p <= LK_MAXP && fs_set[p] ? fs_rate[p] : fs_pool;
	const int fix = (int)bot_fstep_fix->value;
	const qboolean lreset = !(fix & 1);	// bot_fstep_fix 1: a landing keeps the spring's velocity
	if ((fix & 2) && !self->bot.see_enemies)
	{
		b->mode = 0;	// out of view: no pending two-sample landing
		b->two = 0;
		b->lthr = 0.f;
	}
	// bot_fstep_land: in view, a pursuit bot_fstep_land deg+ behind the aim's point lands on it in this sample, at the player's
	// chance bot_fstep x (bursts a minute - base) / bursts a minute (the aim never lags more for it: the step only comes sooner)
	if (bot_fstep_land->value > 0.f && a->cmd_valid && self->bot.see_enemies && b->two > 0 && b->two == level.framenum - 1)
	{
		b->two = 0;	// a split landing's second sample: land the rest
		fs_stat[9]++;
		*reset = lreset;
		return err;
	}
	b->two = 0;
	const qboolean known = fs_loaded && p > 0 && p <= LK_MAXP && fs_set[p];
	if (bot_fstep_thr->value > 0.f && b->lthr <= 0.f)
	{
		const float o1 = known ? fs_o1[p] : fs_po1, o2 = known ? fs_o2[p] : fs_po2;
		b->lthr = random() * (o1 + o2) < o1 ? 5.f + 10.f * random() : 15.f + 30.f * random();
	}
	float lthr = bot_fstep_thr->value > 0.f && b->lthr > 0.f ? fmaxf(b->lthr, bot_fstep_land->value) : bot_fstep_land->value;
	if (bot_fstep_pthr->value > 0.f && bot_fstep_land->value > 0.f)
	{
		// the player's 5-15 deg start share: pool - SD .. pool + SD maps to phi .. plo
		const float z = known && fs_o1sd > 0.f ? Q_clipf(0.5f + 0.5f * (fs_o1[p] - fs_o1m) / fs_o1sd, 0.f, 1.f) : 0.5f;
		lthr = bot_fstep_phi->value + (bot_fstep_plo->value - bot_fstep_phi->value) * z;
	}
	const float lmin = bot_fstep_lmin->value;
#define FS_LSTEP(e) (lmin > 0.f && fabsf(e) < lmin ? ((e) < 0.f ? -lmin : lmin) : (e))
	if (b->mode == 2 && level.framenum - b->mstart > (int)(bot_fstep_wait->value * HZ))
		b->mode = 0;	// no lag to split came: draw again
	// bot_fstep_vf 1: landings only within 1 s of the bot's own shot (people's in-view-firing state, where the gap is)
	const qboolean vfok = bot_fstep_vf->value <= 0.f || (a->last_fire_frame > 0 && level.framenum - a->last_fire_frame <= HZ);
	if (bot_fstep_land->value > 0.f && vfok && a->cmd_valid && self->bot.see_enemies && fabsf(err) >= lthr &&
		fabsf(err) > fabsf(step))
	{
		fs_stat[5]++;
		if (rate > 0.f && (b->mode == 2 || random() < Q_clipf(bot_fstep->value * (rate - bot_fstep_base->value) / rate, 0.f, 1.f)))
		{
			if (!b->mode)
			{
				const float one = known ? fs_one[p] : fs_pone;
				b->mode = bot_fstep_two->value > 0.f && random() < Q_clipf(bot_fstep_two->value * (1.f - one), 0.f, 1.f) ? 2 : 1;
				b->mstart = level.framenum;
			}
			// two samples: each step past turn_pm's 6 deg; the second lands what is left of the aim's error then
			const float f = 0.45f + 0.2f * random();
			const qboolean can = fabsf(err) * fminf(f, 1.f - f) >= 6.5f;
			if (b->mode == 1 && can && bot_fstep_nowait->value > 0.f && b->owe > 0)
			{
				b->owe--;	// a one-sample draw pays a split owed
				b->mode = 2;
			}
			if (b->mode == 1)
			{
				fs_stat[6]++;
				b->mode = 0;
				b->lthr = 0.f;
				*reset = lreset;
				return FS_LSTEP(err);
			}
			if (can)
			{
				fs_stat[6]++;
				fs_stat[7]++;
				b->mode = 0;
				b->lthr = 0.f;
				b->two = level.framenum;
				*reset = lreset;
				return err * f;
			}
			if (bot_fstep_nowait->value > 0.f && b->owe < (int)bot_fstep_owe->value)
			{
				b->owe++;	// no lag to split: land now, split a later one
				fs_stat[6]++;
				fs_stat[10]++;
				b->mode = 0;
				b->lthr = 0.f;
				*reset = lreset;
				return FS_LSTEP(err);
			}
			fs_stat[8]++;
		}
	}
	if (!win || trig)
		return step;
	fs_stat[4]++;
	const float h = bot_fstep->value * fmaxf(0.f, rate - bot_fstep_base->value) / 60.f / (float)HZ / fmaxf(bot_fstep_up->value, 0.05f);
	if (fabsf(err) >= 3.f || random() >= h)
		return step;
	b->on = 1;
	b->start = level.framenum;
	b->thr = bot_fstep_min->value + (bot_fstep_max->value - bot_fstep_min->value) * random();
	fs_stat[0]++;
	*reset = true;
	return 0.f;
}
#undef FS_LSTEP
