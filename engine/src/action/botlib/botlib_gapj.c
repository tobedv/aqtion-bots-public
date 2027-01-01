// botlib_gapj.c -- bot_gapj (bits, default 0 = off): people's strafe jumps over wide gaps, as data (v195urban).
//
// A gap of 300-500 u needs 450-600 u/s at the last take-off: two or three hops with air strafing after a standing start. One 100 ms
// command a frame does not get there and the jump planners assume run speed. <bot_gapj_dir>/<map>.gapj (coordinates only) has a line
// per jump:
//   sx sy sz srad  tx ty tz  lx ly lz lyaw ldepth lwidth  share_cd share_live dmg tries
// start (where people run from) and its radius, take-off point, landing rectangle (centre, yaw, half depth along yaw, half width),
// the share of people who take it from there in the countdown / after ACTION, the most damage accepted, people's tries.
// A line "plan <jump> <moving> d h s g a f s0 m c e" is a plan that landed in the drill: tried early, also slightly changed.
// A line "own <jump, from 0> <persona id> <share>" is one player's own share in the countdown.
//  1 = on, taken at people's share      2 = always taken (demonstration)
//  4 = also a nav link start -> landing 8 = log lines
// 64 = always from standing: a bot that comes in running stops first
// 128 = log every frame of a run
// 512 = roofs: the nav's own links over deadly holes are closed (only proven jumps cross them), and a last check of every command
//   with Pmove: a step or an ordinary jump that ends in a hole is replaced by the nearest command that does not
//   bot_gapj_drops 1: the planned drops of <bot_pdrop_dir> aren't closed
// 256 = only where the bot's route goes over the link (with 4): no share is rolled, and only jumps with a line
//   "stand <jump>": always from standing
//   "cost <jump> <seconds> <share missed alive> <way back, u> <share dead, upper 95%>"
// become links. Dearer than GJ_DEAD_MAX deaths a try = no link at all. The last line is "end": a file without it, or with a line that makes no sense, is left out. "ladder <jump>": the jump catches a ladder, climbs it and lands at its top.
//
// A line "shut <x y z> <x y z> [one]": the nav's own links between the nodes at these two places are left out, both ways, or with "one" only from the first to the second: an ordinary jump that bots
//   mostly miss, where a line of the file does it. A file may have only such lines: then nothing else of this applies to its map
//
// A line "keep": 512 does nothing on this map: the nav's links over holes stay, and there is no last check of a command. For a map
//   whose file is only there to mend a place or two
//
// A line "rungs": where two ladders stand close to each other, a bot takes only the face at the rung it is going for.
//
// A line "timed": in this file a jump that costs health is free only when the bot lands before the go; later it has its live price, and a
//   bot on its way to one looks once for another route
//
// A line "hold [<jump> ...]": the ordinary jump code never jumps over a link of the file whose fall costs GJ_HOLD_DMG or more, or, with numbers, over these jumps' links. A bot refused at the start (a mate in front) while the link
//   was still its next one reached the node in the same frame and jumped there from the wrong heading
//
// A line "follow": the jump before the go is drawn without the opening lane. A bot that lands farther from where its lane leads than it took off goes on
//   with the lane that leads on from the landing, instead of walking back.
//
// A line "past <jump> ...": narrow gaps that a fast bot slides over while it looks for a jump. One that stands on the far side is done with the jump and walks on.
//
// A line "top <x> <y> <z>": a ladder's top. A bot on a ladder link within GJ_TOP of it may step over the edge (512 would hold it there).
//
// A line "twice <jump>": a double jump: up onto something low on the way, and off it again at once while still rising. The second is the last.
//
// A line "step <jump> [<u>]": up onto something that stands on the floor it starts from: the first take-off is the last, though there is floor ahead.
//   The margin is the one inside its rectangle, no floor is asked for beside the feet: a beam is narrower than that. From the landing
//   it walks on along the rectangle's direction while its route leads up.
//
// A line "rim <jump>": it lands on something narrow, so a margin of 8 u is taken at once, not only after 2 s.
//
// A line "sill <jump>": a window or a low sill in the straight way start -> landing, too narrow to meet by chance: the bot lines up with the
//   middle of the opening, stops only as long as that takes, jumps and steps down behind it. Links between the two sides that the nav has
//   already are then taken the same way.
//
// A line "roll <jump> [group]": only a part of the bots has this link in a round, the others plan as if it weren't there. share_cd is that part
//   until GJ_OPEN_S after the go, share_live from then on: the bots that MAY, not those whose way leads there. One number per bot, round and
//   group: jumps with the same group (1 to 999) and the same shares share the answer. Without a group a jump is its own.
//
// A line "view" (only in a file with "roll" lines): the lines are not put into the map's graph. While a bot thinks, those it may use are in it, so
//   that its goals, routes and moves know them; for everybody else, and for what is planned for a team, the graph is the one without the file.
//   512 does nothing on such a map. Two more lines: "out <jump>": the only way off the place it starts from, so never closed to a bot there;
//   "cut <x y z> <fall>": a drop that bots refuse at its edge, left out for the bots that have the lines.
// bot_gapj_b = team 2's bits, for tests of one team against the other (-1 = as bot_gapj). A team without 4 plays as without the file.
//
// The bot stands in the start area while whole runs are simulated with gi.Pmove from its own state; the policy (gj_cmd) has six
// numbers. A run starts only on a simulation that lands with a margin. The same policy then drives the bot, four 25 ms commands a
// frame, and the rest of the run is simulated again every frame: a run that no longer lands gets another plan, or the bot brakes on
// the roof while it still can; past that point it goes through with the best plan. Plans come in two forms: hops with air strafing, and a
// plain run with one jump at the edge. A bot that comes in running looks for a plan on the move first. From start to landing the executor owns the bot (BOTLIB_Think returns after it): several other owners write the velocity.
#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"
#include <time.h>

#define GJ_MAX		64
#define GJ_SUB		4
#define GJ_STEPS	170		// 4.25 s
#define GJ_BUDGET	16		// simulations a frame while looking for a plan
#define GJ_WON		16
#define GJ_MAXP	255
#define GJ_DEEP		200.f	// a hole: no floor within this under the lower end
#define GJ_FALL		260.f	// the guard: a fall of more than this
#define GJ_DEAD_MAX	0.025f
#define GJ_HUNG		8		// s after the take-off: caught somewhere (along a ladder a body moves 6 u/s)
#define GJ_BLOCKED	4		// s of a run without a take-off: somebody stands in the way
#define GJ_FREE_MARGIN	0.25f	// s, as LEG_MARGIN
#define GJ_FREE_PART	0.6f	// of the price's seconds, which hold the look for a plan from standing; the plan's own time is checked before the run
#define GJ_LONGEST	25		// s for all of it
#define GJ_ALIAS	32
#define GJ_LINE_S	3		// s to line up at a sill
#define GJ_QUEUE_S	1.2f	// s to wait for a mate in the way
#define GJ_PAST		32.f	// word "past": this far beyond the take-off point is the other side (a hull rests up to 16 u over an edge)
#define GJ_HOLD_DMG	50.f	// word "hold": flat gaps may be taken the ordinary way, big falls not
#define GJ_OPEN_S	3.f		// s after the go: the way out is still the countdown's
#define GJ_GROUP	1000	// from here on: a jump that is its own group
#define GJ_MASK		(MASK_PLAYERSOLID & ~CONTENTS_MONSTER)	// mates move on: not planned around

typedef struct
{
	vec3_t start, take, land;
	float srad, lyaw, ldepth, lwidth, share_cd, share_live, dmg;
	int tries, from, to;
} gj_jump_t;

typedef struct
{
	short d;	// commands of running before the first jump
	float h;	// degrees off the bearing before the strafe side changes
	float s;	// the run's aim: u beside the take-off point
	float g;	// the air angle, times the one that gains most (below 1 nothing is gained at all, above it turns more and gains less)
	float a;	// the last flight's aim: u beside the landing's centre
	short f;	// last flight: 0 strafe, 1 coast, 2 brake
	short s0;	// first strafe side
	short m;	// 1 = plain: one jump, at the edge
	float c;	// plain: u before the take-off point where the run turns to the landing
	float e;	// plain: u of floor left at the jump
} gj_plan_t;

typedef struct
{
	int t;
	short side;
	qboolean prev_up, last, flew;
	float view;
} gj_pol_t;

enum { GJ_OFF, GJ_SEARCH, GJ_RUN, GJ_BRAKE, GJ_WALK, GJ_LINE, GJ_OVER };
typedef struct
{
	int phase, k, t0, last_frame, cand, wait_until;
	gj_plan_t plan, best;
	float best_m, take_v;
	gj_pol_t pol;
	int hp0, replans, air_t0;
	int hp1, shot;	// bit 8: health and velocity as the last command left them; shots took health (more than bleeding does) or pushed
	qboolean fell;	// ... this frame's commands landed, the loss after them is the fall's
	vec3_t v1;
	int roll_round[GJ_MAX], avoid_until[GJ_MAX], late_round[GJ_MAX];
	int best_n;	// steps of the best plan until it lands
	qboolean relied;	// begun as a free fall
	qboolean abort, moving, walked, from_move, first;	// first = the run is on its first plan
	int stops, find_t0;	// runs stopped and begun again; when this search began
	float in_v;
	int queued;	// frames spent behind a mate at a sill
	float over_v, view;
} gj_bot_t;

// The opening of a "sill" jump, along the line start -> landing
typedef struct
{
	qboolean word, ok;
	float ux, uy, len;
	float face, back;	// where the wall stops a body, from the start and from the landing
	float half;			// free to each side of the line
} gj_sill_t;

static gj_jump_t gj[GJ_MAX];
static int gj_n;
static char gj_map[MAX_QPATH];
static gj_bot_t gj_bot[MAX_EDICTS];
SEAT_STATE(gj_bot, 0)
static float gj_own[GJ_MAX][GJ_MAXP + 1];	// 0 = not known, else the share + 1
static gj_plan_t gj_won[GJ_MAX][2][GJ_WON];	// [from standing, from the move]
#define GJ_SHUTS	32
static float gj_shut[GJ_SHUTS][6];
static qboolean gj_shut_one[GJ_SHUTS];
static int gj_nshut;
#define GJ_ALONG_S	0.8f
#define GJ_ALONG	150.f	// u beyond the landing's middle, the time is for these
static struct { int until, k; } gj_walk[MAX_EDICTS];
SEAT_STATE(gj_walk, 0)
static qboolean gj_keep;	// the file has a line "keep"
static qboolean gj_rungs_word;	// the file has a line "rungs"
static qboolean gj_timed;	// the file has a line "timed"
static qboolean gj_hold;	// ... "hold"
static qboolean gj_follow;	// ... "follow"
static qboolean gj_past_at[GJ_MAX];	// "past" with this jump's number
static qboolean gj_hold_at[GJ_MAX];	// ... "hold" with this jump's number
static int gj_held;
static struct { int t0, k, deaths; vec3_t at; } gj_hs[MAX_CLIENTS + 1];	// bit 8: what a held bot does next
SEAT_STATE(gj_hs, 0)
static struct { qboolean ok, stand, ladder, twice, step, rim; float t, miss, back, dead, along; } gj_price[GJ_MAX];
static struct { int at, health, enemy, landing, mate, place; } gj_no[GJ_MAX];	// links reached, and not taken because of
static gj_sill_t gj_sill[GJ_MAX];
static struct { int from, to, k; } gj_alias[GJ_ALIAS];	// the nav's own links through a sill's opening
static int gj_alias_n;
static int gj_group[GJ_MAX];	// "roll": 0 = every bot has the link
static unsigned gj_salt;	// this match's
static int gj_round, gj_lca;
static int gj_won_n[GJ_MAX][2], gj_last_start[GJ_MAX];
static struct { int rolls, search, noplan, runs, stops, aborts, jumps, landed, missed, hurt, died; } gj_c[GJ_MAX];
static unsigned gj_seed = 195;
static double gj_ms, gj_ms_max;	// CPU time of the simulations in one bot's frame
static int gj_ms_n;
static edict_t *gj_pass;
static qboolean gj_rung;	// the last gj_cmd climbs: the lockout below would hide the ladder from Pmove
static float gj_bump[3];	// a disturbed copy: u aside, u/s along, u/s aside
static cvar_t *bot_gapj, *bot_gapj_dir, *bot_gapj_b;
static qboolean gj_view;	// the file has a line "view"
#define GJ_CUTS	8
static struct { float at[3], fall; } gj_cut[GJ_CUTS];
static int gj_ncut;
#define GJ_TOPS	8
#define GJ_TOP	48.f
static vec3_t gj_top[GJ_TOPS];
static int gj_ntop;
#define GJ_OUTS	4
static byte gj_outset[GJ_OUTS][MAX_PNODES], *gj_out[GJ_MAX];	// "out": the nodes this jump alone leads away from
static int gj_nout;
static int gj_ways[3][3];	// "view": route requests by team, [1] = found a way, [2] = none, asked with a hurt leg (no jump before the bandage)
static int gj_goals[3][2];	// once a second and bot: its goal, [1] = can be reached
static int gj_changed;		// turns that added or removed a link where the lines start

static int gj_bits(void)
{
	if (!bot_gapj)
	{
		bot_gapj = gi.cvar("bot_gapj", "0", 0);
		bot_gapj_dir = gi.cvar("bot_gapj_dir", "", 0);
		bot_gapj_b = gi.cvar("bot_gapj_b", "-1", 0);
	}
	const int all = (int)bot_gapj->value | (bot_gapj_b->value >= 0.f ? (int)bot_gapj_b->value : 0);
	return gj_view || gj_keep ? all & ~512 : all;
}

// Does this bot's team have the lines?
static qboolean gj_team(const edict_t *ent)
{
	const int bits = gj_bits();
	return !gj_view || !ent || !ent->client || ((bot_gapj_b->value >= 0.f && ent->client->resp.team == TEAM2 ? (int)bot_gapj_b->value : (int)bot_gapj->value) & bits & 4);
}

// its own numbers: the game's rand() stays as it is without the switch
static float gj_rand(void)
{
	gj_seed = gj_seed * 1103515245u + 12345u;
	return ((gj_seed >> 16) & 0x7fff) / 32768.f;
}

static trace_t q_gameabi gj_trace(const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end)
{
	return gi.trace(start, mins, maxs, end, gj_pass, GJ_MASK);
}

static qboolean gj_floor(float x, float y, float z, float down)
{
	vec3_t a = { x, y, z + 1.f }, b = { x, y, z - down };
	trace_t tr = gj_trace(a, tv(-16, -16, -24), tv(16, 16, 32), b);
	return !tr.startsolid && tr.fraction < 1.f && tr.plane.normal[2] >= 0.7f;
}

// A "ladder" jump ends over a ladder: in the air with it in front
static qboolean gj_rungs(const gj_jump_t *j, const vec3_t o)
{
	if (o[2] > j->land[2] + 16.f)	// high enough: over to the landing
		return false;
	const float r = DEG2RAD(j->lyaw);
	vec3_t a = { o[0], o[1], o[2] }, b = { o[0] + 2.f * cosf(r), o[1] + 2.f * sinf(r), o[2] };
	trace_t tr = gi.trace(a, tv(-16, -16, -24), tv(16, 16, 32), b, gj_pass, GJ_MASK);
	return tr.fraction < 1.f && (tr.contents & CONTENTS_LADDER);
}

