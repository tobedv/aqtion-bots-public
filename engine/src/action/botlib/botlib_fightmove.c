// botlib_fightmove.c -- bot_fightmove (bits, default 0 = off, v1.7 movement): how a bot moves while an enemy is in view and after
// it is hit, from people's numbers (v5 piece 2; v5move). Bot side of the decision seam: it rewrites the intent the
// directors left and the movement of the arbiter (botlib_intent.c); the fall and stuck guards still run after it.
//
// People against v1.7 bots, 18 maps (fightstats.py, ev_mine.py):
//  - with an enemy in view and the trigger up, people run: M4 median 293 u/s, 6% still (bots 215, 15%); sniper 256 (218),
//    65% of moving frames sideways (52%); pistol 255 (142). With the trigger down both sides match (M4 median 104/100 u/s,
//    67%/60% crouched), so firing keeps the walk and the burst crouch.
//  - a hit on the body: people keep running (-9 u/s over the next second against -42), 9% still (23%), 52% sideways (32%) and
//    29% backwards (23%) relative to the view, crouch +5 points (+11).
//  - a leg hit: people lose 4 u/s in the first second, bots 64; still +5 points over 3 s (+27), crouch +1 (+19). The limp is
//    the same pmove code for both, but it cuts input by the command's timestamp mod 600 ms, and a bot's 100 ms commands land on
//    0..300 four times in six (a person's 8 ms commands: half the time); bots also crouch while bandaging.
//
//  1 = in view, trigger up: no walk and no stop from the model or the fight holds; a sniper strafes across the line as people do
//  2 = hit on the body: after people's reaction a run leg across or away from the shooter, no crouch on it, no stop for 1.5 s
//  4 = leg hit: the limp on a person's duty cycle, no crouch while bandaging, no stop for 1.5 s or to start a bandage
//  8 = alone: the persona pace cap at people's slope (17 u/s a unit of the movement draw) instead of 60
//  16 = fight legs while firing with people's direction shares by weapon (rule director fight_move) instead of 19% forward
//       and 16% back for every gun
#include "../g_local.h"
#include "botlib.h"

#define FM_IN_VIEW	1
#define FM_HIT		2
#define FM_LEGS		4
#define FM_PACE		8

static cvar_t *bot_fightmove;

int BOTLIB_FightMoveBits(void)
{
	if (!bot_fightmove)
		bot_fightmove = gi.cvar("bot_fightmove", "0", 0);
	return (int)bot_fightmove->value;
}

typedef struct
{
	int last_health, hit_frame, dodge_start, dodge_until;
	vec3_t dodge_dir;
	qboolean legged;
	int hits, dodges, dodges_blocked, legs, unheld, unwalked, legs_vetoed;
} fm_state_t;
static fm_state_t fm[MAX_CLIENTS + 1];
SEAT_STATE(fm, 0)

static fm_state_t *fm_of(edict_t *self)
{
	const int i = (int)(self - g_edicts);
	return i > 0 && i <= MAX_CLIENTS ? &fm[i] : NULL;
}

static qboolean fm_firing(edict_t *self)
{
	return (self->client->buttons & BUTTON_ATTACK) || self->client->weaponstate == WEAPON_FIRING || (self->bot.bi.actionflags & ACTION_ATTACK) ||
		BOTLIB_PersPausing(self);	// bot_pers 2048: the player's pause between bursts is still the fight
}

// A leg that runs this way for up to 0.6 s is safe: no wall at once, a floor under the first step, no drop or hazard in the
// free-move look-ahead and a predicted run that neither falls nor sticks (dodge2's lesson: a full-speed leg outruns 0.3 s checks)
static qboolean fm_safe(edict_t *self, const vec3_t dir)
{
	vec3_t end, down;
	VectorMA(self->s.origin, 40.f, dir, end);
	trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
	if (tr.fraction * 40.f < BOTLIB_MoverLegWall(self))
		return false;
	VectorCopy(tr.endpos, end);
	VectorCopy(end, down);
	down[2] -= 72.f;
	tr = gi.trace(end, self->mins, self->maxs, down, self, MASK_PLAYERSOLID | MASK_WATER);
	if (tr.fraction == 1.f || (tr.contents & (CONTENTS_LAVA | CONTENTS_SLIME | MASK_WATER)))
		return false;
	return BOTLIB_MoveSafe(self, dir, 0.6f) && BOTLIB_PredictStrafeSafe(self, dir, 0.6f);
}

