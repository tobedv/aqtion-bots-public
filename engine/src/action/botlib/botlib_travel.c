// botlib_travel.c -- bot_travel (bits, default 0 = off, the v5 base): how a bot travels with no enemy around (v5 piece 7;
// v5alone). It rewrites what the directors, the path follower and the look leave for out-of-contact frames; the
// fall and stuck guards still run after it. Movement with an enemy in view (bot_fightmove), pushes and spacing (bot_react)
// are left alone.
//
// People against v5 bots alone (no enemy in view, not seen, not under fire; 144 pickups, 18 maps; alone.py):
//  - median speed 264 against 202 u/s. Standing and slow (0-150 u/s) shares are the same (0.31 / 0.33): the gap is bots in the
//    150-240 band (0.30 against 0.14) instead of 280+ (0.25 against 0.47). People never hold 150-240 on the ground for 0.5 s+
//    (0.5% of alone frames, bots 15%): the model's walk (its speed class 1 is people's 40-230 u/s over the next second, which
//    path geometry already gives a bot), the persona walk stretches (150 u/s for 1.5-4 s) and the persona pace cap
//    (300 - 60 x (0.75 - movement), 255 for the median persona; people's slope is 17).
//  - jumps: bots jump more (15 against 12 a minute) and gain as much per jump; they take off slower (255 against 316 u/s).
//  - backward (view 135+ off travel) 0.118 against 0.070. After the travel reverses with the view ahead, people bring the view
//    within 90 deg of the new way in 0.34 s, bots in 0.62 s (backward in the next second 0.16 against 0.38); after losing sight
//    people look back 10% of moving frames for 0.5 s, then 6-8%; bots 13-14% for the whole 3 s pre-aim of the last-seen spot.
//
//  1 = no walk without a reason: the model's walk class runs, no persona walk stretches (the hunt walk near a hunted spot
//      and the mate-gap walk stay)
//  2 = the persona pace cap at people's slope, 17 u/s a unit of the movement draw (bot_fightmove 8's cap, alone)
//  4 = travel hop chains at people's rate: a chain the director asks for out of contact starts with a chance by the
//      persona's movement draw (0.35 + 0.25 x movement), not always
//  8 = turn and run: a travel reversal out of contact starts a new look from the new heading; the look back at the last-seen
//      spot while running away from it lasts a drawn 0.2-1.2 s, not 3 s (also while the bot is still engaged)
//  128 = TRAVELDBG: why alone frames are slow and which view source faces backward, printed every 60 s
#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

static cvar_t *bot_travel;
#define TV_LIFT_AHEAD 0.8f	// s of run along the velocity and the route that must stay on safe floor
#define TV_LIFT_SIDE 0.5f	// ... and 45 deg off each side of the velocity
#define TV_HOP_BASE 0.35f
#define TV_HOP_SLOPE 0.25f

int BOTLIB_TravelBits(void)
{
	if (!bot_travel)
		bot_travel = gi.cvar("bot_travel", "0", 0);
	return (int)bot_travel->value;
}

// Where bits 1 and 2 may lift the speed: not on or near a ladder (time's ladder top), and a run of 0.8 s along the velocity
// and along the route's direction, and of 0.5 s 45 deg off each side, stays on floor above the safe fall height (cliff2's
// banks, hazel's middle ledge: the walk cap had kept bots slow there, a 300 u/s run carried them over, and a fight starting
// at the edge carried them sideways). Elsewhere the old caps stand. Cached for 0.1 s.
static int lift_frame[MAX_CLIENTS + 1];
SEAT_STATE(lift_frame, 0)
static qboolean lift_ok[MAX_CLIENTS + 1];
SEAT_STATE(lift_ok, 0)

qboolean BOTLIB_TravelLift(edict_t *self)
{
	const int i = (int)(self - g_edicts);
	if (i <= 0 || i > MAX_CLIENTS || !self->client)
		return false;
	const int tick = HZ / 10 > 0 ? HZ / 10 : 1;
	if (lift_frame[i] && level.framenum - lift_frame[i] < tick && level.framenum >= lift_frame[i])
		return lift_ok[i];
	lift_frame[i] = level.framenum;
	qboolean ok = self->groundentity && self->waterlevel <= 1 && !BOTLIB_FightMoveNearLadder(self);
	if (ok)
	{
		vec3_t v = { self->velocity[0], self->velocity[1], 0 };
		if (VectorLength(v) > 50.f)
		{
			ok = BOTLIB_MoveSafe(self, v, TV_LIFT_AHEAD);
			// a fight or a turn that starts here carries the run sideways: the floor 45 deg off each side too
			for (int k = -1; k <= 1 && ok; k += 2)
			{
				const float a = atan2f(v[1], v[0]) + k * (float)M_PI / 4.f;
				vec3_t s = { cosf(a), sinf(a), 0 };
				ok = BOTLIB_MoveSafe(self, s, TV_LIFT_SIDE);
			}
		}
		if (ok && !VectorEmpty(self->bot.bi.dir))
			ok = BOTLIB_MoveSafe(self, self->bot.bi.dir, TV_LIFT_AHEAD);
	}
	lift_ok[i] = ok;
	return ok;
}

