// botlib_aim.c -- humanlike aim, perception, and combat movement.
//
// Implements the three-stage pipeline described in doc/bots-spec.md:
//   1. Perception: bots track enemies through a snapshot ring buffer and
//      perceive the world percept_delay seconds in the past; a per-engagement
//      reaction delay (ex-Gaussian) gates the first shot.
//   2. Error: an aim-focus cone shrinks with time-on-target; error offsets are
//      re-rolled on a slow clock (never per frame) plus OU micro-jitter.
//   3. Actuation: an under-damped spring/damper drives the view angles, and
//      firing is gated on the view actually covering the target (hysteresis).
// Plus a dodge state machine so engaged bots stop walking their nav path.
//
// Everything is toggled by the bot_aim cvar (1 = on, 0 = legacy behavior).

#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

#define BOT_AIM_LOS_GRACE 2.0f   // seconds an engagement survives without line of sight

// bot_view bits (v5 view); 0 leaves every path and the random stream as in v1.7
#define VW_PLACE 1
#define VW_TURN 2
#define VW_TRACK 4
#define VW_SUPPRESS 8
#define VW_DEBUG 16
#define VW_LOOK 32
static int BOTLIB_VW(int bit)
{
	return bot_view && ((int)bot_view->value & bit);
}
// bot_sight bits (v5 view before the fight); 0 leaves every path and the random stream as with bot_view alone
#define SG_PLACE 1
#define SG_TEAM 2
#define SG_STICK 4	// with 2: the cue follows the newest call about its enemy and snaps to a corner only within 12 deg
#define SG_LAST 8	// the spot an enemy was last seen at keeps the look for 6 s, not 3 (from 3 s on not behind a moving bot)
#define SG_HOLD 16	// holding: the placement always picks (no random sight-bearing draws, the hold driver's look only without a bearing)
#define SG_HEAD 32	// with 1, a moving bot's placement prefers bearings near its heading: score / (1 + (off heading / 60)^2)
#define SG_STAT 128	// with bot_view 16: VIEWDBG gate sight, the scorecard's first-sight offset by look source (no effect on play)
static int BOTLIB_SG(int bit)
{
	return bot_sight && ((int)bot_sight->value & bit) && BOTLIB_VW(VW_PLACE);
}
// bot_fire bits (v5.1, when and where bots shoot and look); 0 leaves every path and the random stream as in v5.0.
// People's numbers are from an/blind.py of the v51fire test (gate pickups of urban2, campsite, tokyo, wfall).
#define FI_TRAIL 1		// with bot_view 8: the corner burst after losing sight ends by people's time past the loss, not at half the magazine
#define FI_BELIEF 2		// bursts at the spot the bot believes an enemy is at (own last sight, a sound, a call) when its view is on it
#define FI_CORNER 4		// the last-seen look on a spot behind a near wall turns to the sight-table corner next to it; with 2 that corner is fired at
#define FI_EARLY 8		// first shots after a fresh sight leave before the view has settled (spray weapons; by the aim skill)
#define FI_PLACE 16		// first-sight offset: the placement closes its last 45 deg faster, heard spots snap to corners, holds keep their own last sight
#define FI_WANDER 32	// between bursts the view wanders around the target (bot_fire_wander); with bot_view 4 that piece's wander is scaled up instead
#define FI_STAND 64		// a spray gun's fight crouch ends when the trigger goes up (BOTLIB_AIM_FireCrouchRelease)
#define FI_STANDNOW 128	// with 64: on the frame the trigger goes up, not once the weapon's firing state has ended
enum { FIS_LAST, FIS_HEARD, FIS_CUE, FIS_CORNER, FIS_NUM };
static cvar_t *bot_fire, *bot_fire_rate, *bot_fire_early, *bot_fire_react, *bot_fire_wander, *bot_fire_wander_far, *bot_fire_floor;
static int BOTLIB_FI(int bit)
{
	if (!bot_fire)
	{
		bot_fire = gi.cvar("bot_fire", "0", 0);	// bits, see FI_*; 0 = v5.0
		bot_fire_rate = gi.cvar("bot_fire_rate", "0.35", 0);	// bit 2: chance a frame with the view on a believed spot starts a burst
		bot_fire_early = gi.cvar("bot_fire_early", "110", 0);	// bit 8: first-shot cone, the half width a target this many units wide would have
		bot_fire_react = gi.cvar("bot_fire_react", "0.08", 0);	// bit 8: s the first shot may leave before the reaction is done (x 0.5-1.5 by aim skill)
		bot_fire_wander = gi.cvar("bot_fire_wander", "2", 0);	// bit 32: wander output gain with the trigger up
		bot_fire_wander_far = gi.cvar("bot_fire_wander_far", "0.5", 0);
		bot_fire_floor = gi.cvar("bot_fire_floor", "8", 0);	// bits 1 and 2: rifle rounds a blind burst never spends below (pistols half), 0 = to empty	// bit 32: with the trigger up the wander keeps this share of its size past 800 u
	}
	return (int)bot_fire->value & bit;
}
static int BOTLIB_AIM_FIFloor(qboolean pistol);
// The placement reads people's look modes with bot_view 32 (bot_view_lookdir). bot_sight 1 keeps the sight bearings: at the
// bots' first sights the top bearing of the cell the bot is at (within 120 deg of a mover's heading) is 15 deg from the
// enemy when moving, 26 when holding; people's top look mode 19 and 47 (an/ blocks of the v5sight test)
static int BOTLIB_PL_LOOK(void)
{
	return BOTLIB_VW(VW_LOOK);
}
// What drove the view (VIEWDBG)
enum { VS_OTHER, VS_FIGHT, VS_ONSET, VS_FORCED, VS_DMG, VS_LAST, VS_HEARD, VS_INTEL, VS_HEAD, VS_FIXED, VS_WRITER, VS_NEAR, VS_PLACE, VS_SUP, VS_CUE, VS_NUM };
#define VR_YIELD_ 10	// botlib_vhead.c's last reason (VR_YIELD)
static const char* const vs_name[VS_NUM] = { "other", "fight", "onset", "forced", "dmg", "lastseen", "heard", "intel", "head", "sightfix", "writer", "near", "place", "suppress", "teamcue" };
extern const float *node_hum_danger_public;   // botlib_human.c: per-node kill-zone danger [0,1] or NULL
// Fresh acquisitions by kind (rifle, sniper scoped, sniper unscoped) and time to the first fire-ok (#252)
static int acq_n[3], acq_ok[3], acq_ok1[3], acq_ok3[3], acq_lat[3], acq_zoomblock, acq_next, acq_trav[2];

// Dodge states
enum
{
	DODGE_NONE,
	DODGE_STRAFE_L,
	DODGE_STRAFE_R,
	DODGE_BACK,
	DODGE_FORWARD,
	DODGE_HOLD,
	DODGE_COVER,	// break line of sight: path to a nearby node the enemy can't see
	DODGE_PEEK,		// come back out to where the fight was
	DODGE_REGAIN,	// lost sight: move to a nearby node that can see the enemy's last position
	DODGE_APPROACH,	// long range: close the distance along a PATH (straight-line forward walks into walls)
	DODGE_NUM_STATES
};

// Nearest reachable node (within radius) that CAN see the enemy.
static int BOTLIB_AIM_FindSightline(edict_t* self, edict_t* enemy, float radius)
{
	vec3_t enemy_eyes;
	VectorCopy(enemy->s.origin, enemy_eyes);
	enemy_eyes[2] += enemy->viewheight;
	int best = INVALID;
	float best_d = 1e30f;
	int checked = 0;
	for (int i = 0; i < numnodes && checked < 400; i++)
	{
		if (!nodes[i].inuse) continue;
		if (nodes[i].type == NODE_WATER || nodes[i].type == NODE_LADDER || nodes[i].type == NODE_LADDER_UP || nodes[i].type == NODE_LADDER_DOWN) continue;
		float d = VectorDistance(self->s.origin, nodes[i].origin);
		if (d > radius || d < 32.f) continue;
		if (node_hum_danger_public && node_hum_danger_public[i] > 0.6f) continue;
		checked++;
		vec3_t eyes;
		VectorCopy(nodes[i].origin, eyes);
		eyes[2] += 22;
		trace_t tr = gi.trace(eyes, NULL, NULL, enemy->s.origin, self, MASK_SHOT); // body, not just the head
		if (tr.fraction < 1.0f && tr.ent != enemy)
			continue; // still no clean shot from there
		if (d < best_d) { best_d = d; best = i; }
	}
	return best;
}

// Nearest reachable node (within radius) from which the enemy cannot be seen.
// Prefers nodes close to us that don't move us much closer to the enemy.
static int BOTLIB_AIM_FindCoverFrom(edict_t* self, edict_t* enemy, vec3_t enemy_org, vec3_t enemy_eyes, float radius)
{
	float cur_dist = VectorDistance(self->s.origin, enemy_org);
	int best = INVALID;
	float best_score = 1e30f;
	int checked = 0;

	for (int i = 0; i < numnodes && checked < 400; i++)
	{
		if (!nodes[i].inuse) continue;
		if (nodes[i].type == NODE_WATER || nodes[i].type == NODE_LADDER || nodes[i].type == NODE_LADDER_UP || nodes[i].type == NODE_LADDER_DOWN) continue;
		float d = VectorDistance(self->s.origin, nodes[i].origin);
		if (d > radius || d < 48.f) continue;
		if (node_hum_danger_public && node_hum_danger_public[i] > 0.5f) continue; // not into a kill zone
		checked++;

		vec3_t eyes;
		VectorCopy(nodes[i].origin, eyes);
		eyes[2] += 22;
		trace_t tr = gi.trace(eyes, NULL, NULL, enemy_eyes, self, MASK_SHOT);
		if (tr.fraction == 1.0f || tr.ent == enemy)
			continue; // enemy can still see this spot

		float ed = VectorDistance(nodes[i].origin, enemy_org);
		float score = d + (ed < cur_dist ? (cur_dist - ed) * 0.8f : 0.f);
		if (score < best_score) { best_score = score; best = i; }
	}
	return best;
}

static int BOTLIB_AIM_FindCover(edict_t* self, edict_t* enemy, float radius)
{
	vec3_t enemy_eyes;
	VectorCopy(enemy->s.origin, enemy_eyes);
	enemy_eyes[2] += enemy->viewheight;
	return BOTLIB_AIM_FindCoverFrom(self, enemy, enemy->s.origin, enemy_eyes, radius);
}

// ===========================================================================
// Math helpers
// ===========================================================================

// Standard normal via Box-Muller
static float BOTLIB_AIM_Gaussian(void)
{
	float u1 = ((float)rand() + 1.f) / ((float)RAND_MAX + 2.f); // (0,1)
	float u2 = (float)rand() / (float)RAND_MAX;
	return sqrtf(-2.f * logf(u1)) * cosf(2.f * M_PI * u2);
}

// Map skill [-1,1] to [0,1]
static float BOTLIB_AIM_Skill01(float x)
{
	if (x < -1.f) x = -1.f;
	if (x > 1.f) x = 1.f;
	return (x + 1.f) * 0.5f;
}

// Shortest signed angular difference a-b, in [-180,180)
static float BOTLIB_AIM_AngleDiff(float a, float b)
{
	float d = anglemod(a - b);
	if (d >= 180.f)
		d -= 360.f;
	return d;
}

// ===========================================================================
// Profile
// ===========================================================================

// bot_view_file: the persona's own view habits beyond its rating, from the styles table of people's games: track_m
// scales the on-target lag and wander (the person's tracking offset relative to people of the same skill), sup_m the
// suppression burst (their share of shots without sight relative to the median). Read once per file name.
#define VIEW_PERSONA_MAX 256
static struct { char name[32]; float track_m, sup_m; } view_persona[VIEW_PERSONA_MAX];
static int view_persona_n = -1;
static char view_persona_path[MAX_OSPATH];

static void BOTLIB_AIM_ViewPersona(edict_t* bot)
{
	bot_aim_state_t* a = &bot->bot.aim;
	a->vw_track_m = a->vw_sup_m = 1.f;
	if (!BOTLIB_VW(VW_TRACK | VW_SUPPRESS) || !bot_view_file || !bot_view_file->string[0] || !bot->client)
		return;
	if (view_persona_n < 0 || strcmp(view_persona_path, bot_view_file->string))
	{
		Q_strlcpy(view_persona_path, bot_view_file->string, sizeof(view_persona_path));
		view_persona_n = 0;
		FILE* f = fopen(view_persona_path, "r");
		char line[256];
		while (f && view_persona_n < VIEW_PERSONA_MAX && fgets(line, sizeof(line), f))
		{
			if (line[0] == '#')
				continue;
			if (sscanf(line, "%31s %f %f", view_persona[view_persona_n].name, &view_persona[view_persona_n].track_m, &view_persona[view_persona_n].sup_m) == 3)
				view_persona_n++;
		}
		if (f)
			fclose(f);
		gi.dprintf("BOTLIB_AIM VIEWFILE %d personas from %s\n", view_persona_n, view_persona_path);
	}
	for (int i = 0; i < view_persona_n; i++)
		if (!Q_stricmp(view_persona[i].name, practice_on ? PRACTICE_NameOf(bot) : bot->client->pers.netname))
		{
			a->vw_track_m = fminf(fmaxf(view_persona[i].track_m, 0.5f), 2.f);
			a->vw_sup_m = fminf(fmaxf(view_persona[i].sup_m, 0.3f), 2.f);
			return;
		}
}

void BOTLIB_AIM_InitProfile(edict_t* bot)
{
	bot_aim_state_t* a = &bot->bot.aim;
	if (practice_on)
		PRACTICE_Skill(bot);
	float sa = BOTLIB_AIM_Skill01(bot->bot.skill.aim);
	float sr = BOTLIB_AIM_Skill01(bot->bot.skill.reaction);

	memset(a, 0, sizeof(*a));

	a->fd_aggr = 0.85f + 0.3f * random();
	a->fd_pat = 0.8f + 0.5f * random();

	a->percept_delay = 0.18f - 0.10f * sr;	// 180ms -> 80ms
	a->react_mu = 0.32f - 0.17f * sr;		// 320ms -> 150ms
	a->react_sigma = 0.06f - 0.03f * sr;
	a->react_tau = 0.14f - 0.08f * sr;

	a->focus_initial = 5.0f - 3.0f * sa;	// 5 deg -> 2 deg
	a->focus_rate = 1.5f + 2.5f * sa;		// 1.5/s -> 4/s
	a->err_interval = 0.8f - 0.4f * sa;		// 800ms -> 400ms

	// Integrated in sub-steps (see BOTLIB_AIM_SpringAxis): k sets settle time
	// (~0.4 s -> ~0.25 s), zeta close to critical so a flick overshoots a
	// little once and stops -- not the back-and-forth of an under-damped
	// spring sampled at 10 Hz.
	a->spring_k = 60.f + 80.f * sa;		// settle ~0.4 s -> ~0.28 s
	a->spring_zeta = 0.62f + 0.16f * random();	// human flicks overshoot ~10% (demo overshoot p50 3 deg on 33 deg)
	a->recoil_comp = 0.55f + 0.3f * sa + 0.1f * (random() - 0.5f);	// how much of the M4 climb it pulls down against
	a->turn_max = 170.f + 330.f * sa;		// deg/s (demo flick peak median 200, p90 500)

	if (bot->bot.skill.difficulty > 0)	// bot_difficulty (#236); off leaves the scales 0 = unused
	{
		float rs, rc;
		BOTLIB_SKILL_DifficultyScales(bot->bot.skill.difficulty, bot->bot.skill.diff_hard, &rs, &a->err_close, &a->err_far, &a->diff_crouch, &rc);
		if (a->diff_crouch >= 1.f)
			a->diff_crouch = 0;	// crouch through every burst as with the level off, without a roll
		a->recoil_comp *= rc;
		a->react_mu *= rs;
		a->react_sigma *= rs;
		a->react_tau *= rs;
		if (bot_debug->value)
			gi.dprintf("%s difficulty %.2f: aim %.2f reaction %.2f, react x%.2f err x%.2f/%.2f crouch %.2f recoil x%.2f\n", bot->client->pers.netname,
				bot->bot.skill.difficulty, sa, sr, rs, a->err_close, a->err_far, a->diff_crouch, rc);
	}

	if (practice_on)
		PRACTICE_Profile(bot);
	BOTLIB_AIM_ViewPersona(bot);
	if (bot_debug->value)
		gi.dprintf("%s aim profile: delay %.0fms react %.0f+-%.0f/%.0fms cone %.1fdeg rate %.1f/s k %.0f vmax %.0f\n",
			bot->client->pers.netname, a->percept_delay * 1000, a->react_mu * 1000,
			a->react_sigma * 1000, a->react_tau * 1000, a->focus_initial, a->focus_rate,
			a->spring_k, a->turn_max);
}

// 1 at ACTION fading to 0 after 4 s: players are primed for the first contact
static float BOTLIB_AIM_OpeningPrime(void)
{
	if (!teamplay->value || !team_round_going || lights_camera_action > 0)
		return 0.f;
	float t = BOTLIB_TAC_SecondsSinceAction();
	return t < 4.0f ? 1.f - fmaxf(t, 0.f) / 4.0f : 0.f;
}

// Ex-Gaussian reaction sample, scaled by the bot_reaction cvar (0.5 = neutral)
static float BOTLIB_AIM_SampleReaction(bot_aim_state_t* a)
{
	float u = ((float)rand() + 1.f) / ((float)RAND_MAX + 2.f);
	float r = a->react_mu + BOTLIB_AIM_Gaussian() * a->react_sigma - a->react_tau * logf(u);

	if (bot_reaction->value > 0)
		r *= bot_reaction->value / 0.5f;

	r *= 1.f - 0.3f * BOTLIB_AIM_OpeningPrime();

	if (r < 0.10f) r = 0.10f;
	if (r > 1.2f) r = 1.2f;
	return r;
}

// ===========================================================================
// Stage 1 -- Perception
// ===========================================================================

static qboolean BOTLIB_AIM_IsSpray(gitem_t* wpn);

static void BOTLIB_AIM_ResetEngagement(edict_t* self, edict_t* enemy)
{
	bot_aim_state_t* a = &self->bot.aim;

	float since_prev = (level.framenum - a->prev_target_frame) * FRAMETIME;
	float since_seen = (level.framenum - a->last_seen_frame) * FRAMETIME;
	qboolean reacquire = (enemy && enemy == a->prev_target && since_prev < 1.5f);
	qboolean flick = (enemy && !reacquire && a->last_seen_frame && since_seen < 1.0f);
	float old_focus = a->focus_time;

	if (enemy && a->fs_active && a->percept_enemy != enemy)
		a->fs_switches++;
	if (enemy)
		a->switch_frame = level.framenum;
	a->percept_enemy = enemy;
	a->aim_onset_frame = 0;
	a->snap_head = 0;
	a->snap_count = 0;
	a->focus_time = enemy ? BOTLIB_AIM_OpeningPrime() * 0.35f : 0;
	if (reacquire && old_focus * 0.5f > a->focus_time)
		a->focus_time = old_focus * 0.5f;
	a->err_next_frame = 0;
	a->engaged = (enemy != NULL);
	if (enemy && !reacquire)
		a->aim_hb = fmaxf(-16.f, fminf(2.f, -6.f + 6.f * BOTLIB_AIM_Gaussian()));
	a->cmd_valid = false;
	a->prev_target_valid = false;
	a->dodge_state = DODGE_NONE;
	a->dodge_next_frame = 0;
	a->dodge_jumped = false;
	a->cover_node = INVALID;
	a->tr_vmax = 0.f;
	if (self->health > 0) a->last_health = self->health;

	if (enemy)
	{
		float react;
		if (reacquire)
			react = 0.03f + 0.05f * random();
		else if (flick)
			react = 0.08f + 0.07f * random();
		else
		{
			react = BOTLIB_AIM_SampleReaction(a);
			// Enemy shows up where the bot is already looking (a held angle):
			// the crosshair is on them, only recognition is left
			vec3_t fwd, to, eyes;
			AngleVectors(self->client->v_angle, fwd, NULL, NULL);
			VectorCopy(self->s.origin, eyes);
			eyes[2] += self->viewheight;
			VectorSubtract(enemy->s.origin, eyes, to);
			VectorNormalize(to);
			float off = RAD2DEG(acosf(fmaxf(-1.f, fminf(1.f, DotProduct(fwd, to)))));
			if (off < 35.f)
			{
				float f = off < 15.f ? 0.35f : 0.35f + 0.65f * (off - 15.f) / 20.f;
				react = fmaxf(0.07f + 0.05f * random(), react * f);
			}
			// Humans start the turn ~0.1-0.3 s after the enemy shows, longer the further it is off the view (demos: residual angle still ~90% after 0.2 s on a 33 deg turn)
			if (off >= 15.f)
			{
				float onset = fminf(0.32f, 0.10f + 0.004f * (off - 15.f)) * (0.25f + 0.4f * random());
				a->aim_onset_frame = level.framenum + (int)(onset * HZ + 0.5f);
			}
			if (off < 35.f)
			{
				if (off < 12.f && !BOTLIB_AIM_IsSpray(self->client->weapon))
					a->focus_time = fmaxf(a->focus_time, 0.3f);
			}
			// bot_view 2: the flick toward a new enemy runs at the human main sequence for its size (full-rate input,
			// fullrate.md: peak = 30 A^0.65 deg/s, 5-90 deg), not at one turn cap for every size
			if (BOTLIB_VW(VW_TURN) && off >= 5.f && self->client->weapon != FindItemByNum(SNIPER_NUM))	// the rifle's flick stays v1.7's
				a->tr_vmax = fminf(fmaxf(30.f * powf(fminf(off, 150.f), 0.65f) * expf(0.2f * BOTLIB_AIM_Gaussian()), 120.f), 900.f);
		}
		a->react_done_frame = level.framenum + (int)(react * HZ);
		a->acq_frame = 0;
		if (!reacquire)
			a->fi_acq_frame = level.framenum;
		if (!reacquire)
		{
			a->acq_frame = level.framenum;
			a->acq_kind = self->client->weapon != FindItemByNum(SNIPER_NUM) ? 0 :
				(self->client->resp.sniper_mode != SNIPER_1X && self->client->desired_fov != 90 ? 1 : 2);
			acq_n[a->acq_kind]++;
		}
		if (a->heard_pending && a->heard_who == enemy)
		{
			a->heard_pending = false;
			if (level.framenum - a->heard_frame <= 3 * HZ && bot_debug->value)
				gi.dprintf("%s saw %s %.1fs after hearing %s\n", self->client->pers.netname, enemy->client ? enemy->client->pers.netname : "?",
					(level.framenum - a->heard_frame) * FRAMETIME, "it");
		}
		if (bot_debug->value)
			gi.dprintf("%s acquired %s, reaction %.0fms\n", self->client->pers.netname,
				enemy->client ? enemy->client->pers.netname : "?", react * 1000);
	}
}

// A hit from an attacker the bot is not looking at: the view turns toward the
// damage direction after a human latency (0.2-0.4 s), the bearing is only
// roughly known and now and then the first glance goes the wrong way. The
// team learns the (fuzzy) position as a contact.
static void BOTLIB_AIM_DamageDir(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	int hp = self->health;
	int drop = a->dmg_hp - hp;
	edict_t* att = self->client->attacker;

	a->dmg_hp = hp;
	if (hp <= 0 || drop < 5 || self->client->push_timeout < 46 || !att || att == self || !att->inuse || !att->client ||
		att->health <= 0 || !ACEAI_IsEnemy(self, att))
		return;

	vec3_t eye, to, fwd;
	VectorCopy(self->s.origin, eye);
	eye[2] += self->viewheight;
	VectorSubtract(att->s.origin, eye, to);
	float dist = VectorNormalize(to);
	AngleVectors(self->client->v_angle, fwd, NULL, NULL);
	float off = RAD2DEG(acosf(fmaxf(-1.f, fminf(1.f, DotProduct(fwd, to)))));
	qboolean in_view = (self->bot.see_enemies && self->enemy == att) ||
		(off < 50.f && gi.trace(eye, NULL, NULL, att->s.origin, self, MASK_SHOT).ent == att);
	if (in_view || level.framenum - a->dmg_frame < HZ)
		return;

	float bearing = RAD2DEG(atan2f(to[1], to[0]));
	a->dmg_hit_yaw = self->s.angles[YAW];
	a->dmg_yaw = bearing + BOTLIB_AIM_Gaussian() * 15.f;
	a->dmg_wrong = (random() < 0.15f);
	a->dmg_frame = level.framenum;
	a->dmg_look_frame = level.framenum + (int)((0.2f + 0.2f * random()) * HZ + 0.5f);
	a->dmg_look_until = a->dmg_look_frame + (int)((1.2f + 0.8f * random()) * HZ);
	a->dmg_who = att;
	a->dmg_sighted = false;

	if (teamplay->value && self->client->resp.team)
	{
		vec3_t fuzzy;
		float ang = random() * 2.f * M_PI, o = dist * (0.1f + 0.1f * random());
		fuzzy[0] = att->s.origin[0] + cosf(ang) * o;
		fuzzy[1] = att->s.origin[1] + sinf(ang) * o;
		fuzzy[2] = att->s.origin[2];
		BOTLIB_TAC_Contact(self->client->resp.team, fuzzy);
		BOTLIB_ModelHuntContact(self->client->resp.team, att, fuzzy, BOTLIB_HUNT_HIT);
	}
	if (bot_debug->value)
		gi.dprintf("%s DMGDIR hit by %s from %.0f deg off the view, %.0fu, turns in %.0fms%s\n", self->client->pers.netname,
			att->client->pers.netname, off, dist, (a->dmg_look_frame - level.framenum) * 100.f, a->dmg_wrong ? " (wrong way first)" : "");
}

// Called every think, right after BOTLIB_FindEnemy. Maintains the snapshot
// ring and engagement bookkeeping.
void BOTLIB_AIM_Perceive(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	edict_t* e = self->enemy;

	if (!bot_aim->value)
		return;

	BOTLIB_AIM_DamageDir(self);
	if (a->dmg_who && !a->dmg_sighted && self->bot.see_enemies && e == a->dmg_who)
	{
		a->dmg_sighted = true;
		if (bot_debug->value)
			gi.dprintf("%s DMGDIR sights %s %.0fms after the hit\n", self->client->pers.netname, e->client ? e->client->pers.netname : "?",
				(level.framenum - a->dmg_frame) * 100.f);
	}

	// Lights/camera/action is the positioning phase: nobody can move and
	// nobody is "in a fight" yet. Don't latch onto enemies seen across the map
	// (that turned the opening into a beeline at ACTION).
	if (teamplay->value && lights_camera_action > 0)
	{
		a->percept_enemy = NULL;
		a->engaged = false;
		a->cmd_valid = false;
		a->prev_target_valid = false;
		a->yaw_vel = a->pitch_vel = 0;
		return;
	}

	if (!e || !e->client)
	{
		// Sight lost this frame. Keep the engagement alive for a grace period
		// (the enemy is usually right back a frame or two later); only then
		// fully disengage.
		if (a->engaged && a->percept_enemy && a->percept_enemy->inuse &&
			(level.framenum - a->last_seen_frame) * FRAMETIME <= BOT_AIM_LOS_GRACE)
			return;
		a->percept_enemy = NULL;
		a->engaged = false;
		a->cmd_valid = false;
		a->prev_target_valid = false;
		a->yaw_vel = a->pitch_vel = 0;
		return;
	}

	if (self->bot.see_enemies)
	{
		int gap = level.framenum - a->last_seen_frame;

		if (a->percept_enemy != e)
		{
			// New target: engagement reset (cheap if re-acquired or already in a fight)
			if (a->percept_enemy && a->percept_enemy->inuse)
			{
				a->prev_target = a->percept_enemy;
				a->prev_target_frame = a->last_seen_frame;
			}
			BOTLIB_AIM_ResetEngagement(self, e);
		}
		else if (a->last_seen_frame && gap * FRAMETIME > BOT_AIM_LOS_GRACE)
		{
			// Sight regained after a long gap: treat as a fresh engagement
			BOTLIB_AIM_ResetEngagement(self, e);
		}
		else if (a->last_seen_frame && gap > 1)
		{
			// Short blink (enemy ducked behind cover): near-free re-acquire
			if (level.framenum >= a->react_done_frame)
				a->react_done_frame = level.framenum + (int)((0.03f + 0.05f * random()) * HZ);
			a->focus_time *= 0.7f;
		}

		// Push a snapshot of what the bot can currently see
		a->snap_head = (a->snap_head + 1) % BOT_AIM_SNAPSHOTS;
		VectorCopy(e->s.origin, a->snap_org[a->snap_head]);
		VectorCopy(e->velocity, a->snap_vel[a->snap_head]);
		a->snap_frame[a->snap_head] = level.framenum;
		if (a->snap_count < BOT_AIM_SNAPSHOTS)
			a->snap_count++;
		a->last_seen_frame = level.framenum;
		a->contact_enemy = e;
		a->engaged = true;
	}
}

// The enemy state as the bot perceives it: percept_delay seconds in the past,
// interpolated between ring snapshots. Falls back to the oldest snapshot when
// the engagement is younger than the delay (the bot aims where the enemy
// entered its awareness).
static void BOTLIB_AIM_PerceivedState(edict_t* self, vec3_t out_org, vec3_t out_vel)
{
	bot_aim_state_t* a = &self->bot.aim;
	// Up close the target sweeps across the view: no perception lag there
	float close = 0.f;
	if (a->percept_enemy)
		close = fmaxf(0.f, fminf(1.f, (300.f - VectorDistance(self->s.origin, a->percept_enemy->s.origin)) / 200.f));
	float want = (float)level.framenum - a->percept_delay * (1.f - 0.8f * close) * HZ;
	int newer = -1, older = -1;

	if (a->snap_count == 0)
	{
		// Shouldn't happen while engaged, but stay safe
		edict_t *e = a->percept_enemy ? a->percept_enemy : self->enemy;
		VectorCopy(e->s.origin, out_org);
		VectorCopy(e->velocity, out_vel);
		return;
	}

	for (int i = 0; i < a->snap_count; i++)
	{
		int idx = (a->snap_head - i + BOT_AIM_SNAPSHOTS) % BOT_AIM_SNAPSHOTS;
		if ((float)a->snap_frame[idx] >= want)
			newer = idx;
		else
		{
			older = idx;
			break;
		}
	}

	if (older == -1)
	{
		// Whole buffer is newer than the wanted time: use the oldest entry
		int idx = (a->snap_head - (a->snap_count - 1) + BOT_AIM_SNAPSHOTS) % BOT_AIM_SNAPSHOTS;
		VectorCopy(a->snap_org[idx], out_org);
		VectorCopy(a->snap_vel[idx], out_vel);
		return;
	}
	if (newer == -1)
	{
		VectorCopy(a->snap_org[a->snap_head], out_org);
		VectorCopy(a->snap_vel[a->snap_head], out_vel);
		return;
	}

	float span = (float)(a->snap_frame[newer] - a->snap_frame[older]);
	float frac = span > 0 ? ((want - (float)a->snap_frame[older]) / span) : 0.f;
	if (frac < 0) frac = 0;
	if (frac > 1) frac = 1;

	for (int j = 0; j < 3; j++)
	{
		out_org[j] = a->snap_org[older][j] + frac * (a->snap_org[newer][j] - a->snap_org[older][j]);
		out_vel[j] = a->snap_vel[older][j] + frac * (a->snap_vel[newer][j] - a->snap_vel[older][j]);
	}
}

// ===========================================================================
// Stage 2 -- Target point & error
// ===========================================================================

static qboolean BOTLIB_AIM_IsSpray(gitem_t* wpn)
{
	return wpn == FindItemByNum(M4_NUM) || wpn == FindItemByNum(MP5_NUM) ||
		wpn == FindItemByNum(MK23_NUM) || wpn == FindItemByNum(DUAL_NUM);
}

// bot_difficulty: aim error multiplier, err_close up to 400u to err_far from 900u
static float BOTLIB_AIM_DiffErr(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	if (!a->percept_enemy)
		return a->err_far;
	float t = (VectorDistance(self->s.origin, a->percept_enemy->s.origin) - 400.f) / 500.f;
	t = t < 0.f ? 0.f : (t > 1.f ? 1.f : t);
	return a->err_close + t * (a->err_far - a->err_close);
}

// bot_aimrange: a fixed angular error makes the linear miss grow with
// distance, so bots out-hit humans close and fall far behind at range (#213:
// M4 hits/shot bot vs human 37/28% <600u, 3/8% 1500u+). Humans steady
// their aim at range and spray looser up close. Under hit~1/sigma^2 the
// human bands imply sigma x1.15 at <=400u, 1.0 at 700u, 0.75 at 1100u,
// 0.6 at 1600u+; the server's own spread is untouched, so this stays short
// of the human curve at range. Strength 0 returns exactly 1.
static float BOTLIB_AIM_RangeScale(edict_t* self)
{
	float s = bot_aimrange->value;
	bot_aim_state_t* a = &self->bot.aim;
	if (s <= 0.f || s >= 3.f || !a->percept_enemy)
		return 1.f;
	static const float d[] = { 400.f, 700.f, 1100.f, 1600.f };
	static const float f[] = { 1.15f, 1.0f, 0.75f, 0.6f };
	float dist = VectorDistance(self->s.origin, a->percept_enemy->s.origin);
	if (s >= 2.f)
	{
		// Mode 2: up close the target is wide and bots out-hit humans
		// (37/28% <600u); x1.5 there did not move it in a bot_aimlog match,
		// so x2. Past 900u mode 1's steadier curve, which only pays off once
		// the M4 bursts (fire gate) stop the recoil climb.
		static const float d2[] = { 300.f, 600.f, 900.f, 1100.f, 1600.f };
		static const float f2[] = { 2.0f, 1.6f, 1.0f, 0.75f, 0.6f };
		if (dist <= d2[0])
			return f2[0];
		for (int i = 1; i < 5; i++)
			if (dist <= d2[i])
				return f2[i - 1] + (f2[i] - f2[i - 1]) * (dist - d2[i - 1]) / (d2[i] - d2[i - 1]);
		return f2[4];
	}
	float m = f[3];
	if (dist <= d[0])
		m = f[0];
	else
		for (int i = 1; i < 4; i++)
			if (dist <= d[i])
			{
				m = f[i - 1] + (f[i] - f[i - 1]) * (dist - d[i - 1]) / (d[i] - d[i - 1]);
				break;
			}
	if (s > 1.f) s = 1.f;
	return 1.f + s * (m - 1.f);
}

// bot_aimrange 3: the M4 climb the bot only partly pulls down (55-85%) is
// the main long-range miss (bot_aimlog: pitch bias grows with shot index
// past 1000u). Humans hold a long burst down harder than a close spray, so
// past 600u the pull-down moves toward full, reaching it at 900u. Close
// range and every other error term are untouched.
static float BOTLIB_AIM_RecoilComp(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	if (bot_aimrange->value < 3.f || !a->percept_enemy)
		return a->recoil_comp;
	float t = (VectorDistance(self->s.origin, a->percept_enemy->s.origin) - 600.f) / 300.f;
	if (t <= 0.f)
		return a->recoil_comp;
	if (t > 1.f) t = 1.f;
	return a->recoil_comp + t * (1.f - a->recoil_comp);
}

// bot_aimshape: 1 under 600u fading to 0 at 900u, where bots out-hit humans and a miss can move sideways without a gain
static int shape_stat[4];	// shots pulled down in full, wander frames reshaped, reversals perceived, frames aimed on the old motion
static float BOTLIB_AIM_ShapeNear(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	if (!a->percept_enemy)
		return 0.f;
	float d = VectorDistance(self->s.origin, a->percept_enemy->s.origin);
	return d <= 600.f ? 1.f : (d >= 900.f ? 0.f : (900.f - d) / 300.f);
}

static int BOTLIB_AIM_Shape(void)
{
	return bot_aimshape ? (int)bot_aimshape->value : 0;
}

// bot_aimshape 4: a human's pursuit follows a target's change of direction about 0.15 s late, then catches up; the bot's
// perceived state re-leads at once (up close its perception delay is cut by 80%), so a sideways juke never fools it.
// After a perceived reversal the aim point keeps the old motion for the latency and returns over the same time.
#define SHAPE_PURSUIT_LAT 0.15f
static void BOTLIB_AIM_ShapeReversal(edict_t* self, const vec3_t p_org, const vec3_t p_vel, vec3_t out)
{
	bot_aim_state_t* a = &self->bot.aim;
	float rx = p_org[0] - self->s.origin[0], ry = p_org[1] - self->s.origin[1], d = sqrtf(rx * rx + ry * ry);
	if (d < 1.f)
		return;
	float vlat = (-ry * p_vel[0] + rx * p_vel[1]) / d;
	if (fabsf(vlat) >= 100.f && fabsf(a->shape_vlat) >= 100.f && vlat * a->shape_vlat < 0.f &&
		(!a->shape_rev_frame || level.framenum - a->shape_rev_frame > (int)(2.f * SHAPE_PURSUIT_LAT * HZ)))
	{
		a->shape_rev_frame = level.framenum;
		VectorCopy(a->shape_vel, a->shape_rev_vel);
		shape_stat[2]++;
	}
	if (fabsf(vlat) >= 100.f)
		a->shape_vlat = vlat;
	VectorCopy(p_vel, a->shape_vel);
	if (!a->shape_rev_frame)
		return;
	float el = (level.framenum - a->shape_rev_frame) * FRAMETIME;
	if (el >= 2.f * SHAPE_PURSUIT_LAT)
		return;
	float f = (el < SHAPE_PURSUIT_LAT ? el : 2.f * SHAPE_PURSUIT_LAT - el) * BOTLIB_AIM_ShapeNear(self);
	out[0] += (a->shape_rev_vel[0] - p_vel[0]) * f;
	out[1] += (a->shape_rev_vel[1] - p_vel[1]) * f;
	shape_stat[3]++;
}

// bot_aimrange 4: mode 3 plus a steadier yaw at range. With pitch bias fixed,
// 73-83% of M4 misses past 1000u went sideways (median 1.6 deg against a
// 0.5-0.8 deg half-width): the spray floor and wander are fixed angles.
// Humans hold a long shot steadier, so past 900u the yaw error shrinks to
// x0.6 at 1200u and x0.5 from 1600u. Pitch and close range are untouched.
static float BOTLIB_AIM_YawScale(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	if (bot_aimrange->value < 4.f || !a->percept_enemy || !BOTLIB_AIM_IsSpray(self->client->weapon))
		return 1.f;
	float dist = VectorDistance(self->s.origin, a->percept_enemy->s.origin);
	if (dist <= 900.f)
		return 1.f;
	if (dist <= 1200.f)
		return 1.f - 0.4f * (dist - 900.f) / 300.f;
	// mode 9: 1500u+ hits overshot humans (cloud2 13.6 vs 10.1%), hold x0.6
	if (bot_aimrange->value >= 9.f)
		return 0.6f;
	if (dist <= 1600.f)
		return 0.6f - 0.1f * (dist - 1200.f) / 400.f;
	return 0.5f;
}

// bot_aimrange 5: mode 4 plus a steadier pitch at range. With yaw steadier,
// 68-80% of M4 shots past 1500u left the body vertically (median 1.6 deg
// against a 0.9 deg half-height). Pitch error x1 to 1200u, x0.7 at 1500u,
// x0.5 from 1800u (spray weapons only).
static float BOTLIB_AIM_PitchScale(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	if (bot_aimrange->value < 5.f || !a->percept_enemy || !BOTLIB_AIM_IsSpray(self->client->weapon))
		return 1.f;
	float dist = VectorDistance(self->s.origin, a->percept_enemy->s.origin);
	if (dist <= 1200.f)
		return 1.f;
	if (dist <= 1500.f)
		return 1.f - 0.3f * (dist - 1200.f) / 300.f;
	if (bot_aimrange->value >= 9.f)
		return 0.7f;
	if (dist <= 1800.f)
	{
		float f = 0.7f - 0.2f * (dist - 1500.f) / 300.f;
		return bot_aimrange->value >= 6.f ? fmaxf(f, 0.6f) : f;
	}
	// mode 6: x0.5 took cloud2 past 1500u above human (11.5 vs 9.3%), so x0.6
	return bot_aimrange->value >= 6.f ? 0.6f : 0.5f;
}

// bot_aimrange 8 (#234): under 600u bots out-hit humans in every sub-band
// with mode 6's posture (cloud2 <600u 43 vs 31.6%), and mode 7's posture
// work raised it: the gap is tracking. Humans trail a fast lateral mover up
// close, so the aim lags by 0.05 s of the target's angular speed relative to
// the bot (capped at 10 deg), in full under 400u and fading out by 600u.
// Deterministic: no random draws.
static float BOTLIB_AIM_TrackLag(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	edict_t* e = a->percept_enemy;
	if (bot_aimrange->value < 8.f || !e || !BOTLIB_AIM_IsSpray(self->client->weapon))
		return 0.f;
	float rx = e->s.origin[0] - self->s.origin[0], ry = e->s.origin[1] - self->s.origin[1];
	float d2 = rx * rx + ry * ry, d = sqrtf(d2);
	if (d >= 600.f || d < 1.f)
		return 0.f;
	float vx = e->velocity[0] - self->velocity[0], vy = e->velocity[1] - self->velocity[1];
	float w = (rx * vy - ry * vx) / d2 * (180.f / M_PI);	// yaw rate of the line of sight, deg/s
	float tau = 0.05f, cap = 10.f;
	// mode 9: under 220u mode 8 still out-hit humans (cloud2 64/46 vs 55/34%),
	// so 0.08 s capped at 15 deg there, blending back to mode 8 by 300u.
	// mode 10: 220-400u was still above human (cloud2 32.8 vs 29.5%), so the
	// blend runs out to 400u
	float blend_end = bot_aimrange->value >= 10.f ? 400.f : 300.f;
	if (bot_aimrange->value >= 9.f && d < blend_end)
	{
		float t = d <= 220.f ? 1.f : (blend_end - d) / (blend_end - 220.f);
		tau += 0.03f * t, cap += 5.f * t;
	}
	float lag = tau * w;
	if (self->bot.skill.star_m > 0)
		lag *= self->bot.skill.star_m;	// bot_staraim
	if (lag > cap) lag = cap;
	if (lag < -cap) lag = -cap;
	return d <= 400.f ? lag : lag * (600.f - d) / 200.f;
}

// bot_aimunits D: a person misses with the M4 by about the same width at every distance, a bot by about the same angle, so it hits
// too much up close and too little far out (v186aim: M4 hits a shot, people .284 / .230 / .200 / .124 under 200, 200-400, 400-800
// and past 800 u, bots .414 / .276 / .193 / .111). The bot's own error (the slow error and the spray drift, both axes) is taken
// D / distance times, at least bot_aimunits_min and at most bot_aimunits_max. 0 = off. bot_aimunits_b, _min_b, _max_b, _pow_b: team 2's values, -1 = the same.
// bot_aimunits_pow p: (D / distance) to the power p, so the error is down at its floor sooner past D; 1 = as above.
static float BOTLIB_AIM_UnitScale(edict_t* self)
{
	static cvar_t *units, *units_b, *units_min, *units_max, *units_pow, *units_min_b, *units_max_b, *units_pow_b;
	if (!units)
	{
		units = gi.cvar("bot_aimunits", "0", 0);
		units_b = gi.cvar("bot_aimunits_b", "-1", 0);
		units_min = gi.cvar("bot_aimunits_min", "0.35", 0);
		units_max = gi.cvar("bot_aimunits_max", "5", 0);
		units_pow = gi.cvar("bot_aimunits_pow", "1", 0);
		units_min_b = gi.cvar("bot_aimunits_min_b", "-1", 0);
		units_max_b = gi.cvar("bot_aimunits_max_b", "-1", 0);
		units_pow_b = gi.cvar("bot_aimunits_pow_b", "-1", 0);
	}
	const edict_t* e = self->bot.aim.percept_enemy;
	const qboolean two = self->client->resp.team == TEAM2;
	const float d0 = two && units_b->value >= 0.f ? units_b->value : units->value;
	const float lo = two && units_min_b->value >= 0.f ? units_min_b->value : units_min->value;
	const float hi = two && units_max_b->value >= 0.f ? units_max_b->value : units_max->value;
	const float pw = two && units_pow_b->value >= 0.f ? units_pow_b->value : units_pow->value;
	if (d0 <= 0.f || !e || self->client->weapon != FindItemByNum(M4_NUM))
		return 1.f;
	const float dx = e->s.origin[0] - self->s.origin[0], dy = e->s.origin[1] - self->s.origin[1];
	float k = d0 / fmaxf(sqrtf(dx * dx + dy * dy), 1.f);
	if (pw > 0.f && pw != 1.f)
		k = powf(k, pw);
	return fmaxf(fminf(lo, 1.f), fminf(k, fmaxf(hi, 1.f)));
}

static void BOTLIB_AIM_UpdateErrors(edict_t* self, float dt)
{
	bot_aim_state_t* a = &self->bot.aim;

	// Partial exposure cannot build focus with bot_vispoints enabled.
	if (!bot_vispoints->value || a->vis_point == BOT_VIS_CHEST)
		a->focus_time += dt;

	// ...and drops when the target itself jumps across the view (flanked,
	// enemy teleports around a corner) -- not when *we* flick, or focus would
	// never build. prev_target_yaw is updated by BOTLIB_AIM_Think.
	if (a->prev_target_valid)
	{
		float target_rate = fabsf(BOTLIB_AIM_AngleDiff(a->cur_target_yaw, a->prev_target_yaw)) / dt;
		if (target_rate > 400.f)
			a->focus_time *= 0.25f;
	}

	// Flinch: taking a hit knocks focus back down
	if (self->client->push_timeout > 45 && a->focus_time > 0.3f)
		a->focus_time = 0.3f;

	float spread = a->focus_initial * expf(-a->focus_rate * a->focus_time);
	// nobody is pixel-perfect; with a spray weapon the first shots land loosely
	float floor_deg = BOTLIB_AIM_IsSpray(self->client->weapon) ? 1.8f * BOTLIB_AIM_RangeScale(self) : 0.3f;
	if (spread < floor_deg)
		spread = floor_deg;
	if (practice_on && self->client->weapon == FindItemByNum(SNIPER_NUM))
		spread *= PRACTICE_RifleErr(self, false);
	else if (a->err_close > 0)
		spread *= BOTLIB_AIM_DiffErr(self);
	if (self->bot.skill.star_m > 0)
		spread *= self->bot.skill.star_m;	// bot_staraim
	if (BOTLIB_CloneBits() & 2048)
		spread *= BOTLIB_CloneJumpErr(self);	// bot_clone 2048: part of the aim's error is in the jumps' landings

	// Slow-clock error re-roll -- never per frame. The new offset is a target
	// the current error glides toward over ~0.3 s: a human's aim point drifts,
	// it doesn't teleport, and a teleporting command kept the view "unsettled"
	// and the fire gate shut.
	if (level.framenum >= a->err_next_frame)
	{
		a->err_yaw_target = BOTLIB_AIM_Gaussian() * spread * BOTLIB_AIM_YawScale(self);
		a->err_pitch_target = BOTLIB_AIM_Gaussian() * spread * 0.7f * BOTLIB_AIM_PitchScale(self);
		a->err_next_frame = level.framenum + (int)(a->err_interval * (0.75f + 0.5f * random()) * HZ);
	}
	{
		float k = dt / 0.3f;
		if (k > 1.f) k = 1.f;
		a->err_yaw += (a->err_yaw_target - a->err_yaw) * k;
		a->err_pitch += (a->err_pitch_target - a->err_pitch) * k;
	}

	// Ornstein-Uhlenbeck micro-jitter: wanders but stays centered
	const float theta = 6.f, sigma = 0.3f;
	a->jit_yaw += -theta * a->jit_yaw * dt + sigma * sqrtf(dt) * BOTLIB_AIM_Gaussian();
	a->jit_pitch += -theta * a->jit_pitch * dt + sigma * sqrtf(dt) * BOTLIB_AIM_Gaussian();
}

// Sustained fire: the crosshair wanders around the aim point (grip, recoil
// pull-back, tracking a strafer) with a slow reversion, growing over the first
// second of a burst. AQ2's own spread is applied server-side on top of this.
static void BOTLIB_AIM_UpdateSpray(edict_t* self, float dt)
{
	bot_aim_state_t* a = &self->bot.aim;
	qboolean firing = (self->client->buttons & BUTTON_ATTACK) || self->client->weaponstate == WEAPON_FIRING;

	if (!BOTLIB_AIM_IsSpray(self->client->weapon))
		firing = false;
	if (firing)
		a->spray_t += dt;
	else
		a->spray_t = fmaxf(0.f, a->spray_t - 2.f * dt);

	float scale = fminf(a->spray_t / 0.8f, 1.f);
	float sy = 2.0f, sp = 2.0f;			// stationary std-dev at full build-up (deg)
	if (self->client->weapon == FindItemByNum(MK23_NUM) || self->client->weapon == FindItemByNum(DUAL_NUM))
		sy = 1.2f, sp = 1.5f;
	if (a->err_close > 0)
	{
		float m = BOTLIB_AIM_DiffErr(self);
		sy *= m, sp *= m;
	}
	if (self->bot.skill.star_m > 0)
		sy *= self->bot.skill.star_m, sp *= self->bot.skill.star_m;	// bot_staraim
	float rs = BOTLIB_AIM_RangeScale(self);
	float ps = BOTLIB_AIM_PitchScale(self);
	sy *= rs * BOTLIB_AIM_YawScale(self), sp *= rs * ps;
	float drift = 0.8f;
	// bot_aimshape 2: humans hold the crosshair at body height and miss sideways; the downward drift and a pitch wander as
	// wide as the yaw one put a fifth of the bots' shots past 300u under the feet
	if ((BOTLIB_AIM_Shape() & 2) && firing)
	{
		float sp2 = 0.5f * sp;
		// x3 the pitch variance removed: at x1 the close-range M4 hit rate still rose (18 matches a side: <300u
		// 42.2 -> 44.8%, humans 26%) and the bots' sideways miss stayed under the humans' (median 5.3 vs 6.0 deg)
		sy = sqrtf(sy * sy + 3.f * BOTLIB_AIM_ShapeNear(self) * (sp * sp - sp2 * sp2));
		sp = sp2, drift = 0.f;
		shape_stat[1]++;
	}
	const float theta = 2.5f;
	float k = sqrtf(2.f * theta);
	a->spray_yaw += -theta * a->spray_yaw * dt + k * sy * scale * sqrtf(dt) * BOTLIB_AIM_Gaussian();
	a->spray_pitch += -theta * (a->spray_pitch - drift * scale * ps) * dt + k * sp * scale * sqrtf(dt) * BOTLIB_AIM_Gaussian();
	if (!firing && a->spray_t <= 0.f)
		a->spray_yaw = a->spray_pitch = 0.f;
}

static void BOTLIB_AIM_TargetPoint(edict_t* self, vec3_t out)
{
	bot_aim_state_t* a = &self->bot.aim;
	vec3_t p_org, p_vel;

	a->lift_z = 0.f;
	BOTLIB_AIM_PerceivedState(self, p_org, p_vel);

	// Catch-up lead: at low focus the bot aims behind a strafing target
	// (it perceives the past); as focus grows it extrapolates back to now.
	float catchup = 1.f - expf(-a->focus_rate * a->focus_time);
	VectorMA(p_org, a->percept_delay * catchup, p_vel, out);
	if (BOTLIB_AIM_Shape() & 4)
		BOTLIB_AIM_ShapeReversal(self, p_org, p_vel, out);
	if (bot_vispoints->value && self->bot.see_enemies && a->percept_enemy &&
		a->vis_enemy == a->percept_enemy && a->vis_frame == level.framenum && a->vis_point != BOT_VIS_NONE)
	{
		vec3_t eyes, sample;
		VectorCopy(self->s.origin, eyes);
		eyes[2] += self->viewheight;
		if (a->vis_point == BOT_VIS_EYES)
		{
			BOTLIB_VisPoint(a->percept_enemy, BOT_VIS_CHEST, sample);
			trace_t tr = gi.trace(eyes, NULL, NULL, sample, self, MASK_SHOT);
			if (tr.ent == a->percept_enemy || tr.fraction == 1.f)
				a->vis_point = BOT_VIS_CHEST;
		}
		BOTLIB_VisPoint(a->percept_enemy, a->vis_point, sample);
		out[2] += sample[2] - a->percept_enemy->s.origin[2];
		a->aim_head = a->vis_point == BOT_VIS_EYES;
		BOTLIB_VisAimCount(a->vis_point);
		if (a->vis_point == BOT_VIS_CHEST && BOTLIB_AIM_IsSpray(self->client->weapon))
		{
			VectorCopy(out, sample);
			sample[2] += a->percept_enemy->maxs[2] == CROUCHING_MAXS2 ? 0.5f * a->aim_hb : a->aim_hb;
			trace_t tr = gi.trace(eyes, NULL, NULL, sample, self, MASK_SHOT);
			if (tr.ent == a->percept_enemy || tr.fraction == 1.f)
				VectorCopy(sample, out);
		}
		if (a->vis_point == BOT_VIS_CHEST)
			BOTLIB_LETH_TargetZ(self, a->percept_enemy, eyes, out);	// bot_leth 2/32: the player's aim height
		return;
	}

	// Legacy aim heights, preserved when bot_vispoints is off.
	if (a->percept_enemy && a->percept_enemy->maxs[2] == CROUCHING_MAXS2)
		out[2] -= 11;
	else
		out[2] += 11;
	if (BOTLIB_AIM_IsSpray(self->client->weapon) && a->percept_enemy)
		out[2] += a->percept_enemy->maxs[2] == CROUCHING_MAXS2 ? 0.5f * a->aim_hb : a->aim_hb;

	a->aim_head = false;
	// Aim at the part we can actually see: if the body centre is behind cover
	// (rock, sill) but the head shows, aim at the head. If neither shows the
	// fire gate will hold anyway.
	if (self->bot.see_enemies && a->percept_enemy)
	{
		vec3_t eyes;
		VectorCopy(self->s.origin, eyes);
		eyes[2] += self->viewheight;
		trace_t tr = gi.trace(eyes, NULL, NULL, out, self, MASK_SHOT);
		if (tr.fraction < 1.0f && tr.ent != a->percept_enemy)
		{
			vec3_t head;
			VectorCopy(out, head);
			head[2] += a->percept_enemy->viewheight - 2;
			tr = gi.trace(eyes, NULL, NULL, head, self, MASK_SHOT);
			if (tr.fraction == 1.0f || tr.ent == a->percept_enemy)
			{
				VectorCopy(head, out);
				a->aim_head = true;
			}
		}
	}
}

// ===========================================================================
// Stage 3 -- Actuation (view spring)
// ===========================================================================

// bot_view 4: on target people's crosshair wanders around the target and trails it when it changes direction: their view
// is 10.2 deg off a visible enemy after 0.5 s of sight against the bots' 6.3 (compare.md finding 9). The bots' M4 excess
// is all close up: v1.7 on the 18 maps hits 0.33 of its shots under 500 u against people's 0.25, but 0.20 / 0.12 at
// 500-1000 / 1000+ u, as people do (0.20 / 0.12). With spray weapons, from 0.2 s into a sighting (full at 0.5 s, the
// acquisition is left alone), the aim point follows the target's angular motion a pursuit lag late (0.20 s for the
// weakest aim, 0.10 s for the best; aimrange's near-range lag is the floor) and wanders around it slowly (an OU drift
// with 0.4 s correlation, 4.0 deg for the weakest aim, 2.2 deg for the best), in full up to 400 u and fading out by
// 800 u. Both shrink with bot_staraim's multiplier, so the strong stay strong; the weak get the least extra on top of
// their own larger errors. Returns the yaw lag; *pitch_out the pitch wander.
static int tr_frames;
static float BOTLIB_AIM_HumanTrack(edict_t* self, float base_lag, float* pitch_out)
{
	bot_aim_state_t* a = &self->bot.aim;
	edict_t* e = a->percept_enemy;
	*pitch_out = 0.f;
	if (!e || !self->bot.see_enemies || !BOTLIB_AIM_IsSpray(self->client->weapon))
	{
		a->tr_wy = a->tr_wp = a->tr_fm = a->fi_wg = 0.f;
		return base_lag;
	}
	float te = (level.framenum - a->switch_frame) * FRAMETIME;
	float ramp = fminf(fmaxf((te - 0.2f) / 0.3f, 0.f), 1.f);
	float sa = BOTLIB_AIM_Skill01(self->bot.skill.aim);
	float sm = (self->bot.skill.star_m > 0 ? self->bot.skill.star_m : 1.f) * fmaxf(bot_view_track->value, 0.f);
	float rx = e->s.origin[0] - self->s.origin[0], ry = e->s.origin[1] - self->s.origin[1];
	float d2 = rx * rx + ry * ry, d = sqrtf(d2);
	float lag = 0.f;
	if (d >= 32.f)
	{
		float vx = e->velocity[0] - self->velocity[0], vy = e->velocity[1] - self->velocity[1];
		float w = (rx * vy - ry * vx) / d2 * (180.f / M_PI);
		lag = (0.20f - 0.10f * sa) * sm * a->vw_track_m * w;
		float cap = 12.f * fmaxf(bot_view_track->value, 1.f);
		if (lag > cap) lag = cap;
		if (lag < -cap) lag = -cap;
	}
	float near = d <= 400.f ? 1.f : d >= 800.f ? 0.f : (800.f - d) / 400.f;
	// People's looseness sits between bursts, not in them (4 maps, frames 0.5 s+ into a sighting, median view offset):
	// trigger up 13.0 deg, trigger down 8.0; v1.7 bots 6.0 and 6.6, bit 4 as first built 7.2 and 6.4. Looser for the whole
	// sighting it cost kills per exposed minute (7.99 -> 7.61) and so time in the open ("exposed in 2 s+ runs" +2.8). So the
	// lag and wander are full and the wander half again when the trigger is up, and 0.6 of that while it is down (fired in
	// the last 0.2 s), eased over about 0.2 s so the burst starts from a correction, not a snap.
	const qboolean trig = level.framenum - a->last_fire_frame <= HZ / 5 && a->last_fire_frame > 0;
	const float fm_goal = trig ? 0.6f : 1.f;
	if (a->tr_fm <= 0.f)
		a->tr_fm = fm_goal;
	a->tr_fm += 0.5f * (fm_goal - a->tr_fm);
	lag *= near * a->tr_fm;
	// bot_fire 32: people's view between bursts is 25 deg off a visible enemy past 500 u (bots 5): there the wander keeps a share
	float near_sd = near;
	if (BOTLIB_FI(FI_WANDER) && !trig)
		near_sd = fmaxf(near, fminf(fmaxf(bot_fire_wander_far->value, 0.f), 1.f));
	float sd = (4.0f - 1.8f * sa) * sm * a->vw_track_m * near_sd * a->tr_fm * (trig ? 1.f : 1.5f), dt = FRAMETIME;
	const float theta = 2.5f;
	float k = sqrtf(2.f * theta * dt);
	a->tr_wy += -theta * a->tr_wy * dt + k * sd * BOTLIB_AIM_Gaussian();
	a->tr_wp += -theta * a->tr_wp * dt + k * 0.6f * sd * BOTLIB_AIM_Gaussian();
	tr_frames++;
	// bot_fire 32: the gain above on the innovations barely shows, the OU's 0.4 s memory spans the gaps between bursts. People's
	// M4 view 0.5 s+ into a sighting sits 28 deg off the enemy with the trigger up and 8 with it down (bots 10 and 7; an/track.py,
	// urban2 and campsite), so the output is scaled up with the trigger up and eased back within 0.2 s when it goes down: the burst
	// starts from a correction, its shots aim as before.
	float g = 1.f;
	if (BOTLIB_FI(FI_WANDER))
	{
		float goal = trig ? 1.f : fmaxf(bot_fire_wander->value, 1.f);
		if (a->fi_wg <= 0.f)
			a->fi_wg = goal;
		a->fi_wg += (trig ? 0.6f : 0.25f) * (goal - a->fi_wg);
		g = a->fi_wg;
	}
	*pitch_out = ramp * a->tr_wp * g;
	float l = fabsf(lag) > fabsf(base_lag) ? lag : base_lag;
	return base_lag + ramp * (l - base_lag) - ramp * a->tr_wy * g;
}

// bot_fire 32 without bot_view 4 (V50 runs bot_view 11, so HumanTrack above never runs there): only the looseness between bursts.
// People's M4 view 0.5 s+ into a sighting sits 28 deg off the enemy with the trigger up and 8 with it down (bots 10 and 7; past 500 u
// 25 and 5). With the trigger up the view wanders around the target (the OU drift of HumanTrack, 0.4 s correlation, its size times
// bot_fire_wander, keeping bot_fire_wander_far of it past 800 u); when the trigger goes down the wander is eased out within 0.2 s, so
// the shots of a burst aim as V50's. No pursuit lag. Returns the yaw lag; *pitch_out the pitch wander.
static float BOTLIB_AIM_FIWander(edict_t* self, float base_lag, float* pitch_out)
{
	bot_aim_state_t* a = &self->bot.aim;
	edict_t* e = a->percept_enemy;
	*pitch_out = 0.f;
	if (!e || !self->bot.see_enemies || !BOTLIB_AIM_IsSpray(self->client->weapon))
	{
		a->tr_wy = a->tr_wp = a->fi_wg = a->fi_wd = 0.f;
		return base_lag;
	}
	float te = (level.framenum - a->switch_frame) * FRAMETIME;
	float ramp = fminf(fmaxf((te - 0.2f) / 0.3f, 0.f), 1.f);
	float sa = BOTLIB_AIM_Skill01(self->bot.skill.aim);
	float sm = (self->bot.skill.star_m > 0 ? self->bot.skill.star_m : 1.f) * a->vw_track_m;
	float d = VectorDistance(self->s.origin, e->s.origin);
	float near = d <= 400.f ? 1.f : d >= 800.f ? 0.f : (800.f - d) / 400.f;
	near = fmaxf(near, fminf(fmaxf(bot_fire_wander_far->value, 0.f), 1.f));
	const qboolean trig = level.framenum - a->last_fire_frame <= HZ / 5 && a->last_fire_frame > 0;
	a->fi_wg += (trig ? 0.6f : 0.25f) * ((trig ? 0.f : 1.f) - a->fi_wg);
	float sd = fmaxf(bot_fire_wander->value, 0.f) * (4.0f - 1.8f * sa) * sm * near, dt = FRAMETIME;
	const float theta = 2.5f;
	float k = sqrtf(2.f * theta * dt);
	a->tr_wy += -theta * a->tr_wy * dt + k * sd * BOTLIB_AIM_Gaussian();
	a->tr_wp += -theta * a->tr_wp * dt + k * 0.6f * sd * BOTLIB_AIM_Gaussian();
	*pitch_out = ramp * a->tr_wp * a->fi_wg;
	a->fi_wd = fabsf(ramp * a->tr_wy * a->fi_wg);
	return base_lag - ramp * a->tr_wy * a->fi_wg;
}

static void BOTLIB_AIM_SpringAxis(float* angle, float* vel, float ideal, float k, float d, float vmax, float dt, float ref_vel)
{
	// Sub-step so the integration is stable and smooth at 10 Hz thinks
	const int steps = 8;
	float h = dt / steps;
	for (int i = 0; i < steps; i++)
	{
		float diff = BOTLIB_AIM_AngleDiff(ideal, *angle);
		float accel = k * diff - d * (*vel - ref_vel);	// ref_vel: the ideal's known rate, 0 = a plain spring
		*vel += accel * h;
		if (*vel > vmax) *vel = vmax;
		if (*vel < -vmax) *vel = -vmax;
		*angle += *vel * h;
	}
}

// bot_ladderaim: the ladder probe (BOTLIB_TouchingLadder) is a 192u-tall box up to 32u ahead, so a bot standing on a ledge at a ladder
// top or by a ladder foot counts as touching it, and the fight look and aim stop there. Only a bot really on the ladder needs the view.
static qboolean ladder_node_near(int n, vec3_t o)
{
	return n != INVALID && n >= 0 && n < numnodes && (nodes[n].type == NODE_LADDER || nodes[n].type == NODE_LADDER_UP || nodes[n].type == NODE_LADDER_DOWN) &&
		VectorDistance(o, nodes[n].origin) <= 96.f;
}

// A nav ladder is really here: the current or next node is a ladder node within 96u. The probe also hits stray ladder brushes far
// from any nav ladder (tokyo's raised spawn-side platform), where ladderaim left bots fighting off the graph (#233)
qboolean BOTLIB_NearNavLadder(edict_t* self)
{
	return ladder_node_near(self->bot.current_node, self->s.origin) || ladder_node_near(self->bot.next_node, self->s.origin);
}

qboolean BOTLIB_AIM_LadderView(edict_t* self)
{
	if (!self->bot.touching_ladder)
		return false;
	return !(bot_ladderaim->value && self->groundentity && !OnLadder(self) && BOTLIB_NearNavLadder(self));
}

// Drives bi.viewangles toward the (error-offset) target. Returns true if it
// drove the view this frame.
qboolean BOTLIB_AIM_Think(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	float dt = FRAMETIME;
	vec3_t target, dir, ideal_angles;

	if (!bot_aim->value || !a->engaged || !a->percept_enemy || !a->percept_enemy->inuse)
		return false;
	// Engagement persists a short while after losing sight (FindEnemy drops
	// self->enemy the first frame a trace fails); keep tracking the last
	// perceived position so the view doesn't snap back to the nav path.
	if ((level.framenum - a->last_seen_frame) * FRAMETIME > BOT_AIM_LOS_GRACE)
		return false;

	// Without line of sight, hold the last perceived point only briefly (pre-aim
	// the corner); after that the nav look takes over -- no staring at walls.
	if (!self->bot.see_enemies && (level.framenum - a->last_seen_frame) * FRAMETIME > 0.7f)
		return false;

	if (level.framenum < a->aim_onset_frame)
		return false;

	if (self->bot.see_enemies && !bot_vispoints->value)
		BOTLIB_AIM_UpdateErrors(self, dt);
	BOTLIB_AIM_TargetPoint(self, target);
	if (self->bot.see_enemies && bot_vispoints->value)
		BOTLIB_AIM_UpdateErrors(self, dt);
	VectorCopy(target, a->last_target);
	a->last_target_valid = true;

	vec3_t eyes;
	VectorCopy(self->s.origin, eyes);
	eyes[2] += self->viewheight;

	VectorSubtract(target, eyes, dir);
	if (VectorLength(dir) < 1.f)
		return false;
	vectoangles(dir, ideal_angles);

	// Signed working space
	float ideal_yaw = anglemod(ideal_angles[YAW]);
	float ideal_pitch = anglemod(ideal_angles[PITCH]);
	if (ideal_pitch >= 180.f) ideal_pitch -= 360.f;

	float shape_yaw = 0.f, shape_ff = 0.f;
	// Raptor007: compensate for M4 recoil climb while firing (kept from legacy)
	if ((self->client->weaponstate == WEAPON_FIRING) && (self->client->weapon == FindItem(M4_NAME)))
	{
		// kick_angles holds the last shot's climb, but the shot this frame
		// fires with one more step (M4_Fire: shots * -0.7): mode 5 pulls
		// down for the coming shot instead of lagging it by 0.7 deg.
		float kick = self->client->kick_angles[PITCH];
		// mode 6: only past 600u; up close it raised gangsta <600u 30->39% (#234)
		if (bot_aimrange->value >= 5.f && (self->client->buttons & BUTTON_ATTACK)
			&& (bot_aimrange->value < 6.f || !a->percept_enemy
				|| VectorDistance(self->s.origin, a->percept_enemy->s.origin) > 600.f))
			kick = -0.7f * (float)min(self->client->machinegun_shots + 1, 23);
		float pull = BOTLIB_AIM_RecoilComp(self) * kick;
		// bot_aimshape 1: humans' M4 hits stay at one height over the whole burst (demos: the aim point with the climb added
		// is flat in the shot index); the bots' part pull-down, and a spring that trails the 7 deg/s ramp of the pull,
		// send the burst over the head. The full pull is added after the spring, in step with the climb, and the miss
		// the part pull-down left goes sideways where bots out-hit humans.
		if ((BOTLIB_AIM_Shape() & 1) && (self->client->buttons & BUTTON_ATTACK))
		{
			float full = -0.7f * (float)min(self->client->machinegun_shots + 1, 23);
			if (self->client->machinegun_shots == 0 || a->shape_side == 0.f)
				a->shape_side = random() < 0.5f ? -1.f : 1.f;
			shape_yaw = a->shape_side * fabsf(full - pull) * BOTLIB_AIM_ShapeNear(self);
			shape_ff = -full;
			pull = 0.f;
			shape_stat[0]++;
		}
		ideal_pitch -= pull;
	}

	a->prev_target_yaw = a->cur_target_yaw;
	a->cur_target_yaw = ideal_yaw;
	a->prev_target_valid = true;

	// Apply the error model in angle space
	BOTLIB_AIM_UpdateSpray(self, dt);
	float track_lag = BOTLIB_AIM_TrackLag(self), track_wp = 0.f;
	if (BOTLIB_VW(VW_TRACK))
		track_lag = BOTLIB_AIM_HumanTrack(self, track_lag, &track_wp);
	else if (BOTLIB_FI(FI_WANDER))
		track_lag = BOTLIB_AIM_FIWander(self, track_lag, &track_wp);
	const float units = BOTLIB_AIM_UnitScale(self);
	if (units == 1.f)
	{
		ideal_yaw += a->err_yaw + a->jit_yaw + a->spray_yaw - track_lag + shape_yaw;
		ideal_pitch += a->err_pitch + a->jit_pitch + a->spray_pitch + track_wp;
	}
	else
	{
		ideal_yaw += units * (a->err_yaw + a->spray_yaw) + a->jit_yaw - track_lag + shape_yaw;
		ideal_pitch += units * (a->err_pitch + a->spray_pitch) + a->jit_pitch + track_wp;
	}
	a->cmd_yaw = ideal_yaw;		// what the bot is trying to point at (with its error)
	a->cmd_pitch = ideal_pitch + shape_ff;
	a->cmd_valid = true;

	float cur_yaw = anglemod(self->s.angles[YAW]);
	float cur_pitch = anglemod(self->client->v_angle[PITCH]);
	if (cur_pitch >= 180.f) cur_pitch -= 360.f;
	if (BOTLIB_AIM_Shape() & 1)
	{
		if (shape_ff > 0.f)
			cur_pitch -= a->shape_pull;	// the spring works on the view without the pull it was given last frame
		a->shape_pull = shape_ff;
	}

	// A close enemy is fast across the view: track it harder
	float close = fmaxf(0.f, fminf(1.f, (300.f - VectorDistance(self->s.origin, a->percept_enemy->s.origin)) / 200.f));
	float k = a->spring_k * (1.f + 1.5f * close), vmax = a->turn_max * (1.f + 0.3f * close);
	if (a->tr_vmax > 0.f)
	{
		if (fabsf(BOTLIB_AIM_AngleDiff(ideal_yaw, cur_yaw)) < 5.f)
			a->tr_vmax = 0.f;	// the flick is done: tracking runs on the profile's limits again
		else
			vmax = a->tr_vmax * (1.f + 0.3f * close);
	}
	float d = 2.f * a->spring_zeta * sqrtf(k);
	// bot_staraim: with a precision weapon a star's view follows the turn of the line of sight its own movement makes (a person
	// knows their own strafe), by 1 - its multiplier; the spring trailed that ramp by ~0.12 s, over a target's width at range
	float ff_yaw = 0.f;
	if (self->bot.skill.star_m > 0 && !BOTLIB_AIM_IsSpray(self->client->weapon))
	{
		float rx = a->percept_enemy->s.origin[0] - self->s.origin[0], ry = a->percept_enemy->s.origin[1] - self->s.origin[1];
		float d2 = rx * rx + ry * ry;
		if (d2 > 64.f * 64.f)
			ff_yaw = fmaxf(0.f, 1.f - self->bot.skill.star_m) * RAD2DEG((ry * self->velocity[0] - rx * self->velocity[1]) / d2);
	}
	BOTLIB_AIM_SpringAxis(&cur_yaw, &a->yaw_vel, ideal_yaw, k, d, vmax, dt, ff_yaw);
	BOTLIB_AIM_SpringAxis(&cur_pitch, &a->pitch_vel, ideal_pitch, k, d, vmax, dt, 0.f);
	cur_pitch += shape_ff;

	if (cur_pitch > 85.f) cur_pitch = 85.f;
	if (cur_pitch < -85.f) cur_pitch = -85.f;

	a->prev_yaw = self->s.angles[YAW];
	a->prev_pitch = self->s.angles[PITCH];

	self->bot.bi.viewangles[YAW] = anglemod(cur_yaw);
	self->bot.bi.viewangles[PITCH] = anglemod(cur_pitch);
	a->hl_aim_frame = level.framenum;

	return true;
}

// bot_humanlook: human view dynamics, tools/humanmodel/lookfit.py on 240 games of 6 maps. Peak yaw rate of a turn in deg/s
// by amplitude (main sequence): quantiles 5, 25, 50, 75, 95, 99 of turns with no enemy seen for 2 s.
static const float hl_amp_edge[] = { 15.f, 30.f, 60.f, 90.f, 135.f, 180.f };
static const float hl_peak_q[] = { 0.05f, 0.25f, 0.5f, 0.75f, 0.95f, 0.99f };
static const float hl_peak[7][6] = {
	{ 38.f, 52.f, 63.f, 80.f, 115.f, 140.f },
	{ 61.f, 89.f, 117.f, 153.f, 213.f, 261.f },
	{ 93.f, 154.f, 210.f, 275.f, 382.f, 463.f },
	{ 149.f, 249.f, 346.f, 439.f, 583.f, 688.f },
	{ 211.f, 360.f, 500.f, 631.f, 816.f, 956.f },
	{ 299.f, 495.f, 672.f, 839.f, 1077.f, 1293.f },
	{ 371.f, 577.f, 791.f, 991.f, 1316.f, 1574.f },
};
#define HL_PITCH_SPEED 0.7f	// pitch turns run slower than yaw turns of the same size
#define HL_YAW_MICRO 13.f		// deg/s: frames under 30 deg/s have sd 11, lag-1 correlation 0.42, a quarter of them still
#define HL_PITCH_MICRO 5.f
#define HL_SPIN_RATE 300.f	// deg/s: over this for 0.3 s is a spin on the scorecard, the table's peaks are not rates to hold that long
#define HL_FAST_MAX 0.15f	// s the view may run over it: two frames at 10 Hz
#define HL_FAST_TAIL 250.f	// deg/s after that, however many turns chain
enum { HL_HEAD, HL_FIXED, HL_WRITER, HL_NEAR, HL_PLACE };	// how the look target follows
#define HL_LEAD 0.35f	// s ahead on the path to read the sight table
#define SG_LEAD 0.1f	// bot_sight 1: the spot the bot is at, a moment ahead for the turn
enum { HLS_AIM, HLS_ONSET, HLS_FORCED, HLS_SEEN, HLS_HEAD, HLS_FIXED, HLS_WRITER, HLS_NEAR, HLS_PLACE, HLS_NUM };
static int hl_stat[HLS_NUM], hl_quiet[HLS_NUM][2], hl_stat_hold, hl_stat_next;	// frames; quiet moving frames, of them over 90 deg off the movement
bot_hl_snap_t hl_snap;

static float BOTLIB_AIM_HLSamplePeak(float amp)
{
	int b = 0;
	while (b < 6 && amp >= hl_amp_edge[b])
		b++;
	const float* q = hl_peak[b];
	float u = random();
	if (u < hl_peak_q[0])
		return q[0] * (0.7f + 0.3f * u / hl_peak_q[0]);
	for (int i = 1; i < 6; i++)
		if (u < hl_peak_q[i])
			return q[i - 1] + (q[i] - q[i - 1]) * (u - hl_peak_q[i - 1]) / (hl_peak_q[i] - hl_peak_q[i - 1]);
	return q[5];
}

// A dead player waiting for the next round has deadflag DEAD_NO again but is not solid: the arbiter's check of the last
// contact reads that as alive, which is why bots stare at the corpse's spot from about 1.5 s to 3 s after a kill
static qboolean BOTLIB_AIM_HLDead(const edict_t* e)
{
	return e && (!e->inuse || !IS_ALIVE(e));
}

// The enemy just died and no other is in sight: AIM_Think would hold the corpse through its grace period
static qboolean BOTLIB_AIM_HLReleased(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	return !self->bot.see_enemies && BOTLIB_AIM_HLDead(a->contact_enemy);
}

// Ladders keep the nav look: it finds the rungs by turning
static qboolean BOTLIB_AIM_HLOn(edict_t* self)
{
	int cur = self->bot.current_node, next = self->bot.next_node;
	if (!bot_humanlook->value)
		return false;
	if (cur >= 0 && cur < numnodes && nodes[cur].type == NODE_LADDER)
		return false;
	return !(next >= 0 && next < numnodes && nodes[next].type == NODE_LADDER);
}

// The view moves in turns: a limit sampled per turn, a burst that starts from a fraction of it and brakes into the target.
// Between turns only the small motion moves it, until it has drifted out of a dead band or the target has.
static float lp_tgt[2];		// bot_lp: the target the filter steered to this frame (HL path or aim pursuit)
static int lp_tgt_frame = -1;
static int lp_flags;		// bot_lp: LPF_THREAT (a threat bearing, as bot_vhead 8 counts it), LPF_PURSUIT (the aim's pursuit)

static void BOTLIB_AIM_HLFilter(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	float* want[2] = { &self->bot.bi.viewangles[YAW], &self->bot.bi.viewangles[PITCH] };
	float* vel[2] = { &a->vf_yaw_vel, &a->vf_pitch_vel };
	float dt = FRAMETIME;
	qboolean onset = a->engaged && level.framenum < a->aim_onset_frame;
	float target[2] = { *want[0], *want[1] };

	if (a->hl_fight)
	{
		// Out of a fight: rest where the fight left the view until the next decision
		a->hl_fight = false;
		a->hl_yaw = self->s.angles[YAW];
		a->hl_pitch = self->client->v_angle[PITCH];
		a->hl_mode = HL_FIXED;
		a->hl_src = VS_OTHER;
		a->hl_head_valid = false;
		if (a->hl_next < level.framenum + HZ / 10 || a->hl_next > level.framenum + HZ / 2)
			a->hl_next = level.framenum + (int)((0.1f + 0.4f * random()) * HZ);
	}
	if (onset || a->hl_frame == level.framenum)
	{
		target[0] = a->vw_tgt_frame == level.framenum && BOTLIB_VW(VW_TURN) ? a->vw_tgt : a->hl_yaw;
		target[1] = a->hl_pitch;
	}
	else if (!VectorEmpty(self->bot.bi.look_at))
	{
		vec3_t ang;
		vectoangles(self->bot.bi.look_at, ang);
		target[0] = ang[YAW];
		target[1] = ang[PITCH];
	}
	if (BOTLIB_CloneBits() & 2)
		target[1] = BOTLIB_ClonePitch(self, target[1]);
	if (!onset)
	{
		target[1] = BOTLIB_PitchSlope(self, target[1]);	// bot_pslope (round 10), off by default
		BOTLIB_ChainLook(self, &target[0]);	// bot_chainlook (round 10), off by default
		BOTLIB_MvhAirLean(self, &target[0], a->vw_src == VS_DMG || a->vw_src == VS_LAST || a->vw_src == VS_HEARD || a->vw_src == VS_INTEL ||
			a->vw_src == VS_SUP || a->vw_src == VS_CUE);	// bot_mvh 8
	}
	if (BOTLIB_CloneXBits() & 2)
		target[0] = anglemod(target[0] + BOTLIB_CloneXGlance(self, target[0]));	// bot_clone_x 2: a glance out of view
	if (!onset && (BOTLIB_LookBits() & 1))
		target[0] = anglemod(BOTLIB_LookHold(self, target[0], a->vw_src));	// bot_look 1: the ping-pong hold
	// Only influence the navigation gaze target. Keep the existing turn dynamics.
	if (!onset && !a->engaged && (a->vw_src == VS_HEAD || a->vw_src == VS_WRITER ||
		a->vw_src == VS_OTHER || a->vw_src == VS_NEAR || a->vw_src == VS_PLACE))
		BOTLIB_RoutePreview(self, &target[0]);
	if (BOTLIB_LookTel())
		BOTLIB_LookTarget(self, target[0], a->vw_src);
	lp_tgt[0] = target[0];
	lp_tgt[1] = target[1];
	if ((BOTLIB_LPBits() & 1024) && !onset && a->hl_frame == level.framenum && a->vw_tgt_frame == level.framenum && BOTLIB_VW(VW_TURN))
	{
		// bot_lp 1024: the model's target is the decided bearing, not the turn's moving point (vw_tgt steps 15 or 45 deg a frame toward
		// it): the model was trained to steer to where the person's look ends up. Later offsets (glance, hold) are kept.
		lp_tgt[0] = anglemod(target[0] + BOTLIB_AIM_AngleDiff(a->hl_yaw, a->vw_tgt));
	}
	lp_tgt_frame = level.framenum;
	lp_flags = onset || a->vw_src != VS_HEAD || BOTLIB_VHeadCornerNear(self) ? LPF_THREAT : 0;
	if (!onset)
	{
		float lt[2] = { lp_tgt[0], lp_tgt[1] };
		if (BOTLIB_LPTarget(self, lt, lp_flags))
		{
			target[0] = lp_tgt[0] = lt[0];	// bot_lp 512: the learned look target
			target[1] = lp_tgt[1] = lt[1];
		}
	}
	// bot_vhead: out of view the learned head draws this sample's step on the axes it owns; today's target stays the target
	float vh_step[2] = { 0.f, 0.f };
	int vh_own = 0;
	if (!onset && (BOTLIB_VHeadBits() || BOTLIB_VHeadFs()))
	{
		const int vbits = BOTLIB_VHeadBits();
		const qboolean threat = (vbits & 8) || !vbits ? (a->vw_src != VS_HEAD || BOTLIB_VHeadCornerNear(self)) :
			(a->vw_src != VS_HEAD && a->vw_src != VS_WRITER && a->vw_src != VS_OTHER) || (a->vw_src == VS_HEAD && BOTLIB_VHeadCornerNear(self));
		if (vbits)
			vh_own = BOTLIB_VHeadStep(self, target, threat, a->vw_src, vh_step);
		if (vh_own & 1)
			lp_flags |= LPF_HEAD;	// bot_lp 256: the head drew this sample's yaw
		if (BOTLIB_VHeadFs())
			BOTLIB_VHeadFsMark(self, a->vw_src, target, threat, vh_own);
	}
	const qboolean town = TELE_OwnOn();
	if (town)
	{
		// bot_tele_own: who owns the yaw this sample on the HL path
		static const char *const rsn_name[] = { "hl", "head", "hl_seen", "hl_fire", "react", "link", "zoom", "water", "lag", "hl_off", "yield" };
		static const char *const tag_name[] = { "head", "head_free", "head_thr", "head_out", "head", "head_free_cut", "head_thr_cut", "head_out_cut" };
		int rsn = -1;
		const int tag = BOTLIB_VHeadOwnTag(self, &rsn);
		TELE_Own(self, TOWN_VOWN, onset ? "onset" : (vh_own & 1) ? tag_name[tag & 7] : rsn >= 0 && rsn <= VR_YIELD_ ? rsn_name[rsn] : "hl");
		TELE_Own(self, TOWN_VSRC, a->vw_src >= 0 && a->vw_src < VS_NUM ? vs_name[a->vw_src] : "?");
	}

	for (int i = 0; i < 2; i++)
	{
		float cur = i ? self->client->v_angle[PITCH] : self->s.angles[YAW];
		float d = BOTLIB_AIM_AngleDiff(target[i], cur);
		float step = 0.f;

		if (i && (vh_own & 4))
		{
			// bot_vhead 32: a joint rest, the pitch holds this sample (no drift, no micro motion)
			if (town)
				TELE_Own(self, TOWN_POWN, "joint");
			a->hl_turning[1] = false;
			*vel[1] = 0.f;
			a->hl_fast[1] = 0.f;
			*want[1] = anglemod(cur);
			continue;
		}
		if (vh_own & (1 << i))
		{
			if (town)
				TELE_Own(self, i ? TOWN_POWN : TOWN_VMECH, "head");
			a->hl_turning[i] = false;
			*vel[i] = 0.f;
			step = vh_step[i];
			if (!i && (BOTLIB_LookBits() & 8))
				step = BOTLIB_LookSettle(self, step);	// bot_look 8: no straight turn back after a flick
			a->hl_fast[i] = fabsf(step) > HL_SPIN_RATE * dt ? a->hl_fast[i] + dt : 0.f;
			*want[i] = anglemod(cur + step);
			if (!i)
			{
				hl_snap.step = step; hl_snap.target = target[0]; hl_snap.cur = cur; hl_snap.cap = 0.f; hl_snap.vel = 0.f;
				hl_snap.age = 0; hl_snap.fast = a->hl_fast[0]; hl_snap.turning = 0;
				BOTLIB_LookMark(self, LKW_HEAD);
			}
			continue;
		}

		if (a->hl_turning[i] && fabsf(BOTLIB_AIM_AngleDiff(target[i], a->hl_turn_want[i])) > 20.f)
			a->hl_turning[i] = false;
		const int cbits = BOTLIB_CloneBits();
		qboolean cfixed = false;	// bot_clone 32: this sample is a snap or the way back from its overshoot
		if (!i && (cbits & 32))
		{
			const float r = BOTLIB_CloneReturn(self);
			if (r != 0.f)
			{
				step = r;
				cfixed = true;
				a->hl_turning[0] = false;
				*vel[0] = 0.f;
			}
			else if (!a->hl_turning[0] && fabsf(d) > a->hl_db[0] && BOTLIB_CloneSnap(self, d, &step))
			{
				cfixed = true;
				*vel[0] = 0.f;
				a->hl_db[0] = 2.f + 5.f * random();
			}
		}
		if (!cfixed && !a->hl_turning[i] && fabsf(d) > a->hl_db[i])
		{
			a->hl_turning[i] = true;
			a->hl_turn_age[i] = 0;
			a->hl_turn_want[i] = target[i];
			a->hl_cap[i] = BOTLIB_AIM_HLSamplePeak(fabsf(d)) * (i ? HL_PITCH_SPEED : 1.f) * BOTLIB_CloneTurn(self);
			a->hl_acc[i] = a->hl_cap[i] * (6.f + 8.f * random());	// largest change of rate within a turn: about 8.5 x its peak, per s
			if (*vel[i] * d < 0.f)
				*vel[i] = 0.f;
		}
		const qboolean turned = a->hl_turning[i] || cfixed;
		if (cfixed)
			;
		else if (a->hl_turning[i])
		{
			float acc = a->hl_acc[i];
			float v = fminf(fminf(a->hl_cap[i] * (1.f + 0.12f * crandom()), fabsf(d) / dt), sqrtf(2.f * acc * fabsf(d)));
			float lim = acc * dt;
			if (a->hl_turn_age[i]++ == 0)
			{
				float r = random();
				lim *= fmaxf(r * r, 0.15f);	// a turn starts somewhere inside a frame
			}
			v = d < 0 ? -v : v;
			float dv = v - *vel[i];
			*vel[i] += dv > lim ? lim : (dv < -lim ? -lim : dv);
			if (a->hl_fast[i] >= HL_FAST_MAX && fabsf(*vel[i]) > HL_FAST_TAIL)
				*vel[i] = (*vel[i] < 0.f ? -HL_FAST_TAIL : HL_FAST_TAIL) * (1.f + 0.12f * crandom());
			step = *vel[i] * dt;
			if (fabsf(step) > fabsf(d))
				step = d;
			if (fabsf(d - step) < 1.f)
			{
				a->hl_turning[i] = false;
				a->hl_db[i] = (i ? 3.f : 2.f) + 5.f * random();
			}
		}
		else
			*vel[i] = 0.f;

		// bot_clone 64: the hand rests on both axes this sample (no drift, no micro motion)
		const qboolean crest = !turned && (cbits & 64) && BOTLIB_CloneRest(self);
		if (i && !turned && !crest && (cbits & 2))
			step += BOTLIB_ClonePull(self, d);	// bot_clone 2: drift onto the resting pitch inside the dead band
		if (FRAMESYNC)
			a->hl_micro[i] = 0.4f * a->hl_micro[i] + BOTLIB_AIM_Gaussian() * (i ? HL_PITCH_MICRO : HL_YAW_MICRO);
		if (!crest && random() >= 0.25f)
			step += a->hl_micro[i] * dt * self->client->ps.fov / 90.f;	// a scoped view moves less for the same hand
		if (!crest && (cbits & 1))
			step = BOTLIB_CloneMap(self, i, step);	// bot_clone 1: a step under 5 deg takes the player's own size
		if (!i && !turned && !crest && (cbits & 128))
			step = BOTLIB_CloneSign(self, step);	// bot_clone 128: the player's same-direction share
		else if (!i && turned && (cbits & (128 | 65536)) == (128 | 65536))
			BOTLIB_CloneSignNote(self, step);	// bot_clone 65536: a turn's direction carries into the steps after it
		if (!i && !cfixed && (BOTLIB_LookBits() & 8))
		{
			const float st0 = step;
			step = BOTLIB_LookSettle(self, step);	// bot_look 8: no straight turn back after a flick
			if (step != st0)
				*vel[0] = 0.f;
		}
		a->hl_fast[i] = fabsf(step) > HL_SPIN_RATE * dt ? a->hl_fast[i] + dt : 0.f;
		*want[i] = anglemod(cur + step);
		if (town)
			TELE_Own(self, i ? TOWN_POWN : TOWN_VMECH, cfixed ? "snap" : turned ? "turn" : crest ? "rest" : "idle");
		if (!i)
		{
			hl_snap.step = step; hl_snap.target = target[0]; hl_snap.cur = cur; hl_snap.cap = a->hl_cap[0]; hl_snap.vel = *vel[0];
			hl_snap.age = a->hl_turn_age[0]; hl_snap.fast = a->hl_fast[0]; hl_snap.turning = a->hl_turning[0];
			BOTLIB_LookMark(self, cfixed ? LKW_SNAP : turned ? LKW_TURN : LKW_IDLE);
		}
	}
}

// Final stage for every view writer (nav look, hold watch, gaze, stuck recovery):
// the command angles move toward the requested ones with a bounded angular
// velocity and acceleration, so no writer can snap the view. Human yaw rate on
// the demos: median 18, p99 ~500 deg/s; outside a fight it stays under ~300
// (humans spin > 300 deg/s for 0.3 s about once per 10 player-minutes, the
// old 520 cap let bots do it ~3 times a minute).
static void BOTLIB_AIM_ViewFilter0(edict_t* self);

// bot_lp (botlib_lp.c): the learned realization model takes the filter's step; the writers' target is its look target
void BOTLIB_AIM_ViewFilter(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	float look[2] = { self->bot.bi.viewangles[YAW], self->bot.bi.viewangles[PITCH] };
	lp_tgt_frame = -1;
	lp_flags = LPF_THREAT;
	BOTLIB_AIM_ViewFilter0(self);
	if (lp_tgt_frame == level.framenum)
	{
		look[0] = lp_tgt[0];
		look[1] = lp_tgt[1];
	}
	const qboolean guarded = !bot_aim->value || self->deadflag != DEAD_NO || self->bot.touching_ladder || self->waterlevel > 1 ||
		a->water_exit_valid || (a->engaged && level.framenum < a->aim_onset_frame);
	float wy = self->bot.bi.viewangles[YAW], wp = self->bot.bi.viewangles[PITCH];
	const int r = BOTLIB_LPStep(self, look, (guarded ? LPF_GUARDED : 0) | lp_flags, &wy, &wp);
	if (r)
	{
		a->vf_yaw_vel = BOTLIB_AIM_AngleDiff(wy, self->s.angles[YAW]) / FRAMETIME;
		self->bot.bi.viewangles[YAW] = wy;
		if (r & 2)
		{
			a->vf_pitch_vel = (wp - self->client->v_angle[PITCH]) / FRAMETIME;
			self->bot.bi.viewangles[PITCH] = wp;
		}
		if (TELE_OwnOn())
		{
			TELE_Own(self, TOWN_VOWN, (r & 4) ? "lp_cone" : "lp");
			TELE_Own(self, TOWN_VMECH, "lp");
			if (r & 2)
				TELE_Own(self, TOWN_POWN, "lp");
		}
	}
}

static void BOTLIB_AIM_ViewFilter0(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	float* want[2] = { &self->bot.bi.viewangles[YAW], &self->bot.bi.viewangles[PITCH] };
	float* vel[2] = { &a->vf_yaw_vel, &a->vf_pitch_vel };
	float dt = FRAMETIME;
	qboolean fresh = (level.framenum - a->vf_frame) > 2;
	qboolean ladder = self->bot.touching_ladder && (a->hl_aim_frame != level.framenum || BOTLIB_AIM_LadderView(self));	// bot_ladderaim: a fight by a ladder is filtered as on the ground
	qboolean forced = ladder || self->waterlevel > 1 || a->water_exit_valid;	// the writer needs the view: humanlook bounds its yaw, pitch stays raw

	a->vf_frame = level.framenum;
	if (BOTLIB_CloneXBits() & 128)
		BOTLIB_CloneXFrame(self);
	if (BOTLIB_VHeadBits() || BOTLIB_VHeadFs())
		BOTLIB_VHeadNote(self);
	if (BOTLIB_LookTel() || (BOTLIB_LookBits() & 8))
		BOTLIB_LookNote(self);	// bot_look 8 reads the flick run it tracks
	hl_snap.path = "early";
	const qboolean town = TELE_OwnOn();
	if (town)
	{
		TELE_Own(self, TOWN_VOWN, "none");
		TELE_Own(self, TOWN_VMECH, "none");
		TELE_Own(self, TOWN_POWN, "none");
	}
	if (!bot_aim->value || fresh || self->deadflag != DEAD_NO || (forced && !bot_humanlook->value))
	{
		a->vf_yaw_vel = a->vf_pitch_vel = 0.f;
		a->hl_turning[0] = a->hl_turning[1] = false;
		return;
	}
	if (forced)
	{
		a->hl_turning[0] = a->hl_turning[1] = false;
		a->hl_fast[0] = a->hl_fast[1] = 0.f;
	}
	if (a->engaged && level.framenum < a->aim_onset_frame && BOTLIB_AimHBits())
		BOTLIB_AimHOnset(self);	// bot_aimh 8: the first step after this onset is the player's
	hl_snap.path = forced ? "forced" : a->hl_aim_frame == level.framenum ? "aim" : "nav";
	if (!forced && BOTLIB_AIM_HLOn(self) && (a->hl_aim_frame != level.framenum || BOTLIB_AIM_HLReleased(self)))
	{
		if (IS_ALIVE(self))
		{
			int src = a->engaged && level.framenum < a->aim_onset_frame ? HLS_ONSET : a->hl_frame == level.framenum ? HLS_HEAD + a->hl_mode :
				self->bot.see_enemies ? HLS_SEEN : HLS_FORCED;
			hl_stat[src]++;
			if (self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1] >= 100.f * 100.f && (level.framenum - a->last_seen_frame) * FRAMETIME >= 2.f)
			{
				hl_quiet[src][0]++;
				hl_quiet[src][1] += fabsf(BOTLIB_AIM_AngleDiff(self->s.angles[YAW], RAD2DEG(atan2f(self->velocity[1], self->velocity[0])))) > 90.f;
			}
		}
		hl_snap.path = "hl";
		BOTLIB_AIM_HLFilter(self);
		return;
	}
	if (bot_humanlook->value)
		hl_stat[HLS_AIM]++;
	if (bot_debug->value && bot_humanlook->value && level.framenum >= hl_stat_next)
	{
		hl_stat_next = level.framenum + 30 * HZ;
		gi.dprintf("BOTLIB_AIM HLOOK aim %d onset %d forced %d seen %d head %d fixed %d writer %d near %d (holding %d)\n", hl_stat[HLS_AIM], hl_stat[HLS_ONSET],
			hl_stat[HLS_FORCED], hl_stat[HLS_SEEN], hl_stat[HLS_HEAD], hl_stat[HLS_FIXED], hl_stat[HLS_WRITER], hl_stat[HLS_NEAR], hl_stat_hold);
		gi.dprintf("BOTLIB_AIM HLOOK quiet moving, over 90 off: forced %d/%d head %d/%d fixed %d/%d writer %d/%d near %d/%d\n", hl_quiet[HLS_FORCED][1], hl_quiet[HLS_FORCED][0],
			hl_quiet[HLS_HEAD][1], hl_quiet[HLS_HEAD][0], hl_quiet[HLS_FIXED][1], hl_quiet[HLS_FIXED][0], hl_quiet[HLS_WRITER][1], hl_quiet[HLS_WRITER][0], hl_quiet[HLS_NEAR][1], hl_quiet[HLS_NEAR][0]);
		memset(hl_stat, 0, sizeof(hl_stat));
		memset(hl_quiet, 0, sizeof(hl_quiet));
		hl_stat_hold = 0;
	}
	if (a->hl_aim_frame == level.framenum)
	{
		a->hl_fight = true;
		a->hl_kill_who = NULL;
	}
	qboolean fight = a->engaged && (level.framenum - a->last_seen_frame) * FRAMETIME < 1.0f;
	qboolean onset = !forced && a->engaged && level.framenum < a->aim_onset_frame;	// the turn toward the enemy has not started yet
	float cap = fight ? fmaxf(280.f, fmaxf(a->turn_max, a->tr_vmax) * 1.35f) : 280.f;
	float acc = fight ? 7000.f : 1400.f;
	// bot_clone 1024: the view holds this sample while it tracks a seen enemy (it catches up on the next)
	const qboolean frest = !forced && !onset && (BOTLIB_CloneBits() & 1024) &&
		BOTLIB_CloneFightRest(self, BOTLIB_AIM_AngleDiff(*want[0], self->s.angles[YAW]), BOTLIB_AIM_AngleDiff(*want[1], self->client->v_angle[PITCH]));
	// bot_clone 2048: the pursuit of a seen enemy in the player's own rests and catch-up jumps
	float jk = 1.f, jscat = 0.f;
	const int jm = !forced && !onset && (BOTLIB_CloneBits() & 2048) ?
		BOTLIB_CloneJump(self, BOTLIB_AIM_AngleDiff(*want[0], self->s.angles[YAW]), BOTLIB_AIM_AngleDiff(*want[1], self->client->v_angle[PITCH]), &jk, &jscat) : 0;
	// bot_clone_x 1: a glance off the aim's point while no shot is due; the aim's pursuit brings the view back when it ends
	const float xg = !forced && !onset && a->cmd_valid && (BOTLIB_CloneXBits() & 1) ? BOTLIB_CloneXGlanceFight(self) : 0.f;
	if (xg != 0.f)
	{
		*want[0] = anglemod(a->cmd_yaw + xg);
		a->yaw_vel = 0.f;
	}
	if (town)
	{
		TELE_Own(self, TOWN_VOWN, forced ? "forced" : onset ? "onset" : a->hl_aim_frame == level.framenum ? "aim" : "nav");
		TELE_Own(self, TOWN_POWN, forced ? "forced" : "aim");
		TELE_Own(self, TOWN_VSRC, a->vw_src >= 0 && a->vw_src < VS_NUM ? vs_name[a->vw_src] : "?");
	}
	for (int i = 0; i < (forced ? 1 : 2); i++)
	{
		float cur = i ? self->client->v_angle[PITCH] : forced ? self->client->ps.viewangles[YAW] : self->s.angles[YAW];	// the ladder search leaves s.angles where it stopped
		float d = onset ? 0.f : BOTLIB_AIM_AngleDiff(*want[i], cur);
		lp_tgt[i] = *want[i];
		lp_tgt_frame = level.framenum;
		lp_flags = LPF_THREAT | LPF_PURSUIT;
		if (bot_humanlook->value && fabsf(*vel[i]) > cap)
			*vel[i] = *vel[i] < 0.f ? -cap : cap;	// a turn's speed from HLFilter is not this cap's to keep
		float brake = sqrtf(2.f * acc * fabsf(d));
		float v = fminf(fminf(cap, fabsf(d) / dt), brake);
		v = d < 0 ? -v : v;
		float dv = v - *vel[i];
		float lim = acc * dt;
		*vel[i] += dv > lim ? lim : (dv < -lim ? -lim : dv);
		float step = *vel[i] * dt;
		if (fabsf(step) > fabsf(d)) step = d;
		if (!forced && (BOTLIB_CloneBits() & 9) == 1)
			step = BOTLIB_CloneMap(self, i, step);	// bot_clone 1: no enemy in sight but the aim still writes (lost contact, pre-aim); not with 8
		if (jm == 1)
		{
			step *= jk;
			*vel[i] = step / dt;
		}
		else if (jm == 2)
		{
			step = d * jk + (i ? 0.f : jscat);
			*vel[i] = 0.f;
		}
		if (frest && jm != 2)
			step = 0.f;
		if (!forced && !onset && a->hl_aim_frame == level.framenum && BOTLIB_AimHBits())
			step = BOTLIB_AimHStep(self, i, step, d);	// bot_aimh: the player's own hand in sight (botlib_aimh.c)
		const float step_pre = step;
		if (!i && !forced && !onset && fight && a->hl_aim_frame == level.framenum && BOTLIB_FStep() > 0.f)
		{
			qboolean fs_reset = false;
			step = BOTLIB_FStepYaw(self, step, cur, &fs_reset);	// bot_fstep: rests and one-sample landings in the second after a shot
			if (fs_reset)
			{
				*vel[0] = 0.f;
				a->yaw_vel = 0.f;
			}
		}
		*want[i] = anglemod(cur + step);
		if (!i && town)
			TELE_Own(self, TOWN_VMECH, forced ? "forced" : step != step_pre ? "fstep" : xg != 0.f ? "xglance" : jm == 2 ? "cjump" : jm == 1 ? "cjk" :
				frest ? "crest" : onset ? "onset" : "spring");
		if (!i)
		{
			hl_snap.step = step; hl_snap.target = cur + d; hl_snap.cur = cur; hl_snap.cap = cap; hl_snap.vel = *vel[0];
			hl_snap.age = 0; hl_snap.fast = 0.f; hl_snap.turning = 0;
			BOTLIB_LookMark(self, forced ? LKW_FORCED : a->hl_aim_frame == level.framenum ? LKW_AIM : LKW_NAV);
		}
	}
}

// Idle crosshair height: humans have it a little below chest height at typical
// enemy range (demos: median 1.2 deg below the chest at first sight), not on the
// eye line. look is eye-relative; steep looks (stairs, ramps up, ladders) stay.
void BOTLIB_AIM_LookLevel(vec3_t look)
{
	if (VectorEmpty(look))
		return;
	float h = sqrtf(look[0] * look[0] + look[1] * look[1]);
	if (h < 1.f)
		return;
	float pitch = RAD2DEG(atan2f(look[2], h));
	if (pitch > 3.f || pitch < -15.f)
		return;
	look[2] = -26.f * h / fmaxf(h, 700.f);
}

// Where enemies appear from (<map>.sight, mined from human demos): the bot looks along
// one of the top bearings of the cell it is in (the next path cell while travelling).
// The rank is sampled every 1.5-3 s (cubed weights: the sampled-by-share bearing is 37
// deg off the sighting at the median, the top one 16, humans 14); the bearing itself
// follows the cell every frame. The leftover share of the weight leaves the writers'
// look alone. Travelling bots do not look behind unless the data says enemies mostly
// come from behind. Returns true when look_at was set.
static int aim_sight_picks, aim_sight_none, aim_sight_nodata, aim_sight_next;

static qboolean BOTLIB_AIM_SightLook(edict_t* self, qboolean moving)
{
	bot_aim_state_t* a = &self->bot.aim;
	float heading = RAD2DEG(atan2f(self->velocity[1], self->velocity[0]));
	vec3_t ilook, pos;
	bot_sight_t cand[BOT_SIGHT_K];

	if (a->sn_state == BOTLIB_SN_HOLD || BOTLIB_TAC_IntelLook(self, ilook))
		return false;
	VectorCopy(self->s.origin, pos);
	int nn = self->bot.next_node;
	if (moving && nn != INVALID && nn >= 0 && nn < numnodes && VectorDistance(nodes[nn].origin, self->s.origin) < 400.f)
		VectorCopy(nodes[nn].origin, pos);
	float since = BOTLIB_TAC_SecondsSinceAction();
	int n = BOTLIB_SIGHT_Lookup(pos, since < 20.f ? 1 : (since < 60.f ? 2 : 3), cand);
	float w[BOT_SIGHT_K], tot = 0.f, back = 0.f;
	for (int i = 0; i < n; i++)
	{
		w[i] = cand[i].w;
		tot += w[i];
		if (moving && fabsf(BOTLIB_AIM_AngleDiff(cand[i].yaw, heading)) > 120.f)
			back += w[i];
	}
	if (moving && back < 0.5f * tot)
		for (int i = 0; i < n; i++)
			if (fabsf(BOTLIB_AIM_AngleDiff(cand[i].yaw, heading)) > 120.f)
				w[i] *= 0.1f;
	if (level.framenum >= a->sight_until)
	{
		float sum = 0.f, c3[BOT_SIGHT_K];
		for (int i = 0; i < n; i++)
			sum += (c3[i] = w[i] * w[i] * w[i]);
		float r = random() * sum;
		a->sight_rank = -1;
		if (n && random() >= 0.35f * (1.f - tot))
			for (int i = 0; i < n; i++)
			{
				r -= c3[i];
				if (r < 0.f)
				{
					a->sight_rank = i;
					break;
				}
			}
		a->sight_until = level.framenum + (int)((1.5f + 1.5f * random()) * HZ);
		if (!n) aim_sight_nodata++;
		else if (a->sight_rank >= 0) aim_sight_picks++;
		else aim_sight_none++;
		if (bot_debug->value && level.framenum >= aim_sight_next)
		{
			aim_sight_next = level.framenum + 30 * HZ;
			gi.dprintf("BOTLIB_AIM SIGHT picks %d none %d nodata %d\n", aim_sight_picks, aim_sight_none, aim_sight_nodata);
			aim_sight_picks = aim_sight_none = aim_sight_nodata = 0;
		}
	}
	if (a->sight_rank < 0 || !n)
		return false;
	int k = a->sight_rank < n ? a->sight_rank : 0;
	if (w[k] < 0.5f * cand[k].w)
		for (int i = 0; i < n; i++)
			if (w[i] > w[k])
				k = i;
	vec3_t ang = { 0, cand[k].yaw, 0 }, fwd;
	AngleVectors(ang, fwd, NULL, NULL);
	float h = fminf(fmaxf(cand[k].dist, 300.f), 700.f);
	VectorScale(fwd, h, self->bot.bi.look_at);
	self->bot.bi.look_at[2] = h * tanf(DEG2RAD(fminf(fmaxf(cand[k].elev, -20.f), 15.f)));
	BOTLIB_AIM_LookLevel(self->bot.bi.look_at);
	return true;
}

// bot_humanlook: where the view goes when nothing forces it. A decision holds for a sampled dwell (gaps between gaze shifts:
// median 0.7 s, quartiles 0.4 and 1.75): along the movement direction with a human offset (median 37 deg moving, 25 at full
// speed), or along a bearing enemies appear from in humans' sight data, looked up further along the path, so the turn comes
// before the sighting. Knows only the sight table, sounds and the team's intel, never where an enemy is.
static float BOTLIB_AIM_HLOffset(float speed)
{
	static const float q[] = { 0.f, 6.f, 14.f, 30.f, 60.f, 90.f };	// less than humans' full spread (median 25 at full speed): the sight bearings supply the wide looks
	static const float p[] = { 0.f, 0.25f, 0.5f, 0.75f, 0.9f, 1.f };
	float u = random(), off = 0.f;
	for (int i = 1; i < 6; i++)
		if (u <= p[i])
		{
			off = q[i - 1] + (q[i] - q[i - 1]) * (u - p[i - 1]) / (p[i] - p[i - 1]);
			break;
		}
	if (speed < 200.f)
		off *= 1.4f;	// humans walking or strafing slowly: median 71
	return off;
}

static float BOTLIB_AIM_HLDwell(void)
{
	static const float q[] = { 0.25f, 0.4f, 0.7f, 1.75f, 3.5f };
	float u = random() * 4.f;
	int i = (int)u;
	return i >= 4 ? q[4] : q[i] + (q[i + 1] - q[i]) * (u - i);
}

static float BOTLIB_AIM_LeanMax(void);
// A bearing may be looked along: not behind a moving bot, not at the corpse just left
static qboolean BOTLIB_AIM_HLAllowed(edict_t* self, const bot_sight_t* c, qboolean moving)
{
	bot_aim_state_t* a = &self->bot.aim;
	if (moving && fabsf(BOTLIB_AIM_AngleDiff(c->yaw, a->hl_head)) > BOTLIB_AIM_LeanMax())
		return false;
	// bot_route 4: nor behind the way the bot really goes while the smoothed heading still lags a turn (TRAVELDBG, v5.0: the
	// placement's bearings were 8% of its moving frames backward)
	if (moving && (BOTLIB_RouteBits() & RT_LETGO) && self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1] >= 150.f * 150.f &&
		fabsf(BOTLIB_AIM_AngleDiff(c->yaw, RAD2DEG(atan2f(self->velocity[1], self->velocity[0])))) > 120.f)
		return false;
	return !(level.framenum < a->hl_kill_until && fabsf(BOTLIB_AIM_AngleDiff(c->yaw, a->hl_corpse_yaw)) < 40.f);
}

// Where the path will be by the time a turn started now is done
static void BOTLIB_AIM_HLAhead(edict_t* self, qboolean holding, float sp2, vec3_t ahead)
{
	vec3_t prev;
	float lead = BOTLIB_SG(SG_PLACE) ? SG_LEAD : HL_LEAD;
	float reach = lead * sqrtf(sp2), dist = 0.f;

	VectorCopy(self->s.origin, prev);
	VectorCopy(self->s.origin, ahead);
	if (!holding && sp2 >= 100.f * 100.f)
	{
		if (self->bot.node_list_count > self->bot.node_list_current)
		{
			for (int i = self->bot.node_list_current; i < self->bot.node_list_count && i < MAX_NODELIST && dist < reach; i++)
			{
				int n = self->bot.node_list[i];
				if (n < 0 || n >= numnodes)
					break;
				float seg = VectorDistance(prev, nodes[n].origin);
				if (dist + seg >= reach && seg > 1.f)
				{
					vec3_t step;
					VectorSubtract(nodes[n].origin, prev, step);
					VectorMA(prev, (reach - dist) / seg, step, ahead);
				}
				else
					VectorCopy(nodes[n].origin, ahead);
				dist += seg;
				VectorCopy(nodes[n].origin, prev);
			}
		}
		else
			VectorMA(self->s.origin, lead, self->velocity, ahead);
	}
}

// Bearings enemies appear from, where the path will be by the time a turn started now is done
static int BOTLIB_AIM_HLBearings(edict_t* self, qboolean holding, float sp2, bot_sight_t cand[BOT_SIGHT_K])
{
	vec3_t ahead;
	float since = BOTLIB_TAC_SecondsSinceAction();
	BOTLIB_AIM_HLAhead(self, holding, sp2, ahead);
	return BOTLIB_SIGHT_Lookup(ahead, since < 20.f ? 1 : (since < 60.f ? 2 : 3), cand);
}

// bot_view 32: where people look from here. <bot_view_lookdir>/<map>.look (lookagg.py, human pickup frames with no enemy
// in sight): per 64 u cell, round phase (0 all, 1 the first 20 s) and heading sector (0-7 by 45 deg while moving, 8
// any), the modes of people's view yaw with their pitch and share. The placement looks along these instead of the
// bearings enemies appear from when the cell ahead has them.
typedef struct { int cx, cy, cz, ph, sec, k; float yaw[3], pitch[3], w[3]; } look_cell_t;
static look_cell_t* look_cells;
static int look_n, look_cs = 64;
static char look_map[MAX_QPATH], look_dir[MAX_OSPATH];

static int look_cmp(const void* pa, const void* pb)
{
	const look_cell_t *a = pa, *b = pb;
	if (a->cx != b->cx) return a->cx < b->cx ? -1 : 1;
	if (a->cy != b->cy) return a->cy < b->cy ? -1 : 1;
	if (a->cz != b->cz) return a->cz < b->cz ? -1 : 1;
	if (a->ph != b->ph) return a->ph - b->ph;
	return a->sec - b->sec;
}

static void BOTLIB_AIM_LookLoad(void)
{
	char path[MAX_OSPATH * 2], line[512], tag[8], mapname[MAX_QPATH];
	free(look_cells);
	look_cells = NULL;
	look_n = 0;
	Q_strlcpy(look_map, level.mapname, sizeof(look_map));
	Q_strlcpy(look_dir, bot_view_lookdir->string, sizeof(look_dir));
	if (!look_dir[0])
		return;
	Q_snprintf(path, sizeof(path), "%s/%s.look", look_dir, level.mapname);
	FILE* f = fopen(path, "r");
	int nl = 0;
	if (!f || !fgets(line, sizeof(line), f) || sscanf(line, "%7s %63s %d %d", tag, mapname, &look_cs, &nl) < 4 || strcmp(tag, "LOOK1") || nl <= 0 || look_cs <= 0)
	{
		gi.dprintf("BOTLIB_AIM LOOK no table %s\n", path);
		if (f)
			fclose(f);
		return;
	}
	look_cells = malloc(sizeof(look_cell_t) * nl);
	while (look_n < nl && fgets(line, sizeof(line), f))
	{
		look_cell_t* c = &look_cells[look_n];
		int n, off = 0;
		if (line[0] != 'C' || sscanf(line + 1, "%d %d %d %d %d %d %d %n", &c->cx, &c->cy, &c->cz, &c->ph, &c->sec, &n, &c->k, &off) < 7 || c->k < 1 || c->k > 3)
			continue;
		const char* p = line + 1 + off;
		int ok = 1;
		for (int i = 0; i < c->k && ok; i++)
		{
			int used = 0;
			ok = sscanf(p, "%f %f %f %n", &c->yaw[i], &c->pitch[i], &c->w[i], &used) >= 3;
			p += used;
		}
		if (ok)
			look_n++;
	}
	fclose(f);
	qsort(look_cells, look_n, sizeof(look_cell_t), look_cmp);
	gi.dprintf("BOTLIB_AIM LOOK %s: %d cells\n", level.mapname, look_n);
}

// People's look modes at pos for a heading sector (-1 = not moving), as bearings; 0 = no data
static int BOTLIB_AIM_LookLookup(const vec3_t pos, int sector, bot_sight_t out[BOT_SIGHT_K])
{
	if (!bot_view_lookdir || strcmp(look_map, level.mapname) || strcmp(look_dir, bot_view_lookdir->string))
		BOTLIB_AIM_LookLoad();
	if (!look_n)
		return 0;
	look_cell_t key;
	key.cx = (int)floorf(pos[0] / look_cs);
	key.cy = (int)floorf(pos[1] / look_cs);
	key.cz = (int)floorf(pos[2] / look_cs);
	int early = BOTLIB_TAC_SecondsSinceAction() < 20.f;
	const int tries[4][2] = { { early, sector }, { 0, sector }, { early, 8 }, { 0, 8 } };
	for (int t = 0; t < 4; t++)
	{
		key.ph = tries[t][0];
		key.sec = tries[t][1];
		if (key.sec < 0)
			continue;
		const look_cell_t* c = bsearch(&key, look_cells, look_n, sizeof(look_cell_t), look_cmp);
		if (!c)
			continue;
		for (int i = 0; i < c->k; i++)
		{
			out[i].yaw = c->yaw[i];
			out[i].elev = -c->pitch[i];
			out[i].dist = 500.f;
			out[i].w = c->w[i];
		}
		return c->k;
	}
	return 0;
}

// The placement's candidates: people's look modes of the spot ahead when bot_view 32 has them, else the sight bearings
static int BOTLIB_AIM_PlaceBearings(edict_t* self, qboolean holding, float sp2, bot_sight_t cand[BOT_SIGHT_K])
{
	if (BOTLIB_PL_LOOK())
	{
		vec3_t ahead;
		int sector = -1;
		BOTLIB_AIM_HLAhead(self, holding, sp2, ahead);
		if (!holding && sp2 >= 100.f * 100.f)
			sector = ((int)floorf(fmodf(RAD2DEG(atan2f(self->velocity[1], self->velocity[0])) + 360.f, 360.f) / 45.f)) & 7;
		int n = BOTLIB_AIM_LookLookup(ahead, sector, cand);
		self->bot.aim.pl_look = n > 0;
		if (n)
			return n;
	}
	return BOTLIB_AIM_HLBearings(self, holding, sp2, cand);
}

// The bearing nearest the movement direction, of those with some weight. On human frames it sits a median 38 deg off the
// heading (their view: 36), on bot frames 33, and 32 off the sighting, about where the view is today at half the offset.
static qboolean BOTLIB_AIM_HLNearest(edict_t* self, float sp2, const bot_sight_t* cand, int n, float* yaw)
{
	bot_aim_state_t* a = &self->bot.aim;
	float best = 1e6f;
	for (int i = 0; i < n; i++)
	{
		float rel = fabsf(BOTLIB_AIM_AngleDiff(cand[i].yaw, a->hl_head));
		float score = rel + 0.5f * fabsf(BOTLIB_AIM_AngleDiff(cand[i].yaw, a->hl_yaw));	// and not a swing across the heading for a few degrees
		if (cand[i].w >= 0.15f && score < best && rel <= 100.f && BOTLIB_AIM_HLAllowed(self, &cand[i], sp2 >= 100.f * 100.f))
		{
			best = score;
			*yaw = cand[i].yaw;
		}
	}
	return best < 1e6f;
}

// bot_view 1: crosshair placement. At the first sight of an enemy people look 15 deg from them, bots 40 (compare.md
// finding 1): the bots' rest look is mostly the movement direction or the sight bearing nearest to it. Here the look
// rests on the bearings enemies appear from in the human sight data of the path ahead (0.35 s and 1 s ahead, so a
// corner is covered before it opens), at the sighting's height. The pick goes by the bearing's share squared; one
// looked at in the last 3 s counts half, so the corners are checked in the order they open instead of staring at the
// strongest; a bearing toward the team's predicted enemy path or a recent sound counts up to 4 times. A large turn for
// little gain is not worth it: the score is divided by 1 + (turn / 90)^2. At first sight the enemy is 7 deg from the
// nearest bearing of the cell for people and bots alike, 21 deg from the top one for people, 28-32 for bots.
static int pl_picks, pl_follow_lost;
static float BOTLIB_AIM_PlaceTurnCost(float d)
{
	d /= 90.f;
	return 1.f / (1.f + d * d);
}

static qboolean BOTLIB_AIM_PlaceChecked(bot_aim_state_t* a, float yaw)
{
	for (int i = 0; i < 4; i++)
		if (level.framenum < a->pl_chk_until[i] && fabsf(BOTLIB_AIM_AngleDiff(yaw, a->pl_chk_yaw[i])) < 25.f)
			return true;
	return false;
}

static qboolean BOTLIB_AIM_PlacePick(edict_t* self, qboolean holding, float sp2, const bot_sight_t* near_cand, int n_near)
{
	bot_aim_state_t* a = &self->bot.aim;
	bot_sight_t cand[2 * BOT_SIGHT_K], look[BOT_SIGHT_K];
	int n = 0;
	qboolean moving = !holding && sp2 >= 100.f * 100.f;
	qboolean people_look = BOTLIB_SG(SG_PLACE);	// people's look modes: no rotation among them, they look along the top one
	if (BOTLIB_PL_LOOK())
	{
		n_near = BOTLIB_AIM_PlaceBearings(self, holding, sp2, look);
		near_cand = look;
		people_look = people_look || a->pl_look;
	}
	for (int i = 0; i < n_near; i++)
		cand[n++] = near_cand[i];
	if (moving && !BOTLIB_SG(SG_PLACE))	// bot_sight 1: the cell a second ahead predicts the enemy worse than the one the bot is at
	{
		// the cell about a second ahead: bearings found only there are the corners about to open
		bot_sight_t far[BOT_SIGHT_K];
		vec3_t save;
		VectorCopy(self->velocity, save);
		VectorScale(self->velocity, 1.f / HL_LEAD, self->velocity);	// HLBearings looks HL_LEAD x speed ahead
		int nf = BOTLIB_AIM_PlaceBearings(self, holding, sp2 / (HL_LEAD * HL_LEAD), far);
		VectorCopy(save, self->velocity);
		for (int i = 0; i < nf; i++)
		{
			int dup = 0;
			for (int j = 0; j < n; j++)
				if (fabsf(BOTLIB_AIM_AngleDiff(far[i].yaw, cand[j].yaw)) < 15.f)
					dup = 1;
			if (!dup && n < 2 * BOT_SIGHT_K)
			{
				cand[n] = far[i];
				cand[n].w *= 0.8f;
				n++;
			}
		}
	}
	// What the bot knows of the enemy weighs in: the team's predicted path (intel) and a sound of the last 5 s
	float cue[2];
	int nc = 0;
	vec3_t ilook;
	if (BOTLIB_TAC_IntelLook(self, ilook))
		cue[nc++] = RAD2DEG(atan2f(ilook[1] - self->s.origin[1], ilook[0] - self->s.origin[0]));
	if (a->heard_frame && level.framenum - a->heard_frame < 5 * HZ)
		cue[nc++] = RAD2DEG(atan2f(a->heard_pos[1] - self->s.origin[1], a->heard_pos[0] - self->s.origin[0]));
	float best = 0.f, cur = self->s.angles[YAW];
	int k = -1;
	for (int i = 0; i < n; i++)
	{
		if (cand[i].w < 0.08f || !BOTLIB_AIM_HLAllowed(self, &cand[i], moving))
			continue;
		float sc = cand[i].w * cand[i].w * BOTLIB_AIM_PlaceTurnCost(BOTLIB_AIM_AngleDiff(cand[i].yaw, cur));
		if (moving && BOTLIB_SG(SG_PLACE) && BOTLIB_SG(SG_HEAD))
		{
			float rh = BOTLIB_AIM_AngleDiff(cand[i].yaw, a->hl_head) / 60.f;
			sc /= 1.f + rh * rh;
		}
		for (int c = 0; c < nc; c++)
		{
			float dc = BOTLIB_AIM_AngleDiff(cand[i].yaw, cue[c]) / 25.f;
			sc *= 1.f + 3.f * expf(-dc * dc);
		}
		if (!people_look && BOTLIB_AIM_PlaceChecked(a, cand[i].yaw))
			sc *= 0.5f;
		sc *= 0.85f + 0.3f * random();
		if (sc > best)
		{
			best = sc;
			k = i;
		}
	}
	if (k < 0)
		return false;
	a->pl_yaw = cand[k].yaw;
	a->hl_pitch = -fminf(fmaxf(cand[k].elev, -20.f), 15.f);
	int slot = 0;
	for (int i = 1; i < 4; i++)
		if (a->pl_chk_until[i] < a->pl_chk_until[slot])
			slot = i;
	a->pl_chk_yaw[slot] = cand[k].yaw;
	a->pl_chk_until[slot] = level.framenum + 3 * HZ;
	pl_picks++;
	return true;
}

// The heading lean's width (bot_sight 32: 60 deg). bot_route 8: with sight's resting view and view's placement both off the
// heading, travelling bots alone ran 53% of moving frames sideways to the view (people 46%) and looked a median 62 deg off the
// heading (people 50): the lean narrows to RT_CRAB_W and holds without bot_sight 32. bot_route 16: the persona's own sideways
// share alone against people's median (0.417, persona_move.py) widens or narrows it, x0.75-1.3.
// bot_route_lean: the width with bit 8 (deg, default 40); bot_route_leanmax: with bit 8, a moving bot's bearings stay within this
// of its heading (deg, default 120, the placement's own rule)
#define RT_SIDE_MED 0.417f
static cvar_t *bot_route_lean, *bot_route_leanmax;
static float BOTLIB_AIM_LeanMax(void)
{
	if (!bot_route_leanmax)
		bot_route_leanmax = gi.cvar("bot_route_leanmax", "120", 0);
	return (BOTLIB_RouteBits() & RT_CRAB) && bot_route_leanmax->value >= 60.f && bot_route_leanmax->value < 120.f ? bot_route_leanmax->value : 120.f;
}
static float BOTLIB_AIM_LeanW(edict_t* self)
{
	const int rb = BOTLIB_RouteBits();
	if (!bot_route_lean)
		bot_route_lean = gi.cvar("bot_route_lean", "40", 0);
	float w = (rb & RT_CRAB) ? (bot_route_lean->value >= 15.f && bot_route_lean->value <= 120.f ? bot_route_lean->value : 40.f) : 60.f;
	const float side = (rb & (RT_CRAB | RT_PERSONA)) == (RT_CRAB | RT_PERSONA) || ((rb & RT_PERSONA) && BOTLIB_SG(SG_HEAD)) ? BOTLIB_RoutePersonaSide(self) : -1.f;
	const float cw = BOTLIB_CloneLean(self);	// bot_clone 4096: the player's own off-heading in place of route 16's nudge
	if (cw > 0.f)
		return cw;
	if (side > 0.f)
	{
		const float k = side / RT_SIDE_MED;
		w *= k < 0.75f ? 0.75f : k > 1.3f ? 1.3f : k;
	}
	return w;
}

// Follow the picked bearing cell by cell while moving; when the path turns away from it, back to the heading
static void BOTLIB_AIM_PlaceFollow(edict_t* self, qboolean holding, float sp2)
{
	bot_aim_state_t* a = &self->bot.aim;
	bot_sight_t cand[BOT_SIGHT_K];
	int n = BOTLIB_AIM_PlaceBearings(self, holding, sp2, cand), k = -1;
	if (BOTLIB_SG(SG_PLACE) && n > 0)
	{
		// bot_sight 1: the best bearing of the cell the bot is at, every frame. Following the first pick cell by cell left
		// the goal on another bearing than the cell's top in half the first sights, where the top was 1-7 deg from the
		// enemy. A switch needs a clearly better bearing (x1.3), so neighbouring cells do not toss the view.
		qboolean moving = !holding && sp2 >= 100.f * 100.f;
		float bs = 0.f, cs = 0.f, cd = 35.f;
		int kb = -1, kc = -1;
		const float lean_w = BOTLIB_AIM_LeanW(self);
		for (int i = 0; i < n; i++)
		{
			if (cand[i].w < 0.08f || !BOTLIB_AIM_HLAllowed(self, &cand[i], moving))
				continue;
			float d = BOTLIB_AIM_AngleDiff(cand[i].yaw, a->pl_yaw), sc = cand[i].w * cand[i].w * BOTLIB_AIM_PlaceTurnCost(d);
			if (moving && (BOTLIB_SG(SG_HEAD) || lean_w != 60.f))
			{
				// bot_sight 32: bits 1-16 raised the moving frames that run sideways to the view, alone, from people's 46%
				// to 51%; offline this costs the first sight 0.8 deg and brings the goal to people's 52 deg off the heading
				float rh = BOTLIB_AIM_AngleDiff(cand[i].yaw, a->hl_head) / lean_w;
				sc /= 1.f + rh * rh;
			}
			if (sc > bs)
			{
				bs = sc;
				kb = i;
			}
			if (fabsf(d) < cd)
			{
				cd = fabsf(d);
				kc = i;
				cs = sc;
			}
		}
		k = (kb >= 0 && (kc < 0 || bs > 1.3f * cs)) ? kb : kc;
		if (k >= 0)
		{
			a->pl_yaw = cand[k].yaw;
			a->hl_pitch = -fminf(fmaxf(cand[k].elev, -20.f), 15.f);
			a->hl_yaw = a->pl_yaw + a->hl_off;
			return;
		}
		k = -1;
	}
	float bd = 35.f;
	for (int i = 0; i < n; i++)
	{
		float d = fabsf(BOTLIB_AIM_AngleDiff(cand[i].yaw, a->pl_yaw));
		if (cand[i].w >= 0.08f && d < bd)
		{
			bd = d;
			k = i;
		}
	}
	if (k >= 0)
	{
		a->pl_yaw = cand[k].yaw;
		a->hl_pitch = -fminf(fmaxf(cand[k].elev, -20.f), 15.f);
	}
	if (sp2 >= 100.f * 100.f && !holding && fabsf(BOTLIB_AIM_AngleDiff(a->pl_yaw, a->hl_head)) > 110.f &&
		(BOTLIB_PL_LOOK() || BOTLIB_SG(SG_PLACE)) && BOTLIB_AIM_PlacePick(self, holding, sp2, cand, n))
	{
		a->hl_yaw = a->pl_yaw + a->hl_off;	// the path turned away from it: the next spot to watch, not the heading
		return;
	}
	if (sp2 >= 100.f * 100.f && !holding && fabsf(BOTLIB_AIM_AngleDiff(a->pl_yaw, a->hl_head)) > 110.f)
	{
		float off = BOTLIB_AIM_HLOffset(sqrtf(sp2));
		a->hl_mode = HL_HEAD;
		a->hl_off = BOTLIB_AIM_AngleDiff(self->s.angles[YAW], a->hl_head) < 0.f ? -off : off;
		a->hl_yaw = a->hl_head + a->hl_off;
		pl_follow_lost++;
		return;
	}
	a->hl_yaw = a->pl_yaw + a->hl_off;
}

// bot_view 2: most of the bots' big turns (90 deg+ in 0.5 s: 12.6 a minute against people's 7.2) come from the rest look,
// not from fights: VIEWDBG on four maps gave half of them to following the path heading round its corners and a third to
// the jumps of the sight bearing followed cell by cell. People sweep: their view turns 38 deg/s while running (median,
// fullrate.md). The rest look's target may move at most VW_SWEEP deg/s, from where the view is when it takes over; a turn
// toward a sound, the sniper's hold and everything in a fight keep their speed.
#define VW_SWEEP 150.f
#define VW_TURNRUN 450.f
static void BOTLIB_AIM_RestSweep(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	if ((a->hl_mode == HL_FIXED && a->hl_src == VS_HEARD) || a->sn_state == BOTLIB_SN_HOLD)
	{
		a->vw_tgt_frame = 0;
		return;
	}
	if (!a->vw_tgt_frame || level.framenum - a->vw_tgt_frame > 1)
		a->vw_tgt = self->s.angles[YAW];
	float d = BOTLIB_AIM_AngleDiff(a->hl_yaw, a->vw_tgt), lim = VW_SWEEP * FRAMETIME;
	// ... except when the view is behind a moving bot and the goal is ahead: people turn and run instead of backing up
	// (7% of their moving frames look 135+ deg off the travel, bots 11%)
	float sp2 = self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1];
	if (sp2 >= 100.f * 100.f)
	{
		float h = RAD2DEG(atan2f(self->velocity[1], self->velocity[0]));
		if (fabsf(BOTLIB_AIM_AngleDiff(self->s.angles[YAW], h)) > 100.f && fabsf(BOTLIB_AIM_AngleDiff(a->hl_yaw, h)) < 90.f)
			lim = VW_TURNRUN * FRAMETIME;
	}
	// bot_fire 16: people close on the spot over the last second before a sight, from 27 deg off to 13 (bots 34 to 31): a goal
	// on a corner (placement or a call) within 45 deg is closed at 300 deg/s; the larger re-aims keep the sweep, so no big turns
	if (BOTLIB_FI(FI_PLACE) && fabsf(d) <= 45.f && (a->hl_mode == HL_PLACE || (a->hl_mode == HL_FIXED && a->hl_src == VS_CUE)))
		lim = fmaxf(lim, 300.f * FRAMETIME);
	a->vw_tgt = anglemod(a->vw_tgt + (d > lim ? lim : d < -lim ? -lim : d));	// HLFilter turns toward this, hl_yaw stays the goal
	a->vw_tgt_frame = level.framenum;
}

// bot_sight 2: the team's picture of the enemy. At people's first sights of an enemy a mate had seen that enemy within
// the 10 s before in 78% of cases (the bots' own games: 76%), and a view resting on where the mate last saw him would
// be 1-8 deg off (1 s old: 7 deg), where the bots' view is 30 (an/policy.py of the v5sight test). People's own view
// is 14 deg off whether or not a mate saw him, so the picture only pulls the rest look some of the time
// (bot_sight_cue), onto the corner it implies: the bot's look mode or sight bearing nearest it, else the spot itself.
// A sighting reaches the team after a callout delay (0.4-1.0 s), off by 40 u plus 4% of the distance (at most 150);
// the spotter must have had him within 60 deg of its view or be fighting him. Bots only: a human mate's view is unknown.
#define SG_CUE_LIFE 4.f		// s a sighting is used
#define SG_CUE_NEAR 200.f
// bot_wallaim: see BOTLIB_AIM_WallStat
static cvar_t* bot_wallaim;
#define WA_CORNER 1	// the team call's look holds the corner it snapped to (no following of newer calls)
#define WA_STAT 128
static cvar_t* bot_wallaim_b;	// team 2's bot_wallaim for the head-to-head form (-1 = bot_wallaim)
int BOTLIB_WallAimBits(void)
{
	if (!bot_wallaim)
	{
		bot_wallaim = gi.cvar("bot_wallaim", "0", 0);
		bot_wallaim_b = gi.cvar("bot_wallaim_b", "-1", 0);
	}
	return (int)bot_wallaim->value;
}
static int BOTLIB_WallAimBitsOf(edict_t* self)
{
	const int bits = BOTLIB_WallAimBits();
	if (bot_wallaim_b->value >= 0.f && self && self->client && self->client->resp.team == TEAM2)
		return (bits & 128) | ((int)bot_wallaim_b->value & ~128);
	return bits;
}
#define SG_CUE_FAR 2500.f
#define SG_CUE_SNAP 30.f		// deg: a look mode or sight bearing this close to the spot is the corner to watch
typedef struct { vec3_t pos, ppos; int seen, pseen, due; } sg_pic_t;
static float BOTLIB_AIM_OffTo(edict_t* self, edict_t* e);
static sg_pic_t sg_pic[MAX_TEAMS + 1][MAX_CLIENTS + 1];
static int sg_notes, sg_cues, sg_snaps;

static sg_pic_t* BOTLIB_AIM_SightPic(int team, int ei)
{
	if (team < 1 || team > MAX_TEAMS || ei < 1 || ei > MAX_CLIENTS)
		return NULL;
	sg_pic_t* e = &sg_pic[team][ei];
	if (e->due && level.framenum >= e->due)
	{
		VectorCopy(e->ppos, e->pos);
		e->seen = e->pseen;
		e->due = 0;
	}
	return e;
}

void BOTLIB_AIM_SightNote(edict_t* self, edict_t* enemy)
{
	if (!BOTLIB_SG(SG_TEAM) || !self->client || !enemy || !enemy->client || !teamplay->value || !team_round_going || lights_camera_action > 0)
		return;
	sg_pic_t* e = BOTLIB_AIM_SightPic(self->client->resp.team, (int)(enemy - g_edicts));
	if (!e || e->due)
		return;
	if (BOTLIB_AIM_OffTo(self, enemy) > 60.f && !(self->bot.aim.engaged && self->enemy == enemy))
		return;
	float d = VectorDistance(self->s.origin, enemy->s.origin), r = fminf(40.f + 0.04f * d, 150.f) * sqrtf(random()), ang = 2.f * M_PI * random();
	VectorCopy(enemy->s.origin, e->ppos);
	e->ppos[0] += r * cosf(ang);
	e->ppos[1] += r * sinf(ang);
	e->pseen = level.framenum;
	e->due = level.framenum + (int)((0.4f + 0.6f * random()) * HZ);
	sg_notes++;
}

// The nearest enemy of the picture worth a look from here: fresh, alive, not too near or far, not behind a moving bot
static qboolean BOTLIB_AIM_TeamCue(edict_t* self, qboolean moving, vec3_t out, int* who)
{
	bot_aim_state_t* a = &self->bot.aim;
	int team = self->client->resp.team;
	float best = 1e9f, round_age = BOTLIB_TAC_SecondsSinceAction();
	for (int ei = 1; ei <= game.maxclients && ei <= MAX_CLIENTS; ei++)
	{
		sg_pic_t* e = BOTLIB_AIM_SightPic(team, ei);
		edict_t* en = &g_edicts[ei];
		if (!e || !e->seen || !en->inuse || !en->client || !IS_ALIVE(en) || en->client->resp.team == team)
			continue;
		float age = (level.framenum - e->seen) * FRAMETIME;
		if (age > SG_CUE_LIFE || age > round_age)
			continue;
		float d = VectorDistance(self->s.origin, e->pos);
		if (d < SG_CUE_NEAR || d > SG_CUE_FAR)
			continue;
		float yaw = RAD2DEG(atan2f(e->pos[1] - self->s.origin[1], e->pos[0] - self->s.origin[0]));
		if (moving && fabsf(BOTLIB_AIM_AngleDiff(yaw, a->hl_head)) > BOTLIB_AIM_LeanMax())
			continue;
		float sc = d * (1.f + 0.5f * age);
		if (sc < best)
		{
			best = sc;
			VectorCopy(e->pos, out);
			*who = ei;
		}
	}
	return best < 1e9f;
}

// bot_clone 262144: a moving bot's look at a mate's call leans toward its heading by the player's own share. The call look is
// the moving bots' largest view source alone (42% of moving frames on urban2, 57% of them sideways to the view; the placement
// 0.48, the heading 0.41): bots ran 0.52 of their moving frames alone sideways and 0.09 backward (people 0.46 and 0.07). The
// look keeps bot_clone_cuelean % (default 65) of its angle off the heading, times the player's sideways share alone over
// people's median (bot_route 16's persona file), 35-100%; a clamp at 50 deg piled the looks up just past the sideways line
static float BOTLIB_AIM_CueLean(edict_t* self, float yaw)
{
	bot_aim_state_t* a = &self->bot.aim;
	if (!(BOTLIB_CloneBits() & 262144) || !a->hl_head_valid || self->bot.see_enemies)
		return yaw;
	const float sp2 = self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1];
	if (sp2 < 150.f * 150.f)
		return yaw;
	return anglemod(a->hl_head + BOTLIB_AIM_AngleDiff(yaw, a->hl_head) * BOTLIB_CloneCueLeanW(self, BOTLIB_RoutePersonaSide(self)));
}

static qboolean BOTLIB_AIM_CueLook(edict_t* self, qboolean holding, float sp2)
{
	bot_aim_state_t* a = &self->bot.aim;
	vec3_t pos, eye;
	int who = 0;
	if (!BOTLIB_AIM_TeamCue(self, !holding && sp2 >= 100.f * 100.f, pos, &who))
		return false;
	VectorCopy(self->s.origin, eye);
	eye[2] += self->viewheight;
	float yaw = RAD2DEG(atan2f(pos[1] - eye[1], pos[0] - eye[0]));
	float pitch = -RAD2DEG(atan2f(pos[2] + 11.f - eye[2], fmaxf(VectorDistanceXY(pos, eye), 1.f)));
	bot_sight_t cand[BOT_SIGHT_K];
	int n = BOTLIB_AIM_PlaceBearings(self, holding, sp2, cand), k = -1;
	// bot_wallaim 1: the call is a spot to watch the corner of, not a radar: snap within 30 deg as without bot_sight 4
	float bd = BOTLIB_SG(SG_STICK) && !(BOTLIB_WallAimBitsOf(self) & WA_CORNER) ? 12.f : SG_CUE_SNAP, raw = yaw;
	for (int i = 0; i < n; i++)
	{
		float d = fabsf(BOTLIB_AIM_AngleDiff(cand[i].yaw, yaw));
		if (cand[i].w >= 0.08f && d < bd)
		{
			bd = d;
			k = i;
		}
	}
	if (k >= 0)
	{
		yaw = cand[k].yaw;
		pitch = -fminf(fmaxf(cand[k].elev, -20.f), 15.f);
		sg_snaps++;
	}
	a->hl_yaw = BOTLIB_AIM_CueLean(self, yaw + 3.f * BOTLIB_AIM_Gaussian());
	a->hl_pitch = fminf(fmaxf(pitch, -20.f), 20.f);
	a->hl_mode = HL_FIXED;
	a->hl_src = VS_CUE;
	a->sg_cue_ei = who;
	a->sg_cue_off = BOTLIB_AIM_AngleDiff(a->hl_yaw, raw);
	sg_cues++;
	return true;
}

// bot_sight 4: between decisions the cue follows the newest call about its enemy; when he is gone from the picture, decide anew
static void BOTLIB_AIM_CueFollow(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	int ei = a->sg_cue_ei;
	sg_pic_t* e = BOTLIB_AIM_SightPic(self->client->resp.team, ei);
	edict_t* en = (ei >= 1 && ei <= MAX_CLIENTS) ? &g_edicts[ei] : NULL;
	if (!e || !e->seen || !en || !en->inuse || !IS_ALIVE(en) || (level.framenum - e->seen) * FRAMETIME > SG_CUE_LIFE ||
		VectorDistance(self->s.origin, e->pos) < SG_CUE_NEAR)
	{
		a->hl_next = level.framenum;
		return;
	}
	// bot_wallaim 1: the look stays on the corner it took; it does not follow newer calls through the wall
	if (BOTLIB_WallAimBitsOf(self) & WA_CORNER)
		return;
	a->hl_yaw = BOTLIB_AIM_CueLean(self, RAD2DEG(atan2f(e->pos[1] - self->s.origin[1], e->pos[0] - self->s.origin[0])) + a->sg_cue_off);
}

// bot_fire 4: a spot behind a wall in the near half of the line (the enemy went round a corner, or the bot did) is not where
// he shows next; the sight bearing of the bot's cell within 25 deg of it (no further than 1.3 x the spot) is. dir (eye to the
// spot) is turned onto that bearing at the same length. Returns whether it turned.
static int fi_corner_looks;
static qboolean BOTLIB_AIM_FICorner(edict_t* self, const vec3_t eye, vec3_t dir)
{
	if (!BOTLIB_FI(FI_CORNER))
		return false;
	float dist = VectorLength(dir);
	if (dist < 96.f)
		return false;
	vec3_t end;
	VectorAdd(eye, dir, end);
	trace_t tr = gi.trace(eye, NULL, NULL, end, self, MASK_SOLID);
	if (tr.fraction >= 0.5f || (1.f - tr.fraction) * dist <= 64.f)
		return false;
	bot_sight_t cand[BOT_SIGHT_K];
	int n = BOTLIB_SIGHT_Lookup(self->s.origin, 0, cand), k = -1;
	float syaw = RAD2DEG(atan2f(dir[1], dir[0])), bd = 25.f;
	for (int i = 0; i < n; i++)
	{
		float d = fabsf(BOTLIB_AIM_AngleDiff(cand[i].yaw, syaw));
		if (cand[i].w >= 0.08f && cand[i].dist <= 1.3f * dist + 128.f && d < bd)
		{
			bd = d;
			k = i;
		}
	}
	if (k < 0)
		return false;
	vec3_t ang = { -fminf(fmaxf(cand[k].elev, -20.f), 15.f), cand[k].yaw, 0 };
	AngleVectors(ang, dir, NULL, NULL);
	VectorScale(dir, dist, dir);
	fi_corner_looks++;
	return true;
}

// bot_fire 16: sights after a sound are 30 deg off for bots, 16 for people: the heard spot (fuzzed by 10-20% of the distance)
// is not where he shows; the sight bearing of the bot's cell within 30 deg of it is. Returns whether it snapped.
static int fi_snaps, fi_holdlast;
static qboolean BOTLIB_AIM_FISnap(edict_t* self, qboolean holding, float sp2, float* yaw, float* pitch)
{
	if (!BOTLIB_FI(FI_PLACE) || !BOTLIB_VW(VW_PLACE))
		return false;
	bot_sight_t cand[BOT_SIGHT_K];
	int n = BOTLIB_AIM_PlaceBearings(self, holding, sp2, cand), k = -1;
	float bd = 30.f;
	for (int i = 0; i < n; i++)
	{
		float d = fabsf(BOTLIB_AIM_AngleDiff(cand[i].yaw, *yaw));
		if (cand[i].w >= 0.08f && d < bd)
		{
			bd = d;
			k = i;
		}
	}
	if (k < 0)
		return false;
	*yaw = cand[k].yaw;
	*pitch = -fminf(fmaxf(cand[k].elev, -20.f), 15.f);
	fi_snaps++;
	return true;
}

static void BOTLIB_AIM_HLDecide(edict_t* self, qboolean holding, float sp2)
{
	bot_aim_state_t* a = &self->bot.aim;
	edict_t* ce = a->contact_enemy;
	float speed = sqrtf(sp2);

	if (self->bot.see_enemies)
		return;
	if (sp2 >= 100.f * 100.f)
	{
		// The view leads a corner: toward the path a moment ahead, while the bot is really going that way
		float h = RAD2DEG(atan2f(self->velocity[1], self->velocity[0]));
		int nn = self->bot.next_node;
		if (!holding && nn >= 0 && nn < numnodes && VectorDistanceXY(self->s.origin, nodes[nn].origin) > 48.f)
		{
			float p = RAD2DEG(atan2f(nodes[nn].origin[1] - self->s.origin[1], nodes[nn].origin[0] - self->s.origin[0]));
			if (fabsf(BOTLIB_AIM_AngleDiff(p, h)) < 60.f)
				h = p;
		}
		if (a->hl_head_valid && level.framenum - a->hl_head_frame <= HZ / 2 && !holding && BOTLIB_TravelReverse(self, h, a->hl_head))
		{
			// bot_travel 8: people who turn round bring the view within 90 deg of the new way in 0.34 s (bots 0.62): a new look from the new heading
			a->hl_head = h;
			a->hl_next = level.framenum;
		}
		else if (a->hl_head_valid && level.framenum - a->hl_head_frame <= HZ / 2)
		{
			// Follow slowly when the bot reverses: a human backing up keeps looking forward (7% of frames over 120 deg off)
			float d = BOTLIB_AIM_AngleDiff(h, a->hl_head) * 0.5f;
			float lim = (fabsf(d) > 60.f ? 180.f : 300.f) * FRAMETIME;
			a->hl_head = anglemod(a->hl_head + (d > lim ? lim : (d < -lim ? -lim : d)));
		}
		else
			a->hl_head = h;
		a->hl_head_valid = true;
		a->hl_head_frame = level.framenum;
	}
	else if (!a->hl_head_valid)
	{
		a->hl_head = self->s.angles[YAW];
		a->hl_head_valid = true;
	}

	// The enemy just died: within a moment look off the corpse and on with the movement
	if (ce && BOTLIB_AIM_HLDead(ce) && ce != a->hl_kill_who && (level.framenum - a->last_seen_frame) * FRAMETIME <= 2.f)
	{
		a->hl_kill_who = ce;
		a->hl_kill_until = level.framenum + 4 * HZ;
		a->hl_corpse_yaw = RAD2DEG(atan2f(ce->s.origin[1] - self->s.origin[1], ce->s.origin[0] - self->s.origin[0]));
		a->hl_next = level.framenum + (int)((0.3f + 0.9f * random()) * HZ);
	}

	vec3_t eye;
	VectorCopy(self->s.origin, eye);
	eye[2] += self->viewheight;

	// A fresh sound overrides the dwell, some of the time
	qboolean heard = a->heard_frame > a->hl_heard_seen && level.framenum < a->heard_look_until && a->heard_who && a->heard_who->inuse &&
		level.framenum >= a->hl_kill_until;
	if (heard)
	{
		a->hl_heard_seen = a->heard_frame;
		heard = random() < 0.8f;
	}

	// bot_clone_x 16: a corner within 400 u ends an ahead look; the next decision takes the corner's pre-aim
	if (a->hl_mode == HL_HEAD && !holding && (BOTLIB_CloneXBits() & 16) && BOTLIB_CloneXAheadCut(self))
		a->hl_next = level.framenum;
	if (heard || level.framenum >= a->hl_next)
	{
		float dwell = BOTLIB_AIM_HLDwell(), xdw = 0.f;
		qboolean xahead = false;
		vec3_t dir, ilook;
		int nn = self->bot.next_node;
		a->hl_mode = HL_HEAD;
		a->hl_off = BOTLIB_AIM_HLOffset(speed);
		if ((BOTLIB_AIM_AngleDiff(self->s.angles[YAW], a->hl_head) < 0.f) == (random() < 0.75f))	// mostly stays on the side it is on
			a->hl_off = -a->hl_off;

		if (a->sn_state == BOTLIB_SN_HOLD)
			a->hl_mode = HL_WRITER;
		else if (heard)
		{
			VectorSubtract(a->heard_pos, eye, dir);
			a->hl_yaw = RAD2DEG(atan2f(dir[1], dir[0]));
			a->hl_mode = HL_FIXED;
			a->hl_src = VS_HEARD;
			BOTLIB_AIM_FISnap(self, holding, sp2, &a->hl_yaw, &a->hl_pitch);
			dwell = 0.5f + 0.7f * random();
		}
		else if (!holding && (BOTLIB_CloneXBits() & 16) && BOTLIB_CloneXAhead(self, &xdw))
		{
			// bot_clone_x 16: a look along the heading, held for the player's own run
			a->hl_off = Q_clipf(10.f * BOTLIB_AIM_Gaussian(), -25.f, 25.f);
			dwell = xdw;
			xahead = true;
		}
		else if (BOTLIB_SG(SG_TEAM) && random() < bot_sight_cue->value && BOTLIB_AIM_CueLook(self, holding, sp2))
			dwell = 0.6f + 0.8f * random();
		else if (random() < (BOTLIB_VW(VW_PLACE) ? 0.3f : 0.6f) && BOTLIB_TAC_IntelLook(self, ilook))
		{
			VectorSubtract(ilook, eye, dir);
			a->hl_yaw = RAD2DEG(atan2f(dir[1], dir[0]));
			a->hl_mode = HL_FIXED;
			a->hl_src = VS_INTEL;
		}
		else if (BOTLIB_LETH_RifleLook(self, holding, sp2, &a->hl_yaw, &a->hl_pitch, &dwell))
		{
			a->hl_mode = HL_FIXED;	// bot_leth 4: a lane of people's rifle first sights
			a->hl_src = VS_FIXED;
		}
		else
		{
			bot_sight_t cand[BOT_SIGHT_K];
			float sum = 0.f, c3[BOT_SIGHT_K], r = random(), near_yaw = 0.f;
			int n = BOTLIB_AIM_HLBearings(self, holding, sp2, cand);
			qboolean has_near = !holding && BOTLIB_AIM_HLNearest(self, sp2, cand, n, &near_yaw);
			for (int i = 0; i < n; i++)
			{
				c3[i] = BOTLIB_AIM_HLAllowed(self, &cand[i], !holding && sp2 >= 100.f * 100.f) ? cand[i].w * cand[i].w * cand[i].w : 0.f;
				sum += c3[i];
			}
			// bot_sight 16: holding bots' first sights were 44-50 deg off (people 14): 40% of their decisions were a random
			// draw among the bearings and 20% the hold driver's look; the placement's best bearing of the cell is 26
			qboolean hold_place = holding && BOTLIB_SG(SG_HOLD);
			if (sum > 0.f && r < (holding ? (hold_place ? 0.f : 0.4f) : 0.05f))
			{
				float w = random() * sum;
				for (int i = 0; i < n; i++)
				{
					w -= c3[i];
					if (w < 0.f && c3[i] > 0.f)
					{
						a->hl_yaw = cand[i].yaw + 5.f * BOTLIB_AIM_Gaussian();
						a->hl_pitch = -fminf(fmaxf(cand[i].elev, -20.f), 15.f);
						a->hl_mode = HL_FIXED;
						a->hl_src = VS_FIXED;
						dwell = fminf(dwell, 1.f);
						break;
					}
				}
			}
			else if (BOTLIB_VW(VW_PLACE) && r < (holding ? (hold_place ? 2.f : 0.8f) : 0.97f) && BOTLIB_AIM_PlacePick(self, holding, sp2, cand, n))
			{
				a->hl_off = 4.f * BOTLIB_AIM_Gaussian();
				a->hl_mode = HL_PLACE;
				dwell = fminf(fmaxf(dwell, 0.5f), 1.75f);
			}
			else if (has_near && r < 0.9f)
			{
				a->hl_near = near_yaw;
				a->hl_off = 5.f * BOTLIB_AIM_Gaussian();
				a->hl_mode = HL_NEAR;
				dwell = fminf(dwell, 1.f);
			}
			else if (holding)
				a->hl_mode = HL_WRITER;
		}

		if (BOTLIB_LookBits() & 4)	// bot_look 4: the decision may end in a glance back to the path
			BOTLIB_LookDecided(self, !heard && !xahead && (a->hl_mode == HL_PLACE || a->hl_mode == HL_NEAR || (a->hl_mode == HL_HEAD && fabsf(a->hl_off) >= 20.f)),
				!holding && sp2 >= 100.f * 100.f);
		// Pitch: rests a little below the horizon (median 3.6 deg, quartiles -0.2 and 9.7), leans with the path, changes little
		if (a->hl_mode != HL_FIXED && a->hl_mode != HL_PLACE)
		{
			float rest = 3.6f + 7.f * BOTLIB_AIM_Gaussian();
			if (!holding && nn >= 0 && nn < numnodes)
			{
				float h = VectorDistanceXY(self->s.origin, nodes[nn].origin);
				if (h > 64.f)
				{
					float el = RAD2DEG(atan2f(nodes[nn].origin[2] - self->s.origin[2], h));
					if (fabsf(el) > 8.f)
						rest -= 0.5f * fminf(fmaxf(el, -40.f), 40.f);
				}
			}
			a->hl_pitch_rest += 0.7f * (rest - a->hl_pitch_rest);
			a->hl_pitch = a->hl_pitch_rest;
		}
		if ((BOTLIB_CloneBits() & 16) && !xahead)
			dwell = fmaxf(0.15f, dwell * BOTLIB_CloneDwell(self) * BOTLIB_LevelDwell());	// bot_clone 16: the player's look-decision rate; bot_level_dwell
		if (BOTLIB_LookBits() & 2)
			dwell = fmaxf(0.15f, dwell * BOTLIB_LookDwell(self));	// bot_look 2: the player's look-decision rate after a sight
		a->hl_next = level.framenum + (int)(dwell * HZ);
	}

	if (a->hl_mode == HL_PLACE)
		BOTLIB_AIM_PlaceFollow(self, holding, sp2);
	if (a->hl_mode == HL_FIXED && a->hl_src == VS_CUE && BOTLIB_SG(SG_STICK))
		BOTLIB_AIM_CueFollow(self);
	if (a->hl_mode == HL_FIXED)
		BOTLIB_LETH_RifleFollow(self, &a->hl_yaw, &a->hl_pitch);
	if (a->hl_mode == HL_NEAR)
	{
		// Follow the bearing cell by cell; a jump to another one waits for the next decision
		bot_sight_t cand[BOT_SIGHT_K];
		float y;
		int n = BOTLIB_AIM_HLBearings(self, holding, sp2, cand);
		if (BOTLIB_AIM_HLNearest(self, sp2, cand, n, &y) && fabsf(BOTLIB_AIM_AngleDiff(y, a->hl_near)) <= 45.f)
			a->hl_near = y;
		else if (sp2 >= 100.f * 100.f && fabsf(BOTLIB_AIM_AngleDiff(a->hl_near, a->hl_head)) > 100.f)
		{
			// The bot has turned away from it
			a->hl_mode = HL_HEAD;
			a->hl_off = BOTLIB_AIM_AngleDiff(self->s.angles[YAW], a->hl_head) < 0.f ? -BOTLIB_AIM_HLOffset(speed) : BOTLIB_AIM_HLOffset(speed);
		}
		if (a->hl_mode == HL_NEAR)
			a->hl_yaw = a->hl_near + a->hl_off;
	}
	if (BOTLIB_LookBits() & 4)
	{
		float loff, ldw;
		if (BOTLIB_LookPathNow(self, a->hl_mode == HL_PLACE || a->hl_mode == HL_NEAR || a->hl_mode == HL_HEAD, !holding && sp2 >= 100.f * 100.f, &loff, &ldw))
		{
			a->hl_mode = HL_HEAD;	// bot_look 4: back to the path for the player's own path-run length
			a->hl_off = loff;
			a->hl_next = level.framenum + (int)(ldw * HZ + 0.5f);
		}
	}
	if (a->hl_mode == HL_HEAD)
		a->hl_yaw = a->hl_head + a->hl_off;
	// bot_clone_x 16: an ahead look stays on the run's own heading (hl_head leads toward the next node, up to 60 deg off it)
	if (a->hl_mode == HL_HEAD && sp2 >= 100.f * 100.f && (BOTLIB_CloneXBits() & 16) && BOTLIB_CloneXAheadOn(self))
		a->hl_yaw = RAD2DEG(atan2f(self->velocity[1], self->velocity[0])) + a->hl_off;
	else if (a->hl_mode == HL_WRITER && !VectorEmpty(self->bot.bi.look_at))
	{
		vec3_t ang;
		vectoangles(self->bot.bi.look_at, ang);
		a->hl_yaw = ang[YAW] + (a->sn_state == BOTLIB_SN_HOLD ? 0.f : a->hl_off * 0.25f);
		if (a->sn_state == BOTLIB_SN_HOLD)
			a->hl_pitch = ang[PITCH];
	}
	if (level.framenum < a->hl_kill_until)
	{
		float off = BOTLIB_AIM_AngleDiff(a->hl_yaw, a->hl_corpse_yaw);
		if (fabsf(off) < 40.f)
			a->hl_yaw = a->hl_corpse_yaw + (off < 0.f ? -1.f : 1.f) * (40.f + fabsf(off));
	}
	if (BOTLIB_VW(VW_TURN))
		BOTLIB_AIM_RestSweep(self);
	a->hl_frame = level.framenum;
}

// Look intent, applied after every look_at writer (nav look, hold watch, gaze,
// intel, hearing) has run. Priority, highest first:
//   1. a fight (BOTLIB_AIM_Think drives the view itself)
//   2. the spot an enemy was last seen at, for 3 s (pre-aim the corner)
//   3. a sound heard while holding
//   4. where humans first saw enemies from here (sight data), unless an intel path is tracked
//   5. whatever the writers chose: hold watch / danger cell / intel / path
//   6. travelling: never face backward against the direction of travel
void BOTLIB_AIM_LookArbiter(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;

	a->vw_src = VS_OTHER;
	if (!bot_aim->value || self->deadflag != DEAD_NO || self->bot.touching_ladder || self->waterlevel > 1)
		return;
	float since = (level.framenum - a->last_seen_frame) * FRAMETIME;
	qboolean hl = BOTLIB_AIM_HLOn(self);
	if (a->engaged && since <= 0.7f && !(hl && BOTLIB_AIM_HLReleased(self)))
	{
		a->vw_src = VS_FIGHT;
		return;
	}

	vec3_t eye;
	VectorCopy(self->s.origin, eye);
	eye[2] += self->viewheight;

	if (level.framenum >= a->dmg_look_frame && level.framenum < a->dmg_look_until && !self->bot.see_enemies)
	{
		float yaw = a->dmg_yaw;
		// the first glance of a wrong-way turn: the mirror image of the bearing about the heading at the hit
		if (a->dmg_wrong && level.framenum < a->dmg_look_frame + (int)(0.35f * HZ))
			yaw = a->dmg_hit_yaw - BOTLIB_AIM_AngleDiff(a->dmg_yaw, a->dmg_hit_yaw);
		vec3_t ang = { 0, yaw, 0 }, fwd;
		AngleVectors(ang, fwd, NULL, NULL);
		VectorScale(fwd, 512.f, self->bot.bi.look_at);
		BOTLIB_AIM_LookLevel(self->bot.bi.look_at);
		a->vw_src = VS_DMG;
		return;
	}

	edict_t* ce = a->contact_enemy;
	float last_for = 3.0f;
	if (BOTLIB_SG(SG_LAST) && since > 3.0f && a->last_target_valid)
	{
		// People keep watching where the enemy went: at their first sights the enemy is 12 deg off when they had seen
		// him before in the round. On a moving bot the spot must not be behind (the turn-and-run rule of bot_view 2).
		float sp2l = self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1];
		float yl = RAD2DEG(atan2f(a->last_target[1] - eye[1], a->last_target[0] - eye[0]));
		float hl = RAD2DEG(atan2f(self->velocity[1], self->velocity[0]));
		// bot_route 4: a travelling bot lets the spot go at 3 s as people do (look back 6-7% of moving frames from 1 s on): the
		// 6 s hold is for a bot that stands or walks
		if (sp2l < 100.f * 100.f || (fabsf(BOTLIB_AIM_AngleDiff(yl, hl)) <= 120.f && !((BOTLIB_RouteBits() & RT_LETGO) && sp2l >= 150.f * 150.f)))
			last_for = 6.0f;
	}
	if (a->last_seen_frame && since <= last_for && a->last_target_valid && ce && ce->inuse && ce->deadflag == DEAD_NO && !(hl && BOTLIB_AIM_HLDead(ce)) &&
		!self->bot.see_enemies && VectorDistance(eye, a->last_target) > 96.f && !BOTLIB_TravelLetGo(self, since, a->last_target))
	{
		VectorSubtract(a->last_target, eye, self->bot.bi.look_at);
		if (level.framenum >= a->sup_until)
			BOTLIB_AIM_FICorner(self, eye, self->bot.bi.look_at);
		a->vw_src = level.framenum < a->sup_until ? VS_SUP : VS_LAST;
		return;
	}

	qboolean holding = (a->overwatch_until > level.framenum || a->position_hold_until > level.framenum ||
		a->sn_state == BOTLIB_SN_HOLD || self->bot.node_poi_holding);
	if (holding && level.framenum < a->heard_look_until && !self->bot.see_enemies && a->heard_who && a->heard_who->inuse)
	{
		VectorSubtract(a->heard_pos, eye, self->bot.bi.look_at);
		if (BOTLIB_FI(FI_PLACE))
		{
			float y = RAD2DEG(atan2f(self->bot.bi.look_at[1], self->bot.bi.look_at[0])), pt = 0.f, d = VectorLength(self->bot.bi.look_at);
			if (BOTLIB_AIM_FISnap(self, true, 0.f, &y, &pt))
			{
				vec3_t ang = { pt, y, 0 };
				AngleVectors(ang, self->bot.bi.look_at, NULL, NULL);
				VectorScale(self->bot.bi.look_at, fmaxf(d, 128.f), self->bot.bi.look_at);
			}
		}
		a->vw_src = VS_HEARD;
		return;
	}
	// bot_fire 16: at holding bots' first sights their own earlier sight of that enemy is 11 deg off, the best sight bearing 26
	// (people 13.5): a hold keeps watching where it last saw him for up to 12 s
	if (BOTLIB_FI(FI_PLACE) && holding && a->last_seen_frame && since <= 12.f && a->last_target_valid && ce && ce->inuse &&
		ce->deadflag == DEAD_NO && !(hl && BOTLIB_AIM_HLDead(ce)) && !self->bot.see_enemies && VectorDistance(eye, a->last_target) > 96.f)
	{
		VectorSubtract(a->last_target, eye, self->bot.bi.look_at);
		a->vw_src = VS_LAST;
		fi_holdlast++;
		return;
	}

	float sp2 = self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1];
	if (hl)
	{
		hl_stat_hold += holding;
		BOTLIB_AIM_HLDecide(self, holding, sp2);
		a->vw_src = a->hl_mode == HL_HEAD ? VS_HEAD : a->hl_mode == HL_NEAR ? VS_NEAR : a->hl_mode == HL_WRITER ? VS_WRITER :
			a->hl_mode == HL_PLACE ? VS_PLACE : a->hl_src;
		return;
	}
	if (!self->bot.see_enemies && self->groundentity && BOTLIB_AIM_SightLook(self, !holding && sp2 >= 120.f * 120.f))
		return;
	if (holding || sp2 < 120.f * 120.f || !self->groundentity || self->bot.see_enemies)
	{
		if (holding)
			BOTLIB_AIM_LookLevel(self->bot.bi.look_at);
		return;
	}
	float heading = RAD2DEG(atan2f(self->velocity[1], self->velocity[0]));
	if (fabsf(BOTLIB_AIM_AngleDiff(heading, self->s.angles[YAW])) > 100.f)
	{
		vec3_t ang = { 0, heading, 0 }, fwd;
		AngleVectors(ang, fwd, NULL, NULL);
		VectorScale(fwd, 512.f, self->bot.bi.look_at);
		BOTLIB_AIM_LookLevel(self->bot.bi.look_at);
	}
}

// bot_view 16: VIEWDBG, cumulative over the match and printed every 60 s. Big turns (yaw 90 deg+ within 0.5 s, the
// scorecard's vw_bigturn_pm) by the source that made the largest step in them; the view offset at the first sight of an
// enemy after 1 s+ without one (vw_off_first) by what drove the view the frame before; the offset on target after 0.5 s
// of sight (vw_off_track); trigger frames without sight and their time after the loss (aim_fire_novis).
static int vd_big[VS_NUM], vd_fn[VS_NUM], vd_f20[VS_NUM], vd_fh[5], vd_th[16], vd_tn, vd_fire[2], vd_blind[4], vd_alive, vd_next;
static float vd_fs[VS_NUM], vd_ts;
static int sup_bursts, sup_frames, sup_stop_mate;
// The scorecard's own first sight (bot_view 16 with bot_sight): any enemy in line of sight by the replay's rule (standing
// eyes to eyes or chest, world and glass, all round), after 1 s+ without one; the 3-D offset to the nearest, by source
static int gs_last[MAX_CLIENTS + 1], gs_n[VS_NUM], gs_l15[VS_NUM], gs_h[5];
SEAT_STATE(gs_last, 0)
static float gs_s[VS_NUM], gs_lag[VS_NUM], gs_goal[VS_NUM];

static float BOTLIB_AIM_OffTo(edict_t* self, edict_t* e)
{
	vec3_t fwd, to;
	AngleVectors(self->client->v_angle, fwd, NULL, NULL);
	VectorSubtract(e->s.origin, self->s.origin, to);
	if (VectorNormalize(to) < 1.f)
		return 0.f;
	return RAD2DEG(acosf(fmaxf(-1.f, fminf(1.f, DotProduct(fwd, to)))));
}

void BOTLIB_AIM_ViewStat(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	if (!BOTLIB_VW(VW_DEBUG) || !self->client)
		return;
	if (!IS_ALIVE(self) || (teamplay->value && (!team_round_going || lights_camera_action > 0)))
	{
		if (self - g_edicts >= 1 && self - g_edicts <= MAX_CLIENTS)
			gs_last[self - g_edicts] = 0;
		a->vw_n = 0;
		a->vw_seen_prev = self->bot.see_enemies;
		a->vw_unseen_frame = level.framenum;
		return;
	}
	vd_alive++;
	if (bot_sight && ((int)bot_sight->value & SG_STAT))
	{
		int ci = (int)(self - g_edicts);
		vec3_t eye, fwd, best_to = { 0 };
		float best_d = 1e9f;
		VectorCopy(self->s.origin, eye);
		eye[2] += 22.f;
		const int mask = MASK_SHOT & ~(CONTENTS_MONSTER | CONTENTS_DEADMONSTER);
		for (int i = 0; i < num_players && i < MAX_CLIENTS; i++)
		{
			edict_t* x = players[i];
			if (!x || x == self || !x->inuse || !x->client || !IS_ALIVE(x) || OnSameTeam(self, x))
				continue;
			float d = VectorDistanceXY(self->s.origin, x->s.origin);
			if (d >= best_d)
				continue;
			vec3_t to = { x->s.origin[0], x->s.origin[1], x->s.origin[2] + 22.f };
			if (gi.trace(eye, NULL, NULL, to, self, mask).fraction < 1.f)
			{
				to[2] = x->s.origin[2] + 11.f;
				if (gi.trace(eye, NULL, NULL, to, self, mask).fraction < 1.f)
					continue;
			}
			best_d = d;
			VectorSet(best_to, x->s.origin[0] - eye[0], x->s.origin[1] - eye[1], x->s.origin[2] + 11.f - eye[2]);
		}
		if (best_d < 1e9f && ci >= 1 && ci <= MAX_CLIENTS)
		{
			if ((!gs_last[ci] || level.framenum - gs_last[ci] >= HZ) && BOTLIB_TAC_SecondsSinceAction() >= 0.1f)
			{
				AngleVectors(self->client->v_angle, fwd, NULL, NULL);
				VectorNormalize(best_to);
				float off = RAD2DEG(acosf(fmaxf(-1.f, fminf(1.f, DotProduct(fwd, best_to)))));
				int ps = a->vw_n >= 1 ? a->vw_srcr[(a->vw_n + 5) % 6] : a->vw_src;
				gs_n[ps]++;
				gs_s[ps] += off;
				gs_l15[ps] += off < 15.f;
				// the view against the rest look's goal (lag), and the goal against the enemy (choice), yaw only
				float eyaw = RAD2DEG(atan2f(best_to[1], best_to[0]));
				gs_lag[ps] += fabsf(BOTLIB_AIM_AngleDiff(self->client->v_angle[YAW], a->hl_yaw));
				gs_goal[ps] += fabsf(BOTLIB_AIM_AngleDiff(eyaw, a->hl_yaw));
				if (bot_debug->value)
				{
					bot_sight_t cand[BOT_SIGHT_K];
					float since = BOTLIB_TAC_SecondsSinceAction(), sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
					int n = BOTLIB_SIGHT_Lookup(self->s.origin, since < 20.f ? 1 : (since < 60.f ? 2 : 3), cand), top = -1;
					float near = 999.f;
					for (int i = 0; i < n; i++)
					{
						if (top < 0 || cand[i].w > cand[top].w)
							top = i;
						near = fminf(near, fabsf(BOTLIB_AIM_AngleDiff(cand[i].yaw, eyaw)));
					}
					gi.dprintf("GSIGHT src %s off %.0f view %.0f goal %.0f enemy %.0f top %.0f (w %.2f) near-to-enemy %.0f n %d speed %.0f head %.0f mode %d dist %.0f\n",
						vs_name[ps], off, self->client->v_angle[YAW], a->hl_yaw, eyaw, top >= 0 ? cand[top].yaw : -999.f, top >= 0 ? cand[top].w : 0.f,
						near, n, sp, a->hl_head, a->hl_mode, best_d);
				}
				gs_h[off < 10.f ? 0 : off < 20.f ? 1 : off < 40.f ? 2 : off < 90.f ? 3 : 4]++;
			}
			gs_last[ci] = level.framenum;
		}
	}
	else if (self - g_edicts >= 1 && self - g_edicts <= MAX_CLIENTS)
		gs_last[self - g_edicts] = 0;
	int src = a->hl_aim_frame == level.framenum ? VS_FIGHT : (a->engaged && level.framenum < a->aim_onset_frame) ? VS_ONSET :
		(self->bot.touching_ladder || self->waterlevel > 1) ? VS_FORCED : a->vw_src;
	float yaw = self->client->v_angle[YAW];
	int h = a->vw_n % 6;
	float step = a->vw_n ? fabsf(BOTLIB_AIM_AngleDiff(yaw, a->vw_yaw[(a->vw_n + 5) % 6])) : 0.f;
	a->vw_yaw[h] = yaw;
	a->vw_stepv[h] = step;
	a->vw_srcr[h] = src;
	a->vw_n++;
	if (a->vw_n >= 6 && level.framenum - a->vw_big_frame >= 5 && fabsf(BOTLIB_AIM_AngleDiff(yaw, a->vw_yaw[(h + 1) % 6])) > 90.f)
	{
		int best = h;
		for (int i = 0; i < 5; i++)
			if (a->vw_stepv[(h + 6 - i) % 6] > a->vw_stepv[best])
				best = (h + 6 - i) % 6;
		vd_big[a->vw_srcr[best]]++;
		a->vw_big_frame = level.framenum;
	}
	if (self->bot.see_enemies && self->enemy && self->enemy->client)
	{
		if (!a->vw_seen_prev && level.framenum - a->vw_unseen_frame >= HZ && BOTLIB_TAC_SecondsSinceAction() >= 0.1f)
		{
			float off = BOTLIB_AIM_OffTo(self, self->enemy);
			int ps = a->vw_n >= 2 ? a->vw_srcr[(h + 5) % 6] : src;
			vd_fn[ps]++;
			vd_fs[ps] += off;
			vd_f20[ps] += off < 20.f;
			vd_fh[off < 10.f ? 0 : off < 20.f ? 1 : off < 40.f ? 2 : off < 90.f ? 3 : 4]++;
		}
		else if (level.framenum - a->vw_unseen_frame >= 5 && a->vw_seen_prev)
		{
			float off = BOTLIB_AIM_OffTo(self, self->enemy);
			vd_th[off >= 30.f ? 15 : (int)(off / 2.f)]++;
			vd_tn++;
			vd_ts += off;
		}
	}
	if (!self->bot.see_enemies)
	{
		if (a->vw_seen_prev)
			a->vw_unseen_frame = level.framenum;
	}
	else if (!a->vw_seen_prev)
		a->vw_unseen_frame = level.framenum;	// start of the sighting
	if (self->client->buttons & BUTTON_ATTACK)
	{
		vd_fire[self->bot.see_enemies ? 0 : 1]++;
		if (!self->bot.see_enemies && a->last_seen_frame)
		{
			float t = (level.framenum - a->last_seen_frame) * FRAMETIME;
			vd_blind[t < 0.3f ? 0 : t < 0.6f ? 1 : t < 1.0f ? 2 : 3]++;
		}
	}
	a->vw_seen_prev = self->bot.see_enemies;
	if (level.framenum < vd_next)
		return;
	vd_next = level.framenum + 60 * HZ;
	char buf[1024];
	size_t len;
	float mins = vd_alive * FRAMETIME / 60.f;
	int bt = 0;
	for (int i = 0; i < VS_NUM; i++)
		bt += vd_big[i];
	len = Q_scnprintf(buf, sizeof(buf), "VIEWDBG big turns %.2f /alive-min (alive-min %.1f):", mins > 0 ? bt / mins : 0.f, mins);
	for (int i = 0; i < VS_NUM; i++)
		if (vd_big[i])
			len += Q_scnprintf(buf + len, sizeof(buf) - len, " %s %d", vs_name[i], vd_big[i]);
	gi.dprintf("%s\n", buf);
	int fn = 0;
	for (int i = 0; i < VS_NUM; i++)
		fn += vd_fn[i];
	len = Q_scnprintf(buf, sizeof(buf), "VIEWDBG first sight n %d <10 %d 10-20 %d 20-40 %d 40-90 %d 90+ %d | by source n/mean/<20:", fn, vd_fh[0], vd_fh[1], vd_fh[2], vd_fh[3], vd_fh[4]);
	for (int i = 0; i < VS_NUM; i++)
		if (vd_fn[i])
			len += Q_scnprintf(buf + len, sizeof(buf) - len, " %s %d/%.0f/%d", vs_name[i], vd_fn[i], vd_fs[i] / vd_fn[i], vd_f20[i]);
	gi.dprintf("%s\n", buf);
	int c = 0, med = 0;
	for (med = 0; med < 16 && c + vd_th[med] < (vd_tn + 1) / 2; med++)
		c += vd_th[med];
	gi.dprintf("VIEWDBG track n %d mean %.1f median-bin %d-%d deg | trigger frames seen %d blind %d (after loss <0.3 %d 0.3-0.6 %d 0.6-1 %d 1+ %d)\n",
		vd_tn, vd_tn ? vd_ts / vd_tn : 0.f, 2 * med, 2 * med + 2, vd_fire[0], vd_fire[1], vd_blind[0], vd_blind[1], vd_blind[2], vd_blind[3]);
	gi.dprintf("VIEWDBG suppress bursts %d frames %d stopped-for-mate %d | place picks %d lost %d | track frames %d\n", sup_bursts, sup_frames,
		sup_stop_mate, pl_picks, pl_follow_lost, tr_frames);
	if (bot_sight && bot_sight->value)
	{
		gi.dprintf("VIEWDBG sight %d | team picture notes %d cues %d snapped to a bearing %d\n", (int)bot_sight->value, sg_notes, sg_cues, sg_snaps);
		int gn = 0;
		for (int i = 0; i < VS_NUM; i++)
			gn += gs_n[i];
		len = Q_scnprintf(buf, sizeof(buf), "VIEWDBG gate sight n %d <10 %d 10-20 %d 20-40 %d 40-90 %d 90+ %d | by source n/mean/<15:", gn, gs_h[0], gs_h[1], gs_h[2], gs_h[3], gs_h[4]);
		for (int i = 0; i < VS_NUM; i++)
			if (gs_n[i])
				len += Q_scnprintf(buf + len, sizeof(buf) - len, " %s %d/%.0f/%d", vs_name[i], gs_n[i], gs_s[i] / gs_n[i], gs_l15[i]);
		gi.dprintf("%s\n", buf);
		len = Q_scnprintf(buf, sizeof(buf), "VIEWDBG gate sight view-to-goal / goal-to-enemy (yaw, mean):");
		for (int i = 0; i < VS_NUM; i++)
			if (gs_n[i])
				len += Q_scnprintf(buf + len, sizeof(buf) - len, " %s %.0f/%.0f", vs_name[i], gs_lag[i] / gs_n[i], gs_goal[i] / gs_n[i]);
		gi.dprintf("%s\n", buf);
	}
}

// bot_wallaim (bits, default 0; v110fight): in a playtest of V102 bots aimed quite a bit through walls.
//  1 = the team call's look (bot_sight 2) holds the corner it snapped to: the snap takes the cell's sight bearing within 30 deg
//      (as without bot_sight 4) and the look does not follow newer calls about that enemy (bot_sight 4's follow). V102 tracks
//      enemies through walls 0.020 of its no-sight time against people's 0.0115; WALLAIM gave the call look ~half of it.
//  128 = WALLAIM and PEEKDIAG counters (no effect on play)
// bot_wallaim_b: team 2's value of bit 1 (-1 = bot_wallaim's), for the head-to-head form: frames with no enemy in line of sight by the replay's rule (eyes to eyes or
//        chest), how often the view lies within 5 deg (yaw; pitch 15) of a living enemy's bearing ("on") and how often it
//        tracks him (on now and 0.5 s ago, the same enemy, while his bearing moved 5+ deg), by the look source and by the
//        time since the bot's own last sight. People (fightread.py, 18 maps): on 0.18, tracking 0.011 of no-sight time.
#define WA_RING 64
static struct { int frame[WA_RING], who[WA_RING]; float bear[WA_RING]; } wa_hist[MAX_CLIENTS + 1];
SEAT_STATE(wa_hist, 0)
static int wa_nols, wa_on[VS_NUM], wa_trk[VS_NUM], wa_nols_st[3], wa_trk_st[3], wa_on_st[3], wa_next;
// bot_wallaim 128, PEEKDIAG: sight runs and the gaps between them (replay rule, any enemy), re-sights within 3 s. Each gap is
// filed by what drove the bot when the run ended: the cover move (bot_cover's mode), else the dodge state. People's gaps
// (fightread.py): mean 0.90 s, 45% of 0.5 s or less; V102 0.73 s, 57%.
static struct { int run_start, gap_start, cmode, dodge; qboolean vis, had; } pk_st[MAX_CLIENTS + 1];
SEAT_STATE(pk_st, 0)
enum { PKD_NONE, PKD_CGO, PKD_CDWELL, PKD_CSHIFT, PKD_CRETREAT, PKD_STRAFE, PKD_BACK, PKD_FWD, PKD_HOLD, PKD_DCOVER, PKD_PEEK, PKD_REGAIN, PKD_APPR, PKD_NUM };
static const char* const pkd_name[PKD_NUM] = { "none", "cover-go", "cover-dwell", "cover-shift", "cover-retreat", "strafe", "back", "fwd", "hold", "dodge-cover", "dodge-peek", "regain", "approach" };
static int pk_n[PKD_NUM], pk_short[PKD_NUM], pk_runs, pk_runs_short;
static float pk_sum[PKD_NUM], pk_runsum;
static void BOTLIB_AIM_PeekStat(edict_t* self, int ci, qboolean vis)
{
	const int now = level.framenum;
	bot_aim_state_t* a = &self->bot.aim;
	if (vis && !pk_st[ci].vis)
	{
		if (pk_st[ci].had && pk_st[ci].gap_start && now - pk_st[ci].gap_start <= 3 * HZ)
		{
			float g = (now - pk_st[ci].gap_start) * FRAMETIME;
			int d = pk_st[ci].cmode ? pk_st[ci].cmode : pk_st[ci].dodge;
			pk_n[d]++;
			pk_sum[d] += g;
			pk_short[d] += g <= 0.5f;
		}
		pk_st[ci].run_start = now;
	}
	else if (!vis && pk_st[ci].vis)
	{
		pk_st[ci].gap_start = now;
		pk_st[ci].had = true;
		pk_runs++;
		pk_runsum += (now - pk_st[ci].run_start) * FRAMETIME;
		pk_runs_short += now - pk_st[ci].run_start <= HZ / 2;
		int cm = BOTLIB_CoverModeNum(self);
		pk_st[ci].cmode = cm >= 1 && cm <= 4 ? cm : 0;
		int ds = a->dodge_state;
		pk_st[ci].dodge = ds == DODGE_STRAFE_L || ds == DODGE_STRAFE_R ? PKD_STRAFE : ds == DODGE_BACK ? PKD_BACK : ds == DODGE_FORWARD ? PKD_FWD :
			ds == DODGE_HOLD ? PKD_HOLD : ds == DODGE_COVER ? PKD_DCOVER : ds == DODGE_PEEK ? PKD_PEEK : ds == DODGE_REGAIN ? PKD_REGAIN :
			ds == DODGE_APPROACH ? PKD_APPR : PKD_NONE;
	}
	pk_st[ci].vis = vis;
}
void BOTLIB_AIM_PeekStatPrint(void)
{
	char buf[1024];
	int n = 0;
	for (int i = 0; i < PKD_NUM; i++)
		n += pk_n[i];
	size_t len = Q_scnprintf(buf, sizeof(buf), "PEEKDIAG runs %d mean %.2fs short %d | re-sights within 3 s %d by driver at the run's end n/mean/<=0.5s:",
		pk_runs, pk_runs ? pk_runsum / pk_runs : 0.f, pk_runs_short, n);
	for (int i = 0; i < PKD_NUM; i++)
		if (pk_n[i])
			len += Q_scnprintf(buf + len, sizeof(buf) - len, " %s %d/%.2f/%d", pkd_name[i], pk_n[i], pk_sum[i] / pk_n[i], pk_short[i]);
	gi.dprintf("%s\n", buf);
}
void BOTLIB_AIM_WallStat(edict_t* self)
{
	if (!(BOTLIB_WallAimBits() & WA_STAT) || !self->client)
		return;
	int ci = (int)(self - g_edicts);
	if (ci < 1 || ci > MAX_CLIENTS || !IS_ALIVE(self) || (teamplay->value && (!team_round_going || lights_camera_action > 0)))
		return;
	bot_aim_state_t* a = &self->bot.aim;
	vec3_t eye;
	VectorCopy(self->s.origin, eye);
	eye[2] += 22.f;
	const int mask = MASK_SHOT & ~(CONTENTS_MONSTER | CONTENTS_DEADMONSTER);
	float vy = self->client->v_angle[YAW], vp = self->client->v_angle[PITCH];
	if (vp >= 180.f) vp -= 360.f;
	int who = -1;
	float best = 1e9f, bear = 0.f;
	qboolean vis_any = false;
	for (int i = 0; i < num_players && i < MAX_CLIENTS && !vis_any; i++)
	{
		edict_t* x = players[i];
		if (!x || x == self || !x->inuse || !x->client || !IS_ALIVE(x) || OnSameTeam(self, x))
			continue;
		vec3_t to = { x->s.origin[0], x->s.origin[1], x->s.origin[2] + 22.f };
		if (gi.trace(eye, NULL, NULL, to, self, mask).fraction >= 1.f)
		{
			vis_any = true;		// an enemy in line of sight: not a no-sight frame
			break;
		}
		to[2] = x->s.origin[2] + 11.f;
		if (gi.trace(eye, NULL, NULL, to, self, mask).fraction >= 1.f)
		{
			vis_any = true;
			break;
		}
		float by = RAD2DEG(atan2f(to[1] - eye[1], to[0] - eye[0]));
		float bp = -RAD2DEG(atan2f(to[2] - eye[2], fmaxf(1.f, VectorDistanceXY(to, eye))));
		float oy = fabsf(BOTLIB_AIM_AngleDiff(vy, by));
		if (oy <= 5.f && fabsf(vp - bp) <= 15.f && oy < best)
		{
			best = oy;
			who = (int)(x - g_edicts);
			bear = by;
		}
	}
	BOTLIB_AIM_PeekStat(self, ci, vis_any);
	if (vis_any)
	{
		wa_hist[ci].frame[level.framenum % WA_RING] = 0;
		return;
	}
	int src = a->hl_aim_frame == level.framenum ? VS_FIGHT : (a->engaged && level.framenum < a->aim_onset_frame) ? VS_ONSET :
		(self->bot.touching_ladder || self->waterlevel > 1) ? VS_FORCED : a->vw_src;
	float since = a->last_seen_frame ? (level.framenum - a->last_seen_frame) * FRAMETIME : -1.f;
	int st = since < 0.f ? 2 : since <= 2.f ? 0 : 1;
	wa_nols++;
	wa_nols_st[st]++;
	int h = level.framenum % WA_RING, back = HZ / 2;
	wa_hist[ci].frame[h] = level.framenum;
	wa_hist[ci].who[h] = who;
	wa_hist[ci].bear[h] = bear;
	if (who >= 0)
	{
		wa_on[src]++;
		wa_on_st[st]++;
		qboolean run = true;
		for (int k = 1; k <= back && run; k++)
		{
			int j = (level.framenum - k + WA_RING * 4) % WA_RING;
			run = wa_hist[ci].frame[j] == level.framenum - k;
		}
		int j = (level.framenum - back + WA_RING * 4) % WA_RING;
		if (run && wa_hist[ci].who[j] == who && fabsf(BOTLIB_AIM_AngleDiff(bear, wa_hist[ci].bear[j])) >= 5.f)
		{
			wa_trk[src]++;
			wa_trk_st[st]++;
		}
	}
	if (level.framenum < wa_next)
		return;
	wa_next = level.framenum + 60 * HZ;
	char buf[1024];
	size_t len = Q_scnprintf(buf, sizeof(buf), "WALLAIM no-sight frames %d | by time since own sight (<=2 s, later, never) nols %d %d %d on %d %d %d track %d %d %d | by source on/track:",
		wa_nols, wa_nols_st[0], wa_nols_st[1], wa_nols_st[2], wa_on_st[0], wa_on_st[1], wa_on_st[2], wa_trk_st[0], wa_trk_st[1], wa_trk_st[2]);
	for (int i = 0; i < VS_NUM; i++)
		if (wa_on[i])
			len += Q_scnprintf(buf + len, sizeof(buf) - len, " %s %d/%d", vs_name[i], wa_on[i], wa_trk[i]);
	gi.dprintf("%s\n", buf);
	BOTLIB_AIM_PeekStatPrint();
}

// bot_view 8: people keep the trigger down on the corner. 32% of their shots go out with no enemy in line of sight, two
// thirds of them within 0.6 s of the loss (34% under 0.3 s, 32% 0.3-0.6 s, 13% 0.6-1 s, 20% later); bots 10%, 94% under
// 0.3 s (compare.md finding 2). A bot that had the trigger down in the half second before it lost sight draws how long
// it keeps spraying from that curve (fired continuously, it gives the shots people's timing) and fires at the last
// perceived point: spray weapons only, while the magazine holds enough for the next
// peek, never with a mate in the line or a wall in its face. Pistols spray half as long.
// A burst spends only what the next peek can spare: it stops at half the magazine. With 6 rounds as the floor the
// corner spray took the gun dry for the re-peek: 8 more reloads a game, half of them started in an enemy's sight, and
// the exposed time spent reloading or empty in 2 s+ runs rose 28 -> 36 s a game, a third of the "exposed in 2 s+ runs" rise.
// Bots are seen again 1.1 s after a loss on average, so the round count at the loss is what the next duel starts with.
#define SUP_MIN_RDS_PISTOL 4
void BOTLIB_AIM_Suppress(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	BOTLIB_PaceStats();
	if (!BOTLIB_VW(VW_SUPPRESS) || !bot_aim->value || !IS_ALIVE(self) || !self->client)
		return;
	if (self->bot.see_enemies)
	{
		if (!(self->bot.bi.actionflags & ACTION_ATTACK) && BOTLIB_PaceTrailFlicker(self))
			self->bot.bi.actionflags |= ACTION_ATTACK;
		if (self->bot.bi.actionflags & ACTION_ATTACK)
			a->fire_vis_frame = level.framenum;
		a->sup_until = 0;
		return;
	}
	if (teamplay->value && (!team_round_going || lights_camera_action > 0))
		return;
	gitem_t* w = self->client->weapon;
	edict_t* ce = a->contact_enemy;
	if (!BOTLIB_AIM_IsSpray(w) || !a->last_target_valid || !a->last_seen_frame || !ce || !ce->inuse || !IS_ALIVE(ce))
	{
		a->sup_until = 0;
		return;
	}
	qboolean pistol = w == FindItemByNum(MK23_NUM) || w == FindItemByNum(DUAL_NUM);
	if (a->sup_lost_frame != a->last_seen_frame)
	{
		a->sup_lost_frame = a->last_seen_frame;
		a->sup_until = 0;
		const qboolean fired = a->fire_vis_frame && a->last_seen_frame - a->fire_vis_frame <= 5;
		// bot_clone_x 4: the player's factor on the corner burst's time, and a burst on a loss without a shot before
		const float xm = (BOTLIB_CloneXBits() & 4) ? BOTLIB_CloneXTrail(self, fired) : fired ? 1.f : 0.f;
		float own_t;
		if (fired && BOTLIB_PersBits() && BOTLIB_PersOwnTrail(self, &own_t))
		{
			// bot_pers 512 + 1024: the rest of the player's drawn burst is the run past the loss
			a->sup_until = a->last_seen_frame + 1 + (int)(own_t * HZ + 0.5f);
			if (own_t > 0.f)
				sup_bursts++;
		}
		else if (xm > 0.f)
		{
			float u = random(), t;
			if (BOTLIB_FI(FI_TRAIL))
			{
				// bot_fire 1: how long people's bursts that were going at the loss run on past it (M4, 4 maps): 12% 0.1 s,
				// 25% 0.2-0.3, 52% 0.4-0.6, 9% 0.7-1.0, 3% 1.1-2.0 (the curve above is of all their blind shots, a mix of these
				// bursts and the ones fired later at a believed spot)
				if (u < 0.12f)
					t = 0.1f;
				else if (u < 0.37f)
					t = 0.15f + 0.2f * (u - 0.12f) / 0.25f;
				else if (u < 0.89f)
					t = 0.35f + 0.3f * (u - 0.37f) / 0.52f;
				else if (u < 0.975f)
					t = 0.65f + 0.4f * (u - 0.89f) / 0.085f;
				else
					t = 1.05f + 1.0f * (u - 0.975f) / 0.025f;
			}
			else if (u < 0.34f)
				t = 0.1f + 0.2f * u / 0.34f;
			else if (u < 0.66f)
				t = 0.3f + 0.3f * (u - 0.34f) / 0.32f;
			else if (u < 0.79f)
				t = 0.6f + 0.4f * (u - 0.66f) / 0.13f;
			else
				t = 1.0f + 1.0f * (u - 0.79f) / 0.21f;
			if (BOTLIB_PersBits())
				t = BOTLIB_PersTrailTime(self, t);	// bot_pers 4: the player's own run past the loss
			if (pistol)
				t *= 0.5f;
			t *= a->vw_sup_m * xm;
			t *= BOTLIB_LevelNovis();	// bot_level_novis
			t = BOTLIB_PaceTrailTime(self, t);
			a->sup_until = a->last_seen_frame + 1 + (int)(t * HZ + 0.5f);
			sup_bursts++;
			if (BOTLIB_PaceBits())
				pc_stat[PCS_TRAIL_DRAW]++;
		}
	}
	if (level.framenum >= a->sup_until)
		return;
	int rds = w == FindItemByNum(M4_NUM) ? self->client->m4_rds : w == FindItemByNum(MP5_NUM) ? self->client->mp5_rds :
		w == FindItemByNum(MK23_NUM) ? self->client->mk23_rds : self->client->dual_rds;
	int mag = w == FindItemByNum(M4_NUM) ? self->client->m4_max : w == FindItemByNum(MP5_NUM) ? self->client->mp5_max :
		w == FindItemByNum(MK23_NUM) ? self->client->mk23_max : self->client->dual_max;
	// bot_fire 1: the burst ends by its time, or at bot_fire_floor rounds: run to empty (people's end dry in 15%) the spray guns'
	// top-up below 30% of the magazine reloaded them for the re-peek: 52 -> 59 reloads a game, kills per alive minute -0.2 SD
	const qboolean sup_dry = BOTLIB_FI(FI_TRAIL) ? rds <= BOTLIB_AIM_FIFloor(pistol) : (rds <= mag / 2 || rds < SUP_MIN_RDS_PISTOL);
	if (sup_dry || self->client->bandaging || (self->client->weaponstate != WEAPON_READY && self->client->weaponstate != WEAPON_FIRING))
	{
		if (BOTLIB_PaceBits())
			pc_stat[sup_dry ? PCS_TRAIL_RDS : PCS_TRAIL_STATE]++;
		a->sup_until = 0;
		return;
	}
	vec3_t eye, to, fwd;
	VectorCopy(self->s.origin, eye);
	eye[2] += self->viewheight;
	VectorSubtract(a->last_target, eye, to);
	float dist = VectorNormalize(to);
	AngleVectors(self->client->v_angle, fwd, NULL, NULL);
	const float sup_cone = BOTLIB_PaceTrailCone(self, dist);
	if (dist < 64.f || DotProduct(fwd, to) < cosf(DEG2RAD(sup_cone)))
	{
		if (BOTLIB_PaceBits())
			pc_stat[dist < 64.f ? PCS_TRAIL_NEAR : PCS_TRAIL_CONE]++;
		return;
	}
	vec3_t end;
	VectorMA(eye, 8192.f, fwd, end);
	trace_t tr = gi.trace(eye, NULL, NULL, end, self, MASK_SHOT);
	if (tr.ent && tr.ent->client && tr.ent != self && OnSameTeam(self, tr.ent))
	{
		if (BOTLIB_PaceBits())
			pc_stat[PCS_TRAIL_MATE]++;
		a->sup_until = 0;
		sup_stop_mate++;
		return;
	}
	if (tr.fraction * 8192.f < BOTLIB_PaceTrailWall(self))
	{
		if (BOTLIB_PaceBits())
			pc_stat[PCS_TRAIL_WALL]++;
		return;
	}
	self->bot.bi.actionflags |= ACTION_ATTACK;
	a->sup_fire_frame = level.framenum;
	sup_frames++;
	if (BOTLIB_PaceBits())
	{
		pc_stat[PCS_TRAIL_FIRED]++;
		if (sup_cone > 8.f && DotProduct(fwd, to) < cosf(DEG2RAD(8.f)))
			pc_stat[PCS_TRAIL_WIDE]++;
	}
}

// The trigger is down for a suppression burst (or the gun is still cycling after one): people spray the corner on the
// move, so the fight's walk cap does not apply. The jump block and the firing linger stay: the arm that lifted them as
// well fell more (BOTFALL lines 10.9 -> 17.2 per 60 match-minutes on the 18 maps), and hops while spraying are the
// likeliest cause
qboolean BOTLIB_AIM_SuppressFiring(edict_t* self)
{
	return BOTLIB_VW(VW_SUPPRESS) && self->bot.aim.sup_fire_frame && level.framenum - self->bot.aim.sup_fire_frame <= 4 && !self->bot.see_enemies;
}

// bot_fire 1 and 2: the rounds a blind burst keeps in the gun (bot_fire_floor; pistols half), at least 1
static int BOTLIB_AIM_FIFloor(qboolean pistol)
{
	int f = (int)bot_fire_floor->value;
	if (pistol)
		f /= 2;
	return f < 1 ? 1 : f;
}

// bot_fire counters, cumulative over the match, printed every 60 s while bot_fire is on (no effect on play)
static int fi_bursts[FIS_NUM], fi_frames[FIS_NUM], fi_early_n, fi_early_ok, fi_next_print, fi_rej[8];
static const char* const fis_name[FIS_NUM] = { "lastseen", "heard", "called", "corner" };
static void BOTLIB_AIM_FIStats(void)
{
	if (!BOTLIB_FI(~0) || level.framenum < fi_next_print)
		return;
	fi_next_print = level.framenum + 60 * HZ;
	gi.dprintf("FIREDBG cum trail bursts %d frames %d | belief bursts/frames %s %d/%d %s %d/%d %s %d/%d %s %d/%d | early-cone frames %d first fire-ok in the early window %d | heard snaps %d hold-lastseen frames %d\n",
		sup_bursts, sup_frames, fis_name[0], fi_bursts[0], fi_frames[0], fis_name[1], fi_bursts[1], fi_frames[1], fis_name[2], fi_bursts[2], fi_frames[2],
		fis_name[3], fi_bursts[3], fi_frames[3], fi_early_n, fi_early_ok, fi_snaps, fi_holdlast);
	if (BOTLIB_FI(FI_BELIEF))
		gi.dprintf("FIREDBG cum belief frames: no belief %d, rounds/wait %d, distance %d, behind a wall %d, view yaw %d, view pitch %d, chance %d, line %d | corner looks %d\n",
			fi_rej[0], fi_rej[1], fi_rej[2], fi_rej[3], fi_rej[4], fi_rej[5], fi_rej[6], fi_rej[7], fi_corner_looks);
}

// The rounds in the gun in hand (spray weapons), -1 for any other
static int BOTLIB_AIM_FIRounds(edict_t* self)
{
	gitem_t* w = self->client->weapon;
	return w == FindItemByNum(M4_NUM) ? self->client->m4_rds : w == FindItemByNum(MP5_NUM) ? self->client->mp5_rds :
		w == FindItemByNum(MK23_NUM) ? self->client->mk23_rds : w == FindItemByNum(DUAL_NUM) ? self->client->dual_rds : -1;
}

// The line the gun points along is free of mates and of a wall in the face
static qboolean BOTLIB_AIM_FIClear(edict_t* self, const vec3_t eye)
{
	vec3_t fwd, end;
	AngleVectors(self->client->v_angle, fwd, NULL, NULL);
	VectorMA(eye, 8192.f, fwd, end);
	trace_t tr = gi.trace(eye, NULL, NULL, end, self, MASK_SHOT);
	if (tr.ent && tr.ent->client && tr.ent != self && OnSameTeam(self, tr.ent))
		return false;
	return tr.fraction * 8192.f >= 96.f;
}

// bot_fire 2: people fire a fifth of all their shots without sight away from the loss, at a spot they believe an enemy is at:
// of their blind M4 shots 30% go 0.3-0.6 s after the loss, 13% 0.6-1 s, 12% 1-2 s, 11% 2-6 s; 35% within 12 deg of where an
// unseen enemy really is and 17% at where they last saw him. Those bursts last 0.1 s in 14%, 0.2-0.3 s 30%, 0.4-0.6 s 35%,
// 0.7-1.0 s 15%, 1.1-2.0 s 6% (median 4 rounds), and 88% end by letting go, not on an empty gun. Bots fire 9 times fewer.
// A bot whose view rests on a spot it believes an enemy is at (its own last sight of him within 6 s, a sound within 2 s, a
// mate's call within 2 s with bot_sight 2; the look arbiter put the view there, this only pulls the trigger) starts a burst
// with chance bot_fire_rate a frame, less the older the belief, of people's length, then waits 0.4-1.2 s. A spot behind
// cover nearer him than the bot (the wall in the far half of the line, or within 64 u of him) is fired at, as people fire
// at the cover their enemy went behind; with bit 4 one behind a wall in the near half is fired at on the sight-table corner
// within 25 deg of it when the view is there. Spray weapons; a burst stops at bot_fire_floor rounds and needs 4 more to start
// (pistols half), so the next duel does not start on a reload; never with a mate in the line or a wall in its face.
// bot_fire 64: the fight crouch ends with the burst. With an M4 and an enemy in view people crouch on 71% of their firing frames
// and on 14% of the first 0.1 s after letting go (13% at 0.2 s, 11% at 0.3-0.5 s); V50 bots on 61%, then 51% for half a
// second (the director's burst crouch and the persona duck each linger 0.2 s after the last shot, the hold crouches on top),
// at 131-160 u/s against people's 217-241 (an/burst.py of the v51int test, 6 maps). When the trigger goes up a crouched
// bot stands at once, except that one burst in five keeps its crouch 0.1-0.4 s more (people's 0.14 of 0.71); never in the air,
// where the standing hull does not fit, on a crouch node, or later than 1 s after the last shot (then it is not the fight's).
// Runs last on the frame's input, before the command is built; the crouch while firing (and the persona's per burst) is kept.
static int fc_keep_until[MAX_EDICTS], fc_was_firing[MAX_EDICTS], fc_stat[3];
SEAT_STATE(fc_keep_until, 0)
SEAT_STATE(fc_was_firing, 0)
void BOTLIB_AIM_FireCrouchRelease(edict_t *self)
{
	if (!BOTLIB_FI(FI_STAND) || !self->client || !IS_ALIVE(self))
		return;
	bot_t *b = &self->bot;
	bot_aim_state_t *a = &b->aim;
	const int e = self - g_edicts, now = level.framenum;
	const gitem_t *w = self->client->weapon;
	if (w != FindItemByNum(M4_NUM) && w != FindItemByNum(MP5_NUM))
	{
		fc_was_firing[e] = 0;
		return;
	}
	// bit 128: the bot's own trigger this frame only; the weapon's firing state lingers a frame or two after it, so with 64
	// alone the first frame after a burst stays crouched (0.44 against people's 0.14); 128 releases it (fight-fall deaths 15 ->
	// 24 in 162 matches, not yet in the v5.1 line)
	if ((b->bi.actionflags & ACTION_ATTACK) || (!BOTLIB_FI(FI_STANDNOW) && a->last_fire_frame == now && !BOTLIB_PaceStandNow(self)))
	{
		fc_was_firing[e] = 1;
		return;
	}
	if (fc_was_firing[e])
	{
		fc_was_firing[e] = 0;
		fc_keep_until[e] = random() < 0.2f ? now + 1 + (int)(random() * 3.99f) : now;
		if (fc_keep_until[e] > now)
			fc_stat[1]++;
	}
	if (!(b->bi.actionflags & ACTION_CROUCH) || a->last_fire_frame <= 0 || now - a->last_fire_frame > HZ || now < fc_keep_until[e])
		return;
	if (!self->groundentity || self->waterlevel > 1 || self->client->bandaging)
		return;
	if ((b->current_node != INVALID && b->current_node < numnodes && nodes[b->current_node].type == NODE_CROUCH) ||
		(b->next_node != INVALID && b->next_node < numnodes && nodes[b->next_node].type == NODE_CROUCH))
		return;
	if (self->client->ps.pmove.pm_flags & PMF_DUCKED)
	{
		static const vec3_t smin = { -16, -16, -24 }, smax = { 16, 16, 32 };
		trace_t t = gi.trace(self->s.origin, smin, smax, self->s.origin, self, MASK_PLAYERSOLID);
		if (t.startsolid || t.allsolid)
		{
			fc_stat[2]++;
			return;
		}
	}
	if (BOTLIB_PaceKeepCrouch(self))
		return;
	b->bi.actionflags &= ~ACTION_CROUCH;
	if (++fc_stat[0] % 2000 == 1)
		gi.dprintf("FIREDBG stand: released %d, kept by the draw %d, no headroom %d\n", fc_stat[0], fc_stat[1], fc_stat[2]);
}

void BOTLIB_AIM_BeliefFire(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	BOTLIB_AIM_FIStats();
	if (!BOTLIB_FI(FI_BELIEF) || !bot_aim->value || !self->client || !IS_ALIVE(self))
		return;
	// in water the bot gets out first, as BOTLIB_Attack has it (the arm with bits 1-8 had 4 water give-ups on campsite in 108 matches, V50 1 in 162)
	if (self->bot.see_enemies || (teamplay->value && (!team_round_going || lights_camera_action > 0)) || !BOTLIB_AIM_IsSpray(self->client->weapon) ||
		self->waterlevel > 1 || self->client->bandaging || (self->client->weaponstate != WEAPON_READY && self->client->weaponstate != WEAPON_FIRING))
	{
		a->fi_until = 0;
		return;
	}
	if (level.framenum < a->sup_until)
		return;	// the corner burst after the loss has the trigger
	gitem_t* w = self->client->weapon;
	qboolean pistol = w == FindItemByNum(MK23_NUM) || w == FindItemByNum(DUAL_NUM);
	int rds = BOTLIB_AIM_FIRounds(self);
	vec3_t eye;
	VectorCopy(self->s.origin, eye);
	eye[2] += self->viewheight;
	float vyaw = self->client->v_angle[YAW], vpitch = anglemod(self->client->v_angle[PITCH]);
	if (vpitch >= 180.f)
		vpitch -= 360.f;
	if (level.framenum < a->fi_until)
	{
		if (rds <= BOTLIB_AIM_FIFloor(pistol) || fabsf(BOTLIB_AIM_AngleDiff(a->fi_yaw, vyaw)) > 10.f || !BOTLIB_AIM_FIClear(self, eye))
		{
			a->fi_until = 0;
			return;
		}
		self->bot.bi.actionflags |= ACTION_ATTACK;
		a->sup_fire_frame = level.framenum;
		fi_frames[a->fi_src]++;
		return;
	}
	if (level.framenum < a->fi_next || rds < BOTLIB_AIM_FIFloor(pistol) + (pistol ? 2 : 4))
	{
		fi_rej[1]++;
		return;
	}
	// the freshest belief
	vec3_t spot;
	int src = -1;
	float age = 99.f;
	edict_t* ce = a->contact_enemy;
	float since = (level.framenum - a->last_seen_frame) * FRAMETIME;
	if (a->last_seen_frame && a->last_target_valid && ce && ce->inuse && ce->client && IS_ALIVE(ce) && since > 0.3f && since <= 6.f)
	{
		VectorCopy(a->last_target, spot);
		src = FIS_LAST;
		age = since;
	}
	float hage = (level.framenum - a->heard_frame) * FRAMETIME;
	if (a->heard_frame && hage <= 2.f && hage < age && a->heard_who && a->heard_who->inuse && a->heard_who->client && IS_ALIVE(a->heard_who))
	{
		VectorCopy(a->heard_pos, spot);
		spot[2] += 11.f;	// footstep and shot sounds come from the origin: the chest
		src = FIS_HEARD;
		age = hage;
	}
	if (src < 0 && BOTLIB_SG(SG_TEAM))
	{
		vec3_t p;
		int who = 0;
		if (BOTLIB_AIM_TeamCue(self, false, p, &who))
		{
			sg_pic_t* e = BOTLIB_AIM_SightPic(self->client->resp.team, who);
			float cage = e ? (level.framenum - e->seen) * FRAMETIME : 99.f;
			if (cage <= 2.f)
			{
				VectorCopy(p, spot);
				spot[2] += 11.f;
				src = FIS_CUE;
				age = cage;
			}
		}
	}
	if (src < 0)
	{
		fi_rej[0]++;
		return;
	}
	vec3_t to;
	VectorSubtract(spot, eye, to);
	float dist = VectorLength(to);
	if (dist < 96.f || dist > 1500.f)
	{
		fi_rej[2]++;
		return;
	}
	float syaw = RAD2DEG(atan2f(to[1], to[0])), spitch = -RAD2DEG(atan2f(to[2], fmaxf(sqrtf(to[0] * to[0] + to[1] * to[1]), 1.f)));
	float tol = fmaxf(6.f, RAD2DEG(atan2f(48.f, dist)));
	trace_t tr = gi.trace(eye, NULL, NULL, spot, self, MASK_SOLID);
	if (tr.fraction < 0.5f && (1.f - tr.fraction) * dist > 64.f)
	{
		// behind a wall: only the corner next to it, if the view is on one
		if (!BOTLIB_FI(FI_CORNER))
		{
			fi_rej[3]++;
			return;
		}
		bot_sight_t cand[BOT_SIGHT_K];
		int n = BOTLIB_SIGHT_Lookup(self->s.origin, 0, cand), k = -1;
		float bd = tol;
		for (int i = 0; i < n; i++)
		{
			if (cand[i].w < 0.08f || cand[i].dist > 1.3f * dist + 128.f || fabsf(BOTLIB_AIM_AngleDiff(cand[i].yaw, syaw)) > 25.f)
				continue;
			float d = fabsf(BOTLIB_AIM_AngleDiff(cand[i].yaw, vyaw));
			if (d < bd)
			{
				bd = d;
				k = i;
			}
		}
		if (k < 0)
		{
			fi_rej[3]++;
			return;
		}
		syaw = cand[k].yaw;
		spitch = -fminf(fmaxf(cand[k].elev, -20.f), 15.f);
		src = FIS_CORNER;
	}
	if (fabsf(BOTLIB_AIM_AngleDiff(syaw, vyaw)) > tol || fabsf(spitch - vpitch) > 10.f)
	{
		fi_rej[fabsf(BOTLIB_AIM_AngleDiff(syaw, vyaw)) > tol ? 4 : 5]++;
		return;
	}
	float p = bot_fire_rate->value * (age <= 1.f ? 1.f : age <= 2.f ? 0.6f : age <= 3.f ? 0.35f : 0.2f);
	if (BOTLIB_PersBits())
		p *= BOTLIB_PersBlindRate(self);	// bot_pers 4: the player's own share of belief and pre-fire shots
	if (random() >= p)
	{
		fi_rej[6]++;
		return;
	}
	float u = random(), t;
	if (u < 0.14f)
		t = 0.1f;
	else if (u < 0.44f)
		t = 0.2f + 0.1f * (u - 0.14f) / 0.30f;
	else if (u < 0.79f)
		t = 0.4f + 0.2f * (u - 0.44f) / 0.35f;
	else if (u < 0.94f)
		t = 0.7f + 0.3f * (u - 0.79f) / 0.15f;
	else
		t = 1.1f + 0.9f * (u - 0.94f) / 0.06f;
	if (BOTLIB_PersBits())
		t = BOTLIB_PersBlindBurst(self, t);	// bot_pers 4: the player's own blind-burst length
	if (pistol)
		t *= 0.5f;
	a->fi_until = level.framenum + (int)fmaxf(1.f, t * HZ + 0.5f);
	a->fi_next = a->fi_until + (int)((0.4f + 0.8f * random()) * HZ);
	a->fi_yaw = syaw;
	a->fi_src = src;
	fi_bursts[src]++;
	if (!BOTLIB_AIM_FIClear(self, eye))
	{
		fi_rej[7]++;
		a->fi_until = 0;
		return;
	}
	self->bot.bi.actionflags |= ACTION_ATTACK;
	a->sup_fire_frame = level.framenum;
	fi_frames[src]++;
}

// ===========================================================================
// Fire gate
// ===========================================================================

static int cs_hit[9][3], cs_push[6][3];	// [hp band*3 + distance band | enemy hp band*2 + hurt][away, toward, hold]
static int cs_dec, cs_flip, cs_fights, cs_reload_fire, cs_eval[3], cs_fb[3];
static int aim_stat_headfire;
static int hp_loc[2][3][4];	// [enemy crouched][distance band][head, chest, stomach, legs] for M4/MP5 hits
static int sn_fight_frames, sn_fight_still, sn_fight_shoot, sn_fight_shoot_still;
void BOTLIB_AIM_AcqTravel(qboolean unscoped)
{
	acq_trav[unscoped ? 1 : 0]++;
}
void BOTLIB_AIM_AcqZoomBlocked(edict_t* self)
{
	if (self->bot.aim.acq_frame)
		acq_zoomblock++;
}
static int aim_stat_engaged, aim_stat_react, aim_stat_settle, aim_stat_cone, aim_stat_fire, aim_stat_blocked, aim_stat_next;

qboolean BOTLIB_AIM_CoverState(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;

	if (a->dodge_state == DODGE_COVER)
		return a->cover_arrived ? 2 : 1;
	return a->dodge_state == DODGE_PEEK ? 1 : 0;
}

// Telemetry name of the dodge state
const char* BOTLIB_AIM_DodgeName(edict_t* self)
{
	static const char* const name[DODGE_NUM_STATES] = { "none", "strafe", "strafe", "back", "forward", "hold", "cover", "peek", "regain", "approach" };
	int st = self->bot.aim.dodge_state;
	return (st >= 0 && st < DODGE_NUM_STATES) ? name[st] : "none";
}

static qboolean BOTLIB_AIM_CanFireInner(edict_t* self);
qboolean BOTLIB_AIM_CanFire(edict_t* self)
{
	qboolean r = BOTLIB_AIM_CanFireInner(self);
	const qboolean dl_r = r;
	if (BOTLIB_PersBits())
		r = BOTLIB_PersTrigger(self, r, &self->bot.aim.fire_why, self->bot.aim.dbg_off, self->bot.aim.dbg_hw);
	if (dl_r != r)
		DLOG(BOTLIB_DLogCond(self, r ? "burst" : "gap", r, false, 0.f, 0.f));
	if (r && BOTLIB_FirstHold(self))	// bot_snfirst
	{
		DLOG(BOTLIB_DLogCond(self, "first-sight", false, true, BOTLIB_FirstLeft(self), 0.f));
		r = false;
		self->bot.aim.fire_why = "first-sight";
	}
	if (BOTLIB_CloneXBits() & 1)
		BOTLIB_CloneXFireNote(self, r);
	self->bot.aim.tele_why = self->bot.aim.fire_why;
	self->bot.aim.tele_why_frame = level.framenum;
	BOTLIB_UpRangeFireStat(self, self->bot.aim.fire_why);
	if (r && self->bot.aim.acq_frame)
	{
		int k = self->bot.aim.acq_kind, d = level.framenum - self->bot.aim.acq_frame;
		acq_ok[k]++;
		acq_lat[k] += d;
		acq_ok1[k] += d <= HZ;
		acq_ok3[k] += d <= 3 * HZ;
		self->bot.aim.acq_frame = 0;
	}
	if (level.framenum >= acq_next)
	{
		acq_next = level.framenum + 60 * HZ;
		gi.dprintf("BOTLIB_ACQ cum (n fireok ok<=1s ok<=3s meanlat_s) rifle %d %d %d %d %.2f | sn-scoped %d %d %d %d %.2f | sn-unscoped %d %d %d %d %.2f | zoomblock frames %d | travel scoped %d unscoped %d\n",
			acq_n[0], acq_ok[0], acq_ok1[0], acq_ok3[0], acq_ok[0] ? acq_lat[0] * FRAMETIME / acq_ok[0] : 0.f,
			acq_n[1], acq_ok[1], acq_ok1[1], acq_ok3[1], acq_ok[1] ? acq_lat[1] * FRAMETIME / acq_ok[1] : 0.f,
			acq_n[2], acq_ok[2], acq_ok1[2], acq_ok3[2], acq_ok[2] ? acq_lat[2] * FRAMETIME / acq_ok[2] : 0.f, acq_zoomblock, acq_trav[0], acq_trav[1]);
		if (BOTLIB_AIM_Shape())
			gi.dprintf("BOTLIB_AIMSHAPE: bits %d cum full-pulldown frames %d wander frames %d reversals seen %d old-motion frames %d\n",
				BOTLIB_AIM_Shape(), shape_stat[0], shape_stat[1], shape_stat[2], shape_stat[3]);
	}
	if (self->bot.aim.fs_active)
	{
		self->bot.aim.fs_calls++;
		if (r) self->bot.aim.fs_fireok++;
	}
	if (bot_debug->value && level.framenum >= aim_stat_next)
	{
		aim_stat_next = level.framenum + 30 * HZ;
		gi.dprintf("BOTLIB_AIM STATS: %d engaged frames: blocked by reaction %d, unsettled %d, off-cone %d, shot-into-wall %d; fire-ok %d (head fallback %d)\n",
			aim_stat_engaged, aim_stat_react, aim_stat_settle, aim_stat_cone, aim_stat_blocked, aim_stat_fire, aim_stat_headfire);
		gi.dprintf("COMBAT STATS cum: decisions %d flipflops %d fights %d reload-under-fire %d fallback/eval hp<=30 %d/%d 31-60 %d/%d 61+ %d/%d\n",
			cs_dec, cs_flip, cs_fights, cs_reload_fire, cs_fb[0], cs_eval[0], cs_fb[1], cs_eval[1], cs_fb[2], cs_eval[2]);
		for (int i = 0; i < 9; i++)
			gi.dprintf("COMBAT HIT hp%d dist%d away %d toward %d hold %d\n", i / 3, i % 3, cs_hit[i][0], cs_hit[i][1], cs_hit[i][2]);
		for (int i = 0; i < 6; i++)
			gi.dprintf("COMBAT PUSH ehp%d own%s away %d toward %d hold %d\n", i / 2, (i & 1) ? "<=40" : "41+", cs_push[i][0], cs_push[i][1], cs_push[i][2]);
		{
			static const struct { int mod; const char* name; } gl[] = { { MOD_MK23, "mk23" }, { MOD_MP5, "mp5" }, { MOD_M4, "m4" }, { MOD_M3, "m3" }, { MOD_HC, "hc" }, { MOD_SNIPER, "ssg" }, { MOD_DUAL, "dual" } };
			int loc[LOC_NO + 1] = { 0 };
			for (int w = 0; w < (int)(sizeof(gl) / sizeof(gl[0])); w++)
			{
				int sh = 0, hi = 0, hs = 0, ki = 0;
				for (int i = 1; i <= game.maxclients; i++)
				{
					edict_t* b = &g_edicts[i];
					if (!b->inuse || !b->is_bot || !b->client) continue;
					gunStats_t* g = &b->client->resp.gunstats[gl[w].mod];
					sh += g->shots; hi += g->hits; hs += g->headshots; ki += g->kills;
				}
				if (sh)
					gi.dprintf("BOTLIB_AIM GUN %s shots %d hits %d headshots %d kills %d\n", gl[w].name, sh, hi, hs, ki);
			}
			for (int i = 1; i <= game.maxclients; i++)
			{
				edict_t* b = &g_edicts[i];
				if (!b->inuse || !b->is_bot || !b->client) continue;
				for (int l = 0; l <= LOC_NO; l++)
					loc[l] += b->client->resp.hitsLocations[l];
			}
			gi.dprintf("BOTLIB_AIM HITLOC head %d chest %d stomach %d legs %d helmet %d vest %d\n",
				loc[LOC_HDAM], loc[LOC_CDAM], loc[LOC_SDAM], loc[LOC_LDAM], loc[LOC_KVLR_HELMET], loc[LOC_KVLR_VEST]);
		}
		gi.dprintf("BOTLIB_AIM SNIPERFIGHT frames %d still %d shooting %d shooting-still %d\n", sn_fight_frames, sn_fight_still, sn_fight_shoot, sn_fight_shoot_still);
		for (int c = 0; c < 2; c++)
			for (int b = 0; b < 3; b++)
				gi.dprintf("BOTLIB_AIM HITPOS %s dist%d head %d chest %d stomach %d legs %d\n", c ? "crouch" : "stand", b,
					hp_loc[c][b][0], hp_loc[c][b][1], hp_loc[c][b][2], hp_loc[c][b][3]);
		aim_stat_engaged = aim_stat_react = aim_stat_settle = aim_stat_cone = aim_stat_fire = aim_stat_blocked = aim_stat_headfire = 0;
	}
	return r;
}

static qboolean BOTLIB_AIM_CanFireInner(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;

	if (!bot_aim->value)
		return self->bot.enemy_in_xhair;	// legacy 64u box
	aim_stat_engaged++;

	a->fire_why = "no-enemy";
	DLOG(BOTLIB_DLogCond(self, NULL, false, false, 0.f, 0.f));
	if (!self->enemy || !self->enemy->client)
		return false;

	// bot_fire 8: people's first shot after a fresh sight leaves within 0.5 s in 62% of sights under 500 u (bots 30%), 54% at
	// 500-1000 u (40%), 39% beyond (42%), 9 deg off the enemy under 500 u (p75 20; bots 5 and 9), 4 deg at 500-1000 u (bots 3),
	// and in 56% / 34% / 31% before their view came within 5 deg of him (bots 38 / 18 / 13%). For 0.5 s after an acquisition,
	// fading out by 1 s, a spray weapon's shot may leave before the reaction is done by bot_fire_react, and the commit cone
	// is as wide as a target bot_fire_early units across: the shot goes while the flick is still under way. The better the
	// aim skill (the persona's rating), the earlier and the tighter; the weaker, the looser.
	float fi_early = 0.f, fi_sa = 0.f;
	if (BOTLIB_FI(FI_EARLY) && a->fi_acq_frame && BOTLIB_AIM_IsSpray(self->client->weapon))
	{
		float te = (level.framenum - a->fi_acq_frame) * FRAMETIME;
		if (te >= 0.f && te < 1.f)
			fi_early = te <= 0.5f ? 1.f : 1.f - (te - 0.5f) / 0.5f;
		fi_sa = BOTLIB_AIM_Skill01(self->bot.skill.aim);
	}
	// Reaction delay must have expired
	a->fire_why = "reaction";
	// bot_pers 2: the reaction gate moves by how much earlier or later than their band the player fires on a sighting
	const int ps_shift = BOTLIB_PersBits() && BOTLIB_AIM_IsSpray(self->client->weapon) ? BOTLIB_PersFirstShift(self) : 0;
	const int react_at = a->react_done_frame + ps_shift - (fi_early > 0.f ? (int)(bot_fire_react->value * (0.5f + fi_sa) * HZ + 0.5f) : 0) -
		(BOTLIB_CloneBits() & 2048 ? BOTLIB_CloneJumpReact(self) : 0);
	DLOG(BOTLIB_DLogCond(self, "reaction", level.framenum >= react_at, true, fmaxf((react_at - level.framenum) * FRAMETIME, 0.f), 0.f));
	if (level.framenum < react_at)
	{
		aim_stat_react++;
		return false;
	}

	// Recoil: humans hold the M4 down and pull the mouse against the climb;
	// only a wild kick (low skill) makes them let go for a moment
	if ((self->client->weaponstate == WEAPON_FIRING) && (self->client->weapon == FindItem(M4_NAME)))
	{
		float tol = 9.f + 6.f * BOTLIB_AIM_Skill01(self->bot.skill.aim);
		DLOG(BOTLIB_DLogCond(self, "recoil", fabsf(self->client->kick_angles[PITCH]) <= tol, true, fabsf(self->client->kick_angles[PITCH]), tol));
		if (fabsf(self->client->kick_angles[PITCH]) > tol)
		{
			a->fire_why = "recoil";
			return false;
		}
	}

	// Humans pull the trigger when the crosshair has settled where they *think*
	// the enemy is; the aim error then decides whether it hits. So: fire when
	// the view has settled onto the commanded aim (target + error) and the
	// real target is plausibly under it.
	a->fire_why = "no-cmd";
	if (!a->cmd_valid)
	{
		DLOG(BOTLIB_DLogCond(self, "aim", false, false, 0.f, 0.f));
		return false;
	}
	float settle_yaw = fabsf(BOTLIB_AIM_AngleDiff(a->cmd_yaw, self->s.angles[YAW]));
	float cur_pitch = anglemod(self->client->v_angle[PITCH]);
	if (cur_pitch >= 180.f) cur_pitch -= 360.f;
	float settle_pitch = fabsf(a->cmd_pitch - cur_pitch);
	qboolean firing = (self->client->buttons & BUTTON_ATTACK) || self->client->weaponstate == WEAPON_FIRING;
	// Spray weapons (M4/MP5/pistols) are fired while the aim is still being
	// walked onto the target -- commit and adjust. Precision weapons (SSG, M3,
	// HC, knife) wait for the crosshair to settle.
	gitem_t *wpn = self->client->weapon;
	qboolean spray = BOTLIB_AIM_IsSpray(wpn);
	if (!spray)
	{
		float settle_tol = firing ? 5.0f : 3.0f;	// trigger hysteresis
		// point blank the target fills the view: a few degrees of settle error is still a hit
		float near_dist = VectorDistance(self->s.origin, self->enemy->s.origin);
		if (near_dist < 400.f)
			settle_tol = fmaxf(fmaxf(settle_tol, 4.5f), 0.6f * RAD2DEG(atan2f(16.f, near_dist)));
		if ((BOTLIB_WeapBitsOf(self) & 4) && wpn == FindItemByNum(SNIPER_NUM))
			settle_tol = fmaxf(BOTLIB_WeapRifleTol(self, near_dist), 0.2f) * (firing ? 1.5f : 1.f);	// bot_weap 4: units, not degrees
		DLOG(BOTLIB_DLogSettle(self, settle_yaw, settle_pitch, settle_tol);
			BOTLIB_DLogCond(self, "settle", settle_yaw <= settle_tol && settle_pitch <= settle_tol, true, fmaxf(settle_yaw, settle_pitch), settle_tol));
		if (settle_yaw > settle_tol || settle_pitch > settle_tol)
		{
			aim_stat_settle++;
			a->fire_why = "unsettled";
			return false;
		}
	}

	vec3_t fwd, to, eyes;
	// bot_clone 131072: while the clone pursuit runs and the trigger is up, the cone reads the view this sample's jump would
	// land on (a burst under way keeps its sticky cone and bit 2048's rests)
	const qboolean commit = !firing && BOTLIB_CloneCommitOn(self);
	AngleVectors(commit ? self->bot.bi.viewangles : self->client->v_angle, fwd, NULL, NULL);
	VectorCopy(self->s.origin, eyes);
	eyes[2] += self->viewheight;
	// the middle of the body, not its origin (22u below the eyes: a large angle up close)
	vec3_t mid;
	VectorCopy(self->enemy->s.origin, mid);
	mid[2] += self->enemy->maxs[2] == CROUCHING_MAXS2 ? -10.f : 4.f;
	mid[2] += a->lift_z;	// bot_aimlift: the cone is around the raised point, or a close shot would leave later
	VectorSubtract(mid, eyes, to);
	float dist = VectorNormalize(to);
	if (dist < 1.f)
		return true;

	// bot_aimrange 2: past 700u the commit and sticky cones shrink with range
	// (a fixed 9/20 deg is ~240/520u sideways at 1500u), and the M4 fires in
	// short bursts so the recoil climb the bot only partly pulls down resets.
	float commit_deg = 9.0f, sticky_deg = 20.0f;
	if (spray && bot_aimrange->value >= 2.f && bot_aimrange->value < 3.f && dist > 700.f)
	{
		commit_deg = fmaxf(9.0f * 700.f / dist, 3.0f);
		sticky_deg = fmaxf(20.0f * 700.f / dist, 6.0f);
		if (wpn == FindItemByNum(M4_NUM) && dist > 900.f)
		{
			a->fire_why = "burst";
			if (level.framenum < a->burst_hold_frame)
				return false;
			if (firing && self->client->machinegun_shots >= (dist > 1300.f ? 4 : 6))
			{
				a->burst_hold_frame = level.framenum + (int)(0.3f * HZ);
				return false;
			}
		}
	}

	// Target within the error cone the bot is currently working with
	float spread = a->focus_initial * expf(-a->focus_rate * a->focus_time);
	float half_width = RAD2DEG(atan2f(20.f, dist)) + spread + 1.0f;
	if (spray && half_width < commit_deg) half_width = commit_deg;	// commit cone: hold the trigger and walk it on
	if ((BOTLIB_WeapBitsOf(self) & 4) && wpn == FindItemByNum(SNIPER_NUM))
		half_width = BOTLIB_WeapRifleTol(self, dist);	// bot_weap 4: the aim within bot_weap_snlin units of the body's middle
	if (firing) half_width *= 1.5f;
	// Sticky trigger for spray weapons: once committed, keep spraying while the
	// target is anywhere near the crosshair (wasteful, like people are)
	if (spray && firing && half_width < sticky_deg) half_width = sticky_deg;
	if (fi_early > 0.f)
	{
		float ec = fminf(RAD2DEG(atan2f(bot_fire_early->value * (1.25f - 0.5f * fi_sa), dist)), 25.f) * fi_early;
		if (ec > half_width)
		{
			half_width = ec;
			fi_early_n++;
		}
	}
	// bot_fire 32: the extra wander between bursts must not hold the trigger back; people start their bursts off and walk them on
	if (BOTLIB_FI(FI_WANDER) && spray && !firing)
		half_width += BOTLIB_VW(VW_TRACK) ? (a->fi_wg > 1.f ? (a->fi_wg - 1.f) * fabsf(a->tr_wy) : 0.f) : a->fi_wd;

	float dot = DotProduct(fwd, to);
	if (dot > 1.f) dot = 1.f;
	if (dot < -1.f) dot = -1.f;
	float off = RAD2DEG(acosf(dot));

	a->dbg_off = off;
	a->dbg_hw = half_width;
	BOTLIB_UpRangeConeStat(self, half_width, off > half_width, to);
	DLOG(BOTLIB_DLogCond(self, "off-cone", off <= half_width, true, off, half_width));
	if (off > half_width) { aim_stat_cone++; a->fire_why = "off-cone"; return false; }

	// The target point itself must not be behind cover (rock, frosted glass,
	// sill). A miss into the rock edge because of aim error is fine -- humans
	// do that -- but shooting at someone who is actually covered is not.
	if (a->last_target_valid)
	{
		trace_t tr = gi.trace(eyes, NULL, NULL, a->last_target, self, MASK_SHOT);
		DLOG(BOTLIB_DLogCond(self, "clear", !(tr.fraction < 1.0f && tr.ent != self->enemy && !(tr.ent && tr.ent->client)), false, 0.f, 0.f));
		if (tr.fraction < 1.0f && tr.ent != self->enemy && !(tr.ent && tr.ent->client))
		{
			aim_stat_blocked++;
			a->target_covered_frames++;
			a->fire_why = "target-covered";
			return false;
		}
	}
	a->target_covered_frames = 0;
	if (commit)
		BOTLIB_CloneCommitFire(self);
	aim_stat_fire++;
	if (fi_early > 0.f && a->acq_frame)
		fi_early_ok++;
	if (a->aim_head) aim_stat_headfire++;
	a->fire_why = "ok";
	return true;
}

// bot_aimlog: per M4 shot, the fire direction (view + kick, before the server
// spread) against the enemy's body centre, the error terms and the outcome.
void BOTLIB_AIM_ShotLog(edict_t* self, const vec3_t start, const vec3_t forward, int spread, int hit)
{
	bot_aim_state_t* a = &self->bot.aim;
	edict_t* e = (self->enemy && self->enemy->client) ? self->enemy : a->percept_enemy;
	if (!e || !e->client)
	{
		gi.dprintf("AIMSHOT %s none hit %d\n", self->client->pers.netname, hit);
		return;
	}
	vec3_t mid, to, at, af, av, end;
	VectorCopy(e->s.origin, mid);
	mid[2] += e->maxs[2] == CROUCHING_MAXS2 ? -10.f : 4.f;
	VectorSubtract(mid, start, to);
	float dist = VectorLength(to);
	vectoangles(to, at);
	VectorCopy(forward, af);
	vectoangles(af, af);
	VectorCopy(self->client->v_angle, av);
	float pt = anglemod(at[PITCH]), pf = anglemod(af[PITCH]), pv = anglemod(av[PITCH]);
	if (pt >= 180.f) pt -= 360.f;
	if (pf >= 180.f) pf -= 360.f;
	if (pv >= 180.f) pv -= 360.f;
	VectorMA(start, 8192.f, forward, end);
	trace_t tr = gi.trace(start, NULL, NULL, end, self, MASK_SHOT);
	int c = tr.ent == e ? 1 : (tr.ent && tr.ent->client) ? 2 : 0;
	float xy = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	gi.dprintf("AIMSHOT %s m %.0f d %.0f hit %d c %d sp %d spd %.0f duck %d ecr %d fy %.2f fp %.2f vy %.2f vp %.2f kick %.2f ty %.2f ey %.2f ep %.2f sy %.2f spp %.2f jy %.2f foc %.2f hw %.1f st %.2f n %d\n",
		self->client->pers.netname, bot_aimrange->value, dist, hit, c, spread, xy,
		(self->client->ps.pmove.pm_flags & PMF_DUCKED) ? 1 : 0, e->maxs[2] == CROUCHING_MAXS2 ? 1 : 0,
		BOTLIB_AIM_AngleDiff(af[YAW], at[YAW]), pf - pt, BOTLIB_AIM_AngleDiff(av[YAW], at[YAW]), pv - pt,
		self->client->kick_angles[PITCH], BOTLIB_AIM_AngleDiff(a->cur_target_yaw, at[YAW]),
		a->err_yaw, a->err_pitch, a->spray_yaw, a->spray_pitch, a->jit_yaw,
		a->focus_initial * expf(-a->focus_rate * a->focus_time), a->dbg_hw, a->spray_t, self->client->machinegun_shots);
}

// bot_tele_aim: fire gate, view motion, error terms and how far the aim point (before the error) sits from the target now:
// why yawvel pitchvel settle_y settle_p err_y err_p spray_y spray_p jit_y jit_p lag cone focus since_switch since_seen
// aim_head vis_point lead_lat lead_along aim_zrel aim_hb recoil delay tracked see
void BOTLIB_AIM_TeleState(edict_t* self, edict_t* target, char* buf, size_t size)
{
	bot_aim_state_t* a = &self->bot.aim;
	float cur_pitch = anglemod(self->client->v_angle[PITCH]);
	if (cur_pitch >= 180.f) cur_pitch -= 360.f;
	float lead_lat = 0.f, lead_along = 0.f, aim_z = 0.f;
	if (target && a->last_target_valid)
	{
		float rx = target->s.origin[0] - self->s.origin[0], ry = target->s.origin[1] - self->s.origin[1];
		float d = sqrtf(rx * rx + ry * ry);
		float ex = a->last_target[0] - target->s.origin[0], ey = a->last_target[1] - target->s.origin[1];
		if (d > 1.f)
		{
			lead_along = (ex * rx + ey * ry) / d;
			lead_lat = (ry * ex - rx * ey) / d;	// + = to the shooter's right
		}
		aim_z = a->last_target[2] - target->s.origin[2];
	}
	Q_snprintf(buf, size, "%s %.0f %.0f %.2f %.2f %.2f %.2f %.2f %.2f %.2f %.2f %.2f %.2f %.2f %.1f %.1f %d %d %.1f %.1f %.1f %.1f %.2f %.3f %d %d",
		a->tele_why && a->tele_why_frame == level.framenum ? a->tele_why : "-", a->yaw_vel, a->pitch_vel,
		a->cmd_valid ? BOTLIB_AIM_AngleDiff(a->cmd_yaw, self->s.angles[YAW]) : 0.f, a->cmd_valid ? a->cmd_pitch - cur_pitch : 0.f,
		a->err_yaw, a->err_pitch, a->spray_yaw, a->spray_pitch, a->jit_yaw, a->jit_pitch, BOTLIB_AIM_TrackLag(self),
		a->focus_initial * expf(-a->focus_rate * a->focus_time), a->focus_time,
		a->switch_frame ? fminf(99.f, (level.framenum - a->switch_frame) * FRAMETIME) : 99.f,
		a->last_seen_frame ? fminf(99.f, (level.framenum - a->last_seen_frame) * FRAMETIME) : 99.f,
		a->aim_head ? 1 : 0, (int)a->vis_point, lead_lat, lead_along, aim_z, a->aim_hb, BOTLIB_AIM_RecoilComp(self), a->percept_delay,
		a->percept_enemy == target ? 1 : 0, self->bot.see_enemies ? 1 : 0);
}

// Debug: an enemy within ~300u in view for > 0.5 s without the trigger pulled
void BOTLIB_AIM_NearCheck(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	const char* why = a->fire_why ? a->fire_why : "uncalled";
	a->fire_why = "uncalled";

	if (self->client->resp.hitsTotal != a->hits_seen)
	{
		int part = self->client->last_damaged_part;
		if (self->client->resp.hitsTotal > a->hits_seen && self->enemy && self->enemy->client &&
			(self->client->weapon == FindItemByNum(M4_NUM) || self->client->weapon == FindItemByNum(MP5_NUM)) &&
			part >= LOC_HDAM && part <= LOC_KVLR_VEST)
		{
			int b = self->bot.enemy_dist < 250.f ? 0 : (self->bot.enemy_dist < 600.f ? 1 : 2);
			int l = part == LOC_HDAM || part == LOC_KVLR_HELMET ? 0 : (part == LOC_CDAM || part == LOC_KVLR_VEST ? 1 : (part == LOC_SDAM ? 2 : 3));
			hp_loc[self->enemy->maxs[2] == CROUCHING_MAXS2][b][l]++;
			if (bot_debug->value >= 2)
				gi.dprintf("BOTLIB_AIM HITDBG loc %d dist %.0f crouch %d aim_dz %.1f hb %.1f spray %.2f headfb %d err_p %.1f spray_p %.1f kick %.1f speed %.0f\n", l,
					self->bot.enemy_dist, self->enemy->maxs[2] == CROUCHING_MAXS2, a->last_target[2] - self->enemy->s.origin[2], a->aim_hb,
					a->spray_t, a->aim_head, a->err_pitch + a->jit_pitch, a->spray_pitch, self->client->kick_angles[PITCH],
					sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]));
		}
		a->hits_seen = self->client->resp.hitsTotal;
	}

	edict_t* e = self->enemy;
	if (!bot_aim->value || !self->bot.see_enemies || !e || !e->client || e->deadflag != DEAD_NO || self->deadflag != DEAD_NO ||
		self->bot.enemy_dist > 300.f || (teamplay->value && lights_camera_action > 0) ||
		(self->bot.bi.actionflags & ACTION_ATTACK))
	{
		a->near_since = 0;
		a->near_logged = false;
		return;
	}
	if (!a->near_since)
		a->near_since = level.framenum;
	if (a->near_logged || (level.framenum - a->near_since) < HZ / 2)
		return;
	a->near_logged = true;
	if (!strcmp(why, "uncalled"))
	{
		switch (self->client->weaponstate)
		{
		case WEAPON_RELOADING: why = "reloading"; break;
		case WEAPON_ACTIVATING: case WEAPON_DROPPING: why = "switching"; break;
		default: break;
		}
		if (self->client->bandaging) why = "bandaging";
	}
	if (bot_debug->value)
		gi.dprintf("BOTLIB_AIM NEARNOFIRE %s vs %s dist %.0f for %.1fs reason %s weapon %s state %d react %.2fs off %.0f cone %.0f pitch %.0f yawvel %.0f\n",
			self->client->pers.netname, e->client->pers.netname, self->bot.enemy_dist,
			(level.framenum - a->near_since) * FRAMETIME, why,
			self->client->weapon ? self->client->weapon->pickup_name : "?", self->client->weaponstate,
			(a->react_done_frame - level.framenum) * FRAMETIME, a->dbg_off, a->dbg_hw, self->client->v_angle[PITCH], a->yaw_vel);
}

// ===========================================================================
// Combat movement -- dodge state machine (Phase 2 first cut)
// ===========================================================================

// Is the move direction clear (no wall within 40u, floor within 72u)?
static qboolean BOTLIB_AIM_MoveClear(edict_t* self, vec3_t dir)
{
	vec3_t end;
	trace_t tr;

	VectorMA(self->s.origin, 40, dir, end);
	tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
	if (tr.fraction * 40.0f < BOTLIB_MoverLegWall(self))
		return false;
	VectorCopy(tr.endpos, end);

	// Don't dodge off a ledge (or into lava)
	vec3_t down;
	VectorCopy(end, down);
	down[2] -= 72;
	tr = gi.trace(end, self->mins, self->maxs, down, self, MASK_PLAYERSOLID | MASK_WATER);
	if (tr.fraction == 1.0f)
		return false;
	if (tr.contents & (CONTENTS_LAVA | CONTENTS_SLIME | MASK_WATER))
		return false; // don't dodge into water (cliff2 river is a one-way trip)

	// Look ~0.25 s ahead: no water/lava/slime, no drop past the safe fall height
	return BOTLIB_MoveSafe(self, dir, 0.25f) && BOTLIB_PredictStrafeSafe(self, dir, 0.3f);
}

// Diagnostic for "stood still in the open with a clear shot and did nothing":
// a live, engaged bot with the enemy visible, barely moving, not firing.
static void BOTLIB_AIM_IdleDiag(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	if (bot_debug->value < 1 || !self->bot.see_enemies || !self->enemy)
	{
		a->idle_frames = 0;
		return;
	}
	qboolean firing = (self->client->buttons & BUTTON_ATTACK) || self->client->weaponstate == WEAPON_FIRING;
	if (VectorLength(self->velocity) > 30.f || firing)
	{
		a->idle_frames = 0;
		return;
	}
	a->idle_frames++;
	if (a->idle_frames == (int)(1.5f * HZ))
	{
		float settle_yaw = a->cmd_valid ? fabsf(BOTLIB_AIM_AngleDiff(a->cmd_yaw, self->s.angles[YAW])) : -1.f;
		gi.dprintf("%s IDLE-IN-VIEW: enemy %s dist %.0f react %s settle_yaw %.1f focus %.1fs dodge %d flags %x weaponstate %d bandaging %d hold %d clip %d\n",
			self->client->pers.netname, self->enemy->client ? self->enemy->client->pers.netname : "?", self->bot.enemy_dist,
			level.framenum < a->react_done_frame ? "PENDING" : "ok", settle_yaw, a->focus_time, a->dodge_state,
			self->bot.bi.actionflags, self->client->weaponstate, self->client->bandaging, self->bot.node_poi_holding,
			self->client->weapon ? INV_AMMO(self, ITEM_INDEX(self->client->weapon)) : -1);
	}
}

// Diagnostic for "the team stands in a corner for a while": alive, no enemy,
// not deliberately holding, barely moving for 3 s.
static void BOTLIB_AIM_CornerIdleDiag(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	if (bot_debug->value < 1 || !IS_ALIVE(self)) { a->still_frames = 0; return; }
	if (teamplay->value && (!team_round_going || lights_camera_action > 0)) { a->still_frames = 0; return; }
	if (a->engaged || self->bot.node_poi_holding || a->overwatch_until > level.framenum || a->position_hold_until > level.framenum ||
		self->client->bandaging || self->bot.stuck_wander_time > 0)
	{ a->still_frames = 0; return; }
	if (VectorLength(self->velocity) > 30.f) { a->still_frames = 0; return; }
	a->still_frames++;
	if (a->still_frames == (int)(3.0f * HZ))
	{
		// What are we pressed against? Trace the commanded direction with our box.
		vec3_t end;
		VectorMA(self->s.origin, 48.f, self->bot.bi.dir, end);
		trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
		const char *blocker = "nothing";
		if (tr.fraction < 1.0f)
		{
			if (tr.ent && tr.ent->client) blocker = tr.ent->client->pers.netname;
			else if (tr.ent && tr.ent->classname) blocker = tr.ent->classname;
			else blocker = "world";
		}
		float mate_d = 1e9f; const char *mate = "-";
		for (int i = 0; i < num_players; i++)
		{
			edict_t *e = players[i];
			if (!e || !e->inuse || e == self || !e->client || e->solid != SOLID_BBOX) continue;
			if (teamplay->value && e->client->resp.team != self->client->resp.team) continue;
			float d = VectorDistance(self->s.origin, e->s.origin);
			if (d < mate_d) { mate_d = d; mate = e->client->pers.netname; }
		}
		float dz_next = (self->bot.next_node != INVALID && self->bot.next_node < numnodes) ? nodes[self->bot.next_node].origin[2] - self->s.origin[2] : 0;
		gi.dprintf("%s CORNER-IDLE at [%.0f %.0f %.0f] state %d cur %d next %d (dz %.0f) goal %d blocked-by %s nearest-mate %s %.0fu flags %x speed %.0f\n",
			self->client->pers.netname, self->s.origin[0], self->s.origin[1], self->s.origin[2], self->bot.state,
			self->bot.current_node, self->bot.next_node, dz_next, self->bot.goal_node, blocker, mate, mate_d,
			self->bot.bi.actionflags, self->bot.bi.speed);
	}
}

// Fight continuity stats: one FIGHT line per engagement (first sight to
// kill / lost > 2 s / death)
static void BOTLIB_AIM_FightEnd(edict_t* self, const char* why)
{
	bot_aim_state_t* a = &self->bot.aim;

	if (!a->fs_active)
		return;
	a->fs_active = false;
	cs_fights++;
	if (bot_debug->value)
		gi.dprintf("FIGHT %s dur %.1f switches %d stops %d cover %d regain %d fireok %.2f end %s\n", self->client->pers.netname,
			(a->fs_tick - a->fs_start) * FRAMETIME, a->fs_switches, a->fs_stops, a->fs_cover, a->fs_regain,
			a->fs_calls ? (float)a->fs_fireok / a->fs_calls : 0.f, why);
}

static void BOTLIB_AIM_FightTick(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;

	if (a->fs_active && level.framenum - a->fs_tick > 20)
		BOTLIB_AIM_FightEnd(self, "stale");
	if (a->fs_active && (!a->engaged || self->health <= 0 || !a->percept_enemy || !a->percept_enemy->inuse || a->percept_enemy->health <= 0))
	{
		BOTLIB_AIM_FightEnd(self, (a->percept_enemy && a->percept_enemy->health <= 0) ? "kill" : "lost");
		return;
	}
	if (!a->fs_active)
	{
		if (!a->engaged || !self->bot.see_enemies || self->health <= 0)
			return;
		a->fs_active = true;
		a->fs_start = level.framenum;
		a->fs_switches = a->fs_stops = a->fs_slow = a->fs_cover = a->fs_regain = a->fs_calls = a->fs_fireok = 0;
		a->fs_stopped = false;
	}
	a->fs_tick = level.framenum;
	if (VectorLength(self->velocity) < 40.f && self->groundentity)
	{
		a->fs_slow++;
		if (a->fs_slow > (int)(0.3f * HZ) && !a->fs_stopped)
		{
			a->fs_stopped = true;
			a->fs_stops++;
		}
	}
	else
	{
		a->fs_slow = 0;
		a->fs_stopped = false;
	}
}


// ===========================================================================
// Combat decisions: HOLD (trade from here), PUSH, FINISH (hurt or reloading enemy:
// push hard), FALL BACK (to cover). Reload and re-peek are the cover state and
// the weapon code. Evaluated ~4 Hz with commitment.
// ===========================================================================
enum { FD_HOLD, FD_PUSH, FD_FALLBACK, FD_FINISH, FD_NUM };
static const char *fd_names[] = { "HOLD", "PUSH", "FALL BACK", "FINISH" };

static int BOTLIB_AIM_HpBand(int hp)
{
	return hp <= 30 ? 0 : hp <= 60 ? 1 : 2;
}

static void BOTLIB_AIM_TrackStart(bot_aim_track_t* t, edict_t* self, edict_t* enemy, int key)
{
	t->state = 1;
	t->frame = level.framenum + 3;
	t->key = key;
	t->enemy = enemy;
}

// Same definition as tools/demomine/combat.py: radial movement toward/away from the
// enemy between 0.3 s and 1.3 s after the start
static void BOTLIB_AIM_TrackUpdate(bot_aim_track_t* t, edict_t* self, int table[][3])
{
	if (!t->state)
		return;
	if (self->health <= 0 || (teamplay->value && lights_camera_action > 0) || level.framenum - t->frame > 5 || !t->enemy)
	{
		t->state = 0;
		return;
	}
	if (level.framenum < t->frame)
		return;
	if (t->state == 1)
	{
		VectorCopy(self->s.origin, t->p0);
		VectorCopy(t->enemy->s.origin, t->e0);
		t->state = 2;
		t->frame += 10;
		return;
	}
	t->state = 0;
	float ux = t->e0[0] - t->p0[0], uy = t->e0[1] - t->p0[1];
	float n = sqrtf(ux * ux + uy * uy);
	if (n < 1.f)
		return;
	float rad = ((self->s.origin[0] - t->p0[0]) * ux + (self->s.origin[1] - t->p0[1]) * uy) / n;
	table[t->key][rad < -80.f ? 0 : rad > 80.f ? 1 : 2]++;
}

static float BOTLIB_AIM_ClipFrac(edict_t* self)
{
	gitem_t *w = self->client->weapon;
	if (w == FindItemByNum(M4_NUM))   return (float)self->client->m4_rds / max(1, self->client->m4_max);
	if (w == FindItemByNum(MP5_NUM))  return (float)self->client->mp5_rds / max(1, self->client->mp5_max);
	if (w == FindItemByNum(MK23_NUM)) return (float)self->client->mk23_rds / max(1, self->client->mk23_max);
	if (w == FindItemByNum(DUAL_NUM)) return (float)self->client->dual_rds / max(1, self->client->dual_max);
	return 1.f;
}

static void BOTLIB_AIM_StartCover(edict_t* self, int cn, float since_hit)
{
	bot_aim_state_t* a = &self->bot.aim;

	a->dodge_prev_state = a->dodge_state;
	a->dodge_state = DODGE_COVER;
	a->cover_node = cn;
	a->cover_arrived = false;
	a->fs_cover++;
	a->cover_until = level.framenum + (int)((1.5f + 1.5f * random()) * HZ);
	VectorCopy(self->s.origin, a->peek_pos);
	a->dodge_next_frame = level.framenum + (int)(0.5f * HZ);
	if (bot_debug->value)
		gi.dprintf("%s takes cover at node %d (health %d, hit %.1fs ago)\n", self->client->pers.netname, cn, self->health, since_hit);
}

static unsigned sense_duels, sense_bandages, sense_fallbacks, sense_ladders;

// Bit 8, fire first (#220): fightsense never keeps a bot from shooting at an enemy it sees; the duel break-off and
// bandage cover are movement only, holds are 2 s instead of 6, nobody bandages while an enemy is in sight, the
// bandage request waits for a ready weapon (each refused request cancelled reloads), and a ladder start is deferred
// for at most 2 s without freezing the bot.
#define FS_FIRSTFIRE(bits)	(((bits) & 8) != 0)
static int BOTLIB_FightSenseHold(void)
{
	return FS_FIRSTFIRE((int)bot_fightsense->value) ? 2 * HZ : 6 * HZ;
}

void BOTLIB_FightStats(qboolean reset)
{
	gi.dprintf("BOTFIGHT duel_breakoffs %u cover_before_bandage %u bandage_in_place %u ladder_starts_deferred %u\n",
		sense_duels, sense_bandages, sense_fallbacks, sense_ladders);
	if (reset)
		sense_duels = sense_bandages = sense_fallbacks = sense_ladders = 0;
}

static void BOTLIB_FightSenseStop(edict_t* self)
{
	self->bot.bi.speed = 0;
	VectorClear(self->bot.bi.dir);
	self->bot.bi.actionflags &= ~(ACTION_JUMP | ACTION_BOXJUMP | ACTION_MOVEUP | ACTION_MOVEDOWN |
		ACTION_MOVEFORWARD | ACTION_MOVEBACK | ACTION_MOVELEFT | ACTION_MOVERIGHT);
	self->bot.bi.actionflags |= ACTION_HOLDPOS;
	self->bot.node_travel_time = 0;
}

static void BOTLIB_FightSenseEndCover(edict_t* self)
{
	if (self->bot.aim.sense_cover_reason == FS_OUTNUM)
		self->bot.aim.sense_retry = level.framenum + 2 * HZ;	// fight from here for a while before hiding again
	self->bot.aim.sense_cover_reason = 0;
	self->bot.aim.dodge_state = DODGE_NONE;
}

// Bit 8: a cover we can't reach or that doesn't hide us is dropped, with a hold-long cooldown instead of a retry
// every second (an earlier version re-took the same unreachable cover every 3 s, standing and not shooting, #220)
static void BOTLIB_FightSenseGiveUp(edict_t* self, int reason)
{
	bot_aim_state_t* a = &self->bot.aim;
	if (reason == 1)
	{
		a->sense_duel_until = level.framenum + BOTLIB_FightSenseHold();
		a->sense_duel_start = a->sense_duel_fire = 0;
	}
	else if (reason == 2)
		a->sense_bandage_now = true;
	BOTLIB_FightSenseEndCover(self);
}

#define OUTN_SHORTCOVER(v)	((v) == 2 || (v) == 5 || (v) == 6)	// bot_outnumbered values whose cover walk is at most 150u
static qboolean BOTLIB_FightSenseCoverAt(edict_t* self, edict_t* enemy, int reason, int cn);
static qboolean BOTLIB_FightSenseCover(edict_t* self, edict_t* enemy, int reason)
{
	int cn = BOTLIB_AIM_FindCover(self, enemy, reason == FS_OUTNUM && OUTN_SHORTCOVER((int)bot_outnumbered->value) ? 150.f : 384.f);
	return BOTLIB_FightSenseCoverAt(self, enemy, reason, cn);
}

static qboolean BOTLIB_FightSenseCoverAt(edict_t* self, edict_t* enemy, int reason, int cn)
{
	bot_aim_state_t* a = &self->bot.aim;
	if (cn == INVALID || !BOTLIB_CanGotoNode(self, nodes[cn].nodenum, false))
		return false;
	BOTLIB_AIM_StartCover(self, cn, (level.framenum - a->last_hit_frame) * FRAMETIME);
	a->sense_cover_reason = reason;
	a->sense_cover_enemy = enemy;
	a->sense_cover_node = cn;
	a->sense_cover_deadline = level.framenum + 3 * HZ;
	a->sense_cover_hold = 0;
	a->sense_cover_bestd = 1e9f;
	a->sense_cover_moved = level.framenum;
	self->bot.node_poi_holding = false;
	self->bot.state = BOT_MOVE_STATE_MOVE;
	if (reason != FS_OUTNUM && !FS_FIRSTFIRE((int)bot_fightsense->value))
		BOTLIB_FightSenseStop(self); // the new path supplies direction next think
	return true;
}

static qboolean BOTLIB_FightSenseExposed(edict_t* self, edict_t* enemy)
{
	if (!enemy || !enemy->inuse || !enemy->client || enemy->health <= 0)
		return false;
	vec3_t eyes, target;
	VectorCopy(enemy->s.origin, eyes);
	eyes[2] += enemy->viewheight;
	VectorCopy(self->s.origin, target);
	for (int i = 0; i < 2; i++)
	{
		target[2] = self->s.origin[2] + (i ? self->viewheight : 0);
		trace_t tr = gi.trace(eyes, NULL, NULL, target, enemy, MASK_SHOT);
		if (tr.fraction == 1.f || tr.ent == self)
			return true;
	}
	return false;
}

qboolean BOTLIB_FightSenseBandage(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	if (!((int)bot_fightsense->value & 2) || !bot_aim->value || !IS_ALIVE(self))
		return false;
	if (!self->client->bleeding)
	{
		a->sense_bandage_now = false;
		if (a->sense_cover_reason == 2)
			BOTLIB_FightSenseEndCover(self);
		return false;
	}
	if (self->client->bandaging)
	{
		self->bot.bi.actionflags |= ACTION_CROUCH;
		return true;
	}
	if (FS_FIRSTFIRE((int)bot_fightsense->value) && self->bot.see_enemies)
	{
		a->sense_bandage_now = false;
		if (a->sense_cover_reason == 2)
			BOTLIB_FightSenseEndCover(self);
		return false;
	}
	edict_t* enemy = self->bot.see_enemies ? self->enemy : a->contact_enemy;
	qboolean recent = self->bot.see_enemies || (a->last_seen_frame && level.framenum - a->last_seen_frame <= 2 * HZ);
	if (!recent && a->sense_cover_reason != 2 && !a->sense_bandage_now)
		return false;
	if (a->sense_cover_reason == 2)
		enemy = a->sense_cover_enemy;
	qboolean exposed = self->bot.see_enemies || BOTLIB_FightSenseExposed(self, enemy);
	// Do_Bleeding drains 20% each base frame; total remaining damage bounds a three-second retreat.
	int bleed_damage = (self->client->bleeding + self->client->bleed_remain + BLEED_TIME - 1) / BLEED_TIME;
	qboolean urgent = self->health < 7 || self->health <= bleed_damage + 6;
	if (!exposed || urgent || a->sense_bandage_now ||
		(a->sense_cover_reason == 2 && level.framenum >= a->sense_cover_deadline))
	{
		a->sense_bandage_now = true;
		self->bot.bi.actionflags &= ~ACTION_ATTACK;
		if (FS_FIRSTFIRE((int)bot_fightsense->value) &&
			self->client->weaponstate != WEAPON_READY && self->client->weaponstate != WEAPON_END_MAG)
			return true;
		Cmd_Bandage_f(self);
		if (self->client->bandaging)
		{
			if (exposed) sense_fallbacks++;
			self->bot.bi.actionflags |= ACTION_CROUCH;
			self->bot.radioBandaging = true;
			self->bot.bot_bandage_delay_time = 0;
		}
		return true;
	}
	if (a->sense_cover_reason != 2)
	{
		if (!self->groundentity || OnLadder(self))
			return true;
		if (enemy && enemy->inuse && BOTLIB_FightSenseCover(self, enemy, 2))
			sense_bandages++;
		else
		{
			a->sense_bandage_now = true;
			return BOTLIB_FightSenseBandage(self);
		}
	}
	return true;
}

static void BOTLIB_FightSenseDuel(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	edict_t* enemy = self->enemy;
	if (!((int)bot_fightsense->value & 1) || a->sense_cover_reason || !self->bot.see_enemies ||
		!enemy || !enemy->client || self->client->weapon == FindItemByNum(SNIPER_NUM))
		return;
	gitem_t* w = self->client->weapon;
	qboolean short_range = w == FindItemByNum(HC_NUM) || w == FindItemByNum(M3_NUM) || w == FindItemByNum(KNIFE_NUM);
	float dist = self->bot.enemy_dist;
	qboolean bad_range = dist > (short_range ? 500.f : 900.f) ||
		(dist > 700.f && enemy->client->weapon == FindItemByNum(SNIPER_NUM));
	if (!bad_range)
	{
		a->sense_duel_start = a->sense_duel_fire = 0;
		return;
	}
	if (a->sense_duel_enemy != enemy || !a->sense_duel_start)
	{
		a->sense_duel_enemy = enemy;
		a->sense_duel_start = level.framenum;
		a->sense_duel_fire = 0;
	}
	if (!a->sense_duel_fire && ((self->client->buttons & BUTTON_ATTACK) || self->client->weaponstate == WEAPON_FIRING))
		a->sense_duel_fire = level.framenum;
	if (level.framenum >= a->sense_duel_until && level.framenum - a->sense_duel_start < 2 * HZ &&
		(!a->sense_duel_fire || level.framenum - a->sense_duel_fire < HZ))
		return;
	if (level.framenum < a->sense_retry)
		return;
	a->sense_retry = level.framenum + HZ;
	if (BOTLIB_FightSenseCover(self, enemy, 1))
	{
		sense_duels++;
		a->sense_duel_until = level.framenum + BOTLIB_FightSenseHold();
	}
}

// bot_outnumbered (#296): in 1v3 the lone bot saw first in 56 of 82 deaths, yet walked on toward the stack
// and traded in the open (2+ attackers in the last 3 s in 35 of 83). When its team has fewer alive players,
// a hit, 2+ enemies in sight or a new enemy past 500u sends it to cover that hides it, where it holds and lets
// them come; it keeps shooting at anything it sees. Uses the fightsense cover driver, so both movement paths get it.
static qboolean BOTLIB_Outnumbered(edict_t* self, int* theirs_out)
{
	int mine = 0, theirs = 0;
	if (!teamplay->value || !self->client->resp.team)
		return false;
	for (int p = 0; p < num_players; p++)
	{
		edict_t* m = players[p];
		if (!m || !m->inuse || !m->client || !m->client->resp.team || !IS_ALIVE(m))
			continue;
		if (m->client->resp.team == self->client->resp.team) mine++; else theirs++;
	}
	if (theirs_out)
		*theirs_out = theirs;
	return mine > 0 && mine < theirs;
}

// bot_outnumbered 2: what this bot knows of each enemy: last frame seen (its real position) or heard (the
// fuzzy position BOTLIB_Hear gave it). Nothing else: no positions of enemies it has not seen or heard.
static void BOTLIB_OutnumberedMemory(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	for (int i = 0; i < self->bot.enemies_num; i++)
	{
		edict_t* e = players[self->bot.enemies[i]];
		if (self->bot.enemies_weight[i] < 100 || !e || !e->client)
			continue;
		int c = (int)(e - g_edicts) - 1;
		if (c < 0 || c >= MAX_CLIENTS)
			continue;
		a->outn_known[c] = level.framenum;
		VectorCopy(e->s.origin, a->outn_pos[c]);
	}
	if (a->heard_who && a->heard_who->client && a->heard_frame > 0 && level.framenum - a->heard_frame < 2)
	{
		int c = (int)(a->heard_who - g_edicts) - 1;
		if (c >= 0 && c < MAX_CLIENTS && a->outn_known[c] != level.framenum)
		{
			a->outn_known[c] = a->heard_frame;
			VectorCopy(a->heard_pos, a->outn_pos[c]);
		}
	}
}

// Nearest known live enemy (seen or heard in the last 4 s, within 1500u); how many there are
static int BOTLIB_OutnumberedKnown(edict_t* self, vec3_t nearest, edict_t** who, int* latest)
{
	bot_aim_state_t* a = &self->bot.aim;
	int n = 0;
	*who = NULL;
	*latest = 0;
	float best = 1500.f;
	for (int c = 0; c < game.maxclients && c < MAX_CLIENTS; c++)
	{
		edict_t* e = g_edicts + 1 + c;
		if (!a->outn_known[c] || level.framenum - a->outn_known[c] > 4 * HZ || !e->inuse || !e->client ||
			!IS_ALIVE(e) || !ACEAI_IsEnemy(self, e))	// alive: deaths are in the kill feed
			continue;
		float d = VectorDistance(self->s.origin, a->outn_pos[c]);
		if (d > 1500.f)
			continue;
		n++;
		if (a->outn_known[c] > *latest)
			*latest = a->outn_known[c];
		if (d < best)
		{
			best = d;
			VectorCopy(a->outn_pos[c], nearest);
			*who = e;
		}
	}
	return n;
}

// bot_outnumbered 6 (#296): v5 raised still time (2v4 21.5 -> 26.0%) because the per-tick filter zeroes the
// move. Once it has zeroed the move for 1.5 s the bot sidesteps across the line to the known spot instead,
// a side that stays hidden from that spot first (else, already hidden, a step back); and every hold (cut or
// stand) ends after 7 s, then the filter is off for 4 s so the bot plays on.
static qboolean BOTLIB_OutnumberedHiddenAt(edict_t* self, const vec3_t spot, const vec3_t at)
{
	vec3_t from, eye;
	VectorCopy(spot, from);
	from[2] += 22.f;
	VectorCopy(at, eye);
	eye[2] += self->viewheight;
	trace_t tr = gi.trace(from, NULL, NULL, eye, self, MASK_OPAQUE);
	return tr.fraction < 1.f;
}

static void BOTLIB_OutnumberedSidestep(edict_t* self, vec3_t near, vec3_t to, qboolean stand, int theirs)
{
	bot_aim_state_t* a = &self->bot.aim;
	bot_input_t* bi = &self->bot.bi;
	if (!a->outn_hold_start || level.framenum - a->outn_noadv > 2 * HZ)
		a->outn_hold_start = level.framenum;
	else if (level.framenum - a->outn_hold_start > 7 * HZ)
	{
		if (bot_debug->value)
			gi.dprintf("%s OUTNUMBERED hold cap (%.1f s), playing on\n", self->client->pers.netname,
				(level.framenum - a->outn_hold_start) * FRAMETIME);
		a->outn_free_until = level.framenum + 4 * HZ;
		a->outn_hold_start = a->outn_stand_start = a->outn_zero_start = 0;
		return;
	}
	if (bi->speed > 0 && !stand)
		return;	// the filter left a move: no zeroing to undo
	if (!a->outn_zero_start || level.framenum - a->outn_zero_last > HZ / 2)
		a->outn_zero_start = level.framenum;
	a->outn_zero_last = level.framenum;
	if (level.framenum - a->outn_zero_start < 3 * HZ / 2)
		return;
	if (level.framenum >= a->outn_side_until)
	{
		vec3_t opts[3], at;
		float best = 0;
		int pick = -1;
		qboolean here = BOTLIB_OutnumberedHiddenAt(self, near, self->s.origin);
		VectorSet(opts[0], -to[1], to[0], 0);
		VectorSet(opts[1], to[1], -to[0], 0);
		VectorSet(opts[2], -to[0], -to[1], 0);
		if (DotProduct(opts[1], a->outn_side_dir) > 0.5f)	// keep the last side first: no dithering
		{
			VectorCopy(opts[1], at);
			VectorCopy(opts[0], opts[1]);
			VectorCopy(at, opts[0]);
		}
		for (int i = 0; i < 3; i++)
		{
			VectorMA(self->s.origin, 96.f, opts[i], at);
			qboolean hid = BOTLIB_OutnumberedHiddenAt(self, near, at);
			float sc = hid ? 3.f : (i < 2 && !here) ? 2.f : 0.f;	// exposed: any lateral step beats standing
			if (sc <= best || !BOTLIB_PredictStrafeSafe(self, opts[i], 0.3f))
				continue;
			best = sc;
			pick = i;
		}
		a->outn_side_until = level.framenum + HZ;
		if (pick < 0)
		{
			VectorClear(a->outn_side_dir);
			return;
		}
		VectorCopy(opts[pick], a->outn_side_dir);
		if (bot_debug->value)
			gi.dprintf("%s OUTNUMBERED sidestep (%s, %s, known %.0f u away, %d alive vs us)\n", self->client->pers.netname,
				pick == 2 ? "back" : "side", best >= 3.f ? "hidden" : "exposed", VectorDistance(self->s.origin, near), theirs);
	}
	if (VectorLength(a->outn_side_dir) < 0.5f)
		return;
	VectorCopy(a->outn_side_dir, bi->dir);
	bi->speed = SPEED_RUN;
}

// bot_outnumbered 8 (#296): in v7 the small side, outnumbered and unseen, was still 27-32% of the time (23% off),
// all from the filter zeroing a move that pointed at the known enemy. 8 keeps the walk: a move with a sideways part
// keeps its speed after the closing part is cut, and a move that was all closing turns at once into a step across
// the line to the known spot (a side hidden from it first, kept 1 s so it does not dither), else a step back.
static void BOTLIB_OutnumberedKeepSpeed(bot_input_t* bi)
{
	float l = sqrtf(bi->dir[0] * bi->dir[0] + bi->dir[1] * bi->dir[1]);
	if (l > 0.01f)
	{
		bi->dir[0] /= l;
		bi->dir[1] /= l;
	}
}

static qboolean BOTLIB_OutnumberedLateral(edict_t* self, vec3_t near, vec3_t to)
{
	bot_aim_state_t* a = &self->bot.aim;
	bot_input_t* bi = &self->bot.bi;
	float speed = bi->speed > 0 ? bi->speed : SPEED_RUN;
	if (level.framenum >= a->outn_side_until || VectorLength(a->outn_side_dir) < 0.5f ||
		a->outn_side_dir[0] * to[0] + a->outn_side_dir[1] * to[1] > 0.1f)
	{
		vec3_t opts[3], at;
		float best = 0;
		int pick = -1;
		VectorSet(opts[0], -to[1], to[0], 0);
		VectorSet(opts[1], to[1], -to[0], 0);
		VectorSet(opts[2], -to[0], -to[1], 0);
		if (DotProduct(opts[1], a->outn_side_dir) > 0.5f)	// keep the last side first: no dithering
		{
			VectorCopy(opts[1], at);
			VectorCopy(opts[0], opts[1]);
			VectorCopy(at, opts[0]);
		}
		for (int i = 0; i < 3; i++)
		{
			VectorMA(self->s.origin, 96.f, opts[i], at);
			float sc = (BOTLIB_OutnumberedHiddenAt(self, near, at) ? 3.f : 0.f) + (i < 2 ? 2.f : 1.f) - i * 0.1f;
			if (sc <= best || !BOTLIB_PredictStrafeSafe(self, opts[i], 0.3f))
				continue;
			best = sc;
			pick = i;
		}
		a->outn_side_until = level.framenum + HZ;
		if (pick < 0)
		{
			VectorClear(a->outn_side_dir);
			return false;
		}
		VectorCopy(opts[pick], a->outn_side_dir);
		if (bot_debug->value)
			gi.dprintf("%s OUTNUMBERED lateral (%s, %s, known %.0f u away)\n", self->client->pers.netname,
				pick == 2 ? "back" : "side", best >= 3.f ? "hidden" : "exposed", VectorDistance(self->s.origin, near));
	}
	VectorCopy(a->outn_side_dir, bi->dir);
	bi->speed = speed;
	return true;
}

// bot_outnumbered 7 (#296): in v6 the small side's still time rose 19.0 -> 31.4% (1v3) and 26.9 -> 38.5% (2v4); ~10 points
// of that was the cover path (hold on arrival ~94% still, the walk there ~31% still), ~3 the hidden stand and zeroed moves.
// 7 = 6 without any cover walk (no hit/many/fresh trigger, no exposed-spot cover) and without the hidden stand: only the
// no-closing filter, the mate pull, the sidestep and the 7 s hold cap with 4 s free.
// bot_outnumbered 2 (#296): the first try's walk to cover (up to 384u) was where 13 of 45 lone deaths came, and
// 34 of 56 lone deaths came after closing 100u+ on the nearest enemy. While the other team has 2+ alive and
// more than ours, the bot keeps any strafe but drops the part of its move that closes on the nearest enemy
// it knows of, so it holds its angle and lets them come; it still turns, aims and shoots as usual. Runs after
// both movement paths (rules and intent/model), before the safety layers.
void BOTLIB_OutnumberedNoAdvance(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	int v = (int)bot_outnumbered->value;
	if ((v < 2 || v > 8 || v == 3) || !IS_ALIVE(self) || (teamplay->value && lights_camera_action > 0))
		return;
	BOTLIB_OutnumberedMemory(self);
	if (OnLadder(self) || !self->groundentity || self->waterlevel > 1 || a->sense_cover_reason)
		return;
	int theirs = 0, latest = 0;
	edict_t* who = NULL;
	vec3_t near, to, fwd;
	if (!BOTLIB_Outnumbered(self, &theirs) || theirs < 2 || !BOTLIB_OutnumberedKnown(self, near, &who, &latest))
	{
		a->outn_stand_start = a->outn_hold_start = 0;
		return;
	}
	if (v >= 6 && level.framenum < a->outn_free_until)
		return;
	VectorSubtract(near, self->s.origin, to);
	to[2] = 0;
	if (VectorNormalize(to) < 64.f)
		return;
	bot_input_t* bi = &self->bot.bi;
	const qboolean steady = v == 8 && (BOTLIB_SteadyBits(self) & 1) && bi->speed > 0;
	const float steady_speed = bi->speed;
	vec3_t left = { bi->dir[0], bi->dir[1], 0 };	// bot_steady 1: the move less the cuts, at its own size
	qboolean cut = false, stand = v == 4 && !self->bot.see_enemies;
	// bot_outnumbered 5: v4's standing bot died fast on open ground, and standing pushed still time up. Stand only
	// where the last known enemy spot cannot see us, for at most 7 s (then only again on newer news of them);
	// exposed to that spot, take v2's short cover from it instead.
	if ((v == 5 || v == 6) && !self->bot.see_enemies)
	{
		vec3_t from, eye;
		VectorCopy(near, from);
		from[2] += 22.f;
		VectorCopy(self->s.origin, eye);
		eye[2] += self->viewheight;
		trace_t tr = gi.trace(from, NULL, NULL, eye, self, MASK_OPAQUE);
		if (tr.fraction < 1.f && latest > a->outn_stand_block)
		{
			if (!a->outn_stand_start)
				a->outn_stand_start = level.framenum;
			else if (level.framenum - a->outn_stand_start > 7 * HZ)
			{
				if (bot_debug->value)
					gi.dprintf("%s OUTNUMBERED stand cap (%.1f s), moving on\n", self->client->pers.netname,
						(level.framenum - a->outn_stand_start) * FRAMETIME);
				a->outn_stand_block = level.framenum;
				a->outn_stand_start = 0;
			}
			stand = a->outn_stand_start != 0;
		}
		else if (tr.fraction == 1.f && who && level.framenum >= a->sense_retry)
		{
			a->sense_retry = level.framenum + HZ;
			int cn = BOTLIB_AIM_FindCoverFrom(self, who, near, from, 150.f);
			if (BOTLIB_FightSenseCoverAt(self, who, FS_OUTNUM, cn))
			{
				a->outn_stand_start = 0;
				if (bot_debug->value)
					gi.dprintf("%s OUTNUMBERED cover (exposed to known spot %.0f u away)\n", self->client->pers.netname,
						VectorDistance(self->s.origin, near));
				return;
			}
		}
	}
	if (!stand)
		a->outn_stand_start = 0;
	// bot_outnumbered 5, 2v4: with a live mate 300-700u away, drop the part of the move that takes it further
	// from the mate, so the pair holds together and trades instead of splitting
	if ((v == 5 || v >= 6) && bi->speed > 0)
	{
		edict_t* mate = NULL;
		float md = 700.f;
		for (int p = 0; p < num_players; p++)
		{
			edict_t* m = players[p];
			if (!m || m == self || !m->inuse || !m->client || m->client->resp.team != self->client->resp.team || !IS_ALIVE(m))
				continue;
			float dd = VectorDistance(self->s.origin, m->s.origin);
			if (dd < md) { md = dd; mate = m; }
		}
		if (mate && md > 300.f)
		{
			vec3_t tm;
			VectorSubtract(mate->s.origin, self->s.origin, tm);
			tm[2] = 0;
			VectorNormalize(tm);
			float away = -(bi->dir[0] * tm[0] + bi->dir[1] * tm[1]);
			if (away > 0.1f)
			{
				left[0] += away * tm[0];
				left[1] += away * tm[1];
				bi->dir[0] += away * tm[0];
				bi->dir[1] += away * tm[1];
				if (bi->dir[0] * bi->dir[0] + bi->dir[1] * bi->dir[1] < 0.09f)
				{
					if (v != 8 || !BOTLIB_OutnumberedLateral(self, near, to))
					{
						bi->speed = 0;
						VectorClear(bi->dir);
					}
				}
				else if (v == 8)
					BOTLIB_OutnumberedKeepSpeed(bi);
				cut = true;
			}
		}
	}
	if (stand)
	{
		if (bi->speed > 0 || (bi->actionflags & (ACTION_MOVEFORWARD | ACTION_MOVEBACK | ACTION_MOVELEFT | ACTION_MOVERIGHT | ACTION_JUMP | ACTION_BOXJUMP)))
			cut = true;
		bi->speed = 0;
		VectorClear(bi->dir);
		bi->actionflags &= ~(ACTION_MOVEFORWARD | ACTION_MOVEBACK | ACTION_MOVELEFT | ACTION_MOVERIGHT | ACTION_JUMP | ACTION_BOXJUMP);
		vec3_t eye;
		VectorCopy(self->s.origin, eye);
		eye[2] += self->viewheight;
		VectorSubtract(near, eye, bi->look_at);
		bi->look_at[2] += 22.f;
	}
	float d = bi->dir[0] * to[0] + bi->dir[1] * to[1];
	if (bi->speed > 0 && d > 0.1f)
	{
		bi->dir[0] -= d * to[0];
		bi->dir[1] -= d * to[1];
		if (bi->dir[0] * bi->dir[0] + bi->dir[1] * bi->dir[1] < 0.09f)
		{
			if (v != 8 || !BOTLIB_OutnumberedLateral(self, near, to))
			{
				bi->speed = 0;
				VectorClear(bi->dir);
			}
		}
		else if (v == 8)
			BOTLIB_OutnumberedKeepSpeed(bi);
		cut = true;
	}
	AngleVectors(self->s.angles, fwd, NULL, NULL);
	if (fwd[0] * to[0] + fwd[1] * to[1] > 0.3f && (bi->actionflags & (ACTION_MOVEFORWARD | ACTION_JUMP | ACTION_BOXJUMP)))
	{
		bi->actionflags &= ~(ACTION_MOVEFORWARD | ACTION_JUMP | ACTION_BOXJUMP);
		if (v == 8 && bi->speed <= 0 && !(bi->actionflags & (ACTION_MOVEBACK | ACTION_MOVELEFT | ACTION_MOVERIGHT)))
			BOTLIB_OutnumberedLateral(self, near, to);
		cut = true;
	}
	if (steady && cut && !stand)
	{
		const float el = left[0] * to[0] + left[1] * to[1];
		if (el > 0.1f)
		{
			left[0] -= el * to[0];
			left[1] -= el * to[1];
		}
		const qboolean hidden = BOTLIB_OutnumberedHiddenAt(self, near, self->s.origin);
		if (!BOTLIB_SteadyOutn(self, left, steady_speed, to, NULL, hidden))
		{
			vec3_t side = { 0, 0, 0 };
			if (!BOTLIB_PredictStrafeSafe(self, a->outn_side_dir, 0.3f))
				a->outn_side_until = 0;		// a kept side that is no longer safe is picked anew
			if (BOTLIB_OutnumberedLateral(self, near, to))
				VectorCopy(bi->dir, side);
			BOTLIB_SteadyOutn(self, left, steady_speed, to, side, hidden);
		}
	}
	if (v >= 6 && cut)
		BOTLIB_OutnumberedSidestep(self, near, to, stand, theirs);
	if (cut && bi->speed > 0)
		BOTLIB_MvhOutnSteady(self, bi->dir, to);	// bot_mvh 64: the renormalized residual keeps its side
	if (cut)
	{
		if (bot_debug->value && level.framenum - a->outn_noadv > 2 * HZ)
			gi.dprintf("%s OUTNUMBERED hold (known %.0f u away, %d alive vs us%s)\n", self->client->pers.netname,
				VectorDistance(self->s.origin, near), theirs, stand ? ", stand" : "");
		a->outn_noadv = level.framenum;
	}
}

static void BOTLIB_FightSenseOutnumbered(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	edict_t* enemy = self->enemy;
	qboolean hit = a->outn_health > 0 && self->health < a->outn_health;
	edict_t* last = a->outn_enemy;
	a->outn_health = self->health;
	a->outn_enemy = self->bot.see_enemies ? enemy : NULL;
	if (!bot_outnumbered->value || (int)bot_outnumbered->value == 4 || (int)bot_outnumbered->value >= 7 || a->sense_cover_reason || !self->bot.see_enemies || !enemy || !enemy->client ||
		self->client->weapon == FindItemByNum(SNIPER_NUM) || level.framenum < a->sense_retry || !BOTLIB_Outnumbered(self, NULL))
		return;
	int seen = 0;
	for (int i = 0; i < self->bot.enemies_num; i++)
		if (self->bot.enemies_weight[i] >= 100)
			seen++;
	qboolean fresh = enemy != last && self->bot.enemy_dist > 500.f;
	if (!hit && seen < 2 && !fresh)
		return;
	a->sense_retry = level.framenum + HZ;
	if (BOTLIB_FightSenseCover(self, enemy, FS_OUTNUM) && bot_debug->value)
		gi.dprintf("%s OUTNUMBERED cover (%s%s%s, dist %.0f, hp %d)\n", self->client->pers.netname,
			hit ? "hit " : "", seen >= 2 ? "many " : "", fresh ? "fresh" : "", self->bot.enemy_dist, self->health);
}

qboolean BOTLIB_FightSenseMove(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	int bits = (int)bot_fightsense->value;
	if ((!(bits & 3) && (!bot_outnumbered->value || (int)bot_outnumbered->value >= 7)) || !bot_aim->value || !IS_ALIVE(self) ||
		(teamplay->value && lights_camera_action > 0))
		return false;
	if (OnLadder(self) || !self->groundentity || self->waterlevel > 1)
		return false;
	if ((bits & 1) && !self->bot.see_enemies && level.framenum - a->last_seen_frame > 2 * HZ)
		a->sense_duel_start = a->sense_duel_fire = 0;
	BOTLIB_FightSenseDuel(self);
	BOTLIB_FightSenseOutnumbered(self);
	int reason = a->sense_cover_reason;
	if (reason == FS_OUTNUM && bot_outnumbered->value)
		bits |= FS_OUTNUM | 8;	// fire first: the cover move never stops it shooting
	if (reason && !(bits & reason))
	{
		BOTLIB_FightSenseEndCover(self);
		return false;
	}
	if (!reason)
	{
		if ((bits & 2) && a->sense_bandage_now && self->client->bleeding)
		{
			BOTLIB_FightSenseStop(self);
			return true;
		}
		return false;
	}
	if (FS_FIRSTFIRE(bits) && reason == 2 && self->bot.see_enemies)
	{
		BOTLIB_FightSenseEndCover(self);
		return false;
	}
	if (!FS_FIRSTFIRE(bits) && (reason == 2 || (self->enemy == a->sense_cover_enemy && self->bot.enemy_dist > 500.f)))
		self->bot.bi.actionflags &= ~ACTION_ATTACK;
	if ((bits & 2) && (self->client->bandaging || a->sense_bandage_now))
	{
		BOTLIB_FightSenseStop(self);
		return true;
	}
	if (a->sense_cover_node < 0 || a->sense_cover_node >= numnodes || !nodes[a->sense_cover_node].inuse)
	{
		if (reason == 2) a->sense_bandage_now = true;
		BOTLIB_FightSenseEndCover(self);
		return false;
	}
	// Engagement resets and sniper perch drivers must not turn this retreat into a peek.
	a->dodge_state = DODGE_COVER;
	a->cover_node = a->sense_cover_node;
	float dist = VectorDistance(self->s.origin, nodes[a->cover_node].origin);
	if (dist < 48.f && !BOTLIB_FightSenseExposed(self, a->sense_cover_enemy))
	{
		a->cover_arrived = true;
		if (!a->sense_cover_hold)
		{
			a->sense_cover_hold = level.framenum + (reason == FS_OUTNUM ? (int)((1.5f + 1.5f * random()) * HZ) : BOTLIB_FightSenseHold());
			if (reason == 1) a->sense_duel_until = a->sense_cover_hold;
		}
		if ((reason == 1 || reason == FS_OUTNUM) && level.framenum >= a->sense_cover_hold)
		{
			a->sense_duel_start = a->sense_duel_fire = 0;
			BOTLIB_FightSenseEndCover(self);
			return false;
		}
		BOTLIB_FightSenseStop(self);
		return true;
	}
	if (FS_FIRSTFIRE(bits))
	{
		if (dist < a->sense_cover_bestd - 16.f)
		{
			a->sense_cover_bestd = dist;
			a->sense_cover_moved = level.framenum;
		}
		if (dist < 48.f || level.framenum - a->sense_cover_moved > HZ || level.framenum >= a->sense_cover_deadline)
		{
			BOTLIB_FightSenseGiveUp(self, reason);	// at a node that doesn't hide us, no progress for 1 s, or out of time
			return false;
		}
	}
	if (level.framenum >= a->sense_cover_deadline)
	{
		if (reason == 2) a->sense_bandage_now = true;
		BOTLIB_FightSenseEndCover(self);
		return false;
	}
	if (self->bot.goal_node != a->cover_node || self->bot.state != BOT_MOVE_STATE_MOVE)
	{
		if (!BOTLIB_CanGotoNode(self, nodes[a->cover_node].nodenum, false))
		{
			if (FS_FIRSTFIRE(bits))
				BOTLIB_FightSenseGiveUp(self, reason);
			else
			{
				if (reason == 2) a->sense_bandage_now = true;
				BOTLIB_FightSenseEndCover(self);
			}
			return false;
		}
		self->bot.state = BOT_MOVE_STATE_MOVE;
		if (!FS_FIRSTFIRE(bits))
			BOTLIB_FightSenseStop(self);
	}
	return true;
}

static qboolean BOTLIB_FightSenseLadderType(int type)
{
	return type == NODE_LADDER || type == NODE_LADDER_UP || type == NODE_LADDER_DOWN;
}

qboolean BOTLIB_FightSenseLadder(edict_t* self)
{
	bot_t* b = &self->bot;
	bot_aim_state_t* a = &b->aim;
	if (!((int)bot_fightsense->value & 4) || !IS_ALIVE(self))
		return false;
	qboolean on = OnLadder(self);
	if (on) a->sense_ladder_active = true;
	else if (self->groundentity) a->sense_ladder_active = false;
	const qboolean first = FS_FIRSTFIRE((int)bot_fightsense->value);
	qboolean fight = b->see_enemies || (!first && a->sense_hit_frame && level.framenum - a->sense_hit_frame <= (int)(1.5f * HZ));
	qboolean ladder = false;
	int cur = b->current_node, next = b->next_node;
	if (cur >= 0 && cur < numnodes && next >= 0 && next < numnodes)
	{
		ladder = BOTLIB_FightSenseLadderType(nodes[next].type) || BOTLIB_FightSenseLadderType(nodes[cur].type);
		for (int i = 0; i < nodes[cur].num_links && !ladder; i++)
			if (nodes[cur].links[i].targetNode == next)
				ladder = BOTLIB_FightSenseLadderType(nodes[cur].links[i].targetNodeType);
		ladder = ladder && (VectorDistance(self->s.origin, nodes[next].origin) <= 128.f ||
			(BOTLIB_FightSenseLadderType(nodes[cur].type) && VectorDistance(self->s.origin, nodes[cur].origin) <= 96.f));
	}
	if (!fight || !ladder || a->sense_ladder_active || !self->groundentity)
	{
		a->sense_ladder_deferred = false;
		a->sense_ladder_start = 0;
		return false;
	}
	if (first)
	{
		if (a->sense_ladder_start < 0)
			return false;	// waited 2 s on this approach already: climb
		if (!a->sense_ladder_start)
			a->sense_ladder_start = level.framenum;
		else if (level.framenum - a->sense_ladder_start >= 2 * HZ)
		{
			a->sense_ladder_start = -1;
			a->sense_ladder_deferred = false;
			return false;
		}
	}
	if (!a->sense_ladder_deferred) sense_ladders++;
	a->sense_ladder_deferred = true;
	if (first)
	{
		// no HOLDPOS: combat movement may still strafe
		self->bot.bi.speed = 0;
		VectorClear(self->bot.bi.dir);
		self->bot.bi.actionflags &= ~(ACTION_JUMP | ACTION_BOXJUMP | ACTION_MOVEUP | ACTION_MOVEDOWN |
			ACTION_MOVEFORWARD | ACTION_MOVEBACK | ACTION_MOVELEFT | ACTION_MOVERIGHT);
	}
	else
		BOTLIB_FightSenseStop(self);
	return true;
}

// Telemetry: which fightsense state drives this bot now
const char* BOTLIB_FightSenseName(edict_t* self)
{
	const bot_aim_state_t* a = &self->bot.aim;
	if (!(int)bot_fightsense->value && a->sense_cover_reason != FS_OUTNUM)
		return "none";
	if (a->sense_ladder_deferred)
		return "ladder-wait";
	if (a->sense_bandage_now)
		return "bandage-now";
	if (a->sense_cover_reason == 2)
		return a->cover_arrived ? "bandage-hold" : "bandage-move";
	if (a->sense_cover_reason == 1)
		return a->cover_arrived ? "duel-hold" : "duel-move";
	if (a->sense_cover_reason == FS_OUTNUM)
		return a->cover_arrived ? "outnum-hold" : "outnum-move";
	return "none";
}

// Damage we landed on the current enemy, from his health dropping while in view
static void BOTLIB_AIM_EnemyHealth(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	edict_t* e = a->percept_enemy;

	if (!e || !e->inuse)
		return;
	if (a->en_ref != e)
	{
		a->en_ref = e;
		a->en_dmg = 0;
		a->en_last_hp = e->health;
		a->en_noise = 12.f * BOTLIB_AIM_Gaussian();
		a->fd_until = 0;
		a->fd_eval = 0;
		return;
	}
	if (!self->bot.see_enemies)
		return;
	if (e->health < a->en_last_hp)
	{
		a->en_dmg += a->en_last_hp - e->health;
		a->en_hit_frame = level.framenum;
	}
	a->en_last_hp = e->health;
}

// Utilities in [0,1]-ish: what each choice is worth given how the fight stands and,
// for falling back, whether the escape can work (human demos: a retreat under 350u
// survives less often than holding; legged or bandaging players mostly die)
static void BOTLIB_AIM_Decide(edict_t* self, float since_hit)
{
	bot_aim_state_t* a = &self->bot.aim;
	edict_t* en = self->enemy;
	int now = level.framenum;

	if (!en || !en->client || !en->inuse)
		return;
	qboolean big = (a->fd_big_frame && now >= a->fd_big_frame);
	if (now < a->fd_eval && !big)
		return;
	a->fd_eval = now + (int)((0.2f + 0.2f * random()) * HZ);
	if (now < a->fd_until && !big)
		return;
	if (big)
		a->fd_big_frame = 0;

	float dist = self->bot.enemy_dist;
	float eff = self->health + (INV_AMMO(self, KEV_NUM) > 0 ? 25.f : 0.f);
	float ehp = 100.f - a->en_dmg + a->en_noise;
	ehp = ehp < 5.f ? 5.f : ehp > 100.f ? 100.f : ehp;
	qboolean e_reload = (en->client->weaponstate == WEAPON_RELOADING);
	qboolean legged = self->client->leg_damage != 0;
	qboolean bleeding = self->client->bleeding > 0;
	float clip = BOTLIB_AIM_ClipFrac(self);
	int allies = self->bot.allies_num, enemies = self->bot.enemies_num > 0 ? self->bot.enemies_num : 1;

	float adv = (eff - ehp) / 50.f;
	if (e_reload) adv += 0.25f;
	if (self->client->weaponstate == WEAPON_RELOADING) adv -= 0.25f;
	if (clip < 0.2f) adv -= 0.2f;
	adv += 0.15f * fmaxf(-1.f, fminf(1.f, (float)(allies - enemies + 1)));
	if (legged) adv -= 0.35f;
	if (bleeding) adv -= 0.15f;
	if (en->client->leg_damage) adv += 0.3f;
	adv += (a->fd_aggr - 1.f) * 0.8f;
	float W = 1.f / (1.f + expf(-2.2f * adv));

	float esc = 0.85f;
	int cn = INVALID;
	if (W < 0.6f)
	{
		cn = BOTLIB_AIM_FindCover(self, en, 256.f);
		if (cn == INVALID || !BOTLIB_CanGotoNode(self, nodes[cn].nodenum, false))
		{
			cn = INVALID;
			esc -= 0.4f;
		}
		else
			esc -= fminf(1.f, VectorDistance(self->s.origin, nodes[cn].origin) / 256.f) * 0.25f;
	}
	if (legged) esc -= 0.5f;
	if (bleeding) esc -= 0.15f;
	if (dist < 250.f) esc -= 0.4f;
	else if (dist < 400.f) esc -= 0.2f;
	else if (dist > 800.f) esc += 0.1f;
	if (allies > 0) esc += 0.1f;
	esc = fmaxf(0.05f, fminf(0.95f, esc));

	float u[FD_NUM];
	u[FD_HOLD] = W + (1.f - W) * 0.2f;
	u[FD_PUSH] = W + 0.08f + (ehp < 45.f ? 0.08f : 0.f) + (e_reload ? 0.1f : 0.f) - (enemies > allies + 1 ? 0.1f : 0.f) - (dist > 700.f ? 0.2f : 0.f);
	u[FD_FINISH] = (ehp < 30.f || (e_reload && W > 0.5f)) ? u[FD_PUSH] + 0.15f : -1.f;
	u[FD_FALLBACK] = (cn != INVALID || dist > 500.f) ? esc * 0.65f + (1.f - esc) * W * 0.5f - 0.05f : -1.f;
	if (dist > 900.f) u[FD_PUSH] = -1.f;
	int best = FD_HOLD;
	float bv = -9.f;
	for (int i = 0; i < FD_NUM; i++)
	{
		float v = u[i] + (u[i] > -0.5f ? 0.07f * BOTLIB_AIM_Gaussian() : 0.f);
		if (v > bv) { bv = v; best = i; }
	}

	int hb = BOTLIB_AIM_HpBand(self->health);
	cs_eval[hb]++;
	if (best == a->fd_action)
	{
		a->fd_until = now + (int)((0.5f + 0.5f * random()) * a->fd_pat * HZ);
		return;
	}
	cs_dec++;
	if (now - a->fd_change_frame < (int)(0.5f * HZ))
		cs_flip++;
	if (best == FD_FALLBACK) cs_fb[hb]++;
	if (bot_debug->value)
		gi.dprintf("%s fight: %s -> %s (hp %d, enemy hp~%.0f, clip %.0f%%, dist %.0f, W %.2f esc %.2f%s%s)\n", self->client->pers.netname,
			fd_names[a->fd_action], fd_names[best], self->health, ehp, clip * 100.f, dist, W, esc, legged ? " legged" : "", bleeding ? " bleeding" : "");
	a->fd_action = best;
	a->fd_change_frame = now;
	a->fd_until = now + (int)((1.2f + 1.6f * random()) * a->fd_pat * HZ);
	if (best == FD_FALLBACK && cn != INVALID)
		BOTLIB_AIM_StartCover(self, cn, since_hit);
}

// Perched sniper in a fight. The scoped SSG has no spread, so it keeps moving
// while it aims and shoots (short shifts, a pause now and then), and it steps
// forward to a real line when its shot goes into the floor or a ledge.
// The hold driver in botlib_hunt.c moves along sn_peek_dir while sn_peek_until runs.
static void BOTLIB_AIM_SniperFight(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;
	int now = level.framenum;
	qboolean still = (self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1] < 1600.f);
	sn_fight_frames++;
	sn_fight_still += still;
	if (self->client->weaponstate == WEAPON_FIRING || (self->client->buttons & BUTTON_ATTACK))
	{
		sn_fight_shoot++;
		sn_fight_shoot_still += still;
	}
	vec3_t eyes, ang = { 0, self->s.angles[YAW], 0 }, right, dir, end;

	VectorCopy(self->s.origin, eyes);
	eyes[2] += self->viewheight;
	qboolean blocked = false;
	if (a->last_target_valid && self->enemy)
	{
		trace_t tr = gi.trace(eyes, NULL, NULL, a->last_target, self, MASK_SHOT);
		blocked = (tr.fraction < 1.0f && tr.ent != self->enemy && !(tr.ent && tr.ent->client));
	}
	if (blocked)
		a->sn_blocked++;
	else
		a->sn_blocked = a->sn_peeks = 0;
	if (now < a->sn_peek_until || !self->groundentity)
		return;

	if (blocked && a->sn_blocked > (int)(0.5f * HZ) && a->sn_peeks < 3)
	{
		VectorSubtract(self->enemy->s.origin, self->s.origin, dir);
		dir[2] = 0;
		VectorNormalize(dir);
		VectorMA(self->s.origin, 56.f, dir, end);
		trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
		if (tr.fraction >= 1.0f && BOTLIB_MoveSafe(self, dir, 0.5f))
		{
			VectorCopy(dir, a->sn_peek_dir);
			a->sn_peek_until = now + (int)(0.45f * HZ);
			a->sn_blocked = 0;
			a->sn_peeks++;
			if (bot_debug->value)
				gi.dprintf("%s sniper shot blocked, steps forward to peek (%d)\n", self->client->pers.netname, a->sn_peeks);
			return;
		}
	}
	if (now < a->sn_mv_next)
		return;
	if (random() > 0.8f)
	{
		a->sn_mv_next = now + (int)((0.5f + 1.0f * random()) * HZ);
		return;
	}
	AngleVectors(ang, NULL, right, NULL);
	float side = a->sn_side ? -a->sn_side : (random() < 0.5f ? 1.f : -1.f);
	if (a->sn_perch != INVALID && a->sn_perch < numnodes)
	{
		vec3_t home;
		VectorSubtract(nodes[a->sn_perch].origin, self->s.origin, home);
		home[2] = 0;
		if (VectorLength(home) > 110.f && DotProduct(home, right) * side < 0)
			side = -side;
	}
	for (int k = 0; k < 2; k++, side = -side)
	{
		VectorScale(right, side, dir);
		VectorMA(self->s.origin, 120.f, dir, end);
		trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
		float len = fminf(120.f * tr.fraction - 8.f, 50.f + 60.f * random());
		if (len < 40.f || !BOTLIB_MoveSafe(self, dir, 0.5f))
			continue;
		VectorCopy(dir, a->sn_peek_dir);
		a->sn_peek_side = a->sn_side = (int)side;
		a->sn_peek_until = now + (int)(len / 130.f * HZ);
		a->sn_mv_next = a->sn_peek_until + (int)(0.3f * random() * HZ);
		return;
	}
	a->sn_mv_next = now + HZ / 3;
}

void BOTLIB_AIM_CombatBook(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;

	BOTLIB_AIM_IdleDiag(self);
	BOTLIB_AIM_CornerIdleDiag(self);
	BOTLIB_AIM_FightTick(self);
	BOTLIB_AIM_EnemyHealth(self);

	// Calibration trackers (hit reaction, push while engaged) and reload-under-fire count
	{
		edict_t* pe = a->percept_enemy;
		qboolean pe_ok = (pe && pe->inuse && pe->health > 0 && a->engaged && self->bot.see_enemies);
		if (self->health > 0 && self->health < a->hr_health - 7 && pe_ok && !a->tr_hit.state && self->bot.enemy_dist < 1200.f)
		{
			int db = self->bot.enemy_dist < 350.f ? 0 : self->bot.enemy_dist < 800.f ? 1 : 2;
			BOTLIB_AIM_TrackStart(&a->tr_hit, self, pe, BOTLIB_AIM_HpBand(self->health) * 3 + db);
		}
		a->hr_health = self->health;
		BOTLIB_AIM_TrackUpdate(&a->tr_hit, self, cs_hit);
		if (pe_ok && !a->tr_push.state && level.framenum % 5 == 0 && self->bot.enemy_dist >= 150.f && self->bot.enemy_dist <= 900.f &&
			(self->client->weapon == FindItemByNum(M4_NUM) || self->client->weapon == FindItemByNum(MP5_NUM)) &&
			((level.framenum - a->last_hit_frame) < 3 * HZ || (level.framenum - a->en_hit_frame) < 3 * HZ))
		{
			int eb = pe->health <= 40 ? 0 : pe->health <= 70 ? 1 : 2;
			BOTLIB_AIM_TrackStart(&a->tr_push, self, pe, eb * 2 + (self->health <= 40));
		}
		BOTLIB_AIM_TrackUpdate(&a->tr_push, self, cs_push);
		int ws = self->client->weaponstate;
		if (ws == WEAPON_RELOADING && a->prev_wstate != WEAPON_RELOADING && pe_ok && self->bot.enemy_dist < 700.f &&
			(level.framenum - a->last_seen_frame) < HZ)
			cs_reload_fire++;
		if (ws == WEAPON_END_MAG && a->prev_wstate != WEAPON_END_MAG && !a->fd_big_frame)
			a->fd_big_frame = level.framenum + (int)((0.15f + 0.2f * random()) * HZ);
		a->prev_wstate = ws;
	}
}

// bot_intent: carry out the dodge the director picked. A blocked strafe tries the other side.
qboolean BOTLIB_AIM_DodgeExec(edict_t* self, int dodge, float speed)
{
	bot_aim_state_t* a = &self->bot.aim;
	vec3_t fwd, right, dir;
	vec3_t yaw_only = { 0, self->s.angles[YAW], 0 };
	AngleVectors(yaw_only, fwd, right, NULL);
	dodge = BOTLIB_SteadyDodge(self, dodge);	// bot_steady 2
	if ((dodge == INTENT_DODGE_LEFT || dodge == INTENT_DODGE_RIGHT) && BOTLIB_HandLegShut(self, 0))
		return false;	// bot_hand 8: no room to either side
	switch (dodge)
	{
	case INTENT_DODGE_LEFT: VectorNegate(right, dir); a->dodge_state = DODGE_STRAFE_L; break;
	case INTENT_DODGE_RIGHT: VectorCopy(right, dir); a->dodge_state = DODGE_STRAFE_R; break;
	case INTENT_DODGE_BACK: VectorNegate(fwd, dir); a->dodge_state = DODGE_BACK; break;
	case INTENT_DODGE_FORWARD: VectorCopy(fwd, dir); a->dodge_state = DODGE_FORWARD; break;
	default: return false;
	}
	BOTLIB_MvhLegDir(self, dodge == INTENT_DODGE_LEFT || dodge == INTENT_DODGE_RIGHT, dir);	// bot_mvh 2: the leg holds its world direction
	if (BOTLIB_SteadyFlipped(self))
	{
		vec3_t other;
		VectorNegate(dir, other);
		if (BOTLIB_AIM_MoveClear(self, other))
		{
			VectorCopy(other, self->bot.bi.dir);
			self->bot.bi.speed = speed;
			a->dodge_state = a->dodge_state == DODGE_STRAFE_L ? DODGE_STRAFE_R : DODGE_STRAFE_L;
			return true;
		}
		BOTLIB_SteadyFlip(self, false);
	}
	if (!BOTLIB_AIM_MoveClear(self, dir))
	{
		if (dodge != INTENT_DODGE_LEFT && dodge != INTENT_DODGE_RIGHT)
		{
			BOTLIB_SteadyDodgeOff(self);
			return false;
		}
		VectorNegate(dir, dir);
		if (!BOTLIB_AIM_MoveClear(self, dir))
		{
			BOTLIB_SteadyDodgeOff(self);
			return false;
		}
		a->dodge_state = a->dodge_state == DODGE_STRAFE_L ? DODGE_STRAFE_R : DODGE_STRAFE_L;
		BOTLIB_MvhLegFlip(self, dir);
		if (BOTLIB_SteadyBits(self) & 2)
			BOTLIB_SteadyFlip(self, true);
	}
	if ((a->dodge_state == DODGE_STRAFE_L || a->dodge_state == DODGE_STRAFE_R) && BOTLIB_HandLegShut(self, a->dodge_state == DODGE_STRAFE_L ? 1 : 2))
	{
		BOTLIB_SteadyDodgeOff(self);
		return false;
	}
	VectorCopy(dir, self->bot.bi.dir);
	self->bot.bi.speed = speed;
	return true;
}

// The side the last dodge step went, after DodgeExec's own flip at a wall or an edge
int BOTLIB_AIM_DodgeSide(edict_t* self)
{
	const int d = self->bot.aim.dodge_state;
	return d == DODGE_STRAFE_L ? INTENT_DODGE_LEFT : d == DODGE_STRAFE_R ? INTENT_DODGE_RIGHT : INTENT_DODGE_NONE;
}

void BOTLIB_CombatMove(edict_t* self)
{
	bot_aim_state_t* a = &self->bot.aim;

	if (!bot_aim->value)
		return;
	BOTLIB_AIM_CombatBook(self);

	// Only while actively engaged, and only when normal ground movement applies
	if (!a->engaged || !self->enemy)
		return;
	float engage_window = (a->dodge_state == DODGE_COVER || a->dodge_state == DODGE_PEEK) ? 8.0f : 3.0f;
	if ((level.framenum - a->last_seen_frame) * FRAMETIME > engage_window)
	{
		a->dodge_state = DODGE_NONE;
		return;
	}
	// bot_ladderaim 1 aims and fires by a ladder but keeps the fight footwork off there: strafing on a ladder-top ledge walked bots off it (#233)
	if (self->bot.touching_ladder && ((int)bot_ladderaim->value < 2 || BOTLIB_AIM_LadderView(self)))
		return;
	if (self->waterlevel > 1)
	{
		a->dodge_state = DODGE_NONE; // get out of the water first (BOTLIB_WaterEscape)
		return;
	}
	// Airborne: finish the move the path started (keep heading for the landing
	// point); no re-planning or free moves until we touch down
	if (!self->groundentity)
		return;
	if (self->client->bandaging || self->client->bandage_stopped)
		return;
	if (teamplay->value && lights_camera_action > 0)
		return;

	qboolean sniper = (self->client->weapon == FindItemByNum(SNIPER_NUM));
	gitem_t *wpn = self->client->weapon;
	qboolean spray = (wpn == FindItemByNum(M4_NUM) || wpn == FindItemByNum(MP5_NUM) ||
	                  wpn == FindItemByNum(MK23_NUM) || wpn == FindItemByNum(DUAL_NUM));
	qboolean has_vest = INV_AMMO(self, KEV_NUM) > 0;

	// ---- damage / fire bookkeeping for the playbook
	int drop = a->last_health - self->health;
	qboolean took_damage = (self->health < a->last_health);
	a->last_health = self->health;
	if (took_damage) a->last_hit_frame = level.framenum;
	if ((drop >= 25 || (self->client->leg_damage && !a->fd_legged)) && !a->fd_big_frame)
		a->fd_big_frame = level.framenum + (int)((0.15f + 0.2f * random()) * HZ);
	a->fd_legged = self->client->leg_damage != 0;
	if ((self->client->buttons & BUTTON_ATTACK) || self->client->weaponstate == WEAPON_FIRING)
		a->last_fire_frame = level.framenum;

	// ---- Sniper on its perch lifecycle: a fight is a detour. No cover/peek/regain
	// re-pathing; at the perch stay put (crouched), on the way keep walking
	// unless the enemy is at a good range and not hurting us.
	if (BOTLIB_SniperLifecycle(self))
	{
		a->dodge_state = DODGE_NONE;
		if (a->sn_state == BOTLIB_SN_HOLD && self->bot.see_enemies && sniper && self->enemy)
			BOTLIB_AIM_SniperFight(self);
		if (a->sn_state != BOTLIB_SN_HOLD && self->bot.see_enemies && sniper && self->bot.enemy_dist > 600.f &&
			(level.framenum - a->last_hit_frame) * FRAMETIME > 2.0f && (level.framenum - a->sn_still_frame) * FRAMETIME < 1.2f)
		{
			self->bot.bi.speed = 0;
			VectorClear(self->bot.bi.dir);
		}
		return;
	}

	if (BOTLIB_UpRange(self))
		return;			// up high and not trading: path following takes us down

	// ---- COVER: let the path code carry us to the cover node, hold there,
	// then PEEK back out. Humans fight as hide-shoot-hide, not stand-and-trade.
	if (a->dodge_state == DODGE_COVER)
	{
		if (a->cover_node != INVALID && VectorDistance(self->s.origin, nodes[a->cover_node].origin) < 80.f)
		{
			// Arrived: hold (crouched if the weapon likes it) until the timer runs out
			if (!a->cover_arrived)
			{
				a->cover_arrived = true;
				if (bot_debug->value) gi.dprintf("%s in cover at node %d\n", self->client->pers.netname, a->cover_node);
				// hold from now, not from when we decided
				if (a->cover_until < level.framenum + (int)(1.0f * HZ))
					a->cover_until = level.framenum + (int)((0.6f + 0.6f * random()) * HZ);
			}
			self->bot.bi.speed = 0;
			VectorClear(self->bot.bi.dir);
			if (!sniper && self->health < 40 && random() < 0.5f)
				self->bot.bi.actionflags |= ACTION_CROUCH;
			if (level.framenum >= a->cover_until)
			{
				// Peek: go back to (near) where we broke contact
				a->dodge_state = DODGE_PEEK;
				a->fd_action = FD_HOLD;
				a->fd_until = level.framenum + (int)(1.5f * HZ);
				a->cover_until = level.framenum + (int)(4 * HZ);
				int pn = INVALID;
				float pd = 160.f;
				for (int i = 0; i < numnodes; i++)
				{
					if (!nodes[i].inuse || nodes[i].type == NODE_WATER) continue;
					float d = VectorDistance(a->peek_pos, nodes[i].origin);
					if (d < pd) { pd = d; pn = i; }
				}
				if (pn != INVALID && pn != a->cover_node && BOTLIB_CanGotoNode(self, nodes[pn].nodenum, false))
				{
					if (bot_debug->value) gi.dprintf("%s peeks back out (node %d)\n", self->client->pers.netname, pn);
				}
				else
				{
					if (bot_debug->value) gi.dprintf("%s peek failed (node %d)\n", self->client->pers.netname, pn);
					a->dodge_state = DODGE_NONE;
				}
			}
			return;
		}
		if (level.framenum >= a->cover_until + (int)(3 * HZ))
		{
			if (bot_debug->value)
				gi.dprintf("%s cover abandoned (never reached node %d, %.0fu away)\n", self->client->pers.netname,
					a->cover_node, a->cover_node != INVALID ? VectorDistance(self->s.origin, nodes[a->cover_node].origin) : -1.f);
			a->dodge_state = DODGE_NONE; // never got there; give up on this cover
		}
		else
			return; // en route: don't override the path direction
	}
	// ---- PRESS: a close enemy just broke line of sight and we're healthy --
	// don't let them reset; go to where they were.
	if (!sniper && !self->bot.see_enemies && a->dodge_state != DODGE_COVER && a->dodge_state != DODGE_PEEK &&
		a->percept_enemy && a->percept_enemy->inuse && a->percept_enemy->health > 0 &&
		self->health > 50 && self->client->weaponstate != WEAPON_RELOADING &&
		(level.framenum - a->last_seen_frame) * FRAMETIME < 2.0f &&
		level.framenum >= a->press_next_frame)
	{
		a->press_next_frame = level.framenum + (int)(1.5f * HZ);
		float d = VectorDistance(self->s.origin, a->percept_enemy->s.origin);
		if (d < 700.f)
		{
			int n = a->percept_enemy->bot.current_node;
			if (n != INVALID && n < numnodes && BOTLIB_CanGotoNode(self, nodes[n].nodenum, false))
			{
				if (bot_debug->value) gi.dprintf("%s presses on %s\n", self->client->pers.netname,
					a->percept_enemy->client ? a->percept_enemy->client->pers.netname : "?");
				return;
			}
		}
	}

	if (a->dodge_state == DODGE_PEEK || a->dodge_state == DODGE_REGAIN)
	{
		if (self->bot.see_enemies || level.framenum >= a->cover_until || self->bot.goal_node == INVALID)
			a->dodge_state = DODGE_NONE; // contact again (or arrived): back to the dodge machine
		else
			return; // en route
	}
	if (a->dodge_state == DODGE_APPROACH)
	{
		// Path following carries us toward the enemy; re-plan every 1.5 s while
		// they're far, hand back to the dodge machine once in range or lost
		if (!self->bot.see_enemies || self->bot.enemy_dist <= 900.f || level.framenum >= a->cover_until)
			a->dodge_state = DODGE_NONE;
		else
		{
			// occasional hop on open ground toward the target, never with a gun whose spread it ruins
			if (!spray && !sniper && self->groundentity && random() < 0.05f && BOTLIB_AIM_Skill01(self->bot.skill.movement) > 0.3f)
				self->bot.bi.actionflags |= ACTION_JUMP;
			return;
		}
	}

	// ---- REGAIN: we lost sight (or the target is behind cover although its
	// head shows) and we're not deliberately in cover -- don't stand behind
	// the wall waiting; move to a spot that can see them.
	qboolean covered = (a->target_covered_frames > (int)(0.6f * HZ));
	if ((!self->bot.see_enemies || covered) && a->dodge_state != DODGE_COVER && a->percept_enemy && a->percept_enemy->inuse &&
		(covered || (level.framenum - a->last_seen_frame) * FRAMETIME > 1.0f) && level.framenum >= a->regain_next_frame &&
		self->client->weaponstate != WEAPON_RELOADING)
	{
		a->regain_next_frame = level.framenum + (int)(1.0f * HZ);
		int sn = BOTLIB_AIM_FindSightline(self, a->percept_enemy, 384.f);
		if (sn != INVALID && sn != self->bot.current_node && BOTLIB_CanGotoNode(self, nodes[sn].nodenum, false))
		{
			a->dodge_state = DODGE_REGAIN;
			a->fs_regain++;
			a->cover_until = level.framenum + (int)(3 * HZ);
			if (bot_debug->value) gi.dprintf("%s moves to regain sight (node %d)\n", self->client->pers.netname, sn);
			return;
		}
		// Nothing nearby sees them: this engagement is over, go hunt
		a->engaged = false;
		a->percept_enemy = NULL;
		a->dodge_state = DODGE_NONE;
		return;
	}

	qboolean closer = (self->client->weapon == FindItemByNum(HC_NUM) ||
		self->client->weapon == FindItemByNum(M3_NUM) ||
		self->client->weapon == FindItemByNum(DUAL_NUM) ||
		self->client->weapon == FindItemByNum(KNIFE_NUM));

	if (!sniper)
	{
		BOTLIB_AIM_Decide(self, (level.framenum - a->last_hit_frame) * FRAMETIME);
		if (a->dodge_state == DODGE_COVER)
			return;
	}

	// Re-decide on a human cadence (0.3-1.0s), never repeating the last state
	if (level.framenum >= a->dodge_next_frame || a->dodge_state == DODGE_NONE)
	{
		// Break contact? Low health, just took hits, or (snipers) just fired a
		// shot -- reposition instead of trading in the open.
		float since_hit = (level.framenum - a->last_hit_frame) * FRAMETIME;
		float since_fire = (level.framenum - a->last_fire_frame) * FRAMETIME;
		// Snipers break line after a shot or a hit; everyone else decides in BOTLIB_AIM_Decide
		if (sniper && self->enemy)
		{
			float want_cover = 0.08f + ((since_fire < 1.5f) ? 0.3f : 0.f) + ((since_hit < 1.0f) ? 0.35f : 0.f) + ((a->rl_cover_want >= level.framenum) ? 0.6f : 0.f);
			if (random() < want_cover)
			{
				int cn = BOTLIB_AIM_FindCover(self, self->enemy, 256.f);
				if (cn != INVALID && BOTLIB_CanGotoNode(self, nodes[cn].nodenum, false))
				{
					BOTLIB_AIM_StartCover(self, cn, since_hit);
					return;
				}
			}
		}

		int pick;
		int tries = 8;
		qboolean push = (a->fd_action == FD_PUSH || a->fd_action == FD_FINISH), fall = (a->fd_action == FD_FALLBACK);
		float dist = self->bot.enemy_dist;
		do
		{
			float r = random();
			if (sniper)
			{
				if (dist < 350.f) pick = (r < 0.5f) ? DODGE_BACK : (r < 0.75f) ? DODGE_STRAFE_L : DODGE_STRAFE_R;
				else pick = (r < 0.2f) ? DODGE_HOLD : (r < 0.6f) ? DODGE_STRAFE_L : DODGE_STRAFE_R;
			}
			else if (spray)
			{
				// Close the distance along a path until in range, then COMMIT:
				// crouch with a vest and hold the trigger
				if (dist > 900.f)       pick = DODGE_APPROACH;
				else if (dist < 220.f && bot_aimrange->value >= 9.f)
					// mode 9: the forward rush here fed <150u shots (8.5% of M4 shots vs human 1.6%)
					pick = (r < 0.2f) ? DODGE_FORWARD : (r < 0.6f) ? DODGE_STRAFE_L : DODGE_STRAFE_R;
				else if (dist < 220.f)  pick = (r < 0.5f) ? DODGE_FORWARD : (r < 0.75f) ? DODGE_STRAFE_L : DODGE_STRAFE_R;
				else if (push)          pick = (r < 0.55f) ? DODGE_FORWARD : (r < 0.78f) ? DODGE_STRAFE_L : DODGE_STRAFE_R;
				else if (fall)          pick = (r < 0.55f) ? DODGE_BACK : (r < 0.78f) ? DODGE_STRAFE_L : DODGE_STRAFE_R;
				else                    pick = (r < 0.15f) ? DODGE_HOLD : (r < 0.57f) ? DODGE_STRAFE_L : DODGE_STRAFE_R;
			}
			else if (push && dist > 150)
				pick = (r < 0.5f) ? DODGE_FORWARD : (r < 0.75f) ? DODGE_STRAFE_L : DODGE_STRAFE_R;
			else if (fall)
				pick = (r < 0.5f) ? DODGE_BACK : (r < 0.75f) ? DODGE_STRAFE_L : DODGE_STRAFE_R;
			else if (closer && dist > 200)
				pick = (r < 0.5f) ? DODGE_FORWARD : (r < 0.75f) ? DODGE_STRAFE_L : DODGE_STRAFE_R;
			else if (r < 0.3f)
				pick = DODGE_STRAFE_L;
			else if (r < 0.6f)
				pick = DODGE_STRAFE_R;
			else if (r < 0.75f)
				pick = DODGE_BACK;
			else
				pick = DODGE_HOLD;
		} while (pick == a->dodge_prev_state && pick != DODGE_HOLD && pick != DODGE_FORWARD && --tries > 0);

		a->dodge_prev_state = a->dodge_state;
		a->dodge_state = pick;
		float cadence = (pick == DODGE_HOLD) ? (0.8f + 1.2f * random()) : (0.4f + 0.6f * random());
		if (spray && !sniper && (pick == DODGE_STRAFE_L || pick == DODGE_STRAFE_R))
			cadence = 0.3f + 0.35f * random(); // ADAD rhythm
		else if (pick == DODGE_FORWARD)
			cadence = 0.4f + 0.3f * random();
		else if (pick == DODGE_HOLD && !sniper)
			cadence = 0.4f + 0.4f * random();
		a->dodge_next_frame = level.framenum + (int)(cadence * HZ);

		if (pick == DODGE_APPROACH && teamplay->value && BOTLIB_RoundFrames() < 12 * HZ)
		{
			// Positioning phase: a far enemy is not a reason to abandon the lane.
			// Keep moving along the route (path code) and shoot if it's there.
			a->dodge_state = DODGE_NONE;
			return;
		}
		if (pick == DODGE_APPROACH)
		{
			// Path to the enemy's node (or a neighbour); if no path, fall back to
			// holding and shooting from here rather than walking into a wall
			int n = self->enemy ? self->enemy->bot.current_node : INVALID;
			if (n != INVALID && n < numnodes && BOTLIB_CanGotoNode(self, nodes[n].nodenum, rand() % 2))
			{
				a->cover_until = level.framenum + (int)(1.5f * HZ);
				return;
			}
			a->dodge_state = DODGE_HOLD;
			pick = DODGE_HOLD;
		}

	}

	if (sniper && self->bot.see_enemies)
		BOTLIB_SniperZoom(self);	// moving with the rifle is only accurate scoped
	// bot_difficulty: one crouch roll per burst at the level's rate instead of
	// crouching through every fight; the roll holds until the next burst
	qboolean diff_up = false;
	// with bot_aimrange >= 6 its own per-burst roll drives the spray crouch
	if (a->diff_crouch > 0 && !bot_nocrouch->value && !(spray && bot_aimrange->value >= 6.f))
	{
		qboolean firing = level.framenum - a->last_fire_frame <= HZ / 5;
		if (firing && !a->nc_firing)
			a->nc_crouch = random() < a->diff_crouch;
		a->nc_firing = firing;
		diff_up = !a->nc_crouch;
	}
	// bot_aimrange 6 (#234): at 220-600u bots crouched for 84% of M4 shots
	// (spread x0.65) and out-hit humans (40 vs 28%); humans crouch for about
	// half their close bursts and otherwise strafe slowly (spread x2). So there
	// one crouch roll per burst at the human rate, and walk-speed strafing
	// while firing upright.
	qboolean close6 = spray && bot_aimrange->value >= 6.f && !bot_nocrouch->value
		&& self->bot.enemy_dist > 220.f && self->bot.enemy_dist <= 600.f && a->dodge_state != DODGE_APPROACH;
	qboolean close6_walk = false;
	if (spray && bot_aimrange->value >= 6.f && !bot_nocrouch->value)
	{
		qboolean firing = level.framenum - a->last_fire_frame <= HZ / 5;
		if (firing && !a->nc_firing)
			a->nc_crouch = random() < (self->bot.enemy_dist <= 400.f ? 0.46f : 0.55f);
		a->nc_firing = firing;
		if (close6 && firing)
		{
			if (a->nc_crouch)
				self->bot.bi.actionflags |= ACTION_CROUCH;
			else
				close6_walk = true;
		}
	}
	// Commit posture: with a vest, crouch while holding and shooting
	if (a->dodge_state == DODGE_HOLD && spray && has_vest && self->bot.enemy_dist > 220.f && !bot_nocrouch->value && !close6 && !diff_up)
		self->bot.bi.actionflags |= ACTION_CROUCH;
	// No jumping in a committed fight: the nav code jumps when it thinks it's
	// blocked (a holding bot doesn't move), which read as random hops
	if (self->bot.see_enemies && a->dodge_state != DODGE_APPROACH)
		self->bot.bi.actionflags &= ~(ACTION_JUMP | ACTION_BOXJUMP);
	// AdjustSpread: crouched x0.65 even when moving, running or airborne x6.
	// Spray and pistols fight crouched beyond point blank and never hop.
	if (spray && self->bot.see_enemies)
	{
		self->bot.bi.actionflags &= ~(ACTION_JUMP | ACTION_BOXJUMP);
		if (self->bot.enemy_dist > 220.f && a->dodge_state != DODGE_APPROACH && !bot_nocrouch->value && !close6 && !diff_up)
			self->bot.bi.actionflags |= ACTION_CROUCH;
	}

	// bot_nocrouch: humans crouch mainly while firing (spray 46% at 220-400u, 62% at 1200u+, pistols 33%;
	// not firing 5-8%), so one roll per burst and up again when it stops
	if (bot_nocrouch->value)
	{
		qboolean firing = level.framenum - a->last_fire_frame <= HZ / 5;
		if (firing && !a->nc_firing)
		{
			qboolean pistol = (wpn == FindItemByNum(MK23_NUM) || wpn == FindItemByNum(DUAL_NUM));
			float far01 = (self->bot.enemy_dist - 400.f) / 800.f;
			far01 = far01 < 0 ? 0 : (far01 > 1 ? 1 : far01);
			a->nc_crouch = random() < (pistol ? 0.33f : 0.46f + 0.16f * far01);
		}
		a->nc_firing = firing;
		if (firing && a->nc_crouch && spray && self->bot.enemy_dist > 220.f && a->dodge_state != DODGE_APPROACH)
			self->bot.bi.actionflags |= ACTION_CROUCH;
	}

	// Apply the current state as a bot-input direction (world space)
	vec3_t fwd, right, dir;
	vec3_t yaw_only = { 0, self->s.angles[YAW], 0 };
	AngleVectors(yaw_only, fwd, right, NULL);
	VectorClear(dir);

	switch (a->dodge_state)
	{
	case DODGE_STRAFE_L:
		VectorNegate(right, dir);
		break;
	case DODGE_STRAFE_R:
		VectorCopy(right, dir);
		break;
	case DODGE_BACK:
		VectorNegate(fwd, dir);
		break;
	case DODGE_FORWARD:
		VectorCopy(fwd, dir);
		break;
	case DODGE_APPROACH:
		return; // path following moves us
	case DODGE_HOLD:
		// Humans rock side to side while holding the trigger instead of standing still
		if (!sniper && self->bot.enemy_dist > 220.f && self->groundentity)
		{
			int period = (int)(0.45f * HZ) + 1;
			if (((level.framenum + (int)(self - g_edicts) * 7) / period) & 1)
				VectorNegate(right, dir);
			else
				VectorCopy(right, dir);
			break;
		}
		// fall through
	default:
		self->bot.bi.speed = 0;
		VectorClear(self->bot.bi.dir);
		return;
	}

	if (!BOTLIB_AIM_MoveClear(self, dir))
	{
		// Blocked: don't stand there -- try the opposite strafe right away,
		// else re-decide next frame
		vec3_t alt;
		VectorNegate(dir, alt);
		if ((a->dodge_state == DODGE_STRAFE_L || a->dodge_state == DODGE_STRAFE_R) && BOTLIB_AIM_MoveClear(self, alt))
		{
			a->dodge_state = (a->dodge_state == DODGE_STRAFE_L) ? DODGE_STRAFE_R : DODGE_STRAFE_L;
			VectorCopy(alt, self->bot.bi.dir);
			self->bot.bi.speed = close6_walk ? SPEED_WALK : SPEED_RUN;
			return;
		}
		self->bot.bi.speed = 0;
		VectorClear(self->bot.bi.dir);
		if (a->dodge_state != DODGE_HOLD)
			a->dodge_next_frame = level.framenum;
		return;
	}

	VectorCopy(dir, self->bot.bi.dir);
	self->bot.bi.speed = close6_walk ? SPEED_WALK : SPEED_RUN;
}

// bot_mvh 128 (v84pair): the view is on a threat source this frame (damage, last seen, heard, intel, suppression, team call)
qboolean BOTLIB_AIM_ThreatView(edict_t *self)
{
	const int s = self->bot.aim.vw_src;
	return s == VS_DMG || s == VS_LAST || s == VS_HEARD || s == VS_INTEL || s == VS_SUP || s == VS_CUE;
}
