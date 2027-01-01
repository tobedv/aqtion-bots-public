// botlib_pdrop.c -- bot_pdrop (bits, default 0 = off): people's drops as nav links (v102drop).
//
// Bots climb down ladders about ten times as often as people (V93 0.30 trips an alive minute, people 0.03): people come down from
// high ground by dropping off an edge, and for most bot paths through a ladder the nav has no other way down. From people's 10 Hz
// frames (v102drop an/dropmine.py, an/sites.py) the free falls of 120 u or more are clustered into drop sites;
// <bot_pdrop_dir>/<map>.pdrop (outside git, coordinates only) lists them:
//   tx ty tz lx ly lz espd eyaw bound n [jump [miss [aim]]]
// take-off (the last row on the edge), landing, people's speed (u/s) and heading (deg) over the edge, the damage bound (hp: the
// most people's landings there cost, 90th percentile), uses and the share of people who jumped off.
// miss: the drop people take in place of the ladder beside it, often onto a ledge; what a fall past its landing costs (hp). It is the
// bound of the link, and the rules on narrow landings and on the gain over the plain route do not apply. A ledge without a node:
// the link leads to the node on the floor below (pd_below), two drops in a row.
// aim: 1 = people cross the edge anywhere near the take-off and all make for the landing (a narrow ledge): the run does the same.
//   x ax ay az bx by bz: the nav link a -> b is shut while falls cost health.
//  1 = links. For each line: the from node is a non-ladder node level with the take-off (32 u), within 128 u of it and not past the
//      edge along the heading; the to node is the node nearest the landing (96 u, 40 u of height). A NODE_STAND_DROP link from -> to
//      unless the nav already has one; only drops that shorten the plain route by bot_pdrop_gain (default 1.3) times or more, or whose
//      plain route goes through a ladder, are kept (others add nothing). In the route search the link costs its length plus
//      bot_pdrop_hp u per hp of the bound, and a bot whose health is not above bound + bot_pdrop_margin cannot take it.
//      A landing must have floor (or water) under a bot 32 u short of it, 32 and 64 u past it along the heading and 24 u to each side
//      (screen gqb1: wizs bots overshot people's narrow ledges and fell a level more), all along the span from a slow walk-off to a
//      jump at run speed, and no fall of 260 u or more within 80 u of it (gqb4: rok's 416 ledge and cliff2's cliff ledges, where
//      bots overshot or fought and fell to their death). The take-off node must be level with the take-off (20 u).
//  2 = executor. A bot on the ground with a drop link as its current -> next link, within 192 u of the take-off, runs onto the
//      take-off and off the edge along people's heading at people's speed (the move is turned into the view the bot keeps; the
//      view is not turned), jumping off where people jumped or where a walk-off at run speed lands short; in the air it steers
//      at the landing. A bot without the health, or whose move the guard refused for 1.5 s (STUCK at tokyo's edges in gqb1), or that
//      the executor drove 3 s without going over, gives the link up (10 s / 30 s / 30 s) and re-plans. A bot whose health fell below the bound on the way re-plans.
//  4 = guard. The fall guard lets the executor's move stand when its prediction lands within 96 u (40 u of height) of the landing:
//      "pdrop-ok"; in the air on the drop it leaves the bot alone. The guard's generic drop-link pass and the fight ledge guard's
//      exemption for drop links do not apply to these links. A landing that ends a drop the executor started (left the edge within
//      64 u of the take-off and 1.5 s of the executor's last frame there) within 128 u / 64 u of the landing logs BOTPDROP, not
//      BOTFALL; every other fall still logs BOTFALL.
//  8 = PDROP lines: per link at load, a BOTPDROP line per landing, and every 2 minutes counters (executor starts, landings at the landing, off the landing,
//      damage taken).
// 16 = drill: the link costs its plain length (the drill bot takes it whatever the bound).
// 64 = hold fire in the air on a drop the executor started (screens gqb1/gqb4: in-sight M4 hits per shot -0.0027 with drops, shots
//      fired while falling).
// bot_pdrop_b (test only, default -1 = bot_pdrop): team 2's bits, for head-to-head lines (the links load if either team has bit 1).
// 32 = ladders people drop beside: a ladder (its connected ladder nodes) whose top is within 256 u of a drop link's take-off and level
//      with it (64 u) costs bot_pdrop_ladk u more per u it descends, so the route takes the drop where there is one. People seldom
//      climb down such a ladder, and bots' descents fail at some of them: tokyo 1794->1793 (the rung node is 36 u off the strip
//      of rungs a hull can hold, bot_laddercatch steers the falling bot back to the node and gives up past 250 u/s: every descent
//      in a drill is a 242 u free fall and a late catch, 10 hp, and one drifting off the strip falls the whole 448 u).
// Counts only.
#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

#define PD_MAX		512
#define PD_EDGE_R	192.f	// the executor takes over this close to the take-off
#define PD_LAND_XY	96.f
#define PD_LAND_Z	40.f
#define PD_BELOW_XY	192.f	// the floor point below a ledge: this near it, and no deeper than a fall that takes no health
#define PD_BELOW_Z	176.f
#define PD_ARM_S	1.5f