// bot_travel 4: alone, people jump 11.8 times a minute (players p10-p90 7.9-17.4, +3.4 a minute a unit of the movement draw);
// with bits 1 and 2 the bots ran fast enough for the hop executor's chains more often and jumped 18 times (v5 base 15), 28%
// of them utility hops from under 200 u/s. A chain the director asks for out of contact starts with a chance by the persona's
// movement draw; a refused one waits TV_HOP_RETRY s.
// the hop chain chance before any persona factor (bot_clone 8192 reads how far the player's factor runs past the cap)
float BOTLIB_TravelHopBase(edict_t *self)
{
	return TV_HOP_BASE + TV_HOP_SLOPE * self->bot.skill.movement;
}

float BOTLIB_TravelHopChance(edict_t *self)
{
	if (!(BOTLIB_TravelBits() & TV_HOP) || !self->client || self->bot.see_enemies || lights_camera_action > 0 || !team_round_going)
		return -1.f;
	const float c = TV_HOP_BASE + TV_HOP_SLOPE * self->bot.skill.movement;
	if (BOTLIB_CloneBits() & 256)
		return Q_clipf(c * BOTLIB_CloneHop(self), 0.1f, 0.95f);	// bot_clone 256 replaces bot_route 16's nudge
	return BOTLIB_RouteHopChance(self, c < 0.1f ? 0.1f : c > 0.9f ? 0.9f : c);
}

// bot_travel 8: the travel heading turned 120 deg+ against the view's head: a reversal, out of contact
qboolean BOTLIB_TravelReverse(edict_t *self, float heading, float head)
{
	if (!(BOTLIB_TravelBits() & TV_BACK) || self->bot.see_enemies || !self->groundentity)
		return false;
	return fabsf(anglemod(heading - head + 180.f) - 180.f) > 120.f;
}

// bot_travel 8: the pre-aim of the spot an enemy was last seen at, while the bot runs away from it. People look back 10% of
// moving frames in the first 0.5 s after the loss, 8% at 0.5-1 s and 6-7% from 1 s on (their level anyway); bots held 13-14%
// for the whole 3 s. Each loss draws how long the look back lasts; then the travel look takes over at once.
static int lg_seen[MAX_CLIENTS + 1];
SEAT_STATE(lg_seen, 0)
static float lg_for[MAX_CLIENTS + 1];
SEAT_STATE(lg_for, 0)
static qboolean lg_done[MAX_CLIENTS + 1];
SEAT_STATE(lg_done, 0)

qboolean BOTLIB_TravelLetGo(edict_t *self, float since, const vec3_t spot)
{
	const int i = (int)(self - g_edicts);
	bot_aim_state_t *a = &self->bot.aim;
	// bot_route 4: a look let go stays let go through a hop's air time, and from 120 deg off the heading, where sight 8's 6 s
	// window ends (TRAVELDBG, v5.0: 12% of the backward frames alone were this look, 16% of them in the air)
	const qboolean r4 = (BOTLIB_RouteBits() & RT_LETGO) != 0;
	if (!(BOTLIB_TravelBits() & TV_BACK) || i <= 0 || i > MAX_CLIENTS)
		return false;
	if (!self->groundentity)
		return r4 && lg_seen[i] == a->last_seen_frame && lg_done[i];
	if (lg_seen[i] != a->last_seen_frame)
	{
		lg_seen[i] = a->last_seen_frame;
		lg_for[i] = 0.2f + 1.0f * random();
		lg_done[i] = false;
	}
	const float sp2 = self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1];
	if (since < lg_for[i] || sp2 < 150.f * 150.f)
		return r4 && lg_done[i] && sp2 >= 100.f * 100.f;
	const float heading = RAD2DEG(atan2f(self->velocity[1], self->velocity[0]));
	const float to = RAD2DEG(atan2f(spot[1] - self->s.origin[1], spot[0] - self->s.origin[0]));
	if (fabsf(anglemod(to - heading + 180.f) - 180.f) <= (r4 ? 120.f : 135.f))
		return false;
	if (!lg_done[i])
	{
		lg_done[i] = true;
		if (a->hl_head_valid)
			a->hl_head = heading;
		a->hl_next = level.framenum;	// a new travel look now, not after the dwell left from before the fight
	}
	return true;
}

