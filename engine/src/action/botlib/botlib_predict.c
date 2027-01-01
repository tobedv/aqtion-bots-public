// botlib_predict.c -- movement prediction through the engine's own Pmove.
//
// Runs gi.Pmove on a private copy of the bot's pmove state and usercmds, so
// the real player is never touched. Pmove keeps its pm/pml pointers static but
// rebinds them on every call and nothing here runs inside another Pmove, so
// the call is reentrant-safe; the trace callback uses the bot as passent.
//
// First users: jump-link variant search (BOTLIB_PredictJumpLink) and the
// combat strafe veto (BOTLIB_PredictStrafeSafe).

#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

#define PRED_LOG_GAP        (2 * HZ)
#define PRED_JUMP_MAXDIST   160.0f	// only judge a jump when the target is this close (XY)
#define PRED_LAND_XY        56.0f
#define PRED_LAND_Z         40.0f

static edict_t *pred_passent;
static int pred_mask;

static int pred_stat_calls, pred_stat_frames, pred_stat_strafe, pred_stat_strafe_rej;
static int pred_stat_jump, pred_stat_jump_ok, pred_stat_jump_rescue, pred_stat_jump_rej;
static int pred_stat_dj;
static int sj_stat_plans, sj_stat_pre_plans, sj_stat_pre_chains;
static int sj_stat_chains, sj_stat_aborts, sj_stat_hops, sj_stat_vetoes, sj_stat_frames;
static float sj_stat_speed_sum, sj_stat_peak;
static int hop_stat_jumps, hop_stat_giveup, hop_stat_fail, hop_stat_land, hop_stat_stand, hop_stat_cancel, ej_stat_jumps, ej_stat_stop;	// bot_hop
static int sj_stat_waits;	// bot_model_hopexec: ground frames a chain waited for a takeoff
static int sj_gate[9];	// mid-round Consider outcomes: timer, enemy quiet, heard/hold, body state, engaged, speed, no straight run, off heading, dice
enum { SJP_NOT_ON_LIST, SJP_ROUTE_END, SJP_NODE_TYPE, SJP_HEIGHT, SJP_LINK, SJP_TURN, SJP_TRACE, SJP_NUM };
static int sj_plan_fail[SJP_NUM];	// what ended a plan too short to hop
static int pred_stat_next, pred_stat_last_frame;
static int sp_dbg[4];
static int sp_stat_checks, sp_stat_pulls, sp_stat_skipped, sp_stat_vetoes;

static trace_t q_gameabi BOTLIB_PredictTrace(const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end)
{
	return gi.trace(start, mins, maxs, end, pred_passent, pred_mask);
}

static void BOTLIB_PredictStats(void)
{
	if (!bot_debug->value || level.framenum < pred_stat_next)
		return;
	int fr = level.framenum - pred_stat_last_frame;
	if (pred_stat_next)
		gi.dprintf("BOTLIB_PREDICT STATS: %d pmove runs (%.2f/frame), %d pmove frames; strafes %d, rejected %d; jump links %d, ok %d, rescued %d, no variant %d\n",
			pred_stat_calls, fr > 0 ? (float)pred_stat_calls / fr : 0.f, pred_stat_frames,
			pred_stat_strafe, pred_stat_strafe_rej, pred_stat_jump, pred_stat_jump_ok, pred_stat_jump_rescue, pred_stat_jump_rej);
	if (pred_stat_next)
		gi.dprintf("BOTLIB_PATHCUT STATS: %d checks, %d pulls (%d nodes skipped), %d predict vetoes; rejects trace %d gap %d drop %d water %d\n", sp_stat_checks, sp_stat_pulls, sp_stat_skipped, sp_stat_vetoes, sp_dbg[0], sp_dbg[1], sp_dbg[2], sp_dbg[3]);
	if (pred_stat_next)
		gi.dprintf("BOTLIB_PREDICT STATS: strafejump straight runs %d (before action %d), chains %d (before action %d, aborted %d, predict vetoes %d), hops %d, avg speed %.0f, peak %.0f; double jumps %d\n",
			sj_stat_plans, sj_stat_pre_plans, sj_stat_chains, sj_stat_pre_chains, sj_stat_aborts, sj_stat_vetoes, sj_stat_hops, sj_stat_frames ? sj_stat_speed_sum / sj_stat_frames : 0.f, sj_stat_peak, pred_stat_dj);
	if (pred_stat_next)
		gi.dprintf("BOTLIB_SJGATE: timer %d enemy-quiet %d heard/hold %d body %d engaged %d slow %d no-run %d off-heading %d dice %d\n", sj_gate[0], sj_gate[1], sj_gate[2], sj_gate[3], sj_gate[4], sj_gate[5], sj_gate[6], sj_gate[7], sj_gate[8]);
	if (pred_stat_next && BOTLIB_IntentOn())
		gi.dprintf("BOTLIB_SJPLAN: not-on-list %d route-end %d node-type %d height %d link %d turn %d trace %d\n", sj_plan_fail[SJP_NOT_ON_LIST], sj_plan_fail[SJP_ROUTE_END], sj_plan_fail[SJP_NODE_TYPE],
			sj_plan_fail[SJP_HEIGHT], sj_plan_fail[SJP_LINK], sj_plan_fail[SJP_TURN], sj_plan_fail[SJP_TRACE]);
	if (pred_stat_next && bot_hop->value)
		gi.dprintf("BOTLIB_HOP STATS: jumps %d landed %d missed %d gave up %d stand frames %d cancelled %d; edge jumps %d stops %d\n", hop_stat_jumps, hop_stat_land, hop_stat_fail, hop_stat_giveup, hop_stat_stand, hop_stat_cancel, ej_stat_jumps, ej_stat_stop);
	hop_stat_jumps = hop_stat_land = hop_stat_fail = hop_stat_giveup = hop_stat_stand = hop_stat_cancel = ej_stat_jumps = ej_stat_stop = 0;
	if (pred_stat_next && bot_model_hopexec->value)
		gi.dprintf("BOTLIB_HOPEXEC: takeoff waits %d\n", sj_stat_waits);
	sj_stat_waits = 0;
	memset(sj_plan_fail, 0, sizeof(sj_plan_fail));
	memset(sj_gate, 0, sizeof(sj_gate));
	pred_stat_next = level.framenum + 30 * HZ;
	pred_stat_last_frame = level.framenum;
	pred_stat_calls = pred_stat_frames = pred_stat_strafe = pred_stat_strafe_rej = 0;
	pred_stat_jump = pred_stat_jump_ok = pred_stat_jump_rescue = pred_stat_jump_rej = 0;
	pred_stat_dj = 0;
	sp_stat_checks = sp_stat_pulls = sp_stat_skipped = sp_stat_vetoes = 0;
	sj_stat_plans = sj_stat_pre_plans = sj_stat_pre_chains = 0;
	sj_stat_chains = sj_stat_aborts = sj_stat_hops = sj_stat_vetoes = sj_stat_frames = 0;
	sj_stat_speed_sum = sj_stat_peak = 0;
}

static qboolean BOTLIB_PredictLog(edict_t *self)
{
	static int last[MAX_EDICTS];
	int ei = (int)(self - g_edicts);
	if (!bot_debug->value || level.framenum < last[ei] + PRED_LOG_GAP)
		return false;
	last[ei] = level.framenum;
	return true;
}

// cmds[i] drives frame i (the last one repeats). The caller sets msec and
// angles in absolute degrees via BOTLIB_PredictCmd.
void BOTLIB_PredictCmd(edict_t *self, usercmd_t *cmd, float yaw, int fwd, int side, int up)
{
	memset(cmd, 0, sizeof(*cmd));
	cmd->msec = 1000 / HZ;
	cmd->forwardmove = fwd;
	cmd->sidemove = side;
	cmd->upmove = up;
	short *delta = self->client->ps.pmove.delta_angles;
	cmd->angles[YAW] = ANGLE2SHORT(yaw) - delta[YAW];
	cmd->angles[PITCH] = -delta[PITCH];
	cmd->angles[ROLL] = -delta[ROLL];
}

typedef void (*pred_steer_fn)(void *ud, const vec3_t org, const vec3_t vel, qboolean ground, usercmd_t *cmd);

static void BOTLIB_PredictCore(edict_t *self, const usercmd_t *cmds, int ncmds, int frames, int flags, float vz_boost,
	pred_steer_fn steer, void *ud, bot_predict_t *out)
{
	memset(out, 0, sizeof(*out));
	BOTLIB_PredictStats();
	pred_stat_calls++;

	pmove_t pm;
	memset(&pm, 0, sizeof(pm));
	pm.s = self->client->ps.pmove;
	pm.s.pm_type = PM_NORMAL;
	pm.s.gravity = sv_gravity->value;
	for (int i = 0; i < 3; i++)
	{
		pm.s.origin[i] = self->s.origin[i] * 8;
		pm.s.velocity[i] = self->velocity[i] * 8;
	}
	if (vz_boost && self->groundentity)
		pm.s.velocity[2] += (vz_boost == 50.f ? BOTLIB_SubJumpBoost() : vz_boost) * 8;	// bot_subcmd: the bot input's boost at the sub-command length
	if (!(pm.s.pm_flags & PMF_TIME_WATERJUMP))
		pm.s.pm_time = cmds[0].msec / 8;
	pm.trace = BOTLIB_PredictTrace;
	pm.pointcontents = gi.pointcontents;

	pred_passent = self;
	pred_mask = (flags & BP_IGNORE_PLAYERS) ? (MASK_PLAYERSOLID & ~CONTENTS_MONSTER) : MASK_PLAYERSOLID;

	qboolean airborne = !self->groundentity;
	qboolean on_ground = self->groundentity != NULL;
	float prev_vz = pm.s.velocity[2] * 0.125f;
	int n;
	for (n = 0; n < frames; n++)
	{
		pm.cmd = cmds[n < ncmds ? n : ncmds - 1];
		if (steer)
		{
			vec3_t so, sv;
			for (int i = 0; i < 3; i++)
			{
				so[i] = pm.s.origin[i] * 0.125f;
				sv[i] = pm.s.velocity[i] * 0.125f;
			}
			steer(ud, so, sv, on_ground, &pm.cmd);
		}
		// The think loop resets pm_time every frame, so a bot never serves the landing jump lockout
		if (!(pm.s.pm_flags & PMF_TIME_WATERJUMP))
			pm.s.pm_time = pm.cmd.msec / 8;
		if ((flags & BP_DUCK_AFTER_APEX) && airborne && prev_vz <= 0)
			pm.cmd.upmove = -SPEED_RUN;
		pm.snapinitial = false;
		pm.numtouch = 0;
		const int sn = BOTLIB_SubN();
		if (sn <= 1 || BOTLIB_SubGroundFrame(&pm.s, &pm.cmd) || ((BOTLIB_SubBits() & 1024) && !steer))
			gi.Pmove(&pm);
		else
		{
			// bot_subcmd: the frame as the live bot runs it; bit 32 re-aims the steered air wish direction on every sub-command
			const usercmd_t fc = pm.cmd;
			const qboolean resteer = steer && (BOTLIB_SubBits() & 32);
			qboolean sub_air = airborne;
			int done = 0;
			for (int ss = 0; ss < sn; ss++)
			{
				// a landing is read at the contact (its speed before ground friction), as one 100 ms command lands within its move
				if (ss > 0 && (flags & BP_STOP_ON_LAND) && sub_air && pm.groundentity)
					break;
				pm.cmd = fc;
				if (ss > 0 && resteer && !pm.groundentity)
				{
					vec3_t so, sv;
					for (int i = 0; i < 3; i++)
					{
						so[i] = pm.s.origin[i] * 0.125f;
						sv[i] = pm.s.velocity[i] * 0.125f;
					}
					steer(ud, so, sv, false, &pm.cmd);
					if ((flags & BP_DUCK_AFTER_APEX) && airborne && prev_vz <= 0)
						pm.cmd.upmove = -SPEED_RUN;
				}
				pm.cmd.msec = BOTLIB_SubMsec(fc.msec, ss, sn);
				const qboolean rest = ss > 0 && (BOTLIB_SubBits() & 512) && (pm.s.pm_flags & PMF_ON_GROUND);
				if (rest)
					pm.cmd.msec = fc.msec - done;	// bit 512: landed, the rest of the frame is one command
				done += pm.cmd.msec;
				if (!(pm.s.pm_flags & PMF_TIME_WATERJUMP))
					pm.s.pm_time = pm.cmd.msec / 8;
				if (ss > 0)
					pm.snapinitial = false;
				const qboolean on0 = (pm.s.pm_flags & PMF_ON_GROUND) != 0;
				if (BOTLIB_SubBits() & (32768 | 65536))
				{
					const float sv3[3] = { pm.s.velocity[0] * 0.125f, pm.s.velocity[1] * 0.125f, pm.s.velocity[2] * 0.125f };
					BOTLIB_SubSteer(&pm.cmd, pm.s.delta_angles, sv3, pm.s.pm_flags, pm.waterlevel, pm.cmd.msec);
				}
				gi.Pmove(&pm);
				if ((BOTLIB_SubBits() & 2048) && on0 && !pm.groundentity && pm.cmd.upmove >= 10 && pm.waterlevel == 0)
					pm.s.velocity[2] = (short)(BOTLIB_SubArcVz(pm.s.velocity[2] * 0.125f, pm.cmd.msec) * 8);	// as the live take-off
				if (!pm.groundentity)
					sub_air = true;
				if (rest)
					break;
			}
			pm.cmd = fc;
		}

		vec3_t org, feet;
		for (int i = 0; i < 3; i++)
			org[i] = pm.s.origin[i] * 0.125f;
		VectorCopy(org, feet);
		feet[2] -= 24.0f;
		int c = gi.pointcontents(feet) | gi.pointcontents(org);
		if (c & (CONTENTS_LAVA | CONTENTS_SLIME))
			out->hazard = true;
		if (pm.waterlevel > 0)
			out->water = true;

		float vz = pm.s.velocity[2] * 0.125f;
		qboolean ground = pm.groundentity != NULL;
		if (ground && airborne && !out->landed)
		{
			float delta = prev_vz - vz;
			delta = delta * delta * 0.0001f;
			if (pm.waterlevel == 3)
				delta = 0;
			else if (pm.waterlevel == 2)
				delta *= 0.25f;
			else if (pm.waterlevel == 1)
				delta *= 0.5f;
			if (delta > 30.0f)
			{
				int dmg = (int)((delta - 30.0f) / 2);
				out->fall_damage += (dmg < 1 ? 1 : dmg) * 10;
			}
			out->landed = true;
			out->land_frame = n + 1;
			VectorCopy(org, out->land_origin);
		}
		if (!ground)
			airborne = true;
		on_ground = ground;
		prev_vz = vz;
		if (out->landed && (flags & BP_STOP_ON_LAND))
		{
			n++;
			break;
		}
		if (out->hazard && (flags & BP_STOP_ON_HAZARD))
		{
			n++;
			break;
		}
	}
	pred_stat_frames += n;

	out->frames = n;
	out->ground = on_ground;
	out->waterlevel = pm.waterlevel;
	for (int i = 0; i < 3; i++)
	{
		out->origin[i] = pm.s.origin[i] * 0.125f;
		out->velocity[i] = pm.s.velocity[i] * 0.125f;
	}
	if (!on_ground && !out->landed)
	{
		vec3_t down;
		VectorCopy(out->origin, down);
		down[2] -= 2048.0f;
		trace_t tr = gi.trace(out->origin, self->mins, self->maxs, down, self, MASK_PLAYERSOLID | MASK_WATER);
		if (tr.fraction >= 1.0f && !tr.startsolid)
			out->fell_out = true;
		else if (tr.contents & (CONTENTS_LAVA | CONTENTS_SLIME))
			out->hazard = true;
	}
}

void BOTLIB_PredictSeq(edict_t *self, const usercmd_t *cmds, int ncmds, int frames, int flags, float vz_boost, bot_predict_t *out)
{
	BOTLIB_PredictCore(self, cmds, ncmds, frames, flags, vz_boost, NULL, NULL, out);
}

void BOTLIB_Predict(edict_t *self, const usercmd_t *cmd, int frames, bot_predict_t *out)
{
	BOTLIB_PredictSeq(self, cmd, 1, frames, 0, 0, out);
}

// ---------------------------------------------------------------------------
// Combat strafe veto: 300 ms of the strafe. Rejects a fall, fall damage, water,
// lava/slime or ending stuck.
// ---------------------------------------------------------------------------
qboolean BOTLIB_PredictStrafeSafe(edict_t *self, const vec3_t dir, float seconds)
{
	if (!self->groundentity || self->waterlevel > 0 || !self->client)
		return true;
	vec3_t d = { dir[0], dir[1], 0 };
	if (VectorNormalize(d) < 0.1f)
		return true;

	usercmd_t cmd;
	float yaw = RAD2DEG(atan2f(d[1], d[0]));
	BOTLIB_PredictCmd(self, &cmd, yaw, SPEED_RUN, 0, self->maxs[2] <= CROUCHING_MAXS2 ? -SPEED_RUN : 0);
	bot_predict_t p;
	BOTLIB_PredictSeq(self, &cmd, 1, (int)(seconds * HZ + 0.5f), 0, 0, &p);
	pred_stat_strafe++;

	const char *why = NULL;
	if (p.hazard)
		why = "hazard";
	else if (p.water)
		why = "water";
	else if (p.fell_out)
		why = "falls out";
	else if (p.fall_damage > 0)
		why = "fall damage";
	else if (!p.ground && p.origin[2] < self->s.origin[2] - 40.0f)
		why = "drops";
	else if (VectorDistanceXY(p.origin, self->s.origin) < 10.0f)
		why = "stuck";
	if (!why)
		return true;
	pred_stat_strafe_rej++;
	if (BOTLIB_PredictLog(self))
		gi.dprintf("%s %s: predict rejects strafe (%s)\n", __func__, self->client->pers.netname, why);
	return false;
}

// ---------------------------------------------------------------------------
// Jump links. Variants are tried in order until one lands near the target
// node; the winner is cached per link (map-scoped) and tried first next time.
// ---------------------------------------------------------------------------
typedef struct
{
	float yaw_off;
	int runup;		// frames of plain running before the jump
	qboolean duck;	// crouch after the apex
	int dj;			// double jump: release jump after takeoff, hold it again from this frame (re-jumps on the first ground contact)
} jump_variant_t;

static const jump_variant_t jump_variants[] = {
	{ 0, 0, false }, { 10, 0, false }, { -10, 0, false }, { 20, 0, false }, { -20, 0, false },
	{ 35, 0, false }, { -35, 0, false },
	{ 0, 4, false }, { 12, 4, false }, { -12, 4, false },
	{ 0, 0, true }, { 12, 0, true }, { -12, 0, true },
	{ 0, 0, false, 5 }, { 0, 0, false, 9 }, { 0, 0, false, 13 }, { 0, 0, false, 18 },
	{ 12, 0, false, 9 }, { -12, 0, false, 9 }, { 12, 0, false, 13 }, { -12, 0, false, 13 },
	{ 0, 4, false, 2 }, { 0, 4, false, 4 }, { 12, 4, false, 2 }, { -12, 4, false, 2 }, { 0, 2, false, 2 }, { 0, 2, false, 4 },
};
#define NUM_JUMP_VARIANTS ((int)(sizeof(jump_variants) / sizeof(jump_variants[0])))

#define JUMP_CACHE_SIZE 512
typedef struct
{
	int from, to;
	int variant;	// -1: nothing worked
	int frame;
} jump_cache_t;

static jump_cache_t jump_cache[JUMP_CACHE_SIZE];
static char jump_cache_map[MAX_QPATH];
static int runup_since[MAX_EDICTS];
SEAT_STATE(runup_since, 0)
static int air_duck_link[MAX_EDICTS];
SEAT_STATE(air_duck_link, 0)
static int air_dj_link[MAX_EDICTS], air_dj_from[MAX_EDICTS], air_dj_t0[MAX_EDICTS];
SEAT_STATE(air_dj_link, 0)
SEAT_STATE(air_dj_from, 0)
SEAT_STATE(air_dj_t0, 0)

static jump_cache_t *BOTLIB_PredictJumpCache(int from, int to)
{
	if (strcmp(jump_cache_map, level.mapname))
	{
		memset(jump_cache, 0, sizeof(jump_cache));
		Q_strlcpy(jump_cache_map, level.mapname, sizeof(jump_cache_map));
	}
	unsigned h = ((unsigned)from * 2654435761u ^ (unsigned)to * 40503u) % JUMP_CACHE_SIZE;
	jump_cache_t *c = &jump_cache[h];
	if (c->frame && (c->from != from || c->to != to))
		c->frame = 0; // collision: evict
	if (!c->frame)
	{
		c->from = from;
		c->to = to;
		c->variant = -2;
	}
	return c;
}

// low: how far under the target the landing may be
static qboolean jump_lands(edict_t *self, int vi, float base_yaw, vec3_t target, float low)
{
	const jump_variant_t *v = &jump_variants[vi];
	usercmd_t cmds[2];
	float yaw = base_yaw + v->yaw_off;
	int n = 1;
	if (v->dj)
	{
		usercmd_t dseq[80];
		int dn = (int)(1.8f * HZ);
		if (dn > 80)
			dn = 80;
		for (int i = 0; i < dn; i++)
			BOTLIB_PredictCmd(self, &dseq[i], yaw, SPEED_RUN, 0, (i >= v->runup && (i == v->runup || i >= v->runup + v->dj)) ? SPEED_RUN : 0);
		bot_predict_t dp;
		BOTLIB_PredictSeq(self, dseq, dn, dn, BP_STOP_ON_HAZARD, 50.f, &dp);
		if (dp.hazard || dp.water || dp.fell_out || !dp.ground)
			return false;
		return VectorDistanceXY(dp.origin, target) <= PRED_LAND_XY && fabsf(dp.origin[2] - target[2]) <= PRED_LAND_Z && dp.origin[2] >= target[2] - low;
	}
	if (v->runup)
	{
		BOTLIB_PredictCmd(self, &cmds[0], yaw, SPEED_RUN, 0, 0);
		n = 2;
	}
	BOTLIB_PredictCmd(self, &cmds[n - 1], yaw, SPEED_RUN, 0, SPEED_RUN);

	// A runup is a single plain cmd repeated; PredictSeq repeats the last cmd, so
	// expand it explicitly
	usercmd_t seq[16];
	int ns = 0;
	for (int i = 0; i < v->runup && ns < 15; i++)
		seq[ns++] = cmds[0];
	seq[ns++] = cmds[n - 1];

	bot_predict_t p;
	BOTLIB_PredictSeq(self, seq, ns, (int)(1.6f * HZ), BP_STOP_ON_LAND | BP_STOP_ON_HAZARD | (v->duck ? BP_DUCK_AFTER_APEX : 0),
		v->runup ? 0.f : 50.f, &p);
	if (!p.landed || p.hazard || p.water || p.fall_damage > 0)
		return false;
	return VectorDistanceXY(p.land_origin, target) <= PRED_LAND_XY && fabsf(p.land_origin[2] - target[2]) <= PRED_LAND_Z && p.land_origin[2] >= target[2] - low;
}

static qboolean BOTLIB_PredictJumpLands(edict_t *self, int vi, float base_yaw, vec3_t target)
{
	return jump_lands(self, vi, base_yaw, target, PRED_LAND_Z);
}

// Up-link replay (#218): the per-frame usercmds the load-time sim validated, and
// the sim's own track to compare the live jump against
#define RP_MAX		512
#define RP_FRAMES	128
typedef struct
{
	int from, to, n, variant;
	vec3_t start, target, dir;
	float yaw;
	short fwd[RP_FRAMES], up[RP_FRAMES];
	vec3_t org[RP_FRAMES], vel[RP_FRAMES];
	qboolean ground[RP_FRAMES];
	int check;		// bot_dclimb 32: the climb's check (climb_start), 2 = its first jump has no take-off boost, as people's
	qboolean reactive;	// bot_dclimb: re-jump on ground contacts below the top instead of the stored up presses
	float back;	// bot_dclimb: free run-up behind the take-off on the approach line (u)
	int fails, lands;	// bot_dclimb: replays that ended without / with the top, all bots on the map
} rp_seq_t;
static rp_seq_t rp_seq[RP_MAX];
static int rp_num;
static char rp_map[MAX_QPATH];

