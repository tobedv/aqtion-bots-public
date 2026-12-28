// botlib_drill.c -- movement drill rig. bot_drill <file> (empty = off): the first bot runs every line of the file
// N times (bot_drill_n): placed before the take-off facing the landing, routed by the nav to the landing node,
// scored per try. Other bots stand still; the drill bot ignores enemies. Lines: id kind tx ty tz lx ly lz [speed [runup [angle]]].
// angle: the start lies that many degrees off the line through take-off and landing. A people's drop (bot_pdrop) ends at its link's node.
// Console: "DRILL try ..." per try, "DRILL sum ..." per line, "DRILL DONE" at the end (then quit when bot_drill_quit).

#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

#define DR_MAX		1024
#define DR_LAND_XY	48.f
#define DR_LAND_Z	24.f

typedef struct
{
	char id[32], kind[16];
	vec3_t to, land, aim;
	float speed, runup, angle;
	int node;
} drill_t;

typedef struct
{
	int made, fell, wall, back, stall, other, hurt;
	float t_sum;
	int t_n;
} drill_sum_t;

enum { DRP_WAIT, DRP_SETUP, DRP_RUN, DRP_GAP, DRP_DONE };
static drill_t dr[DR_MAX];
static const char *dr_res;
static int dr_res_f;
static drill_sum_t dr_sum[DR_MAX];
static int dr_num = -1, dr_bot, dr_cur, dr_try, dr_phase, dr_t0, dr_land, dr_jumps, dr_bounces, dr_hp0;
static float dr_mind, dr_lift_z, dr_floor_z;
static qboolean dr_air;
static char dr_map[MAX_QPATH];
static cvar_t *bot_drill, *bot_drill_n, *bot_drill_time, *bot_drill_trace, *bot_drill_quit;

static void dr_load(void)
{
	char line[256];
	dr_num = 0;
	FILE *f = fopen(bot_drill->string, "r");
	if (!f)
	{
		gi.dprintf("DRILL cannot open %s\n", bot_drill->string);
		return;
	}
	while (fgets(line, sizeof(line), f) && dr_num < DR_MAX)
	{
		drill_t *d = &dr[dr_num];
		memset(d, 0, sizeof(*d));
		d->speed = -1;
		d->runup = -1;
		if (line[0] == '#')
			continue;
		int nf = sscanf(line, "%31s %15s %f %f %f %f %f %f %f %f %f", d->id, d->kind, &d->to[0], &d->to[1], &d->to[2], &d->land[0], &d->land[1], &d->land[2], &d->speed, &d->runup, &d->angle);
		if (nf < 8)
			continue;
		VectorCopy(d->land, d->aim);
		d->node = BOTLIB_PDropTo(d->to, d->land);
		if (d->node != INVALID)
			VectorCopy(nodes[d->node].origin, d->land);
		if (d->speed < 0)
			d->speed = !strcmp(d->kind, "edge") || !strcmp(d->kind, "drop") ? 300.f : 0.f;
		if (d->runup < 0)
			d->runup = d->speed > 0 ? 128.f : 0.f;
		dr_num++;
	}
	fclose(f);
	memset(dr_sum, 0, sizeof(dr_sum));
	gi.dprintf("DRILL loaded %d drills from %s, %d tries each\n", dr_num, bot_drill->string, (int)bot_drill_n->value);
}

static int dr_nearest_node(const vec3_t p)
{
	int best = INVALID;
	float bd = 1e30f;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type == NODE_LADDER)
			continue;
		float dz = fabsf(nodes[i].origin[2] - p[2]);
		if (dz > 48.f)
			continue;
		float d = VectorDistanceXY(nodes[i].origin, (float *)p) + dz * 2.f;
		if (d < bd)
		{
			bd = d;
			best = i;
		}
	}
	return best;
}

// A path of one link comes back with an empty node list (the bot then reads its goal as reached): fill it in
static qboolean dr_goto(edict_t *self)
{
	qboolean ok = BOTLIB_CanGotoNode(self, dr_land, false);
	bot_t *b = &self->bot;
	if (ok && b->node_list_count == 0 && b->current_node != INVALID && b->current_node != dr_land)
	{
		b->node_list[0] = dr_land;
		b->node_list[1] = INVALID;
		b->node_list_count = 1;
		b->node_list_current = 0;
		b->next_node = dr_land;
		b->goal_node = dr_land;
		b->state = BOT_MOVE_STATE_MOVE;
	}
	return ok;
}

