// botlib_stuck.c -- stuck detection and recovery.
//
// botlib set bot.stuck in a few places but nothing ever consumed it, and a bot
// in BOT_MOVE_STATE_NAV with no reachable node runs no movement code at all --
// it stands still until the round ends (observed: one bot stationary for 375 s
// in a recorded match, stalling the round). This watchdog is independent of the
// nav state machine: it samples position every few seconds and, when a live,
// non-holding, non-fighting bot hasn't moved, it drops the current path and
// forces a short random "wiggle" (CS-bot style) with rationed jumps so the bot
// gets back onto the graph. Repeated episodes escalate.
//
// Reuses the existing bot_t stuck_* fields:
//   stuck_pos          position at the last sample
//   stuck_last_negate  frame of the last sample
//   stuck_tries        consecutive no-movement samples
//   stuck_wander_time  frames of wiggle remaining
//   stuck_random_dir   wiggle direction (world space)
//   stuck_node         consecutive stuck episodes (escalation counter)

#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

#define STUCK_SAMPLE_SECONDS   3.0f   // how often to sample position
#define STUCK_MOVE_THRESHOLD   48.0f  // units; less than this per sample = not moving
#define STUCK_SAMPLES_NEEDED   2      // consecutive stuck samples before acting (6 s)
#define STUCK_WIGGLE_SECONDS   1.5f
#define STUCK_EPISODES_SUICIDE 4      // DM only: give up after this many episodes in a row

static void BOTLIB_StuckReset(bot_t *b, const vec3_t org)
{
	b->stuck_tries = 0;
	b->stuck_wander_time = 0;
	b->stuck_node = 0;
	b->stuck = false;
	b->aim.perch_fires = 0;
	VectorCopy(org, b->stuck_pos);
}

// The route itself swims to a ladder (cliff2's canyon): the path owns the swim,
// WaterEscape would haul the bot back onto the bank it just left
static qboolean BOTLIB_WaterRouteDeliberate(const bot_t *b)
{
	if (b->goal_node == INVALID || b->node_list_count <= 0) return false;
	for (int i = b->node_list_current; i < b->node_list_count && i < MAX_NODELIST; i++)
	{
		int n = b->node_list[i];
		if (n < 0 || n >= numnodes) return false;
		if (nodes[n].type == NODE_LADDER) return true;
		if (nodes[n].type != NODE_WATER) return false;
	}
	return false;
}

// ---------------------------------------------------------------------------
// bot_platescape: a grounded bot that the nav lookup has not placed on the
// graph for a second (tokyo's spawn box: no nodes, the only way out is a 32u
// high gap at floor level that needs a crouch, then a 64u drop) heads for the
// nearest node it can reach along a straight line at its own height, crouched
// if need be, over floor that never drops further than a fall-damage-free
// height and ends at the node. No line = no escape (the old behaviour runs).
// ---------------------------------------------------------------------------
#define PLATESCAPE_OFF_SEC   1.0f
#define PLATESCAPE_RANGE     768.f
#define PLATESCAPE_MAX_DROP  160.f   // below P_FallingDamage's ~187u
#define PLATESCAPE_STEP      24.f
#define PLATESCAPE_CROUCH_TOP 4.f    // PM_CheckDuck's crouched maxs
#define PLATESCAPE_MAX_SEC   8.0f

typedef struct
{
	int off_frames, until, node, cooldown, check_frame;
	float start_z, check_dist;
} platescape_t;
static platescape_t platescape_st[MAX_EDICTS];
SEAT_STATE(platescape_st, 0)
static int platescape_stat_plans, platescape_stat_reached, platescape_stat_failed;

// Straight line from org to above the node at org's height, crouched box: no
// solid in the way, floor under every step within the safe drop, no water,
// lava or slime, and the floor at the end is the node's.
static qboolean BOTLIB_PlatEscapeLine(edict_t *self, int node)
{
	const vec3_t crawl_maxs = { self->maxs[0], self->maxs[1], PLATESCAPE_CROUCH_TOP };
	vec3_t flat = { nodes[node].origin[0], nodes[node].origin[1], self->s.origin[2] };
	trace_t tr = gi.trace(self->s.origin, self->mins, crawl_maxs, flat, self, MASK_PLAYERSOLID);
	if (tr.startsolid || tr.fraction < 1.0f)
		return false;
	vec3_t d;
	VectorSubtract(flat, self->s.origin, d);
	float len = VectorNormalize(d);
	for (float s = PLATESCAPE_STEP;; s += PLATESCAPE_STEP)
	{
		if (s > len) s = len;
		vec3_t pt, down, foot;
		VectorMA(self->s.origin, s, d, pt);
		VectorCopy(pt, down);
		down[2] -= PLATESCAPE_MAX_DROP;
		tr = gi.trace(pt, self->mins, crawl_maxs, down, self, MASK_PLAYERSOLID | MASK_WATER);
		if (tr.startsolid || tr.fraction >= 1.0f || (tr.contents & (MASK_WATER | CONTENTS_LAVA | CONTENTS_SLIME)))
			return false;
		VectorCopy(tr.endpos, foot);
		foot[2] -= 23.0f;
		if (gi.pointcontents(foot) & (MASK_WATER | CONTENTS_LAVA | CONTENTS_SLIME))
			return false;
		if (s >= len)
			return fabsf(tr.endpos[2] - nodes[node].origin[2]) <= 24.f;
	}
}

// Returns true while the escape owns this frame's movement
static qboolean BOTLIB_PlatEscape(edict_t *self)
{
	bot_t *b = &self->bot;
	platescape_t *p = &platescape_st[self - g_edicts];

	if (p->until > level.framenum)
	{
		int n = p->node;
		const char *end = NULL;
		// enemies in sight don't stop it: half out of a crouch gap is the worst place to stand and fight
		if (n < 0 || n >= numnodes || !nodes[n].inuse || self->waterlevel >= 2)
			end = "aborted";
		else if (VectorDistanceXY(self->s.origin, nodes[n].origin) < 40.f && fabsf(self->s.origin[2] - nodes[n].origin[2]) < 40.f)
			end = "reached";
		else if (self->groundentity && self->s.origin[2] < p->start_z - 24.f && b->current_node != INVALID)
			end = "reached";
		else if (level.framenum >= p->check_frame)
		{
			float dist = VectorDistanceXY(self->s.origin, nodes[n].origin);
			if (dist > p->check_dist - 32.f)
				end = "no progress";
			p->check_frame = level.framenum + (int)(1.5f * HZ);
			p->check_dist = dist;
		}
		if (end)
		{
			if (end[0] == 'r') platescape_stat_reached++; else platescape_stat_failed++;
			if (bot_debug->value)
				gi.dprintf("%s PLATESCAPE %s node %d at [%.0f %.0f %.0f] cur %d\n", self->client->pers.netname, end, n,
					self->s.origin[0], self->s.origin[1], self->s.origin[2], b->current_node);
			p->until = 0;
			p->cooldown = level.framenum + (int)(2.0f * HZ);
			return false;
		}
		vec3_t dir = { nodes[n].origin[0] - self->s.origin[0], nodes[n].origin[1] - self->s.origin[1], 0 };
		VectorNormalize(dir);
		VectorCopy(dir, b->bi.dir);
		b->bi.speed = SPEED_RUN;
		b->bi.actionflags &= ~(ACTION_HOLDPOS | ACTION_JUMP);
		// crouch where the standing box is blocked just ahead and the crouched one is not
		const vec3_t stand_maxs = { self->maxs[0], self->maxs[1], 32.f }, crawl_maxs = { self->maxs[0], self->maxs[1], PLATESCAPE_CROUCH_TOP };
		vec3_t end_pt;
		VectorMA(self->s.origin, 48.f, dir, end_pt);
		qboolean low = gi.trace(self->s.origin, self->mins, stand_maxs, end_pt, self, MASK_PLAYERSOLID).fraction < 1.0f &&
			gi.trace(self->s.origin, self->mins, crawl_maxs, end_pt, self, MASK_PLAYERSOLID).fraction == 1.0f;
		vec3_t up = { self->s.origin[0], self->s.origin[1], self->s.origin[2] + 32.f - PLATESCAPE_CROUCH_TOP };
		qboolean under = self->maxs[2] <= PLATESCAPE_CROUCH_TOP && gi.trace(self->s.origin, self->mins, crawl_maxs, up, self, MASK_PLAYERSOLID).fraction < 1.0f;
		if (low || under)
			b->bi.actionflags |= ACTION_CROUCH;
		else
			b->bi.actionflags &= ~ACTION_CROUCH;
		return true;
	}

	if (b->state != BOT_MOVE_STATE_NAV || b->current_node != INVALID || !self->groundentity || self->waterlevel >= 2)
	{
		p->off_frames = 0;
		return false;
	}
	if (++p->off_frames < (int)(PLATESCAPE_OFF_SEC * HZ) || level.framenum < p->cooldown)
		return false;
	p->off_frames = 0;
	p->cooldown = level.framenum + (int)(1.0f * HZ);

	int best = INVALID;
	float bd = PLATESCAPE_RANGE;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type == NODE_WATER || nodes[i].type == NODE_LADDER || !BOTLIB_NAV_InCore(i))
			continue;
		float dz = nodes[i].origin[2] - self->s.origin[2];
		if (dz > STEPSIZE || dz < -PLATESCAPE_MAX_DROP)
			continue;
		float d = VectorDistanceXY(self->s.origin, nodes[i].origin);
		if (d >= bd || !BOTLIB_PlatEscapeLine(self, i))
			continue;
		bd = d;
		best = i;
	}
	if (best == INVALID)
		return false;
	platescape_stat_plans++;
	p->node = best;
	p->until = level.framenum + (int)(PLATESCAPE_MAX_SEC * HZ);
	p->start_z = self->s.origin[2];
	p->check_frame = level.framenum + (int)(1.5f * HZ);
	p->check_dist = bd;
	b->stuck_wander_time = 0;
	if (bot_debug->value)
		gi.dprintf("%s PLATESCAPE at [%.0f %.0f %.0f]: heading for node %d [%.0f %.0f %.0f], %.0fu (plans %d reached %d failed %d)\n", self->client->pers.netname,
			self->s.origin[0], self->s.origin[1], self->s.origin[2], best, nodes[best].origin[0], nodes[best].origin[1], nodes[best].origin[2], bd,
			platescape_stat_plans, platescape_stat_reached, platescape_stat_failed);
	return BOTLIB_PlatEscape(self);
}

// bot_stuckmoving: XY path run since the stuck sampler last restarted its window
static float sm_trail[MAX_EDICTS];
SEAT_STATE(sm_trail, 0)
static int sm_window[MAX_EDICTS];
SEAT_STATE(sm_window, 0)
static vec3_t sm_prev[MAX_EDICTS];
SEAT_STATE(sm_prev, 0)
static int sm_stat_kept;
static qboolean BOTLIB_PerchEscape(edict_t *self);

void BOTLIB_StuckWatchdog(edict_t *self)
{
	bot_t *b = &self->bot;

	if (bot_stuckmoving->value)
	{
		const int e = self - g_edicts;
		if (sm_window[e] != b->stuck_last_negate)
		{
			sm_window[e] = b->stuck_last_negate;
			sm_trail[e] = 0;
		}
		else
			sm_trail[e] += sqrtf((self->s.origin[0] - sm_prev[e][0]) * (self->s.origin[0] - sm_prev[e][0]) +
				(self->s.origin[1] - sm_prev[e][1]) * (self->s.origin[1] - sm_prev[e][1]));
		VectorCopy(self->s.origin, sm_prev[e]);
	}

	if (!IS_ALIVE(self))
	{
		if (bot_platescape->value)
			platescape_st[self - g_edicts].until = platescape_st[self - g_edicts].off_frames = 0;
		BOTLIB_StuckReset(b, self->s.origin);
		b->stuck_last_negate = level.framenum;
		return;
	}

	// River give-up: a bot submerged for a long time is not going to get out on
	// its own (cliff2's river has no exits it can path to). Swimming keeps it
	// "moving", so the stuck sampler never fires -- use time in water instead.
	if (self->waterlevel >= 2 && self->groundentity == NULL)
	{
		b->aim.water_frames++;
		if (b->aim.water_frames > (int)(25 * HZ) && !training->value)
		{
			if (bot_debug->value)
				gi.dprintf("%s gave up in the water after %ds, respawning\n", self->client->pers.netname, b->aim.water_frames / HZ);
			b->aim.water_frames = 0;
			killPlayer(self, true);
			BOTLIB_StuckReset(b, self->s.origin);
			return;
		}
		// WaterEscape owns the swim while it has a bank point; the wiggle swim is
		// only for when it found none
		if (b->stuck_wander_time <= 0 && b->aim.water_frames > (int)(0.5f * HZ) && !b->aim.water_exit_valid && !b->aim.water_blind && !BOTLIB_WaterRouteDeliberate(b))
		{
			int best = INVALID; float bd = 1e30f;
			for (int i = 0; i < numnodes; i++)
			{
				if (!nodes[i].inuse || nodes[i].type == NODE_WATER) continue;
				float d = VectorDistance(self->s.origin, nodes[i].origin);
				if (d < bd) { bd = d; best = i; }
			}
			if (best != INVALID)
			{
				VectorSubtract(nodes[best].origin, self->s.origin, b->stuck_random_dir);
				b->stuck_random_dir[2] = 0;
				VectorNormalize(b->stuck_random_dir);
				b->stuck_random_dir[2] = 0.7f;
				b->stuck_wander_time = (int)(3 * HZ);
			}
		}
	}
	else
		b->aim.water_frames = 0;

	// Don't count time when nobody is supposed to move
	if (teamplay->value && (team_round_going == false || lights_camera_action > 0))
	{
		VectorCopy(self->s.origin, b->stuck_pos);
		b->stuck_last_negate = level.framenum;
		b->stuck_tries = 0;
		return;
	}

	int sense = (int)bot_fightsense->value;
	if (((sense & 4) && b->aim.sense_ladder_deferred) || ((sense & 2) && b->aim.sense_bandage_now) ||
		((sense & b->aim.sense_cover_reason) && b->aim.cover_arrived) ||
		(b->aim.sense_cover_reason == FS_OUTNUM && b->aim.cover_arrived) ||
		(b->aim.outn_noadv && level.framenum - b->aim.outn_noadv < 2))
	{
		BOTLIB_StuckReset(b, self->s.origin);
		b->stuck_last_negate = level.framenum;
		return;
	}
	if (bot_platescape->value && BOTLIB_PlatEscape(self))
		return;

	// Active wiggle: override whatever the nav code wanted this frame
	if (b->stuck_wander_time > 0)
	{
		b->stuck_wander_time--;
		if (self->waterlevel >= 2 && (b->aim.water_exit_valid || b->aim.water_blind || BOTLIB_WaterUnpinOn(self)))
			return; // WaterEscape is steering toward a bank (bot_water 1: or out from under an overhang)
		if (self->groundentity && self->waterlevel < 2 && !BOTLIB_MoveSafe(self, b->stuck_random_dir, 0.25f))
		{
			// the wiggle would walk into water or off a drop: stand still instead
			b->stuck_wander_time = 0;
			b->bi.speed = 0;
			VectorClear(b->bi.dir);
			return;
		}
		VectorCopy(b->stuck_random_dir, b->bi.dir);
		b->bi.speed = SPEED_RUN;
		b->bi.actionflags &= ~(ACTION_HOLDPOS | ACTION_CROUCH);
		if (self->waterlevel >= 2)
			b->bi.actionflags |= ACTION_JUMP; // waterjump onto a bank
		else if ((b->stuck_wander_time % (int)(0.6f * HZ)) == 0 && self->groundentity)
			b->bi.actionflags |= ACTION_JUMP;
		return;
	}

	// Fast recovery ladder for "pushing but not moving" -- a player bumping a
	// lip or a rail hops or sidesteps within a second; don't wait 3-6 s.
	{
		qboolean pushing = (b->bi.speed >= 200.f && !VectorEmpty(b->bi.dir) && self->groundentity && self->waterlevel < 2);
		float vxy = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
		// bot_fastrecover: done before the stop metric's 1 s, at its 40 u/s
		const qboolean fast = bot_fastrecover->value != 0 || BOTLIB_IntentOn();
		const int hop1 = (int)((fast ? 0.4f : 1.0f) * HZ), hop2 = (int)((fast ? 0.7f : 1.4f) * HZ);
		const int side1 = (int)((fast ? 0.8f : 1.6f) * HZ), side2 = (int)((fast ? 1.4f : 2.4f) * HZ);
		if (pushing && vxy < (fast ? 40.f : 25.f))
			b->aim.push_frames++;
		else
			b->aim.push_frames = 0;
		int pf = b->aim.push_frames;
		if (pf == hop1 || pf == hop2)
		{
			// hop the lip -- only if there is floor to land on past it (otherwise
			// we hop onto a sill or roof edge and are worse off)
			vec3_t ahead, up, down;
			VectorMA(self->s.origin, 48.f, b->bi.dir, ahead);
			VectorCopy(ahead, up); up[2] += 44.f;
			VectorCopy(up, down); down[2] -= 44.f + STEPSIZE + 8.f;
			trace_t t1 = gi.trace(up, self->mins, self->maxs, ahead, self, MASK_PLAYERSOLID); // where would we land?
			trace_t t2 = gi.trace(up, self->mins, self->maxs, down, self, MASK_PLAYERSOLID);
			if (!t1.startsolid && t2.fraction < 1.0f && t2.plane.normal[2] >= 0.7f)
			{
				b->bi.actionflags |= ACTION_JUMP;
				DLOG(BOTLIB_DLogStuck(self, "push", "hop", pf * FRAMETIME));
			}
			else
				DLOG(BOTLIB_DLogStuck(self, "push", "no-hop", pf * FRAMETIME));
		}
		else if (pf > side1 && pf <= side2)
		{
			// sidestep: perpendicular to the commanded direction, side chosen once
			if (pf == side1 + 1) b->aim.push_side = (random() < 0.5f) ? 1.f : -1.f;
			vec3_t side = { -b->bi.dir[1] * b->aim.push_side, b->bi.dir[0] * b->aim.push_side, 0 };
			VectorNormalize(side);
			vec3_t sdir;
			VectorMA(b->bi.dir, 1.5f, side, sdir);
			VectorNormalize(sdir);
			if (BOTLIB_MoveSafe(self, sdir, 0.25f))
				VectorCopy(sdir, b->bi.dir);
			if (pf == side1 + 1)
				DLOG(BOTLIB_DLogStuck(self, "push", "sidestep", pf * FRAMETIME));
		}
		if (pf == side2 + 1 && bot_debug->value > 1)
			gi.dprintf("%s push-recovery failed, handing to stuck watchdog\n", self->client->pers.netname);
	}

	// Perched with no ground under us (sloped roof edge, sill) and not moving:
	// that's stuck right now, not in 6 s. Wiggle off it, preferring downhill.
	if (self->groundentity == NULL && self->waterlevel < 2 && b->stuck_wander_time <= 0)
	{
		float vxy = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
		if (vxy < 25.f && fabsf(self->velocity[2]) < 25.f) // a ladder climb is vertical
		{
			b->aim.perch_frames++;
			if (b->aim.perch_frames > (int)(1.0f * HZ))
			{
				b->aim.perch_frames = 0;
				b->goal_node = INVALID; b->next_node = INVALID; b->node_list_count = 0; b->state = BOT_MOVE_STATE_NAV;
				b->current_node = INVALID; // force a fresh nearest-node lookup
				DLOG(BOTLIB_DLogStuck(self, "perched", "wiggle", 1.f));
				if (bot_perchescape->value && BOTLIB_PerchEscape(self))
					return;
				float yaw = random() * 360.f;
				b->stuck_random_dir[0] = cosf(DEG2RAD(yaw)); b->stuck_random_dir[1] = sinf(DEG2RAD(yaw)); b->stuck_random_dir[2] = 0;
				b->stuck_wander_time = (int)(1.5f * HZ);
				if (bot_debug->value) gi.dprintf("%s perched with no ground at [%.0f %.0f %.0f], wiggling off\n", self->client->pers.netname, self->s.origin[0], self->s.origin[1], self->s.origin[2]);
				return;
			}
		}
		else b->aim.perch_frames = 0;
	}
	else b->aim.perch_frames = 0;

	// Deliberate holds are fine (POI, sniper overwatch, opening position hold, bandaging)
	if (b->node_poi_holding || b->aim.overwatch_until > level.framenum || b->aim.position_hold_until > level.framenum ||
		self->client->bandaging)
	{
		VectorCopy(self->s.origin, b->stuck_pos);
		b->stuck_last_negate = level.framenum;
		b->stuck_tries = 0;
		return;
	}

	if ((level.framenum - b->stuck_last_negate) < (int)(STUCK_SAMPLE_SECONDS * HZ))
		return;

	float moved = VectorDistance(self->s.origin, b->stuck_pos);
	VectorCopy(self->s.origin, b->stuck_pos);
	b->stuck_last_negate = level.framenum;

	// A bot that ran 256+ u round a fight's goal flips and came back near its start is not stuck: the net-displacement
	// check alone marked good links bad at the cloud2 ladder top 938 (930->938, 951->961, 951->950, #266)
	if (bot_stuckmoving->value && moved <= STUCK_MOVE_THRESHOLD && sm_trail[self - g_edicts] >= 256.f)
	{
		sm_stat_kept++;
		if (bot_debug->value)
			gi.dprintf("%s STUCKMOVING not stuck: ran %.0f u, net %.0f u at [%.0f %.0f %.0f] link %d->%d goal %d, %d kept\n", self->client->pers.netname,
				sm_trail[self - g_edicts], moved, self->s.origin[0], self->s.origin[1], self->s.origin[2], b->current_node, b->next_node, b->goal_node, sm_stat_kept);
		moved = STUCK_MOVE_THRESHOLD + 1.f;
	}

	if (moved > STUCK_MOVE_THRESHOLD)
	{
		b->stuck_tries = 0;
		b->stuck_node = 0;
		b->stuck = false;
		return;
	}

	// Standing still in a fight is a choice, not a stuck
	if (b->aim.engaged && (level.framenum - b->aim.last_seen_frame) * FRAMETIME < 3.0f)
		return;

	b->stuck_tries++;
	// Commanding full speed and going nowhere is unambiguous: act after one
	// sample (3 s). Otherwise wait for a second one.
	qboolean pushing = (b->bi.speed >= 200.f && !VectorEmpty(b->bi.dir));
	if (b->stuck_tries < STUCK_SAMPLES_NEEDED && !pushing)
		return;

	// Learn: the link we were trying to walk is bad (corner, window edge,
	// step the movement code can't take). Make it expensive so future paths
	// route around it; repeated failures make it prohibitive.
	if (b->current_node != INVALID && b->next_node != INVALID && b->current_node < numnodes && b->next_node < numnodes)
	{
		for (int l = 0; l < nodes[b->current_node].num_links; l++)
		{
			if (nodes[b->current_node].links[l].targetNode == b->next_node)
			{
				nodes[b->current_node].links[l].cost *= 8.0f;
				BOTLIB_HUMAN_LearnBadLink(b->current_node, b->next_node); // persisted per map
				if (bot_debug->value)
					gi.dprintf("%s learned: link %d -> %d is bad (cost now %.0f)\n", self->client->pers.netname,
						b->current_node, b->next_node, nodes[b->current_node].links[l].cost);
				break;
			}
		}
	}

	// ---- Stuck.
	b->stuck = true;
	b->stuck_tries = 0;
	if (b->stuck_node < 0)
		b->stuck_node = 0; // BOTLIB_Init seeds it with INVALID
	b->stuck_node++;

	if (bot_debug->value)
	{
		int ltype = -1, ntype = -1;
		float dz = 0;
		if (b->current_node != INVALID && b->next_node != INVALID && b->current_node < numnodes && b->next_node < numnodes)
		{
			ntype = nodes[b->next_node].type;
			dz = nodes[b->next_node].origin[2] - nodes[b->current_node].origin[2];
			for (int l = 0; l < nodes[b->current_node].num_links; l++)
				if (nodes[b->current_node].links[l].targetNode == b->next_node) { ltype = nodes[b->current_node].links[l].targetNodeType; break; }
		}
		float dcur = (b->current_node != INVALID && b->current_node < numnodes) ? VectorDistance(self->s.origin, nodes[b->current_node].origin) : -1.f;
		float dnext = (b->next_node != INVALID && b->next_node < numnodes) ? VectorDistance(self->s.origin, nodes[b->next_node].origin) : -1.f;
		int walk = (b->next_node != INVALID && b->next_node < numnodes) ? BOTLIB_WalkableTo(self->s.origin, nodes[b->next_node].origin) : -1;
		char tag[64];
		BOTLIB_ModelMoveTag(self, tag, sizeof(tag));
		gi.dprintf("%s STUCK #%d at [%.0f %.0f %.0f] state %d nodes cur %d (%.0fu) next %d (%.0fu, walkable %d) goal %d list %d travel %d dodge %d linktype %d nexttype %d dz %.0f ground %d ladder %d/%d/%d%s\n",
			self->client->pers.netname, b->stuck_node, self->s.origin[0], self->s.origin[1], self->s.origin[2],
			b->state, b->current_node, dcur, b->next_node, dnext, walk, b->goal_node, b->node_list_count, b->node_travel_time,
			b->aim.dodge_state, ltype, ntype, dz, self->groundentity != NULL, b->touching_ladder, OnLadder(self), BOTLIB_NearNavLadder(self), tag);
	}

	if (bot_debug->value && b->current_node != INVALID && b->next_node != INVALID && b->current_node < numnodes && b->next_node < numnodes &&
		(nodes[b->current_node].type == NODE_LADDER || nodes[b->next_node].type == NODE_LADDER))
	{
		// pmove grabs a ladder when a 1 u probe along the flat view direction hits a ladder brush
		float yaw = DEG2RAD(self->s.angles[YAW]);
		vec3_t fwd = { cosf(yaw), sinf(yaw), 0 }, end;
		VectorMA(self->s.origin, 1, fwd, end);
		trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
		gi.dprintf("%s LADDER-STUCK yaw %.0f vel [%.0f %.0f %.0f] touching %d pmove-grab %d flags %x dir [%.2f %.2f] node z cur %.0f next %.0f origin z %.0f prev %d\n", self->client->pers.netname,
			self->s.angles[YAW], self->velocity[0], self->velocity[1], self->velocity[2], b->touching_ladder, tr.fraction < 1.0f && (tr.contents & CONTENTS_LADDER),
			b->bi.actionflags, b->bi.dir[0], b->bi.dir[1], nodes[b->current_node].origin[2], nodes[b->next_node].origin[2], self->s.origin[2], b->prev_node);
	}

	// DM: after repeated failures the existing code's answer is to respawn
	if (!teamplay->value && b->stuck_node >= STUCK_EPISODES_SUICIDE && !training->value)
	{
		killPlayer(self, true);
		BOTLIB_StuckReset(b, self->s.origin);
		return;
	}

	// Off the graph altogether (a ledge no node reaches) and still there after three episodes: the round
	// would wait on this bot for good, so it is out of it, like a swimmer that never found a bank
	if (teamplay->value && !training->value && b->stuck_node >= 3 && (self->groundentity || (bot_perchescape->value && b->aim.perch_fires >= 3)) && self->waterlevel < 2 &&
		(b->current_node == INVALID || VectorDistance(self->s.origin, nodes[b->current_node].origin) > 128.f))
	{
		if (bot_debug->value)
			gi.dprintf("%s gave up off the graph at [%.0f %.0f %.0f], respawning\n", self->client->pers.netname, self->s.origin[0], self->s.origin[1], self->s.origin[2]);
		killPlayer(self, true);
		BOTLIB_StuckReset(b, self->s.origin);
		return;
	}

	// Drop the current path and goal; Think_Gamemode will pick a new one
	DLOG(BOTLIB_DLogStuck(self, self->waterlevel >= 2 ? "water" : "no-ground-won", self->waterlevel >= 2 ? "swim-out" : "new-goal-and-wiggle", STUCK_SAMPLE_SECONDS); BOTLIB_DLogGoalEnd(self, "stuck"));
	b->goal_node = INVALID;
	b->next_node = INVALID;
	b->node_list_count = 0;
	b->node_travel_time = 0;
	b->node_poi_holding = false;
	b->state = BOT_MOVE_STATE_NAV;
	b->aim.dodge_state = 0;

	if (self->waterlevel >= 2)
	{
		// A bot that keeps failing to climb out is out of the round anyway
		// (cliff2's river has no exits a bot can path to); let the round resolve
		// instead of stalling on it. Humans who fall in are just as done.
		if (b->stuck_node >= 3 && !training->value)
		{
			if (bot_debug->value)
				gi.dprintf("%s gave up in the water, respawning\n", self->client->pers.netname);
			killPlayer(self, true);
			BOTLIB_StuckReset(b, self->s.origin);
			return;
		}
		// A bank point that never worked is a failed candidate: try the next
		if (b->aim.water_exit_valid || b->aim.water_blind)
		{
			b->aim.water_exit_next = 0;
			return;
		}
		// In water with nowhere to go: swim toward the nearest land node and up,
		// jumping so pmove's waterjump can lift us onto a low bank
		int best = INVALID; float bd = 1e30f;
		for (int i = 0; i < numnodes; i++)
		{
			if (!nodes[i].inuse || nodes[i].type == NODE_WATER) continue;
			float d = VectorDistance(self->s.origin, nodes[i].origin);
			if (d < bd) { bd = d; best = i; }
		}
		if (best != INVALID)
		{
			VectorSubtract(nodes[best].origin, self->s.origin, b->stuck_random_dir);
			b->stuck_random_dir[2] = 0;
			VectorNormalize(b->stuck_random_dir);
		}
		else
		{
			float yaw = random() * 360.f;
			b->stuck_random_dir[0] = cosf(DEG2RAD(yaw));
			b->stuck_random_dir[1] = sinf(DEG2RAD(yaw));
		}
		b->stuck_random_dir[2] = 0.7f; // swim up
		b->stuck_wander_time = (int)(4 * HZ);
		return;
	}

	// Wiggle: random horizontal direction, biased away from whatever is in front
	// (skip directions that lead into water or off a drop)
	qboolean found = false;
	for (int tries = 0; tries < 8 && !found; tries++)
	{
		float yaw = anglemod(self->s.angles[YAW] + 90.f + random() * 180.f);
		b->stuck_random_dir[0] = cosf(DEG2RAD(yaw));
		b->stuck_random_dir[1] = sinf(DEG2RAD(yaw));
		b->stuck_random_dir[2] = 0;
		found = BOTLIB_MoveSafe(self, b->stuck_random_dir, 0.25f);
	}
	if (!found)
	{
		if (bot_debug->value) gi.dprintf("%s wiggle vetoed: every direction leads into water or off a drop\n", self->client->pers.netname);
		return;
	}
	// Longer wiggle on repeated episodes
	b->stuck_wander_time = (int)(STUCK_WIGGLE_SECONDS * HZ * (1 + 0.5f * (b->stuck_node - 1)));
	if (b->stuck_wander_time > (int)(5 * HZ))
		b->stuck_wander_time = (int)(5 * HZ);
}

