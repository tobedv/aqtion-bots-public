// botlib_cover.c -- bot_cover (bits, default 0 = off, v5.0 movement): how a bot conducts a contact without standing in the
// open (v5.1 fight conduct; v51cover). Bot side of the decision seam, like bot_fightmove: it rewrites the intent
// before the arbiter applies it and can own the move in the arbiter; the fall and stuck guards still run after it, and it
// never touches the trigger or the view (a bot that sees an enemy it can hit keeps shooting while it moves).
//
// People, 2024+ 5v5 pickups, 18 maps (frames tables, an/people_cover.py): a contact (a run of frames in an enemy's line) lasts a
// median 0.6 s (p90 1.9); 75% end with the player out of the line and alive, 11% with a kill. The step out comes on the last
// shot (median 0.0 s after it) at a run (median 229 u/s at the end), and 80% come back within 3 s: after a median 0.8 s (p25 0.3,
// p75 1.9) at a spot a median 110 u from where they left the line (p25 50, p75 245). Contacts fired in end in a step out after a
// median 0.9 s (p90 2.4). People reload in an enemy's line 26% of the time and move through it (median 231 u/s); they bandage in
// a line 6% of the time.
//
//  1 = peek and leave: after a burst, once the contact has lasted a time drawn from people's (median 0.9 s), the bot runs to the
//      nearest spot out of the line, back along its own trail or a step aside, stays out for a time drawn from people's (median
//      0.8 s) and comes back at the same edge, wider (a hidden side step first) or later, never the same pattern twice running
//  2 = reload out of the line: a reload that would start in an enemy's line waits while the bot runs to cover (an empty gun
//      1 s at most, a top-up 2 s), and a reload in progress keeps moving: no hold or walk, out of the line when it can
//  4 = break off a duel that is being lost (health under 40 against a fresher enemy, two or more lines on it while its team is
//      down in numbers, or two hits in 1.5 s under 60 hp): to cover at full speed, then on along the trail; never a stop or walk
//  8 = a bandage that would start in an enemy's line waits (2.5 s at most) while the bot runs to cover; no hold while bandaging
//  16 = no holds, stops or walks with the trigger up while in a fight (an enemy in view, a line on the bot, or one seen in the
//      last 1.5 s): bot_fightmove 1 covers only the enemies the bot has perceived
//  32 = with 1: a contact that is being won is pressed, not left (the last burst hit within 0.7 s, or 30+ damage on the enemy
//       already), so the leave takes the stand-offs where nobody connects; and the dwell ends early when the threat is heard
//       reloading within 1200 u (people push on the reload sound)
//  64 = a BOTCOVER line per move (slot numbers only)
//  128 = with 1: the leave time is drawn from people's contacts that lasted 1 s or more (median 1.5 s, p90 3.0), so the leave
//       takes the long stand-offs that make the 2 s+ runs and leaves short duels to be decided
//  256 = (v110fight) a hold after any loss of the lines in a fight that was not the bot's own leave: for a time drawn from
//        bot_cover_rpm / bot_cover_rpp (median / p90, s) the arbiter's move may not step back into the lines it lost (as the
//        dwell: a step back along the trail, else a wait). In a playtest V102's peek and take-cover were a bit too quick: its
//        gaps before a re-sight are 0.73 s against people's 0.90, 57% of 0.5 s or less against 45%, and two thirds of them
//        come with no cover move at all (PEEKDIAG)
//        bot_cover_b: team 2's bot_cover, read for bits 256 and 512 only (-1 = bot_cover), for the head-to-head form
//  1024 = with 256, a hold never stops the bot: with no hidden step back along its trail the arbiter's move stands (screen
//        gqi1: the waits of 256 raised STUCK +0.51 and still20 +0.016, and cost 8 u/s of speed and 0.12 kills a minute)
//  512 = with 256, no hold when one enemy is left and two or more of the bot's side are alive: the screen's hold slowed the
//        close-out of a lone enemy (2+ v 1: time to his death longer, more standing), which was meant to get quicker
#include "../g_local.h"
#include "botlib.h"

#define CV_PEEK		1
#define CV_RELOAD	2
#define CV_BREAK	4
#define CV_BANDAGE	8
#define CV_NOHOLD	16
#define CV_PRESS	32
#define CV_LOG		64
#define CV_LATE		128
#define CV_HOLDGAP	256
#define CV_HOLDLONE	512
#define CV_HOLDMOVE	1024

enum { CM_NONE, CM_GO, CM_DWELL, CM_SHIFT, CM_RETREAT };
enum { CR_PEEK = 1, CR_RELOAD, CR_BREAK, CR_BANDAGE };
enum { CP_SAME, CP_WIDE, CP_LATE };
static const char *cr_name[] = { "", "leave", "reload", "break", "bandage" };
static const char *cp_name[] = { "same", "wide", "late" };

#define TRAIL_N		48
#define MAX_LINES	6

static cvar_t *bot_cover;
static cvar_t *bot_cover_rpm, *bot_cover_rpp;	// bit 256: the hold's median and p90 (s)
static cvar_t *bot_cover_b;	// team 2's bot_cover, read for bit 256 only (head-to-head form; -1 = bot_cover)
// bits 256 and 512 of the bot's team: bot_cover_b for team 2 when set
static int cv_hold_bits(edict_t *self)
{
	if (!bot_cover_b)
		bot_cover_b = gi.cvar("bot_cover_b", "-1", 0);
	if (bot_cover_b->value >= 0.f && self->client && self->client->resp.team == TEAM2)
		return (int)bot_cover_b->value & (CV_HOLDGAP | CV_HOLDLONE);
	return BOTLIB_CoverBits() & (CV_HOLDGAP | CV_HOLDLONE);
}
static qboolean cv_holdgap_on(edict_t *self)
{
	return (cv_hold_bits(self) & CV_HOLDGAP) != 0;
}

int BOTLIB_CoverBits(void)
{
	if (!bot_cover)
		bot_cover = gi.cvar("bot_cover", "0", 0);
	return (int)bot_cover->value;
}

