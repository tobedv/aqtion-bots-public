// botlib_intent.c -- the decision seam (bot_intent 1, team rounds). One place decides speed, hops, holds and crouch:
//
//   BOTLIB_IntentThink    where BOTLIB_Think_Gamemode ran: gathers the inputs, runs the director at 10 Hz, starts routes
//   BOTLIB_IntentArbiter  after Wander, in place of CombatMove, SniperOverwatch and PositionHold: applies the intent
//
// Safety comes after the arbiter and can always overrule it: LedgeAssist, LinkProgress, WaterEscape, StuckWatchdog, FallGuard
// and the prediction vetoes. What the path code needs for links it can't walk slowly (ladders, jumps, swimming) stays with it.

#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

#define NEAR_NODE_DIST 200.f

static int stat_mode[4], stat_dodge, stat_crouch, stat_frames, stat_routes, stat_route_fail, stat_goals, stat_next;
enum { QS_HOLD, QS_NOPATH, QS_BANDAGE, QS_NOCMD, QS_PUSHING, QS_NUM };
static int stat_still[QS_NUM], stat_still_vis, stat_live;	// live round, under 40 u/s on the ground: why (QS_* with no enemy in sight)

// bot_huntnav (T10): why intent_route_model's last call ended as it did, and the node it searched from. Read only by the counters.
enum { RW_OK, RW_SAME, RW_FAR_OK, RW_FAR_FAIL, RW_LADDER, RW_NOREACH, RW_DIJKSTRA, RW_WET, RW_NONODE, RW_NUM };
static int route_why, route_from;
static int model_why = -1;	// bot_reach: how the last intent_route_model call ended (RW_*), whatever bot_huntnav is

int BOTLIB_IntentRouteWhy(void)
{
	return model_why;
}

qboolean BOTLIB_IntentOn(void)
{
	return bot_intent->value && bot_aim->value && teamplay->value && !ctf->value && !esp->value;
}

qboolean BOTLIB_IntentHolding(edict_t *self)
{
	return BOTLIB_IntentOn() && self->bot.intent.hold_until > level.framenum;
}

const char *BOTLIB_IntentModeName(edict_t *self)
{
	static const char *const names[] = { "intent_stop", "intent_walk", "intent_run", "intent_hop" };
	return names[self->bot.intent.speed];
}

static int gun_class(edict_t *self)
{
	const gitem_t *w = self->client->weapon;
	if (w == FindItemByNum(M4_NUM) || w == FindItemByNum(MP5_NUM))
		return INTENT_GUN_SPRAY;
	if (w == FindItemByNum(MK23_NUM) || w == FindItemByNum(DUAL_NUM))
		return INTENT_GUN_PISTOL;
	if (w == FindItemByNum(SNIPER_NUM))
		return INTENT_GUN_SNIPER;
	if (w == FindItemByNum(HC_NUM) || w == FindItemByNum(M3_NUM) || w == FindItemByNum(KNIFE_NUM))
		return INTENT_GUN_CLOSE;
	return INTENT_GUN_OTHER;
}

// bot_fightedge (T4): where a short sideways step breaks the line from the fought enemy's eyes to the bot. The bot knows those eyes:
// it sees him, or saw him in the last second, or (during a cover strafe) where it saw him last.
#define EDGE_STEP 112.f
#define EDGE_MIN_STEP 48.f
#define EDGE_CHEST 11.f
#define EDGE_EYE 22.f
#define EDGE_DROP 48.f		// a stair or two down is fine, a ledge is not
#define EDGE_LOOK_S 0.3f

static unsigned long est_checks, est_side[2], est_none, est_started, est_ready, est_died, est_gaveup, est_first, est_hidden;
static int est_next;

static qboolean edge_enemy_eye(edict_t *self, vec3_t eye)
{
	bot_aim_state_t *a = &self->bot.aim;
	edict_t *e = a->percept_enemy;
	if (!e || !e->inuse || !e->client || e->health <= 0 || a->snap_count <= 0 || a->last_seen_frame <= 0 || level.framenum - a->last_seen_frame > HZ)
		return false;
	if (self->bot.see_enemies && self->enemy == e)
	{
		VectorCopy(e->s.origin, eye);
		eye[2] += e->viewheight;
	}
	else
	{
		VectorCopy(a->snap_org[a->snap_head], eye);
		eye[2] += EDGE_EYE;
	}
	return true;
}

// Opaque world only: glass and bodies are no cover
static qboolean edge_hidden_at(edict_t *self, const vec3_t eye, const vec3_t org)
{
	vec3_t p = { org[0], org[1], org[2] + EDGE_CHEST };
	if (gi.trace(eye, NULL, NULL, p, self, MASK_OPAQUE).fraction >= 1.f)
		return false;
	p[2] = org[2] + EDGE_EYE;
	return gi.trace(eye, NULL, NULL, p, self, MASK_OPAQUE).fraction < 1.f;
}

static qboolean edge_side_ok(edict_t *self, const vec3_t eye, const vec3_t dir)
{
	vec3_t end, spot;
	VectorMA(self->s.origin, EDGE_STEP, dir, end);
	trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
	if (tr.startsolid || tr.allsolid || tr.fraction * EDGE_STEP < EDGE_MIN_STEP)
		return false;
	VectorCopy(tr.endpos, spot);
	if (!edge_hidden_at(self, eye, spot))
		return false;
	// The floor at the spot and halfway there, as the dodge's own ledge check looks for it, but no deeper than a step or two
	for (int k = 0; k < 2; k++)
	{
		vec3_t p, down;
		for (int j = 0; j < 3; j++)
			p[j] = k ? spot[j] : 0.5f * (self->s.origin[j] + spot[j]);
		VectorCopy(p, down);
		down[2] -= EDGE_DROP;
		trace_t g = gi.trace(p, self->mins, self->maxs, down, self, MASK_PLAYERSOLID | MASK_WATER);
		if (g.fraction >= 1.f || (g.contents & (CONTENTS_LAVA | CONTENTS_SLIME | MASK_WATER)))
			return false;
	}
	return true;
}

// -1 left, 1 right, 0 none; the side the bot is already moving to first
static int edge_cover_side(edict_t *self, const vec3_t eye)
{
	vec3_t fwd, right, left, yaw_only = { 0, self->s.angles[YAW], 0 };
	AngleVectors(yaw_only, fwd, right, NULL);
	VectorNegate(right, left);
	const int first = DotProduct(self->velocity, right) >= 0.f ? 1 : -1;
	est_checks++;
	for (int k = 0; k < 2; k++)
	{
		const int side = k ? -first : first;
		if (edge_side_ok(self, eye, side > 0 ? right : left))
		{
			est_side[side > 0]++;
			return side;
		}
	}
	est_none++;
	return 0;
}

static void edge_gather(edict_t *self, bot_intent_input_t *in)
{
	bot_t *b = &self->bot;
	const int now = level.framenum, ws = self->client->weaponstate;
	in->cant_fire = in->bandaging || ws == WEAPON_RELOADING || ws == WEAPON_END_MAG || ws == WEAPON_ACTIVATING || ws == WEAPON_DROPPING ||
		ws == WEAPON_BANDAGING || (in->gun == INTENT_GUN_SNIPER && ws == WEAPON_FIRING && self->client->ps.gunframe > 9);	// rifle frames 10-21: the bolt
	if (in->countdown || !self->groundentity || b->touching_ladder || self->waterlevel > 1)
		return;
	vec3_t eye;
	const qboolean known = edge_enemy_eye(self, eye);
	if (known)
		VectorCopy(eye, b->edge_eye);
	if (b->director.edge)
	{
		in->cover_hidden = !b->see_enemies && edge_hidden_at(self, b->edge_eye, self->s.origin);
		est_hidden += in->cover_hidden;
		return;
	}
	if (!known || now < b->edge_next)
		return;
	const qboolean want_cover = (in->fightedge & 1) && in->cant_fire;
	const qboolean want_first = (in->fightedge & 2) && in->enemy_visible && now >= b->director.dodge_until &&
		(b->director.edge_fresh || now - b->director.edge_fight_last > 2 * HZ);
	if (!want_cover && !want_first)
		return;
	b->edge_next = now + (int)(EDGE_LOOK_S * HZ);
	if (want_cover && !b->see_enemies && edge_hidden_at(self, eye, self->s.origin))
	{
		in->cover_hidden = true;
		return;
	}
	in->cover_side = edge_cover_side(self, eye);
}