// On the rungs with something overhead: the nearest place along the ladder where the way up is free, 1 right, -1 left, 0 = none needed
static int gj_rung_side(const gj_jump_t *j, const vec3_t o)
{
	const float r = DEG2RAD(j->lyaw);
	for (int d = 0; d <= 64; d += 8)
		for (int i = -1; i <= 1; i += 2)
		{
			vec3_t a = { o[0] + i * d * sinf(r), o[1] - i * d * cosf(r), o[2] }, b = { a[0], a[1], a[2] + 24.f };
			const float wx = 16.f + 2.f * fabsf(sinf(r)), wy = 16.f + 2.f * fabsf(cosf(r));	// 2 u clear on both sides: an edge just touched still holds
			trace_t tr = gj_trace(a, tv(-wx, -wy, -24), tv(wx, wy, 32), b);
			if (!tr.startsolid && tr.fraction == 1.f && gj_rungs(j, a))
				return d ? i : 0;
		}
	return 0;
}

// The policy: one 25 ms command from the state. Simulation and live run call the same code
static void gj_cmd(const gj_jump_t *j, const gj_plan_t *p, gj_pol_t *s, const vec3_t o, const vec3_t v, qboolean ground, usercmd_t *c)
{
	const float dt = 0.025f, ms = 300.f;
	const float sp = sqrtf(v[0] * v[0] + v[1] * v[1]);
	qboolean up = false;
	if (p->m)
	{
		const float l = sp * dt + p->e;
		if (ground && sp > 150.f && !s->prev_up && !gj_floor(o[0] + v[0] / sp * l, o[1] + v[1] / sp * l, o[2], 24.f))
			up = s->last = s->flew = true;
	}
	else if (ground && s->t >= p->d && !s->prev_up)
	{
		up = true;
		s->last = gj_price[j - gj].step || (gj_price[j - gj].twice ? s->flew : !gj_floor(o[0] + v[0] * 0.66f, o[1] + v[1] * 0.66f, o[2], 40.f));
		s->flew = true;
	}
	vec3_t aim;
	float bear;
	const float tx = j->take[0] - o[0], ty = j->take[1] - o[1];
	if (s->last || (p->m && tx * tx + ty * ty < p->c * p->c))
	{
		const float r = DEG2RAD(j->lyaw);
		aim[0] = j->land[0] - p->a * sinf(r);
		aim[1] = j->land[1] + p->a * cosf(r);
	}
	else
	{
		const float r = atan2f(j->take[1] - j->start[1], j->take[0] - j->start[0]);
		aim[0] = j->take[0] - p->s * sinf(r);
		aim[1] = j->take[1] + p->s * cosf(r);
	}
	const float dx = aim[0] - o[0], dy = aim[1] - o[1];
	const float head = sp > 20.f ? RAD2DEG(atan2f(v[1], v[0])) : RAD2DEG(atan2f(dy, dx));
	bear = dx * dx + dy * dy > 64.f * 64.f ? RAD2DEG(atan2f(dy, dx)) : head;
	const float dev = remainderf(bear - head, 360.f);
	if (dev > p->h)
		s->side = 1;
	else if (dev < -p->h)
		s->side = -1;
	float wish = bear, mag = 1.f;
	const qboolean air = !ground || up;
	const float s2 = air ? sp : fmaxf(0.f, sp - fmaxf(sp, 100.f) * 6.f * dt);
	const float cs = s2 > 1.f ? (ms - (air ? 1.f : 10.f) * dt * ms) / s2 : 2.f;
	if (cs < 1.f && s2 > 200.f && (!p->m || (air && fabsf(dev) < 25.f)))
		wish = head + s->side * RAD2DEG(acosf(cs)) * p->g;
	if (s->last && air && !up && p->f)
	{
		if (p->f == 1)
			mag = 0.f;
		else
			wish = head + 180.f;
	}
	// the view as people hold it: forward and one side key, so it looks 45 degrees beside the wish, near the way it flies
	const float want = sp > 100.f && p->f != 2 ? remainderf(wish - s->side * 45.f, 360.f) : bear;
	s->view = remainderf(s->view + 0.35f * remainderf(want - s->view, 360.f), 360.f);
	const qboolean rungs = s->last && air && !up && gj_price[j - gj].ladder && gj_rungs(j, o);
	if (rungs)
	{
		wish = s->view = j->lyaw;	// the game takes a ladder by the view
		mag = 1.f;
		gj_rung = true;
	}
	const float rel = DEG2RAD(wish - s->view);
	memset(c, 0, sizeof(*c));
	c->msec = 1000 / HZ / GJ_SUB;
	c->angles[YAW] = ANGLE2SHORT(s->view);
	c->forwardmove = (short)lroundf(mag * SPEED_RUN * cosf(rel));
	c->sidemove = (short)lroundf(-mag * SPEED_RUN * sinf(rel));
	c->upmove = up || rungs ? SPEED_RUN : 0;
	if (rungs)
		c->sidemove = (short)(gj_rung_side(j, o) * SPEED_RUN);
	s->prev_up = up;
	s->t++;
}

// Against the slide, on the ground
static void gj_brake(const vec3_t v, float view, usercmd_t *c)
{
	const float sp = sqrtf(v[0] * v[0] + v[1] * v[1]);
	memset(c, 0, sizeof(*c));
	c->msec = 1000 / HZ / GJ_SUB;
	c->angles[YAW] = ANGLE2SHORT(view);
	if (sp < 20.f)
		return;
	const float rel = atan2f(-v[1], -v[0]) - DEG2RAD(view), m = fminf(SPEED_RUN, sp * 4.f);
	c->forwardmove = (short)(m * cosf(rel));
	c->sidemove = (short)(-m * sinf(rel));
}

static void gj_pm_start(edict_t *self, pmove_t *pm)
{
	memset(pm, 0, sizeof(*pm));
	pm->s = self->client->ps.pmove;
	pm->s.pm_type = PM_NORMAL;
	pm->s.gravity = sv_gravity->value;
	VectorSet(pm->s.delta_angles, 0, 0, 0);
	for (int i = 0; i < 3; i++)
	{
		pm->s.origin[i] = self->s.origin[i] * 8;
		pm->s.velocity[i] = self->velocity[i] * 8;
	}
	pm->trace = gj_trace;
	pm->pointcontents = gi.pointcontents;
	gj_pass = self;
}

static void gj_step(pmove_t *pm, vec3_t o, vec3_t v)
{
	pm->s.pm_time = gj_rung ? 0 : pm->cmd.msec / 8;	// as live: clears the landing lockout
	gj_rung = false;
	pm->snapinitial = true;
	pm->numtouch = 0;
	gi.Pmove(pm);
	for (int i = 0; i < 3; i++)
	{
		o[i] = pm->s.origin[i] * 0.125f;
		v[i] = pm->s.velocity[i] * 0.125f;
	}
}

// Where on the landing: the distance to the nearest side of the rectangle (negative = outside)
static float gj_inside(const gj_jump_t *j, const vec3_t o)
{
	const float r = DEG2RAD(j->lyaw), dx = o[0] - j->land[0], dy = o[1] - j->land[1];
	const float a = dx * cosf(r) + dy * sinf(r), b = -dx * sinf(r) + dy * cosf(r);
	if (fabsf(o[2] - j->land[2]) > 24.f)
		return -999.f;
	float m = fminf(j->ldepth - fabsf(a), j->lwidth - fabsf(b));
	for (int i = 0; i < 12 && m > 0.f && !gj_price[j - gj].step; i++)
	{
		static const float d[] = { 8.f, 20.f, 36.f };
		if (!gj_floor(o[0] + (i % 4 == 0) * d[i / 4] - (i % 4 == 1) * d[i / 4], o[1] + (i % 4 == 2) * d[i / 4] - (i % 4 == 3) * d[i / 4], o[2] + 18.f, 40.f))
			return fminf(m, i / 4 ? d[i / 4 - 1] : 2.f);
	}
	return m;
}

static struct { const char *why; vec3_t to, end; float v, vm; int hops, n; } gj_dbg;

// P_FallingDamage's measure: the change in vertical speed from one frame's end to the next, a run up a slope after the landing included
static float gj_fall(float vz, float old, qboolean ground)
{
	const float d = old < 0.f && vz > old && !ground ? old : ground ? vz - old : 0.f;
	return d * d * 0.0001f;
}

// The rest of the run from the bot's own state. Returns the landing's margin in u, or below 0
static float gj_sim(edict_t *self, const gj_jump_t *j, const gj_plan_t *p, gj_pol_t s, int *lands)
{
	pmove_t pm;
	vec3_t o, v;
	gj_pm_start(self, &pm);
	VectorCopy(self->s.origin, o);
	VectorCopy(self->velocity, v);
	if (gj_bump[0] || gj_bump[1] || gj_bump[2])
	{
		const float sp = sqrtf(v[0] * v[0] + v[1] * v[1]), r = sp > 20.f ? atan2f(v[1], v[0]) : atan2f(j->take[1] - o[1], j->take[0] - o[0]);
		if (!gj_floor(o[0] - gj_bump[0] * sinf(r), o[1] + gj_bump[0] * cosf(r), o[2], 24.f))
			return 0.f;	// no such copy: a wall or the edge
		o[0] -= gj_bump[0] * sinf(r);
		o[1] += gj_bump[0] * cosf(r);
		v[0] += gj_bump[1] * cosf(r) - gj_bump[2] * sinf(r);
		v[1] += gj_bump[1] * sinf(r) + gj_bump[2] * cosf(r);
		for (int i = 0; i < 2; i++)
		{
			pm.s.origin[i] = o[i] * 8;
			pm.s.velocity[i] = v[i] * 8;
		}
	}
	const float low = fminf(j->start[2], j->land[2]) - 48.f;
	float edge = 40.f, vf = v[2], dl = 0.f;
	*lands = 0;
	gj_dbg.why = "steps";
	gj_dbg.hops = 0;
	for (int n = 0; n < GJ_STEPS; n++)
	{
		const qboolean ground = (pm.s.pm_flags & PMF_ON_GROUND) != 0;
		if (ground && s.last)
		{
			const float m = gj_inside(j, o);
			gj_dbg.why = "beside";
			VectorCopy(o, gj_dbg.end);
			gj_dbg.n = n;
			if (m < 0.f)
				return -1.f;
			gj_dbg.why = "lands";
			for (int b = 0; b < 16; b++)
			{
				if ((n + b) % 4 == 0)
				{
					dl = fmaxf(dl, gj_fall(v[2], vf, (pm.s.pm_flags & PMF_ON_GROUND) != 0));
					vf = v[2];
				}
				gj_brake(v, s.view, &pm.cmd);
				gj_step(&pm, o, v);
			}
			if (dl > 30.f && j->dmg < fmaxf(1.f, (float)(int)((dl - 30.f) / 2.f)) * 10.f)
				return -1.f;
			if (!(pm.s.pm_flags & PMF_ON_GROUND) || fabsf(o[2] - j->land[2]) > 24.f)
				return -1.f;
			*lands = n;
			return fminf(m, edge);
		}
		const qboolean was = s.last;
		gj_cmd(j, p, &s, o, v, ground, &pm.cmd);
		gj_dbg.hops += pm.cmd.upmove > 0;
		if (s.last && !was)
		{
			VectorCopy(o, gj_dbg.to);
			gj_dbg.v = sqrtf(v[0] * v[0] + v[1] * v[1]);
			// floor left ahead of the feet at the last take-off
			const float sp = fmaxf(1.f, sqrtf(v[0] * v[0] + v[1] * v[1]));
			edge = gj_floor(o[0] + v[0] / sp * 16.f, o[1] + v[1] / sp * 16.f, o[2], 24.f) ? 40.f : 16.f;
		}
		if (n % 4 == 0)
		{
			dl = fmaxf(dl, gj_fall(v[2], vf, ground));
			vf = v[2];
		}
		gj_step(&pm, o, v);
		if (o[2] < low || pm.waterlevel > 0)
		{
			gj_dbg.why = s.last ? "fell" : "fell, no last jump";
			VectorCopy(o, gj_dbg.end);
			gj_dbg.n = n;
			return -1.f;
		}
	}
	return -1.f;
}

// The n-th plan to try: drawn, so bots take different lines; every second one is a plan that landed before, as it was or a little changed
static qboolean gj_cand(int k, int n, qboolean moving, gj_plan_t *p)
{
	static const float hs[] = { 6, 10, 15 };
	const int w = gj_won_n[k][moving];
	if (n >= 640)
		return false;
	if (w && (n & 1))
	{
		*p = gj_won[k][moving][(int)(gj_rand() * w)];
		if (n > 2 * GJ_WON)
		{
			p->d = max(0, p->d + (int)(gj_rand() * 5) - 2);
			p->s += (gj_rand() - 0.5f) * 40.f;
			p->a += (gj_rand() - 0.5f) * 40.f;
			p->c = fmaxf(0.f, p->c + (gj_rand() - 0.5f) * 40.f);
			p->e = Q_clipf(p->e + (gj_rand() - 0.5f) * 8.f, 0.f, 14.f);
		}
		return true;
	}
	p->m = !gj_price[k].twice && gj_rand() < 0.6f;
	p->c = gj_rand() * 120.f;
	p->e = gj_rand() * 14.f;
	p->d = moving ? (int)(gj_rand() * 16) : 4 + (int)(gj_rand() * 24);
	p->s0 = gj_rand() < 0.5f ? -1 : 1;
	p->s = (gj_rand() - 0.5f) * 160.f;
	p->h = hs[(int)(gj_rand() * 3)];
	p->g = 1.f + 0.25f * gj_rand();
	p->a = (gj_rand() - 0.5f) * fmaxf(0.f, gj[k].lwidth - 60.f);
	p->f = 0;
	return true;
}

static void gj_win(int k, qboolean moving, const gj_plan_t *p)
{
	int *n = &gj_won_n[k][moving];
	gj_won[k][moving][*n < GJ_WON ? (*n)++ : (int)(gj_rand() * GJ_WON)] = *p;
	if (gj_bits() & 8)
		gi.dprintf("GAPJ plan %d %d %d %.0f %.0f %.2f %.0f %d %d %d %.0f %.1f\n", k, moving, p->d, p->h, p->s, p->g, p->a, p->f, p->s0, p->m, p->c, p->e);
}

// Another plan for the rest of the run
static float gj_replan(edict_t *self, const gj_jump_t *j, gj_bot_t *b)
{
	static const float hs[] = { 3, 6, 10, 15 }, off[] = { 0, 40, -40, 80, -80, 120, -120 }, gs[] = { 1.f, 1.12f, 1.25f };
	gj_plan_t q, best = b->plan;
	float bm = -1.f;
	int l;
	for (int i = 0; i < 4 * 7 * 3 && bm < 24.f; i++)
	{
		q = b->plan;
		q.h = hs[i % 4];
		if (q.m && !b->pol.last)
		{
			q.c = b->plan.c + (i % 4) * 25.f - 25.f;
			q.a = off[i / 4 % 7] * 0.5f;
			q.e = i / 28 * 7.f;
		}
		else if (b->pol.last)
		{
			q.a = off[i / 4 % 7];
			q.f = i / 28;
		}
		else
		{
			q.s = off[i / 4 % 7];
			q.g = gs[i / 28];
		}
		const float m = gj_sim(self, j, &q, b->pol, &l);
		if (m > bm)
		{
			bm = m;
			best = q;
		}
	}
	b->plan = best;
	b->replans++;
	return bm;
}

