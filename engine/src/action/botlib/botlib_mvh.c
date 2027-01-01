// botlib_mvh.c -- bot_mvh (bits, default 0 = off): movement habits where V79's bots sit off people (v82osc; the
// designs are v79map's section 10). Measured on V75/V79 against people's 10 Hz frames:
//  1 = slow-ground path oscillation: out of view under 150 u/s bots reverse their heading 81 times a minute, people 41; most of it
//      is the route runner turning back for a node it ran past. A plain node that lies behind the bot (the move to it would turn
//      the velocity by bot_mvh_rev deg or more) within bot_mvh_behind u counts as reached, and the route goes on to the next one.
//  2 = fight legs in a world-fixed direction: a sideways dodge leg takes its lateral vector at the leg's start (across the enemy
//      bearing then) and holds it, so the view's swings do not end the leg (bots' measured legs 2.75 samples, people 3.12)
//  4 = still crouch (with bot_hab 16): out of view, speed under bot_mvh_still counts as still for the draw, and a crouched spell
//      carries its crouch bot_mvh_carry s (0.75-1.25 of it) into the next move, as people crouch-walk out of a hold
//  8 = air lean: on a strafe-jump chain's airborne samples at bot_mvh_lean_sp u/s+, with nothing seen for 1.5 s and the look target
//      not from a threat source (damage, last seen, heard, intel, suppression, team call), the yaw target leans bot_mvh_lean of
//      the way toward the velocity when it is more than 60 deg off it (bots 57 deg off in fast air, people 31)
// 32 = route turnaround hold: the model re-routes every bot about once a second, and a new target behind the bot turns it round;
//      most slow-ground reversals follow such a rebuild (v82osc smokes: 36% within 1 s, a quarter of them within 1 s of the bot's
//      previous reversal). Out of view, on the ground and moving, a rebuilt route whose first two nodes lie behind the bot is
//      refused (the old route kept) for bot_mvh_hold s after the bot's last turnaround
// 128 = (v84pair) a threat cue ends bit 4's carried crouch (BOTLIB_MvhCarryDrop)
// 64 = steady outnumbered residual: bot_outnumbered 8 cuts the part of the move that closes on the nearest known enemy and
//      renormalizes the rest to full speed; with the route near that bearing the residual flips side from one frame to the next.
//      On a full V79 block (bot_tele_own 2) this guard owns 21% of the slow out-of-view reversals (193 a minute on its samples,
//      69 on the rest). Out of view, a residual that turns 120 deg+ from the last one within 1 s keeps the last one if it still
//      does not close and is safe
// 16 = diagnostics for local smokes: a console line per slow-ground heading reversal out of view, with its context
// bot_tele_own 2 (telemetry only): the guard stage's mmod owner names the function that changed the move
#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

static cvar_t *bot_mvh_hold, *bot_mvh, *bot_mvh_behind, *bot_mvh_rev, *bot_mvh_legmax, *bot_mvh_still, *bot_mvh_carry, *bot_mvh_lean, *bot_mvh_lean_sp;
static struct
{
	int leg_dodge, leg_frame, leg_start;	// bit 2: the held leg
	vec3_t leg_dir;
} mv_s[MAX_CLIENTS + 1];
SEAT_STATE(mv_s, 0)
static unsigned long mv_n[11], mv_why[12];	// mv_why: bit 1's failed tests (bit 16 prints them)	// behind-reached, legs held, leg samples, carry samples, lean samples, lean deg sum
static int mv_next;

int BOTLIB_MvhBits(void)
{
	if (!bot_mvh)
	{
		bot_mvh = gi.cvar("bot_mvh", "0", 0);
		bot_mvh_behind = gi.cvar("bot_mvh_behind", "48", 0);
		bot_mvh_rev = gi.cvar("bot_mvh_rev", "120", 0);
		bot_mvh_legmax = gi.cvar("bot_mvh_legmax", "0.8", 0);
		bot_mvh_still = gi.cvar("bot_mvh_still", "80", 0);
		bot_mvh_carry = gi.cvar("bot_mvh_carry", "0.4", 0);
		bot_mvh_lean = gi.cvar("bot_mvh_lean", "0.3", 0);
		bot_mvh_lean_sp = gi.cvar("bot_mvh_lean_sp", "300", 0);
		bot_mvh_hold = gi.cvar("bot_mvh_hold", "1.5", 0);
	}
	return (int)bot_mvh->value;
}