static cvar_t *bot_pdrop, *bot_pdrop_dir, *bot_pdrop_gain, *bot_pdrop_hp, *bot_pdrop_margin, *bot_pdrop_max, *bot_pdrop_out, *bot_pdrop_ladk, *bot_pdrop_b, *bot_pdrop_mteam;
static byte pd_ladmark[MAX_PNODES];
static int pd_nladmark;
static int pd_n;
static int pd_from[PD_MAX], pd_to[PD_MAX];
static vec3_t pd_take[PD_MAX], pd_land[PD_MAX];
static float pd_spd[PD_MAX], pd_yaw[PD_MAX], pd_bound[PD_MAX];
static qboolean pd_jump[PD_MAX];
static byte pd_has[MAX_PNODES];
static char pd_map[MAX_QPATH];
// per bot: the link the executor last drove and when it was on the take-off; in-drop state
static int pd_arm_k[MAX_EDICTS], pd_arm_f[MAX_EDICTS], pd_air_k[MAX_EDICTS], pd_gnd_f[MAX_EDICTS];
SEAT_STATE(pd_arm_k, 0)
SEAT_STATE(pd_arm_f, 0)
SEAT_STATE(pd_air_k, 0)
SEAT_STATE(pd_gnd_f, 0)
static byte pd_ledge[PD_MAX];		// the list gave the cost of a miss
static byte pd_aim[PD_MAX];		// the run aims at the landing from wherever it starts
#define PD_SHUT_MAX 16
static int pd_shut_n, pd_shut[PD_SHUT_MAX][2];
static vec3_t pd_gnd_o[MAX_EDICTS];	// where the bot first touched the floor after a drop
SEAT_STATE(pd_gnd_o, 0)
// per bot: links it gave up (the guard kept refusing the move, or the health ran short at the edge), until when
#define PD_AVOID_N 4
static int pd_av_k[MAX_EDICTS][PD_AVOID_N], pd_av_until[MAX_EDICTS][PD_AVOID_N], pd_refuse[MAX_EDICTS], pd_arm_t0[MAX_EDICTS];
SEAT_STATE(pd_av_k, 0)
SEAT_STATE(pd_av_until, 0)
SEAT_STATE(pd_refuse, 0)
SEAT_STATE(pd_arm_t0, 0)
static unsigned long c_avoid, c_narrow;
static unsigned long c_starts[PD_MAX], c_made[PD_MAX], c_off[PD_MAX], c_dmg[PD_MAX], c_replan, c_guard_ok, c_guard_no;

static void pd_cvars(void)
{
	if (bot_pdrop)
		return;
	bot_pdrop = gi.cvar("bot_pdrop", "0", 0);
	bot_pdrop_dir = gi.cvar("bot_pdrop_dir", "", 0);
	bot_pdrop_gain = gi.cvar("bot_pdrop_gain", "1.3", 0);
	bot_pdrop_hp = gi.cvar("bot_pdrop_hp", "8", 0);
	bot_pdrop_margin = gi.cvar("bot_pdrop_margin", "25", 0);
	bot_pdrop_max = gi.cvar("bot_pdrop_max", "512", 0);
	bot_pdrop_out = gi.cvar("bot_pdrop_out", "", 0);
	bot_pdrop_ladk = gi.cvar("bot_pdrop_ladk", "4", 0);
	bot_pdrop_b = gi.cvar("bot_pdrop_b", "-1", 0);
	bot_pdrop_mteam = gi.cvar("bot_pdrop_mteam", "0", 0);
}

// every team's bits (loading, logs, drill)
int BOTLIB_PDropBits(void)
{
	pd_cvars();
	return (int)bot_pdrop->value | (bot_pdrop_b->value > 0 ? (int)bot_pdrop_b->value : 0);
}

// bot_pdrop_b (test only, default -1 = bot_pdrop): team 2's bot_pdrop, for head-to-head matches of two lines
static int pd_bits(const edict_t *e)
{
	pd_cvars();
	if (bot_pdrop_b->value >= 0 && e && e->client && e->client->resp.team == TEAM2)
		return (int)bot_pdrop_b->value;
	return (int)bot_pdrop->value;
}


static qboolean pd_live(void)
{
	return pd_n > 0 && !strcmp(pd_map, level.mapname);
}

// The node a drop from T to L leads to (the drill), or INVALID
int BOTLIB_PDropTo(const vec3_t T, const vec3_t L)
{
	for (int k = 0; k < pd_n && pd_live(); k++)
		if (VectorDistance((float *)T, pd_take[k]) < 2.f && VectorDistance((float *)L, pd_land[k]) < 2.f)
			return pd_to[k];
	return INVALID;
}

// The link index of from -> to, or -1
int BOTLIB_PDropLink(int from, int to)
{
	if (from < 0 || from >= numnodes || to < 0 || !pd_has[from] || !pd_live())
		return -1;
	for (int k = 0; k < pd_n; k++)
		if (pd_from[k] == from && pd_to[k] == to)
			return k;
	return -1;
}

// Damage bound of a drop link, 0 for any other link
float BOTLIB_PDropBound(int from, int to)
{
	const int k = BOTLIB_PDropLink(from, to);
	return k < 0 ? 0.f : pd_bound[k];
}

// bot_pdrop_mteam (test only, default 0 = both): only this team takes the drops with a miss cost
static qboolean pd_ledge_off(const edict_t *e)
{
	return bot_pdrop_mteam->value > 0 && e && e->client && e->client->resp.team != (int)bot_pdrop_mteam->value;
}

static qboolean pd_avoided(const edict_t *e, int k)
{
	const int ei = (int)(e - g_edicts);
	for (int i = 0; i < PD_AVOID_N; i++)
		if (pd_av_k[ei][i] == k && pd_av_until[ei][i] > level.framenum)
			return true;
	return false;
}

static void pd_avoid(const edict_t *e, int k, float secs)
{
	const int ei = (int)(e - g_edicts);
	int slot = 0;
	for (int i = 1; i < PD_AVOID_N; i++)
		if (pd_av_until[ei][i] < pd_av_until[ei][slot])
			slot = i;
	pd_av_k[ei][slot] = k;
	pd_av_until[ei][slot] = level.framenum + (int)(secs * HZ);
	c_avoid++;
}

// bit 32: extra route cost of a link down a ladder people drop beside (0 for any other link)
float BOTLIB_PDropLadderExtra(const edict_t *ent, int from, int to)
{
	if (!pd_nladmark || from < 0 || to < 0 || from >= numnodes || to >= numnodes || !pd_ladmark[to] || !pd_live() || !((ent ? pd_bits(ent) : BOTLIB_PDropBits()) & 32))
		return 0.f;
	if (pd_ladmark[to] == 2 && pd_ledge_off(ent))
		return 0.f;
	const float dz = nodes[from].origin[2] - nodes[to].origin[2];
	return dz > 8.f ? bot_pdrop_ladk->value * dz : 0.f;
}

