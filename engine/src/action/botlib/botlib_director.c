// botlib_director.c -- the rule director (bot_intent 1): fills a bot_intent_t from a bot_intent_input_t.
//
// This is the boundary a learned model replaces: nothing here reads the bot, the map or the game, only
// the input struct and the director's own memory. See botlib_intent.c for what happens on either side.
// Numbers are humans after ACTION, from recorded matches.

#include "../g_local.h"
#include "botlib.h"

#define STILL_SPEED			40.f	// u/s, the stop metric's
#define STOP_LONG_S			1.0f
#define STOPS_LONG_PER_S	(1.3f / 60.f)	// stops of 1 s or more per live minute
#define ARRIVE_DIST			96.f	// holds belong at the end of a route: a stop in a corridor reads as a stall
#define PRESS_DIST			700.f
#define PRESS_HEALTH		50
#define FIGHT_LINGER_S		0.7f
#define STILL_SCALE			0.85f	// the one-step metric counts 2-4 points more still time than ground speed does (strafe reversals)
#define CREDIT_MAX			4.f		// seconds; what a bot can owe itself after geometry refused it for a while
#define EDGE_EXPOSED_S		0.8f	// bot_fightedge: strafing this long in his sight without breaking it, the cover was not there
#define EDGE_FIGHT_GAP_S	2.f		// a fight after this long without one is a new fight
#define EDGE_MAX_DIST		136.f	// the 112 u the cover look checked for a floor, and a little

// Share of live time in a hop chain and standing still, by seconds since an enemy was in sight
static float hop_target(const bot_intent_input_t *in)
{
	if (in->countdown)
		return in->gun == INTENT_GUN_SNIPER ? 0.20f : 0.45f;
	if (in->enemy_visible)	return 0.061f;
	if (in->never_seen)		return 0.086f;
	if (in->since_sight < 0.5f)	return 0.063f;
	if (in->since_sight < 1.f)	return 0.071f;
	if (in->since_sight < 2.f)	return 0.109f;
	if (in->since_sight < 3.f)	return 0.147f;
	if (in->since_sight < 5.f)	return 0.183f;
	if (in->since_sight < 10.f)	return 0.204f;
	if (in->since_sight < 20.f)	return 0.197f;
	return 0.161f;
}

static float still_target(const bot_intent_input_t *in)
{
	if (in->countdown)		return 0.f;
	if (in->enemy_visible)	return 0.111f;
	if (in->never_seen)		return 0.207f;
	if (in->since_sight < 2.f)	return 0.112f;
	if (in->since_sight < 3.f)	return 0.130f;
	if (in->since_sight < 5.f)	return 0.152f;
	if (in->since_sight < 20.f)	return 0.177f;
	return 0.209f;
}

// One roll per burst: crouch while firing, by gun and range
static float crouch_chance(const bot_intent_input_t *in)
{
	static const float range[] = { 150.f, 220.f, 400.f, 600.f, 800.f, 1200.f };
	static const float spray[] = { 0.24f, 0.33f, 0.46f, 0.55f, 0.59f, 0.62f, 0.62f };
	static const float pistol[] = { 0.11f, 0.15f, 0.24f, 0.34f, 0.39f, 0.43f, 0.48f };
	if (in->gun != INTENT_GUN_SPRAY && in->gun != INTENT_GUN_PISTOL)
		return 0.04f;
	if (!in->enemy_visible)
		return in->gun == INTENT_GUN_SPRAY ? 0.45f : 0.25f;
	int b = 0;
	while (b < 6 && in->enemy_dist >= range[b])
		b++;
	return in->gun == INTENT_GUN_SPRAY ? spray[b] : pistol[b];
}

static float long_stop_seconds(void)
{
	float d = 1.f - logf(fmaxf(random(), 0.02f));	// 1.1-2 s most, a few past 3 s
	return d > 5.f ? 5.f : d;
}

static qboolean spread_weapon(const bot_intent_input_t *in)
{
	return in->gun == INTENT_GUN_SPRAY || in->gun == INTENT_GUN_PISTOL;
}

