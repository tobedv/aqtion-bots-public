#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

// bot_loot (v195loot, bits, default 0 = off): a dead player's gun in passing. People whose main gun is out of rounds and magazines have
// rounds again in 25% of the spells, mostly from a gun beside a body on their way; bots in 8%: an empty gun in the hands keeps the game from
// giving them another.
//  1 = out of rounds and nobody in sight for LOOT_CALM s: every 0.3 s, a loaded gun on the floor the bot is about to run over is worth the
//      empty one, which is dropped for it. No step aside: the way stays the bot's own.
//  2 = a BOTLOOT line for every gun changed and the counts once a minute (no names)
//  4 = goes for a gun (below); takes the place of bit 1. bot_loot_k: scale on people's chances (a trip in four fails); bot_loot_file: "<id> <factor>", the player's own
// bot_loot_p: the chance, drawn once per empty spell, that the bot does so at all. bot_loot_b (test only, default -1 = bot_loot): team 2's bits.
// bot_empty goes first: its answers belong to the fight, and nothing is done here until EM_HOLD after it (BOTLIB_EmptyFight).
#define LOOT_CALM 2.0f
#define LOOT_EVERY 0.3f
#define LOOT_AHEAD 0.8f		// s of the bot's way
#define LOOT_MISS 28.f		// the boxes touch at 31
#define LOOT_DZ 36.f

void Drop_Weapon(edict_t *ent, gitem_t *item);

static const int mains[] = { M4_NUM, SNIPER_NUM, MP5_NUM, M3_NUM, HC_NUM };
static cvar_t *bot_loot, *bot_loot_b, *bot_loot_p, *bot_loot_k;
static struct { int next, since, took; qboolean dry, willing; } lb[MAX_CLIENTS + 1];
SEAT_STATE(lb, 0)
static struct { unsigned long spells, willing, chances, dropped, armed, taken; } ls;

static int loot_bits(const edict_t *self)
{
	if (!bot_loot)
	{
		bot_loot = gi.cvar("bot_loot", "0", 0);
		bot_loot_b = gi.cvar("bot_loot_b", "-1", 0);
		bot_loot_p = gi.cvar("bot_loot_p", "1", 0);
		bot_loot_k = gi.cvar("bot_loot_k", "1.5", 0);
	}
	return (int)(bot_loot_b->value >= 0 && self->client->resp.team == TEAM2 ? bot_loot_b->value : bot_loot->value);
}

static qboolean loot_empty(edict_t *self, int num)
{
	const gitem_t *item = FindItemByNum(num);
	return BOTLIB_CheckWeaponLoadedAmmo(self, num) <= 0 && !(item->ammo && self->client->inventory[ITEM_INDEX(FindItem(item->ammo))] > 0);
}

static qboolean loot_has(edict_t *self, int num)
{
	return self->client->inventory[ITEM_INDEX(FindItemByNum(num))] > 0;
}

static edict_t *loot_ahead(edict_t *self)
{
	const float *v = self->velocity, vv = v[0] * v[0] + v[1] * v[1];
	edict_t *best = NULL;
	float bt = LOOT_AHEAD;
	for (int i = 1 + game.maxclients + BODY_QUEUE_SIZE; i < globals.num_edicts; i++)
	{
		edict_t *e = &g_edicts[i];
		if (!e->inuse || !e->item || e->solid != SOLID_TRIGGER || !e->touch || (e->spawnflags & DROPPED_ITEM))
			continue;	// a gun thrown away by hand gives no rounds
		qboolean gun = false;
		for (int k = 0; k < 5 && !gun; k++)
			gun = e->typeNum == mains[k];
		if (!gun || fabsf(e->s.origin[2] - self->s.origin[2]) > LOOT_DZ)
			continue;
		const float dx = e->s.origin[0] - self->s.origin[0], dy = e->s.origin[1] - self->s.origin[1];
		const float t = vv > 50.f * 50.f ? Q_clipf((dx * v[0] + dy * v[1]) / vv, 0.f, LOOT_AHEAD) : 0.f;
		if (t >= bt || fabsf(dx - v[0] * t) > LOOT_MISS || fabsf(dy - v[1] * t) > LOOT_MISS)
			continue;
		if (gi.trace(self->s.origin, NULL, NULL, e->s.origin, self, MASK_SOLID).fraction < 1.f)
			continue;
		bt = t;
		best = e;
	}
	return best;
}

// bit 2: living time with 2 or 3 left of both teams, how much of it dry or without a main gun, and the guns, by team; one line a round
static struct { unsigned long left, dry, none, live, took, own, thrown, lost; } lt[3];
static struct { int has, thrown, entered; } ltb[MAX_CLIENTS + 1];
SEAT_STATE(ltb, 0)
static int lt_go;		// the frame of the go