float BOTLIB_MvhStillSpeed(void)
{
	return (BOTLIB_MvhBits() & 4) ? bot_mvh_still->value : 40.f;
}

float BOTLIB_MvhCarrySeconds(void)
{
	return (BOTLIB_MvhBits() & 4) ? bot_mvh_carry->value * (0.75f + 0.5f * random()) : 0.f;
}

static void mv_stats(void);

void BOTLIB_MvhCarryCount(void)
{
	mv_stats();
	mv_n[3]++;
}

// bit 128 (v84pair): the carried crouch ends at a threat cue: the view on a threat source (damage, last seen, heard, intel,
// suppression, team call), an enemy seen in the last 2 s or heard in the last 1.5 s. Every bit-4 line cost kills (v82osc,
// -0.06..-0.10 a minute): the carry walked bots crouched into first contact
qboolean BOTLIB_MvhCarryDrop(edict_t *self)
{
	if (!(BOTLIB_MvhBits() & 128))
		return false;
	const bot_aim_state_t *a = &self->bot.aim;
	const qboolean cue = BOTLIB_AIM_ThreatView(self) || (a->last_seen_frame && level.framenum - a->last_seen_frame < 2 * HZ) ||
		(a->heard_frame && level.framenum - a->heard_frame < (int)(1.5f * HZ));
	if (cue)
		mv_n[10]++;
	return cue;
}

static int mv_idx(const edict_t *self)
{
	const int i = (int)(self - g_edicts);
	return i > 0 && i <= MAX_CLIENTS ? i : 0;
}

static void mv_stats(void)
{
	if (level.framenum < mv_next)
		return;
	if (mv_next && (mv_n[0] || mv_n[1] || mv_n[3] || mv_n[4] || mv_n[6] || mv_n[8] || mv_n[10] || mv_why[0]))
		gi.dprintf("MVH behind %lu | legs held %lu samples %lu | carry %lu dropped %lu | lean %lu mean %.1f | turnarounds %lu refused %lu | outn moves %lu held %lu\n",
			mv_n[0], mv_n[1], mv_n[2], mv_n[3], mv_n[10], mv_n[4], mv_n[4] ? mv_n[5] / (double)mv_n[4] : 0.0, mv_n[6], mv_n[7], mv_n[8], mv_n[9]);
	if (mv_next && (BOTLIB_MvhBits() & 16))
		gi.dprintf("MVHW slow %lu idx %lu goal/plain %lu far %lu angle %lu after-behind %lu walk %lu ok %lu\n", mv_why[0], mv_why[1],
			mv_why[2], mv_why[3], mv_why[4], mv_why[5], mv_why[6], mv_why[7]);
	memset(mv_why, 0, sizeof(mv_why));
	memset(mv_n, 0, sizeof(mv_n));
	mv_next = level.framenum + 60 * HZ;
}

static qboolean mv_plain(int a, int c)
{
	if (a < 0 || c < 0 || a >= numnodes || c >= numnodes || nodes[c].type != NODE_MOVE)
		return false;
	for (int l = 0; l < nodes[a].num_links; l++)
		if (nodes[a].links[l].targetNode == c)
			return nodes[a].links[l].targetNodeType == NODE_MOVE;
	return false;
}