static void edge_count(bot_t *b, const bot_intent_input_t *in, int was)
{
	if (!was && b->director.edge)
		est_started++;
	else if (was && !b->director.edge)
	{
		if (!in->cant_fire)
			est_ready++;
		else
		{
			est_gaveup++;
			b->edge_next = level.framenum + (int)(1.5f * HZ);
		}
	}
	est_first += b->director.edge_first;
	b->director.edge_first = 0;
}

void BOTLIB_IntentDeath(edict_t *self)
{
	if (self->is_bot)
		BOTLIB_ModelReachDeath(self);
	if (self->is_bot && self->bot.director.edge)
	{
		est_died++;
		self->bot.director.edge = 0;
	}
}

static void edge_stats(void)
{
	if (level.framenum < est_next)
		return;
	if (est_next && bot_fightedge->value)
		gi.dprintf("BOTLIB_FIGHTEDGE: bits %d checks %lu cover left %lu right %lu none %lu; cover strafes started %lu ended with the gun ready %lu by death %lu gave up %lu; hidden ticks %lu; first strafes to the cover side %lu\n",
			(int)bot_fightedge->value, est_checks, est_side[0], est_side[1], est_none, est_started, est_ready, est_died, est_gaveup, est_hidden, est_first);
	if (est_next && bot_acqframe->value)
		gi.dprintf("BOTLIB_ACQFRAME: new targets seen on the frame they were picked %lu\n", bot_acqframe_hits);
	bot_acqframe_hits = 0;
	est_checks = est_side[0] = est_side[1] = est_none = est_started = est_ready = est_died = est_gaveup = est_first = est_hidden = 0;
	est_next = level.framenum + 30 * HZ;
}

static void intent_gather(edict_t *self, bot_intent_input_t *in, int tick)
{
	bot_t *b = &self->bot;
	bot_aim_state_t *a = &b->aim;
	const int now = level.framenum;

	memset(in, 0, sizeof(*in));
	in->frame = now;
	in->hz = HZ;
	in->dt = tick * FRAMETIME;
	in->countdown = lights_camera_action > 0;
	in->round_s = BOTLIB_RoundFrames() * FRAMETIME;

	VectorCopy(self->s.origin, in->origin);
	VectorCopy(self->velocity, in->velocity);
	in->speed = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	in->on_ground = self->groundentity != NULL;
	in->health = self->health;
	in->gun = gun_class(self);
	in->bandaging = self->client->bandaging != 0;
	in->reloading = self->client->weaponstate == WEAPON_RELOADING;

	in->enemy_visible = b->see_enemies && self->enemy;
	in->enemy_dist = in->enemy_visible ? b->enemy_dist : 0.f;
	in->enemy_node = in->enemy_visible ? self->enemy->bot.current_node : INVALID;
	in->since_sight = a->last_seen_frame > 0 ? (now - a->last_seen_frame) * FRAMETIME : 1e9f;
	in->never_seen = !in->enemy_visible && (a->last_seen_frame <= 0 || in->since_sight > in->round_s);
	if (a->snap_count > 0)
	{
		in->has_last_seen = true;
		VectorCopy(a->snap_org[a->snap_head], in->last_seen);
		in->last_seen_dist = VectorDistance(self->s.origin, in->last_seen);
	}
	in->press_ok = BOTLIB_CpaceHunt(self, in->since_sight, a->last_seen_frame, 2.f);
	in->firing = ((self->client->buttons & BUTTON_ATTACK) || self->client->weaponstate == WEAPON_FIRING) && !BOTLIB_AIM_SuppressFiring(self);
	in->since_fire = a->last_fire_frame > 0 ? (now - a->last_fire_frame) * FRAMETIME : 1e9f;
	in->fire_ready = in->enemy_visible && !in->reloading && now + 1 >= a->react_done_frame;
	in->since_kill = b->intent_kill_frame > 0 ? (now - b->intent_kill_frame) * FRAMETIME : 1e9f;

	in->chain_active = BOTLIB_StrafeJumpActive(self);
	if (in->speed < 40.f && in->on_ground)
		b->intent_still_frames++;
	else
		b->intent_still_frames = 0;
	in->still_s = b->intent_still_frames * FRAMETIME;

	in->has_path = b->state == BOT_MOVE_STATE_MOVE && b->goal_node != INVALID && b->goal_node < numnodes;
	in->goal_dist = in->has_path ? VectorDistance(self->s.origin, nodes[b->goal_node].origin) : 0.f;
	in->link_plain = b->next_node == INVALID || b->next_node >= numnodes || nodes[b->next_node].type == NODE_MOVE;
	in->needs_goal = b->state == BOT_MOVE_STATE_NAV || b->state == BOT_MOVE_STATE_NONE ||
		(b->node_travel_time > 160 && BOTLIB_RoundFrames() > 60 && !lights_camera_action && !holding_on_tie_check);

	in->fightmove = BOTLIB_FightMoveBits();
	in->push_k = BOTLIB_CpacePushK(self);
	BOTLIB_HabLegs(self, in->leg_k);
	BOTLIB_HabULegs(self, in->uleg);
	in->fightedge = (int)bot_fightedge->value;
	if (in->fightedge)
		edge_gather(self, in);
}

static void intent_route(edict_t *self, int node)
{
	bot_t *b = &self->bot;
	if (node == b->goal_node || node == b->current_node)
		return;
	stat_routes++;
	if (BOTLIB_CanGotoNode(self, nodes[node].nodenum, false) && !BOTLIB_PathWet(self))
	{
		b->tele_goal = TELE_GOAL_HUNT;
		return;
	}
	stat_route_fail++;
	DLOG(BOTLIB_DLogGoalEnd(self, "no-route"));
	b->goal_node = INVALID;
	b->node_list_count = 0;
	b->state = BOT_MOVE_STATE_NAV;
}

