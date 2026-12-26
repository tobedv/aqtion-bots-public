// botlib_route.c -- bot_route (bits, default 0 = off, the v5.0 base): where bots go and how they travel there, apart from each
// other (v5.1 route and travel layer; v51lanes). It feeds the lane draw, the opening, the travel look and the
// path search; the fall and stuck guards keep the last word.
//
// People against the v5.0 bots (the v5 gate, 162 matches; an/ scripts of v51lanes):
//  - mates within 400 u 0.27 against 0.45. The excess is mostly in contact in the first 6 s (wfall, pairs within 400 u per
//    player and frame, 0-3 s after ACTION: 0.56 with one of the pair in view against people's 0.25).
//  - people's teams double up on lanes: a 5-player team uses 3.8 of a spot's lanes (the draw without replacement: 5), and a
//    player's own two rounds from a spot share a lane 0.25-0.31 of the time against 0.13-0.19 by share (18 maps).
//  - per player, speed alone p25-p75 255-285 u/s and sideways share alone 0.39-0.45: the persona's own, which the bots
//    carried only through the movement draw (17 u/s a unit).
//
//  1 = lanes by persona habit: each bot's draw weight on a lane is its share times its player's own rate there against the
//      share (people's recordings, shrunk to the share by the player's rounds there), and a lane a mate took weighs people's
//      doubling factor instead of 0
//  16 = persona carry: the out-of-contact run cap and the travel hop chance from the player's own speed alone, in people's range
//  32 = links that come down 231 u+ (10 hp+; drops and jump links) on routes that price hard links (pushes, move-ons, spacing, lanes, posts) cost
//       ROUTE_HURT_COST + ROUTE_HURT_HP per hp more: only taken when there is no other way
//  128 = ROUTEDBG console lines (lane draws, react state in the BOTFALL tag)
//
// <bot_route_dir>/persona.tsv: "<persona id> <speed alone median> <sideways share> <backward share> <alone frames>" (ids only);
// <bot_route_dir>/<map>.lanep: "<persona id> <spot> <lane> <rounds>" (tools: v51lanes an/route_data.py).
#include "../g_local.h"
#include "botlib.h"

static cvar_t *bot_route, *bot_route_dir;

int BOTLIB_RouteBits(void)
{
	if (!bot_route)
	{
		bot_route = gi.cvar("bot_route", "0", 0);
		bot_route_dir = gi.cvar("bot_route_dir", "", 0);
	}
	return (int)bot_route->value;
}

#define RT_MAX_PERSONAS 256
#define RT_POP_SPEED 275.f		// people's median of players' own speed alone (persona_move.py, 673 players with 20k+ frames)
#define RT_SHRINK_FRAMES 20000.f	// a player's alone frames for half weight on their own value
#define RT_SPEED_MIN 240.f			// the cap's floor: people's p5 player (225) plus the 15 u/s the cap stands above the median it gives
#define RT_HOP_K 0.005f			// travel hop chance a u/s of own speed above the population's (p5-p95 players: -0.25..+0.06)
static struct
{
	qboolean have;
	float speed, side, back, n;
} rp[RT_MAX_PERSONAS + 1];
static qboolean rp_read;

static void persona_load(void)
{
	rp_read = true;
	memset(rp, 0, sizeof(rp));
	if (!bot_route_dir->string[0])
		return;
	char path[MAX_OSPATH], line[256], id[64];
	Q_snprintf(path, sizeof(path), "%s/persona.tsv", bot_route_dir->string);
	FILE *f = fopen(path, "r");
	if (!f)
	{
		gi.dprintf("BOTROUTE: can't open %s\n", path);
		return;
	}
	int n = 0;
	float sp, side, back, fr;
	while (fgets(line, sizeof(line), f))
	{
		if (line[0] == '#' || sscanf(line, "%63s %f %f %f %f", id, &sp, &side, &back, &fr) != 5)
			continue;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p > 0 && p <= RT_MAX_PERSONAS && sp > 100.f && sp < 400.f && side >= 0.f && side <= 1.f)
		{
			rp[p].have = true;
			rp[p].speed = sp;
			rp[p].side = side;
			rp[p].back = back;
			rp[p].n = fr;
			n++;
		}
	}
	fclose(f);
	gi.dprintf("BOTROUTE: travel habits of %d personas from %s\n", n, path);
}

// The player's own speed alone against the population's, shrunk by the frames behind it; 0 without data
static float persona_speed_off(const edict_t *self)
{
	if (!rp_read)
		persona_load();
	const int p = self->bot.skill.persona;
	if (p <= 0 || p > RT_MAX_PERSONAS || !rp[p].have)
		return 0.f;
	const float w = rp[p].n / (rp[p].n + RT_SHRINK_FRAMES);
	return w * (rp[p].speed - RT_POP_SPEED);
}

// bot_route 16: the out-of-contact run cap (the persona pace cap's place). The population's median player runs uncapped as with
// bot_travel 2; a slower player's cap is lowered by their gap, never under RT_SPEED_MIN. -1 = not this bit's
float BOTLIB_RoutePaceCap(edict_t *self)
{
	if (!(BOTLIB_RouteBits() & RT_PERSONA) || !self->bot.skill.persona)
		return -1.f;
	const float off = persona_speed_off(self);
	const float cap = 300.f + (off < 0.f ? off : 0.f);
	return cap < RT_SPEED_MIN ? RT_SPEED_MIN : cap;
}

// bot_route 16: the travel hop chance (bot_travel 4's) moved by the player's own speed: people above the median get there by
// hopping (the run is capped at 300 u/s). c is the chance bot_travel 4 gave
float BOTLIB_RouteHopChance(edict_t *self, float c)
{
	if (!(BOTLIB_RouteBits() & RT_PERSONA) || c < 0.f || !self->bot.skill.persona)
		return c;
	c += RT_HOP_K * persona_speed_off(self);
	return c < 0.1f ? 0.1f : c > 0.9f ? 0.9f : c;
}

// bot_route 16: the player's own sideways share of moving frames alone, -1 without data
float BOTLIB_RoutePersonaSide(const edict_t *self)
{
	if (!(BOTLIB_RouteBits() & RT_PERSONA) || !self->bot.skill.persona)
		return -1.f;
	if (!rp_read)
		persona_load();
	const int p = self->bot.skill.persona;
	if (p <= 0 || p > RT_MAX_PERSONAS || !rp[p].have)
		return -1.f;
	return rp[p].side;
}

// bot_route 32: the extra cost of a damaging drop on a route that prices hard links
#define ROUTE_HURT_COST 1500.f
#define ROUTE_HURT_HP 60.f
float BOTLIB_RouteHurtCost(float fall)
{
	if (!(BOTLIB_RouteBits() & RT_DROP) || fall <= 231.f)
		return 0.f;
	const float hp = 10.f + 0.8f * (fall - 231.f);	// 10 hp at 231 u, +4 a 5 u
	return ROUTE_HURT_COST + ROUTE_HURT_HP * hp;
}