typedef struct
{
	vec3_t trail[TRAIL_N];
	int trail_frame[TRAIL_N], trail_head, trail_count, trail_next;
	int check_next, line_n, line_frame;
	vec3_t eyes[MAX_LINES];
	edict_t *threat;
	int exp_start, exp_last;
	float leave_after, break_after;
	int mode, reason, mode_start, mode_until, goal_idx, unsafe_checks;
	vec3_t goal, peek_pos, shift_goal;
	float dwell;
	int pattern, last_pattern;
	int cooldown, want_reason, want_until, defer_start, defer_kind, nocover_until;
	int hits_frame[2];
	int last_health;
	vec3_t dw_eyes[MAX_LINES];	// the lines the bot left, for the dwell
	int dw_n;
	vec3_t dw_threat;			// where the nearest of them stood
	edict_t *dw_enemy;
	int st_shifts;
	int leave_frames[3];		// the last three leaves: at most three in 15 s, then 6 s without
	int leave_pause;
	vec3_t rp_eyes[MAX_LINES];	// bit 256: the lines of the last checked frame that had any, and the hold after losing them
	int rp_n, rp_prev_n, rp_until;
	// stats
	int st_leave, st_break, st_reload_go, st_bandage_go, st_trail, st_side, st_nocover, st_unsafe, st_timeout, st_hidden,
		st_rl_hold, st_rl_hidden, st_rl_released, st_bd_hold, st_bd_released, st_unheld, st_unwalked, st_pat[3], st_veto, st_limited, st_node, st_pressed, st_early, st_rp, st_rp_veto;
	float st_exp_sum, st_dist_sum, st_dwell_sum;
} cv_state_t;
static cv_state_t cv[MAX_CLIENTS + 1];
SEAT_STATE(cv, 0)

static cv_state_t *cv_of(edict_t *self)
{
	const int i = (int)(self - g_edicts);
	return i > 0 && i <= MAX_CLIENTS ? &cv[i] : NULL;
}

static int cv_slot(edict_t *self)
{
	return (int)(self - g_edicts) - 1;
}

static float cv_gauss(void)
{
	float u = random(), v = random();
	if (u < 1e-6f)
		u = 1e-6f;
	return sqrtf(-2.f * logf(u)) * cosf(2.f * (float)M_PI * v);
}

// a draw from people's lognormal: median and p90
static float cv_draw(float median, float p90, float lo, float hi)
{
	const float sigma = logf(p90 / median) / 1.2816f;
	float x = median * expf(sigma * cv_gauss());
	return x < lo ? lo : x > hi ? hi : x;
}

static void cv_reset(cv_state_t *s)
{
	s->trail_count = s->trail_head = 0;
	s->line_n = 0;
	s->threat = NULL;
	s->exp_start = s->exp_last = 0;
	s->mode = CM_NONE;
	s->reason = 0;
	s->want_reason = s->want_until = s->defer_start = 0;
	s->cooldown = s->nocover_until = 0;
	s->hits_frame[0] = s->hits_frame[1] = 0;
	s->last_health = 0;
	s->dw_n = 0;
	s->leave_frames[0] = s->leave_frames[1] = s->leave_frames[2] = s->leave_pause = 0;
}

static qboolean cv_firing(edict_t *self)
{
	return (self->client->buttons & BUTTON_ATTACK) || self->client->weaponstate == WEAPON_FIRING || (self->bot.bi.actionflags & ACTION_ATTACK);
}

static qboolean cv_ground_ok(edict_t *self)
{
	// not with the feet in water: the late leave started moves in shallow water that ended in stuck bots at water links
	return self->groundentity && !self->bot.touching_ladder && self->waterlevel == 0 && !OnLadder(self) && !BOTLIB_FightMoveNearLadder(self);
}

// In a fight the bot knows the lines on it: an enemy in view, one seen in the last 3 s, a hit in the last 2 s or a shot heard
static qboolean cv_in_fight(edict_t *self)
{
	const bot_aim_state_t *a = &self->bot.aim;
	const int now = level.framenum;
	return self->bot.see_enemies || (a->last_seen_frame && now - a->last_seen_frame < 3 * HZ) ||
		(a->last_hit_frame && now - a->last_hit_frame < 2 * HZ) || (a->heard_frame && now - a->heard_frame < 2 * HZ);
}

// Opaque world only, as the gate's line-of-sight sidecar: glass and bodies are no cover
static qboolean cv_line(const vec3_t from, const vec3_t to)
{
	trace_t tr = gi.trace((float *)from, NULL, NULL, (float *)to, NULL, MASK_OPAQUE);
	return tr.fraction >= 1.f;
}

static qboolean cv_seen_at(const vec3_t eye, const vec3_t org)
{
	vec3_t e = { org[0], org[1], org[2] + 22.f }, c = { org[0], org[1], org[2] + 8.f };
	return cv_line(eye, e) || cv_line(eye, c);
}

static qboolean cv_hidden_at(cv_state_t *s, const vec3_t org)
{
	for (int k = 0; k < s->line_n; k++)
		if (cv_seen_at(s->eyes[k], org))
			return false;
	return true;
}

// bit 512: one enemy left and two or more of the bot's side alive (people close such rounds out: no hold then)
static qboolean cv_lone_push(edict_t *self)
{
	if (!(cv_hold_bits(self) & CV_HOLDLONE) || !teamplay->value)
		return false;
	int mine = 0, theirs = 0;
	for (int i = 0; i < num_players; i++)
	{
		edict_t *e = players[i];
		if (!e || !e->inuse || !e->client || !e->client->resp.team || !IS_ALIVE(e))
			continue;
		if (OnSameTeam(self, e))
			mine++;
		else
			theirs++;
	}
	return theirs == 1 && mine >= 2;
}