// The model routes every bot about once a second. The closest-node search in BOTLIB_CanGotoNode (box traces to every node in range) is
// what makes that dear, and a bot walking a path knows its node. It still goes the long way when it doesn't.
static qboolean intent_route_model(edict_t *self, int node)
{
	bot_t *b = &self->bot;
	const int cur = b->current_node, nxt = b->next_node;
	if (cur == INVALID || cur >= numnodes || VectorDistance(self->s.origin, nodes[cur].origin) > 128.f)
	{
		intent_route(self, node);
		model_why = b->state == BOT_MOVE_STATE_MOVE ? RW_FAR_OK : RW_FAR_FAIL;
		if (bot_huntnav->value)
		{
			route_from = b->current_node;
			route_why = b->state == BOT_MOVE_STATE_MOVE ? RW_FAR_OK : RW_FAR_FAIL;
		}
		return b->state == BOT_MOVE_STATE_MOVE;
	}
	// Finish the link it is on: a new route from the node behind turns a running bot round, and the straight line from here to
	// the first node of that route can cross a corner
	qboolean through = false;
	if (bot_model_link->value && b->state == BOT_MOVE_STATE_MOVE && nxt != INVALID && nxt < numnodes && nxt != cur && nxt != node && nodes[nxt].type == NODE_MOVE &&
		VectorDistance(self->s.origin, nodes[nxt].origin) < 256.f)
		for (int l = 0; l < nodes[cur].num_links && !through; l++)
			through = nodes[cur].links[l].targetNode == nxt;
	const int from = through ? nxt : cur;
	const qboolean hn = bot_huntnav->value != 0;
	if (hn)
	{
		route_from = from;
		route_why = RW_SAME;
	}
	model_why = RW_SAME;
	if (node == b->goal_node || node == from)
		return b->state == BOT_MOVE_STATE_MOVE;
	stat_routes++;
	model_why = nodes[node].type == NODE_LADDER ? RW_LADDER : !BOTLIB_NAV_CanReach(from, node) ? RW_NOREACH : RW_DIJKSTRA;
	b->node_list_count = 0;		// BOTLIB_DijkstraPath appends to what is there, and takes next_node from the front
	if (hn)
		route_why = nodes[node].type == NODE_LADDER ? RW_LADDER : !BOTLIB_NAV_CanReach(from, node) ? RW_NOREACH : RW_DIJKSTRA;
	if (nodes[node].type != NODE_LADDER && BOTLIB_NAV_CanReach(from, node) && BOTLIB_DijkstraPath(self, from, node, false))
	{
		if (hn)
			route_why = RW_WET;
		b->goal_node = node;
		if (b->node_list_count && b->node_list_count < MAX_NODELIST - 1)
		{
			b->node_list[b->node_list_count++] = node;
			b->node_list[b->node_list_count] = INVALID;
		}
		if (through && b->node_list_count < MAX_NODELIST - 2)
		{
			memmove(b->node_list + 1, b->node_list, (b->node_list_count + 1) * sizeof(b->node_list[0]));
			b->node_list[0] = nxt;
			b->node_list_count++;
			b->node_list_current = 0;
			b->current_node = cur;
			b->next_node = nxt;
		}
		self->node_timeout = 0;
		b->state = BOT_MOVE_STATE_MOVE;
		model_why = RW_WET;
		if (!BOTLIB_PathWet(self))
		{
			b->tele_goal = TELE_GOAL_HUNT;
			model_why = RW_OK;
			if (hn)
				route_why = RW_OK;
			return true;
		}
	}
	stat_route_fail++;
	DLOG(BOTLIB_DLogGoalEnd(self, "no-route"));
	b->goal_node = INVALID;
	b->node_list_count = 0;
	b->state = BOT_MOVE_STATE_NAV;
	return false;
}

qboolean BOTLIB_IntentGoto(edict_t *self, int node)
{
	self->bot.goal_node = INVALID;
	BOTLIB_NAV_SetHardCost(100.f);
	const qboolean ok = intent_route_model(self, node);
	BOTLIB_NAV_SetHardCost(0.f);
	return ok && self->bot.goal_node == node;
}

static int nearest_node(vec3_t pos)
{
	int best = INVALID;
	float bd = NEAR_NODE_DIST;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type == NODE_WATER || nodes[i].type == NODE_LADDER)
			continue;
		float d = VectorDistance(pos, nodes[i].origin);
		if (d < bd)
		{
			bd = d;
			best = i;
		}
	}
	return best;
}

// A route that ends where the bot will be in a second ends every hop chain with it: go on from there to where the model says the bot
// goes next. The first leg is the decision; this only keeps the path ahead long enough to run on.
static void intent_route_extend(edict_t *self, int to)
{
	bot_t *b = &self->bot;
	const int goal = b->goal_node, cur = b->current_node, nxt = b->next_node, at = b->node_list_current, count = b->node_list_count;
	if (b->state != BOT_MOVE_STATE_MOVE || goal == INVALID || goal >= numnodes || to == goal || count < 2 || count >= MAX_NODELIST / 2 || b->node_list[count - 1] != goal || !BOTLIB_NAV_CanReach(goal, to))
		return;
	b->node_list_count = count - 1;		// the route's goal is listed twice at the end
	const qboolean ok = BOTLIB_DijkstraPath(self, goal, to, false) && b->node_list_count < MAX_NODELIST - 2;
	b->current_node = cur;
	b->next_node = nxt;
	b->node_list_current = at;
	if (ok)
	{
		b->goal_node = to;
		b->node_list[b->node_list_count++] = to;
		b->node_list[b->node_list_count] = INVALID;
		if (!BOTLIB_PathWet(self))
			return;
	}
	b->goal_node = goal;
	b->node_list_count = count;
	b->node_list[count - 1] = goal;
	b->node_list[count] = INVALID;
}

// Nav graphs have sinks: places a player can reach and whose links don't lead out. A bot whose nearest node is in one gets no goal from
// anything, and stands there until the round ends. Walk to a node in sight that has somewhere to go.
#define SINK_RADIUS 512.f
#define SINK_TRY_FRAMES (2 * HZ)

static int reach_count(int node)
{
	const byte *set = BOTLIB_NAV_ReachableFrom(node);
	int c = 0;
	if (set)
		for (int i = 0; i < numnodes; i++)
			c += set[i];
	return c;
}

static qboolean intent_leave_sink(edict_t *self)
{
	bot_t *b = &self->bot;
	if (level.framenum < b->intent_sink_next || !self->groundentity)
		return false;
	b->intent_sink_next = level.framenum + SINK_TRY_FRAMES;
	const int cur = b->current_node;
	if (cur != INVALID && cur < numnodes && reach_count(cur) >= numnodes / 2)
		return false;
	int best = INVALID;
	float bd = SINK_RADIUS;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type != NODE_MOVE || i == cur)
			continue;
		const float d = VectorDistance(self->s.origin, nodes[i].origin);
		if (d >= bd || !nodes[i].num_links || nodes[i].origin[2] > self->s.origin[2] + 48.f)	// a walk, not a climb
			continue;
		if (gi.trace(self->s.origin, self->mins, self->maxs, nodes[i].origin, self, MASK_PLAYERSOLID).fraction < 1.f || reach_count(i) < numnodes / 2)
			continue;
		best = i;
		bd = d;
	}
	if (bot_debug->value)
		gi.dprintf("BOTLIB_INTENT SINK %s at [%.0f %.0f %.0f] node %d reaches %d of %d; walking to %d (%.0f u)\n", self->client->pers.netname, self->s.origin[0], self->s.origin[1], self->s.origin[2], cur,
			cur != INVALID && cur < numnodes ? reach_count(cur) : 0, numnodes, best, best != INVALID ? bd : 0.f);
	if (best == INVALID)
		return false;
	DLOG(BOTLIB_DLogGoal(self, "dead-end"));
	int to = nodes[best].links[0].targetNode;
	b->node_list_count = 0;
	if (to == INVALID || to >= numnodes || !BOTLIB_DijkstraPath(self, best, to, false))
		return false;
	memmove(b->node_list + 1, b->node_list, (b->node_list_count + 1) * sizeof(b->node_list[0]));
	b->node_list[0] = best;
	b->node_list_count++;
	b->node_list_current = 0;
	// Not a link Wander knows: the first leg is a straight line, which the trace above checked
	b->current_node = best;
	b->next_node = b->node_list[1];
	b->goal_node = to;
	b->state = BOT_MOVE_STATE_MOVE;
	self->node_timeout = 0;
	return true;
}

// The goal ran out between two of the model's decisions: on towards the zone it said comes next, not wherever the goal chain would go
qboolean BOTLIB_IntentModelOnward(edict_t *self)
{
	vec3_t pos;
	if (BOTLIB_DrillGoal(self))
		return true;	// bot_drill: the rig's landing
	if (!bot_model_onward->value || !BOTLIB_ModelActive() || BOTLIB_AfterEnd(1) || !BOTLIB_ModelOnward(self, pos))
		return false;
	const int n = nearest_node(pos);
	if (n == INVALID || n == self->bot.current_node)
		return false;
	if (BOTLIB_TopGoalBits() && BOTLIB_TopGoalAsk(self, n, "onward"))
		return false;
	DLOG(BOTLIB_DLogGoal(self, "onward"));
	self->bot.goal_node = INVALID;
	BOTLIB_ModelRouteStart();
	const qboolean ok = intent_route_model(self, n);
	BOTLIB_TopGoalFree(self);
	BOTLIB_ModelRouteMark(true);
	return ok;
}

