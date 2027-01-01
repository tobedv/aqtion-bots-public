// botlib_subcmd.c -- bot_subcmd (v97cmd): a bot's movement step as N sub-commands.
//
// A bot thinks once a server frame and used to send one 1000/HZ ms command; people's clients send 30-125 a second. With
// bot_subcmd the frame's command runs as N ClientThinks of 1000/HZ/N ms (the msec split so they add up to the frame). Route
// choice, fights, aiming and firing stay once a frame: every sub-command carries the frame's view angles and buttons, and the
// weapon think and the jump kick run only on the last one, from the frame's final position, as they did after the one command.
//
// value = N (low 4 bits, 2-8; 0/1 = off) + bits:
//   16  a strafe-jump chain's landing inside the frame takes off on the next sub-command (the executor's take-off check runs there)
//   32  a chain's air wish direction is re-aimed on every sub-command (the view stays the frame's)
//   64  double and triple jumps on the way up: after a jump toward a higher next node, a contact still below it jumps again
//  256  bit 128 also on step links and from any speed (below 300 u/s the turn toward the route is all it does)
//  512  sub-commands in the air only: a frame that starts on the ground without a jump is one command (V93's ground kinematics,
//       including its quick 10 Hz acceleration out of corners and stops); a take-off frame's first sub-command is the jump; a landing
//       inside a frame runs the rest of the frame as one command unless the layer jumps there. Predictors run the same.
// 1024  sub-commands only in frames where the layer acts (a chain runs, a re-jump toward a higher node is wanted, the route air
//       strafe applies); every other frame is one command with V93's 50 u/s jump boost, and predictors without the chain's steering
//       run one command a frame (the 25 ms gravity integration raises plain jumps from 33 u to 42 u and overshot 10 Hz-tuned jumps)
// 2048  a jump taken in a sub-stepped frame keeps the arc the same command has at one command a frame (Pmove integrates gravity per
//       command: a 270 u/s hop peaks at 33 u at 100 ms and at 42 u at 25 ms; landings and vetoes are tuned on the 10 Hz arcs);
//       predictors do the same; no separate boost top-up
// 4096  the route air strafe only acts with floor under the expected landing (no strafing out over a drop)
// 8192  the frame's ground state as one command leaves it: slopefix (p_client.c) keeps groundentity after a pmove that lost the
//       floor while vz >= -70, which a 100 ms command only meets on the frame that walks off (vz 0); a 25 ms sub-command that walks
//       off keeps it with the bot already falling (vz -20..-60), and a frame that landed in a sub-command and walked off in a later
//       one is "on ground" where V93's one command was still in the air. The guards then price the next frame as a ground move
//       (lip brake, no air brake) while the bot falls (v101sub: hazel 1925, D4a's walk-link falls). At the frame's end such a stale
//       groundentity is cleared unless pmove had the frame begin on the ground, as the one command's slopefix would have it.
// 16384  the hold of a jump pressed in a frame that began in the air also covers ladder frames: the ladder exit's climb command
//       (upmove) reached the lip floor in an early sub-command and jumped off it in a later one (vz 390, cliff2 1663->1664: half
//       of the passive line's falls in v101sub's local runs); one command a frame cannot jump in a frame that began on the rungs
// 32768  a ground sub-command steers the velocity toward the frame command's own steady-state velocity (its wish vector, clipped to
//       the max speed): the wish points along (target - velocity after friction) with the speed that adds just that error (at most
//       Pmove's 10 x wishspeed x dt). One 100 ms command reaches its target in a frame (friction keeps 40%, acceleration adds 300),
//       25 ms commands with the same wish do not: a 45-degree node corner at 300 u/s overshoots 21 u at 10 Hz, 37 u at 25 ms
//       plain, 12 u steered (an/corner.py). The top speed stays the command's (no gain over V93's ground speed). Jump commands are
//       left alone. Predictors run the same steering.
// 65536  the same for a zero ground command: the target is rest, so the bot brakes against its slide as a person counter-strafes
//       (300 u/s stops in 7 u, 17 u at 10 Hz, 35 u on friction alone at 25 ms)
// 131072  bits 32768/65536 only where safety needs them (v101sub screen 2: steering every ground sub-command cost 29 u/s, because a
//       route that re-aims at its node every frame no longer gets the speed plain acceleration gains in a turn, 322 against 268 u/s
//       on a 30-degree turn): a moving command steers only when its wish is more than 45 degrees off the velocity (corners,
//       reversals) or the fall guard changed the frame's move; an empty command brakes only when the fall guard made it. Predictors
//       steer the sharp turns only (the guard's own stop is priced on friction, the cautious side).
// 262144  a frame that begins on a ladder is one command (v105bundle). Bit 1024 sub-steps a ladder frame when the route air strafe,
//       a chain or a re-jump flags it, though none of them acts on the rungs; each sub-command then sets pm_time again, so pmove
//       skips its ladder check and bot_lad 2's climb (pm_time cleared for the frame) is lost for that frame, and the ladder exit's
//       climb command can jump off the lip in a later sub-command (bit 16384's case). With this bit the rungs keep the one command
//       a frame that bot_lad 2 and V93 were tested with. BOTSUBLAD lines count the ladder frames either way.
//  128  air strafe outside chains: airborne out of sight of enemies on a plain link, the wish direction on every sub-command turns
//       toward the route at the angle Pmove's air acceleration still gains on, up to SUB_AIR_TOP u/s
//
// Kept as one command a frame leaves them: the stuck tracker's last/tmp positions (set from the frame's end), the weapon think
// and jump kick (last sub-command only), the take-off boost of the bot input's jump (scaled so its arc is the 10 Hz one), the
// landing lockout clear (pm_time each sub-command), the waist-deep waterjump rule. Predictors run the same sub-steps.