// Load time, no player: the same variant as BOTLIB_PredictJumpLands, run from a
// standing node origin already at run speed toward the target.
static qboolean jump_lands_from(const vec3_t start, int vi, const vec3_t target, rp_seq_t *rec, float speed, float low)
{
	const jump_variant_t *v = &jump_variants[vi];
	float base_yaw = RAD2DEG(atan2f(target[1] - start[1], target[0] - start[0])), yaw = base_yaw + v->yaw_off;
	int frames = (int)(1.8f * HZ);
	if (frames > RP_FRAMES)
		frames = RP_FRAMES;
	if (rec)
	{
		rec->n = 0;
		rec->yaw = yaw;
		VectorCopy(start, rec->start);
		VectorCopy(target, rec->target);
		VectorSet(rec->dir, cosf(DEG2RAD(base_yaw)), sinf(DEG2RAD(base_yaw)), 0);
	}
	pmove_t pm;
	memset(&pm, 0, sizeof(pm));
	pm.s.pm_type = PM_NORMAL;
	pm.s.gravity = sv_gravity->value;
	float r = DEG2RAD(base_yaw);
	for (int i = 0; i < 3; i++)
		pm.s.origin[i] = start[i] * 8;
	pm.s.velocity[0] = cosf(r) * speed * 8;
	pm.s.velocity[1] = sinf(r) * speed * 8;
	pm.trace = BOTLIB_PredictTrace;
	pm.pointcontents = gi.pointcontents;
	pred_passent = NULL;
	pred_mask = MASK_PLAYERSOLID & ~CONTENTS_MONSTER;

	qboolean airborne = false, boosted = false, landed = false;
	float prev_vz = 0;
	for (int n = 0; n < frames; n++)
	{
		int up = 0;
		if (v->dj)
			up = (n >= v->runup && (n == v->runup || n >= v->runup + v->dj)) ? SPEED_RUN : 0;
		else if (n >= v->runup)
			up = SPEED_RUN;
		memset(&pm.cmd, 0, sizeof(pm.cmd));
		pm.cmd.msec = 1000 / HZ;
		pm.cmd.forwardmove = SPEED_RUN;
		pm.cmd.upmove = up;
		pm.cmd.angles[YAW] = ANGLE2SHORT(yaw);
		if (!v->dj && v->duck && airborne && prev_vz <= 0)
			pm.cmd.upmove = -SPEED_RUN;
		if (!boosted && n == 0 && !v->runup)
		{
			pm.s.velocity[2] += BOTLIB_SubJumpBoost() * 8; // as BOTLIB_PredictJumpLands' vz_boost
			boosted = true;
		}
		if (!(pm.s.pm_flags & PMF_TIME_WATERJUMP))
			pm.s.pm_time = pm.cmd.msec / 8;
		pm.snapinitial = false;
		pm.numtouch = 0;
		BOTLIB_PmoveFrame(&pm);
		vec3_t org;
		for (int i = 0; i < 3; i++)
			org[i] = pm.s.origin[i] * 0.125f;
		if (pm.waterlevel > 0 || (gi.pointcontents(org) & (CONTENTS_LAVA | CONTENTS_SLIME)))
			return false;
		float vz = pm.s.velocity[2] * 0.125f;
		qboolean ground = pm.groundentity != NULL;
		if (rec)
		{
			rec->fwd[n] = pm.cmd.forwardmove;
			rec->up[n] = pm.cmd.upmove;
			VectorCopy(org, rec->org[n]);
			for (int i = 0; i < 3; i++)
				rec->vel[n][i] = pm.s.velocity[i] * 0.125f;
			rec->ground[n] = ground;
			rec->n = n + 1;
		}
		if (ground && airborne && prev_vz < -548.f)
			return false; // fall damage
		if (!ground)
			airborne = true;
		else if (airborne)
		{
			landed = true;
			// on the ground at the target after a jump: the run on past it does not matter
			if (VectorDistanceXY(org, (float *)target) <= PRED_LAND_XY && fabsf(org[2] - target[2]) <= PRED_LAND_Z && org[2] >= target[2] - low)
				return true;
		}
		prev_vz = vz;
		// single jumps stop at the first landing; double jumps re-jump on it and stop at the end
		if (landed && !v->dj)
			break;
	}
	vec3_t end;
	for (int i = 0; i < 3; i++)
		end[i] = pm.s.origin[i] * 0.125f;
	if (pm.groundentity == NULL)
		return false;
	return VectorDistanceXY(end, (float *)target) <= PRED_LAND_XY && fabsf(end[2] - target[2]) <= PRED_LAND_Z && end[2] >= target[2] - low;
}

static qboolean BOTLIB_PredictJumpLandsFrom(const vec3_t start, int vi, const vec3_t target, rp_seq_t *rec)
{
	return jump_lands_from(start, vi, target, rec, 280.f, PRED_LAND_Z);
}

qboolean BOTLIB_PredictJumpFromPoint(const vec3_t start, const vec3_t target, int *variant)
{
	for (int i = 0; i < NUM_JUMP_VARIANTS; i++)
		if (BOTLIB_PredictJumpLandsFrom(start, i, target, NULL))
		{
			if (variant)
				*variant = i;
			return true;
		}
	return false;
}

// Load time: keep the validated command sequence of an added up-link for live replay
void BOTLIB_UplinkReplayStore(int from, int to, const vec3_t start, const vec3_t target, int variant)
{
	if (strcmp(rp_map, level.mapname))
	{
		rp_num = 0;
		Q_strlcpy(rp_map, level.mapname, sizeof(rp_map));
	}
	if (rp_num >= RP_MAX || variant < 0 || variant >= NUM_JUMP_VARIANTS)
		return;
	rp_seq_t *q = &rp_seq[rp_num];
	if (!BOTLIB_PredictJumpLandsFrom(start, variant, target, q) || q->n < 1)
		return;
	q->from = from;
	q->to = to;
	q->variant = variant;
	q->reactive = false;
	q->check = 0;
	rp_num++;
}

// ---------------------------------------------------------------------------
// bot_dclimb (v93climb). People reach most of the high places bots never enter
// with a double jump: a run at full speed, a jump onto a crate, lip or step,
// and a second jump the moment they touch it (pmove adds the second 270 to
// what is left of the first). At the lab's 10 Hz a bot can only make it from
// the right spot, so the sim runs a reactive re-jump (jump, release, jump again
// on every ground contact below the top) from points along people's approach
// line and keeps the first that lands on the top. The live replay re-jumps the
// same way from the bot's own state.
// ---------------------------------------------------------------------------
#define CLIMB_LAND_XY	48.f
#define CLIMB_LAND_Z	24.f
#define CLIMB_TOP_MARGIN	16.f	// below the top by more than this: a ground contact is a crate or lip, jump again

typedef struct
{
	float yaw, tz;
	int n, prev_up;
	int delay;	// sub-steps of plain running before the first jump (the take-off within the frame)
} climb_pol_t;

// bot_dclimb 4: a climb runs as four 25 ms commands a frame (a person's client sends 30-125 a second), so the re-jump comes on the
// contact with the crate or lip while the first jump still rises, as people's does
int BOTLIB_ClimbSubsteps(void)
{
	cvar_t *cv = gi.cvar("bot_dclimb", "0", 0);
	return ((int)cv->value & 4) ? 4 : 1;
}

static const char *climb_why = "";
static vec3_t climb_end;
static int climb_jumps;

static int climb_up(climb_pol_t *c, qboolean ground, float z)
{
	int up = 0;
	if (c->n == c->delay || (c->n > c->delay && ground && !c->prev_up && z < c->tz - CLIMB_TOP_MARGIN))
		up = SPEED_RUN;
	c->prev_up = up;
	c->n++;
	return up;
}

// Load time, no player: a run along yaw at start, the reactive re-jump. 1 = on the ground within the landing tolerance of land.
// self NULL: load time, a run at 280 u/s along yaw from start. self: the live player's own state (origin, velocity, pmove flags).
// bot_dclimb 32: 0 = the check as it was (a hair above the floor, so the first jump comes two sub-steps late and without the boost),
// 1 = from the floor with the boost (what the live run does), 2 = from the floor without it
static int climb_start;
// set for the rest of a climb already flying: its jump policy, and the take-off's height
static const climb_pol_t *climb_rest;
static float climb_base_z;
static int climb_frames;	// frames the last climb_sim_ex took
static float climb_speed = 300.f;	// the load-time run's speed (the run-in settles at 300 u/s; 280 checks a slower one)
static qboolean climb_sim_ex(edict_t *self, const vec3_t start_in, float yaw, const vec3_t land, rp_seq_t *rec, int delay)
{
	int frames = (int)(1.8f * HZ);
	if (frames > RP_FRAMES)
		frames = RP_FRAMES;
	float r = DEG2RAD(yaw);
	vec3_t start;
	VectorCopy(self ? self->s.origin : start_in, start);
	if (rec)
	{
		rec->n = 0;
		rec->yaw = yaw;
		VectorCopy(start, rec->start);
		VectorCopy(land, rec->target);
		VectorSet(rec->dir, cosf(r), sinf(r), 0);
	}
	pmove_t pm;
	memset(&pm, 0, sizeof(pm));
	short dyaw = 0;
	if (self)
	{
		pm.s = self->client->ps.pmove;
		dyaw = self->client->ps.pmove.delta_angles[YAW];
	}
	pm.s.pm_type = PM_NORMAL;
	pm.s.gravity = sv_gravity->value;
	for (int i = 0; i < 3; i++)
	{
		pm.s.origin[i] = start[i] * 8;
		pm.s.velocity[i] = self ? self->velocity[i] * 8 : 0;
	}
	if (!self)
	{
		// the run-in's own speed (SPEED_RUN on the ground settles at 300 u/s)
		pm.s.velocity[0] = cosf(r) * climb_speed * 8;
		pm.s.velocity[1] = sinf(r) * climb_speed * 8;
	}
	if (!self && climb_start)
	{
		// the floor under the snapped spot itself: a probe beside the take-off can be a step or a slope away
		vec3_t up = { pm.s.origin[0] * 0.125f, pm.s.origin[1] * 0.125f, start[2] + 18.f }, dn = { up[0], up[1], start[2] - 24.f };
		trace_t tr = gi.trace(up, tv(-16, -16, -24), tv(16, 16, 32), dn, NULL, MASK_PLAYERSOLID & ~CONTENTS_MONSTER);
		if (tr.startsolid || tr.fraction >= 1.f || tr.plane.normal[2] < 0.7f)
		{
			climb_why = "no floor";
			return false;
		}
		pm.s.pm_flags = PMF_ON_GROUND;
		pm.s.origin[2] = floorf(tr.endpos[2] * 8.f) + 1;
	}
	pm.trace = BOTLIB_PredictTrace;
	pm.pointcontents = gi.pointcontents;
	pred_passent = self;
	pred_mask = climb_rest ? MASK_PLAYERSOLID : MASK_PLAYERSOLID & ~CONTENTS_MONSTER;
	climb_pol_t pol = { yaw, land[2], 0, 0, delay };
	if (climb_rest)
		pol = *climb_rest;
	const float low = (climb_rest ? climb_base_z : start[2]) - 64.f;
	qboolean ground = self ? self->groundentity != NULL : true, airborne = climb_rest != NULL;
	float prev_vz = climb_rest ? self->velocity[2] : 0;
	const int sub = BOTLIB_ClimbSubsteps();
	climb_why = "frames";
	climb_jumps = 0;
	for (int n = 0; n < frames; n++)
	{
		for (int ss = 0; ss < sub; ss++)
		{
			memset(&pm.cmd, 0, sizeof(pm.cmd));
			pm.cmd.msec = 1000 / HZ / sub;
			pm.cmd.forwardmove = SPEED_RUN;
			pm.cmd.angles[YAW] = ANGLE2SHORT(yaw) - dyaw;
			float z0 = pm.s.origin[2] * 0.125f;
			const qboolean first = pol.n == pol.delay;
			pm.cmd.upmove = climb_up(&pol, ground, z0);
			climb_jumps += pm.cmd.upmove && ground;
			if (first && ground && climb_start != 2)
				pm.s.velocity[2] += 50 * 8; // as the bot input's jump and the replay's take-off boost
			if (!(pm.s.pm_flags & PMF_TIME_WATERJUMP))
				pm.s.pm_time = pm.cmd.msec / 8;
			pm.snapinitial = false;
			pm.numtouch = 0;
			gi.Pmove(&pm);
			vec3_t org;
			for (int i = 0; i < 3; i++)
				org[i] = pm.s.origin[i] * 0.125f;
			VectorCopy(org, climb_end);
			if (pm.waterlevel > 0 || (gi.pointcontents(org) & (CONTENTS_LAVA | CONTENTS_SLIME)))
			{
				climb_why = "water";
				return false;
			}
			float vz = pm.s.velocity[2] * 0.125f;
			ground = pm.groundentity != NULL;
			climb_frames = n + 1;
			if (climb_rest && ground && pm.groundentity->client)
			{
				climb_why = "on a player";
				return false;
			}
			if (rec && ss == sub - 1)
			{
				rec->fwd[n] = pm.cmd.forwardmove;
				rec->up[n] = pm.cmd.upmove;
				VectorCopy(org, rec->org[n]);
				for (int i = 0; i < 3; i++)
					rec->vel[n][i] = pm.s.velocity[i] * 0.125f;
				rec->ground[n] = ground;
				rec->n = n + 1;
			}
			if (ground && airborne && prev_vz < -548.f)
			{
				climb_why = "fall damage";
				return false;
			}
			if (org[2] < low)
			{
				climb_why = "fell";
				return false;
			}
			if (!ground)
				airborne = true;
			else if (climb_start && ss != sub - 1)
				;	// the live run ends its frame first: a touch it runs off again is no landing
			else if (airborne && org[2] >= land[2] - CLIMB_TOP_MARGIN)
			{
				if (rec && ss != sub - 1)
				{
					VectorCopy(org, rec->org[n]);
					rec->ground[n] = true;
					rec->n = n + 1;
				}
				climb_why = "top, off target";
				return VectorDistanceXY(org, (float *)land) <= CLIMB_LAND_XY && fabsf(org[2] - land[2]) <= CLIMB_LAND_Z;
			}
			prev_vz = vz;
		}
	}
	return false;
}

static qboolean climb_sim(const vec3_t start, float yaw, const vec3_t land, rp_seq_t *rec)
{
	return climb_sim_ex(NULL, start, yaw, land, rec, 0);
}

static qboolean climb_floor;	// bot_dclimb 128 on this map: the run-up has floor behind it too
void BOTLIB_ClimbFloor(qboolean on)
{
	climb_floor = on;
}

// the run-up: free floor behind the take-off on the approach line, up to 96 u (a run reaches full speed in one frame), level with it
// (a step or drop behind it puts the run-in off the take-off). Its length, or -1
static float climb_runup(const vec3_t start, const vec3_t dir)
{
	vec3_t bk, s2;
	VectorMA(start, -96.f, dir, bk);
	VectorCopy(start, s2);
	s2[2] += 2.f;
	bk[2] = s2[2];
	trace_t tr = gi.trace(s2, tv(-16, -16, -22), tv(16, 16, 32), bk, NULL, MASK_PLAYERSOLID & ~CONTENTS_MONSTER);
	float back = 96.f * tr.fraction - 8.f;
	if (tr.startsolid || back < 32.f)
		return -1;
	// a bot backs off at full speed and goes some 20 u too far, so there is floor (or a wall) behind the run-up as well
	if (climb_floor && (tr.fraction >= 1.f || back > 32.f))
		for (;; back -= 8.f)
		{
			if (back < 32.f)
				return -1;
			vec3_t e0, e1;
			VectorMA(start, -(back + 20.f), dir, e0);
			e0[2] = start[2] + 2.f;
			if (gi.trace(s2, tv(-8, -8, -22), tv(8, 8, 32), e0, NULL, MASK_PLAYERSOLID & ~CONTENTS_MONSTER).fraction < 1.f)
				break;	// a wall holds it
			VectorCopy(e0, e1);
			e1[2] = start[2] - 42.f;
			if (gi.trace(e0, tv(-8, -8, 0), tv(8, 8, 32), e1, NULL, MASK_PLAYERSOLID & ~CONTENTS_MONSTER).fraction < 1.f)
				break;
		}
	vec3_t b0, b1;
	VectorMA(start, -back, dir, b0);
	b0[2] = start[2] + 18.f;
	VectorCopy(b0, b1);
	b1[2] = start[2] - 24.f;
	trace_t ft = gi.trace(b0, tv(-16, -16, -24), tv(16, 16, 32), b1, NULL, MASK_PLAYERSOLID & ~CONTENTS_MONSTER);
	if (ft.startsolid || ft.fraction >= 1.f || fabsf(ft.endpos[2] - start[2]) > 12.f)
		return -1;
	return back;
}

// Load time: the take-off nearest people's (along their approach line, then beside it, yaw +-16) from which the climb lands
static qboolean climb_search(const vec3_t takeoff, float yaw, const vec3_t land, qboolean loose, int kinds, vec3_t s_out, float *yaw_out)
{
	static const float along[] = { 0, 8, -8, 16, -16, 24, -24, 32, 40, -32, 48, 56, -40, 64, 72, 80, 96 };
	static const float lat[] = { 0, 10, -10 };
	static const float yo[] = { 0, 8, -8, 16, -16 };
	float r = DEG2RAD(yaw);
	vec3_t f = { cosf(r), sinf(r), 0 }, sd = { -sinf(r), cosf(r), 0 };
	loose = loose && ((int)gi.cvar("bot_dclimb", "0", 0)->value & (16 | 4)) == (16 | 4);
	for (int a = 0; a < (int)(sizeof(along) / sizeof(along[0])); a++)
		for (int l = 0; l < (int)(sizeof(lat) / sizeof(lat[0])); l++)
		{
			vec3_t s, up, dn;
			VectorMA(takeoff, along[a], f, s);
			VectorMA(s, lat[l], sd, s);
			// onto the floor: from 18 u up (a step) to 40 u down
			VectorCopy(s, up);
			up[2] += 18.f;
			VectorCopy(s, dn);
			dn[2] -= 40.f;
			trace_t tr = gi.trace(up, tv(-16, -16, -24), tv(16, 16, 32), dn, NULL, MASK_PLAYERSOLID & ~CONTENTS_MONSTER);
			if (tr.startsolid || tr.allsolid || tr.fraction >= 1.f || tr.plane.normal[2] < 0.7f)
				continue;
			VectorCopy(tr.endpos, s);
			s[2] += 0.25f;
			for (int y = 0; y < (int)(sizeof(yo) / sizeof(yo[0])) * kinds; y++)
			{
				const float syaw = yaw + yo[y / kinds];
				if (kinds > 1)
				{
					climb_start = 1 + y % kinds;
					const vec3_t dir = { cosf(DEG2RAD(syaw)), sinf(DEG2RAD(syaw)), 0 };
					if (climb_runup(s, dir) < 0)
						continue;
				}
				if (!climb_sim(s, syaw, land, NULL))
					continue;
				if (loose)
				{
					// bot_dclimb 16 (with 4): the live run jumps only when the sim from its own state lands, at one of four moments
					// a frame (7.5 u apart) in up to three passes: 4 take-offs in a row, 1 u apart, are enough here
					const float wy = DEG2RAD(syaw);
					int row = 1;
					for (int side = -1; side <= 1; side += 2)
						for (int w = 1; w <= 3 && row < 4; w++, row++)
						{
							vec3_t sw = { s[0] + side * w * cosf(wy), s[1] + side * w * sinf(wy), s[2] };
							if (!climb_sim(sw, syaw, land, NULL))
								break;
						}
					if (row < 4)
						continue;
					VectorCopy(s, s_out);
					*yaw_out = syaw;
					return true;
				}
				// the live run checks its take-off every 7.5 u (a 25 ms sub-step at 300 u/s): keep only take-offs that land from
				// 6 u before and after too, not a 1-2 u fluke of the 10 Hz physics
				float ry = DEG2RAD(syaw);
				vec3_t sb = { s[0] - 6.f * cosf(ry), s[1] - 6.f * sinf(ry), s[2] }, sa = { s[0] + 6.f * cosf(ry), s[1] + 6.f * sinf(ry), s[2] };
				if (!climb_sim(sb, syaw, land, NULL) || !climb_sim(sa, syaw, land, NULL))
					continue;
				// and 8 u to either side, and from a slower run: the live run comes in up to 20 u off the line at 280-300 u/s
				vec3_t sl = { s[0] - 8.f * sinf(ry), s[1] + 8.f * cosf(ry), s[2] }, sr = { s[0] + 8.f * sinf(ry), s[1] - 8.f * cosf(ry), s[2] };
				qboolean side = climb_sim(sl, syaw, land, NULL) && climb_sim(sr, syaw, land, NULL);
				climb_speed = 280.f;
				qboolean slow = climb_sim(s, syaw, land, NULL);
				climb_speed = 300.f;
				if (!side || !slow)
					continue;
				VectorCopy(s, s_out);
				*yaw_out = syaw;
				return true;
			}
		}
	return false;
}

// *start_out: which first jump lands, for BOTLIB_ClimbStore (0 without bot_dclimb 32; it needs 4, the 25 ms steps)
qboolean BOTLIB_ClimbSearch(const vec3_t takeoff, float yaw, const vec3_t land, qboolean loose, int bits, vec3_t s_out, float *yaw_out, int *start_out)
{
	*start_out = climb_start = 0;
	if ((bits & (32 | 4)) != (32 | 4))
		return climb_search(takeoff, yaw, land, loose, 1, s_out, yaw_out);
	// the full check first, a loose line's own only when nothing passes it
	qboolean found = climb_search(takeoff, yaw, land, false, 2, s_out, yaw_out);
	if (!found && loose && (bits & 16))
		found = climb_search(takeoff, yaw, land, true, 2, s_out, yaw_out);
	if (found)
		*start_out = climb_start;
	climb_start = 0;
	return found;
}

// bot_dclimb 2: the sim's frames of one climb from a few take-offs along the line (debug)
void BOTLIB_ClimbDebug(const vec3_t takeoff, float yaw, const vec3_t land)
{
	static rp_seq_t q;
	float r = DEG2RAD(yaw);
	for (float a = -16; a <= 64; a += 16)
	{
		vec3_t s = { takeoff[0] + a * cosf(r), takeoff[1] + a * sinf(r), takeoff[2] };
		qboolean ok = climb_sim(s, yaw, land, &q);
		gi.dprintf("CLIMBDBG take-off %.0f %.0f %.0f along %+.0f yaw %.0f -> %s, %d frames\n", s[0], s[1], s[2], a, yaw, ok ? "lands" : "no", q.n);
		for (int k = 0; k < q.n; k++)
			gi.dprintf("CLIMBDBG   f%d up %d org %.0f %.0f %.0f vel %.0f %.0f %.0f ground %d\n", k, q.up[k], q.org[k][0], q.org[k][1], q.org[k][2], q.vel[k][0], q.vel[k][1], q.vel[k][2], q.ground[k]);
	}
}