// A run at the take-off point without a jump, as a bot does that has no plan yet
static void gj_go(const float *to, const vec3_t o, float view, float speed, usercmd_t *c)
{
	const float rel = atan2f(to[1] - o[1], to[0] - o[0]) - DEG2RAD(view);
	memset(c, 0, sizeof(*c));
	c->msec = 1000 / HZ / GJ_SUB;
	c->angles[YAW] = ANGLE2SHORT(view);
	c->forwardmove = (short)(speed * cosf(rel));
	c->sidemove = (short)(-speed * sinf(rel));
}

// Would the bot still stand on this roof if it braked after this frame? go = the frame is a run at the take-off point
static qboolean gj_stop_ok(edict_t *self, const gj_jump_t *j, qboolean go)
{
	pmove_t pm;
	vec3_t o, v;
	gj_pm_start(self, &pm);
	VectorCopy(self->s.origin, o);
	VectorCopy(self->velocity, v);
	for (int i = 0; i < 28; i++)
	{
		if (go && i < GJ_SUB)
			gj_go(j->take, o, self->client->ps.viewangles[YAW], SPEED_RUN, &pm.cmd);
		else
			gj_brake(v, self->client->ps.viewangles[YAW], &pm.cmd);
		gj_step(&pm, o, v);
		if (o[2] < self->s.origin[2] - 40.f)
			return false;
	}
	return (pm.s.pm_flags & PMF_ON_GROUND) != 0;
}

// The plan in disturbed copies of the bot's state
static qboolean gj_firm(edict_t *self, const gj_jump_t *j, const gj_plan_t *p, const gj_pol_t *s)
{
	static const float t[4][3] = { { 8, 15, 0 }, { -8, 15, 0 }, { 8, -15, 0 }, { -8, -15, 0 } };
	qboolean ok = true;
	int l;
	for (int i = 0; i < 4 && ok; i++)
	{
		VectorCopy(t[i], gj_bump);
		ok = gj_sim(self, j, p, *s, &l) >= 0.f;
	}
	VectorClear(gj_bump);
	return ok;
}

static int gj_near(const vec3_t p, float rad)
{
	int best = INVALID;
	float bd = rad;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type == NODE_LADDER || nodes[i].type == NODE_POI_LOOKAT || fabsf(nodes[i].origin[2] - p[2]) > 24.f)
			continue;
		const float d = VectorDistanceXY(nodes[i].origin, (float *)p);
		if (d < bd)
		{
			bd = d;
			best = i;
		}
	}
	return best;
}

static int gj_close_holes(void);
static int gj_close_traps(void);

static qboolean gj_clear(const vec3_t a, const vec3_t b)
{
	const trace_t tr = gi.trace(a, tv(-16, -16, -24), tv(16, 16, 32), b, NULL, MASK_PLAYERSOLID);
	return !tr.startsolid && tr.fraction == 1.f;
}

static void gj_at(const gj_jump_t *j, const gj_sill_t *w, float along, float aside, float z, vec3_t p)
{
	VectorSet(p, j->start[0] + along * w->ux - aside * w->uy, j->start[1] + along * w->uy + aside * w->ux, z);
}

// The wall's two faces and the opening's width on the line of jump k
static void gj_view_links(void);

static void gj_sill_find(int k)
{
	const gj_jump_t *j = &gj[k];
	gj_sill_t *w = &gj_sill[k];
	const float dx = j->land[0] - j->start[0], dy = j->land[1] - j->start[1];
	vec3_t a, b;
	w->ok = false;
	w->len = hypotf(dx, dy);
	if (w->len < 32.f || j->dmg > 0.f)	// nothing here looks at the price of a fall
		return;
	w->ux = dx / w->len;
	w->uy = dy / w->len;
	gj_at(j, w, 0.f, 0.f, j->start[2] + 1.f, a);
	gj_at(j, w, w->len, 0.f, j->start[2] + 1.f, b);
	const trace_t t1 = gi.trace(a, tv(-16, -16, -24), tv(16, 16, 32), b, NULL, MASK_PLAYERSOLID);
	gj_at(j, w, w->len, 0.f, j->land[2] + 1.f, a);
	gj_at(j, w, 0.f, 0.f, j->land[2] + 1.f, b);
	const trace_t t2 = gi.trace(a, tv(-16, -16, -24), tv(16, 16, 32), b, NULL, MASK_PLAYERSOLID);
	if (t1.startsolid || t2.startsolid || t1.fraction == 1.f || t2.fraction == 1.f)
		return;
	w->face = t1.fraction * w->len;
	w->back = w->len - t2.fraction * w->len;
	if (w->back < w->face)
		return;
	for (float up = 8.f; up <= 44.f; up += 2.f)
	{
		gj_at(j, w, w->face - 1.f, 0.f, j->start[2] + up, a);
		gj_at(j, w, w->back + 1.f, 0.f, j->start[2] + up, b);
		if (!gj_clear(a, b))
			continue;
		for (w->half = 0.f; w->half < 32.f; w->half += 1.f)
		{
			vec3_t c, d;
			gj_at(j, w, (w->face + w->back) * 0.5f, -w->half - 1.f, j->start[2] + up, c);
			gj_at(j, w, (w->face + w->back) * 0.5f, w->half + 1.f, j->start[2] + up, d);
			if (!gj_clear(c, c) || !gj_clear(d, d))
				break;
		}
		w->ok = w->half >= 6.f;
		return;
	}
}

// The nearest node on this side of the wall
static int gj_side(const vec3_t p, float rad)
{
	int best = INVALID;
	float bd = rad;
	const vec3_t a = { p[0], p[1], p[2] + 18.f };
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type == NODE_LADDER || nodes[i].type == NODE_POI_LOOKAT || fabsf(nodes[i].origin[2] - p[2]) > 24.f)
			continue;
		const float d = VectorDistanceXY(nodes[i].origin, (float *)p);
		const vec3_t b = { nodes[i].origin[0], nodes[i].origin[1], a[2] };
		if (d < bd && gj_clear(a, b))
		{
			bd = d;
			best = i;
		}
	}
	return best;
}

static qboolean gj_has_link(int a, int b)
{
	for (int l = 0; l < nodes[a].num_links; l++)
		if (nodes[a].links[l].targetNode == b)
			return true;
	return false;
}

// The nav's own links from one side of the opening to the other
static void gj_sill_alias(int k)
{
	const gj_jump_t *j = &gj[k];
	const vec3_t a = { j->start[0], j->start[1], j->start[2] + 18.f }, b = { j->land[0], j->land[1], j->land[2] + 18.f };
	for (int i = 0; i < numnodes; i++)
	{
		const vec3_t p = { nodes[i].origin[0], nodes[i].origin[1], a[2] };
		if (!nodes[i].inuse || fabsf(nodes[i].origin[2] - j->start[2]) > 24.f || VectorDistanceXY(nodes[i].origin, (float *)j->start) > 128.f || !gj_clear(a, p))
			continue;
		for (int l = 0; l < nodes[i].num_links; l++)
		{
			const int t = nodes[i].links[l].targetNode;
			if (t < 0 || t >= numnodes || (i == j->from && t == j->to) || nodes[i].links[l].targetNodeType == NODE_POI_LOOKAT || fabsf(nodes[t].origin[2] - j->land[2]) > 24.f ||
				VectorDistanceXY(nodes[t].origin, (float *)j->land) > 128.f)
				continue;
			const vec3_t q = { nodes[t].origin[0], nodes[t].origin[1], b[2] };
			if (gj_alias_n == GJ_ALIAS || !gj_clear(b, q) || gj_clear(p, q))
				continue;
			gj_alias[gj_alias_n].from = i;
			gj_alias[gj_alias_n].to = t;
			gj_alias[gj_alias_n++].k = k;
		}
	}
}

static qboolean gj_sane(const float *v, int n, float most)
{
	for (int i = 0; i < n; i++)
		if (!(fabsf(v[i]) <= most))	// not a number is caught too
			return false;
	return true;
}

// After the nav and its other links (botlib_nodes.c)
qboolean BOTLIB_GapRungs(void)
{
	return gj_rungs_word && gj_n && !strcmp(gj_map, level.mapname);
}

// The node right at a place, a ladder's too, else the nearest
static int gj_shut_node(const float *p)
{
	for (int i = 0; i < numnodes; i++)
		if (nodes[i].inuse && nodes[i].type != NODE_POI_LOOKAT && fabsf(nodes[i].origin[2] - p[2]) <= 1.f && VectorDistanceXY(nodes[i].origin, (float *)p) <= 1.f)
			return i;
	return gj_near(p, 32.f);
}

static void gj_shut_links(int i)
{
	const int a = gj_shut_node(gj_shut[i]), b = gj_shut_node(gj_shut[i] + 3);
	int n = 0;
	for (int s = 0; s < (gj_shut_one[i] ? 1 : 2) && a != INVALID && b != INVALID; s++)
	{
		const int f = s ? b : a, t = s ? a : b;
		for (int l = 0; l < nodes[f].num_links; l++)
			if (nodes[f].links[l].targetNode == t)
			{
				BOTLIB_HUMAN_RemoveLink(f, l--);
				n++;
			}
	}
	if (!n)
		gi.dprintf("GAPJ ERROR shut %d: no link there\n", i);
	else if (gj_bits() & 8)
		Com_Printf("GAPJ shut %d node %d - %d, %d links\n", i, a, b, n);
}