// What lowered the speed (TRAVELDBG only): the director's walk source lasts until its next pass, the follower's notes a frame
static int tw_note[MAX_CLIENTS + 1], tw_note_frame[MAX_CLIENTS + 1], tw_dir[MAX_CLIENTS + 1];
SEAT_STATE(tw_note, 0)
SEAT_STATE(tw_note_frame, 0)
SEAT_STATE(tw_dir, 0)

void BOTLIB_TravelNote(edict_t *self, int why, qboolean director_pass)
{
	const int i = (int)(self - g_edicts);
	if (!(BOTLIB_TravelBits() & TV_DEBUG) || i <= 0 || i > MAX_CLIENTS)
		return;
	if (director_pass)
	{
		tw_dir[i] = why;
		return;
	}
	if (why & (TW_GAPWALK | TW_HUNTWALK))
	{
		tw_dir[i] = why;
		return;
	}
	if (tw_note_frame[i] != level.framenum)
	{
		tw_note_frame[i] = level.framenum;
		tw_note[i] = 0;
	}
	tw_note[i] |= why;
}

static int tw_get(edict_t *self)
{
	const int i = (int)(self - g_edicts);
	if (i <= 0 || i > MAX_CLIENTS)
		return 0;
	return (self->bot.intent.speed == INTENT_WALK ? tw_dir[i] : 0) | (tw_note_frame[i] == level.framenum ? tw_note[i] : 0);
}

// TRAVELDBG classes, first match wins
enum { TC_LEG, TC_BANDAGE, TC_CROUCH, TC_HOLD, TC_NETWALK, TC_GAPWALK, TC_HUNTWALK, TC_PACEWALK, TC_RUNPACE, TC_SLOWCMD, TC_FULLCMD, TC_NUM };
static const char *const tc_name[TC_NUM] = { "legged", "bandage", "crouch", "hold", "netwalk", "gapwalk", "huntwalk", "pacewalk", "runpace", "slowcmd", "fullcmd" };
static const char *const tv_src_name[15] = { "other", "fight", "onset", "forced", "dmg", "lastseen", "heard", "intel", "head", "sightfix", "writer", "near", "place", "suppress", "teamcue" };
static int td_eng_mv, td_eng_back;
static int td_n, td_bin[5], td_cn[TC_NUM], td_next, td_mv, td_back, td_back_src[15], td_side, td_side_src[15], td_src[15], td_back_rev, td_air, td_back_air;
static double td_cs[TC_NUM];
static float td_head[MAX_CLIENTS + 1][8];
SEAT_STATE(td_head, 0)
static int td_hn[MAX_CLIENTS + 1];
SEAT_STATE(td_hn, 0)
static int td_oth[6][3], td_oth_side[6];	// TRAVELDBG: frames of view source 'other' by humanlook mode and time since a sight

