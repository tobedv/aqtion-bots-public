// botlib_react.c -- bot_react (bits, default 0 = off, v1.7 decisions): what a bot does when something happens in the round, from
// people's numbers (v5 piece 4). It rewrites the intent the model
// director left (botlib_modeldir.c calls it after its own decision), only while the model owns the bot: never in a fight or in
// contact (an enemy in the line, or lost under 1.5 s ago), never on a lane, a countdown drop, a leg or a sniper's way to its post.
// The route goes through the same one-search-a-tick budget.
//
// People against v1.7 bots (the v5 gate, d in people's game-SD):
//  - after their own kill people speed up (+14 u/s over 3 s) and are 20 u nearer the next enemy after 10 s; bots slow down and
//    drift 28 u away. After losing sight of the last enemy people keep their speed (-3 u/s); bots slow by 22 u/s and stand more.
//  - people start 11 pushes a minute of holding (15.7 two or more up, 13.4 in the 3 s after an enemy died, 7.3 with nothing
//    happening, 5.8 two or more down); bots 5.8 and nearly flat in every context.
//  - mates within 400 u: 0.27 for people, 0.48 for bots.
//
//  1 = own kill: after people's delay the bot moves on (no hold, no walk for 5 s); a standing bot goes a short way on (250-650 u,
//      not back down the spawn line), three times in ten toward the next known enemy
//  2 = lost contact (every enemy out of the line after 1 s+ in view, that enemy alive): no settling from 1.5 s to 6 s after; a
//      standing bot goes a short way on to a spot the lost one's last place cannot see (people do not chase)
//  4 = pushes out of a hold (3 s within 200 u, 2 s+ after ACTION) as a hazard on people's cues: the alive difference, what happened
//      in the last 3 s (a mate or an enemy died, a hit, a lost contact), the round clock; the bot's own rate in the same context
//      is taken off, times bot_react_pushk. A push routes to a zone 450-1300 u away and 450 u+ up the spawn line (or toward the
//      newest known enemy; spots the bot can see first), else toward the enemy's spawn; a sniper at its post pushes only when not
//      behind in numbers. No push starts in contact or from a bot that bleeds, bandages or limps; the model's own routes do not
//      turn a push (or a move-on, or a spacing move) round before its end
//  8 = with 4: each persona's own push rate (bot_react_file: "<persona id> <multiplier>", repeatability 0.78 in people)
//  16 = spacing: a route that ends within 400 u of a live mate or of a mate's route end, or that takes a pair on together, goes
//       to a free spot near its end instead; a bot standing within 400 u of a mate, or 2 s within 300 u, moves to a spot near its
//       way 400 u+ from every mate (one bot of a pair gives way; lanes, drops, hunts and posts keep their own way)
//  64 = the model's path searches price links into nodes within 400 u of a live mate or a mate's route end up, to 2.5 times at
//       the mate (compare.md: lanes spread the first seconds, then shortest paths pull mates back onto one corridor)
//  256 = debug: REACTDBG console lines through each push (where it runs, its gain along the spawn line each second)
//  32 = the spots of 1, 2, 4 and 16 that the newest known enemy place can see are scored down (exposed in 2 s+ runs: people 9%
//       of alive time, v1.7 bots 16%)
#include "../g_local.h"
#include "botlib.h"

#define RC_KILL		1
#define RC_LOST		2
#define RC_PUSH		4
#define RC_PERSONA	8
#define RC_SPACE	16
#define RC_COVER	32
#define RC_ROUTE	64
#define ROUTE_K		1.5f	// bit 64: a link into a mate's place costs 2.5 times

#define HOLD_R		200.f	// the gate's hold: within this of the spot
#define HOLD_S		3.f
#define PUSH_S		4.f		// a push's run; a new one needs this long after the last
#define SPACE_R		400.f	// people's mates-within-400 u measure
#define SPACE_NEAR	300.f	// holding this close to a mate: move away
#define RECENT_S	3.f
#define CONTACT_S	1.5f	// an enemy in the line or lost this recently: the model and the fight code keep the bot
#define RC_MAX_PERSONAS	256
#define REACT_HARD_COST	600.f	// as the lanes': a push or move-on takes a ladder, jump or drop only when there is no other way
						// (round 2: tokyo BOTFALL 8 -> 19, falls off the ladder at 600 -32 on pushes)

static cvar_t *bot_react, *bot_react_pushk, *bot_react_file;