static void loot_count(edict_t *self, int cn)
{
	static qboolean on;
	if (on && !team_round_going)
		gi.dprintf("BOTLOOT sum: t1 left %lu dry %lu none %lu live %lu took %lu own %lu thrown %lu lost %lu | t2 left %lu dry %lu none %lu live %lu took %lu own %lu thrown %lu lost %lu\n",
			lt[1].left, lt[1].dry, lt[1].none, lt[1].live, lt[1].took, lt[1].own, lt[1].thrown, lt[1].lost, lt[2].left, lt[2].dry, lt[2].none, lt[2].live, lt[2].took,
			lt[2].own, lt[2].thrown, lt[2].lost);
	on = team_round_going;
	if (!on || lights_camera_action)
		lt_go = level.framenum;
	const int team = self->client->resp.team;
	if (!on || lights_camera_action || !IS_ALIVE(self) || team < TEAM1 || team > TEAM2 || ltb[cn].entered != self->client->resp.enterframe)
	{
		ltb[cn].has = -1;
		ltb[cn].thrown = 0;
		ltb[cn].entered = self->client->resp.enterframe;
		return;
	}
	int alive = 0, has = 0;
	qboolean rounds = false;
	for (int i = 1; i <= game.maxclients; i++)
		alive += g_edicts[i].inuse && g_edicts[i].client && IS_ALIVE(&g_edicts[i]) && g_edicts[i].client->resp.team >= TEAM1 && g_edicts[i].client->resp.team <= TEAM2;
	for (int k = 0; k < 5; k++)
		if (loot_has(self, mains[k]))
		{
			has |= 1 << k;
			rounds = rounds || !loot_empty(self, mains[k]);
			if (ltb[cn].has >= 0 && !(ltb[cn].has & 1 << k))
			{
				if (BOTLIB_CheckWeaponLoadedAmmo(self, mains[k]) > 0)
					lt[team].took++;
				else
					lt[team].own++;
			}
		}
	lt[team].live++;
	if (alive == 2 || alive == 3)
	{
		lt[team].left++;
		lt[team].dry += has && !rounds;
		lt[team].none += !has;
	}
	if (ltb[cn].thrown && (has || level.framenum - ltb[cn].thrown > 3 * HZ))
	{
		lt[team].lost += !has;
		ltb[cn].thrown = 0;
	}
	ltb[cn].has = has;
}

static void loot_print(void)
{
	static int next;
	if (level.framenum < next && next <= level.framenum + 120 * HZ)
		return;
	next = level.framenum + 60 * HZ;
	gi.dprintf("BOTLOOT cum: empty %lu willing %lu guns ahead %lu dropped for one %lu | rounds again %lu of these after a drop %lu\n", ls.spells, ls.willing,
		ls.chances, ls.dropped, ls.armed, ls.taken);
}

// --- bot_loot 4: going for a gun -----------------------------------------------------------------------------------------------
// People with half a magazine or less and nothing spare go for a dead player's gun; the less is left, the nearer it lies and if they see
// it, the more often (1,397 pickup games). One draw a bot, kept LOOT_DRAW s, against that chance: asked again as the bot moves.
// Known guns only: in sight now, seen this round, or of a player the bot killed. The route is the usual one (BOTLIB_IntentGoto), without a
// drop that hurts; the own gun goes just before the touch. An enemy in view ends it, except with a dry or nearly dry gun, as with people.
#define LG_MAX 64
#define LG_DRAW 8.f
#define LG_SIGHT 1000.f
#define LG_WAY 1400.f			// the longest way looked at
#define LG_FALL 180.f			// link down: a fall begins to hurt at about 188
#define LG_NEAR 160.f			// straight at it from here
#define LG_THROW 32.f			// the boxes touch at 33
#define LG_TOUCH 26.f
#define LG_AVOID 10
#define LG_BANDS 6

typedef struct { edict_t *e; int since, killer, kind, node; vec3_t pos; qboolean rest; } lg_gun_t;
typedef struct
{
	int seen[LG_MAX], avoid[LG_MAX];	// frame it was last in sight; not again before
	int going, since, until, route_next, fails;	// going: slot + 1
	int draw_until, ask;
	float u, way;
	qboolean thrown, routed;
	int entered;
} lg_bot_t;

static lg_gun_t lg[LG_MAX];
static lg_bot_t lgb[MAX_CLIENTS + 1];
SEAT_STATE(lgb, 0)
enum { LN_REST, LN_NODE, LN_AVOID, LN_UNSEEN, LN_CHANCE, LN_WAY, LN_NUM };
static struct { unsigned long no[LN_NUM], asked, go, noroute, enemy, late, gone, thrown, taken, passing; } lgs;
static const float lg_band[LG_BANDS] = { 50.f, 150.f, 250.f, 400.f, 600.f, 850.f };
// taken within 8 s, gun in sight, nothing spare: dry or nearly; M4 up to half; a rifle's last rounds
static const float lg_p[3][LG_BANDS] = { { .57f, .43f, .32f, .245f, .165f, .11f }, { .45f, .32f, .25f, .175f, .125f, .08f }, { .26f, .21f, .14f, .105f, .075f, .05f } };
// nearly on the way, rounds left or a magazine spare: by the share of the magazine left (0, 1/4, 1/2, 3/4, less than full), M4 and rifle
static const float lg_pass[2][2][5] = { { { 0.f, 0.f, 0.f, .23f, .14f }, { .19f, .17f, .16f, .10f, .05f } }, { { 0.f, 0.f, 0.f, .10f, .07f }, { .48f, .26f, .08f, .035f, .02f } } };
static float lg_own[257];	// the player's own habit against everybody's
static qboolean lg_reread = true;	// the roster can change with the map or with a bot, and its numbers with it