void BOTLIB_GapLinks(void)
{
	BOTLIB_GapViewSet(0);
	gj_n = 0;
	gj_timed = gj_hold = gj_view = gj_follow = gj_keep = false;
	memset(gj_hold_at, 0, sizeof(gj_hold_at));
	memset(gj_past_at, 0, sizeof(gj_past_at));
	memset(gj_hs, 0, sizeof(gj_hs));
	gj_ncut = gj_ntop = 0;
	Q_strlcpy(gj_map, level.mapname, sizeof(gj_map));
	if (!(gj_bits() & 3) || !bot_gapj_dir->string[0])
		return;
	memset(gj_bot, 0, sizeof(gj_bot));
	memset(gj_won_n, 0, sizeof(gj_won_n));
	memset(gj_c, 0, sizeof(gj_c));
	memset(gj_own, 0, sizeof(gj_own));
	gj_nshut = 0;
	gj_rungs_word = false;
	memset(gj_walk, 0, sizeof(gj_walk));
	memset(gj_price, 0, sizeof(gj_price));
	memset(gj_sill, 0, sizeof(gj_sill));
	gj_alias_n = 0;
	memset(gj_group, 0, sizeof(gj_group));
	memset(gj_out, 0, sizeof(gj_out));
	memset(gj_outset, 0, sizeof(gj_outset));
	gj_nout = 0;
	memset(gj_ways, 0, sizeof(gj_ways));
	memset(gj_goals, 0, sizeof(gj_goals));
	gj_changed = 0;
	gj_round = gj_lca = 0;
	memset(gj_no, 0, sizeof(gj_no));
	char path[MAX_OSPATH + MAX_QPATH + 8], line[256];
	Q_snprintf(path, sizeof(path), "%s/%s.gapj", bot_gapj_dir->string, level.mapname);
	FILE *f = fopen(path, "r");
	if (!f)
		return;
	int links = 0, own = 0;
	qboolean whole = false, bad = false;
	while (!bad && !whole && fgets(line, sizeof(line), f))
	{
		if (line[0] == '#' || line[0] == '\n' || line[0] == '\r')
			continue;
		if (!strncmp(line, "end", 3))
		{
			whole = true;
			continue;
		}
		if (!strncmp(line, "view", 4))
		{
			gj_view = true;
			continue;
		}
		if (!strncmp(line, "hold", 4))
		{
			char *p = line + 4, *e;
			qboolean any = false;
			for (long v = strtol(p, &e, 10); e != p; p = e, v = strtol(p, &e, 10))
			{
				any = true;
				if (v >= 0 && v < GJ_MAX)
					gj_hold_at[v] = true;
				else
					gi.dprintf("GAPJ ERROR hold: no jump %ld\n", v);
			}
			if (!any)
				gj_hold = true;
			continue;
		}
		if (!strncmp(line, "keep", 4))
		{
			gj_keep = true;
			continue;
		}
		if (!strncmp(line, "follow", 6))
		{
			gj_follow = true;
			continue;
		}
		if (!strncmp(line, "past", 4))
		{
			char *p = line + 4, *e;
			for (long v = strtol(p, &e, 10); e != p; p = e, v = strtol(p, &e, 10))
			{
				if (v >= 0 && v < GJ_MAX)
					gj_past_at[v] = true;
				else
					gi.dprintf("GAPJ ERROR past: no jump %ld\n", v);
			}
			continue;
		}
		float sv[6];
		if (sscanf(line, "shut %f %f %f %f %f %f", &sv[0], &sv[1], &sv[2], &sv[3], &sv[4], &sv[5]) == 6)
		{
			bad = gj_nshut == GJ_SHUTS || !gj_sane(sv, 6, 16384.f);
			if (!bad)
			{
				gj_shut_one[gj_nshut] = strstr(line, " one") != NULL;
				memcpy(gj_shut[gj_nshut++], sv, sizeof(sv));
			}
			continue;
		}
		if (!strncmp(line, "rungs", 5))
		{
			gj_rungs_word = true;
			continue;
		}
		if (!strncmp(line, "timed", 5))
		{
			gj_timed = true;
			continue;
		}
		if (gj_n == GJ_MAX)
		{
			bad = true;
			continue;
		}
		gj_jump_t *j = &gj[gj_n];
		memset(j, 0, sizeof(*j));
		char id[64];
		int k;
		float sh;
		gj_plan_t q;
		int mv, q1, q2, q3, q4;
		memset(&q, 0, sizeof(q));
		if (sscanf(line, "plan %d %d %d %f %f %f %f %d %d %d %f %f", &k, &mv, &q1, &q.h, &q.s, &q.g, &q.a, &q2, &q3, &q4, &q.c, &q.e) == 12)
		{
			bad = !gj_sane(&q.h, 4, 360.f) || !gj_sane(&q.c, 2, 1000.f) || abs(q1) > GJ_STEPS;
			if (k >= 0 && k < GJ_MAX && gj_won_n[k][mv != 0] < GJ_WON)
			{
				q.d = q1;
				q.f = q2;
				q.s0 = q3;
				q.m = q4;
				gj_won[k][mv != 0][gj_won_n[k][mv != 0]++] = q;
			}
			continue;
		}
		float ct, cm, cb, cd;
		if (sscanf(line, "cost %d %f %f %f %f", &k, &ct, &cm, &cb, &cd) == 5)
		{
			if (!(ct >= 0.f && ct < 60.f && cm >= 0.f && cm <= 1.f && cb >= 0.f && cb < 20000.f && cd >= 0.f && cd <= 1.f))
			{
				bad = true;
				continue;
			}
			if (k >= 0 && k < GJ_MAX)
			{
				gj_price[k].ok = cd <= GJ_DEAD_MAX;
				gj_price[k].t = ct;
				gj_price[k].miss = cm;
				gj_price[k].back = cb;
				gj_price[k].dead = cd;
			}
			continue;
		}
		if (sscanf(line, "ladder %d", &k) == 1)
		{
			if (k >= 0 && k < GJ_MAX)
				gj_price[k].ladder = true;
			continue;
		}
		if (sscanf(line, "rim %d", &k) == 1)
		{
			if (k >= 0 && k < GJ_MAX)
				gj_price[k].rim = true;
			continue;
		}
		if (sscanf(line, "sill %d", &k) == 1)
		{
			if (k >= 0 && k < GJ_MAX)
				gj_sill[k].word = true;
			continue;
		}
		if (sscanf(line, "out %d", &k) == 1)
		{
			bad = k < 0 || k >= GJ_MAX || gj_nout == GJ_OUTS || gj_out[k];
			if (!bad)
				gj_out[k] = gj_outset[gj_nout++];
			continue;
		}
		float cu[4];
		if (sscanf(line, "cut %f %f %f %f", &cu[0], &cu[1], &cu[2], &cu[3]) == 4)
		{
			bad = gj_ncut == GJ_CUTS || !gj_sane(cu, 4, 16384.f);
			if (!bad)
			{
				VectorCopy(cu, gj_cut[gj_ncut].at);
				gj_cut[gj_ncut++].fall = cu[3];
			}
			continue;
		}
		if (sscanf(line, "top %f %f %f", &cu[0], &cu[1], &cu[2]) == 3)
		{
			bad = gj_ntop == GJ_TOPS || !gj_sane(cu, 3, 16384.f);
			if (!bad)
			{
				VectorCopy(cu, gj_top[gj_ntop]);	// a macro: no ++ in here
				gj_ntop++;
			}
			continue;
		}
		int gr = 0;
		const int nr = sscanf(line, "roll %d %d", &k, &gr);
		if (nr >= 1)
		{
			bad = k < 0 || k >= GJ_MAX || (nr == 2 && (gr < 1 || gr >= GJ_GROUP));
			if (!bad)
				gj_group[k] = nr == 2 ? gr : GJ_GROUP + k;
			continue;
		}
		if (sscanf(line, "stand %d", &k) == 1)
		{
			if (k >= 0 && k < GJ_MAX)
				gj_price[k].stand = true;
			continue;
		}
		float along = GJ_ALONG;
		if (sscanf(line, "step %d %f", &k, &along) >= 1)
		{
			if (k >= 0 && k < GJ_MAX)
			{
				gj_price[k].step = true;
				gj_price[k].along = Q_clipf(along, 0.f, 600.f);
			}
			continue;
		}
		if (sscanf(line, "twice %d", &k) == 1)
		{
			if (k >= 0 && k < GJ_MAX)
				gj_price[k].twice = true;
			continue;
		}
		if (sscanf(line, "own %d %63s %f", &k, id, &sh) == 3)
		{
			const int p = BOTLIB_PERSONA_Find(id);
			if (k >= 0 && k < GJ_MAX && p > 0 && p <= GJ_MAXP)
			{
				gj_own[k][p] = 1.f + Q_clipf(sh, 0.f, 1.f);
				own++;
			}
			continue;
		}
		if (sscanf(line, "%f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %d", &j->start[0], &j->start[1], &j->start[2], &j->srad, &j->take[0], &j->take[1],
			&j->take[2], &j->land[0], &j->land[1], &j->land[2], &j->lyaw, &j->ldepth, &j->lwidth, &j->share_cd, &j->share_live, &j->dmg, &j->tries) < 17 || !gj_sane(&j->start[0], 13, 16384.f) || !gj_sane(&j->share_cd, 3, 400.f))
		{
			bad = true;
			continue;
		}
		gj_last_start[gj_n] = -9999;
		j->from = gj_near(j->start, 128.f);
		j->to = gj_near(j->land, 192.f);
		gj_n++;
	}
	fclose(f);
	if (!bad && whole && !gj_n && (gj_nshut || gj_keep))
	{
		gj_view = false;
		for (int i = 0; i < gj_nshut; i++)
			gj_shut_links(i);
		Com_Printf("GAPJ %s: no jumps, %d links to shut\n", level.mapname, gj_nshut);
		return;
	}
	if (bad || !whole || !gj_n)
	{
		gi.dprintf("GAPJ ERROR %s: %s, left out\n", path, bad ? "a line that makes no sense" : whole ? "no jumps" : "no end line");
		gj_n = 0;
		gj_view = false;
		return;
	}
	if (gj_view)
	{
		gj_view_links();
		return;
	}
	for (int k = 0; k < gj_n; k++)
		if (gj_group[k])
		{
			gj_salt = rand();	// only then: the game's own numbers stay as they are for other files
			break;
		}
	for (int i = 0; i < gj_nshut; i++)
		gj_shut_links(i);
	const int closed = gj_bits() & 512 ? gj_close_holes() : 0;
	for (int k = 0; k < gj_n; k++)
	{
		gj_jump_t *j = &gj[k];
		if (gj_sill[k].word)
		{
			gj_sill_find(k);
			j->from = gj_sill[k].ok ? gj_side(j->start, 128.f) : INVALID;
			j->to = gj_sill[k].ok ? gj_side(j->land, 128.f) : INVALID;
			if (!gj_sill[k].ok)
				gi.dprintf("GAPJ ERROR jump %d: no opening on its line\n", k);
			else if (gj_bits() & 8)
				Com_Printf("GAPJ sill %d wall %.0f to %.0f of %.0f u, free %.0f u aside\n", k, gj_sill[k].face, gj_sill[k].back, gj_sill[k].len, gj_sill[k].half);
		}
		const int a = j->from, b = j->to;
		if ((gj_bits() & 4) && (!(gj_bits() & 256) || gj_price[k].ok) && a != INVALID && b != INVALID && (BOTLIB_AddNodeLink(a, b, NODE_JUMP, true) || (gj_sill[k].ok && gj_has_link(a, b))))
		{
			qboolean seen = false;
			for (int l = 0; l < nodes[a].num_links; l++)
				seen |= nodes[a].links[l].targetNode == b;
			links += seen;
			if (!seen)
				gi.dprintf("GAPJ ERROR link %d is not in the nav\n", k);
			if (gj_sill[k].ok)
				gj_sill_alias(k);
		}
		else
			j->from = j->to = INVALID;
		if (gj_bits() & 8)
			Com_Printf("GAPJ link %d node %d (%.0f u from the start) -> %d (%.0f u from the landing) %s\n", k, a, a == INVALID ? -1.f : VectorDistance(nodes[a].origin, j->start), b,
				b == INVALID ? -1.f : VectorDistance(nodes[b].origin, j->land), j->from == INVALID ? "no link" : "link");
	}
	const int traps = gj_bits() & 512 ? gj_close_traps() : 0;
	if (gj_bits() & 16)
		for (int i = 0; i < numnodes; i++)
			for (int l = 0; nodes[i].inuse && l < nodes[i].num_links; l++)
				Com_Printf("GAPN %d %d %d\n", i, nodes[i].links[l].targetNode, nodes[i].links[l].targetNodeType);
	Com_Printf("GAPJ %s: %d jumps, %d nav links, %d own shares, %d links over holes and %d into dead ends closed\n", level.mapname, gj_n, links, own, closed, traps);
}

// 512: way without floor within GJ_DEEP under the lower end, u
static float gj_hole(const vec3_t a, const vec3_t b)
{
	const float d = VectorDistanceXY((float *)a, (float *)b), hi = fmaxf(a[2], b[2]) + 18.f, lo = fminf(a[2], b[2]);
	const int n = (int)fmaxf(2.f, d / 8.f);
	int k = 0;
	for (int i = 0; i <= n; i++)
	{
		vec3_t p = { a[0] + (b[0] - a[0]) * i / n, a[1] + (b[1] - a[1]) * i / n, hi }, q = { p[0], p[1], lo - GJ_DEEP };
		const trace_t tr = gi.trace(p, tv(-16, -16, -24), tv(16, 16, 32), q, NULL, MASK_PLAYERSOLID);
		if (tr.startsolid)
		{
			const trace_t t2 = gi.trace(p, NULL, NULL, q, NULL, MASK_PLAYERSOLID);
			k += !t2.startsolid && t2.fraction == 1.f;
		}
		else
			k += tr.fraction == 1.f;
	}
	return k * d / n;
}

static int gj_close_holes(void)
{
	const qboolean drops = gi.cvar("bot_gapj_drops", "0", 0)->value > 0.f;	// people's planned drops over a hole stay (v222drop)
	int closed = 0;
	for (int i = 0; i < numnodes; i++)
		for (int l = 0; nodes[i].inuse && l < nodes[i].num_links; l++)
		{
			const int t = nodes[i].links[l].targetNode;
			const int lt = nodes[i].links[l].targetNodeType;
			if (lt == NODE_LADDER || lt == NODE_LADDER_UP || lt == NODE_LADDER_DOWN)
				continue;	// the step off a ladder's top: no floor under it, and often the only way up
			if (drops && BOTLIB_PDropLink(i, t) >= 0)
				continue;
			if (t == INVALID || t >= numnodes || VectorDistanceXY(nodes[i].origin, nodes[t].origin) <= 16.f || gj_hole(nodes[i].origin, nodes[t].origin) < 24.f)
				continue;
			if (gj_bits() & 8)
				Com_Printf("GAPJ closed %d (%.0f %.0f %.0f) -> %d (%.0f %.0f %.0f) type %d\n", i, nodes[i].origin[0], nodes[i].origin[1], nodes[i].origin[2], t,
					nodes[t].origin[0], nodes[t].origin[1], nodes[t].origin[2], nodes[i].links[l].targetNodeType);
			BOTLIB_HUMAN_RemoveLink(i, l);
			l--;
			closed++;
		}
	return closed;
}

// The nodes a bot can get to from here, at most max
static int gj_ahead(int from, int max)
{
	static byte seen[MAX_PNODES];
	static int q[MAX_PNODES];
	int n = 1;
	memset(seen, 0, sizeof(seen));
	seen[q[0] = from] = 1;
	for (int i = 0; i < n && n < max; i++)
		for (int l = 0; l < nodes[q[i]].num_links; l++)
		{
			const int t = nodes[q[i]].links[l].targetNode;
			if (t != INVALID && t < numnodes && !seen[t] && nodes[t].inuse && nodes[q[i]].links[l].targetNodeType != NODE_POI_LOOKAT)
				seen[q[n++] = t] = 1;
		}
	return n;
}

// 512: links into parts with no way back to the first linked line's start (a ledge whose way out was closed). A part with a tenth of the nodes
// is no ledge: mesto's west roof has a line into half the map and none back
static int gj_close_traps(void)
{
	static byte back[MAX_PNODES];
	int closed = 0, k = 0;
	while (k < gj_n && gj[k].from == INVALID)
		k++;
	if (k == gj_n || numnodes > MAX_PNODES)
		return 0;
	memset(back, 0, sizeof(back));
	back[gj[k].from] = 1;
	for (qboolean more = true; more;)
	{
		more = false;
		for (int i = 0; i < numnodes; i++)
			for (int l = 0; nodes[i].inuse && !back[i] && l < nodes[i].num_links; l++)
			{
				const int t = nodes[i].links[l].targetNode;
				if (t != INVALID && t < numnodes && back[t] && nodes[i].links[l].targetNodeType != NODE_POI_LOOKAT)
					more = back[i] = 1;
			}
	}
	for (int i = 0; i < numnodes; i++)
		for (int l = 0; nodes[i].inuse && back[i] && l < nodes[i].num_links; l++)
		{
			const int t = nodes[i].links[l].targetNode;
			if (t == INVALID || t >= numnodes || back[t] || nodes[i].links[l].targetNodeType == NODE_POI_LOOKAT || gj_ahead(t, numnodes / 10 + 1) > numnodes / 10)
				continue;
			if (gj_bits() & 8)
				Com_Printf("GAPJ dead end %d (%.0f %.0f %.0f) -> %d (%.0f %.0f %.0f)\n", i, nodes[i].origin[0], nodes[i].origin[1], nodes[i].origin[2], t, nodes[t].origin[0], nodes[t].origin[1],
					nodes[t].origin[2]);
			BOTLIB_HUMAN_RemoveLink(i, l--);
			closed++;
		}
	return closed;
}

static int gj_link(int from, int to)
{
	for (int k = 0; k < gj_n; k++)
		if (gj[k].from == from && gj[k].to == to && from != INVALID)
			return k;
	for (int i = 0; i < gj_alias_n; i++)
		if (gj_alias[i].from == from && gj_alias[i].to == to)
			return gj_alias[i].k;
	return -1;
}

qboolean BOTLIB_GapIs(int from, int to)
{
	return gj_n && !strcmp(gj_map, level.mapname) && gj_link(from, to) >= 0;
}

// A link through a sill's opening: no hard link for the lanes
qboolean BOTLIB_GapSill(int from, int to)
{
	if (!gj_n || strcmp(gj_map, level.mapname))
		return false;
	const int k = gj_link(from, to);
	return k >= 0 && gj_sill[k].ok;
}

void BOTLIB_GapWay(const edict_t *self, qboolean found)
{
	if (gj_view && self->client)
		gj_ways[self->client->resp.team == TEAM2 ? 2 : 1][found ? 1 : self->client->leg_damage ? 2 : 0]++;
}

static void gj_round_clock(void)
{
	if (lights_camera_action > 0 && gj_lca <= 0)
	{
		if (gj_view && (gj_bits() & 8))
		{
			Com_Printf("GAPJ ways team 1 none %d found %d hurt %d team 2 none %d found %d hurt %d\n", gj_ways[1][0], gj_ways[1][1], gj_ways[1][2], gj_ways[2][0], gj_ways[2][1], gj_ways[2][2]);
			Com_Printf("GAPJ goals team 1 out %d in %d team 2 out %d in %d changed %d\n", gj_goals[1][0], gj_goals[1][1], gj_goals[2][0], gj_goals[2][1], gj_changed);
		}
		gj_round++;
		if (gj_view)	// where they stand is chance enough: the game's own numbers stay as they are
			for (int i = 1; i <= game.maxclients; i++)
				if (g_edicts[i].inuse && g_edicts[i].client)
					gj_salt = (gj_salt ^ (unsigned)(int)(g_edicts[i].s.origin[0] * 8.f)) * 0x9e3779b1u ^ (unsigned)(int)(g_edicts[i].s.origin[1] * 8.f) * 0x85ebca6bu ^ gj_salt >> 15;
	}
	gj_lca = lights_camera_action;
}

// Has this bot the link of jump k now?
static qboolean gj_may(const edict_t *ent, int k)
{
	if (!gj_group[k] || !ent || !ent->client)
		return true;
	gj_round_clock();
	unsigned h = gj_salt ^ (unsigned)(ent - g_edicts) * 0x9e3779b1u ^ (unsigned)gj_round * 0x85ebca6bu ^ (unsigned)gj_group[k] * 0xc2b2ae35u;
	h = (h ^ (h >> 16)) * 0x7feb352du;
	h = (h ^ (h >> 15)) * 0x846ca68bu;
	h ^= h >> 16;
	const qboolean open = lights_camera_action > 0 || BOTLIB_TAC_SecondsSinceAction() <= GJ_OPEN_S;
	return (h >> 8) / 16777216.f < (open ? gj[k].share_cd : gj[k].share_live);
}

// The same answer for a group's first jump; true when the file rolls for no such group
qboolean BOTLIB_GapRoll(const edict_t *ent, int group)
{
	if (group > 0 && gj_n && !strcmp(gj_map, level.mapname))
		for (int k = 0; k < gj_n; k++)
			if (gj_group[k] == group)
				return gj_may(ent, k);
	return true;
}

// "view": the nodes the lines start from and those of a cut, as the map has them and as the bot whose turn it is
#define GJ_VNODES	(GJ_MAX + 64)
static struct { int node, n, more; nodelink_t links[MAXLINKS]; } gj_vnode[GJ_VNODES];	// n links of the map, then what stood where the lines went
static int gj_nvnode;
static unsigned long long gj_view_now;

unsigned long long BOTLIB_GapViewId(void)
{
	return gj_view_now;
}