// Which enemies have a line to the bot's eye or chest now (within 2500 u)
static void cv_check(edict_t *self, cv_state_t *s)
{
	const int now = level.framenum;
	const int step = HZ / 10 > 0 ? HZ / 10 : 1;
	if (now < s->check_next)
		return;
	s->check_next = now + step;
	s->line_frame = now;
	s->line_n = 0;
	s->threat = NULL;
	if (!cv_in_fight(self))
		goto runs;
	float best = 1e9f;
	for (int i = 0; i < num_players && s->line_n < MAX_LINES; i++)
	{
		edict_t *e = players[i];
		if (!e || e == self || !e->inuse || !e->client || e->health <= 0 || !IS_ALIVE(e) || OnSameTeam(self, e))
			continue;
		const float d = VectorDistance(self->s.origin, e->s.origin);
		if (d > 2500.f)
			continue;
		vec3_t he = { e->s.origin[0], e->s.origin[1], e->s.origin[2] + e->viewheight };
		if (!cv_seen_at(he, self->s.origin))
			continue;
		VectorCopy(he, s->eyes[s->line_n]);
		s->line_n++;
		if (d < best)
		{
			best = d;
			s->threat = e;
		}
	}
runs:
	if (cv_holdgap_on(self))
	{
		if (s->line_n)
		{
			for (int k = 0; k < s->line_n; k++)
				VectorCopy(s->eyes[k], s->rp_eyes[k]);
			s->rp_n = s->line_n;
			s->rp_until = 0;
		}
		else if (s->rp_prev_n && s->mode == CM_NONE && cv_in_fight(self) && !cv_lone_push(self))
		{
			if (!bot_cover_rpm)
			{
				bot_cover_rpm = gi.cvar("bot_cover_rpm", "0.45", 0);
				bot_cover_rpp = gi.cvar("bot_cover_rpp", "1.4", 0);
			}
			const float m = bot_cover_rpm->value > 0.05f ? bot_cover_rpm->value : 0.05f;
			const float p = bot_cover_rpp->value > m * 1.05f ? bot_cover_rpp->value : m * 1.05f;
			s->rp_until = now + (int)(cv_draw(m, p, 0.1f, 2.5f) * HZ);
			s->st_rp++;
		}
		s->rp_prev_n = s->line_n;
	}
	if (s->line_n)
	{
		if (!s->exp_start)
		{
			s->exp_start = now;
			s->leave_after = (BOTLIB_CoverBits() & CV_LATE) ? cv_draw(1.5f, 3.0f, 1.0f, 3.0f) : cv_draw(0.9f, 2.4f, 0.35f, 3.0f);
			s->break_after = cv_draw(0.5f, 1.6f, 0.2f, 2.0f);
			if (BOTLIB_PersBits())
			{
				// bot_pers 8: the player's own contact length before the step out
				const float pl = BOTLIB_PersLeave(self, (BOTLIB_CoverBits() & CV_LATE) != 0);
				if (pl > 0.f)
					s->leave_after = pl;
			}
		}
		s->exp_last = now;
	}
	else if (s->exp_start && now - s->exp_last > 2 * step)
		s->exp_start = 0;
}

qboolean BOTLIB_CoverExposed(edict_t *self)
{
	cv_state_t *s = cv_of(self);
	if (!BOTLIB_CoverBits() || !s)
		return false;
	cv_check(self, s);
	return s->line_n > 0;
}

static void cv_trail(edict_t *self, cv_state_t *s)
{
	const int now = level.framenum;
	if (now < s->trail_next)
		return;
	s->trail_next = now + (HZ / 10 > 0 ? HZ / 10 : 1);
	if (!self->groundentity || self->bot.touching_ladder || self->waterlevel > 0 || OnLadder(self))
		return;
	if (s->trail_count)
	{
		const int last = (s->trail_head + TRAIL_N - 1) % TRAIL_N;
		if (VectorDistance(s->trail[last], self->s.origin) < 16.f)
		{
			s->trail_frame[last] = now;
			return;
		}
	}
	VectorCopy(self->s.origin, s->trail[s->trail_head]);
	s->trail_frame[s->trail_head] = now;
	s->trail_head = (s->trail_head + 1) % TRAIL_N;
	if (s->trail_count < TRAIL_N)
		s->trail_count++;
}

// k = 0 is the newest sample
static float *cv_trail_at(cv_state_t *s, int k)
{
	return s->trail[(s->trail_head + TRAIL_N - 1 - k) % TRAIL_N];
}

// A straight walk from a to b: no wall for the box (steps allowed), a floor all the way, no drop over 28 u, no hazard
static qboolean cv_walk_ok(edict_t *self, const vec3_t a, const vec3_t b)
{
	vec3_t mins = { -16, -16, -6 }, maxs = { 16, 16, 32 };
	vec3_t from = { a[0], a[1], a[2] + 2.f }, to = { b[0], b[1], b[2] + 2.f };
	trace_t tr = gi.trace(from, mins, maxs, to, self, MASK_PLAYERSOLID);
	if (tr.fraction < 1.f || tr.startsolid)
		return false;
	const float len = VectorDistance((float *)a, (float *)b);
	const int n = (int)(len / 24.f) + 1;
	for (int k = 1; k <= n; k++)
	{
		vec3_t p, dn;
		const float f = (float)k / n;
		p[0] = a[0] + (b[0] - a[0]) * f;
		p[1] = a[1] + (b[1] - a[1]) * f;
		p[2] = (a[2] > b[2] ? a[2] : b[2]) + 2.f;
		VectorCopy(p, dn);
		dn[2] -= 30.f + fabsf(a[2] - b[2]);
		if (gi.pointcontents(p) & (MASK_WATER | CONTENTS_LAVA | CONTENTS_SLIME))
			return false;	// a trace that starts in water skips its floor test
		tr = gi.trace(p, self->mins, self->maxs, dn, self, MASK_PLAYERSOLID | MASK_WATER);
		if (tr.startsolid)
			continue;
		if (tr.fraction >= 1.f || (tr.contents & (CONTENTS_LAVA | CONTENTS_SLIME | MASK_WATER)))
			return false;
		if (tr.endpos[2] < (a[2] < b[2] ? a[2] : b[2]) - 28.f)
			return false;
		// the centre over the floor too: the box finds the lip while the bot's middle hangs over the drop
		vec3_t pd = { p[0], p[1], dn[2] };
		tr = gi.trace(p, NULL, NULL, pd, self, MASK_PLAYERSOLID | MASK_WATER);
		if (tr.fraction >= 1.f || (tr.contents & (CONTENTS_LAVA | CONTENTS_SLIME | MASK_WATER)))
			return false;
	}
	// and the goal 24 u from any edge: a run that stops there slides on
	static const float off[4][2] = { { 24, 0 }, { -24, 0 }, { 0, 24 }, { 0, -24 } };
	for (int k = 0; k < 4; k++)
	{
		vec3_t p = { b[0] + off[k][0], b[1] + off[k][1], b[2] + 2.f }, pd = { p[0], p[1], b[2] - 40.f };
		trace_t t2 = gi.trace(p, NULL, NULL, pd, self, MASK_PLAYERSOLID | MASK_WATER);
		if (!t2.startsolid && (t2.fraction >= 1.f || (t2.contents & (CONTENTS_LAVA | CONTENTS_SLIME | MASK_WATER))))
			return false;
	}
	return true;
}

static qboolean cv_dir_safe(edict_t *self, const vec3_t dir, float seconds)
{
	return BOTLIB_MoveSafe(self, dir, seconds) && BOTLIB_PredictStrafeSafe(self, dir, seconds);
}