#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

static cvar_t *bot_subcmd;
qboolean botlib_sub_quiet;	// ClientThink: this sub-command is not the frame's last (no weapon think, no jump kick)

static struct
{
	int jump_frame;		// bit 64: frame of the last take-off by a jump command
	float jump_z;		// ... the take-off height
	int rejumps;		// ... re-jumps made since
} sub_st[MAX_EDICTS];
SEAT_STATE(sub_st, 0)

#define SUB_AIR_TOP	400.f	// bit 128: no gain above this (people's out-of-contact air speed is 335 u/s on average, 350+ half the time)

// bot_debug: what the layer did in a bot's latest frame, for the BOTFALL line (take-off frame)
static struct
{
	int frame, mask, k;	// mask: 1 sub-stepped, 2 chain frame, 4 re-jump frame, 8 strafe frame, 16 air strafe, 32 chain re-aim,
				// 64 re-jump, 128 chain contact take-off, 256 jump held to next frame, 512 slopefix kept a lost floor,
				// 1024 bit 8192 cleared it; k = sub-command that left the ground
} sub_tag[MAX_EDICTS];
SEAT_STATE(sub_tag, 0)

void BOTLIB_SubTag(const edict_t *self, int frame, char *buf, size_t size)
{
	const int ei = (int)(self - g_edicts);
	if (BOTLIB_SubN() <= 1 || sub_tag[ei].frame != frame)
	{
		Q_strlcpy(buf, "-", size);
		return;
	}
	const int m = sub_tag[ei].mask;
	snprintf(buf, size, "%s%s%s%s%s%s%s%s%s%s%s/k%d", (m & 1) ? "S" : "1", (m & 2) ? "c" : "", (m & 4) ? "r" : "", (m & 8) ? "a" : "",
		(m & 16) ? "A" : "", (m & 32) ? "R" : "", (m & 64) ? "J" : "", (m & 128) ? "T" : "", (m & 256) ? "H" : "", (m & 512) ? "P" : "",
		(m & 1024) ? "X" : "", sub_tag[ei].k);
}

static unsigned long sub_n[8];
static unsigned long sub_why[8];
static unsigned long sub_lad[3];	// ladder frames: sub-stepped, of them with pm_time cleared by bot_lad 2, kept one command by 262144
static unsigned long sub_held;	// contact presses held back to the next frame	// bit 128 refusals: no air sub-command outside a chain, sight/fire, no route dir, not a plain link, slow, sharp turn, steep view, ok	// frames, sub-commands, chain contacts, chain take-offs at contact, air re-aims, re-jumps, re-jump releases
static int sub_next;