// A take-off proven beforehand: which first jump lands from it now (1 with the lift, 2 without), 0 = neither
int BOTLIB_ClimbProven(vec3_t start, float yaw, const vec3_t land)
{
	const vec3_t up = { start[0], start[1], start[2] + 18.f }, dn = { start[0], start[1], start[2] - 24.f };
	const trace_t tr = gi.trace(up, tv(-16, -16, -24), tv(16, 16, 32), dn, NULL, MASK_PLAYERSOLID & ~CONTENTS_MONSTER);
	if (tr.startsolid || tr.fraction >= 1.f)
		return 0;
	start[2] = tr.endpos[2] + 0.25f;
	// the kind that lands from here, and from more of the spots 6 u before and after
	int kind = 0, best = 0;
	const vec3_t dir = { cosf(DEG2RAD(yaw)), sinf(DEG2RAD(yaw)), 0 };
	for (climb_start = 1; climb_start <= 2 && best < 3; climb_start++)
	{
		if (!climb_sim(start, yaw, land, NULL))
			continue;
		vec3_t a, b;
		VectorMA(start, -6.f, dir, a);
		VectorMA(start, 6.f, dir, b);
		const int n = 1 + climb_sim(a, yaw, land, NULL) + climb_sim(b, yaw, land, NULL);
		if (n > best)
		{
			best = n;
			kind = climb_start;
		}
	}
	climb_start = 0;
	return kind;
}

// The climb stored last got no link: its place is free again
void BOTLIB_ClimbUnstore(void)
{
	rp_num--;
}

// Load time: the climb's per-frame commands for the replay (reactive: the live run re-jumps by its own ground contacts)
qboolean BOTLIB_ClimbStore(int from, int to, const vec3_t start, float yaw, const vec3_t land, int start_kind)
{
	if (strcmp(rp_map, level.mapname))
	{
		rp_num = 0;
		Q_strlcpy(rp_map, level.mapname, sizeof(rp_map));
	}
	if (rp_num >= RP_MAX)
		return false;
	rp_seq_t *q = &rp_seq[rp_num];
	climb_start = start_kind;
	const qboolean lands = climb_sim(start, yaw, land, q);
	climb_start = 0;
	if (!lands || q->n < 1)
		return false;
	q->check = start_kind;
	// the run's own landing is the target the live run is checked against
	VectorCopy(q->org[q->n - 1], q->target);
	q->back = climb_runup(start, q->dir);
	if (q->back < 0)
		return false;
	q->fails = q->lands = 0;
	q->from = from;
	q->to = to;
	q->variant = -1;
	q->reactive = true;
	rp_num++;
	return true;
}


static rp_seq_t *rp_find(int from, int to)
{
	if (!rp_num || strcmp(rp_map, level.mapname))
		return NULL;
	for (int i = 0; i < rp_num; i++)
		if (rp_seq[i].from == from && rp_seq[i].to == to)
			return &rp_seq[i];
	return NULL;
}

// Live replay: a run-in that lines the bot up on the sim's take-off point and
// heading, then the stored usercmds frame by frame, whatever the nav does meanwhile
#define RP_RUNIN_MAX	(3 * HZ)
#define RP_DIV_ERR		12.f
enum { RP_OFF, RP_RUNIN, RP_FLY };
typedef struct
{
	int phase, seq, k, t0, last, div_k;
	float div_err, max_err, v0, a0, l0;
	vec3_t p0, v0vec, div_live;
	qboolean recheck;
	int holds, hold_flags, pmf, slow;
	float hold_speed;
	int pol_n, pol_prev_up;	// bot_dclimb: the live re-jump policy
	qboolean sub_pending;	// bot_dclimb 4: this frame's command runs as sub-steps (BOTLIB_ClimbThink)
	int stage, passes;	// bot_dclimb run-in: 0 = back off behind the take-off, 1 = the run through it
	int delay;	// bot_dclimb 4: sub-steps of running before the first jump
	int fly_n;	// bot_dclimb 32: frames the climb takes from the take-off's own state (0 = not checked that way)
	qboolean off;	// bot_dclimb 32: the fall guard has the bot, the climb is over
	int turn_frame, turn_band, turn_phase;
	float turn_sign, turn_goal;
} rp_run_t;
static rp_run_t rp_run[MAX_EDICTS];
SEAT_STATE(rp_run, 0)

void BOTLIB_UplinkReplayReset(void)
{
	rp_num = 0;
	memset(rp_run, 0, sizeof(rp_run));
	Q_strlcpy(rp_map, level.mapname, sizeof(rp_map));
}

static int rp_stat_start, rp_stat_fly, rp_stat_ok, rp_stat_fail, rp_stat_runin_fail;

// frames the replay gives a flight: a climb may fly longer from the bot's own state than from the load's
static int rp_fly_frames(const rp_run_t *r, const rp_seq_t *q)
{
	return (r->fly_n > q->n ? r->fly_n : q->n) + (q->reactive ? 4 : 0);
}

// bot_dclimb 32: the fall guard (it runs before rp_cmd) only sees the first jump's arc, not the re-jump, and would brake a climb in
// the air. True = the rest of the climb, from the bot's own state and with everybody in the way, still lands: leave it alone.
// Otherwise the guard decides: a bot that would come down unhurt flies on, for one it acts on the climb is over (BOTLIB_ClimbOff).
qboolean BOTLIB_ClimbStillLands(edict_t *self, qboolean launched)
{
	const rp_run_t *r = &rp_run[(int)(self - g_edicts)];
	if (r->phase != RP_FLY || !r->fly_n || r->k < 1 || r->last != level.framenum - 1 || r->seq >= rp_num || strcmp(rp_map, level.mapname))
		return false;
	const rp_seq_t *q = &rp_seq[r->seq];
	if (self->groundentity && self->s.origin[2] >= q->target[2] - CLIMB_TOP_MARGIN)
		return false;	// on the top: the climb is over
	const climb_pol_t rest = { q->yaw, q->target[2], r->pol_n, r->pol_prev_up, r->delay };
	climb_rest = &rest;
	climb_base_z = r->p0[2];
	climb_start = q->check;
	// not after a hit, on a player's head, or when the replay would end before the landing
	const qboolean lands = !launched && !self->client->leg_damage && !(self->groundentity && self->groundentity->client) &&
		climb_sim_ex(self, NULL, q->yaw, q->target, NULL, 0) && r->k + climb_frames <= rp_fly_frames(r, q);
	climb_start = 0;
	climb_rest = NULL;
	return lands;
}

// The fall guard stopped, braked or steered a bot in such a climb: its command stays, rp_cmd ends the climb
void BOTLIB_ClimbOff(edict_t *self)
{
	rp_run_t *r = &rp_run[(int)(self - g_edicts)];
	if (r->phase == RP_FLY && r->fly_n)
		r->off = true;
}

qboolean BOTLIB_UplinkReplayActive(edict_t *self)
{
	rp_run_t *r = &rp_run[(int)(self - g_edicts)];
	return r->phase != RP_OFF && level.framenum - r->last >= 0 && level.framenum - r->last <= 1;
}

// Look along a reactive climb while backing into position. Smooth large changes
// over three or four server frames. A new run clears the turn state with rp_run.
void BOTLIB_ClimbView(edict_t *self, usercmd_t *cmd, float prior)
{
	if (!BOTLIB_UplinkReplayActive(self))
		return;

	static cvar_t *enabled;
	if (!enabled)
		enabled = gi.cvar("bot_climb_view", "0", 0);
	rp_run_t *r = &rp_run[self - g_edicts];
	if (!enabled->value || r->seq < 0 || r->seq >= rp_num || !rp_seq[r->seq].reactive ||
		!IS_ALIVE(self) || self->client->ps.pmove.pm_type != PM_NORMAL ||
		(self->client->ps.pmove.pm_flags & (PMF_TIME_WATERJUMP | PMF_TIME_TELEPORT)) ||
		self->waterlevel >= 2 || self->bot.touching_ladder || (cmd->buttons & BUTTON_ATTACK) || OnLadder(self))
		return;

	// Median fraction of the remaining angle in recorded player turns.
	static const float share[3][4] = {
		{0.2206014f, 0.7034700f, 1.0f},
		{0.2013817f, 0.7045884f, 1.0f},
		{0.1115109f, 0.3915160f, 0.7446630f, 1.0f}
	};
	const short *delta = self->client->ps.pmove.delta_angles;
	const float raw = SHORT2ANGLE((short)(cmd->angles[YAW] + delta[YAW]));
	const float goal = self->bot.see_enemies ? raw : rp_seq[r->seq].yaw;
	const qboolean active = r->turn_phase > 0 && r->turn_frame == level.framenum - 1;
	const float change = active ? fabsf(remainderf(goal - r->turn_goal, 360.f)) : 360.f;
	float diff = remainderf(goal - prior, 360.f);
	// Avoid reversing direction at the +/-180 degree wrap.
	if (active && diff * r->turn_sign < 0.f && fabsf(diff) > 155.f && change < 50.f)
		diff += r->turn_sign * 360.f;
	int phase = active && change < 55.f && diff * r->turn_sign > 0.f ? r->turn_phase : 0;
	int band = phase ? r->turn_band : (fabsf(diff) < 115.f ? 0 : fabsf(diff) < 150.f ? 1 : 2);
	r->turn_phase = 0;
	float step = diff;
	if (active && diff * r->turn_sign < 0.f && fabsf(diff) > 20.f && !self->bot.see_enemies) {
		step = 0.f;
	} else if (phase || fabsf(diff) >= 78.f) {
		const float fraction = share[band][phase];
		step = diff * fraction;
		if (fraction < 1.f && fabsf(diff) > 10.f) {
			r->turn_phase = phase + 1;
			r->turn_frame = level.framenum;
			r->turn_band = band;
			r->turn_sign = copysignf(1.f, diff);
			r->turn_goal = goal;
		}
	}
	if (fabsf(remainderf(prior + step - raw, 360.f)) < 0.02f)
		return;

	// Preserve world-space movement. PM_AirMove uses one third of clamped pitch.
	const float pitch = SHORT2ANGLE((short)(cmd->angles[PITCH] + delta[PITCH]));
	const float cp = cosf(DEG2RAD(fminf(89.f, fmaxf(-89.f, pitch)) / 3.f));
	short applied = ANGLE2SHORT(prior + step);
	float rad = DEG2RAD(SHORT2ANGLE(applied) - raw);
	float c = cosf(rad), s = sinf(rad);
	float f = cp * cmd->forwardmove, side = cmd->sidemove;
	int nf = (int)lroundf((f * c - side * s) / cp);
	int ns = (int)lroundf(f * s + side * c);
	if (abs(nf) > 32767 || abs(ns) > 32767)
		return;
	cmd->angles[YAW] = applied - delta[YAW];
	cmd->forwardmove = (short)nf;
	cmd->sidemove = (short)ns;
}

// bot_dclimb: a climb whose replays keep ending without the top (4 in a row before any landing, or under a third of them after 9) is
// priced out of every route on the map, so bots stop queueing at a take-off the live run cannot make
static void rp_price_out(const rp_seq_t *q)
{
	if ((q->fails >= 4 && !q->lands) || (q->fails + q->lands >= 9 && 3 * q->lands < q->fails + q->lands))
		for (int l = 0; l < nodes[q->from].num_links; l++)
			if (nodes[q->from].links[l].targetNode == q->to && nodes[q->from].links[l].cost < NAV_INFINITE)
			{
				if (BOTLIB_ClimbLastWay(q->from, q->to))	// bot_dclimb 32: it took the place of the straight link
				{
					gi.dprintf("CLIMBKEPT %s %d->%d after %d fails, %d landings: the only way up\n", level.mapname, q->from, q->to, q->fails, q->lands);
					break;
				}
				nodes[q->from].links[l].cost = NAV_INFINITE;
				BOTLIB_NAV_GraphChanged();
				gi.dprintf("CLIMBOFF %s %d->%d after %d fails, %d landings\n", level.mapname, q->from, q->to, q->fails, q->lands);
			}
}

static void rp_end(edict_t *self, rp_run_t *r, const char *result)
{
	rp_seq_t *q = &rp_seq[r->seq];
	if (q->reactive)
	{
		if (!strcmp(result, "landed"))
			q->lands++;
		else
			q->fails++;
		rp_price_out(q);
	}
	gi.dprintf("UPLREPLAY %d %s %d->%d %s after %d/%d frames: start off along %.0f lat %.0f speed %.0f (vel %.0f %.0f %.0f vs sim %.0f %.0f) recheck %s pmf %d, "
		"%d held (last pmf %d speed %.0f); "
		"max err %.0f, first > %.0f at frame %d (live %.0f %.0f %.0f vs sim %.0f %.0f %.0f); now %.0f %.0f %.0f ground %d, top %.0f %.0f %.0f; "
		"stats start %d fly %d ok %d fail %d runin_fail %d\n",
		level.framenum, self->client->pers.netname, q->from, q->to, result, r->k, q->n, r->a0, r->l0, r->v0, r->v0vec[0], r->v0vec[1], r->v0vec[2],
		280.f * q->dir[0], 280.f * q->dir[1], r->recheck ? "lands" : "misses", r->pmf, r->holds, r->hold_flags, r->hold_speed, r->max_err, RP_DIV_ERR, r->div_k,
		r->div_live[0], r->div_live[1], r->div_live[2], r->div_k >= 0 ? q->org[r->div_k][0] : 0, r->div_k >= 0 ? q->org[r->div_k][1] : 0, r->div_k >= 0 ? q->org[r->div_k][2] : 0,
		self->s.origin[0], self->s.origin[1], self->s.origin[2], self->groundentity != NULL, q->target[0], q->target[1], q->target[2],
		rp_stat_start, rp_stat_fly, rp_stat_ok, rp_stat_fail, rp_stat_runin_fail);
	r->phase = RP_OFF;
}

// From the jump-link code on the ground at the link start: true = the replay owns the movement
static qboolean rp_begin(edict_t *self, int from, int to)
{
	rp_seq_t *q = rp_find(from, to);
	if (!q || self->waterlevel > 0 || !self->groundentity)
		return false;
	rp_run_t *r = &rp_run[(int)(self - g_edicts)];
	if (BOTLIB_UplinkReplayActive(self))
		return true;
	if (VectorDistanceXY(self->s.origin, q->start) > 160.f || fabsf(self->s.origin[2] - q->start[2]) > 20.f)
	{
		if (q->reactive && ((int)gi.cvar("bot_dclimb", "0", 0)->value & 2))
			gi.dprintf("CLIMBRP %d no begin %d->%d: %.0f u from the take-off, dz %.0f\n", level.framenum, from, to, VectorDistanceXY(self->s.origin, q->start), self->s.origin[2] - q->start[2]);
		return false;
	}
	if (q->reactive && ((int)gi.cvar("bot_dclimb", "0", 0)->value & 2))
		gi.dprintf("CLIMBRP %d begin %d->%d at %.0f %.0f %.0f\n", level.framenum, from, to, self->s.origin[0], self->s.origin[1], self->s.origin[2]);
	memset(r, 0, sizeof(*r));
	r->phase = RP_RUNIN;
	r->seq = (int)(q - rp_seq);
	r->t0 = r->last = level.framenum;
	r->div_k = -1;
	rp_stat_start++;
	return true;
}

// Before the bot input becomes a usercmd: no other code adds jump boosts during a replay
void BOTLIB_UplinkReplayPre(edict_t *self)
{
	if (BOTLIB_UplinkReplayActive(self) || BOTLIB_JumpUpActive(self))
		self->bot.bi.actionflags &= ~(ACTION_JUMP | ACTION_BOXJUMP | ACTION_HOLDJUMP | ACTION_JUMPPAD | ACTION_CROUCH);
}

static void rp_cmd(edict_t *self, usercmd_t *ucmd)
{
	int ei = (int)(self - g_edicts);
	rp_run_t *r = &rp_run[ei];
	if (r->phase == RP_OFF)
		return;
	rp_seq_t *q = &rp_seq[r->seq];
	if (level.framenum - r->last > 1 || level.framenum < r->last || strcmp(rp_map, level.mapname) || r->seq >= rp_num)
	{
		r->phase = RP_OFF;
		return;
	}
	r->last = level.framenum;
	if (!IS_ALIVE(self) || self->waterlevel > 1 || self->bot.touching_ladder)
	{
		rp_end(self, r, "aborted (dead/water/ladder)");
		return;
	}
	float *o = self->s.origin;
	int buttons = ucmd->buttons;
	if (r->phase == RP_RUNIN && q->reactive)
	{
		// bot_dclimb: back off to 96 u behind the take-off on people's line, then run through it at full speed and jump on the first
		// frame the climb from the live state lands on the top; a pass that gets 24 u beyond the take-off goes round again (3 passes)
		const qboolean dbg = ((int)gi.cvar("bot_dclimb", "0", 0)->value & 2) != 0;
		vec3_t rel = { o[0] - q->start[0], o[1] - q->start[1], 0 };
		float along = DotProduct(rel, q->dir);
		float lat = sqrtf(fmaxf(0.f, rel[0] * rel[0] + rel[1] * rel[1] - along * along));
		float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
		r->slow = sp < 40.f ? r->slow + 1 : 0;
		const char *fail = NULL;
		if (VectorDistanceXY(o, q->start) > 240.f || fabsf(o[2] - q->start[2]) > 40.f)
			fail = "run-in failed (off the take-off)";
		else if (level.framenum - r->t0 > 4 * HZ)
			fail = "run-in failed (timeout)";
		else if (r->slow > HZ)
			fail = "run-in failed (blocked)";
		else if (r->passes >= 3)
			fail = "run-in failed (passes)";
		if (fail)
		{
			rp_stat_runin_fail++;
			rp_end(self, r, fail);
			BOTLIB_LinkBlock(self, 20, "CLIMB RUNIN");
			return;
		}
		vec3_t back, aim;
		VectorMA(q->start, -q->back, q->dir, back);
		if (r->stage == 0 && (VectorDistanceXY(o, back) < 16.f || (along < 16.f - q->back && lat < 16.f)))
			r->stage = 1;
		qboolean lands = false;
		climb_start = q->check;
		if (r->stage == 1 && self->groundentity && along >= -64.f && along <= 32.f && lat <= 20.f)
			for (int d = 0; d < BOTLIB_ClimbSubsteps() && !lands; d++)
				if (climb_sim_ex(self, NULL, q->yaw, q->target, NULL, d))
				{
					lands = true;
					r->delay = d;
				}
		climb_start = 0;
		if (dbg)
			gi.dprintf("CLIMBRP %d runin %d->%d stage %d pass %d along %.0f lat %.0f speed %.0f vz %.0f ground %d pmf %d lands %d (last sim: %s at %.0f %.0f %.0f, %d jumps; target %.0f %.0f %.0f)\n",
				level.framenum, q->from, q->to, r->stage, r->passes, along, lat, sp, self->velocity[2], self->groundentity != NULL, self->client->ps.pmove.pm_flags, lands,
				climb_why, climb_end[0], climb_end[1], climb_end[2], climb_jumps, q->target[0], q->target[1], q->target[2]);
		r->fly_n = lands && q->reactive && q->check ? climb_frames : 0;
		r->off = false;
		if (lands)
		{
			r->phase = RP_FLY;
			r->k = 0;
			VectorCopy(o, r->p0);
			VectorCopy(self->velocity, r->v0vec);
			r->v0 = sp;
			r->a0 = along;
			r->l0 = lat;
			r->recheck = true;
			r->pmf = self->client->ps.pmove.pm_flags;
			rp_stat_fly++;
		}
		else
		{
			if (r->stage == 1 && along > 32.f)
			{
				r->stage = 0;
				r->passes++;
			}
			if (r->stage == 0)
				VectorCopy(back, aim);
			else
			{
				// down the line: aim far ahead of the take-off, pulled onto the line
				VectorMA(q->start, 256.f, q->dir, aim);
			}
			BOTLIB_PredictCmd(self, ucmd, RAD2DEG(atan2f(aim[1] - o[1], aim[0] - o[0])), SPEED_RUN, 0, 0);
			ucmd->buttons = buttons;
			return;
		}
	}
	if (r->phase == RP_RUNIN)
	{
		if (self->bot.next_node != q->to || self->bot.current_node != q->from)
		{
			if (q->reactive && ((int)gi.cvar("bot_dclimb", "0", 0)->value & 2))
				gi.dprintf("CLIMBRP %d left %d->%d in the run-in: now %d->%d\n", level.framenum, q->from, q->to, self->bot.current_node, self->bot.next_node);
			r->phase = RP_OFF; // the bot left the link before the jump
			return;
		}
		float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
		r->slow = sp < 60.f ? r->slow + 1 : 0;
		if (level.framenum - r->t0 > RP_RUNIN_MAX || !self->groundentity || r->slow > HZ / 2)
		{
			rp_stat_runin_fail++;
			rp_end(self, r, !self->groundentity ? "run-in failed (airborne)" : r->slow > HZ / 2 ? "run-in failed (blocked)" : "run-in failed (timeout)");
			BOTLIB_LinkBlock(self, 20, "UPLINK RUNIN");
			return;
		}
		vec3_t rel = { o[0] - q->start[0], o[1] - q->start[1], 0 };
		float along = DotProduct(rel, q->dir);
		float lat = sqrtf(fmaxf(0.f, rel[0] * rel[0] + rel[1] * rel[1] - along * along));
		float va = self->velocity[0] * q->dir[0] + self->velocity[1] * q->dir[1];
		float step = fmaxf(va, 0.f) / HZ;
		vec3_t aim;
		qboolean in_window = along >= -0.5f * step - 2.f && along <= 0.5f * step + 6.f && lat <= 12.f;
		qboolean lands = false;
		if (in_window)
		{
			// the stored commands from the live state through the same Pmove: a start state
			// they miss from (jump held, landing lockout, speed) waits for another pass
			bot_predict_t p;
			if (q->reactive)
			{
				// bot_dclimb: the re-jump climb from the live state, as at load time
				climb_start = q->check;
				lands = climb_sim_ex(self, NULL, q->yaw, q->target, NULL, 0);
				climb_start = 0;
				memset(&p, 0, sizeof(p));
			}
			else
			{
			usercmd_t seq[RP_FRAMES];
			for (int k = 0; k < q->n; k++)
				BOTLIB_PredictCmd(self, &seq[k], q->yaw, q->fwd[k], 0, q->up[k]);
			BOTLIB_PredictSeq(self, seq, q->n, q->n, BP_STOP_ON_HAZARD | BP_IGNORE_PLAYERS, 50.f, &p);
			lands = p.ground && !p.hazard && !p.water && VectorDistanceXY(p.origin, q->target) <= PRED_LAND_XY && fabsf(p.origin[2] - q->target[2]) <= PRED_LAND_Z;
			}
			if (!lands)
			{
				r->holds++;
				r->hold_flags = self->client->ps.pmove.pm_flags;
				r->hold_speed = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
			}
		}
		if (q->reactive && ((int)gi.cvar("bot_dclimb", "0", 0)->value & 2))
			gi.dprintf("CLIMBRP %d runin %d->%d along %.0f lat %.0f speed %.0f ground %d window %d lands %d\n", level.framenum, q->from, q->to, along, lat,
				sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]), self->groundentity != NULL, in_window, lands);
		if (lands)
		{
			// closest frame to the sim's take-off point: the stored sequence starts now
			r->phase = RP_FLY;
			r->k = 0;
			VectorCopy(o, r->p0);
			VectorCopy(self->velocity, r->v0vec);
			r->v0 = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
			r->a0 = along;
			r->l0 = lat;
			r->recheck = true;
			r->pmf = self->client->ps.pmove.pm_flags;
			rp_stat_fly++;
		}
		else
		{
			// on the line behind the take-off: run at it; else come round to a point behind it
			if (along < 0 && lat <= fmaxf(10.f, -along * 0.35f))
				VectorCopy(q->start, aim);
			else
				VectorMA(q->start, -64.f, q->dir, aim);
			if (VectorDistanceXY(o, aim) < 12.f)
				VectorCopy(q->start, aim);
			BOTLIB_PredictCmd(self, ucmd, RAD2DEG(atan2f(aim[1] - o[1], aim[0] - o[0])), SPEED_RUN, 0, 0);
			ucmd->buttons = buttons;
			return;
		}
	}
	// RP_FLY: compare where the last stored command took the bot with the sim, then issue the next
	vec3_t simp, livep;
	if (r->k > 0 && r->k - 1 < q->n)
	{
		VectorSubtract(o, r->p0, livep);
		VectorSubtract(q->org[r->k - 1], q->start, simp);
		float err = Distance(livep, simp);
		if (err > r->max_err)
			r->max_err = err;
		if (err > RP_DIV_ERR && r->div_k < 0)
		{
			r->div_k = r->k - 1;
			VectorCopy(o, r->div_live);
		}
		if ((int)bot_uplinks->value & 4)
			gi.dprintf("UPLRP %d %s %d->%d k %d live %.1f %.1f %.1f v %.0f %.0f %.0f g %d | sim %.1f %.1f %.1f v %.0f %.0f %.0f g %d | err %.1f\n", level.framenum,
				self->client->pers.netname, q->from, q->to, r->k - 1, livep[0], livep[1], livep[2], self->velocity[0], self->velocity[1], self->velocity[2],
				self->groundentity != NULL, simp[0], simp[1], simp[2], q->vel[r->k - 1][0], q->vel[r->k - 1][1], q->vel[r->k - 1][2], q->ground[r->k - 1], err);
	}
	if (q->reactive && r->k > 0 && self->groundentity && o[2] >= q->target[2] - CLIMB_TOP_MARGIN)
	{
		// bot_dclimb: on the top level, the climb is over
		qboolean ok = VectorDistanceXY(o, q->target) <= 2 * CLIMB_LAND_XY && fabsf(o[2] - q->target[2]) <= CLIMB_LAND_Z && !(q->check && self->groundentity->client);
		if (ok)
			rp_stat_ok++;
		else
			rp_stat_fail++;
		rp_end(self, r, ok ? "landed" : "missed");
		return;
	}
	if (r->off)
	{
		// the fall guard's command stays
		rp_stat_fail++;
		rp_end(self, r, "missed (off the climb)");
		return;
	}
	if (r->k >= rp_fly_frames(r, q))
	{
		qboolean ok = self->groundentity && VectorDistanceXY(o, q->target) <= PRED_LAND_XY && fabsf(o[2] - q->target[2]) <= PRED_LAND_Z && !(q->check && self->groundentity->client);
		if (ok)
			rp_stat_ok++;
		else
			rp_stat_fail++;
		rp_end(self, r, ok ? "landed" : "missed");
		if (!ok && self->bot.current_node == q->from && self->bot.next_node == q->to)
			BOTLIB_LinkBlock(self, 20, "UPLINK MISS");
		return;
	}
	if (r->k == 0 && self->groundentity && q->check != 2 && !(q->reactive && BOTLIB_ClimbSubsteps() > 1))
		self->velocity[2] += BOTLIB_SubJumpBoost(); // the sim's take-off boost, as the bot input's jump gives (bot_dclimb 4: at the jump's sub-step)
	if (q->reactive && BOTLIB_ClimbSubsteps() > 1)
	{
		// bot_dclimb 4: BOTLIB_ClimbThink runs this frame as sub-steps and sets the jump in each
		BOTLIB_PredictCmd(self, ucmd, q->yaw, SPEED_RUN, 0, 0);
		r->sub_pending = true;
	}
	else if (q->reactive)
	{
		climb_pol_t pol = { q->yaw, q->target[2], r->pol_n, r->pol_prev_up, 0 };
		int up = climb_up(&pol, self->groundentity != NULL, o[2]);
		r->pol_n = pol.n;
		r->pol_prev_up = pol.prev_up;
		BOTLIB_PredictCmd(self, ucmd, q->yaw, SPEED_RUN, 0, up);
	}
	else
		BOTLIB_PredictCmd(self, ucmd, q->yaw, q->fwd[r->k < q->n ? r->k : q->n - 1], 0, q->up[r->k < q->n ? r->k : q->n - 1]);
	ucmd->buttons = buttons;
	r->k++;
}