// Firing: humans' shares of an engagement (strafe 54, advance 19, retreat 16, still 12); spray and
// pistols slow under the 225 u/s where AdjustSpread goes from x2 to x6, and stand more the longer the range.
static void fight_move(const bot_intent_input_t *in, bot_director_t *st, bot_intent_t *out)
{
	const qboolean spread_gun = spread_weapon(in);
	out->speed = spread_gun && in->firing ? INTENT_WALK : INTENT_RUN;
	if (in->fightedge & 2)
	{
		if (in->frame - st->edge_fight_last > (int)(EDGE_FIGHT_GAP_S * in->hz))
			st->edge_fresh = true;
		st->edge_fight_last = in->frame;
	}
	if (in->frame < st->dodge_until)
	{
		out->dodge = st->dodge;
		return;
	}
	float d01 = (in->enemy_dist - 220.f) / 1000.f;
	d01 = d01 < 0.f ? 0.f : d01 > 1.f ? 1.f : d01;
	float hold = spread_gun ? 0.04f + 0.08f * d01 : 0.03f;	// a strafe reversal is a still frame or two by itself
	float fwd = 0.19f, back = 0.16f, rev = 0.7f;
	if (in->fightmove & 16)
	{
		// bot_fightmove 16: people's direction while firing (moving frames relative to the view): M4 68% sideways, 14% forward,
		// 18% back; sniper 76%, 6.5%, 17.5%. The old legs gave the bots 52/23/25 (M4) and 48/27/24 (sniper); scaled by the ratio
		// twice (a first step to .115/.115 gave the M4 61/18/21)
		fwd = in->gun == INTENT_GUN_SNIPER ? 0.045f : 0.09f;
		back = in->gun == INTENT_GUN_SNIPER ? 0.115f : 0.10f;
		rev = in->gun == INTENT_GUN_SNIPER ? 0.75f : 0.7f;
	}
	if (in->push_k != 1.f && in->push_k > 0.f)
	{
		fwd *= in->push_k;	// bot_cpace 16: the player's own push after a sighting
		back /= in->push_k;
	}
	if (in->leg_k[0] > 0.f && (in->leg_k[0] != 1.f || in->leg_k[1] != 1.f || in->leg_k[2] != 1.f || in->leg_k[3] != 1.f))
	{
		hold *= in->leg_k[0];	// bot_hab 1: the player's own fight legs
		fwd *= in->leg_k[1];
		back *= in->leg_k[2];
		rev = rev * in->leg_k[3];
		rev = rev < 0.2f ? 0.2f : rev > 0.97f ? 0.97f : rev;
	}
	if (in->gun == INTENT_GUN_CLOSE && in->enemy_dist > 200.f)
	{
		fwd = 0.6f;
		back = 0.05f;
	}
	float r = random(), secs;
	if (r < hold)
	{
		st->dodge = INTENT_DODGE_NONE;
		secs = 0.4f + 0.4f * random();
		if (st->stop_budget >= 1.f && random() < 0.25f)
			secs = long_stop_seconds();
		st->hold_until = in->frame + (int)(secs * in->hz);
		st->dodge_until = st->hold_until;
		return;
	}
	if (r < hold + fwd)
	{
		st->dodge = INTENT_DODGE_FORWARD;
		secs = 0.4f + 0.3f * random();
	}
	else if (r < hold + fwd + back)
	{
		st->dodge = INTENT_DODGE_BACK;
		secs = 0.4f + 0.3f * random();
	}
	else
	{
		// reversal 70% of the time, the rest keep going the same way
		if ((in->fightedge & 2) && st->edge_fresh && in->cover_side)
		{
			st->side = in->cover_side;
			st->edge_first++;
		}
		else if (!st->side || random() < rev)
			st->side = st->side ? -st->side : (random() < 0.5f ? 1 : -1);
		if (in->fightedge & 2)
			st->edge_fresh = false;
		st->dodge = st->side < 0 ? INTENT_DODGE_LEFT : INTENT_DODGE_RIGHT;
		secs = (0.3f + 0.35f * random()) * (in->leg_k[4] > 0.f ? in->leg_k[4] : 1.f);
	}
	st->dodge_until = in->frame + (int)(secs * in->hz);
	out->dodge = st->dodge;
}