// The nearest spot out of every line: back along the bot's own trail (it walked there, so the way back is known), or a side
// step of 48-128 u across the threat's line. Returns the path length, or -1. *idx = trail index or -1 for a side step.
static float cv_find(edict_t *self, cv_state_t *s, vec3_t out, int *idx)
{
	float best = -1.f;
	*idx = -1;
	const int now = level.framenum;
	float along = 0.f;
	const float *prev = self->s.origin;
	for (int k = 0; k < s->trail_count; k++)
	{
		float *p = cv_trail_at(s, k);
		if (now - s->trail_frame[(s->trail_head + TRAIL_N - 1 - k) % TRAIL_N] > 5 * HZ)
			break;
		if (p[2] - prev[2] > 20.f)
			break;	// it dropped down here: the way back is up a ledge
		along += VectorDistance((float *)prev, p);
		prev = p;
		if (along > 360.f)
			break;
		if (VectorDistance(p, self->s.origin) < 24.f)
			continue;
		if (cv_hidden_at(s, p))
		{
			best = along;
			*idx = k;
			VectorCopy(p, out);
			break;
		}
	}
	if (s->threat)
	{
		vec3_t to, side;
		VectorSubtract(self->s.origin, s->threat->s.origin, to);
		to[2] = 0;
		if (VectorNormalize(to) > 1.f)
		{
			VectorSet(side, -to[1], to[0], 0);
			static const float dists[3] = { 48.f, 88.f, 128.f };
			const float first = random() < 0.5f ? 1.f : -1.f;
			for (int d = 0; d < 3; d++)
			{
				if (best >= 0.f && dists[d] >= best)
					break;
				for (int sgn = 0; sgn < 2; sgn++)
				{
					const float sg = sgn ? -first : first;
					for (int back = 0; back < 2; back++)
					{
						vec3_t dir, p;
						VectorScale(side, sg, dir);
						if (back)
						{
							VectorMA(dir, 1.f, to, dir);
							VectorNormalize(dir);
						}
						VectorMA(self->s.origin, dists[d], dir, p);
						if (!cv_hidden_at(s, p) || !cv_walk_ok(self, self->s.origin, p))
							continue;
						best = dists[d];
						*idx = -1;
						VectorCopy(p, out);
						goto side_done;
					}
				}
			}
		}
	}
side_done:
	// a nav node within 220 u (people's median step out is 150 u in the second after), no closer to the threat, a straight walk
	{
		const float lim = best >= 0.f ? best : 220.f;
		const float td = s->threat ? VectorDistance(self->s.origin, s->threat->s.origin) : 0.f;
		int checked = 0, bn = INVALID;
		float bd = lim;
		for (int i = 0; i < numnodes && checked < 24; i++)
		{
			if (!nodes[i].inuse || nodes[i].type == NODE_WATER || nodes[i].type == NODE_LADDER || nodes[i].type == NODE_LADDER_UP ||
				nodes[i].type == NODE_LADDER_DOWN)
				continue;
			const float d = VectorDistance(self->s.origin, nodes[i].origin);
			if (d >= bd || d < 40.f || fabsf(nodes[i].origin[2] - self->s.origin[2]) > 20.f)
				continue;
			if (s->threat && VectorDistance(nodes[i].origin, s->threat->s.origin) < td - 32.f)
				continue;
			if (!cv_hidden_at(s, nodes[i].origin))
				continue;
			checked++;
			if (!cv_walk_ok(self, self->s.origin, nodes[i].origin))
				continue;
			bd = d;
			bn = i;
		}
		if (bn != INVALID)
		{
			best = bd;
			*idx = -2;
			VectorCopy(nodes[bn].origin, out);
		}
	}
	return best;
}

// The point to steer at: the goal if the walk there is clear, else the trail sample nearest the goal that is
static qboolean cv_waypoint(edict_t *self, cv_state_t *s, vec3_t wp)
{
	if (cv_walk_ok(self, self->s.origin, s->goal))
	{
		VectorCopy(s->goal, wp);
		return true;
	}
	if (s->goal_idx < 0)
		return false;
	for (int k = s->goal_idx - 1; k >= 0; k--)
	{
		float *p = cv_trail_at(s, k);
		if (VectorDistance(p, self->s.origin) < 20.f)
			break;
		if (cv_walk_ok(self, self->s.origin, p))
		{
			VectorCopy(p, wp);
			return true;
		}
	}
	return false;
}

static void cv_log(edict_t *self, cv_state_t *s, const char *what, float dist)
{
	if (!(BOTLIB_CoverBits() & CV_LOG))
		return;
	gi.dprintf("BOTCOVER slot %d %s %s: exposed %.1fs, lines %d, cover %.0fu (%s), health %d, at [%.0f %.0f %.0f]\n", cv_slot(self),
		cr_name[s->reason], what, s->exp_start ? (level.framenum - s->exp_start) * FRAMETIME : 0.f, s->line_n, dist,
		s->goal_idx >= 0 ? "trail" : s->goal_idx == -1 ? "side" : "node", self->health, self->s.origin[0], self->s.origin[1], self->s.origin[2]);
}

static qboolean cv_start(edict_t *self, cv_state_t *s, int reason)
{
	const int now = level.framenum;
	if (now < s->nocover_until)
		return false;
	vec3_t goal;
	int idx;
	const float dist = cv_find(self, s, goal, &idx);
	if (dist < 0.f)
	{
		s->st_nocover++;
		s->nocover_until = now + (int)(0.5f * HZ);
		return false;
	}
	vec3_t dir;
	VectorSubtract(goal, self->s.origin, dir);
	dir[2] = 0;
	VectorNormalize(dir);
	if (!cv_dir_safe(self, dir, 0.4f))
	{
		s->st_unsafe++;
		s->nocover_until = now + (int)(0.5f * HZ);
		return false;
	}
	VectorCopy(goal, s->goal);
	s->goal_idx = idx;
	s->dw_n = s->line_n;
	for (int k = 0; k < s->line_n; k++)
		VectorCopy(s->eyes[k], s->dw_eyes[k]);
	s->dw_enemy = s->threat;
	if (s->threat)
		VectorCopy(s->threat->s.origin, s->dw_threat);
	else if (s->line_n)
		VectorCopy(s->eyes[0], s->dw_threat);
	VectorCopy(self->s.origin, s->peek_pos);
	s->mode = CM_GO;
	s->reason = reason;
	s->mode_start = now;
	s->mode_until = now + (int)(1.6f * HZ);
	s->unsafe_checks = 0;
	if (idx >= 0)
		s->st_trail++;
	else if (idx == -1)
		s->st_side++;
	else
		s->st_node++;
	s->st_dist_sum += dist;
	if (s->exp_start)
		s->st_exp_sum += (now - s->exp_start) * FRAMETIME;
	switch (reason)
	{
	case CR_PEEK: s->st_leave++; break;
	case CR_BREAK: s->st_break++; break;
	case CR_RELOAD: s->st_reload_go++; break;
	case CR_BANDAGE: s->st_bandage_go++; break;
	}
	cv_log(self, s, "go", dist);
	DLOG(const char *const why[] = { "none", "show-long-enough", "reload", "losing", "bandage" };
		BOTLIB_DLogRuleWord(self, "cover", "rule", why[reason]);
		BOTLIB_DLogRule(self, "cover", "lines", s->line_n);
		if (reason == CR_PEEK || reason == CR_BREAK)
		{
			BOTLIB_DLogRule(self, "cover", "shown", s->exp_start ? (now - s->exp_start) * FRAMETIME : 0.f);
			BOTLIB_DLogRule(self, "cover", "after", reason == CR_PEEK ? s->leave_after : s->break_after);
		}
		BOTLIB_DLogRule(self, "cover", "way", dist));
	return true;
}