// bot_dclimb 4: a climb frame as four 25 ms commands, each re-jumping on its own ground contact below the top, as a person's client
// does (their commands come 30-125 times a second). True = this frame's ClientThink calls were made here.
qboolean BOTLIB_ClimbThink(edict_t *self, usercmd_t *ucmd)
{
	rp_run_t *r = &rp_run[(int)(self - g_edicts)];
	if (!r->sub_pending)
		return false;
	r->sub_pending = false;
	if (r->phase != RP_FLY || r->seq >= rp_num)
		return false;
	rp_seq_t *q = &rp_seq[r->seq];
	const int sub = BOTLIB_ClimbSubsteps();
	climb_pol_t pol = { q->yaw, q->target[2], r->pol_n, r->pol_prev_up, r->delay };
	for (int ss = 0; ss < sub && IS_ALIVE(self); ss++)
	{
		usercmd_t c = *ucmd;
		c.msec = ucmd->msec / sub;
		const qboolean first = pol.n == pol.delay;
		c.upmove = climb_up(&pol, self->groundentity != NULL, self->s.origin[2]);
		if (first && self->groundentity && q->check != 2)
			self->velocity[2] += 50; // the take-off boost of every bot jump, on the jump's own sub-step
		if (!(self->client->ps.pmove.pm_flags & PMF_TIME_WATERJUMP))
			self->client->ps.pmove.pm_time = c.msec / 8;
		botlib_sub_quiet = BOTLIB_SubN() > 1 && ss < sub - 1;	// bot_subcmd: weapon and jump kick once a frame, from its end
		ClientThink(self, &c);
		botlib_sub_quiet = false;
	}
	r->pol_n = pol.n;
	r->pol_prev_up = pol.prev_up;
	return true;
}

// A jump that misses over this much air costs real health
static qboolean pred_gap_deadly(edict_t *self, const vec3_t target)
{
	float top = fmaxf(self->s.origin[2], target[2]) + 8.0f, low = fminf(self->s.origin[2], target[2]);
	for (float f = 0.25f; f < 1.0f; f += 0.25f)
	{
		vec3_t a = { self->s.origin[0] + (target[0] - self->s.origin[0]) * f, self->s.origin[1] + (target[1] - self->s.origin[1]) * f, top }, b;
		VectorCopy(a, b);
		b[2] = low - 400.0f;
		trace_t tr = gi.trace(a, self->mins, self->maxs, b, self, MASK_PLAYERSOLID | MASK_WATER);
		if (tr.startsolid)
			continue;
		if (tr.fraction == 1.0f || tr.endpos[2] < low - 150.0f)
			return true;
	}
	return false;
}

// ---------------------------------------------------------------------------
// bot_hop 1: the hop up onto a block or ledge on a plain jump link (the wfall
// stairs). The plain path jumps when any variant "lands" within 40 u of the
// target height (a landing back on the base of a 40 u step passes) and, when
// none does, jumps blind for 10 s. Here: no blind jump; every ground frame in
// reach, the hop variants are run from the live state through Pmove and the
// bot jumps only when one lands on the top; otherwise it lines up on the top
// and slows, so the next frame's standing or short-run jump fits. A re-jump
// variant holds jump through the first contact (frame-exact in Pmove). A link
// with no landing for HOP_GIVEUP seconds, or a hop that came down off the top
// twice, is avoided for a while: no standing there trying again.
// ---------------------------------------------------------------------------
#define HOP_MIN_DZ		20.f	// above a step
#define HOP_MAX_DZ		110.f
#define HOP_REACH		200.f	// start searching within this (XY) of the top
#define HOP_SLOW_XY		110.f	// slow down within this when nothing lands yet
#define HOP_SLOW_SPEED	150.f
#define HOP_GIVEUP		2.5f
#define HOP_LAND_XY		48.f
#define EJ_LAND_XY_MIN	60.f	// hop tolerances under this also take a landing on the top short of the node
typedef struct
{
	int from, to, t0, last, fails;
	int air_t0, air_mode, air_dj, air_to, air_from;	// the jump made: frame, air input, re-jump frame (0 none)
	vec3_t air_dir, air_org;
	float air_z;
} hop_t;
static hop_t hop_st[MAX_EDICTS];
SEAT_STATE(hop_st, 0)

typedef struct { float yaw_off; int air; int dj; } hop_variant_t;	// air: 0 run on, 1 let go, 2 brake once falling
static const hop_variant_t hop_variants[] = {
	{ 0, 0, 0 }, { 0, 1, 0 }, { 0, 2, 0 }, { 10, 0, 0 }, { -10, 0, 0 }, { 10, 2, 0 }, { -10, 2, 0 }, { 20, 0, 0 }, { -20, 0, 0 },
	{ 0, 0, 3 }, { 0, 0, 5 }, { 0, 2, 5 }, { 0, 1, 4 }, { 10, 0, 4 }, { -10, 0, 4 },
};
#define NUM_HOP_VARIANTS ((int)(sizeof(hop_variants) / sizeof(hop_variants[0])))

static void hop_air_cmd(usercmd_t *c, const hop_variant_t *v, int n, float vz)
{
	c->forwardmove = v->air == 1 ? 0 : (v->air == 2 && vz < 0) ? -SPEED_RUN : SPEED_RUN;
	c->upmove = (v->dj && n >= v->dj) ? SPEED_RUN : 0;
}

// The jump from the live state; true when it comes down on the top (first landing, or the
// one after the re-jump) with no damage, hazard or water
static qboolean hop_lands(edict_t *self, const hop_variant_t *v, float base_yaw, const vec3_t target, float ztol, float xytol)
{
	pmove_t pm;
	memset(&pm, 0, sizeof(pm));
	pm.s = self->client->ps.pmove;
	pm.s.pm_type = PM_NORMAL;
	pm.s.gravity = sv_gravity->value;
	for (int i = 0; i < 3; i++)
	{
		pm.s.origin[i] = self->s.origin[i] * 8;
		pm.s.velocity[i] = self->velocity[i] * 8;
	}
	pm.s.velocity[2] += BOTLIB_SubJumpBoost() * 8;	// the bot input's jump boost
	pm.trace = BOTLIB_PredictTrace;
	pm.pointcontents = gi.pointcontents;
	pred_passent = self;
	pred_mask = MASK_PLAYERSOLID & ~CONTENTS_MONSTER;
	pred_stat_calls++;
	float yaw = base_yaw + v->yaw_off;
	const float dxy0 = VectorDistanceXY(self->s.origin, (float *)target);
	qboolean airborne = false;
	int landings = 0;
	float prev_vz = 0;
	const int frames = (int)(1.4f * HZ);
	for (int n = 0; n < frames; n++)
	{
		BOTLIB_PredictCmd(self, &pm.cmd, yaw, SPEED_RUN, 0, n == 0 ? SPEED_RUN : 0);
		if (n > 0)
			hop_air_cmd(&pm.cmd, v, n, pm.s.velocity[2] * 0.125f);
		if (!(pm.s.pm_flags & PMF_TIME_WATERJUMP))
			pm.s.pm_time = pm.cmd.msec / 8;
		pm.snapinitial = false;
		pm.numtouch = 0;
		BOTLIB_PmoveFrame(&pm);
		pred_stat_frames++;
		vec3_t org;
		for (int i = 0; i < 3; i++)
			org[i] = pm.s.origin[i] * 0.125f;
		if (pm.waterlevel > 0 || (gi.pointcontents(org) & (CONTENTS_LAVA | CONTENTS_SLIME)))
			return false;
		float vz = pm.s.velocity[2] * 0.125f;
		qboolean ground = pm.groundentity != NULL;
		if (!ground)
			airborne = true;
		else if (airborne)
		{
			if (prev_vz < -548.f)
				return false;	// would hurt
			airborne = false;
			landings++;
			// on the top: at its height, at the node or on the way to it (a standing jump at the face of a
			// ledge lands near the lip, further from the node than a running one)
			const float ldxy = VectorDistanceXY(org, (float *)target);
			qboolean on_top = fabsf(org[2] - target[2]) <= ztol && (ldxy <= xytol || (xytol < EJ_LAND_XY_MIN && ldxy <= 96.f && ldxy < dxy0 - 16.f));
			if (on_top)
				return true;
			if (!v->dj || landings >= 2 || org[2] < self->s.origin[2] - 8.f)
				return false;
		}
		else if (n > 0 && !v->dj)
			return false;	// never left the ground
		prev_vz = vz;
	}
	return false;
}

qboolean BOTLIB_HopActive(edict_t *self)
{
	const hop_t *h = &hop_st[(int)(self - g_edicts)];
	return bot_hop->value && h->last && level.framenum - h->last <= 1;
}

// The jump made by the hop executor, in the air: its air input and re-jump; and the outcome on landing
static void hop_air(edict_t *self)
{
	hop_t *h = &hop_st[(int)(self - g_edicts)];
	if (!h->air_t0)
		return;
	int n = level.framenum - h->air_t0;
	if (n > 2 * HZ)
	{
		h->air_t0 = 0;
		return;
	}
	if (self->groundentity)
	{
		if (n < 1)
			return;
		if (n <= 2 && fabsf(self->s.origin[2] - h->air_z) < 2.f && VectorDistanceXY(self->s.origin, h->air_org) < 40.f)
		{
			h->air_t0 = 0;	// the jump never left the ground (fire or crouch took the key that frame): not a miss
			hop_stat_cancel++;
			return;
		}
		qboolean up = self->s.origin[2] >= nodes[h->air_to].origin[2] - 16.f && VectorDistanceXY(self->s.origin, nodes[h->air_to].origin) <= 96.f;
		if (bot_debug->value && (up || !h->air_dj || self->s.origin[2] < h->air_z - 8.f))
			gi.dprintf("HOPLOG %d bot %d %d->%d %s after %.1f s: from %.0f %.0f %.0f to %.0f %.0f %.0f (node %.0f %.0f %.0f) air %d rejump %d next %d\n", level.framenum,
				(int)(self - g_edicts), h->air_from, h->air_to, up ? "landed" : "missed", n / (float)HZ, h->air_org[0], h->air_org[1], h->air_org[2],
				self->s.origin[0], self->s.origin[1], self->s.origin[2], nodes[h->air_to].origin[0], nodes[h->air_to].origin[1], nodes[h->air_to].origin[2],
				h->air_mode, h->air_dj, self->bot.next_node);
		if (up)
			hop_stat_land++;
		else if (!h->air_dj || self->s.origin[2] < h->air_z - 8.f)
		{
			hop_stat_fail++;
			if (h->to == h->air_to && ++h->fails >= 2 && self->bot.next_node == h->air_to)
				BOTLIB_LinkBlock(self, 10, "HOP MISSED");
		}
		if (up || !h->air_dj)
			h->air_t0 = 0;
		return;
	}
	const hop_variant_t v = { 0, h->air_mode, h->air_dj };
	VectorCopy(h->air_dir, self->bot.bi.dir);
	self->bot.bi.speed = (h->air_mode == 1) ? 0 : (h->air_mode == 2 && self->velocity[2] < 0) ? -SPEED_RUN : SPEED_RUN;
	if (v.dj && n >= v.dj)
		self->bot.bi.actionflags |= ACTION_HOLDJUMP;
	self->bot.bi.actionflags &= ~(ACTION_JUMP | ACTION_CROUCH);
}

void BOTLIB_HopAir(edict_t *self)
{
	if (bot_hop->value)
		hop_air(self);	// in the air: its input; on the ground: the outcome
}

// -1: not a hop, use the plain path; 0: no jump this frame; 1: jump now
static int hop_link(edict_t *self, int from, int to)
{
	const float *tg = nodes[to].origin;
	float ldz = tg[2] - nodes[from].origin[2];
	if (ldz < HOP_MIN_DZ || ldz > HOP_MAX_DZ)
		return -1;
	int ei = (int)(self - g_edicts);
	hop_t *h = &hop_st[ei];
	if (h->air_t0)
		hop_air(self);	// landed: score it
	if (h->from != from || h->to != to || level.framenum - h->last > HZ)
	{
		if (h->from != from || h->to != to)
			h->fails = 0;
		h->from = from;
		h->to = to;
		h->t0 = level.framenum;
	}
	h->last = level.framenum;
	float dxy = VectorDistanceXY(self->s.origin, (float *)tg), dz = tg[2] - self->s.origin[2];
	if (dz < STEPSIZE)
		return 0;	// level with the top: walk on
	if (dxy > HOP_REACH)
	{
		h->t0 = level.framenum;
		return 0;
	}
	if (self->client->leg_damage)
	{
		BOTLIB_LinkBlock(self, 10, "HOP LEGS");	// broken legs do not jump: another way
		return 0;
	}
	vec3_t d = { tg[0] - self->s.origin[0], tg[1] - self->s.origin[1], 0 };
	if (VectorNormalize(d) < 0.1f)
		return 0;
	float base_yaw = RAD2DEG(atan2f(d[1], d[0]));
	float ztol = fminf(24.f, ldz * 0.5f);
	for (int i = 0; i < NUM_HOP_VARIANTS; i++)
	{
		const hop_variant_t *v = &hop_variants[i];
		if (v->dj && ldz < 50.f)
			continue;
		if (!hop_lands(self, v, base_yaw, tg, ztol, HOP_LAND_XY))
			continue;
		float r = DEG2RAD(base_yaw + v->yaw_off);
		VectorSet(h->air_dir, cosf(r), sinf(r), 0);
		VectorCopy(h->air_dir, self->bot.bi.dir);
		self->bot.bi.speed = SPEED_RUN;
		h->air_t0 = level.framenum;
		h->air_mode = v->air;
		h->air_dj = v->dj;
		h->air_to = to;
		h->air_from = from;
		VectorCopy(self->s.origin, h->air_org);
		h->air_z = self->s.origin[2];
		hop_stat_jumps++;
		if (BOTLIB_PredictLog(self))
			gi.dprintf("%s %s: hop %d->%d variant %d (yaw %+.0f air %d rejump %d) from %.0f u, speed %.0f\n", __func__, self->client->pers.netname, from, to, i,
				v->yaw_off, v->air, v->dj, dxy, VectorLength(tv(self->velocity[0], self->velocity[1], 0)));
		return 1;
	}
	if (level.framenum - h->t0 > (int)(HOP_GIVEUP * HZ))
	{
		hop_stat_giveup++;
		h->t0 = level.framenum;
		if (bot_debug->value)
			gi.dprintf("%s %s: hop %d->%d finds no landing in %.1f s at %.0f %.0f %.0f, %.0f u from the top\n", __func__, self->client->pers.netname, from, to, HOP_GIVEUP,
				self->s.origin[0], self->s.origin[1], self->s.origin[2], dxy);
		BOTLIB_LinkBlock(self, 10, "HOP NO LANDING");
		return 0;
	}
	// nothing lands from here: line up on the top and come in slower; on a small block,
	// stand on it rather than walk off its edge (the standing jump is searched next frame)
	self->bot.bi.dir[0] = d[0];
	self->bot.bi.dir[1] = d[1];
	self->bot.bi.dir[2] = 0;
	if (dxy < HOP_SLOW_XY && self->bot.bi.speed > HOP_SLOW_SPEED)
		self->bot.bi.speed = HOP_SLOW_SPEED;
	if (dxy < HOP_SLOW_XY)
	{
		usercmd_t wc;
		bot_predict_t wp;
		BOTLIB_PredictCmd(self, &wc, base_yaw, (int)self->bot.bi.speed, 0, 0);
		BOTLIB_PredictSeq(self, &wc, 1, 2, BP_IGNORE_PLAYERS, 0, &wp);
		if (!wp.ground || wp.origin[2] < self->s.origin[2] - 8.f)
		{
			self->bot.bi.speed = 0;
			hop_stat_stand++;
		}
	}
	return 0;
}

// ---------------------------------------------------------------------------
// bot_hop 2: the running jump off an edge, on the jump links of <bot_model_dir>/<map>.jumps
// (people's take-off and landing, kept where the drill made it). The bot runs at the take-off
// along the link and jumps on the ground frame where a live Pmove run of the jump at its speed
// lands at the landing node; at the edge with no landing it stops and avoids the link.
// Only a run plus one jump: nothing that needs more speed than the bot has.
// ---------------------------------------------------------------------------
#define EJ_MAX			64
#define EJ_LAND_XY		64.f
#define EJ_LAND_Z		40.f
#define EJ_GIVEUP		3.f
typedef struct { int from, to; vec3_t takeoff; char kind[8]; } ej_link_t;
static ej_link_t ej_links[EJ_MAX];
static int ej_num;
static char ej_map[MAX_QPATH];

static const ej_link_t *ej_find(int from, int to)
{
	if (!ej_num || strcmp(ej_map, level.mapname))
		return NULL;
	for (int i = 0; i < ej_num; i++)
		if (ej_links[i].from == from && ej_links[i].to == to)
			return &ej_links[i];
	return NULL;
}

// bot_hop 2: a link of the data file (a hop or edge jump the drill proved); the lanes' hard-link surcharge is waived on it
qboolean BOTLIB_JumpLinkProven(int from, int to)
{
	return bot_hop && ((int)bot_hop->value & 2) && ej_find(from, to) != NULL;
}

static int ej_node_near(const vec3_t p, float xy, float z)
{
	int best = INVALID;
	float bd = 1e30f;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type == NODE_LADDER || nodes[i].type == NODE_WATER)
			continue;
		float dxy = VectorDistanceXY(nodes[i].origin, (float *)p), dz = fabsf(nodes[i].origin[2] - p[2]);
		if (dxy > xy || dz > z)
			continue;
		if (dxy + 2.f * dz < bd)
		{
			bd = dxy + 2.f * dz;
			best = i;
		}
	}
	return best;
}

// Load time, no player: a run at 300 u/s from start toward yaw and one jump; the first landing
static const char *ej_sim_why;
static qboolean ej_sim(const vec3_t start, float yaw, vec3_t land)
{
	ej_sim_why = "timeout";
	pmove_t pm;
	memset(&pm, 0, sizeof(pm));
	pm.s.pm_type = PM_NORMAL;
	pm.s.gravity = sv_gravity->value;
	float r = DEG2RAD(yaw);
	for (int i = 0; i < 3; i++)
		pm.s.origin[i] = start[i] * 8;
	pm.s.velocity[0] = cosf(r) * 300.f * 8;
	pm.s.velocity[1] = sinf(r) * 300.f * 8;
	pm.s.velocity[2] = BOTLIB_SubJumpBoost() * 8;	// the bot input's jump boost
	pm.trace = BOTLIB_PredictTrace;
	pm.pointcontents = gi.pointcontents;
	pred_passent = NULL;
	pred_mask = MASK_PLAYERSOLID & ~CONTENTS_MONSTER;
	qboolean airborne = false, jumped = false;
	float prev_vz = 0;
	for (int n = 0; n < 3 * HZ; n++)
	{
		memset(&pm.cmd, 0, sizeof(pm.cmd));
		pm.cmd.msec = 1000 / HZ;
		pm.cmd.forwardmove = SPEED_RUN;
		pm.cmd.upmove = !jumped ? SPEED_RUN : 0;	// pressed until the first ground frame jumps
		pm.cmd.angles[YAW] = ANGLE2SHORT(yaw);
		pm.s.pm_time = pm.cmd.msec / 8;
		pm.snapinitial = false;
		pm.numtouch = 0;
		BOTLIB_PmoveFrame(&pm);
		vec3_t org;
		for (int i = 0; i < 3; i++)
			org[i] = pm.s.origin[i] * 0.125f;
		if (pm.waterlevel > 0 || (gi.pointcontents(org) & (CONTENTS_LAVA | CONTENTS_SLIME)))
		{
			ej_sim_why = "water or hazard";
			return false;
		}
		float vz = pm.s.velocity[2] * 0.125f;
		if (!pm.groundentity && vz > 100.f)
			jumped = true;
		if (!pm.groundentity)
			airborne = jumped;
		else if (airborne)
		{
			if (prev_vz < -548.f)
			{
				ej_sim_why = "fall damage";
				return false;
			}
			VectorCopy(org, land);
			return true;
		}
		else if (n > 1)
		{
			ej_sim_why = "no take-off";
			return false;
		}
		prev_vz = vz;
	}
	return false;
}

