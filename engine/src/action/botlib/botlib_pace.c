// botlib_pace.c -- bot_pace (bits, default 0 = off: the build plays as v5.1): kill pace and fights in v5.1 without giving back
// cover (v52pace). Decision logic only; bot_fire's and bot_cover's own settings and lookups are left as they are.
//
//  2 = trailing bursts (bot_view 8) are held through sight flicker: a loss with the trigger down keeps firing for at least
//      0.2 s, sight regained within 0.3 s of it keeps the trigger down for 0.2 s while the view is on the enemy, and the burst
//      fires at the corner within the angle 40 u wide at the spot (8-20 deg, v5.1 8) and into a wall from 40 u (v5.1 96)
//  4 = with bot_fire 64: the crouch ends on the frame the trigger goes up (bot_fire 128's release) where no damaging drop is
//      within a knockback's reach, and is kept where one is (a slow crouched bot next to a lip, the fall guard on top)
//  16 = with 4: the probe reaches 128 u, and the release also needs the bot's own move to stay clear of falls for 0.6 s at a
//       run (BOTLIB_MoveSafe and the pmove strafe check); where it does not, the crouch is kept
//  128 = PACEDBG counters (no effect on play)
#include "../g_local.h"
#include "botlib.h"

#define PC_TRAIL	2
#define PC_STAND	4
#define PC_STANDFAR	16
#define PC_DROP		180.f	// fall height where fall damage starts, a little early (FIGHTLEDGE_DROP)

static cvar_t *bot_pace;

int BOTLIB_PaceBits(void)
{
	if (!bot_pace)
		bot_pace = gi.cvar("bot_pace", "0", 0);
	return (int)bot_pace->value;
}

// counters, cumulative over the match (no effect on play)
int pc_stat[PCS_NUM];
static const char *pcs_name[PCS_NUM] = {
	"trail-draws", "trail-fired", "trail-end-rounds", "trail-end-state", "trail-cone", "trail-near", "trail-wall", "trail-mate",
	"trail-flicker-held", "trail-wide-fired",
	"stand-now", "stand-lip-kept", "stand-lip-probes",
};
static int pc_next_print;

void BOTLIB_PaceStats(void)
{
	if (!BOTLIB_PaceBits() || level.framenum < pc_next_print)
		return;
	if (pc_next_print > level.framenum + 120 * HZ)
		pc_next_print = 0;
	if (!pc_next_print)
	{
		pc_next_print = level.framenum + 60 * HZ;
		return;
	}
	pc_next_print = level.framenum + 60 * HZ;
	char buf[1024];
	size_t len = Q_scnprintf(buf, sizeof(buf), "PACEDBG bits %d cum", BOTLIB_PaceBits());
	for (int i = 0; i < PCS_NUM; i++)
		len += Q_scnprintf(buf + len, sizeof(buf) - len, " %s %d", pcs_name[i], pc_stat[i]);
	gi.dprintf("%s\n", buf);
}

static qboolean pc_spray(edict_t *self)
{
	const gitem_t *w = self->client->weapon;
	return w == FindItemByNum(M4_NUM) || w == FindItemByNum(MP5_NUM) || w == FindItemByNum(MK23_NUM) || w == FindItemByNum(DUAL_NUM);
}

static int pc_rounds(edict_t *self)
{
	const gitem_t *w = self->client->weapon;
	return w == FindItemByNum(M4_NUM) ? self->client->m4_rds : w == FindItemByNum(MP5_NUM) ? self->client->mp5_rds :
		w == FindItemByNum(MK23_NUM) ? self->client->mk23_rds : w == FindItemByNum(DUAL_NUM) ? self->client->dual_rds : 0;
}

// ---- bit 2: trailing bursts through flicker
static int pc_lost[MAX_EDICTS], pc_flick_until[MAX_EDICTS];
SEAT_STATE(pc_lost, 0)
SEAT_STATE(pc_flick_until, 0)

// The trail's drawn time; the loss it was drawn for is remembered for a regained sight
float BOTLIB_PaceTrailTime(edict_t *self, float t)
{
	if (!(BOTLIB_PaceBits() & PC_TRAIL))
		return t;
	pc_lost[self - g_edicts] = self->bot.aim.last_seen_frame;
	return t < 0.2f ? 0.2f : t;
}

// The trail fires when the view is this close to the last perceived point: 8 deg, with bit 2 the angle 40 u wide at it (to 20)
float BOTLIB_PaceTrailCone(edict_t *self, float dist)
{
	if (!(BOTLIB_PaceBits() & PC_TRAIL) || dist < 1.f)
		return 8.f;
	const float c = RAD2DEG(atanf(40.f / dist));
	return c < 8.f ? 8.f : c > 20.f ? 20.f : c;
}

// The trail does not fire into a wall this near along the view: 96 u, with bit 2 40 u. In V51 the 96 u rule refused 64 of
// 117 trail frames (tokyo, 4 min): the corner the enemy went behind is that near, and people spray its edge
float BOTLIB_PaceTrailWall(edict_t *self)
{
	return (BOTLIB_PaceBits() & PC_TRAIL) ? 40.f : 96.f;
}