static int sub_val(void)
{
	if (!bot_subcmd)
		bot_subcmd = gi.cvar("bot_subcmd", "0", 0);
	return (int)bot_subcmd->value;
}

int BOTLIB_SubN(void)
{
	int n = sub_val() & 15;
	return n < 2 ? 1 : (n > 8 ? 8 : n);
}

int BOTLIB_SubBits(void)
{
	return BOTLIB_SubN() > 1 ? (sub_val() & ~15) : 0;
}

// Sub-command i of n of a msec command (the split adds up to msec)
int BOTLIB_SubMsec(int msec, int i, int n)
{
	return msec * (i + 1) / n - msec * i / n;
}

// The bot input's jump adds 50 u/s on the ground: at one 100 ms command a frame that jump peaks at 48 u and lands after 0.7 s.
// Pmove integrates gravity per command, so the same boost on 25 ms commands would peak at 60 u: this is the boost whose arc is
// the 10 Hz one at the sub-command length (h = v^2/2g - v dt/2).
static float sub_boost_raw(void);
static int sub_boost_frame[MAX_EDICTS];
SEAT_STATE(sub_boost_frame, 0)

// The bot input's jump boost was given this frame (botlib_ai.c)
void BOTLIB_SubBoostMark(edict_t *ent)
{
	sub_boost_frame[(int)(ent - g_edicts)] = level.framenum;
}

float BOTLIB_SubJumpBoost(void)
{
	if (BOTLIB_SubN() <= 1 || (BOTLIB_SubBits() & 1024))
		return 50.f;	// bit 1024: frames are one command unless the layer acts; SubThink tops a sub-stepped jump frame up
	return sub_boost_raw();
}

static float sub_boost_raw(void)
{
	const int n = BOTLIB_SubN();
	if (n <= 1)
		return 50.f;
	const float g = sv_gravity->value > 0 ? sv_gravity->value : 800.f, dt1 = 1.f / HZ, v1 = 320.f;
	const float h = v1 * v1 / (2.f * g) - v1 * dt1 * 0.5f;
	const float a = g * dt1 / n * 0.5f;
	return a + sqrtf(a * a + 2.f * g * h) - 270.f;
}

// bits 32768/65536: steer a ground sub-command of msec toward its command's steady-state velocity (see the header)
qboolean botlib_sub_guard;	// bit 131072: the live frame's fall guard changed its move (false in predictors)