static void dr_setup(edict_t *self, const drill_t *d)
{
	vec3_t h = { d->aim[0] - d->to[0], d->aim[1] - d->to[1], 0 }, s;
	VectorNormalize(h);
	const float ax = cosf(DEG2RAD(d->angle)), ay = sinf(DEG2RAD(d->angle));
	VectorSet(h, h[0] * ax - h[1] * ay, h[0] * ay + h[1] * ax, 0);
	// the start: runup behind the take-off, shortened until the box is clear and there is floor under it
	float r = d->runup;
	for (;; r -= 16.f)
	{
		if (r < 0)
			r = 0;
		VectorMA(d->to, -r, h, s);
		s[2] = d->to[2] + 2.f;
		trace_t st = gi.trace(s, self->mins, self->maxs, s, self, MASK_PLAYERSOLID);
		vec3_t lo = { s[0], s[1], s[2] - 96.f };	// a mined take-off is often a sample in the arc
		trace_t ft = gi.trace(s, self->mins, self->maxs, lo, self, MASK_PLAYERSOLID);
		if ((!st.startsolid && ft.fraction < 1.f) || r <= 0)
		{
			if (!ft.startsolid && ft.fraction < 1.f)
				VectorCopy(ft.endpos, s);
			break;
		}
	}
	VectorCopy(s, self->s.origin);
	VectorCopy(s, self->s.old_origin);
	dr_floor_z = s[2];
	VectorScale(h, d->speed, self->velocity);
	float yaw = RAD2DEG(atan2f(h[1], h[0]));
	self->s.angles[YAW] = yaw;
	self->client->ps.viewangles[YAW] = yaw;
	self->client->v_angle[YAW] = yaw;
	self->client->ps.pmove.pm_flags &= ~(PMF_JUMP_HELD | PMF_TIME_LAND | PMF_TIME_TELEPORT);
	self->client->ps.pmove.pm_time = 0;
	gi.linkentity(self);
	self->health = 100;
	self->client->leg_damage = 0;
	self->enemy = NULL;
	bot_t *b = &self->bot;
	b->state = BOT_MOVE_STATE_NAV;
	b->prev_node = b->current_node = b->next_node = b->goal_node = INVALID;
	b->node_list_count = 0;
	b->stuck_wander_time = 0;
	for (int i = 0; i < 4; i++)
		b->aim.avoid_until[i] = 0;
	b->aim.prog_next = INVALID;
	BOTLIB_PredictJumpReset(self);
	dr_land = d->node != INVALID ? d->node : dr_nearest_node(d->land);
	qboolean routed = dr_land != INVALID && dr_goto(self);
	dr_t0 = level.framenum;
	dr_res = NULL;
	dr_jumps = dr_bounces = 0;
	dr_mind = VectorDistanceXY(s, (float *)d->land);
	dr_air = false;
	dr_hp0 = self->health;
	gi.dprintf("DRILL start %s %d %s at %.0f %.0f %.0f runup %.0f speed %.0f land node %d (%.0f %.0f %.0f) cur %d next %d routed %d list %d\n", d->id, dr_try, d->kind, s[0], s[1], s[2], r, d->speed,
		dr_land, dr_land != INVALID ? nodes[dr_land].origin[0] : 0, dr_land != INVALID ? nodes[dr_land].origin[1] : 0, dr_land != INVALID ? nodes[dr_land].origin[2] : 0,
		b->current_node, b->next_node, routed, b->node_list_count);
	if ((int)gi.cvar("bot_dclimb", "0", 0)->value & 2)
	{
		char buf[1024];
		int at = 0;
		for (int i = 0; i < b->node_list_count && i < 100 && at < (int)sizeof(buf) - 16; i++)
			at += Q_snprintf(buf + at, sizeof(buf) - at, " %d", b->node_list[i]);
		buf[at] = 0;
		gi.dprintf("DRILL route%s\n", buf);
	}
}