// Route search price of a link (Dijkstra): -1 = not a drop link, -2 = this bot may not take it, else the cost
static const char *pd_no;
const char *BOTLIB_PDropNo(void)	// why the last BOTLIB_PDropCost refused
{
	return pd_no;
}

// A link the list shuts (x lines): never the way while a fall costs health
qboolean BOTLIB_PDropShut(const edict_t *ent, int from, int to)
{
	for (int i = 0; i < pd_shut_n; i++)
		if (pd_shut[i][0] == from && pd_shut[i][1] == to)
			return pd_live() && !pd_ledge_off(ent);
	return false;
}

float BOTLIB_PDropCost(const edict_t *ent, int from, int to)
{
	const int k = BOTLIB_PDropLink(from, to);
	if (k < 0)
		return -1.f;
	const float len = VectorDistance(nodes[from].origin, nodes[to].origin);
	pd_no = "not-his-team";
	if (ent && ent->client && !(pd_bits(ent) & 1))
		return -2.f;	// bot_pdrop_b: a team without people's drops
	pd_no = "just-tried";
	if (ent && ent->client && pd_avoided(ent, k))
		return -2.f;
	pd_no = "ledge-off";
	if (pd_ledge[k] && pd_ledge_off(ent))
		return -2.f;
	if (BOTLIB_PDropBits() & 16)
		return len;
	pd_no = "health";
	if (ent && ent->client && ent->health <= pd_bound[k] + bot_pdrop_margin->value)
		return -2.f;
	return len + bot_pdrop_hp->value * pd_bound[k];
}

// Plain route length without one link (from -> to skipped), or -1
static float *pl_w;
static int *pl_heap;
static float *pl_key;
static int pl_hn, pl_cap;
static void pl_push(float k, int n)
{
	int i = pl_hn++;
	while (i > 0)
	{
		int p = (i - 1) / 2;
		if (pl_key[p] <= k)
			break;
		pl_key[i] = pl_key[p];
		pl_heap[i] = pl_heap[p];
		i = p;
	}
	pl_key[i] = k;
	pl_heap[i] = n;
}
static int pl_pop(float *k)
{
	int n = pl_heap[0];
	*k = pl_key[0];
	float lk = pl_key[--pl_hn];
	int ln = pl_heap[pl_hn], i = 0;
	for (;;)
	{
		int c = 2 * i + 1;
		if (c >= pl_hn)
			break;
		if (c + 1 < pl_hn && pl_key[c + 1] < pl_key[c])
			c++;
		if (pl_key[c] >= lk)
			break;
		pl_key[i] = pl_key[c];
		pl_heap[i] = pl_heap[c];
		i = c;
	}
	pl_key[i] = lk;
	pl_heap[i] = ln;
	return n;
}
static float pd_plain(int from, int to, qboolean *via_ladder)
{
	// kept from map to map, as its size is: TAG_LEVEL memory is gone after a map change
	if (pl_cap < numnodes)
	{
		gi.TagFree(pl_w);
		gi.TagFree(pl_heap);
		gi.TagFree(pl_key);
		pl_cap = numnodes;
		pl_w = gi.TagMalloc(sizeof(float) * pl_cap, TAG_GAME);
		pl_heap = gi.TagMalloc(sizeof(int) * pl_cap * 8, TAG_GAME);
		pl_key = gi.TagMalloc(sizeof(float) * pl_cap * 8, TAG_GAME);
	}
	static int *prev;
	static int prev_cap;
	if (prev_cap < numnodes)
	{
		gi.TagFree(prev);
		prev_cap = numnodes;
		prev = gi.TagMalloc(sizeof(int) * prev_cap, TAG_GAME);
	}
	for (int i = 0; i < numnodes; i++)
	{
		pl_w[i] = 1e30f;
		prev[i] = -1;
	}
	pl_hn = 0;
	pl_w[from] = 0.f;
	pl_push(0.f, from);
	*via_ladder = false;
	while (pl_hn > 0)
	{
		float k;
		const int n = pl_pop(&k);
		if (k > pl_w[n])
			continue;
		if (n == to)
		{
			for (int a = to; a >= 0 && a != from; a = prev[a])
				if (nodes[a].type == NODE_LADDER)
					*via_ladder = true;
			return k;
		}
		for (int i = 0; i < nodes[n].num_links; i++)
		{
			const int t = nodes[n].links[i].targetNode;
			const int lt = nodes[n].links[i].targetNodeType;
			if (t == INVALID || t < 0 || t >= numnodes || lt == NODE_POI_LOOKAT || !nodes[t].inuse || (n == from && t == to))
				continue;
			const float w = k + VectorDistance(nodes[n].origin, nodes[t].origin) + 1.f;
			if (w < pl_w[t] && pl_hn < pl_cap * 8)
			{
				pl_w[t] = w;
				prev[t] = n;
				pl_push(w, t);
			}
		}
	}
	return -1.f;
}

static qboolean pd_ladderish(int n)
{
	return nodes[n].type == NODE_LADDER || nodes[n].type == NODE_WATER || nodes[n].type == NODE_POI_LOOKAT || !nodes[n].inuse;
}

// The node on the floor below a ledge: the nearest one a bot gets to by stepping off the ledge towards it without a hurting fall
static int pd_below(const vec3_t L)
{
	static const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	int best = INVALID;
	float bd = PD_BELOW_XY;
	for (int i = 0; i < numnodes; i++)
	{
		const float h = L[2] - nodes[i].origin[2], d = VectorDistanceXY(nodes[i].origin, (float *)L);
		if (pd_ladderish(i) || h <= PD_LAND_Z || h > PD_BELOW_Z || d >= bd)
			continue;
		vec3_t over = { nodes[i].origin[0], nodes[i].origin[1], L[2] };
		if (gi.trace((float *)L, (float *)mins, (float *)maxs, over, NULL, MASK_PLAYERSOLID).fraction < 1.f ||
			gi.trace(over, (float *)mins, (float *)maxs, nodes[i].origin, NULL, MASK_PLAYERSOLID).fraction < 0.9f)
			continue;
		bd = d;
		best = i;
	}
	return best;
}

