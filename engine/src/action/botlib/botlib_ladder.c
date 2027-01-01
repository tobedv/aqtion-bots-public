// botlib_ladder.c -- bot_lad (bits, default 0 = off): ladder use at people's level (v100lad).
//
// The gate's compute path with ladders from the map's CONTENTS_LADDER brushes (v100lad an/ladwhy.py, V93 blocks
// against the gate's 40 pickups a map): bots spend about 2.2 times people's share of alive time on ladders. Climbs up come as
// often as people's (0.52 against 0.50 trips an alive minute) but take twice as long: bots climb at about 114 u/s, people at
// 178. Climbs down are the extra trips: 0.29 a minute against people's 0.03 (people drop or jump off instead).
//
//  1 = route price: every ladder link costs bot_lad_down u more per u it descends and bot_lad_up u per u it climbs, in every
//      path search, except for a bot on a ladder or with a ladder node as its current or next node (priced there it turns back
//      on the rungs: v99still). bot_lad_file (outside git, names-free) scales both per ladder:
//        <map> <x0> <y0> <z0> <x1> <y1> <z1> <kup> <kdown>   (the ladder's box; a link with a node within 48 u of it uses these)
//  2 = climb at people's rate. Every bot frame sets pm_time (botlib_ai.c, for the waterjump), and pmove skips its ladder
//      check while pm_time is set: a bot on a ladder was never on one for pmove. It rose on the 200 u/s the climb command writes
//      into its velocity and gravity took 80 of it within the 100 ms frame (smoke: 200 -> 120 u/s in every frame), so bots
//      climbed at 114 u/s on the gate's rows against people's 178. On a frame with a climb command up and rungs 48 u above the
//      hull this clears pm_time, so pmove climbs it as a person's (202 u/s). The last rungs keep the old rise: the top-out code
//      is tuned to it, and at the full rate bots overshot the lip and fell (smoke F: urban2 2185->2186, 110 hp, 3 in 9 maps).
//      Climbs down keep the old command (166 u/s, people 183): with pmove's ladder physics the 25 u/s sideways limit kept
//      bot_ladderback from steering onto the rungs from the top (smoke G: 2 falls of 50-80 hp). A climb command never lets the view pitch turn
//      it around (pmove: a forward move with the pitch 15 deg or more down climbs down whatever the upmove). bot_lad_sub > 1
//      also runs those frames as that many short pmove steps
//  4 = a BOTLAD line every 2 minutes: ladder frames by command and the speed they gave, trips up / down / turned back, and per
//      path through a ladder the plain length of the best path without ladder links against the one with them
// 32 = with 2 and bot_lad_sub > 1: LADDBG lines of the vertical speed through the sub-steps (60 frames, smoke only)
// bot_lad_b (test only, default -1 = bot_lad): team 2's bot_lad, for head-to-head matches of two lines.
// Counts only.
#include "../g_local.h"
#include "botlib.h"

#define LD_ROUTE	1
#define LD_CLIMB	2
#define LD_LOG		4
#define LD_MAXL		64

static cvar_t *bot_lad, *bot_lad_up, *bot_lad_down, *bot_lad_file, *bot_lad_sub, *bot_lad_b;
static char ld_for[MAX_OSPATH + MAX_QPATH + 2];
static int ld_n;
static vec3_t ld_lo[LD_MAXL], ld_hi[LD_MAXL];
static float ld_kup[LD_MAXL], ld_kdn[LD_MAXL];
static qboolean ld_route_on;
static float ld_route_kup, ld_route_kdn;