static qboolean fm_ladder_type(int t)
{
	return t == NODE_LADDER || t == NODE_LADDER_UP || t == NODE_LADDER_DOWN;
}

// On or within 128 u of a ladder (its node, or the link the route takes next): no bit acts there. The persona traits learnt
// it at gangsta's ladder (#354); round 1 had one fight-time fall from time's ladder top.
static qboolean fm_near_ladder(edict_t *self)
{
	if (self->bot.touching_ladder || OnLadder(self))
		return true;
	const int ns[3] = { self->bot.current_node, self->bot.next_node, self->bot.prev_node };
	for (int k = 0; k < 3; k++)
	{
		const int n = ns[k];
		if (n == INVALID || n < 0 || n >= numnodes)
			continue;
		if (fm_ladder_type(nodes[n].type) && VectorDistance(self->s.origin, nodes[n].origin) <= 128.f)
			return true;
		if (k == 0)
			for (int i = 0; i < nodes[n].num_links; i++)
			{
				const int t = nodes[n].links[i].targetNode;
				if (t != INVALID && t >= 0 && t < numnodes && (fm_ladder_type(nodes[n].links[i].targetNodeType) || fm_ladder_type(nodes[t].type)) &&
					VectorDistance(self->s.origin, nodes[t].origin) <= 128.f)
					return true;
			}
	}
	return false;
}

qboolean BOTLIB_FightMoveNearLadder(edict_t *self)
{
	return fm_near_ladder(self);
}

static qboolean fm_ground_ok(edict_t *self)
{
	return self->groundentity && !self->bot.touching_ladder && self->waterlevel <= 1 && !OnLadder(self) && !fm_near_ladder(self);
}

// The hit: the first health drop of 6+ after 1.5 s without one (bleed ticks are smaller), from an enemy client
static void fm_hit(edict_t *self, fm_state_t *s, int bits)
{
	const int now = level.framenum, hp = self->health;
	const int drop = s->last_health > 0 ? s->last_health - hp : 0;
	s->last_health = hp;
	const qboolean leg_new = self->client->leg_damage && !s->legged;
	s->legged = self->client->leg_damage != 0;
	if (leg_new)
		s->legs++;
	if (drop < 6 || now - s->hit_frame < (int)(1.5f * HZ))
	{
		if (drop >= 6)
			s->hit_frame = now;
		return;
	}
	s->hit_frame = now;
	edict_t *att = self->client->attacker;
	if (!(bits & FM_HIT) || !att || att == self || !att->client || !att->inuse || OnSameTeam(self, att))
		return;
	s->hits++;
	if (leg_new || self->client->attacker_loc == LOC_LDAM || !fm_ground_ok(self))
		return;	// a leg hit limps on (bit 4); people dodge a body hit
	vec3_t to, side, back, try_dir[3];
	VectorSubtract(att->s.origin, self->s.origin, to);
	to[2] = 0;
	if (VectorNormalize(to) < 1.f)
		return;
	VectorSet(side, -to[1], to[0], 0);
	VectorNegate(to, back);
	// People in the second after a body hit: 52% of frames sideways, 29% backwards relative to the view (on the shooter
	// most of the time), 9% still. A side leg keeps the way the bot already goes across the line, as people carry their run.
	const float lat = self->velocity[0] * side[0] + self->velocity[1] * side[1];
	const float sgn = fabsf(lat) > 60.f ? (lat > 0 ? 1.f : -1.f) : (random() < 0.5f ? 1.f : -1.f);
	vec3_t diag = { 0.7071f * (back[0] + sgn * side[0]), 0.7071f * (back[1] + sgn * side[1]), 0 };
	if (random() < 0.62f)
	{
		VectorScale(side, sgn, try_dir[0]);
		VectorScale(side, -sgn, try_dir[1]);
		VectorCopy(diag, try_dir[2]);
	}
	else
	{
		VectorCopy(diag, try_dir[0]);
		VectorCopy(back, try_dir[1]);
		VectorScale(side, sgn, try_dir[2]);
	}
	for (int k = 0; k < 3; k++)
		if (fm_safe(self, try_dir[k]))
		{
			VectorCopy(try_dir[k], s->dodge_dir);
			s->dodge_start = now + (int)((0.1f + 0.15f * random()) * HZ);
			s->dodge_until = s->dodge_start + (int)((0.45f + 0.5f * random()) * HZ);
			s->dodges++;
			DLOG(BOTLIB_DLogRuleWord(self, "fightmove", "rule", "hit"); BOTLIB_DLogRule(self, "fightmove", "lost", drop); BOTLIB_DLogRule(self, "fightmove", "from", 6.f));
			return;
		}
	s->dodges_blocked++;
	s->dodge_start = s->dodge_until = 0;
}