// After the nav and its other added links (botlib_nodes.c, next to the countdown drops)
void BOTLIB_PDropLinks(void)
{
	pd_cvars();
	pd_n = 0;
	pd_shut_n = 0;
	pd_nladmark = 0;
	memset(pd_has, 0, sizeof(pd_has));
	memset(pd_ladmark, 0, sizeof(pd_ladmark));
	Q_strlcpy(pd_map, level.mapname, sizeof(pd_map));
	memset(c_starts, 0, sizeof(c_starts));
	memset(c_made, 0, sizeof(c_made));
	memset(c_off, 0, sizeof(c_off));
	memset(c_dmg, 0, sizeof(c_dmg));
	c_replan = c_guard_ok = c_guard_no = 0;
	for (int i = 0; i < MAX_EDICTS; i++)
	{
		pd_arm_k[i] = pd_air_k[i] = -1;
		pd_gnd_f[i] = 0;
		pd_refuse[i] = 0;
		for (int j = 0; j < PD_AVOID_N; j++)
			pd_av_k[i][j] = -1, pd_av_until[i][j] = 0;
	}
	c_avoid = c_narrow = 0;
	if (!(BOTLIB_PDropBits() & 1) || !bot_pdrop_dir->string[0] || numnodes <= 0)
		return;
	char path[MAX_OSPATH + MAX_QPATH + 8], line[256];
	Q_snprintf(path, sizeof(path), "%s/%s.pdrop", bot_pdrop_dir->string, level.mapname);
	FILE *f = fopen(path, "r");
	if (!f)
	{
		Com_Printf("%s %s: no %s\n", __func__, level.mapname, path);
		return;
	}
	const qboolean log = (BOTLIB_PDropBits() & 8) != 0;
	int lines = 0, nofrom = 0, noto = 0, there = 0, nogain = 0, full = 0, capped = 0;
	// pass 1: every line against the nav as loaded (node pair, plain route without the drop)
	typedef struct { vec3_t T, L; float spd, yaw, bound, cnt, plain, direct, jshare, miss, aim; int from, to; qboolean have, lad; } pd_cand_t;
	static pd_cand_t cand[2048];
	int nc = 0;
	while (fgets(line, sizeof(line), f) && nc < 2048)
	{
		pd_cand_t *c = &cand[nc];
		memset(c, 0, sizeof(*c));
		c->miss = -1.f;
		if (line[0] == 'x')
		{
			vec3_t e[2];
			int n[2] = { INVALID, INVALID };
			if (sscanf(line + 1, "%f %f %f %f %f %f", &e[0][0], &e[0][1], &e[0][2], &e[1][0], &e[1][1], &e[1][2]) == 6)
				for (int i = 0; i < numnodes; i++)
					for (int j = 0; j < 2; j++)
						if (n[j] == INVALID && VectorDistance(nodes[i].origin, e[j]) < 4.f)
							n[j] = i;
			if (n[0] == INVALID || n[1] == INVALID || pd_shut_n >= PD_SHUT_MAX)
				Com_Printf("PDROP %s: shut line not used: %s", level.mapname, line);
			else
			{
				pd_shut[pd_shut_n][0] = n[0];
				pd_shut[pd_shut_n++][1] = n[1];
			}
			continue;
		}
		if (line[0] == '#' || sscanf(line, "%f %f %f %f %f %f %f %f %f %f %f %f %f", &c->T[0], &c->T[1], &c->T[2], &c->L[0], &c->L[1], &c->L[2], &c->spd, &c->yaw, &c->bound, &c->cnt, &c->jshare, &c->miss, &c->aim) < 9)
			continue;
		lines++;
		const float hy = DEG2RAD(c->yaw);
		const vec3_t hd = { cosf(hy), sinf(hy), 0 };
		int from = INVALID, to = INVALID;
		float bf = 1e30f, bt = 1e30f;
		for (int i = 0; i < numnodes; i++)
		{
			if (pd_ladderish(i))
				continue;
			const float dxy = VectorDistanceXY(nodes[i].origin, c->T), dz = fabsf(nodes[i].origin[2] - c->T[2]);
			// level with the take-off, not past the edge along the heading
			const float along = (nodes[i].origin[0] - c->T[0]) * hd[0] + (nodes[i].origin[1] - c->T[1]) * hd[1];
			if (dxy <= 128.f && dz <= 20.f && along <= 16.f && dxy + 2.f * dz < bf)	// level: a 31 u step to the take-off held tokyo bots STUCK
			{
				bf = dxy + 2.f * dz;
				from = i;
			}
			const float lxy = VectorDistanceXY(nodes[i].origin, c->L), lz = fabsf(nodes[i].origin[2] - c->L[2]);
			if (lxy <= PD_LAND_XY && lz <= PD_LAND_Z && lxy + 2.f * lz < bt)
			{
				bt = lxy + 2.f * lz;
				to = i;
			}
		}
		if (c->miss >= 0.f)
		{
			c->bound = c->miss;
			if (to == INVALID)
				to = pd_below(c->L);
		}
		if (from == INVALID || to == INVALID || from == to || nodes[from].origin[2] - nodes[to].origin[2] < 64.f)
		{
			if (from == INVALID) nofrom++;
			else noto++;
			if (log)
				Com_Printf("PDROP skip (%.0f %.0f %.0f)->(%.0f %.0f %.0f) x%.0f: %s (from %d to %d)\n", c->T[0], c->T[1], c->T[2], c->L[0], c->L[1], c->L[2], c->cnt,
					from == INVALID ? "no take-off node" : "no landing node", from, to);
			continue;
		}
		qboolean dup = false;
		for (int k = 0; k < nc; k++)
			if (cand[k].from == from && cand[k].to == to)
				dup = true;
		if (dup)
		{
			there++;
			continue;
		}
		c->from = from;
		c->to = to;
		for (int l = 0; l < nodes[from].num_links; l++)
			if (nodes[from].links[l].targetNode == to)
			{
				const int lt = nodes[from].links[l].targetNodeType;
				c->have = true;
				if (lt != NODE_STAND_DROP && lt != NODE_CROUCH_DROP && lt != NODE_UNSAFE_DROP && lt != NODE_MOVE)
					dup = true;
			}
		if (dup)
		{
			there++;
			continue;
		}
		// the landing must hold a bot that comes off the edge faster or slower than people, or a little to the side: floor (or water)
		// within 48 u under the feet 32 u short of the landing, at it, 32 and 64 u past it along the heading, and 24 u to each side
		if (c->miss < 0.f)
		{
			static const float off[][2] = { { -32, 0 }, { 0, 0 }, { 32, 0 }, { 64, 0 }, { 0, -24 }, { 0, 24 } };
			int holes = 0;
			for (int o = 0; o < (int)(sizeof(off) / sizeof(off[0])); o++)
			{
				vec3_t a = { c->L[0] + off[o][0] * hd[0] - off[o][1] * hd[1], c->L[1] + off[o][0] * hd[1] + off[o][1] * hd[0], c->L[2] };
				vec3_t z = { a[0], a[1], c->L[2] - 24.f - 48.f };
				trace_t tr = gi.trace(a, NULL, NULL, z, NULL, MASK_PLAYERSOLID | MASK_WATER);
				if (tr.startsolid || tr.allsolid)
					continue;	// a wall: nothing to overshoot into
				if (tr.fraction >= 1.f)
					holes++;
			}
			// D: the whole span a bot can land on, from a walk-off at 0.8 x people's speed to a jump (or walk-off) at 1.15 x run speed
			const float g = sv_gravity->value > 0.f ? sv_gravity->value : 800.f, fall = c->T[2] - c->L[2] > 0.f ? c->T[2] - c->L[2] : 0.f;
			const float tw = sqrtf(2.f * fall / g), tj = (270.f + sqrtf(270.f * 270.f + 2.f * g * fall)) / g;
			const float near = 0.8f * (c->spd > 120.f ? c->spd : 120.f) * tw, far = 1.15f * 300.f * (tj > tw ? tj : tw);
			for (float s = near; s <= far && !holes; s += 24.f)
			{
				vec3_t a = { c->T[0] + s * hd[0], c->T[1] + s * hd[1], c->L[2] }, z = { a[0], a[1], c->L[2] - 72.f };
				trace_t tr = gi.trace(a, NULL, NULL, z, NULL, MASK_PLAYERSOLID | MASK_WATER);
				if (!tr.startsolid && !tr.allsolid && tr.fraction >= 1.f)
					holes++;
			}
			// C: no lethal fall beside the landing (rok's 416 ledge, cliff2's cliff ledges: bots fighting there fell 400 u more)
			for (int o = 0; o < 8 && !holes; o++)
			{
				const float y = o * (float)M_PI / 4.f;
				vec3_t a = { c->L[0] + 80.f * cosf(y), c->L[1] + 80.f * sinf(y), c->L[2] }, z = { a[0], a[1], c->L[2] - 24.f - 260.f };
				trace_t tr = gi.trace(a, NULL, NULL, z, NULL, MASK_PLAYERSOLID | MASK_WATER);
				if (!tr.startsolid && !tr.allsolid && tr.fraction >= 1.f)
					holes++;
			}
			if (holes)
			{
				c_narrow++;
				if (log)
					Com_Printf("PDROP skip %d->%d (%.0f %.0f %.0f)->(%.0f %.0f %.0f) x%.0f: narrow landing (%d holes)\n", from, to, c->T[0], c->T[1], c->T[2],
						c->L[0], c->L[1], c->L[2], c->cnt, holes);
				continue;
			}
		}
		c->direct = VectorDistance(nodes[from].origin, nodes[to].origin);
		c->plain = pd_plain(from, to, &c->lad);
		if (c->miss < 0.f && !c->lad && c->plain > 0.f && c->plain < bot_pdrop_gain->value * c->direct)
		{
			nogain++;
			if (log)
				Com_Printf("PDROP skip %d->%d (%.0f %.0f %.0f)->(%.0f %.0f %.0f) x%.0f: plain route %.0f u against %.0f u\n", from, to, c->T[0], c->T[1], c->T[2],
					c->L[0], c->L[1], c->L[2], c->cnt, c->plain, c->direct);
			continue;
		}
		nc++;
	}
	fclose(f);
	// pass 2: drops in place of a ladder first, then the most used; at most bot_pdrop_max links
	for (int i = 1; i < nc; i++)
	{
		pd_cand_t t = cand[i];
		int j = i;
		while (j > 0 && ((t.lad && !cand[j - 1].lad) || (t.lad == cand[j - 1].lad && t.cnt > cand[j - 1].cnt)))
		{
			cand[j] = cand[j - 1];
			j--;
		}
		cand[j] = t;
	}
	const int maxl = (int)bot_pdrop_max->value < PD_MAX ? (int)bot_pdrop_max->value : PD_MAX;
	FILE *out = bot_pdrop_out->string[0] ? fopen(bot_pdrop_out->string, "w") : NULL;
	for (int i = 0; i < nc; i++)
	{
		pd_cand_t *c = &cand[i];
		if (pd_n >= maxl)
		{
			capped++;
			continue;
		}
		if (!c->have && !BOTLIB_AddNodeLink(c->from, c->to, NODE_STAND_DROP, true))
		{
			full++;
			continue;
		}
		const int k = pd_n++;
		pd_from[k] = c->from;
		pd_to[k] = c->to;
		VectorCopy(c->T, pd_take[k]);
		VectorCopy(c->L, pd_land[k]);
		pd_spd[k] = c->spd < 120.f ? 120.f : c->spd > 300.f ? 300.f : c->spd;
		pd_yaw[k] = c->yaw;
		pd_bound[k] = c->bound;
		pd_ledge[k] = c->miss >= 0.f;
		pd_aim[k] = c->aim > 0.f;
		// a jump off the edge where people jumped, or where a walk-off at run speed falls short of the landing
		const float g = sv_gravity->value > 0.f ? sv_gravity->value : 800.f, fall = c->T[2] - c->L[2];
		const float reach = 300.f * sqrtf(2.f * (fall > 0.f ? fall : 0.f) / g);
		pd_jump[k] = c->jshare >= 0.5f || VectorDistanceXY(c->T, c->L) > reach + 48.f;
		pd_has[c->from] = 1;
		if (log)
			Com_Printf("PDROP link %d %d->%d (%.0f %.0f %.0f)->(%.0f %.0f %.0f) h %.0f speed %.0f yaw %.0f bound %.0f x%.0f plain %.0f%s direct %.0f%s%s\n", k, c->from, c->to,
				c->T[0], c->T[1], c->T[2], c->L[0], c->L[1], c->L[2], c->T[2] - c->L[2], pd_spd[k], c->yaw, c->bound, c->cnt, c->plain, c->lad ? " (ladder)" : "",
				c->direct, c->have ? " (nav link)" : "", pd_jump[k] ? " jump" : "");
		// bot_pdrop_out: the links as bot_drill lines (id kind take-off landing speed run-up)
		if (out)
			fprintf(out, "k%d drop %.1f %.1f %.1f %.1f %.1f %.1f %.0f 128\n", k, c->T[0], c->T[1], c->T[2], c->L[0], c->L[1], c->L[2], pd_spd[k]);
	}
	if (out)
		fclose(out);
	// bit 32: ladders with a drop beside their top (connected ladder nodes, flood over links both ways)
	if ((BOTLIB_PDropBits() & 32) && pd_n)
	{
		static int stack[MAX_PNODES], comp[MAX_PNODES];
		static byte seen[MAX_PNODES];
		memset(seen, 0, sizeof(seen));
		for (int s0 = 0; s0 < numnodes; s0++)
		{
			if (seen[s0] || nodes[s0].type != NODE_LADDER || !nodes[s0].inuse)
				continue;
			int sp = 0, nc2 = 0, top = s0;
			stack[sp++] = s0;
			seen[s0] = 1;
			while (sp > 0)
			{
				const int a = stack[--sp];
				comp[nc2++] = a;
				if (nodes[a].origin[2] > nodes[top].origin[2])
					top = a;
				for (int l = 0; l < nodes[a].num_links; l++)
				{
					const int t = nodes[a].links[l].targetNode;
					if (t >= 0 && t < numnodes && !seen[t] && nodes[t].type == NODE_LADDER && nodes[t].inuse && fabsf(nodes[t].origin[2] - nodes[a].origin[2]) <= 96.f &&
						VectorDistanceXY(nodes[t].origin, nodes[a].origin) <= 48.f)
					{
						seen[t] = 1;
						stack[sp++] = t;
					}
				}
			}
			byte near = 0;	// 1 = a drop beside its top, 2 = only drops with a miss cost
			for (int k = 0; k < pd_n && near != 1; k++)
				if (VectorDistanceXY(pd_take[k], nodes[top].origin) <= 256.f && fabsf(pd_take[k][2] - nodes[top].origin[2]) <= 64.f + 32.f)
					near = pd_ledge[k] ? 2 : 1;
			if (!near)
				continue;
			for (int i = 0; i < nc2; i++)
				pd_ladmark[comp[i]] = near;
			pd_nladmark++;
			if (log)
				Com_Printf("PDROP ladder top %d (%.0f %.0f %.0f), %d nodes: drop beside it, descents priced\n", top, nodes[top].origin[0], nodes[top].origin[1], nodes[top].origin[2], nc2);
		}
	}
	if (pd_n)
		BOTLIB_NAV_GraphChanged();
	Com_Printf("%s %s: %d drops read, %d links; no take-off node %d, no landing node %d, no gain %d, there already %d, links full %d, over bot_pdrop_max %d; "
		"narrow landing %lu; ladders priced %d\n", __func__, level.mapname, lines, pd_n, nofrom, noto, nogain, there, full, capped, c_narrow, pd_nladmark);
}