// log counters
enum { LC_UP, LC_DOWN, LC_NONE, LC_N };
static unsigned long c_fr[LC_N], c_hang[LC_N], c_pdown[LC_N], c_pup[LC_N], c_duck[LC_N], c_fwd[LC_N], c_seen[LC_N], c_fix;
static double c_vz[LC_N], c_dz[LC_N];
static unsigned long c_post[LC_N], c_msec, c_subbed, c_top;
static qboolean ld_sub[MAX_CLIENTS + 1];
SEAT_STATE(ld_sub, 0)
static int ld_cls[MAX_CLIENTS + 1], ld_clsf[MAX_CLIENTS + 1];
SEAT_STATE(ld_cls, 0)
SEAT_STATE(ld_clsf, 0)
static float ld_z0[MAX_CLIENTS + 1];
SEAT_STATE(ld_z0, 0)
static unsigned long c_tup, c_tdown, c_trev, c_tframes[3];
static unsigned long c_paths, c_pathlad, c_pathdown, c_alt[6];	// alt / with: none, <1.1, <1.5, <2, <3, >=3
static unsigned long c_priced;

typedef struct
{
	qboolean on;
	int start, last, frames, gap;
	float z0, zmin, zmax, zlast;
} ld_trip_t;
static ld_trip_t ldt[MAX_CLIENTS + 1];
SEAT_STATE(ldt, 0)

static void lad_cvars(void)
{
	if (bot_lad)
		return;
	bot_lad = gi.cvar("bot_lad", "0", 0);
	bot_lad_up = gi.cvar("bot_lad_up", "0", 0);
	bot_lad_down = gi.cvar("bot_lad_down", "2", 0);
	bot_lad_file = gi.cvar("bot_lad_file", "", 0);
	bot_lad_sub = gi.cvar("bot_lad_sub", "1", 0);
	bot_lad_b = gi.cvar("bot_lad_b", "-1", 0);
}

int BOTLIB_LadBits(void)
{
	lad_cvars();
	return (int)bot_lad->value | (bot_lad_b->value > 0 ? (int)bot_lad_b->value : 0);
}

static int lad_bits(edict_t *self)
{
	lad_cvars();
	if (bot_lad_b->value >= 0 && self && self->client && self->client->resp.team == TEAM2)
		return (int)bot_lad_b->value;
	return (int)bot_lad->value;
}

static void lad_load(void)
{
	char key[MAX_OSPATH + MAX_QPATH + 2];
	Q_snprintf(key, sizeof(key), "%s|%s", bot_lad_file->string, level.mapname);
	if (!strcmp(ld_for, key))
		return;
	Q_strlcpy(ld_for, key, sizeof(ld_for));
	ld_n = 0;
	if (!bot_lad_file->string[0])
		return;
	FILE *f = fopen(bot_lad_file->string, "r");
	if (!f)
	{
		gi.dprintf("BOTLAD: can't open %s\n", bot_lad_file->string);
		return;
	}
	char line[256], mp[64];
	float x0, y0, z0, x1, y1, z1, ku, kd;
	while (fgets(line, sizeof(line), f) && ld_n < LD_MAXL)
	{
		if (line[0] == '#' || sscanf(line, "%63s %f %f %f %f %f %f %f %f", mp, &x0, &y0, &z0, &x1, &y1, &z1, &ku, &kd) != 9 || Q_stricmp(mp, level.mapname))
			continue;
		VectorSet(ld_lo[ld_n], x0 - 48.f, y0 - 48.f, z0 - 48.f);
		VectorSet(ld_hi[ld_n], x1 + 48.f, y1 + 48.f, z1 + 48.f);
		ld_kup[ld_n] = ku;
		ld_kdn[ld_n] = kd;
		ld_n++;
	}
	fclose(f);
	gi.dprintf("BOTLAD: %d ladders for %s from %s\n", ld_n, level.mapname, bot_lad_file->string);
}

static qboolean ladder_node(int n)
{
	return n >= 0 && n < numnodes && (nodes[n].type == NODE_LADDER || nodes[n].type == NODE_LADDER_UP || nodes[n].type == NODE_LADDER_DOWN);
}

static qboolean ladder_link(int n, int t, int lt)
{
	return lt == NODE_LADDER || lt == NODE_LADDER_UP || lt == NODE_LADDER_DOWN || (t >= 0 && t < numnodes && nodes[t].type == NODE_LADDER);
}