int BOTLIB_ReactBits(void)
{
	if (!bot_react)
	{
		bot_react = gi.cvar("bot_react", "0", 0);
		bot_react_pushk = gi.cvar("bot_react_pushk", "1", 0);
		bot_react_file = gi.cvar("bot_react_file", "", 0);
	}
	return (int)bot_react->value;
}

typedef struct
{
	int round;
	float mates_last, enemies_last;
	int health_last;
	int kill_f, lost_f, enemy_died_f, mate_died_f, hit_f;	// level frames of the last of each, 0 none
	int vis_since;			// frame the current in-view run began, 0 out of view
	vec3_t ve_last, ve_prev;	// the nearest enemy in the line, the last two samples
	// move on
	int mo_kind, mo_start, mo_until;
	qboolean mo_done;
	// holds and pushes
	vec3_t anchor;
	int anchor_f, push_until, push_last;
	int go_until;			// a spacing move: no hold until then
	int locked_f;			// the frame the model director last said this bot is on a lane, drop, leg or post way (bit 64 keeps off it)
	vec3_t own;				// a react route's end: until own_until a model route this tick goes here instead
	int own_until;
	// where this bot's route ends (any source), for the mates' spacing
	vec3_t target;
	int target_f;
	int space_next, near_f;	// near_f: since when a mate is within SPACE_NEAR
	vec3_t push_from;		// where the last push started, for the counters: does it gain what the gate calls a push
	int push_f;
	float push_g2;
} react_t;
static react_t rs[MAX_CLIENTS + 1];
SEAT_STATE(rs, 0)

static struct { int round; qboolean have[TEAM_TOP + 1]; float spawn[TEAM_TOP + 1][3]; } spw;
static struct { unsigned long kills, kill_routes, losts, lost_routes, unheld, holds, push_draws, pushes, push_nospot, retargets, respots, sp_none, held, h_apply, h_locked, h_hunt, h_vis, h_line, route_costs, contact, kept, push_done, push_reg, push_died; double push_gain; } rst;
static char st_map[MAX_QPATH];

static float persona_push[RC_MAX_PERSONAS + 1];
static qboolean persona_push_read;

static react_t *rs_of(const edict_t *self)
{
	const int i = (int)(self - g_edicts);
	return i > 0 && i <= MAX_CLIENTS ? &rs[i] : NULL;
}

static inline float d2(const float *a, const float *b)
{
	return sqrtf((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]));
}

static qboolean live_mate(const edict_t *self, const edict_t *e)
{
	return e != self && e->inuse && e->client && e->client->resp.team == self->client->resp.team && e->deadflag == DEAD_NO && e->health > 0 &&
		e->solid != SOLID_NOT;
}

static void persona_load(void)
{
	persona_push_read = true;
	for (int i = 0; i <= RC_MAX_PERSONAS; i++)
		persona_push[i] = 1.f;
	if (!bot_react_file->string[0])
		return;
	FILE *f = fopen(bot_react_file->string, "r");
	if (!f)
	{
		gi.dprintf("BOTREACT: can't open %s\n", bot_react_file->string);
		return;
	}
	char line[256], id[64];
	float m;
	int n = 0;
	while (fgets(line, sizeof(line), f))
	{
		if (line[0] == '#' || sscanf(line, "%63s %f", id, &m) != 2)
			continue;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p > 0 && p <= RC_MAX_PERSONAS && m > 0.2f && m < 3.f)
		{
			persona_push[p] = m;
			n++;
		}
	}
	fclose(f);
	gi.dprintf("BOTREACT: push rates of %d personas from %s\n", n, bot_react_file->string);
}

// the spawn centres of the round, as the gate's spawn line: each team's live players at their first countdown look
static void spawn_note(int team, int round)
{
	if (spw.round != round)
	{
		memset(&spw, 0, sizeof(spw));
		spw.round = round;
	}
	if (team < 0 || team > TEAM_TOP || spw.have[team] || lights_camera_action <= 0)
		return;
	double x = 0, y = 0, z = 0;
	int n = 0;
	for (int p = 0; p < num_players; p++)
	{
		const edict_t *e = players[p];
		if (!e->inuse || !e->client || e->client->resp.team != team || e->deadflag != DEAD_NO || e->health <= 0)
			continue;
		x += e->s.origin[0];
		y += e->s.origin[1];
		z += e->s.origin[2];
		n++;
	}
	if (!n)
		return;
	spw.have[team] = true;
	spw.spawn[team][0] = (float)(x / n);
	spw.spawn[team][1] = (float)(y / n);
	spw.spawn[team][2] = (float)(z / n);
}