// The move toward a world heading at speed, in the view the bot keeps
static void pd_move(edict_t *self, usercmd_t *ucmd, float wyaw, float speed)
{
	const float view = SHORT2ANGLE(ucmd->angles[YAW] + self->client->ps.pmove.delta_angles[YAW]);
	const float rel = DEG2RAD(wyaw - view);
	ucmd->forwardmove = (short)(speed * cosf(rel));
	ucmd->sidemove = (short)(-speed * sinf(rel));
	if (ucmd->upmove > 0)
		ucmd->upmove = 0;
	self->bot.bi.actionflags &= ~ACTION_JUMP;
}

static void pd_replan(edict_t *self)
{
	bot_t *b = &self->bot;
	if (b->goal_node == INVALID || b->current_node == INVALID || b->goal_node >= numnodes || b->current_node >= numnodes)
		return;
	const int goal = b->goal_node;
	b->node_list_count = 0;
	if (BOTLIB_DijkstraPath(self, b->current_node, goal, false))
		b->goal_node = goal;
	c_replan++;
}

// In BOTLIB_StrafeJumpCmd, before the fall guard (bit 2)
void BOTLIB_PDropCmd(edict_t *self, usercmd_t *ucmd)
{
	if (!(pd_bits(self) & 2) || !pd_live() || !self->client || !IS_ALIVE(self))
		return;
	const int ei = (int)(self - g_edicts);
	bot_t *b = &self->bot;
	if (!self->groundentity)
	{
		// in the air on a drop the executor started: steer at the landing
		const int k = pd_air_k[ei];
		if (k >= 0 && self->waterlevel == 0)
		{
			const float yaw = RAD2DEG(atan2f(pd_land[k][1] - self->s.origin[1], pd_land[k][0] - self->s.origin[0]));
			if (VectorDistanceXY(self->s.origin, pd_land[k]) > 24.f)
				pd_move(self, ucmd, yaw, 300.f);
			else
				ucmd->forwardmove = ucmd->sidemove = 0;
		}
		return;
	}
	if (pd_air_k[ei] >= 0)
		return;	// landed this frame; BOTLIB_PDropFrame / NoteFall close the drop
	if (b->current_node == INVALID || b->next_node == INVALID || b->current_node >= numnodes || b->next_node >= numnodes)
		return;
	const int k = BOTLIB_PDropLink(b->current_node, b->next_node);
	if (k < 0)
		return;
	const float d = VectorDistanceXY(self->s.origin, pd_take[k]);
	if (d > PD_EDGE_R || fabsf(self->s.origin[2] - pd_take[k][2]) > 24.f)
		return;
	if (!(BOTLIB_PDropBits() & 16) && self->health <= pd_bound[k] + bot_pdrop_margin->value)
	{
		DLOG(BOTLIB_DLogJump(self, "nodrop", "health", "cost", pd_bound[k], pd_land[k]); BOTLIB_DLogGoalEnd(self, "nodrop"));
		pd_avoid(self, k, 10.f);
		pd_replan(self);
		return;
	}
	// the guard kept refusing the move off this edge: give the link up for a while (a bot standing at the edge was STUCK)
	if (pd_refuse[ei] >= (int)(1.5f * HZ))
	{
		DLOG(BOTLIB_DLogJump(self, "nodrop", "fall-guard", "cost", pd_bound[k], pd_land[k]); BOTLIB_DLogGoalEnd(self, "nodrop"));
		pd_refuse[ei] = 0;
		pd_avoid(self, k, 30.f);
		pd_replan(self);
		return;
	}
	// onto the take-off from behind it along the heading, then over the edge along the heading
	const float hy = DEG2RAD(pd_yaw[k]);
	const float bx = self->s.origin[0] - pd_take[k][0], by = self->s.origin[1] - pd_take[k][1];
	const float along = bx * cosf(hy) + by * sinf(hy), side = -bx * sinf(hy) + by * cosf(hy);
	float wyaw = pd_yaw[k];
	if (pd_aim[k])
		wyaw = RAD2DEG(atan2f(pd_land[k][1] - self->s.origin[1], pd_land[k][0] - self->s.origin[0]));
	else if (fabsf(side) > 12.f || along < -96.f)
	{
		// aim at a point on the heading line short of the take-off
		const float back = along < -48.f ? 0.f : -32.f;
		vec3_t a = { pd_take[k][0] + back * cosf(hy), pd_take[k][1] + back * sinf(hy), 0 };
		if (fabsf(side) > 12.f && along > -48.f)
		{
			a[0] = pd_take[k][0] - 48.f * cosf(hy);
			a[1] = pd_take[k][1] - 48.f * sinf(hy);
		}
		wyaw = RAD2DEG(atan2f(a[1] - self->s.origin[1], a[0] - self->s.origin[0]));
	}
	// driven 3 s at this edge without going over (a step or a wall short of the take-off): give the link up
	if (pd_arm_k[ei] == k && level.framenum - pd_arm_f[ei] <= HZ && level.framenum - pd_arm_t0[ei] > 3 * HZ)
	{
		DLOG(BOTLIB_DLogJump(self, "nodrop", "no-way-over", "cost", pd_bound[k], pd_land[k]); BOTLIB_DLogGoalEnd(self, "nodrop"));
		pd_arm_k[ei] = -1;
		pd_avoid(self, k, 30.f);
		pd_replan(self);
		return;
	}
	pd_move(self, ucmd, wyaw, pd_spd[k]);
	// jump links: jump on the last 24 u before the take-off, on the heading line
	if (pd_jump[k] && along > -24.f && fabsf(side) <= 12.f)
		ucmd->upmove = SPEED_RUN;
	if (pd_arm_k[ei] != k || level.framenum - pd_arm_f[ei] > HZ)
	{
		c_starts[k]++;
		pd_arm_t0[ei] = level.framenum;
	}
	pd_arm_k[ei] = k;
	pd_arm_f[ei] = level.framenum;
}