// Nav load: one NODE_JUMP link per line. The take-off is moved back onto its floor (a mined take-off
// is often the sample just past the edge) and tried 0-48 u back along the line; the run plus one
// jump has to come down level with people's landing and within 128 u of it, and the landing node is
// the node nearest where the sim lands.
void BOTLIB_JumpLinksLoad(void)
{
	char path[MAX_QPATH * 2], line[256];
	ej_num = 0;
	Q_strlcpy(ej_map, level.mapname, sizeof(ej_map));
	if (!bot_hop || !((int)bot_hop->value & 2) || !numnodes || !bot_model_dir || !bot_model_dir->string[0])
		return;
	Q_snprintf(path, sizeof(path), "%s/%s.jumps", bot_model_dir->string, level.mapname);
	FILE *f = fopen(path, "r");
	if (!f)
		return;
	int lines = 0, added = 0;
	while (fgets(line, sizeof(line), f) && ej_num < EJ_MAX)
	{
		char kind[8];
		vec3_t t0, l;
		if (line[0] == '#' || sscanf(line, "%7s %f %f %f %f %f %f", kind, &t0[0], &t0[1], &t0[2], &l[0], &l[1], &l[2]) != 7)
			continue;
		lines++;
		vec3_t ld = { l[0] - t0[0], l[1] - t0[1], 0 };
		VectorNormalize(ld);
		float yaw = RAD2DEG(atan2f(ld[1], ld[0]));
		if (!strcmp(kind, "up"))
		{
			// a hop the drill proved: every nav jump link from a node at people's take-off to one at their landing
			int got = 0;
			for (int ua = 0; ua < numnodes && ej_num < EJ_MAX; ua++)
			{
				if (!nodes[ua].inuse || VectorDistanceXY(nodes[ua].origin, t0) > 80.f || fabsf(nodes[ua].origin[2] - t0[2]) > 24.f)
					continue;
				for (int k = 0; k < nodes[ua].num_links && ej_num < EJ_MAX; k++)
				{
					int ub = nodes[ua].links[k].targetNode;
					if (nodes[ua].links[k].targetNodeType != NODE_JUMP || ub < 0 || ub >= numnodes || ej_find(ua, ub) ||
						VectorDistanceXY(nodes[ub].origin, l) > 80.f || fabsf(nodes[ub].origin[2] - l[2]) > 24.f || nodes[ub].origin[2] < nodes[ua].origin[2] + HOP_MIN_DZ)
						continue;
					ej_link_t *e = &ej_links[ej_num++];
					e->from = ua;
					e->to = ub;
					VectorCopy(t0, e->takeoff);
					Q_strlcpy(e->kind, kind, sizeof(e->kind));
					got++;
					Com_Printf("%s INFO: %s: up link %d->%d proven (%.0f %.0f %.0f)->(%.0f %.0f %.0f)\n", __func__, level.mapname, ua, ub, nodes[ua].origin[0], nodes[ua].origin[1],
						nodes[ua].origin[2], nodes[ub].origin[0], nodes[ub].origin[1], nodes[ub].origin[2]);
				}
			}
			if (!got)
				Com_Printf("%s INFO: %s: up (%.0f %.0f %.0f)->(%.0f %.0f %.0f): no jump link between their nodes\n", __func__, level.mapname, t0[0], t0[1], t0[2], l[0], l[1], l[2]);
			added += got;
			continue;
		}
		const char *why = "no floor at the take-off";
		qboolean ok = false;
		int a = INVALID, b = INVALID;
		vec3_t t, land;
		for (float back = 0; back <= 96.f && !ok; back += 16.f)
		{
			vec3_t p, lo;
			VectorMA(t0, -back, ld, p);
			p[2] = t0[2] + 8.f;
			VectorSet(lo, p[0], p[1], p[2] - 72.f);
			trace_t ft = gi.trace(p, tv(-16, -16, -24), tv(16, 16, 32), lo, NULL, MASK_PLAYERSOLID & ~CONTENTS_MONSTER);
			if (ft.startsolid || ft.fraction >= 1.f || ft.plane.normal[2] < 0.7f)
				continue;
			VectorCopy(ft.endpos, t);
			if (!ej_sim(t, yaw, land))
			{
				why = ej_sim_why;
				continue;
			}
			if (fabsf(land[2] - l[2]) > 40.f || VectorDistanceXY(land, l) > 128.f)
			{
				why = "the sim lands elsewhere";
				continue;
			}
			a = ej_node_near(t, 96.f, 32.f);
			b = ej_node_near(land, 64.f, 32.f);
			if (a == INVALID || b == INVALID || a == b)
			{
				why = a == INVALID ? "no take-off node" : "no landing node";
				continue;
			}
			ok = true;
		}
		if (!ok)
		{
			Com_Printf("%s INFO: %s: %s (%.0f %.0f %.0f)->(%.0f %.0f %.0f): %s\n", __func__, level.mapname, kind, t0[0], t0[1], t0[2], l[0], l[1], l[2], why);
			continue;
		}
		qboolean had = false;
		for (int k = 0; k < nodes[a].num_links; k++)
			if (nodes[a].links[k].targetNode == b)
			{
				had = true;
				nodes[a].links[k].targetNodeType = NODE_JUMP;
			}
		if (!had && !BOTLIB_AddNodeLink(a, b, NODE_JUMP, true))
			continue;
		ej_link_t *e = &ej_links[ej_num++];
		e->from = a;
		e->to = b;
		VectorCopy(t, e->takeoff);
		Q_strlcpy(e->kind, kind, sizeof(e->kind));
		added++;
		Com_Printf("%s INFO: %s: %s link %d->%d%s from (%.0f %.0f %.0f) to (%.0f %.0f %.0f), sim lands (%.0f %.0f %.0f), %.0f u from people's\n", __func__, level.mapname, kind, a, b,
			had ? " (made a jump link)" : "", t[0], t[1], t[2], nodes[b].origin[0], nodes[b].origin[1], nodes[b].origin[2], land[0], land[1], land[2], VectorDistanceXY(land, l));
	}
	fclose(f);
	if (added)
		BOTLIB_NAV_GraphChanged();
	Com_Printf("%s INFO: %s: %d lines, %d jump links\n", __func__, level.mapname, lines, added);
}

// -1: not a data link; 0: no jump this frame; 1: jump now
static int ej_link(edict_t *self, int from, int to)
{
	const ej_link_t *e = ej_find(from, to);
	if (!e || !strcmp(e->kind, "up"))
		return -1;
	int ei = (int)(self - g_edicts);
	hop_t *h = &hop_st[ei];
	if (h->from != from || h->to != to || level.framenum - h->last > HZ)
	{
		h->from = from;
		h->to = to;
		h->t0 = level.framenum;
		h->fails = 0;
	}
	h->last = level.framenum;
	const float *tg = nodes[to].origin;
	vec3_t ld = { tg[0] - e->takeoff[0], tg[1] - e->takeoff[1], 0 };
	VectorNormalize(ld);
	vec3_t rel = { self->s.origin[0] - e->takeoff[0], self->s.origin[1] - e->takeoff[1], 0 };
	float along = DotProduct(rel, ld);
	// behind the take-off: run onto the line through it
	vec3_t aim;
	if (along < -32.f)
		VectorMA(e->takeoff, 16.f, ld, aim);
	else
		VectorCopy(tg, aim);
	vec3_t d = { aim[0] - self->s.origin[0], aim[1] - self->s.origin[1], 0 };
	if (VectorNormalize(d) < 0.1f)
		VectorCopy(ld, d);
	VectorCopy(d, self->bot.bi.dir);
	self->bot.bi.speed = SPEED_RUN;
	if (self->s.origin[2] < e->takeoff[2] - 32.f)
		return 0;	// already below the take-off (came down another way): walk on to the landing
	if (self->client->leg_damage)
	{
		BOTLIB_LinkBlock(self, 15, "EDGE LEGS");
		return 0;
	}
	if (along >= -96.f)
	{
		vec3_t td = { tg[0] - self->s.origin[0], tg[1] - self->s.origin[1], 0 };
		VectorNormalize(td);
		float yaw = RAD2DEG(atan2f(td[1], td[0]));
		static const hop_variant_t ev[] = { { 0, 0, 0 }, { 5, 0, 0 }, { -5, 0, 0 }, { 0, 1, 0 } };
		for (int i = 0; i < (int)(sizeof(ev) / sizeof(ev[0])); i++)
		{
			if (!hop_lands(self, &ev[i], yaw, tg, EJ_LAND_Z, EJ_LAND_XY))
				continue;
			float r = DEG2RAD(yaw + ev[i].yaw_off);
			VectorSet(h->air_dir, cosf(r), sinf(r), 0);
			VectorCopy(h->air_dir, self->bot.bi.dir);
			h->air_t0 = level.framenum;
			h->air_mode = ev[i].air;
			h->air_dj = 0;
			h->air_to = to;
			h->air_from = from;
			VectorCopy(self->s.origin, h->air_org);
			h->air_z = self->s.origin[2];
			ej_stat_jumps++;
			if (BOTLIB_PredictLog(self))
				gi.dprintf("%s %s: edge jump %d->%d variant %d at %.0f u along, speed %.0f\n", __func__, self->client->pers.netname, from, to, i, along,
					VectorLength(tv(self->velocity[0], self->velocity[1], 0)));
			return 1;
		}
	}
	// no landing yet: do not run off the edge without the jump
	usercmd_t wc;
	bot_predict_t wp;
	BOTLIB_PredictCmd(self, &wc, RAD2DEG(atan2f(d[1], d[0])), SPEED_RUN, 0, 0);
	BOTLIB_PredictSeq(self, &wc, 1, 1, BP_IGNORE_PLAYERS, 0, &wp);
	qboolean off = !wp.ground && wp.origin[2] < self->s.origin[2] - 4.f;
	if (off || along > 96.f || level.framenum - h->t0 > (int)(EJ_GIVEUP * HZ))
	{
		ej_stat_stop++;
		self->bot.bi.speed = 0;
		if (bot_debug->value)
			gi.dprintf("%s %s: edge jump %d->%d finds no landing (%s) at %.0f %.0f %.0f, %.0f u along\n", __func__, self->client->pers.netname, from, to,
				off ? "edge" : along > 96.f ? "past the take-off" : "timeout", self->s.origin[0], self->s.origin[1], self->s.origin[2], along);
		BOTLIB_LinkBlock(self, 15, "EDGE NO LANDING");
	}
	return 0;
}

void BOTLIB_PredictJumpReset(edict_t *self)
{
	memset(jump_cache, 0, sizeof(jump_cache));
	int ei = (int)(self - g_edicts);
	runup_since[ei] = 0;
	air_duck_link[ei] = air_dj_link[ei] = 0;
	memset(&hop_st[ei], 0, sizeof(hop_st[ei]));
	rp_run[ei].phase = RP_OFF;
}

// ---------------------------------------------------------------------------
// bot_hand 256: a jump up that does not land from where the bot is. Most such links land from their node or from a
// spot beside it, but bots run on to the wall and jump there blind. They get one jump on the run; then they go back to
// the take-off that lands, once, and jump as forecast, or leave the link alone for JU_AVOID and take another way.
// ---------------------------------------------------------------------------
#define JU_RISE		20.f
#define JU_LOW		18.f
#define JU_SLOW		200.f	// a jump up from under this speed flies the forecast's commands
#define JU_AVOID	45
#define JU_MAX		4096
#define JU_SPOTS	169	// 6 rings
#define JU_ALONE	40	// ms a frame while no person is in the game
#define JU_SLICE	8	// ms a frame; the last spot goes over it, by under 2 ms on the live server
enum { JU_OFF, JU_BACK, JU_GO };
static struct { int from, to; vec3_t at; } ju_spot[JU_MAX];
static int ju_num;
static char ju_map[MAX_QPATH];
static struct { int from, link, spot, links, frame, slices; qboolean done; clock_t sum, max; } ju_at;	// how far the table is
typedef struct
{
	int from, to, last, phase, t0, fails, still, n, variant, want;
	float z, yaw;
	qboolean used;
	vec3_t at;
	int hard_from[2], hard_to[2], hard_until[2], drops[2], drops_until[2];
	qboolean afterend;	// bot_afterend carried this link's jump out after a round's end
} ju_t;
static ju_t ju_s[MAX_EDICTS];
SEAT_STATE(ju_s, 0)
static int ju_stat[6];	// back, go, up, blocked, goal dropped, too low

static qboolean ju_floor(const vec3_t at, float up, vec3_t out)
{
	vec3_t a = { at[0], at[1], at[2] + up }, b = { at[0], at[1], at[2] - 48.f };
	const trace_t t = gi.trace(a, tv(-16, -16, -24), tv(16, 16, 32), b, NULL, MASK_PLAYERSOLID & ~CONTENTS_MONSTER);
	if (t.startsolid || t.fraction >= 1.f || t.plane.normal[2] < 0.7f)
		return false;
	VectorCopy(t.endpos, out);
	out[2] += 0.125f;
	return true;
}

// The first variant that lands from a stand, -1 = none
static int ju_from(const vec3_t at, const vec3_t target)
{
	for (int i = 0; i < NUM_JUMP_VARIANTS; i++)
		if (jump_lands_from(at, i, target, NULL, 0.f, JU_LOW))
			return i;
	return -1;
}

// The spots round a node, nearest ring first: 0 = the node's own floor, then 8 * r spots r steps out
static qboolean ju_try(const vec3_t base, const vec3_t target, int n, vec3_t at)
{
	int r = 1;
	if (!n)
	{
		VectorCopy(base, at);
		return ju_from(at, target) >= 0;
	}
	for (n--; n >= 8 * r; r++)
		n -= 8 * r;
	const int side = n / (2 * r), o = n % (2 * r) - r, x = side == 0 ? o : side == 1 ? r : side == 2 ? -o : -r, y = side == 0 ? -r : side == 1 ? o : side == 2 ? r : -o;
	const vec3_t p = { base[0] + x * 16.f, base[1] + y * 16.f, base[2] };
	return ju_floor(p, 18.f, at) && fabsf(at[2] - base[2]) <= 24.f && BOTLIB_WalkableTo(base, at) && ju_from(at, target) >= 0;
}

static void ju_slice(clock_t t0)
{
	const clock_t t = clock() - t0;
	ju_at.sum += t;
	if (t > ju_at.max)
		ju_at.max = t;
}

// Once a map: the nearest take-off to the node that lands from a stand. It takes up to 2 s on the live server, so it goes
// on from where it stopped until ms have passed, 0 = to the end
static void ju_table(int ms)
{
	if (!numnodes || (ju_at.done && !strcmp(ju_map, level.mapname)))
		return;
	if (strcmp(ju_map, level.mapname) || level.framenum < ju_at.frame)
	{
		Q_strlcpy(ju_map, level.mapname, sizeof(ju_map));
		memset(&ju_at, 0, sizeof(ju_at));
		ju_num = 0;
	}
	const clock_t t0 = clock(), end = t0 + (clock_t)ms * CLOCKS_PER_SEC / 1000;
	ju_at.frame = level.framenum;
	ju_at.slices++;
	for (; ju_at.from < numnodes; ju_at.from++, ju_at.link = 0)
		for (; nodes[ju_at.from].inuse && ju_at.link < nodes[ju_at.from].num_links && ju_num < JU_MAX; ju_at.link++, ju_at.spot = 0)
		{
			const int f = ju_at.from, t = nodes[f].links[ju_at.link].targetNode;
			vec3_t base, at;
			if (nodes[f].links[ju_at.link].targetNodeType != NODE_JUMP || t < 0 || t >= numnodes || nodes[t].origin[2] - nodes[f].origin[2] <= JU_RISE)
				continue;
			if (!ju_at.spot)
				ju_at.links++;
			if (!ju_floor(nodes[f].origin, 8.f, base))
				continue;
			qboolean ok = false;
			while (!ok && ju_at.spot < JU_SPOTS)
			{
				ok = ju_try(base, nodes[t].origin, ju_at.spot++, at);
				if (!ok && ju_at.spot < JU_SPOTS && ms && clock() >= end)
				{
					ju_slice(t0);
					return;
				}
			}
			if (ok)
			{
				ju_spot[ju_num].from = f;
				ju_spot[ju_num].to = t;
				VectorCopy(at, ju_spot[ju_num].at);
				ju_num++;
			}
			if (ms && clock() >= end)
			{
				ju_at.link++;
				ju_at.spot = 0;
				ju_slice(t0);
				return;
			}
		}
	ju_slice(t0);
	ju_at.done = true;
	Com_Printf("%s INFO: %s: %d of %d jumps up have a take-off that lands, %u ms in %d frames, longest %u ms\n", __func__, level.mapname, ju_num, ju_at.links,
		(unsigned)(ju_at.sum * 1000 / CLOCKS_PER_SEC), ju_at.slices, (unsigned)(ju_at.max * 1000 / CLOCKS_PER_SEC));
}

static qboolean ju_playing(void)
{
	return !teamplay->value || lights_camera_action || team_round_going;
}

static qboolean ju_person(void)
{
	for (int i = 1; i <= game.maxclients; i++)
	{
		const edict_t *e = &g_edicts[i];
		if (e->inuse && e->client && e->client->pers.connected && !e->client->pers.mvdspec && !e->is_bot)
			return true;
	}
	return false;
}

// Every frame, before the bots think: the table grows while nobody plays, what is left when the lights begin comes at once
void BOTLIB_JumpUpFrame(void)
{
	if ((ju_at.done && !strcmp(ju_map, level.mapname)) || !BOTLIB_HandJumpUp(NULL))
		return;
	if (!ju_playing())
	{
		ju_table(ju_person() ? JU_SLICE : JU_ALONE);
		return;
	}
	for (int i = 1; i <= game.maxclients; i++)
		if (g_edicts[i].inuse && g_edicts[i].is_bot)
		{
			ju_table(0);
			return;
		}
}

void BOTLIB_JumpUpReset(edict_t *self)
{
	memset(&ju_s[self - g_edicts], 0, sizeof(ju_s[0]));
	if (ju_playing() && BOTLIB_HandJumpUp(NULL))
		ju_table(0);
}

qboolean BOTLIB_JumpUpActive(const edict_t *self)
{
	return ju_s[self - g_edicts].phase != JU_OFF;
}

qboolean BOTLIB_JumpUpAvoided(const edict_t *ent, int from, int to)
{
	const ju_t *u = &ju_s[ent - g_edicts];
	for (int i = 0; i < 2; i++)
		if (u->hard_until[i] > level.framenum && u->hard_from[i] == from && u->hard_to[i] == to)
			return true;
	return BOTLIB_AfterEndAvoided(ent, from, to, true);
}

static void ju_block(edict_t *self, ju_t *u, const char *why)
{
	bot_t *b = &self->bot;
	u->phase = JU_OFF;
	if (b->current_node != u->from || b->next_node != u->to)
		return;
	const qboolean ae = u->afterend && BOTLIB_AfterEnd(4);	// the switch's doing: nothing of it in the lists the next round reads
	ju_stat[3]++;
	if (ae)
		BOTLIB_AfterEndBlock(self, JU_AVOID, why, true);
	else
	{
		const int k = u->hard_until[0] > u->hard_until[1];
		u->hard_from[k] = u->from;
		u->hard_to[k] = u->to;
		u->hard_until[k] = level.framenum + JU_AVOID * HZ;
		BOTLIB_LinkBlock(self, JU_AVOID, why);
	}
	if (b->current_node != u->from || b->next_node != u->to)
		return;
	// the way still begins here: another goal. Twice, or a pit with this one way out would hold the bot
	if (u->drops_until[ae] < level.framenum)
		u->drops[ae] = 0;
	u->drops_until[ae] = level.framenum + JU_AVOID * HZ;
	if (++u->drops[ae] > 2)
		return;
	ju_stat[4]++;
	b->goal_node = INVALID;
	b->next_node = INVALID;
	b->node_list_count = 0;
	b->state = BOT_MOVE_STATE_NAV;
}

// The bot is beside or under the place the jump starts from: the plan is wrong, not the link
static void ju_low(edict_t *self, ju_t *u)
{
	bot_t *b = &self->bot;
	ju_stat[5]++;
	if (bot_debug->value)
		gi.dprintf("%s JUMP UP LOW link %d -> %d at [%.0f %.0f %.0f]\n", self->client->pers.netname, u->from, u->to, self->s.origin[0], self->s.origin[1], self->s.origin[2]);
	b->goal_node = b->current_node = b->next_node = INVALID;
	b->node_list_count = 0;
	b->node_travel_time = 0;
	b->state = BOT_MOVE_STATE_NAV;
	u->from = u->to = INVALID;
}

// Running straight to the take-off ends there, on the floor
static qboolean ju_way(edict_t *self, const vec3_t at)
{
	const float d = hypotf(at[0] - self->s.origin[0], at[1] - self->s.origin[1]);
	usercmd_t c;
	bot_predict_t p;
	if (d < 24.f)
		return true;
	BOTLIB_PredictCmd(self, &c, RAD2DEG(atan2f(at[1] - self->s.origin[1], at[0] - self->s.origin[0])), SPEED_RUN, 0, 0);
	BOTLIB_PredictSeq(self, &c, 1, (int)(d * HZ / 300.f) + 1, BP_IGNORE_PLAYERS, 0, &p);
	return p.ground && !p.hazard && !p.water && p.fall_damage <= 0 && fabsf(p.origin[2] - at[2]) <= 24.f && hypotf(at[0] - p.origin[0], at[1] - p.origin[1]) < 40.f;
}

static int ju_search(edict_t *self, float yaw, vec3_t target)
{
	for (int i = 0; i < NUM_JUMP_VARIANTS; i++)
		if (jump_lands(self, i, yaw, target, JU_LOW))
			return i;
	return -1;
}

// -1: as without the bit; 0: no jump now; 1: the one jump on the run
static int ju_link(edict_t *self, int from, int to)
{
	ju_t *u = &ju_s[self - g_edicts];
	if (u->phase == JU_GO && !self->groundentity)
		return 0;	// the route may be a link on by now, the jump is not over
	if (!BOTLIB_HandJumpUp(self) || nodes[to].origin[2] - nodes[from].origin[2] <= JU_RISE || self->bot.see_enemies || self->client->leg_damage || BOTLIB_JumpUpAvoided(self, from, to))
	{
		u->phase = JU_OFF;
		return -1;
	}
	const float z = self->s.origin[2], speed = hypotf(self->velocity[0], self->velocity[1]);
	if (u->from != from || u->to != to || level.framenum - u->last > 2 * HZ || level.framenum < u->last)
	{
		u->from = from;
		u->to = to;
		u->phase = JU_OFF;
		u->fails = u->still = 0;
		u->used = u->afterend = false;
		u->z = z;
	}
	else if (level.framenum - u->last > 2)	// down again after a jump
	{
		u->fails = z > u->z + 8.f ? 0 : u->fails + 1;
		u->z = fmaxf(u->z, z);
	}
	u->last = level.framenum;
	if (u->phase)
		return 0;
	u->still = speed < 60.f ? u->still + 1 : 0;
	vec3_t target;
	VectorCopy(nodes[to].origin, target);
	const float dxy = VectorDistanceXY(self->s.origin, target);
	const int k = dxy > PRED_JUMP_MAXDIST ? -1 : ju_search(self, RAD2DEG(atan2f(target[1] - self->s.origin[1], target[0] - self->s.origin[0])), target);
	if (u->fails < 2 && u->still < 5 && k >= 0)
	{
		if (speed < JU_SLOW && self->groundentity && !jump_variants[k].runup)
		{
			// slow, the way in the air decides where it lands: fly the forecast's commands
			u->yaw = RAD2DEG(atan2f(target[1] - self->s.origin[1], target[0] - self->s.origin[0])) + jump_variants[k].yaw_off;
			u->variant = k;
			u->phase = JU_GO;
			u->n = 0;
			ju_stat[1]++;
			return 0;
		}
		jump_cache_t *c = BOTLIB_PredictJumpCache(from, to);
		c->variant = k;
		c->frame = level.framenum ? level.framenum : 1;
		return -1;
	}
	if (!u->fails && u->still < 3)
	{
		if (speed < 60.f || dxy > PRED_JUMP_MAXDIST)
			return 0;
		if (!BOTLIB_MoveTune() || !pred_gap_deadly(self, target))
			return 1;
		BOTLIB_LinkBlock(self, 45, "NO SAFE JUMP");
		return 0;
	}
	if (!u->used)
		for (int i = 0; i < ju_num; i++)
			if (ju_spot[i].from == from && ju_spot[i].to == to)
			{
				u->used = true;
				if (z < ju_spot[i].at[2] - JU_LOW)
				{
					ju_low(self, u);
					return 0;
				}
				if (!ju_way(self, ju_spot[i].at))
					break;
				VectorCopy(ju_spot[i].at, u->at);
				u->phase = JU_BACK;
				u->t0 = level.framenum;
				ju_stat[0]++;
				return 0;
			}
	ju_block(self, u, "JUMP UP");
	return 0;
}