// bot_model_hopexec: a chain's route ends where the model's last decision ended. On to the zone it said comes next, or, when the route goes
// there already, straight on the way the bot is moving: its next decision routes it from wherever that is.
#define CHAIN_ONWARD_DIST 480.f

qboolean BOTLIB_IntentChainOnward(edict_t *self)
{
	bot_t *b = &self->bot;
	const int goal = b->goal_node;
	if (!BOTLIB_ModelActive() || goal == INVALID || goal >= numnodes)
		return false;
	vec3_t pos;
	if (BOTLIB_ModelOnward(self, pos))
	{
		const int n = nearest_node(pos);
		if (n != INVALID && n != goal && VectorDistance(nodes[n].origin, nodes[goal].origin) > 128.f && !(BOTLIB_TopGoalActs(self) && BOTLIB_TopGoalNodeBack(self, n)))
		{
			DLOG(BOTLIB_DLogGoal(self, "chain-on"));
			intent_route_extend(self, n);
			if (b->goal_node != goal)
				return true;
		}
	}
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	if (sp < 200.f)
		return false;
	VectorMA(self->s.origin, CHAIN_ONWARD_DIST / sp, self->velocity, pos);
	pos[2] = self->s.origin[2];
	const int n = nearest_node(pos);
	if (n == INVALID || n == goal)
		return false;
	const float dx = nodes[n].origin[0] - nodes[goal].origin[0], dy = nodes[n].origin[1] - nodes[goal].origin[1], d = sqrtf(dx * dx + dy * dy);
	if (d < 128.f || (dx * self->velocity[0] + dy * self->velocity[1]) / (d * sp) < 0.7f)
		return false;
	intent_route_extend(self, n);
	return b->goal_node != goal;
}

// bot_huntnav (T10) bit 1: the model path's route requests while hunting, how each ended, the commonest (from, to) node pairs that found
// no route, and what the routes found hold. Counts only: nothing here changes a route.
#define HN_PAIRS 512
#define HN_TOP 8
static struct
{
	char map[MAX_QPATH];
	unsigned long decisions, pending, kept, kept_far, req, why[RW_NUM], from_out, to_out, ok_n, ok_ladder, ok_water, ok_drop, ok_jump;
	double ok_len, ok_line;
	int next_print, npairs, lost;
	struct { int from, to, n; float tp[3], at[3]; } pair[HN_PAIRS];
} hn;

static void huntnav_map(void)
{
	if (strcmp(hn.map, level.mapname))
	{
		memset(&hn, 0, sizeof(hn));
		Q_strlcpy(hn.map, level.mapname, sizeof(hn.map));
		hn.next_print = level.framenum + 60 * HZ;
	}
}

void BOTLIB_HuntNavDecide(edict_t *self, qboolean pending, const vec3_t target)
{
	huntnav_map();
	hn.decisions++;
	if (pending)
	{
		hn.pending++;
		return;
	}
	hn.kept++;
	// a kept route often runs on past the target (bot_model_leg extends it to the next zone): it counts as going there if it passes within 256 u
	const bot_t *b = &self->bot;
	qboolean passes = false;
	for (int k = b->node_list_current > 0 ? b->node_list_current : 0; k < b->node_list_count && k < MAX_NODELIST && !passes; k++)
	{
		const int a = b->node_list[k];
		if (a == INVALID || a >= numnodes)
			break;
		passes = DistanceSquared(nodes[a].origin, target) < 256.f * 256.f;
	}
	hn.kept_far += !passes;
}

static int link_type(int a, int c)
{
	for (int l = 0; l < nodes[a].num_links; l++)
		if (nodes[a].links[l].targetNode == c)
			return nodes[a].links[l].targetNodeType;
	return INVALID;
}

static void huntnav_note(edict_t *self, int why, int from, int to, const vec3_t target)
{
	const bot_t *b = &self->bot;
	huntnav_map();
	hn.req++;
	hn.why[why]++;
	if (why == RW_OK)
	{
		qboolean ladder = false, water = false, drop = false, jump = false;
		float len = 0.f;
		float *prev = self->s.origin;
		for (int k = 0; k < b->node_list_count && k < MAX_NODELIST; k++)
		{
			const int a = b->node_list[k];
			if (a == INVALID || a >= numnodes)
				break;
			len += VectorDistance(prev, nodes[a].origin);
			prev = nodes[a].origin;
			ladder |= nodes[a].type == NODE_LADDER;
			water |= nodes[a].type == NODE_WATER;
			const int c = k + 1 < b->node_list_count ? b->node_list[k + 1] : INVALID;
			if (c == INVALID || c >= numnodes)
				continue;
			const int t = link_type(a, c);
			ladder |= t == NODE_LADDER || t == NODE_LADDER_UP || t == NODE_LADDER_DOWN;
			water |= t == NODE_WATER;
			drop |= t == NODE_STAND_DROP || t == NODE_CROUCH_DROP || t == NODE_UNSAFE_DROP;
			jump |= t == NODE_JUMP || t == NODE_JUMPPAD || t == NODE_BOXJUMP;
		}
		hn.ok_n++;
		hn.ok_ladder += ladder;
		hn.ok_water += water;
		hn.ok_drop += drop;
		hn.ok_jump += jump;
		hn.ok_len += len;
		hn.ok_line += VectorDistance(self->s.origin, nodes[to].origin);
		return;
	}
	if (why != RW_NOREACH && why != RW_DIJKSTRA && why != RW_FAR_FAIL && why != RW_NONODE && why != RW_WET)
		return;
	if ((int)bot_huntnav->value & 2)
		gi.dprintf("BOTLIB_HUNTNAV FAIL: map %s why %d from %d to %d at [%.0f %.0f %.0f] cur %d (%.0f u) water %d target [%.0f %.0f %.0f]\n", level.mapname, why, from, to,
			self->s.origin[0], self->s.origin[1], self->s.origin[2], b->current_node,
			b->current_node >= 0 && b->current_node < numnodes ? VectorDistance(self->s.origin, nodes[b->current_node].origin) : -1.f, self->waterlevel,
			target[0], target[1], target[2]);
	if (why == RW_NOREACH)
	{
		hn.from_out += from == INVALID || from >= numnodes || !BOTLIB_NAV_InCore(from);
		hn.to_out += to == INVALID || to >= numnodes || !BOTLIB_NAV_InCore(to);
	}
	for (int k = 0; k < hn.npairs; k++)
		if (hn.pair[k].from == from && hn.pair[k].to == to)
		{
			hn.pair[k].n++;
			return;
		}
	if (hn.npairs >= HN_PAIRS)
	{
		hn.lost++;
		return;
	}
	hn.pair[hn.npairs].from = from;
	hn.pair[hn.npairs].to = to;
	hn.pair[hn.npairs].n = 1;
	VectorCopy(target, hn.pair[hn.npairs].tp);
	VectorCopy(self->s.origin, hn.pair[hn.npairs].at);
	hn.npairs++;
}