// bit 64, the last word before ClientThink: no shot while in the air on a drop the executor started
void BOTLIB_PDropFire(edict_t *self, usercmd_t *ucmd)
{
	if (!(pd_bits(self) & 64) || !pd_live() || self->groundentity)
		return;
	const int ei = (int)(self - g_edicts);
	if (pd_air_k[ei] >= 0)
		ucmd->buttons &= ~BUTTON_ATTACK;
}

// The path's next link but one is a drop that aims at its landing: the run up to its take-off node is no fall yet
qboolean BOTLIB_PDropAimAhead(const edict_t *self)
{
	const bot_t *b = &self->bot;
	if (!pd_live() || pd_ledge_off(self))
		return false;
	for (int i = 0; i + 1 < b->node_list_count && i + 1 < MAX_NODELIST; i++)
		if (b->node_list[i] == b->next_node)
		{
			const int k = BOTLIB_PDropLink(b->next_node, b->node_list[i + 1]);
			return k >= 0 && pd_aim[k];
		}
	return false;
}

// Fall guard (bit 4): the move of a drop link lands at its landing. ground: on the floor (else in the air on a started drop)
qboolean BOTLIB_PDropGuardOk(edict_t *self, const vec3_t land, qboolean ground)
{
	if (!(pd_bits(self) & 4) || !pd_live())
		return false;
	const int ei = (int)(self - g_edicts);
	bot_t *b = &self->bot;
	if (!ground)
		return pd_air_k[ei] >= 0;
	if (b->current_node == INVALID || b->next_node == INVALID || b->current_node >= numnodes || b->next_node >= numnodes)
		return false;
	const int k = BOTLIB_PDropLink(b->current_node, b->next_node);
	if (k < 0 || pd_arm_k[ei] != k || pd_arm_f[ei] != level.framenum)
		return false;
	if (VectorDistanceXY((float *)land, pd_land[k]) <= PD_LAND_XY && fabsf(land[2] - pd_land[k][2]) <= PD_LAND_Z)
	{
		c_guard_ok++;
		pd_refuse[ei] = 0;
		return true;
	}
	c_guard_no++;
	if (land[2] < pd_take[k][2] - 40.f)
		pd_refuse[ei]++;
	return false;
}