static void dr_end(edict_t *self, const drill_t *d, const char *res)
{
	drill_sum_t *u = &dr_sum[dr_cur];
	float t = (level.framenum - dr_t0) / (float)HZ;
	if (!strcmp(res, "made"))
	{
		u->made++;
		u->t_sum += t;
		u->t_n++;
	}
	else if (!strcmp(res, "fell"))
		u->fell++;
	else if (!strcmp(res, "wall"))
		u->wall++;
	else if (!strcmp(res, "back"))
		u->back++;
	else if (!strcmp(res, "stall"))
		u->stall++;
	else
		u->other++;
	qboolean hurt = self->health < dr_hp0 || self->client->leg_damage;
	if (hurt)
		u->hurt++;
	gi.dprintf("DRILL try %s %d %s %s t %.2f jumps %d bounces %d mind %.0f end %.0f %.0f %.0f hurt %d hp %d\n", d->id, dr_try, d->kind, res, t, dr_jumps, dr_bounces, dr_mind,
		self->s.origin[0], self->s.origin[1], self->s.origin[2], hurt, dr_hp0 - self->health);
	dr_phase = DRP_GAP;
	dr_t0 = level.framenum;
	if (++dr_try >= (int)bot_drill_n->value)
	{
		gi.dprintf("DRILL sum %s %s n %d made %d fell %d wall %d back %d stall %d other %d hurt %d rate %.0f%% t %.2f\n", d->id, d->kind, dr_try, u->made, u->fell, u->wall,
			u->back, u->stall, u->other, u->hurt, 100.f * u->made / dr_try, u->t_n ? u->t_sum / u->t_n : 0.f);
		dr_try = 0;
		dr_cur++;
	}
}

qboolean BOTLIB_DrillOn(void)
{
	return bot_drill && bot_drill->string[0];
}

qboolean BOTLIB_DrillBot(edict_t *self)
{
	return BOTLIB_DrillOn() && dr_num > 0 && (int)(self - g_edicts) == dr_bot && dr_phase != DRP_DONE;
}

qboolean BOTLIB_DrillGoal(edict_t *self)
{
	if (!BOTLIB_DrillBot(self))
		return false;
	if (dr_phase == DRP_RUN && dr_land != INVALID)
	{
		self->bot.goal_node = INVALID;
		dr_goto(self);
	}
	return true;
}