void BOTLIB_SubSteer(usercmd_t *c, const short *delta, const float *vel, int pmflags, int waterlevel, int msec)
{
	const int bits = BOTLIB_SubBits();
	if (!(bits & (32768 | 65536)) || !(pmflags & PMF_ON_GROUND) || waterlevel >= 2 || msec <= 0 || c->upmove >= 10)
		return;
	const qboolean zero = !c->forwardmove && !c->sidemove;
	if (zero ? !(bits & 65536) : !(bits & 32768))
		return;
	const qboolean selective = (bits & 131072) != 0;
	if (selective && zero && !botlib_sub_guard)
		return;
	const float yaw = SHORT2ANGLE(c->angles[YAW] + delta[YAW]);
	float pitch = SHORT2ANGLE(c->angles[PITCH] + delta[PITCH]);
	if (pitch > 180.f)
		pitch -= 360.f;
	pitch = pitch > 89.f ? 89.f : (pitch < -89.f ? -89.f : pitch);
	const float cp = cosf(DEG2RAD(pitch)), cy = cosf(DEG2RAD(yaw)), sy = sinf(DEG2RAD(yaw));
	if (cp < 0.5f)
		return;
	// the command's wish as PM_AirMove builds it (forward carries the pitch, right does not), clipped to the max speed
	const float maxs = ((pmflags & PMF_DUCKED) || c->upmove < 0) ? 100.f : 300.f;
	float dx = cp * cy * c->forwardmove + sy * c->sidemove, dy = cp * sy * c->forwardmove - cy * c->sidemove;
	const float dl = sqrtf(dx * dx + dy * dy);
	if (dl > maxs)
		dx *= maxs / dl, dy *= maxs / dl;
	// the velocity after this sub-command's ground friction (PM_Friction: stopspeed 100, friction 6)
	const float dt = msec * 0.001f;
	float vx = vel[0], vy = vel[1];
	const float sp = sqrtf(vx * vx + vy * vy + vel[2] * vel[2]);
	if (sp >= 1.f)
	{
		const float k = fmaxf(sp - fmaxf(sp, 100.f) * 6.f * dt, 0.f) / sp;
		vx *= k, vy *= k;
	}
	else
		vx = vy = 0.f;
	if (selective && !zero && !botlib_sub_guard)
	{
		// only a sharp turn of the wish against the velocity (over 45 degrees, at 50 u/s or more)
		const float vl = sqrtf(vx * vx + vy * vy), wl = sqrtf(dx * dx + dy * dy);
		if (vl < 50.f || wl < 1.f || (vx * dx + vy * dy) > 0.7071f * vl * wl)
			return;
	}
	const float ex = dx - vx, ey = dy - vy, m = sqrtf(ex * ex + ey * ey);
	if (m < 1.f)
		return;
	// PM_Accelerate adds min(10 x ws x dt, ws - v.u) along u: the ws that adds m (or as much as the max speed allows)
	const float ux = ex / m, uy = ey / m, along = vx * ux + vy * uy;
	float ws = fmaxf(m / (10.f * dt), m + fmaxf(along, 0.f));
	if (ws > maxs)
		ws = maxs;
	const float tx = ux * ws, ty = uy * ws;
	c->forwardmove = (short)((tx * cy + ty * sy) / cp);
	c->sidemove = (short)(tx * sy - ty * cy);
}

// bit 512: a frame (pmove state at its start, its command) that runs as one command
qboolean BOTLIB_SubGroundFrame(const pmove_state_t *s, const usercmd_t *c)
{
	return (BOTLIB_SubBits() & 512) && (s->pm_flags & PMF_ON_GROUND) && (c->upmove < 10 || (s->pm_flags & PMF_JUMP_HELD));
}

// bit 2048: the vertical speed after a take-off sub-command of msec ms (vz_after) that gives the 10 Hz arc of the same launch
float BOTLIB_SubArcVz(float vz_after, int msec)
{
	const float g = sv_gravity->value > 0 ? sv_gravity->value : 800.f, dt = msec * 0.001f, dt1 = 1.f / HZ;
	const float v0 = vz_after + g * dt;
	const float h = v0 * v0 / (2.f * g) - v0 * dt1 * 0.5f;
	if (v0 <= 0.f || h <= 0.f)
		return vz_after;
	const float a = g * dt * 0.5f;
	return a + sqrtf(a * a + 2.f * g * h) - g * dt;
}

// Predictors: one frame's command through Pmove as the live bot runs it (n sub-commands, the landing lockout cleared on each)
void BOTLIB_PmoveFrame(pmove_t *pm)
{
	const int n = BOTLIB_SubN();
	if (n <= 1 || (BOTLIB_SubBits() & 1024) || BOTLIB_SubGroundFrame(&pm->s, &pm->cmd))
	{
		gi.Pmove(pm);
		return;
	}
	const int msec = pm->cmd.msec;
	const usercmd_t c = pm->cmd;
	int done = 0;
	for (int i = 0; i < n; i++)
	{
		pm->cmd = c;
		pm->cmd.msec = BOTLIB_SubMsec(msec, i, n);
		if (i > 0 && (BOTLIB_SubBits() & 512) && (pm->s.pm_flags & PMF_ON_GROUND))
			pm->cmd.msec = msec - done, i = n;	// bit 512: landed, the rest of the frame is one command
		done += pm->cmd.msec;
		if (!(pm->s.pm_flags & PMF_TIME_WATERJUMP))
			pm->s.pm_time = pm->cmd.msec / 8;
		if (i > 0)
			pm->snapinitial = false;
		if (BOTLIB_SubBits() & (32768 | 65536))
		{
			const float v[3] = { pm->s.velocity[0] * 0.125f, pm->s.velocity[1] * 0.125f, pm->s.velocity[2] * 0.125f };
			BOTLIB_SubSteer(&pm->cmd, pm->s.delta_angles, v, pm->s.pm_flags, pm->waterlevel, pm->cmd.msec);
		}
		gi.Pmove(pm);
	}
	pm->cmd = c;
}