// bit 1: after FollowPath's touch test. True = the node behind counted as reached. The list's index convention differs between
// FollowPath (next_node = node_list[node_list_current]) and a fresh route (node_list_current 0, next_node = node_list[1]).
qboolean BOTLIB_MvhBehind(edict_t *self)
{
	if (!(BOTLIB_MvhBits() & 1))
		return false;
	bot_t *b = &self->bot;
	if (b->see_enemies || !self->groundentity || b->touching_ladder || self->waterlevel > 0 || b->node_poi_holding || b->state != BOT_MOVE_STATE_MOVE)
		return false;
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	if (sp >= 150.f || sp < 20.f)
		return false;
	mv_stats();
	mv_why[0]++;
	const int n = b->node_list_count;
	int k = b->node_list_current;
	if (n > MAX_NODELIST || k < 0 || k >= n)
		return false;
	if (b->node_list[k] != b->next_node && k + 1 < n && b->node_list[k + 1] == b->next_node)
		k++;
	if (k < 1 || k + 1 >= n || b->node_list[k] != b->next_node || b->node_list[k - 1] != b->current_node)
	{
		mv_why[1]++;
		return false;
	}
	const int cur = b->current_node, nx = b->next_node, after = b->node_list[k + 1];
	if (nx == b->goal_node || after == INVALID || !mv_plain(cur, nx) || !mv_plain(nx, after))
	{
		mv_why[2]++;
		return false;
	}
	const float *o = self->s.origin, *q = nodes[nx].origin, *r = nodes[after].origin;
	const float dx = q[0] - o[0], dy = q[1] - o[1], d = sqrtf(dx * dx + dy * dy);
	if (d > bot_mvh_behind->value || fabsf(q[2] - o[2]) > 32.f || d < 1.f)
	{
		mv_why[3]++;
		return false;
	}
	const float c = (dx * self->velocity[0] + dy * self->velocity[1]) / (d * sp);
	if (c > cosf(DEG2RAD(bot_mvh_rev->value)))
	{
		mv_why[4]++;
		return false;
	}
	// the node after it must not be behind as well: then the route itself turns round, and that turn is the route's
	const float ax = r[0] - o[0], ay = r[1] - o[1], ad = sqrtf(ax * ax + ay * ay);
	if (ad < 1.f || (ax * self->velocity[0] + ay * self->velocity[1]) / (ad * sp) < 0.f || fabsf(r[2] - o[2]) > 48.f)
	{
		mv_why[5]++;
		return false;
	}
	vec3_t dir = { ax, ay, 0 };
	if (!BOTLIB_StringPullWalkable(self, o, r) || !BOTLIB_PredictStrafeSafe(self, dir, 0.4f))
	{
		mv_why[6]++;
		return false;
	}
	mv_why[7]++;
	mv_n[0]++;
	b->prev_node = cur;
	b->current_node = nx;
	b->next_node = after;
	b->node_list_current = k + 1;
	b->node_travel_time = 0;
	return true;
}

// bit 1, after the arbiter: a route rebuilt this frame can start at a node behind the bot, and the move already points at it.
// If that node counts as reached, the move turns to the next one.
void BOTLIB_MvhBehindLate(edict_t *self)
{
	if (!(BOTLIB_MvhBits() & 1))
		return;
	bot_t *b = &self->bot;
	const int nx = b->next_node;
	if (nx < 0 || nx >= numnodes || VectorEmpty(b->bi.dir) || b->bi.speed <= 0)
		return;
	vec3_t to = { nodes[nx].origin[0] - self->s.origin[0], nodes[nx].origin[1] - self->s.origin[1], 0 }, d = { b->bi.dir[0], b->bi.dir[1], 0 };
	if (VectorNormalize(to) < 1.f || VectorNormalize(d) < 0.01f || DotProduct(to, d) < 0.8f)
		return;	// the move is not the route runner's run at that node
	if (!BOTLIB_MvhBehind(self))
		return;
	vec3_t nd = { nodes[b->next_node].origin[0] - self->s.origin[0], nodes[b->next_node].origin[1] - self->s.origin[1], 0 };
	if (VectorNormalize(nd) < 1.f)
		return;
	b->bi.dir[0] = nd[0];
	b->bi.dir[1] = nd[1];
	b->bi.dir[2] = 0;
}

// bit 32: around the model's re-route (intent_route_model). Before: keep the route; after: a turnaround inside the hold is undone.
static struct
{
	int goal, cur, nxt, prev, cnt, at, state, tele_goal, travel, f_turn;
	int list[MAX_NODELIST];
	qboolean saved;
} rh_s[MAX_CLIENTS + 1];
SEAT_STATE(rh_s, 0)

static qboolean rh_behind(edict_t *self, int node, float sp)
{
	if (node < 0 || node >= numnodes)
		return false;
	const float dx = nodes[node].origin[0] - self->s.origin[0], dy = nodes[node].origin[1] - self->s.origin[1], d = sqrtf(dx * dx + dy * dy);
	return d >= 1.f && (dx * self->velocity[0] + dy * self->velocity[1]) / (d * sp) < -0.5f;
}