static void lg_load(void)
{
	static char path[MAX_OSPATH];
	static cvar_t *file;
	if (!file)
		file = gi.cvar("bot_loot_file", "", 0);
	if (!lg_reread && !strncmp(path, file->string, sizeof(path) - 1))
		return;
	lg_reread = false;
	Q_strlcpy(path, file->string, sizeof(path));
	for (int i = 0; i < 257; i++)
		lg_own[i] = 1.f;
	FILE *f = path[0] ? fopen(path, "r") : NULL;
	if (!f)
	{
		if (path[0])
			gi.dprintf("BOTLOOT: can't open '%s'\n", path);
		return;
	}
	char line[128], id[64];
	float v;
	int n = 0;
	while (fgets(line, sizeof(line), f))
		if (line[0] != '#' && sscanf(line, "%63s %f", id, &v) == 2)
		{
			const int p = BOTLIB_PERSONA_Find(id);
			if (p > 0 && p < 257)
			{
				lg_own[p] = Q_clipf(v, 0.3f, 2.f);
				n++;
			}
		}
	fclose(f);
	gi.dprintf("BOTLOOT: %d players from %s\n", n, path);
}

static int lg_num(const edict_t *self)
{
	const int cn = (int)(self - g_edicts);
	return self->client && self->is_bot && cn > 0 && cn <= MAX_CLIENTS && (loot_bits(self) & 4) && BOTLIB_IntentOn() ? cn : 0;
}

qboolean BOTLIB_LootOn(const edict_t *self)
{
	return lg_num(self) > 0;
}

// Level, a free way for the body and floor under it
static qboolean lg_clear(const edict_t *self, vec3_t at, vec3_t gun, vec3_t dir)
{
	static const vec3_t maxs = { 16.f, 16.f, 32.f }, mins = { -16.f, -16.f, -24.f + STEPSIZE };
	vec3_t to, down, from;
	VectorCopy(gun, to);
	to[2] += 10.f;		// a gun rests 15 over the floor, a player 24
	VectorSubtract(to, at, dir);
	const float dz = dir[2];
	dir[2] = 0.f;
	const float d = VectorNormalize(dir);
	if (d > LG_NEAR || fabsf(dz) > 40.f)
		return false;
	// The boxes touch at 31: against a wall or a crate that much is enough
	const trace_t way = gi.trace(at, (float *)mins, (float *)maxs, to, (edict_t *)self, self ? MASK_PLAYERSOLID : MASK_SOLID);
	if (way.startsolid || (way.fraction < 1.f && (fabsf(way.endpos[0] - to[0]) > LG_TOUCH || fabsf(way.endpos[1] - to[1]) > LG_TOUCH)))
		return false;
	for (float k = 24.f; k < d; k += 24.f)
	{
		VectorMA(at, k, dir, from);
		from[2] += dz * k / d;
		VectorCopy(from, down);
		down[2] -= 48.f;
		const trace_t tr = gi.trace(from, tv(-8, -8, 0), tv(8, 8, 0), down, (edict_t *)self, MASK_SOLID | MASK_WATER);
		if (tr.fraction >= 1.f || (tr.contents & MASK_WATER))
			return false;
	}
	return true;
}

static int lg_node(const vec3_t pos)
{
	int best = INVALID;
	float bd = LG_NEAR;
	vec3_t dir;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type == NODE_WATER || nodes[i].type == NODE_LADDER || fabsf(nodes[i].origin[2] - pos[2]) > 48.f)
			continue;
		const float d = VectorDistance(nodes[i].origin, (float *)pos);
		if (d < bd && lg_clear(NULL, nodes[i].origin, (float *)pos, dir))
		{
			bd = d;
			best = i;
		}
	}
	return best;
}

static qboolean lg_is(const edict_t *e)
{
	if (!e->inuse || !e->item || e->solid != SOLID_TRIGGER || !(e->spawnflags & DROPPED_PLAYER_ITEM) || (e->spawnflags & DROPPED_ITEM))
		return false;
	for (int k = 0; k < 5; k++)
		if (e->typeNum == mains[k])
			return true;
	return false;
}