static qboolean at_ladder(edict_t *self)
{
	const bot_t *b = &self->bot;
	return b->touching_ladder || OnLadder(self) || ladder_node(b->current_node) || ladder_node(b->next_node);
}

// Start of a path search (BOTLIB_DijkstraPath): whether ladder links are priced in it
void BOTLIB_LadderRouteBegin(edict_t *ent)
{
	lad_cvars();
	ld_route_on = false;
	if (!ent || !ent->client || !(lad_bits(ent) & LD_ROUTE) || !IS_ALIVE(ent) || at_ladder(ent))
		return;
	lad_load();
	ld_route_on = true;
	ld_route_kup = bot_lad_up->value;
	ld_route_kdn = bot_lad_down->value;
	c_priced++;
}

static qboolean in_box(const vec3_t p, int i)
{
	return p[0] >= ld_lo[i][0] && p[0] <= ld_hi[i][0] && p[1] >= ld_lo[i][1] && p[1] <= ld_hi[i][1] && p[2] >= ld_lo[i][2] && p[2] <= ld_hi[i][2];
}

// Added to a link's cost in the path search while priced
float BOTLIB_LadderLinkExtra(int n, int t, int lt)
{
	if (!ld_route_on || !ladder_link(n, t, lt))
		return 0.f;
	const float dz = nodes[t].origin[2] - nodes[n].origin[2];
	float ku = ld_route_kup, kd = ld_route_kdn;
	for (int i = 0; i < ld_n; i++)
		if (in_box(nodes[t].origin, i) || in_box(nodes[n].origin, i))
		{
			ku = ld_kup[i];
			kd = ld_kdn[i];
			break;
		}
	return dz > 0.f ? ku * dz : -kd * dz;
}

// --- bot_lad 4: plain-length shortest paths with and without ladder links (smoke diagnostics only)
static float *pl_w;
static int *pl_heap, pl_cap, pl_hn;
static float *pl_key;

static void pl_push(float k, int n)
{
	int i = pl_hn++;
	while (i > 0)
	{
		const int p = (i - 1) / 2;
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
	const int top = pl_heap[0];
	*k = pl_key[0];
	const float lk = pl_key[--pl_hn];
	const int ln = pl_heap[pl_hn];
	int i = 0;
	for (;;)
	{
		int l = 2 * i + 1, r = l + 1, m = i;
		float mk = lk;
		if (l < pl_hn && pl_key[l] < mk) { m = l; mk = pl_key[l]; }
		if (r < pl_hn && pl_key[r] < mk) m = r;
		if (m == i)
			break;
		pl_key[i] = pl_key[m];
		pl_heap[i] = pl_heap[m];
		i = m;
	}
	pl_key[i] = lk;
	pl_heap[i] = ln;
	return top;
}

static float plain_len(int from, int to, qboolean no_ladder)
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
	for (int i = 0; i < numnodes; i++)
		pl_w[i] = 1e30f;
	pl_hn = 0;
	pl_w[from] = 0.f;
	pl_push(0.f, from);
	while (pl_hn > 0)
	{
		float k;
		const int n = pl_pop(&k);
		if (k > pl_w[n])
			continue;
		if (n == to)
			return k;
		for (int i = 0; i < nodes[n].num_links; i++)
		{
			const int t = nodes[n].links[i].targetNode;
			const int lt = nodes[n].links[i].targetNodeType;
			if (t == INVALID || t < 0 || t >= numnodes || lt == NODE_POI_LOOKAT || !nodes[t].inuse)
				continue;
			if (no_ladder && (ladder_link(n, t, lt) || nodes[n].type == NODE_LADDER))
				continue;
			const float w = k + VectorDistance(nodes[n].origin, nodes[t].origin) + 1.f;
			if (w < pl_w[t] && pl_hn < pl_cap * 8)
			{
				pl_w[t] = w;
				pl_push(w, t);
			}
		}
	}
	return -1.f;
}