// ---------------------------------------------------------------------------
// Look-ahead path steering (Phase 2). "Following the path directly looks
// robotic" (Booth, L4D): steer toward a point further along the path so
// corners get cut naturally instead of the bot squaring off at every node.
// Post-processes bi.dir after the path-following code has set it. Only when
// the next two path segments are plain walking, the far node is on the same
// level, and a player-box trace plus a floor check say the shortcut is safe.
// ---------------------------------------------------------------------------
void BOTLIB_PathLookAhead(edict_t *self)
{
	bot_t *b = &self->bot;
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };

	if (b->state != BOT_MOVE_STATE_MOVE || b->stuck_wander_time > 0 || b->node_poi_holding)
		return;
	if (b->touching_ladder || self->waterlevel > 1 || self->groundentity == NULL)
		return;
	if (b->bi.speed <= 0 || VectorEmpty(b->bi.dir))
		return;
	int i = b->node_list_current;
	if (i + 1 >= b->node_list_count)
		return;
	int next = b->node_list[i];
	int far = b->node_list[i + 1];
	if (next == INVALID || far == INVALID || next >= numnodes || far >= numnodes)
		return;
	// Plain walking only: no ladders, jumps, drops, doors, platforms in between
	if (nodes[next].type != NODE_MOVE && nodes[next].type != NODE_POI) return;
	if (nodes[far].type != NODE_MOVE && nodes[far].type != NODE_POI) return;
	if (fabsf(nodes[far].origin[2] - self->s.origin[2]) > STEPSIZE) return;
	if (fabsf(nodes[next].origin[2] - self->s.origin[2]) > STEPSIZE) return;

	// Can we walk straight toward the far node?
	trace_t tr = gi.trace(self->s.origin, (float *)mins, (float *)maxs, nodes[far].origin, self, MASK_PLAYERSOLID);
	if (tr.fraction < 1.0f || tr.startsolid)
		return;
	// ...without walking over a gap: floor must exist at the midpoint
	vec3_t mid, down;
	VectorAdd(self->s.origin, nodes[far].origin, mid);
	VectorScale(mid, 0.5f, mid);
	VectorCopy(mid, down);
	down[2] -= STEPSIZE * 2 + 24;
	tr = gi.trace(mid, (float *)mins, (float *)maxs, down, self, MASK_PLAYERSOLID | MASK_WATER);
	if (tr.fraction == 1.0f || (tr.contents & (CONTENTS_LAVA | CONTENTS_SLIME | MASK_WATER)))
		return;

	// Blend the current path direction toward the far node
	vec3_t to_far;
	VectorSubtract(nodes[far].origin, self->s.origin, to_far);
	to_far[2] = 0;
	if (VectorNormalize(to_far) < 1.0f)
		return;
	vec3_t dir;
	VectorScale(b->bi.dir, 0.5f, dir);
	VectorMA(dir, 0.5f, to_far, dir);
	dir[2] = b->bi.dir[2];
	if (VectorNormalize(dir) > 0.1f)
		VectorCopy(dir, b->bi.dir);
}


// ---------------------------------------------------------------------------
// Local obstacle avoidance: a bot pressing a move that makes no headway toward
// its next node (a pole, pillar, railing post, door frame) tries a short
// deflection well before the stuck watchdog. 0.2 s of Pmove per candidate
// (+-30/60/90 degrees off the node direction); the best one has to beat the
// straight run by a margin. Also counts near-stalls (speed < 60 for > 0.3 s
// while navigating) so the effect can be measured.
// ---------------------------------------------------------------------------
#define AVOID_STALL_SEC     0.2f
#define AVOID_HOLD_SEC      0.4f
#define AVOID_COOLDOWN_SEC  0.5f
#define NEARSTALL_SEC       0.3f

typedef struct
{
	int stall, ns_frames, until, cooldown, last_side_frame;
	float side;
	vec3_t dir;
	qboolean ns_counted;
} avoid_t;
static avoid_t avoid_st[MAX_EDICTS];
SEAT_STATE(avoid_st, 0)
static int avoid_stat_stalls, avoid_stat_deflects, avoid_stat_nofit, avoid_stat_nearstalls, avoid_stat_next;
static cvar_t *bot_avoid;

void BOTLIB_ResetObstacleAvoidance(void)
{
	// A soft map change restarts level.framenum but keeps the client slots.
	// An expired four-frame deflection can otherwise steer for minutes.
	memset(avoid_st, 0, sizeof(avoid_st));
	avoid_stat_stalls = avoid_stat_deflects = avoid_stat_nofit = 0;
	avoid_stat_nearstalls = avoid_stat_next = 0;
}

int BOTLIB_AvoidFrame(edict_t *self)
{
	const avoid_t *a = &avoid_st[self - g_edicts];
	return a->until > level.framenum ? level.framenum : a->last_side_frame;
}

void BOTLIB_AvoidObstacle(edict_t *self)
{
	bot_t *b = &self->bot;
	avoid_t *a = &avoid_st[self - g_edicts];

	if (!bot_avoid)
		bot_avoid = gi.cvar("bot_avoid", "1", 0);
	if (bot_debug->value && level.framenum >= avoid_stat_next)
	{
		if (avoid_stat_next)
			gi.dprintf("BOTLIB_AVOID STATS: %d stalls, %d deflections, %d no better way, %d near-stalls\n", avoid_stat_stalls, avoid_stat_deflects, avoid_stat_nofit, avoid_stat_nearstalls);
		avoid_stat_next = level.framenum + 30 * HZ;
		avoid_stat_stalls = avoid_stat_deflects = avoid_stat_nofit = avoid_stat_nearstalls = 0;
	}

	qboolean nav = IS_ALIVE(self) && b->state == BOT_MOVE_STATE_MOVE && self->groundentity && self->waterlevel == 0 && b->stuck_wander_time <= 0 &&
		!b->node_poi_holding && !(b->bi.actionflags & (ACTION_HOLDPOS | ACTION_CROUCH)) && !b->aim.engaged && !self->client->bandaging &&
		b->aim.overwatch_until <= level.framenum && b->aim.position_hold_until <= level.framenum &&
		(!teamplay->value || (team_round_going && lights_camera_action <= 0)) &&
		b->bi.speed >= 100.f && !VectorEmpty(b->bi.dir) && b->next_node != INVALID && b->next_node < numnodes &&
		(nodes[b->next_node].type == NODE_MOVE || nodes[b->next_node].type == NODE_POI) &&
		(b->current_node == INVALID || b->current_node >= numnodes || (nodes[b->current_node].type != NODE_LADDER && nodes[b->current_node].type != NODE_PLATFORM));
	if (!nav || OnLadder(self) || BOTLIB_StrafeJumpActive(self))
	{
		a->stall = a->ns_frames = 0;
		a->ns_counted = false;
		return;
	}

	vec3_t want = { b->bi.dir[0], b->bi.dir[1], 0 };
	if (VectorNormalize(want) < 0.1f)
		return;
	float vxy = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	float along = self->velocity[0] * want[0] + self->velocity[1] * want[1];

	if (vxy < 60.f)
	{
		if (++a->ns_frames > (int)(NEARSTALL_SEC * HZ) && !a->ns_counted)
		{
			a->ns_counted = true;
			avoid_stat_nearstalls++;
			if (bot_debug->value)
				gi.dprintf("%s NEARSTALL at [%.0f %.0f %.0f] next %d speed %.0f\n", self->client->pers.netname, self->s.origin[0], self->s.origin[1], self->s.origin[2], b->next_node, vxy);
		}
	}
	else
		a->ns_frames = 0, a->ns_counted = false;

	if (!bot_avoid->value)
		return;

	// Plain walking links on this level only: a jump, a ledge or a node above us is not a thin obstacle
	if (fabsf(nodes[b->next_node].origin[2] - self->s.origin[2]) > STEPSIZE + 8.f)
	{
		a->stall = 0;
		return;
	}
	if (b->current_node != INVALID && b->current_node < numnodes)
		for (int l = 0; l < nodes[b->current_node].num_links; l++)
			if (nodes[b->current_node].links[l].targetNode == b->next_node)
			{
				if (nodes[b->current_node].links[l].targetNodeType != NODE_MOVE && nodes[b->current_node].links[l].targetNodeType != NODE_POI)
				{
					a->stall = 0;
					return;
				}
				break;
			}

	if (a->until > level.framenum)
	{
		VectorCopy(a->dir, b->bi.dir);
		return;
	}

	if (along < 130.f)
		a->stall++;
	else
	{
		a->stall = 0;
		return;
	}
	if (a->stall < (int)(AVOID_STALL_SEC * HZ) || level.framenum < a->cooldown)
		return;
	a->stall = 0;
	a->cooldown = level.framenum + (int)(AVOID_COOLDOWN_SEC * HZ);
	avoid_stat_stalls++;

	vec3_t to;
	VectorSubtract(nodes[b->next_node].origin, self->s.origin, to);
	to[2] = 0;
	if (VectorNormalize(to) < 8.f)
		VectorCopy(want, to);
	const int frames = (int)(0.2f * HZ + 0.5f);
	float base_yaw = RAD2DEG(atan2f(to[1], to[0]));
	usercmd_t cmd;
	bot_predict_t p;
	BOTLIB_PredictCmd(self, &cmd, RAD2DEG(atan2f(want[1], want[0])), SPEED_RUN, 0, 0);
	BOTLIB_Predict(self, &cmd, frames, &p);
	vec3_t d;
	VectorSubtract(p.origin, self->s.origin, d);
	float straight = d[0] * to[0] + d[1] * to[1];

	static const float offs[] = { 30, -30, 60, -60, 90, -90 };
	float best = straight + 14.f, best_yaw = 0, best_off = 0;
	qboolean found = false;
	float prefer = (level.framenum - a->last_side_frame < (int)(1.5f * HZ)) ? -a->side : 0; // a repeat stall tries the other side first
	for (int i = 0; i < 6; i++)
	{
		float off = offs[i];
		float yaw = base_yaw + off;
		BOTLIB_PredictCmd(self, &cmd, yaw, SPEED_RUN, 0, 0);
		BOTLIB_Predict(self, &cmd, frames, &p);
		if (p.hazard || p.water || p.fell_out || p.fall_damage > 0 || (!p.ground && p.origin[2] < self->s.origin[2] - 40.f))
			continue;
		VectorSubtract(p.origin, self->s.origin, d);
		float prog = d[0] * to[0] + d[1] * to[1] + 6.f * (off * prefer > 0);
		if (prog > best)
		{
			best = prog;
			best_yaw = yaw;
			best_off = off;
			found = true;
		}
	}
	if (!found)
	{
		avoid_stat_nofit++;
		return;
	}
	avoid_stat_deflects++;
	a->dir[0] = cosf(DEG2RAD(best_yaw));
	a->dir[1] = sinf(DEG2RAD(best_yaw));
	a->dir[2] = 0;
	a->side = best_off > 0 ? 1.f : -1.f;
	a->last_side_frame = level.framenum;
	a->until = level.framenum + (int)(AVOID_HOLD_SEC * HZ);
	VectorCopy(a->dir, b->bi.dir);
	if (bot_debug->value)
		gi.dprintf("%s AVOID deflect %+.0f deg at [%.0f %.0f %.0f] next %d, 0.2 s progress %.0f -> %.0f\n", self->client->pers.netname, best_off, self->s.origin[0], self->s.origin[1], self->s.origin[2], b->next_node, straight, best);
}


// ---------------------------------------------------------------------------
// Free-move look-ahead veto (Q3 style: look ~0.25 s ahead before committing
// to a direction the graph did not choose). Walls are fine; a move is vetoed
// when it would enter water/lava/slime or drop past the safe fall height.
// Fall damage starts at delta = v^2 * 0.0001 > 30 (P_FallingDamage), i.e. a
// fall of about 187u at gravity 800.
// ---------------------------------------------------------------------------
#define BOT_SAFE_FALL 180.0f

qboolean BOTLIB_MoveSafe(edict_t *self, const vec3_t dir, float seconds)
{
	vec3_t d = { dir[0], dir[1], 0 };
	if (VectorNormalize(d) < 0.1f || self->groundentity == NULL)
		return true;

	vec3_t prev;
	VectorCopy(self->s.origin, prev);
	float reach = seconds * 300.0f;
	for (float dist = 25.0f; dist <= reach + 1.0f; dist += 25.0f)
	{
		vec3_t pt, down;
		VectorMA(self->s.origin, dist, d, pt);
		trace_t tr = gi.trace(prev, self->mins, self->maxs, pt, self, MASK_PLAYERSOLID);
		if (tr.fraction < 1.0f || tr.startsolid)
			break; // the move ends at the obstacle
		VectorCopy(tr.endpos, pt);
		VectorCopy(pt, prev);

		VectorCopy(pt, down);
		down[2] -= BOT_SAFE_FALL + 8.0f;
		tr = gi.trace(pt, self->mins, self->maxs, down, self, MASK_PLAYERSOLID | MASK_WATER);
		if (tr.startsolid)
			continue;
		if (tr.fraction == 1.0f)
			return false; // drop past the safe fall height
		if (self->waterlevel == 0)
		{
			vec3_t foot;
			VectorCopy(tr.endpos, foot);
			foot[2] -= 23.0f;
			if ((tr.contents & MASK_WATER) || (gi.pointcontents(foot) & MASK_WATER))
				return false; // lands in water, lava or slime
		}
	}
	return true;
}

// bot_perchescape (#357): perched with no ground means wedged on a slope too
// steep to stand on against a wall (wfall 688 -656 78: a 0.53-normal sill
// slope, the wall 0 u in front, a gap under it narrower than the box). Air
// control can slide along the crease, but only in the one direction that is
// open, which a random wiggle rarely picks. Steer along the freest probed
// direction that has a safe floor; if a previous escape here left the bot
// in place, set it down on the nearest clear spot, as pmove's own snap does.
static qboolean BOTLIB_PerchEscape(edict_t *self)
{
	bot_t *b = &self->bot;
	const float probe = 32.f;
	float best_score = -1e9f;
	vec3_t best_dir = { 0, 0, 0 };

	qboolean again = b->aim.perch_fires > 0 && level.framenum - b->aim.perch_last_frame < (int)(15.f * HZ) &&
		VectorDistance(self->s.origin, b->aim.perch_last_pos) < 4.f;
	b->aim.perch_fires = again ? b->aim.perch_fires + 1 : 1;
	b->aim.perch_last_frame = level.framenum;
	VectorCopy(self->s.origin, b->aim.perch_last_pos);

	if (!again)
	{
		for (int k = 0; k < 16; k++)
		{
			float yaw = DEG2RAD(k * 22.5f);
			vec3_t d = { cosf(yaw), sinf(yaw), 0 }, end, down;
			VectorMA(self->s.origin, probe, d, end);
			trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
			if (tr.startsolid || tr.allsolid)
				continue;
			float free = tr.fraction * probe;
			if (free < 8.f)
				continue;
			VectorCopy(tr.endpos, down);
			down[2] -= BOT_SAFE_FALL + 8.f;
			trace_t td = gi.trace(tr.endpos, self->mins, self->maxs, down, self, MASK_PLAYERSOLID | MASK_WATER);
			if (td.startsolid || td.fraction >= 1.f || (td.contents & MASK_WATER))
				continue;
			float score = free + (td.plane.normal[2] >= 0.7f ? 32.f : 0.f) - td.fraction * 16.f + random();
			if (score > best_score)
			{
				best_score = score;
				VectorCopy(d, best_dir);
			}
		}
		if (best_score <= -1e8f)
			return false; // nothing open: the random wiggle, then the snap next time
		VectorCopy(best_dir, b->stuck_random_dir);
		b->stuck_wander_time = (int)(1.5f * HZ);
		if (bot_debug->value)
			gi.dprintf("%s perched with no ground at [%.0f %.0f %.0f], steering off along [%.2f %.2f] (score %.0f)\n", self->client->pers.netname,
				self->s.origin[0], self->s.origin[1], self->s.origin[2], best_dir[0], best_dir[1], best_score);
		return true;
	}

	// The steer left us here (air control along a crease is a creep of a few u/s:
	// pmove scales crease velocity by the unnormalised cross product): nearest
	// clear spot whose floor is walkable, so not the same wedge again, reached
	// by a clear line from our centre (never through a wall)
	for (float dist = 2.f; dist <= 24.f; dist += 2.f)
	{
		for (int dz = 0; dz <= 16; dz += 8)
		{
			for (int k = 0; k < 16; k++)
			{
				float yaw = DEG2RAD(k * 22.5f);
				vec3_t p = { self->s.origin[0] + cosf(yaw) * dist, self->s.origin[1] + sinf(yaw) * dist, self->s.origin[2] + dz }, down;
				trace_t tp = gi.trace(p, self->mins, self->maxs, p, self, MASK_PLAYERSOLID);
				if (tp.startsolid || tp.allsolid)
					continue;
				trace_t tl = gi.trace(self->s.origin, vec3_origin, vec3_origin, p, self, MASK_PLAYERSOLID);
				if (tl.fraction < 1.f)
					continue;
				VectorCopy(p, down);
				down[2] -= BOT_SAFE_FALL + 8.f;
				trace_t td = gi.trace(p, self->mins, self->maxs, down, self, MASK_PLAYERSOLID | MASK_WATER);
				if (td.startsolid || td.fraction >= 1.f || td.plane.normal[2] < 0.7f || (td.contents & MASK_WATER))
					continue;
				if (bot_debug->value)
					gi.dprintf("%s perched with no ground at [%.0f %.0f %.0f] again (%d), set down %.0f u off at [%.0f %.0f %.0f]\n", self->client->pers.netname,
						self->s.origin[0], self->s.origin[1], self->s.origin[2], b->aim.perch_fires, dist, p[0], p[1], p[2]);
				VectorCopy(p, self->s.origin);
				VectorClear(self->velocity);
				gi.linkentity(self);
				b->stuck_wander_time = 0;
				return true;
			}
		}
	}
	if (bot_debug->value)
		gi.dprintf("%s perched with no ground at [%.0f %.0f %.0f] again (%d), no clear spot within 24 u\n", self->client->pers.netname,
			self->s.origin[0], self->s.origin[1], self->s.origin[2], b->aim.perch_fires);
	return false;
}

// ---------------------------------------------------------------------------
// Water exit. Same traces as PM_CheckWaterJump (pmove template.c): only at
// waterlevel 2, solid 30u ahead at origin+4 and nothing at origin+20, along
// the VIEW yaw. Waterlevel 2 means the surface is between origin-1 and
// origin+22.
// ---------------------------------------------------------------------------
static qboolean BOTLIB_WaterJumpOK(const vec3_t org, float yaw)
{
	vec3_t flat = { cosf(DEG2RAD(yaw)), sinf(DEG2RAD(yaw)), 0 }, spot;
	VectorMA(org, 30, flat, spot);
	spot[2] += 4;
	if (!(gi.pointcontents(spot) & CONTENTS_SOLID))
		return false;
	spot[2] += 16;
	return gi.pointcontents(spot) == 0;
}

// Look along yaw from the swimmer for a bank face a waterjump can clear. On
// success: swim = origin that satisfies waterlevel 2 and the check, dist = how
// far away the bank is.
static qboolean BOTLIB_WaterBankProbe(edict_t *self, float yaw, float zs, vec3_t swim, float *dist)
{
	vec3_t d = { cosf(DEG2RAD(yaw)), sinf(DEG2RAD(yaw)), 0 }, a, end, top, bot;
	VectorCopy(self->s.origin, a);
	a[2] = zs - 6.0f;
	VectorMA(a, 500, d, end);
	trace_t tr = gi.trace(a, NULL, NULL, end, self, CONTENTS_SOLID);
	if (tr.fraction >= 1.0f || tr.startsolid)
		return false;

	// Top of the lip just past the face
	VectorMA(tr.endpos, 6, d, top);
	VectorCopy(top, bot);
	top[2] = zs + 48.0f;
	bot[2] = zs - 48.0f;
	trace_t lt = gi.trace(top, NULL, NULL, bot, self, CONTENTS_SOLID);
	if (lt.startsolid || lt.fraction >= 1.0f)
		return false;
	float lip = lt.endpos[2];

	// Origin height: surface in (z-1, z+22], +4 solid (z < lip-4), +20 clear (z > lip-20, z+20 > surface)
	float lo = fmaxf(zs - 20.0f, lip - 20.0f) + 1.5f;
	float hi = fminf(zs + 1.0f, lip - 4.0f) - 1.5f;
	if (lo > hi)
		return false;
	VectorMA(tr.endpos, -20, d, swim);
	swim[2] = 0.5f * (lo + hi);

	trace_t ht = gi.trace(self->s.origin, self->mins, self->maxs, swim, self, MASK_PLAYERSOLID);
	if (ht.startsolid || ht.fraction < 0.95f)
		return false;
	if (!BOTLIB_WaterJumpOK(swim, yaw))
		return false;
	*dist = VectorDistanceXY(self->s.origin, swim);
	return true;
}

static qboolean BOTLIB_WaterBadSpot(bot_aim_state_t *a, vec3_t pos)
{
	for (int i = 0; i < 4; i++)
		if (a->water_bad_until[i] > level.framenum && VectorDistance(a->water_bad_pos[i], pos) < 48.0f)
			return true;
	return false;
}

static void BOTLIB_WaterMarkBad(bot_aim_state_t *a)
{
	int slot = 0;
	for (int i = 0; i < 4; i++)
		if (a->water_bad_until[i] < a->water_bad_until[slot]) slot = i;
	VectorCopy(a->water_swim_pos, a->water_bad_pos[slot]);
	a->water_bad_until[slot] = level.framenum + (int)(15 * HZ);
}

// bot_water 4: a point more than 24 u against the current; a swimmer's best input only holds it in place there
static qboolean wu_side[MAX_EDICTS];	// the exit was picked for lying to the side or downstream
SEAT_STATE(wu_side, 0)
static qboolean BOTLIB_WaterUpstream(edict_t *self, const vec3_t pos)
{
	const int pc = self->watertype;	// as pmove reads it, at the feet
	const float dx = pos[0] - self->s.origin[0], dy = pos[1] - self->s.origin[1];
	float along = 0;
	if (!(pc & MASK_WATER))
		return false;
	if (pc & CONTENTS_CURRENT_0) along += dx;
	if (pc & CONTENTS_CURRENT_90) along += dy;
	if (pc & CONTENTS_CURRENT_180) along -= dx;
	if (pc & CONTENTS_CURRENT_270) along -= dy;
	return along < -24.0f;
}

#define WATER_CAND_MAX 24

// Pick a bank point. Order: shore nodes the graph links out of the water (the
// contract), the path's next node, other land nodes not far above; then any
// bank face found by casting rays around the swimmer; last resort is a blind
// swim at the nearest land node.
static qboolean BOTLIB_WaterPick(edict_t *self)
{
	bot_t *b = &self->bot;
	bot_aim_state_t *a = &b->aim;

	float zs = self->s.origin[2] - 12.0f;
	for (float z = zs; z < self->s.origin[2] + 160.0f; z += 2.0f)
	{
		vec3_t p = { self->s.origin[0], self->s.origin[1], z };
		zs = z;
		if (!(gi.pointcontents(p) & MASK_WATER))
			break;
	}

	// Land node candidates, best (rank, distance) first
	int cand[WATER_CAND_MAX], cand_rank[WATER_CAND_MAX], ncand = 0;
	float cand_d[WATER_CAND_MAX];
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type == NODE_WATER || nodes[i].type == NODE_LADDER || !BOTLIB_NAV_InCore(i)) continue;	// a dead-end ledge is no exit
		float dz = nodes[i].origin[2] - self->s.origin[2];
		if (dz > 96.f || dz < -160.f) continue;
		float d = VectorDistanceXY(self->s.origin, nodes[i].origin);
		if (d > 400.f || d < 24.f) continue;
		int rank = 2;
		if (i == b->next_node) rank = 1;
		for (int w = 0; w < numnodes && rank == 2 && d <= 320.f; w++)
		{
			if (!nodes[w].inuse || nodes[w].type != NODE_WATER) continue;
			if (VectorDistance(self->s.origin, nodes[w].origin) > 320.f) continue;
			for (int l = 0; l < nodes[w].num_links; l++)
				if (nodes[w].links[l].targetNode == i) { rank = 0; break; }
		}
		// insert sorted, keep the best WATER_CAND_MAX
		int pos = ncand;
		while (pos > 0 && (cand_rank[pos - 1] > rank || (cand_rank[pos - 1] == rank && cand_d[pos - 1] > d))) pos--;
		if (pos >= WATER_CAND_MAX) continue;
		int last = ncand < WATER_CAND_MAX ? ncand : WATER_CAND_MAX - 1;
		for (int k = last; k > pos; k--) { cand[k] = cand[k - 1]; cand_rank[k] = cand_rank[k - 1]; cand_d[k] = cand_d[k - 1]; }
		cand[pos] = i; cand_rank[pos] = rank; cand_d[pos] = d;
		if (ncand < WATER_CAND_MAX) ncand++;
	}

	vec3_t swim;
	float dist, yaw = 0;
	const char *kind = NULL;
	int node = INVALID;
	int side = (BOTLIB_WaterBits() & 4) != 0;