static void sub_stats(void)
{
	if (level.framenum < sub_next)
		return;
	if (sub_next)
		gi.dprintf("BOTSUBCMD %d: frames %lu subcmds %lu; chain contacts %lu take-offs %lu; air re-aims %lu; re-jumps %lu (releases %lu); route air strafe %lu; held to next frame %lu\n",
			sub_val(), sub_n[0], sub_n[1], sub_n[2], sub_n[3], sub_n[4], sub_n[5], sub_n[6], sub_n[7], sub_held);
	sub_held = 0;
	if (sub_next)
		gi.dprintf("BOTSUBLAD %d: ladder frames sub-stepped %lu (bot_lad 2 had cleared pm_time in %lu); kept one command by 262144 %lu\n",
			sub_val(), sub_lad[0], sub_lad[1], sub_lad[2]);
	memset(sub_lad, 0, sizeof(sub_lad));
	if (sub_next && (sub_val() & 128))
		gi.dprintf("BOTSUBAIR asked %lu: sight/fire %lu no-dir %lu not-plain %lu slow %lu turn %lu pitch %lu ok %lu\n", sub_why[0], sub_why[1], sub_why[2],
			sub_why[3], sub_why[4], sub_why[5], sub_why[6], sub_why[7]);
	memset(sub_why, 0, sizeof(sub_why));
	memset(sub_n, 0, sizeof(sub_n));
	sub_next = level.framenum + 30 * HZ;
}

// The next node is above and near (bits 64 and 1024)
static qboolean sub_up_next(edict_t *self)
{
	const bot_t *b = &self->bot;
	if (b->next_node == INVALID || b->next_node >= numnodes || self->waterlevel > 0 || b->touching_ladder || self->client->leg_damage)
		return false;
	const float *t = nodes[b->next_node].origin;
	return t[2] - self->s.origin[2] > 20.f && VectorDistanceXY(self->s.origin, (float *)t) < 192.f;
}

// bit 64: the next node is above and near, and a jump toward it left the ground lately
static qboolean sub_rejump_wanted(edict_t *self)
{
	const int ei = (int)(self - g_edicts);
	const bot_t *b = &self->bot;
	if (!sub_st[ei].jump_frame || level.framenum - sub_st[ei].jump_frame > (int)(0.8f * HZ) || sub_st[ei].rejumps >= 2)
		return false;
	if (b->next_node == INVALID || b->next_node >= numnodes || self->waterlevel > 0 || b->touching_ladder || self->client->leg_damage)
		return false;
	const float *t = nodes[b->next_node].origin;
	return t[2] - self->s.origin[2] > 20.f && t[2] - sub_st[ei].jump_z <= 200.f && VectorDistanceXY(self->s.origin, (float *)t) < 192.f;
}