unsigned long long BOTLIB_GapViewAll(void)
{
	unsigned long long v = GAP_VIEW_OWN;
	for (int k = 0; k < gj_n; k++)
		if (gj[k].from != INVALID)
			v |= 1ull << k;
	return v;
}

// The lines out of node i again and nothing else: what the turn changed on the map's own links (cost, type, a link more or less) stays
static void gj_view_back(int i)
{
	node_t *nd = &nodes[gj_vnode[i].node];
	const nodelink_t *was = gj_vnode[i].links;
	nodelink_t own[MAXLINKS];
	int n = gj_vnode[i].n;
	qboolean same = nd->num_links == n + gj_vnode[i].more;
	for (int l = 0; l < n && same; l++)
		same = nd->links[l].targetNode == was[l].targetNode;
	if (same)
	{
		for (int l = 0; l < n && gj_ncut; l++)
			if (nd->links[l].targetNodeType == NODE_POI_LOOKAT)
				nd->links[l].targetNodeType = was[l].targetNodeType;
		memcpy(nd->links + n, was + n, gj_vnode[i].more * sizeof(own[0]));
		nd->num_links = n;
		return;
	}
	gj_changed++;
	n = 0;
	for (int l = 0; l < nd->num_links; l++)
	{
		qboolean line = false;
		for (int k = 0; k < gj_n && !line; k++)
			line = (gj_view_now & 1ull << k) && gj[k].from == gj_vnode[i].node && gj[k].to == nd->links[l].targetNode;
		if (line)
			continue;
		own[n] = nd->links[l];
		if (own[n].targetNodeType == NODE_POI_LOOKAT)
			for (int o = 0; o < gj_vnode[i].n; o++)
				if (was[o].targetNode == own[n].targetNode)
					own[n].targetNodeType = was[o].targetNodeType;
		n++;
	}
	memcpy(nd->links, own, n * sizeof(own[0]));
	for (int l = n; l < nd->num_links; l++)
		nd->links[l].targetNode = nd->links[l].targetNodeType = INVALID;
	nd->num_links = n;
}

unsigned long long BOTLIB_GapViewSet(unsigned long long v)
{
	const unsigned long long old = gj_view_now;
	if (v == old)
		return old;
	for (int i = 0; old && i < gj_nvnode; i++)
		gj_view_back(i);
	gj_view_now = v;
	if (!v)
		return old;
	for (int i = 0; i < gj_nvnode; i++)	// copied now, not at load: a link's cost may have changed since
	{
		node_t *nd = &nodes[gj_vnode[i].node];
		gj_vnode[i].n = nd->num_links;
		gj_vnode[i].more = 0;
		memcpy(gj_vnode[i].links, nd->links, nd->num_links * sizeof(nd->links[0]));
		for (int c = 0; c < gj_ncut; c++)
			for (int l = 0; VectorDistance(nd->origin, gj_cut[c].at) <= 40.f && l < nd->num_links; l++)
				if (nd->links[l].targetNode != INVALID && fabsf(nd->origin[2] - nodes[nd->links[l].targetNode].origin[2] - gj_cut[c].fall) <= 24.f)
					nd->links[l].targetNodeType = NODE_POI_LOOKAT;	// no way for any search, and the others keep their places
	}
	for (int i = 0; i < gj_nvnode; i++)
		for (int k = 0; k < gj_n; k++)
		{
			if (!(v & 1ull << k) || gj[k].from != gj_vnode[i].node)
				continue;
			node_t *nd = &nodes[gj[k].from];
			if (nd->num_links >= MAXLINKS)	// links added since the load: no room, no line this time
				continue;
			nodelink_t *l = &nd->links[nd->num_links++];
			gj_vnode[i].links[gj_vnode[i].n + gj_vnode[i].more++] = *l;
			l->targetNode = gj[k].to;
			l->targetNodeType = NODE_JUMP;
			l->cost = VectorDistance(nd->origin, nodes[gj[k].to].origin);
		}
	return old;
}

static void gj_vnode_add(int n)
{
	for (int i = 0; i < gj_nvnode; i++)
		if (gj_vnode[i].node == n)
			return;
	if (gj_nvnode < GJ_VNODES)
		gj_vnode[gj_nvnode++].node = n;
}

// After the parse of a file with "view"
static void gj_view_links(void)
{
	int links = 0, rolled = 0;
	gj_nvnode = 0;
	for (int k = 0; k < gj_n; k++)
	{
		gj_jump_t *j = &gj[k];
		int more = 0;
		for (int i = 0; i < k; i++)
			more += gj[i].from != INVALID && gj[i].from == j->from;
		rolled += gj_group[k] != 0;
		if (!gj_price[k].ok || j->from == INVALID || j->to == INVALID || j->from == j->to || gj_has_link(j->from, j->to) || nodes[j->from].num_links + more + 1 >= MAXLINKS || k >= 62)
		{
			gi.dprintf("GAPJ ERROR jump %d: no link\n", k);
			j->from = j->to = INVALID;
			continue;
		}
		links++;
		gj_vnode_add(j->from);
	}
	if (!rolled)
		gi.dprintf("GAPJ ERROR \"view\" without a \"roll\" line\n");
	for (int c = 0; c < gj_ncut; c++)
	{
		int n = 0;
		for (int i = 0; i < numnodes; i++)
			for (int l = 0; nodes[i].inuse && VectorDistance(nodes[i].origin, gj_cut[c].at) <= 40.f && l < nodes[i].num_links; l++)
				if (nodes[i].links[l].targetNode != INVALID && fabsf(nodes[i].origin[2] - nodes[nodes[i].links[l].targetNode].origin[2] - gj_cut[c].fall) <= 24.f)
				{
					gj_vnode_add(i);
					n++;
				}
		Com_Printf("GAPJ cut %.0f %.0f %.0f fall %.0f: %d links\n", gj_cut[c].at[0], gj_cut[c].at[1], gj_cut[c].at[2], gj_cut[c].fall, n);
	}
	for (int k = 0; k < gj_n; k++)
		if (gj_out[k] && gj[k].from != INVALID)
		{
			BOTLIB_GapViewSet(GAP_VIEW_OWN);	// the map's own graph less the cuts: what a bot has that may use no line
			const byte *r = BOTLIB_NAV_ReachableFrom(gj[k].from);
			BOTLIB_GapViewSet(0);
			int n = 0;
			for (int i = 0; i < numnodes; i++)
				n += r[i];
			if (n <= numnodes / 3)
				memcpy(gj_out[k], r, numnodes);
			else
				gj_out[k] = NULL;
			Com_Printf("GAPJ out %d: %d nodes%s\n", k, n, n <= numnodes / 3 ? "" : ", there are other ways");
		}
	for (qboolean more = true; more;)	// a landing nobody gets away from: no link
	{
		more = false;
		unsigned long long outs = GAP_VIEW_OWN;
		for (int k = 0; k < gj_n; k++)
			if (gj_out[k] && gj[k].from != INVALID)
				outs |= 1ull << k;
		for (int k = 0; k < gj_n && !more; k++)
		{
			BOTLIB_GapViewSet(gj[k].from != INVALID ? outs | 1ull << k : 0);	// a bot may have this one and no other
			if (gj[k].from != INVALID && gj_ahead(gj[k].to, numnodes / 3 + 1) <= numnodes / 3)
			{
				BOTLIB_GapViewSet(0);
				Com_Printf("GAPJ link %d left out: no way on from the landing\n", k);
				gj[k].from = gj[k].to = INVALID;
				links--;
				more = true;
			}
		}
		BOTLIB_GapViewSet(0);
	}
	for (int k = 0; k < gj_n && (gj_bits() & 8); k++)
		Com_Printf("GAPJ link %d node %d -> %d group %d share %.2f %.2f %s\n", k, gj[k].from, gj[k].to, gj_group[k], gj[k].share_cd, gj[k].share_live, gj[k].from == INVALID ? "no link" : "link");
	Com_Printf("GAPJ %s: %d jumps, %d links in the bots' own view, bits %d and %d\n", level.mapname, gj_n, links, (int)bot_gapj->value, (int)bot_gapj_b->value);
}

// BOTLIB_Think: from here to the end of its turn (SV_RunThink) the graph is this bot's
void BOTLIB_GapViewFor(edict_t *self)
{
	if (!gj_view || !gj_n || strcmp(gj_map, level.mapname))
		return;
	unsigned long long v = GAP_VIEW_OWN;
	const int cur = self->bot.current_node, goal = self->bot.goal_node;
	const qboolean ask = (gj_bits() & 8) && !((level.framenum + (int)(self - g_edicts)) % HZ) && IS_ALIVE(self) && team_round_going &&
		self->bot.state == BOT_MOVE_STATE_MOVE && cur >= 0 && cur < numnodes && goal >= 0 && goal < numnodes;
	if (!gj_team(self))
	{
		if (ask)
			gj_goals[self->client->resp.team == TEAM2 ? 2 : 1][BOTLIB_NAV_CanReach(cur, goal)]++;
		return;
	}
	for (int k = 0; k < gj_n; k++)
		if (gj[k].from != INVALID && (gj_may(self, k) || (gj_out[k] && cur >= 0 && cur < numnodes && gj_out[k][cur])))
			v |= 1ull << k;
	BOTLIB_GapViewSet(v);
	if (ask)
		gj_goals[self->client->resp.team == TEAM2 ? 2 : 1][BOTLIB_NAV_CanReach(cur, goal)]++;
}

// Falls are free for a jump that begins in s seconds
static qboolean gj_free(const edict_t *ent, int k, float s)
{
	if (lights_camera_action <= 0)
		return false;
	return !gj_timed || gj[k].dmg <= 0.f || !ent || !ent->client || s + gj_price[k].t * GJ_FREE_PART + GJ_FREE_MARGIN <= BOTLIB_CountdownFreeS(ent);
}

// Route search: -1 = not a gap jump, -2 = this bot may not take it now, else the cost. at_s = seconds until the bot is there
static const char *gj_refused;
const char *BOTLIB_GapNo(void)	// why the last BOTLIB_GapCost refused
{
	return gj_refused;
}

float BOTLIB_GapCost(const edict_t *ent, int from, int to, float at_s)
{
	if (!gj_n || strcmp(gj_map, level.mapname))
		return -1.f;
	const int k = gj_link(from, to);
	if (k < 0)
		return -1.f;
	if (!gj_team(ent))
		return -1.f;
	gj_refused = "not-this-round";
	if (!gj_view && !gj_may(ent, k))
		return -2.f;
	if (gj_bits() & 256)
	{
		const float t = 300.f * gj_price[k].t + gj_price[k].miss * gj_price[k].back;
		gj_refused = "just-tried";
		if (ent && ent->client && gj_bot[ent - g_edicts].avoid_until[k] > level.framenum)
			return -2.f;
		if (gj_free(ent, k, at_s))
			return t;
		gj_refused = "health";
		if (ent && ent->client && !gj_out[k] && (ent->client->leg_damage || ent->health <= gj[k].dmg + 25.f))	// the only way off stays in the plan of a hurt bot
			return -2.f;
		return t + gj[k].dmg * 45.f + gj_price[k].dead * 6000.f;
	}
	if (ent && ent->client && lights_camera_action > 0 && gj_bot[ent - g_edicts].roll_round[k] == BOTLIB_TAC_Round() + 1)
		return -2.f;
	gj_refused = "health-or-just-tried";
	if (ent && ent->client && (ent->client->leg_damage || ent->health <= gj[k].dmg + 25.f || gj_bot[ent - g_edicts].avoid_until[k] > level.framenum))
		return -2.f;
	return VectorDistance(nodes[from].origin, nodes[to].origin);
}

// The route goes on from where the bot stands
static void gj_reroute(edict_t *self)
{
	bot_t *t = &self->bot;
	const int goal = t->goal_node;
	t->state = BOT_MOVE_STATE_NAV;
	t->node_list_count = 0;
	t->next_node = t->prev_node = INVALID;
	t->goal_node = INVALID;
	t->current_node = gj_near(self->s.origin, 160.f);
	if (goal != INVALID && t->current_node != INVALID && goal != t->current_node && BOTLIB_DijkstraPath(self, t->current_node, goal, false))
	{
		t->goal_node = goal;
		t->state = BOT_MOVE_STATE_MOVE;
	}
}

static void gj_end(edict_t *self, gj_bot_t *b, const char *what)
{
	if (gj_bits() & 8)
		gi.dprintf("GAPJ end bot %d jump %d %s t %.1f form %d in %.0f stops %d plan d %d h %.0f s %.0f g %.2f a %.0f f %d side %d replans %d take-off %.0f u/s at %.0f %.0f %.0f hp %d lca %d shot %d\n",
			(int)(self - g_edicts), b->k, what, (level.framenum - b->t0) / (float)HZ, b->plan.m, b->in_v, b->stops, b->plan.d, b->plan.h, b->plan.s, b->plan.g, b->plan.a, b->plan.f, b->plan.s0, b->replans,
			b->take_v, self->s.origin[0], self->s.origin[1], self->s.origin[2], self->health - b->hp0, lights_camera_action, b->shot);
	DLOG(BOTLIB_DLogJump(self, "gap-end", what, "plans", b->cand, gj[b->k].land); BOTLIB_DLogGoalEnd(self, "gap");
		BOTLIB_DLogGapEnd(self, what, gj[b->k].from, gj[b->k].to, gj[b->k].take, gj[b->k].land, b->take_v, b->over_v, b->stops + 1, (level.framenum - b->t0) * 10 / HZ, self->health - b->hp0, b->shot > 0));
	if (gj_price[b->k].ladder && self->groundentity)
		self->bot.touching_ladder = false;	// last looked at on the rungs
	if (gj_price[b->k].step && what[0] == 'l')
	{
		gj_walk[self - g_edicts].until = level.framenum + GJ_ALONG_S * HZ * gj_price[b->k].along / GJ_ALONG;
		gj_walk[self - g_edicts].k = b->k;
	}
	if (gj_follow && !strcmp(what, "landed") && lights_camera_action > 3)
		BOTLIB_ModelLaneFollow(self, gj[b->k].start);
	b->phase = GJ_OFF;
	b->avoid_until[b->k] = level.framenum + (gj_out[b->k] ? 1 : 10) * HZ;
	gj_reroute(self);
}

static float gj_share(const edict_t *self, int k, qboolean lca)
{
	const int p = self->bot.skill.persona;
	const float own = lca && p > 0 && p <= GJ_MAXP ? gj_own[k][p] : 0.f;
	return own > 0.f ? own - 1.f : lca ? gj[k].share_cd : gj[k].share_live;
}

// Distance to the way from the start to the take-off point
static float gj_lane(const gj_jump_t *j, const vec3_t o)
{
	const float ax = j->take[0] - j->start[0], ay = j->take[1] - j->start[1], l2 = fmaxf(1.f, ax * ax + ay * ay);
	const float t = Q_clipf(((o[0] - j->start[0]) * ax + (o[1] - j->start[1]) * ay) / l2, 0.f, 1.f);
	return hypotf(o[0] - j->start[0] - t * ax, o[1] - j->start[1] - t * ay);
}