// Once a tick for all bots: the guns on the floor. A freed slot isn't used again for half a second, so none changes unseen
static void lg_scan(void)
{
	static int last = -1;
	static char map[MAX_QPATH];
	if (strcmp(map, level.mapname))
	{
		Q_strlcpy(map, level.mapname, sizeof(map));
		last = -1;
	}
	if (last == level.framenum || (last >= 0 && last < level.framenum && level.framenum - last < max(1, HZ / 10)))
		return;
	const qboolean fresh = last > level.framenum || last < 0;
	last = level.framenum;
	if (fresh)
	{
		lg_reread = true;
		memset(lg, 0, sizeof(lg));
		memset(lgb, 0, sizeof(lgb));
	}
	for (int s = 0; s < LG_MAX; s++)
		if (lg[s].e && (!lg_is(lg[s].e) || lg[s].e->typeNum != lg[s].kind))
			lg[s].e = NULL;
	for (int i = 1 + game.maxclients + BODY_QUEUE_SIZE; i < globals.num_edicts; i++)
	{
		edict_t *e = &g_edicts[i];
		if (!lg_is(e))
			continue;
		int s = 0, room = -1;
		for (; s < LG_MAX && lg[s].e != e; s++)
			if (!lg[s].e && room < 0)
				room = s;
		if (s == LG_MAX)
		{
			if (room < 0)
				continue;
			s = room;
			memset(&lg[s], 0, sizeof(lg[s]));
			lg[s].e = e;
			lg[s].since = level.framenum;
			lg[s].kind = e->typeNum;
			lg[s].node = INVALID;
			const edict_t *o = e->owner;
			lg[s].killer = o && o->client && o->client->attacker && o->client->attacker != o ? (int)(o->client->attacker - g_edicts) : 0;
			for (int c = 0; c <= MAX_CLIENTS; c++)
			{
				lgb[c].seen[s] = lgb[c].avoid[s] = 0;
				if (lgb[c].going == s + 1)
					lgb[c].going = 0;
			}
		}
		const qboolean rest = e->groundentity && VectorLength(e->velocity) < 1.f;
		if (rest && (!lg[s].rest || VectorDistance(lg[s].pos, e->s.origin) > 8.f))
		{
			VectorCopy(e->s.origin, lg[s].pos);
			lg[s].node = lg_node(lg[s].pos);
		}
		lg[s].rest = rest;
	}
}

static int lg_full(const edict_t *self, int num)
{
	const gclient_t *c = self->client;
	return num == M4_NUM ? c->m4_max : num == SNIPER_NUM ? c->sniper_max : num == MP5_NUM ? c->mp5_max : num == M3_NUM ? c->shot_max : c->cannon_max;
}

// -1 nothing to look for, 0 dry (or no gun at all), 1 half or less and nothing spare, 2 more than that; near: a quarter or less
static int lg_state(edict_t *self, qboolean *near, float *left, qboolean *spare)
{
	int st = 0;
	*near = true;
	*left = 0.f;
	*spare = false;
	for (int k = 0; k < 5; k++)
	{
		if (!loot_has(self, mains[k]))
			continue;
		const gitem_t *item = FindItemByNum(mains[k]);
		const int r = BOTLIB_CheckWeaponLoadedAmmo(self, mains[k]), full = max(1, lg_full(self, mains[k]));
		const qboolean sp = item->ammo && self->client->inventory[ITEM_INDEX(FindItem(item->ammo))] > 0;
		const int s = r <= 0 && !sp ? 0 : r * 2 <= full && !sp ? 1 : r < full ? 2 : -1;
		if (s < 0)
			return -1;
		if (s > st)
		{
			st = s;
			*left = (float)r / full;
			*spare = sp;
			*near = r * 4 <= full && !sp;
		}
	}
	return st;
}

static float lg_chance(const edict_t *self, int s, int st, qboolean near, float d, qboolean sight, qboolean threat)
{
	if (st > 1)
		return 0.f;
	int b = 0;
	while (b < LG_BANDS - 1 && d > lg_band[b + 1])
		b++;
	const float *row = lg_p[!st ? 0 : loot_has((edict_t *)self, SNIPER_NUM) ? 2 : near ? 0 : 1];
	const float f = b < LG_BANDS - 1 ? Q_clipf((d - lg_band[b]) / (lg_band[b + 1] - lg_band[b]), 0.f, 1.f) : 0.f;
	float p = b < LG_BANDS - 1 ? row[b] + f * (row[b + 1] - row[b]) : row[b];
	if (!sight)
		p *= lg[s].killer == (int)(self - g_edicts) ? 0.62f : 0.43f;
	if (threat)
		p *= 0.7f;
	if (lg[s].kind == SNIPER_NUM && !loot_has((edict_t *)self, SNIPER_NUM))
		p *= 1.2f;
	const int per = self->bot.skill.persona;
	if (per > 0 && per < 257)
		p *= lg_own[per];
	return min(0.95f, p * bot_loot_k->value);
}