static void BOTLIB_FightMoveStats(void);

// Before the arbiter applies the intent: what the directors asked for, rewritten by the bits
void BOTLIB_FightMoveIntent(edict_t *self, struct bot_intent_s *i)
{
	const int bits = BOTLIB_FightMoveBits();
	fm_state_t *s;
	if (!bits || !(s = fm_of(self)) || !self->client)
		return;
	const int now = level.framenum;
	if (!IS_ALIVE(self) || (teamplay->value && lights_camera_action > 0))
	{
		s->last_health = s->hit_frame = s->dodge_start = s->dodge_until = 0;
		s->legged = false;
		return;
	}
	fm_hit(self, s, bits);
	if (fm_near_ladder(self))
		return;	// by a ladder the directors and the guards have the move as in v1.7
	static int next_print;
	if (now >= next_print || next_print > now + 120 * HZ)
	{
		if (next_print)
			BOTLIB_FightMoveStats();
		next_print = now + 120 * HZ;
	}
	const qboolean dodging = now < s->dodge_until;
	const qboolean hit_recent = now - s->hit_frame < (int)(1.5f * HZ) && s->hit_frame > 0 && (bits & (s->legged ? FM_LEGS : FM_HIT));
	if (dodging || hit_recent)
	{
		// a hit is no reason to stop: people keep moving (still +5 points over 3 s after a leg hit, -3 after a body hit)
		i->hold_until = 0;
		self->bot.director.hold_until = 0;
		if (i->speed < INTENT_RUN)
			i->speed = INTENT_RUN;
	}
	if (dodging)
	{
		// no duck on the dodge leg itself; firing back afterwards keeps its burst crouch (people: +5 points in the second after)
		i->crouch = false;
		i->walk_on_fire = false;
	}
	if ((bits & FM_LEGS) && s->legged && i->hold_until > now && self->client->bandaging)
		i->hold_until = 0;	// the burst crouch stays: a legged bot that fires crouches as people do
	if ((bits & FM_IN_VIEW) && self->bot.see_enemies && self->enemy && !fm_firing(self) && !BOTLIB_MoverOwnsFight(self))
	{
		// the model takes the move back between shots (it is not a fight to it without the trigger); the sniper's strafe stays
		const bot_director_t *d = &self->bot.director;
		if (self->client->weapon == FindItemByNum(SNIPER_NUM) && now < d->dodge_until && d->dodge != INTENT_DODGE_NONE)
			i->dodge = d->dodge;
		if (i->hold_until > now || i->speed == INTENT_STOP)
			s->unheld++;
		else if (i->speed == INTENT_WALK)
			s->unwalked++;
		i->hold_until = 0;
		self->bot.director.hold_until = 0;
		if (i->speed < INTENT_RUN)
			i->speed = INTENT_RUN;
	}
	// Every fight leg the directors ask for must pass the hit dodge's 0.6 s check while the bits are on: the arbiter's own check
	// looks 0.25-0.3 s ahead, and a full-speed strafe outruns it at a cliff edge (dodge2's lesson). The other side, else the route.
	if (i->dodge != INTENT_DODGE_NONE && fm_ground_ok(self))
	{
		vec3_t yaw_only = { 0, self->s.angles[YAW], 0 }, f, r, dir;
		AngleVectors(yaw_only, f, r, NULL);
		const qboolean side = i->dodge == INTENT_DODGE_LEFT || i->dodge == INTENT_DODGE_RIGHT;
		if (side)
			VectorScale(r, i->dodge == INTENT_DODGE_RIGHT ? 1.f : -1.f, dir);
		else
			VectorScale(f, i->dodge == INTENT_DODGE_FORWARD ? 1.f : -1.f, dir);
		if (!fm_safe(self, dir))
		{
			VectorNegate(dir, dir);
			if (side && fm_safe(self, dir))
				i->dodge = i->dodge == INTENT_DODGE_RIGHT ? INTENT_DODGE_LEFT : INTENT_DODGE_RIGHT;
			else
				i->dodge = INTENT_DODGE_NONE;
			s->legs_vetoed++;
		}
	}
}