// bot_fightmove bit 1: a sniper with an enemy in view and the trigger up strafes across the line as people do (65% of moving
// frames sideways against the bots' 52%, reversal 72%), in legs like the fight's, between stretches of its route
static void sniper_legs(const bot_intent_input_t *in, bot_director_t *st, bot_intent_t *out)
{
	out->speed = INTENT_RUN;
	if (in->frame < st->dodge_until)
	{
		out->dodge = st->dodge;
		return;
	}
	float secs;
	if (st->dodge != INTENT_DODGE_NONE && random() < 0.35f)
	{
		st->dodge = INTENT_DODGE_NONE;
		secs = 0.3f + 0.4f * random();
	}
	else
	{
		if (!st->side || random() < 0.72f)
			st->side = st->side ? -st->side : (random() < 0.5f ? 1 : -1);
		st->dodge = st->side < 0 ? INTENT_DODGE_LEFT : INTENT_DODGE_RIGHT;
		secs = 0.3f + 0.35f * random();
	}
	st->hold_until = 0;
	st->dodge_until = in->frame + (int)(secs * in->hz);
	out->dodge = st->dodge;
}

// bot_hab 2: a spray or pistol carrier with an enemy in view and the trigger up keeps running its route (bots move sideways in
// 0.54 of those moving samples, people 0.61; back 0.15 against 0.09). At each leg's end the player's chance draws a sideways leg
// across the line (the player's reversal chance), else a stretch of the route
static void trigger_up_legs(const bot_intent_input_t *in, bot_director_t *st, bot_intent_t *out)
{
	if (in->frame < st->dodge_until)
	{
		out->dodge = st->dodge;
		return;
	}
	float secs;
	if (random() < in->uleg[0])
	{
		if (!st->side || random() < in->uleg[1])
			st->side = st->side ? -st->side : (random() < 0.5f ? 1 : -1);
		st->dodge = st->side < 0 ? INTENT_DODGE_LEFT : INTENT_DODGE_RIGHT;
		secs = 0.3f + 0.35f * random();
		out->speed = INTENT_RUN;
	}
	else
	{
		st->dodge = INTENT_DODGE_NONE;
		secs = 0.4f + 0.4f * random();
	}
	st->hold_until = 0;
	st->dodge_until = in->frame + (int)(secs * in->hz);
	out->dodge = st->dodge;
}

// bot_fightedge bit 1: the gun can't fire, so the bot is only a target. Strafe to the side where a step breaks the fought enemy's line,
// stand there until the gun is ready, then strafe back out. 0 = not active; 1 = strafing (out->dodge set); 2 = hidden, standing.
static int edge_move(const bot_intent_input_t *in, bot_director_t *st, bot_intent_t *out, qboolean shooting)
{
	if (!st->edge)
	{
		if (in->frame < st->edge_out_until && !(in->enemy_visible && shooting))
		{
			out->dodge = st->edge_out;
			return 1;
		}
		if (!in->cant_fire || !in->cover_side || !in->on_ground || in->cover_hidden)
			return 0;
		st->edge = in->cover_side;
		st->edge_start = in->frame;
		st->edge_exposed = 0;
		st->edge_hid = false;
		st->edge_from[0] = in->origin[0];
		st->edge_from[1] = in->origin[1];
		st->edge_out_until = 0;
		st->hold_until = 0;
		st->dodge_until = 0;
	}
	if (!in->cant_fire && !st->edge_hid)
	{
		st->edge = 0;
		return 0;
	}
	if (!in->cant_fire)
	{
		st->edge_out = st->edge < 0 ? INTENT_DODGE_RIGHT : INTENT_DODGE_LEFT;
		st->edge_out_until = in->frame + (int)((0.3f + 0.25f * random()) * in->hz);
		st->side = -st->edge;
		st->dodge = st->edge_out;
		st->dodge_until = st->edge_out_until;
		st->edge = 0;
		out->dodge = st->edge_out;
		return 1;
	}
	if (in->cover_hidden)
	{
		st->edge_hid = true;
		return 2;
	}
	st->edge_exposed += in->hz / 10 > 0 ? in->hz / 10 : 1;
	const float dx = in->origin[0] - st->edge_from[0], dy = in->origin[1] - st->edge_from[1];
	if (st->edge_exposed > (int)(EDGE_EXPOSED_S * in->hz) || dx * dx + dy * dy > EDGE_MAX_DIST * EDGE_MAX_DIST)
	{
		st->edge = 0;
		return 0;
	}
	out->dodge = st->edge < 0 ? INTENT_DODGE_LEFT : INTENT_DODGE_RIGHT;
	return 1;
}