// bit 128: the route's air strafe for this sub-command (as the strafe-jump executor steers a chain), true = c changed
static qboolean sub_air_strafe(edict_t *self, usercmd_t *c, int n)
{
	const bot_t *b = &self->bot;
	sub_why[0]++;
	if (b->see_enemies || b->aim.engaged || (c->buttons & BUTTON_ATTACK) || self->client->leg_damage)
		return sub_why[1]++, false;
	if (b->bi.speed <= 0 || VectorEmpty(b->bi.dir))
		return sub_why[2]++, false;
	const qboolean wide = (BOTLIB_SubBits() & 256) != 0;
	if (!BOTLIB_PlainLink(b->current_node, b->next_node) && !(wide && BOTLIB_StepLink(b->current_node, b->next_node)))
		return sub_why[3]++, false;
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	if (sp < (wide ? 40.f : 150.f))
		return sub_why[4]++, false;
	if (BOTLIB_SubBits() & 4096)
	{
		// floor under where this arc comes down (at about the take-off height), else no strafe
		const float g = sv_gravity->value > 0 ? sv_gravity->value : 800.f, vz = self->velocity[2];
		const float t = (vz > 0.f ? 2.f * vz / g : 0.f) + 0.15f;
		vec3_t p = { self->s.origin[0] + self->velocity[0] * t, self->s.origin[1] + self->velocity[1] * t, self->s.origin[2] + 8.f }, d;
		VectorCopy(p, d);
		d[2] -= 104.f;
		const trace_t tr = gi.trace(p, self->mins, self->maxs, d, self, MASK_PLAYERSOLID | MASK_WATER);
		if (!tr.startsolid && (tr.fraction >= 1.f || (tr.contents & (MASK_WATER | CONTENTS_LAVA | CONTENTS_SLIME))))
			return sub_why[5]++, false;
	}
	const float dyaw = RAD2DEG(atan2f(b->bi.dir[1], b->bi.dir[0]));
	const float h = RAD2DEG(atan2f(self->velocity[1], self->velocity[0]));
	float err = anglemod(dyaw - h + 180.f) - 180.f;
	if (fabsf(err) > 60.f)
		return sub_why[5]++, false;	// a turn this sharp is the route's business, not a strafe
	const float step = 300.f / HZ / n;
	const float th = sp > 300.f - step ? RAD2DEG(acosf((300.f - step) / sp)) : 0.f;
	const float w = sp > SUB_AIR_TOP ? fminf(fabsf(err), 70.f) : fmaxf(th, fminf(fabsf(err), 70.f));
	const float wyaw = h + (err >= 0 ? w : -w);
	const short *delta = self->client->ps.pmove.delta_angles;
	const float vyaw = SHORT2ANGLE(c->angles[YAW] + delta[YAW]);
	float vpitch = SHORT2ANGLE(c->angles[PITCH] + delta[PITCH]);
	if (vpitch > 180.f)
		vpitch -= 360.f;
	const float cp = cosf(DEG2RAD(vpitch));
	if (cp < 0.5f)
		return sub_why[6]++, false;
	sub_why[7]++;
	const float wx = cosf(DEG2RAD(wyaw)), wy = sinf(DEG2RAD(wyaw)), fx = cosf(DEG2RAD(vyaw)), fy = sinf(DEG2RAD(vyaw));
	c->forwardmove = (short)(SPEED_RUN * (wx * fx + wy * fy) / cp);
	c->sidemove = (short)(SPEED_RUN * (wx * fy - wy * fx));
	return true;
}