static void gj_begin(edict_t *self, gj_bot_t *b, int k, int phase)
{
	b->phase = phase;
	b->k = k;
	b->t0 = b->last_frame = b->find_t0 = level.framenum;
	b->cand = b->replans = b->stops = 0;
	b->best_m = -1.f;
	b->hp0 = b->hp1 = self->health;
	b->shot = 0;
	b->fell = false;
	VectorCopy(self->velocity, b->v1);
	b->best_n = 0;
	b->relied = gj_timed && gj[k].dmg > 0.f && lights_camera_action > 0 && gj_free(self, k, 0.f);
	b->take_v = 0.f;
	b->abort = false;
	b->walked = phase == GJ_WALK;
	b->in_v = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	b->queued = 0;
	b->view = self->client->ps.viewangles[YAW];
	b->moving = phase == GJ_SEARCH && b->in_v > 100.f && !(gj_bits() & 64) && !gj_price[b->k].stand;
	b->wait_until = level.framenum + (b->in_v > 100.f ? 0 : 1 + (int)(gj_rand() * 7));
	gj_c[k].search++;
}

// Somebody on the landing (2), or on the way there within 0.4 s of running (1)
static int gj_taken(const edict_t *self, const gj_jump_t *j)
{
	for (int i = 1; i <= game.maxclients; i++)
	{
		const edict_t *e = g_edicts + i;
		if (e == self || !e->inuse || !e->client || e->solid == SOLID_NOT || !IS_ALIVE(e))
			continue;
		if (fabsf(e->s.origin[2] - j->land[2]) < 72.f && VectorDistanceXY((float *)e->s.origin, (float *)j->land) < 64.f)
			return 2;
		const float dx = j->take[0] - self->s.origin[0], dy = j->take[1] - self->s.origin[1], l = fmaxf(1.f, hypotf(dx, dy)), ex = e->s.origin[0] - self->s.origin[0], ey = e->s.origin[1] - self->s.origin[1];
		const float along = (ex * dx + ey * dy) / l, aside = fabsf(ex * dy - ey * dx) / l;
		if (along > 0.f && along < fminf(l + 40.f, 120.f) && aside < 40.f && fabsf(e->s.origin[2] - self->s.origin[2]) < 72.f)
			return 1;
	}
	return 0;
}

static void gj_lane_at(const gj_jump_t *j, const gj_sill_t *w, const vec3_t o, float *along, float *aside)
{
	const float dx = o[0] - j->start[0], dy = o[1] - j->start[1];
	*along = dx * w->ux + dy * w->uy;
	*aside = dy * w->ux - dx * w->uy;
}

// On the side of the wall the jump begins from
static qboolean gj_before(int k, const vec3_t o)
{
	float a, e;
	gj_lane_at(&gj[k], &gj_sill[k], o, &a, &e);
	return a < gj_sill[k].face + 4.f && fabsf(o[2] - gj[k].start[2]) <= 20.f;
}

// A mate in the opening or right behind it. In the countdown mates are passed through
static qboolean gj_sill_mate(const edict_t *self, int k)
{
	float a, e, ma, me;
	gj_lane_at(&gj[k], &gj_sill[k], self->s.origin, &a, &e);
	for (int i = 1; i <= game.maxclients; i++)
	{
		const edict_t *m = g_edicts + i;
		if (m == self || !m->inuse || !m->client || m->solid != SOLID_BBOX || !IS_ALIVE(m) || !OnSameTeam((edict_t *)self, (edict_t *)m) || fabsf(m->s.origin[2] - gj[k].start[2]) > 72.f)
			continue;
		gj_lane_at(&gj[k], &gj_sill[k], m->s.origin, &ma, &me);
		if (ma > a && ma < gj_sill[k].back + 48.f && fabsf(me) < 33.f)
			return true;
	}
	return false;
}

// One 25 ms command at a sill: towards the line and the wall, over it with over_v
static void gj_sill_cmd(int k, const vec3_t o, const vec3_t v, qboolean ground, qboolean over, qboolean up, float over_v, float *view, usercmd_t *c)
{
	const gj_sill_t *w = &gj_sill[k];
	float a, e;
	gj_lane_at(&gj[k], w, o, &a, &e);
	const float va = v[0] * w->ux + v[1] * w->uy, ve = v[1] * w->ux - v[0] * w->uy, keep = ground ? 0.85f : 1.f;
	float da, de;
	if (over)
	{
		da = over_v;
		de = Q_clipf(-e * 6.f, -150.f, 150.f);
	}
	else
	{
		de = Q_clipf(-e * 10.f, -280.f, 280.f);
		da = fminf(sqrtf(300.f * 300.f - de * de), Q_clipf((w->face - a) * 8.f, -100.f, 300.f));
	}
	float wa = da + 3.f * (da - va * keep), we = de + 3.f * (de - ve * keep);
	const float m = hypotf(wa, we), lane = RAD2DEG(atan2f(w->uy, w->ux));
	if (m > 300.f)
	{
		wa *= 300.f / m;
		we *= 300.f / m;
	}
	*view = remainderf(*view + 0.35f * remainderf(lane - *view, 360.f), 360.f);
	const float rel = DEG2RAD(lane - *view);
	memset(c, 0, sizeof(*c));
	c->msec = 1000 / HZ / GJ_SUB;
	c->angles[YAW] = ANGLE2SHORT(*view);
	c->forwardmove = (short)lroundf(wa * cosf(rel) - we * sinf(rel));
	c->sidemove = (short)lroundf(-wa * sinf(rel) - we * cosf(rel));
	c->upmove = up ? SPEED_RUN : 0;
}

// Behind the wall, standing on the landing
static qboolean gj_sill_down(int k, const vec3_t o, qboolean ground)
{
	float a, e;
	gj_lane_at(&gj[k], &gj_sill[k], o, &a, &e);
	return ground && a > gj_sill[k].back - 1.f && fabsf(o[2] - gj[k].land[2]) <= 8.f;
}

// From the bot's own state, a jump at command d (below 0 = already jumped): the commands until it stands behind the wall, or -1
static int gj_sill_sim(edict_t *self, int k, int d, float over_v, float aside, float push, float view)
{
	const gj_jump_t *j = &gj[k];
	const gj_sill_t *w = &gj_sill[k];
	pmove_t pm;
	vec3_t o, v;
	gj_pm_start(self, &pm);
	VectorCopy(self->s.origin, o);
	VectorCopy(self->velocity, v);
	if (aside || push)
	{
		o[0] -= aside * w->uy;
		o[1] += aside * w->ux;
		v[0] -= push * w->uy;
		v[1] += push * w->ux;
		for (int i = 0; i < 2; i++)
		{
			pm.s.origin[i] = o[i] * 8;
			pm.s.velocity[i] = v[i] * 8;
		}
	}
	float vf = v[2], dl = 0.f;
	for (int n = 0; n < 72; n++)
	{
		const qboolean ground = (pm.s.pm_flags & PMF_ON_GROUND) != 0;
		if (n % GJ_SUB == 0)
		{
			dl = fmaxf(dl, gj_fall(v[2], vf, ground));
			vf = v[2];
		}
		if (n > d && gj_sill_down(k, o, ground))
		{
			for (int b = 0; b < 16; b++)
			{
				gj_brake(v, view, &pm.cmd);
				gj_step(&pm, o, v);
				if ((n + b + 1) % GJ_SUB == 0)
				{
					dl = fmaxf(dl, gj_fall(v[2], vf, (pm.s.pm_flags & PMF_ON_GROUND) != 0));
					vf = v[2];
				}
			}
			const float r = DEG2RAD(j->lyaw), dx = o[0] - j->land[0], dy = o[1] - j->land[1];
			return (pm.s.pm_flags & PMF_ON_GROUND) && dl <= 30.f && fabsf(o[2] - j->land[2]) <= 20.f && fabsf(dx * cosf(r) + dy * sinf(r)) <= j->ldepth && fabsf(dy * cosf(r) - dx * sinf(r)) <= j->lwidth ? n : -1;
		}
		if (n > d + 6 && ground && gj_before(k, o))
			return -1;
		gj_sill_cmd(k, o, v, ground, n >= d, n == d, over_v, &view, &pm.cmd);
		gj_step(&pm, o, v);
		if (o[2] < fminf(j->start[2], j->land[2]) - 48.f || pm.waterlevel > 0)
			return -1;
	}
	return -1;
}

static const float gj_over_v[] = { 300.f, 200.f, 120.f };

// The command of this frame to jump at, or -1
static int gj_sill_go(edict_t *self, gj_bot_t *b)
{
	static const float t[4][2] = { { 3, 15 }, { -3, 15 }, { 3, -15 }, { -3, -15 } };
	for (int i = 0; i < 3; i++)
		for (int d = 0; d < GJ_SUB; d++)
		{
			if (gj_sill_sim(self, b->k, d, gj_over_v[i], 0.f, 0.f, b->view) < 0)
				continue;
			int ok = 0;
			while (ok < 4 && gj_sill_sim(self, b->k, d, gj_over_v[i], t[ok][0], t[ok][1], b->view) >= 0)
				ok++;
			if (ok < 4)
				continue;
			b->over_v = gj_over_v[i];
			return d;
		}
	return -1;
}

// timed: a fall that was to be free no longer lands before the go (secs = the run and the flight)
static qboolean gj_late(const edict_t *self, const gj_bot_t *b, float secs)
{
	return b->relied && (lights_camera_action <= 0 || secs + GJ_FREE_MARGIN > BOTLIB_CountdownFreeS(self));
}

// Once a round: the way is looked for again at the live price. The jump may still be on it, and is then taken as after the go
static void gj_look_again(edict_t *self, gj_bot_t *b, int k)
{
	b->phase = GJ_OFF;
	b->late_round[k] = BOTLIB_TAC_Round() + 1;
	if (gj_bits() & 8)
		gi.dprintf("GAPJ late bot %d jump %d at %.0f %.0f %.0f lca %d\n", (int)(self - g_edicts), k, self->s.origin[0], self->s.origin[1], self->s.origin[2], lights_camera_action);
	gj_reroute(self);
}

// 256: the bot's route goes over a link. At the link the bot jumps or gets another route: the ordinary jump links must not take it there
static void gj_link_check(edict_t *self, gj_bot_t *b)
{
	const bot_t *t = &self->bot;
	const qboolean lca = lights_camera_action > 0;
	int k = -1;
	qboolean at = false;
	if (t->state != BOT_MOVE_STATE_MOVE || (!lca && !team_round_going))
		return;
	if ((k = gj_link(t->current_node, t->next_node)) >= 0)
		at = true;
	else
	{
		for (int i = 0; i + 1 < t->node_list_count && i < MAX_NODELIST - 1; i++)
			if (t->node_list[i] == t->next_node)
			{
				k = gj_link(t->next_node, t->node_list[i + 1]);
				break;
			}
		if (k < 0)
			return;
	}
	const gj_jump_t *j = &gj[k];
	if (!self->groundentity)
		return;
	const float dz = fminf(fabsf(self->s.origin[2] - j->start[2]), fabsf(self->s.origin[2] - j->take[2])), d = gj_lane(j, self->s.origin);
	const qboolean sill = gj_sill[k].ok, side = !sill || gj_before(k, self->s.origin), near = side && dz <= 20.f && d <= j->srad;
	if (!at && !near)
		return;
	if (gj_timed && j->dmg > 0.f && b->late_round[k] != BOTLIB_TAC_Round() + 1 && !gj_free(self, k, 0.f))
	{
		gj_look_again(self, b, k);
		return;
	}
	const qboolean far = !near && side && dz <= 20.f && VectorDistanceXY(self->s.origin, (float *)j->start) <= 160.f;
	int wait = 0;
	const char *why = "just-tried";
	if (at)
		gj_no[k].at++;
	if (b->avoid_until[k] > level.framenum)
		wait = 1;
	else if (self->waterlevel || self->bot.touching_ladder || (!near && !far))
		gj_no[k].place++, why = "not-at-its-start", wait = 2 * HZ;
	else if (!gj_free(self, k, 0.f) && (self->client->leg_damage || self->health <= j->dmg + (gj_out[k] ? 0.f : 25.f)))
		gj_no[k].health++, why = "health", wait = (gj_out[k] ? 1 : 10) * HZ;
	else if (!lca && self->bot.see_enemies && !gj_out[k])
		gj_no[k].enemy++, why = "enemy-in-view", wait = 3 * HZ;
	else if (!sill)
	{
		const int q = gj_taken(self, j);
		if (q == 2)
			gj_no[k].landing++, why = "landing-taken", wait = HZ;
		else if (q == 1)
			gj_no[k].mate++, why = "mate-in-the-way", wait = HZ / 2;
	}
	if (!wait)
	{
		gj_begin(self, b, k, sill ? GJ_LINE : near ? GJ_SEARCH : GJ_WALK);
		return;
	}
	if (!at)
		return;
	if (gj_out[k])
		wait = min(wait, HZ);
	if (b->avoid_until[k] < level.framenum + wait)
		b->avoid_until[k] = level.framenum + wait;
	DLOG(BOTLIB_DLogSkip(self, why, gj[k].from, gj[k].to, wait * FRAMETIME));
	gj_reroute(self);
}

static void gj_begin_check(edict_t *self, gj_bot_t *b)
{
	if (gj_bits() & 256)
	{
		gj_link_check(self, b);
		return;
	}
	const qboolean lca = lights_camera_action > 0, fast = self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1] > 100.f * 100.f;
	if (!self->groundentity || self->waterlevel || self->client->leg_damage || (!lca && !team_round_going))
		return;
	for (int k = 0; k < gj_n; k++)
	{
		const gj_jump_t *j = &gj[k];
		if (b->avoid_until[k] > level.framenum || fmin(fabsf(self->s.origin[2] - j->start[2]), fabsf(self->s.origin[2] - j->take[2])) > 20.f)
			continue;
		if (gj_sill[k].word && (!gj_sill[k].ok || !gj_before(k, self->s.origin)))
			continue;
		const qboolean link = j->from != INVALID && self->bot.current_node == j->from && self->bot.next_node == j->to;
		if ((fast ? gj_lane(j, self->s.origin) : VectorDistanceXY(self->s.origin, (float *)j->start)) > (link ? j->srad + 48.f : j->srad))
			continue;
		if (!lca && (self->health <= j->dmg + 25.f || self->bot.see_enemies))
			continue;
		const int round = BOTLIB_TAC_Round() + 1;
		if (!link || lca)
		{
			if (b->roll_round[k] == round)
				continue;
			b->roll_round[k] = round;
			gj_c[k].rolls++;
			if (gj_bits() & 8)
				gi.dprintf("GAPJ roll bot %d jump %d persona %d share %.2f lca %d\n", (int)(self - g_edicts), k, self->bot.skill.persona, gj_share(self, k, lca), lights_camera_action);
			if (!(gj_bits() & 2) && gj_rand() >= gj_share(self, k, lca))
			{
				if (link)
					gj_reroute(self);
				continue;
			}
		}
		gj_begin(self, b, k, gj_sill[k].ok ? GJ_LINE : GJ_SEARCH);
		return;
	}
}

// One 100 ms command of the guard: world yaw, speed, jump
static void gj_g_cmd(usercmd_t *c, float yaw, float speed, qboolean up)
{
	memset(c, 0, sizeof(*c));
	c->msec = 1000 / HZ;
	c->angles[YAW] = ANGLE2SHORT(yaw);
	c->forwardmove = (short)speed;
	c->upmove = up ? SPEED_RUN : 0;
}