void BOTLIB_TravelStat(edict_t *self, const usercmd_t *ucmd)
{
	if (!(BOTLIB_TravelBits() & TV_DEBUG) || !self->client || !IS_ALIVE(self))
		return;
	const int idx = (int)(self - g_edicts);
	if (idx <= 0 || idx > MAX_CLIENTS)
		return;
	if (!teamplay->value || !team_round_going || lights_camera_action > 0 || self->bot.see_enemies ||
		self->waterlevel > 1 || self->bot.touching_ladder)
	{
		td_hn[idx] = 0;
		return;
	}
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	const float h = RAD2DEG(atan2f(self->velocity[1], self->velocity[0]));
	const int hk = td_hn[idx] % 8;
	const float h_old = td_hn[idx] >= 8 ? td_head[idx][hk] : h;
	td_head[idx][hk] = sp > 150.f ? h : h_old;
	td_hn[idx]++;
	if (sp > 150.f)
	{
		float off = fabsf(anglemod(self->client->v_angle[YAW] - h + 180.f) - 180.f);
		const int src = self->bot.aim.vw_src >= 0 && self->bot.aim.vw_src < 15 ? self->bot.aim.vw_src : 0;
		td_mv++;
		td_src[src]++;
		td_eng_mv += self->bot.aim.engaged;
		if (!self->groundentity)
			td_air++;
		if (off > 45.f && off <= 135.f)
		{
			td_side++;
			td_side_src[src]++;
		}
		if (src == 0)
		{
			const int hm = self->bot.aim.hl_mode >= 0 && self->bot.aim.hl_mode < 5 ? self->bot.aim.hl_mode : 5;
			const float since = self->bot.aim.last_seen_frame ? (level.framenum - self->bot.aim.last_seen_frame) * FRAMETIME : 99.f;
			td_oth[hm][since < 3.f ? 0 : since < 10.f ? 1 : 2]++;
			td_oth_side[hm] += off > 45.f && off <= 135.f;
		}
		if (off > 135.f)
		{
			td_back++;
			td_eng_back += self->bot.aim.engaged;
			td_back_src[src]++;
			if (fabsf(anglemod(h - h_old + 180.f) - 180.f) > 135.f)
				td_back_rev++;
			if (!self->groundentity)
				td_back_air++;
		}
	}
	if (self->groundentity && !self->bot.aim.engaged)
	{
	td_n++;
	td_bin[sp < 40.f ? 0 : sp < 150.f ? 1 : sp < 240.f ? 2 : sp < 280.f ? 3 : 4]++;
	const int w = tw_get(self);
	const float wish = sqrtf((float)ucmd->forwardmove * ucmd->forwardmove + (float)ucmd->sidemove * ucmd->sidemove);
	const bot_intent_t *in = &self->bot.intent;
	int c = self->client->leg_damage ? TC_LEG : self->client->bandaging ? TC_BANDAGE : (self->client->ps.pmove.pm_flags & PMF_DUCKED) ? TC_CROUCH :
		(in->speed == INTENT_STOP || in->hold_until > level.framenum || (w & TW_HOLD)) ? TC_HOLD : (w & TW_NETWALK) ? TC_NETWALK :
		(w & TW_GAPWALK) ? TC_GAPWALK : (w & TW_HUNTWALK) ? TC_HUNTWALK : (w & TW_PACEWALK) ? TC_PACEWALK : (w & TW_RUNPACE) ? TC_RUNPACE :
		wish < 280.f ? TC_SLOWCMD : TC_FULLCMD;
	td_cn[c]++;
	td_cs[c] += sp;
	}
	if (level.framenum < td_next)
		return;
	td_next = level.framenum + 60 * HZ;
	char buf[1024];
	size_t len = Q_scnprintf(buf, sizeof(buf), "TRAVELDBG ground %d bins <40 %d <150 %d <240 %d <280 %d 280+ %d | class n/mean:", td_n, td_bin[0], td_bin[1], td_bin[2], td_bin[3], td_bin[4]);
	for (int k = 0; k < TC_NUM; k++)
		len += Q_scnprintf(buf + len, sizeof(buf) - len, " %s %d/%.0f", tc_name[k], td_cn[k], td_cn[k] ? td_cs[k] / td_cn[k] : 0.0);
	gi.dprintf("%s\n", buf);
	len = Q_scnprintf(buf, sizeof(buf), "TRAVELDBG moving %d air %d sideways %d backward %d (reversed %d, air %d, engaged %d/%d) | by view source side/back/all:", td_mv, td_air,
		td_side, td_back, td_back_rev, td_back_air, td_eng_back, td_eng_mv);
	for (int k = 0; k < 15; k++)
		if (td_src[k])
			len += Q_scnprintf(buf + len, sizeof(buf) - len, " %s %d/%d/%d", tv_src_name[k], td_side_src[k], td_back_src[k], td_src[k]);
	gi.dprintf("%s\n", buf);
	gi.dprintf("TRAVELDBG other by hl mode (head fixed writer near place none): side/<3s/<10s/later %d/%d/%d/%d %d/%d/%d/%d %d/%d/%d/%d %d/%d/%d/%d %d/%d/%d/%d %d/%d/%d/%d\n",
		td_oth_side[0], td_oth[0][0], td_oth[0][1], td_oth[0][2], td_oth_side[1], td_oth[1][0], td_oth[1][1], td_oth[1][2], td_oth_side[2], td_oth[2][0], td_oth[2][1], td_oth[2][2],
		td_oth_side[3], td_oth[3][0], td_oth[3][1], td_oth[3][2], td_oth_side[4], td_oth[4][0], td_oth[4][1], td_oth[4][2], td_oth_side[5], td_oth[5][0], td_oth[5][1], td_oth[5][2]);
}