static void cv_end(cv_state_t *s, float cooldown)
{
	s->mode = CM_NONE;
	s->reason = 0;
	s->cooldown = level.framenum + (int)(cooldown * HZ);
}

// The dwell out of the line: people's gap (median 0.8 s, p90 3.8), and how the bot comes back. Never the same pattern twice
// running: the same edge (people come back within 64 u of where they left a third of the time), wider (a hidden side step of
// 64-200 u first, people's median 110 u), or later (twice the dwell).
static void cv_arrive(edict_t *self, cv_state_t *s)
{
	const int now = level.framenum;
	s->st_hidden++;
	s->dwell = cv_draw(0.8f, 3.8f, 0.2f, 3.5f);
	if (BOTLIB_PersBits())
	{
		// bot_pers 8: the player's own time out of the line
		const float pd = BOTLIB_PersDwell(self);
		if (pd > 0.f)
			s->dwell = pd > 3.5f ? 3.5f : pd;
	}
	if (s->reason == CR_PEEK)
	{
		const float r = random();
		const float same = BOTLIB_PersBits() ? BOTLIB_PersSameEdge(self) : -1.f;
		// bot_pers 8: the player's same-edge share; the rest split wide and late as people's 0.45 : 0.2
		int p = same >= 0.f ? (r < same ? CP_SAME : r < same + (1.f - same) * 0.6923f ? CP_WIDE : CP_LATE) :
			r < 0.35f ? CP_SAME : r < 0.8f ? CP_WIDE : CP_LATE;
		if (p == s->last_pattern)
			p = (p + 1 + (random() < 0.5f)) % 3;
		s->pattern = p;
		s->last_pattern = p;
		s->st_pat[p]++;
		if (p == CP_LATE)
			s->dwell = s->dwell * 2.f > 4.f ? 4.f : s->dwell * 2.f;
	}
	else if (s->reason == CR_BREAK)
		s->dwell = cv_draw(1.2f, 3.0f, 0.6f, 3.0f);
	else
		s->dwell = 3.5f;	// reload and bandage: until done (checked each frame)
	s->st_dwell_sum += s->dwell;
	s->mode = s->reason == CR_BREAK ? CM_RETREAT : CM_DWELL;
	s->mode_start = now;
	s->mode_until = now + (int)(s->dwell * HZ);
	cv_log(self, s, s->reason == CR_PEEK ? cp_name[s->pattern] : "hidden", 0.f);
}

// A side step along the cover: 64-200 u across the line to where the threat stood when the bot left, away from where it left
// the line (the wide re-peek), or (hidden) one that stays out of the lines it left (a reload or bandage on the move)
static qboolean cv_shift(edict_t *self, cv_state_t *s, qboolean hidden)
{
	if (!s->dw_n)
		return false;
	vec3_t to, side;
	VectorSubtract(self->s.origin, s->dw_threat, to);
	to[2] = 0;
	if (VectorNormalize(to) < 1.f)
		return false;
	VectorSet(side, -to[1], to[0], 0);
	vec3_t away;
	VectorSubtract(self->s.origin, s->peek_pos, away);
	const float sg0 = DotProduct(away, side) >= 0.f ? 1.f : -1.f;
	float want = cv_draw(110.f, 300.f, 64.f, 200.f);
	if (BOTLIB_PersBits())
	{
		const float pw = BOTLIB_PersSideStep(self);	// bot_pers 8: the player's own side step
		if (pw > 0.f)
			want = pw;
	}
	for (int tries = 0; tries < 4; tries++, want *= 0.7f)
	{
		const float sg = tries & 1 ? -sg0 : sg0;
		vec3_t p;
		VectorMA(self->s.origin, sg * want, side, p);
		if (want < 48.f || !cv_walk_ok(self, self->s.origin, p))
			continue;
		if (hidden)
		{
			qboolean hid = true;
			for (int e = 0; e < s->dw_n && hid; e++)
				hid = !cv_seen_at(s->dw_eyes[e], p);
			if (!hid)
				continue;
		}
		VectorCopy(p, s->shift_goal);
		s->st_shifts++;
		return true;
	}
	return false;
}

static void BOTLIB_CoverStats(void);

static void cv_hits(edict_t *self, cv_state_t *s)
{
	if (s->last_health && self->health < s->last_health - 5)
	{
		s->hits_frame[1] = s->hits_frame[0];
		s->hits_frame[0] = level.framenum;
	}
	s->last_health = self->health;
}

// Losing the duel: health under 40 against a fresher enemy, two or more lines while the team is down, or two hits in 1.5 s
static qboolean cv_losing(edict_t *self, cv_state_t *s)
{
	const bot_aim_state_t *a = &self->bot.aim;
	const int now = level.framenum;
	if (self->health < 40)
	{
		const int ehp = a->percept_enemy && a->en_ref == a->percept_enemy ? 100 - a->en_dmg : 100;
		if (ehp >= self->health + 20)
			return true;
	}
	if (s->line_n >= 2)
	{
		int mates = 0, foes = 0;
		for (int i = 0; i < num_players; i++)
		{
			edict_t *e = players[i];
			if (!e || !e->inuse || !e->client || e->health <= 0 || !IS_ALIVE(e))
				continue;
			if (OnSameTeam(self, e))
				mates++;
			else
				foes++;
		}
		if (foes > mates)
			return true;
	}
	return self->health < 60 && s->hits_frame[1] && now - s->hits_frame[1] < (int)(1.5f * HZ);
}

// At most three leaves in 15 s, then fight from where it is for 6 s: a re-peek loop must not become a dance
static qboolean cv_peek_ok(edict_t *self, cv_state_t *s)
{
	const int now = level.framenum;
	if (now < s->leave_pause)
		return false;
	if (s->leave_frames[2] && now - s->leave_frames[2] < 15 * HZ)
	{
		s->leave_pause = now + 6 * HZ;
		s->leave_frames[0] = s->leave_frames[1] = s->leave_frames[2] = 0;
		s->st_limited++;
		return false;
	}
	return true;
}