// c, then the best the bot can do about it: does it stay out of the hole? how = in the air: 0 hold the way, 1 nothing, 2 back, 3 and 4 aside.
// Returns the height it loses, GJ_FALL and more = into the hole
static float gj_g_sim(edict_t *self, const usercmd_t *c, int how)
{
	pmove_t pm;
	vec3_t o, v;
	const float z0 = self->s.origin[2];
	float yaw = 0.f;
	int hang = 0;
	gj_pm_start(self, &pm);
	pm.cmd = *c;
	for (int i = 0; i < 20; i++)
	{
		gj_step(&pm, o, v);
		if (!i)
			yaw = RAD2DEG(atan2f(v[1], v[0]));
		if (o[2] < z0 - GJ_FALL)
			return z0 - o[2];
		const float sp = hypotf(v[0], v[1]);
		if (pm.s.pm_flags & PMF_ON_GROUND)
		{
			if (sp < 10.f)
				return z0 - o[2];
			gj_g_cmd(&pm.cmd, RAD2DEG(atan2f(v[1], v[0])) + 180.f, fminf(300.f, fmaxf(0.f, sp - fmaxf(sp, 100.f) * 0.6f)), false);
			hang = 0;
			continue;
		}
		if (pm.waterlevel || (fabsf(v[2]) < 1.f && ++hang > 3))
			return z0 - o[2];	// water, or a ladder holds it
		gj_g_cmd(&pm.cmd, how == 2 ? yaw + 180.f : how == 3 ? yaw + 90.f : how == 4 ? yaw - 90.f : yaw, how == 1 ? 0.f : 300.f, false);
	}
	return z0 - o[2];
}

// From the ground it must hold by itself, whether the bot goes on or lets go; in the air anything that saves it will do
static qboolean gj_g_ok(edict_t *self, const usercmd_t *c)
{
	if (self->groundentity)
		return gj_g_sim(self, c, 0) < GJ_FALL && gj_g_sim(self, c, 1) < GJ_FALL;
	for (int how = 0; how < 5; how++)
		if (gj_g_sim(self, c, how) < GJ_FALL)
			return true;
	return false;
}

// By a ladder's top the file names, on a ladder link: the step over the edge is the way down, not a step into a hole
static qboolean gj_at_top(edict_t *self)
{
	const int a = self->bot.current_node, t = self->bot.next_node;
	if (!gj_ntop || !self->groundentity || a < 0 || a >= numnodes || t < 0 || t >= numnodes)
		return false;
	for (int l = 0; l < nodes[a].num_links; l++)
		if (nodes[a].links[l].targetNode == t && nodes[a].links[l].targetNodeType == NODE_LADDER)
			for (int k = 0; k < gj_ntop; k++)
				if (VectorDistance(self->s.origin, gj_top[k]) < GJ_TOP)
					return true;
	return false;
}

static struct { int frames, stops, steers, lost; } gj_g[MAX_EDICTS];
SEAT_STATE(gj_g, 0)

// bit 8: how a held bot got on, once it has
static void gj_held_note(edict_t *self)
{
	const int i = (int)(self - g_edicts);
	if (i > MAX_CLIENTS || !gj_hs[i].t0)
		return;
	const gj_bot_t *b = &gj_bot[i];
	const float s = (level.framenum - gj_hs[i].t0) / (float)HZ;
	const char *what = NULL;
	if (self->client->resp.deaths != gj_hs[i].deaths)
		what = "died";
	else if (b->phase != GJ_OFF && b->phase != GJ_SEARCH)
		what = b->k == gj_hs[i].k ? "takes the jump" : "takes another jump";
	else if (self->s.origin[2] < gj_hs[i].at[2] - 100.f)
		what = "is below";
	else if (VectorDistance(self->s.origin, gj_hs[i].at) > 96.f)
		what = "goes another way";
	else if (s > 10.f)
		what = "still stands";
	if (what)
	{
		gi.dprintf("GAPJ held bot %d jump %d %s after %.1f s lca %d\n", i, gj_hs[i].k, what, s, lights_camera_action);
		gj_hs[i].t0 = 0;
	}
}

// "step": on along the thing it landed on while the route leads up, a fight's side steps would take the bot off it
static void gj_walk_on(edict_t *self, usercmd_t *c)
{
	const int e = self - g_edicts, n = self->bot.next_node;
	if (!gj_n || level.framenum > gj_walk[e].until || strcmp(gj_map, level.mapname))
		return;
	const gj_jump_t *j = &gj[gj_walk[e].k];
	const float r = DEG2RAD(j->lyaw), dx = self->s.origin[0] - j->land[0], dy = self->s.origin[1] - j->land[1], a = dx * cosf(r) + dy * sinf(r), b = -dx * sinf(r) + dy * cosf(r);
	if (n == INVALID || n >= numnodes || nodes[n].origin[2] < j->land[2] || !IS_ALIVE(self) || a > gj_price[gj_walk[e].k].along || fabsf(b) > 48.f)
	{
		gj_walk[e].until = 0;
		return;
	}
	const float rel = r - atan2f(b, 64.f) - DEG2RAD(SHORT2ANGLE(c->angles[YAW] + self->client->ps.pmove.delta_angles[YAW]));
	c->forwardmove = (short)(SPEED_RUN * cosf(rel));
	c->sidemove = (short)(-SPEED_RUN * sinf(rel));
	c->upmove = 0;
}

void BOTLIB_GapGuard(edict_t *self, usercmd_t *ucmd)
{
	gj_walk_on(self, ucmd);
	if (gj_n && (gj_bits() & 8))
		gj_held_note(self);
	if (ucmd->upmove > 0 && self->groundentity && gj_n && !strcmp(gj_map, level.mapname) && (gj_bits() & 256) && self->bot.state == BOT_MOVE_STATE_MOVE)
	{
		const int k = gj_link(self->bot.current_node, self->bot.next_node);
		if (k >= 0 && !gj_sill[k].ok && (gj_hold_at[k] || (gj_hold && gj[k].dmg >= GJ_HOLD_DMG)))
		{
			ucmd->forwardmove = ucmd->sidemove = ucmd->upmove = 0;
			gj_held++;
			const int i = (int)(self - g_edicts);
			if (i <= MAX_CLIENTS && !gj_hs[i].t0)
			{
				gj_hs[i].t0 = level.framenum;
				gj_hs[i].k = k;
				gj_hs[i].deaths = self->client->resp.deaths;
				VectorCopy(self->s.origin, gj_hs[i].at);
			}
		}
	}
	if (!(gj_bits() & 512) || !gj_n || strcmp(gj_map, level.mapname) || !IS_ALIVE(self) || self->waterlevel || self->bot.touching_ladder || gj_at_top(self))
		return;
	const float yaw = SHORT2ANGLE(ucmd->angles[YAW] + self->client->ps.pmove.delta_angles[YAW]);
	usercmd_t c = *ucmd, b;
	c.angles[YAW] = ANGLE2SHORT(yaw);
	c.angles[PITCH] = c.angles[ROLL] = 0;
	const int e = self - g_edicts;
	gj_g[e].frames++;
	if (gj_g_ok(self, &c))
		return;
	const qboolean ground = self->groundentity != NULL;
	const float want = yaw - RAD2DEG(atan2f(c.sidemove, c.forwardmove)), sp = hypotf(self->velocity[0], self->velocity[1]);
	qboolean found = false;
	b = c;
	b.upmove = 0;
	if (ground && c.upmove > 0 && gj_g_ok(self, &b))
		found = true;
	static const float off[] = { 30, -30, 60, -60, 90, -90, 120, -120, 150, -150, 180 };
	for (int i = 0; i < 11 && !found; i++)
	{
		gj_g_cmd(&b, want + off[i], ground ? 150.f : 300.f, false);
		found = gj_g_ok(self, &b);
	}
	if (!found && ground)
	{
		gj_g_cmd(&b, RAD2DEG(atan2f(self->velocity[1], self->velocity[0])) + 180.f, fminf(300.f, fmaxf(0.f, sp - fmaxf(sp, 100.f) * 0.6f)), false);
		found = gj_g_ok(self, &b);
	}
	if (!found)
	{
		gj_g[e].lost++;
		return;
	}
	if (ground)
		gj_g[e].stops++;
	else
		gj_g[e].steers++;
	// the same way in the world, the view untouched
	const float w = SHORT2ANGLE(b.angles[YAW]) - RAD2DEG(atan2f(b.sidemove, b.forwardmove)), m = hypotf(b.forwardmove, b.sidemove), rel = DEG2RAD(w - yaw);
	ucmd->forwardmove = (short)lroundf(m * cosf(rel));
	ucmd->sidemove = (short)lroundf(-m * sinf(rel));
	ucmd->upmove = ucmd->upmove < 0 ? ucmd->upmove : 0;
}

void BOTLIB_GapGuardSum(void)
{
	int f = 0, s = 0, a = 0, l = 0;
	for (int i = 0; i < MAX_EDICTS; i++)
	{
		f += gj_g[i].frames;
		s += gj_g[i].stops;
		a += gj_g[i].steers;
		l += gj_g[i].lost;
	}
	gi.dprintf("GAPJ guard frames %d stopped %d steered in the air %d nothing helps %d held %d\n", f, s, a, l, gj_held);
}

static void gj_run_cmd(edict_t *self, usercmd_t *c, int ss)
{
	self->client->ps.pmove.pm_time = gj_rung ? 0 : c->msec / 8;
	gj_rung = false;
	botlib_sub_quiet = ss < GJ_SUB - 1;	// weapon think and jump kick once a frame
	const qboolean air = !self->groundentity;
	ClientThink(self, c);
	botlib_sub_quiet = false;
	gj_bot[self - g_edicts].hp1 = self->health;
	gj_bot[self - g_edicts].fell = (air && self->groundentity) || (ss && gj_bot[self - g_edicts].fell);
	VectorCopy(self->velocity, gj_bot[self - g_edicts].v1);
}

// Given up: the bot goes on with its route
static qboolean gj_refuse(edict_t *self, gj_bot_t *b, const char *what)
{
	gj_c[b->k].noplan++;
	gj_end(self, b, what);
	return false;
}

static void gj_clock(clock_t t)
{
	const double ms = (clock() - t) * 1000.0 / CLOCKS_PER_SEC;
	gj_ms += ms;
	gj_ms_n++;
	if (ms > gj_ms_max)
		gj_ms_max = ms;
}

// A frame at a sill. false = the ordinary movement goes on
static qboolean gj_sill_think(edict_t *self, gj_bot_t *b)
{
	const int k = b->k;
	const gj_jump_t *j = &gj[k];
	const qboolean bits8 = (gj_bits() & 8) != 0;
	usercmd_t c;
	int d = -1;
	gj_pass = self;
	if (self->s.origin[2] < fminf(j->start[2], j->land[2]) - 48.f)
	{
		gj_c[k].missed++;
		gj_end(self, b, "missed");
		return false;
	}
	if (b->phase == GJ_LINE)
	{
		if ((lights_camera_action <= 0 && self->bot.see_enemies) || (self->groundentity && !gj_before(k, self->s.origin)))
		{
			gj_end(self, b, "disturbed");
			return false;
		}
		const float sp = hypotf(self->velocity[0], self->velocity[1]);
		if (self->groundentity && sp > 1.f)
		{
			const vec3_t p = { self->s.origin[0] + self->velocity[0] / sp * 24.f, self->s.origin[1] + self->velocity[1] / sp * 24.f, self->s.origin[2] + 18.f }, q = { p[0], p[1], p[2] - 78.f };
			const trace_t tr = gj_trace(p, tv(-16, -16, -24), tv(16, 16, 32), q);
			if (!tr.startsolid && tr.fraction == 1.f)
				return gj_refuse(self, b, "no floor");
		}
		if (gj_sill_mate(self, k))
		{
			gj_no[k].mate++;
			if (++b->queued > GJ_QUEUE_S * HZ)
			{
				gj_end(self, b, "a mate in the way");
				b->avoid_until[k] = level.framenum + HZ;
				return false;
			}
		}
		else if (level.framenum - b->find_t0 - b->queued > GJ_LINE_S * HZ)
			return gj_refuse(self, b, "not in line in time");
		else
		{
			const clock_t clk = clock();
			float a, e;
			gj_lane_at(j, &gj_sill[k], self->s.origin, &a, &e);
			if (fabsf(e) < gj_sill[k].half + 16.f && a > gj_sill[k].face - 128.f)
				d = gj_sill_go(self, b);
			gj_clock(clk);
		}
	}
	else
	{
		if (level.framenum - b->air_t0 > 2 * HZ)
		{
			gj_c[k].missed++;
			gj_end(self, b, "hung");
			return false;
		}
		const clock_t clk = clock();
		if (gj_sill_sim(self, k, -1, b->over_v, 0.f, 0.f, b->view) < 0)
			for (int i = 0; i < 3; i++)
				if (gj_sill_sim(self, k, -1, gj_over_v[i], 0.f, 0.f, b->view) >= 0)
				{
					b->over_v = gj_over_v[i];
					break;
				}
		gj_clock(clk);
	}
	for (int ss = 0; ss < GJ_SUB && IS_ALIVE(self); ss++)
	{
		const qboolean ground = (self->client->ps.pmove.pm_flags & PMF_ON_GROUND) != 0;
		if (ss == d)
		{
			b->phase = GJ_OVER;
			b->air_t0 = level.framenum;
			b->take_v = hypotf(self->velocity[0], self->velocity[1]);
			gj_c[k].runs++;
			gj_c[k].jumps++;
			if (bits8)
				gi.dprintf("GAPJ take-off bot %d jump %d at %.0f %.0f %.0f speed %.0f\n", (int)(self - g_edicts), k, self->s.origin[0], self->s.origin[1], self->s.origin[2], b->take_v);
		}
		if (b->phase == GJ_BRAKE)
			gj_brake(self->velocity, b->view, &c);
		else if (b->phase == GJ_OVER && ss != d && gj_sill_down(k, self->s.origin, ground))
		{
			b->phase = GJ_BRAKE;
			gj_brake(self->velocity, b->view, &c);
		}
		else
			gj_sill_cmd(k, self->s.origin, self->velocity, ground, b->phase == GJ_OVER, ss == d, b->over_v, &b->view, &c);
		gj_run_cmd(self, &c, ss);
	}
	if (!IS_ALIVE(self))
	{
		gj_c[k].died++;
		if (bits8)
			gi.dprintf("GAPJ died bot %d jump %d at the sill\n", (int)(self - g_edicts), k);
		b->phase = GJ_OFF;
	}
	else if (b->phase == GJ_BRAKE)
	{
		gj_c[k].landed++;
		if (self->health < b->hp0)
			gj_c[k].hurt++;
		gj_end(self, b, "landed");
		b->avoid_until[k] = level.framenum;
	}
	else if (b->phase == GJ_OVER && level.framenum - b->air_t0 >= 2 && self->groundentity && gj_before(k, self->s.origin))
	{
		if (b->stops >= 2)
		{
			gj_c[k].aborts++;
			gj_end(self, b, "aborted");
			return true;
		}
		b->stops++;	// fell back: once more
		gj_c[k].stops++;
		b->phase = GJ_LINE;
		b->find_t0 = level.framenum;
	}
	return true;
}

// "past": on the far side of a narrow gap
static qboolean gj_past(const gj_jump_t *j, const vec3_t o)
{
	const float x = j->land[0] - j->take[0], y = j->land[1] - j->take[1];
	const float on = fabsf(x) > fabsf(y) ? (o[0] - j->take[0]) * (x > 0.f ? 1.f : -1.f) : (o[1] - j->take[1]) * (y > 0.f ? 1.f : -1.f);	// gaps lie along an axis, jumps slant over them
	return on >= GJ_PAST && fminf(fabsf(o[2] - j->take[2]), fabsf(o[2] - j->land[2])) <= 24.f;
}

