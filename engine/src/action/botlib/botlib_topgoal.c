// botlib_topgoal.c -- bot_topgoal (bits, default 0 = off): up a ladder and straight down again.
//
// Live's bots are back at a ladder's foot within 5 s of standing on top after 19% of their climbs, people after 7.5% (9 maps). Nearly
// all of it is a goal drawn up there whose way leads back: the route ended on top and the next zone had been drawn below, or the
// model's next draw lies down there. From the first stand on top until the bot has made way onward, a freely drawn goal is weighed
// down if its shortest way from the top passes the ladder's foot. Hunts, guns, mates, lanes, posts and reactions are not touched.
//  1 = log only: TOPG lines, what the draw would have been
//  2 = the draw
//  4 = with 2: not while an enemy is in sight (or was a second ago) or the bot was hit in the last 2 s. People go back down within 5 s of
//      11.5% of their climbs with an enemy in sight at the top, of 5.0% without (14 maps); live's draw counts then
// bot_topgoal_b (test only, default -1 = bot_topgoal): team 2's bits, for head-to-head matches.
#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

#define TG_LOG		1
#define TG_DRAW		2
#define TG_FIGHT	4
#define TG_RISE		72.f		// a climb
#define TG_ONWARD	384.f		// way made from the top
#define TG_FOOT		128.f		// around the ladder's foot
#define TG_ASKS		6			// draws asked for again in one stay
#define TG_MAX_S	10			// with somewhere to go on to
#define TG_DEAD_S	3			// with nowhere
#define TG_SEEN_S	1
#define TG_HIT_S	2

static cvar_t *bot_topgoal, *bot_topgoal_b;
typedef struct
{
	qboolean on, ladder, dead;
	int asked, ground, f0, free_goal, asked_frame, hp, seen, hit;
	vec3_t stand, foot, top;	// last stand on the ground; this climb's first and last
	byte back[MAX_PNODES];
} tg_t;
static tg_t tg[MAX_CLIENTS + 1];
SEAT_STATE(tg, 0)
static float tg_w[MAX_PNODES];
static int tg_from[MAX_PNODES], tg_heap[MAX_PNODES], tg_pos[MAX_PNODES], tg_order[MAX_PNODES], tg_n;

int BOTLIB_TopGoalBits(void)
{
	if (!bot_topgoal)
	{
		bot_topgoal = gi.cvar("bot_topgoal", "0", 0);
		bot_topgoal_b = gi.cvar("bot_topgoal_b", "-1", 0);
	}
	return (int)bot_topgoal->value | (bot_topgoal_b->value > 0 ? (int)bot_topgoal_b->value : 0);
}

static int tg_bits(const edict_t *self)
{
	const int any = BOTLIB_TopGoalBits();
	return !any || bot_topgoal_b->value < 0 || !self->client ? any : self->client->resp.team == TEAM2 ? (int)bot_topgoal_b->value : (int)bot_topgoal->value;
}

static tg_t *tg_of(const edict_t *self)
{
	const int ci = (int)(self - g_edicts);
	return ci > 0 && ci <= MAX_CLIENTS ? &tg[ci] : NULL;
}

static void tg_up(int i)
{
	const int n = tg_heap[i];
	for (int p; i > 0 && tg_w[tg_heap[p = (i - 1) / 2]] > tg_w[n]; i = p)
		tg_pos[tg_heap[i] = tg_heap[p]] = i;
	tg_pos[tg_heap[i] = n] = i;
}

static int tg_pop(void)
{
	const int top = tg_heap[0], n = tg_heap[--tg_n];
	int i = 0;
	for (int c; (c = 2 * i + 1) < tg_n; i = c)
	{
		if (c + 1 < tg_n && tg_w[tg_heap[c + 1]] < tg_w[tg_heap[c]])
			c++;
		if (tg_w[tg_heap[c]] >= tg_w[n])
			break;
		tg_pos[tg_heap[i] = tg_heap[c]] = i;
	}
	if (tg_n)
		tg_pos[tg_heap[i] = n] = i;
	return top;
}

static qboolean tg_at_foot(const tg_t *t, const vec3_t p)
{
	const float dx = p[0] - t->foot[0], dy = p[1] - t->foot[1];
	return dx * dx + dy * dy < TG_FOOT * TG_FOOT && p[2] < 0.5f * (t->foot[2] + t->top[2]);
}