// the unit spawn line own -> enemy; false when not known
static qboolean spawn_line(int team, float *u)
{
	const int other = team == TEAM1 ? TEAM2 : team == TEAM2 ? TEAM1 : -1;
	if (other < 0 || !spw.have[team] || !spw.have[other])
		return false;
	const float dx = spw.spawn[other][0] - spw.spawn[team][0], dy = spw.spawn[other][1] - spw.spawn[team][1], l = sqrtf(dx * dx + dy * dy);
	if (l < 256.f)
		return false;
	u[0] = dx / l;
	u[1] = dy / l;
	return true;
}

// how near p is to live mates and their route ends: the least distance
static float crowd(const edict_t *self, const float *p)
{
	float m = 1e9f;
	for (int q = 0; q < num_players; q++)
	{
		const edict_t *e = players[q];
		if (!live_mate(self, e))
			continue;
		float d = d2(p, e->s.origin);
		m = d < m ? d : m;
		const react_t *r = rs_of(e);
		if (r && r->target_f && level.framenum - r->target_f < 3 * HZ && r->round == rs_of(self)->round)
		{
			d = d2(p, r->target);
			m = d < m ? d : m;
		}
	}
	return m;
}

// A model zone's centre to go to: dmin-dmax u away, gaining gain_min or more along the spawn line (or toward 'toward'), clear of
// mates when it can be; a little chance among the best so the same place is not every bot's
static const float *watch;	// pick_spot: the newest known enemy place, or NULL
static qboolean seen_bonus;	// pick_spot: spots in the bot's own sight score up (a push's way then runs straight on, not round a corner
							// first: oyea/airport pushes lost 100-300 u in the first 2 s on winding ways)

static qboolean pick_spot(edict_t *self, const float *u, const float *toward, float gain_min, float dmin, float dmax, float lat_max, vec3_t out)
{
	const int nz = BOTLIB_ModelZoneN();
	float best = -1e30f;
	qboolean found = false;
	for (int z = 0; z < nz; z++)
	{
		vec3_t c;
		BOTLIB_ModelZoneCentre(z, c);
		const float dz = c[2] - self->s.origin[2], d = d2(c, self->s.origin);
		if (d < dmin || d > dmax || dz > 200.f || dz < -400.f)
			continue;
		float gain, lat = 0.f;
		if (toward)
			gain = d2(self->s.origin, toward) - d2(c, toward);
		else if (u)
		{
			const float vx = c[0] - self->s.origin[0], vy = c[1] - self->s.origin[1];
			gain = vx * u[0] + vy * u[1];
			lat = fabsf(vx * u[1] - vy * u[0]);
		}
		else
			gain = 0.f;
		if (gain < gain_min || lat > lat_max)
			continue;
		const float cr = crowd(self, c);
		float sc = (toward ? -d2(c, toward) * 0.5f : gain) - (cr < SPACE_R ? (SPACE_R - cr) * 2.f : 0.f) + 200.f * random();
		if (seen_bonus)
		{
			vec3_t a, b;
			VectorSet(a, self->s.origin[0], self->s.origin[1], self->s.origin[2] + self->viewheight);
			VectorSet(b, c[0], c[1], c[2] + 22.f);
			if (gi.trace(a, NULL, NULL, b, self, MASK_SOLID).fraction >= 1.f)
				sc += 600.f;
		}
		if (watch && sc > best - 400.f)
		{
			// in the line of where an enemy was last known: people do not stop in the open
			vec3_t a, b;
			VectorSet(a, watch[0], watch[1], watch[2] + 22.f);
			VectorSet(b, c[0], c[1], c[2] + 22.f);
			if (gi.trace(a, NULL, NULL, b, self, MASK_SOLID).fraction >= 1.f)
				sc -= 400.f;
		}
		if (sc > best)
		{
			best = sc;
			VectorCopy(c, out);
			found = true;
		}
	}
	return found;
}

// people's push starts per minute of holding (events.md section 2; 569 pickups), by the alive difference (own - enemy, -2..+2)
// and what happened in the last 3 s; the round clock multiplies (0-10, 10-20, 20-30, 30-45, 45+ s). Bots' own (v1.3 lw59 arm,
// smoothed) is taken off: they push that often by themselves
enum { RE_ENEMY, RE_HIT, RE_LOST, RE_MATE, RE_NONE };
static const float push_people[5][5] = {
	{ 4.8f, 4.7f, 5.4f, 6.4f, 3.4f },
	{ 6.6f, 5.5f, 6.4f, 8.8f, 4.8f },
	{ 8.6f, 8.1f, 9.5f, 10.7f, 6.9f },
	{ 12.8f, 8.9f, 10.6f, 13.1f, 7.8f },
	{ 15.9f, 10.8f, 12.8f, 15.5f, 10.2f } };