again:
	for (int c = 0; c < ncand && !kind; c++)
	{
		vec3_t to;
		VectorSubtract(nodes[cand[c]].origin, self->s.origin, to);
		yaw = RAD2DEG(atan2f(to[1], to[0]));
		if (BOTLIB_WaterBankProbe(self, yaw, zs, swim, &dist) && !BOTLIB_WaterBadSpot(a, swim) && !(side && BOTLIB_WaterUpstream(self, swim)))
		{
			kind = cand_rank[c] == 0 ? "linked node" : cand_rank[c] == 1 ? "next node" : "land node";
			node = cand[c];
		}
	}
	if (!kind)
	{
		float best = 1e30f;
		for (int k = 0; k < 16; k++)
		{
			vec3_t s2;
			float d2, y2 = k * 22.5f;
			if (BOTLIB_WaterBankProbe(self, y2, zs, s2, &d2) && d2 < best && !BOTLIB_WaterBadSpot(a, s2) && !(side && BOTLIB_WaterUpstream(self, s2)))
			{
				best = d2; yaw = y2; VectorCopy(s2, swim); kind = "bank face";
			}
		}
	}

	if (!kind && side)
	{
		side = 0;	// no such bank: any, as without the bit
		goto again;
	}
	wu_side[self - g_edicts] = kind && side;

	a->water_blind = false;
	a->water_exit_next = level.framenum + (int)(5 * HZ);
	if (kind)
	{
		a->water_exit_valid = true;
		a->water_exit_node = node;
		a->water_yaw = yaw;
		a->water_surface = zs;
		VectorCopy(swim, a->water_swim_pos);
		if (bot_debug->value)
			gi.dprintf("%s in water: heading for %s at [%.0f %.0f %.0f] yaw %.0f (surface %.0f, node %d)\n", self->client->pers.netname,
				kind, swim[0], swim[1], swim[2], yaw, zs, node);
		if (node != INVALID)
		{
			b->goal_node = INVALID;
			BOTLIB_CanGotoNode(self, nodes[node].nodenum, false);
		}
		return true;
	}

	// Blind: nearest land node, no probed bank
	int best = INVALID; float best_d = 1e30f;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type == NODE_WATER || nodes[i].type == NODE_LADDER || !BOTLIB_NAV_InCore(i)) continue;	// a dead-end ledge is no exit
		float dz = nodes[i].origin[2] - self->s.origin[2];
		if (dz > 96.f || dz < -160.f) continue;
		float d = VectorDistance(self->s.origin, nodes[i].origin);
		if (d < best_d) { best_d = d; best = i; }
	}
	a->water_exit_valid = false;
	a->water_exit_node = best;
	a->water_blind = (best != INVALID);
	if (best != INVALID)
	{
		VectorCopy(nodes[best].origin, a->water_swim_pos);
		a->water_yaw = RAD2DEG(atan2f(nodes[best].origin[1] - self->s.origin[1], nodes[best].origin[0] - self->s.origin[0]));
	}
	if (bot_debug->value)
		gi.dprintf("%s in water: no bank passes the waterjump check, blind swim to node %d\n", self->client->pers.netname, best);
	return false;
}

static float BOTLIB_WaterTurn(float cur, float want, float maxstep)
{
	float diff = anglemod(want - cur + 180.0f) - 180.0f;
	if (diff > maxstep) diff = maxstep;
	else if (diff < -maxstep) diff = -maxstep;
	return anglemod(cur + diff);
}

// ---------------------------------------------------------------------------
// bot_water (bits, default 0 = V50): swimmers the water escape cannot free.
//  1 = a swimmer that has not moved for 0.5 s and whose box cannot rise (an overhang or a clip strip above it) stops
//      pressing up at a bank it cannot reach: it sinks, crouches on the floor and moves along the clear crouched path,
//      the current's way first, to a spot where it can stand and rise; then the bank pick starts afresh. Campsite's
//      channel: its current (as strong as a swimmer's best input) holds bots at the bridge at [1264-1360 528 -496],
//      under the railing's clip, with 56 u of water under the deck; the stuck watchdog's third STUCK in water then
//      respawned them (16 of the 27 suicides in the v5.0 and v5.1 arms' 1,000 matches).
//  2 = a bot the escape walked out at the near shore whose path's next node is in the water again: that link costs 8x for
//      every bot and the bot plans again from the shore (BOTLIB_WaterShoreLoop)
//  4 = in a current only exits to the side or downstream are picked, while there are any. Campsite's channel: 68 of 73
//      stuck swimmers had picked one upstream and swam on the spot until it timed out
//  8 = the path's "move down" (its next node lies more than 33 u below) ends where the escape swims up to a bank: left on, it
//      holds the swimmer 33 u over that node and takes three quarters of its way to the side each frame
// bot_water_b: team 2's bit 8, for head-to-head lines (-1 = bot_water)
// ---------------------------------------------------------------------------
static cvar_t *bot_water, *bot_water_b;
static int wu_until[MAX_EDICTS], wu_still[MAX_EDICTS];
SEAT_STATE(wu_until, 0)
SEAT_STATE(wu_still, 0)
static vec3_t wu_dir[MAX_EDICTS], wu_goal[MAX_EDICTS], wu_start[MAX_EDICTS];
SEAT_STATE(wu_dir, 0)
SEAT_STATE(wu_goal, 0)
SEAT_STATE(wu_start, 0)
static int wu_stat[3];	// pins found, escapes planned, none found

int BOTLIB_WaterBits(void)
{
	if (!bot_water)
		bot_water = gi.cvar("bot_water", "0", 0);
	return (int)bot_water->value;
}

static qboolean BOTLIB_WaterRise(const edict_t *self)
{
	if (!bot_water_b)
		bot_water_b = gi.cvar("bot_water_b", "-1", 0);
	if (bot_water_b->value >= 0.f && self->client && self->client->resp.team == TEAM2)
		return ((int)bot_water_b->value & 8) != 0;
	return (BOTLIB_WaterBits() & 8) != 0;
}

qboolean BOTLIB_WaterUnpinOn(const edict_t *self)
{
	return wu_until[self - g_edicts] > level.framenum;
}

static qboolean BOTLIB_WaterHeadClear(edict_t *self, const vec3_t org, const vec3_t mins, const vec3_t maxs)
{
	vec3_t up;
	VectorCopy(org, up);
	up[2] += 16.0f;
	trace_t t = gi.trace(org, mins, maxs, up, self, MASK_PLAYERSOLID);
	return !t.startsolid && !t.allsolid && t.fraction >= 0.99f;
}

static qboolean BOTLIB_WaterUnpin(edict_t *self)
{
	if (!(BOTLIB_WaterBits() & 1))
		return false;
	bot_t *b = &self->bot;
	const int e = self - g_edicts;
	static const vec3_t stand_min = { -16, -16, -24 }, stand_max = { 16, 16, 32 }, duck_max = { 16, 16, 4 };

	if (wu_until[e] <= level.framenum)
	{
		float v = VectorLength(self->velocity);
		wu_still[e] = v < 30.0f ? wu_still[e] + 1 : 0;
		if (wu_still[e] < (int)(0.5f * HZ))
			return false;
		wu_still[e] = 0;
		if (BOTLIB_WaterHeadClear(self, self->s.origin, stand_min, stand_max))
			return false;
		wu_stat[0]++;

		// the floor under the swimmer, reached with the crouched box
		vec3_t down, floor;
		VectorCopy(self->s.origin, down);
		down[2] -= 64.0f;
		trace_t ft = gi.trace(self->s.origin, stand_min, duck_max, down, self, MASK_PLAYERSOLID);
		if (ft.startsolid || ft.allsolid)
		{
			wu_stat[2]++;
			return false;
		}
		VectorCopy(ft.endpos, floor);
		floor[2] += 1.0f;

		vec3_t cur = { 0, 0, 0 };
		int pc = gi.pointcontents(self->s.origin);
		if (pc & CONTENTS_CURRENT_0) cur[0] += 1;
		if (pc & CONTENTS_CURRENT_90) cur[1] += 1;
		if (pc & CONTENTS_CURRENT_180) cur[0] -= 1;
		if (pc & CONTENTS_CURRENT_270) cur[1] -= 1;

		float best = 1e30f;
		for (int k = 0; k < 16; k++)
		{
			float yaw = k * 22.5f;
			vec3_t dir = { cosf(DEG2RAD(yaw)), sinf(DEG2RAD(yaw)), 0 };
			for (float r = 48.0f; r <= 160.0f; r += 32.0f)
			{
				vec3_t end;
				VectorMA(floor, r, dir, end);
				trace_t t = gi.trace(floor, stand_min, duck_max, end, self, MASK_PLAYERSOLID);
				if (t.startsolid || t.fraction < 1.0f)
					break;
				if (!(gi.pointcontents(end) & MASK_WATER))
					break;	// a swimmer's way out, not a walk onto a floor the bank logic does not know
				if (!BOTLIB_WaterHeadClear(self, end, stand_min, stand_max))
					continue;
				float cost = r + 96.0f * (1.0f - DotProduct(dir, cur)) * (VectorEmpty(cur) ? 0.0f : 1.0f);
				if (cost < best)
				{
					best = cost;
					VectorCopy(dir, wu_dir[e]);
					VectorCopy(end, wu_goal[e]);
				}
				break;
			}
		}
		if (best >= 1e29f)
		{
			wu_stat[2]++;
			return false;
		}
		wu_stat[1]++;
		wu_until[e] = level.framenum + (int)(3.0f * HZ);
		VectorCopy(self->s.origin, wu_start[e]);
		b->aim.water_exit_valid = false;
		b->aim.water_blind = false;
		b->aim.water_exit_next = 0;
		if (bot_debug->value || (wu_stat[1] % 20) == 1)
			gi.dprintf("BOTWATER unpin at [%.0f %.0f %.0f] to [%.0f %.0f %.0f] (pins %d, planned %d, none %d)\n",
				self->s.origin[0], self->s.origin[1], self->s.origin[2], wu_goal[e][0], wu_goal[e][1], wu_goal[e][2],
				wu_stat[0], wu_stat[1], wu_stat[2]);
	}

	// steer: down to the floor, crouched along the way, until the box can stand and rise again
	vec3_t to;
	VectorSubtract(wu_goal[e], self->s.origin, to);
	to[2] = 0;
	float dxy = VectorNormalize(to);
	if (dxy < 12.0f || (VectorDistanceXY(self->s.origin, wu_start[e]) > 24.0f && BOTLIB_WaterHeadClear(self, self->s.origin, stand_min, stand_max)))
	{
		wu_until[e] = 0;
		b->aim.water_exit_next = 0;
		return false;
	}
	if (dxy < 1.0f)
		VectorCopy(wu_dir[e], to);
	VectorCopy(to, b->bi.dir);
	b->bi.speed = SPEED_RUN;
	b->bi.actionflags &= ~(ACTION_HOLDPOS | ACTION_JUMP);
	b->bi.actionflags |= ACTION_CROUCH;	// in water a downward swim, on the floor a crouch
	b->bi.viewangles[YAW] = BOTLIB_WaterTurn(b->bi.viewangles[YAW], RAD2DEG(atan2f(to[1], to[0])), 60.f);
	b->bi.viewangles[PITCH] = 20.0f;
	VectorClear(b->bi.look_at);
	return true;
}

// bot_water 2: the escape walked a bot out at the near shore while its path still runs on into the water. Tropical's lake at
// [3088-3300 1105-1205]: the path crosses on water nodes to land, so the escape (which only leaves a swim to a ladder alone)
// takes over, the bot walks out in 0.1-0.9 s, the path sends it back in, and the third STUCK in the water respawns it (V52: 3
// in 9 tropical games, J 3 in 6). The water link it was on costs 8x for every bot, as a learned bad link does (not saved to
// the map's learned file), and the bot plans again from the shore without a STUCK.
static int ws_stat;
static void BOTLIB_WaterShoreLoop(edict_t *self)
{
	bot_t *b = &self->bot;
	const int cur = b->current_node, nxt = b->next_node;
	if (cur == INVALID || nxt == INVALID || cur >= numnodes || nxt >= numnodes || nodes[nxt].type != NODE_WATER)
		return;
	for (int l = 0; l < nodes[cur].num_links; l++)
		if (nodes[cur].links[l].targetNode == nxt)
		{
			nodes[cur].links[l].cost *= 8.0f;
			break;
		}
	ws_stat++;
	if (bot_debug->value)
		gi.dprintf("%s WATER-SHORE walked out at [%.0f %.0f %.0f] with the path still in the water: link %d -> %d costs 8x, planning again (%d)\n",
			self->client->pers.netname, self->s.origin[0], self->s.origin[1], self->s.origin[2], cur, nxt, ws_stat);
	b->goal_node = INVALID;
	b->next_node = INVALID;
	b->node_list_count = 0;
	b->node_travel_time = 0;
	b->node_poi_holding = false;
	b->state = BOT_MOVE_STATE_NAV;
	BOTLIB_StuckReset(b, self->s.origin);
}

// ---------------------------------------------------------------------------
// Water escape. Priority over everything else while swimming (unless an enemy
// is very close): swim to a probed bank point, stay at waterlevel 2, face the
// bank with the VIEW yaw and hold forward until pmove's waterjump fires.
// ---------------------------------------------------------------------------
void BOTLIB_WaterEscape(edict_t *self)
{
	bot_t *b = &self->bot;
	bot_aim_state_t *a = &b->aim;
	if (!IS_ALIVE(self) || self->waterlevel < 2 || !numnodes)
	{
		if (IS_ALIVE(self) && (a->water_exit_valid || a->water_blind) && bot_debug->value)
			gi.dprintf("%s WATER-EXIT left the water at [%.0f %.0f %.0f] (%s), %.1fs after entry\n", self->client->pers.netname,
				self->s.origin[0], self->s.origin[1], self->s.origin[2],
				(self->client->ps.pmove.pm_flags & PMF_TIME_WATERJUMP) ? "waterjump" : "walked/other", a->water_frames * FRAMETIME);
		if ((BOTLIB_WaterBits() & 2) && IS_ALIVE(self) && (a->water_exit_valid || a->water_blind) &&
			!(self->client->ps.pmove.pm_flags & PMF_TIME_WATERJUMP))
			BOTLIB_WaterShoreLoop(self);
		a->water_exit_node = INVALID;
		a->water_exit_valid = false;
		a->water_blind = false;
		wu_until[self - g_edicts] = wu_still[self - g_edicts] = 0;
		if (self->waterlevel == 0) a->dry_frames++; else a->dry_frames = 0;
		if (a->dry_frames > (int)(1.0f * HZ)) a->was_in_water = false;
		return;
	}
	a->dry_frames = 0;
	if (BOTLIB_WaterRouteDeliberate(b) && a->water_frames < (int)(15 * HZ))
	{
		a->water_exit_valid = false;
		a->water_blind = false;
		return;
	}
	if (!a->was_in_water)
	{
		// Entry diagnostic: how did we end up in the water? (only after >1 s dry,
		// so surface bobbing doesn't count as re-entry)
		a->was_in_water = true;
		a->water_exit_next = 0;
		a->water_exit_valid = false;
		if (bot_debug->value)
		{
			int cur = b->current_node, nxt = b->next_node;
			float dz = (cur != INVALID && nxt != INVALID && cur < numnodes && nxt < numnodes) ? nodes[nxt].origin[2] - nodes[cur].origin[2] : 0;
			gi.dprintf("%s WATER-ENTRY at [%.0f %.0f %.0f] state %d cur %d next %d (dz %.0f, nexttype %d) dodge %d ledge %.1fs ago wiggle %d\n",
				self->client->pers.netname, self->s.origin[0], self->s.origin[1], self->s.origin[2], b->state, cur, nxt, dz,
				nxt != INVALID && nxt < numnodes ? nodes[nxt].type : -1, a->dodge_state,
				(level.framenum - a->ledge_jump_frame) * FRAMETIME, b->stuck_wander_time);
		}
	}

	if (BOTLIB_WaterUnpin(self))
		return;

	// pmove started the waterjump: success. Leave the controls alone.
	if (self->client->ps.pmove.pm_flags & PMF_TIME_WATERJUMP)
	{
		if (a->water_exit_valid || a->water_blind)
		{
			if (bot_debug->value)
				gi.dprintf("%s WATER-EXIT waterjump at [%.0f %.0f %.0f] after %.1fs\n", self->client->pers.netname,
					self->s.origin[0], self->s.origin[1], self->s.origin[2], a->water_frames * FRAMETIME);
			a->water_exit_valid = false;
			a->water_blind = false;
		}
		return;
	}

	// bot_water 4: the current carried the bot past its exit, the bank goes on beside it
	if (a->water_exit_valid && wu_side[self - g_edicts] && BOTLIB_WaterUpstream(self, a->water_swim_pos))
		a->water_exit_valid = false;

	if ((!a->water_exit_valid && !a->water_blind) || level.framenum >= a->water_exit_next)
	{
		if (a->water_exit_valid || a->water_blind)
		{
			if (a->water_exit_valid)
				BOTLIB_WaterMarkBad(a);
			if (bot_debug->value)
				gi.dprintf("%s WATER-EXIT candidate timed out at [%.0f %.0f %.0f]\n", self->client->pers.netname,
					self->s.origin[0], self->s.origin[1], self->s.origin[2]);
		}
		BOTLIB_WaterPick(self);
	}
	if (!a->water_exit_valid && !a->water_blind)
		return;

	vec3_t target, dir;
	VectorCopy(a->water_swim_pos, target);
	VectorSubtract(target, self->s.origin, dir);
	dir[2] = 0;
	float dxy = VectorNormalize(dir);

	float yaw = a->water_yaw;
	if (a->water_exit_valid && dxy > 48.f)
		yaw = RAD2DEG(atan2f(dir[1], dir[0])); // face the swim, then the bank on the last stretch
	if (a->water_blind)
		yaw = RAD2DEG(atan2f(dir[1], dir[0]));
	if (dxy <= 48.f && a->water_exit_valid)
	{
		dir[0] = cosf(DEG2RAD(a->water_yaw));
		dir[1] = sinf(DEG2RAD(a->water_yaw));
	}
	dir[2] = 0;
	VectorCopy(dir, b->bi.dir);
	b->bi.speed = SPEED_RUN;
	b->bi.actionflags &= ~(ACTION_HOLDPOS | ACTION_CROUCH);
	if (BOTLIB_WaterRise(self))
		b->bi.actionflags &= ~ACTION_MOVEDOWN;

	// Movement wins over aim unless a fight is on top of us
	if (!(b->see_enemies && b->enemy_dist < 200.f))
	{
		b->bi.viewangles[YAW] = BOTLIB_WaterTurn(b->bi.viewangles[YAW], yaw, 60.f);
		float pitch = 0;
		if (a->water_exit_valid)
		{
			// Pitch steers depth: hold the waterlevel-2 band in front of the bank
			float dz = target[2] - self->s.origin[2];
			pitch = -(dz * 4.0f);
			if (pitch > 40.f) pitch = 40.f;
			if (pitch < -40.f) pitch = -40.f;
		}
		else if (nodes[a->water_exit_node].origin[2] > self->s.origin[2] - 8.f)
			pitch = -30.f;
		b->bi.viewangles[PITCH] = anglemod(pitch);
		VectorClear(b->bi.look_at); // no pending nav look: movement owns the view
	}
	if (self->waterlevel >= 3 || a->water_blind)
		b->bi.actionflags |= ACTION_JUMP; // upmove + forward: back up to waist depth / lift onto a bank
	else
		b->bi.actionflags &= ~ACTION_JUMP;
}

// bot_ledgestep (v185house, default 0), bit 1: the whole-hull trace below is stopped by any stair, so bots hopped up steps they can run.
// Steps the way pmove does (up STEPSIZE, along, down) for 40 u; returns 0 = it can't, else 1 + the risers on the way.
static cvar_t *bot_ledgestep, *bot_ledgestep_b;	// bot_ledgestep_b: team 2's bot_ledgestep for the head-to-head form (-1 = bot_ledgestep)
static int ledgestep(edict_t *self)
{
	if (!bot_ledgestep)
	{
		bot_ledgestep = gi.cvar("bot_ledgestep", "0", 0);
		bot_ledgestep_b = gi.cvar("bot_ledgestep_b", "-1", 0);
	}
	if (bot_ledgestep_b->value >= 0.f && self->client && self->client->resp.team == TEAM2)
		return (int)bot_ledgestep_b->value;
	return (int)bot_ledgestep->value;
}
static int ledge_walkable(edict_t *self, const vec3_t dir)
{
	int risers = 0;
	vec3_t p, up, to, down;
	VectorCopy(self->s.origin, p);
	for (int i = 0; i < 10; i++)
	{
		VectorMA(p, 4.f, dir, to);
		trace_t tr = gi.trace(p, self->mins, self->maxs, to, self, MASK_PLAYERSOLID);
		if (tr.startsolid)
			return 0;
		if (tr.fraction == 1.0f)
			VectorCopy(to, p);
		else
		{
			VectorCopy(p, up); up[2] += STEPSIZE;
			tr = gi.trace(p, self->mins, self->maxs, up, self, MASK_PLAYERSOLID);
			VectorCopy(tr.endpos, up);
			VectorMA(up, 4.f, dir, to);
			tr = gi.trace(up, self->mins, self->maxs, to, self, MASK_PLAYERSOLID);
			if (tr.startsolid || tr.fraction < 1.0f)
				return 0;
			VectorCopy(to, p);
			risers++;
		}
		VectorCopy(p, down); down[2] -= STEPSIZE;
		tr = gi.trace(p, self->mins, self->maxs, down, self, MASK_PLAYERSOLID);
		if (tr.startsolid || tr.fraction == 1.0f || tr.plane.normal[2] < 0.7f)
			return 0;
		VectorCopy(tr.endpos, p);
	}
	return 1 + risers;
}

// bot_ledgestep bit 2: up a stair the frame runs as 4 sub-commands. Pmove climbs one step a command, so one 100 ms command a frame ran
// into the next riser and lost its speed (150 u/s where people's short commands keep 300). Only on the ground, moving the way it wants
// to go, with 40 u of walkable floor and at least two risers ahead, so the longer stops and corners of sub-commands (v101sub) cannot
// carry the bot off anything. Off the ground, in water or on a ladder the rest of the frame is one command again.
qboolean BOTLIB_StairThink(edict_t *self, usercmd_t *ucmd)
{
	const int n = 4;
	if (!(ledgestep(self) & 2) || !self->client || !self->inuse || !IS_ALIVE(self) || !self->groundentity || ucmd->upmove != 0 || self->waterlevel > 0 ||
		self->bot.touching_ladder || self->client->leg_damage || !(self->client->ps.pmove.pm_flags & PMF_ON_GROUND) || BOTLIB_UplinkReplayActive(self))
		return false;
	const float yaw = DEG2RAD(SHORT2ANGLE(ucmd->angles[YAW] + self->client->ps.pmove.delta_angles[YAW]));
	vec3_t dir = { cosf(yaw) * ucmd->forwardmove + sinf(yaw) * ucmd->sidemove, sinf(yaw) * ucmd->forwardmove - cosf(yaw) * ucmd->sidemove, 0.f }, to;
	if (VectorNormalize(dir) < 150.f)
		return false;
	VectorMA(self->s.origin, 32.f, dir, to);
	const trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, to, self, MASK_PLAYERSOLID);
	// a riser of the world: not a slope, a player or a door
	if (tr.fraction == 1.0f || tr.startsolid || tr.plane.normal[2] > 0.1f || tr.ent != world || ledge_walkable(self, dir) < 3)
		return false;
	const float *v = self->velocity;
	if (OnLadder(self) || v[0] * dir[0] + v[1] * dir[1] < 0.8f * hypotf(v[0], v[1]))
		return false;
	vec3_t tmp0, last0;
	VectorCopy(self->bot.tmp_position, tmp0);
	VectorCopy(self->bot.last_position, last0);
	for (int i = 0, left = ucmd->msec; left > 0 && self->inuse && IS_ALIVE(self); i++)
	{
		const qboolean rest = i == n - 1 || !self->groundentity || self->waterlevel > 0 || OnLadder(self);
		usercmd_t c = *ucmd;
		c.msec = rest ? left : BOTLIB_SubMsec(ucmd->msec, i, n);
		left -= c.msec;
		self->client->ps.pmove.pm_time = c.msec / 8;
		botlib_sub_quiet = left > 0;
		ClientThink(self, &c);
		botlib_sub_quiet = false;
	}
	// the stuck tracker's positions, as one command leaves them (BOTLIB_SubThink)
	const qboolean moved = !VectorCompare(self->s.origin, tmp0);
	VectorCopy(!VectorCompare(tmp0, last0) && moved ? tmp0 : last0, self->bot.last_position);
	VectorCopy(moved ? self->s.origin : tmp0, self->bot.tmp_position);
	return true;
}

// ---------------------------------------------------------------------------
// Ledge assist. Autogen links include steps the movement code never jumps
// for: when the next path node is a little higher than us and close, jump
// toward it (repeatedly, like a player tapping jump at a ledge).
// ---------------------------------------------------------------------------
void BOTLIB_LedgeAssist(edict_t *self)
{
	bot_t *b = &self->bot;
	if (!bot_ledgeassist->value) return;
	if (!IS_ALIVE(self) || b->next_node == INVALID || b->next_node >= numnodes) return;
	if (b->see_enemies) return; // no hopping mid-fight
	if (BOTLIB_HopActive(self)) return; // bot_hop: the hop executor decides the jump
	if (self->waterlevel > 1 || b->touching_ladder || !self->groundentity) return;
	if (b->bi.speed <= 0) return;
	float dz = nodes[b->next_node].origin[2] - self->s.origin[2];
	if (dz < STEPSIZE || dz > NODE_MAX_JUMP_HEIGHT + 8) return;
	float dxy = VectorDistanceXY(self->s.origin, nodes[b->next_node].origin);
	if (dxy > 110.f) return;
	if (level.framenum < b->aim.ledge_jump_frame) return;
	// Is there actually something to climb in front of us (blocked at knee height)?
	vec3_t dir, end;
	VectorSubtract(nodes[b->next_node].origin, self->s.origin, dir);
	dir[2] = 0;
	if (VectorNormalize(dir) < 1.f) return;
	VectorMA(self->s.origin, 40.f, dir, end);
	trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
	if (tr.fraction == 1.0f) return; // walkable, no jump needed
	if ((ledgestep(self) & 1) && ledge_walkable(self, dir)) return;
	// A real ledge: blocked at body height but clear once we're up. And there
	// must be floor (not water, not a drop) between here and the node --
	// otherwise this is a gap the autogen linked across and we'd jump into the
	// river (cliff2: 215 water entries in 3 minutes before this check).
	vec3_t up_start, up_end;
	VectorCopy(self->s.origin, up_start); up_start[2] += dz + 4.f;
	VectorMA(up_start, 40.f, dir, up_end);
	tr = gi.trace(up_start, self->mins, self->maxs, up_end, self, MASK_PLAYERSOLID);
	if (tr.fraction < 1.0f || tr.startsolid) return; // it's a wall, not a ledge
	for (float f = 0.33f; f < 1.0f; f += 0.33f)
	{
		vec3_t mid, down;
		VectorMA(self->s.origin, f * dxy, dir, mid);
		mid[2] = nodes[b->next_node].origin[2] + 8.f;
		VectorCopy(mid, down); down[2] -= dz + 64.f;
		tr = gi.trace(mid, NULL, NULL, down, self, MASK_PLAYERSOLID | MASK_WATER);
		if (tr.fraction == 1.0f || (tr.contents & MASK_WATER)) return; // gap or water below
	}
	b->aim.ledge_jump_frame = level.framenum + (int)(0.4f * HZ);
	VectorCopy(dir, b->bi.dir);
	b->bi.speed = SPEED_RUN;
	b->bi.actionflags |= ACTION_JUMP;
	if (bot_debug->value > 1)
		gi.dprintf("%s ledge jump toward node %d (dz %.0f)\n", self->client->pers.netname, b->next_node, dz);
}