// After the enemy search in BOTLIB_Think
void BOTLIB_DrillThink(edict_t *self)
{
	if (!bot_drill)
	{
		bot_drill = gi.cvar("bot_drill", "", 0);
		bot_drill_n = gi.cvar("bot_drill_n", "10", 0);
		bot_drill_time = gi.cvar("bot_drill_time", "5", 0);
		bot_drill_trace = gi.cvar("bot_drill_trace", "0", 0);
		bot_drill_quit = gi.cvar("bot_drill_quit", "1", 0);
	}
	if (!BOTLIB_DrillOn())
		return;
	if (strcmp(dr_map, level.mapname))
	{
		Q_strlcpy(dr_map, level.mapname, sizeof(dr_map));
		dr_num = -1;
	}
	if (dr_num < 0)
	{
		dr_load();
		dr_bot = (int)(self - g_edicts);
		dr_cur = dr_try = 0;
		dr_phase = DRP_WAIT;
		dr_t0 = level.framenum;
	}
	int ei = (int)(self - g_edicts);
	if (ei != dr_bot)
	{
		self->bot.pause_time = 3; // only the drill bot moves
		return;
	}
	for (int i = 1; i <= game.maxclients; i++)
	{
		edict_t *e = g_edicts + i;
		if (e != self && e->inuse && e->is_bot)
			e->bot.pause_time = 3;
	}
	self->enemy = NULL;
	self->bot.see_enemies = false;
	if (dr_phase == DRP_DONE)
		return;
	if (dr_cur >= dr_num)
	{
		gi.dprintf("DRILL DONE %d drills\n", dr_num);
		dr_phase = DRP_DONE;
		if (bot_drill_quit->value)
			gi.AddCommandString("quit\n");
		return;
	}
	const drill_t *d = &dr[dr_cur];
	if (dr_phase == DRP_WAIT)
	{
		if (teamplay->value && (!team_round_going || lights_camera_action))
		{
			dr_t0 = level.framenum;
			return;
		}
		if (level.framenum - dr_t0 < HZ / 2)
			return;
		dr_phase = DRP_SETUP;
	}
	if (dr_phase == DRP_GAP)
	{
		if (level.framenum - dr_t0 < HZ / 4)
			return;
		dr_phase = DRP_SETUP;
	}
	if (dr_phase == DRP_SETUP)
	{
		dr_setup(self, d);
		dr_phase = DRP_RUN;
		return;
	}
	// DRP_RUN
	const float *o = self->s.origin;
	qboolean ground = self->groundentity != NULL;
	float dxy = VectorDistanceXY((float *)o, (float *)d->land);
	if (dxy < dr_mind)
		dr_mind = dxy;
	if (!ground && !dr_air)
	{
		dr_air = true;
		dr_lift_z = o[2];
		if (self->velocity[2] > 100.f)
			dr_jumps++;
	}
	else if (ground && dr_air)
	{
		dr_air = false;
		if (fabsf(o[2] - dr_lift_z) < 12.f && dxy > DR_LAND_XY)
			dr_bounces++;
	}
	if (bot_drill_trace->value)
		gi.dprintf("DRILL trace %s %d f %d at %.0f %.0f %.0f vel %.0f %.0f %.0f g %d cur %d next %d goal %d speed %.0f\n", d->id, dr_try, level.framenum - dr_t0, o[0], o[1], o[2],
			self->velocity[0], self->velocity[1], self->velocity[2], ground, self->bot.current_node, self->bot.next_node, self->bot.goal_node, self->bot.bi.speed);
	if (dr_res && level.framenum > dr_res_f + 2)
	{
		// a people's drop is scored three frames after it ended: the fall's damage comes a frame late
		dr_end(self, d, dr_res);
		return;
	}
	if (!IS_ALIVE(self))
	{
		dr_end(self, d, "dead");
		return;
	}
	// a landing in water (hazel's, wizs's and tokyo's drops) is never on the ground: swimming at the landing counts
	if ((ground && dxy <= DR_LAND_XY && fabsf(o[2] - d->land[2]) <= DR_LAND_Z) ||
		(self->waterlevel >= 2 && dxy <= DR_LAND_XY + 16.f && fabsf(o[2] - d->land[2]) <= 2.f * DR_LAND_Z))
	{
		if (d->node == INVALID)
			dr_end(self, d, "made");
		else if (!dr_res)
			dr_res = "made", dr_res_f = level.framenum;
		return;
	}
	if (ground && o[2] < fminf(dr_floor_z, d->land[2]) - 40.f)
	{
		if (d->node == INVALID)
			dr_end(self, d, "fell");
		else if (!dr_res)
			dr_res = "fell", dr_res_f = level.framenum;
		return;
	}
	if (dr_res)
		return;
	if (dxy > dr_mind + 160.f)
	{
		dr_end(self, d, "back");
		return;
	}
	if (level.framenum - dr_t0 >= (int)(bot_drill_time->value * HZ))
	{
		dr_end(self, d, dr_bounces ? "wall" : dr_jumps ? "other" : "stall");
		return;
	}
	BOTLIB_DrillRoute(self);
}

// Before the path is followed: whatever picked another goal meanwhile, the drill bot goes to the landing
void BOTLIB_DrillRoute(edict_t *self)
{
	if (!BOTLIB_DrillBot(self) || dr_phase != DRP_RUN || dr_land == INVALID)
		return;
	if (self->bot.goal_node == dr_land && self->bot.state == BOT_MOVE_STATE_MOVE && self->bot.next_node != INVALID)
		return;
	if (self->bot.current_node == dr_land)
		return;
	self->bot.goal_node = INVALID;
	if (dr_goto(self) && bot_drill_trace->value)
		gi.dprintf("DRILL reroute to %d (cur %d next %d list %d)\n", dr_land, self->bot.current_node, self->bot.next_node, self->bot.node_list_count);
}