static const float push_tb[5] = { 1.10f, 0.92f, 0.85f, 0.85f, 0.81f };
static const float bot_diff[5] = { 0.8f, 0.75f, 1.f, 1.1f, 1.1f };
static const float bot_ev[5] = { 0.85f, 0.6f, 0.85f, 1.2f, 1.f };
static const float bot_tb[5] = { 1.2f, 0.9f, 0.95f, 0.95f, 0.5f };

static float push_extra(const react_t *r, const bot_react_ctx_t *c, edict_t *self)
{
	int diff = (int)(c->mates_alive + 1.f - c->enemies_alive);
	diff = diff < -2 ? -2 : diff > 2 ? 2 : diff;
	const int now = level.framenum, rec = RECENT_S * HZ;
	const int ev = r->mate_died_f && now - r->mate_died_f <= rec ? RE_MATE : r->enemy_died_f && now - r->enemy_died_f <= rec ? RE_ENEMY :
		r->hit_f && now - r->hit_f <= rec ? RE_HIT : r->lost_f && now - r->lost_f <= rec ? RE_LOST : RE_NONE;
	const int tb = c->t < 10.f ? 0 : c->t < 20.f ? 1 : c->t < 30.f ? 2 : c->t < 45.f ? 3 : 4;
	float people = push_people[diff + 2][ev] * push_tb[tb];
	const float ps_m = BOTLIB_PersBits() ? BOTLIB_PersPush(self, diff, ev == RE_MATE) : -1.f;
	if (ps_m >= 0.f)
		people *= ps_m;	// bot_pers 64: the player's own rate by the alive difference and after a mate's death
	else if (bot_react->value && ((int)bot_react->value & RC_PERSONA))
	{
		if (!persona_push_read)
			persona_load();
		const int p = self->bot.skill.persona;
		if (p > 0 && p <= RC_MAX_PERSONAS)
			people *= persona_push[p];
	}
	const float bot = 5.8f * bot_diff[diff + 2] * bot_ev[ev] * bot_tb[tb];
	const float x = people - bot;
	return x > 0.f ? x * bot_react_pushk->value : 0.f;
}

void BOTLIB_ReactRouteCost(edict_t *self, qboolean on)
{
	const react_t *me = rs_of(self);
	// lanes, drops, legs and posts keep people's ways (round 4: with the mate price on lane routes a team stood bunched by its
	// spawn at +10 s in 8.1% of team-rounds, off 6.5%, without bit 64 4.3%)
	if (!on || !(BOTLIB_ReactBits() & RC_ROUTE) || !self->client || lights_camera_action > 0 || !me || me->locked_f >= level.framenum - 1)
	{
		BOTLIB_NAV_SetMateCost(0, NULL, 0.f, 1.f);
		return;
	}
	vec3_t pos[16];
	int n = 0;
	for (int q = 0; q < num_players && n < 15; q++)
	{
		const edict_t *e = players[q];
		if (!live_mate(self, e))
			continue;
		VectorCopy(e->s.origin, pos[n]);
		n++;
		const react_t *r = rs_of(e);
		if (r && me && r->round == me->round && r->target_f && level.framenum - r->target_f < 3 * HZ)
		{
			VectorCopy(r->target, pos[n]);
			n++;
		}
	}
	BOTLIB_NAV_SetMateCost(n, (const vec3_t *)pos, ROUTE_K, SPACE_R);
	rst.route_costs += n > 0;
}

void BOTLIB_ReactPrint(void)
{
	if (!bot_react || !bot_react->value || !st_map[0])
		return;
	gi.dprintf("BOTREACT map %s bits %d: kills %lu routed %lu, lost %lu routed %lu, holds lifted %lu; holding samples %lu push draws %lu pushes %lu no spot %lu; "
		"spacing retargets %lu respots %lu none %lu; held samples %lu: not the model's %lu locked %lu hunting %lu enemy in line %lu; no spawn line %lu; mate-priced path searches %lu; in contact %lu; pushes followed %lu, gate pushes %lu (350 u+ in 4 s, 120 u+ at 2 s), mean gain %.0f u, died %lu; model routes kept on a react way %lu\n", st_map,
		(int)bot_react->value, rst.kills, rst.kill_routes, rst.losts, rst.lost_routes, rst.unheld, rst.holds, rst.push_draws, rst.pushes, rst.push_nospot,
		rst.retargets, rst.respots, rst.sp_none, rst.held, rst.h_apply, rst.h_locked, rst.h_hunt, rst.h_vis, rst.h_line, rst.route_costs, rst.contact, rst.push_done, rst.push_reg,
		rst.push_done ? rst.push_gain / rst.push_done : 0.0, rst.push_died, rst.kept);
}