// Before the arbiter applies the intent
void BOTLIB_CoverIntent(edict_t *self, struct bot_intent_s *i)
{
	const int bits = BOTLIB_CoverBits();
	cv_state_t *s;
	if (!bits || !(s = cv_of(self)) || !self->client)
		return;
	const int now = level.framenum;
	if (!IS_ALIVE(self) || (teamplay->value && lights_camera_action > 0))
	{
		cv_reset(s);
		return;
	}
	static int next_print;
	if (now >= next_print || next_print > now + 120 * HZ)
	{
		if (next_print)
			BOTLIB_CoverStats();
		next_print = now + 120 * HZ;
	}
	cv_trail(self, s);
	cv_check(self, s);
	cv_hits(self, s);
	const qboolean firing = cv_firing(self);
	qboolean lift = s->mode == CM_GO || s->mode == CM_RETREAT || s->mode == CM_SHIFT;
	if ((bits & CV_RELOAD) && self->client->weaponstate == WEAPON_RELOADING)
		lift = true;
	if ((bits & CV_BANDAGE) && self->client->bandaging)
		lift = true;
	if ((bits & CV_NOHOLD) && !firing && !BOTLIB_ModelAdvHolds(self) && (s->line_n || self->bot.see_enemies ||
		(self->bot.aim.last_seen_frame && now - self->bot.aim.last_seen_frame < (int)(1.5f * HZ))))
	{
		if (i->hold_until > now || i->speed == INTENT_STOP)
			s->st_unheld++;
		else if (i->speed == INTENT_WALK)
			s->st_unwalked++;
		lift = true;
	}
	if (lift)
	{
		i->hold_until = 0;
		self->bot.director.hold_until = 0;
		if (i->speed < INTENT_RUN)
			i->speed = INTENT_RUN;
	}
	if (s->mode == CM_GO || s->mode == CM_RETREAT || s->mode == CM_SHIFT)
	{
		i->crouch = false;
		i->walk_on_fire = false;
		i->dodge = INTENT_DODGE_NONE;
	}
}

// bot_press: a cover move of any kind is under way (a leave, a dwell out of the line, a side step, a retreat)
qboolean BOTLIB_CoverRetreating(edict_t *self)
{
	cv_state_t *s;
	return BOTLIB_CoverBits() && (s = cv_of(self)) && s->mode != CM_NONE;
}

// bot_wallaim 128 (PEEKDIAG): the cover move under way, CM_* (0 none)
int BOTLIB_CoverModeNum(edict_t *self)
{
	cv_state_t *s;
	return BOTLIB_CoverBits() && (s = cv_of(self)) ? s->mode : 0;
}

// Steer at p at a run; false when the step is not safe
static qboolean cv_steer(edict_t *self, cv_state_t *s, const vec3_t p)
{
	bot_input_t *bi = &self->bot.bi;
	vec3_t dir;
	VectorSubtract(p, self->s.origin, dir);
	dir[2] = 0;
	if (VectorNormalize(dir) < 1.f)
		return false;
	// every frame: a bot turning at a run carries its speed the old way for a while (pmove prediction from the current velocity)
	if (!cv_dir_safe(self, dir, 0.4f))
	{
		s->st_unsafe++;
		return false;
	}
	VectorCopy(dir, bi->dir);
	bi->speed = SPEED_RUN;
	bi->actionflags &= ~(ACTION_CROUCH | ACTION_JUMP | ACTION_BOXJUMP | ACTION_MOVEFORWARD | ACTION_MOVEBACK | ACTION_MOVELEFT | ACTION_MOVERIGHT | ACTION_HOLDPOS);
	self->bot.node_travel_time = 0;
	return true;
}

// In the arbiter, after the hit dodge: a cover move owns the move this frame. True when it did.
qboolean BOTLIB_CoverExec(edict_t *self)
{
	const int bits = BOTLIB_CoverBits();
	cv_state_t *s;
	if (!bits || !(s = cv_of(self)) || !self->client || !IS_ALIVE(self))
		return false;
	const int now = level.framenum;
	if (!cv_ground_ok(self))
	{
		if (s->mode == CM_GO || s->mode == CM_SHIFT)
			cv_end(s, 0.5f);
		return false;
	}
	if (s->mode == CM_NONE && now >= s->cooldown && s->line_n)
	{
		const bot_aim_state_t *a = &self->bot.aim;
		const float exposed = s->exp_start ? (now - s->exp_start) * FRAMETIME : 0.f;
		const qboolean fired = a->last_fire_frame && a->last_fire_frame >= s->exp_start;
		qboolean finishing = self->bot.see_enemies && a->percept_enemy && a->en_ref == a->percept_enemy && a->en_dmg >= 60;
		if ((bits & CV_PRESS) && self->bot.see_enemies && a->percept_enemy && a->en_ref == a->percept_enemy &&
			(a->en_dmg >= 30.f || (a->en_hit_frame && now - a->en_hit_frame < (int)(0.7f * HZ))))
		{
			finishing = true;
			s->st_pressed++;
		}
		if ((bits & CV_BREAK) && exposed >= s->break_after && cv_losing(self, s) && cv_start(self, s, CR_BREAK))
			;
		else if ((bits & CV_PEEK) && exposed >= s->leave_after && !finishing && cv_peek_ok(self, s) && !BOTLIB_PressSkipLeave(self, s->exp_start, s->line_n, exposed - s->leave_after) &&
			((BOTLIB_CpaceLeaveFiring() && (fired || self->bot.see_enemies)) ||
			 (fired && !cv_firing(self) && now - a->last_fire_frame >= 1) ||
			 (exposed >= s->leave_after + ((bits & CV_LATE) ? 0.f : 1.0f) && !cv_firing(self) &&
			  (self->bot.see_enemies || (a->last_hit_frame && now - a->last_hit_frame < 2 * HZ)))))
		{
			if (cv_start(self, s, CR_PEEK))
			{
				s->leave_frames[2] = s->leave_frames[1];
				s->leave_frames[1] = s->leave_frames[0];
				s->leave_frames[0] = now;
			}
		}
		else if (s->want_reason && now < s->want_until)
			cv_start(self, s, s->want_reason);
		else if ((bits & CV_RELOAD) && self->client->weaponstate == WEAPON_RELOADING)
			cv_start(self, s, CR_RELOAD);
		else if ((bits & CV_BANDAGE) && self->client->bandaging)
			cv_start(self, s, CR_BANDAGE);
	}
	s->want_reason = 0;
	switch (s->mode)
	{
	case CM_GO:
	{
		if (now >= s->mode_until)
		{
			s->st_timeout++;
			cv_end(s, 1.0f);
			return false;
		}
		if (!s->line_n && s->line_frame == now)
		{
			cv_arrive(self, s);
			return false;
		}
		if (VectorDistance(self->s.origin, s->goal) < 20.f)
		{
			cv_arrive(self, s);
			return false;
		}
		vec3_t wp;
		if (!cv_waypoint(self, s, wp) || !cv_steer(self, s, wp))
		{
			cv_end(s, 1.0f);
			return false;
		}
		return true;
	}
	case CM_RETREAT:
	{
		// on along the trail at a run for the dwell: a broken-off duel never stops in the open or behind the first wall
		if (now >= s->mode_until)
		{
			cv_end(s, 1.5f);
			return false;
		}
		const int k = s->goal_idx >= 0 ? s->goal_idx + 1 + (int)((now - s->mode_start) / (HZ / 4 > 0 ? HZ / 4 : 1)) : -1;
		if (k < 0 || k >= s->trail_count)
		{
			cv_end(s, 1.5f);
			return false;
		}
		float *p = cv_trail_at(s, k);
		if (p[2] - self->s.origin[2] > 20.f || !cv_walk_ok(self, self->s.origin, p) || !cv_steer(self, s, p))
		{
			cv_end(s, 1.5f);
			return false;
		}
		return true;
	}
	case CM_SHIFT:
		if (now >= s->mode_until || VectorDistance(self->s.origin, s->shift_goal) < 20.f || !cv_steer(self, s, s->shift_goal))
		{
			cv_end(s, 0.5f);
			return false;
		}
		return true;
	case CM_DWELL:
	{
		if (s->line_n && s->line_frame == now && now - s->mode_start > HZ / 5)
		{
			cv_end(s, s->reason == CR_PEEK ? 0.f : 0.3f);	// found again: a new contact
			return false;
		}
		const qboolean busy = (s->reason == CR_RELOAD && self->client->weaponstate == WEAPON_RELOADING) ||
			(s->reason == CR_BANDAGE && self->client->bandaging);
		if (s->reason == CR_RELOAD || s->reason == CR_BANDAGE)
		{
			if ((!busy && now - s->mode_start > HZ / 2) || now >= s->mode_until)
				cv_end(s, 0.5f);
			return false;
		}
		if ((bits & CV_PRESS) && s->reason == CR_PEEK && s->dw_enemy && s->dw_enemy->inuse && s->dw_enemy->client &&
			s->dw_enemy->client->weaponstate == WEAPON_RELOADING && VectorDistance(self->s.origin, s->dw_enemy->s.origin) < 1200.f &&
			now < s->mode_until)
		{
			s->mode_until = now;
			s->st_early++;
		}
		if (now < s->mode_until)
			return false;
		if (s->pattern == CP_WIDE && cv_shift(self, s, false))
		{
			s->mode = CM_SHIFT;
			s->mode_start = now;
			s->mode_until = now + HZ;
			return BOTLIB_CoverExec(self);
		}
		cv_end(s, 0.5f);
		return false;
	}
	}
	return false;
}