// The last word on the command while the bot goes back and jumps
qboolean BOTLIB_JumpUpCmd(edict_t *self, usercmd_t *ucmd)
{
	ju_t *u = &ju_s[self - g_edicts];
	if (BOTLIB_AfterEnd(4) && (u->phase || u->want == level.framenum))
		u->afterend = true;
	if (u->want == level.framenum && !u->phase && ucmd->upmove < 0 && self->groundentity && !BOTLIB_GuardActed(self))
	{
		// a jump that lands was turned into a crouch beside the wall
		const trace_t t = gi.trace(self->s.origin, self->mins, tv(16, 16, 32), self->s.origin, self, MASK_PLAYERSOLID);
		if (!t.startsolid)
		{
			ucmd->upmove = SPEED_RUN;
			self->velocity[2] += BOTLIB_SubJumpBoost(), BOTLIB_SubBoostMark(self);
		}
		return false;
	}
	if (!u->phase)
		return false;
	if (!IS_ALIVE(self) || ((self->bot.current_node != u->from || self->bot.next_node != u->to) && (u->phase != JU_GO || self->groundentity)) || self->bot.see_enemies || self->waterlevel || self->bot.touching_ladder ||
		self->client->leg_damage || (u->phase == JU_BACK && level.framenum - u->last > 2))
	{
		if (u->phase == JU_GO && self->bot.current_node == u->to)
			ju_stat[2]++;
		u->phase = JU_OFF;
		return false;
	}
	const float *target = nodes[u->to].origin;
	if (u->phase == JU_BACK)
	{
		vec3_t d = { u->at[0] - self->s.origin[0], u->at[1] - self->s.origin[1], 0 }, v = { self->velocity[0], self->velocity[1], 0 }, a;
		const float dist = VectorNormalize(d), sp = VectorNormalize(v);
		if (level.framenum - u->t0 > (int)(1.5f * HZ))
		{
			ju_block(self, u, "JUMP UP BACK");
			return false;
		}
		if (dist > 8.f || sp > 40.f || !self->groundentity)
		{
			const float rest = fmaxf(0.f, sp - 6.f * fmaxf(sp, 100.f) * ucmd->msec * 0.001f);
			VectorScale(d, fminf(dist * 8.f, 250.f), a);
			VectorMA(a, -rest, v, a);
			const float len = VectorNormalize(a);
			*ucmd = BOTLIB_HandMove(self, ucmd, a, fminf(len, 300.f));
			ucmd->upmove = 0;
			return true;
		}
		u->yaw = RAD2DEG(atan2f(target[1] - self->s.origin[1], target[0] - self->s.origin[0]));
		u->variant = ju_from(self->s.origin, target);
		if (u->variant < 0)
		{
			ju_block(self, u, "JUMP UP NO LANDING");
			return false;
		}
		u->yaw += jump_variants[u->variant].yaw_off;
		u->phase = JU_GO;
		u->n = 0;
		ju_stat[1]++;
	}
	const jump_variant_t *v = &jump_variants[u->variant];
	if (u->n == v->runup + 1 && self->groundentity)
	{
		u->phase = JU_OFF;	// a guard took the jump out: from here it is another one
		return false;
	}
	if (u->n > v->runup + 1 && self->groundentity && (!v->dj || self->s.origin[2] >= target[2] - JU_LOW || u->n > (int)(1.8f * HZ)))
	{
		if (self->s.origin[2] >= target[2] - JU_LOW)
		{
			ju_stat[2]++;
			u->phase = JU_OFF;
		}
		else
			ju_block(self, u, "JUMP UP MISS");
		return false;
	}
	if (u->n > 2 * HZ)
	{
		u->phase = JU_OFF;
		return false;
	}
	// the commands of the forecast
	const float r = DEG2RAD(u->yaw);
	*ucmd = BOTLIB_HandMove(self, ucmd, tv(cosf(r), sinf(r), 0), SPEED_RUN);
	ucmd->upmove = (v->dj ? u->n == v->runup || u->n >= v->runup + v->dj : u->n >= v->runup) ? SPEED_RUN : 0;
	if (v->duck && u->n > v->runup && !self->groundentity && self->velocity[2] <= 0)
		ucmd->upmove = -SPEED_RUN;
	if (u->n == 0 && !v->runup)
		self->velocity[2] += BOTLIB_SubJumpBoost(), BOTLIB_SubBoostMark(self);
	u->n++;
	return true;
}

void BOTLIB_JumpUpStats(void)
{
	Com_Printf("JUMPUP back %d go %d up %d blocked %d goals dropped %d low %d\n", ju_stat[0], ju_stat[1], ju_stat[2], ju_stat[3], ju_stat[4], ju_stat[5]);
}

// Returns true when ACTION_JUMP should be set now; may rotate bi.dir.
qboolean BOTLIB_PredictJumpLink(edict_t *self, int from, int to)
{
	if (!self->client || from == INVALID || to == INVALID || self->waterlevel > 1)
		return true;
	vec3_t target;
	VectorCopy(nodes[to].origin, target);
	qboolean uplink = BOTLIB_UplinkIs(from, to);
	int ei = (int)(self - g_edicts);
	if (uplink && ((int)gi.cvar("bot_dclimb", "0", 0)->value & 2))
		gi.dprintf("CLIMBPJ %d %d->%d at %.0f %.0f %.0f replay %d\n", level.framenum, from, to, self->s.origin[0], self->s.origin[1], self->s.origin[2], rp_find(from, to) != NULL);
	// Double jump on an up-link: the first landing (on the crate or lip) comes through
	// here on the ground, not through BOTLIB_PredictJumpAir, so re-jump now
	if (uplink && air_dj_link[ei] == to + 1 && level.framenum - air_dj_t0[ei] >= air_dj_from[ei] && level.framenum - air_dj_t0[ei] <= 2 * HZ)
	{
		air_dj_link[ei] = 0;
		return true;
	}
	if (uplink && rp_begin(self, from, to))
		return false;
	if ((int)bot_hop->value & 2)
	{
		int er = ej_link(self, from, to);
		if (er >= 0)
			return er == 1;
	}
	// bit 1: every hop link; bit 2 alone: only the hops the drill proved (the data file's "up" lines)
	if ((((int)bot_hop->value & 1) || (((int)bot_hop->value & 2) && ej_find(from, to))) && !(uplink && rp_find(from, to)))
	{
		int hr = hop_link(self, from, to);
		if (hr >= 0)
			return hr == 1;
	}
	const int ju = uplink ? -1 : ju_link(self, from, to);
	if (ju >= 0)
		return ju == 1;
	vec3_t takeoff;
	int to_variant = -1;
	qboolean has_to = uplink && BOTLIB_UplinkTakeoff(from, to, takeoff, &to_variant);
	if (!has_to)
		VectorCopy(nodes[from].origin, takeoff);
	if (!has_to && VectorDistanceXY(self->s.origin, target) > (uplink ? PRED_JUMP_MAXDIST + 48.f : PRED_JUMP_MAXDIST))
		return !uplink;

	vec3_t d = { self->bot.bi.dir[0], self->bot.bi.dir[1], 0 };
	qboolean at_takeoff = false;
	if (uplink)
	{
		// Up-links were checked from the take-off point (the human one, else the base
		// node): run onto it first, then face the top
		vec3_t bf = { takeoff[0] - self->s.origin[0], takeoff[1] - self->s.origin[1], 0 };
		vec3_t ft = { target[0] - takeoff[0], target[1] - takeoff[1], 0 };
		at_takeoff = VectorLength(bf) <= 32.f || (VectorLength(bf) <= 64.f && DotProduct(bf, ft) <= 0);
		if (VectorLength(bf) > 24.f && DotProduct(bf, ft) > 0)
		{
			VectorNormalize(bf);
			self->bot.bi.dir[0] = bf[0];
			self->bot.bi.dir[1] = bf[1];
			return false;
		}
		d[0] = target[0] - self->s.origin[0];
		d[1] = target[1] - self->s.origin[1];
	}
	if (VectorNormalize(d) < 0.1f)
		return true;
	float base_yaw = RAD2DEG(atan2f(d[1], d[0]));
	if (uplink)
	{
		self->bot.bi.dir[0] = d[0];
		self->bot.bi.dir[1] = d[1];
	}

	jump_cache_t *c = BOTLIB_PredictJumpCache(from, to);
	int chosen = -1;
	if (c->variant >= 0 && !(uplink && jump_variants[c->variant].runup) && BOTLIB_PredictJumpLands(self, c->variant, base_yaw, target))
		chosen = c->variant;
	else if (c->variant == -1 && level.framenum < c->frame + (uplink ? 1 : 10 * HZ))
	{
		if (uplink && !(has_to && at_takeoff && to_variant >= 0))
			return false; // no blind jump into the wall: keep running in and search again
		if (uplink)
			chosen = to_variant;
		else
		{
			// nothing worked recently; do not search every frame
			if (BOTLIB_MoveTune() && pred_gap_deadly(self, target))
			{
				BOTLIB_LinkBlock(self, 45, "NO SAFE JUMP");
				return false;
			}
			return true;
		}
	}
	else
	{
		for (int i = 0; i < NUM_JUMP_VARIANTS; i++)
		{
			// a runup variant here only waits for speed, so its jump comes early;
			// up-links search every frame instead and jump when a standing one lands
			if (uplink && jump_variants[i].runup)
				continue;
			if (BOTLIB_PredictJumpLands(self, i, base_yaw, target))
			{
				chosen = i;
				break;
			}
		}
		pred_stat_jump++;
		c->frame = level.framenum ? level.framenum : 1;
		c->variant = chosen;
		if (chosen == 0)
			pred_stat_jump_ok++;
		else if (chosen > 0)
		{
			pred_stat_jump_rescue++;
			if (jump_variants[chosen].dj)
				pred_stat_dj++;
			if (BOTLIB_PredictLog(self))
				gi.dprintf("%s %s: predict rescues jump %d->%d with variant %d (yaw %+.0f, runup %d, duck %d, double jump at frame %d)\n", __func__,
					self->client->pers.netname, from, to, chosen, jump_variants[chosen].yaw_off, jump_variants[chosen].runup, jump_variants[chosen].duck, jump_variants[chosen].dj);
		}
		else
		{
			pred_stat_jump_rej++;
			if (BOTLIB_PredictLog(self))
				gi.dprintf("%s %s: predict finds no landing for jump %d->%d, using default\n", __func__, self->client->pers.netname, from, to);
		}
	}
	if (chosen < 0 && has_to && at_takeoff && to_variant >= 0)
		chosen = to_variant; // the variant simulated from this spot at load time; no stall at the wall
	if (chosen < 0)
	{
		if (uplink)
			return false;
		if (BOTLIB_MoveTune() && pred_gap_deadly(self, target))
		{
			BOTLIB_LinkBlock(self, 45, "NO SAFE JUMP");
			return false;
		}
		return true;
	}

	const jump_variant_t *v = &jump_variants[chosen];
	if (v->yaw_off != 0)
	{
		float r = DEG2RAD(base_yaw + v->yaw_off);
		self->bot.bi.dir[0] = cosf(r);
		self->bot.bi.dir[1] = sinf(r);
	}
	air_duck_link[ei] = v->duck ? to + 1 : 0;
	air_dj_link[ei] = v->dj ? to + 1 : 0;
	if (v->dj)
	{
		air_dj_from[ei] = v->dj;
		air_dj_t0[ei] = level.framenum;
	}
	if (v->runup)
	{
		if (!runup_since[ei])
			runup_since[ei] = level.framenum;
		if (sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]) < 240.0f && level.framenum < runup_since[ei] + HZ / 2)
			return false;
	}
	runup_since[ei] = 0;
	if (!uplink && ju_s[ei].last == level.framenum)
		ju_s[ei].want = level.framenum;
	return true;
}

// Crouch-jump variant: duck once past the apex
void BOTLIB_PredictJumpAir(edict_t *self, int to)
{
	int ei = (int)(self - g_edicts);
	if (BOTLIB_UplinkReplayActive(self))
		return;
	if (air_duck_link[ei] == to + 1 && self->velocity[2] <= 0)
		self->bot.bi.actionflags |= ACTION_CROUCH;
	if (air_dj_link[ei] == to + 1 && level.framenum - air_dj_t0[ei] >= air_dj_from[ei])
		self->bot.bi.actionflags |= ACTION_JUMP;
}

// ---------------------------------------------------------------------------
// String pulling. The path graph is a chain of nodes; walking node to node
// squares off every corner and costs speed. Along plain-move links the
// next-node pointer jumps to the farthest node the player box can walk to
// directly (hull trace, floor under every step, no water, a predicted 0.4 s
// of Pmove without drop, damage or stall). Link types other than plain
// walking (jumps, ladders, water, platforms, drops) are never skipped.
// ---------------------------------------------------------------------------
#define SP_MAX_NODES	8
#define SP_MAX_LEN		700.0f
#define SP_SAMPLE		40.0f
#define SP_CHECK_FRAMES	2

static float sp_dxy(const vec3_t a, const vec3_t b)
{
	return hypotf(a[0] - b[0], a[1] - b[1]);
}

static qboolean sp_plain_link(int a, int b)
{
	for (int i = 0; i < nodes[a].num_links; i++)
		if (nodes[a].links[i].targetNode == b)
			return nodes[a].links[i].targetNodeType == NODE_MOVE;
	return false;
}

static qboolean sp_walkable_ground(edict_t *self, const vec3_t o, const vec3_t to);

// bot_subcmd 256: the link between a and b is a step
qboolean BOTLIB_StepLink(int a, int b)
{
	if (a < 0 || a >= numnodes || b < 0 || b >= numnodes)
		return false;
	for (int i = 0; i < nodes[a].num_links; i++)
		if (nodes[a].links[i].targetNode == b)
			return nodes[a].links[i].targetNodeType == NODE_STEP;
	return false;
}

// bot_subcmd 128: the link between a and b is a plain move (no jump, ladder or drop)
qboolean BOTLIB_PlainLink(int a, int b)
{
	return a >= 0 && a < numnodes && b >= 0 && b < numnodes && sp_plain_link(a, b);
}

static qboolean sp_walkable(edict_t *self, const vec3_t o, const vec3_t to)
{
	const vec3_t mins = { -18, -18, -24 }, maxs = { 18, 18, 32 };
	trace_t tr = gi.trace(o, mins, maxs, to, self, MASK_PLAYERSOLID);
	if (tr.fraction < 1.0f || tr.startsolid)
	{
		sp_dbg[0]++;
		return false;
	}
	return sp_walkable_ground(self, o, to);
}

// Floor all along the way, no drop and no water
static qboolean sp_walkable_ground(edict_t *self, const vec3_t o, const vec3_t to)
{
	trace_t tr;
	float dist = sp_dxy(o, to);
	for (float d = SP_SAMPLE; d < dist; d += SP_SAMPLE)
	{
		float f = d / dist;
		vec3_t p, down;
		for (int i = 0; i < 3; i++)
			p[i] = o[i] + (to[i] - o[i]) * f;
		VectorCopy(p, down);
		down[2] -= 64.0f;
		tr = gi.trace(p, self->mins, self->maxs, down, self, MASK_PLAYERSOLID | MASK_WATER);
		if (tr.startsolid)
			continue;
		if (tr.fraction == 1.0f || p[2] - tr.endpos[2] > 40.0f || (tr.contents & MASK_WATER))
		{
			sp_dbg[tr.fraction == 1.0f ? 1 : 2]++;
			return false;
		}
		vec3_t foot;
		VectorCopy(tr.endpos, foot);
		foot[2] -= 23.0f;
		if (gi.pointcontents(foot) & MASK_WATER)
		{
			sp_dbg[3]++;
			return false;
		}
	}
	return true;
}

static int sp_pull_frame[MAX_EDICTS], sp_next_check[MAX_EDICTS];
SEAT_STATE(sp_pull_frame, 0)
SEAT_STATE(sp_next_check, 0)

qboolean BOTLIB_StringPullWalkable(edict_t *self, const vec3_t o, const vec3_t to)	// bot_mvh 1: the string pull's hull and floor test
{
	return sp_walkable(self, o, to);
}

int BOTLIB_StringPullFrame(edict_t *self)
{
	return sp_pull_frame[(int)(self - g_edicts)];
}

void BOTLIB_StringPull(edict_t *self)
{
	if (!bot_pathcut->value || !self->client)
		return;
	bot_t *b = &self->bot;
	int ei = (int)(self - g_edicts);
	if (level.framenum < sp_next_check[ei])
		return;
	if (b->state != BOT_MOVE_STATE_MOVE || !self->groundentity || self->waterlevel > 0 || b->touching_ladder || b->stuck_wander_time > 0 ||
		b->move_wander_time > 0 || b->node_poi_holding || (b->bi.actionflags & ACTION_HOLDPOS) || self->maxs[2] <= CROUCHING_MAXS2 ||
		self->client->leg_damage || BOTLIB_StrafeJumpActive(self))
		return;
	sp_next_check[ei] = level.framenum + SP_CHECK_FRAMES;

	int i = b->node_list_current, n = b->node_list_count;
	if (i < 1 || i + 1 >= n || n > MAX_NODELIST || b->current_node == INVALID || b->next_node == INVALID)
		return;
	if (b->node_list[i] != b->next_node || b->node_list[i - 1] != b->current_node)
		return;

	const float *o = self->s.origin;
	int last = i;
	float len = 0;
	for (int k = i; k < n && k <= i + SP_MAX_NODES; k++)
	{
		int a = b->node_list[k - 1], c = b->node_list[k];
		if (a < 0 || c < 0 || a >= numnodes || c >= numnodes || nodes[c].type != NODE_MOVE || !sp_plain_link(a, c))
			break;
		len += k == i ? sp_dxy(o, nodes[c].origin) : sp_dxy(nodes[a].origin, nodes[c].origin);
		if (len > SP_MAX_LEN || fabsf(nodes[c].origin[2] - o[2]) > 48.0f)
			break;
		last = k;
	}
	if (last <= i)
		return;
	sp_stat_checks++;
	for (int j = last; j > i; j--)
	{
		int c = b->node_list[j];
		vec3_t to;
		VectorCopy(nodes[c].origin, to);
		if (sp_dxy(o, to) < 40.0f || !sp_walkable(self, o, to))
			continue;
		vec3_t dir = { to[0] - o[0], to[1] - o[1], 0 };
		if (!BOTLIB_PredictStrafeSafe(self, dir, 0.4f))
		{
			sp_stat_vetoes++;
			return;
		}
		b->prev_node = j - i >= 2 ? b->node_list[j - 2] : b->current_node;
		b->current_node = b->node_list[j - 1];
		b->next_node = c;
		b->node_list_current = j;
		b->node_travel_time = 0;
		sp_pull_frame[ei] = level.framenum;
		sp_stat_pulls++;
		sp_stat_skipped += j - i;
		return;
	}
}

// ---------------------------------------------------------------------------
// Strafe-jump chains. On a long straight run of plain nodes the bot hops on
// every landing and steers its air wish direction a little off the velocity
// (the angle where Pmove's air accelerate just stops clipping the gain), toward
// whichever side brings the heading back onto the path. Each hop is predicted
// before takeoff; the chain stops when the predicted track leaves the corridor
// or lands badly, when the bot gets engaged, or when the stretch runs out.
// ---------------------------------------------------------------------------
#define SJ_MIN_LEN		360.0f
#define SJ_QUIET_MID	3		// seconds without hearing an enemy before a mid-round chain
#define SJ_QUIET_SEEN	2		// ... and without seeing or shooting at one
#define SJ_MIN_LEN_PRE	220.0f	// during the countdown humans hop on shorter runs too
#define SJ_MAX_LEN		1200.0f
#define SJ_CORRIDOR		88.0f	// the bot within this of the path polyline
#define SJ_LOOKAHEAD	120.0f
#define SJ_MAX_NODES	24
#define SJ_MAX_IDX		64
#define SJ_TURN_NODE	40.0f	// degrees of heading change allowed at one node
#define SJ_TURN_TOTAL	80.0f	// ... and from the first segment to any later one
// bot_hopfree and bot_intent: live play hops like the countdown does; only sight of an enemy holds a chain back
#define sj_free() (bot_hopfree->value || BOTLIB_IntentOn())
#define SJ_INTENT_CORRIDOR	120.0f	// landing, hazard, fall and height vetoes are unchanged: these two only keep a hop near the route and fast
#define SJ_INTENT_KEEP_SPEED	0.75f
#define SJ_INTENT_MIN_LEN	120.0f
#define SJ_INTENT_TURN_NODE	75.0f
#define SJ_INTENT_TURN_TOTAL	150.0f
#define SJ_INTENT_COOLDOWN	0.4f	// the director paces chains by its own credit; this only stops replanning the same bad spot
#define SJ_FREE_MIN_LEN		160.0f
#define SJ_FREE_MAX_LEN		2000.0f
#define SJ_FREE_TURN_NODE	55.0f
#define SJ_FREE_TURN_TOTAL	120.0f
#define SJ_FREE_COOLDOWN	0.8f	// seconds after a chain before the next one
#define SJ_FREE_QUIET		1.5f	// seconds after sight of an enemy or firing (humans: 18% hop again by 3 s, 51% by 10 s)
#define SJ_FREE_CAP			10		// hops in a chain
// bot_model_hopexec: what the model asks for, the bot carries out unless it would fall, drown or hit something. Humans turn 30-40 deg at takeoff
// and hop down slopes and steps, so the route-keeping vetoes give more room; landing, hazard, water and fall damage stay as they are.
#define SJ_EXEC_HEADING		65.0f
#define SJ_EXEC_CORRIDOR	176.0f	// the predicted track; its landing still within SJ_INTENT_CORRIDOR
#define SJ_EXEC_KEEP_SPEED	0.6f
#define SJ_EXEC_DROP		128.0f	// a landing this much lower is fine where the route goes down too
#define SJ_EXEC_COOLDOWN	0.2f
#define SJ_EXEC_RUNOUT		0.3f	// s of running on after a landing that must stay on the floor
#define SJ_EXEC_WAIT		0.25f	// s on the ground a chain may wait for a takeoff the route-keeping vetoes accept; the detector allows 0.3