// The way to every node within LG_WAY without a drop that hurts, from the node the bot is at or runs to. Leaves its route alone
static const float *lg_ways(edict_t *self)
{
	static float w[MAX_PNODES];
	static struct { float d; int n; } h[MAX_PNODES * 4];
	const bot_t *b = &self->bot;
	const int cur = b->current_node;
	int hn = 0;
	if (cur == INVALID || cur >= numnodes || numnodes > MAX_PNODES || VectorDistance(self->s.origin, nodes[cur].origin) > 160.f)
		return NULL;
	for (int i = 0; i < numnodes; i++)
		w[i] = 1e9f;
	w[cur] = VectorDistance(self->s.origin, nodes[cur].origin);
	h[hn].d = w[cur];
	h[hn++].n = cur;
	while (hn)
	{
		const float d = h[0].d;
		const int n = h[0].n;
		const float ld = h[--hn].d;
		const int ln = h[hn].n;
		int at = 0;
		for (int c; (c = 2 * at + 1) < hn; at = c)
		{
			if (c + 1 < hn && h[c + 1].d < h[c].d)
				c++;
			if (ld <= h[c].d)
				break;
			h[at] = h[c];
		}
		h[at].d = ld;
		h[at].n = ln;
		if (d > w[n])
			continue;
		for (int l = 0; l < nodes[n].num_links; l++)
		{
			const int t = nodes[n].links[l].targetNode, ty = nodes[n].links[l].targetNodeType;
			if (t == INVALID || t >= numnodes || !nodes[t].inuse || ty == NODE_POI_LOOKAT)
				continue;
			const float dn = d + VectorDistance(nodes[n].origin, nodes[t].origin);
			if (dn >= w[t] || dn > LG_WAY || hn >= MAX_PNODES * 4)
				continue;
			if (nodes[n].origin[2] - nodes[t].origin[2] > LG_FALL && ty != NODE_LADDER && ty != NODE_LADDER_UP && ty != NODE_LADDER_DOWN && nodes[t].type != NODE_WATER)
				continue;
			if (BOTLIB_ClimbNotForTeam(self, n, t) || BOTLIB_LadderStallBlocked(self, n, t) || BOTLIB_LinkAvoided(self, n, t))
				continue;
			w[t] = dn;
			int i = hn++;
			for (; i && h[(i - 1) / 2].d > dn; i = (i - 1) / 2)
				h[i] = h[(i - 1) / 2];
			h[i].d = dn;
			h[i].n = t;
		}
	}
	return w;
}

static qboolean lg_route_hurts(const bot_t *b)
{
	int n = b->current_node;
	// a way of one link has no list
	if (b->node_list_count <= 0 && n != INVALID && n < numnodes && b->goal_node != INVALID && b->goal_node < numnodes && nodes[n].type != NODE_LADDER &&
		nodes[b->goal_node].type != NODE_LADDER && nodes[b->goal_node].type != NODE_WATER && nodes[n].origin[2] - nodes[b->goal_node].origin[2] > LG_FALL)
		return true;
	for (int i = max(0, b->node_list_current); i < b->node_list_count && i < MAX_NODELIST; i++)
	{
		const int t = b->node_list[i];
		if (t == INVALID || t >= numnodes)
			break;
		if (n != INVALID && n < numnodes && nodes[n].type != NODE_LADDER && nodes[t].type != NODE_LADDER && nodes[t].type != NODE_WATER && nodes[n].origin[2] - nodes[t].origin[2] > LG_FALL)
			return true;
		n = t;
	}
	return false;
}

static qboolean lg_route(edict_t *self, int node)
{
	bot_t *b = &self->bot;
	static bot_t was;
	was = *b;
	const int timeout = self->node_timeout;
	botlib_sll_t list = self->pathList;
	self->pathList.head = self->pathList.tail = NULL;	// the search empties what it finds here
	const qboolean ok = BOTLIB_IntentGoto(self, node) && !lg_route_hurts(b);
	botlib_sll_t *old = ok ? &list : &self->pathList;
	while (!SLLempty(old))
		SLLpop_front(old);
	if (ok)
		return true;
	self->pathList = list;
	memcpy(b->node_list, was.node_list, sizeof(b->node_list));
	b->node_list_count = was.node_list_count;
	b->node_list_current = was.node_list_current;
	b->node_random_path = was.node_random_path;
	b->current_node = was.current_node;
	b->next_node = was.next_node;
	b->goal_node = was.goal_node;
	b->state = was.state;
	b->tele_goal = was.tele_goal;
	self->node_timeout = timeout;
	return false;
}

static qboolean lg_straight(edict_t *self, int s, vec3_t dir)
{
	return lg_clear(self, self->s.origin, lg[s].pos, dir);
}

static void lg_end(edict_t *self, int cn, const char *why, unsigned long *count, qboolean avoid)
{
	lg_bot_t *g = &lgb[cn];
	const int s = g->going - 1;
	(*count)++;
	DLOG(BOTLIB_DLogLoot(self, "loot-end", why, -1.f, 0.f, lg[s].pos); BOTLIB_DLogGoalEnd(self, "loot-end"));
	if (avoid)
		g->avoid[s] = level.framenum + LG_AVOID * HZ;
	if (loot_bits(self) & 2)
		gi.dprintf("%s BOTLOOT end: bot %d %s after %.1f s, way %.0f, now %.0f u away%s t %.1f\n", self->client->pers.netname, cn, why, (level.framenum - g->since) * FRAMETIME, g->way,
			VectorDistance(self->s.origin, lg[s].pos), g->thrown ? ", own gun thrown" : "", (level.framenum - lt_go) * FRAMETIME);
	g->going = 0;
	g->draw_until = 0;
	g->thrown = false;
	if (g->routed && self->bot.goal_node == lg[s].node && !self->bot.touching_ladder && self->groundentity)
	{
		self->bot.goal_node = INVALID;	// back to the directors
		self->bot.node_list_count = 0;
		self->bot.state = BOT_MOVE_STATE_NAV;
	}
}