void BOTLIB_HuntNavPrint(void)
{
	if (!bot_huntnav || !bot_huntnav->value || strcmp(hn.map, level.mapname))
		return;
	const unsigned long nopath = hn.why[RW_NOREACH] + hn.why[RW_DIJKSTRA] + hn.why[RW_FAR_FAIL] + hn.why[RW_NONODE] + hn.why[RW_WET];
	gi.dprintf("BOTLIB_HUNTNAV: map %s hunt decisions %lu (route asked %lu, kept %lu, kept but never within 256 u of the target %lu) requests %lu no path %lu (%.1f%%): "
		"ok %lu same goal %lu off-node ok %lu off-node fail %lu ladder %lu unreachable %lu (from outside the core %lu, to outside %lu) search fail %lu wet %lu no node %lu; "
		"routes found %lu: ladder %lu water %lu drop %lu jump %lu, length/straight %.2f\n", hn.map, hn.decisions, hn.pending, hn.kept, hn.kept_far, hn.req, nopath,
		hn.req ? 100.0 * nopath / hn.req : 0.0, hn.why[RW_OK], hn.why[RW_SAME], hn.why[RW_FAR_OK], hn.why[RW_FAR_FAIL], hn.why[RW_LADDER], hn.why[RW_NOREACH],
		hn.from_out, hn.to_out, hn.why[RW_DIJKSTRA], hn.why[RW_WET], hn.why[RW_NONODE], hn.ok_n, hn.ok_ladder, hn.ok_water, hn.ok_drop, hn.ok_jump,
		hn.ok_line > 0.0 ? hn.ok_len / hn.ok_line : 0.0);
	int used[HN_TOP];
	for (int t = 0; t < HN_TOP; t++)
	{
		int best = -1;
		for (int k = 0; k < hn.npairs; k++)
		{
			qboolean taken = false;
			for (int u = 0; u < t; u++)
				taken |= used[u] == k;
			if (!taken && (best < 0 || hn.pair[k].n > hn.pair[best].n))
				best = k;
		}
		if (best < 0)
			break;
		used[t] = best;
		const int f = hn.pair[best].from, to = hn.pair[best].to;
		const qboolean fo = f >= 0 && f < numnodes, tok = to >= 0 && to < numnodes;
		gi.dprintf("BOTLIB_HUNTNAV PAIR: map %s #%d n %d from %d [%.0f %.0f %.0f] core %d -> to %d [%.0f %.0f %.0f] core %d, target [%.0f %.0f %.0f] bot at [%.0f %.0f %.0f]\n", hn.map, t + 1,
			hn.pair[best].n, f, fo ? nodes[f].origin[0] : 0.f, fo ? nodes[f].origin[1] : 0.f, fo ? nodes[f].origin[2] : 0.f, fo && BOTLIB_NAV_InCore(f),
			to, tok ? nodes[to].origin[0] : 0.f, tok ? nodes[to].origin[1] : 0.f, tok ? nodes[to].origin[2] : 0.f, tok && BOTLIB_NAV_InCore(to),
			hn.pair[best].tp[0], hn.pair[best].tp[1], hn.pair[best].tp[2], hn.pair[best].at[0], hn.pair[best].at[1], hn.pair[best].at[2]);
	}
	if (hn.lost)
		gi.dprintf("BOTLIB_HUNTNAV PAIR: map %s %d failing requests past the %d-pair table\n", hn.map, hn.lost, HN_PAIRS);
}

// bot_height (bits, 0 = off): on maps with a file <bot_height_dir>/<map>.hgt bots leave high ground, and go up to it, about as often as people do.
//  1 = up there: a route that leads below the line is refused in part, for a goal that is up there too
//  2 = below: a route that stays below is exchanged in part for one that ends up there
//  4 = log lines
//  8 = a bot that fell off its way (both ends of its link well above it) looks for a new one at once
// File: "high <z>" is the line; "keep|lift <x0> <y0> <x1> <y1> <part>": the part exchanged for bots standing in that box, first match counts.
//   "go <x0> <y0> <x1> <y1> <u>": places up there in that box count as u units nearer when a new goal is drawn.
#define HGT_MAX 32
#define HGT_STAY 1.5f	// s on one side of the line before it counts
#define HGT_NO 8.f		// s a refusal and its new goal hold
#define HGT_YES 8.f		// s a way that was let through is left alone
#define HGT_FAR 400.f
//   "move <x0> <y0> <x1> <y1> <rate>": bots up there in that box with nobody in view go to a place outside it, so often a minute.
//   "last <share>": keep and lift count for this share against the last enemy alive too; without it he is hunted wherever he is.
static cvar_t *bot_height, *bot_height_dir, *bot_height_b;	// _b: team 2's bits, for tests (-1 = as bot_height)
static struct { char map[64]; qboolean ok; float z, last; int n; struct { float x0, y0, x1, y1, part; char kind; } a[HGT_MAX]; } hgt;
static struct { qboolean high, swap, move, one; int fell; int since, until, goal, leg, leg_frame; const char *why; vec3_t at; int seen; } hgb[MAX_CLIENTS + 1];
SEAT_STATE(hgb, 0)
static struct { unsigned long ask[2], swap[2], again, leg, way, other, fail, moves, stuck, fell; } hgc;
static int hgt_next;

static int height_bits(const edict_t *self)
{
	if (!bot_height)
	{
		bot_height = gi.cvar("bot_height", "0", 0);
		bot_height_b = gi.cvar("bot_height_b", "-1", 0);
		bot_height_dir = gi.cvar("bot_height_dir", "bots/height", 0);
	}
	return self && self->client->resp.team == TEAM2 && bot_height_b->value >= 0 ? (int)bot_height_b->value : (int)bot_height->value;
}

static void height_load(void)
{
	if (!strcmp(hgt.map, level.mapname))
		return;
	memset(&hgt, 0, sizeof(hgt));
	memset(hgb, 0, sizeof(hgb));
	hgt_next = 0;
	Q_strncpyz(hgt.map, level.mapname, sizeof(hgt.map));
	char path[MAX_QPATH * 4], line[256], word[16];
	Q_snprintf(path, sizeof(path), "%s/%s.hgt", bot_height_dir->string, level.mapname);
	FILE *f = fopen(path, "r");
	if (!f)
		return;
	while (fgets(line, sizeof(line), f))
	{
		float v[5];
		if (sscanf(line, "high %f", &v[0]) == 1)
		{
			hgt.z = v[0];
			hgt.ok = true;
		}
		else if (sscanf(line, "last %f", &v[0]) == 1)
			hgt.last = Q_clipf(v[0], 0.f, 1.f);
		else if (hgt.n < HGT_MAX && sscanf(line, "%15s %f %f %f %f %f", word, &v[0], &v[1], &v[2], &v[3], &v[4]) == 6 && (!strcmp(word, "keep") || !strcmp(word, "lift") || !strcmp(word, "go") || !strcmp(word, "move")))
		{
			hgt.a[hgt.n].x0 = v[0];
			hgt.a[hgt.n].y0 = v[1];
			hgt.a[hgt.n].x1 = v[2];
			hgt.a[hgt.n].y1 = v[3];
			hgt.a[hgt.n].part = word[0] == 'g' || word[0] == 'm' ? v[4] : Q_clipf(v[4], 0.f, 1.f);
			hgt.a[hgt.n++].kind = word[0];
		}
	}
	fclose(f);
	gi.dprintf("BOTHEIGHT: map %s line %.0f areas %d\n", level.mapname, hgt.z, hgt.n);
}

static int height_box(const vec3_t o, char kind)
{
	for (int i = 0; i < hgt.n; i++)
		if (hgt.a[i].kind == kind && o[0] >= hgt.a[i].x0 && o[1] >= hgt.a[i].y0 && o[0] < hgt.a[i].x1 && o[1] < hgt.a[i].y1)
			return i;
	return -1;
}

static float height_part(const vec3_t o, char kind)
{
	const int i = height_box(o, kind);
	return i >= 0 ? hgt.a[i].part : 0.f;
}

// Does the rest of the route come below the line: two nodes in a row, or its end
static qboolean height_route_low(const bot_t *b)
{
	int low = b->next_node >= 0 && b->next_node < numnodes && nodes[b->next_node].origin[2] < hgt.z, last = b->next_node;
	for (int i = max(0, b->node_list_current); i < b->node_list_count && i < MAX_NODELIST; i++)
	{
		const int n = b->node_list[i];
		if (n == INVALID || n >= numnodes)
			break;
		if (n == last)
			continue;
		last = n;
		low = nodes[n].origin[2] < hgt.z ? low + 1 : 0;
		if (low > 1)
			return true;
	}
	return b->goal_node >= 0 && b->goal_node < numnodes && nodes[b->goal_node].origin[2] < hgt.z;
}