typedef struct
{
	qboolean active, predicted;
	int goal, nnodes, nodes[SJ_MAX_IDX];
	int npts;
	vec3_t pts[SJ_MAX_NODES + 1];
	float cum[SJ_MAX_NODES + 1];
	vec3_t a, dir, end;
	int hops, max_hops, start_frame, deadline, ground_frames, sumn;
	float start_speed, peak, sum;
	int next_plan, next_try, enemy_frame, sight_frame;
	qboolean pre_action;
	qboolean counted;	// bot_model_hopexec: this landing's takeoff is counted
	int why, stop;		// bot_model_trace: how the last Consider ended (SJW_*), and what ended the last plan (SJP_*)
	float pcap;		// bot_sjx 1: the chain's drawn top speed (0 = none)
	float pldz, plsp, pdev;	// bot_sjx 128: the last takeoff prediction (landing height, landing speed, track deviation)
	float jtop;		// bot_sjx 256: the drawn chain's top speed when it is a joint draw (0 = none)
	qboolean wide;		// bot_sjx 1024: this hop went with its arc outside the corridor (no in-flight corridor end until it lands)
	qboolean softc;		// bot_sjx 2048: this chain drew the soft rules (bits 32, 64, 1024) with its player's probability
	qboolean afb;		// bot_airfb 2 / 32: this chain started on a run leg the director did not ask to hop
} sj_t;

static sj_t sj[MAX_EDICTS];
SEAT_STATE(sj, 0)

// Slot timers and planned polylines belong to the old map and frame clock.
// Keep them between rounds, but start a new level like a fresh server.
void BOTLIB_ResetPathMovement(void)
{
	memset(sp_next_check, 0, sizeof(sp_next_check));
	memset(sp_pull_frame, 0, sizeof(sp_pull_frame));
	memset(sj, 0, sizeof(sj));
}

static qboolean sj_exec(void)
{
	return BOTLIB_ModelDrives() && bot_model_hopexec->value;
}

// bot_sjx 32 (v74ex): the takeoff vetoes as bot_model_hopexec has them, without the rest of that mode: a corner, a slope or a wall in
// the hop's way makes the chain run on and try again (up to the ground-frame limit) instead of ending it; the wider track corridor,
// the drop allowance where the route goes down, and the run-out check; no landing, hazard and fall damage still end it
static qboolean sj_soft(const sj_t *s)
{
	const int bits = BOTLIB_SjxBits();
	return sj_exec() || ((bits & 32) && (!(bits & 2048) || s->softc) && (!(bits & 16384) || level.framenum - s->sight_frame > 2 * HZ));
}

// bot_sjx 64 (v74ex): the stretch's end is not the chain's: airborne past it the bot coasts and the landing decides (an extension of
// the plan from there, with hopexec's heading allowance), and a repath in the air does not end the chain. The route goal is unchanged.
static qboolean sj_runon(const sj_t *s)
{
	const int bits = BOTLIB_SjxBits();
	return sj_exec() || ((bits & 64) && (!(bits & 2048) || s->softc) && (!(bits & 16384) || level.framenum - s->sight_frame > 2 * HZ));
}

// A fast landing runs on for a moment whatever the bot does next: a ledge just past it is a fall (wfall, two bots in one match)
static qboolean sj_runout_ok(edict_t *self, const vec3_t land, const vec3_t vel)
{
	const float sp = sqrtf(vel[0] * vel[0] + vel[1] * vel[1]);
	if (sp < 1.0f)
		return true;
	const float run = fmaxf(64.0f, SJ_EXEC_RUNOUT * sp);
	vec3_t p;
	VectorCopy(land, p);
	for (float d = 32.0f; d <= run; d += 32.0f)
	{
		vec3_t q = { land[0] + vel[0] / sp * d, land[1] + vel[1] / sp * d, p[2] + 18.0f }, down;
		VectorCopy(q, down);
		down[2] -= 18.0f + 48.0f;
		const trace_t tr = gi.trace(q, self->mins, self->maxs, down, self, MASK_PLAYERSOLID | MASK_WATER);
		if (tr.startsolid || tr.allsolid)
			return true;
		if (tr.fraction >= 1.0f || (tr.contents & MASK_WATER))
			return false;
		VectorCopy(tr.endpos, p);
	}
	return true;
}

// A node of the route ahead about where a hop lands
static qboolean sj_route_at(edict_t *self, const vec3_t land)
{
	const bot_t *b = &self->bot;
	const int k0 = b->node_list_current > 0 ? b->node_list_current : 0;
	for (int k = k0; k < b->node_list_count && k < k0 + 16; k++)
	{
		const int n = b->node_list[k];
		if (n >= 0 && n < numnodes && fabsf(nodes[n].origin[2] - land[2]) < 40.0f && sp_dxy(nodes[n].origin, land) < 160.0f)
			return true;
	}
	return false;
}

enum { SJW_NONE, SJW_ACTIVE, SJW_NOT_ASKED, SJW_TIMER, SJW_BODY, SJW_STATE, SJW_NOCMD, SJW_SLOW, SJW_NO_RUN, SJW_OFF_HEADING, SJW_STARTED };

typedef struct
{
	edict_t *self;
	const sj_t *s;
	float maxdev;
} sj_steer_t;

qboolean BOTLIB_StrafeJumpActive(edict_t *self)
{
	return sj[(int)(self - g_edicts)].active;
}

// bot_lm 32 (v70mv): the movement model drew a ground speed on a hop leg: no chain is planned before frame `until`
void BOTLIB_StrafeJumpHold(edict_t *self, int until)
{
	sj_t *s = &sj[(int)(self - g_edicts)];
	if (!s->active && s->next_try < until)
		s->next_try = until;
}

int BOTLIB_StrafeJumpHops(edict_t *self)
{
	const sj_t *s = &sj[(int)(self - g_edicts)];
	return s->active ? s->hops : 0;
}

// bot_model_hop 2: on the model's bots a plan runs over what a hop clears. Steps, drops and small jumps are links a chain lands past, and the landing is predicted either way.
static qboolean sj_terrain(void)
{
	return BOTLIB_ModelDrives() && ((int)bot_model_hop->value & 2);
}

static qboolean sj_link_ok(int a, int b)
{
	if (!sj_terrain())
		return sp_plain_link(a, b);
	for (int i = 0; i < nodes[a].num_links; i++)
		if (nodes[a].links[i].targetNode == b)
		{
			const int t = nodes[a].links[i].targetNodeType;
			return t == NODE_MOVE || t == NODE_STEP || t == NODE_STAND_DROP || t == NODE_JUMP;
		}
	return false;
}

// The feet clear what a step clears: the hull's bottom on a slope or a stair is what stopped these traces, and a hop is in the air there
static qboolean sj_clear(edict_t *self, const vec3_t a, const vec3_t b)
{
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	vec3_t m;
	VectorCopy(mins, m);
	if (sj_terrain())
		m[2] += 18.0f;
	const trace_t tr = gi.trace(a, m, maxs, b, self, MASK_PLAYERSOLID);
	return tr.fraction >= 1.0f && !tr.startsolid;
}

void BOTLIB_StrafeJumpWhy(edict_t *self, int *why, int *stop)
{
	sj_t *s = &sj[(int)(self - g_edicts)];
	*why = s->why;
	*stop = s->stop;
	s->why = SJW_NONE;
}

static float sj_skill01(edict_t *self)
{
	float x = (self->bot.skill.movement + 1.f) * 0.5f;
	return x < 0 ? 0 : (x > 1 ? 1 : x);
}

// Distance along the polyline of the point nearest the bot, and how far off it the bot is
static float sj_project(const sj_t *s, const vec3_t org, float *dev)
{
	float best = 1e30f, along = 0;
	for (int k = 0; k + 1 < s->npts; k++)
	{
		float sx = s->pts[k + 1][0] - s->pts[k][0], sy = s->pts[k + 1][1] - s->pts[k][1];
		float l2 = sx * sx + sy * sy;
		float t = l2 > 0 ? ((org[0] - s->pts[k][0]) * sx + (org[1] - s->pts[k][1]) * sy) / l2 : 0;
		t = t < 0 ? 0 : (t > 1 ? 1 : t);
		float px = s->pts[k][0] + sx * t - org[0], py = s->pts[k][1] + sy * t - org[1];
		float d = sqrtf(px * px + py * py);
		if (d < best)
		{
			best = d;
			along = s->cum[k] + t * (s->cum[k + 1] - s->cum[k]);
		}
	}
	if (dev)
		*dev = best;
	return along;
}

static void sj_point_at(const sj_t *s, float along, float *x, float *y)
{
	float total = s->cum[s->npts - 1];
	if (along > total)
		along = total;
	int k = 0;
	while (k + 2 < s->npts && s->cum[k + 1] < along)
		k++;
	float l = s->cum[k + 1] - s->cum[k];
	float t = l > 0 ? (along - s->cum[k]) / l : 0;
	t = t < 0 ? 0 : (t > 1 ? 1 : t);
	*x = s->pts[k][0] + (s->pts[k + 1][0] - s->pts[k][0]) * t;
	*y = s->pts[k][1] + (s->pts[k + 1][1] - s->pts[k][1]) * t;
}

static float sj_wish_yaw(const sj_t *s, const vec3_t org, const vec3_t vel)
{
	float tx, ty;
	sj_point_at(s, sj_project(s, org, NULL) + SJ_LOOKAHEAD, &tx, &ty);
	float dyaw = RAD2DEG(atan2f(ty - org[1], tx - org[0]));
	float sp = sqrtf(vel[0] * vel[0] + vel[1] * vel[1]);
	if (sp < 150.0f)
		return dyaw;
	float h = RAD2DEG(atan2f(vel[1], vel[0]));
	float err = dyaw - h;
	while (err > 180.0f)
		err -= 360.0f;
	while (err < -180.0f)
		err += 360.0f;
	// Pmove accelerates by maxspeed * frametime along the wish dir until the
	// velocity component along it reaches maxspeed; the best angle leaves exactly one step of headroom
	float step = 300.0f / HZ / ((BOTLIB_SubBits() & 32) ? BOTLIB_SubN() : 1);	// bot_subcmd 32: re-aimed every sub-command
	float th = sp > 300.0f - step ? RAD2DEG(acosf((300.0f - step) / sp)) : 0.f;
	const float top = s->jtop > 480.0f ? s->jtop : 480.0f;	// bot_sjx 256: a drawn chain top above 480 keeps gaining up to it
	float w = sp > top ? fminf(fabsf(err), 70.0f) : fmaxf(th, fminf(fabsf(err), 70.0f));
	return h + (err >= 0 ? w : -w);
}

static void sj_steer_cb(void *ud, const vec3_t org, const vec3_t vel, qboolean ground, usercmd_t *cmd)
{
	sj_steer_t *st = ud;
	float dev;
	sj_project(st->s, org, &dev);
	if (dev > st->maxdev)
		st->maxdev = dev;
	BOTLIB_PredictCmd(st->self, cmd, sj_wish_yaw(st->s, org, vel), SPEED_RUN, 0, ground ? SPEED_RUN : 0);
}

static qboolean sj_emit(edict_t *self, usercmd_t *ucmd, float wyaw, int up)
{
	short *delta = self->client->ps.pmove.delta_angles;
	float vyaw = SHORT2ANGLE(ucmd->angles[YAW] + delta[YAW]);
	float vpitch = SHORT2ANGLE(ucmd->angles[PITCH] + delta[PITCH]);
	if (vpitch > 180.0f)
		vpitch -= 360.0f;
	// Pmove walks and flies on pitch / 3 (pmove/template.c); bot_model_hopexec uses that instead of ending the chain at 60 deg
	float cp = cosf(DEG2RAD(sj_exec() ? vpitch / 3.0f : vpitch));
	if (cp < 0.5f)
		return false;
	float wx = cosf(DEG2RAD(wyaw)), wy = sinf(DEG2RAD(wyaw));
	float fx = cosf(DEG2RAD(vyaw)), fy = sinf(DEG2RAD(vyaw));
	ucmd->forwardmove = (short)(SPEED_RUN * (wx * fx + wy * fy) / cp);
	ucmd->sidemove = (short)(SPEED_RUN * (wx * fy - wy * fx));
	ucmd->upmove = up;
	return true;
}

static void sj_end(edict_t *self, sj_t *s, const char *why, qboolean aborted)
{
	float avg = s->sumn ? s->sum / s->sumn : 0.f;
	if (bot_debug->value)
		gi.dprintf("BOTLIB_StrafeJump %s: %s (%s) after %d hops, %.1f s, speed %.0f -> avg %.0f peak %.0f; plan stop %d len %.0f; list %d of %d, goal %.0f u\n", self->client->pers.netname,
			aborted ? "aborted" : "done", why, s->hops, (level.framenum - s->start_frame) / (float)HZ, s->start_speed, avg, s->peak, s->stop, s->cum[s->npts - 1],
			self->bot.node_list_current, self->bot.node_list_count, self->bot.goal_node != INVALID && self->bot.goal_node < numnodes ? VectorDistance(self->s.origin, nodes[self->bot.goal_node].origin) : -1.f);
	if (BOTLIB_SjxBits() & 128)
	{
		const float ex[10] = { avg, s->a[0], s->a[1], s->a[2], fminf(99.f, (level.framenum - s->sight_frame) / (float)HZ), (float)s->stop,
			s->npts > 0 ? s->cum[s->npts - 1] : 0.f, s->pldz, s->plsp, s->pdev };
		BOTLIB_SjxEnd(self, s->hops, s->max_hops, s->start_speed, s->peak, s->pcap, why, ex);
	}
	DLOG(BOTLIB_DLogJump(self, aborted ? "chain-stop" : "chain-end", why, "hops", s->hops, NULL));
	sj_stat_chains++;
	if (aborted)
		sj_stat_aborts++;
	sj_stat_hops += s->hops;
	sj_stat_speed_sum += s->sum;
	sj_stat_frames += s->sumn;
	if (s->peak > sj_stat_peak)
		sj_stat_peak = s->peak;
	s->active = false;
	s->next_try = level.framenum + (int)((s->pre_action ? 0.8f : !sj_free() ? 4.0f : aborted ? (sj_exec() ? SJ_EXEC_COOLDOWN : BOTLIB_IntentOn() ? SJ_INTENT_COOLDOWN : SJ_FREE_COOLDOWN) : sj_exec() ? 0.1f : 0.2f) * HZ);
	if (!s->pre_action && IS_ALIVE(self))
		BOTLIB_AirfbChainEnd(self, &s->next_try);	// bot_airfb 32: a second take-off within 1.5 s, or none
}

// bot_ladderexit 4: a ladder-top descent ahead ends the chain (a hop carries the bot past the rungs)
void BOTLIB_StrafeJumpEnd(edict_t *self, const char *why)
{
	sj_t *s = &sj[(int)(self - g_edicts)];
	if (s->active)
		sj_end(self, s, why, true);
}

// The polyline is the string-pulled path: from each point the farthest node
// ahead that can be walked to directly, so node zigzags do not count as turns
static qboolean sj_plan(edict_t *self, sj_t *s, qboolean pre)
{
	const qboolean hopfree = sj_free() && !pre;
	const qboolean curve = hopfree && BOTLIB_IntentOn();	// chains used to end where the route bent; the corridor and speed vetoes still judge each hop
	const float min_len = curve ? SJ_INTENT_MIN_LEN : hopfree ? SJ_FREE_MIN_LEN : pre || BOTLIB_MoveTune() ? SJ_MIN_LEN_PRE + (pre ? 0.0f : 60.0f) : SJ_MIN_LEN;
	const float max_len = hopfree ? SJ_FREE_MAX_LEN : SJ_MAX_LEN;
	const float turn_node = curve ? SJ_INTENT_TURN_NODE : hopfree ? SJ_FREE_TURN_NODE : SJ_TURN_NODE, turn_total = curve ? SJ_INTENT_TURN_TOTAL : hopfree ? SJ_FREE_TURN_TOTAL : SJ_TURN_TOTAL;
	bot_t *b = &self->bot;
	int i;
	for (i = 0; i < b->node_list_count; i++)
		if (b->node_list[i] == b->next_node)
			break;
	if (i >= b->node_list_count)
	{
		sj_plan_fail[SJP_NOT_ON_LIST]++;
		return false;
	}
	int stop = SJP_ROUTE_END;
	const float *o = self->s.origin;
	const qboolean terrain = sj_terrain();
	s->stop = stop;
	VectorCopy(o, s->pts[0]);
	s->cum[0] = 0;
	int np = 1, idx = i - 1;
	float h0 = 0, hprev = 0;
	while (np < SJ_MAX_NODES)
	{
		const float *p = s->pts[np - 1];
		int pick = -1;
		float d = 0;
		for (int k = idx + 1; k < b->node_list_count && k <= idx + 8; k++)
		{
			int n = b->node_list[k];
			if (n == INVALID || n >= numnodes || nodes[n].type != NODE_MOVE)
			{
				stop = SJP_NODE_TYPE;
				break;
			}
			if (fabsf(nodes[n].origin[2] - (terrain ? p[2] : o[2])) > 48.0f)
			{
				stop = SJP_HEIGHT;
				break;
			}
			if (k > i && !sj_link_ok(b->node_list[k - 1], n))
			{
				stop = SJP_LINK;
				break;
			}
			if (s->cum[np - 1] + sp_dxy(p, nodes[n].origin) > max_len)
				break;
			if (k == idx + 1 || (terrain ? sj_clear(self, p, nodes[n].origin) && sp_walkable_ground(self, p, nodes[n].origin) : sp_walkable(self, p, nodes[n].origin)))
			{
				pick = k;
				d = sp_dxy(p, nodes[n].origin);
			}
		}
		if (pick < 0 || d < 1.0f)
			break;
		const float *q = nodes[b->node_list[pick]].origin;
		if (d >= 24.0f)
		{
			float h = RAD2DEG(atan2f(q[1] - p[1], q[0] - p[0]));
			if (np > 1)
			{
				float t = fabsf(anglemod(h - hprev + 180.0f) - 180.0f), tt = fabsf(anglemod(h - h0 + 180.0f) - 180.0f);
				if (t > turn_node || tt > turn_total)
				{
					stop = SJP_TURN;
					break;
				}
			}
			else
				h0 = h;
			hprev = h;
		}
		if (np == 1 || pick == idx + 1)
		{
			if (!sj_clear(self, p, q))
			{
				stop = SJP_TRACE;
				break;
			}
		}
		VectorCopy(q, s->pts[np]);
		s->cum[np] = s->cum[np - 1] + d;
		np++;
		idx = pick;
	}
	s->stop = stop;
	if (np < 2 || s->cum[np - 1] < min_len)
	{
		sj_plan_fail[stop]++;
		return false;
	}
	s->npts = np;
	s->nnodes = 0;
	for (int j = i; j <= idx && s->nnodes < SJ_MAX_IDX; j++)
		s->nodes[s->nnodes++] = b->node_list[j];
	VectorCopy(o, s->a);
	VectorCopy(s->pts[np - 1], s->end);
	float tx, ty;
	sj_point_at(s, SJ_LOOKAHEAD, &tx, &ty);
	s->dir[0] = tx - o[0];
	s->dir[1] = ty - o[1];
	s->dir[2] = 0;
	VectorNormalize(s->dir);
	return true;
}

qboolean BOTLIB_MoveTune(void)
{
	static cvar_t *c;
	if (!c)
		c = gi.cvar("bot_movetune", "1", 0);
	return c->value != 0;
}

// bot_tele_why: a chain was asked for and what kept it from starting
void BOTLIB_DLogHop(edict_t *self)
{
	const sj_t *s = &sj[(int)(self - g_edicts)];
	static const char *const why[] = { NULL, NULL, NULL, NULL, "body", "state", "no-step", "too-slow", "no-straight-run", "wrong-heading", NULL };
	const qboolean asked = !s->active && self->bot.intent.speed == INTENT_HOP && self->bot.intent.hop_allowed && s->why >= 0 && s->why <= SJW_STARTED;
	if (!asked || s->why != SJW_TIMER)	// the timer only spaces the tries: the reason before it stands
		BOTLIB_DLogNoChain(self, asked ? why[s->why] : NULL);
}

// Called from the travel code while the next link is plain walking
void BOTLIB_StrafeJumpConsider(edict_t *self)
{
	if (!bot_strafejump->value || !self->client)
		return;
	sj_t *s = &sj[(int)(self - g_edicts)];
	bot_t *b = &self->bot;
	const qboolean countdown = teamplay->value && lights_camera_action > 0;
	// bot_model_hop 4: humans come out of the countdown at 350-410 u/s and 250-340 u further on than the model's bots, which have the countdown's short, straight chains
	const qboolean pre = countdown && !(BOTLIB_ModelDrives() && ((int)bot_model_hop->value & 4));
	const qboolean tune = BOTLIB_MoveTune();
	const qboolean hopfree = sj_free() && !pre;
	const qboolean intent = BOTLIB_IntentOn();
	int quiet = pre || !tune ? HZ : SJ_QUIET_MID * HZ, quiet_seen = pre || !tune ? HZ : SJ_QUIET_SEEN * HZ;
	// Persona (#328): its movement draw also sets how soon after contact it hops again
	const qboolean persona = bot_persona->value > 0 && self->bot.skill.persona;
	if (persona && !pre && tune)
	{
		float qs = 1.6f - 1.2f * sj_skill01(self);
		quiet = (int)(quiet * qs);
		quiet_seen = (int)(quiet_seen * qs);
	}
	if (s->active)
	{
		s->why = SJW_ACTIVE;
		return;
	}
	const qboolean afb = intent && (b->intent.speed != INTENT_HOP || !b->intent.hop_allowed) && !pre && BOTLIB_AirfbUnasked(self);	// bot_airfb 2 / 32
	if (intent && (b->intent.speed != INTENT_HOP || !b->intent.hop_allowed) && !afb)	// the director decides when, the vetoes below whether
	{
		s->why = SJW_NOT_ASKED;
		return;
	}
	if (level.framenum < s->next_plan || level.framenum < s->next_try)
	{
		sj_gate[0]++;
		s->why = SJW_TIMER;
		return;
	}
	if (!intent && (hopfree ? level.framenum < s->sight_frame + (int)(SJ_FREE_QUIET * HZ) : level.framenum < s->enemy_frame + quiet_seen))
	{
		sj_gate[1]++;
		return;
	}
	if (!intent && !pre && tune && ((!hopfree && b->aim.heard_frame > 0 && level.framenum < b->aim.heard_frame + quiet) ||
		b->aim.overwatch_until > level.framenum || b->aim.position_hold_until > level.framenum))
	{
		sj_gate[2]++;
		return;
	}
	if (!self->groundentity || self->waterlevel > 0 || b->touching_ladder || self->client->leg_damage || self->maxs[2] <= CROUCHING_MAXS2)
	{
		s->why = SJW_BODY;
		return;
	}
	if ((b->aim.engaged && !hopfree) || (b->see_enemies && !intent) || b->stuck_wander_time > 0 || b->move_wander_time > 0 || b->node_poi_holding || b->state != BOT_MOVE_STATE_MOVE)
	{
		sj_gate[(b->aim.engaged && !hopfree) || b->see_enemies ? 4 : 3]++;
		s->why = SJW_STATE;
		return;
	}
	if (b->bi.speed <= 0 || VectorEmpty(b->bi.dir) || (teamplay->value && !team_round_going && !lights_camera_action))
	{
		s->why = SJW_NOCMD;
		return;
	}
	float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	if (sp < (countdown ? 120.0f : BOTLIB_AirfbFloor(self, BOTLIB_CpaceTakeoff(self, 200.0f))))
	{
		sj_gate[5]++;
		s->why = SJW_SLOW;
		return;
	}
	// bot_clone_x 32: the player's 330+ u/s share over their bot's divides the planning waits
	const float xf = !pre && (BOTLIB_CloneXBits() & 32) ? BOTLIB_CloneXFast(self) : 1.f;
	s->next_plan = level.framenum + (int)fmaxf(1.f, (sj_exec() ? HZ / 8 : pre || hopfree ? HZ / 4 : HZ / 2) / xf + 0.5f);
	if (!sj_plan(self, s, pre))
	{
		sj_gate[6]++;
		s->why = SJW_NO_RUN;
		return;
	}
	float h = RAD2DEG(atan2f(self->velocity[1], self->velocity[0])), dy = RAD2DEG(atan2f(s->dir[1], s->dir[0]));
	float err = fabsf(h - dy);
	if (err > 180.0f)
		err = 360.0f - err;
	if (err > (sj_exec() ? SJ_EXEC_HEADING : 45.0f))
	{
		sj_gate[7]++;
		s->why = SJW_OFF_HEADING;
		return;
	}

	float s01 = sj_skill01(self);
	sj_stat_plans++;
	if (pre)
		sj_stat_pre_plans++;
	float p = intent ? 1.0f : pre || hopfree ? 0.45f + 0.5f * s01 : tune ? 0.12f + 0.38f * s01 : 0.04f + 0.26f * s01;
	// Persona (#328): a steeper curve, about the same at the roster mean (s01 ~.53)
	// and 4-5x apart between its slowest and fastest movers; chain caps unchanged
	if (persona && !intent)
		p = pre || hopfree ? 0.2f + 0.8f * s01 : 0.03f + 0.67f * s01 * sqrtf(s01);
	const float tvp = intent && !pre ? BOTLIB_TravelHopChance(self) : -1.f;	// bot_travel 4: travel chains at people's rate
	if (tvp >= 0.f)
		p = tvp;
	const float afk = pre ? 1.f : BOTLIB_AirfbStartK(self);	// bot_airfb 2: the player's own time at hop speed against the bot's
	p = afb ? 1.f : afk != 1.f ? Q_clipf(p * afk, 0.f, 0.98f) : p;
	// bot_clone 8192: a player whose chain rate runs past the cap asks again sooner and chains longer
	const float hx = tvp >= 0.f ? BOTLIB_CloneHopExcess(self, tvp >= 0.95f ? BOTLIB_TravelHopBase(self) : -1.f) : 1.f;
	if (random() > p)
	{
		sj_gate[8]++;
		DLOG(BOTLIB_DLogJump(self, "nochain", "chance", "p", p, NULL));
		s->next_try = level.framenum + (int)((tvp >= 0.f ? TV_HOP_RETRY / hx : pre || hopfree ? 0.6f : tune ? 1.5f : 2.5f) / xf / afk * HZ);
		return;
	}
	int hops = (pre ? 4 : hopfree ? 5 : 2) + (int)(random() * (1.0f + (pre ? 3.0f : hopfree ? 5.0f : tune ? 2.0f : 1.5f) * s01));
	int cap = pre ? 7 : hopfree ? SJ_FREE_CAP : tune ? 5 : 4;
	if (hx > 1.f)
	{
		hops += (int)((hx - 1.f) * 2.f * random() + 0.5f);
		cap += 2;
	}
	s->max_hops = hops > cap ? cap : hops;
	BOTLIB_SjxChain(self, &s->max_hops, &s->pcap);	// bot_sjx: the player's chain length and top speed
	s->jtop = (BOTLIB_SjxBits() & 256) ? s->pcap : 0.f;
	if ((BOTLIB_SjxBits() & 8192) && s->jtop > 0.f)	// bot_sjx 8192: the drawn peak only lifts the 480 u/s rule; no hold under it
		s->pcap = 0.f;
	s->softc = (BOTLIB_SjxBits() & 2048) && random() < BOTLIB_SjxSoftChance(self);
	s->pre_action = pre;
	s->afb = afb;
	s->goal = b->goal_node;
	s->hops = s->ground_frames = s->sumn = 0;
	s->sum = s->peak = 0;
	s->pldz = s->plsp = s->pdev = 0;
	s->wide = false;
	s->predicted = false;
	s->start_speed = sp;
	s->start_frame = level.framenum;
	BOTLIB_CpaceTakeoffUsed(self);
	s->deadline = level.framenum + (int)((s->max_hops * 1.3f + 1.0f) * HZ);
	s->active = true;
	s->why = SJW_STARTED;
	DLOG(BOTLIB_DLogJump(self, "chain", NULL, "hops", s->max_hops, NULL));
	if (pre)
		sj_stat_pre_chains++;
}