qboolean BOTLIB_LootGoing(const edict_t *self)
{
	const int cn = lg_num(self);
	return cn && lgb[cn].going;
}

static qboolean lg_ready(edict_t *self)
{
	return IS_ALIVE(self) && team_round_going && !lights_camera_action && !BOTLIB_DrillBot(self);
}

// In intent_think, after the directors: true = the bot is on its way to a gun and the route is set
qboolean BOTLIB_LootRoute(edict_t *self)
{
	const int cn = lg_num(self);
	if (!cn)
		return false;
	lg_scan();
	lg_bot_t *g = &lgb[cn];
	bot_t *b = &self->bot;
	if (g->entered != self->client->resp.enterframe)
	{
		// another bot in this slot
		memset(g, 0, sizeof(*g));
		g->entered = self->client->resp.enterframe;
		lg_reread = true;
		for (int s = 0; s < LG_MAX; s++)
			if (lg[s].killer == cn)
				lg[s].killer = 0;
	}
	lg_load();
	if (!lg_ready(self))
	{
		g->going = 0;
		g->draw_until = 0;
		return false;
	}
	const int now = level.framenum;
	vec3_t eyes, dir;
	VectorCopy(self->s.origin, eyes);
	eyes[2] += self->viewheight;
	if ((now / max(1, HZ / 10) + cn) % 5 == 0)
		for (int s = 0; s < LG_MAX; s++)
			if (lg[s].e && lg[s].rest && VectorDistance(eyes, lg[s].pos) < LG_SIGHT && infront(self, lg[s].e) &&
				gi.trace(eyes, NULL, NULL, lg[s].pos, self, MASK_OPAQUE).fraction >= 1.f)
				g->seen[s] = now;

	qboolean near, spare;
	float left;
	const int st = lg_state(self, &near, &left, &spare);
	const qboolean enemy = b->see_enemies;
	if (g->going)
	{
		const int s = g->going - 1;
		if (!lg[s].e)
		{
			qboolean got = false;
			for (int k = 0; k < 5 && g->thrown; k++)
				got = got || (loot_has(self, mains[k]) && BOTLIB_CheckWeaponLoadedAmmo(self, mains[k]) > 0);
			lg_end(self, cn, got || st < 0 ? "taken" : "gone", got || st < 0 ? &lgs.taken : &lgs.gone, false);
		}
		else if (enemy && !g->thrown && (!near || lg_chance(self, s, 0, true, VectorDistance(self->s.origin, lg[s].pos), true, true) <= g->u))
			lg_end(self, cn, "enemy", &lgs.enemy, false);
		else if (st < 0)
			lg_end(self, cn, "reloaded", &lgs.gone, false);
		else if (now > g->until)
			lg_end(self, cn, "late", &lgs.late, true);
	}
	if (!g->going)
	{
		if (st < 0 || (enemy && !near) || now < g->ask || !self->groundentity || b->touching_ladder || self->waterlevel > 1)
			return false;
		g->ask = now + HZ / 2;
		if (now >= g->draw_until)
		{
			g->u = random();
			g->draw_until = now + (int)(LG_DRAW * HZ);
		}
		const float *w = NULL;
		float bp = g->u;
		int best = -1;
		int why = -1;		// of the nearest within 300 u
		float wd = 300.f;
		for (int s = 0; s < LG_MAX; s++)
		{
			if (!lg[s].e)
				continue;
			const float d = VectorDistance(self->s.origin, lg[s].e->s.origin);
			const int no = !lg[s].rest ? LN_REST : lg[s].node == INVALID ? LN_NODE : now < g->avoid[s] ? LN_AVOID : !g->seen[s] && lg[s].killer != cn ? LN_UNSEEN : LN_CHANCE;
			const qboolean nearest = st < 2 && d < wd;
			if (nearest)
			{
				wd = d;
				why = no;
			}
			if (no != LN_CHANCE)
				continue;
			const qboolean sight = g->seen[s] && now - g->seen[s] < HZ;
			float p;
			if (st > 1)
			{
				// only with the gun nearly on the route it has
				if (d > 200.f || !sight || b->state != BOT_MOVE_STATE_MOVE)
					continue;
				qboolean on = false;
				for (int i = max(0, b->node_list_current); i < b->node_list_count && i < MAX_NODELIST && !on; i++)
				{
					const int n = b->node_list[i];
					if (n == INVALID || n >= numnodes || VectorDistance(self->s.origin, nodes[n].origin) > 500.f)
						break;
					on = d + VectorDistance(lg[s].pos, nodes[n].origin) - VectorDistance(self->s.origin, nodes[n].origin) < 60.f;
				}
				p = on ? min(.95f, lg_pass[loot_has(self, SNIPER_NUM) ? 1 : 0][spare ? 1 : 0][Q_clip((int)ceilf(left * 4.f), 0, 4)] * bot_loot_k->value) : 0.f;
			}
			else
				p = lg_chance(self, s, st, near, d, sight, enemy);
			if (p <= bp)
				continue;
			if (!w && !(w = lg_ways(self)))
				return false;
			const float way = w[lg[s].node] + VectorDistance(nodes[lg[s].node].origin, lg[s].pos);
			if (nearest)
				why = LN_WAY;
			if (way > LG_WAY || (st > 1 && way > 300.f))
				continue;
			if (st < 2)
				p = lg_chance(self, s, st, near, max(d, way / 1.3f), sight, enemy);
			if (p <= bp)
				continue;
			bp = p;
			best = s;
			g->way = way;
		}
		lgs.asked++;
		if (best < 0)
		{
			if (why >= 0)
				lgs.no[why]++;
			return false;
		}
		g->going = best + 1;
		g->since = now;
		g->until = now + (int)((5.f + g->way / 200.f) * HZ);
		g->route_next = g->fails = 0;
		g->thrown = g->routed = false;
		lgs.go++;
		lgs.passing += st > 1;
		DLOG(BOTLIB_DLogLoot(self, "loot", st > 1 ? "in-passing" : "empty", bp, g->way, lg[best].pos));
		if (loot_bits(self) & 2)
			gi.dprintf("%s BOTLOOT go: bot %d gun %d state %d left %.2f, %.0f u away, way %.0f, %s%s, chance %.2f\n", self->client->pers.netname, cn, lg[best].kind, st, left,
				VectorDistance(self->s.origin, lg[best].pos), g->way, g->seen[best] && now - g->seen[best] < HZ ? "in sight" : "out of sight", enemy ? ", enemy" : "", bp);
	}
	const int s = g->going - 1;
	qboolean on = lg_straight(self, s, dir) || (b->goal_node == lg[s].node && b->state == BOT_MOVE_STATE_MOVE && !lg_route_hurts(b)) || !self->groundentity || b->touching_ladder;
	if (!on && now >= g->route_next)
	{
		g->route_next = now + HZ / 2;
		DLOG(BOTLIB_DLogGoal(self, "loot"));
		on = lg_route(self, lg[s].node);
		g->routed = g->routed || on;
		if (!on && (g->fails++ == 0 || g->fails > 3))
		{
			lg_end(self, cn, "no route", &lgs.noroute, true);
			return false;
		}
	}
	if (!on)
		return b->state == BOT_MOVE_STATE_MOVE;
	b->intent.hold_until = 0;
	b->intent.dodge = INTENT_DODGE_NONE;
	if (b->intent.speed < INTENT_RUN || VectorDistance(self->s.origin, lg[s].pos) < 250.f)
		b->intent.speed = INTENT_RUN;
	return true;
}