// After the arbiter: out of the line for the dwell, the arbiter's move stands unless it walks back into a line it left early;
// then the bot steps further back along its trail or, with nowhere hidden to go, waits behind the cover
static void cv_holdgap(edict_t *self, cv_state_t *s)
{
	bot_input_t *bi = &self->bot.bi;
	if (bi->speed <= 0 || VectorEmpty(bi->dir) || self->bot.see_enemies)
		return;
	vec3_t dir = { bi->dir[0], bi->dir[1], 0 }, p;
	if (VectorNormalize(dir) < 0.1f)
		return;
	VectorMA(self->s.origin, 0.3f * (bi->speed < 320.f ? bi->speed : 320.f), dir, p);
	qboolean seen = false;
	for (int k = 0; k < s->rp_n && !seen; k++)
		seen = cv_seen_at(s->rp_eyes[k], p);
	if (!BOTLIB_SteadyPost(self, seen))	// bot_steady 8
		return;
	s->st_rp_veto++;
	for (int k = 0; k < s->trail_count && k < 8; k++)
	{
		float *q = cv_trail_at(s, k);
		qboolean hid = true;
		for (int e = 0; e < s->rp_n && hid; e++)
			hid = !cv_seen_at(s->rp_eyes[e], q);
		if (hid && q[2] - self->s.origin[2] <= 20.f && VectorDistance(q, self->s.origin) > 24.f && cv_walk_ok(self, self->s.origin, q) && cv_steer(self, s, q))
			return;
	}
	if (BOTLIB_CoverBits() & CV_HOLDMOVE)
		return;		// bit 1024: no wait in place; the arbiter's move stands
	bi->speed = 0;
	VectorClear(bi->dir);
}

void BOTLIB_CoverPost(edict_t *self)
{
	cv_state_t *s;
	if (BOTLIB_CoverBits() && cv_holdgap_on(self) && (s = cv_of(self)) && s->mode == CM_NONE && s->rp_n && level.framenum < s->rp_until &&
		IS_ALIVE(self) && cv_ground_ok(self))
	{
		cv_holdgap(self, s);
		return;
	}
	if (!BOTLIB_CoverBits() || !(s = cv_of(self)) || s->mode != CM_DWELL || !IS_ALIVE(self) || !cv_ground_ok(self) || !s->dw_n)
		return;
	bot_input_t *bi = &self->bot.bi;
	if (bi->speed <= 0 || VectorEmpty(bi->dir))
		return;
	vec3_t dir = { bi->dir[0], bi->dir[1], 0 }, p;
	if (VectorNormalize(dir) < 0.1f)
		return;
	VectorMA(self->s.origin, 0.3f * (bi->speed < 320.f ? bi->speed : 320.f), dir, p);
	qboolean seen = false;
	for (int k = 0; k < s->dw_n && !seen; k++)
		seen = cv_seen_at(s->dw_eyes[k], p);
	if (!BOTLIB_SteadyPost(self, seen))	// bot_steady 8
		return;
	s->st_veto++;
	for (int k = (s->goal_idx >= 0 ? s->goal_idx + 1 : 0); k < s->trail_count && k < (s->goal_idx >= 0 ? s->goal_idx : 0) + 8; k++)
	{
		float *q = cv_trail_at(s, k);
		qboolean hid = true;
		for (int e = 0; e < s->dw_n && hid; e++)
			hid = !cv_seen_at(s->dw_eyes[e], q);
		if (hid && q[2] - self->s.origin[2] <= 20.f && VectorDistance(q, self->s.origin) > 24.f && cv_walk_ok(self, self->s.origin, q) && cv_steer(self, s, q))
			return;
	}
	if (s->reason == CR_RELOAD || s->reason == CR_BANDAGE)
	{
		// people reload on the move (median 241 u/s) and bandage at 172: along the cover, else the arbiter's move stands
		if (cv_shift(self, s, true) && cv_steer(self, s, s->shift_goal))
			return;
		return;
	}
	bi->speed = 0;
	VectorClear(bi->dir);
}