// After ClientThink (from the fall tracker): the frame the bot leaves the take-off on a drop the executor drove
void BOTLIB_PDropLeft(edict_t *self)
{
	if (!pd_live())
		return;
	const int ei = (int)(self - g_edicts);
	const int k = pd_arm_k[ei];
	if (k >= 0 && !self->groundentity && pd_air_k[ei] < 0 && level.framenum - pd_arm_f[ei] <= (int)(PD_ARM_S * HZ) &&
		VectorDistanceXY(self->s.origin, pd_take[k]) <= 64.f)
		pd_air_k[ei] = k;
}

// BOTLIB_NoteFall: true = the landing ends an intended drop (logged BOTPDROP here; the caller skips BOTFALL)
qboolean BOTLIB_PDropLanded(edict_t *self, int damage)
{
	if (!pd_live())
		return false;
	const int ei = (int)(self - g_edicts);
	const int k = pd_air_k[ei];
	if (k < 0)
		return false;
	pd_air_k[ei] = -1;
	pd_arm_k[ei] = -1;
	pd_gnd_f[ei] = 0;
	const qboolean at = VectorDistanceXY(self->s.origin, pd_land[k]) <= 128.f && fabsf(self->s.origin[2] - pd_land[k][2]) <= 64.f;
	if (!at)
	{
		c_off[k]++;
		if (BOTLIB_PDropBits() & 8)
			gi.dprintf("%s BOTPDROP %d hp link %d %d->%d at [%.0f %.0f %.0f] off bound %.0f\n", self->client->pers.netname, damage, k, pd_from[k], pd_to[k],
				self->s.origin[0], self->s.origin[1], self->s.origin[2], pd_bound[k]);
		return false;
	}
	c_made[k]++;
	c_dmg[k] += damage;
	if (bot_debug->value || (BOTLIB_PDropBits() & 8))
		gi.dprintf("%s BOTPDROP %d hp link %d %d->%d at [%.0f %.0f %.0f] bound %.0f\n", self->client->pers.netname, damage, k, pd_from[k], pd_to[k],
			self->s.origin[0], self->s.origin[1], self->s.origin[2], pd_bound[k]);
	return true;
}