// In the arbiter, on the ground: the way to the gun goes before the fight's steps and stops
qboolean BOTLIB_LootExec(edict_t *self)
{
	const int cn = lg_num(self);
	if (!cn || !lgb[cn].going || self->client->bandaging || !lg_ready(self))
		return false;
	bot_input_t *bi = &self->bot.bi;
	vec3_t dir;
	if (lg[lgb[cn].going - 1].e && lg_straight(self, lgb[cn].going - 1, dir))
	{
		VectorCopy(dir, bi->dir);
		bi->speed = BOTLIB_HandArrive(self, lg[lgb[cn].going - 1].pos, SPEED_RUN);
		bi->actionflags &= ~(ACTION_JUMP | ACTION_BOXJUMP);
		self->bot.node_travel_time = 0;
	}
	else if (self->bot.state != BOT_MOVE_STATE_MOVE || VectorEmpty(bi->dir))
		return false;
	bi->actionflags &= ~ACTION_CROUCH;
	return true;
}

// Before the weapon choice, with this frame's enemy known: the own gun goes when the other is a step away
static void lg_throw(edict_t *self, int cn)
{
	lg_bot_t *g = &lgb[cn];
	vec3_t dir;
	if (!g->going || !lg_ready(self))
		return;
	const int s = g->going - 1;
	qboolean near, spare;
	float left;
	edict_t *e = lg[s].e;
	if (!e || !lg_is(e) || g->thrown || VectorDistance(e->s.origin, lg[s].pos) > 8.f || fabsf(self->s.origin[0] - e->s.origin[0]) > LG_THROW ||
		fabsf(self->s.origin[1] - e->s.origin[1]) > LG_THROW || !lg_straight(self, s, dir))
		return;
	const int st = lg_state(self, &near, &left, &spare);
	if (st < 0 || (self->bot.see_enemies && !near))
		return;
	if (self->client->unique_weapon_total < unique_weapons->value + (INV_AMMO(self, BAND_NUM) ? 1 : 0) && !loot_has(self, lg[s].kind))
		return;		// a hand free: the touch is enough
	int drop = 0, least = 1 << 20;
	for (int k = 0; k < 5; k++)
		if (loot_has(self, mains[k]) && (mains[k] == lg[s].kind || (!loot_has(self, lg[s].kind) && BOTLIB_CheckWeaponLoadedAmmo(self, mains[k]) < least)))
		{
			drop = mains[k];
			least = BOTLIB_CheckWeaponLoadedAmmo(self, mains[k]);
		}
	if (!drop)
		return;
	const int had = self->client->unique_weapon_total;
	Drop_Weapon(self, FindItemByNum(drop));
	if (self->client->unique_weapon_total >= had)
		return;		// bandaging or changing guns: next frame
	g->thrown = true;
	lgs.thrown++;
	if (loot_bits(self) & 2)
	{
		lt[self->client->resp.team == TEAM2 ? 2 : 1].thrown++;
		ltb[cn].thrown = level.framenum;
		for (int k = 0; k < 5; k++)
			if (mains[k] == drop && ltb[cn].has > 0)
				ltb[cn].has &= ~(1 << k);
	}
}