// BOTLIB_ReloadAllowed's last word: a reload that would start in an enemy's line waits while the bot gets out of it (empty gun
// 1 s, a top-up 2 s, at once without cover). True = not yet.
qboolean BOTLIB_CoverReloadHold(edict_t *self, int rounds)
{
	cv_state_t *s;
	if (!(BOTLIB_CoverBits() & CV_RELOAD) || !(s = cv_of(self)) || !IS_ALIVE(self) || self->client->weaponstate == WEAPON_RELOADING)
		return false;
	const int now = level.framenum;
	cv_check(self, s);
	if (s->defer_kind != CR_RELOAD)
		s->defer_start = 0;
	if (!s->line_n)
	{
		if (s->defer_start)
			s->st_rl_hidden++;
		s->defer_start = 0;
		return false;
	}
	if (!s->defer_start)
	{
		// bot_pers 16: a player who reloads in the line more than the band lets the hold go at their own excess
		if (BOTLIB_PersBits() && BOTLIB_PersLetInLine(self, 0))
			return false;
		s->defer_kind = CR_RELOAD;
		s->defer_start = now;
		s->st_rl_hold++;
	}
	const float lim = (rounds <= 0 ? 1.0f : 2.0f) * (BOTLIB_PersBits() ? BOTLIB_PersHoldScale(self, 0) : 1.f);
	if (now - s->defer_start > (int)(lim * HZ) || (s->mode == CM_NONE && now < s->nocover_until))
	{
		s->st_rl_released++;
		s->defer_start = 0;
		return false;
	}
	s->want_reason = CR_RELOAD;
	s->want_until = now + 2;
	return true;
}

// BOTLIB_Healing: a bandage that would start in an enemy's line waits (2.5 s at most) while the bot gets out of it; never at
// under 7 hp or when the bleeding left would take it within 6 hp of dying. True = not yet.
qboolean BOTLIB_CoverBandageHold(edict_t *self)
{
	cv_state_t *s;
	if (!(BOTLIB_CoverBits() & CV_BANDAGE) || !(s = cv_of(self)) || !IS_ALIVE(self))
		return false;
	gclient_t *cl = self->client;
	const int bleed_left = (cl->bleeding + cl->bleed_remain + BLEED_TIME - 1) / BLEED_TIME;
	if (self->health < 7 || self->health <= bleed_left + 6)
		return false;
	const int now = level.framenum;
	cv_check(self, s);
	if (s->defer_kind != CR_BANDAGE)
		s->defer_start = 0;
	if (!s->line_n)
	{
		s->defer_start = 0;
		return false;
	}
	if (!s->defer_start)
	{
		if (BOTLIB_PersBits() && BOTLIB_PersLetInLine(self, 1))	// bot_pers 32: as reloads
			return false;
		s->defer_kind = CR_BANDAGE;
		s->defer_start = now;
		s->st_bd_hold++;
	}
	if (now - s->defer_start > (int)(2.5f * (BOTLIB_PersBits() ? BOTLIB_PersHoldScale(self, 1) : 1.f) * HZ) || (s->mode == CM_NONE && now < s->nocover_until))
	{
		s->st_bd_released++;
		s->defer_start = 0;
		return false;
	}
	s->want_reason = CR_BANDAGE;
	s->want_until = now + 2;
	return true;
}

static void BOTLIB_CoverStats(void)
{
	const int bits = BOTLIB_CoverBits();
	if (!bits)
		return;
	cv_state_t t;
	memset(&t, 0, sizeof(t));
	for (int k = 1; k <= MAX_CLIENTS; k++)
	{
		const cv_state_t *s = &cv[k];
		t.st_leave += s->st_leave; t.st_break += s->st_break; t.st_reload_go += s->st_reload_go; t.st_bandage_go += s->st_bandage_go;
		t.st_trail += s->st_trail; t.st_side += s->st_side; t.st_nocover += s->st_nocover; t.st_unsafe += s->st_unsafe;
		t.st_timeout += s->st_timeout; t.st_hidden += s->st_hidden; t.st_rl_hold += s->st_rl_hold; t.st_rl_hidden += s->st_rl_hidden;
		t.st_rl_released += s->st_rl_released; t.st_bd_hold += s->st_bd_hold; t.st_bd_released += s->st_bd_released;
		t.st_unheld += s->st_unheld; t.st_unwalked += s->st_unwalked; t.st_veto += s->st_veto; t.st_limited += s->st_limited; t.st_node += s->st_node; t.st_shifts += s->st_shifts; t.st_pressed += s->st_pressed; t.st_early += s->st_early; t.st_rp += s->st_rp; t.st_rp_veto += s->st_rp_veto;
		for (int p = 0; p < 3; p++)
			t.st_pat[p] += s->st_pat[p];
		t.st_exp_sum += s->st_exp_sum; t.st_dist_sum += s->st_dist_sum; t.st_dwell_sum += s->st_dwell_sum;
	}
	const int moves = t.st_trail + t.st_side + t.st_node;
	gi.dprintf("BOTCOVER bits %d: moves %d (leave %d break %d reload %d bandage %d; trail %d side %d node %d) hidden %d timeouts %d unsafe %d "
		"no-cover %d limited %d; mean exposed at the move %.2fs, cover %.0fu, dwell %.2fs; re-peek same %d wide %d late %d, side steps %d, dwell vetoes %d, pressed %d, early re-peeks %d; "
		"reload holds %d (then hidden %d, released %d) bandage holds %d (released %d); in fights: holds lifted %d walks lifted %d\n",
		bits, moves, t.st_leave, t.st_break, t.st_reload_go, t.st_bandage_go, t.st_trail, t.st_side, t.st_node, t.st_hidden, t.st_timeout, t.st_unsafe,
		t.st_nocover, t.st_limited, moves ? t.st_exp_sum / moves : 0.f, moves ? t.st_dist_sum / moves : 0.f,
		t.st_hidden ? t.st_dwell_sum / t.st_hidden : 0.f, t.st_pat[0], t.st_pat[1], t.st_pat[2], t.st_shifts, t.st_veto, t.st_pressed, t.st_early,
		t.st_rl_hold, t.st_rl_hidden, t.st_rl_released, t.st_bd_hold, t.st_bd_released, t.st_unheld, t.st_unwalked);
	if (bits & CV_HOLDGAP)
		gi.dprintf("BOTCOVER hold after a loss (256): holds %d, frames vetoed %d\n", t.st_rp, t.st_rp_veto);
}