// After the frame's command is built (ucmd) and before ClientThink. True = the frame's ClientThinks were made here.
qboolean BOTLIB_SubThink(edict_t *self, usercmd_t *ucmd)
{
	const int n = BOTLIB_SubN();
	if (n <= 1 || !self->client || !self->inuse || !IS_ALIVE(self))
		return false;	// a dead or waiting bot's command is the one command a frame
	const int ti = (int)(self - g_edicts);
	sub_tag[ti].frame = level.framenum;
	sub_tag[ti].mask = 0;
	sub_tag[ti].k = -1;
	if ((BOTLIB_SubBits() & 512) && (self->waterlevel >= 2 || self->bot.touching_ladder ||
		(self->groundentity && (ucmd->upmove < 10 || (self->client->ps.pmove.pm_flags & PMF_JUMP_HELD) || self->client->leg_damage))))
		return false;	// bit 512: swimming, on a ladder, or a ground frame without a jump: the one command a frame
	sub_stats();
	const int ei = (int)(self - g_edicts);
	const int bits = BOTLIB_SubBits();
	bot_t *b = &self->bot;
	const qboolean lad0 = self->waterlevel < 2 && (b->touching_ladder || OnLadder(self));
	if (!(bits & 1024) && lad0 && (bits & 262144))
		return sub_lad[2]++, false;
	if (bits & 1024)
	{
		// only the frames the layer acts in run as sub-commands
		const qboolean air0 = self->groundentity == NULL, jump0 = !air0 && ucmd->upmove >= 10;
		const qboolean chain = (bits & (16 | 32)) && BOTLIB_StrafeJumpActive(self);
		const qboolean rej = (bits & 64) && !BOTLIB_UplinkReplayActive(self) && ((air0 && sub_rejump_wanted(self)) || (jump0 && sub_up_next(self)));
		const qboolean strafe = (bits & 128) && (air0 || jump0) && !b->see_enemies && !b->aim.engaged && b->bi.speed > 0 &&
			(BOTLIB_PlainLink(b->current_node, b->next_node) || ((bits & 256) && BOTLIB_StepLink(b->current_node, b->next_node)));
		sub_tag[ti].mask |= (chain ? 2 : 0) | (rej ? 4 : 0) | (strafe ? 8 : 0);
		if (!chain && !rej && !strafe)
			return false;
		if (lad0 && (bits & 262144))
			return sub_lad[2]++, false;
		if (jump0 && sub_boost_frame[ei] == level.framenum && !(bits & 2048))
			self->velocity[2] += sub_boost_raw() - 50.f;	// the input's boost at the sub-command length (one command a frame: 50)
	}
	if (lad0)
	{
		sub_lad[0]++;
		if (!self->client->ps.pmove.pm_time && !(self->client->ps.pmove.pm_flags & PMF_TIME_WATERJUMP))
			sub_lad[1]++;
	}
	// pmove's own ground at the frame's start (a stale groundentity from the last frame does not count, as one command's pmove
	// would categorize the start as air and end the frame at vz -80, where slopefix lets go)
	const qboolean ground_start = self->groundentity != NULL && (self->client->ps.pmove.pm_flags & PMF_ON_GROUND);
	vec3_t tmp0, last0;
	VectorCopy(b->tmp_position, tmp0);
	VectorCopy(b->last_position, last0);
	// a replay of stored frame commands (up-links) or a climb is played as recorded: no per-sub-command decisions
	const qboolean layer = bits && !BOTLIB_UplinkReplayActive(self);
	const qboolean chain0 = BOTLIB_StrafeJumpActive(self);
	qboolean was_air = self->groundentity == NULL, contacted = false, released = false;
	const qboolean frame_air = was_air;	// the frame's decisions were made in the air
	qboolean layer_up = false;		// the movement layer chose a jump this frame (chain take-off at contact, re-jump)
	const int msec = ucmd->msec;
	usercmd_t cur = *ucmd;
	int done = 0;
	sub_n[0]++;
	sub_tag[ti].mask |= 1;
	for (int i = 0; i < n && self->inuse && IS_ALIVE(self); i++)
	{
		usercmd_t c = cur;
		qboolean rejump = false;
		c.msec = BOTLIB_SubMsec(msec, i, n);
		const qboolean ground = self->groundentity != NULL;
		if (layer)
		{
			const qboolean water = self->waterlevel > 0 || b->touching_ladder;
			if (ground && was_air && !contacted && !water)
			{
				contacted = true;
				if ((bits & 16) && chain0 && BOTLIB_StrafeJumpActive(self))
				{
					sub_n[2]++;
					usercmd_t t = cur;
					if (BOTLIB_SubChainContact(self, &t))
					{
						sub_n[3]++;
						sub_tag[ti].mask |= 128;
						layer_up = true;
						cur = t;
						c = t;
						c.msec = BOTLIB_SubMsec(msec, i, n);
					}
					else
						c.upmove = cur.upmove = cur.upmove > 0 ? 0 : cur.upmove;
				}
				else if ((bits & 64) && !BOTLIB_StrafeJumpActive(self) && sub_rejump_wanted(self))
				{
					sub_n[5]++;
					sub_tag[ti].mask |= 64;
					sub_st[ei].rejumps++;
					rejump = true;
					layer_up = true;
					c.upmove = SPEED_RUN;
					if (c.forwardmove < SPEED_RUN / 2)
						c.forwardmove = SPEED_RUN;
				}
			}
			else if (!ground && !water)
			{
				if ((bits & 32) && BOTLIB_StrafeJumpActive(self) && BOTLIB_SubChainAir(self, &c, n))
					sub_n[4]++, sub_tag[ti].mask |= 32;
				else if ((bits & 128) && !BOTLIB_StrafeJumpActive(self) && sub_air_strafe(self, &c, n))
					sub_n[7]++, sub_tag[ti].mask |= 16;
				// bit 64: let go of jump in the air after a jump toward a higher node, so a contact can jump again
				if ((bits & 64) && c.upmove >= 10 && !BOTLIB_StrafeJumpActive(self) && sub_rejump_wanted(self))
				{
					c.upmove = 0;
					if (!released)
						sub_n[6]++;
					released = true;
				}
			}
		}
		// a jump pressed in a frame that began in the air waits for the next frame's decision, as with one command a frame: a contact
		// inside the frame does not take it (the press stays a press: JUMP_HELD is left as it was, the next frame may still jump)
		if (frame_air && !layer_up && self->groundentity && c.upmove >= 10 && self->waterlevel < 2 && (!b->touching_ladder || (bits & 16384)) &&
			!(self->client->ps.pmove.pm_flags & PMF_JUMP_HELD))
		{
			c.upmove = 0;
			sub_held++;
			sub_tag[ti].mask |= 256;
		}
		// as the frame's think does: pmove skips the waterjump check while pm_time is set (cleared at waist depth); otherwise the
		// landing lockout is cleared on every command
		if (self->client->ps.pmove.pm_flags & PMF_TIME_WATERJUMP)
			;
		else if (self->waterlevel == 2 && bot_aim->value)
			self->client->ps.pmove.pm_time = 0;
		else
			self->client->ps.pmove.pm_time = c.msec / 8;
		// bit 512: landed and no jump from the layer: the rest of the frame is one command, as V93's ground frames are
		qboolean last = i == n - 1;
		if ((bits & 512) && i > 0 && self->groundentity && !layer_up && !rejump)
		{
			c.msec = msec - done;
			last = true;
		}
		done += c.msec;
		if ((bits & (32768 | 65536)) && !b->touching_ladder && !self->client->leg_damage)
		{
			botlib_sub_guard = BOTLIB_GuardActed(self);
			BOTLIB_SubSteer(&c, self->client->ps.pmove.delta_angles, self->velocity, self->client->ps.pmove.pm_flags, self->waterlevel, c.msec);
			botlib_sub_guard = false;
		}
		const qboolean g0 = self->groundentity != NULL;
		botlib_sub_quiet = !last;
		ClientThink(self, &c);
		botlib_sub_quiet = false;
		sub_n[1]++;
		if ((bits & 2048) && g0 && !self->groundentity && c.upmove >= 10 && self->waterlevel == 0)
			self->velocity[2] = BOTLIB_SubArcVz(self->velocity[2], c.msec);	// the 10 Hz arc of this take-off
		if (g0 && !self->groundentity && c.upmove >= 10 && self->waterlevel == 0 && !rejump)
		{
			// a take-off by a jump command (not a bit-64 re-jump): re-jumps count from here
			sub_st[ei].jump_frame = level.framenum;
			sub_st[ei].jump_z = self->s.origin[2];
			sub_st[ei].rejumps = 0;
		}
		if (g0 && !self->groundentity && sub_tag[ti].k < 0)
			sub_tag[ti].k = i;
		if (!self->groundentity)
			was_air = true;
		if (last)
			break;
	}
	if (self->inuse && IS_ALIVE(self) && self->groundentity && !(self->client->ps.pmove.pm_flags & PMF_ON_GROUND) && self->waterlevel == 0)
	{
		sub_tag[ti].mask |= 512;	// slopefix kept a groundentity pmove no longer has
		if ((bits & 8192) && (!ground_start || self->velocity[2] < -70.f || self->client->jumping))
			self->groundentity = NULL, sub_tag[ti].mask |= 1024;
	}
	// the stuck tracker's positions, as one command from the frame's start to its end leaves them (p_client.c ClientThink)
	const qboolean moved = !VectorCompare(self->s.origin, tmp0);
	VectorCopy(!VectorCompare(tmp0, last0) && moved ? tmp0 : last0, b->last_position);
	VectorCopy(moved ? self->s.origin : tmp0, b->tmp_position);
	return true;
}