// End of a successful path search (from -> to, the bot's node_list filled)
void BOTLIB_LadderRouteDone(edict_t *ent, int from, int to)
{
	ld_route_on = false;
	if (!(BOTLIB_LadBits() & LD_LOG) || !ent || !ent->client)
		return;
	c_paths++;
	const bot_t *b = &ent->bot;
	qboolean lad = false, down = false;
	int prev = from;
	for (int i = 0; i < b->node_list_count && i < MAX_NODELIST; i++)
	{
		const int t = b->node_list[i];
		if (t < 0 || t >= numnodes)
			break;
		int lt = -1;
		if (prev >= 0 && prev < numnodes)
			for (int k = 0; k < nodes[prev].num_links; k++)
				if (nodes[prev].links[k].targetNode == t)
				{
					lt = nodes[prev].links[k].targetNodeType;
					break;
				}
		if (ladder_link(prev, t, lt) && ladder_node(prev))
		{
			lad = true;
			if (nodes[t].origin[2] < nodes[prev].origin[2] - 8.f)
				down = true;
		}
		prev = t;
	}
	if (!lad || ladder_node(from))
		return;
	c_pathlad++;
	if (down)
		c_pathdown++;
	static int next_alt;
	if (level.framenum < next_alt && next_alt - level.framenum < HZ)
		return;
	next_alt = level.framenum + HZ / 4;
	const float w = plain_len(from, to, false), wo = plain_len(from, to, true);
	const float r = w > 0.f && wo > 0.f ? wo / w : -1.f;
	c_alt[r < 0.f ? 0 : r < 1.1f ? 1 : r < 1.5f ? 2 : r < 2.f ? 3 : r < 3.f ? 4 : 5]++;
}

// Rungs ahead of the hull dz above it (OnLadder's 1 u probe along the yaw, raised)
static qboolean rungs_at(edict_t *self, float dz)
{
	const float y = DEG2RAD(self->s.angles[YAW]);
	vec3_t a = { self->s.origin[0], self->s.origin[1], self->s.origin[2] + dz }, b = { a[0] + cosf(y), a[1] + sinf(y), a[2] };
	const trace_t tr = gi.trace(a, self->mins, self->maxs, b, self, MASK_PLAYERSOLID);
	return tr.fraction < 1.f && (tr.contents & CONTENTS_LADDER) && !tr.startsolid;
}