// BOTLIB_Think, after the perception: true = the frame was the executor's
qboolean BOTLIB_GapThink(edict_t *self)
{
	if (!gj_n || strcmp(gj_map, level.mapname) || !gj_team(self))
		return false;
	gj_round_clock();
	gj_bot_t *b = &gj_bot[self - g_edicts];
	if (b->phase != GJ_OFF && (level.framenum - b->last_frame > 1 || level.framenum < b->last_frame))
		b->phase = GJ_OFF;	// died, paused or a new round
	if (b->phase == GJ_OFF)
	{
		gj_begin_check(self, b);
		if (b->phase == GJ_OFF)
			return false;
	}
	if ((gj_bits() & 8) && b->phase == GJ_RUN && !b->fell && b->last_frame == level.framenum - 1 && (self->health < b->hp1 - 5 || hypotf(self->velocity[0] - b->v1[0], self->velocity[1] - b->v1[1]) > 20.f))
		b->shot++;
	b->last_frame = level.framenum;
	if (gj_bits() & 8)
		gj_held_note(self);
	const clock_t clk = clock();
	if (gj_bits() & 128)
		gi.dprintf("GAPJ at %d ph %d mv %d %.0f %.0f %.0f v %.0f %.0f best %.0f cand %d\n", level.framenum, b->phase, b->moving, self->s.origin[0], self->s.origin[1], self->s.origin[2], self->velocity[0], self->velocity[1], b->best_m, b->cand);
	const gj_jump_t *j = &gj[b->k];
	usercmd_t c;
	int lands;
	if (self->waterlevel || (self->bot.touching_ladder && b->phase == GJ_SEARCH && !b->moving))
	{
		gj_end(self, b, "water or ladder");
		return false;
	}
	if (gj_sill[b->k].ok)
		return gj_sill_think(self, b);
	if (b->phase == GJ_SEARCH)
	{
		const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
		const qboolean up = !self->groundentity && !(self->client->ps.pmove.pm_flags & PMF_ON_GROUND);
		if (gj_past_at[b->k] && !up && gj_past(j, self->s.origin))
		{
			for (int i = 0; i < gj_n; i++)	// nor straight back over the same gap
				if (i != b->k && gj_past_at[i] && VectorDistanceXY(self->s.origin, gj[i].start) < 256.f)
					b->avoid_until[i] = level.framenum + 10 * HZ;
			gj_end(self, b, "past");
			return false;
		}
		if ((up && !b->moving && sp < 1.f) || (up && self->s.origin[2] < fminf(j->start[2], j->take[2]) - 40.f) || (lights_camera_action <= 0 && self->bot.see_enemies && !gj_out[b->k]))
		{
			gj_end(self, b, "disturbed");
			return false;
		}
		if (b->moving && (level.framenum - b->find_t0 > HZ / 2 || sp < 100.f))
			b->moving = false;
		if (gj_late(self, b, b->best_m >= 0.f ? b->best_n * 0.025f : 0.f) && !up)
		{
			if (!b->moving && sp < 1.f)
			{
				gj_look_again(self, b, b->k);
				return false;
			}
			if (b->moving && gj_stop_ok(self, j, false))
				b->moving = false;
		}
		if (!up && sp < 1.f && fminf(fabsf(self->s.origin[2] - j->start[2]), fabsf(self->s.origin[2] - j->take[2])) > 20.f)
			return gj_refuse(self, b, "off the start");
		if (!up && (sp < 1.f || b->moving))
		{
			gj_pol_t s0 = { 0, 1, false, false, false, self->client->ps.viewangles[YAW] };
			gj_plan_t p;
			const float fine = gj_price[b->k].rim ? 8.f : 12.f;
			memset(&p, 0, sizeof(p));
			for (int i = 0; i < GJ_BUDGET && b->best_m < (b->moving || b->cand > 32 ? fine : 32.f); i++)
			{
				if (!b->moving && !b->walked && b->cand >= 96 && b->best_m < 4.f && VectorDistanceXY(self->s.origin, (float *)j->start) > 6.f)
				{
					b->phase = GJ_WALK;	// nothing from here: back to where people begin
					b->walked = true;
					b->find_t0 = level.framenum;
					break;
				}
				if (!gj_cand(b->k, b->cand++, b->moving, &p))
				{
					if (b->best_m >= 0.f)
						break;
					return gj_refuse(self, b, "no plan");
				}
				s0.side = p.s0;
				const float m = gj_sim(self, j, &p, s0, &lands);
				if (gj_bits() & 16)
					gi.dprintf("GAPJSIM %d d %d s0 %d s %.0f h %.0f g %.2f a %.0f: %s margin %.0f hops %d take-off %.0f %.0f v %.0f end %.0f %.0f %.0f steps %d\n", b->cand, p.d, p.s0, p.s, p.h,
						p.g, p.a, gj_dbg.why, m, gj_dbg.hops, gj_dbg.to[0], gj_dbg.to[1], gj_dbg.v, gj_dbg.end[0], gj_dbg.end[1], gj_dbg.end[2], gj_dbg.n);
				if (m > b->best_m && m >= 4.f && gj_firm(self, j, &p, &s0))
				{
					b->best_m = m;
					b->best = p;
					b->best_n = lands;
				}
			}
			const int waited = level.framenum - b->find_t0;
			if (b->phase == GJ_SEARCH && level.framenum >= b->wait_until && (b->best_m >= 32.f || (b->moving && b->best_m >= 4.f) || (b->best_m >= fine && b->cand > 32) || (b->best_m >= 12.f && waited > HZ) || (b->best_m >= 4.f && waited > 2 * HZ)) &&
				!gj_late(self, b, b->best_n * 0.025f) && level.framenum - gj_last_start[b->k] > 3)
			{
				b->plan = b->best;
				b->first = true;
				b->from_move = b->moving;
				b->phase = GJ_RUN;
				b->air_t0 = level.framenum;
				b->pol = s0;
				b->pol.side = b->plan.s0;
				gj_last_start[b->k] = level.framenum;
				gj_c[b->k].runs++;
				if (gj_bits() & 8)
					gi.dprintf("GAPJ run bot %d jump %d %s form %d from %.0f %.0f %.0f margin %.0f after %d plans, %.1f s, lca %d\n", (int)(self - g_edicts), b->k, b->moving ? "moving" : "standing", b->plan.m, self->s.origin[0],
						self->s.origin[1], self->s.origin[2], b->best_m, b->cand, waited / (float)HZ, lights_camera_action);
			}
			else if (waited > 5 * HZ)
			{
				return gj_refuse(self, b, "no plan in time");
			}
		}
		if (b->phase == GJ_SEARCH && b->moving)
		{
			b->best_m = -1.f;	// next frame is another state
			if (up || gj_stop_ok(self, j, true))
			{
				gj_clock(clk);
				for (int ss = 0; ss < GJ_SUB; ss++)
				{
					gj_go(j->take, self->s.origin, self->client->ps.viewangles[YAW], SPEED_RUN, &c);
					gj_run_cmd(self, &c, ss);
				}
				return true;
			}
			if (!gj_stop_ok(self, j, false))	// too late to stop: the best there is
			{
				gj_plan_t p;
				gj_pol_t s0 = { 0, 1, false, false, false, self->client->ps.viewangles[YAW] };
				memset(&p, 0, sizeof(p));
				for (int i = 0; i < 96 && b->best_m < 8.f && gj_cand(b->k, i, true, &p); i++)
				{
					s0.side = p.s0;
					const float m = gj_sim(self, j, &p, s0, &lands);
					if (m > b->best_m)
					{
						b->best_m = m;
						b->best = p;
					}
				}
				if (b->best_m >= 0.f)
				{
					b->plan = b->best;
					b->phase = GJ_RUN;
					b->air_t0 = level.framenum;
					b->first = false;
					b->from_move = true;
					b->pol = s0;
					b->pol.side = b->plan.s0;
					gj_last_start[b->k] = level.framenum;
					gj_c[b->k].runs++;
					if (gj_bits() & 8)
						gi.dprintf("GAPJ run bot %d jump %d moving late form %d margin %.0f\n", (int)(self - g_edicts), b->k, b->plan.m, b->best_m);
				}
			}
			b->moving = false;
		}
		if (b->phase == GJ_SEARCH)
		{
			if (sp >= 1.f)
			{
				b->find_t0 = level.framenum;
				b->cand = 0;
			}
			gj_clock(clk);
			// stand, and turn towards the run
			const float bear = RAD2DEG(atan2f(j->take[1] - self->s.origin[1], j->take[0] - self->s.origin[0])), y = self->client->ps.viewangles[YAW];
			for (int ss = 0; ss < GJ_SUB; ss++)
			{
				gj_brake(self->velocity, sp < 1.f && b->best_m >= 32.f ? y : y + 0.12f * (ss + 1) * remainderf(bear - y, 360.f), &c);
				gj_run_cmd(self, &c, ss);
			}
			return true;
		}
	}
	if (b->phase == GJ_WALK)
	{
		if (gj_late(self, b, 0.f))
		{
			gj_look_again(self, b, b->k);
			return false;
		}
		const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]), d = VectorDistanceXY(self->s.origin, (float *)j->start);
		const float r = atan2f(j->start[1] - self->s.origin[1], j->start[0] - self->s.origin[0]), y = self->client->ps.viewangles[YAW];
		const qboolean there = d < 5.f || level.framenum - b->find_t0 > 2 * HZ || !gj_floor(self->s.origin[0] + fminf(d, 24.f) * cosf(r), self->s.origin[1] + fminf(d, 24.f) * sinf(r), self->s.origin[2] + 18.f, 60.f);
		if (there)
		{
			b->phase = GJ_SEARCH;
			b->cand = 0;
			b->best_m = -1.f;
			b->find_t0 = level.framenum;
		}
		for (int ss = 0; ss < GJ_SUB; ss++)
		{
			if (there || d < sp * 0.12f)
				gj_brake(self->velocity, y, &c);
			else
				gj_go(j->start, self->s.origin, y, fminf(SPEED_RUN, 60.f + d * 4.f), &c);
			gj_run_cmd(self, &c, ss);
		}
		return true;
	}
	if (((b->phase == GJ_RUN || b->phase == GJ_BRAKE) && level.framenum - b->air_t0 > (b->pol.last ? GJ_HUNG : GJ_BLOCKED) * HZ) || level.framenum - b->t0 > GJ_LONGEST * HZ)
	{
		gj_c[b->k].missed++;
		gj_end(self, b, "hung");	// the ordinary movement takes over
		return false;
	}
	if (b->phase == GJ_RUN)
	{
		const float m = gj_sim(self, j, &b->plan, b->pol, &lands);
		if (m < 4.f)
		{
			const gj_plan_t old = b->plan;
			const float m2 = gj_replan(self, j, b);
			b->first = false;
			if (m2 < m || m2 < 0.f)
				b->plan = old;
			if (m2 < 0.f && m < 0.f && !b->pol.last && gj_stop_ok(self, j, false))
				b->phase = GJ_BRAKE;
		}
	}
	gj_clock(clk);
	for (int ss = 0; ss < GJ_SUB && IS_ALIVE(self); ss++)
	{
		const qboolean ground = (self->client->ps.pmove.pm_flags & PMF_ON_GROUND) != 0;
		const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
		gj_pass = self;
		if (b->phase == GJ_RUN)
		{
			if (b->pol.last && ground)
			{
				const qboolean ok = gj_inside(j, self->s.origin) > -16.f;
				if (ok && b->first)
					gj_win(b->k, b->from_move, &b->best);
				if (ok)
					gj_c[b->k].landed++;
				else
					gj_c[b->k].missed++;
				b->abort = false;
				if (gj_bits() & 8)
					gi.dprintf("GAPJ %s bot %d jump %d at %.0f %.0f %.0f speed %.0f\n", ok ? "landed" : "missed", (int)(self - g_edicts), b->k, self->s.origin[0], self->s.origin[1],
						self->s.origin[2], sp);
				b->phase = GJ_BRAKE;
				gj_brake(self->velocity, b->pol.view, &c);
			}
			else
			{
				const qboolean was = b->pol.last;
				gj_cmd(j, &b->plan, &b->pol, self->s.origin, self->velocity, ground, &c);
				if (b->pol.last && !was)
				{
					b->take_v = sp;
					b->air_t0 = level.framenum;
					gj_c[b->k].jumps++;
					if (gj_bits() & 8)
						gi.dprintf("GAPJ take-off bot %d jump %d at %.0f %.0f %.0f speed %.0f\n", (int)(self - g_edicts), b->k, self->s.origin[0], self->s.origin[1], self->s.origin[2], sp);
				}
			}
		}
		else
		{
			if (!b->pol.last)
				b->abort = true;
			gj_brake(self->velocity, b->pol.view, &c);
		}
		gj_run_cmd(self, &c, ss);
	}
	if (!IS_ALIVE(self))
	{
		gj_c[b->k].died++;
		if (gj_bits() & 8)
			gi.dprintf("GAPJ died bot %d jump %d %s\n", (int)(self - g_edicts), b->k, b->pol.last ? "after the take-off" : "before the take-off");
		b->phase = GJ_OFF;
		return true;
	}
	if (b->phase == GJ_BRAKE && (self->client->ps.pmove.pm_flags & PMF_ON_GROUND) &&
		self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1] < (b->abort ? 60.f * 60.f : 280.f * 280.f))
	{
		if (b->abort && b->stops < 1)
		{
			b->stops++;	// once more, from standing
			gj_c[b->k].stops++;
			b->abort = b->moving = b->walked = false;
			b->phase = GJ_SEARCH;
			b->cand = 0;
			b->best_m = -1.f;
			b->find_t0 = level.framenum;
			memset(&b->pol, 0, sizeof(b->pol));
			return true;
		}
		if (b->abort)
			gj_c[b->k].aborts++;
		if (self->health < b->hp0)
			gj_c[b->k].hurt++;
		gj_end(self, b, b->abort ? "aborted" : gj_inside(j, self->s.origin) > -16.f ? "landed" : "missed");
	}
	static int next_print;
	if ((gj_bits() & 8) && (level.framenum >= next_print || next_print > level.framenum + 60 * HZ))
	{
		next_print = level.framenum + 60 * HZ;
		BOTLIB_GapGuardSum();
		gi.dprintf("GAPJ time frames %d mean %.2f ms max %.2f ms\n", gj_ms_n, gj_ms / fmax(1, gj_ms_n), gj_ms_max);
		for (int k = 0; k < gj_n; k++)
			gi.dprintf("GAPJ sum jump %d rolls %d search %d noplan %d runs %d stops %d aborts %d jumps %d landed %d missed %d hurt %d died %d | link at %d no: place %d health %d enemy %d landing %d mate %d\n", k, gj_c[k].rolls, gj_c[k].search, gj_c[k].noplan,
				gj_c[k].runs, gj_c[k].stops, gj_c[k].aborts, gj_c[k].jumps, gj_c[k].landed, gj_c[k].missed, gj_c[k].hurt, gj_c[k].died, gj_no[k].at,
				gj_no[k].place, gj_no[k].health, gj_no[k].enemy, gj_no[k].landing, gj_no[k].mate);
	}
	return true;
}

int BOTLIB_GapState(const edict_t *self, vec3_t to, int *phase)
{
	const gj_bot_t *b = &gj_bot[self - g_edicts];
	if (!gj_n || strcmp(gj_map, level.mapname) || b->phase == GJ_OFF || level.framenum - b->last_frame > 1)
		return -1;
	VectorCopy(gj[b->k].land, to);
	*phase = b->phase;
	return b->k;
}