// Shortest ways from the top over the plain link costs: which nodes lie behind the foot, and whether any other way leads on
static void tg_ways(tg_t *t, int from)
{
	int seen = 0;
	memset(t->back, 0, sizeof(t->back));
	for (int i = 0; i < numnodes; i++)
		tg_w[i] = 1e9f, tg_pos[i] = -1;
	tg_w[from] = 0.f;
	tg_from[from] = from;
	tg_heap[0] = from;
	tg_pos[from] = 0;
	tg_n = 1;
	while (tg_n)
	{
		const int n = tg_pop();
		tg_pos[n] = -2;
		tg_order[seen++] = n;
		for (int i = 0; i < nodes[n].num_links; i++)
		{
			const int to = nodes[n].links[i].targetNode, lt = nodes[n].links[i].targetNodeType;
			if (to < 0 || to >= numnodes || tg_pos[to] == -2 || lt == NODE_POI_LOOKAT)
				continue;
			float c = VectorDistance(nodes[n].origin, nodes[to].origin);
			const float fall = nodes[n].origin[2] - nodes[to].origin[2];
			if (fall > 231.f && lt != NODE_LADDER && lt != NODE_LADDER_DOWN)
				c += 300.f + 45.f * max(0.8f * fall - 185.f, 10.f);
			c = tg_w[n] + max(c, 1.f);
			if (c >= tg_w[to])
				continue;
			tg_w[to] = c;
			tg_from[to] = n;
			if (tg_pos[to] < 0)
				tg_pos[tg_heap[tg_n] = to] = tg_n, tg_n++;
			tg_up(tg_pos[to]);
		}
	}
	t->dead = true;
	for (int i = 0; i < seen; i++)
	{
		const int n = tg_order[i];
		t->back[n] = t->back[tg_from[n]] || tg_at_foot(t, nodes[n].origin);
		if (!t->back[n] && VectorDistance(nodes[n].origin, t->top) >= TG_ONWARD)
			t->dead = false;
	}
}

qboolean BOTLIB_TopGoalOn(const edict_t *self)
{
	const tg_t *t = tg_of(self);
	return BOTLIB_TopGoalBits() && t && t->on;
}

// With no way on from the top there is nothing to prefer: live's draw stays, unless it is the sniper's post, which is where it should be
qboolean BOTLIB_TopGoalActs(const edict_t *self)
{
	const tg_t *t = tg_of(self);
	const int bits = tg_bits(self);
	if (!(bits & TG_DRAW) || !t || !t->on)
		return false;
	if ((bits & TG_FIGHT) && (self->bot.see_enemies || (t->seen && level.framenum - t->seen <= TG_SEEN_S * HZ) || (t->hit && level.framenum - t->hit <= TG_HIT_S * HZ)))
		return false;
	return !t->dead || BOTLIB_ModelAtPost(self);
}

qboolean BOTLIB_TopGoalNodeBack(const edict_t *self, int node)
{
	const tg_t *t = tg_of(self);
	return t && t->on && node >= 0 && node < numnodes && t->back[node];
}

qboolean BOTLIB_TopGoalBack(const edict_t *self, const vec3_t pos)
{
	int best = INVALID;
	float bd = 1e9f;
	if (!BOTLIB_TopGoalOn(self))
		return false;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type == NODE_WATER || nodes[i].type == NODE_LADDER)
			continue;
		const float d = VectorDistance((float *)pos, nodes[i].origin);
		if (d < bd)
			bd = d, best = i;
	}
	return BOTLIB_TopGoalNodeBack(self, best);
}

void BOTLIB_TopGoalLog(edict_t *self, const char *what, qboolean would, qboolean got)
{
	const tg_t *t = tg_of(self);
	if ((tg_bits(self) & TG_LOG) && t)
		gi.dprintf("TOPG %s f%d s%d dt%d would %d got %d dead %d\n", what, level.framenum, (int)(self - g_edicts), level.framenum - t->f0, would, got, t->dead);
}