static qboolean height_go(edict_t *self, int node, qboolean stay_up)
{
	DLOG(BOTLIB_DLogGoal(self, "height"));
	self->bot.goal_node = INVALID;
	if (stay_up)
		BOTLIB_NAV_SetFloor(hgt.z);
	const qboolean ok = intent_route_model(self, node);
	BOTLIB_NAV_SetFloor(-99999.f);
	return ok && self->bot.goal_node == node;
}

// A place above the line that isn't here, and rather towards where the bot was going. stay_up: only what it gets to without coming down
static int height_pick(const edict_t *self, int toward, qboolean stay_up, int not_in)
{
	static byte seen[MAX_PNODES];
	static int q[MAX_PNODES];
	int count = 0, best = INVALID;
	float bs = 1e30f;
	if (stay_up)
	{
		const int from = self->bot.current_node;
		if (from == INVALID || from >= numnodes || numnodes > MAX_PNODES)
			return INVALID;
		memset(seen, 0, sizeof(seen));
		seen[q[count++] = from] = 1;
		for (int i = 0; i < count; i++)
			for (int l = 0; l < nodes[q[i]].num_links; l++)
			{
				const int t = nodes[q[i]].links[l].targetNode;
				if (t != INVALID && t < numnodes && !seen[t] && nodes[t].inuse && nodes[t].origin[2] >= hgt.z && nodes[q[i]].links[l].targetNodeType != NODE_POI_LOOKAT)
					seen[q[count++] = t] = 1;
			}
	}
	for (int i = 0; i < 64; i++)
	{
		const int n = stay_up ? q[rand() % count] : rand() % numnodes;
		if (!nodes[n].inuse || nodes[n].type != NODE_MOVE || !nodes[n].num_links || nodes[n].origin[2] < hgt.z || (not_in >= 0 && height_box(nodes[n].origin, 'm') == not_in))
			continue;
		const float d = VectorDistance(self->s.origin, nodes[n].origin);
		if (stay_up && d < HGT_FAR)
			continue;
		const float s = (stay_up ? 0.25f : 1.f) * d + (toward != INVALID ? VectorDistance(nodes[toward].origin, nodes[n].origin) : 0.f) + 800.f * random() - height_part(nodes[n].origin, 'g');
		if (s < bs)
		{
			bs = s;
			best = n;
		}
	}
	return best;
}

static int height_enemies(const edict_t *self)
{
	int n = 0;
	for (int i = 0; i < num_players; i++)
		n += players[i]->solid != SOLID_NOT && players[i]->health > 0 && players[i]->client->resp.team != self->client->resp.team;
	return n;
}

static void height_fell(edict_t *self, int k)
{
	bot_t *b = &self->bot;
	const int c = b->current_node, n = b->next_node, g = b->goal_node;
	const qboolean off = self->groundentity && !b->touching_ladder && b->state == BOT_MOVE_STATE_MOVE && c >= 0 && c < numnodes && n >= 0 && n < numnodes && g >= 0 && g < numnodes &&
		nodes[c].type != NODE_LADDER && nodes[n].type != NODE_LADDER && fminf(nodes[c].origin[2], nodes[n].origin[2]) - self->s.origin[2] > 40.f;
	hgb[k].fell = off ? hgb[k].fell + 1 : 0;
	if (hgb[k].fell < 3)
		return;
	hgb[k].fell = -10;
	b->goal_node = INVALID;
	if (!BOTLIB_CanGotoNode(self, nodes[g].nodenum, false))
		b->goal_node = g;
	else
		hgc.fell++;
}

static void height_check(edict_t *self)
{
	const int bits = height_bits(self);
	if (!(bits & 11) || numnodes <= 0)
		return;
	height_load();
	if (!hgt.ok)
		return;
	bot_t *b = &self->bot;
	const int k = (int)(self - g_edicts);
	if (k < 1 || k > MAX_CLIENTS)
		return;
	if ((bits & 8) && self->health > 0)
		height_fell(self, k);
	const qboolean high = self->s.origin[2] >= hgt.z;
	if (high != hgb[k].high || !team_round_going || lights_camera_action > 0 || self->health <= 0)
	{
		if (self->groundentity || !team_round_going || lights_camera_action > 0)
		{
			if ((bits & 4) && hgb[k].high && !high && team_round_going && lights_camera_action <= 0 && self->health > 0 && level.framenum - hgb[k].since > HGT_STAY * HZ)
				gi.dprintf("BOTHEIGHT down: bot %d why %s from %.0f %.0f %.0f to %.0f %.0f %.0f seen %d\n", k, hgb[k].why ? hgb[k].why : "-", hgb[k].at[0], hgb[k].at[1], hgb[k].at[2], self->s.origin[0], self->s.origin[1], self->s.origin[2], b->see_enemies);
			hgb[k].high = high;
			hgb[k].since = level.framenum;
			hgb[k].until = 0;
			hgb[k].move = false;
		}
		return;
	}
	if (self->groundentity)
		VectorCopy(self->s.origin, hgb[k].at);
	hgb[k].why = b->see_enemies ? "enemy" : !self->groundentity ? hgb[k].why : b->touching_ladder ? "ladder" : b->state != BOT_MOVE_STATE_MOVE ? "no move state" : b->next_node == INVALID || b->goal_node == INVALID ? "no route" : "route high";
	if (!(bits & (high ? 1 : 2)) || level.framenum - hgb[k].since < HGT_STAY * HZ || b->see_enemies || !self->groundentity || b->touching_ladder || b->state != BOT_MOVE_STATE_MOVE ||
		b->next_node == INVALID || b->next_node >= numnodes || b->goal_node == INVALID || b->goal_node >= numnodes)
		return;
	const int was = b->goal_node;
	const int box = high ? height_box(self->s.origin, 'm') : -1;
	if (hgb[k].move && (level.framenum >= hgb[k].until || VectorDistance(self->s.origin, nodes[hgb[k].goal].origin) < 128.f))
		hgb[k].move = false;
	if (!hgb[k].move && box >= 0 && height_box(nodes[was].origin, 'm') == box && random() < hgt.a[box].part / 600.f)
	{
		hgb[k].goal = height_pick(self, INVALID, true, box);
		if (hgb[k].goal != INVALID)
		{
			hgb[k].move = hgb[k].swap = true;
			hgb[k].until = level.framenum + HGT_NO * HZ;
			hgc.moves++;
		}
	}
	if (hgb[k].move)
	{
		if (was == hgb[k].goal || height_go(self, hgb[k].goal, true))
			return;
		hgb[k].move = false;
		hgb[k].until = 0;
		hgc.stuck++;
		height_go(self, was, false);
	}
	if (high ? !height_route_low(b) : nodes[was].origin[2] >= hgt.z)
		return;
	hgb[k].why = "last enemy";
	const int left = height_enemies(self);
	if (left < 1 || (left == 1 && !(hgt.last > 0.f)))
		return;		// the last one is hunted wherever he is
	const qboolean one = left == 1;
	if (one && !hgb[k].one)
		hgb[k].until = 0;	// what was drawn against more doesn't hold
	hgb[k].one = one;
	if (level.framenum >= hgb[k].until)
	{
		hgb[k].swap = random() < height_part(self->s.origin, high ? 'k' : 'l') * (one ? hgt.last : 1.f);
		hgb[k].until = level.framenum + (hgb[k].swap ? HGT_NO : HGT_YES) * HZ;
		hgb[k].goal = INVALID;
		hgc.ask[high]++;
		hgc.swap[high] += hgb[k].swap;
	}
	hgb[k].why = "let through";
	if (!hgb[k].swap)
		return;
	hgb[k].why = "refused, new route";
	qboolean ok = false;
	if (hgb[k].goal != INVALID && VectorDistance(self->s.origin, nodes[hgb[k].goal].origin) > 128.f && height_go(self, hgb[k].goal, high))
	{
		hgc.again++;
		return;
	}
	int to = INVALID;
	if (high && hgb[k].leg_frame == level.framenum && hgb[k].leg != was && nodes[hgb[k].leg].origin[2] >= hgt.z && VectorDistance(self->s.origin, nodes[hgb[k].leg].origin) > 96.f)
	{
		ok = height_go(self, to = hgb[k].leg, true);
		hgc.leg += ok;
	}
	if (!ok && high && nodes[was].origin[2] >= hgt.z)
	{
		ok = height_go(self, to = was, true);
		hgc.way += ok;
	}
	for (int i = 0; i < 3 && !ok; i++)
	{
		to = height_pick(self, high ? was : INVALID, high, -1);
		ok = to != INVALID && height_go(self, to, high);
		hgc.other += ok;
	}
	if (ok)
		hgb[k].goal = to;
	else
	{
		hgc.fail++;
		hgb[k].why = "refused, none";
		hgb[k].swap = false;	// nothing up there it can get to
		height_go(self, was, false);
	}
	if (bits & 4)
		gi.dprintf("BOTHEIGHT: bot %d at %.0f %.0f %.0f node %d goal %d (z %.0f) -> %d (z %.0f) last try %d\n", k, self->s.origin[0], self->s.origin[1], self->s.origin[2], b->current_node, was, nodes[was].origin[2],
			ok ? to : -1, ok ? nodes[to].origin[2] : 0.f, to);
}