void BOTLIB_MvhRouteHold(edict_t *self, qboolean after)
{
	const int i = mv_idx(self);
	if (!(BOTLIB_MvhBits() & 32) || !i)
		return;
	bot_t *b = &self->bot;
	if (!after)
	{
		rh_s[i].saved = b->state == BOT_MOVE_STATE_MOVE && b->node_list_count > 0 && b->node_list_count < MAX_NODELIST;
		if (!rh_s[i].saved)
			return;
		rh_s[i].goal = b->goal_node;
		rh_s[i].cur = b->current_node;
		rh_s[i].nxt = b->next_node;
		rh_s[i].prev = b->prev_node;
		rh_s[i].cnt = b->node_list_count;
		rh_s[i].at = b->node_list_current;
		rh_s[i].state = b->state;
		rh_s[i].tele_goal = b->tele_goal;
		rh_s[i].travel = b->node_travel_time;
		memcpy(rh_s[i].list, b->node_list, (b->node_list_count + 1 < MAX_NODELIST ? b->node_list_count + 1 : MAX_NODELIST) * sizeof(int));
		return;
	}
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	if (b->see_enemies || !self->groundentity || self->waterlevel > 0 || sp < 50.f || b->goal_node == rh_s[i].goal || b->state != BOT_MOVE_STATE_MOVE)
		return;
	// the new route turns the bot round: its next node and the one after lie behind
	int k = b->node_list_current;
	if (k >= 0 && k < b->node_list_count && b->node_list[k] != b->next_node && k + 1 < b->node_list_count && b->node_list[k + 1] == b->next_node)
		k++;
	const int after_n = k + 1 < b->node_list_count ? b->node_list[k + 1] : INVALID;
	if (!rh_behind(self, b->next_node, sp) || (after_n != INVALID && !rh_behind(self, after_n, sp)))
		return;
	mv_stats();
	if (!rh_s[i].saved || !rh_s[i].f_turn || level.framenum - rh_s[i].f_turn > (int)(bot_mvh_hold->value * HZ) || level.framenum < rh_s[i].f_turn)
	{
		rh_s[i].f_turn = level.framenum;
		mv_n[6]++;
		return;
	}
	// inside the hold: the old route stands
	mv_n[7]++;
	b->goal_node = rh_s[i].goal;
	b->current_node = rh_s[i].cur;
	b->next_node = rh_s[i].nxt;
	b->prev_node = rh_s[i].prev;
	b->node_list_count = rh_s[i].cnt;
	b->node_list_current = rh_s[i].at;
	b->state = rh_s[i].state;
	b->tele_goal = rh_s[i].tele_goal;
	b->node_travel_time = rh_s[i].travel;
	memcpy(b->node_list, rh_s[i].list, (rh_s[i].cnt + 1 < MAX_NODELIST ? rh_s[i].cnt + 1 : MAX_NODELIST) * sizeof(int));
	while (!SLLempty(&self->pathList))
		SLLpop_front(&self->pathList);
	for (int j = rh_s[i].at > 0 ? rh_s[i].at : 0; j < rh_s[i].cnt; j++)
		if (rh_s[i].list[j] != INVALID)
			SLLpush_back(&self->pathList, rh_s[i].list[j]);
}

// bit 64: the outnumbered filter's move (dir, after its cut; to = the unit bearing to the nearest known enemy)
// bot_mvh64_b: team 2's bit 64 for the head-to-head form (0 or 1; -1 = as bot_mvh)
static struct { vec3_t dir; int frame; } on_s[MAX_CLIENTS + 1];
SEAT_STATE(on_s, 0)
static qboolean mv_outn_on(edict_t *self)
{
	static cvar_t *b;
	if (!b)
		b = gi.cvar("bot_mvh64_b", "-1", 0);
	return b->value >= 0.f && self->client && self->client->resp.team == TEAM2 ? b->value > 0.f : (BOTLIB_MvhBits() & 64) != 0;
}
void BOTLIB_MvhOutnSteady(edict_t *self, float *dir, const float *to)
{
	const int i = mv_idx(self);
	if (!mv_outn_on(self) || !i || self->bot.see_enemies)
		return;
	mv_stats();
	mv_n[8]++;
	vec3_t d = { dir[0], dir[1], 0 };
	if (VectorNormalize(d) < 0.01f)
		return;
	if (on_s[i].frame && level.framenum - on_s[i].frame <= HZ && level.framenum > on_s[i].frame && DotProduct(d, on_s[i].dir) < -0.5f &&
		on_s[i].dir[0] * to[0] + on_s[i].dir[1] * to[1] <= 0.1f && BOTLIB_PredictStrafeSafe(self, on_s[i].dir, 0.3f))
	{
		const float len = sqrtf(dir[0] * dir[0] + dir[1] * dir[1]);
		dir[0] = on_s[i].dir[0] * len;
		dir[1] = on_s[i].dir[1] * len;
		mv_n[9]++;
		on_s[i].frame = level.framenum;
		return;
	}
	VectorCopy(d, on_s[i].dir);
	on_s[i].frame = level.framenum;
}