// ---------------------------------------------------------------------------
// Blocked links (Q3 avoid-reach). A bot that makes no progress toward its next
// node for a while marks that link temporarily bad for itself and re-paths.
// Separate from the persisted .learn bad links and the stuck watchdog.
// ---------------------------------------------------------------------------
#define LINK_NOPROGRESS_SECONDS 1.5f
#define LINK_NOPROGRESS_FAST    0.8f   // bot_fastrecover
#define LINK_AVOID_SECONDS      6.0f

// bot_afterend: what the switch gave up after a round's end, apart from the bot's own lists, gone when the countdown starts
typedef struct { int from, to, until; qboolean jump; } afterend_link_t;
static afterend_link_t afterend_given[MAX_EDICTS][4];
SEAT_STATE(afterend_given, 0)

qboolean BOTLIB_AfterEndAvoided(const edict_t *ent, int from, int to, qboolean jump)
{
	if (!bot_afterend->value)
		return false;
	const afterend_link_t *g = afterend_given[ent - g_edicts];
	for (int i = 0; i < 4; i++)
		if (g[i].until > level.framenum && g[i].from == from && g[i].to == to && (g[i].jump || !jump))
			return true;
	return false;
}

qboolean BOTLIB_LinkAvoided(edict_t *ent, int from, int to)
{
	if (BOTLIB_AfterEndAvoided(ent, from, to, false))
		return true;
	const bot_aim_state_t *a = &ent->bot.aim;
	for (int i = 0; i < 4; i++)
		if (a->avoid_until[i] > level.framenum && a->avoid_from[i] == from && a->avoid_to[i] == to)
			return true;
	return false;
}

static void link_leave(edict_t *self, int seconds, const char *why);

// Avoid the link the bot is on for a while and re-path
static void link_block(edict_t *self, int seconds, const char *why)
{
	bot_t *b = &self->bot;
	bot_aim_state_t *a = &b->aim;
	int slot = 0;
	for (int i = 1; i < 4; i++)
		if (a->avoid_until[i] < a->avoid_until[slot]) slot = i;
	a->avoid_from[slot] = b->current_node;
	a->avoid_to[slot] = b->next_node;
	a->avoid_until[slot] = level.framenum + seconds * HZ;
	link_leave(self, seconds, why);
}

static void link_leave(edict_t *self, int seconds, const char *why)
{
	bot_t *b = &self->bot;
	if (bot_debug->value)
		gi.dprintf("%s %s link %d -> %d at [%.0f %.0f %.0f], avoiding it for %ds\n", self->client->pers.netname, why,
			b->current_node, b->next_node, self->s.origin[0], self->s.origin[1], self->s.origin[2], seconds);

	DLOG(BOTLIB_DLogGoalEnd(self, "blocked"); BOTLIB_DLogBlocked(self, why, seconds));
	b->aim.prog_next = INVALID;
	int goal = b->goal_node;
	b->node_travel_time = 0;
	if (goal != INVALID && goal < numnodes)
	{
		b->goal_node = INVALID;
		if (BOTLIB_CanGotoNode(self, nodes[goal].nodenum, false))
			return;
	}
	b->goal_node = INVALID;
	b->next_node = INVALID;
	b->node_list_count = 0;
	b->state = BOT_MOVE_STATE_NAV;
}

void BOTLIB_LinkBlock(edict_t *self, int seconds, const char *why)
{
	link_block(self, seconds, why);
}

void BOTLIB_AfterEndBlock(edict_t *self, int seconds, const char *why, qboolean jump)
{
	afterend_link_t *g = afterend_given[self - g_edicts];
	int k = 0;
	for (int i = 1; i < 4; i++)
		if (g[i].until < g[k].until)
			k = i;
	g[k] = (afterend_link_t){ self->bot.current_node, self->bot.next_node, level.framenum + seconds * HZ, jump };
	link_leave(self, seconds, why);
}

static int fall_link_type(int from, int to);

void BOTLIB_LinkLog(edict_t *self)
{
	static int last_cur[MAX_EDICTS], last_next[MAX_EDICTS];
	bot_t *b = &self->bot;
	const int i = self - g_edicts;
	if (!IS_ALIVE(self))
	{
		last_cur[i] = last_next[i] = INVALID;
		return;
	}
	const qboolean valid = b->current_node >= 0 && b->next_node >= 0 && b->current_node < numnodes && b->next_node < numnodes;
	const int lt = valid ? fall_link_type(b->current_node, b->next_node) : -1;
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	if (b->current_node != last_cur[i] || b->next_node != last_next[i])
	{
		last_cur[i] = b->current_node;
		last_next[i] = b->next_node;
		gi.dprintf("LINKLOG %d %d %s %d->%d type %d goal %d at %.0f %.0f %.0f vel %.0f %.0f ground %d\n", level.framenum, i, self->client->pers.netname,
			b->current_node, b->next_node, lt, b->goal_node, self->s.origin[0], self->s.origin[1], self->s.origin[2], sp, self->velocity[2], self->groundentity != NULL);
	}
	const int watch = (int)bot_linklog_node->value;
	if (bot_linklog->value >= 2 && watch >= 0 && watch < numnodes && VectorDistance(self->s.origin, nodes[watch].origin) < 160.f)
		gi.dprintf("LINKTRACE %d %d %s %d->%d type %d at %.0f %.0f %.0f vel %.0f %.0f ground %d state %d speed %.0f flags %x stuck %d wander %d engaged %d see %d\n", level.framenum, i, self->client->pers.netname,
			b->current_node, b->next_node, lt, self->s.origin[0], self->s.origin[1], self->s.origin[2], sp, self->velocity[2], self->groundentity != NULL,
			b->state, b->bi.speed, b->bi.actionflags, (int)b->stuck_wander_time, (int)b->move_wander_time, b->aim.engaged, b->see_enemies);
}

// ---------------------------------------------------------------------------
// bot_noswing: the next node hangs overhead (cloud 39->55), the path aims at its place on the map, one frame carries the bot past
// it and back. In the live round LinkProgress ends that after 0.8 s, in the countdown and after the round's end nothing did (up to
// 7 s). Acts only there; at ACTION the links it gave up are free again.
// ---------------------------------------------------------------------------
#define NOSWING_SIDE	32.f
#define NOSWING_UP		40.f	// a 45 degree slope stays below this within NOSWING_SIDE
#define NOSWING_UP_JUMP	60.f	// no jump from right under it gets this high
#define NOSWING_FRAMES	2
#define NOSWING_REST	(HZ / 2)	// between two new routes

typedef struct
{
	int from, node, frame, n, blocked;
	int given[4][2], given_n;
} noswing_t;
static noswing_t noswing[MAX_EDICTS];
SEAT_STATE(noswing, 0)

static int fall_link_type(int from, int to);

static void noswing_hand_back(edict_t *self, noswing_t *s)
{
	bot_aim_state_t *a = &self->bot.aim;
	for (int g = 0; g < s->given_n; g++)
		for (int i = 0; i < 4; i++)
			if (a->avoid_from[i] == s->given[g][0] && a->avoid_to[i] == s->given[g][1])
				a->avoid_until[i] = 0;
	memset(s, 0, sizeof(*s));
}

void BOTLIB_NoSwing(edict_t *self)
{
	bot_t *b = &self->bot;
	noswing_t *s = &noswing[self - g_edicts];
	const int cur = b->current_node, next = b->next_node;
	if (!teamplay->value || (team_round_going && lights_camera_action <= 0))
	{
		if (s->frame)
			noswing_hand_back(self, s);
		return;
	}
	if (s->frame > level.framenum || !IS_ALIVE(self))	// stamps from an earlier map or life
		memset(s, 0, sizeof(*s));
	if (!IS_ALIVE(self) || b->state != BOT_MOVE_STATE_MOVE || cur == INVALID || next == INVALID || cur >= numnodes || next >= numnodes ||
		self->groundentity != world || self->waterlevel >= 2 || BOTLIB_JumpUpActive(self) ||
		BOTLIB_HopActive(self) || BOTLIB_StrafeJumpActive(self) || BOTLIB_UplinkReplayActive(self) || BOTLIB_ClimbIs(cur, next) || BOTLIB_UplinkIs(cur, next) ||
		(b->touching_ladder && !BOTLIB_HandLadderSide(self)) || b->stuck_wander_time > 0 || b->node_poi_holding ||
		(b->bi.actionflags & (ACTION_HOLDPOS | ACTION_JUMP | ACTION_BOXJUMP | ACTION_MOVEUP)) || b->bi.speed < 100.f ||
		nodes[cur].type == NODE_LADDER || nodes[next].type == NODE_LADDER ||
		nodes[next].type == NODE_PLATFORM || nodes[next].type == NODE_TELEPORTER || nodes[next].type == NODE_JUMPPAD)
		return;
	const int lt = fall_link_type(cur, next);
	if (lt != NODE_MOVE && lt != NODE_JUMP)
		return;
	const float side = VectorDistanceXY(self->s.origin, nodes[next].origin), up = nodes[next].origin[2] - self->s.origin[2];
	if (side >= NOSWING_SIDE || up <= (lt == NODE_JUMP ? NOSWING_UP_JUMP : NOSWING_UP))
		return;
	s->n = s->from == cur && s->node == next && s->frame == level.framenum - 1 ? s->n + 1 : 1;
	s->from = cur;
	s->node = next;
	s->frame = level.framenum;
	if (b->bi.speed > side * HZ * 0.7f)
		b->bi.speed = side * HZ * 0.7f;	// to the spot, not past it (a diagonal command is up to 1.4 times this)
	if (s->n <= NOSWING_FRAMES || level.framenum - s->blocked < NOSWING_REST)
		return;
	s->blocked = level.framenum;
	if (BOTLIB_LinkAvoided(self, cur, next))	// came back while it is still avoided: no other way, another goal
		b->goal_node = INVALID;
	const int g = s->given_n < 4 ? s->given_n++ : 3;
	s->given[g][0] = cur;
	s->given[g][1] = next;
	link_block(self, LINK_AVOID_SECONDS, "UNDERNODE");
	b->bi.speed = 0;	// this frame's move was made for the link
}

// ---------------------------------------------------------------------------
// bot_afterend: the model decides nothing once the round is over, yet its last answer stayed the next goal: a bot that had reached it got
// it back every frame and ran to and fro over it until the countdown. And LinkProgress stopped with the round, so a next node out of
// reach held the bot as long. A jump up was planned but its commands rested with the round, so the bot ran to and fro under the edge
// and the plan kept LinkProgress off the link. What is given up here is free again before the countdown's first route; what a bot gives
// up after the end without the switch stays as it is.
// ---------------------------------------------------------------------------
static int afterend_round;	// last frame of a live round in this game, 0 = none yet

qboolean BOTLIB_AfterEnd(int bit)
{
	return ((int)bot_afterend->value & bit) && teamplay->value && !team_round_going && lights_camera_action <= 0 && team_game_going &&
		afterend_round > 0 && afterend_round <= level.framenum;
}

void BOTLIB_AfterEndFrame(edict_t *self)
{
	if (!teamplay->value || !team_game_going || afterend_round > level.framenum)	// another game or map
		afterend_round = 0;
	if (team_round_going && lights_camera_action <= 0)
		afterend_round = level.framenum;
	if (!BOTLIB_AfterEnd(2 | 4))
		memset(afterend_given[self - g_edicts], 0, sizeof(afterend_given[0]));
}

void BOTLIB_LinkProgress(edict_t *self)
{
	bot_t *b = &self->bot;
	bot_aim_state_t *a = &b->aim;

	qboolean track = IS_ALIVE(self) && b->state == BOT_MOVE_STATE_MOVE && b->current_node != INVALID && b->next_node != INVALID &&
		b->current_node < numnodes && b->next_node < numnodes && self->groundentity && self->waterlevel < 2 &&
		(!b->touching_ladder || BOTLIB_HandLadderSide(self)) && !BOTLIB_JumpUpActive(self) && b->stuck_wander_time <= 0 && !b->node_poi_holding && !(b->bi.actionflags & ACTION_HOLDPOS) &&
		b->bi.speed >= 100.f && !(a->engaged && b->see_enemies) &&
		nodes[b->next_node].type != NODE_LADDER && nodes[b->next_node].type != NODE_PLATFORM &&
		nodes[b->next_node].type != NODE_TELEPORTER && nodes[b->current_node].type != NODE_LADDER &&
		(!(teamplay->value && (!team_round_going || lights_camera_action > 0)) || BOTLIB_AfterEnd(2));
	if (!track)
	{
		a->prog_next = INVALID;
		return;
	}

	float dist = VectorDistance(self->s.origin, nodes[b->next_node].origin);
	if (a->prog_next != b->next_node)
	{
		a->prog_next = b->next_node;
		a->prog_best = dist;
		a->prog_frame = level.framenum;
		return;
	}
	if (dist < a->prog_best - 8.f)
	{
		a->prog_best = dist;
		a->prog_frame = level.framenum;
		return;
	}
	if ((level.framenum - a->prog_frame) < (int)((bot_fastrecover->value || BOTLIB_IntentOn() ? LINK_NOPROGRESS_FAST : LINK_NOPROGRESS_SECONDS) * HZ))
		return;

	if (BOTLIB_AfterEnd(2))
		BOTLIB_AfterEndBlock(self, LINK_AVOID_SECONDS, "BLOCKED", false);
	else
		link_block(self, LINK_AVOID_SECONDS, "BLOCKED");
}


// bot_ladderstall (#320): LinkProgress skips ladders. On urban2 bots climb the south face of the ladder at
// (-276,1348) while the path's rungs (2204..2209) are on its north face; the z 384 slab caps the south face at
// z ~352 and they bob there 10-30 s. No height gained toward a higher ladder node for 2 s avoids the link and
// re-paths, with the link priced out. Kept per climb, not per next node: the bob walks next back and forth
// between rungs. A fall of 64 u restarts the climb (the bob
// itself spans ~60 u).
#define LADDER_STALL_SECONDS 2.0f
#define LADDER_STALL_AVOID   20
// bot_ladderstall 2: a second stall into the same rung within 6 s means every route to the goal climbs it
// (urban2 2207->2208 re-picked every ~2 s). The rung is cut from this bot's graph for 15 s, so goals only
// reached through it fail CanGotoNode and the goal code picks another, and the bot climbs down for up to 3 s.
#define LADDER_STALL_REPEAT  6
#define LADDER_STALL_BLOCK   15
#define LADDER_STALL_DOWN    3

typedef struct
{
	qboolean on;
	int frame, from, to, until;
	float best;
	int fire_frame, fire_to, block_to, block_until, down_until;
} ladder_stall_t;
static ladder_stall_t ladder_stall[MAX_EDICTS];
SEAT_STATE(ladder_stall, 0)

qboolean BOTLIB_LadderStallBlocked(edict_t *ent, int from, int to)
{
	const ladder_stall_t *s = &ladder_stall[ent - g_edicts];
	return ((int)bot_ladderstall->value & 2) && s->block_until > level.framenum &&
		s->block_until - level.framenum <= LADDER_STALL_BLOCK * HZ && s->block_to == to && from != to;
}

void BOTLIB_LadderStallCmd(edict_t *self, usercmd_t *ucmd)
{
	ladder_stall_t *s = &ladder_stall[self - g_edicts];
	if (!((int)bot_ladderstall->value & 2) || s->down_until <= level.framenum)
		return;
	if (!IS_ALIVE(self) || self->groundentity || self->waterlevel > 1 || s->down_until - level.framenum > LADDER_STALL_DOWN * HZ ||
		(self->bot.aim.engaged && self->bot.see_enemies))
	{
		s->down_until = 0;
		return;
	}
	// pmove: on a ladder with the view level and no forward move, upmove < 0 climbs down at 200 u/s
	ucmd->angles[PITCH] = 0;
	self->bot.bi.viewangles[PITCH] = 0;
	ucmd->forwardmove = 0;
	ucmd->sidemove = 0;
	ucmd->upmove = -400;
}

// A x30 avoid still re-picks the same rungs when every way up is a ladder (urban2: next 2208 again 2 s later)
qboolean BOTLIB_LadderStallAvoided(edict_t *ent, int from, int to)
{
	const ladder_stall_t *s = &ladder_stall[ent - g_edicts];
	return bot_ladderstall->value && s->until > level.framenum && s->until - level.framenum <= LADDER_STALL_AVOID * HZ &&
		s->from == from && s->to == to;
}

void BOTLIB_LadderStall(edict_t *self)
{
	if (!bot_ladderstall->value)
		return;
	bot_t *b = &self->bot;
	ladder_stall_t *s = &ladder_stall[self - g_edicts];
	qboolean track = IS_ALIVE(self) && b->state == BOT_MOVE_STATE_MOVE && b->current_node != INVALID && b->next_node != INVALID &&
		b->current_node < numnodes && b->next_node < numnodes && (b->touching_ladder || OnLadder(self)) &&
		nodes[b->next_node].type == NODE_LADDER && nodes[b->next_node].origin[2] > self->s.origin[2] + 8.f && self->waterlevel < 2 &&
		!b->node_poi_holding && !(b->bi.actionflags & ACTION_HOLDPOS) && !(b->aim.engaged && b->see_enemies) &&
		!(teamplay->value && (!team_round_going || lights_camera_action > 0));
	if (!track)
	{
		s->on = false;
		return;
	}
	if (!s->on || self->s.origin[2] > s->best + 8.f || self->s.origin[2] < s->best - 64.f)
	{
		s->on = true;
		s->best = self->s.origin[2];
		s->frame = level.framenum;
		return;
	}
	if (level.framenum - s->frame < (int)(LADDER_STALL_SECONDS * HZ))
		return;
	s->on = false;
	if (bot_debug->value)
	{
		vec3_t up;
		VectorCopy(self->s.origin, up);
		up[2] += 8.f;
		trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, up, self, MASK_PLAYERSOLID);
		gi.dprintf("%s LADDERSTALL no height for %.1fs at [%.0f %.0f %.0f] best z %.0f next %d at [%.0f %.0f %.0f] head %s\n", self->client->pers.netname,
			LADDER_STALL_SECONDS, self->s.origin[0], self->s.origin[1], self->s.origin[2], s->best, b->next_node, nodes[b->next_node].origin[0],
			nodes[b->next_node].origin[1], nodes[b->next_node].origin[2], tr.fraction < 1.f || tr.startsolid ? "blocked" : "clear");
	}
	s->from = b->current_node;
	s->to = b->next_node;
	s->until = level.framenum + LADDER_STALL_AVOID * HZ;
	const qboolean repeat = ((int)bot_ladderstall->value & 2) && s->fire_to == b->next_node && s->fire_frame <= level.framenum &&
		level.framenum - s->fire_frame <= LADDER_STALL_REPEAT * HZ;
	s->fire_frame = level.framenum;
	s->fire_to = b->next_node;
	if (repeat)
	{
		s->block_to = b->next_node;
		s->block_until = level.framenum + LADDER_STALL_BLOCK * HZ;
		s->down_until = level.framenum + LADDER_STALL_DOWN * HZ;
		if (bot_debug->value)
			gi.dprintf("%s LADDERSTALL repeat at [%.0f %.0f %.0f] link %d -> %d goal %d: rung %d cut for %ds, climbing down\n", self->client->pers.netname,
				self->s.origin[0], self->s.origin[1], self->s.origin[2], b->current_node, b->next_node, b->goal_node, b->next_node, LADDER_STALL_BLOCK);
		// The goal is dropped: link_block keeps it only when CanGotoNode still finds a way without the rung
	}
	link_block(self, LADDER_STALL_AVOID, "LADDERSTALL");
}

// bot_spinstall: the stuck sampler takes a long run that ends where it began for a fight's goal flips (bot_stuckmoving).
// Without an enemy it is a bot shaking on one spot: 2.5 s at a run inside 72 u.
#define SPIN_SECONDS 2.5f
#define SPIN_BOX     72.f
#define SPIN_RUN     300.f
#define SPIN_QUIET   3.0f
typedef struct { vec3_t lo, hi, last, at; float run; int start, seen, flips, cur, next, fired, enemy; } spin_t;
static spin_t spin_st[MAX_EDICTS];
SEAT_STATE(spin_st, 0)

void BOTLIB_SpinStall(edict_t *self)
{
	if (!bot_spinstall->value)
		return;
	bot_t *b = &self->bot;
	spin_t *s = &spin_st[self - g_edicts];
	const int now = level.framenum;
	if (s->start > now || s->seen > now || s->fired > now || s->enemy > now)	// a new map
		memset(s, 0, sizeof(*s));
	// What came of it, 3 s after the line
	if (s->fired && now - s->fired == 3 * HZ)
	{
		if (bot_debug->value)
			gi.dprintf("%s SPINSTALL after 3 s: net %.0f u alive %d enemy %d link %d -> %d\n", self->client->pers.netname, VectorDistance(self->s.origin, s->at),
				IS_ALIVE(self), b->see_enemies, b->current_node, b->next_node);
		s->fired = 0;
	}
	if (b->see_enemies || b->aim.engaged || (b->aim.heard_frame && b->aim.heard_frame <= now && now - b->aim.heard_frame < (int)(SPIN_QUIET * HZ)))
		s->enemy = now;
	const qboolean track = IS_ALIVE(self) && b->state == BOT_MOVE_STATE_MOVE && self->waterlevel < 2 && !OnLadder(self) && b->stuck_wander_time <= 0 &&
		!(s->enemy && now - s->enemy < (int)(SPIN_QUIET * HZ)) && !self->client->bandaging && !b->node_poi_holding && !(b->bi.actionflags & ACTION_HOLDPOS) &&
		b->aim.overwatch_until <= now && b->aim.position_hold_until <= now && !BOTLIB_IntentHolding(self) && !BOTLIB_ModelAdvHolds(self) &&
		!(teamplay->value && (!team_round_going || lights_camera_action > 0));
	qboolean fresh = !track || !s->start || now - s->seen > 1;
	if (!fresh)
	{
		for (int i = 0; i < 3; i++)
		{
			s->lo[i] = min(s->lo[i], self->s.origin[i]);
			s->hi[i] = max(s->hi[i], self->s.origin[i]);
		}
		s->run += VectorDistanceXY(self->s.origin, s->last);
		s->flips += b->current_node != s->cur || b->next_node != s->next;
		fresh = s->hi[0] - s->lo[0] > SPIN_BOX || s->hi[1] - s->lo[1] > SPIN_BOX || s->hi[2] - s->lo[2] > SPIN_BOX;
	}
	if (fresh)
	{
		VectorCopy(self->s.origin, s->lo);
		VectorCopy(self->s.origin, s->hi);
		s->start = track ? now : 0;
		s->run = 0;
		s->flips = 0;
	}
	VectorCopy(self->s.origin, s->last);
	s->cur = b->current_node;
	s->next = b->next_node;
	s->seen = now;
	if (!track || now - s->start < (int)(SPIN_SECONDS * HZ))
		return;
	if (s->run >= SPIN_RUN)
	{
		if (bot_debug->value)
			gi.dprintf("%s SPINSTALL ran %.0f u in %.1f s inside %.0f x %.0f u at [%.0f %.0f %.0f] link %d -> %d goal %d links %d\n", self->client->pers.netname, s->run,
				(now - s->start) * FRAMETIME, s->hi[0] - s->lo[0], s->hi[1] - s->lo[1], self->s.origin[0], self->s.origin[1], self->s.origin[2], s->cur, s->next, b->goal_node, s->flips);
		s->fired = now;
		VectorCopy(self->s.origin, s->at);
		if (((int)bot_spinstall->value & 2) && s->cur != INVALID && s->next != INVALID && s->cur < numnodes && s->next < numnodes)
			link_block(self, (int)LINK_AVOID_SECONDS, "SPINSTALL");
	}
	s->start = 0;
}

// ---------------------------------------------------------------------------
// Fall damage accounting (bot_debug): where the bot left the ground and which
// movement code was driving at that moment.
// ---------------------------------------------------------------------------
typedef struct
{
	const char *why, *mode;
	int dmg, frame, cur, next, lt;
	short fwd, side, up;
	qboolean post;
	float speed;
} fall_why_t;

typedef struct
{
	vec3_t ground, from, vel;
	float yaw;
	qboolean air;
	char src[40];
	char subtag[24];	// bot_subcmd: the take-off frame's sub-command state
	int hp_lost, events;
	// bot_debug (BOTFALLWHY): FallGuard's decision and the move on the latest grounded frame, its copy
	// taken at takeoff (the landing frame's think can run before the damage), and the last frame on a ladder
	fall_why_t g, t, lad;
	vec3_t lad_org;
	// bot_lipguard 8: grounded on a ladder brush off ladder paths (the latest grounded frame, then at takeoff) and the takeoff frame
	qboolean lip_ground, lip_takeoff;
	int air_frame;
	qboolean air_free;	// left the ground while falls did no damage (LCA, spawn shield): " cd 1" on BOTFALL
	qboolean air_hurt;	// the landing of this air phase took fall damage (P_FallingDamage runs before the next FallTrack sees the ground)
} fall_t;

typedef struct
{
	int frame, dmg;
	const char *why;
	short fwd, side, up;
} guard_note_t;
static guard_note_t guard_note[MAX_EDICTS];
SEAT_STATE(guard_note, 0)
static fall_t fall_st[MAX_EDICTS];
SEAT_STATE(fall_st, 0)

// bot_debug: the last FALLHIST_N frames before each move (origin, velocity, ground, the guard's word, the command, the layer's tag of
// the frame before), printed as one BOTFALLHIST line with every BOTFALL (v101sub: where sub-stepped frames take bots over edges)
#define FALLHIST_N 24
typedef struct
{
	int frame;
	short o[3], v[3], cmd[3];
	char ground;
	const char *why;
	char tag[16];
} fallhist_t;
static fallhist_t fallhist[MAX_EDICTS][FALLHIST_N];
SEAT_STATE(fallhist, 0)

// bot_debug: mean ground speed of live bots and the share of their moving ground frames (over 100 u/s) whose command is empty,
// printed every 30 s (v101sub: where 25 ms sub-commands lose speed)
static double spd_sum, spd_n, zero_mv, mv_n;
static int spd_next;
static void spd_note(edict_t *self, const usercmd_t *ucmd)
{
	if (!IS_ALIVE(self) || (teamplay->value && (!team_round_going || lights_camera_action > 0)))
		return;
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	spd_sum += sp, spd_n++;
	if (self->groundentity && sp > 100.f)
	{
		mv_n++;
		if (!ucmd->forwardmove && !ucmd->sidemove)
			zero_mv++;
	}
	if (level.framenum >= spd_next)
	{
		if (spd_next && spd_n > 0)
			gi.dprintf("BOTSPEED mean %.1f u/s over %.0f bot-frames; empty commands in %.2f%% of moving ground frames\n", spd_sum / spd_n, spd_n, mv_n > 0 ? 100.0 * zero_mv / mv_n : 0.0);
		spd_sum = spd_n = zero_mv = mv_n = 0;
		spd_next = level.framenum + 30 * HZ;
	}
}

static void fallhist_note(edict_t *self, const usercmd_t *ucmd)
{
	spd_note(self, ucmd);
	const int ei = (int)(self - g_edicts);
	fallhist_t *h = &fallhist[ei][level.framenum % FALLHIST_N];
	h->frame = level.framenum;
	for (int i = 0; i < 3; i++)
	{
		h->o[i] = (short)self->s.origin[i];
		h->v[i] = (short)self->velocity[i];
	}
	h->cmd[0] = ucmd->forwardmove;
	h->cmd[1] = ucmd->sidemove;
	h->cmd[2] = ucmd->upmove;
	h->ground = self->groundentity ? 'g' : (self->waterlevel > 0 ? 'w' : 'a');
	h->why = guard_note[ei].frame == level.framenum ? guard_note[ei].why : "-";
	BOTLIB_SubTag(self, level.framenum - 1, h->tag, sizeof(h->tag));
}