static void lg_print(void)
{
	static int next;
	if (level.framenum < next && next <= level.framenum + 120 * HZ)
		return;
	next = level.framenum + 60 * HZ;
	gi.dprintf("BOTLOOT go cum: asked %lu go %lu (in passing %lu) | thrown %lu taken %lu | no route %lu enemy %lu late %lu gone %lu\n", lgs.asked, lgs.go, lgs.passing,
		lgs.thrown, lgs.taken, lgs.noroute, lgs.enemy, lgs.late, lgs.gone);
	gi.dprintf("BOTLOOT stays cum, nearest within 300 u: not at rest %lu no place %lu left alone %lu not seen %lu chance %lu way %lu\n", lgs.no[LN_REST], lgs.no[LN_NODE],
		lgs.no[LN_AVOID], lgs.no[LN_UNSEEN], lgs.no[LN_CHANCE], lgs.no[LN_WAY]);
}

// Before the weapon choice
void BOTLIB_LootThink(edict_t *self)
{
	const int cn = (int)(self - g_edicts), bits = self->client ? loot_bits(self) : 0;
	if (!bits || cn < 1 || cn > MAX_CLIENTS || !self->is_bot)
		return;
	if (bits & 2)
	{
		loot_print();
		loot_count(self, cn);
	}
	if (lg_num(self))
	{
		if (bits & 2)
			lg_print();
		lg_throw(self, cn);
	}
	if (!IS_ALIVE(self) || lights_camera_action || !team_round_going)
	{
		lb[cn].dry = false;
		return;
	}
	qboolean dry = true;
	for (int k = 0; k < 5; k++)
		dry = dry && (!loot_has(self, mains[k]) || loot_empty(self, mains[k]));
	if (!dry)
	{
		if (lb[cn].dry)
		{
			ls.armed++;
			ls.taken += lb[cn].took > 0;
			if (bits & 2)
				gi.dprintf("BOTLOOT rounds again after %.1f s, %s\n", (level.framenum - lb[cn].since) * FRAMETIME, lb[cn].took ? "gun changed" : "no gun dropped here");
		}
		lb[cn].dry = false;
		return;
	}
	if (!lb[cn].dry)
	{
		lb[cn].dry = true;
		lb[cn].since = level.framenum;
		lb[cn].took = lb[cn].next = 0;
		lb[cn].willing = (bits & 1) && random() < bot_loot_p->value;
		ls.spells++;
		ls.willing += lb[cn].willing;
	}
	if (!(bits & 1) || lg_num(self) || !lb[cn].willing || level.framenum < lb[cn].next || self->bot.see_enemies || BOTLIB_EmptyFight(self) ||
		(level.framenum - self->bot.aim.last_seen_frame) * FRAMETIME < LOOT_CALM)
		return;
	lb[cn].next = level.framenum + (int)(LOOT_EVERY * HZ);
	edict_t *e = loot_ahead(self);
	if (!e)
		return;
	ls.chances++;
	// also with a bandolier's free hand: the weapon choice stays with the gun chosen at the start, empty or not
	int drop = loot_has(self, e->typeNum) ? e->typeNum : 0;
	for (int k = 0; k < 5 && !drop; k++)
		if (loot_has(self, mains[k]))
			drop = mains[k];
	if (!drop)
		return;	// no gun left: the touch is enough
	const int had = self->client->unique_weapon_total;
	Drop_Weapon(self, FindItemByNum(drop));
	if (self->client->unique_weapon_total >= had)
		return;	// bandaging or changing guns
	lb[cn].took++;
	ls.dropped++;
	if (bits & 2)
		gi.dprintf("BOTLOOT gun %d for gun %d, %.0f u ahead at %.0f u/s, %.1f s empty\n", drop, e->typeNum, VectorDistance(self->s.origin, e->s.origin), VectorLength(self->velocity),
			(level.framenum - lb[cn].since) * FRAMETIME);
}