static void height_print(void)
{
	if (!hgt.ok || strcmp(hgt.map, level.mapname) || !bot_debug->value || level.framenum < hgt_next)
		return;
	hgt_next = level.framenum + 60 * HZ;
	gi.dprintf("BOTHEIGHT sum: down asked %lu refused %lu, up asked %lu lifted %lu | held again %lu | instead: first leg %lu, high way %lu, another place %lu, none %lu | moved on %lu, no way %lu | fell off %lu\n", hgc.ask[1], hgc.swap[1],
		hgc.ask[0], hgc.swap[0], hgc.again, hgc.leg, hgc.way, hgc.other, hgc.fail, hgc.moves, hgc.stuck, hgc.fell);
}

static void intent_think(edict_t *self);

void BOTLIB_IntentThink(edict_t *self)
{
	BOTLIB_TopGoalFrame(self);
	intent_think(self);
	if (!BOTLIB_DrillBot(self) && !BOTLIB_LootGoing(self))
		height_check(self);
	height_print();
}

static void intent_think(edict_t *self)
{
	bot_t *b = &self->bot;
	const int tick = HZ / 10 > 0 ? HZ / 10 : 1;
	if (BOTLIB_DrillBot(self))
		return;	// bot_drill: the rig owns the goal
	if (level.framenum < b->intent_next)
		return;
	b->intent_next = level.framenum + tick;

	bot_intent_input_t in;
	intent_gather(self, &in, tick);
	const int edge_was = b->director.edge;
	BOTLIB_DirectorRule(&in, &b->director, &b->intent);
	DLOG(BOTLIB_DLogLayer(self, "rules");
		if (bot_rule_stop)
		{
			BOTLIB_DLogRuleWord(self, "rules", "rule", bot_rule_stop);
			if (!strcmp(bot_rule_stop, "stands-too-little"))
			{
				BOTLIB_DLogRule(self, "rules", "owed", bot_rule_owed[0]);
				BOTLIB_DLogRule(self, "rules", "from", bot_rule_owed[1]);
			}
			bot_rule_stop = NULL;
		});
	if (in.fightedge)
		edge_count(b, &in, edge_was);
	if (BOTLIB_ModelActive())
	{
		BOTLIB_ModelDirect(self, &in, &b->intent);
		BOTLIB_ModelRouteStart();
	}
	if (BOTLIB_MoverBits())
		BOTLIB_MoverIntent(self, &in, &b->intent);
	DLOG(BOTLIB_DLogLayer(self, "player-steps"));
	if (BOTLIB_LootRoute(self))	// bot_loot 4: on its way to a gun
		return;

	const bot_intent_t *i = &b->intent;
	if (i->target_node != INVALID && i->target_node < numnodes)
		intent_route(self, i->target_node);
	else if (i->has_target_pos)
	{
		const qboolean hn_on = bot_huntnav->value && BOTLIB_ModelActive() && BOTLIB_ModelHuntRouted(self);
		int n = nearest_node(b->intent.target_pos);
		if (hn_on && n == INVALID)
			huntnav_note(self, RW_NONODE, b->current_node, INVALID, b->intent.target_pos);
		if (n != INVALID)
		{
			if (BOTLIB_ModelActive())
			{
				BOTLIB_NAV_SetHardCost(i->hard_cost);
				BOTLIB_ReactRouteCost(self, true);
				BOTLIB_StillRouteCost(self, true);
				BOTLIB_MvhRouteHold(self, false);
				intent_route_model(self, n);
				hgb[(self - g_edicts) & (MAX_CLIENTS - 1)].leg = n;
				hgb[(self - g_edicts) & (MAX_CLIENTS - 1)].leg_frame = level.framenum;
				BOTLIB_ModelReachRouted(self, n, model_why);
				BOTLIB_MvhRouteHold(self, true);	// bot_mvh 32: no turnaround inside the hold after the last one
				if (hn_on)
					huntnav_note(self, route_why, route_from, n, b->intent.target_pos);
				if (i->has_onward_pos && bot_model_leg->value)
				{
					const int n2 = nearest_node(b->intent.onward_pos);
					if (n2 != INVALID && !(BOTLIB_TopGoalActs(self) && BOTLIB_TopGoalNodeBack(self, n2)))
						intent_route_extend(self, n2);
				}
				if (BOTLIB_TopGoalBits() && BOTLIB_ModelRouteFree(self))
					BOTLIB_TopGoalFree(self);
				BOTLIB_NAV_SetHardCost(0.f);
				BOTLIB_ReactRouteCost(self, false);
				BOTLIB_StillRouteCost(self, false);
			}
			else
				intent_route(self, n);
		}
	}
	if (BOTLIB_ModelActive())
		BOTLIB_ModelRouteMark(i->has_target_pos);
	if (bot_huntnav->value && hn.map[0] && level.framenum >= hn.next_print)
	{
		BOTLIB_HuntNavPrint();
		hn.next_print = level.framenum + 60 * HZ;
	}
	const qboolean tg_routed = BOTLIB_TopGoalBits() && i->has_target_pos && b->state == BOT_MOVE_STATE_MOVE && BOTLIB_TopGoalAsked(self, HZ / 2);	// its own draw, not a far one over it
	if ((i->new_goal && !tg_routed) || (b->state == BOT_MOVE_STATE_NONE && !BOTLIB_IntentHolding(self)))
	{
		stat_goals++;
		BOTLIB_PickLongRangeGoal(self);
		if (BOTLIB_TopGoalBits() && b->tele_goal != TELE_GOAL_HUNT)
			BOTLIB_TopGoalFree(self);
		if (BOTLIB_ModelActive())
			BOTLIB_ModelGoalMark();
		if (b->state != BOT_MOVE_STATE_MOVE && bot_intent_sink->value)
			intent_leave_sink(self);
	}
}

static void intent_stats(void)
{
	if (bot_debug->value && level.framenum >= stat_next)
	{
		if (stat_next)
			gi.dprintf("BOTLIB_INTENT STATS: frames %d stop %d walk %d run %d hop %d dodge %d crouch %d; routes %d failed %d; goal picks %d\n",
				stat_frames, stat_mode[INTENT_STOP], stat_mode[INTENT_WALK], stat_mode[INTENT_RUN], stat_mode[INTENT_HOP], stat_dodge, stat_crouch, stat_routes, stat_route_fail, stat_goals);
		if (stat_next)
			gi.dprintf("BOTLIB_INTENT STILL: live %d visible %d quiet: hold %d no-path %d bandage %d no-cmd %d pushing %d\n",
				stat_live, stat_still_vis, stat_still[QS_HOLD], stat_still[QS_NOPATH], stat_still[QS_BANDAGE], stat_still[QS_NOCMD], stat_still[QS_PUSHING]);
		stat_live = stat_still_vis = 0;
		memset(stat_still, 0, sizeof(stat_still));
		stat_frames = stat_dodge = stat_crouch = stat_routes = stat_route_fail = stat_goals = 0;
		memset(stat_mode, 0, sizeof(stat_mode));
		stat_next = level.framenum + 30 * HZ;
	}
}