// bot_route 128: which react way the bot is on, for the BOTFALL tag
const char *BOTLIB_ReactWay(const edict_t *self)
{
	const react_t *r = rs_of(self);
	const int now = level.framenum;
	if (!r || !BOTLIB_ReactBits())
		return "-";
	if (now < r->push_until)
		return "push";
	if (r->mo_kind && now >= r->mo_start && now < r->mo_until)
		return "moveon";
	if (now < r->go_until)
		return "space";
	if (now < r->own_until)
		return "own";
	return "-";
}

static void route_to(bot_intent_t *out, react_t *r, const vec3_t p, int until)
{
	VectorCopy(p, r->own);
	r->own_until = until;
	out->has_target_pos = true;
	out->has_onward_pos = false;
	out->hard_cost = REACT_HARD_COST;
	VectorCopy(p, out->target_pos);
	VectorCopy(p, r->target);
	r->target_f = level.framenum;
}

// a bot with no way to run on keeps its hold: lifted, it stands without a deliberate stop and the stuck watchdog fires (round 2:
// wizs STUCK 6 -> 32, a bot with no goal in a corner)
static void no_settle(bot_intent_t *out, const bot_react_ctx_t *c)
{
	if (!out->has_target_pos && (!c->has_path || c->goal_dist < 64.f))
		return;
	if (out->hold_until > level.framenum || out->speed < INTENT_RUN)
		rst.unheld++;
	out->hold_until = 0;
	if (out->speed < INTENT_RUN)
		out->speed = INTENT_RUN;
}

// the route the bot runs now stands still or goes back along u (or away from 'toward')
static qboolean route_stands(edict_t *self, const bot_react_ctx_t *c, const bot_intent_t *out, const float *u, const float *toward)
{
	if (out->speed == INTENT_STOP || out->hold_until > level.framenum || !c->has_path || c->goal_dist < 200.f)
		return true;
	const int g = self->bot.goal_node;
	if (g == INVALID || g < 0 || g >= numnodes)
		return true;
	const float *gp = nodes[g].origin;
	if (toward)
		return d2(gp, toward) > d2(self->s.origin, toward) + 64.f;
	if (u)
		return (gp[0] - self->s.origin[0]) * u[0] + (gp[1] - self->s.origin[1]) * u[1] < -64.f;
	return false;
}