static void fallhist_print(edict_t *self)
{
	const int ei = (int)(self - g_edicts);
	char buf[4096];
	size_t n = 0;
	for (int k = FALLHIST_N - 1; k >= 0 && n < sizeof(buf) - 160; k--)
	{
		const fallhist_t *h = &fallhist[ei][(level.framenum - k + FALLHIST_N * 16) % FALLHIST_N];
		if (h->frame != level.framenum - k)
			continue;
		n += snprintf(buf + n, sizeof(buf) - n, " | %d %c %d %d %d v %d %d %d c %d %d %d %s t %s", -k, h->ground, h->o[0], h->o[1], h->o[2],
			h->v[0], h->v[1], h->v[2], h->cmd[0], h->cmd[1], h->cmd[2], h->why ? h->why : "?", h->tag);
	}
	buf[n] = 0;
	gi.dprintf("%s BOTFALLHIST%s\n", self->client->pers.netname, buf);
}

static int fall_link_type(int a, int b)
{
	if (a == INVALID || b == INVALID || a >= numnodes || b >= numnodes)
		return -1;
	for (int i = 0; i < nodes[a].num_links; i++)
		if (nodes[a].links[i].targetNode == b)
			return nodes[a].links[i].targetNodeType;
	return -1;
}

static int lvl_frames, lvl_upper, lvl_next;
static float lvl_split;
static char lvl_map[64];

static void fall_level_stats(edict_t *self)
{
	if (!IS_ALIVE(self) || (teamplay->value && (!team_round_going || lights_camera_action > 0)))
		return;
	if (strcmp(lvl_map, level.mapname))
	{
		Q_strlcpy(lvl_map, level.mapname, sizeof(lvl_map));
		float lo = 1e9f, hi = -1e9f;
		for (int i = 0; i < numnodes; i++)
			if (nodes[i].inuse && nodes[i].type == NODE_MOVE)
			{
				if (nodes[i].origin[2] < lo) lo = nodes[i].origin[2];
				if (nodes[i].origin[2] > hi) hi = nodes[i].origin[2];
			}
		lvl_split = lo + 96.f;
		lvl_frames = lvl_upper = 0;
	}
	lvl_frames++;
	if (self->s.origin[2] > lvl_split)
		lvl_upper++;
	if (bot_debug->value && level.framenum >= lvl_next)
	{
		if (lvl_next && lvl_frames)
			gi.dprintf("BOTLIB_LEVEL STATS: %d%% of live round time above z %.0f (%d of %d bot-frames)\n", lvl_upper * 100 / lvl_frames, lvl_split, lvl_upper, lvl_frames);
		lvl_next = level.framenum + 30 * HZ;
	}
}

static void fall_why_note(edict_t *self, const usercmd_t *ucmd, fall_why_t *w)
{
	bot_t *b = &self->bot;
	const guard_note_t *g = &guard_note[self - g_edicts];
	const qboolean now = g->frame == level.framenum;
	w->why = now ? g->why : "not-run";
	w->dmg = now ? g->dmg : 0;
	w->frame = level.framenum;
	w->mode = BOTLIB_ModeName(self);
	w->cur = b->current_node;
	w->next = b->next_node;
	w->lt = fall_link_type(b->current_node, b->next_node);
	w->fwd = ucmd->forwardmove;
	w->side = ucmd->sidemove;
	w->up = ucmd->upmove;
	w->post = now && (g->fwd != ucmd->forwardmove || g->side != ucmd->sidemove || g->up != ucmd->upmove);
	w->speed = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
}

// bot_lipguard 8: a ladder brush under the feet or beside them within 48 u (wizs's beam is a lone 16 u bridge the bot
// stands on). Point traces down from the ring: a brush's own contents, where pointcontents gives the leaf's (solid only).
// The tall probe only looks along the view, which a fight turns away from the beam.
static qboolean lip_near(edict_t *self)
{
	for (int k = 0; k < 8; k++)
	{
		const float y = DEG2RAD(k * 45.f);
		for (float d = 0; d <= 48.f; d += 16.f)
		{
			vec3_t a = { self->s.origin[0] + cosf(y) * d, self->s.origin[1] + sinf(y) * d, self->s.origin[2] + self->mins[2] + 2.f };
			vec3_t z = { a[0], a[1], a[2] - 16.f };
			const trace_t tr = gi.trace(a, NULL, NULL, z, self, MASK_PLAYERSOLID);
			if (tr.fraction < 1.f && (tr.contents & CONTENTS_LADDER))
				return true;
		}
	}
	return false;
}

void BOTLIB_FallTrack(edict_t *self, const usercmd_t *ucmd)
{
	fall_t *f = &fall_st[self - g_edicts];
	bot_t *b = &self->bot;
	fall_level_stats(self);
	if (bot_debug->value)
		fallhist_note(self, ucmd);
	BOTLIB_NAV_CountdownPrint();
	BOTLIB_NAV_CountdownTick(self);
	BOTLIB_ModelCdDropTick(self, f->air && self->groundentity && self->waterlevel == 0 && f->air_free, f->from[2] - self->s.origin[2], f->air_hurt, f->air_frame);
	if (self->groundentity || self->waterlevel > 0)
	{
		VectorCopy(self->s.origin, f->ground);
		f->air = false;
		f->lip_ground = ((int)bot_lipguard->value & 8) && lip_near(self) && !OnLadder(self) && b->current_node != INVALID && b->next_node != INVALID && b->current_node >= 0 && b->next_node >= 0 &&
			b->current_node < numnodes && b->next_node < numnodes && nodes[b->current_node].type != NODE_LADDER && nodes[b->next_node].type != NODE_LADDER;
		if (bot_debug->value)
			fall_why_note(self, ucmd, &f->g);
		return;
	}
	if (bot_debug->value && (b->touching_ladder || OnLadder(self)))
	{
		fall_why_note(self, ucmd, &f->lad);
		VectorCopy(self->s.origin, f->lad_org);
	}
	if (f->air)
		return;
	f->air = true;
	f->lip_takeoff = f->lip_ground;
	f->air_frame = level.framenum;
	f->air_free = (teamplay->value && lights_camera_action > 0) || self->client->uvTime > 0;
	f->air_hurt = false;
	f->t = f->g;
	VectorCopy(f->ground, f->from);
	VectorCopy(self->velocity, f->vel);
	f->yaw = self->s.angles[YAW];
	const char *src = "walk";
	int lt = fall_link_type(b->current_node, b->next_node);
	if (BOTLIB_StrafeJumpActive(self)) src = "strafe-chain";
	else if (b->stuck_wander_time > 0) src = "stuck-wiggle";
	else if (b->aim.engaged || b->see_enemies) src = "combat";
	else if (b->move_wander_time > 0 || b->state != BOT_MOVE_STATE_MOVE) src = "wander";
	else if (level.framenum - BOTLIB_AvoidFrame(self) < HZ / 2) src = "avoid";
	else if (level.framenum - BOTLIB_StringPullFrame(self) < HZ) src = "string-pull";
	else if (lt == NODE_STAND_DROP || lt == NODE_CROUCH_DROP || lt == NODE_UNSAFE_DROP) src = "drop-link";
	else if (lt == NODE_JUMP || lt == NODE_JUMPPAD) src = "jump-link";
	else if (lt == NODE_LADDER || lt == NODE_LADDER_UP || lt == NODE_LADDER_DOWN) src = "ladder-link";
	snprintf(f->src, sizeof(f->src), "%s(link %d %d->%d)", src, lt, b->current_node, b->next_node);
	BOTLIB_SubTag(self, level.framenum - 1, f->subtag, sizeof(f->subtag));
}

void BOTLIB_NoteFall(edict_t *self, float delta, int damage)
{
	// A corpse landing is no fall. Not IS_ALIVE: live teamplay bots are non-solid in the countdown
	if (self->deadflag != DEAD_NO)
		return;
	// bot_pdrop 4: the landing of an intended people's drop logs BOTPDROP (botlib_pdrop.c), not BOTFALL
	if (BOTLIB_PDropLanded(self, damage))
		return;
	fall_t *f = &fall_st[self - g_edicts];
	f->events++;
	DLOG(BOTLIB_DLogFell(self, f->src, f->from, damage));
	f->hp_lost += damage;
	f->air_hurt = true;
	int cn = self->bot.current_node < numnodes ? self->bot.current_node : -1, nn = self->bot.next_node < numnodes ? self->bot.next_node : -1;
	char tag[64];
	BOTLIB_ModelMoveTag(self, tag, sizeof(tag));
	if (bot_debug->value)
		gi.dprintf("%s BOTFALL %d hp (total %d, %d events) from [%.0f %.0f %.0f] to [%.0f %.0f %.0f] drop %.0f via %s [vel %.0f %.0f %.0f yaw %.0f cur %.0f %.0f %.0f next %.0f %.0f %.0f]%s cd %d sub %s\n", self->client->pers.netname, damage, f->hp_lost, f->events,
			f->from[0], f->from[1], f->from[2], self->s.origin[0], self->s.origin[1], self->s.origin[2], f->from[2] - self->s.origin[2], f->src, f->vel[0], f->vel[1], f->vel[2], f->yaw,
			cn >= 0 ? nodes[cn].origin[0] : 0, cn >= 0 ? nodes[cn].origin[1] : 0, cn >= 0 ? nodes[cn].origin[2] : 0, nn >= 0 ? nodes[nn].origin[0] : 0, nn >= 0 ? nodes[nn].origin[1] : 0, nn >= 0 ? nodes[nn].origin[2] : 0, tag, f->air_free, f->subtag);
	if (bot_debug->value)
		fallhist_print(self);
	if (bot_debug->value && f->t.why)
	{
		const fall_why_t *t = &f->t, *l = &f->lad;
		gi.dprintf("%s BOTFALLWHY guard %s (eval %d hp) mode %s speed %.0f cmd %d %d %d%s link %d %d->%d, last ground %d frames before the land\n", self->client->pers.netname, t->why, t->dmg,
			t->mode ? t->mode : "?", t->speed, t->fwd, t->side, t->up, t->post ? " (changed after guard)" : "", t->lt, t->cur, t->next, level.framenum - t->frame);
		if (l->why && l->frame > t->frame)
			gi.dprintf("%s BOTFALLLADDER left a ladder at [%.0f %.0f %.0f] %d frames before the land: guard %s mode %s speed %.0f cmd %d %d %d%s link %d %d->%d\n", self->client->pers.netname,
				f->lad_org[0], f->lad_org[1], f->lad_org[2], level.framenum - l->frame, l->why, l->mode ? l->mode : "?", l->speed, l->fwd, l->side, l->up, l->post ? " (changed after guard)" : "", l->lt, l->cur, l->next);
	}
}

// ---------------------------------------------------------------------------
// bot_ladderback: going down a ladder from its top. Walking at the top node carries the hull past
// the lip facing any way, and only a 1 u probe along the view yaw holds a bot on a ladder, so nearly
// every attempt is a free fall (wizs 2218->2217 and 2203->2202: 432 u, 100 hp; tokyo 1850->1849, 1806->1805). Face the rungs, back over the lip, and in the
// first frames of the drop close the gap to the rungs. Last word on the usercmd, as FallGuard is.
// ---------------------------------------------------------------------------
#define LADDERBACK_NEAR 64.f
#define LADDERBACK_REACH 24.f

typedef struct
{
	int node;
	qboolean found, active;
	float yaw, lip;
} ladderback_t;
static ladderback_t ladderback_st[MAX_EDICTS];
SEAT_STATE(ladderback_st, 0)
static int ladderback_starts, ladderback_grabs, laddercatch_steers;