void BOTLIB_IntentArbiter(edict_t *self)
{
	bot_t *b = &self->bot;
	bot_aim_state_t *a = &b->aim;
	const bot_intent_t *i = &b->intent;

	BOTLIB_FightMoveIntent(self, &b->intent);
	DLOG(BOTLIB_DLogLayer(self, "fight-move"));
	BOTLIB_CoverIntent(self, &b->intent);
	DLOG(BOTLIB_DLogLayer(self, "cover"));
	BOTLIB_PressIntent(self, &b->intent);
	DLOG(BOTLIB_DLogLayer(self, "press"));
	BOTLIB_PlantIntent(self, &b->intent);
	DLOG(BOTLIB_DLogLayer(self, "plant"));
	BOTLIB_BandIntent(self, &b->intent);
	DLOG(BOTLIB_DLogLayer(self, "bandage"));
	BOTLIB_FstopIntent(self, &b->intent);
	DLOG(BOTLIB_DLogLayer(self, "fight-stop"));
	BOTLIB_AIM_CombatBook(self);
	if (lights_camera_action > 0)
		BOTLIB_RememberEnemySide(self);		// map knowledge for the round, as BOTLIB_PositionHold kept it
	if (self->health < a->last_health)
		a->last_hit_frame = level.framenum;
	a->last_health = self->health;
	if ((self->client->buttons & BUTTON_ATTACK) || self->client->weaponstate == WEAPON_FIRING)
		a->last_fire_frame = level.framenum;

	intent_stats();
	edge_stats();
	stat_frames++;
	stat_mode[i->speed]++;
	if (team_round_going && lights_camera_action <= 0)
	{
		stat_live++;
		if (self->groundentity && self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1] < 1600.f)
		{
			if (b->see_enemies)
				stat_still_vis++;
			else
				stat_still[i->hold_until > level.framenum ? QS_HOLD : self->client->bandaging ? QS_BANDAGE :
					b->state != BOT_MOVE_STATE_MOVE || b->goal_node == INVALID ? QS_NOPATH : b->bi.speed <= 0 || VectorEmpty(b->bi.dir) ? QS_NOCMD : QS_PUSHING]++;
		}
	}

	if (i->drop_fight && !b->see_enemies)
	{
		a->engaged = false;
		a->percept_enemy = NULL;
	}
	// The stuck watchdog, the stall log and telemetry read a deliberate stop from here
	a->position_hold_until = i->hold_until;
	a->overwatch_until = 0;
	a->dodge_state = 0;

	if (self->client->weapon == FindItemByNum(SNIPER_NUM) && b->see_enemies)
		BOTLIB_SniperZoom(self);	// moving with the rifle is only accurate scoped

	// The old fight code in Wander: straight to the usercmd at full speed, past any cap here
	b->bi.actionflags &= ~(ACTION_MOVEFORWARD | ACTION_MOVEBACK | ACTION_MOVELEFT | ACTION_MOVERIGHT);
	if (b->see_enemies)
		b->bi.actionflags &= ~ACTION_BOXJUMP;
	if ((b->bi.actionflags & ACTION_ATTACK) && self->waterlevel <= 1 && !b->touching_ladder)
		b->bi.actionflags &= ~(ACTION_JUMP | ACTION_BOXJUMP);
	if (i->crouch && self->groundentity)
	{
		b->bi.actionflags |= ACTION_CROUCH;
		stat_crouch++;
	}

	// bot_tele_own: which branch of the arbiter wrote the move (the mover's part is mvtag)
	const qboolean town = TELE_OwnOn();
	if (town)
	{
		const char *mt = BOTLIB_MoverOwnTag(self);
		TELE_Own(self, TOWN_MVTAG, mt ? mt : "none");
		TELE_Own(self, TOWN_MOWN, b->touching_ladder ? "ladder" : self->waterlevel > 1 ? "water" : !self->groundentity ?
			(BOTLIB_StrafeJumpActive(self) ? "air_chain" : "air") : "?");
	}
	BOTLIB_LMKind(self, LMK_AIR, 0.f);	// bot_lm: the branch below that wrote the move
	if (b->touching_ladder || self->waterlevel > 1 || !self->groundentity)
	{
		BOTLIB_MoverLegOutcome(self, 0, i->dodge);
		return;
	}
	if (BOTLIB_LootExec(self))
	{
		BOTLIB_LMKind(self, LMK_RUN, 0.f);
		BOTLIB_SteadyOwner(self, 5);
		BOTLIB_MoverLegOutcome(self, 5, i->dodge);
		if (town)
			TELE_Own(self, TOWN_MOWN, "loot");
		return;
	}
	BOTLIB_LMKind(self, LMK_FIGHT, 0.f);
	if (BOTLIB_FightMoveExec(self))
	{
		BOTLIB_SteadyOwner(self, 3);
		BOTLIB_MoverLegOutcome(self, 1, i->dodge);
		if (town)
			TELE_Own(self, TOWN_MOWN, "fightmove");
		return;
	}
	if (BOTLIB_PressExec(self))
	{
		BOTLIB_SteadyOwner(self, 4);
		BOTLIB_MoverLegOutcome(self, 2, i->dodge);
		if (town)
			TELE_Own(self, TOWN_MOWN, "press");
		return;
	}
	if (BOTLIB_CoverExec(self))
	{
		BOTLIB_SteadyOwner(self, 2);
		BOTLIB_MoverLegOutcome(self, 3, i->dodge);
		if (town)
			TELE_Own(self, TOWN_MOWN, "cover");
		return;
	}
	if (i->speed == INTENT_STOP || i->hold_until > level.framenum)
	{
		BOTLIB_LMKind(self, i->hold_until > level.framenum ? LMK_HOLD : LMK_STOP, 0.f);
		BOTLIB_MoverLegOutcome(self, 4, i->dodge);
		if (town)
			TELE_Own(self, TOWN_MOWN, i->hold_until > level.framenum ? (b->see_enemies ? "hold_vis" : "hold") : "stop");
		b->bi.speed = 0;
		VectorClear(b->bi.dir);
		b->node_travel_time = 0;
		if (!a->engaged)
			BOTLIB_HoldLook(self);
		return;
	}
	const float cap = i->speed == INTENT_WALK || (i->walk_on_fire && (b->bi.actionflags & ACTION_ATTACK) && !BOTLIB_AIM_SuppressFiring(self)) || BOTLIB_MoverRifleWalk(self) ? (float)SPEED_WALK : (float)SPEED_RUN;
	if (i->dodge != INTENT_DODGE_NONE && BOTLIB_AIM_DodgeExec(self, i->dodge, cap))
	{
		BOTLIB_SteadyOwner(self, 1);
		BOTLIB_MoverLegOutcome(self, cap < SPEED_RUN ? 6 : 7, i->dodge);
		if (town)
			TELE_Own(self, TOWN_MOWN, "dodge");
		stat_dodge++;
		return;
	}
	BOTLIB_MoverLegOutcome(self, i->dodge != INTENT_DODGE_NONE ? 8 : 5, i->dodge);
	BOTLIB_LMKind(self, i->speed == INTENT_HOP ? LMK_HOP : b->see_enemies ? LMK_VIS : cap < SPEED_RUN ? LMK_WALK : LMK_RUN, cap);
	if (town)
		TELE_Own(self, TOWN_MOWN, cap < SPEED_RUN ? "route_walk" : i->speed == INTENT_HOP ? (BOTLIB_StrafeJumpActive(self) ? "route_chain" : "route_hop") :
			b->see_enemies ? "route_vis" : "route_run");
	// Only ever lowers: a slower speed from the path code is there for a reason
	if (b->bi.speed > cap)
		b->bi.speed = cap;
}