// Sight back within 0.3 s of a loss the trigger was down at: the trigger stays down for 0.2 s while the bot's own fire decision
// has not taken over, the view is within the trail cone of the enemy, the gun has rounds over the trail's floor and no mate
// or wall is in the line (people's bursts do not stop for a flicker at an edge)
qboolean BOTLIB_PaceTrailFlicker(edict_t *self)
{
	if (!(BOTLIB_PaceBits() & PC_TRAIL) || !self->client || !IS_ALIVE(self) || !pc_spray(self))
		return false;
	const int e = self - g_edicts, now = level.framenum;
	bot_aim_state_t *a = &self->bot.aim;
	if (pc_lost[e] && now - pc_lost[e] <= 3 && now - pc_lost[e] >= 2)
	{
		pc_flick_until[e] = now + 2;
		pc_lost[e] = 0;
	}
	if (now >= pc_flick_until[e])
		return false;
	if (pc_rounds(self) <= 8 || self->client->bandaging ||
		(self->client->weaponstate != WEAPON_READY && self->client->weaponstate != WEAPON_FIRING) || !a->last_target_valid)
		return false;
	vec3_t eye, to, fwd, end;
	VectorCopy(self->s.origin, eye);
	eye[2] += self->viewheight;
	VectorSubtract(a->last_target, eye, to);
	const float dist = VectorNormalize(to);
	AngleVectors(self->client->v_angle, fwd, NULL, NULL);
	if (dist < 64.f || DotProduct(fwd, to) < cosf(DEG2RAD(BOTLIB_PaceTrailCone(self, dist))))
		return false;
	VectorMA(eye, 8192.f, fwd, end);
	trace_t tr = gi.trace(eye, NULL, NULL, end, self, MASK_SHOT);
	if ((tr.ent && tr.ent->client && tr.ent != self && OnSameTeam(self, tr.ent)) || tr.fraction * 8192.f < BOTLIB_PaceTrailWall(self))
		return false;
	pc_stat[PCS_TRAIL_FLICKER]++;
	return true;
}

// ---- bit 4: the crouch release next to drops
static int pc_lip_frame[MAX_EDICTS], pc_lip_near[MAX_EDICTS];
SEAT_STATE(pc_lip_frame, 0)
SEAT_STATE(pc_lip_near, 0)

// A damaging drop (or lava/slime) under the hull moved dist along the flat dir; a wall ends the probe there
static qboolean pc_drop_at(edict_t *self, const vec3_t dir, float dist)
{
	vec3_t start, end, down;
	VectorCopy(self->s.origin, start);
	start[2] += 2.f;
	VectorMA(start, dist, dir, end);
	trace_t tr = gi.trace(start, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
	if (tr.startsolid || tr.allsolid)
		return false;
	VectorCopy(tr.endpos, end);
	VectorCopy(end, down);
	down[2] -= PC_DROP;
	trace_t d = gi.trace(end, self->mins, self->maxs, down, self, MASK_PLAYERSOLID | MASK_WATER);
	if (d.startsolid)
		return false;
	if (d.fraction < 1.0f)
		return (d.contents & (CONTENTS_LAVA | CONTENTS_SLIME)) != 0;
	return true;
}

// A damaging drop within a knockback's reach: 8 ways at 32-96 u, and along the bot's own motion as far as a standing run
// carries it before it can stop (v/6 + 48 u at the speed a stand would reach, 300 u/s, plus 150 u/s of knockback)
static qboolean pc_lip_near_now(edict_t *self)
{
	const int e = self - g_edicts;
	if (pc_lip_frame[e] == level.framenum)
		return pc_lip_near[e];
	pc_lip_frame[e] = level.framenum;
	pc_stat[PCS_STAND_PROBE]++;
	qboolean nearlip = false;
	const float reach = (BOTLIB_PaceBits() & PC_STANDFAR) ? 128.f : 96.f;
	for (int k = 0; k < 8 && !nearlip; k++)
	{
		const float ang = k * (float)M_PI / 4.f;
		const vec3_t dir = { cosf(ang), sinf(ang), 0 };
		for (float dd = 32.f; dd <= reach && !nearlip; dd += 32.f)
			nearlip = pc_drop_at(self, dir, dd);
	}
	if (!nearlip && (BOTLIB_PaceBits() & PC_STANDFAR))
	{
		vec3_t md = { self->bot.bi.dir[0], self->bot.bi.dir[1], 0 };
		if (VectorNormalize(md) > 0.1f && (!BOTLIB_MoveSafe(self, md, 0.6f) || !BOTLIB_PredictStrafeSafe(self, md, 0.6f)))
			nearlip = true;
	}
	vec3_t v = { self->velocity[0], self->velocity[1], 0 };
	if (!nearlip && VectorNormalize(v) > 20.f)
		for (float dd = 48.f; dd <= 48.f + 450.f / 6.f && !nearlip; dd += 24.f)
			nearlip = pc_drop_at(self, v, dd);
	pc_lip_near[e] = nearlip;
	return nearlip;
}

// The weapon's firing state lingers a frame after the trigger: release on the trigger frame itself where no drop is near
qboolean BOTLIB_PaceStandNow(edict_t *self)
{
	if (!(BOTLIB_PaceBits() & PC_STAND) || !(self->bot.bi.actionflags & ACTION_CROUCH) || !self->groundentity)
		return false;
	if (pc_lip_near_now(self))
		return false;
	pc_stat[PCS_STAND_NOW]++;
	return true;
}

// The release is not made next to a damaging drop
qboolean BOTLIB_PaceKeepCrouch(edict_t *self)
{
	if (!(BOTLIB_PaceBits() & PC_STAND) || !self->groundentity)
		return false;
	if (!pc_lip_near_now(self))
		return false;
	pc_stat[PCS_STAND_LIP]++;
	return true;
}