const char *bot_rule_stop;		// bot_tele_why: which stop BOTLIB_DirectorRule began this call
float bot_rule_owed[2];		// ... the standing still it owed and from how much it stops

void BOTLIB_DirectorRule(const bot_intent_input_t *in, bot_director_t *st, bot_intent_t *out)
{
	memset(out, 0, sizeof(*out));
	out->target_node = INVALID;
	out->speed = INTENT_RUN;
	bot_rule_stop = NULL;

	if (in->countdown && !st->was_countdown)
	{
		memset(st, 0, sizeof(*st));
		st->hop_credit = 1.5f * random();
		st->stop_budget = 0.5f;
		st->was_countdown = true;
	}
	if (!in->countdown)
		st->was_countdown = false;

	// What this bot owes itself, closed on what it actually did: nav and physics stop and hop on their own
	const float dt = in->dt;
	st->hop_credit += hop_target(in) * dt - (in->chain_active ? dt : 0.f);
	st->hop_credit = st->hop_credit > CREDIT_MAX ? CREDIT_MAX : st->hop_credit < -1.f ? -1.f : st->hop_credit;
	st->still_credit += STILL_SCALE * still_target(in) * dt - (in->speed < STILL_SPEED && in->on_ground ? dt : 0.f);
	st->still_credit = st->still_credit > CREDIT_MAX ? CREDIT_MAX : st->still_credit < -CREDIT_MAX ? -CREDIT_MAX : st->still_credit;
	st->stop_budget += STOPS_LONG_PER_S * dt;
	st->stop_budget = st->stop_budget > 2.f ? 2.f : st->stop_budget;
	if (in->still_s >= STOP_LONG_S && !st->stop_counted)
	{
		st->stop_budget -= 1.f;
		st->stop_counted = true;
	}
	else if (in->still_s <= 0.f)
		st->stop_counted = false;
	if (!st->hop_thresh)
		st->hop_thresh = 0.6f + 1.2f * random();
	if (!st->still_thresh)
		st->still_thresh = 0.3f + 0.7f * random();
	if (in->chain_active && !st->was_chain)
		st->hop_thresh = 0.6f + 1.2f * random();
	st->was_chain = in->chain_active;

	// Crouch is tied to the trigger, and stays a moment after it
	if (in->firing && !st->firing)
		st->burst_crouch = random() < crouch_chance(in);
	st->firing = in->firing;
	if (in->firing)
		st->crouch_until = in->frame + 2 * (in->hz / 10 > 0 ? in->hz / 10 : 1);
	out->crouch = st->burst_crouch && in->frame <= st->crouch_until;

	// A kill: moving again within a second
	if (in->since_kill < 1.f && !in->enemy_visible)
	{
		st->hold_until = 0;
		st->dodge_until = 0;
		st->no_stop_until = in->frame + 3 * in->hz;
		out->drop_fight = true;
	}

	// Between fights humans keep running (247 u/s at 220-400 u, not firing), so the route goes on; a burst slows, and a
	// moment after it the bot stays on its dodge at full speed: back on the route it walks out of the fight it's in
	const qboolean shooting = in->firing || in->since_fire < FIGHT_LINGER_S;
	out->walk_on_fire = spread_weapon(in);
	const int edge = (in->fightedge & 1) ? edge_move(in, st, out, shooting) : 0;
	if (edge)
		out->edge = true;
	else if (in->enemy_visible && shooting)
		fight_move(in, st, out);
	else if (in->enemy_visible && (in->fightmove & 1) && in->gun == INTENT_GUN_SNIPER && in->on_ground)
		sniper_legs(in, st, out);
	else if (in->enemy_visible && in->uleg[0] > 0.f && spread_weapon(in) && in->on_ground)
		trigger_up_legs(in, st, out);
	else
	{
		st->dodge_until = 0;
		if (in->enemy_visible)
			st->hold_until = 0;
	}

	// Jumps are blocked only while shooting. A chain runs while it has credit, a new one starts when enough built up.
	if (!shooting)
	{
		if (in->chain_active)
			out->hop_allowed = st->hop_credit > 0.f;
		else if (st->hop_credit >= st->hop_thresh && in->frame >= st->hold_until)
		{
			out->hop_allowed = true;
			out->speed = INTENT_HOP;
		}
	}

	// Close-range guns walk at the enemy (the old chase); a healthy spray gun presses where a close enemy was just seen
	if (in->enemy_visible && in->gun == INTENT_GUN_CLOSE && in->enemy_dist > 200.f && in->enemy_node != INVALID &&
		in->frame >= st->route_next)
	{
		out->target_node = in->enemy_node;
		st->route_next = in->frame + in->hz;
	}
	else if (!edge && !in->enemy_visible && in->has_last_seen && !in->never_seen && in->press_ok && in->since_kill > 12.f &&
		in->gun != INTENT_GUN_SNIPER && in->health > PRESS_HEALTH && !in->reloading && in->last_seen_dist < PRESS_DIST &&
		in->frame >= st->route_next)
	{
		out->has_target_pos = true;
		VectorCopy(in->last_seen, out->target_pos);
		st->route_next = in->frame + (int)(1.5f * in->hz);
	}

	// Stops: bandaging, the end of a route, after contact; short ones wherever the bot is below its share
	if (!edge && !in->countdown && in->on_ground && !shooting && !in->enemy_visible && !in->chain_active && in->link_plain &&
		in->frame >= st->hold_until && in->frame >= st->no_stop_until)
	{
		float secs = 0.f;
		const qboolean arrive = in->has_path && in->goal_dist < ARRIVE_DIST;
		const qboolean post = !in->never_seen && in->since_sight > 1.5f && in->since_sight < 6.f;
		if (in->bandaging && !st->was_bandaging && !(in->fightmove & 4) && random() < 0.5f)
		{
			secs = 1.5f;
			bot_rule_stop = "bandaging";
		}
		else if (st->stop_budget >= 1.f && st->still_credit > 0.f && ((arrive && random() < 0.5f) || (post && random() < 0.02f)))
		{
			secs = long_stop_seconds();
			bot_rule_stop = arrive ? "at-the-goal" : "after-contact";
		}
		else if (st->still_credit >= st->still_thresh)
		{
			secs = 0.2f + 0.6f * random();
			bot_rule_stop = "stands-too-little";
			bot_rule_owed[0] = st->still_credit;
			bot_rule_owed[1] = st->still_thresh;
			st->still_thresh = 0.3f + 0.7f * random();
		}
		if (secs > 0.f)
			st->hold_until = in->frame + (int)(secs * in->hz);
	}
	st->was_bandaging = in->bandaging;

	if (edge)
	{
		out->hop_allowed = false;
		out->speed = edge == 2 ? INTENT_STOP : INTENT_RUN;
		if (edge == 2)
		{
			out->dodge = INTENT_DODGE_NONE;
			out->hold_until = in->frame + (in->hz / 10 > 0 ? in->hz / 10 : 1);
		}
	}
	else if (in->frame < st->hold_until)
	{
		out->speed = INTENT_STOP;
		out->hop_allowed = false;
		out->dodge = INTENT_DODGE_NONE;
		out->hold_until = st->hold_until;
	}
	else
		out->new_goal = in->needs_goal;
}