// bit 2: a sideways dodge's direction (dir: the view-relative one in, the held world one out)
void BOTLIB_MvhLegDir(edict_t *self, qboolean side, vec3_t dir)
{
	const int i = mv_idx(self);
	if (!(BOTLIB_MvhBits() & 2) || !i || !side || !self->enemy)
	{
		if (i)
			mv_s[i].leg_frame = 0;
		return;
	}
	const int dg = DotProduct(dir, mv_s[i].leg_dir) > 0.f ? 1 : -1;	// the side as asked, against the held vector
	const int mx = (int)(bot_mvh_legmax->value * HZ);
	if (mv_s[i].leg_frame && level.framenum - mv_s[i].leg_frame <= 1 && level.framenum - mv_s[i].leg_start <= mx && dg > 0)
	{
		VectorCopy(mv_s[i].leg_dir, dir);
		mv_s[i].leg_frame = level.framenum;
		mv_n[2]++;
		return;
	}
	vec3_t bear = { self->enemy->s.origin[0] - self->s.origin[0], self->enemy->s.origin[1] - self->s.origin[1], 0 };
	if (VectorNormalize(bear) < 1.f)
		return;
	vec3_t lat = { bear[1], -bear[0], 0 };	// right of a view on the bearing
	if (DotProduct(lat, dir) < 0.f)
		VectorNegate(lat, lat);
	VectorCopy(lat, mv_s[i].leg_dir);
	VectorCopy(lat, dir);
	mv_s[i].leg_start = mv_s[i].leg_frame = level.framenum;
	mv_stats();
	mv_n[1]++;
	mv_n[2]++;
}

// bit 2: DodgeExec flipped a blocked side: hold the flipped vector
void BOTLIB_MvhLegFlip(edict_t *self, const vec3_t dir)
{
	const int i = mv_idx(self);
	if (i && mv_s[i].leg_frame == level.framenum)
		VectorCopy(dir, mv_s[i].leg_dir);
}

// bit 8: the HL filter's yaw target out of view (true = *yaw changed)
qboolean BOTLIB_MvhAirLean(edict_t *self, float *yaw, int src_threat)
{
	if (!(BOTLIB_MvhBits() & 8) || self->bot.see_enemies || self->groundentity || src_threat || !BOTLIB_StrafeJumpActive(self))
		return false;
	const bot_aim_state_t *a = &self->bot.aim;
	if (a->last_seen_frame > 0 && level.framenum - a->last_seen_frame < (int)(1.5f * HZ))
		return false;
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	if (sp < bot_mvh_lean_sp->value)
		return false;
	const float head = RAD2DEG(atan2f(self->velocity[1], self->velocity[0]));
	const float off = anglemod(*yaw - head + 180.f) - 180.f;
	if (fabsf(off) <= 60.f)
		return false;
	const float k = Q_clipf(bot_mvh_lean->value, 0.f, 1.f), lean = off * k;
	*yaw = anglemod(*yaw - lean);
	mv_stats();
	mv_n[4]++;
	mv_n[5] += (unsigned long)(fabsf(lean) + 0.5f);
	return true;
}

