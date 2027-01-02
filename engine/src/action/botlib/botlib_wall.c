// botlib_wall.c -- bot_wall (default 0 = off): no shot while the line of his view ends at a wall short of the enemy, except as near to a part of him
// that shows as people still shoot. Only for that frame. 1 the rifle, 2 the M4, 4 also with more than three of his five points free
#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

#define WL_SHORT 24.f	// the wall is at least this much nearer than he is
#define WL_SIDE 14.f

static cvar_t *bot_wall, *bot_wall_b, *bot_wall_rifle, *bot_wall_m4, *bot_wall_open;

static int wl_bits(const edict_t *self)
{
	if (!bot_wall)
	{
		bot_wall = gi.cvar("bot_wall", "0", 0);
		bot_wall_b = gi.cvar("bot_wall_b", "-1", 0);	// team 2's, -1 = the same
		bot_wall_rifle = gi.cvar("bot_wall_rifle", "24", 0);	// units at his range, with one to three of his five points free
		bot_wall_m4 = gi.cvar("bot_wall_m4", "48", 0);
		bot_wall_open = gi.cvar("bot_wall_open", "48", 0);	// with four or five free
	}
	return (int)(bot_wall_b->value >= 0.f && self->client->resp.team == TEAM2 ? bot_wall_b->value : bot_wall->value);
}

// how far the M4 will have climbed at the next shot, as M4_Fire works it out
static float wl_climb(const edict_t *self)
{
	const gclient_t *c = self->client;
	if (c->weapon->typeNum != M4_NUM || c->pers.m4_mode)
		return 0.f;
	return min(c->machinegun_shots + 1, 23) * -.7f;
}

static edict_t *wl_pass;

static trace_t q_gameabi wl_trace(const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end)
{
	return gi.trace(start, mins, maxs, end, wl_pass, IS_ALIVE(wl_pass) ? MASK_PLAYERSOLID : MASK_DEADSOLID);
}

// the gun fires after this frame's step: his eyes there
static void wl_eyes(edict_t *self, const usercmd_t *ucmd, vec3_t eyes)
{
	pmove_t pm;
	memset(&pm, 0, sizeof(pm));
	pm.s = self->client->ps.pmove;
	pm.s.gravity = sv_gravity->value * self->gravity;
	for (int k = 0; k < 3; k++)
	{
		pm.s.origin[k] = self->s.origin[k] * 8;
		pm.s.velocity[k] = self->velocity[k] * 8;
	}
	pm.cmd = *ucmd;
	pm.snapinitial = true;
	pm.trace = wl_trace;
	pm.pointcontents = gi.pointcontents;
	wl_pass = self;
	BOTLIB_PmoveFrame(&pm);
	for (int k = 0; k < 3; k++)
		eyes[k] = pm.s.origin[k] * 0.125f;
	eyes[2] += pm.maxs[2] == 4.f ? CROUCHING_VIEWHEIGHT : pm.viewheight;
}

static qboolean wl_blocked(edict_t *self, edict_t *e, const usercmd_t *ucmd, int bits)
{
	const gclient_t *c = self->client;
	vec3_t view, eyes, fwd, far, to, at;
	for (int k = 0; k < 2; k++)
		view[k] = SHORT2ANGLE(ucmd->angles[k] + c->ps.pmove.delta_angles[k]);
	view[ROLL] = 0.f;
	view[PITCH] += wl_climb(self);
	wl_eyes(self, ucmd, eyes);
	AngleVectors(view, fwd, NULL, NULL);
	VectorMA(eyes, 8192.f, fwd, far);
	trace_t tr = gi.trace(eyes, NULL, NULL, far, self, MASK_SHOT);
	VectorSubtract(e->s.origin, eyes, to);
	const float d = fmaxf(sqrtf(to[0] * to[0] + to[1] * to[1]), 1.f), along = fwd[0] * to[0] + fwd[1] * to[1];
	if (tr.fraction == 1.f || (tr.ent && (tr.ent->client || tr.ent->takedamage)) || along <= 0.f || VectorDistanceXY(tr.endpos, eyes) >= d - WL_SHORT)
		return false;
	// where the line passes him, and his eyes, chest, legs and shoulders
	VectorMA(eyes, d * d / along, fwd, at);
	const float vh = e->viewheight, side[5] = { 0.f, 0.f, 0.f, WL_SIDE, -WL_SIDE }, up[5] = { vh, vh - 11.f, -16.f, vh - 11.f, vh - 11.f };
	float near = 9999.f;
	int n = 0;
	for (int k = 0; k < 5; k++)
	{
		vec3_t part = { e->s.origin[0] - to[1] / d * side[k], e->s.origin[1] + to[0] / d * side[k], e->s.origin[2] + up[k] };
		const trace_t see = gi.trace(eyes, NULL, NULL, part, self, MASK_SHOT);
		if (see.ent != e && see.fraction < 1.f)
			continue;
		n++;
		near = fminf(near, VectorDistance(part, at));
	}
	if (!n || (n > 3 && !(bits & 4)))
		return false;
	return near > (n > 3 ? bot_wall_open->value : c->weapon->typeNum == M4_NUM ? bot_wall_m4->value : bot_wall_rifle->value);
}

void BOTLIB_WallCmd(edict_t *self, usercmd_t *ucmd)
{
	if (!self->client || !(ucmd->buttons & BUTTON_ATTACK))
		return;
	const int bits = wl_bits(self);
	edict_t *e = self->enemy;
	const gitem_t *w = self->client->weapon;
	if (!bits || !w || !e || !e->client || !IS_ALIVE(e) || !self->bot.see_enemies)
		return;
	if (!((bits & 1) && w->typeNum == SNIPER_NUM) && !((bits & 2) && w->typeNum == M4_NUM))
		return;
	if (!wl_blocked(self, e, ucmd, bits))
		return;
	ucmd->buttons &= ~BUTTON_ATTACK;
}