// Before ClientThink: the climb command (bit 2) and the frame counters (bit 4)
void BOTLIB_LadderCmd(edict_t *self, usercmd_t *ucmd)
{
	const int bits = lad_bits(self) | (BOTLIB_LadBits() & LD_LOG);
	if (!(bits & (LD_CLIMB | LD_LOG)) || !self->client || !IS_ALIVE(self) || !OnLadder(self) || self->waterlevel > 1)
		return;
	if (self->groundentity)
	{
		// stepping onto the rungs from the floor with a climb command up: pmove needs its ladder check for that frame too
		if ((bits & LD_CLIMB) && (self->bot.bi.actionflags & ACTION_MOVEUP) && !(self->client->ps.pmove.pm_flags & PMF_TIME_WATERJUMP) && rungs_at(self, 48.f))
			self->client->ps.pmove.pm_time = 0;
		return;
	}
	const bot_input_t *bi = &self->bot.bi;
	const float pitch = SHORT2ANGLE(ucmd->angles[PITCH]) + SHORT2ANGLE(self->client->ps.pmove.delta_angles[PITCH]);
	const float p = pitch > 180.f ? pitch - 360.f : pitch < -180.f ? pitch + 360.f : pitch;
	const qboolean up = (bi->actionflags & ACTION_MOVEUP) || (ucmd->upmove > 0 && !(bi->actionflags & ACTION_MOVEDOWN));
	const qboolean down = !up && ((bi->actionflags & ACTION_MOVEDOWN) || ucmd->upmove < 0);
	const int ci = (int)(self - g_edicts);
	if (ci > 0 && ci <= MAX_CLIENTS)
		ld_sub[ci] = (bits & LD_CLIMB) && up;
	if (bits & LD_CLIMB)
	{
		qboolean fixed = false;
		if (up && ucmd->forwardmove > 0 && p >= 15.f)
		{
			ucmd->forwardmove = 0;
			ucmd->upmove = SPEED_RUN;
			fixed = true;
		}
		if (up && rungs_at(self, 48.f) && !(self->client->ps.pmove.pm_flags & PMF_TIME_WATERJUMP))
			self->client->ps.pmove.pm_time = 0;
		else if (up)
			c_top++;
		if (fixed)
			c_fix++;
	}
	if (bits & LD_LOG)
	{
		const int c = up ? LC_UP : down ? LC_DOWN : LC_NONE;
		c_fr[c]++;
		c_pdown[c] += p >= 15.f;
		c_pup[c] += p <= -15.f;
		c_duck[c] += (self->client->ps.pmove.pm_flags & PMF_DUCKED) != 0;
		c_fwd[c] += ucmd->forwardmove > 0;
		c_seen[c] += self->bot.see_enemies;
		const int cn = (int)(self - g_edicts);
		if (cn > 0 && cn <= MAX_CLIENTS)
		{
			ld_cls[cn] = c;
			ld_clsf[cn] = level.framenum;
			ld_z0[cn] = self->s.origin[2];
		}
		c_msec += ucmd->msec;
	}
}

// In place of ClientThink (bot_lad 2): a frame on a ladder as bot_lad_sub short pmove steps; false = not done here
qboolean BOTLIB_LadderThink(edict_t *self, usercmd_t *ucmd)
{
	const int ci = (int)(self - g_edicts);
	if (ci <= 0 || ci > MAX_CLIENTS || !ld_sub[ci])
		return false;
	ld_sub[ci] = false;
	const int n = (int)bot_lad_sub->value;
	if (n <= 1 || !IS_ALIVE(self) || self->groundentity || !OnLadder(self) || ucmd->msec < 2 * n)
		return false;
	c_subbed++;
	int left = ucmd->msec;
	float vz[9];
	int nv = 0;
	vz[nv++] = self->velocity[2];
	for (int k = 0; k < n && IS_ALIVE(self); k++)
	{
		usercmd_t c = *ucmd;
		c.msec = k == n - 1 ? left : ucmd->msec / n;
		left -= c.msec;
		ClientThink(self, &c);
		if (nv < 9)
			vz[nv++] = self->velocity[2];
	}
	static int dbg_n;
	if ((BOTLIB_LadBits() & 32) && dbg_n < 60 && nv == 9)
	{
		dbg_n++;
		gi.dprintf("LADDBG vz %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f cmd %d %d %d pitch %.0f yaw %.0f on %d flags %d vxy %.0f %.0f pm_time %d dyaw %.0f syaw %.0f vyaw %.0f\n", vz[0], vz[1], vz[2], vz[3],
			vz[4], vz[5], vz[6], vz[7], vz[8], ucmd->forwardmove, ucmd->sidemove, ucmd->upmove, SHORT2ANGLE(ucmd->angles[PITCH]), SHORT2ANGLE(ucmd->angles[YAW]),
			OnLadder(self), self->client->ps.pmove.pm_flags, self->velocity[0], self->velocity[1], self->client->ps.pmove.pm_time,
			SHORT2ANGLE(self->client->ps.pmove.delta_angles[YAW]), self->s.angles[YAW], self->client->v_angle[YAW]);
	}
	return true;
}