// The route ran out on top and the zone drawn below leads back down: ask the model again instead, a few times a stay.
qboolean BOTLIB_TopGoalAsk(edict_t *self, int node, const char *what)
{
	tg_t *t = tg_of(self);
	if (!BOTLIB_TopGoalOn(self))
		return false;
	const qboolean back = BOTLIB_TopGoalNodeBack(self, node);
	const qboolean ask = back && BOTLIB_TopGoalActs(self) && t->asked < TG_ASKS && (!t->asked || level.framenum > t->asked_frame);
	BOTLIB_TopGoalLog(self, what, back, back && !ask);
	if (!ask)
		return false;
	t->asked++;
	t->asked_frame = level.framenum;
	BOTLIB_ModelRedraw(self);
	return true;
}

qboolean BOTLIB_TopGoalAsked(const edict_t *self, int frames)
{
	const tg_t *t = tg_of(self);
	return t && t->on && t->asked && level.framenum - t->asked_frame <= frames;
}

// The goal just set was drawn freely (not a hunt, a gun, a mate, a lane, a post). The route found for it has the last word: bot_pdrop
// and the like close and price links the short search above does not know.
void BOTLIB_TopGoalFree(edict_t *self)
{
	tg_t *t = tg_of(self);
	const bot_t *b = &self->bot;
	if (!BOTLIB_TopGoalBits() || !t)
		return;
	t->free_goal = b->goal_node;
	if (!t->on || b->state != BOT_MOVE_STATE_MOVE || b->goal_node < 0 || b->goal_node >= numnodes)
		return;
	qboolean foot = false;
	for (int i = max(0, b->node_list_current - 1); i < b->node_list_count && !foot; i++)
		foot = b->node_list[i] >= 0 && b->node_list[i] < numnodes && tg_at_foot(t, nodes[b->node_list[i]].origin);
	BOTLIB_TopGoalLog(self, "route", t->back[b->goal_node], foot);
	t->back[b->goal_node] = foot;
	if (foot)
		BOTLIB_TopGoalAsk(self, b->goal_node, "again");
}

static void tg_end(edict_t *self, tg_t *t, const char *why)
{
	BOTLIB_TopGoalLog(self, why, false, false);
	t->on = false;
}

void BOTLIB_TopGoalFrame(edict_t *self)
{
	tg_t *t = tg_of(self);
	if (!t || !self->client || !tg_bits(self))
		return;
	const int now = level.framenum;
	if (t->ground > now || !IS_ALIVE(self))
	{
		if (t->on && t->ground <= now)
			tg_end(self, t, "died");
		memset(t, 0, offsetof(tg_t, back));
		t->free_goal = INVALID;
		return;
	}
	if (self->health < t->hp)
		t->hit = now;
	t->hp = self->health;
	if (self->bot.see_enemies)
		t->seen = now;
	const float *o = self->s.origin;
	if (!self->groundentity)
	{
		if (self->waterlevel < 2 && OnLadder(self))
			t->ladder = true;
		return;
	}
	if (t->ladder && t->ground && o[2] >= t->stand[2] + TG_RISE)
	{
		const int from = ACEND_FindClosestReachableNode(self, NODE_DENSITY, NODE_ALL);
		t->on = from != INVALID;
		t->asked = 0;
		t->f0 = now;
		VectorCopy(t->stand, t->foot);
		VectorCopy(o, t->top);
		if (t->on)
		{
			tg_ways(t, from);
			BOTLIB_TopGoalLog(self, "top", false, false);
			if (self->bot.goal_node != INVALID && self->bot.goal_node == t->free_goal)
				BOTLIB_TopGoalAsk(self, self->bot.goal_node, "held");
		}
	}
	t->ladder = false;
	t->ground = now;
	VectorCopy(o, t->stand);
	if (!t->on)
		return;
	const float dx = o[0] - t->top[0], dy = o[1] - t->top[1];
	const char *why = tg_at_foot(t, o) ? "foot" : o[2] < 0.5f * (t->foot[2] + t->top[2]) ? "below" : BOTLIB_ModelAtPost(self) ? NULL : dx * dx + dy * dy >= TG_ONWARD * TG_ONWARD || o[2] > t->top[2] + 96.f ? "onward" :
		now - t->f0 >= (t->dead ? TG_DEAD_S : TG_MAX_S) * HZ ? "time" : NULL;
	if (why)
		tg_end(self, t, why);
}