// A landing without damage ends the drop too (no NoteFall call then)
void BOTLIB_PDropFrame(edict_t *self)
{
	if (!pd_live())
		return;
	const int ei = (int)(self - g_edicts);
	BOTLIB_PDropLeft(self);
	// P_FallingDamage runs at the end of the server frame, and pmove zeroes the fall speed only on the move after the one that found
	// the floor, so the damage comes a frame after the first ground frame: close a landing two frames later (NoteFall closes it first)
	if ((self->groundentity || self->waterlevel > 1) && pd_air_k[ei] >= 0 && !pd_gnd_f[ei])
	{
		pd_gnd_f[ei] = level.framenum;
		VectorCopy(self->s.origin, pd_gnd_o[ei]);
	}
	// from a ledge the bot may be over the edge again by then
	else if ((self->groundentity || self->waterlevel > 1 || (pd_air_k[ei] >= 0 && pd_ledge[pd_air_k[ei]] && pd_gnd_f[ei])) && pd_air_k[ei] >= 0 &&
		level.framenum > pd_gnd_f[ei] + 1)
	{
		const int k = pd_air_k[ei];
		pd_gnd_f[ei] = 0;
		pd_air_k[ei] = -1;
		pd_arm_k[ei] = -1;
		const float *o = pd_ledge[k] ? pd_gnd_o[ei] : self->s.origin;
		const qboolean at = VectorDistanceXY((float *)o, pd_land[k]) <= 128.f && fabsf(o[2] - pd_land[k][2]) <= 64.f;
		if (at)
			c_made[k]++;
		else
			c_off[k]++;
		if (BOTLIB_PDropBits() & 8)
			gi.dprintf("%s BOTPDROP %d hp link %d %d->%d at [%.0f %.0f %.0f]%s bound %.0f\n", self->client->pers.netname, 0, k, pd_from[k], pd_to[k],
				o[0], o[1], o[2], at ? "" : " off", pd_bound[k]);
	}
	if (!IS_ALIVE(self))
	{
		pd_air_k[ei] = pd_arm_k[ei] = -1;
		pd_gnd_f[ei] = 0;
	}
	if (!(BOTLIB_PDropBits() & 8))
		return;
	static int next_print;
	if (level.framenum < next_print && next_print <= level.framenum + 120 * HZ)
		return;
	if (next_print)
	{
		unsigned long s = 0, m = 0, o = 0, d = 0;
		int used = 0;
		for (int k = 0; k < pd_n; k++)
		{
			s += c_starts[k];
			m += c_made[k];
			o += c_off[k];
			d += c_dmg[k];
			used += c_made[k] > 0;
		}
		gi.dprintf("PDROP: %s links %d used %d starts %lu landed %lu off %lu hp %lu replans %lu guard ok %lu no %lu avoided %lu\n", level.mapname, pd_n, used, s, m, o, d,
			c_replan, c_guard_ok, c_guard_no, c_avoid);
		for (int k = 0; k < pd_n; k++)
			if (c_starts[k] || c_made[k] || c_off[k])
				gi.dprintf("PDROP link %d %d->%d starts %lu landed %lu off %lu hp %lu\n", k, pd_from[k], pd_to[k], c_starts[k], c_made[k], c_off[k], c_dmg[k]);
	}
	next_print = level.framenum + 120 * HZ;
}

int BOTLIB_PDropState(const edict_t *self, vec3_t to, float *bound, qboolean *air)
{
	const int ei = (int)(self - g_edicts);
	if (!pd_live())
		return -1;
	const int k = pd_air_k[ei] >= 0 ? pd_air_k[ei] : level.framenum - pd_arm_f[ei] <= 1 ? pd_arm_k[ei] : -1;
	if (k < 0 || k >= pd_n)
		return -1;
	VectorCopy(pd_land[k], to);
	*bound = pd_bound[k];
	*air = pd_air_k[ei] >= 0;
	return k;
}