// bit 16: diagnostics (smokes only). A reversal: the velocity heading turns 120 deg+ over 0.1 s, both ends moving 50+ u/s, on the
// ground, out of view, the earlier end under 150 u/s
static struct { vec3_t v[16]; int goal, n0, cnt, nxt, f_goal, f_list, f_nxt, g1, g2, f_rev, f_lastrev; } dg_s[MAX_CLIENTS + 1];
SEAT_STATE(dg_s, 0)
void BOTLIB_MvhDiag(edict_t *self)
{
	if (!(BOTLIB_MvhBits() & 16))
		return;
	const int i = mv_idx(self);
	if (!i)
		return;
	bot_t *b = &self->bot;
	const int lag = HZ / 10 > 0 ? (HZ / 10 < 16 ? HZ / 10 : 15) : 1, f = level.framenum;
	if (b->goal_node != dg_s[i].goal)
	{
		dg_s[i].g2 = dg_s[i].g1;
		dg_s[i].g1 = dg_s[i].goal;
		dg_s[i].goal = b->goal_node;
		dg_s[i].f_goal = f;
	}
	if (b->node_list_count != dg_s[i].cnt || (b->node_list_count && b->node_list[0] != dg_s[i].n0))
	{
		dg_s[i].cnt = b->node_list_count;
		dg_s[i].n0 = b->node_list_count ? b->node_list[0] : -1;
		dg_s[i].f_list = f;
	}
	if (b->next_node != dg_s[i].nxt) { dg_s[i].nxt = b->next_node; dg_s[i].f_nxt = f; }
	float *pv = dg_s[i].v[(f - lag) & 15];
	const float s0 = sqrtf(pv[0] * pv[0] + pv[1] * pv[1]), s1 = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	vec3_t v0;
	VectorCopy(pv, v0);
	VectorCopy(self->velocity, dg_s[i].v[f & 15]);
	if (!self->groundentity || b->see_enemies || s0 < 50.f || s1 < 50.f || s0 >= 150.f || self->waterlevel > 0)
		return;
	const float c = (v0[0] * self->velocity[0] + v0[1] * self->velocity[1]) / (s0 * s1);
	if (c > -0.5f)
		return;
	if (f - dg_s[i].f_rev <= lag)
	{
		dg_s[i].f_rev = f;	// the same reversal, still turning
		return;
	}
	dg_s[i].f_lastrev = dg_s[i].f_rev;
	dg_s[i].f_rev = f;
	float nd = -1.f, na = 0.f, cd = -1.f, ca = 0.f;
	if (b->next_node >= 0 && b->next_node < numnodes)
	{
		const float dx = nodes[b->next_node].origin[0] - self->s.origin[0], dy = nodes[b->next_node].origin[1] - self->s.origin[1];
		nd = sqrtf(dx * dx + dy * dy);
		na = nd > 1.f ? RAD2DEG(acosf(Q_clipf((dx * v0[0] + dy * v0[1]) / (nd * s0), -1.f, 1.f))) : 0.f;
	}
	if (b->current_node >= 0 && b->current_node < numnodes)
	{
		const float dx = nodes[b->current_node].origin[0] - self->s.origin[0], dy = nodes[b->current_node].origin[1] - self->s.origin[1];
		cd = sqrtf(dx * dx + dy * dy);
		ca = cd > 1.f ? RAD2DEG(acosf(Q_clipf((dx * v0[0] + dy * v0[1]) / (cd * s0), -1.f, 1.f))) : 0.f;
	}
	gi.dprintf("MVHD rev mown %s mmod %s mvtag %s mcmd %s | st %d sp %.0f>%.0f bi %.0f | next d %.0f a %.0f t %d | cur d %.0f a %.0f | "
		"since goal %d list %d next %d | idx %d/%d wander %d stuck %d | gsrc %d back %d prevrev %d hz %d\n",
		TELE_OwnLast(self, TOWN_MOWN), TELE_OwnLast(self, TOWN_MMOD), TELE_OwnLast(self, TOWN_MVTAG), TELE_OwnLast(self, TOWN_MCMD),
		b->state, s0, s1, b->bi.speed, nd, na, b->next_node >= 0 && b->next_node < numnodes ? nodes[b->next_node].type : -1, cd, ca,
		f - dg_s[i].f_goal, f - dg_s[i].f_list, f - dg_s[i].f_nxt, b->node_list_current, b->node_list_count, b->move_wander_time,
		b->stuck_wander_time, b->tele_goal, b->goal_node != INVALID && (b->goal_node == dg_s[i].g1 || b->goal_node == dg_s[i].g2),
		dg_s[i].f_lastrev ? f - dg_s[i].f_lastrev : -1, HZ);
}