// After ClientThink: the speed the command gave, trips, and the BOTLAD line
void BOTLIB_LadderPost(edict_t *self)
{
	if (!(BOTLIB_LadBits() & LD_LOG) || !self->client)
		return;
	const int cn = (int)(self - g_edicts);
	if (cn <= 0 || cn > MAX_CLIENTS)
		return;
	static int next_print;
	const int now = level.framenum;
	if (now >= next_print || next_print > now + 120 * HZ)
	{
		if (next_print)
		{
			gi.dprintf("BOTLAD: bits %d HZ %d msec/frame %.1f frames up %lu down %lu none %lu; vz up %.0f down %.0f none %.0f; dz/s up %.0f down %.0f none %.0f; hang up %lu down %lu none %lu; "
				"pitch>=15 up %lu down %lu; pitch<=-15 up %lu down %lu; ducked up %lu down %lu none %lu; fwd up %lu down %lu none %lu; "
				"seeing up %lu down %lu none %lu; fixed %lu subbed %lu top %lu; trips up %lu down %lu rev %lu (frames %lu %lu %lu); "
				"paths %lu with ladder %lu down %lu priced %lu; alt/with none %lu <1.1 %lu <1.5 %lu <2 %lu <3 %lu >=3 %lu\n",
				BOTLIB_LadBits(), HZ, c_fr[0] + c_fr[1] + c_fr[2] ? (double)c_msec / (c_fr[0] + c_fr[1] + c_fr[2]) : 0., c_fr[0], c_fr[1], c_fr[2],
				c_post[0] ? c_vz[0] / c_post[0] : 0., c_post[1] ? c_vz[1] / c_post[1] : 0., c_post[2] ? c_vz[2] / c_post[2] : 0.,
				c_post[0] ? c_dz[0] / c_post[0] : 0., c_post[1] ? c_dz[1] / c_post[1] : 0., c_post[2] ? c_dz[2] / c_post[2] : 0.,
				c_hang[0], c_hang[1], c_hang[2], c_pdown[0], c_pdown[1], c_pup[0], c_pup[1], c_duck[0], c_duck[1], c_duck[2],
				c_fwd[0], c_fwd[1], c_fwd[2], c_seen[0], c_seen[1], c_seen[2], c_fix, c_subbed, c_top, c_tup, c_tdown, c_trev, c_tframes[0], c_tframes[1], c_tframes[2],
				c_paths, c_pathlad, c_pathdown, c_priced, c_alt[0], c_alt[1], c_alt[2], c_alt[3], c_alt[4], c_alt[5]);
		}
		next_print = now + 120 * HZ;
	}
	ld_trip_t *t = &ldt[cn];
	const qboolean on = IS_ALIVE(self) && OnLadder(self) && !self->groundentity && self->waterlevel <= 1;
	if (on)
	{
		if (ld_clsf[cn] == now)
		{
			const int c = ld_cls[cn];
			c_post[c]++;
			c_vz[c] += self->velocity[2];
			c_dz[c] += (self->s.origin[2] - ld_z0[cn]) * HZ;
			c_hang[c] += fabsf(self->velocity[2]) < 40.f;
		}
		const float z = self->s.origin[2];
		if (!t->on)
		{
			memset(t, 0, sizeof(*t));
			t->on = true;
			t->start = now;
			t->z0 = t->zmin = t->zmax = t->zlast = z;
		}
		t->frames++;
		t->gap = 0;
		t->last = now;
		t->zlast = z;
		if (z < t->zmin) t->zmin = z;
		if (z > t->zmax) t->zmax = z;
		return;
	}
	if (t->on && (++t->gap > HZ / 3 || !IS_ALIVE(self)))
	{
		t->on = false;
		if (t->zmax - t->zmin >= 24.f)
		{
			// up: ends 24 u or more above its start, near its top; down the mirror; otherwise turned back
			const int k = t->zlast - t->z0 >= 24.f && t->zmax - t->zlast < 24.f ? 0 : t->z0 - t->zlast >= 24.f && t->zlast - t->zmin < 24.f ? 1 : 2;
			*(k == 0 ? &c_tup : k == 1 ? &c_tdown : &c_trev) += 1;
			c_tframes[k] += t->frames;
		}
	}
}