// In the arbiter, after the intent's holds and crouch: a running hit dodge owns the move. True when it did.
qboolean BOTLIB_FightMoveExec(edict_t *self)
{
	const int bits = BOTLIB_FightMoveBits();
	fm_state_t *s;
	if (!bits || !(s = fm_of(self)))
		return false;
	bot_input_t *bi = &self->bot.bi;
	const int now = level.framenum;
	if ((bits & FM_LEGS) && self->client->bandaging && !fm_firing(self))
		bi->actionflags &= ~ACTION_CROUCH;	// people bandage on their feet (crouch +1 point after a leg hit, bots +19)
	if (now < s->dodge_start || now >= s->dodge_until)
		return false;
	if (!fm_ground_ok(self) || !fm_safe(self, s->dodge_dir))
	{
		s->dodge_until = 0;	// the guards and the route take over
		return false;
	}
	VectorCopy(s->dodge_dir, bi->dir);
	bi->speed = SPEED_RUN;
	bi->actionflags &= ~(ACTION_CROUCH | ACTION_JUMP | ACTION_BOXJUMP | ACTION_MOVEFORWARD | ACTION_MOVEBACK | ACTION_MOVELEFT | ACTION_MOVERIGHT);
	self->bot.node_travel_time = 0;
	return true;
}

// Persona traits: no burst crouch while a hit dodge runs
qboolean BOTLIB_FightMoveNoCrouch(edict_t *self)
{
	fm_state_t *s;
	if (!(BOTLIB_FightMoveBits() & FM_HIT) || !(s = fm_of(self)))
		return false;
	return level.framenum >= s->dodge_start && level.framenum < s->dodge_until;
}

// The persona pace cap: 300 - slope * (0.75 - movement)
float BOTLIB_FightMovePaceSlope(void)
{
	return (BOTLIB_FightMoveBits() & FM_PACE) || (BOTLIB_TravelBits() & TV_PACE) ? 17.f : 60.f;
}

// Last thing before ClientThink. A leg hit limps by the command timestamp (pmove: input off at 0-300 of every 600 ms, cut at
// 300-400): a bot's commands of 1000/HZ ms sit on a phase of 0 and catch 0..300 four times in six; half a command later they
// catch it three times in six, a person's duty cycle.
void BOTLIB_FightMoveCmd(edict_t *self, const usercmd_t *ucmd)
{
#ifdef AQTION_EXTENSION
	if (!(BOTLIB_FightMoveBits() & FM_LEGS) || !self->client || !self->client->leg_damage || ucmd->msec <= 1)
		return;
	const int step = ucmd->msec, half = step / 2;
	pmove_state_t *ps = &self->client->ps.pmove;
	const int phase = (ps->pm_timestamp + step) % step;
	if (phase != half)
		ps->pm_timestamp = (unsigned short)((ps->pm_timestamp + (half - phase + step) % step) % 60000);
#endif
}

static void BOTLIB_FightMoveStats(void)
{
	if (!BOTLIB_FightMoveBits())
		return;
	int h = 0, d = 0, b = 0, l = 0, u = 0, w = 0, v = 0;
	for (int k = 1; k <= MAX_CLIENTS; k++)
	{
		h += fm[k].hits; d += fm[k].dodges; b += fm[k].dodges_blocked; l += fm[k].legs; u += fm[k].unheld; w += fm[k].unwalked;
		v += fm[k].legs_vetoed;
	}
	gi.dprintf("BOTFIGHTMOVE bits %d: body hits %d dodges %d blocked %d leg hits %d; in view, trigger up: holds lifted %d walks lifted %d; "
		"fight legs vetoed %d\n", BOTLIB_FightMoveBits(), h, d, b, l, u, w, v);
}