// The rungs' facing, from where the graph says a climber hangs
static qboolean ladderback_face(edict_t *self, ladderback_t *st, int node)
{
	if (st->node == node)
		return st->found;
	st->node = node;
	st->found = false;
	// Second pass starts each trace 4 u back: a node whose hull is flush with the rungs (tokyo 1849, 16 u
	// off the face) counts as inside the brush (d1 == 0), so every trace from the node itself is startsolid
	for (int pass = 0; pass < 2 && !st->found; pass++)
	{
		const float back = pass ? 4.f : 0.f;
		for (int k = 0; k < 16 && !st->found; k++)
		{
			const float y = DEG2RAD(k * 22.5f), c = cosf(y), s = sinf(y);
			vec3_t start = { nodes[node].origin[0] - c * back, nodes[node].origin[1] - s * back, nodes[node].origin[2] };
			vec3_t end = { nodes[node].origin[0] + c * LADDERBACK_REACH, nodes[node].origin[1] + s * LADDERBACK_REACH, nodes[node].origin[2] };
			trace_t tr = gi.trace(start, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
			if (tr.fraction < 1.0f && !tr.startsolid && (tr.contents & CONTENTS_LADDER))
			{
				st->yaw = RAD2DEG(atan2f(-tr.plane.normal[1], -tr.plane.normal[0]));
				st->found = true;
			}
		}
	}
	return st->found;
}

static void ladderback_cmd(usercmd_t *ucmd, float yaw, const vec3_t wish, float speed)
{
	const float c = cosf(DEG2RAD(yaw)), s = sinf(DEG2RAD(yaw));
	ucmd->forwardmove = (wish[0] * c + wish[1] * s) * speed;
	ucmd->sidemove = (wish[0] * s - wish[1] * c) * speed;
	ucmd->upmove = 0;
}

void BOTLIB_LadderBack(edict_t *self, usercmd_t *ucmd)
{
	if (!bot_ladderback->value || !IS_ALIVE(self))
		return;
	bot_t *b = &self->bot;
	ladderback_t *st = &ladderback_st[self - g_edicts];
	const int cur = b->current_node, next = b->next_node;
	if (self->waterlevel > 1 || b->state != BOT_MOVE_STATE_MOVE || cur == INVALID || next == INVALID || cur >= numnodes || next >= numnodes ||
		nodes[next].type != NODE_LADDER || nodes[next].origin[2] >= nodes[cur].origin[2] - 1.f || self->s.origin[2] <= nodes[next].origin[2] - 40.f ||
		VectorDistanceXY(self->s.origin, nodes[next].origin) > LADDERBACK_NEAR || !ladderback_face(self, st, next))
	{
		st->active = false;
		return;
	}
	const float yaw = st->yaw;
	vec3_t face = { cosf(DEG2RAD(yaw)), sinf(DEG2RAD(yaw)), 0 }, to, end;

	if (self->groundentity)
	{
		if (self->s.origin[2] <= nodes[next].origin[2] + 8.f)
		{
			st->active = false;
			return;
		}
		VectorSubtract(nodes[next].origin, self->s.origin, to);
		to[2] = 0;
		const float dist = VectorNormalize(to);
		// In a fight the view stays on the enemy and the bot stays on the floor; bot_ladderlip 1 (#314): it mounts, since
		// standing at the lip held it STUCK there or left it to be knocked over the edge (wizs 1228->2189->2188)
		const qboolean fight = b->see_enemies || b->aim.engaged;
		if (fight && !((int)bot_ladderlip->value & 1))
		{
			if (dist < LADDERBACK_REACH)
				ucmd->forwardmove = ucmd->sidemove = 0;
			return;
		}
		st->lip = self->s.origin[2];
		if (!st->active)
		{
			st->active = true;
			ladderback_starts++;
			if (bot_debug->value)
				gi.dprintf("%s LADDERBACK ent %d start at [%.0f %.0f %.0f] link %d->%d yaw %.0f, %d starts %d grabs\n", self->client->pers.netname, (int)(self - g_edicts),
					self->s.origin[0], self->s.origin[1], self->s.origin[2], cur, next, yaw, ladderback_starts, ladderback_grabs);
			if (fight && bot_debug->value)
				gi.dprintf("%s LADDERLIP mount at [%.0f %.0f %.0f] link %d->%d dist %.0f\n", self->client->pers.netname,
					self->s.origin[0], self->s.origin[1], self->s.origin[2], cur, next, dist);
		}
		const float step = 720.f * FRAMETIME;
		float diff = anglemod(yaw - self->s.angles[YAW] + 180.f) - 180.f;
		const qboolean facing = fabsf(diff) <= 15.f;
		if (diff > step) diff = step;
		else if (diff < -step) diff = -step;
		const float view = anglemod(self->s.angles[YAW] + diff);
		ucmd->angles[YAW] = ANGLE2SHORT(view);
		ucmd->angles[PITCH] = 0;
		b->bi.viewangles[YAW] = view;
		b->bi.viewangles[PITCH] = 0;
		// Wait short of the lip until turned; on the node itself the only way left is backwards
		if (!facing && dist < 12.f)
			VectorClear(to);
		else if (dist < 2.f)
			VectorScale(face, -1.f, to);
		// bot_laddercatch: at 10 Hz a 100 u/s walk moves 10 u a frame and carries the hull past the rung's xy; slow down to it
		float pace = 100.f;
		if (bot_laddercatch->value && dist >= 2.f && dist * HZ < pace)
			pace = dist * HZ > 20.f ? dist * HZ : 20.f;
		ladderback_cmd(ucmd, view, to, pace);
		ucmd->buttons &= ~BUTTON_ATTACK;
		return;
	}

	// Off the lip: hold the rungs. The climb itself runs on OnLadder, which reads s.angles
	const float reach = st->active ? BOTLIB_HandReach(self) : LADDERBACK_REACH;
	VectorMA(self->s.origin, reach, face, end);
	trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
	if (self->velocity[2] < -250.f)
		return;
	if (tr.fraction >= 1.0f || !(tr.contents & CONTENTS_LADDER))
	{
		// bot_laddercatch (#409): the drop went off beside the rungs (tokyo 1794's are a 16 u strip the hull only meets at the
		// rung's own xy; an overshoot of 6 u along the lip missed it). Close on the rung's xy, from where ladderback_face hit them.
		const float off = VectorDistanceXY(self->s.origin, nodes[next].origin);
		const qboolean slide = !bot_laddercatch->value && reach > LADDERBACK_REACH && self->s.origin[2] < st->lip - 4.f;
		if ((!bot_laddercatch->value && !slide) || off > LADDERBACK_REACH + 16.f)
			return;
		float vx = (nodes[next].origin[0] - self->s.origin[0]) * HZ, vy = (nodes[next].origin[1] - self->s.origin[1]) * HZ;
		const float v = sqrtf(vx * vx + vy * vy);
		if (v > 200.f)
		{
			vx *= 200.f / v;
			vy *= 200.f / v;
		}
		self->velocity[0] = vx;
		self->velocity[1] = vy;
		if (self->velocity[2] < -100.f && !slide)
			self->velocity[2] = -100.f;
		self->s.angles[YAW] = yaw;
		ucmd->angles[YAW] = ANGLE2SHORT(yaw);
		ucmd->angles[PITCH] = 0;
		b->bi.viewangles[YAW] = yaw;
		b->bi.viewangles[PITCH] = 0;
		ucmd->forwardmove = 50;
		ucmd->sidemove = 0;
		ucmd->upmove = 0;
		ucmd->buttons &= ~BUTTON_ATTACK;
		laddercatch_steers++;
		if (bot_debug->value)
			gi.dprintf("%s LADDERCATCH steer at [%.0f %.0f %.0f] link %d->%d off %.1f vz %.0f, %d steers\n", self->client->pers.netname,
				self->s.origin[0], self->s.origin[1], self->s.origin[2], cur, next, off, self->velocity[2], laddercatch_steers);
		return;
	}
	if (st->active)
	{
		st->active = false;
		ladderback_grabs++;
		if (bot_debug->value)
			gi.dprintf("%s LADDERBACK ent %d grab at [%.0f %.0f %.0f] gap %.1f vz %.0f\n", self->client->pers.netname, (int)(self - g_edicts), self->s.origin[0], self->s.origin[1], self->s.origin[2], tr.fraction * reach, self->velocity[2]);
	}
	const float gap = tr.fraction * reach;
	self->s.angles[YAW] = yaw;
	ucmd->angles[YAW] = ANGLE2SHORT(yaw);
	ucmd->angles[PITCH] = 0;
	b->bi.viewangles[YAW] = yaw;
	b->bi.viewangles[PITCH] = 0;
	self->velocity[0] = face[0] * gap * HZ;
	self->velocity[1] = face[1] * gap * HZ;
	self->velocity[2] = -100.f;
	ucmd->forwardmove = 50;
	ucmd->sidemove = 0;
	ucmd->upmove = 0;
	ucmd->buttons &= ~BUTTON_ATTACK;
}

// ---------------------------------------------------------------------------
// bot_ladderexit 1: the top exit of a climb (rung -> landing at or above it). A bot's climb is the velocity
// MOVEUP writes while OnLadder's 1 u probe along the view hits the rungs; nothing else holds it. At the top the
// path code steers at the landing and the fight code aims at the enemy, so the view leaves the rungs while the
// feet are still under the lip, the climb stops and the bot drops the whole ladder (time 1889->861: from the
// top rung back to the floor, mostly just after acquiring someone). Hold the rungs until the feet are level with
// the landing, then move onto it. Last word on the usercmd, after the fall guard and bot_ladderback.
// ---------------------------------------------------------------------------
static qboolean ladderexit_top(int cur, int next)
{
	if (cur == INVALID || next == INVALID || cur < 0 || next < 0 || cur >= numnodes || next >= numnodes ||
		nodes[cur].type != NODE_LADDER || nodes[next].type == NODE_LADDER || nodes[next].origin[2] < nodes[cur].origin[2] - 8.f)
		return false;
	for (int i = 0; i < nodes[cur].num_links; i++)
	{
		const int t = nodes[cur].links[i].targetNode;
		if (t >= 0 && t < numnodes && nodes[t].type == NODE_LADDER && nodes[t].origin[2] > nodes[cur].origin[2] + 1.f)
			return false;
	}
	return true;
}

// bot_ladderexit 4: the run-up to a ladder-top descent. bot_ladderback turns the bot and backs it over the lip
// within 64 u of the rungs; a hop or a sprint covers that in a frame or two and carries the hull past the rungs,
// so the drop never grabs (time LW/LE: falls median 301 u/s, 6 of 15 at ~495, grabs median 123). Inside
// LADDEREXIT_BRAKE_DIST of the top rung, on the floor above it: no jumps, no hop chain, at most walking pace.
#define LADDEREXIT_BRAKE_DIST 192.f
#define LADDEREXIT_BRAKE_SPEED 150.f
#define LADDEREXIT_PUSH 200.f

static qboolean ladderexit_descent(int from, int to)
{
	return from >= 0 && to >= 0 && from < numnodes && to < numnodes && nodes[to].type == NODE_LADDER && nodes[to].origin[2] < nodes[from].origin[2] - 1.f;
}

static void ladderexit_brake(edict_t *self, usercmd_t *ucmd)
{
	static int stat_brakes, seen[MAX_EDICTS];
	bot_t *b = &self->bot;
	const int cur = b->current_node, next = b->next_node, ei = (int)(self - g_edicts);
	if (!IS_ALIVE(self) || !self->groundentity || self->waterlevel > 1 || b->state != BOT_MOVE_STATE_MOVE || cur == INVALID || next == INVALID)
		return;
	// The rung the bot will step onto: the next node, or the one after it when the next is the lip's floor node
	int rung = INVALID;
	if (ladderexit_descent(cur, next))
		rung = next;
	else if (next >= 0 && next < numnodes && nodes[next].type != NODE_LADDER)
	{
		for (int i = 0; i + 1 < b->node_list_count; i++)
		{
			if (b->node_list[i] == next)
			{
				// Only from the lip's own floor: a jump up onto the lip node (cloud2 859->866) keeps its jump and speed
				if (ladderexit_descent(next, b->node_list[i + 1]) && fabsf(self->s.origin[2] - nodes[next].origin[2]) <= 24.f)
					rung = b->node_list[i + 1];
				break;
			}
		}
	}
	if (rung == INVALID || self->s.origin[2] <= nodes[rung].origin[2] + 8.f || VectorDistanceXY(self->s.origin, nodes[rung].origin) > LADDEREXIT_BRAKE_DIST)
		return;
	BOTLIB_StrafeJumpEnd(self, "ladder descent");
	if (ucmd->upmove > 0)
		ucmd->upmove = 0;
	const float spd = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	if (spd > LADDEREXIT_BRAKE_SPEED)
	{
		if (bot_debug->value && level.framenum - seen[ei] > HZ)
		{
			stat_brakes++;
			gi.dprintf("%s LADDEREXIT brake at [%.0f %.0f %.0f] link %d->%d rung %d speed %.0f fight %d, %d brakes\n", self->client->pers.netname,
				self->s.origin[0], self->s.origin[1], self->s.origin[2], cur, next, rung, spd, b->see_enemies || b->aim.engaged, stat_brakes);
		}
		seen[ei] = level.framenum;
		self->velocity[0] *= LADDEREXIT_BRAKE_SPEED / spd;
		self->velocity[1] *= LADDEREXIT_BRAKE_SPEED / spd;
	}
	const float wish = sqrtf((float)ucmd->forwardmove * ucmd->forwardmove + (float)ucmd->sidemove * ucmd->sidemove);
	if (wish > LADDEREXIT_BRAKE_SPEED)
	{
		ucmd->forwardmove = (short)(ucmd->forwardmove * LADDEREXIT_BRAKE_SPEED / wish);
		ucmd->sidemove = (short)(ucmd->sidemove * LADDEREXIT_BRAKE_SPEED / wish);
	}
}

void BOTLIB_LadderExit(edict_t *self, usercmd_t *ucmd)
{
	if ((int)bot_ladderexit->value & 4)
		ladderexit_brake(self, ucmd);
	static int stat_holds, stat_lands, stat_caps, seen[MAX_EDICTS], start[MAX_EDICTS], capped[MAX_EDICTS];
	if (!((int)bot_ladderexit->value & 1) || !IS_ALIVE(self) || self->groundentity || self->waterlevel > 1)
		return;
	bot_t *b = &self->bot;
	const int cur = b->current_node, next = b->next_node, ei = (int)(self - g_edicts);
	if (!ladderexit_top(cur, next) || VectorDistanceXY(self->s.origin, nodes[cur].origin) > 56.f ||
		self->s.origin[2] < nodes[cur].origin[2] - 64.f || self->velocity[2] < -250.f)
		return;
	vec3_t land;
	VectorSubtract(nodes[next].origin, self->s.origin, land);
	land[2] = 0;
	const float xy = VectorNormalize(land);
	if (xy > 128.f)
		return;

	if (self->s.origin[2] < nodes[next].origin[2] - 2.f)
	{
		// One hold per stay at the exit: the cap keeps seen[] fresh, so the hold doesn't restart the next frame
		if (level.framenum - seen[ei] > 1)
			start[ei] = level.framenum;
		else if (level.framenum - start[ei] > 2 * HZ)
		{
			seen[ei] = level.framenum; // a lip it can't rise past: the path code has it until the bot leaves the exit
			if (capped[ei] != start[ei] + 1)
			{
				capped[ei] = start[ei] + 1;
				stat_caps++;
				if (bot_debug->value)
					gi.dprintf("%s LADDEREXIT cap at [%.0f %.0f %.0f] link %d->%d dz %.0f held %.2f s, %d caps\n", self->client->pers.netname,
						self->s.origin[0], self->s.origin[1], self->s.origin[2], cur, next, self->s.origin[2] - nodes[next].origin[2],
						(level.framenum - start[ei]) / (float)HZ, stat_caps);
			}
			return;
		}
		// Under the lip: the rungs, as bot_ladderback finds them
		float best = 1.f, yaw = 0;
		for (int k = 0; k < 16; k++)
		{
			const float y = DEG2RAD(k * 22.5f);
			vec3_t end = { self->s.origin[0] + cosf(y) * LADDERBACK_REACH, self->s.origin[1] + sinf(y) * LADDERBACK_REACH, self->s.origin[2] };
			trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
			if (tr.fraction < best && !tr.startsolid && (tr.contents & CONTENTS_LADDER))
			{
				best = tr.fraction;
				yaw = RAD2DEG(atan2f(-tr.plane.normal[1], -tr.plane.normal[0]));
			}
		}
		if (best >= 1.f)
			return;
		const vec3_t face = { cosf(DEG2RAD(yaw)), sinf(DEG2RAD(yaw)), 0 };
		if (bot_debug->value && level.framenum - seen[ei] > HZ)
		{
			stat_holds++;
			gi.dprintf("%s LADDEREXIT hold at [%.0f %.0f %.0f] link %d->%d dz %.0f vz %.0f yaw %.0f face %.0f fight %d, %d holds %d lands\n", self->client->pers.netname,
				self->s.origin[0], self->s.origin[1], self->s.origin[2], cur, next, self->s.origin[2] - nodes[next].origin[2], self->velocity[2], self->s.angles[YAW], yaw,
				b->see_enemies || b->aim.engaged, stat_holds, stat_lands);
		}
		seen[ei] = level.framenum;
		self->s.angles[YAW] = yaw;
		ucmd->angles[YAW] = ANGLE2SHORT(yaw);
		ucmd->angles[PITCH] = 0;
		b->bi.viewangles[YAW] = yaw;
		b->bi.viewangles[PITCH] = 0;
		// What MOVEUP writes on a ladder, with the gap to the rungs closed
		const float gap = best * LADDERBACK_REACH;
		self->velocity[0] = face[0] * gap * HZ;
		self->velocity[1] = face[1] * gap * HZ;
		self->velocity[2] = 200.f;
		ucmd->forwardmove = SPEED_RUN;
		ucmd->sidemove = 0;
		ucmd->upmove = SPEED_RUN;
		ucmd->buttons &= ~BUTTON_ATTACK;
		return;
	}

	// Feet level with the landing: onto it, whatever the view; no sideways speed away from it
	if (seen[ei] && level.framenum - seen[ei] <= 2)
	{
		stat_lands++;
		seen[ei] = 0;
		if (bot_debug->value)
			gi.dprintf("%s LADDEREXIT land at [%.0f %.0f %.0f] link %d->%d vz %.0f fight %d held %.2f s capped %d\n", self->client->pers.netname, self->s.origin[0], self->s.origin[1], self->s.origin[2],
				cur, next, self->velocity[2], b->see_enemies || b->aim.engaged, (level.framenum - start[ei]) / (float)HZ, capped[ei] == start[ei] + 1);
	}
	const float away = self->velocity[0] * land[0] + self->velocity[1] * land[1];
	if ((int)bot_ladderexit->value & 8)
	{
		// bit 8: over the lip at a set pace, nothing sideways (LW 1889->861 lands diagonally, 62 u off the rungs)
		const float along = away < LADDEREXIT_PUSH ? LADDEREXIT_PUSH : away;
		self->velocity[0] = land[0] * along;
		self->velocity[1] = land[1] * along;
		if (self->velocity[2] < 0 && self->s.origin[2] < nodes[next].origin[2])
			self->velocity[2] = 0;
	}
	else if (away < 0)
	{
		self->velocity[0] -= away * land[0];
		self->velocity[1] -= away * land[1];
	}
	ladderback_cmd(ucmd, SHORT2ANGLE(ucmd->angles[YAW] + self->client->ps.pmove.delta_angles[YAW]), land, SPEED_RUN);
	if (ucmd->upmove > 0)
		ucmd->upmove = 0;
}

// ---------------------------------------------------------------------------
// Fall guard: the last word before a grounded bot's usercmd runs. Whatever
// produced the move (hop, deflection, dodge, wiggle, a jump link whose landing
// was never found), if the next stretch of it ends in fall damage or a fall to
// nowhere the bot stands still instead. Deliberate drops, ladders, platforms
// and jump pads are the link's own business (priced in the path cost).
// ---------------------------------------------------------------------------
// Mid-climb the view must keep facing the rungs (OnLadder traces along the view
// yaw); a fight turning the bot away drops it off the ladder
static void guard_ladder_yaw(edict_t *self, usercmd_t *ucmd)
{
	static float yaw[MAX_EDICTS];
	static int seen[MAX_EDICTS];
	bot_t *b = &self->bot;
	int ei = (int)(self - g_edicts);
	if (self->groundentity || b->current_node == INVALID || b->next_node == INVALID || b->current_node >= numnodes || b->next_node >= numnodes ||
		nodes[b->current_node].type != NODE_LADDER || nodes[b->next_node].type != NODE_LADDER)
		return;
	if (OnLadder(self))
	{
		yaw[ei] = self->s.angles[YAW];
		seen[ei] = level.framenum;
		return;
	}
	if (level.framenum - seen[ei] > HZ || !(b->aim.engaged || b->see_enemies))
		return;
	ucmd->angles[YAW] = ANGLE2SHORT(yaw[ei]);
	b->bi.viewangles[YAW] = yaw[ei];
	ucmd->buttons &= ~BUTTON_ATTACK;
}

static float guard_land_s;	// seconds from now to the last guard_eval's landing (bot_lcadrop)

// Health the commanded move costs within secs (a fall to nowhere or into lava counts as 100); where it lands goes to land
// coast: one frame of the command, then nothing (bot_lipguard: can the bot still stop after this frame)
static int guard_eval_ex(edict_t *self, const usercmd_t *ucmd, float secs, vec3_t land, qboolean coast)
{
	usercmd_t cmd[2];
	BOTLIB_PredictCmd(self, &cmd[0], SHORT2ANGLE(ucmd->angles[YAW]), ucmd->forwardmove, ucmd->sidemove, ucmd->upmove);
	if (coast)
		BOTLIB_PredictCmd(self, &cmd[1], SHORT2ANGLE(ucmd->angles[YAW]), 0, 0, 0);
	bot_predict_t p;
	BOTLIB_PredictSeq(self, cmd, coast ? 2 : 1, (int)(secs * HZ + 0.5f), BP_STOP_ON_LAND | BP_STOP_ON_HAZARD, 0, &p);
	VectorCopy(p.landed ? p.land_origin : p.origin, land);
	guard_land_s = (p.landed ? p.land_frame : (int)(secs * HZ + 0.5f)) / (float)HZ;
	if (p.hazard || p.fell_out)
		return 100;
	int dmg = p.fall_damage;
	if (!dmg && p.landed && self->s.origin[2] - p.land_origin[2] > 205.0f)
		dmg = 10;
	if (!dmg && !p.landed && !p.ground)
	{
		// still in the air at the horizon: price the rest of the fall from the floor below
		vec3_t down;
		VectorCopy(p.origin, down);
		down[2] -= 1024.0f;
		trace_t tr = gi.trace(p.origin, self->mins, self->maxs, down, self, MASK_PLAYERSOLID | MASK_WATER);
		if (!tr.startsolid && tr.fraction < 1.0f && !(tr.contents & MASK_WATER))
		{
			float vz = p.velocity[2], h = p.origin[2] - tr.endpos[2];
			float delta = (vz * vz + 2.0f * sv_gravity->value * h) * 0.0001f;
			VectorCopy(tr.endpos, land);
			if (sv_gravity->value > 0.f)
				guard_land_s += (vz + sqrtf(vz * vz + 2.0f * sv_gravity->value * h)) / sv_gravity->value;
			if (self->s.origin[2] - tr.endpos[2] > 205.0f)
				dmg = 10;
			if (delta > 30.0f)
			{
				dmg = (int)((delta - 30.0f) / 2) * 10;
				if (dmg < 10) dmg = 10;
			}
		}
	}
	return dmg;
}

static int guard_eval(edict_t *self, const usercmd_t *ucmd, float secs, vec3_t land)
{
	return guard_eval_ex(self, ucmd, secs, land, false);
}

// bot_guardsteer: guard_eval prices the command as if it ran on past the next node, but the path
// turns there (a corner on a ledge) or wants a slow step off a lip onto a narrow ledge (tropical's
// pyramid over the void). Before standing still, try the path's own move: straight at the next node,
// then the turn toward the node after it, at full and then reduced speed. The first candidate that
// lands safely and gets closer replaces the command. Jump links keep the veto.
static qboolean guard_steer(edict_t *self, usercmd_t *ucmd, int lt, qboolean drop_link)
{
	static int stat_log[MAX_EDICTS];
	static const float scales[] = { 1.0f, 0.5f, 0.25f };
	bot_t *b = &self->bot;
	if (lt == NODE_JUMP)
		return false;
	float *nxt = nodes[b->next_node].origin;
	vec3_t to;
	VectorSubtract(nxt, self->s.origin, to);
	to[2] = 0;
	const float dist = VectorLength(to);
	if (dist < 1.0f)
		return false;
	int after = INVALID;
	for (int i = 0; i + 1 < b->node_list_count && i + 1 < MAX_NODELIST; i++)
		if (b->node_list[i] == b->next_node)
		{
			int a = b->node_list[i + 1];
			if (a >= 0 && a < numnodes && a != b->next_node)
				after = a;
			break;
		}
	const float yaw_next = RAD2DEG(atan2f(to[1], to[0]));
	float yaw_after = yaw_next;
	if (after != INVALID)
		yaw_after = RAD2DEG(atan2f(nodes[after].origin[1] - nxt[1], nodes[after].origin[0] - nxt[0]));
	const float view = SHORT2ANGLE(ucmd->angles[YAW] + self->client->ps.pmove.delta_angles[YAW]);

	for (int s = 0; s < 3; s++)
	{
		const float speed = SPEED_RUN * scales[s] < 300.0f ? SPEED_RUN * scales[s] : 300.0f; // pmove caps the wish speed at 300
		int leg1 = (int)(dist / speed * HZ + 0.5f);
		if (leg1 < 1) leg1 = 1;
		if (leg1 > 2 * HZ) leg1 = 2 * HZ;
		const int frames = leg1 + (int)(0.4f * HZ);
		usercmd_t cmds[2];
		BOTLIB_PredictCmd(self, &cmds[0], yaw_next, (int)(SPEED_RUN * scales[s]), 0, 0);
		BOTLIB_PredictCmd(self, &cmds[1], yaw_after, after != INVALID ? (int)(SPEED_RUN * scales[s]) : 0, 0, 0);
		bot_predict_t p1, p2;
		BOTLIB_PredictSeq(self, &cmds[0], 1, leg1, BP_STOP_ON_HAZARD, 0, &p1);
		if (p1.hazard || p1.fell_out || p1.water)
			continue;
		if (drop_link)
		{
			// the step off the lip must land on the next node's floor, nowhere else
			if (!p1.landed || p1.fall_damage > 0 || VectorDistanceXY(p1.land_origin, nxt) > 64.0f || fabsf(p1.land_origin[2] - nxt[2]) > 24.0f)
				continue;
		}
		else if (!p1.ground || p1.origin[2] < self->s.origin[2] - 24.0f)
			continue;
		if (VectorDistanceXY(p1.origin, nxt) > dist - 8.0f && VectorDistanceXY(p1.origin, nxt) > 24.0f)
			continue; // no progress
		// the whole move, turn included: nothing in it may fall
		usercmd_t seq[2 * 40 + 40];
		int n = frames < (int)(sizeof(seq) / sizeof(seq[0])) ? frames : (int)(sizeof(seq) / sizeof(seq[0]));
		for (int i = 0; i < n; i++)
			seq[i] = i < leg1 ? cmds[0] : cmds[1];
		BOTLIB_PredictSeq(self, seq, n, n, BP_STOP_ON_HAZARD, 0, &p2);
		if (p2.hazard || p2.fell_out || p2.water || p2.fall_damage > 0)
			continue;
		if (!p2.ground || p2.origin[2] < (drop_link ? nxt[2] : self->s.origin[2]) - 24.0f)
			continue;

		// command the candidate's world direction relative to the view the bot keeps
		const float rel = DEG2RAD(yaw_next - view);
		ucmd->forwardmove = (short)(SPEED_RUN * scales[s] * cosf(rel));
		ucmd->sidemove = (short)(-SPEED_RUN * scales[s] * sinf(rel));
		if (ucmd->upmove > 0)
			ucmd->upmove = 0;
		b->bi.actionflags &= ~ACTION_JUMP;
		if (bot_debug->value && level.framenum - stat_log[self - g_edicts] >= 2 * HZ)
		{
			stat_log[self - g_edicts] = level.framenum;
			gi.dprintf("%s GUARDSTEER x%.2f%s at [%.0f %.0f %.0f] link %d->%d after %d\n", self->client->pers.netname, scales[s], drop_link ? " drop" : "",
				self->s.origin[0], self->s.origin[1], self->s.origin[2], b->current_node, b->next_node, after);
		}
		return true;
	}
	return false;
}

// ---------------------------------------------------------------------------
// bot_fightledge (#278): fighting and stuck-wiggling bots fall off lips the guard never prices
// (cloud2 1668->1667 ladder top, urban2 west roof beside 2196 with no next node, urban2 east top
// 2086->2209 wiggle jumps): with no node the guard's 0.4 s horizon can miss a backpedal. For such
// a bot on the ground, probe the floor under the hull along the commanded move: a move that would
// leave it over a damaging drop turns along the edge or stops, no jump starts on a lip, and a bot
// hit while standing on a lip steps back from the drop. Special links (jump, drop, ladder) the bot
// walks along stay the path's business (bot_ladderexit 2 has the guard price ladder lips in a fight).
// Bit 2: while engaged on a ladder link down from a ledge (cloud2 866->1689, urban2 2185->2186), no
// jump anywhere on the link: bot_ladderexit 4 only drops upmove within 192 u of the rung and leaves
// ACTION_JUMP's +50 vz kick, and a jump started short of the lip still carries over it.
// Bit 4: the run-in to a ladder descent's lip while engaged. bot_ladderexit 4 brakes only on the lip's
// own floor and lets the jump up onto the lip (cloud2 859/855->866) keep its speed, so a fighting bot
// arrives at ~285 u/s and runs off beside the ladder. Below the lip node, or in the air on the way up
// or over it, cap the horizontal speed toward the rung.
// ---------------------------------------------------------------------------
#define FIGHTLEDGE_DROP 180.f	// fall height (800 gravity) where fall damage starts, a little early
#define FIGHTLEDGE_RUNIN_DIST 256.f	// from the rung, a jump-up's reach plus ladderexit's brake zone
#define FIGHTLEDGE_RUNIN_GROUND 200.f	// enough for the 50 u jump-up onto the lip
#define FIGHTLEDGE_RUNIN_AIR 150.f	// ladderexit's brake speed

static int fl_hp[MAX_EDICTS], fl_hit[MAX_EDICTS], fl_log[MAX_EDICTS], fl_mount[MAX_EDICTS], fl_runlog[MAX_EDICTS];
SEAT_STATE(fl_hp, 0)
SEAT_STATE(fl_hit, 0)
SEAT_STATE(fl_log, 0)
SEAT_STATE(fl_mount, 0)
SEAT_STATE(fl_runlog, 0)
static int fl_stat[6];

// Is there a damaging drop (or lava/slime) under the hull moved dist along the flat dir? A wall in the way stops the probe there
static qboolean fl_drop(edict_t *self, const vec3_t dir, float dist)
{
	vec3_t end, down;
	VectorMA(self->s.origin, dist, dir, end);
	trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
	if (tr.startsolid || tr.allsolid)
		return false;
	VectorCopy(tr.endpos, end);
	VectorCopy(end, down);
	down[2] -= FIGHTLEDGE_DROP;
	trace_t d = gi.trace(end, self->mins, self->maxs, down, self, MASK_PLAYERSOLID | MASK_WATER);
	if (d.startsolid)
		return false;
	if (d.fraction < 1.0f)
		return (d.contents & (CONTENTS_LAVA | CONTENTS_SLIME)) != 0;
	return true;
}

static qboolean fl_dir_safe(edict_t *self, const vec3_t dir, float reach)
{
	for (float d = 16.f; d <= reach; d += 16.f)
		if (fl_drop(self, dir, d))
			return false;
	return true;
}

static void fl_note(edict_t *self, int what, const char *name)
{
	fl_stat[what]++;
	// Jump decisions are rare and log unthrottled so a later STUCK can be tied to them
	if (bot_debug->value && (what == 2 || what == 4 || level.framenum - fl_log[self - g_edicts] >= 2 * HZ))
	{
		fl_log[self - g_edicts] = level.framenum;
		gi.dprintf("%s FIGHTLEDGE %s at [%.0f %.0f %.0f] link %d->%d t %.1f, %d turns %d stops %d nojumps %d stepbacks %d jumpkeeps %d runins\n", self->client->pers.netname, name,
			self->s.origin[0], self->s.origin[1], self->s.origin[2], self->bot.current_node, self->bot.next_node, level.time,
			fl_stat[0], fl_stat[1], fl_stat[2], fl_stat[3], fl_stat[4], fl_stat[5]);
	}
}

// Bit 4: the rung of a ladder descent the bot is running in to while below its lip or in the air, else INVALID
static int fl_runin_rung(edict_t *self)
{
	bot_t *b = &self->bot;
	const int cur = b->current_node, next = b->next_node;
	if (cur == INVALID || next == INVALID || cur < 0 || next < 0 || cur >= numnodes || next >= numnodes)
		return INVALID;
	// In the air on the descent link itself: ladderexit's brake only runs on the ground
	if (!self->groundentity && ladderexit_descent(cur, next))
		return next;
	if (nodes[next].type == NODE_LADDER)
		return INVALID;
	for (int i = 0; i + 1 < b->node_list_count && i + 1 < MAX_NODELIST; i++)
		if (b->node_list[i] == next)
		{
			const int rung = b->node_list[i + 1];
			// Below the lip's floor or off the ground: the jump-up ladderexit leaves alone
			if (ladderexit_descent(next, rung) && (!self->groundentity || self->s.origin[2] < nodes[next].origin[2] - 24.f))
				return rung;
			break;
		}
	return INVALID;
}

static void fl_runin(edict_t *self, usercmd_t *ucmd)
{
	const int rung = fl_runin_rung(self);
	if (rung == INVALID || self->s.origin[2] <= nodes[rung].origin[2] + 8.f || VectorDistanceXY(self->s.origin, nodes[rung].origin) > FIGHTLEDGE_RUNIN_DIST)
		return;
	vec3_t to;
	VectorSubtract(nodes[rung].origin, self->s.origin, to);
	to[2] = 0;
	VectorNormalize(to);
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	const float cap = self->groundentity ? FIGHTLEDGE_RUNIN_GROUND : FIGHTLEDGE_RUNIN_AIR;
	if (sp > cap && self->velocity[0] * to[0] + self->velocity[1] * to[1] > 0)
	{
		const int ei = (int)(self - g_edicts);
		fl_stat[5]++;
		if (bot_debug->value && level.framenum - fl_runlog[ei] > HZ)
			gi.dprintf("%s FIGHTLEDGE runin cap at [%.0f %.0f %.0f] link %d->%d rung %d speed %.0f ground %d t %.1f, %d runins\n", self->client->pers.netname,
				self->s.origin[0], self->s.origin[1], self->s.origin[2], self->bot.current_node, self->bot.next_node, rung, sp, self->groundentity != NULL, level.time, fl_stat[5]);
		fl_runlog[ei] = level.framenum;
		self->velocity[0] *= cap / sp;
		self->velocity[1] *= cap / sp;
	}
	const float wish = sqrtf((float)ucmd->forwardmove * ucmd->forwardmove + (float)ucmd->sidemove * ucmd->sidemove);
	if (wish > cap)
	{
		ucmd->forwardmove = (short)(ucmd->forwardmove * cap / wish);
		ucmd->sidemove = (short)(ucmd->sidemove * cap / wish);
	}
}

// bot_fallspeed (bits, default 0 = v1.7): the guards at the speeds v5 movement runs at (bot_fightmove, bot_travel, bot_react).
// The v5 pieces' arms fell more in fights and at a run (fight falls 14 -> 25-32 per 100 matches, 250+ u/s falls 22 -> 34-54):
// the guard saw the edge a frame too late to stop (stop-brakeunsafe), jumps landed with a run-out past an edge, and fights at
// a run reached lips that the 48-64 u fight-edge probe of bot_fightledge 1 never looked at.
//  1 = a fast (200+ u/s) or fighting grounded bot's move stands only if it can still stop after it (bot_lipguard 4 there)
//  2 = no jump (hop, fight jump) whose landing run-out at the landing speed crosses a damaging drop; path jump links keep theirs
//  4 = fighting bots keep off damaging drops (bot_fightledge 1) with a probe that grows with the speed
//  8 = a jump that makes a drop cost more than the same move without it (a hop off a drop link's ledge adds its apex to the
//      fall: 160-205 u drops become 10-50 hp) loses the jump; path jump links keep theirs
//  16 = with bot_react 64's mate price on, a drop that hurts is priced at the full mate multiplier (botlib_nav.c)
//  32 = a fighting bot's stop check (bits 1, bot_lipguard 4) runs at 1.25 times its speed: a hit's knockback at a lip
//       (+0.4 up and up to ~150 u/s along) left a bot that could just stop unable to (hazel's middle ledge, tokyo)
#define FS_COAST	1
#define FS_LAND		2
#define FS_FIGHT	4
#define FS_DROPHOP	8
#define FS_KNOCK	32
static cvar_t *bot_fallspeed;
static int fs_stat[3], fs_log[MAX_EDICTS];
SEAT_STATE(fs_log, 0)
static int fs_bits(void)
{
	if (!bot_fallspeed)
		bot_fallspeed = gi.cvar("bot_fallspeed", "0", 0);
	return (int)bot_fallspeed->value;
}

int BOTLIB_FallSpeedBits(void)
{
	return fs_bits();
}

static void fs_note(edict_t *self, int what, const char *name)
{
	fs_stat[what]++;
	if (bot_debug->value && level.framenum - fs_log[self - g_edicts] >= HZ)
	{
		fs_log[self - g_edicts] = level.framenum;
		gi.dprintf("%s FALLSPEED %s at [%.0f %.0f %.0f] link %d->%d speed %.0f, %d coast %d nojump %d drophop\n", self->client->pers.netname, name,
			self->s.origin[0], self->s.origin[1], self->s.origin[2], self->bot.current_node, self->bot.next_node,
			sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]), fs_stat[0], fs_stat[1], fs_stat[2]);
	}
}

// A damaging drop (or lava/slime) under the hull moved dist along the flat dir from start; a wall stops the probe there
static qboolean fs_drop_at(edict_t *self, const vec3_t start, const vec3_t dir, float dist)
{
	vec3_t end, down;
	VectorMA(start, dist, dir, end);
	trace_t tr = gi.trace(start, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
	if (tr.startsolid || tr.allsolid)
		return false;
	VectorCopy(tr.endpos, end);
	VectorCopy(end, down);
	down[2] -= FIGHTLEDGE_DROP;
	trace_t d = gi.trace(end, self->mins, self->maxs, down, self, MASK_PLAYERSOLID | MASK_WATER);
	if (d.startsolid)
		return false;
	if (d.fraction < 1.0f)
		return (d.contents & (CONTENTS_LAVA | CONTENTS_SLIME)) != 0;
	return true;
}

// Bit 2: the jump lands, and the floor it lands on must carry the stop at the landing speed (pmove friction: about v/6)
static qboolean fs_runout_falls(edict_t *self, const usercmd_t *ucmd)
{
	usercmd_t c;
	BOTLIB_PredictCmd(self, &c, SHORT2ANGLE(ucmd->angles[YAW]), ucmd->forwardmove, ucmd->sidemove, ucmd->upmove);
	bot_predict_t p;
	BOTLIB_PredictSeq(self, &c, 1, HZ, BP_STOP_ON_LAND | BP_STOP_ON_HAZARD, 0, &p);
	if (!p.landed)
		return false;
	vec3_t dir = { p.velocity[0], p.velocity[1], 0 };
	const float v = VectorNormalize(dir);
	if (v < 150.f)
		return false;
	vec3_t start;
	VectorCopy(p.land_origin, start);
	start[2] += 2.f;
	float runout = v / 6.f + 24.f;
	if (runout > 160.f)
		runout = 160.f;
	for (float d = 16.f; d < runout + 16.f; d += 16.f)
		if (fs_drop_at(self, start, dir, d < runout ? d : runout))
			return true;
	return false;
}

static void fight_ledge(edict_t *self, usercmd_t *ucmd)
{
	bot_t *b = &self->bot;
	const int ei = (int)(self - g_edicts);
	if (self->health < fl_hp[ei])
		fl_hit[ei] = level.framenum;
	fl_hp[ei] = self->health;
	const qboolean node_ok = b->current_node != INVALID && b->next_node != INVALID && b->current_node < numnodes && b->next_node < numnodes;
	const int lt0 = node_ok ? fall_link_type(b->current_node, b->next_node) : -1;
	// A ladder link from a ledge down to a node well below it
	const qboolean ladder_down = node_ok && self->groundentity && (lt0 == NODE_LADDER || lt0 == NODE_LADDER_DOWN) && nodes[b->next_node].origin[2] < self->s.origin[2] - 40.f;
	const qboolean engaged = b->aim.engaged || b->see_enemies;
	if (!ladder_down || !(engaged || b->stuck_wander_time > 0))
		fl_mount[ei] = INVALID;
	else if (fl_mount[ei] != b->current_node * numnodes + b->next_node)
	{
		// Logged in both arms (bot_debug only) so ladder-down mounts started while fighting can be counted
		fl_mount[ei] = b->current_node * numnodes + b->next_node;
		if (bot_debug->value)
			gi.dprintf("%s FLMOUNT link %d->%d at [%.0f %.0f %.0f] t %.1f engaged %d wiggle %d fl %d\n", self->client->pers.netname, b->current_node, b->next_node,
				self->s.origin[0], self->s.origin[1], self->s.origin[2], level.time, engaged, b->stuck_wander_time > 0, (int)bot_fightledge->value);
	}
	const int fl = (int)bot_fightledge->value | ((fs_bits() & FS_FIGHT) ? 1 : 0);
	if (!fl || OnLadder(self) || self->waterlevel > 1)
		return;
	if ((fl & 4) && engaged)
		fl_runin(self, ucmd);
	if (!self->groundentity || (!engaged && b->stuck_wander_time <= 0))
		return;

	if ((fl & 2) && ladder_down && engaged && (ucmd->upmove > 0 || (b->bi.actionflags & ACTION_JUMP)))
	{
		// BOTLIB_BotInputToUserCommand already gave a grounded ACTION_JUMP its +50 vz boost this frame
		if ((b->bi.actionflags & ACTION_JUMP) && self->client->leg_damage == 0 && self->velocity[2] >= 50.f)
			self->velocity[2] -= 50.f;
		ucmd->upmove = 0;
		b->bi.actionflags &= ~ACTION_JUMP;
		fl_note(self, 2, "no jump on a ladder-down link");
	}
	if (!(fl & 1))
		return;

	const float yaw = SHORT2ANGLE(ucmd->angles[YAW] + self->client->ps.pmove.delta_angles[YAW]);
	vec3_t fwd = { cosf(DEG2RAD(yaw)), sinf(DEG2RAD(yaw)), 0 }, right = { fwd[1], -fwd[0], 0 }, wish;
	for (int i = 0; i < 3; i++)
		wish[i] = fwd[i] * ucmd->forwardmove + right[i] * ucmd->sidemove;
	const float wlen = VectorNormalize(wish);
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);

	// On or next to a jump link (this link or the path's next one) the jump is the path's, whatever way a strafe points
	qboolean jumplink = false;
	if (node_ok)
	{
		int after = INVALID;
		for (int i = 0; i + 1 < b->node_list_count && i + 1 < MAX_NODELIST; i++)
			if (b->node_list[i] == b->next_node)
			{
				after = b->node_list[i + 1];
				break;
			}
		const int t0 = fall_link_type(b->current_node, b->next_node), t1 = fall_link_type(b->next_node, after);
		jumplink = t0 == NODE_JUMP || t0 == NODE_JUMPPAD || t0 == NODE_BOXJUMP || t1 == NODE_JUMP || t1 == NODE_JUMPPAD || t1 == NODE_BOXJUMP;
	}
	if (node_ok && wlen > 0)
	{
		const int lt = fall_link_type(b->current_node, b->next_node);
		vec3_t to;
		VectorSubtract(nodes[b->next_node].origin, self->s.origin, to);
		to[2] = 0;
		const qboolean special = (lt == NODE_JUMPPAD || lt == NODE_LADDER || lt == NODE_BOXJUMP || lt == NODE_JUMP || lt == NODE_STAND_DROP || lt == NODE_CROUCH_DROP ||
			lt == NODE_UNSAFE_DROP || lt == NODE_LADDER_UP || lt == NODE_LADDER_DOWN || lt == NODE_PLATFORM || lt == NODE_TELEPORTER || lt == NODE_GRAPPLE) &&
			BOTLIB_PDropLink(b->current_node, b->next_node) < 0;	// bot_pdrop: a fight on a people's drop link keeps the ledge guard
		if (special && VectorNormalize(to) > 0 && DotProduct(to, wish) > 0.7f)
			return;
	}

	// Lip: a damaging drop within a step of the hull, and the way away from it. Only needed for a jump or a hit
	const qboolean hit = engaged && level.framenum - fl_hit[ei] < HZ;
	vec3_t away = { 0, 0, 0 };
	qboolean lip = false;
	if (ucmd->upmove > 0 || hit)
		for (int i = 0; i < 8; i++)
		{
			vec3_t d = { cosf(i * (float)M_PI / 4), sinf(i * (float)M_PI / 4), 0 };
			if (fl_drop(self, d, 32.f))
			{
				lip = true;
				VectorSubtract(away, d, away);
			}
		}
	const float alen = VectorNormalize(away);

	float reach = sp > 200.f ? 64.f : 48.f;
	if ((fs_bits() & FS_FIGHT) && 40.f + 0.25f * sp > reach)
		reach = 40.f + 0.25f * sp > 128.f ? 128.f : 40.f + 0.25f * sp;	// the stop (v/6) plus a hit's knockback margin
	if (wlen > 0 && !fl_dir_safe(self, wish, reach))
	{
		static const float turns[] = { 45, -45, 90, -90, 135, -135 };
		qboolean found = false;
		for (int t = 0; t < 6 && !found; t++)
		{
			const float a = DEG2RAD(turns[t]);
			vec3_t d = { wish[0] * cosf(a) - wish[1] * sinf(a), wish[0] * sinf(a) + wish[1] * cosf(a), 0 };
			if (fl_dir_safe(self, d, reach))
			{
				ucmd->forwardmove = (short)(wlen * DotProduct(d, fwd));
				ucmd->sidemove = (short)(wlen * DotProduct(d, right));
				found = true;
			}
		}
		if (found)
			fl_note(self, 0, "turns a move along the edge");
		else
		{
			ucmd->forwardmove = ucmd->sidemove = 0;
			fl_note(self, 1, "stops a move over the edge");
		}
	}

	// Hit on the lip: knockback and the next dodge push it over, so get off the lip
	if (lip && hit && alen > 0 && fl_dir_safe(self, away, 48.f))
	{
		const float along = (ucmd->forwardmove * DotProduct(fwd, away) + ucmd->sidemove * DotProduct(right, away));
		if (along < 200.f)
		{
			ucmd->forwardmove = (short)(SPEED_RUN * DotProduct(away, fwd));
			ucmd->sidemove = (short)(SPEED_RUN * DotProduct(away, right));
			fl_note(self, 3, "steps back from the lip");
		}
	}

	// A jump from a lip is cancelled only when it heads at the drop: probe 96 u along the final move (or the run when there is none)
	if (lip && ucmd->upmove > 0)
	{
		vec3_t jd;
		for (int i = 0; i < 3; i++)
			jd[i] = fwd[i] * ucmd->forwardmove + right[i] * ucmd->sidemove;
		if (VectorNormalize(jd) <= 0)
		{
			VectorSet(jd, self->velocity[0], self->velocity[1], 0);
			if (VectorNormalize(jd) < 50.f)
				VectorClear(jd);
		}
		if (VectorEmpty(jd) || fl_dir_safe(self, jd, 96.f))
			return;
		if (jumplink)
			fl_note(self, 4, "keeps a jump by a jump link");
		else
		{
			ucmd->upmove = 0;
			b->bi.actionflags &= ~ACTION_JUMP;
			fl_note(self, 2, "no jump on a lip");
		}
	}
}