// bot_hopfree: the stretch ran out before the hops did (most live chains ended after one hop that way).
// Plan the next stretch from here and keep going; the next takeoff is predicted like any other.
static qboolean sj_extend(edict_t *self, sj_t *s)
{
	if (!sj_free() || s->pre_action || s->hops >= s->max_hops || !sj_plan(self, s, false))
		return false;
	float h = RAD2DEG(atan2f(self->velocity[1], self->velocity[0])), dy = RAD2DEG(atan2f(s->dir[1], s->dir[0]));
	float err = fabsf(h - dy);
	if (err > 180.0f)
		err = 360.0f - err;
	if (err > (sj_runon(s) ? SJ_EXEC_HEADING : 45.0f))
		return false;
	s->goal = self->bot.goal_node;
	s->predicted = false;
	s->deadline = level.framenum + (int)(((s->max_hops - s->hops) * 1.3f + 1.0f) * HZ);
	return true;
}

// After the bot's input became a usercmd: take over movement while a chain runs
cvar_t *bot_pickup_air;

// Development counters only. No roster or coordinate data is emitted.
typedef struct {
    int tick, last, land, hp;
    float speed;
    vec3_t prev, exit;
} pace_watch_t;
static pace_watch_t pace_watch[MAX_EDICTS];
SEAT_STATE(pace_watch, 0)

static void pace_observe(edict_t *self)
{
    pace_watch_t *w = &pace_watch[(int)(self-g_edicts)];
    if (!w->tick) return;
    int now = level.realFramenum;
    if (now != w->last+1 || !team_round_going || lights_camera_action || !IS_ALIVE(self)) {
        w->tick=0;
        return;
    }
    w->last=now;
    if (!w->land && self->groundentity) {
        w->land=now;
        VectorCopy(self->s.origin,w->exit);
        float speed = VectorDistanceXY(self->s.origin,w->prev)*HZ;
        gi.dprintf("PACE54 LAND %.2f %d %d %d\n",speed-w->speed,
            !!self->client->leg_damage,self->health<w->hp,!!self->waterlevel);
    }
    if (w->land && now==w->land+HZ) {
        gi.dprintf("PACE54 EXIT %.2f %d %d %d\n",VectorDistanceXY(self->s.origin,w->exit),
            !!self->client->leg_damage,self->health<w->hp,!!self->waterlevel);
        w->tick=0;
    }
    if (!w->land && now-w->tick>12) w->tick=0;
    VectorCopy(self->s.origin,w->prev);
}

// Private development test. Track the first completed air step of an ordinary chain.
typedef struct {
    int tick, last;
    float z, initial, target;
} pace_state_t;
static pace_state_t pace_state[MAX_EDICTS];
SEAT_STATE(pace_state, 0)
static float pace_limit(float initial, float skill)
{
    static const float gain[][3] = {
        {55.611f, 78.982f, 111.622f},
        {43.504f, 62.006f, 81.640f},
        {37.956f, 60.313f, 81.600f},
        {20.646f, 42.552f, 68.839f},
        {3.344f, 30.041f, 53.780f},
        {-5.128f, 17.734f, 39.281f},
        {-43.493f, -16.817f, 10.190f}
    };
    int i = initial < 280 ? 0 : initial < 310 ? 1 : initial < 340 ? 2 :
        initial < 380 ? 3 : initial < 430 ? 4 : initial < 490 ? 5 : 6;
    int j = skill < 0.5f ? 0 : 1;
    float g = gain[i][j] + (2*skill - j) * (gain[i][j+1] - gain[i][j]);
    return fmaxf(350.f, initial + fmaxf(0.f,g));
}

static int pace_check(edict_t *self, const usercmd_t *cmd, bot_predict_t *p, float z)
{
    BOTLIB_PredictSeq(self,cmd,1,8,BP_STOP_ON_LAND | BP_STOP_ON_HAZARD,0,p);
    return p->landed && !p->hazard && !p->water && !p->fell_out && p->fall_damage<=0 &&
        fabsf(p->land_origin[2]-z)<=16 && sj_runout_ok(self,p->land_origin,p->velocity);
}

static void pace_air(edict_t *self, sj_t *s, usercmd_t *cmd, float speed, int coast)
{
    int slot = (int)(self-g_edicts);
    pace_state_t *p = &pace_state[slot];
    int now = level.realFramenum;
    if (!team_round_going || lights_camera_action || self->bot.aim.engaged ||
        self->bot.see_enemies || (cmd->buttons & BUTTON_ATTACK) ||
        self->client->bandaging || self->client->bleeding || self->client->leg_damage ||
        self->bot.touching_ladder || self->waterlevel || coast || s->wide ||
        !IS_ALIVE(self)) {p->tick=0; return;}
    if (self->groundentity) {
        p->tick = cmd->upmove>=10 ? now : 0;
        p->last=now;
        p->z=self->s.origin[2];
        p->target=0;
        return;
    }
    if (!p->tick || now!=p->last+1 || now-p->tick>7) return;
    p->last=now;
    if (now == p->tick+1) {
        if (self->velocity[2]<=0 || self->s.origin[2]-p->z<10 || speed<310 || speed>=340) {
            p->tick=0;
            return;
        }
        p->initial=speed;
        p->target=pace_limit(speed,sj_skill01(self));
    }
    if (!p->target || speed+9 < p->target || speed>=480 || cmd->upmove!=0) return;
    float tx,ty;
    sj_point_at(s,sj_project(s,self->s.origin,NULL)+SJ_LOOKAHEAD,&tx,&ty);
    const float h=RAD2DEG(atan2f(self->velocity[1], self->velocity[0]));
    const float err=anglemod(RAD2DEG(atan2f(ty-self->s.origin[1],tx-self->s.origin[0]))-h+180.f)-180.f;
    if (fabsf(err)>8.f) return;
    usercmd_t alt=*cmd;
    if (!sj_emit(self,&alt,h,0)) return;
    bot_predict_t a,b;
    if (!pace_check(self,cmd,&a,p->z) || !pace_check(self,&alt,&b,p->z) ||
        a.land_frame!=b.land_frame || VectorDistanceXY(a.land_origin,b.land_origin)>24.f ||
        fabsf(a.land_origin[2]-b.land_origin[2])>4.f) return;
    if (bot_pickup_air->value >= 2) {
        pace_watch_t *w=&pace_watch[slot];
        if (!w->tick) {
            w->tick=p->tick;
            w->last=now;
            w->land=0;
            w->hp=self->health;
            w->speed=p->initial;
            VectorCopy(self->s.origin,w->prev);
            gi.dprintf("PACE54 START %d\n",(int)bot_pickup_air->value);
        }
    }
    if (bot_pickup_air->value==1 || bot_pickup_air->value==3) *cmd=alt;
}

static void sj_cmd(edict_t *self, usercmd_t *ucmd)
{
	sj_t *s = &sj[(int)(self - g_edicts)];
	bot_t *b = &self->bot;
	BOTLIB_SjxStats();
	BOTLIB_AirfbStats();
	if (b->aim.engaged || b->see_enemies || (ucmd->buttons & BUTTON_ATTACK))
		s->enemy_frame = level.framenum;
	if (b->see_enemies || (ucmd->buttons & BUTTON_ATTACK))
		s->sight_frame = level.framenum;
	if (!s->active)
		return;
	const char *why = NULL;
	qboolean in_nodes = b->next_node == INVALID;
	for (int i = 0; i < s->nnodes && !in_nodes; i++)
		in_nodes = s->nodes[i] == b->next_node;
	if (!in_nodes && s->nnodes)
	{
		int ln = s->nodes[s->nnodes - 1], pl = -1, pn = -1;
		for (int i = 0; i < b->node_list_count; i++)
		{
			if (b->node_list[i] == ln)
				pl = i;
			if (b->node_list[i] == b->next_node)
				pn = i;
		}
		in_nodes = pl >= 0 && pn > pl;
	}

	if (!bot_strafejump->value || !IS_ALIVE(self))
		why = "disabled";
	else if ((s->pre_action || !sj_free()) && (b->aim.engaged || b->see_enemies))
		why = "engaged";
	else if (ucmd->buttons & BUTTON_ATTACK)
		why = "engaged";
	else if (BOTLIB_IntentOn() ? !b->intent.hop_allowed && self->groundentity && !(s->afb && BOTLIB_AirfbKeep(self)) : b->see_enemies && self->groundentity)	// humans finish the arc when they sight someone mid-hop
		why = sj_exec() && !b->see_enemies && !(ucmd->buttons & BUTTON_ATTACK) ? "director ends" : "engaged";
	else if (!s->pre_action && !sj_free() && BOTLIB_MoveTune() && b->aim.heard_frame > 0 && level.framenum - b->aim.heard_frame < HZ)
		why = "heard";
	else if (self->waterlevel > 0 || b->touching_ladder || self->client->leg_damage)
		why = "hazard";
	else if (b->stuck_wander_time > 0 || b->move_wander_time > 0 || b->node_poi_holding || b->state != BOT_MOVE_STATE_MOVE)
		why = "interrupted";
	else if (b->bi.speed <= 0 || VectorEmpty(b->bi.dir))
		why = "hold";
	else if ((b->goal_node != s->goal || !in_nodes) && !(BOTLIB_IntentOn() && (self->groundentity ? sj_extend(self, s) || (sj_exec() && BOTLIB_IntentChainOnward(self) && sj_extend(self, s)) : sj_runon(s))))
		why = "repath";
	else if (level.framenum > s->deadline)
		why = "timeout";

	const float *o = self->s.origin;
	float spd = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	float dev;
	float rem = s->cum[s->npts - 1] - sj_project(s, o, &dev);
	const qboolean exec = sj_exec(), soft = sj_soft(s), runon = sj_runon(s);
	const float corridor = soft ? SJ_EXEC_CORRIDOR : BOTLIB_IntentOn() ? SJ_INTENT_CORRIDOR : SJ_CORRIDOR;
	if (!why && dev > corridor && s->wide && self->groundentity && sj_extend(self, s))	// bot_sjx 1024: a wide hop landed: plan on from here
		rem = s->cum[s->npts - 1] - sj_project(s, o, &dev);
	if (!why && dev > corridor && !(s->wide && !self->groundentity))
		why = "off corridor";
	if (why)
	{
		sj_end(self, s, why, true);
		return;
	}

	qboolean ground = self->groundentity != NULL;
	qboolean coast = false;
	int up = 0;
	if (ground)
	{
		s->ground_frames++;
		float stop_rem = sj_free() && !s->pre_action ? fmaxf(100.0f, spd * 0.25f) : fmaxf(180.0f, spd * 0.45f);
		if (s->ground_frames > (exec ? (int)fmaxf(4.0f, SJ_EXEC_WAIT * HZ) : 4))
		{
			sj_end(self, s, "no takeoff", true);
			return;
		}
		if (rem < stop_rem && (sj_extend(self, s) || (exec && BOTLIB_IntentChainOnward(self) && sj_extend(self, s))))
			rem = s->cum[s->npts - 1];
		if (rem < stop_rem || s->hops >= s->max_hops)
		{
			sj_end(self, s, rem < stop_rem ? "stretch ends" : "hops done", false);
			return;
		}
		if (!s->predicted)
		{
			sj_steer_t st = { self, s, 0 };
			usercmd_t first;
			bot_predict_t p;
			BOTLIB_PredictCmd(self, &first, 0, SPEED_RUN, 0, SPEED_RUN);
			BOTLIB_PredictCore(self, &first, 1, (int)(1.4f * HZ), BP_STOP_ON_LAND | BP_STOP_ON_HAZARD, 0, sj_steer_cb, &st, &p);
			float lsp = sqrtf(p.velocity[0] * p.velocity[0] + p.velocity[1] * p.velocity[1]);
			const float ldz = p.land_origin[2] - o[2];
			float ldev = 0;
			if (soft && p.landed)
				sj_project(s, p.land_origin, &ldev);
			s->wide = false;
			s->pldz = p.landed ? ldz : 0.f;
			s->plsp = lsp;
			s->pdev = st.maxdev;
			const char *bad = NULL;
			if (!p.landed)
				bad = "no landing";
			else if (p.hazard || p.water || p.fell_out)
				bad = "hazard ahead";
			else if (p.fall_damage > 0)
				bad = "fall damage";
			else if (soft && !sj_runout_ok(self, p.land_origin, p.velocity))
				bad = "lands before a drop";
			else if (st.maxdev > corridor || ldev > SJ_INTENT_CORRIDOR)
				bad = "track leaves corridor";
			else if (fabsf(ldz) > (sj_terrain() ? 64.0f : 32.0f) && !(soft && ldz < 0 && ldz > -SJ_EXEC_DROP && sj_route_at(self, p.land_origin)))
				bad = "lands at another height";
			else if (lsp < spd * (soft ? SJ_EXEC_KEEP_SPEED : BOTLIB_IntentOn() ? SJ_INTENT_KEEP_SPEED : 0.85f))
				bad = "loses speed";
			// bot_sjx 1024 (v74ex): a hop whose arc leaves the plan's corridor, lands up to 128 u higher or lower, or keeps half its speed
			// still goes now when its landing is safe: a wait on the ground ends the chain in people's terms (a ground gap of 3+ samples)
			if (bad && soft && (BOTLIB_SjxBits() & 1024) && !p.hazard && !p.water && !p.fell_out && p.landed && p.fall_damage <= 0 &&
				(!strcmp(bad, "track leaves corridor") || (!strcmp(bad, "lands at another height") && fabsf(ldz) <= SJ_EXEC_DROP) ||
				(!strcmp(bad, "loses speed") && lsp >= 0.5f * spd)))
			{
				sj_stat_waits++;
				s->wide = !strcmp(bad, "track leaves corridor");
				bad = NULL;
			}
			// a corner, a slope or a wall in this hop's way: run on along the route and try the next frame, as humans take a step before the next hop
			if (bad && soft && !p.hazard && !p.water && !p.fell_out && p.landed && p.fall_damage <= 0 && strcmp(bad, "lands before a drop"))
			{
				sj_stat_waits++;
				goto emit;
			}
			if (bad)
			{
				sj_stat_vetoes++;
				if (bot_debug->value)
					gi.dprintf("SJVETO %d bot %d %s pre %d hops %d ldz %.0f lsp %.0f spd %.0f maxdev %.0f ldev %.0f landed %d at %.0f %.0f %.0f\n", level.framenum, (int)(self - g_edicts), bad,
						s->pre_action, s->hops, p.landed ? ldz : 0.f, lsp, spd, st.maxdev, ldev, p.landed, o[0], o[1], o[2]);
				sj_end(self, s, bad, true);
				return;
			}
			s->predicted = true;
		}
		if (soft ? !s->counted : s->ground_frames == 1)
			s->hops++;
		s->counted = true;
		up = SPEED_RUN;
	}
	else
	{
		s->ground_frames = 0;
		s->counted = false;
		s->predicted = false;
		if (rem < 60.0f && !sj_extend(self, s))
		{
			if (!runon)
			{
				sj_end(self, s, "stretch ends", false);
				return;
			}
			coast = true;	// the landing decides: on along the route if it was extended by then, else the chain ends there
		}
	}
emit:;
	float wyaw = coast ? RAD2DEG(atan2f(self->velocity[1], self->velocity[0])) : sj_wish_yaw(s, o, self->velocity);
	if (!ground && s->pcap > 0.f && spd >= s->pcap)
	{
		// bot_sjx 1: past the drawn top speed the chain turns toward the path without gaining speed
		float tx, ty;
		sj_point_at(s, sj_project(s, o, NULL) + SJ_LOOKAHEAD, &tx, &ty);
		const float vy = RAD2DEG(atan2f(self->velocity[1], self->velocity[0]));
		wyaw = BOTLIB_SjxHoldYaw(vy, anglemod(RAD2DEG(atan2f(ty - o[1], tx - o[0])) - vy + 180.0f) - 180.0f, spd);
	}
	if (!sj_emit(self, ucmd, wyaw, up))
	{
		sj_end(self, s, "view pitch", true);
		return;
	}
	if (bot_pickup_air->value != 0) pace_air(self,s,ucmd,spd,coast);
	s->sum += spd;
	s->sumn++;
	if (spd > s->peak)
		s->peak = spd;
}

void BOTLIB_StrafeJumpCmd(edict_t *self, usercmd_t *ucmd)
{
	if (bot_pickup_air->value >= 2) pace_observe(self);
	BOTLIB_SjxAir(self, ucmd);	// bot_sjx 16: the player's air strafe outside chains
	BOTLIB_SjxCrouch(self, ucmd);	// bot_sjx 8: the player's crouch in view (before the executor, whose chains it leaves alone)
	const usercmd_t c0 = *ucmd;
	sj_cmd(self, ucmd);
	if (TELE_OwnOn())
	{
		// bot_tele_own: the strafe-jump executor's command (the fall and ladder guards after it are not told apart)
		const qboolean mv = ucmd->forwardmove != c0.forwardmove || ucmd->sidemove != c0.sidemove || ucmd->upmove != c0.upmove;
		const qboolean yw = ucmd->angles[YAW] != c0.angles[YAW];
		TELE_Own(self, TOWN_MCMD, yw ? (mv ? "sj_move_yaw" : "sj_yaw") : mv ? "sj_move" : BOTLIB_StrafeJumpActive(self) ? "chain" : "-");
	}
	DLOG(BOTLIB_DLogCmd(self, ucmd, "chain"));
	BOTLIB_PDropCmd(self, ucmd);	// bot_pdrop 2: people's drop off the edge (the fall guard checks it, bot_pdrop 4)
	DLOG(BOTLIB_DLogCmd(self, ucmd, "drop"));
	BOTLIB_FallGuard(self, ucmd);
	DLOG(BOTLIB_DLogCmd(self, ucmd, "fall-guard"));
	BOTLIB_LadderBack(self, ucmd);
	BOTLIB_LadderExit(self, ucmd);
	BOTLIB_LipGrab(self, ucmd);
	BOTLIB_LadderStallCmd(self, ucmd);
	DLOG(BOTLIB_DLogCmd(self, ucmd, "ladder"));
	rp_cmd(self, ucmd);
	DLOG(BOTLIB_DLogCmd(self, ucmd, "climb"));
	BOTLIB_FallTrack(self, ucmd);
}

// bot_subcmd 16: a chain's landing inside a frame of sub-commands. The ground frame's take-off decision (prediction, vetoes, hop
// count) runs on the sub-command after the contact, as a person's client presses jump on its next command. True = c takes off.
qboolean BOTLIB_SubChainContact(edict_t *self, usercmd_t *c)
{
	sj_t *s = &sj[(int)(self - g_edicts)];
	if (!s->active || !self->groundentity)
		return false;
	usercmd_t t = *c;
	sj_cmd(self, &t);
	if (!s->active || t.upmove < 10)
		return false;
	*c = t;
	return true;
}

// bot_subcmd 32: a chain's air wish direction for this sub-command, from the live velocity (the view stays the frame's)
qboolean BOTLIB_SubChainAir(edict_t *self, usercmd_t *c, int n)
{
	sj_t *s = &sj[(int)(self - g_edicts)];
	(void)n;
	if (!s->active || self->groundentity || s->npts < 2)
		return false;
	const float *o = self->s.origin;
	const float spd = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	const float rem = s->cum[s->npts - 1] - sj_project(s, o, NULL);
	float wyaw = rem < 60.0f ? RAD2DEG(atan2f(self->velocity[1], self->velocity[0])) : sj_wish_yaw(s, o, self->velocity);
	if (s->pcap > 0.f && spd >= s->pcap)
	{
		float tx, ty;
		sj_point_at(s, sj_project(s, o, NULL) + SJ_LOOKAHEAD, &tx, &ty);
		const float vy = RAD2DEG(atan2f(self->velocity[1], self->velocity[0]));
		wyaw = BOTLIB_SjxHoldYaw(vy, anglemod(RAD2DEG(atan2f(ty - o[1], tx - o[0])) - vy + 180.0f) - 180.0f, spd);
	}
	usercmd_t t = *c;
	if (!sj_emit(self, &t, wyaw, c->upmove > 0 ? 0 : c->upmove))
		return false;
	c->forwardmove = t.forwardmove;
	c->sidemove = t.sidemove;
	c->upmove = t.upmove;
	return true;
}