int BOTLIB_React(edict_t *self, bot_react_ctx_t *c, bot_intent_t *out)
{
	const int bits = BOTLIB_ReactBits();
	react_t *r = rs_of(self);
	if (!bits || !r || !self->client)
		return 0;
	if (strcmp(st_map, level.mapname))
	{
		memset(&rst, 0, sizeof(rst));
		Q_strlcpy(st_map, level.mapname, sizeof(st_map));
		memset(rs, 0, sizeof(rs));
		persona_push_read = false;
	}
	const int now = level.framenum, team = self->client->resp.team;
	spawn_note(team, c->round);
	if (r->round != c->round)
	{
		memset(r, 0, sizeof(*r));
		r->round = c->round;
		r->mates_last = c->mates_alive;
		r->enemies_last = c->enemies_alive;
		r->health_last = self->health;
		VectorCopy(self->s.origin, r->anchor);
		r->anchor_f = now;
	}
	r->locked_f = c->locked ? now : 0;
	if (c->t < 0.f)
	{
		r->mates_last = c->mates_alive;
		r->enemies_last = c->enemies_alive;
		r->health_last = self->health;
		VectorCopy(self->s.origin, r->anchor);
		r->anchor_f = now;
		return 0;
	}

	// the counters: how far the last push got along the spawn line
	if (r->push_f)
	{
		float pu[2];
		if (self->health <= 0 || self->deadflag != DEAD_NO)
		{
			rst.push_died++;
			r->push_f = 0;
		}
		else if (spawn_line(team, pu))
		{
			const float g = (self->s.origin[0] - r->push_from[0]) * pu[0] + (self->s.origin[1] - r->push_from[1]) * pu[1];
			if ((bits & 256) && (now - r->push_f) % HZ == 0)
				gi.dprintf("REACTDBG push +%ds ent %d gain %.0f at [%.0f %.0f %.0f] vel %.0f hold %d speed %d goal %d path %d dist %.0f state %d vis %d apply %d locked %d\n",
					(now - r->push_f) / HZ, (int)(self - g_edicts), g, self->s.origin[0], self->s.origin[1], self->s.origin[2],
					sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]), out->hold_until > now, out->speed,
					self->bot.goal_node, c->has_path, c->goal_dist, self->bot.state, c->vis_n, c->apply, c->locked);
			if (now - r->push_f >= 2 * HZ && r->push_g2 < -1e8f)
				r->push_g2 = g;
			if (now - r->push_f >= 4 * HZ)
			{
				rst.push_done++;
				rst.push_gain += g;
				rst.push_reg += g >= 350.f && r->push_g2 >= 120.f;
				r->push_f = 0;
			}
		}
	}

	// what happened since the last look
	if (c->mates_alive < r->mates_last)
		r->mate_died_f = now;
	if (c->enemies_alive < r->enemies_last)
		r->enemy_died_f = now;
	const qboolean enemy_died_now = c->enemies_alive < r->enemies_last;
	r->mates_last = c->mates_alive;
	r->enemies_last = c->enemies_alive;
	if (self->health <= r->health_last - 6)
		r->hit_f = now;
	r->health_last = self->health;
	if (c->kills > 0 && c->enemies_alive >= 1.f)
	{
		r->kill_f = now;
		if (bits & RC_KILL)
		{
			r->mo_kind = RC_KILL;
			r->mo_start = now + (int)((0.2f + 0.6f * random()) * HZ);
			r->mo_until = r->mo_start + 5 * HZ;
			r->mo_done = false;
			rst.kills++;
		}
	}
	if (c->vis_n > 0)
	{
		if (!r->vis_since)
			r->vis_since = now;
		VectorCopy(r->ve_last, r->ve_prev);
		VectorCopy(c->ve, r->ve_last);
	}
	else
	{
		if (r->vis_since && now - r->vis_since >= HZ && !enemy_died_now && c->enemies_alive >= 1.f)
		{
			r->lost_f = now;
			if ((bits & RC_LOST) && !(r->mo_kind == RC_KILL && now < r->mo_until))
			{
				r->mo_kind = RC_LOST;
				r->mo_start = now + CONTACT_S * HZ;
				r->mo_until = now + 6 * HZ;
				r->mo_done = false;
				rst.losts++;
			}
		}
		r->vis_since = 0;
	}
	if (d2(self->s.origin, r->anchor) > HOLD_R || fabsf(self->s.origin[2] - r->anchor[2]) > 96.f)
	{
		VectorCopy(self->s.origin, r->anchor);
		r->anchor_f = now;
	}
	if (out->has_target_pos)
	{
		VectorCopy(out->target_pos, r->target);
		r->target_f = now;
	}
	if (c->t >= 2.f && now - r->anchor_f >= HOLD_S * HZ && c->enemies_alive >= 1.f)
	{
		rst.held++;
		rst.h_apply += !c->apply;
		rst.h_locked += c->apply && c->locked;
		rst.h_hunt += c->apply && !c->locked && c->hunting;
		rst.h_vis += c->apply && !c->locked && c->vis_n > 0;
	}
	if (!c->apply || c->won || c->enemies_alive < 1.f || !self->groundentity || self->bot.touching_ladder)
		return 0;

	if (c->adv)
	{
		// bot_adv owns this lost contact: no move-on, push or spacing, nor what is left of one
		r->own_until = r->go_until = r->push_until = r->mo_kind = 0;
		return 0;
	}
	int ret = 0;
	float u[2];
	const qboolean have_u = spawn_line(team, u);
	if (!have_u)
		rst.h_line++;
	vec3_t known;
	float known_age = 1e9f;
	const qboolean have_known = BOTLIB_ModelEnemyKnown(team, known, &known_age) && known_age < 10.f;
	watch = have_known && (bits & RC_COVER) ? known : NULL;
	// the model's own route goes out this tick: changing its end costs no second path search
	const qboolean model_routing = out->has_target_pos;
	const qboolean can_route = !c->locked && (c->route_free || model_routing);
	// in contact nothing here moves the bot: a push or a move-on through an enemy's line turns a contact into a 2 s+ exposure
	// (round 2: 2 s+ runs 22.5% -> 25% of contacts, all of it re-contacts within 2 s of the last sight)
	const qboolean contact = c->vis_n > 0 || (r->lost_f && now - r->lost_f < (int)(CONTACT_S * HZ));
	if (contact)
	{
		rst.contact++;
		return 0;
	}
	// a push or move-on runs to its end: the model's own routes (a new zone, a hunt, a spread) would turn it round after a second
	if (now < r->own_until && model_routing && !c->locked)
	{
		VectorCopy(r->own, out->target_pos);
		out->has_onward_pos = false;
		out->hard_cost = REACT_HARD_COST;
		VectorCopy(r->own, r->target);
		rst.kept++;
	}

	// 1, 2: move on after an own kill or a lost contact
	if (r->mo_kind && now >= r->mo_start && now < r->mo_until && !c->locked)
	{
		no_settle(out, c);
		if (!r->mo_done && can_route)
		{
			vec3_t p;
			qboolean go = false;
			if (r->mo_kind == RC_KILL)
			{
				const float *tw = have_known ? known : NULL;
				const qboolean down2 = c->mates_alive + 1.f - c->enemies_alive <= -2.f;
				// people move on but hardly gain on the next enemy (+22 u in 10 s): a short way on from a standing bot, now and then
				// toward the next known enemy; a bot already on its way keeps it
				if (route_stands(self, c, out, NULL, NULL))
					go = tw && !down2 && random() < 0.3f ? pick_spot(self, NULL, tw, 100.f, 250.f, 700.f, 1e9f, p) :
						pick_spot(self, have_u ? u : NULL, NULL, down2 ? -250.f : -100.f, 250.f, 650.f, 1e9f, p);
				if (go)
					rst.kill_routes++;
			}
			else
			{
				// people keep their speed but do not chase (-42 u on the lost one in 10 s): a standing bot goes a short way on to a
				// spot the lost one's last place cannot see; bot_cpace 32: so does a bot on its way whose player's draw says no chase
				if (route_stands(self, c, out, NULL, NULL) || BOTLIB_CpaceNoChase(self, r->lost_f))
				{
					const float *w = watch;
					watch = r->ve_last;
					go = pick_spot(self, have_u ? u : NULL, NULL, -150.f, 250.f, 700.f, 1e9f, p);
					watch = w;
				}
				if (go)
					rst.lost_routes++;
			}
			r->mo_done = true;
			if (go)
			{
				route_to(out, r, p, now + (r->mo_until - now) / 2);
				DLOG(BOTLIB_DLogGoal(self, r->mo_kind == RC_KILL ? "after-kill" : "after-lost"));
				no_settle(out, c);
				ret |= REACT_ROUTED;
				c->next_decision_at = now + (r->mo_until - now) / 2;
			}
		}
	}

	if (now < r->go_until)
		no_settle(out, c);

	// 4: a push out of a hold, on people's cues
	if ((bits & RC_PUSH) && now < r->push_until)
		no_settle(out, c);
	else if ((bits & RC_PUSH) && !c->locked && c->t >= 2.f && have_u && now - r->anchor_f >= HOLD_S * HZ &&
		now - r->push_last >= PUSH_S * HZ && !self->client->bandaging &&
		!self->client->bleeding && !self->client->leg_damage && !(c->sniper_post && c->mates_alive + 1.f - c->enemies_alive < 0.f))
	{
		rst.holds++;
		const float rate = push_extra(r, c, self);
		if (rate > 0.f && random() < rate / 60.f * c->dt)
		{
			rst.push_draws++;
			vec3_t p;
			const qboolean fwd_known = have_known && known_age < 8.f && (known[0] - self->s.origin[0]) * u[0] + (known[1] - self->s.origin[1]) * u[1] > 300.f;
			seen_bonus = true;
			qboolean got = can_route && (fwd_known ? pick_spot(self, NULL, known, 400.f, 450.f, 1300.f, 1e9f, p) : pick_spot(self, u, NULL, 450.f, 450.f, 1300.f, 700.f, p));
			seen_bonus = false;
			if (can_route && !got)
			{
				// no zone fits: up the spawn line itself, toward the enemy's spawn (the model decides again after the push)
				const int other = team == TEAM1 ? TEAM2 : TEAM1;
				VectorCopy(spw.spawn[other], p);
				got = d2(p, self->s.origin) > 600.f;
				rst.push_nospot += got;
			}
			if (got)
			{
				rst.pushes++;
				VectorCopy(self->s.origin, r->push_from);
				r->push_f = now;
				if (bits & 256)
					gi.dprintf("REACTDBG push start ent %d from [%.0f %.0f %.0f] to [%.0f %.0f %.0f] d %.0f along %.0f fwd_known %d model_routing %d\n", (int)(self - g_edicts),
						self->s.origin[0], self->s.origin[1], self->s.origin[2], p[0], p[1], p[2], d2(p, self->s.origin),
						(p[0] - self->s.origin[0]) * u[0] + (p[1] - self->s.origin[1]) * u[1], fwd_known, model_routing);
				r->push_g2 = -1e9f;
				r->push_last = now;
				r->push_until = now + PUSH_S * HZ;
				route_to(out, r, p, r->push_until);
				DLOG(BOTLIB_DLogGoal(self, "push"));
				no_settle(out, c);
				ret |= REACT_ROUTED | (c->sniper_post ? REACT_ENDPOST : 0);
				c->next_decision_at = r->push_until;
			}
			else
			{
				r->push_last = now - (int)(PUSH_S * HZ) + HZ;	// try again in a second
			}
		}
	}

	// 16: spacing. The bot of a pair that gives way: the higher entity of two bots, any bot next to a person
	if ((bits & RC_SPACE) && !c->locked && !c->hunting && c->vis_n == 0 && !(ret & REACT_ROUTED))
	{
		edict_t *mate = NULL;
		float md = SPACE_R;
		for (int q = 0; q < num_players; q++)
		{
			edict_t *e = players[q];
			const float d = live_mate(self, e) ? VectorDistance(e->s.origin, self->s.origin) : 1e9f;
			if (d < md)
			{
				md = d;
				mate = e;
			}
		}
		const qboolean give_way = mate && (!mate->is_bot || mate < self);
		if (!mate || md >= SPACE_NEAR)
			r->near_f = 0;
		else if (!r->near_f)
			r->near_f = now;
		const qboolean stands = out->hold_until > level.framenum || out->speed == INTENT_STOP || now - r->anchor_f >= 2 * HZ;
		vec3_t t;
		qboolean want = false;
		if (model_routing)
		{
			// a route about to go out that ends on a mate or a mate's route end, or that takes the pair on together
			VectorCopy(out->target_pos, t);
			want = crowd(self, t) < SPACE_R || (give_way && d2(t, mate->s.origin) < 1.5f * SPACE_R);
		}
		else if (give_way && can_route && now >= r->space_next && (stands || (r->near_f && now - r->near_f >= 2 * HZ)))
		{
			// standing by a mate, or 2 s on its heels: somewhere near where this bot goes, clear of the mates
			r->space_next = now + 2 * HZ;
			const int g = self->bot.goal_node;
			if (!stands && c->has_path && g != INVALID && g >= 0 && g < numnodes)
				VectorCopy(nodes[g].origin, t);
			else
				VectorCopy(self->s.origin, t);
			want = true;
		}
		if (want)
		{
			vec3_t p;
			const float far = d2(self->s.origin, t) + 600.f;
			const qboolean got = d2(t, self->s.origin) < 64.f ?
				pick_spot(self, have_u ? u : NULL, NULL, have_u ? -150.f : -1e9f, 300.f, 800.f, 1e9f, p) :
				pick_spot(self, NULL, t, -1e9f, 200.f, far > 800.f ? far : 800.f, 1e9f, p);
			if (got && crowd(self, p) >= SPACE_R && d2(p, t) < 800.f)
			{
				route_to(out, r, p, model_routing ? 0 : now + 2 * HZ);
				DLOG(BOTLIB_DLogGoal(self, "mate-space"));
				if (model_routing)
					rst.retargets++;
				else
				{
					no_settle(out, c);
					ret |= REACT_ROUTED;
					r->go_until = now + 2 * HZ;
					c->next_decision_at = r->go_until;
					rst.respots++;
				}
			}
			else
				rst.sp_none++;
		}
	}
	if ((bits & 256) && r->push_f && (now - r->push_f) % HZ == 0)
		gi.dprintf("REACTDBG after ent %d hold %d speed %d diff %.0f bandage %d\n", (int)(self - g_edicts), out->hold_until > now, out->speed,
			c->mates_alive + 1.f - c->enemies_alive, self->client->bandaging);
	if (model_routing)
		ret &= ~REACT_ROUTED;	// the model took the path search already
	return ret;
}