// bot_ledgeback (#306): the guard stopped a fighting bot dead at a lip (hazel 1738->1736, cliff2 1003->1007), and the
// next hit's knockback carried it over. With a damaging drop within 64 u, step away from it (aim and fire are untouched)
// when that way is floor and the step itself prices safe. Returns false to leave the plain stop.
#define LEDGEBACK_PROBE 64.f
#define LEDGEBACK_SPEED 300.f
static int ledgeback_count, ledgeback_log[MAX_EDICTS];
SEAT_STATE(ledgeback_log, 0)
static qboolean ledge_back(edict_t *self, usercmd_t *ucmd)
{
	vec3_t away = { 0, 0, 0 }, land;
	for (int i = 0; i < 8; i++)
	{
		vec3_t d = { cosf(i * (float)M_PI / 4), sinf(i * (float)M_PI / 4), 0 };
		if (fl_drop(self, d, 32.f))
			VectorMA(away, 2.f, d, away);
		else if (fl_drop(self, d, LEDGEBACK_PROBE))
			VectorAdd(away, d, away);
	}
	VectorNegate(away, away);
	if (VectorNormalize(away) <= 0)
		return false;
	const float yaw = SHORT2ANGLE(ucmd->angles[YAW] + self->client->ps.pmove.delta_angles[YAW]);
	const vec3_t fwd = { cosf(DEG2RAD(yaw)), sinf(DEG2RAD(yaw)), 0 }, right = { fwd[1], -fwd[0], 0 };
	static const float turns[] = { 0, 45, -45 };
	for (int t = 0; t < 3; t++)
	{
		const float a = DEG2RAD(turns[t]);
		const vec3_t d = { away[0] * cosf(a) - away[1] * sinf(a), away[0] * sinf(a) + away[1] * cosf(a), 0 };
		if (!fl_dir_safe(self, d, 48.f))
			continue;
		usercmd_t back = *ucmd;
		back.forwardmove = (short)(LEDGEBACK_SPEED * DotProduct(d, fwd));
		back.sidemove = (short)(LEDGEBACK_SPEED * DotProduct(d, right));
		back.upmove = 0;
		if (guard_eval_ex(self, &back, 0.7f, land, true) > 0)
			continue;
		ucmd->forwardmove = back.forwardmove;
		ucmd->sidemove = back.sidemove;
		if (ucmd->upmove > 0)
			ucmd->upmove = 0;
		self->bot.bi.actionflags &= ~ACTION_JUMP;
		ledgeback_count++;
		if (bot_debug->value && level.framenum - ledgeback_log[self - g_edicts] >= HZ)
		{
			ledgeback_log[self - g_edicts] = level.framenum;
			gi.dprintf("%s LEDGEBACK at [%.0f %.0f %.0f] link %d->%d turn %.0f t %.1f, %d backs\n", self->client->pers.netname,
				self->s.origin[0], self->s.origin[1], self->s.origin[2], self->bot.current_node, self->bot.next_node, turns[t], level.time, ledgeback_count);
		}
		return true;
	}
	return false;
}

// bot_ladderlip 2 (#314): the guard stopped a fighting bot on a ladder descent link short of bot_ladderback's reach (wizs 1228->2189,
// 79 u out: every fight strafe there priced as the drop beside the ladder, held ~3 s to STUCK). Walk toward the rung at
// ladderexit's brake pace, view kept, when after one frame of that the bot can still stop; within reach bit 1 mounts it.
static qboolean ladder_lip_approach(edict_t *self, usercmd_t *ucmd)
{
	static int approaches, log_frame[MAX_EDICTS];
	bot_t *b = &self->bot;
	const int rung = b->next_node;
	if (!ladderexit_descent(b->current_node, rung) || self->s.origin[2] <= nodes[rung].origin[2] + 8.f)
		return false;
	vec3_t to, land;
	VectorSubtract(nodes[rung].origin, self->s.origin, to);
	to[2] = 0;
	const float dist = VectorNormalize(to);
	if (dist <= LADDERBACK_NEAR || dist > LADDEREXIT_BRAKE_DIST)
		return false;
	usercmd_t walk = *ucmd;
	ladderback_cmd(&walk, SHORT2ANGLE(ucmd->angles[YAW] + self->client->ps.pmove.delta_angles[YAW]), to, LADDEREXIT_BRAKE_SPEED);
	if (guard_eval_ex(self, &walk, 0.7f, land, true) > 0)
		return false;
	ucmd->forwardmove = walk.forwardmove;
	ucmd->sidemove = walk.sidemove;
	ucmd->upmove = 0;
	b->bi.actionflags &= ~ACTION_JUMP;
	approaches++;
	if (bot_debug->value && level.framenum - log_frame[self - g_edicts] >= HZ)
	{
		log_frame[self - g_edicts] = level.framenum;
		gi.dprintf("%s LADDERLIP approach at [%.0f %.0f %.0f] link %d->%d dist %.0f, %d approaches\n", self->client->pers.netname,
			self->s.origin[0], self->s.origin[1], self->s.origin[2], b->current_node, rung, dist, approaches);
	}
	return true;
}

static int stall_guard_frame[MAX_EDICTS];	// frame the guard last emptied a grounded bot's move (bot_stalllog)
SEAT_STATE(stall_guard_frame, 0)
static int lipguard_brakes, lipguard_stops, lipguard_grabs, lipguard_grabcaps, lipguard_catches, lipguard_log[MAX_EDICTS];	// bot_lipguard (bot_debug lines)
SEAT_STATE(lipguard_log, 0)

// bot_hitlaunch (#327): T_Damage adds 0.4 up to every hit's knockback, so a hit can lift a bot off the floor (urban2 347<->2197 at
// the ladder top: vz ~420, 17 frames of air, 220 hp). Ladder nodes, links and contacts all skip the guard, air brake included.
// Latched on the frame a hit's knockback lifts a grounded bot (its health dropped since the last frame, and it is still on its
// floor rising faster than 180 u/s, which pmove ungrounds and a bot's own jump never shows here: pmove clears the ground in the
// jump's own frame) until it is back on its floor. #321/#327 launches were 300-500 u/s up before pmove.
static int hitlaunch_frame[MAX_EDICTS];
SEAT_STATE(hitlaunch_frame, 0)
static qboolean hit_launched(edict_t *self)
{
	const int ei = (int)(self - g_edicts);
	if (!bot_hitlaunch->value)
		return false;
	if (self->groundentity && self->velocity[2] <= 180.f)
	{
		hitlaunch_frame[ei] = 0;
		return false;
	}
	if (!hitlaunch_frame[ei] && self->groundentity && level.framenum - fl_hit[ei] <= 1)
		hitlaunch_frame[ei] = level.framenum;
	return hitlaunch_frame[ei] != 0;
}

// bot_stopbrake (#324): a guard stop only empties the move, and on rok's 1027->1157 and 862->976 lips the bot still slid off at
// 37-130 u/s. When the empty move itself prices as a fall, push one frame away from the edge: against the slide, else against
// the vetoed move, else toward the current node, and only if that frame and the coast after it land safely.
static int stopbrake_brakes, stopbrake_unsafe, stopbrake_log[MAX_EDICTS];
SEAT_STATE(stopbrake_log, 0)
static const char *stop_brake(edict_t *self, usercmd_t *ucmd, qboolean node_ok)
{
	bot_t *b = &self->bot;
	vec3_t land;
	usercmd_t zero = *ucmd;
	zero.forwardmove = zero.sidemove = zero.upmove = 0;
	const int cd = guard_eval(self, &zero, 0.7f, land);
	if (cd <= 0)
		return "stop-coastsafe";
	const float view = SHORT2ANGLE(ucmd->angles[YAW] + self->client->ps.pmove.delta_angles[YAW]);
	const float vx = self->velocity[0], vy = self->velocity[1], sp = sqrtf(vx * vx + vy * vy);
	float away;
	if (sp >= 20.f)
		away = RAD2DEG(atan2f(-vy, -vx));
	else if (ucmd->forwardmove || ucmd->sidemove)
		away = view - RAD2DEG(atan2f((float)ucmd->sidemove, (float)ucmd->forwardmove)) + 180.f; // sidemove points at yaw - 90
	else if (node_ok && VectorDistanceXY(self->s.origin, nodes[b->current_node].origin) > 8.f)
		away = RAD2DEG(atan2f(nodes[b->current_node].origin[1] - self->s.origin[1], nodes[b->current_node].origin[0] - self->s.origin[0]));
	else
		return "stop-nodir";
	const float rel = DEG2RAD(away - view), push = 200.f;
	usercmd_t brake = zero;
	brake.forwardmove = (short)(push * cosf(rel));
	brake.sidemove = (short)(-push * sinf(rel));
	if (guard_eval_ex(self, &brake, 0.7f, land, true) > 0)
	{
		stopbrake_unsafe++;
		return "stop-brakeunsafe";
	}
	ucmd->forwardmove = brake.forwardmove;
	ucmd->sidemove = brake.sidemove;
	if (ucmd->upmove > 0)
		ucmd->upmove = 0;
	b->bi.actionflags &= ~ACTION_JUMP;
	stopbrake_brakes++;
	if (bot_debug->value && level.framenum - stopbrake_log[self - g_edicts] >= HZ)
	{
		stopbrake_log[self - g_edicts] = level.framenum;
		gi.dprintf("%s STOPBRAKE at [%.0f %.0f %.0f] link %d->%d speed %.0f coast %d hp, %d brakes %d unsafe\n", self->client->pers.netname,
			self->s.origin[0], self->s.origin[1], self->s.origin[2], b->current_node, b->next_node, sp, cd, stopbrake_brakes, stopbrake_unsafe);
	}
	return "stop-braked";
}

// Returns why the guard let the move stand or what it did, for BOTFALLWHY; *dmg gets guard_eval's price
// bot_sinkexit bit 2 (#442): a ladder next node skips the fall guard, so on the v2 links from the wizs shaft ledge onto ladder
// 378's rung a bot off its node or not turned to the rungs walked or strafed into the shaft (50 hp, 3 of 6 model-path BOTFALLs).
// On such a link a grounded bot walks back onto its node first, holds there in a fight, turns to the rungs and only then steps
// for them, held facing them. The walk back is predicted here as it will run (to the node and a stop): the guard's own price
// runs the command on past the node into the shaft (a 31 u walk back priced at 60 hp).
#define SINKHOLD_NEAR 12.f
#define SINKHOLD_LANE 32.f
#define SINKHOLD_SEQ 32
static int sh_go[MAX_EDICTS], sh_state[MAX_EDICTS];
SEAT_STATE(sh_go, 0)
SEAT_STATE(sh_state, 0)
static ladderback_t sh_face[MAX_EDICTS];
SEAT_STATE(sh_face, 0)
static int sh_backs, sh_holds, sh_gos, sh_aborts, sh_blocks;

// leg frames of (yaw, wish dir, pace), then rest frames of (yaw, wish2, pace2): no damage, no hazard, no drop past 48 u
static qboolean sink_hold_safe(edict_t *self, float yaw, const vec3_t wish, float pace, int leg, const vec3_t wish2, float pace2, int rest)
{
	usercmd_t seq[SINKHOLD_SEQ], c;
	if (leg < 1) leg = 1;
	if (leg > SINKHOLD_SEQ - rest) leg = SINKHOLD_SEQ - rest;
	ladderback_cmd(&c, yaw, wish, pace);
	BOTLIB_PredictCmd(self, &seq[0], yaw, c.forwardmove, c.sidemove, 0);
	ladderback_cmd(&c, yaw, wish2, pace2);
	BOTLIB_PredictCmd(self, &seq[leg], yaw, c.forwardmove, c.sidemove, 0);
	for (int i = 1; i < leg + rest; i++)
		if (i != leg)
			seq[i] = seq[i < leg ? 0 : leg];
	bot_predict_t p;
	BOTLIB_PredictSeq(self, seq, leg + rest, leg + rest, BP_STOP_ON_HAZARD, 0, &p);
	return !p.hazard && !p.fell_out && !p.water && p.fall_damage <= 0 && p.origin[2] >= self->s.origin[2] - 48.f;
}

static void sink_hold(edict_t *self, usercmd_t *ucmd)
{
	bot_t *b = &self->bot;
	const int ei = (int)(self - g_edicts), cur = b->current_node, next = b->next_node;
	if (!((int)bot_sinkexit->value & 2) || !IS_ALIVE(self) || (!self->groundentity && !sh_go[ei]) || self->waterlevel > 1 || OnLadder(self) ||
		cur == INVALID || next == INVALID || cur >= numnodes || next >= numnodes || !BOTLIB_NAV_SinkExitIsLink(cur, next))
	{
		sh_go[ei] = sh_state[ei] = 0;
		return;
	}
	const float *o = self->s.origin, *n = nodes[cur].origin, *r = nodes[next].origin;
	const float face = ladderback_face(self, &sh_face[ei], next) ? sh_face[ei].yaw : RAD2DEG(atan2f(r[1] - n[1], r[0] - n[0]));
	const vec3_t zero = { 0, 0, 0 }, fdir = { cosf(DEG2RAD(face)), sinf(DEG2RAD(face)), 0 };
	const char *ev = NULL;
	int st;
	if (sh_go[ei])
	{
		// knocked off the node->rung lane (the wall is 16-24 u to one side of it), or 2 s on it: back to the node
		vec3_t seg = { r[0] - n[0], r[1] - n[1], 0 }, rel = { o[0] - n[0], o[1] - n[1], 0 };
		const float len = VectorNormalize(seg), along = DotProduct(rel, seg), lat = fabsf(rel[0] * seg[1] - rel[1] * seg[0]);
		// or an enemy in sight: the step turns the view and drops the trigger, the hold below keeps both
		if (lat > SINKHOLD_LANE || along < -SINKHOLD_LANE || along > len + SINKHOLD_LANE || level.framenum - sh_go[ei] > 2 * HZ || b->see_enemies)
		{
			sh_go[ei] = 0;
			sh_aborts++;
			ev = "abort";
		}
	}
	vec3_t to = { n[0] - o[0], n[1] - o[1], 0 };
	const float dn = VectorNormalize(to);
	ucmd->upmove = 0;
	b->bi.actionflags &= ~ACTION_JUMP;
	if (!sh_go[ei] && dn > SINKHOLD_NEAR)
	{
		// back onto the node, the view (aim) kept
		const float view = SHORT2ANGLE(ucmd->angles[YAW] + self->client->ps.pmove.delta_angles[YAW]);
		float pace = dn * HZ < 200.f ? dn * HZ : 200.f;
		if (!sink_hold_safe(self, view, to, pace, (int)(dn / pace * HZ), zero, 0, 4))
		{
			pace *= 0.5f;
			if (!sink_hold_safe(self, view, to, pace, (int)(dn / pace * HZ), zero, 0, 4))
				pace = 0;
		}
		st = pace > 0 ? 1 : 5;
		ladderback_cmd(ucmd, view, to, pace);
	}
	else if (!sh_go[ei] && (b->see_enemies || b->aim.engaged))
	{
		st = 2;
		ucmd->forwardmove = ucmd->sidemove = 0;
	}
	else
	{
		// at the rungs' column (wizs 378: a 16 u ladder brush standing 16 u out of the wall, its rung node in front of it, 32 u
		// of floorless gap beside it), facing it: the hull meets its side and the view probe grabs it. A walk at the rung node
		// itself passes the column's face 1 u too far out, and a slide along the wall meets its side without facing it.
		const vec3_t col = { r[0] + fdir[0] * 24.f, r[1] + fdir[1] * 24.f, 0 };
		vec3_t w = { col[0] - o[0], col[1] - o[1], 0 };
		VectorNormalize(w);
		const float aim = RAD2DEG(atan2f(w[1], w[0]));
		const float step = 720.f * FRAMETIME;
		float diff = anglemod(aim - self->s.angles[YAW] + 180.f) - 180.f;
		const qboolean facing = fabsf(diff) <= 15.f;
		if (diff > step) diff = step;
		else if (diff < -step) diff = -step;
		const float view = anglemod(self->s.angles[YAW] + diff);
		ucmd->angles[YAW] = ANGLE2SHORT(view);
		ucmd->angles[PITCH] = 0;
		b->bi.viewangles[YAW] = view;
		b->bi.viewangles[PITCH] = 0;
		ucmd->buttons &= ~BUTTON_ATTACK;
		// Not predicted: the prediction never grabs a ladder (it sets pm_time every frame, which skips pmove's ladder check),
		// so it priced every step into the gap as a fall (1 go in 20 tries). From the node, turned to the column,
		// out of a fight, the step is the one the v2 exits that held took.
		if (!sh_go[ei] && facing)
		{
			sh_go[ei] = level.framenum ? level.framenum : 1;
			sh_gos++;
			ev = "go";
		}
		if (sh_go[ei])
		{
			st = 4;
			ladderback_cmd(ucmd, view, w, 200.f);
		}
		else
		{
			st = facing ? 5 : 3;
			ucmd->forwardmove = ucmd->sidemove = 0;
		}
	}
	if (st != sh_state[ei] && !ev)
	{
		if (st == 1) { sh_backs++; ev = "back"; }
		else if (st == 2) { sh_holds++; ev = "hold"; }
		else if (st == 5) { sh_blocks++; ev = "blocked"; }
	}
	sh_state[ei] = st;
	if (ev && bot_debug->value)
		gi.dprintf("%s SINKHOLD %s at [%.0f %.0f %.0f] link %d->%d off node %.0f face %.0f yaw %.0f; %d backs %d holds %d gos %d aborts %d blocks\n", self->client->pers.netname, ev,
			o[0], o[1], o[2], cur, next, dn, face, self->s.angles[YAW], sh_backs, sh_holds, sh_gos, sh_aborts, sh_blocks);
}

void BOTLIB_SinkExitPrint(void)
{
	if (!bot_sinkexit || !bot_sinkexit->value)
		return;
	int tries, climbs, exits;
	const int links = BOTLIB_NAV_SinkExitCounts(&tries, &climbs, &exits);
	gi.dprintf("BOTLIB_SINKEXIT: value %g map %s links %d tries %d climbs %d exits %d; hold backs %d holds %d gos %d aborts %d blocks %d\n", bot_sinkexit->value,
		level.mapname, links, tries, climbs, exits, sh_backs, sh_holds, sh_gos, sh_aborts, sh_blocks);
}

// The path's next link but one is a drop the path takes for harmless, and this move lands where it leads
static qboolean guard_drop_ahead(edict_t *self, int dmg, const vec3_t land)
{
	const bot_t *b = &self->bot;
	if (!BOTLIB_HandAhead(self) || dmg > 10 || b->see_enemies || b->aim.engaged || VectorDistanceXY(self->s.origin, nodes[b->next_node].origin) > 96.f)
		return false;
	for (int i = 0; i + 1 < b->node_list_count && i + 1 < MAX_NODELIST; i++)
		if (b->node_list[i] == b->next_node)
		{
			const int to = b->node_list[i + 1];
			if (to < 0 || to >= numnodes || to == b->next_node)
				return false;
			const int lt = fall_link_type(b->next_node, to);
			return (lt == NODE_STAND_DROP || lt == NODE_CROUCH_DROP) && BOTLIB_PDropLink(b->next_node, to) < 0 && !BOTLIB_NAV_CountdownLink(b->next_node, to) &&
				self->s.origin[2] - nodes[to].origin[2] <= 231.f && VectorDistanceXY(land, nodes[to].origin) < 128.f && fabsf(land[2] - nodes[to].origin[2]) < 64.f;
		}
	return false;
}

static const char *fall_guard(edict_t *self, usercmd_t *ucmd, int *dmg_out)
{
	static int stat_veto, stat_log[MAX_EDICTS];
	bot_t *b = &self->bot;
	if (!BOTLIB_MoveTune() || !IS_ALIVE(self))
		return "off";
	guard_ladder_yaw(self, ucmd);
	// bot_ladderexit 2: a fight on the floor at a ladder (its top lip) steers like any other; the ladder only catches a climb
	const qboolean lipfight = ((int)bot_ladderexit->value & 2) && self->groundentity && (b->see_enemies || b->aim.engaged);
	// bot_lcaguard: LCA and the spawn shield (both tick at 10 Hz) only waive fall damage until they end; a jump taken just before
	// ACTION lands after it (rok's 590->721 chain at round start)
	const float immune_s = (lights_camera_action > self->client->uvTime ? lights_camera_action : self->client->uvTime) * 0.1f;
	const qboolean lcaguard = bot_lcaguard->value && immune_s > 0.f && immune_s <= 1.0f;
	// bot_lcadrop: the guard's horizon (0.4-1 s) is not the landing time; a run off a 250 u drop 0.8 s before ACTION lands
	// after it (wfall 2352->2485). Price every shielded move and waive only the falls that land inside the shield.
	const qboolean lcadrop = bot_lcadrop->value && immune_s > 0.f;
	// the skip-state reasons are told apart for BOTFALLWHY (bot_debug)
	if (self->waterlevel > 0)
		return "skip-state-water";
	if (DMFLAGS(DF_NO_FALLING))
		return "skip-state-nofall";
	if (self->client->ctf_grapple)
		return "skip-state-grapple";
	if (!lcaguard && !lcadrop && (lights_camera_action > 0 || self->client->uvTime > 0))
		return lights_camera_action >= self->client->uvTime ? "skip-state-lca" : "skip-state-shield";
	fight_ledge(self, ucmd);
	const qboolean launched = hit_launched(self);
	if (BOTLIB_ClimbStillLands(self, launched))
		return "skip-climb";
	const qboolean node_ok = b->current_node != INVALID && b->next_node != INVALID && b->current_node < numnodes && b->next_node < numnodes;
	// bot_lipguard 1: standing on a ladder brush, off the rungs and off a ladder path (wizs's beam 1773-1784 is a 16 u ladder-content
	// bridge; the tall probe sees it under the feet on every frame) is a floor walk, not a climb
	const qboolean lip_walk = ((int)bot_lipguard->value & 1) && self->groundentity && node_ok && !OnLadder(self) &&
		nodes[b->current_node].type != NODE_LADDER && nodes[b->next_node].type != NODE_LADDER;
	if (!lipfight && !launched && (OnLadder(self) || (b->touching_ladder && !lip_walk)))
		return "skip-touch-ladder";
	const qboolean ground = self->groundentity != NULL && !launched;
	if (!ground && BOTLIB_PDropGuardOk(self, self->s.origin, false))
		return "pdrop-air";	// bot_pdrop 4: in the air on a people's drop the executor started
	if (ground && !ucmd->forwardmove && !ucmd->sidemove && ucmd->upmove <= 0 && self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1] < 40.f * 40.f)
		return "skip-idle";
	// bot_topout 2: grounded and off the rungs, a rung as the current node is no ladder move yet (urban2 2196->2195 ran off the ledge
	// beside the ladder top). The prediction runs the engine's pmove, so a step onto the rungs still prices as safe.
	const qboolean rung_walk = (int)bot_topout->value & 2 && ground && node_ok && nodes[b->current_node].type == NODE_LADDER &&
		nodes[b->next_node].type != NODE_PLATFORM;
	if (node_ok && (nodes[b->next_node].type == NODE_PLATFORM ||
		(!lipfight && !rung_walk && !launched && (nodes[b->next_node].type == NODE_LADDER || nodes[b->current_node].type == NODE_LADDER))))
		return "skip-ladder-node";
	const int lt = node_ok ? fall_link_type(b->current_node, b->next_node) : -1;
	if (lt == NODE_JUMPPAD || (!lipfight && !launched && (lt == NODE_LADDER_UP || lt == NODE_LADDER_DOWN)) || lt == NODE_PLATFORM || lt == NODE_TELEPORTER || lt == NODE_GRAPPLE)
		return "skip-link-type";
	// bot_pdrop: people's drop links go over the edge only on the executor's checked move (pdrop-ok below)
	const qboolean drop_link = (lt == NODE_STAND_DROP || lt == NODE_CROUCH_DROP || lt == NODE_UNSAFE_DROP) && BOTLIB_PDropLink(b->current_node, b->next_node) < 0;

	float secs = 0.4f;
	if (node_ok)
	{
		float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
		secs += VectorDistanceXY(self->s.origin, nodes[b->next_node].origin) / (sp > 200.f ? sp : 200.f);
		if (secs > 1.0f) secs = 1.0f;
	}
	if (!ground)
		secs = 1.0f;
	if (lcaguard && !lcadrop && immune_s > secs)
		return lights_camera_action >= self->client->uvTime ? "skip-state-lca-horizon" : "skip-state-shield-horizon";
	vec3_t land;
	int dmg = guard_eval(self, ucmd, secs, land);
	// bot_pdrop 4: the executor's move off a people's drop that lands at its landing is intended (before the hop and run-out rules,
	// which would strip its jump); the drill proved the damage
	if (ground && BOTLIB_PDropGuardOk(self, land, true))
	{
		*dmg_out = dmg;
		return "pdrop-ok";
	}
	if (dmg > 0 && (fs_bits() & FS_DROPHOP) && ground && ucmd->upmove > 0 && lt != NODE_JUMP && lt != NODE_BOXJUMP && lt != NODE_JUMPPAD)
	{
		usercmd_t nj = *ucmd;
		nj.upmove = 0;
		vec3_t land2;
		const int d2 = guard_eval(self, &nj, secs, land2);
		if (d2 < dmg)
		{
			ucmd->upmove = 0;
			b->bi.actionflags &= ~ACTION_JUMP;
			dmg = d2;
			VectorCopy(land2, land);
			fs_note(self, 2, "no hop that makes a drop cost more");
		}
	}
	// bot_lipguard 1 (on a ladder brush) and 4 (anywhere): the move is safe only if the bot can still stop after this frame of it.
	// Stopping takes 15-50 u at 130-450 u/s; a fight strafe on a 16 u beam is past that before the move itself prices as a fall.
	const int fsb = fs_bits();
	const float gsp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	const qboolean fs_coast = (fsb & FS_COAST) && ground && (gsp >= 200.f || b->see_enemies || b->aim.engaged);
	const qboolean coastcheck = ground && (((int)bot_lipguard->value & 4) || (lip_walk && b->touching_ladder) || fs_coast);
	qboolean nostop = false;
	if (dmg <= 0 && coastcheck)
	{
		const qboolean knock = (fsb & FS_KNOCK) && (b->see_enemies || b->aim.engaged);
		vec3_t v0;
		VectorCopy(self->velocity, v0);
		if (knock)
		{
			self->velocity[0] *= 1.25f;
			self->velocity[1] *= 1.25f;
		}
		const int cd = guard_eval_ex(self, ucmd, 0.7f, land, true);
		VectorCopy(v0, self->velocity);
		if (cd > 0)
		{
			dmg = cd;
			nostop = true;
			if (fs_coast && !((int)bot_lipguard->value & 4) && !(lip_walk && b->touching_ladder))
				fs_note(self, 0, "no stop after the move");
		}
	}
	// bot_fallspeed 2: a jump from the floor is kept only when its landing can stop short of an edge
	if (dmg <= 0 && (fsb & FS_LAND) && ground && ucmd->upmove > 0 && lt != NODE_JUMP && lt != NODE_BOXJUMP && lt != NODE_JUMPPAD &&
		fs_runout_falls(self, ucmd))
	{
		ucmd->upmove = 0;
		b->bi.actionflags &= ~ACTION_JUMP;
		fs_note(self, 1, "no jump with a run-out over an edge");
		dmg = guard_eval(self, ucmd, secs, land);
	}
	*dmg_out = dmg;
	if (dmg <= 0)
		return node_ok ? "safe" : "safe-no-node";
	// 0.3 s margin: the run to the edge and the shield's 10 Hz tick are only approximate in the prediction
	if (lcadrop && guard_land_s + 0.3f <= immune_s)
		return "lcadrop-lands-shielded";
	// A drop link is deliberate when the move lands at its target
	// bot_countdown 4: a people's countdown drop is only taken while it is free
	if (drop_link && VectorDistanceXY(land, nodes[b->next_node].origin) < 128.0f && fabsf(land[2] - nodes[b->next_node].origin[2]) < 64.0f &&
		!BOTLIB_NAV_CountdownLink(b->current_node, b->next_node))
		return "drop-link-ok";
	if (ground && node_ok && !drop_link && ucmd->upmove <= 0 && guard_drop_ahead(self, dmg, land))
		return "drop-ahead-ok";
	// the straight prediction runs past a take-off node close to the edge from 200 u away: enough that the bot can still stop after this move
	if (ground && node_ok && !drop_link && ucmd->upmove <= 0 && BOTLIB_PDropAimAhead(self) && guard_eval_ex(self, ucmd, 0.7f, land, true) <= 0)
		return "aim-ahead-ok";
	stat_veto++;
	if (bot_debug->value && level.framenum - stat_log[self - g_edicts] >= 2 * HZ)
	{
		stat_log[self - g_edicts] = level.framenum;
		gi.dprintf("%s FALLGUARD %s (would cost %d hp) at [%.0f %.0f %.0f] link %d->%d, %d vetoes\n", self->client->pers.netname, ground ? "stops a move" : "brakes in the air", dmg,
			self->s.origin[0], self->s.origin[1], self->s.origin[2], b->current_node, b->next_node, stat_veto);
	}
	if (ground && bot_guardsteer->value && node_ok && guard_steer(self, ucmd, lt, drop_link))
		return "steered";
	if (ground)
	{
		stall_guard_frame[self - g_edicts] = level.framenum;
		if (((int)bot_ladderlip->value & 2) && node_ok && (b->see_enemies || b->aim.engaged) && ladder_lip_approach(self, ucmd))
			return "lip-approach";
		// bot_lipguard: an empty move still coasts (wizs 1782->1783: stopped at 130-440 u/s, over the edge on friction alone).
		// When the coast itself falls, push against the slide with what is left after friction (6 x max(speed, 100) u/s per
		// second), so that the frame ends at rest rather than moving back toward the other edge
		const float vx = self->velocity[0], vy = self->velocity[1], sp = sqrtf(vx * vx + vy * vy);
		const float rest = sp - (sp > 100.f ? sp : 100.f) * 6.f * ucmd->msec * 0.001f;
		if (coastcheck && rest > 5.f)
		{
			usercmd_t zero = *ucmd;
			zero.forwardmove = zero.sidemove = 0;
			zero.upmove = 0;
			if (guard_eval(self, &zero, 0.7f, land) > 0)
			{
				const float view = SHORT2ANGLE(ucmd->angles[YAW] + self->client->ps.pmove.delta_angles[YAW]);
				const float rel = DEG2RAD(RAD2DEG(atan2f(-vy, -vx)) - view);
				const float push = rest < 300.f ? rest : 300.f;
				ucmd->forwardmove = (short)(push * cosf(rel));
				ucmd->sidemove = (short)(-push * sinf(rel));
				if (ucmd->upmove > 0)
					ucmd->upmove = 0;
				b->bi.actionflags &= ~ACTION_JUMP;
				lipguard_brakes++;
				if (bot_debug->value && level.framenum - lipguard_log[self - g_edicts] >= HZ)
				{
					lipguard_log[self - g_edicts] = level.framenum;
					gi.dprintf("%s LIPGUARD brake at [%.0f %.0f %.0f] link %d->%d speed %.0f fight %d%s, %d brakes %d grabs\n", self->client->pers.netname,
						self->s.origin[0], self->s.origin[1], self->s.origin[2], b->current_node, b->next_node, sp,
						b->see_enemies || b->aim.engaged, nostop ? " (no stop after the move)" : "", lipguard_brakes, lipguard_grabs);
				}
				return "lip-braked";
			}
		}
		if (nostop)
		{
			lipguard_stops++;
			if (bot_debug->value && level.framenum - lipguard_log[self - g_edicts] >= HZ)
			{
				lipguard_log[self - g_edicts] = level.framenum;
				gi.dprintf("%s LIPGUARD stop at [%.0f %.0f %.0f] link %d->%d speed %.0f fight %d, %d stops\n", self->client->pers.netname,
					self->s.origin[0], self->s.origin[1], self->s.origin[2], b->current_node, b->next_node, sp, b->see_enemies || b->aim.engaged, lipguard_stops);
			}
		}
		// bot_ledgeback 2 (#312): at a ladder lip (wizs 421->2204, 1228->2189: a ladder node 12 u down) the "drop" is the ladder
		// the path descends, so the plain stop stays; a step back there left bots STUCK at the lip
		const qboolean ladder_lip = node_ok && (nodes[b->next_node].type == NODE_LADDER || nodes[b->current_node].type == NODE_LADDER ||
			lt == NODE_LADDER || lt == NODE_LADDER_UP || lt == NODE_LADDER_DOWN);
		if (bot_ledgeback->value && (b->see_enemies || b->aim.engaged) && ((int)bot_ledgeback->value & 2) && ladder_lip)
		{
			static int skips, skip_log[MAX_EDICTS];
			skips++;
			if (bot_debug->value && level.framenum - skip_log[self - g_edicts] >= HZ)
			{
				skip_log[self - g_edicts] = level.framenum;
				gi.dprintf("%s LEDGEBACK skip ladder lip at [%.0f %.0f %.0f] link %d->%d type %d, %d skips\n", self->client->pers.netname,
					self->s.origin[0], self->s.origin[1], self->s.origin[2], b->current_node, b->next_node, lt, skips);
			}
		}
		else if (bot_ledgeback->value && (b->see_enemies || b->aim.engaged) && ledge_back(self, ucmd))
			return "backed";
		if (bot_stopbrake->value)
		{
			const char *sb = stop_brake(self, ucmd, node_ok);
			if (!strcmp(sb, "stop-braked"))
				return sb;
			ucmd->forwardmove = ucmd->sidemove = 0;
			if (ucmd->upmove > 0)
				ucmd->upmove = 0;
			b->bi.actionflags &= ~ACTION_JUMP;
			return sb;
		}
		ucmd->forwardmove = ucmd->sidemove = 0;
		if (ucmd->upmove > 0)
			ucmd->upmove = 0;
		b->bi.actionflags &= ~ACTION_JUMP;
		return "stopped";
	}
	// Airborne: the bot's own air steering carried it past the edge; kill the sideways speed if that lands better
	usercmd_t still = *ucmd;
	still.forwardmove = still.sidemove = 0;
	vec3_t v0;
	VectorCopy(self->velocity, v0);
	self->velocity[0] *= 0.2f;
	self->velocity[1] *= 0.2f;
	if (guard_eval(self, &still, secs, land) < dmg)
	{
		*ucmd = still;
		if (launched)
		{
			static int brakes, log_frame[MAX_EDICTS];
			brakes++;
			if (bot_debug->value && level.framenum - log_frame[self - g_edicts] >= HZ)
			{
				log_frame[self - g_edicts] = level.framenum;
				gi.dprintf("%s HITLAUNCH air brake at [%.0f %.0f %.0f] link %d->%d vel %.0f %.0f %.0f (would cost %d hp), %d brakes\n", self->client->pers.netname,
					self->s.origin[0], self->s.origin[1], self->s.origin[2], b->current_node, b->next_node, v0[0], v0[1], v0[2], dmg, brakes);
			}
			return "hit-air-braked";
		}
		return "air-braked";
	}
	VectorCopy(v0, self->velocity);
	return launched ? "hit-air-kept" : "air-kept";
}

static int guard_acted_frame[MAX_EDICTS];
SEAT_STATE(guard_acted_frame, 0)
// This command and the slide after it cost nothing, and after one frame of it the bot can still stop on the floor it stands on
qboolean BOTLIB_GuardCanStop(edict_t *self, const usercmd_t *ucmd)
{
	vec3_t land;
	return guard_eval(self, ucmd, 0.7f, land) <= 0 && guard_eval_ex(self, ucmd, 0.7f, land, true) <= 0 && land[2] >= self->s.origin[2] - 26.f;
}

qboolean BOTLIB_GuardActed(const edict_t *self)
{
	return guard_acted_frame[self - g_edicts] == level.framenum;
}

void BOTLIB_FallGuard(edict_t *self, usercmd_t *ucmd)
{
	int dmg = 0;
	if (bot_sinkexit->value)
	{
		BOTLIB_NAV_SinkExitTick(self);
		sink_hold(self, ucmd);
	}
	const char *why = fall_guard(self, ucmd, &dmg);
	// bot_subcmd 131072: the guard stopped, braked or steered this frame's move (anything but a safe or skipped verdict)
	guard_acted_frame[self - g_edicts] = (strncmp(why, "safe", 4) && strncmp(why, "skip", 4) && strcmp(why, "off") && strcmp(why, "air-kept") &&
		strcmp(why, "drop-link-ok") && strcmp(why, "drop-ahead-ok") && strcmp(why, "hit-air-kept")) ? level.framenum : -1;
	if (guard_acted_frame[self - g_edicts] == level.framenum)
		BOTLIB_ClimbOff(self);
	if (bot_debug->value)
	{
		guard_note_t *g = &guard_note[self - g_edicts];
		g->frame = level.framenum;
		g->why = why;
		g->dmg = dmg;
		g->fwd = ucmd->forwardmove;
		g->side = ucmd->sidemove;
		g->up = ucmd->upmove;
	}
}

// ---------------------------------------------------------------------------
// bot_lipguard 2: a bot on a floor link that slid off its ledge, where the ledge's side is a ladder face (wizs's
// beam 1773-1784), grabs the face and climbs back. pmove holds a ladder only while a 1 u probe along the view hits
// it and only climbs on an up command; off a floor link nothing gives either, so the bot hangs a few frames with no
// up until the fight aim turns the view off the face and it falls 416 u. Air control can't close the gap to the face
// against the slide, so the hold writes the velocity, as bot_ladderexit's hold does. Runs after the fall guard.
// ---------------------------------------------------------------------------
#define LIPGRAB_REACH 24.f
#define LIPGRAB_DEPTH 48.f
#define LIPCATCH_FRAMES 6
#define LIPGRAB_HOLD_MS 1500	// a hold that hasn't put the bot back on its ledge by now lets go (cloud2 1037->1036 pinned a bot ~122 s on a face it couldn't top)
#define LIPGRAB_REST_S 5		// no grab at all for this long after a capped hold
#define LIPGRAB_LINK_S 20		// nor on the capped hold's link for this long

// bot_lipguard 8: a bot knocked or hopped off a ladder-brush ledge (wizs's beam: shot at 430-480 u/s across the 16 u beam,
// 45 u a frame, past the face before bit 2's 24 u reach can see it) steers back over its takeoff spot while it is still
// level with it, when the flight would otherwise cost fall damage. Like the grab, it writes the velocity.
static qboolean lip_catch(edict_t *self, usercmd_t *ucmd)
{
	static int caught[MAX_EDICTS];
	const int ei = (int)(self - g_edicts);
	fall_t *f = &fall_st[ei];
	const qboolean lip = f->air ? f->lip_takeoff : f->lip_ground;
	if (!lip || (f->air && level.framenum - f->air_frame > LIPCATCH_FRAMES) || self->s.origin[2] < f->ground[2] - 8.f)
		return false;
	const float dx = f->ground[0] - self->s.origin[0], dy = f->ground[1] - self->s.origin[1], dist = sqrtf(dx * dx + dy * dy);
	if (dist > 160.f)
		return false;
	vec3_t land;
	usercmd_t zero = *ucmd;
	zero.forwardmove = zero.sidemove = zero.upmove = 0;
	if (caught[ei] != level.framenum - 1 && guard_eval(self, &zero, 1.0f, land) <= 0)
		return false;
	if (caught[ei] < level.framenum - HZ)
	{
		lipguard_catches++;
		if (bot_debug->value)
			gi.dprintf("%s LIPGUARD catch at [%.0f %.0f %.0f] %.0f u past the takeoff [%.0f %.0f %.0f] speed %.0f vz %.0f link %d->%d fight %d, %d catches %d grabs\n", self->client->pers.netname,
				self->s.origin[0], self->s.origin[1], self->s.origin[2], dist, f->ground[0], f->ground[1], f->ground[2],
				sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]), self->velocity[2], self->bot.current_node, self->bot.next_node,
				self->bot.see_enemies || self->bot.aim.engaged, lipguard_catches, lipguard_grabs);
	}
	caught[ei] = level.framenum;
	// Back over the takeoff spot in one frame (at most 600 u/s), then hold still over it
	const float sp = dist < 2.f ? 0.f : (dist * HZ < 600.f ? dist * HZ : 600.f);
	self->velocity[0] = dist < 2.f ? 0.f : dx / dist * sp;
	self->velocity[1] = dist < 2.f ? 0.f : dy / dist * sp;
	// Already sunk below the ledge: lift over its edge rather than slide down the face
	if (self->s.origin[2] < f->ground[2] && self->velocity[2] < 150.f)
		self->velocity[2] = 150.f;
	ucmd->forwardmove = ucmd->sidemove = 0;
	if (ucmd->upmove > 0)
		ucmd->upmove = 0;
	self->bot.bi.actionflags &= ~ACTION_JUMP;
	return true;
}

void BOTLIB_LipGrab(edict_t *self, usercmd_t *ucmd)
{
	static vec3_t face_st[MAX_EDICTS];
	static int held[MAX_EDICTS], hold_start[MAX_EDICTS], capped_at[MAX_EDICTS], capped_cur[MAX_EDICTS], capped_next[MAX_EDICTS];
	if (((int)bot_lipguard->value & 8) && IS_ALIVE(self) && !self->groundentity && self->waterlevel <= 1 && lip_catch(self, ucmd))
		return;
	if (!((int)bot_lipguard->value & 2) || !IS_ALIVE(self) || self->groundentity || self->waterlevel > 1 || self->velocity[2] < -250.f)
		return;
	bot_t *b = &self->bot;
	const int cur = b->current_node, next = b->next_node, ei = (int)(self - g_edicts);
	fall_t *f = &fall_st[ei];
	if (held[ei] > level.framenum || capped_at[ei] > level.framenum)	// stamps from an earlier map
		held[ei] = capped_at[ei] = 0;
	if (!f->air || cur == INVALID || next == INVALID || cur < 0 || next < 0 || cur >= numnodes || next >= numnodes ||
		nodes[cur].type == NODE_LADDER || nodes[next].type == NODE_LADDER || fabsf(nodes[next].origin[2] - nodes[cur].origin[2]) > 24.f)
		return;
	const int lt = fall_link_type(cur, next);
	if (lt == NODE_JUMP || lt == NODE_JUMPPAD || lt == NODE_STAND_DROP || lt == NODE_CROUCH_DROP || lt == NODE_UNSAFE_DROP || lt == NODE_LADDER_UP || lt == NODE_LADDER_DOWN)
		return;
	const float below = f->ground[2] - self->s.origin[2];
	if (below > LIPGRAB_DEPTH || VectorDistanceXY(self->s.origin, f->ground) > 64.f)
		return;
	if (capped_at[ei] && (level.framenum - capped_at[ei] < LIPGRAB_REST_S * HZ ||
		(level.framenum - capped_at[ei] < LIPGRAB_LINK_S * HZ && capped_cur[ei] == cur && capped_next[ei] == next)))
		return;
	if (held[ei] && level.framenum - held[ei] <= HZ && level.framenum - hold_start[ei] >= LIPGRAB_HOLD_MS * HZ / 1000)
	{
		capped_at[ei] = level.framenum;
		capped_cur[ei] = cur;
		capped_next[ei] = next;
		held[ei] = 0;
		lipguard_grabcaps++;
		if (bot_debug->value)
			gi.dprintf("%s LIPGUARD grab released at [%.0f %.0f %.0f] after %.1f s, %.0f u under the ledge link %d->%d, %d caps %d grabs\n", self->client->pers.netname,
				self->s.origin[0], self->s.origin[1], self->s.origin[2], (float)(level.framenum - hold_start[ei]) / HZ, below, cur, next, lipguard_grabcaps, lipguard_grabs);
		return;
	}
	if (below <= 2.f)
	{
		// Risen level with the ledge: onto it at walking pace (the beam is 16 u wide; the rest of the hop carries ~25 u)
		if (held[ei] && level.framenum - held[ei] <= 2)
		{
			self->velocity[0] = face_st[ei][0] * 100.f;
			self->velocity[1] = face_st[ei][1] * 100.f;
			ladderback_cmd(ucmd, SHORT2ANGLE(ucmd->angles[YAW] + self->client->ps.pmove.delta_angles[YAW]), face_st[ei], SPEED_RUN);
			held[ei] = level.framenum;
		}
		return;
	}
	float best = 1.f, yaw = 0;
	for (int k = 0; k < 16; k++)
	{
		const float y = DEG2RAD(k * 22.5f);
		vec3_t end = { self->s.origin[0] + cosf(y) * LIPGRAB_REACH, self->s.origin[1] + sinf(y) * LIPGRAB_REACH, self->s.origin[2] };
		trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
		if (tr.fraction < best && !tr.startsolid && (tr.contents & CONTENTS_LADDER))
		{
			best = tr.fraction;
			yaw = RAD2DEG(atan2f(-tr.plane.normal[1], -tr.plane.normal[0]));
		}
	}
	if (best >= 1.f)
		return;
	const vec3_t face = { cosf(DEG2RAD(yaw)), sinf(DEG2RAD(yaw)), 0 };
	if (!held[ei] || level.framenum - held[ei] > HZ)
	{
		hold_start[ei] = level.framenum;
		lipguard_grabs++;
		if (bot_debug->value)
			gi.dprintf("%s LIPGUARD grab at [%.0f %.0f %.0f] %.0f u under the ledge link %d->%d vz %.0f gap %.1f fight %d, %d grabs %d brakes\n", self->client->pers.netname,
				self->s.origin[0], self->s.origin[1], self->s.origin[2], below, cur, next, self->velocity[2], best * LIPGRAB_REACH, b->see_enemies || b->aim.engaged,
				lipguard_grabs, lipguard_brakes);
	}
	held[ei] = level.framenum;
	VectorCopy(face, face_st[ei]);
	self->s.angles[YAW] = yaw;
	ucmd->angles[YAW] = ANGLE2SHORT(yaw);
	ucmd->angles[PITCH] = 0;
	b->bi.viewangles[YAW] = yaw;
	b->bi.viewangles[PITCH] = 0;
	const float gap = best * LIPGRAB_REACH;
	self->velocity[0] = face[0] * gap * HZ;
	self->velocity[1] = face[1] * gap * HZ;
	self->velocity[2] = 200.f;
	ucmd->forwardmove = SPEED_RUN;
	ucmd->sidemove = 0;
	ucmd->upmove = SPEED_RUN;
	ucmd->buttons &= ~BUTTON_ATTACK;
}

// ---------------------------------------------------------------------------
// bot_stalllog: why a bot on a path, with no hold and no fight, stands still. Same stillness test as
// the stop metric (under 40 u/s, 3D). The cause is the one seen on most of the stall's frames. Only
// reads state: no random numbers, nothing written back to the bot.
// ---------------------------------------------------------------------------
#define STALL_MIN_SECONDS 0.5f

enum { ST_BANDAGE, ST_HOLDPOS, ST_WIGGLE, ST_AIR, ST_LADDER, ST_WATER, ST_FALLGUARD, ST_NOPATH, ST_LINKWAIT, ST_NOINPUT, ST_SLOW,
	ST_PLAYER, ST_DOOR, ST_WORLD, ST_FLIP, ST_FREE, ST_COUNT };
static const char *const stall_name[ST_COUNT] = { "bandage", "holdpos", "wiggle", "air", "ladder", "water", "fallguard", "no_path", "link_wait", "no_input", "slow_cmd",
	"blocked_player", "blocked_door", "blocked_world", "dir_flip", "free" };

typedef struct
{
	int frames, last_frame, tally[ST_COUNT], link;
	vec3_t dir;
	const char *mode;
} stall_t;
static stall_t stall_st[MAX_EDICTS];
SEAT_STATE(stall_st, 0)

static int stall_cause(edict_t *self, const stall_t *st)
{
	bot_t *b = &self->bot;
	if (self->client->bandaging || self->client->bandage_stopped)
		return ST_BANDAGE;
	if (b->bi.actionflags & ACTION_HOLDPOS)
		return ST_HOLDPOS;
	if (b->stuck_wander_time > 0 || b->move_wander_time > 0)
		return ST_WIGGLE;
	if (self->waterlevel >= 2)
		return ST_WATER;
	if (b->touching_ladder || OnLadder(self))
		return ST_LADDER;
	if (!self->groundentity)
		return ST_AIR;
	if (level.framenum - stall_guard_frame[self - g_edicts] <= 1)
		return ST_FALLGUARD;
	if (b->next_node == INVALID || b->current_node == INVALID || b->node_list_count == 0)
		return ST_NOPATH;
	if (b->bi.speed <= 0 || VectorEmpty(b->bi.dir))
	{
		int lt = fall_link_type(b->current_node, b->next_node);
		return lt != NODE_MOVE && lt != -1 ? ST_LINKWAIT : ST_NOINPUT;
	}
	if (b->bi.speed < 200.f)
		return ST_SLOW;
	if (st->frames && DotProduct(st->dir, b->bi.dir) < 0)
		return ST_FLIP;
	vec3_t end;
	VectorMA(self->s.origin, 32.f, b->bi.dir, end);
	trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
	if (tr.fraction >= 1.0f && !tr.startsolid)
		return ST_FREE;
	if (tr.ent && tr.ent->client)
		return ST_PLAYER;
	return tr.ent && tr.ent != g_edicts ? ST_DOOR : ST_WORLD;
}

static void stall_flush(edict_t *self, stall_t *st)
{
	if (st->frames >= (int)(STALL_MIN_SECONDS * HZ))
	{
		int best = 0;
		for (int i = 1; i < ST_COUNT; i++)
			if (st->tally[i] > st->tally[best])
				best = i;
		TELE_Stall(self, stall_name[best], st->mode, st->frames, level.framenum - st->last_frame);
		if (bot_debug->value)
			gi.dprintf("%s STALL %s %.1fs at [%.0f %.0f %.0f] mode %s link type %d nodes %d->%d goal %d\n", self->client->pers.netname, stall_name[best], st->frames * FRAMETIME,
				self->s.origin[0], self->s.origin[1], self->s.origin[2], st->mode, st->link, self->bot.current_node, self->bot.next_node, self->bot.goal_node);
	}
	memset(st, 0, sizeof(*st));
}

void BOTLIB_StallLog(edict_t *self)
{
	if (!bot_stalllog->value)
		return;
	bot_t *b = &self->bot;
	stall_t *st = &stall_st[self - g_edicts];
	qboolean stall = IS_ALIVE(self) && (!teamplay->value || (team_round_going && lights_camera_action <= 0)) &&
		b->state == BOT_MOVE_STATE_MOVE && b->goal_node != INVALID && !b->see_enemies && !b->aim.engaged &&
		b->aim.overwatch_until <= level.framenum && b->aim.position_hold_until <= level.framenum && !b->node_poi_holding &&
		self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1] < 40.f * 40.f && fabsf(self->velocity[2]) < 40.f;
	if (st->frames && (!stall || st->last_frame != level.framenum - 1))
		stall_flush(self, st);
	if (!stall)
		return;
	if (!st->frames)
	{
		st->mode = BOTLIB_ModeName(self);
		st->link = fall_link_type(b->current_node, b->next_node);
	}
	st->tally[stall_cause(self, st)]++;
	VectorCopy(b->bi.dir, st->dir);
	st->frames++;
	st->last_frame = level.framenum;
}
