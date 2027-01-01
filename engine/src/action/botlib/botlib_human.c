// botlib_human.c -- human positioning data mined from pickup demos.
//
// Loads <game>/<botdir>/human/<map>.hum (produced by tools/demomine/aggregate.py
// from MVD2 pickup demos) and uses it in two ways (doc/bots-plan.md, Phase 3):
//
//   1. Roaming goals: bots pick travel goals by roulette over nav nodes weighted
//      by how much time humans spend there, split into early-round (approach
//      routes, first 20s) and late-round (holding/hunting) occupancy.
//   2. Camp spots: the nodes humans hold still at the most are re-typed to
//      NODE_POI, which plugs into the existing "go there and hold for a while"
//      behavior in BOTLIB_FollowPath.
//
// File format (text):
//   HUM1 <map> <cellsize> <ncells> <total_alive_seconds> <n_demos>
//   cx cy cz occ occ_early occ_late occ_t1 occ_t2 dwell deaths kills
// Cells are floor(coord / cellsize). Toggle with bot_humandata (default 1).

#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"
#include <time.h>

static unsigned hum_ms(void) { return (unsigned)((double)clock() * 1000.0 / CLOCKS_PER_SEC); }

#define HUM_EARLY_SECONDS   20      // must match aggregate.py EARLY_T
#define HUM_MAX_CAMPS       8       // how many camp nodes to promote to NODE_POI
#define HUM_GOAL_CHANCE     0.7f    // chance a roaming goal is human-weighted
#define HUM_MIN_CAMP_DWELL  8.0f    // seconds of stationary time to count as a camp spot
#define HUM_MAX_SEEDS       400     // cap on human-seeded autogen nodes per map (each one BFS-expands)

typedef struct
{
	int cx, cy, cz;
	float occ, early, late, t1, t2, dwell;
	int deaths, kills;
	float sniper;	// seconds holding the sniper rifle here (HUM3), 0 for older files
} hum_cell_t;

typedef struct
{
	int ax, ay, az, bx, by, bz;
	int count;
} hum_edge_t;

#define HUM_JUMP_LIP        48.f
#define HUM_JUMP_LIP_HUMAN  60.f
#define HUM_FALL_SAFE       187.f
#define HUM_FALL_MAX        256.f

enum { PH_OK, PH_SOLID, PH_WALL, PH_STEEP, PH_DEEP, PH_LAVA, PH_LEVEL, PH_VOID, PH_NREASONS };
static const char *hum_phys_names[PH_NREASONS] = { "ok", "in solid", "wall above jump reach", "too steep", "drop too deep", "lava/slime landing", "arrives at wrong level", "no floor" };

typedef struct { float lip, fall; qboolean wet; } hum_phys_t;

static int hum_phys_sim(const vec3_t from, const vec3_t to, float lip_max, hum_phys_t *out);
static void hum_water_links(void);

static hum_edge_t *hum_edges = NULL;
static int hum_num_edges = 0;
static int *hum_eord = NULL;		// edge indices sorted by source cell (FlowWalk)
static int hum_eord_n = 0;

static hum_cell_t *hum_cells = NULL;
static int hum_num_cells = 0;
static int hum_cellsize = 64;
static float hum_total_alive = 0;
static int hum_num_demos = 0;
static qboolean hum_loaded = false;
static char hum_loaded_map[MAX_QPATH];

// Per-node weights derived from the cells around each node, normalized to [0,1]
static float *node_hum_early = NULL;
static float *node_hum_late = NULL;
static float *node_hum_dwell = NULL;
static float *node_hum_kills = NULL;	// normalized kills scored FROM this spot (good position: cover + sightlines)
static float *node_hum_sniper = NULL;	// normalized time humans spent here holding the sniper rifle (vantage points)
static float *node_hum_danger = NULL;	// normalized deaths here per kill from here (open kill zone)
const float *node_hum_danger_public = NULL;	// read-only view for botlib_aim.c (cover search)
static int node_hum_count = 0;

static int hum_cell_cmp(const void *a, const void *b)
{
	const hum_cell_t *ca = a, *cb = b;
	if (ca->cx != cb->cx) return ca->cx - cb->cx;
	if (ca->cy != cb->cy) return ca->cy - cb->cy;
	return ca->cz - cb->cz;
}

static const hum_cell_t *hum_find(int cx, int cy, int cz)
{
	hum_cell_t key = { cx, cy, cz };
	if (!hum_cells)
		return NULL;
	return bsearch(&key, hum_cells, hum_num_cells, sizeof(hum_cell_t), hum_cell_cmp);
}

static int hum_floor_div(float v)
{
	return (int)floorf(v / (float)hum_cellsize);
}

// Sum the cell a node sits in plus its vertical neighbours (player origins sit
// ~24u above the floor the node was placed on, so allow one cell of slop in z)
static void hum_node_sample(const vec3_t org, float *early, float *late, float *dwell, float *kills, float *deaths, float *sniper)
{
	int cx = hum_floor_div(org[0]);
	int cy = hum_floor_div(org[1]);
	int cz = hum_floor_div(org[2]);
	*early = *late = *dwell = *kills = *deaths = *sniper = 0;
	// Kills/deaths are sparse events: sample the 3x3 neighbourhood too
	for (int dz = -1; dz <= 1; dz++)
		for (int dx = -1; dx <= 1; dx++)
			for (int dy = -1; dy <= 1; dy++)
			{
				const hum_cell_t *c = hum_find(cx + dx, cy + dy, cz + dz);
				if (!c)
					continue;
				float w = (dz == 0) ? 1.0f : 0.5f;
				if (dx == 0 && dy == 0)
				{
					*early += c->early * w;
					*late += c->late * w;
					*dwell += c->dwell * w;
					*sniper += c->sniper * w;
				}
				float wn = (dx == 0 && dy == 0) ? w : w * 0.5f;
				*kills += (float)c->kills * wn;
				*deaths += (float)c->deaths * wn;
			}
}

// Rebuild the cached poi_nodes[] list after re-typing nodes
static void hum_rebuild_poi_list(void)
{
	num_poi_nodes = 0;
	for (int i = 0; i < numnodes && num_poi_nodes < MAX_POI_NODES; i++)
	{
		if (nodes[i].type == NODE_POI)
			poi_nodes[num_poi_nodes++] = i;
	}
}

// Load <game>/<botdir>/human/<map>.hum once per level. Returns true if cells
// are available. Safe to call before nav nodes exist (seeding) and again
// afterwards (weighting).
static qboolean hum_load_cells(void)
{
	FILE *f;
	char filename[MAX_QPATH * 2];
	char line[256];
	cvar_t *game_dir = gi.cvar("game", "action", 0);
	cvar_t *botdir = gi.cvar("botdir", "bots", 0);

	if (hum_cells && !strcmp(hum_loaded_map, level.mapname))
		return true;

	if (hum_cells) free(hum_cells);
	hum_cells = NULL;
	hum_num_cells = 0;
	hum_loaded_map[0] = 0;

	if (!bot_humandata->value)
		return false;

	Q_snprintf(filename, sizeof(filename), "./%s/%s/human/%s.hum", game_dir->string, botdir->string, level.mapname);
	f = fopen(filename, "r");
	if (!f)
	{
		Com_Printf("%s INFO: no human data for %s (%s)\n", __func__, level.mapname, filename);
		return false;
	}

	char tag[8], mapname[MAX_QPATH];
	int ncells = 0, nedges = 0;
	if (!fgets(line, sizeof(line), f))
	{
		fclose(f);
		return false;
	}
	int nf = sscanf(line, "%7s %63s %d %d %f %d %d", tag, mapname, &hum_cellsize, &ncells, &hum_total_alive, &hum_num_demos, &nedges);
	if (nf < 6 || (strcmp(tag, "HUM1") != 0 && strcmp(tag, "HUM2") != 0 && strcmp(tag, "HUM3") != 0) || ncells <= 0 || hum_cellsize <= 0)
	{
		Com_Printf("%s WARNING: bad header in %s\n", __func__, filename);
		fclose(f);
		return false;
	}
	if (nf < 7) nedges = 0;

	hum_cells = malloc(sizeof(hum_cell_t) * ncells);
	while (hum_num_cells < ncells && fgets(line, sizeof(line), f))
	{
		hum_cell_t *c = &hum_cells[hum_num_cells];
		c->sniper = 0;
		int got = sscanf(line, "%d %d %d %f %f %f %f %f %f %d %d %f",
			&c->cx, &c->cy, &c->cz, &c->occ, &c->early, &c->late, &c->t1, &c->t2, &c->dwell, &c->deaths, &c->kills, &c->sniper);
		if (got >= 11)
			hum_num_cells++;
	}
	if (hum_edges) free(hum_edges);
	hum_edges = NULL;
	hum_num_edges = 0;
	hum_eord_n = 0;
	if (nedges > 0)
	{
		hum_edges = malloc(sizeof(hum_edge_t) * nedges);
		while (hum_num_edges < nedges && fgets(line, sizeof(line), f))
		{
			hum_edge_t *e = &hum_edges[hum_num_edges];
			if (sscanf(line, "E %d %d %d %d %d %d %d", &e->ax, &e->ay, &e->az, &e->bx, &e->by, &e->bz, &e->count) == 7)
				hum_num_edges++;
		}
	}
	fclose(f);
	qsort(hum_cells, hum_num_cells, sizeof(hum_cell_t), hum_cell_cmp);
	Q_strlcpy(hum_loaded_map, level.mapname, sizeof(hum_loaded_map));
	return true;
}

// Seed extra nav nodes where humans actually stand. Called by the autogen
// path before BOTLIB_LinkAllNodesTogether: the spawn-point BFS can't cross
// drops/jumps it doesn't model, so whole areas humans use stay node-less.
// Every human-visited cell is reachable ground by construction, so each cell
// with meaningful occupancy gets a ground-snapped node (if none is there yet)
// and is expanded locally like a spawn point.
void BOTLIB_HUMAN_SeedNodes(void)
{
	const vec3_t mins = { -16, -16, -24 };
	const vec3_t maxs = { 16, 16, 32 };
	int nodelist[MAX_NODELIST];
	int seeded = 0, tried = 0;
	int rej_solid = 0, rej_noground = 0, rej_steep = 0, rej_lava = 0, rej_covered = 0;
	int before = numnodes;

	if (!hum_load_cells())
		return;

	// Only cells with at least this share of the busiest cell's time
	float max_occ = 0;
	for (int i = 0; i < hum_num_cells; i++)
		if (hum_cells[i].occ > max_occ) max_occ = hum_cells[i].occ;
	// 2% of the busiest cell hid whole sparse-but-real routes (cliff2's low
	// corridor is ~1% of the busiest cell); 0.1% keeps noise out
	float min_occ = max_occ * 0.001f;
	if (min_occ < 5.0f) min_occ = 5.0f;

	// Busiest cells first, capped: each seed BFS-expands with traces, which is
	// expensive on big open maps
	int *order = malloc(sizeof(int) * hum_num_cells);
	int norder = 0;
	for (int i = 0; i < hum_num_cells; i++)
		if (hum_cells[i].occ >= min_occ) order[norder++] = i;
	for (int a = 1; a < norder; a++) // insertion sort by occ desc (norder is a few thousand at most)
	{
		int v = order[a], b = a - 1;
		while (b >= 0 && hum_cells[order[b]].occ < hum_cells[v].occ) { order[b + 1] = order[b]; b--; }
		order[b + 1] = v;
	}
	unsigned t0 = hum_ms();
	for (int oi = 0; oi < norder && numnodes < MAX_PNODES - 64 && seeded < HUM_MAX_SEEDS; oi++)
	{
		const hum_cell_t *c = &hum_cells[order[oi]];
		tried++;


		// Player origins sit ~24u above the floor; start a bit above the cell
		// centre and drop the player box onto the ground
		// Low tunnels and trenches put a roof inside the box at +32 (cliff2's
		// low spawn corridor), so retry lower before calling the cell solid
		vec3_t start = { (c->cx + 0.5f) * hum_cellsize, (c->cy + 0.5f) * hum_cellsize, (c->cz + 0.5f) * hum_cellsize + 32 };
		vec3_t end;
		trace_t tr;
		for (int try = 0; try < 4; try++)
		{
			end[0] = start[0]; end[1] = start[1]; end[2] = start[2] - hum_cellsize - 48;
			tr = gi.trace(start, (float *)mins, (float *)maxs, end, NULL, MASK_PLAYERSOLID);
			if (!tr.startsolid && !tr.allsolid) break;
			start[2] -= 16;
		}
		if (tr.startsolid || tr.allsolid) { rej_solid++; continue; }
		if (tr.fraction == 1.0f) { rej_noground++; continue; }
		if (tr.plane.normal[2] < 0.7f) { rej_steep++; continue; }
		if (gi.pointcontents(tr.endpos) & (CONTENTS_LAVA | CONTENTS_SLIME)) { rej_lava++; continue; }

		// Already covered by a node?
		if (BOTLIB_NodeTouchNodes(tr.endpos, (float *)vec3_origin, 24, (float *)mins, (float *)maxs, nodelist, MAX_NODELIST, INVALID))
		{ rej_covered++; continue; }

		int type = (gi.pointcontents(tv(tr.endpos[0], tr.endpos[1], tr.endpos[2] - 24)) & MASK_WATER) ? NODE_WATER : NODE_MOVE;
		int n = BOTLIB_AddNode(tr.endpos, tr.plane.normal, type);
		if (n == INVALID)
			break;
		seeded++;
		BOTLIB_SelfExpandingNodes(NULL, n);
	}

	free(order);
	Com_Printf("%s INFO: %s: %d human cells considered, %d seed nodes placed, nodes %d -> %d (%u ms); rejected: %d in solid, %d no ground, %d steep, %d lava, %d already covered\n",
		__func__, level.mapname, tried, seeded, before, numnodes, hum_ms() - t0, rej_solid, rej_noground, rej_steep, rej_lava, rej_covered);
}

// Nearest node to a cell centre, within the cell (XY) and one cell of slop in Z
static int hum_node_in_cell(int cx, int cy, int cz)
{
	float x0 = (cx + 0.5f) * hum_cellsize, y0 = (cy + 0.5f) * hum_cellsize, z0 = (cz + 0.5f) * hum_cellsize;
	float half = hum_cellsize * 0.5f + 8.f;
	int best = INVALID;
	float best_d = 1e30f;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse) continue;
		if (fabsf(nodes[i].origin[0] - x0) > half || fabsf(nodes[i].origin[1] - y0) > half) continue;
		if (fabsf(nodes[i].origin[2] - z0) > hum_cellsize * 1.5f) continue;
		float d = VectorDistance(nodes[i].origin, tv(x0, y0, z0));
		if (d < best_d) { best_d = d; best = i; }
	}
	return best;
}

// Up to max nodes in a cell (same slop as hum_node_in_cell), nearest first
static int hum_nodes_in_cell(int cx, int cy, int cz, int *out, int max)
{
	float x0 = (cx + 0.5f) * hum_cellsize, y0 = (cy + 0.5f) * hum_cellsize, z0 = (cz + 0.5f) * hum_cellsize;
	float half = hum_cellsize * 0.5f + 8.f, bd[16];
	int n = 0;
	if (max > 16) max = 16;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse) continue;
		if (fabsf(nodes[i].origin[0] - x0) > half || fabsf(nodes[i].origin[1] - y0) > half) continue;
		if (fabsf(nodes[i].origin[2] - z0) > hum_cellsize * 1.5f) continue;
		float d = VectorDistance(nodes[i].origin, tv(x0, y0, z0));
		int k;
		if (n < max) k = n++;
		else if (d < bd[max - 1]) k = max - 1;
		else continue;
		while (k > 0 && bd[k - 1] > d) { bd[k] = bd[k - 1]; out[k] = out[k - 1]; k--; }
		bd[k] = d; out[k] = i;
	}
	return n;
}

static qboolean hum_link_exists(int from, int to)
{
	for (int l = 0; l < nodes[from].num_links; l++)
		if (nodes[from].links[l].targetNode == to) return true;
	return false;
}

// Human traversal count per (node, link slot), filled during link repair
static float hum_link_trav[MAX_PNODES][MAXLINKS];

static void hum_mark_traversed(int a, int b, int count)
{
	for (int l = 0; l < nodes[a].num_links; l++)
		if (nodes[a].links[l].targetNode == b) { hum_link_trav[a][l] += (float)count; return; }
}

// Repair nav links using human traversals. Autogen links are directed and only
// created for flat/near-flat moves with a clear box trace, so stairs, ramps,
// jumps and climbs humans use every round are missing and bots drain into
// one-way "sink" areas. Every mined edge A->B is a transition a human actually
// made between adjacent cells, so if the nodes in those cells aren't linked and
// the move is physically plausible, link them.
void BOTLIB_HUMAN_RepairLinks(void)
{
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	int added = 0, no_node = 0, blocked = 0, exists = 0;
	unsigned t0 = hum_ms();

	if (!hum_load_cells() || !hum_num_edges || !numnodes)
		return;
	memset(hum_link_trav, 0, sizeof(float) * MAXLINKS * (numnodes < MAX_PNODES ? numnodes : MAX_PNODES));

	for (int i = 0; i < hum_num_edges; i++)
	{
		const hum_edge_t *e = &hum_edges[i];
		int a = hum_node_in_cell(e->ax, e->ay, e->az);
		int b = hum_node_in_cell(e->bx, e->by, e->bz);
		if (a == INVALID || b == INVALID || a == b) { no_node++; continue; }
		if (hum_link_exists(a, b))
		{
			exists++;
			hum_mark_traversed(a, b, e->count);
			continue;
		}
		if (nodes[a].num_links >= MAXLINKS) continue;


		float dz = nodes[b].origin[2] - nodes[a].origin[2];
		float dxy = VectorDistanceXY(nodes[a].origin, nodes[b].origin);
		if (dxy > hum_cellsize * 2.5f) continue;                 // adjacent cells only
		float max_up = NODE_MAX_JUMP_HEIGHT + STEPSIZE;
		if (nodes[a].type == NODE_WATER) max_up = 100.f;         // waterjump climb-out onto a bank
		if (dz > max_up) continue;                               // can't climb that
		if (dz < -NODE_MAX_CROUCH_FALL_HEIGHT_UNSAFE) continue;  // lethal drop

		// The move must be physically plausible: box trace from A to B, allowing
		// a step up at the start (stairs/ledges) if the direct trace is blocked
		trace_t tr = gi.trace(nodes[a].origin, (float *)mins, (float *)maxs, nodes[b].origin, NULL, MASK_PLAYERSOLID);
		if (tr.fraction < 1.0f || tr.startsolid)
		{
			vec3_t a2; VectorCopy(nodes[a].origin, a2); a2[2] += STEPSIZE;
			vec3_t b2; VectorCopy(nodes[b].origin, b2); b2[2] += STEPSIZE;
			tr = gi.trace(a2, (float *)mins, (float *)maxs, b2, NULL, MASK_PLAYERSOLID);
			if (tr.fraction < 1.0f || tr.startsolid)
			{
				// Jump arc: go up first, then across
				vec3_t apex; VectorCopy(nodes[a].origin, apex); apex[2] += NODE_MAX_JUMP_HEIGHT;
				trace_t t1 = gi.trace(nodes[a].origin, (float *)mins, (float *)maxs, apex, NULL, MASK_PLAYERSOLID);
				trace_t t2 = gi.trace(t1.endpos, (float *)mins, (float *)maxs, b2, NULL, MASK_PLAYERSOLID);
				if (t1.startsolid || t2.fraction < 1.0f) { blocked++; continue; }
			}
		}

		byte type;
		if (dz > STEPSIZE) type = NODE_JUMP;
		else if (dz < -STEPSIZE * 2) type = (dz < -NODE_MAX_FALL_HEIGHT) ? NODE_CROUCH_DROP : NODE_STAND_DROP;
		else type = NODE_MOVE;

		if (BOTLIB_AddNodeLink(a, b, type, true))
		{
			added++;
			hum_mark_traversed(a, b, e->count);
		}
	}

	// Route preference: links humans use get cheaper in proportion to use,
	// links humans never take get a surcharge. Bots then spread over the same
	// set of routes humans do instead of funnelling through one chokepoint.
	int cheaper = 0, dearer = 0;
	float max_trav = 0;
	for (int i = 0; i < numnodes; i++)
		for (int l = 0; l < nodes[i].num_links; l++)
			if (hum_link_trav[i][l] > max_trav) max_trav = hum_link_trav[i][l];
	int into_water = 0;
	for (int i = 0; i < numnodes; i++)
		for (int l = 0; l < nodes[i].num_links; l++)
		{
			int t = nodes[i].links[l].targetNode;
			if (t == INVALID || nodes[i].links[l].cost <= 0) continue;
			if (max_trav > 0)
			{
				float tr = hum_link_trav[i][l] / max_trav; // 0..1
				if (tr > 0) { nodes[i].links[l].cost *= 1.0f / (1.0f + 1.5f * sqrtf(tr)); cheaper++; }
				else        { nodes[i].links[l].cost *= 1.5f; dearer++; }
			}
			// Going into water from land is almost always a mistake (rivers are
			// one-way for bots); route around unless there is no other way
			if (nodes[t].type == NODE_WATER && nodes[i].type != NODE_WATER)
			{
				nodes[i].links[l].cost *= 8.0f;
				into_water++;
			}
		}

	Com_Printf("%s INFO: %s: %d human traversals; %d links added (%d already existed, %d no node in cell, %d blocked); %d links cheaper, %d dearer, %d into-water penalized; %u ms\n",
		__func__, level.mapname, hum_num_edges, added, exists, no_node, blocked, cheaper, dearer, into_water, hum_ms() - t0);
}

// ---------------------------------------------------------------------------
// Physical link classification.
//
// The autogen links two nodes whenever a hull trace between them is clear and
// calls every one NODE_MOVE, so jumps, drops and lips are all "walks". Each
// link is instead simulated the way a player moves (pmove): walk the floor in
// small steps, step up STEPSIZE, hop a lip a jump can clear, walk off a ledge
// and fall. What it takes decides the type; what pmove cannot do is rejected.
//   jump     270 u/s up, gravity 800 -> ~42 u apex (+ the in-air step up), so
//            lips up to HUM_JUMP_LIP clear; humans (strafe/crouch jumps) get more
//   fall     P_FallingDamage: delta = v^2 * 0.0001, hurt above 30 -> v > 548 u/s
//            -> 187 u from rest; 10 hp more per 2 delta above that, lethal ~300
// ---------------------------------------------------------------------------
static float hum_water_surface(const vec3_t org);

// Landing in water cancels fall damage only when the player ends up swimming
// with his eyes under (waterlevel 3; P_FallingDamage returns early, waterlevel
// 2 takes a quarter): true if the surface is 22+ u above the hull origin there.
static qboolean hum_wet_deep(const vec3_t org)
{
	if (!(gi.pointcontents(tv(org[0], org[1], org[2])) & MASK_WATER)) return false;
	float surface = hum_water_surface(org);
	return surface > -1e8f && surface - org[2] >= 22.f;
}

// Simulate walking from -> to. Returns PH_OK or the reason it cannot be done.
static int hum_phys_sim(const vec3_t from, const vec3_t to, float lip_max, hum_phys_t *out)
{
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	vec3_t pos, dir;
	VectorCopy(from, pos);
	VectorSubtract(to, from, dir);
	dir[2] = 0;
	float total = VectorNormalize(dir), walked = 0;
	out->lip = out->fall = 0;
	out->wet = false;

	if (total <= 16.f)
	{
		// Directly above/below: a vertical hop or drop
		float dz = to[2] - from[2];
		trace_t tr = gi.trace(from, (float *)mins, (float *)maxs, to, NULL, MASK_PLAYERSOLID);
		if (tr.startsolid || tr.fraction < 1.0f) return PH_WALL;
		if (dz > STEPSIZE + 8.f) { if (dz > lip_max) return PH_WALL; out->lip = dz; }
		else if (dz < -(STEPSIZE + 8.f))
		{
			if (hum_wet_deep(to)) out->wet = true;	// a drop onto the water node
			else { if (-dz > HUM_FALL_MAX) return PH_DEEP; out->fall = -dz; }
		}
		return PH_OK;
	}

	for (int guard = 0; total - walked > 14.f && guard < 96; guard++)
	{
		float step = total - walked < 12.f ? total - walked : 12.f;
		vec3_t next;
		VectorMA(pos, step, dir, next);
		float lift = 0;
		trace_t tr = gi.trace(pos, (float *)mins, (float *)maxs, next, NULL, MASK_PLAYERSOLID);
		if (tr.startsolid) return PH_SOLID;
		if (tr.fraction < 1.0f)
		{
			// Step up, else the smallest lip a jump clears
			qboolean ok = false;
			for (float h = STEPSIZE; h <= 66.f; h += (h < STEPSIZE + 1 ? 6.f : 3.f))
			{
				vec3_t up, upn;
				VectorCopy(pos, up); up[2] += h;
				VectorCopy(next, upn); upn[2] += h;
				trace_t t1 = gi.trace(pos, (float *)mins, (float *)maxs, up, NULL, MASK_PLAYERSOLID);
				if (t1.fraction < 1.0f || t1.startsolid) break; // no headroom to rise further
				trace_t t2 = gi.trace(up, (float *)mins, (float *)maxs, upn, NULL, MASK_PLAYERSOLID);
				if (t2.fraction == 1.0f && !t2.startsolid) { ok = true; lift = h; break; }
			}
			if (!ok) return PH_WALL;
			if (lift > STEPSIZE)
			{
				if (lift > lip_max) return PH_WALL;
				if (lift > out->lip) out->lip = lift;
			}
			next[2] += lift;
		}
		// Snap to the floor below, or walk off a ledge
		vec3_t down;
		VectorCopy(next, down);
		down[2] -= lift + STEPSIZE + 8.f;
		tr = gi.trace(next, (float *)mins, (float *)maxs, down, NULL, MASK_PLAYERSOLID);
		if (tr.startsolid) return PH_SOLID;
		if (tr.fraction < 1.0f)
		{
			if (tr.plane.normal[2] < 0.7f) return PH_STEEP;
			VectorCopy(tr.endpos, pos);
		}
		else
		{
			down[2] = next[2] - 520.f;
			tr = gi.trace(next, (float *)mins, (float *)maxs, down, NULL, MASK_PLAYERSOLID | MASK_WATER);
			if (tr.startsolid || tr.fraction == 1.0f || tr.allsolid) return PH_VOID;
			if (tr.plane.normal[2] < 0.7f && !(tr.contents & MASK_WATER)) return PH_STEEP;
			if (gi.pointcontents(tr.endpos) & (CONTENTS_LAVA | CONTENTS_SLIME)) return PH_LAVA;
			if (tr.contents & MASK_WATER)
			{
				out->wet = true; // landing in water: no fall damage
				VectorCopy(tr.endpos, next);
				down[2] = next[2] - 520.f;
				tr = gi.trace(next, (float *)mins, (float *)maxs, down, NULL, MASK_PLAYERSOLID);
				if (tr.startsolid || tr.fraction == 1.0f) return PH_VOID;
			}
			float fall = pos[2] - tr.endpos[2];
			if (out->wet && !hum_wet_deep(tr.endpos)) { out->wet = false; out->fall += fall * 0.25f; }	// waist deep: a quarter of the damage
			else if (!out->wet) out->fall += fall;
			if (fall > HUM_FALL_MAX && !out->wet) return PH_DEEP;
			VectorCopy(tr.endpos, pos);
		}
		walked += step;
	}
	if (out->wet && to[2] >= pos[2] - 8.f && (gi.pointcontents(to) & MASK_WATER)) return out->lip > 0 ? PH_WALL : PH_OK;	// landed in the pool the node floats in
	if (fabsf(pos[2] - to[2]) > STEPSIZE + 8.f)
		return PH_LEVEL;
	if (out->lip > 0 && out->fall > 0)
		return PH_WALL; // a hop and a drop in one link: no movement code for that
	return PH_OK;
}

// Link type and extra cost (in distance units, Q3-style: start cost plus fall
// damage surcharge) for a simulated traversal.
static int hum_phys_type(const hum_phys_t *ph, float *extra)
{
	*extra = 0;
	if (ph->lip > 0) { *extra = 48.f; return NODE_JUMP; }
	if (ph->fall > 0)
	{
		*extra = 24.f + ph->fall * 0.3f;
		if (ph->fall > HUM_FALL_SAFE) *extra += 300.f + (ph->fall - HUM_FALL_SAFE) * 8.f;
		return ph->fall > NODE_MAX_FALL_HEIGHT ? NODE_CROUCH_DROP : NODE_STAND_DROP;
	}
	return NODE_MOVE;
}

static qboolean hum_phys_checked_type(int lt)
{
	return lt == NODE_MOVE || lt == NODE_STEP || lt == NODE_JUMP || lt == NODE_STAND_DROP || lt == NODE_CROUCH_DROP || lt == NODE_UNSAFE_DROP;
}

static void hum_remove_link(int a, int l)
{
	int last = nodes[a].num_links - 1;
	for (int i = l; i < last; i++)
	{
		nodes[a].links[i] = nodes[a].links[i + 1];
		hum_link_trav[a][i] = hum_link_trav[a][i + 1];
	}
	nodes[a].links[last].targetNode = INVALID;
	nodes[a].links[last].targetNodeType = INVALID;
	nodes[a].links[last].cost = INVALID;
	hum_link_trav[a][last] = 0;
	nodes[a].num_links--;
	BOTLIB_NAV_GraphChanged();
}

void BOTLIB_HUMAN_RemoveLink(int a, int l)
{
	hum_remove_link(a, l);
}

// bot_nav_maxjump (v92post): a jump link that climbs more than this (u) is dropped at load. Navs built with bot_navbuild join upper
// levels with 128-144 u jump links people make with double jumps (time 932->1508, revolution 1167->1794, wizs 978->1552); bots
// stall under them (STUCK). 0 = off.
void BOTLIB_HUMAN_DropHighJumps(void)
{
	cvar_t *mj = gi.cvar("bot_nav_maxjump", "0", 0);
	if (mj->value <= 0.f || !numnodes)
		return;
	// bot_dclimb 8 (v93climb): only the navs built with bot_navbuild (from bot_nav_dir) have the 128-144 u links bots stall under;
	// a saved nav's own high jump links are kept
	extern qboolean botlib_nav_from_dir;
	if (((int)gi.cvar("bot_dclimb", "0", 0)->value & 8) && !botlib_nav_from_dir)
		return;
	int dropped = 0;
	for (int a = 0; a < numnodes; a++)
		for (int l = nodes[a].num_links - 1; l >= 0; l--)
		{
			const int t = nodes[a].links[l].targetNode;
			if (t < 0 || t >= numnodes || nodes[a].links[l].targetNodeType != NODE_JUMP || nodes[t].origin[2] - nodes[a].origin[2] <= mj->value)
				continue;
			hum_remove_link(a, l);
			dropped++;
		}
	Com_Printf("%s INFO: %s: %d jump links climbing more than %.0f u dropped\n", __func__, level.mapname, dropped, mj->value);
}

// bot_roofnav (#258): urban2's roof jump 379 -> 2237 crosses a 128 u gap the
// landing check never passes (NO SAFE JUMP ~180 per game), so bots routed over
// it stop at 379, 16 u from the north lip, pile up and slide off. Drop the jump
// and its reverse; the roof keeps its ladders. Node ids are checked against the
// roof box so a rebuilt nav with other numbering is left alone.
void BOTLIB_HUMAN_RoofNav(void)
{
	static const int drop[][2] = { { 379, 2237 }, { 2237, 379 } };
	int removed = 0;

	if (!bot_roofnav || !bot_roofnav->value || Q_stricmp(level.mapname, "urban2") || numnodes <= 2237)
		return;
	for (int i = 0; i < 2; i++)
	{
		const float *o = nodes[drop[0][i]].origin;
		if (!nodes[drop[0][i]].inuse || o[0] < -1420 || o[0] > -1000 || o[1] < -320 || o[1] > 140 || o[2] < 300)
		{
			Com_Printf("%s WARNING: node %d at [%.0f %.0f %.0f] is not on the urban2 roof; nav renumbered, nothing dropped\n", __func__, drop[0][i], o[0], o[1], o[2]);
			return;
		}
	}
	for (int i = 0; i < 2; i++)
	{
		int a = drop[i][0], b = drop[i][1];
		for (int l = 0; l < nodes[a].num_links; l++)
			if (nodes[a].links[l].targetNode == b) { hum_remove_link(a, l); removed++; break; }
	}
	const byte *from379 = BOTLIB_NAV_ReachableFrom(379);
	int r379_2237 = from379 && from379[2237];
	const byte *from2237 = BOTLIB_NAV_ReachableFrom(2237);
	int r2237_379 = from2237 && from2237[379];
	Com_Printf("%s INFO: urban2 dropped %d roof links 379<->2237 (379 [%.0f %.0f %.0f], 2237 [%.0f %.0f %.0f]); core 379 %d 2237 %d; reach 379->2237 %d 2237->379 %d\n",
		__func__, removed, nodes[379].origin[0], nodes[379].origin[1], nodes[379].origin[2], nodes[2237].origin[0], nodes[2237].origin[1], nodes[2237].origin[2],
		BOTLIB_NAV_InCore(379), BOTLIB_NAV_InCore(2237), r379_2237, r2237_379);
}

// bot_farlink (#297): a saved link's cost is its length when it was built, so a
// link many times longer than its cost points at a node that was renumbered
// since. wfall 825 -> 2824 (cost 129, 1474 u, +320 z, into the air over the
// water) is walked into a wall: bots with goal 2824 STUCK at 825 every round.
void BOTLIB_HUMAN_FarLinks(void)
{
	int removed = 0;

	if (!bot_farlink || !bot_farlink->value)
		return;
	for (int a = 0; a < numnodes; a++)
		for (int l = nodes[a].num_links - 1; l >= 0; l--)
		{
			int b = nodes[a].links[l].targetNode, lt = nodes[a].links[l].targetNodeType;
			if (b < 0 || b >= numnodes || lt == NODE_TELEPORTER || lt == NODE_JUMPPAD || lt == NODE_GRAPPLE)
				continue;
			float d = VectorDistance(nodes[a].origin, nodes[b].origin), c = nodes[a].links[l].cost;
			if (d <= 256.f || d <= 2.f * c + 64.f)
				continue;
			Com_Printf("%s INFO: %s dropped link %d -> %d type %d cost %.0f length %.0f dz %.0f\n", __func__, level.mapname, a, b, lt, c, d,
				nodes[b].origin[2] - nodes[a].origin[2]);
			hum_remove_link(a, l);
			removed++;
		}
	Com_Printf("%s INFO: %s dropped %d far links\n", __func__, level.mapname, removed);
}

// Player hull a -> apex over a -> apex over b -> b. The apex is the higher end
// plus rise (a jump clears its lip, a drop goes off the edge at the top level).
static qboolean hum_hull_arc(const vec3_t a, const vec3_t b, float rise)
{
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	float apex = (a[2] > b[2] ? a[2] : b[2]) + rise;
	vec3_t p[4] = { { a[0], a[1], a[2] }, { a[0], a[1], apex }, { b[0], b[1], apex }, { b[0], b[1], b[2] } };
	for (int i = 0; i < 3; i++)
	{
		trace_t tr = gi.trace(p[i], (float *)mins, (float *)maxs, p[i + 1], NULL, MASK_PLAYERSOLID);
		if (tr.startsolid || tr.allsolid || tr.fraction < 1.0f) return false;
	}
	return true;
}

// bot_navhull (#387): world_wall pushing (#384) is bots walking head-on into
// geometry on links whose next node is out of hull sight (oyea 2162 hub,
// urban2 2233->2234, crossfire 2181). Saved navs were never re-simulated and
// human-kept links skip the physical check, so test every ground/jump/drop
// link at load: blocked when the stepped walk (hum_phys_sim, human jump lip)
// hits a wall, the straight hull is blocked, and the up/over/down arc is
// blocked too. Many of them are the only way the nav has into an area (oyea:
// dropping them all cuts the largest SCC from 100% to 53%), so
// 1 = drop where the target stays reachable, else flag (route cost +2000),
// 2 = flag all, 3 = only report them.
#define HUM_NAVHULL_FLAG_COST 2000.f
void BOTLIB_HUMAN_NavHull(void)
{
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	int checked = 0, blocked = 0, nsolid = 0, dropped = 0, flagged = 0, by_type[NODE_ESP_TARGET + 1] = { 0 };
	const int mode = bot_navhull ? (int)bot_navhull->value : 0;

	if (mode <= 0 || !numnodes)
		return;
	unsigned t0 = hum_ms();
	BOTLIB_HUMAN_NavCheck("navhull-before");
	for (int a = 0; a < numnodes; a++)
	{
		if (!nodes[a].inuse || nodes[a].type == NODE_WATER || nodes[a].type == NODE_CROUCH || nodes[a].type == NODE_BOXJUMP) continue;
		trace_t ta = gi.trace(nodes[a].origin, (float *)mins, (float *)maxs, nodes[a].origin, NULL, MASK_PLAYERSOLID);
		for (int l = nodes[a].num_links - 1; l >= 0; l--)
		{
			int b = nodes[a].links[l].targetNode, lt = nodes[a].links[l].targetNodeType;
			if (b < 0 || b >= numnodes || !nodes[b].inuse || nodes[b].type == NODE_WATER || !hum_phys_checked_type(lt)) continue;
			if (nodes[b].type == NODE_CROUCH || nodes[b].type == NODE_BOXJUMP) continue;
			if (BOTLIB_ClimbIs(a, b)) continue; // bot_dclimb: a double-jump climb the replay was simulated for; its arc is not the straight hull's
			checked++;
			if (ta.startsolid) { nsolid++; continue; } // the node itself is in a wall: not a link problem
			trace_t tb = gi.trace(nodes[b].origin, (float *)mins, (float *)maxs, nodes[b].origin, NULL, MASK_PLAYERSOLID);
			if (tb.startsolid) { nsolid++; continue; }
			trace_t ts = gi.trace(nodes[a].origin, (float *)mins, (float *)maxs, nodes[b].origin, NULL, MASK_PLAYERSOLID);
			if (ts.fraction == 1.0f && !ts.allsolid) continue;
			hum_phys_t ph;
			int why = hum_phys_sim(nodes[a].origin, nodes[b].origin, HUM_JUMP_LIP_HUMAN, &ph);
			if (why != PH_WALL && why != PH_SOLID) continue;
			float dz = nodes[b].origin[2] - nodes[a].origin[2];
			float rise = dz > STEPSIZE ? 8.f : (dz < -STEPSIZE ? 0.f : STEPSIZE);
			if (dz <= HUM_JUMP_LIP_HUMAN && hum_hull_arc(nodes[a].origin, nodes[b].origin, rise)) continue;
			blocked++;
			if (lt >= 0 && lt <= NODE_ESP_TARGET) by_type[lt]++;
			const char *what = "reported";
			if (mode == 1)
			{
				float cost = nodes[a].links[l].cost;
				hum_remove_link(a, l);
				const byte *reach = BOTLIB_NAV_ReachableFrom(a);
				if (reach && reach[b]) { what = "dropped"; dropped++; }
				else if (BOTLIB_AddNodeLink(a, b, lt, false))
				{
					nodes[a].links[nodes[a].num_links - 1].cost = cost + HUM_NAVHULL_FLAG_COST;
					BOTLIB_NAV_GraphChanged();
					what = "flagged (only route)"; flagged++;
				}
				else what = "dropped (re-add failed)";
			}
			else if (mode == 2)
			{
				nodes[a].links[l].cost += HUM_NAVHULL_FLAG_COST;
				what = "flagged"; flagged++;
			}
			Com_Printf("%s INFO: %s %s %d [%.0f %.0f %.0f] -> %d [%.0f %.0f %.0f] type %d len %.0f dz %.0f: straight hull stops at %.0f%%, walk %s\n", __func__, level.mapname,
				what, a, nodes[a].origin[0], nodes[a].origin[1], nodes[a].origin[2], b, nodes[b].origin[0], nodes[b].origin[1], nodes[b].origin[2],
				lt, VectorDistance(nodes[a].origin, nodes[b].origin), dz, ts.fraction * 100.f, hum_phys_names[why]);
		}
	}
	Com_Printf("%s INFO: %s: %d links checked, %d hull-blocked: %d dropped, %d flagged (move %d step %d jump %d stand-drop %d crouch-drop %d unsafe-drop %d), %d skipped with a node in solid; %u ms\n",
		__func__, level.mapname, checked, blocked, dropped, flagged, by_type[NODE_MOVE], by_type[NODE_STEP], by_type[NODE_JUMP],
		by_type[NODE_STAND_DROP], by_type[NODE_CROUCH_DROP], by_type[NODE_UNSAFE_DROP], nsolid, hum_ms() - t0);
	if (mode <= 2)
		BOTLIB_HUMAN_NavCheck("navhull-after");
}

void BOTLIB_HUMAN_PhysicalLinks(void)
{
	unsigned t0 = hum_ms();
	int checked = 0, walk = 0, jump = 0, drop = 0, removed = 0, kept_human = 0, added = 0;
	int reasons[PH_NREASONS] = { 0 };
	int ex_shown = 0;

	if (!numnodes)
		return;
	if (!hum_load_cells() || !hum_num_edges)
		memset(hum_link_trav, 0, sizeof(float) * MAXLINKS * (numnodes < MAX_PNODES ? numnodes : MAX_PNODES));

	// 0. Human transitions: the nearest node pair of two cells is often not the
	// pair that can be walked (a stair that turns a corner, a lip), so try every
	// node pair in the two cells and link the cheapest one that simulates
	int h_added = 0, h_unsat = 0;
	for (int i = 0; i < hum_num_edges; i++)
	{
		const hum_edge_t *e = &hum_edges[i];
		int na[6], nb[6], ca = hum_nodes_in_cell(e->ax, e->ay, e->az, na, 6), cb = hum_nodes_in_cell(e->bx, e->by, e->bz, nb, 6);
		qboolean linked = false;
		int best_a = INVALID, best_b = INVALID, best_type = 0;
		float best_cost = 1e30f, best_extra = 0;
		for (int x = 0; x < ca && !linked; x++)
			for (int y = 0; y < cb; y++)
			{
				int a = na[x], b = nb[y];
				if (a == b || nodes[a].type == NODE_WATER || nodes[b].type == NODE_WATER) continue;
				if (hum_link_exists(a, b)) { linked = true; break; }
				float dxy = VectorDistanceXY(nodes[a].origin, nodes[b].origin), dz = nodes[b].origin[2] - nodes[a].origin[2];
				if (dxy > hum_cellsize * 2.5f || dz > HUM_JUMP_LIP_HUMAN || dz < -HUM_FALL_MAX || nodes[a].num_links + 1 >= MAXLINKS) continue;
				hum_phys_t ph;
				if (hum_phys_sim(nodes[a].origin, nodes[b].origin, HUM_JUMP_LIP_HUMAN, &ph) != PH_OK) continue;
				float extra, cost = VectorDistance(nodes[a].origin, nodes[b].origin);
				int type = hum_phys_type(&ph, &extra);
				if (cost + extra < best_cost) { best_cost = cost + extra; best_extra = extra; best_a = a; best_b = b; best_type = type; }
			}
		if (linked) continue;
		if (best_a != INVALID && BOTLIB_AddNodeLink(best_a, best_b, best_type, true))
		{
			nodes[best_a].links[nodes[best_a].num_links - 1].cost += best_extra;
			hum_mark_traversed(best_a, best_b, e->count);
			h_added++;
		}
		else h_unsat++;
	}
	Com_Printf("%s INFO: %s: human transitions: %d node-pair links added by simulation, %d with no walkable node pair\n", __func__, level.mapname, h_added, h_unsat);

	// 1. Re-type or reject every ordinary link
	for (int a = 0; a < numnodes; a++)
	{
		if (!nodes[a].inuse || nodes[a].type == NODE_WATER) continue;
		for (int l = nodes[a].num_links - 1; l >= 0; l--)
		{
			int b = nodes[a].links[l].targetNode;
			if (b == INVALID || b >= numnodes || !nodes[b].inuse || nodes[b].type == NODE_WATER) continue;
			if (!hum_phys_checked_type(nodes[a].links[l].targetNodeType)) continue;
			checked++;
			qboolean human = hum_link_trav[a][l] > 0;
			hum_phys_t ph;
			int why = hum_phys_sim(nodes[a].origin, nodes[b].origin, human ? HUM_JUMP_LIP_HUMAN : HUM_JUMP_LIP, &ph);
			if (why != PH_OK)
			{
				reasons[why]++;
				if (bot_debug->value > 1 && ex_shown < 40 && fabsf(nodes[a].origin[0] - 220) < 120 && fabsf(nodes[a].origin[1] + 1045) < 80)
				{
					ex_shown++;
					Com_Printf("   phys reject %d [%.0f %.0f %.0f] -> %d [%.0f %.0f %.0f]: %s, type %d human %d\n", a, nodes[a].origin[0], nodes[a].origin[1], nodes[a].origin[2],
						b, nodes[b].origin[0], nodes[b].origin[1], nodes[b].origin[2], hum_phys_names[why], nodes[a].links[l].targetNodeType, human);
				}
				if (human)
				{
					// Humans did traverse it (strafe jumps, crouch jumps): keep, typed by height
					kept_human++;
					float dz = nodes[b].origin[2] - nodes[a].origin[2];
					int lt = nodes[a].links[l].targetNodeType;
					if (dz > STEPSIZE && lt == NODE_MOVE) nodes[a].links[l].targetNodeType = NODE_JUMP;
					continue;
				}
				hum_remove_link(a, l);
				removed++;
				continue;
			}
			float extra;
			int type = hum_phys_type(&ph, &extra);
			if (type == NODE_MOVE) walk++;
			else if (type == NODE_JUMP) jump++;
			else drop++;
			nodes[a].links[l].targetNodeType = type;
			nodes[a].links[l].cost += extra;
		}
	}

	Com_Printf("%s INFO: %s: %d ground links simulated: %d walk, %d jump, %d drop; %d rejected (%d wall above jump reach, %d drop too deep, %d wrong level, %d steep, %d no floor, %d lava, %d in solid), %d human-traversed kept\n",
		__func__, level.mapname, checked, walk, jump, drop, removed, reasons[PH_WALL], reasons[PH_DEEP], reasons[PH_LEVEL], reasons[PH_STEEP], reasons[PH_VOID],
		reasons[PH_LAVA], reasons[PH_SOLID], kept_human);

	// 2. Close gaps: a node that cannot reach a nearby node gets the physical
	// link to it if one exists (stairs the autogen trace missed, jumps up to
	// ledges, drops off balconies). Directed: each direction is simulated.
	int cand = 0, no_room = 0;
	for (int a = 0; a < numnodes; a++)
	{
		if (!nodes[a].inuse || nodes[a].type == NODE_WATER || nodes[a].num_links >= 16) continue;
		int best[3] = { INVALID, INVALID, INVALID }; float bestd[3] = { 1e9f, 1e9f, 1e9f };
		const byte *reach = BOTLIB_NAV_ReachableFrom(a);
		if (!reach) continue;
		for (int b = 0; b < numnodes; b++)
		{
			if (b == a || reach[b] || !nodes[b].inuse || nodes[b].type == NODE_WATER) continue;
			float dz = nodes[b].origin[2] - nodes[a].origin[2];
			if (dz > HUM_JUMP_LIP_HUMAN || dz < -HUM_FALL_MAX) continue;
			float d = VectorDistanceXY(nodes[a].origin, nodes[b].origin);
			if (d > 160.f) continue;
			d += fabsf(dz) * 0.5f;
			for (int k = 0; k < 3; k++)
				if (d < bestd[k])
				{
					for (int m = 2; m > k; m--) { best[m] = best[m - 1]; bestd[m] = bestd[m - 1]; }
					best[k] = b; bestd[k] = d;
					break;
				}
		}
		int made = 0;
		for (int k = 0; k < 3 && made < 2; k++)
		{
			int b = best[k];
			if (b == INVALID) break;
			cand++;
			hum_phys_t ph;
			if (hum_phys_sim(nodes[a].origin, nodes[b].origin, HUM_JUMP_LIP, &ph) != PH_OK) continue;
			float extra;
			int type = hum_phys_type(&ph, &extra);
			if (nodes[a].num_links + 1 >= MAXLINKS) { no_room++; break; }
			if (BOTLIB_AddNodeLink(a, b, type, true))
			{
				nodes[a].links[nodes[a].num_links - 1].cost += extra;
				added++;
				made++;
				reach = BOTLIB_NAV_ReachableFrom(a); // the new link may have opened more
				if (!reach) break;
				// later candidates may now be reachable
				for (int m = k + 1; m < 3; m++) if (best[m] != INVALID && reach[best[m]]) best[m] = INVALID;
			}
		}
	}
	Com_Printf("%s INFO: %s: gap closing: %d candidate pairs, %d physical links added (%d nodes out of link slots); %u ms\n", __func__, level.mapname, cand, added, no_room, hum_ms() - t0);

	hum_water_links();
}

// ---------------------------------------------------------------------------
// Water. A water->land link means "swim to this bank point and leave the
// water", and pmove (PM_CheckSpecialMovement) only lets you out of water when
//   waterlevel == 2 (waist deep: surface within feet+23 .. feet+46),
//   the point 30 u ahead (view yaw) at origin+4 is solid, and
//   the point 30 u ahead at origin+20 is empty (no solid, no water),
// which is a bank lip no higher than ~20 u above the swim origin. Autogen
// linked water nodes to any land node a trace could see, so most such links
// cannot be executed (cliff2: bots swim at the bank forever). Here every
// water->land link is checked: a pure wade out (sloping floor) is kept, the
// rest are dropped, and exit nodes are added at bank points where the
// waterjump check passes, preferably where humans left the water.
// ---------------------------------------------------------------------------
#define HUM_MAX_WATER_EXITS 128
#define HUM_WATER_SWIM_COST 3.f		// Q3 prices swimming ~3x walking
#define HUM_WATERJUMP_COST  100.f	// start cost of the climb-out

static float hum_water_surface(const vec3_t org)
{
	for (float dz = 0; dz <= 320.f; dz += 4.f)
	{
		int c = gi.pointcontents(tv(org[0], org[1], org[2] + dz));
		if (c & CONTENTS_SOLID) return -1e9f;
		if (!(c & MASK_WATER)) return org[2] + dz - 2.f;
	}
	return -1e9f;
}

static int hum_pc(const vec3_t p, float dz)
{
	return gi.pointcontents(tv(p[0], p[1], p[2] + dz));
}

// Swim from a column at the water surface along dir; true if the first bank
// hit satisfies the waterjump check. swim_out is the swim origin, land_out the
// standing origin on the bank top.
static qboolean hum_waterjump_at(const vec3_t col, float surface, float depth, const vec3_t dir, vec3_t swim_out, vec3_t land_out)
{
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	vec3_t start = { col[0], col[1], surface - depth }, end, spot;
	VectorMA(start, 192.f, dir, end);
	trace_t tr = gi.trace(start, (float *)mins, (float *)maxs, end, NULL, MASK_PLAYERSOLID);
	if (tr.startsolid || tr.fraction == 1.0f) return false;
	vec3_t P;
	VectorCopy(tr.endpos, P);
	// waterlevel 2 at P
	if (!(hum_pc(P, -23) & MASK_WATER) || !(hum_pc(P, -1) & MASK_WATER) || (hum_pc(P, 22) & MASK_WATER)) return false;
	if (hum_pc(P, 0) & (CONTENTS_LAVA | CONTENTS_SLIME)) return false;
	// the two pmove probes
	VectorMA(P, 30.f, dir, spot);
	if (!(gi.pointcontents(tv(spot[0], spot[1], P[2] + 4)) & CONTENTS_SOLID)) return false;
	if (gi.pointcontents(tv(spot[0], spot[1], P[2] + 20))) return false;
	// headroom for the hop and a dry standing spot on the bank
	trace_t ht = gi.trace(P, (float *)mins, (float *)maxs, tv(P[0], P[1], P[2] + 56), NULL, MASK_PLAYERSOLID);
	if (ht.startsolid || ht.fraction < 1.0f) return false;
	vec3_t q;
	VectorMA(P, 46.f, dir, q);
	trace_t lt = gi.trace(tv(q[0], q[1], P[2] + 60), (float *)mins, (float *)maxs, tv(q[0], q[1], P[2] - 8), NULL, MASK_PLAYERSOLID);
	if (lt.startsolid || lt.allsolid || lt.fraction == 1.0f || lt.plane.normal[2] < 0.7f) return false;
	float rise = lt.endpos[2] - P[2];
	if (rise < 24.f || rise > 48.f) return false;
	if (hum_pc(lt.endpos, -20) & MASK_WATER) return false;
	VectorCopy(P, swim_out);
	VectorCopy(lt.endpos, land_out);
	return true;
}

// A swimmer's waist (origin) is between 1 and 22 u under the surface at waterlevel 2; the bank lip the
// pmove probes (+4 solid, +20 empty) only lines up for some of those depths
static qboolean hum_waterjump_exit(const vec3_t col, float surface, const vec3_t dir, vec3_t swim_out, vec3_t land_out)
{
	static const float depths[] = { 8.f, 4.f, 12.f, 16.f, 20.f };
	for (int i = 0; i < 5; i++)
		if (hum_waterjump_at(col, surface, depths[i], dir, swim_out, land_out)) return true;
	return false;
}

// Swim from a column toward dir over a floor that rises out of the water at a
// walkable slope (16 u steps within a step height, floor normal >= 0.7): a bank
// that needs no waterjump. swim_out is where the slope starts (a swimmer's
// stair-stepping takes over from there), land_out the first dry floor.
static qboolean hum_wade_exit(const vec3_t col, float surface, const vec3_t dir, vec3_t swim_out, vec3_t land_out)
{
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	vec3_t fl[40];
	int n = 0, land = -1;
	for (float t = 8.f; t <= 320.f && n < 40; t += 8.f, n++)
	{
		vec3_t q = { col[0] + dir[0] * t, col[1] + dir[1] * t, surface + 8.f };
		trace_t tr = gi.trace(q, (float *)mins, (float *)maxs, tv(q[0], q[1], q[2] - 600.f), NULL, MASK_PLAYERSOLID);
		if (tr.startsolid || tr.allsolid || tr.fraction == 1.0f || tr.plane.normal[2] < 0.7f) return false;
		VectorCopy(tr.endpos, fl[n]);
		if (gi.pointcontents(fl[n]) & (CONTENTS_LAVA | CONTENTS_SLIME)) return false;
		if (!(gi.pointcontents(fl[n]) & MASK_WATER) && !(gi.pointcontents(tv(fl[n][0], fl[n][1], fl[n][2] + 24.f)) & MASK_WATER))
		{
			land = n;
			break;
		}
	}
	if (land < 1) return false;
	int j = land;
	while (j > 0 && fabsf(fl[j][2] - fl[j - 1][2]) <= 8.f + 2.f && fl[j][2] >= fl[j - 1][2] - 1.f)	// rising
	{
		j--;
		if (surface - fl[j][2] >= 46.f) break;	// deep enough to swim to
	}
	if (j == land) return false;
	if (surface - fl[j][2] < 46.f && j > 0) return false;	// the slope stops short of deep water: a ledge, not a ramp
	for (int k = j; k < land; k++)
		if (fabsf(fl[k + 1][2] - fl[k][2]) > STEPSIZE) return false;
	VectorCopy(fl[j], swim_out);
	VectorCopy(fl[land], land_out);
	return true;
}

// Up to 4 water nodes within a clear swim of p, nearest first
static void hum_nearest_water(const vec3_t p, int wn[4])
{
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	float wd[4] = { 1e9f, 1e9f, 1e9f, 1e9f };
	for (int k = 0; k < 4; k++) wn[k] = INVALID;
	for (int pass = 0; pass < 2 && wn[0] == INVALID; pass++)
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type != NODE_WATER) continue;
		float d = VectorDistance(nodes[i].origin, (float *)p);
		if (d > (pass ? 480.f : 200.f)) continue;
		trace_t tr = gi.trace(nodes[i].origin, (float *)mins, (float *)maxs, p, NULL, MASK_PLAYERSOLID);
		if (tr.fraction < 1.0f || tr.startsolid) continue;
		for (int k = 0; k < 4; k++)
			if (d < wd[k]) { for (int m = 3; m > k; m--) { wn[m] = wn[m - 1]; wd[m] = wd[m - 1]; } wn[k] = i; wd[k] = d; break; }
	}
}

static int hum_water_exit_dedup[HUM_MAX_WATER_EXITS][3];
static int hum_water_exit_land[HUM_MAX_WATER_EXITS];
static int hum_water_exit_count = 0;

// Creates the exit: a swim node at the bank, a land node on it (or an existing
// one), links into the water graph and onto land. Returns true if made.
static qboolean hum_make_water_exit(const vec3_t swim, const vec3_t land)
{
	const vec3_t up = { 0, 0, 1 };
	if (hum_water_exit_count >= HUM_MAX_WATER_EXITS || numnodes >= MAX_PNODES - 64) return false;
	for (int i = 0; i < hum_water_exit_count; i++)
		if (fabsf(hum_water_exit_dedup[i][0] - swim[0]) < 56.f && fabsf(hum_water_exit_dedup[i][1] - swim[1]) < 56.f && fabsf(hum_water_exit_dedup[i][2] - swim[2]) < 40.f)
			return false;

	int wn[4];
	hum_nearest_water(swim, wn);
	if (wn[0] == INVALID) return false;

	// Land node: reuse one at the landing spot, else add one and connect it
	int ln = INVALID;
	for (int i = 0; i < numnodes; i++)
		if (nodes[i].inuse && nodes[i].type != NODE_WATER && VectorDistanceXY(nodes[i].origin, (float *)land) < 40.f && fabsf(nodes[i].origin[2] - land[2]) < 20.f)
			{ ln = i; break; }
	qboolean new_land = false;
	if (ln == INVALID)
	{
		int near[4] = { INVALID, INVALID, INVALID, INVALID }; float nd[4] = { 1e9f, 1e9f, 1e9f, 1e9f };
		for (int i = 0; i < numnodes; i++)
		{
			if (!nodes[i].inuse || nodes[i].type == NODE_WATER) continue;
			float d = VectorDistance(nodes[i].origin, (float *)land);
			if (d > 160.f || nodes[i].num_links + 1 >= MAXLINKS) continue;
			hum_phys_t ph;
			if (hum_phys_sim(land, nodes[i].origin, HUM_JUMP_LIP, &ph) != PH_OK || ph.lip > 0 || ph.fall > 0) continue;
			for (int k = 0; k < 4; k++)
				if (d < nd[k]) { for (int m = 3; m > k; m--) { near[m] = near[m - 1]; nd[m] = nd[m - 1]; } near[k] = i; nd[k] = d; break; }
		}
		if (near[0] == INVALID) return false;
		ln = BOTLIB_AddNode((float *)land, (float *)up, NODE_MOVE);
		if (ln == INVALID) return false;
		new_land = true;
		for (int k = 0; k < 4 && near[k] != INVALID; k++)
		{
			BOTLIB_AddNodeLink(ln, near[k], NODE_MOVE, true);
			hum_phys_t ph;
			if (hum_phys_sim(nodes[near[k]].origin, land, HUM_JUMP_LIP, &ph) == PH_OK && ph.lip == 0 && ph.fall == 0)
				BOTLIB_AddNodeLink(near[k], ln, NODE_MOVE, true);
		}
	}
	int en = BOTLIB_AddNode((float *)swim, (float *)up, NODE_WATER);
	if (en == INVALID) return false;
	for (int k = 0; k < 4 && wn[k] != INVALID; k++)
	{
		if (BOTLIB_AddNodeLink(wn[k], en, NODE_WATER, true)) nodes[wn[k]].links[nodes[wn[k]].num_links - 1].cost *= HUM_WATER_SWIM_COST;
		if (BOTLIB_AddNodeLink(en, wn[k], NODE_WATER, true)) nodes[en].links[nodes[en].num_links - 1].cost *= HUM_WATER_SWIM_COST;
	}
	if (BOTLIB_AddNodeLink(en, ln, NODE_MOVE, true))
		nodes[en].links[nodes[en].num_links - 1].cost += HUM_WATERJUMP_COST;
	if (BOTLIB_AddNodeLink(ln, en, NODE_MOVE, true)) // back in: a deliberate drop, priced like one
		nodes[ln].links[nodes[ln].num_links - 1].cost = (nodes[ln].links[nodes[ln].num_links - 1].cost + 150.f) * 8.f;
	hum_water_exit_dedup[hum_water_exit_count][0] = (int)swim[0];
	hum_water_exit_dedup[hum_water_exit_count][1] = (int)swim[1];
	hum_water_exit_dedup[hum_water_exit_count][2] = (int)swim[2];
	hum_water_exit_land[hum_water_exit_count] = ln;
	hum_water_exit_count++;
	(void)new_land;
	return true;
}

// Land -> water drop links. A drop is fine when it lands deep in water (no fall
// damage, see hum_wet_deep), so every land node with a walkable way into a
// water node gets that link, priced like the other deliberate ways in; humans'
// own splashdowns come first. Returns the links added.
static int hum_water_drops(int *human)
{
	int added = 0;
	*human = 0;
	for (int i = 0; i < hum_num_edges; i++)
	{
		const hum_edge_t *e = &hum_edges[i];
		vec3_t ca = { (e->ax + 0.5f) * hum_cellsize, (e->ay + 0.5f) * hum_cellsize, (e->az + 0.5f) * hum_cellsize };
		vec3_t cb = { (e->bx + 0.5f) * hum_cellsize, (e->by + 0.5f) * hum_cellsize, (e->bz + 0.5f) * hum_cellsize };
		if ((gi.pointcontents(ca) & MASK_WATER) || !(gi.pointcontents(cb) & MASK_WATER)) continue;
		int na[6], nb[6], cna = hum_nodes_in_cell(e->ax, e->ay, e->az, na, 6), cnb = hum_nodes_in_cell(e->bx, e->by, e->bz, nb, 6);
		qboolean done = false;
		for (int x = 0; x < cna && !done; x++)
			for (int y = 0; y < cnb && !done; y++)
			{
				int a = na[x], b = nb[y];
				if (nodes[a].type == NODE_WATER || nodes[b].type != NODE_WATER || nodes[a].num_links + 1 >= MAXLINKS) continue;
				if (hum_link_exists(a, b)) { done = true; break; }
				hum_phys_t ph;
				if (hum_phys_sim(nodes[a].origin, nodes[b].origin, HUM_JUMP_LIP_HUMAN, &ph) != PH_OK || !ph.wet || ph.lip > 0) continue;
				if (BOTLIB_AddNodeLink(a, b, NODE_MOVE, true))
				{
					nodes[a].links[nodes[a].num_links - 1].cost = (nodes[a].links[nodes[a].num_links - 1].cost + 150.f) * 8.f;
					added++; (*human)++;
					done = true;
				}
			}
	}
	for (int a = 0; a < numnodes; a++)
	{
		if (!nodes[a].inuse || nodes[a].type == NODE_LADDER || nodes[a].num_links + 1 >= MAXLINKS) continue;
		qboolean has = false;
		int best = INVALID; float bd = 1e9f;
		if (nodes[a].type == NODE_WATER)
		{
			// a shelf node standing on the floor can walk off its edge into deeper water
			const vec3_t mn = { -16, -16, -24 }, mx = { 16, 16, 32 };
			trace_t ft = gi.trace(nodes[a].origin, (float *)mn, (float *)mx, tv(nodes[a].origin[0], nodes[a].origin[1], nodes[a].origin[2] - 10.f), NULL, MASK_PLAYERSOLID);
			if (ft.fraction == 1.0f || ft.startsolid) continue;
		}
		for (int l = 0; l < nodes[a].num_links && !has; l++)
			if (nodes[a].type != NODE_WATER && nodes[a].links[l].targetNode >= 0 && nodes[a].links[l].targetNode < numnodes && nodes[nodes[a].links[l].targetNode].type == NODE_WATER) has = true;
		if (has) continue;
		for (int w = 0; w < numnodes; w++)
		{
			if (w == a || !nodes[w].inuse || nodes[w].type != NODE_WATER) continue;
			float dz = nodes[w].origin[2] - nodes[a].origin[2], d = VectorDistanceXY(nodes[a].origin, nodes[w].origin);
			if (d > 128.f || dz > -(STEPSIZE + 8.f) || dz < -480.f) continue;
			if (d < bd) { bd = d; best = w; }
		}
		hum_phys_t ph;
		if (best == INVALID || hum_phys_sim(nodes[a].origin, nodes[best].origin, HUM_JUMP_LIP, &ph) != PH_OK || !ph.wet || ph.lip > 0) continue;
		if (BOTLIB_AddNodeLink(a, best, NODE_MOVE, true))
		{
			nodes[a].links[nodes[a].num_links - 1].cost = (nodes[a].links[nodes[a].num_links - 1].cost + 150.f) * 8.f;
			added++;
		}
	}
	return added;
}

// Land links into water that cannot reach land again: a pool walled in above the swimmers (cliff2's
// pocket under the rim) is a trap, so no route should drop into it
static int hum_water_unlink_traps(void)
{
	byte *ok = calloc(numnodes + 1, 1);
	int removed = 0;
	for (int i = 0; i < numnodes; i++) if (nodes[i].inuse && nodes[i].type != NODE_WATER) ok[i] = 1;
	for (qboolean changed = true; changed;)
	{
		changed = false;
		for (int i = 0; i < numnodes; i++)
		{
			if (ok[i] || !nodes[i].inuse) continue;
			for (int l = 0; l < nodes[i].num_links; l++)
			{
				int t = nodes[i].links[l].targetNode;
				if (t >= 0 && t < numnodes && ok[t]) { ok[i] = 1; changed = true; break; }
			}
		}
	}
	for (int a = 0; a < numnodes; a++)
	{
		if (!nodes[a].inuse || !ok[a]) continue;
		for (int l = nodes[a].num_links - 1; l >= 0; l--)
		{
			int t = nodes[a].links[l].targetNode;
			if (t >= 0 && t < numnodes && nodes[t].inuse && nodes[t].type == NODE_WATER && !ok[t]) { hum_remove_link(a, l); removed++; }
		}
	}
	// a node left with no way out is a trap for any bot sent to it
	for (int a = 0; a < numnodes; a++)
	{
		if (!nodes[a].inuse || nodes[a].num_links || nodes[a].type == NODE_SPAWNPOINT) continue;
		nodes[a].inuse = false;
		removed++;
	}
	free(ok);
	return removed;
}

static void hum_water_links(void)
{
	int nwater = 0, wet_before = 0, removed = 0, kept_wade = 0, priced_in = 0, swim_priced = 0;
	int exits = 0, human_exits = 0, new_nodes_before = numnodes;
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	(void)mins; (void)maxs;
	hum_water_exit_count = 0;

	for (int i = 0; i < numnodes; i++)
		if (nodes[i].inuse && nodes[i].type == NODE_WATER) nwater++;
	if (!nwater)
		return;

	// 1. Water -> land links: keep pure wades (a floor that walks out), drop the rest.
	// Land -> water links price the drop; swimming costs ~3x walking.
	for (int a = 0; a < numnodes; a++)
	{
		if (!nodes[a].inuse) continue;
		for (int l = nodes[a].num_links - 1; l >= 0; l--)
		{
			int b = nodes[a].links[l].targetNode;
			if (b == INVALID || b >= numnodes || !nodes[b].inuse) continue;
			if (nodes[a].type == NODE_WATER && nodes[b].type != NODE_WATER)
			{
				wet_before++;
				hum_phys_t ph;
				if (hum_phys_sim(nodes[a].origin, nodes[b].origin, HUM_JUMP_LIP, &ph) == PH_OK && ph.lip == 0 && ph.fall == 0) { kept_wade++; continue; }
				hum_remove_link(a, l);
				removed++;
			}
			else if (nodes[a].type == NODE_WATER)
			{
				nodes[a].links[l].cost *= HUM_WATER_SWIM_COST;
				swim_priced++;
			}
			else if (nodes[b].type == NODE_WATER)
			{
				float drop = nodes[a].origin[2] - nodes[b].origin[2];
				nodes[a].links[l].cost = (nodes[a].links[l].cost + (drop > 0 ? drop * 0.5f : 0)) * HUM_WATER_SWIM_COST;
				priced_in++;
			}
		}
	}

	int drops_human = 0, drops = hum_load_cells() ? hum_water_drops(&drops_human) : 0;

	// 2. Exit nodes where humans left the water, then wherever a bank passes the check
	for (int i = 0; i < hum_num_edges && exits < HUM_MAX_WATER_EXITS; i++)
	{
		const hum_edge_t *e = &hum_edges[i];
		if (e->count < 2) continue;
		vec3_t ca = { (e->ax + 0.5f) * hum_cellsize, (e->ay + 0.5f) * hum_cellsize, (e->az + 0.5f) * hum_cellsize };
		vec3_t cb = { (e->bx + 0.5f) * hum_cellsize, (e->by + 0.5f) * hum_cellsize, (e->bz + 0.5f) * hum_cellsize };
		if (!(gi.pointcontents(ca) & MASK_WATER) || (gi.pointcontents(cb) & MASK_WATER)) continue;
		if (gi.pointcontents(ca) & (CONTENTS_LAVA | CONTENTS_SLIME)) continue;
		float surface = hum_water_surface(ca);
		if (surface < -1e8f) continue;
		vec3_t dir0 = { cb[0] - ca[0], cb[1] - ca[1], 0 };
		// a straight-up edge (bank within one cell column) has no heading: try every direction
		qboolean vertical = VectorNormalize(dir0) < 1.f;
		float base = vertical ? 0.f : atan2f(dir0[1], dir0[0]);
		// the cell centre can sit inside the bank: try the cell's other columns too
		qboolean made = false;
		for (int o = 0; o < 9 && !made; o++)
		{
			vec3_t col = { ca[0] + ((o % 3) - 1) * 24.f, ca[1] + ((o / 3) - 1) * 24.f, ca[2] };
			if (!(gi.pointcontents(col) & MASK_WATER)) continue;
			for (int k = 0; k < (vertical ? 16 : 5) && !made; k++)
			{
				float ang = vertical ? k * (6.2831853f / 16.f) : base + ((k + 1) / 2) * (k & 1 ? 1 : -1) * 0.39f; // 0, +22, -22, +45, -45 degrees
				vec3_t dir = { cosf(ang), sinf(ang), 0 }, swim, land;
				if ((hum_waterjump_exit(col, surface, dir, swim, land) || hum_wade_exit(col, surface, dir, swim, land)) && hum_make_water_exit(swim, land))
				{
					exits++; human_exits++;
					made = true;
				}
			}
		}
	}
	for (int w = 0; w < new_nodes_before && exits < HUM_MAX_WATER_EXITS; w++)
	{
		if (!nodes[w].inuse || nodes[w].type != NODE_WATER) continue;
		if (gi.pointcontents(nodes[w].origin) & (CONTENTS_LAVA | CONTENTS_SLIME)) continue;
		float surface = hum_water_surface(nodes[w].origin);
		if (surface < -1e8f) continue;
		int made = 0;
		for (int k = 0; k < 16 && made < 2; k++)
		{
			float ang = k * (6.2831853f / 16.f);
			vec3_t dir = { cosf(ang), sinf(ang), 0 }, swim, land;
			if ((hum_waterjump_exit(nodes[w].origin, surface, dir, swim, land) || hum_wade_exit(nodes[w].origin, surface, dir, swim, land)) && hum_make_water_exit(swim, land))
			{
				exits++; made++;
			}
		}
	}

	int traps = hum_water_unlink_traps();
	if (traps) BOTLIB_NAV_GraphChanged();
	if (bot_debug->value) Com_Printf("%s INFO: %s: %d links into water pockets with no way out removed\n", __func__, level.mapname, traps);

	int stuck_water = 0;
	for (int w = 0; w < numnodes; w++)
	{
		if (!nodes[w].inuse || nodes[w].type != NODE_WATER) continue;
		const byte *r = BOTLIB_NAV_ReachableFrom(w);
		qboolean out = false;
		for (int i = 0; r && i < numnodes && !out; i++)
			if (r[i] && nodes[i].inuse && nodes[i].type != NODE_WATER) out = true;
		if (!out)
		{
			stuck_water++;
			if (bot_debug->value > 1) Com_Printf("   no route to land from water node %d [%.0f %.0f %.0f] surface %.0f, %d links\n", w, nodes[w].origin[0], nodes[w].origin[1], nodes[w].origin[2], hum_water_surface(nodes[w].origin), nodes[w].num_links);
		}
	}
	Com_Printf("%s INFO: %s: %d of %d water nodes have no route to land\n", __func__, level.mapname, stuck_water, nwater);
	Com_Printf("%s INFO: %s: water: %d water nodes; %d water->land links checked: %d wade-outs kept, %d removed (no waterjump possible); %d waterjump exits added (%d at human exit points, %d nodes added); %d swim links and %d land->water links priced; %d drop-into-water links added (%d at human splashdowns)\n",
		__func__, level.mapname, nwater, wet_before, kept_wade, removed, exits, human_exits, numnodes - new_nodes_before, swim_priced, priced_in, drops, drops_human);
}

// ---------------------------------------------------------------------------
// Ladders. A ladder is made of CONTENTS_LADDER brushes (rungs, solid too); pmove
// treats a player whose hull touches one (2 u ahead of the view yaw) as on it and
// climbs on pitch/forward or upmove. The movement code (BOTLIB_Wander) climbs a
// chain of NODE_LADDER nodes with MOVEUP/MOVEDOWN, so per ladder:
//   a node every HUM_LADDER_STEP up the climb line, hull against the rungs,
//   the foot node at the floor and the top node at the lip,
// the ends joined to ground nodes in front of / over the top (existing or new).
// ---------------------------------------------------------------------------
#define HUM_LADDER_MAX      512
#define HUM_LADDER_STEP     32.f	// node spacing up the climb
#define HUM_LADDER_COST     1.6f	// climbing cost vs walking the same distance

enum { LAD_OK, LAD_SHORT, LAD_NOFLOOR, LAD_NOTOP, LAD_NOCONN, LAD_NR };

// Ground node at pos (an existing one in reach, else a new one) joined to the
// ladder node: gin = link type into the ladder node, gout = type back out
static qboolean hum_ladder_ground(const vec3_t pos, int ladder, int gin, int gout)
{
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	vec3_t up = { 0, 0, 1 };
	int g = INVALID;
	float best = 1e9f;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type == NODE_WATER || nodes[i].type == NODE_LADDER) continue;
		if (VectorDistanceXY(nodes[i].origin, (float *)pos) > 56.f || fabsf(nodes[i].origin[2] - pos[2]) > 20.f || nodes[i].num_links + 1 >= MAXLINKS) continue;
		float d = VectorDistance(nodes[i].origin, (float *)pos);
		if (d >= best) continue;
		trace_t tr = gi.trace(nodes[i].origin, (float *)mins, (float *)maxs, (float *)pos, NULL, MASK_PLAYERSOLID);
		if (tr.fraction < 1.0f || tr.startsolid) continue;
		best = d; g = i;
	}
	if (g == INVALID && (gi.pointcontents((float *)pos) & MASK_WATER))
	{
		// a ladder rising out of a river: the foot joins the swim nodes
		int wn[4];
		hum_nearest_water(pos, wn);
		for (int k = 0; k < 4 && wn[k] != INVALID; k++)
		{
			if (BOTLIB_AddNodeLink(wn[k], ladder, NODE_WATER, true)) nodes[wn[k]].links[nodes[wn[k]].num_links - 1].cost *= HUM_WATER_SWIM_COST;
			if (BOTLIB_AddNodeLink(ladder, wn[k], NODE_WATER, true)) nodes[ladder].links[nodes[ladder].num_links - 1].cost *= HUM_WATER_SWIM_COST;
		}
		return wn[0] != INVALID;
	}
	if (g == INVALID)
	{
		int near[3] = { INVALID, INVALID, INVALID }; float nd[3] = { 1e9f, 1e9f, 1e9f };
		for (int i = 0; i < numnodes; i++)
		{
			if (!nodes[i].inuse || nodes[i].type == NODE_WATER || nodes[i].type == NODE_LADDER) continue;
			float d = VectorDistance(nodes[i].origin, (float *)pos);
			if (d > 160.f || nodes[i].num_links + 1 >= MAXLINKS) continue;
			hum_phys_t ph;
			if (hum_phys_sim(pos, nodes[i].origin, HUM_JUMP_LIP, &ph) != PH_OK || ph.lip > 0) continue; // a drop off a landing is fine
			for (int k = 0; k < 3; k++)
				if (d < nd[k]) { for (int m = 2; m > k; m--) { near[m] = near[m - 1]; nd[m] = nd[m - 1]; } near[k] = i; nd[k] = d; break; }
		}
		if (near[0] == INVALID || numnodes >= MAX_PNODES - 8) return false;
		g = BOTLIB_AddNode((float *)pos, up, NODE_MOVE);
		if (g == INVALID) return false;
		for (int k = 0; k < 3 && near[k] != INVALID; k++)
		{
			hum_phys_t ph;
			float extra;
			if (hum_phys_sim(pos, nodes[near[k]].origin, HUM_JUMP_LIP, &ph) == PH_OK && BOTLIB_AddNodeLink(g, near[k], hum_phys_type(&ph, &extra), true))
				nodes[g].links[nodes[g].num_links - 1].cost += extra;
			if (hum_phys_sim(nodes[near[k]].origin, pos, HUM_JUMP_LIP, &ph) == PH_OK && ph.lip == 0 && ph.fall == 0)
				BOTLIB_AddNodeLink(near[k], g, NODE_MOVE, true);
		}
	}
	BOTLIB_AddNodeLink(g, ladder, gin, true);
	BOTLIB_AddNodeLink(ladder, g, gout, true);
	return true;
}

// Is the hull at (p.xy, z) touching the ladder 2 u toward -s (what pmove tests)?
// -1: inside solid. The mask includes the solids: the engine only reports a
// ladder brush by leaf contents, and ladder rungs are solid brushes.
static int hum_ladder_contact(const vec3_t p, const vec3_t s, float z)
{
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	vec3_t a = { p[0], p[1], z }, b = { p[0] - s[0] * 2.f, p[1] - s[1] * 2.f, z };
	trace_t tr = gi.trace(a, (float *)mins, (float *)maxs, a, NULL, MASK_PLAYERSOLID); // position test: a swept trace can miss being inside a brush
	if (tr.startsolid) return -1;
	tr = gi.trace(a, (float *)mins, (float *)maxs, b, NULL, MASK_PLAYERSOLID | CONTENTS_LADDER);
	if (tr.startsolid) return -1;
	return tr.fraction < 1.0f && (tr.contents & CONTENTS_LADDER) ? 1 : 0;
}

// Climb range at P (origin heights where the hull still touches the ladder)
static void hum_ladder_scan(const vec3_t P, const vec3_t s, float *zbot, float *ztop)
{
	*zbot = *ztop = P[2];
	for (int dir = 1; dir >= -1; dir -= 2)
	{
		int gap = 0;
		float last = P[2];
		for (float z = P[2]; z > P[2] - 512.f && z < P[2] + 512.f && gap < 16; z += dir * 4.f)
		{
			int c = hum_ladder_contact(P, s, z);
			if (c < 0) break;
			if (c) { last = z; gap = 0; }
			else gap += 4;
		}
		if (dir > 0) *ztop = last; else *zbot = last;
	}
}

// How wide the contact is along the face: the real front of a ladder (rung
// faces) is wider than the sides of its rungs and rails
static float hum_ladder_width(const vec3_t P, const vec3_t s)
{
	vec3_t q;
	float w = 0;
	for (int dir = 1; dir >= -1; dir -= 2)
		for (float o = 4.f; o <= 64.f; o += 4.f)
		{
			VectorSet(q, P[0] + s[1] * o * dir, P[1] + s[0] * o * dir, P[2]);
			if (hum_ladder_contact(q, s, P[2]) != 1) break;
			w += 4.f;
		}
	return w;
}

// One ladder: the hull stands at P on the open side s (a unit axis) against the
// rungs. Find its climb range, place the node pair and join them to the graph
static float hum_ladder_pin_z = -1e9f;	// set: the stretch above a chain already standing, on exactly this line, joined to that chain

static int hum_ladder_make(const vec3_t P0, const vec3_t s, vec3_t range, int nodes_at_start_)
{
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	vec3_t a, b, down, gfront, up_node, gtop, P;
	const qboolean pin = hum_ladder_pin_z > -1e8f;

	// Slide along the face to where the hull climbs the longest stretch: a wall or
	// ledge at the foot can block the hull at the probe point (gangsta)
	float zbot, ztop;
	VectorCopy(P0, P);
	hum_ladder_scan(P, s, &zbot, &ztop);
	for (int k = 1; k < 5 && !pin; k++)
	{
		float off = (k & 1 ? 8.f : -8.f) * ((k + 1) / 2), zb, zt;
		vec3_t q = { P0[0] + s[1] * off, P0[1] + s[0] * off, P0[2] };
		if (hum_ladder_contact(q, s, P0[2]) != 1) continue;
		hum_ladder_scan(q, s, &zb, &zt);
		if (zt - zb > ztop - zbot + 16.f) { VectorCopy(q, P); zbot = zb; ztop = zt; }
	}

	// A post narrower than the hull (gangsta, 8 u) is only touched near its middle:
	// stand where the full climb is reachable, closest to the middle of the contact span
	if (pin && zbot < hum_ladder_pin_z) zbot = hum_ladder_pin_z;
	if (ztop - zbot >= 48.f && !pin)
	{
		float lo = 0, hi = 0, bestoff = 0, bestlen = ztop - zbot, mid;
		for (int dir = 1; dir >= -1; dir -= 2)
			for (float o = 2.f; o <= 64.f; o += 2.f)
			{
				vec3_t q = { P[0] + s[1] * o * dir, P[1] + s[0] * o * dir, P[2] };
				if (hum_ladder_contact(q, s, P[2]) != 1) break;
				if (dir > 0) hi = o; else lo = -o;
			}
		mid = (lo + hi) * 0.5f;
		for (float off = lo; off <= hi; off += 2.f)
		{
			vec3_t c = { P[0] + s[1] * off, P[1] + s[0] * off, P[2] }; // a ladder face is a stripe along x or y
			float zb, zt;
			if (hum_ladder_contact(c, s, P[2]) != 1) continue;
			hum_ladder_scan(c, s, &zb, &zt);
			if (zt - zb > bestlen + 4.f || (zt - zb >= bestlen - 4.f && fabsf(off - mid) < fabsf(bestoff - mid)))
			{
				bestlen = zt - zb; bestoff = off;
			}
		}
		if (bestoff != 0)
		{
			vec3_t c = { P[0] + s[1] * bestoff, P[1] + s[0] * bestoff, P[2] };
			float zb, zt;
			hum_ladder_scan(c, s, &zb, &zt);
			VectorCopy(c, P); zbot = zb; ztop = zt;
		}
	}
	range[0] = zbot;
	range[1] = ztop;
	if (ztop - zbot < 48.f) return LAD_SHORT;

	// Foot: floor under the climb line, and a ground spot in front of it
	VectorSet(a, P[0], P[1], zbot + 8.f);
	VectorSet(b, P[0], P[1], zbot - 72.f);
	trace_t tr = gi.trace(a, (float *)mins, (float *)maxs, b, NULL, MASK_PLAYERSOLID);
	int jump_from = INVALID, pin_node = INVALID;
	if (pin)
	{
		// the rungs continue from a chain below: join to its nearest node
		float best = 1e9f;
		VectorSet(down, P[0], P[1], zbot);
		for (int i = 0; i < numnodes; i++)
		{
			if (!nodes[i].inuse || nodes[i].type != NODE_LADDER || nodes[i].num_links + 1 >= MAXLINKS) continue;
			float d = VectorDistance(nodes[i].origin, down);
			if (d < best && d < 72.f) { best = d; pin_node = i; }
		}
		if (pin_node == INVALID) return LAD_NOFLOOR;
	}
	else if (tr.startsolid || tr.fraction == 1.0f || tr.plane.normal[2] < 0.7f)
	{
		// A ladder with no floor under it (cloud2: a cube's face across a gap): the way on is a jump from
		// a platform in front of it, at about the height the rungs start
		float best = 1e9f;
		for (int i = 0; i < numnodes; i++)
		{
			if (!nodes[i].inuse || nodes[i].type == NODE_WATER || nodes[i].type == NODE_LADDER || nodes[i].num_links + 1 >= MAXLINKS) continue;
			vec3_t d;
			VectorSubtract(nodes[i].origin, P, d);
			float front = d[0] * s[0] + d[1] * s[1], lat = d[0] * s[1] + d[1] * s[0];
			if (front < 24.f || front > 120.f || fabsf(lat) > 40.f || d[2] < -8.f || d[2] > 90.f || front + fabsf(d[2]) >= best) continue;
			vec3_t at = { P[0] + s[0] * 8.f, P[1] + s[1] * 8.f, nodes[i].origin[2] + 16.f };
			trace_t tj = gi.trace(nodes[i].origin, (float *)mins, (float *)maxs, at, NULL, MASK_PLAYERSOLID);
			if (tj.fraction < 1.0f || tj.startsolid) continue;
			best = front + fabsf(d[2]);
			jump_from = i;
		}
		if (jump_from == INVALID) return LAD_NOFLOOR;
		VectorSet(down, P[0], P[1], nodes[jump_from].origin[2] > zbot + 8.f ? nodes[jump_from].origin[2] : zbot + 8.f);
	}
	else
		VectorCopy(tr.endpos, down);
	// Ground in front of the foot; a ladder on a narrow ledge has none, then the foot itself
	VectorCopy(down, gfront);
	for (int k = 0; jump_from == INVALID && !pin && k < 2; k++)
	{
		float dist = k ? 24.f : 40.f;
		VectorSet(a, P[0] + s[0] * dist, P[1] + s[1] * dist, down[2] + 16.f);
		VectorSet(b, a[0], a[1], down[2] - 40.f);
		tr = gi.trace(a, (float *)mins, (float *)maxs, b, NULL, MASK_PLAYERSOLID);
		if (tr.startsolid || tr.fraction == 1.0f || tr.plane.normal[2] < 0.7f) continue;
		VectorCopy(tr.endpos, gfront);
		break;
	}

	// Top: the first floor near the climb's end that can be stepped onto (over
	// the wall behind the rungs, else along the face)
	float offs[6 + 81][2] = { { 40, 0 }, { 56, 0 }, { 0, 40 }, { 0, -40 }, { 0, 56 }, { 0, -56 } }; // { over the wall, along the face }
	int noffs = 6;
	// then every spot around the climb's end, nearest first (a beam or a hooked rail top, tokyo)
	for (int pass = 0; pass < 81; pass++)
	{
		int best = -1;
		float bd = 1e9f;
		for (int g = 0; g < 81; g++)
		{
			float ox = (g % 9 - 4) * 16.f, oy = (g / 9 - 4) * 16.f, d = ox * ox + oy * oy;
			qboolean used = false;
			for (int q = 6; q < noffs && !used; q++) used = offs[q][0] == ox && offs[q][1] == oy;
			if (!used && d > 0 && d < bd) { bd = d; best = g; }
		}
		if (best < 0) break;
		offs[noffs][0] = (best % 9 - 4) * 16.f;
		offs[noffs][1] = (best / 9 - 4) * 16.f;
		noffs++;
	}
	qboolean top = false;
	float top_best = 1e9f;
	// A ladder that runs past a platform (urban2) is left at the platform: retry lower
	for (float zt = ztop; zt >= zbot + 56.f && !top; zt -= 16.f)
	for (int k = 0; k < noffs; k++)
	{
		vec3_t l, u, gl;
		l[0] = P[0] - s[0] * offs[k][0] + s[1] * offs[k][1];
		l[1] = P[1] - s[1] * offs[k][0] + s[0] * offs[k][1];
		l[2] = zt + 56.f;
		// a block beside the landing can clip the hull at the start (cloud2): slide along the face
		vec3_t lb;
		VectorCopy(l, lb);
		for (int q = 0; q < 5; q++)
		{
			float sh = q ? (q & 1 ? 8.f : -8.f) * ((q + 1) / 2) : 0.f;
			l[0] = lb[0] + s[1] * sh;
			l[1] = lb[1] + s[0] * sh;
			VectorCopy(l, b);
			b[2] = zt - 72.f;
			tr = gi.trace(l, (float *)mins, (float *)maxs, b, NULL, MASK_PLAYERSOLID);
			if (!tr.startsolid) break;
		}
		if (tr.startsolid || tr.fraction == 1.0f || tr.plane.normal[2] < 0.7f) continue;
		if (tr.endpos[2] < down[2] + 48.f) continue;
		VectorCopy(tr.endpos, gl);
		VectorSet(u, P[0], P[1], gl[2] + 16.f < zt - 8.f ? gl[2] + 16.f : zt - 8.f);
		trace_t t1 = gi.trace(u, (float *)mins, (float *)maxs, u, NULL, MASK_PLAYERSOLID);
		if (t1.startsolid) continue;
		// Over the lip, higher when the rails (cloud2) stand taller than the landing: up the line, across, down
		qboolean over = false;
		for (float lift = 0; lift <= 24.f && !over; lift += 8.f)
		{
			vec3_t g2 = { gl[0], gl[1], gl[2] + lift };
			VectorSet(a, P[0], P[1], (u[2] > gl[2] ? u[2] : gl[2]) + lift);
			t1 = gi.trace(u, (float *)mins, (float *)maxs, a, NULL, MASK_PLAYERSOLID);
			if (t1.fraction < 1.0f || t1.startsolid) continue;
			t1 = gi.trace(a, (float *)mins, (float *)maxs, g2, NULL, MASK_PLAYERSOLID);
			if (t1.fraction < 1.0f || t1.startsolid) continue;
			t1 = gi.trace(g2, (float *)mins, (float *)maxs, gl, NULL, MASK_PLAYERSOLID);
			over = t1.fraction == 1.0f && !t1.startsolid;
		}
		if (!over) continue;
		// prefer the landing with a graph node closest by
		float near_d = 1e9f;
		for (int i = 0; i < nodes_at_start_; i++)
		{
			if (!nodes[i].inuse || nodes[i].type == NODE_WATER || nodes[i].type == NODE_LADDER) continue;
			float d = VectorDistance(nodes[i].origin, gl);
			if (d >= near_d || d > 160.f) continue;
			hum_phys_t ph;
			if (hum_phys_sim(gl, nodes[i].origin, HUM_JUMP_LIP, &ph) == PH_OK && ph.lip == 0) near_d = d;
		}
		if (near_d <= top_best)
		{
			top_best = near_d;
			VectorCopy(gl, gtop);
			VectorCopy(u, up_node);
			top = true;
			ztop = zt;
		}
	}
	if (!top) return LAD_NOTOP;

	// The climb is a chain of NODE_LADDER nodes up the line (what the movement
	// code climbs: MOVEUP/MOVEDOWN between ladder nodes); a chain left unconnected
	// is harmless, nothing links to it
	vec3_t upn = { 0, 0, 1 };
	int steps = (int)ceilf((up_node[2] - down[2]) / HUM_LADDER_STEP);
	if (steps < 1) steps = 1;
	if (numnodes + steps + 8 >= MAX_PNODES) return LAD_NOCONN;
	int chain[64], nchain = 0;
	if (steps > 62) steps = 62;
	for (int k = 0; k <= steps; k++)
	{
		vec3_t pos = { P[0], P[1], down[2] + (up_node[2] - down[2]) * k / steps };
		int n = BOTLIB_AddNode(pos, upn, NODE_LADDER);
		if (n == INVALID) return LAD_NOCONN;
		chain[nchain++] = n;
	}
	for (int k = 0; k + 1 < nchain; k++)
	{
		// climbing is slower than running (200 vs 320 u/s)
		if (BOTLIB_AddNodeLink(chain[k], chain[k + 1], NODE_LADDER, true))
			nodes[chain[k]].links[nodes[chain[k]].num_links - 1].cost *= HUM_LADDER_COST;
		if (BOTLIB_AddNodeLink(chain[k + 1], chain[k], NODE_LADDER, true))
			nodes[chain[k + 1]].links[nodes[chain[k + 1]].num_links - 1].cost *= HUM_LADDER_COST;
	}
	if (jump_from != INVALID)
	{
		// onto the rungs from the platform; back off them the same way
		if (BOTLIB_AddNodeLink(jump_from, chain[0], NODE_JUMP, true)) nodes[jump_from].links[nodes[jump_from].num_links - 1].cost += 96.f;
		if (nodes[chain[0]].num_links + 1 < MAXLINKS && BOTLIB_AddNodeLink(chain[0], jump_from, NODE_JUMP, true)) nodes[chain[0]].links[nodes[chain[0]].num_links - 1].cost += 96.f;
		if (!hum_ladder_ground(gtop, chain[nchain - 1], NODE_LADDER, NODE_LADDER)) return LAD_NOCONN;
		return LAD_OK;
	}
	if (pin)
	{
		BOTLIB_AddNodeLink(pin_node, chain[0], NODE_LADDER, true);
		if (nodes[chain[0]].num_links + 1 < MAXLINKS) BOTLIB_AddNodeLink(chain[0], pin_node, NODE_LADDER, true);
		return hum_ladder_ground(gtop, chain[nchain - 1], NODE_LADDER, NODE_LADDER) ? LAD_OK : LAD_NOCONN;
	}
	if (!hum_ladder_ground(gfront, chain[0], NODE_LADDER, NODE_LADDER) || !hum_ladder_ground(gtop, chain[nchain - 1], NODE_LADDER, NODE_LADDER))
		return LAD_NOCONN;
	return LAD_OK;
}

typedef struct { vec3_t p, s; float zlo, zhi; } hum_ladcand_t;

// A hull swept sideways from org (at a few heights) that first meets a ladder
// brush marks a climb line there; new lines are appended to cand
static void hum_ladder_probe(const vec3_t org, hum_ladcand_t *cand, int *ncand_p)
{
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	const float heights[3] = { 0, 40, 88 };
	int ncand = *ncand_p;

	{
		for (int h = 0; h < 3; h++)
			for (int d = 0; d < 8; d++)
			{
				float ang = d * (6.2831853f / 8.f);
				vec3_t from, to;
				VectorCopy(org, from);
				from[2] += heights[h];
				VectorSet(to, from[0] + cosf(ang) * 96.f, from[1] + sinf(ang) * 96.f, from[2]);
				trace_t tr = gi.trace(from, (float *)mins, (float *)maxs, to, NULL, MASK_PLAYERSOLID | CONTENTS_LADDER);
				if (tr.startsolid || tr.fraction == 1.0f || !(tr.contents & CONTENTS_LADDER)) continue;
				// Open side: the rung face normal's dominant axis; stand flush against it
				vec3_t s = { 0, 0, 0 }, p;
				if (fabsf(tr.plane.normal[0]) > fabsf(tr.plane.normal[1])) s[0] = tr.plane.normal[0] > 0 ? 1.f : -1.f;
				else s[1] = tr.plane.normal[1] > 0 ? 1.f : -1.f;
				if (fabsf(tr.plane.normal[2]) > 0.5f) continue; // top/bottom of a rung, not its face
				VectorCopy(tr.endpos, p);
				VectorSet(to, p[0] - s[0] * 24.f, p[1] - s[1] * 24.f, p[2]);
				tr = gi.trace(p, (float *)mins, (float *)maxs, to, NULL, MASK_PLAYERSOLID | CONTENTS_LADDER);
				if (tr.startsolid || !(tr.contents & CONTENTS_LADDER) || tr.fraction == 1.0f) continue;
				VectorCopy(tr.endpos, p);
				if (hum_ladder_contact(p, s, p[2]) != 1) continue;
				qboolean dup = false;
				for (int c = 0; c < ncand && !dup; c++)
					dup = cand[c].s[0] == s[0] && cand[c].s[1] == s[1] && VectorDistanceXY(cand[c].p, p) < 44.f && fabsf(cand[c].p[2] - p[2]) < 48.f;
				if (dup || ncand >= HUM_LADDER_MAX) continue;
				VectorCopy(p, cand[ncand].p);
				VectorCopy(s, cand[ncand].s);
				ncand++;
			}
	}
	*ncand_p = ncand;
}

// Ladders are found from the nodes: probe around every node
void BOTLIB_HUMAN_LadderLinks(void)
{
	unsigned t0 = hum_ms();
	hum_ladcand_t cand[HUM_LADDER_MAX];
	int ncand = 0, found = 0, linked = 0, rejected[LAD_NR] = { 0 };
	int nodes_at_start = numnodes;

	for (int i = 0; i < nodes_at_start && ncand < HUM_LADDER_MAX; i++)
	{
		if (!nodes[i].inuse || nodes[i].type == NODE_WATER) continue;
		hum_ladder_probe(nodes[i].origin, cand, &ncand);
	}

	// The same climb line reached from several heights, or from the side of a
	// rung, is one ladder: group the probes, then try them widest face first
	int lead[HUM_LADDER_MAX];
	float width[HUM_LADDER_MAX];
	for (int c = 0; c < ncand; c++)
	{
		float zb, zt;
		hum_ladder_scan(cand[c].p, cand[c].s, &zb, &zt);
		cand[c].zlo = zb;
		cand[c].zhi = zt;
		width[c] = zt - zb < 48.f ? -1.f : hum_ladder_width(cand[c].p, cand[c].s); // short: probe off a rung's side
		lead[c] = c;
		for (int k = 0; k < c && width[c] >= 0 && lead[c] == c; k++)
			if (width[k] >= 0 && VectorDistanceXY(cand[k].p, cand[c].p) < 72.f && zt >= cand[k].zlo + 32.f && zb <= cand[k].zhi - 32.f)
				lead[c] = lead[k];
	}
	for (int g = 0; g < ncand; g++)
	{
		if (width[g] < 0 || lead[g] != g) continue;
		found++;
		int r = LAD_NOCONN, tried[HUM_LADDER_MAX] = { 0 };
		vec3_t range = { 0, 0, 0 };
		int n0 = numnodes;
		for (;;)
		{
			int best = INVALID;
			for (int c = g; c < ncand; c++)
				if (lead[c] == g && !tried[c] && (best == INVALID || width[c] > width[best])) best = c;
			if (best == INVALID) break;
			tried[best] = 1;
			n0 = numnodes;
			r = hum_ladder_make(cand[best].p, cand[best].s, range, nodes_at_start);
			if (bot_debug->value > 1)
				Com_Printf("   ladder at [%.0f %.0f] facing [%.0f %.0f] (face %.0f wide), climb z %.0f..%.0f: %s\n", cand[best].p[0], cand[best].p[1], cand[best].s[0], cand[best].s[1],
					width[best], range[0], range[1], r == LAD_OK ? "linked" : r == LAD_NOFLOOR ? "no floor at foot" : r == LAD_NOTOP ? "no landing at top" : "not connected");
			if (r == LAD_OK) break;
		}
		if (r == LAD_OK)
		{
			linked++;
			float topz = -1e9f;
			for (int i = n0; i < numnodes; i++) if (nodes[i].type == NODE_LADDER && nodes[i].origin[2] > topz) topz = nodes[i].origin[2];
			// A ladder that bends (tokyo: a landing halfway up) reads as one line from below; a face that
			// climbs on past the chain's top gets the stretch above, joined to the chain
			for (int c = g; c < ncand; c++)
			{
				if (lead[c] != g || width[c] < 0 || cand[c].zhi <= topz + 48.f) continue;
				vec3_t r2;
				hum_ladder_pin_z = topz - 24.f;
				int rr = hum_ladder_make(cand[c].p, cand[c].s, r2, nodes_at_start);
				hum_ladder_pin_z = -1e9f;
				if (bot_debug->value > 1)
					Com_Printf("   ladder part at [%.0f %.0f] facing [%.0f %.0f], climb z %.0f..%.0f: %s\n", cand[c].p[0], cand[c].p[1], cand[c].s[0], cand[c].s[1], r2[0], r2[1], rr == LAD_OK ? "linked" : rr == LAD_NOFLOOR ? "no chain below" : rr == LAD_NOTOP ? "no landing at top" : "not connected");
				if (rr == LAD_OK) break;
			}
		}
		else rejected[r]++;
	}
	BOTLIB_NAV_GraphChanged();
	if (bot_debug->value || found)
		Com_Printf("%s INFO: %s: ladders: %d found (%d probes), %d linked, %d rejected (%d no floor, %d no landing, %d not connected); %u ms\n",
			__func__, level.mapname, found, ncand, linked, found - linked, rejected[LAD_NOFLOOR], rejected[LAD_NOTOP], rejected[LAD_NOCONN], hum_ms() - t0);
}

// Free per-node weights only (cells may be reused from seeding)
static void hum_free_node_weights(void)
{
	if (node_hum_early) free(node_hum_early);
	if (node_hum_late) free(node_hum_late);
	if (node_hum_dwell) free(node_hum_dwell);
	if (node_hum_kills) free(node_hum_kills);
	if (node_hum_danger) free(node_hum_danger);
	if (node_hum_sniper) free(node_hum_sniper);
	node_hum_early = node_hum_late = node_hum_dwell = node_hum_kills = node_hum_danger = node_hum_sniper = NULL;
	node_hum_danger_public = NULL;
	node_hum_count = 0;
	hum_loaded = false;
}

// Spawn-side connectivity: the all-spawns report below hides a trapped team
// (its own spawn nodes count as seeds), so spawn points are clustered into
// sides (teamplay spawns are plain deathmatch points) and each side is seeded
// separately, in both directions, plus a strongly-connected-component count.
#define HUM_MAX_SPAWNS 64
#define HUM_MAX_SIDES 8
#define HUM_SIDE_RADIUS 640.f

// Spawn points on TRAPPED sides of the last report, for bot_trapspawn (#211)
static vec3_t hum_trap_org[HUM_MAX_SPAWNS];
static int hum_trap_n;
static char hum_trap_map[MAX_QPATH];

qboolean BOTLIB_SpawnTrapped(const vec3_t org)
{
	if (strcmp(hum_trap_map, level.mapname))
		return false;
	for (int i = 0; i < hum_trap_n; i++)
		if (VectorDistance(hum_trap_org[i], (float *)org) < 1.f)
			return true;
	return false;
}

// Node a spawn point stands on: the nearest dry one (a water node below a platform also touches the box)
static int hum_pick_spawn_node(const vec3_t org, const int *list, int n)
{
	int best = INVALID; float bd = 1e30f;
	for (int i = 0; i < n; i++)
	{
		int c = list[i];
		if (c < 0 || c >= numnodes) continue;
		float d = VectorDistance(org, nodes[c].origin) + (nodes[c].type == NODE_WATER ? 1000.f : 0.f);
		if (d < bd) { bd = d; best = c; }
	}
	return best;
}

// Reverse adjacency (CSR): radj[rstart[n] .. rstart[n + 1]) are the nodes with a link into n
static void hum_reverse_adj(int **rstart_out, int **radj_out)
{
	int *rstart = calloc(numnodes + 2, sizeof(int));
	for (int i = 0; i < numnodes; i++)
		for (int l = 0; l < nodes[i].num_links; l++)
		{
			int t = nodes[i].links[l].targetNode;
			if (t >= 0 && t < numnodes && nodes[i].links[l].targetNodeType != NODE_POI_LOOKAT) rstart[t + 2]++;
		}
	for (int i = 0; i < numnodes; i++) rstart[i + 2] += rstart[i + 1];
	int *radj = malloc(sizeof(int) * (rstart[numnodes + 1] + 1));
	for (int i = 0; i < numnodes; i++)
		for (int l = 0; l < nodes[i].num_links; l++)
		{
			int t = nodes[i].links[l].targetNode;
			if (t >= 0 && t < numnodes && nodes[i].links[l].targetNodeType != NODE_POI_LOOKAT) radj[rstart[t + 1]++] = i;
		}
	*rstart_out = rstart;
	*radj_out = radj;
}

static char hum_nc_tag[96];	// "NAVCHECK <map> <stage>" prefix of the validator lines

static int hum_report_teams(qboolean nc)
{
	int trapped = 0;
	hum_trap_n = 0;
	Q_strlcpy(hum_trap_map, level.mapname, sizeof(hum_trap_map));
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	const char *classes[] = { "info_player_deathmatch", "info_player_team1", "info_player_team2", NULL };
	int nodelist[MAX_NODELIST];
	vec3_t sp_org[HUM_MAX_SPAWNS];
	int sp_node[HUM_MAX_SPAWNS], sp_side[HUM_MAX_SPAWNS], nsp = 0;
	vec3_t side_org[HUM_MAX_SIDES];
	int side_n[HUM_MAX_SIDES], nsides = 0;

	for (int c = 0; classes[c]; c++)
	{
		edict_t *spot = NULL;
		while ((spot = G_Find(spot, FOFS(classname), (char *)classes[c])) != NULL && nsp < HUM_MAX_SPAWNS)
		{
			VectorCopy(spot->s.origin, sp_org[nsp]);
			int n = BOTLIB_NodeTouchNodes(spot->s.origin, (float *)vec3_origin, 32, (float *)mins, (float *)maxs, nodelist, MAX_NODELIST, INVALID);
			sp_node[nsp] = hum_pick_spawn_node(spot->s.origin, nodelist, n);
			int s;
			for (s = 0; s < nsides; s++)
				if (VectorDistance(sp_org[nsp], side_org[s]) < HUM_SIDE_RADIUS) break;
			if (s == nsides)
			{
				if (nsides == HUM_MAX_SIDES) s = nsides - 1;
				else { VectorCopy(sp_org[nsp], side_org[nsides]); side_n[nsides] = 0; nsides++; }
			}
			side_n[s]++;
			sp_side[nsp++] = s;
		}
	}

	int *comp = malloc(sizeof(int) * numnodes);
	int ncomp = BOTLIB_NAV_ComputeSCC(comp);
	int *csize = calloc(ncomp + 1, sizeof(int));
	for (int i = 0; i < numnodes; i++) if (comp[i] != INVALID) csize[comp[i]]++;
	int main_comp = 0, meaningful = 0;
	for (int c = 0; c < ncomp; c++)
	{
		if (csize[c] > csize[main_comp]) main_comp = c;
		if (csize[c] >= 16) meaningful++;
	}
	Com_Printf("%s INFO: %s: %d nodes, %d strongly connected components, %d with >= 16 nodes; largest %d nodes (%.0f%%); %d spawn points in %d sides\n",
		__func__, level.mapname, numnodes, ncomp, meaningful, csize[main_comp], 100.f * csize[main_comp] / numnodes, nsp, nsides);

	if (bot_debug->value > 1)
	{
		const byte *from_main = NULL;
		for (int i = 0; i < numnodes && !from_main; i++) if (comp[i] == main_comp) from_main = BOTLIB_NAV_ReachableFrom(i);
		for (int c = 0; c < ncomp; c++)
		{
			if (csize[c] < 16 || c == main_comp) continue;
			vec3_t mn = { 1e9f, 1e9f, 1e9f }, mx = { -1e9f, -1e9f, -1e9f };
			int first = INVALID, can_back = 0;
			for (int i = 0; i < numnodes; i++)
				if (comp[i] == c)
				{
					if (first == INVALID) first = i;
					for (int k = 0; k < 3; k++) { if (nodes[i].origin[k] < mn[k]) mn[k] = nodes[i].origin[k]; if (nodes[i].origin[k] > mx[k]) mx[k] = nodes[i].origin[k]; }
				}
			const byte *r = BOTLIB_NAV_ReachableFrom(first);
			for (int i = 0; i < numnodes; i++) if (comp[i] == main_comp && r[i]) { can_back = 1; break; }
			Com_Printf("   component %d: %d nodes, x %.0f..%.0f y %.0f..%.0f z %.0f..%.0f; reachable from main %d, reaches main %d\n", c, csize[c],
				mn[0], mx[0], mn[1], mx[1], mn[2], mx[2], from_main ? from_main[first] : 0, can_back);
		}
	}

	int *rstart, *radj;
	hum_reverse_adj(&rstart, &radj);

	byte *fwd[HUM_MAX_SIDES];
	byte *back = malloc(numnodes);
	int *queue = malloc(sizeof(int) * numnodes);
	for (int s = 0; s < nsides; s++)
	{
		fwd[s] = calloc(numnodes, 1);
		int qh = 0, qt = 0;
		for (int p = 0; p < nsp; p++)
			if (sp_side[p] == s && sp_node[p] != INVALID && !fwd[s][sp_node[p]]) { fwd[s][sp_node[p]] = 1; queue[qt++] = sp_node[p]; }
		while (qh < qt)
		{
			int n = queue[qh++];
			for (int l = 0; l < nodes[n].num_links; l++)
			{
				int t = nodes[n].links[l].targetNode;
				if (t >= 0 && t < numnodes && !fwd[s][t] && nodes[n].links[l].targetNodeType != NODE_POI_LOOKAT) { fwd[s][t] = 1; queue[qt++] = t; }
			}
		}
	}
	for (int s = 0; s < nsides; s++)
	{
		int qh = 0, qt = 0, nfwd = 0, nback, in_main = 0, with_node = 0, to_others = 0, others = 0, from_others = 0;
		memset(back, 0, numnodes);
		for (int i = 0; i < numnodes; i++) nfwd += fwd[s][i];
		for (int p = 0; p < nsp; p++)
		{
			if (sp_side[p] != s || sp_node[p] == INVALID) continue;
			with_node++;
			if (comp[sp_node[p]] == main_comp) in_main++;
			if (!back[sp_node[p]]) { back[sp_node[p]] = 1; queue[qt++] = sp_node[p]; }
		}
		while (qh < qt)
		{
			int n = queue[qh++];
			for (int k = rstart[n]; k < rstart[n + 1]; k++)
				if (!back[radj[k]]) { back[radj[k]] = 1; queue[qt++] = radj[k]; }
		}
		nback = qt;
		for (int p = 0; p < nsp; p++)
		{
			if (sp_side[p] == s || sp_node[p] == INVALID) continue;
			others++;
			if (fwd[s][sp_node[p]]) to_others++;
			if (back[sp_node[p]]) from_others++;
		}
		Com_Printf("%s INFO: %s: side %d at [%.0f %.0f %.0f]: %d spawns (%d with node, %d in main component); reaches %d/%d nodes (%.0f%%), %d (%.0f%%) can path back to it; "
			"reaches %d/%d other-side spawns, %d/%d other-side spawns can reach it%s\n",
			__func__, level.mapname, s, side_org[s][0], side_org[s][1], side_org[s][2], side_n[s], with_node, in_main,
			nfwd, numnodes, 100.f * nfwd / numnodes, nback, 100.f * nback / numnodes, to_others, others, from_others, others,
			(nfwd < csize[main_comp] / 2 || (others && to_others * 2 < others)) ? "  <-- TRAPPED" : "");
		qboolean is_trapped = nfwd < csize[main_comp] / 2 || (others && to_others * 2 < others);
		if (is_trapped) trapped++;
		if (is_trapped)
			for (int p = 0; p < nsp; p++)
				if (sp_side[p] == s && hum_trap_n < HUM_MAX_SPAWNS)
				{
					VectorCopy(sp_org[p], hum_trap_org[hum_trap_n]);	// a macro: no ++ in the argument
					hum_trap_n++;
				}
		if (nc)
			Com_Printf("%s side %d at [%.0f %.0f %.0f]: %d spawns (%d with node), reaches %.0f%% of nodes, reaches %d/%d other-side spawns, %d/%d other-side spawns can reach it%s\n",
				hum_nc_tag, s, side_org[s][0], side_org[s][1], side_org[s][2], side_n[s], with_node, 100.f * nfwd / numnodes, to_others, others, from_others, others,
				is_trapped ? " TRAPPED" : "");
		if (bot_debug->value > 1 && nfwd < csize[main_comp] / 2)
		{
			// Where does the pocket end? Human transitions that leave it
			int shown = 0, nonode = 0, leaving = 0;
			hum_phys_t ph;
			for (int i = 0; i < hum_num_edges; i++)
			{
				const hum_edge_t *e = &hum_edges[i];
				int u = hum_node_in_cell(e->ax, e->ay, e->az);
				if (u == INVALID || !fwd[s][u]) continue;
				int v = hum_node_in_cell(e->bx, e->by, e->bz);
				if (v == INVALID) { nonode++; continue; }
				if (fwd[s][v]) continue;
				leaving++;
				if (shown++ < 12)
				{
					trace_t tr = gi.trace(nodes[u].origin, (float *)mins, (float *)maxs, nodes[v].origin, NULL, MASK_PLAYERSOLID);
					Com_Printf("   human edge leaves pocket: %d [%.0f %.0f %.0f] -> %d [%.0f %.0f %.0f] x%d: dxy %.0f dz %.0f trace frac %.2f linked %d, sim: %s\n", u,
						nodes[u].origin[0], nodes[u].origin[1], nodes[u].origin[2], v, nodes[v].origin[0], nodes[v].origin[1], nodes[v].origin[2], e->count,
						VectorDistanceXY(nodes[u].origin, nodes[v].origin), nodes[v].origin[2] - nodes[u].origin[2], tr.fraction, hum_link_exists(u, v),
						hum_phys_names[hum_phys_sim(nodes[u].origin, nodes[v].origin, HUM_JUMP_LIP_HUMAN, &ph)]);
				}
			}
			Com_Printf("   %d human edges leave the pocket, %d more end in a cell without a node\n", leaving, nonode);
		}
	}
	for (int s = 0; s < nsides; s++) free(fwd[s]);
	free(back); free(queue); free(comp); free(csize); free(rstart); free(radj);
	return trapped;
}

// Graph connectivity diagnostic: BFS over node links from the spawn-point
// nodes. Nodes humans use but bots can't path to are the real coverage gap.
static void hum_report_connectivity(void)
{
	if (!numnodes) return;
	qboolean *seen = calloc(numnodes, sizeof(qboolean));
	int *queue = malloc(sizeof(int) * numnodes);
	int qh = 0, qt = 0;
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	int nodelist[MAX_NODELIST];
	const char *spawn_classes[] = { "info_player_deathmatch", "info_player_team1", "info_player_team2", NULL };
	for (int c = 0; spawn_classes[c]; c++)
	{
		edict_t *spot = NULL;
		while ((spot = G_Find(spot, FOFS(classname), (char *)spawn_classes[c])) != NULL)
		{
			int n = BOTLIB_NodeTouchNodes(spot->s.origin, (float *)vec3_origin, 32, (float *)mins, (float *)maxs, nodelist, MAX_NODELIST, INVALID);
			for (int i = 0; i < n; i++)
				if (nodelist[i] >= 0 && nodelist[i] < numnodes && !seen[nodelist[i]])
				{
					seen[nodelist[i]] = true;
					queue[qt++] = nodelist[i];
				}
		}
	}
	int spawn_seeds = qt;
	while (qh < qt)
	{
		int n = queue[qh++];
		for (int l = 0; l < nodes[n].num_links; l++)
		{
			int t = nodes[n].links[l].targetNode;
			if (t >= 0 && t < numnodes && !seen[t])
			{
				seen[t] = true;
				queue[qt++] = t;
			}
		}
	}
	int reachable = qt;

	// Reverse reachability: which nodes can get BACK to a spawn node? Links are
	// directed (drops are one-way), so nodes reachable from spawns may be sinks.
	qboolean *back = calloc(numnodes, sizeof(qboolean));
	int *rq = malloc(sizeof(int) * numnodes);
	int rh = 0, rt = 0;
	for (int i = 0; i < spawn_seeds; i++) { back[queue[i]] = true; rq[rt++] = queue[i]; }
	while (rh < rt)
	{
		int n = rq[rh++];
		// scan all nodes for links INTO n (O(N*L), load-time only)
		for (int m = 0; m < numnodes; m++)
		{
			if (back[m]) continue;
			for (int l = 0; l < nodes[m].num_links; l++)
				if (nodes[m].links[l].targetNode == n) { back[m] = true; rq[rt++] = m; break; }
		}
	}
	int both = 0;
	for (int i = 0; i < numnodes; i++) if (seen[i] && back[i]) both++;
	Com_Printf("%s INFO: %s: %d/%d nodes can path BACK to a spawn node; %d/%d are in the two-way core (reachable both ways). Sinks: %d\n",
		__func__, level.mapname, rt, numnodes, both, numnodes, reachable - both);
	free(back); free(rq);

	// human weight that lives on unreachable nodes
	float w_total = 0, w_unreach = 0;
	for (int i = 0; i < numnodes; i++)
	{
		float w = node_hum_early[i] + node_hum_late[i];
		w_total += w;
		if (!seen[i]) w_unreach += w;
	}
	Com_Printf("%s INFO: %s: graph reachable from %d spawn nodes: %d/%d nodes (%.0f%%); %.0f%% of human occupancy weight sits on UNREACHABLE nodes\n",
		__func__, level.mapname, spawn_seeds, reachable, numnodes, 100.f * reachable / numnodes,
		w_total > 0 ? 100.f * w_unreach / w_total : 0.f);
	free(seen);
	free(queue);
	hum_report_teams(false);
}

// ---------------------------------------------------------------------------
// Build mode (bot_navbuild, doc/bots-plan.md Phase 7 E1): validator and repair
// from human data. Humans standing somewhere proves it is reachable; the
// busiest cells (dwell, sniper time, kills) must have a node of the two-way
// core nearby, and where they do not the graph is extended to them.
// ---------------------------------------------------------------------------
#define HUM_NC_DWELL_CELLS  50
#define HUM_NC_SNIPER_CELLS 20
#define HUM_NC_KILL_CELLS   20
#define HUM_NC_MAX_TARGETS  (HUM_NC_DWELL_CELLS + HUM_NC_SNIPER_CELLS + HUM_NC_KILL_CELLS)
#define HUM_NC_COVER_DIST   128.f
#define HUM_NC_COVER_DZ     64.f

enum { HT_DWELL = 1, HT_SNIPER = 2, HT_KILL = 4 };
typedef struct { int cell, kinds; vec3_t pos; } hum_target_t;

static const char *hum_link_names[NODE_ESP_TARGET + 1] = {
	[NODE_MOVE] = "move", [NODE_JUMPPAD] = "jumppad", [NODE_LADDER] = "ladder", [NODE_WATER] = "water", [NODE_CROUCH] = "crouch",
	[NODE_BOXJUMP] = "boxjump", [NODE_POI] = "poi", [NODE_POI_LOOKAT] = "lookat", [NODE_STEP] = "step", [NODE_JUMP] = "jump",
	[NODE_STAND_DROP] = "stand_drop", [NODE_CROUCH_DROP] = "crouch_drop", [NODE_UNSAFE_DROP] = "unsafe_drop",
	[NODE_LADDER_UP] = "ladder_up", [NODE_LADDER_DOWN] = "ladder_down", [NODE_DOOR] = "door", [NODE_PLATFORM] = "platform",
	[NODE_TELEPORTER] = "teleporter",
};

const char *BOTLIB_LinkName(int type)
{
	return type >= 0 && type <= NODE_ESP_TARGET && hum_link_names[type] ? hum_link_names[type] : "other";
}

// Where a human stood in a cell: the player box dropped onto the floor at the
// cell centre. False for cells with no floor inside them (mid-air, ladders).
static qboolean hum_cell_floor(const hum_cell_t *c, vec3_t out)
{
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	vec3_t start = { (c->cx + 0.5f) * hum_cellsize, (c->cy + 0.5f) * hum_cellsize, (c->cz + 0.5f) * hum_cellsize + 32 }, end;
	trace_t tr;
	for (int try = 0; try < 4; try++)
	{
		VectorSet(end, start[0], start[1], start[2] - hum_cellsize - 48);
		tr = gi.trace(start, (float *)mins, (float *)maxs, end, NULL, MASK_PLAYERSOLID);
		if (!tr.startsolid && !tr.allsolid) break;
		start[2] -= 16;
	}
	if (tr.startsolid || tr.allsolid || tr.fraction == 1.0f || tr.plane.normal[2] < 0.7f) return false;
	if (tr.endpos[2] < c->cz * hum_cellsize - 8.f || tr.endpos[2] > (c->cz + 1) * hum_cellsize + 8.f) return false;
	if (gi.pointcontents(tr.endpos) & (CONTENTS_LAVA | CONTENTS_SLIME)) return false;
	VectorCopy(tr.endpos, out);
	return true;
}

static float hum_cell_metric(const hum_cell_t *c, int kind)
{
	return kind == HT_DWELL ? c->dwell : kind == HT_SNIPER ? c->sniper : (float)c->kills;
}

// The cells the graph must cover: top dwell, sniper-hold and kill cells that
// have a floor. *dwell_n counts the dwell ones, *airborne the picks dropped.
static int hum_collect_targets(hum_target_t *t, int *dwell_n, int *airborne)
{
	const int kinds[3] = { HT_DWELL, HT_SNIPER, HT_KILL }, take[3] = { HUM_NC_DWELL_CELLS, HUM_NC_SNIPER_CELLS, HUM_NC_KILL_CELLS };
	int n = 0;
	*dwell_n = *airborne = 0;
	byte *used = calloc(hum_num_cells, 1);
	for (int k = 0; k < 3; k++)
	{
		memset(used, 0, hum_num_cells);
		for (int pick = 0; pick < take[k]; pick++)
		{
			int best = -1;
			for (int i = 0; i < hum_num_cells; i++)
				if (!used[i] && hum_cell_metric(&hum_cells[i], kinds[k]) > 0 && (best < 0 || hum_cell_metric(&hum_cells[i], kinds[k]) > hum_cell_metric(&hum_cells[best], kinds[k])))
					best = i;
			if (best < 0) break;
			used[best] = 1;
			vec3_t pos;
			if (!hum_cell_floor(&hum_cells[best], pos)) { (*airborne)++; continue; }
			if (k == 0) (*dwell_n)++;
			int j;
			for (j = 0; j < n; j++) if (t[j].cell == best) break;
			if (j == n && n < HUM_NC_MAX_TARGETS) { t[n].cell = best; t[n].kinds = 0; VectorCopy(pos, t[n].pos); n++; }
			if (j < n) t[j].kinds |= kinds[k];
		}
	}
	free(used);
	return n;
}

// Nearest core node within reach of pos; INVALID if none
static int hum_core_near(const vec3_t pos, float *dist)
{
	int best = INVALID;
	float bd = 1e9f;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || !BOTLIB_NAV_InCore(i)) continue;
		float d = VectorDistance(nodes[i].origin, (float *)pos);
		if (d < bd) { bd = d; best = i; }
	}
	if (dist) *dist = bd;
	return best;
}

static qboolean hum_covered(const vec3_t pos, float *nearest)
{
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || fabsf(nodes[i].origin[2] - pos[2]) > HUM_NC_COVER_DZ) continue;
		if (VectorDistanceXY(nodes[i].origin, (float *)pos) <= HUM_NC_COVER_DIST && BOTLIB_NAV_InCore(i)) return true;
	}
	hum_core_near(pos, nearest);
	return false;
}

// Ladder brushes in the world (sweep lines over the graph's bounds, clustered)
// against the ladder node chains: *unchained gets those with none
static vec3_t hum_unchained[16][2];	// mins, maxs of the ladder brushes without a chain
static int hum_num_unchained;

static int hum_nc_ladders(int *unchained)
{
	typedef struct { vec3_t mn, mx; } box_t;
	box_t cl[64];
	int ncl = 0;
	vec3_t lo = { 1e9f, 1e9f, 1e9f }, hi = { -1e9f, -1e9f, -1e9f };
	*unchained = 0;
	hum_num_unchained = 0;
	for (int i = 0; i < numnodes; i++)
		if (nodes[i].inuse)
			for (int k = 0; k < 3; k++) { if (nodes[i].origin[k] < lo[k]) lo[k] = nodes[i].origin[k]; if (nodes[i].origin[k] > hi[k]) hi[k] = nodes[i].origin[k]; }
	if (lo[0] > hi[0]) return 0;
	for (int k = 0; k < 3; k++) { lo[k] -= 192.f; hi[k] += 192.f; }
	const float step = 24.f;	// cluster tolerance; sweep lines are 8 u apart on a fixed grid so before/after runs sample alike
	lo[1] = floorf(lo[1] / 8.f) * 8.f; lo[2] = floorf(lo[2] / 8.f) * 8.f;
	for (float z = lo[2]; z <= hi[2]; z += 8.f)
		for (float y = lo[1]; y <= hi[1]; y += 8.f)
			for (float x = lo[0]; x <= hi[0];)
			{
				vec3_t from = { x, y, z }, to = { hi[0], y, z };
				trace_t tr = gi.trace(from, NULL, NULL, to, NULL, MASK_PLAYERSOLID);
				if (tr.fraction == 1.0f) break;
				x = tr.endpos[0] + 6.f;
				if (!(tr.contents & CONTENTS_LADDER)) continue;
				int c;
				for (c = 0; c < ncl; c++)
					if (tr.endpos[0] >= cl[c].mn[0] - step - 8.f && tr.endpos[0] <= cl[c].mx[0] + step + 8.f && y >= cl[c].mn[1] - step - 8.f && y <= cl[c].mx[1] + step + 8.f &&
						z >= cl[c].mn[2] - step - 8.f && z <= cl[c].mx[2] + step + 8.f) break;
				if (c == ncl)
				{
					if (ncl == 64) continue;
					VectorCopy(tr.endpos, cl[ncl].mn); VectorCopy(tr.endpos, cl[ncl].mx); ncl++;
				}
				for (int k = 0; k < 3; k++) { if (tr.endpos[k] < cl[c].mn[k]) cl[c].mn[k] = tr.endpos[k]; if (tr.endpos[k] > cl[c].mx[k]) cl[c].mx[k] = tr.endpos[k]; }
			}
	// merge clusters that grew into each other
	for (qboolean merged = true; merged;)
	{
		merged = false;
		for (int a = 0; a < ncl && !merged; a++)
			for (int b = a + 1; b < ncl && !merged; b++)
			{
				qboolean touch = true;
				for (int k = 0; k < 3; k++) if (cl[a].mn[k] > cl[b].mx[k] + step + 8.f || cl[b].mn[k] > cl[a].mx[k] + step + 8.f) touch = false;
				if (!touch) continue;
				for (int k = 0; k < 3; k++) { if (cl[b].mn[k] < cl[a].mn[k]) cl[a].mn[k] = cl[b].mn[k]; if (cl[b].mx[k] > cl[a].mx[k]) cl[a].mx[k] = cl[b].mx[k]; }
				cl[b] = cl[--ncl];
				merged = true;
			}
	}
	int total = 0;
	for (int c = 0; c < ncl; c++)
	{
		if (cl[c].mx[2] - cl[c].mn[2] < 48.f) continue;
		total++;
		qboolean chained = false;
		for (int i = 0; i < numnodes && !chained; i++)
			if (nodes[i].inuse && nodes[i].type == NODE_LADDER && nodes[i].origin[0] >= cl[c].mn[0] - 64.f && nodes[i].origin[0] <= cl[c].mx[0] + 64.f &&
				nodes[i].origin[1] >= cl[c].mn[1] - 64.f && nodes[i].origin[1] <= cl[c].mx[1] + 64.f && nodes[i].origin[2] >= cl[c].mn[2] - 64.f && nodes[i].origin[2] <= cl[c].mx[2] + 64.f)
				chained = true;
		if (!chained)
		{
			if (hum_num_unchained < 16) { VectorCopy(cl[c].mn, hum_unchained[hum_num_unchained][0]); VectorCopy(cl[c].mx, hum_unchained[hum_num_unchained][1]); hum_num_unchained++; }
			(*unchained)++;
			Com_Printf("%s ladder brush at x %.0f..%.0f y %.0f..%.0f z %.0f..%.0f has no node chain\n", hum_nc_tag, cl[c].mn[0], cl[c].mx[0], cl[c].mn[1], cl[c].mx[1], cl[c].mn[2], cl[c].mx[2]);
		}
	}
	return total;
}

void BOTLIB_HUMAN_NavCheck(const char *stage)
{
	if (!numnodes) return;
	Q_snprintf(hum_nc_tag, sizeof(hum_nc_tag), "NAVCHECK %s %s", level.mapname, stage);
	unsigned t0 = hum_ms();
	int inuse = 0, lt[NODE_ESP_TARGET + 1] = { 0 }, nlinks = 0;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse) continue;
		inuse++;
		for (int l = 0; l < nodes[i].num_links; l++)
		{
			int t = nodes[i].links[l].targetNodeType;
			nlinks++;
			if (t >= 0 && t <= NODE_ESP_TARGET) lt[t]++;
		}
	}
	Com_Printf("%s nodes %d (%d slots), links %d\n", hum_nc_tag, inuse, numnodes, nlinks);
	{
		char buf[512] = "";
		for (int t = 0; t <= NODE_ESP_TARGET; t++)
			if (lt[t] && hum_link_names[t]) Q_strlcat(buf, va(" %s=%d", hum_link_names[t], lt[t]), sizeof(buf));
		Com_Printf("%s links by type:%s\n", hum_nc_tag, buf);
	}

	// Strongly connected components, sinks and sources relative to the core
	int *comp = malloc(sizeof(int) * numnodes);
	int ncomp = BOTLIB_NAV_ComputeSCC(comp);
	int *csize = calloc(ncomp + 1, sizeof(int));
	for (int i = 0; i < numnodes; i++) if (comp[i] != INVALID) csize[comp[i]]++;
	int core = 0;
	for (int c = 0; c < ncomp; c++) if (csize[c] > csize[core]) core = c;
	int *rstart, *radj;
	hum_reverse_adj(&rstart, &radj);
	byte *fwd = calloc(numnodes, 1), *back = calloc(numnodes, 1);
	int *queue = malloc(sizeof(int) * numnodes), qh = 0, qt = 0;
	for (int i = 0; i < numnodes; i++) if (comp[i] == core) { fwd[i] = 1; queue[qt++] = i; }
	while (qh < qt)
	{
		int n = queue[qh++];
		for (int l = 0; l < nodes[n].num_links; l++)
		{
			int t = nodes[n].links[l].targetNode;
			if (t >= 0 && t < numnodes && !fwd[t] && nodes[n].links[l].targetNodeType != NODE_POI_LOOKAT && nodes[t].inuse) { fwd[t] = 1; queue[qt++] = t; }
		}
	}
	qh = qt = 0;
	for (int i = 0; i < numnodes; i++) if (comp[i] == core) { back[i] = 1; queue[qt++] = i; }
	while (qh < qt)
	{
		int n = queue[qh++];
		for (int k = rstart[n]; k < rstart[n + 1]; k++)
			if (!back[radj[k]] && nodes[radj[k]].inuse) { back[radj[k]] = 1; queue[qt++] = radj[k]; }
	}
	int sinks = 0, sources = 0, isolated = 0, wet_sinks = 0;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || comp[i] == core) continue;
		if (fwd[i]) { sinks++; if (nodes[i].type == NODE_WATER) wet_sinks++; }
		else if (back[i]) sources++;
		else isolated++;
	}
	float core_share = inuse ? 100.f * csize[core] / inuse : 0.f;
	Com_Printf("%s scc: %d components, largest %d nodes (%.1f%%), sinks %d (%d of them water; reachable from the core, cannot return), sources %d (reach the core, cannot be reached), isolated %d\n",
		hum_nc_tag, ncomp, csize[core], core_share, sinks, wet_sinks, sources, isolated);

	// Water: nodes that cannot reach land in the core by any route (swim links,
	// waterjump exits, wades); direct counts the ones with an exit link themselves
	int nwater = 0, noexit = 0, direct = 0, isolated_water = 0;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type != NODE_WATER) continue;
		nwater++;
		for (int l = 0; l < nodes[i].num_links; l++)
		{
			int t = nodes[i].links[l].targetNode;
			if (t >= 0 && t < numnodes && nodes[t].inuse && nodes[t].type != NODE_WATER && comp[t] == core) { direct++; break; }
		}
		if (!back[i])
		{
			if (fwd[i])
			{
				noexit++;
				if (bot_debug->value > 2 && (i == 223 || i == 779 || i == 614 || i == 1631))
				{
					const vec3_t mn = { -16, -16, -24 }, mx = { 16, 16, 32 };
					float sf = hum_water_surface(nodes[i].origin);
					for (int k = 0; k < 16; k++)
					{
						float ang = k * 0.392699f;
						vec3_t dir = { cosf(ang), sinf(ang), 0 }, st = { nodes[i].origin[0], nodes[i].origin[1], sf - 8.f }, en2, ld, sw;
						VectorMA(st, 400.f, dir, en2);
						trace_t t = gi.trace(st, (float *)mn, (float *)mx, en2, NULL, MASK_PLAYERSOLID);
						VectorMA(t.endpos, 46.f, dir, ld);
						trace_t t2 = gi.trace(tv(ld[0], ld[1], t.endpos[2] + 120), (float *)mn, (float *)mx, tv(ld[0], ld[1], t.endpos[2] - 40), NULL, MASK_PLAYERSOLID);
						Com_Printf("      n%d surf %.0f dir %d: wall at %.0f (z %.0f), bank top z %.0f frac %.2f n.z %.2f; ok %d\n", i, sf, k, 400.f * t.fraction, t.endpos[2], t2.endpos[2], t2.fraction, t2.plane.normal[2], hum_waterjump_exit(nodes[i].origin, sf, dir, sw, ld));
					}
				}
				if (bot_debug->value > 1) Com_Printf("   no route to core land from water node %d [%.0f %.0f %.0f] comp %d, %d links\n", i, nodes[i].origin[0], nodes[i].origin[1], nodes[i].origin[2], comp[i], nodes[i].num_links);
			}
			else isolated_water++;
		}
	}
	Com_Printf("%s water: %d nodes, %d with no route to land in the core (%d have a direct exit link; %d more are cut off from the core altogether)\n", hum_nc_tag, nwater, noexit, direct, isolated_water);

	int unchained = 0, ladders = hum_nc_ladders(&unchained);
	Com_Printf("%s ladders: %d ladder brushes in the world, %d with a node chain, %d without\n", hum_nc_tag, ladders, ladders - unchained, unchained);

	// Spawn sides
	int trapped = hum_report_teams(true);

	// Human coverage
	int uncovered_dwell = 0, dwell_n = 0, airborne = 0, nt = 0, uncovered = 0;
	if (hum_load_cells())
	{
		hum_target_t *tg = malloc(sizeof(hum_target_t) * HUM_NC_MAX_TARGETS);
		nt = hum_collect_targets(tg, &dwell_n, &airborne);
		for (int i = 0; i < nt; i++)
		{
			float nd = 0;
			if (hum_covered(tg[i].pos, &nd)) continue;
			uncovered++;
			if (tg[i].kinds & HT_DWELL) uncovered_dwell++;
			const hum_cell_t *c = &hum_cells[tg[i].cell];
			Com_Printf("%s uncovered cell [%d %d %d] at [%.0f %.0f %.0f]%s%s%s dwell %.0f kills %d sniper %.0f, nearest core node %.0fu away\n", hum_nc_tag, c->cx, c->cy, c->cz,
				tg[i].pos[0], tg[i].pos[1], tg[i].pos[2], (tg[i].kinds & HT_DWELL) ? " dwell" : "", (tg[i].kinds & HT_SNIPER) ? " sniper" : "", (tg[i].kinds & HT_KILL) ? " kill" : "",
				c->dwell, c->kills, c->sniper, nd);
		}
		free(tg);
		Com_Printf("%s human coverage: %d top cells (%d dwell, %d airborne ones skipped), %d uncovered (%d of the dwell cells)\n", hum_nc_tag, nt, dwell_n, airborne, uncovered, uncovered_dwell);
	}
	else
		Com_Printf("%s human coverage: no human data\n", hum_nc_tag);

	char why[256] = "";
	if (trapped) Q_strlcat(why, va(" %d spawn side(s) TRAPPED;", trapped), sizeof(why));
	if (core_share < 90.f) Q_strlcat(why, va(" largest SCC %.1f%% < 90%%;", core_share), sizeof(why));
	if (dwell_n && uncovered_dwell * 10 > dwell_n) Q_strlcat(why, va(" %d/%d top dwell cells uncovered;", uncovered_dwell, dwell_n), sizeof(why));
	Com_Printf("%s summary: %s%s (%u ms)\n", hum_nc_tag, why[0] ? "FAIL" : "PASS", why, hum_ms() - t0);

	free(comp); free(csize); free(rstart); free(radj); free(fwd); free(back); free(queue);
}

// Simulate a -> b like the autogen and add the typed link; 1 if added
static int hum_link_sim(int a, int b)
{
	if (a == b || hum_link_exists(a, b) || nodes[a].num_links + 1 >= MAXLINKS) return 0;
	hum_phys_t ph;
	float extra;
	if (hum_phys_sim(nodes[a].origin, nodes[b].origin, HUM_JUMP_LIP_HUMAN, &ph) != PH_OK) return 0;
	if (!BOTLIB_AddNodeLink(a, b, hum_phys_type(&ph, &extra), true)) return 0;
	nodes[a].links[nodes[a].num_links - 1].cost += extra;
	return 1;
}

// Link node n both ways to the nearest nodes within radius, core nodes first
static int hum_repair_links(int n, float radius, int max_cand)
{
	int cand[48];
	float score[48];
	int nc = 0, made = 0;
	if (max_cand > 48) max_cand = 48;
	for (int b = 0; b < numnodes; b++)
	{
		if (b == n || !nodes[b].inuse || nodes[b].type == NODE_WATER || nodes[b].type == NODE_LADDER) continue;
		float dz = nodes[b].origin[2] - nodes[n].origin[2];
		if (VectorDistanceXY(nodes[b].origin, nodes[n].origin) > radius || dz > 128.f || dz < -HUM_FALL_MAX) continue;
		float sc = VectorDistance(nodes[b].origin, nodes[n].origin) + (BOTLIB_NAV_InCore(b) ? 0.f : 128.f);
		int k;
		if (nc < max_cand) k = nc++;
		else if (sc < score[max_cand - 1]) k = max_cand - 1;
		else continue;
		while (k > 0 && score[k - 1] > sc) { score[k] = score[k - 1]; cand[k] = cand[k - 1]; k--; }
		score[k] = sc; cand[k] = b;
	}
	for (int k = 0; k < nc; k++)
	{
		made += hum_link_sim(n, cand[k]);
		made += hum_link_sim(cand[k], n);
	}
	return made;
}

// ---------------------------------------------------------------------------
// Local walk search. Where the autogen's straight-line links miss a stair that
// turns a corner or a ledge with a lip, search the floor on a 16 u lattice the
// way pmove moves (step up, hop a lip, walk off a drop) from a set of nodes
// until any node of a target set is reached, then lay nodes along the route.
// ---------------------------------------------------------------------------
#define HUM_WS_MAX      100000
#define HUM_WS_HASH     262144
#define HUM_WS_STEP     16.f
#define HUM_WS_DEPTH    28		// lattice steps from a source (~450 u)

typedef struct { vec3_t org; int parent, node, key[3]; short depth; byte kind, crouch; float fall; } hum_ws_t;

static hum_ws_t *ws_st;
static int *ws_hash, ws_n;

static int ws_add(const vec3_t p, int parent, int node, int depth, int kind, int crouch, float fall)
{
	int k[3] = { (int)floorf(p[0] / HUM_WS_STEP), (int)floorf(p[1] / HUM_WS_STEP), (int)floorf(p[2] / 24.f) };
	unsigned h = ((unsigned)k[0] * 73856093u ^ (unsigned)k[1] * 19349663u ^ (unsigned)k[2] * 83492791u) & (HUM_WS_HASH - 1);
	while (ws_hash[h] >= 0)
	{
		const hum_ws_t *o = &ws_st[ws_hash[h]];
		if (o->key[0] == k[0] && o->key[1] == k[1] && o->key[2] == k[2]) return -1;
		h = (h + 1) & (HUM_WS_HASH - 1);
	}
	if (ws_n >= HUM_WS_MAX) return -1;
	hum_ws_t *s = &ws_st[ws_n];
	VectorCopy(p, s->org);
	s->parent = parent; s->node = node; s->depth = depth; s->kind = kind; s->crouch = crouch; s->fall = fall;
	s->key[0] = k[0]; s->key[1] = k[1]; s->key[2] = k[2];
	ws_hash[h] = ws_n;
	return ws_n++;
}

// Node already standing where a route passes
static int hum_node_at(const vec3_t p)
{
	for (int i = 0; i < numnodes; i++)
		if (nodes[i].inuse && nodes[i].type != NODE_WATER && nodes[i].type != NODE_LADDER && VectorDistanceXY(nodes[i].origin, (float *)p) < 20.f && fabsf(nodes[i].origin[2] - p[2]) < 20.f)
			return i;
	return INVALID;
}

// One lattice step from p by (dx, dy) with a hull of the given height: step up,
// hop a lip a jump clears, or walk off a drop. 0 if it can, 1 if blocked, 2 if there is no floor within a safe fall.
static int ws_step(const vec3_t p, int dx, int dy, float maxs2, vec3_t land, float *lift_out, float *fall_out)
{
	const vec3_t mins = { -16, -16, -24 };
	const vec3_t maxs = { 16, 16, maxs2 };
	static const float lifts[6] = { 18, 24, 32, 40, 48, 60 };
	vec3_t next, down;
	VectorSet(next, p[0] + dx, p[1] + dy, p[2]);
	trace_t tr = gi.trace(p, (float *)mins, (float *)maxs, next, NULL, MASK_PLAYERSOLID);
	if (tr.startsolid) return 1;
	float lift = 0, fall = 0;
	if (tr.fraction < 1.0f)
	{
		for (int h = 0; h < 6; h++)
		{
			vec3_t u, un;
			VectorCopy(p, u); u[2] += lifts[h];
			VectorCopy(next, un); un[2] += lifts[h];
			trace_t t1 = gi.trace(p, (float *)mins, (float *)maxs, u, NULL, MASK_PLAYERSOLID);
			if (t1.fraction < 1.0f || t1.startsolid) break;
			trace_t t2 = gi.trace(u, (float *)mins, (float *)maxs, un, NULL, MASK_PLAYERSOLID);
			if (t2.fraction == 1.0f && !t2.startsolid) { lift = lifts[h]; break; }
		}
		if (lift == 0) return 1;
		next[2] += lift;
	}
	VectorCopy(next, down);
	down[2] -= lift + STEPSIZE + 8.f;
	tr = gi.trace(next, (float *)mins, (float *)maxs, down, NULL, MASK_PLAYERSOLID);
	if (tr.startsolid) return 1;
	if (tr.fraction < 1.0f)
	{
		if (tr.plane.normal[2] < 0.7f) return 1;
		VectorCopy(tr.endpos, land);
	}
	else
	{
		if (lift > 0) return 1;
		down[2] = next[2] - HUM_FALL_SAFE - 8.f;
		tr = gi.trace(next, (float *)mins, (float *)maxs, down, NULL, MASK_PLAYERSOLID | MASK_WATER);
		if (tr.startsolid || tr.allsolid) return 1;
		if (tr.fraction == 1.0f) return 2;
		if (tr.plane.normal[2] < 0.7f || (tr.contents & MASK_WATER)) return 1;
		VectorCopy(tr.endpos, land);
		fall = p[2] - land[2];
	}
	if (gi.pointcontents(land) & (CONTENTS_LAVA | CONTENTS_SLIME | MASK_WATER)) return 1;
	*lift_out = lift;
	*fall_out = fall;
	return 0;
}

// A run-up jump across a gap from p in direction (dx, dy): the farthest-first
// search is not needed, the nearest landing of 48..128 u at about the same height
static qboolean ws_leap(const vec3_t p, int dx, int dy, vec3_t land)
{
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	vec3_t up, dir = { (float)dx, (float)dy, 0 };
	VectorNormalize(dir);
	VectorCopy(p, up);
	up[2] += 32.f;
	trace_t tr = gi.trace(p, (float *)mins, (float *)maxs, up, NULL, MASK_PLAYERSOLID);
	if (tr.fraction < 1.0f || tr.startsolid) return false;
	for (float len = 48.f; len <= 128.f; len += 16.f)
	{
		vec3_t over, down;
		VectorMA(up, len, dir, over);
		tr = gi.trace(up, (float *)mins, (float *)maxs, over, NULL, MASK_PLAYERSOLID);
		if (tr.fraction < 1.0f || tr.startsolid) return false;	// blocked further out too
		VectorCopy(over, down);
		down[2] -= 32.f + STEPSIZE + 8.f;
		tr = gi.trace(over, (float *)mins, (float *)maxs, down, NULL, MASK_PLAYERSOLID | MASK_WATER);
		if (tr.startsolid || tr.fraction == 1.0f || tr.plane.normal[2] < 0.7f || (tr.contents & MASK_WATER)) continue;
		if (fabsf(tr.endpos[2] - p[2]) > STEPSIZE + 4.f || gi.pointcontents(tr.endpos) & (CONTENTS_LAVA | CONTENTS_SLIME)) continue;
		VectorCopy(tr.endpos, land);
		return true;
	}
	return false;
}

// Lay the route ending at state goal (a node 'to' beyond it) as nodes and links. Returns the nodes added
static int hum_ws_build(int goal, int to, qboolean last_crouch)
{
	const vec3_t up = { 0, 0, 1 };
	int path[HUM_WS_DEPTH + 4], np = 0;
	for (int s = goal; s >= 0 && np < HUM_WS_DEPTH + 3; s = ws_st[s].parent) path[np++] = s;
	for (int a = 0, b = np - 1; a < b; a++, b--) { int t = path[a]; path[a] = path[b]; path[b] = t; }	// root first
	byte need[HUM_WS_DEPTH + 4] = { 0 };
	need[0] = need[np - 1] = 1;
	for (int i = 1; i < np; i++)
	{
		if (ws_st[path[i]].kind || ws_st[path[i]].crouch != ws_st[path[i - 1]].crouch) need[i] = need[i - 1] = 1;
		if (i % 3 == 0) need[i] = 1;
	}
	int added = 0, prev = INVALID, prev_i = 0;
	for (int i = 0; i < np; i++)
	{
		if (!need[i]) continue;
		int n = ws_st[path[i]].node;
		if (n == INVALID) n = hum_node_at(ws_st[path[i]].org);
		if (n == INVALID)
		{
			n = BOTLIB_AddNode(ws_st[path[i]].org, (float *)up, ws_st[path[i]].crouch ? NODE_CROUCH : NODE_MOVE);
			if (n == INVALID) return added;
			added++;
		}
		if (prev != INVALID && n != prev)
		{
			int type = NODE_MOVE;
			float fall = 0, extra = 0;
			qboolean crouch = false, leap = false;
			for (int j = prev_i + 1; j <= i; j++)
			{
				if (ws_st[path[j]].kind == 1 || ws_st[path[j]].kind == 3) type = NODE_JUMP;
				if (ws_st[path[j]].kind == 3) leap = true;
				if (ws_st[path[j]].crouch) crouch = true;
				fall += ws_st[path[j]].fall;
			}
			if (type != NODE_JUMP && fall > 0)
			{
				extra = 24.f + fall * 0.3f;
				type = fall > NODE_MAX_FALL_HEIGHT ? NODE_CROUCH_DROP : NODE_STAND_DROP;
			}
			else if (type == NODE_JUMP) extra = 48.f;
			else if (crouch) type = NODE_CROUCH;
			if (!hum_link_exists(prev, n) && BOTLIB_AddNodeLink(prev, n, type, true))
				nodes[prev].links[nodes[prev].num_links - 1].cost += extra;
			if (type == NODE_MOVE || type == NODE_CROUCH)
			{
				if (!hum_link_exists(n, prev)) BOTLIB_AddNodeLink(n, prev, type, true);	// a step or crouch-walk goes both ways
			}
			else if (leap) { if (!hum_link_exists(n, prev) && BOTLIB_AddNodeLink(n, prev, NODE_JUMP, true)) nodes[n].links[nodes[n].num_links - 1].cost += extra; }
			else hum_link_sim(n, prev);
		}
		prev = n; prev_i = i;
	}
	if (prev != INVALID && to != INVALID && prev != to)
	{
		int type = last_crouch || ws_st[goal].crouch ? NODE_CROUCH : NODE_MOVE;
		if (!hum_link_exists(prev, to)) BOTLIB_AddNodeLink(prev, to, type, true);
		if (!hum_link_exists(to, prev)) BOTLIB_AddNodeLink(to, prev, type, true);
	}
	return added;
}

// A dst node a state can step to, or INVALID
static int ws_goal(const vec3_t land, int crouch, const int *dst, int ndst)
{
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 }, cmaxs = { 16, 16, CROUCHING_MAXS2 };
	for (int k = 0; k < ndst; k++)
	{
		const float *o = nodes[dst[k]].origin;
		if (fabsf(o[0] - land[0]) > 40.f || fabsf(o[1] - land[1]) > 40.f || fabsf(o[2] - land[2]) > STEPSIZE) continue;
		trace_t tr = gi.trace(land, (float *)mins, (float *)(crouch ? cmaxs : maxs), (float *)o, NULL, MASK_PLAYERSOLID);
		if (tr.fraction == 1.0f && !tr.startsolid) return dst[k];
	}
	return INVALID;
}

// Search from the src nodes for any dst node; links the first route found
static qboolean hum_walk_connect(const int *src, int nsrc, const int *dst, int ndst, int *added)
{
	static const int dirs[8][2] = { { 16, 0 }, { -16, 0 }, { 0, 16 }, { 0, -16 }, { 16, 16 }, { 16, -16 }, { -16, 16 }, { -16, -16 } };
	int goal = -1, goal_node = INVALID;
	qboolean goal_crouch = false;
	*added = 0;
	if (!nsrc || !ndst) return false;
	if (!ws_st) { ws_st = malloc(sizeof(hum_ws_t) * HUM_WS_MAX); ws_hash = malloc(sizeof(int) * HUM_WS_HASH); }
	memset(ws_hash, -1, sizeof(int) * HUM_WS_HASH);
	ws_n = 0;
	for (int i = 0; i < nsrc; i++) ws_add(nodes[src[i]].origin, -1, src[i], 0, 0, nodes[src[i]].type == NODE_CROUCH, 0);

	for (int qh = 0; qh < ws_n && goal < 0; qh++)
	{
		const hum_ws_t s = ws_st[qh];
		if (s.depth >= HUM_WS_DEPTH) continue;
		for (int d = 0; d < 8 && goal < 0; d++)
		{
			vec3_t land;
			float lift, fall;
			int crouch = 0;
			vec3_t leap_land;
			int lidx = -1, idx = -1;
			int st = ws_step(s.org, dirs[d][0], dirs[d][1], 32.f, land, &lift, &fall);
			if (st == 1)
			{
				crouch = 1;
				st = ws_step(s.org, dirs[d][0], dirs[d][1], CROUCHING_MAXS2, land, &lift, &fall);
			}
			if (st == 0)
			{
				float net = land[2] - s.org[2];
				int kind = lift > STEPSIZE || net > STEPSIZE + 4.f ? 1 : fall > STEPSIZE + 8.f ? 2 : 0;
				idx = ws_add(land, qh, INVALID, s.depth + 1, kind, crouch, kind == 2 ? fall : 0);
				if (kind != 2) goto have_state;
			}
			if (!crouch && (st == 2 || st == 0) && ws_leap(s.org, dirs[d][0], dirs[d][1], leap_land))
				lidx = ws_add(leap_land, qh, INVALID, s.depth + 1, 3, 0, 0);
		have_state:
			if (idx >= 0 && (goal_node = ws_goal(land, crouch, dst, ndst)) != INVALID) { goal = idx; goal_crouch = crouch; }
			else if (lidx >= 0 && (goal_node = ws_goal(leap_land, 0, dst, ndst)) != INVALID) { goal = lidx; goal_crouch = false; }
		}
	}
	if (goal < 0)
	{
		if (bot_debug->value > 1)
		{
			float bd = 1e9f;
			int bs = 0, bk = 0;
			for (int s = 0; s < ws_n; s++)
				for (int k = 0; k < ndst; k++)
				{
					float d = VectorDistance(ws_st[s].org, nodes[dst[k]].origin);
					if (d < bd) { bd = d; bs = s; bk = k; }
				}
			Com_Printf("   walk search failed: closest approach %.0f u, state [%.0f %.0f %.0f] depth %d to node %d [%.0f %.0f %.0f]\n", bd, ws_st[bs].org[0], ws_st[bs].org[1], ws_st[bs].org[2], ws_st[bs].depth,
				dst[bk], nodes[dst[bk]].origin[0], nodes[dst[bk]].origin[1], nodes[dst[bk]].origin[2]);
		}
		return false;
	}
	*added = hum_ws_build(goal, goal_node, goal_crouch);
	return true;
}

// ---------------------------------------------------------------------------
// Hop search through the engine's own Pmove (the way BOTLIB_PredictJumpLink
// runs at play time): from a node, a run-up, a jump, and the double jump
// (release after takeoff, hold again: the re-jump on the first ground contact
// adds 270 to the vertical speed left over, so a block plus a wall climbs
// 90+ u that no single jump reaches). Links added from it are NODE_JUMP.
// ---------------------------------------------------------------------------
static trace_t q_gameabi hum_pm_trace(const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end)
{
	return gi.trace(start, mins, maxs, end, NULL, MASK_PLAYERSOLID);
}

static int hum_hop_budget;	// Pmove frames left for the whole build

// 0: no way, 1: a hop, 2: plain running does it (a slope the stepping search misses)
static int hum_pm_hop(const vec3_t from, const vec3_t to)
{
	static const float yaws[7] = { 0, 15, -15, 30, -30, 45, -45 };
	static const int runups[5] = { 0, 4, 8, 16, 28 }, djs[6] = { 0, 2, 4, 7, 11, 16 };
	static const int walks[3] = { 0, 1, 2 };	// index into yaws (0, +15, -15) for the no-jump variants
	float base = RAD2DEG(atan2f(to[1] - from[1], to[0] - from[0]));
	for (int w = 0; w < 3; w++)
	{
		pmove_t pm;
		memset(&pm, 0, sizeof(pm));
		pm.s.pm_type = PM_NORMAL;
		pm.s.gravity = sv_gravity->value;
		for (int i = 0; i < 3; i++) pm.s.origin[i] = from[i] * 8;
		pm.trace = hum_pm_trace;
		pm.pointcontents = gi.pointcontents;
		for (int n = 0; n < 64 && hum_hop_budget > 0; n++, hum_hop_budget--)
		{
			memset(&pm.cmd, 0, sizeof(pm.cmd));
			pm.cmd.msec = 25;
			pm.cmd.forwardmove = SPEED_RUN;
			pm.cmd.angles[YAW] = ANGLE2SHORT(base + yaws[walks[w]]);
			pm.s.pm_time = pm.cmd.msec / 8;
			pm.snapinitial = false;
			pm.numtouch = 0;
			gi.Pmove(&pm);
			vec3_t org;
			for (int i = 0; i < 3; i++) org[i] = pm.s.origin[i] * 0.125f;
			if (pm.waterlevel > 0 || org[2] < from[2] - 40.f || (gi.pointcontents(org) & (CONTENTS_LAVA | CONTENTS_SLIME))) break;
			if (pm.groundentity && VectorDistanceXY(org, (float *)to) <= 40.f && fabsf(org[2] - to[2]) <= 28.f) return 2;
		}
	}
	for (int dj = 0; dj < 6; dj++)
		for (int ru = 0; ru < 5; ru++)
			for (int y = 0; y < 7; y++)
			{
				pmove_t pm;
				memset(&pm, 0, sizeof(pm));
				pm.s.pm_type = PM_NORMAL;
				pm.s.gravity = sv_gravity->value;
				for (int i = 0; i < 3; i++) pm.s.origin[i] = from[i] * 8;
				pm.trace = hum_pm_trace;
				pm.pointcontents = gi.pointcontents;
				qboolean airborne = false;
				for (int n = 0; n < 64 && hum_hop_budget > 0; n++, hum_hop_budget--)
				{
					memset(&pm.cmd, 0, sizeof(pm.cmd));
					pm.cmd.msec = 25;
					pm.cmd.forwardmove = SPEED_RUN;
					pm.cmd.angles[YAW] = ANGLE2SHORT(base + yaws[y]);
					int run = runups[ru];
					pm.cmd.upmove = n >= run && (!djs[dj] || n == run || n >= run + djs[dj]) ? SPEED_RUN : 0;
					pm.s.pm_time = pm.cmd.msec / 8;
					pm.snapinitial = false;
					pm.numtouch = 0;
					gi.Pmove(&pm);
					vec3_t org;
					for (int i = 0; i < 3; i++) org[i] = pm.s.origin[i] * 0.125f;
					if (pm.waterlevel > 0 || org[2] < from[2] - 40.f || (gi.pointcontents(org) & (CONTENTS_LAVA | CONTENTS_SLIME))) break;
					if (!pm.groundentity) airborne = true;
					else if (airborne && VectorDistanceXY(org, (float *)to) <= 40.f && fabsf(org[2] - to[2]) <= 28.f) return 1;
					else if (airborne && !djs[dj]) break;
				}
			}
	return false;
}

// Hops into the component of repr from the core nodes around it, nearest pairs first
static int hum_jump_connect(const int *src, int nsrc, const int *dst, int ndst, float maxd, float maxdz)
{
	int made = 0, tried = 0;
	const int PER = 24, MAXTRY = 800;
	for (int k = 0; k < ndst && made < 3 && tried < MAXTRY; k++)
	{
		int b = dst[k], best[24];
		float bd[24];
		for (int m = 0; m < PER; m++) { best[m] = INVALID; bd[m] = 1e9f; }
		for (int i = 0; i < nsrc; i++)
		{
			int a = src[i];
			float dz = nodes[b].origin[2] - nodes[a].origin[2], d = VectorDistanceXY(nodes[a].origin, nodes[b].origin);
			if (nodes[a].type == NODE_LADDER || nodes[a].num_links + 1 >= MAXLINKS || d > maxd || dz < -24.f || dz > maxdz || hum_link_exists(a, b)) continue;
			d += fabsf(dz) * 0.25f;
			for (int m = 0; m < PER; m++)
				if (d < bd[m]) { for (int q = PER - 1; q > m; q--) { best[q] = best[q - 1]; bd[q] = bd[q - 1]; } best[m] = a; bd[m] = d; break; }
		}
		for (int m = 0; m < PER && best[m] != INVALID; m++)
		{
			tried++;
			int hop = hum_pm_hop(nodes[best[m]].origin, nodes[b].origin);
			if (!hop) continue;
			if (BOTLIB_AddNodeLink(best[m], b, hop == 2 ? NODE_MOVE : NODE_JUMP, true))
			{
				if (hop == 1) nodes[best[m]].links[nodes[best[m]].num_links - 1].cost += 48.f + 24.f;
				made++;
				if (bot_debug->value > 1)
					Com_Printf("   hop link %d [%.0f %.0f %.0f] -> %d [%.0f %.0f %.0f]\n", best[m], nodes[best[m]].origin[0], nodes[best[m]].origin[1], nodes[best[m]].origin[2], b, nodes[b].origin[0], nodes[b].origin[1], nodes[b].origin[2]);
			}
			break;
		}
	}
	if (bot_debug->value > 1) Com_Printf("   hop search: %d pairs simulated, %d links\n", tried, made);
	return made;
}

// Ladder brushes near the given nodes the autogen missed or left unconnected
static int hum_repair_ladders(const int *around, int n_around)
{
	hum_ladcand_t *lc = malloc(sizeof(hum_ladcand_t) * HUM_LADDER_MAX);
	int nlc = 0, made = 0;
	for (int i = 0; i < n_around && nlc < HUM_LADDER_MAX; i++)
		hum_ladder_probe(nodes[around[i]].origin, lc, &nlc);
	for (int c = 0; c < nlc; c++)
	{
		qboolean live = false;	// a chain already stands on this ladder
		for (int i = 0; i < numnodes && !live; i++)
			if (nodes[i].inuse && nodes[i].type == NODE_LADDER && VectorDistanceXY(nodes[i].origin, lc[c].p) < 40.f && fabsf(nodes[i].origin[2] - lc[c].p[2]) < 160.f) live = true;
		if (live) continue;
		vec3_t range;
		int r = hum_ladder_make(lc[c].p, lc[c].s, range, numnodes);
		if (bot_debug->value > 1)
			Com_Printf("   repair ladder at [%.0f %.0f] facing [%.0f %.0f] climb z %.0f..%.0f: %s\n", lc[c].p[0], lc[c].p[1], lc[c].s[0], lc[c].s[1], range[0], range[1],
				r == LAD_OK ? "linked" : r == LAD_SHORT ? "too short" : r == LAD_NOFLOOR ? "no floor at foot" : r == LAD_NOTOP ? "no landing at top" : "not connected");
		if (r == LAD_OK) made++;
	}
	free(lc);
	return made;
}

// Chains for the ladder brushes the NavCheck found without one: probe from points around each
static int hum_repair_ladder_boxes(void)
{
	hum_ladcand_t *lc = malloc(sizeof(hum_ladcand_t) * HUM_LADDER_MAX);
	int made = 0;
	for (int u = 0; u < hum_num_unchained; u++)
	{
		int nlc = 0;
		float cx = (hum_unchained[u][0][0] + hum_unchained[u][1][0]) * 0.5f, cy = (hum_unchained[u][0][1] + hum_unchained[u][1][1]) * 0.5f;
		for (float z = hum_unchained[u][0][2]; z <= hum_unchained[u][1][2] && nlc < HUM_LADDER_MAX; z += 32.f)
			for (int d = 0; d < 8; d++)
			{
				float ang = d * (6.2831853f / 8.f);
				vec3_t org = { cx + cosf(ang) * 56.f, cy + sinf(ang) * 56.f, z - 24.f };
				hum_ladder_probe(org, lc, &nlc);
			}
		{
			// A post in a notch (crossfire, 8 u): the sweeps from the ring miss it, stand flush at each face instead
			float zm = (hum_unchained[u][0][2] + hum_unchained[u][1][2]) * 0.5f;
			float hx = (hum_unchained[u][1][0] - hum_unchained[u][0][0]) * 0.5f + 16.5f, hy = (hum_unchained[u][1][1] - hum_unchained[u][0][1]) * 0.5f + 16.5f;
			static const float dirs[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
			for (int d = 0; d < 4 && nlc < HUM_LADDER_MAX; d++)
				for (float off = -32.f; off <= 32.f && nlc < HUM_LADDER_MAX; off += 4.f)
					for (float dz = 0; dz <= 24.f; dz += 24.f)
					{
						vec3_t sd = { dirs[d][0], dirs[d][1], 0 };
						vec3_t pp = { cx + sd[0] * (dirs[d][0] ? hx : 0) + sd[1] * off * 0 + (dirs[d][0] ? 0 : off), cy + sd[1] * (dirs[d][1] ? hy : 0) + (dirs[d][1] ? 0 : off), zm + dz };
						if (hum_ladder_contact(pp, sd, pp[2]) != 1) continue;
						VectorCopy(pp, lc[nlc].p);
						VectorCopy(sd, lc[nlc].s);
						nlc++;
						dz = 99.f;
						off += 28.f;
					}
		}
		for (int c = 0; c < nlc; c++)
		{
			qboolean live = false;
			for (int i = 0; i < numnodes && !live; i++)
				if (nodes[i].inuse && nodes[i].type == NODE_LADDER && VectorDistanceXY(nodes[i].origin, lc[c].p) < 40.f && fabsf(nodes[i].origin[2] - lc[c].p[2]) < 160.f) live = true;
			if (live) continue;
			vec3_t range;
			int r = hum_ladder_make(lc[c].p, lc[c].s, range, numnodes);
			if (bot_debug->value > 1)
				Com_Printf("   repair ladder brush at [%.0f %.0f] facing [%.0f %.0f] climb z %.0f..%.0f: %s\n", lc[c].p[0], lc[c].p[1], lc[c].s[0], lc[c].s[1], range[0], range[1],
					r == LAD_OK ? "linked" : r == LAD_SHORT ? "too short" : r == LAD_NOFLOOR ? "no floor at foot" : r == LAD_NOTOP ? "no landing at top" : "not connected");
			if (r == LAD_OK) made++;
		}
	}
	free(lc);
	return made;
}

// Connect the strongly connected component holding node repr to the core: walk
// routes out of it and into it, then ladders. Returns true once repr is in the core
static qboolean hum_repair_comp(int repr, int *routes, int *ladders)
{
	// Sized for the limit, not today's numnodes: the routes below add nodes between SCC passes
	int *comp = malloc(sizeof(int) * MAX_PNODES);
	int *src = malloc(sizeof(int) * MAX_PNODES), *dst = malloc(sizeof(int) * MAX_PNODES);
	qboolean ok = false;
	for (int round = 0, progress = -1; round < 3 && !ok; round++)
	{
		if (BOTLIB_NAV_InCore(repr)) { ok = true; break; }
		if (progress == *routes + *ladders) break;	// the last round changed nothing
		progress = *routes + *ladders;
		BOTLIB_NAV_ComputeSCC(comp);
		int nsrc = 0, ndst = 0, added, members = 0;
		for (int i = 0; i < numnodes; i++) if (comp[i] == comp[repr] && comp[i] != INVALID) members++;
		int stride = members / 300 + 1;
		for (int i = 0, m = 0; i < numnodes; i++)
			if (nodes[i].inuse && comp[i] == comp[repr] && nodes[i].type != NODE_WATER && m++ % stride == 0) src[nsrc++] = i;
		for (int i = 0; i < numnodes; i++)
		{
			if (!nodes[i].inuse || !BOTLIB_NAV_InCore(i) || nodes[i].type == NODE_WATER) continue;
			for (int k = 0; k < nsrc; k++)
				if (VectorDistance(nodes[i].origin, nodes[src[k]].origin) < HUM_WS_DEPTH * HUM_WS_STEP) { dst[ndst++] = i; break; }
		}
		const byte *reach = BOTLIB_NAV_ReachableFrom(repr);
		qboolean to_core = false;
		for (int k = 0; k < numnodes && reach && !to_core; k++) if (reach[k] && nodes[k].inuse && BOTLIB_NAV_InCore(k)) to_core = true;
		added = 0;
		qboolean fwd_ok = to_core ? true : hum_walk_connect(src, nsrc, dst, ndst, &added);
		if (fwd_ok && !to_core) (*routes)++;
		if (bot_debug->value > 1) Com_Printf("   repair comp of node %d [%.0f %.0f %.0f] (%d nodes) round %d: out %s (%d src, %d dst, %d states, %d nodes added)\n", repr, nodes[repr].origin[0], nodes[repr].origin[1], nodes[repr].origin[2], members, round, fwd_ok ? "routed" : "no route", nsrc, ndst, ws_n, added);
		if (BOTLIB_NAV_InCore(repr)) { ok = true; break; }
		// and back in: from the core nodes around, to this component
		int nsrc2 = ndst, nsrc_all = ndst, ndst2 = 0;
		int *src2 = malloc(sizeof(int) * (nsrc2 + 1));
		memcpy(src2, dst, sizeof(int) * nsrc2);
		int *src_walk = malloc(sizeof(int) * 601);
		if (nsrc2 > 600)
		{
			// every n-th core node, not the first 600 (they may all lie on the far side of the map)
			for (int i = 0; i < 600; i++) src_walk[i] = src2[(int)((long)i * nsrc2 / 600)];
			nsrc2 = 600;
		}
		else memcpy(src_walk, src2, sizeof(int) * nsrc2);
		BOTLIB_NAV_ComputeSCC(comp);
		for (int i = 0; i < numnodes; i++) if (nodes[i].inuse && comp[i] == comp[repr] && nodes[i].type != NODE_WATER) dst[ndst2++] = i;
		int core_node = INVALID;
		for (int i = 0; i < numnodes && core_node == INVALID; i++) if (nodes[i].inuse && BOTLIB_NAV_InCore(i)) core_node = i;
		const byte *from_core = core_node == INVALID ? NULL : BOTLIB_NAV_ReachableFrom(core_node);
		qboolean from_ok = from_core && from_core[repr];
		qboolean back_ok = from_ok ? true : hum_walk_connect(src_walk, nsrc2, dst, ndst2, &added);
		if (back_ok && !from_ok) (*routes)++;
		if (bot_debug->value > 1) Com_Printf("   repair comp of node %d round %d: in %s (%d src, %d dst, %d states, %d nodes added)\n", repr, round, back_ok ? "routed" : "no route", nsrc2, ndst2, ws_n, added);
		if (!back_ok && !BOTLIB_NAV_InCore(repr)) (*routes) += hum_jump_connect(src2, nsrc_all, dst, ndst2, 170.f, 150.f) > 0;
		free(src2); free(src_walk);
		if (BOTLIB_NAV_InCore(repr)) { ok = true; break; }
		if (round == 0)
		{
			int *around = malloc(sizeof(int) * numnodes), na = 0;
			BOTLIB_NAV_ComputeSCC(comp);
			for (int i = 0; i < numnodes; i++) if (nodes[i].inuse && comp[i] == comp[repr] && nodes[i].type != NODE_WATER && na < 400) around[na++] = i;
			*ladders += hum_repair_ladders(around, na);
			free(around);
		}
	}
	if (!ok && !BOTLIB_NAV_InCore(repr) && bot_debug->value > 1)
	{
		const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
		BOTLIB_NAV_ComputeSCC(comp);
		int shown = 0;
		for (int i = 0; i < hum_num_edges && shown < 10; i++)
		{
			const hum_edge_t *e = &hum_edges[i];
			int b = hum_node_in_cell(e->bx, e->by, e->bz), a = hum_node_in_cell(e->ax, e->ay, e->az);
			if (b == INVALID || comp[b] != comp[repr] || (a != INVALID && comp[a] == comp[repr])) continue;
			shown++;
			Com_Printf("   human way in: cell [%d %d %d] -> [%d %d %d] x%d, node %d -> %d", e->ax, e->ay, e->az, e->bx, e->by, e->bz, e->count, a, b);
			if (a != INVALID)
			{
				hum_phys_t ph;
				trace_t tr = gi.trace(nodes[a].origin, (float *)mins, (float *)maxs, nodes[b].origin, NULL, MASK_PLAYERSOLID);
				Com_Printf(" [%.0f %.0f %.0f] -> [%.0f %.0f %.0f] frac %.2f sim %s", nodes[a].origin[0], nodes[a].origin[1], nodes[a].origin[2],
					nodes[b].origin[0], nodes[b].origin[1], nodes[b].origin[2], tr.fraction, hum_phys_names[hum_phys_sim(nodes[a].origin, nodes[b].origin, HUM_JUMP_LIP_HUMAN, &ph)]);
			}
			Com_Printf("\n");
		}
	}
	free(comp); free(src); free(dst);
	return ok || BOTLIB_NAV_InCore(repr);
}

// Node a spawn point stands on (existing, else new at the floor under it)
static int hum_spawn_node(const edict_t *spot)
{
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 }, up = { 0, 0, 1 };
	int nodelist[MAX_NODELIST];
	int n = BOTLIB_NodeTouchNodes((float *)spot->s.origin, (float *)vec3_origin, 32, (float *)mins, (float *)maxs, nodelist, MAX_NODELIST, INVALID);
	int pick = hum_pick_spawn_node(spot->s.origin, nodelist, n);
	if (pick != INVALID) return pick;
	vec3_t end;
	VectorCopy(spot->s.origin, end);
	end[2] -= 512.f;
	trace_t tr = gi.trace(spot->s.origin, (float *)mins, (float *)maxs, end, NULL, MASK_PLAYERSOLID);
	if (bot_debug->value > 1) Com_Printf("   spawn [%.0f %.0f %.0f] has no node: drop trace startsolid %d frac %.2f end z %.0f contents %x\n", spot->s.origin[0], spot->s.origin[1], spot->s.origin[2], tr.startsolid, tr.fraction, tr.endpos[2], gi.pointcontents(spot->s.origin));
	if (tr.startsolid || tr.fraction == 1.0f) return INVALID;
	if (hum_wet_deep(tr.endpos))
	{
		// Spawns above a pool: the spawn drops into deep water, so the node stands
		// at the spawn and links down to a water node at the splashdown
		vec3_t splash = { tr.endpos[0], tr.endpos[1], tr.endpos[2] };
		float surface = hum_water_surface(splash);
		splash[2] = fminf(splash[2] + 24.f, surface - 24.f);
		int node = BOTLIB_AddNode((float *)spot->s.origin, (float *)up, NODE_MOVE);
		int w = BOTLIB_AddNode(splash, (float *)up, NODE_WATER), wn[4];
		if (node == INVALID || w == INVALID) return node;
		hum_nearest_water(splash, wn);
		for (int k = 0; k < 4 && wn[k] != INVALID; k++)
		{
			if (BOTLIB_AddNodeLink(wn[k], w, NODE_WATER, true)) nodes[wn[k]].links[nodes[wn[k]].num_links - 1].cost *= HUM_WATER_SWIM_COST;
			if (BOTLIB_AddNodeLink(w, wn[k], NODE_WATER, true)) nodes[w].links[nodes[w].num_links - 1].cost *= HUM_WATER_SWIM_COST;
		}
		if (BOTLIB_AddNodeLink(node, w, NODE_MOVE, true)) nodes[node].links[nodes[node].num_links - 1].cost += 150.f;
		if (bot_debug->value) Com_Printf("%s: spawn [%.0f %.0f %.0f] drops into a pool: water node %d at [%.0f %.0f %.0f] (surface %.0f), %d swim links\n", __func__, spot->s.origin[0], spot->s.origin[1], spot->s.origin[2], w, splash[0], splash[1], splash[2], surface, nodes[w].num_links);
		return node;
	}
	int node = BOTLIB_AddNode(tr.endpos, (float *)up, NODE_MOVE);
	if (node != INVALID) hum_repair_links(node, 256.f, 24);
	return node;
}

// Spawn pockets that only a swim leaves: bots do not take wet routes, so a team whose spawn bank
// has no dry way out sits there the whole round. Walk and hop routes from the pocket to the dry core.
static int hum_repair_dry(const int *spawns, int nspawn)
{
	// Sized for the limit: the routes below add nodes between rounds
	int *comp = malloc(sizeof(int) * MAX_PNODES), *src = malloc(sizeof(int) * MAX_PNODES), *dst = malloc(sizeof(int) * MAX_PNODES);
	int *csize = malloc(sizeof(int) * (MAX_PNODES + 1)), made = 0;
	for (int k = 0; k < nspawn; k++)
	{
		for (int round = 0; round < 3; round++)
		{
			int nc = BOTLIB_NAV_ComputeSCCDry(comp), core = 0, s = spawns[k];
			memset(csize, 0, sizeof(int) * (nc + 1));
			for (int i = 0; i < numnodes; i++) if (comp[i] != INVALID) csize[comp[i]]++;
			for (int c = 0; c < nc; c++) if (csize[c] > csize[core]) core = c;
			if (bot_debug->value > 1 && round == 0) Com_Printf("   dry check spawn node %d: comp %d, core %d (%d nodes of %d dry components)\n", s, s == INVALID ? -9 : comp[s], core, csize[core], nc);
			if (s == INVALID || comp[s] == INVALID || comp[s] == core) break;
			int nsrc = 0, ndst = 0, added = 0, stride = csize[comp[s]] / 200 + 1, m = 0;
			for (int i = 0; i < numnodes; i++)
				if (comp[i] == comp[s] && nodes[i].type != NODE_LADDER && m++ % stride == 0) src[nsrc++] = i;
			for (int i = 0; i < numnodes; i++)
			{
				if (comp[i] != core || nodes[i].type == NODE_LADDER) continue;
				for (int q = 0; q < nsrc; q++)
					if (VectorDistanceXY(nodes[i].origin, nodes[src[q]].origin) < 330.f && VectorDistance(nodes[i].origin, nodes[src[q]].origin) < 420.f) { dst[ndst++] = i; break; }
			}
			qboolean ok = hum_walk_connect(src, nsrc, dst, ndst, &added);
			int hops = ok ? 0 : hum_jump_connect(src, nsrc, dst, ndst, 330.f, 200.f);
			made += ok + (hops > 0);
			if (bot_debug->value) Com_Printf("   dry pocket of spawn node %d [%.0f %.0f %.0f] (%d nodes) round %d: %s (%d src, %d dst, %d hop links)\n", s, nodes[s].origin[0], nodes[s].origin[1], nodes[s].origin[2], csize[comp[s]], round, ok ? "walk route" : hops ? "hop links" : "no route", nsrc, ndst, hops);
			if (!ok && !hops) break;
		}
	}
	free(comp); free(src); free(dst); free(csize);
	return made;
}

// Small groups of nodes nothing links to and that link to nothing (item nodes in sealed pits, stray
// samples): no bot can ever use them, so take them out of the graph instead of counting them as holes
#define HUM_POCKET_MAX 40
static int hum_prune_pockets(void)
{
	int *comp = malloc(sizeof(int) * numnodes);
	int nc = BOTLIB_NAV_ComputeSCC(comp), dropped = 0;
	int *csize = calloc(nc + 1, sizeof(int));
	byte *linked = calloc(nc + 1, 1);
	for (int i = 0; i < numnodes; i++) if (nodes[i].inuse && comp[i] != INVALID) csize[comp[i]]++;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || comp[i] == INVALID) continue;
		for (int l = 0; l < nodes[i].num_links; l++)
		{
			int t = nodes[i].links[l].targetNode;
			if (t == INVALID || t < 0 || t >= numnodes || !nodes[t].inuse || comp[t] == INVALID || comp[t] == comp[i]) continue;
			linked[comp[i]] = linked[comp[t]] = 1;
		}
	}
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || comp[i] == INVALID || linked[comp[i]] || csize[comp[i]] > HUM_POCKET_MAX || BOTLIB_NAV_InCore(i)) continue;
		if (nodes[i].type == NODE_SPAWNPOINT) continue;
		nodes[i].inuse = false;
		nodes[i].num_links = 0;
		for (int l = 0; l < MAXLINKS; l++) nodes[i].links[l].targetNode = INVALID;
		dropped++;
	}
	free(comp); free(csize); free(linked);
	return dropped;
}

void BOTLIB_HUMAN_RepairFromHumans(void)
{
	if (!numnodes) return;
	unsigned t0 = hum_ms();
	const vec3_t up = { 0, 0, 1 };
	int before = numnodes;
	int *repr = malloc(sizeof(int) * (2 * HUM_NC_MAX_TARGETS + HUM_MAX_SPAWNS)), nrepr = 0;	// spawns and water exits stop at targets + spawns, then up to targets more
	int tnode[HUM_NC_MAX_TARGETS];
	Q_snprintf(hum_nc_tag, sizeof(hum_nc_tag), "NAVCHECK %s repair", level.mapname);
	hum_hop_budget = 20000000;

	// Spawn points need a node in the core
	const char *classes[] = { "info_player_deathmatch", "info_player_team1", "info_player_team2", NULL };
	int nspawn = 0, spawn_nodes[HUM_MAX_SPAWNS], nsn = 0;
	for (int c = 0; classes[c]; c++)
	{
		edict_t *spot = NULL;
		while ((spot = G_Find(spot, FOFS(classname), (char *)classes[c])) != NULL && nrepr < HUM_NC_MAX_TARGETS + HUM_MAX_SPAWNS)
		{
			int n = hum_spawn_node(spot);
			nspawn++;
			if (n != INVALID) { repr[nrepr++] = n; if (nsn < HUM_MAX_SPAWNS) spawn_nodes[nsn++] = n; }
		}
	}

	// Bank nodes of the water exits must reach the core too
	for (int i = 0; i < hum_water_exit_count && nrepr < HUM_NC_MAX_TARGETS + HUM_MAX_SPAWNS; i++)
		if (hum_water_exit_land[i] != INVALID && nodes[hum_water_exit_land[i]].inuse) repr[nrepr++] = hum_water_exit_land[i];

	// Uncovered human cells get a node at the floor and the nearest links
	hum_target_t *tg = NULL;
	int nt = 0, dwell_n, airborne;
	if (hum_load_cells())
	{
		tg = malloc(sizeof(hum_target_t) * HUM_NC_MAX_TARGETS);
		nt = hum_collect_targets(tg, &dwell_n, &airborne);
		for (int i = 0; i < nt; i++)
		{
			tnode[i] = INVALID;
			if (hum_covered(tg[i].pos, NULL)) continue;
			int n = hum_node_at(tg[i].pos);
			if (n == INVALID) n = BOTLIB_AddNode(tg[i].pos, (float *)up, NODE_MOVE);
			if (n == INVALID) continue;
			tnode[i] = n;
			hum_repair_links(n, 256.f, 24);
			repr[nrepr++] = n;
		}
	}

	// Every component those nodes sit in (and any sizeable island) must reach the core
	int routes = 0, ladders = hum_repair_ladder_boxes(), comps = 0, joined = 0;
	for (int i = 0; i < nrepr; i++)
	{
		if (BOTLIB_NAV_InCore(repr[i])) continue;
		comps++;
		if (hum_repair_comp(repr[i], &routes, &ladders)) joined++;
	}
	int *comp = malloc(sizeof(int) * numnodes);
	int nc = BOTLIB_NAV_ComputeSCC(comp);
	int *csize = calloc(nc + 1, sizeof(int)), *first = malloc(sizeof(int) * (nc + 1));
	for (int c = 0; c < nc; c++) first[c] = INVALID;
	for (int i = 0; i < numnodes; i++) if (comp[i] != INVALID) { csize[comp[i]]++; if (first[comp[i]] == INVALID) first[comp[i]] = i; }
	int *islands = malloc(sizeof(int) * (nc + 1)), ni = 0;
	for (int c = 0; c < nc; c++)
		if (csize[c] >= 8 && first[c] != INVALID && !BOTLIB_NAV_InCore(first[c])) islands[ni++] = first[c];
	free(comp); free(csize); free(first);
	for (int i = 0; i < ni; i++)
	{
		if (BOTLIB_NAV_InCore(islands[i])) continue;
		comps++;
		if (hum_repair_comp(islands[i], &routes, &ladders)) joined++;
	}
	free(islands);
	int dry = hum_repair_dry(spawn_nodes, nsn);

	for (int i = 0; i < nt; i++)
	{
		const hum_cell_t *c = &hum_cells[tg[i].cell];
		float nd = 0;
		if (tnode[i] == INVALID) continue;
		Com_Printf("%s cell [%d %d %d] at [%.0f %.0f %.0f] node %d: %s\n", hum_nc_tag, c->cx, c->cy, c->cz, tg[i].pos[0], tg[i].pos[1], tg[i].pos[2], tnode[i],
			hum_covered(tg[i].pos, &nd) ? "connected" : "NOT connected");
	}
	free(tg);
	free(repr);
	int dead = hum_prune_pockets();
	BOTLIB_NAV_GraphChanged();
	Com_Printf("%s %d spawn points, %d human cells repaired; %d components tried, %d joined the core (%d walk routes, %d ladders); %d dry spawn-pocket routes; %d nodes of unreachable pockets dropped; nodes %d -> %d (%u ms)\n", hum_nc_tag,
		nspawn, nt, comps, joined, routes, ladders, dry, dead, before, numnodes, hum_ms() - t0);
}

void BOTLIB_HUMAN_Load(void)
{
	hum_free_node_weights();

	if (!numnodes || !hum_load_cells())
		return;

	// Per-node weights
	node_hum_count = numnodes;
	node_hum_early = calloc(numnodes, sizeof(float));
	node_hum_late = calloc(numnodes, sizeof(float));
	node_hum_dwell = calloc(numnodes, sizeof(float));
	float max_early = 0, max_late = 0, max_kills = 0, max_danger = 0;
	int covered = 0;
	node_hum_kills = calloc(numnodes, sizeof(float));
	node_hum_danger = calloc(numnodes, sizeof(float));
	node_hum_sniper = calloc(numnodes, sizeof(float));
	float *deaths = calloc(numnodes, sizeof(float));
	float max_sniper = 0;
	for (int i = 0; i < numnodes; i++)
	{
		hum_node_sample(nodes[i].origin, &node_hum_early[i], &node_hum_late[i], &node_hum_dwell[i], &node_hum_kills[i], &deaths[i], &node_hum_sniper[i]);
		if (node_hum_sniper[i] > max_sniper) max_sniper = node_hum_sniper[i];
		if (node_hum_early[i] + node_hum_late[i] > 0) covered++;
		if (node_hum_early[i] > max_early) max_early = node_hum_early[i];
		if (node_hum_late[i] > max_late) max_late = node_hum_late[i];
		if (node_hum_kills[i] > max_kills) max_kills = node_hum_kills[i];
		// Danger: deaths here relative to kills scored here. A spot where
		// humans die a lot and kill little is an open kill zone.
		node_hum_danger[i] = deaths[i] / (node_hum_kills[i] + 2.0f);
		if (node_hum_danger[i] > max_danger) max_danger = node_hum_danger[i];
	}
	for (int i = 0; i < numnodes; i++)
	{
		if (max_early > 0) node_hum_early[i] /= max_early;
		if (max_late > 0) node_hum_late[i] /= max_late;
		if (max_kills > 0) node_hum_kills[i] /= max_kills;
		if (max_danger > 0) node_hum_danger[i] /= max_danger;
		if (max_sniper > 0) node_hum_sniper[i] /= max_sniper;
		// Late in a round humans hold positions they can kill from (cover +
		// sightlines): blend "kills scored from here" into the late weight
		node_hum_late[i] = 0.4f * node_hum_late[i] + 0.6f * node_hum_kills[i];
	}
	free(deaths);

	// Gap links: the autogen links two nodes whenever the straight box trace
	// between them is clear -- including across a river or a drop. Sample the
	// segment and make links with no floor (or water) beneath prohibitively
	// expensive so bots don't walk off into the water (cliff2).
	int gap_links = 0;
	{
		const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
		for (int i = 0; i < numnodes; i++)
		{
			if (nodes[i].type == NODE_WATER) continue;
			for (int l = 0; l < nodes[i].num_links; l++)
			{
				int t = nodes[i].links[l].targetNode;
				if (t == INVALID || t >= numnodes || nodes[t].type == NODE_WATER || nodes[i].links[l].targetNodeType == NODE_LADDER) continue;
				float dxy = VectorDistanceXY(nodes[i].origin, nodes[t].origin);
				if (dxy < 40.f) continue;
				qboolean gap = false;
				for (float f = 0.25f; f < 1.0f && !gap; f += 0.25f)
				{
					vec3_t mid, down;
					mid[0] = nodes[i].origin[0] + f * (nodes[t].origin[0] - nodes[i].origin[0]);
					mid[1] = nodes[i].origin[1] + f * (nodes[t].origin[1] - nodes[i].origin[1]);
					mid[2] = (nodes[i].origin[2] > nodes[t].origin[2] ? nodes[i].origin[2] : nodes[t].origin[2]) + 8.f;
					VectorCopy(mid, down);
					down[2] = (nodes[i].origin[2] < nodes[t].origin[2] ? nodes[i].origin[2] : nodes[t].origin[2]) - 96.f;
					trace_t tr = gi.trace(mid, (float *)mins, (float *)maxs, down, NULL, MASK_PLAYERSOLID | MASK_WATER);
					if (tr.startsolid) continue; // inside geometry at the top sample; ignore
					if (tr.fraction == 1.0f || (tr.contents & MASK_WATER)) gap = true;
				}
				if (gap)
				{
					nodes[i].links[l].cost *= 40.f;
					gap_links++;
				}
			}
		}
	}

	// Walk validation: the autogen links two nodes when a straight box trace
	// between their origins is clear -- through the air. A player walks on the
	// floor and hits lips, steps and corners that trace never touches, which
	// is how bots end up pushing into house corners. Simulate the walk: step
	// toward the target in 16 u increments with STEPSIZE step-ups and floor
	// snapping; links that can't be walked cost x40.
	int unwalkable = 0, walk_checked = 0;
	{
		const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
		unsigned t0 = hum_ms();
		for (int i = 0; i < numnodes; i++)
		{
			if (nodes[i].type == NODE_WATER) continue;
			for (int l = 0; l < nodes[i].num_links; l++)
			{
				int t = nodes[i].links[l].targetNode;
				if (t == INVALID || t >= numnodes || nodes[t].type == NODE_WATER) continue;
				int lt = nodes[i].links[l].targetNodeType;
				if (lt == NODE_JUMP || lt == NODE_BOXJUMP || lt == NODE_JUMPPAD || lt == NODE_LADDER || lt == NODE_LADDER_UP ||
					lt == NODE_LADDER_DOWN || lt == NODE_STAND_DROP || lt == NODE_CROUCH_DROP || lt == NODE_UNSAFE_DROP ||
					lt == NODE_PLATFORM || lt == NODE_TELEPORTER || lt == NODE_DOOR || lt == NODE_POI_LOOKAT)
					continue; // typed traversals are handled by their own movement code
				float dxy = VectorDistanceXY(nodes[i].origin, nodes[t].origin);
				if (dxy < 24.f) continue;
				walk_checked++;
				vec3_t pos, dir;
				VectorCopy(nodes[i].origin, pos);
				VectorSubtract(nodes[t].origin, nodes[i].origin, dir);
				dir[2] = 0;
				VectorNormalize(dir);
				qboolean ok = true, wet_drop = false;
				int guard = 0;
				while (VectorDistanceXY(pos, nodes[t].origin) > 20.f && guard++ < 40)
				{
					vec3_t next;
					VectorMA(pos, 16.f, dir, next);
					trace_t tr = gi.trace(pos, (float *)mins, (float *)maxs, next, NULL, MASK_PLAYERSOLID);
					if (tr.fraction < 1.0f)
					{
						// try stepping up
						vec3_t up, upnext;
						VectorCopy(pos, up); up[2] += STEPSIZE;
						VectorCopy(next, upnext); upnext[2] += STEPSIZE;
						tr = gi.trace(up, (float *)mins, (float *)maxs, upnext, NULL, MASK_PLAYERSOLID);
						if (tr.fraction < 1.0f || tr.startsolid) { ok = false; break; }
						VectorCopy(upnext, next);
					}
					// snap to floor (or detect a drop)
					vec3_t down;
					VectorCopy(next, down); down[2] -= STEPSIZE + 8.f;
					tr = gi.trace(next, (float *)mins, (float *)maxs, down, NULL, MASK_PLAYERSOLID);
					if (tr.fraction == 1.0f) // drop deeper than a step
					{
						ok = false;
						vec3_t far = { next[0], next[1], next[2] - 400.f };
						trace_t wt = gi.trace(next, (float *)mins, (float *)maxs, far, NULL, MASK_PLAYERSOLID);
						wet_drop = !wt.startsolid && wt.fraction < 1.0f && (gi.pointcontents(tv(wt.endpos[0], wt.endpos[1], wt.endpos[2] + 24.f)) & MASK_WATER);
						break;
					}
					VectorCopy(tr.endpos, pos);
				}
				if (ok && fabsf(pos[2] - nodes[t].origin[2]) > STEPSIZE + 8.f)
					ok = false; // arrived beside the node but not at its level (lip)
				if (!ok && wet_drop)
				{
					hum_remove_link(i, l--);	// a plain move that walks off an edge into water
					unwalkable++;
				}
				else if (!ok)
				{
					nodes[i].links[l].cost *= 40.f;
					unwalkable++;
				}
			}
		}
		Com_Printf("%s INFO: %s: walk-validated %d links, %d unwalkable made dear (%u ms)\n", __func__, level.mapname, walk_checked, unwalkable, hum_ms() - t0);
	}

	// Danger into path costs: route around open kill zones unless there is no
	// other way (humans do this from map knowledge)
	int dangerous_links = 0;
	for (int i = 0; i < numnodes; i++)
		for (int l = 0; l < nodes[i].num_links; l++)
		{
			int t = nodes[i].links[l].targetNode;
			if (t == INVALID || t >= numnodes || nodes[i].links[l].cost <= 0) continue;
			if (node_hum_danger[t] > 0.25f)
			{
				nodes[i].links[l].cost *= 1.0f + 2.0f * node_hum_danger[t];
				dangerous_links++;
			}
		}

	// Promote the strongest camp spots to POI nodes (existing hold behavior).
	// Greedy pick of the top HUM_MAX_CAMPS by dwell, at least 2 cells apart.
	int camps = 0;
	qboolean *taken = calloc(numnodes, sizeof(qboolean));
	for (int k = 0; bot_humangoals->value && k < HUM_MAX_CAMPS; k++)
	{
		int best = -1;
		for (int i = 0; i < numnodes; i++)
		{
			if (taken[i] || nodes[i].type != NODE_MOVE || node_hum_dwell[i] < HUM_MIN_CAMP_DWELL)
				continue;
			float score_i = node_hum_dwell[i] * (0.5f + node_hum_kills[i]);
			float score_b = best == -1 ? -1.f : node_hum_dwell[best] * (0.5f + node_hum_kills[best]);
			if (score_i > score_b)
				best = i;
		}
		if (best == -1)
			break;
		nodes[best].type = NODE_POI;
		camps++;
		if (bot_debug->value)
			Com_Printf("%s camp spot %d: node %d at [%.0f %.0f %.0f] dwell %.0f\n", __func__, camps, best,
				nodes[best].origin[0], nodes[best].origin[1], nodes[best].origin[2], node_hum_dwell[best]);
		// suppress neighbours so camps spread out
		for (int i = 0; i < numnodes; i++)
			if (VectorDistance(nodes[i].origin, (float *)nodes[best].origin) < hum_cellsize * 2.0f)
				taken[i] = true;
	}
	free(taken);
	if (camps)
		hum_rebuild_poi_list();

	hum_loaded = true;
	node_hum_danger_public = node_hum_danger;
	BOTLIB_HUMAN_LoadLearned();

	// Debug: bot_debugpoints "x y z x y z ..." -- list nodes near given points
	{
		cvar_t *dbg = gi.cvar("bot_debugpoints", "", 0);
		if (dbg->string[0])
		{
			char buf[512]; Q_strlcpy(buf, dbg->string, sizeof(buf));
			char *tok = strtok(buf, " ");
			while (tok)
			{
				vec3_t pt; pt[0] = atof(tok); tok = strtok(NULL, " "); if (!tok) break; pt[1] = atof(tok); tok = strtok(NULL, " "); if (!tok) break; pt[2] = atof(tok); tok = strtok(NULL, " ");
				Com_Printf("POINT [%.0f %.0f %.0f]:", pt[0], pt[1], pt[2]);
				int shown = 0;
				for (int i = 0; i < numnodes && shown < 12; i++)
				{
					float d = VectorDistance(nodes[i].origin, pt);
					if (d < 200.f) { Com_Printf(" n%d(%.0f,%.0f,%.0f d%.0f t%d)", i, nodes[i].origin[0], nodes[i].origin[1], nodes[i].origin[2], d, nodes[i].type); shown++; }
				}
				Com_Printf(shown ? "\n" : " NO NODES within 200u\n");
				// why didn't seeding put a node here?
				{
					const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
					int cx = hum_floor_div(pt[0]), cy = hum_floor_div(pt[1]), cz = hum_floor_div(pt[2]);
					const hum_cell_t *c = hum_find(cx, cy, cz);
					Com_Printf("   cell [%d %d %d]: %s occ %.0f\n", cx, cy, cz, c ? "present" : "ABSENT", c ? c->occ : 0.f);
					vec3_t start = { (cx + 0.5f) * hum_cellsize, (cy + 0.5f) * hum_cellsize, (cz + 0.5f) * hum_cellsize + 32 };
					vec3_t end = { start[0], start[1], start[2] - hum_cellsize - 48 };
					trace_t tr = gi.trace(start, (float *)mins, (float *)maxs, end, NULL, MASK_PLAYERSOLID);
					int nodelist[MAX_NODELIST];
					int touched = (tr.fraction < 1.0f && !tr.startsolid) ? BOTLIB_NodeTouchNodes(tr.endpos, (float *)vec3_origin, 24, (float *)mins, (float *)maxs, nodelist, MAX_NODELIST, INVALID) : -1;
					Com_Printf("   seed trace from z%.0f: startsolid %d allsolid %d fraction %.2f end z%.0f normal %.2f touched %d\n",
						start[2], tr.startsolid, tr.allsolid, tr.fraction, tr.endpos[2], tr.plane.normal[2], touched);
					if (touched > 0) Com_Printf("   touching node %d at (%.0f,%.0f,%.0f)\n", nodelist[0], nodes[nodelist[0]].origin[0], nodes[nodelist[0]].origin[1], nodes[nodelist[0]].origin[2]);
				}
			}
		}
	}

	// Debug: bot_debuglinks "a b a b ..." -- report geometry of specific links
	{
		cvar_t *dbg = gi.cvar("bot_debuglinks", "", 0);
		if (dbg->string[0])
		{
			const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
			char buf[512]; Q_strlcpy(buf, dbg->string, sizeof(buf));
			char *tok = strtok(buf, " ");
			while (tok)
			{
				int a = atoi(tok); tok = strtok(NULL, " "); if (!tok) break;
				int b = atoi(tok); tok = strtok(NULL, " ");
				if (a < 0 || b < 0 || a >= numnodes || b >= numnodes) continue;
				int lt = -1; float cost = -1;
				for (int l = 0; l < nodes[a].num_links; l++) if (nodes[a].links[l].targetNode == b) { lt = nodes[a].links[l].targetNodeType; cost = nodes[a].links[l].cost; }
				Com_Printf("LINK %d -> %d: A[%.0f %.0f %.0f] type %d  B[%.0f %.0f %.0f] type %d  linktype %d cost %.0f dxy %.0f dz %.0f\n",
					a, b, nodes[a].origin[0], nodes[a].origin[1], nodes[a].origin[2], nodes[a].type,
					nodes[b].origin[0], nodes[b].origin[1], nodes[b].origin[2], nodes[b].type, lt, cost,
					VectorDistanceXY(nodes[a].origin, nodes[b].origin), nodes[b].origin[2] - nodes[a].origin[2]);
				// walk it and report the first block, and which step-up clears it
				vec3_t pos, dir; VectorCopy(nodes[a].origin, pos);
				VectorSubtract(nodes[b].origin, nodes[a].origin, dir); dir[2] = 0; VectorNormalize(dir);
				for (int g = 0; g < 40 && VectorDistanceXY(pos, nodes[b].origin) > 20.f; g++)
				{
					vec3_t next; VectorMA(pos, 16.f, dir, next);
					trace_t tr = gi.trace(pos, (float *)mins, (float *)maxs, next, NULL, MASK_PLAYERSOLID);
					if (tr.fraction < 1.0f)
					{
						int clear_h = -1;
						for (int h = 18; h <= 72; h += 6)
						{
							vec3_t up, upn; VectorCopy(pos, up); up[2] += h; VectorCopy(next, upn); upn[2] += h;
							trace_t t2 = gi.trace(up, (float *)mins, (float *)maxs, upn, NULL, MASK_PLAYERSOLID);
							if (t2.fraction == 1.0f && !t2.startsolid) { clear_h = h; break; }
						}
						Com_Printf("   blocked at [%.0f %.0f %.0f] after %.0fu by %s; clears with step-up of %d u\n", pos[0], pos[1], pos[2],
							VectorDistanceXY(nodes[a].origin, pos), tr.ent && tr.ent->classname ? tr.ent->classname : "world", clear_h);
						break;
					}
					vec3_t down; VectorCopy(next, down); down[2] -= 26.f;
					tr = gi.trace(next, (float *)mins, (float *)maxs, down, NULL, MASK_PLAYERSOLID);
					if (tr.fraction == 1.0f) { Com_Printf("   drop at [%.0f %.0f %.0f]\n", next[0], next[1], next[2]); break; }
					VectorCopy(tr.endpos, pos);
				}
			}
		}
	}
	Com_Printf("%s INFO: %s: %d cells from %d demos (%.0f player-seconds); %d/%d nodes covered, %d camp spots -> POI, %d links through kill zones made dearer, %d gap/water-crossing links penalized\n",
		__func__, level.mapname, hum_num_cells, hum_num_demos, hum_total_alive, covered, numnodes, camps, dangerous_links, gap_links);
	hum_report_connectivity();

	// Water diagnostics: can bots that fall in get back out?
	if (bot_debug->value)
	{
		int nwater = 0, with_exit = 0, shown = 0;
		for (int i = 0; i < numnodes; i++)
		{
			if (nodes[i].type != NODE_WATER) continue;
			nwater++;
			qboolean exit = false;
			for (int l = 0; l < nodes[i].num_links; l++)
			{
				int t = nodes[i].links[l].targetNode;
				if (t != INVALID && nodes[t].type != NODE_WATER) exit = true;
			}
			if (exit) with_exit++;
			else if (shown < 6)
			{
				shown++;
				Com_Printf("%s water node %d at [%.0f %.0f %.0f] links %d:", __func__, i, nodes[i].origin[0], nodes[i].origin[1], nodes[i].origin[2], nodes[i].num_links);
				for (int l = 0; l < nodes[i].num_links; l++)
				{
					int t = nodes[i].links[l].targetNode;
					if (t != INVALID) Com_Printf(" ->%d(type %d dz %.0f)", t, nodes[t].type, nodes[t].origin[2] - nodes[i].origin[2]);
				}
				// nearest land node
				int best = INVALID; float bd = 1e9f;
				for (int j = 0; j < numnodes; j++)
					if (nodes[j].type != NODE_WATER && nodes[j].inuse) { float d = VectorDistance(nodes[i].origin, nodes[j].origin); if (d < bd) { bd = d; best = j; } }
				if (best != INVALID) Com_Printf(" | nearest land node %d dist %.0f dz %.0f", best, bd, nodes[best].origin[2] - nodes[i].origin[2]);
				Com_Printf("\n");
			}
		}
		Com_Printf("%s INFO: %s: %d water nodes, %d have a link to land\n", __func__, level.mapname, nwater, with_exit);
	}
}

float BOTLIB_HUMAN_NodeEarlyWeight(int node)
{
	if (!hum_loaded || !node_hum_early || node < 0 || node >= numnodes) return 0.f;
	return node_hum_early[node];
}

float BOTLIB_HUMAN_NodeKillWeight(int node)
{
	if (!hum_loaded || !node_hum_kills || node < 0 || node >= numnodes) return 0.f;
	return node_hum_kills[node];
}

float BOTLIB_HUMAN_NodeLateWeight(int node)
{
	if (!hum_loaded || !node_hum_late || node < 0 || node >= numnodes) return 0.f;
	return node_hum_late[node];
}

float BOTLIB_HUMAN_NodeSniperWeight(int node)
{
	if (!hum_loaded || !node_hum_sniper || node < 0 || node >= numnodes) return 0.f;
	return node_hum_sniper[node];
}

static int hum_edge_cmp(const void *a, const void *b)
{
	const hum_edge_t *ea = &hum_edges[*(const int *)a], *eb = &hum_edges[*(const int *)b];
	if (ea->ax != eb->ax) return ea->ax - eb->ax;
	if (ea->ay != eb->ay) return ea->ay - eb->ay;
	return ea->az - eb->az;
}

// First position in the edge order whose source cell is >= the key
static int hum_edge_lb(int cx, int cy, int cz)
{
	int lo = 0, hi = hum_eord_n;
	while (lo < hi)
	{
		int mid = (lo + hi) / 2;
		const hum_edge_t *e = &hum_edges[hum_eord[mid]];
		int c = e->ax != cx ? e->ax - cx : (e->ay != cy ? e->ay - cy : e->az - cz);
		if (c < 0) lo = mid + 1; else hi = mid;
	}
	return lo;
}

// Random walk over the human transition edges (E records): from the cell at pos, follow edges weighted
// by their traversal count, biased toward heading (unit XY vector or NULL) and away from cells just
// visited, until dist units are covered. Fills the nodes the walk passes (consecutive duplicates
// dropped) and the distance walked at each. Returns the node count, 0 without human data.
int BOTLIB_HUMAN_FlowWalk(const vec3_t pos, const vec3_t heading, float dist, int *out_nodes, float *out_dist, int max)
{
	if (!hum_loaded || !hum_edges || hum_num_edges <= 0 || max <= 0)
		return 0;
	if (!hum_eord || hum_eord_n != hum_num_edges)
	{
		free(hum_eord);
		hum_eord = malloc(sizeof(int) * hum_num_edges);
		for (int i = 0; i < hum_num_edges; i++) hum_eord[i] = i;
		hum_eord_n = hum_num_edges;
		qsort(hum_eord, hum_eord_n, sizeof(int), hum_edge_cmp);
	}
	int cx = hum_floor_div(pos[0]), cy = hum_floor_div(pos[1]), cz = hum_floor_div(pos[2]);
	float head[2] = { 0, 0 };
	qboolean have_head = (heading != NULL);
	if (have_head) { head[0] = heading[0]; head[1] = heading[1]; }
	int hist[4][3], nhist = 0, n = 0, last = INVALID;
	float walked = 0;
	for (int step = 0; step < 64 && walked < dist && n < max; step++)
	{
		int lo = -1, hi = -1;
		for (int k = 0; k < 3 && lo < 0; k++)
		{
			int z = cz + (k == 0 ? 0 : (k == 1 ? -1 : 1));
			int a = hum_edge_lb(cx, cy, z);
			if (a < hum_eord_n)
			{
				const hum_edge_t *e = &hum_edges[hum_eord[a]];
				if (e->ax == cx && e->ay == cy && e->az == z)
				{
					lo = a; cz = z;
					for (hi = a; hi < hum_eord_n; hi++)
					{
						const hum_edge_t *f = &hum_edges[hum_eord[hi]];
						if (f->ax != cx || f->ay != cy || f->az != z) break;
					}
				}
			}
		}
		if (lo < 0)
			break;
		float w[16], tot = 0;
		int cand[16], nc = 0;
		for (int k = lo; k < hi && nc < 16; k++)
		{
			const hum_edge_t *e = &hum_edges[hum_eord[k]];
			qboolean seen = false;
			for (int h = 0; h < nhist; h++)
				if (hist[h][0] == e->bx && hist[h][1] == e->by && hist[h][2] == e->bz) seen = true;
			if (seen) continue;
			float f = 1.f;
			if (have_head)
			{
				float dx = (float)(e->bx - e->ax), dy = (float)(e->by - e->ay), l = sqrtf(dx * dx + dy * dy);
				if (l > 0.1f)
				{
					float c = (dx * head[0] + dy * head[1]) / l;
					f = c < -0.3f ? 0.02f : 0.15f + 0.85f * (c > 0 ? c : 0);
				}
			}
			w[nc] = (float)e->count * f;
			tot += w[nc];
			cand[nc++] = hum_eord[k];
		}
		if (nc == 0 || tot <= 0)
			break;
		float r = random() * tot;
		int pick = nc - 1;
		for (int k = 0; k < nc; k++) { r -= w[k]; if (r <= 0) { pick = k; break; } }
		const hum_edge_t *e = &hum_edges[cand[pick]];
		if (nhist == 4) { memmove(hist[0], hist[1], sizeof(int) * 3 * 3); nhist = 3; }
		hist[nhist][0] = cx; hist[nhist][1] = cy; hist[nhist][2] = cz; nhist++;
		float dx = (float)(e->bx - e->ax), dy = (float)(e->by - e->ay), dz = (float)(e->bz - e->az);
		walked += hum_cellsize * sqrtf(dx * dx + dy * dy + dz * dz);
		float l = sqrtf(dx * dx + dy * dy);
		if (have_head && l > 0.1f)
		{
			head[0] = 0.65f * head[0] + 0.35f * dx / l;
			head[1] = 0.65f * head[1] + 0.35f * dy / l;
			float hl = sqrtf(head[0] * head[0] + head[1] * head[1]);
			if (hl > 0.01f) { head[0] /= hl; head[1] /= hl; }
		}
		cx = e->bx; cy = e->by; cz = e->bz;
		int node = hum_node_in_cell(cx, cy, cz);
		if (node != INVALID && node != last)
		{
			out_nodes[n] = node;
			out_dist[n] = walked;
			n++;
			last = node;
		}
	}
	return n;
}

qboolean BOTLIB_HUMAN_Loaded(void)
{
	return hum_loaded && bot_humandata->value && bot_humangoals->value;
}

// Human-weighted roaming goal. Returns true if a goal was set.
// Frames into the live round; 0 during the lights/camera/action countdown and
// between rounds (current_round_length still holds the previous round then).
int BOTLIB_RoundFrames(void)
{
	if (teamplay->value && (!team_round_going || lights_camera_action > 0))
		return 0;
	return current_round_length;
}

// Goal-pick backoff: a bot whose picks keep failing (closed pocket, no current
// node) retried every frame; now it waits 0.5 s, doubling to 8 s, per failure
#define HUM_PICK_BACKOFF_MAX 16
static int hum_pick_fails[MAX_EDICTS];
SEAT_STATE(hum_pick_fails, 0)
static int hum_pick_wait_until[MAX_EDICTS];
SEAT_STATE(hum_pick_wait_until, 0)

static qboolean hum_pick_failed(edict_t *self)
{
	int n = self - g_edicts;
	if (n < 0 || n >= MAX_EDICTS) return false;
	if (hum_pick_fails[n] < HUM_PICK_BACKOFF_MAX) hum_pick_fails[n]++;
	int wait = hum_pick_fails[n] > 4 ? 16 : (1 << (hum_pick_fails[n] - 1)); // in half seconds
	hum_pick_wait_until[n] = level.framenum + wait * HZ / 2;
	return false;
}

// No weighted goal is reachable (the bot sits in a pocket): probe the far end
// of what it can reach, so it at least tries the exit
static qboolean hum_pick_probe(edict_t *self, const byte *reach)
{
	for (int tries = 0; tries < 8; tries++)
	{
		int j = rand() % numnodes;
		if (!reach[j] || !nodes[j].inuse || nodes[j].type == NODE_LADDER || nodes[j].type == NODE_WATER) continue;
		if (VectorDistance(nodes[j].origin, self->s.origin) < 160.f) continue;
		if (BOTLIB_CanGotoNode(self, nodes[j].nodenum, rand() % 2))
			return true;
	}
	return false;
}

static int stat_tries = 0, stat_fail = 0, stat_ok = 0, stat_pocket = 0, stat_wet = 0, stat_next_report = 0;

qboolean BOTLIB_HUMAN_PickGoal(edict_t *self)
{
	if (!hum_loaded || !bot_humandata->value || !bot_humangoals->value || node_hum_count != numnodes)
		return false;
	if (random() > HUM_GOAL_CHANCE)
		return false;
	int self_n = self - g_edicts;
	if (self_n >= 0 && self_n < MAX_EDICTS && level.framenum < hum_pick_wait_until[self_n])
		return false;
	const byte *reach = BOTLIB_NAV_ReachableFrom(self->bot.current_node);
	if (!reach)
		return hum_pick_failed(self); // no current node

	// Early round: approach routes. Later: holding/hunting positions.
	qboolean early = (teamplay->value && BOTLIB_RoundFrames() < HUM_EARLY_SECONDS * HZ);
	const float *w = early ? node_hum_early : node_hum_late;
	// The team's sniper goes where human snipers set up (vantage points),
	// weighted by how much killing gets done from there
	static float sniper_w[MAX_PNODES];
	qboolean sniper_role = BOTLIB_IsSniperRole(self) && node_hum_sniper;
	if (sniper_role)
	{
		for (int i = 0; i < numnodes; i++)
			sniper_w[i] = node_hum_sniper[i] * (0.3f + node_hum_kills[i]);
		w = sniper_w;
	}
	if (bot_debug->value > 1)
		gi.dprintf("%s %s pick: early %d sniper_role %d chosen %s\n", __func__, self->client->pers.netname, early, sniper_role,
			self->client->pers.chosenWeapon ? self->client->pers.chosenWeapon->pickup_name : "none");

	// Goal-driven opening: everyone knows roughly where the other team spawns,
	// so early routes that lead toward the enemy side count more and routes
	// leading away count less. The enemy centroid stands in for that map
	// knowledge (humans read it off their own spawn spot).
	vec3_t enemy_dir = { 0, 0, 0 };
	qboolean have_enemy_dir = false;
	if (early && !sniper_role)
	{
		vec3_t centroid = { 0, 0, 0 };
		int n = 0;
		for (int i = 0; i < num_players; i++)
		{
			edict_t *e = players[i];
			if (!e || !e->inuse || !e->client || e == self || e->solid != SOLID_BBOX || !ACEAI_IsEnemy(self, e)) continue;
			VectorAdd(centroid, e->s.origin, centroid);
			n++;
		}
		if (n)
		{
			VectorScale(centroid, 1.0f / n, centroid);
			VectorSubtract(centroid, self->s.origin, enemy_dir);
			enemy_dir[2] = 0;
			have_enemy_dir = VectorNormalize(enemy_dir) > 256.f; // only if the enemy is somewhere else
		}
	}

	// Per-pick weights: sharpened, direction-biased early, danger-discounted
	static float pw[MAX_PNODES];
	float total = 0;
	for (int i = 0; i < numnodes; i++)
	{
		float v = (reach[i] && i != self->bot.current_node && nodes[i].type != NODE_LADDER) ? w[i] * w[i] : 0; // only goals the pathfinder can reach
		if (v > 0 && have_enemy_dir)
		{
			vec3_t d;
			VectorSubtract(nodes[i].origin, self->s.origin, d);
			d[2] = 0;
			if (VectorNormalize(d) > 64.f)
			{
				float dot = DotProduct(d, enemy_dir);	// -1 away .. 1 toward
				v *= 0.3f + 1.2f * (dot + 1.0f) * 0.5f;	// 0.3x away .. 1.5x toward
			}
		}
		// Don't pick open kill zones as places to go and stand
		v *= 1.0f - 0.7f * node_hum_danger[i];
		if (nodes[i].type == NODE_WATER) v = 0; // rivers are where bots go to die
		pw[i] = v;
		total += v;
	}
	if (total <= 0)
	{
		stat_pocket++;
		if (hum_pick_probe(self, reach))
			return true;
		return hum_pick_failed(self);
	}

	// Spread the team out: during the positioning phase a goal near a
	// teammate's goal is simply not allowed (everyone takes a different lane);
	// later it is only discounted
	qboolean positioning = teamplay->value && BOTLIB_RoundFrames() < 12 * HZ;
	for (int i = 0; i < num_players; i++)
	{
		edict_t *e = players[i];
		if (!e || !e->inuse || e == self || !e->is_bot || !e->client) continue;
		if (teamplay->value && e->client->resp.team != self->client->resp.team) continue;
		int g = e->bot.goal_node;
		if (g == INVALID || g >= numnodes) continue;
		for (int j = 0; j < numnodes; j++)
		{
			if (pw[j] <= 0) continue;
			if (VectorDistance(nodes[j].origin, nodes[g].origin) < 320.f)
			{
				if (positioning) { total -= pw[j]; pw[j] = 0; }
				else { total -= pw[j] * 0.85f; pw[j] *= 0.15f; }
			}
		}
	}
	if (total <= 0)
		return hum_pick_failed(self);


	for (int attempt = 0; attempt < 4; attempt++)
	{
		float r = random() * total;
		int pick = -1;
		for (int i = 0; i < numnodes; i++)
		{
			r -= pw[i];
			if (r <= 0) { pick = i; break; }
		}
		if (pick == -1 || pick == self->bot.current_node)
			continue;
		stat_tries++;
		if (bot_debug->value && level.framenum >= stat_next_report)
		{
			stat_next_report = level.framenum + 30 * HZ;
			gi.dprintf("%s STATS: %d path requests, %d ok, %d FAILED (%.0f%%) since last report; %d picks found no reachable goal; %d wet routes skipped\n", __func__,
				stat_tries, stat_ok, stat_fail, stat_tries ? 100.f * stat_fail / stat_tries : 0.f, stat_pocket, stat_wet);
			stat_tries = stat_ok = stat_fail = stat_pocket = stat_wet = 0;
		}
		qboolean routed = BOTLIB_CanGotoNode(self, nodes[pick].nodenum, rand() % 2);
		if (routed && BOTLIB_TAC_On() && BOTLIB_PathWet(self))
		{
			stat_wet++;						// a route through water: skipped on purpose, not a path failure
			self->bot.goal_node = INVALID;
			self->bot.node_list_count = 0;
			continue;
		}
		if (routed)
		{
			stat_ok++;
			if (self_n >= 0 && self_n < MAX_EDICTS) hum_pick_fails[self_n] = 0;
			if (bot_debug->value)
				gi.dprintf("%s %s -> human %s node %d (w %.2f)\n", __func__, self->client->pers.netname,
					early ? "route" : (sniper_role ? "vantage" : "position"), pick, w[pick]);
			return true;
		}
		stat_fail++;
		self->bot.goal_node = INVALID;		// a wet route leaves its goal set
		self->bot.node_list_count = 0;
		if (bot_debug->value > 1)
		{
			// Classify: no current node / disconnected graph / search failure
			int cur = self->bot.current_node;
			const char *why = "search";
			if (cur == INVALID) why = "NO-CURRENT-NODE";
			else if (nodes[cur].num_links == 0) why = "CURRENT-NODE-HAS-NO-LINKS";
			else
			{
				// BFS reachability from cur to pick over raw links
				static qboolean seen[MAX_PNODES]; static int queue[MAX_PNODES];
				memset(seen, 0, sizeof(qboolean) * numnodes);
				int qh = 0, qt = 0; seen[cur] = true; queue[qt++] = cur;
				while (qh < qt && !seen[pick])
				{
					int n = queue[qh++];
					for (int l = 0; l < nodes[n].num_links; l++)
					{
						int t = nodes[n].links[l].targetNode;
						if (t >= 0 && t < numnodes && !seen[t]) { seen[t] = true; queue[qt++] = t; }
					}
				}
				if (!seen[pick]) why = "DISCONNECTED";
			}
			gi.dprintf("%s %s FAILED path %d -> %d (dist %.0f) %s groundent %d curtype %d curlinks %d curz %.0f botz %.0f water %d\n", __func__, self->client->pers.netname,
				cur, pick, VectorDistance(self->s.origin, nodes[pick].origin), why, self->groundentity != NULL,
				cur != INVALID ? nodes[cur].type : -1, cur != INVALID ? nodes[cur].num_links : -1,
				cur != INVALID ? nodes[cur].origin[2] : 0.f, self->s.origin[2], self->waterlevel);
		}
	}
	return hum_pick_failed(self);
}


// ---------------------------------------------------------------------------
// Learned bad links, persisted per map: <game>/<botdir>/human/<map>.learn
// Each line: "from to count". The autogen graph is deterministic for a map,
// so node numbers are stable across sessions. Applied after link repair as a
// cost multiplier (8^count, capped), so the graph improves every session.
// ---------------------------------------------------------------------------
#define HUM_LEARN_MAX 4096
static struct { int from, to, count; } hum_learn[HUM_LEARN_MAX];
static int hum_learn_num = 0;
static qboolean hum_learn_dirty = false;
static int hum_learn_last_save;
static int hum_learn_numnodes = 0;   // node count the file was recorded against

static void hum_learn_path(char *out, size_t size)
{
	cvar_t *game_dir = gi.cvar("game", "action", 0);
	cvar_t *botdir = gi.cvar("botdir", "bots", 0);
	Q_snprintf(out, size, "./%s/%s/human/%s.learn", game_dir->string, botdir->string, level.mapname);
}

void BOTLIB_HUMAN_LoadLearned(void)
{
	char path[MAX_QPATH * 2], line[128];
	hum_learn_num = 0;
	hum_learn_dirty = false;
	if (!bot_humandata->value || !numnodes) return;
	hum_learn_path(path, sizeof(path));
	FILE *f = fopen(path, "r");
	if (!f) return;
	int applied = 0;
	if (fgets(line, sizeof(line), f) && sscanf(line, "LEARN1 %d", &hum_learn_numnodes) == 1)
	{
		if (hum_learn_numnodes != numnodes)
		{
			Com_Printf("%s WARNING: %s was recorded against %d nodes, map now has %d; ignoring\n", __func__, path, hum_learn_numnodes, numnodes);
			fclose(f);
			return;
		}
		while (hum_learn_num < HUM_LEARN_MAX && fgets(line, sizeof(line), f))
		{
			int a, b, c;
			if (sscanf(line, "%d %d %d", &a, &b, &c) != 3) continue;
			if (a < 0 || a >= numnodes || b < 0 || b >= numnodes) continue;
			hum_learn[hum_learn_num].from = a; hum_learn[hum_learn_num].to = b; hum_learn[hum_learn_num].count = c;
			hum_learn_num++;
			for (int l = 0; l < nodes[a].num_links; l++)
				if (nodes[a].links[l].targetNode == b)
				{
					float mult = 1.f;
					for (int k = 0; k < c && k < 4; k++) mult *= 8.f;
					nodes[a].links[l].cost *= mult;
					applied++;
					break;
				}
		}
	}
	fclose(f);
	Com_Printf("%s INFO: %s: %d learned bad links applied from previous sessions\n", __func__, level.mapname, applied);
}

void BOTLIB_HUMAN_SaveLearned(void)
{
	if (!hum_learn_dirty || !hum_learn_num || numnodes <= 0 || !level.mapname[0]) return;
	char path[MAX_QPATH * 2];
	hum_learn_path(path, sizeof(path));
	FILE *f = fopen(path, "w");
	if (!f) return;
	fprintf(f, "LEARN1 %d\n", numnodes);
	for (int i = 0; i < hum_learn_num; i++)
		fprintf(f, "%d %d %d\n", hum_learn[i].from, hum_learn[i].to, hum_learn[i].count);
	fclose(f);
	hum_learn_dirty = false;
	if (bot_debug->value)
		Com_Printf("%s INFO: %s: saved %d learned bad links\n", __func__, level.mapname, hum_learn_num);
}

void BOTLIB_HUMAN_EndLevel(void)
{
	BOTLIB_HUMAN_SaveLearned();
	// Do not carry links or the old frame clock into another level, even
	// when its navigation or human data is absent or the prior save failed.
	hum_learn_dirty = false;
	hum_learn_num = 0;
	hum_learn_numnodes = 0;
	hum_learn_last_save = 0;
}

// Record that a bot got stuck walking from -> to (called by the stuck watchdog)
void BOTLIB_HUMAN_LearnBadLink(int from, int to)
{
	if (!bot_humandata->value || from < 0 || to < 0) return;
	for (int i = 0; i < hum_learn_num; i++)
		if (hum_learn[i].from == from && hum_learn[i].to == to)
		{
			if (hum_learn[i].count < 4) hum_learn[i].count++;
			hum_learn_dirty = true;
			return;
		}
	if (hum_learn_num < HUM_LEARN_MAX)
	{
		hum_learn[hum_learn_num].from = from; hum_learn[hum_learn_num].to = to; hum_learn[hum_learn_num].count = 1;
		hum_learn_num++;
		hum_learn_dirty = true;
	}
	// Save every so often so a crash doesn't lose a session's lessons
	if (level.framenum - hum_learn_last_save > 30 * HZ)
	{
		hum_learn_last_save = level.framenum;
		BOTLIB_HUMAN_SaveLearned();
	}
}

// ---------------------------------------------------------------------------
// Up-links (#218). Humans climb onto upper levels with jumps and AQ double jumps
// (a jump off a crate re-jumped on landing) where the nav has only drop links,
// so upper levels are sinks. bots/human/<map>.uplinks lists human ascent tops
// ("x y z count", mined from demos). For each top node, lower nodes around it
// are tried with the jump-link variants (incl. double jumps) through Pmove from
// a run at the node; the ones that land get a NODE_JUMP link. Runs after the nav
// is loaded or built, so it works on saved navs too.
// ---------------------------------------------------------------------------
#define UPL_MAX			512
#define UPL_PER_TOP		3
#define UPL_MIN_DZ		40.f
#define UPL_MAX_DZ		150.f
#define UPL_MIN_XY		24.f
#define UPL_MAX_XY		192.f
#define UPL_TO_XY		160.f	// take-off point to its base node
#define UPL_TO_Z		24.f
// run-in + replay costs time the distance cost misses; without it upper->upper routes drop to the floor to use the up-link (#218)
#define UPL_TAKEOFF_COST	512.f
static int upl_from[UPL_MAX], upl_to[UPL_MAX], upl_num;
static int upl_tovar[UPL_MAX];		// jump variant simulated from the human take-off point, -1 none
static qboolean upl_climb[UPL_MAX];	// bot_dclimb: a people's double-jump climb with a reactive replay
static byte upl_at[MAX_PNODES];	// a climb starts at this node
static vec3_t upl_takeoff[UPL_MAX];
static qboolean upl_add_takeoff_link(int base, int top)
{
	if (!BOTLIB_AddNodeLink(base, top, NODE_JUMP, true))
		return false;
	nodes[base].links[nodes[base].num_links - 1].cost += UPL_TAKEOFF_COST;
	return true;
}
static char upl_map[MAX_QPATH];

// bot_dclimb: the link is a climb added by BOTLIB_ClimbsRepair (its replay was simulated; the nav hull check leaves it)
qboolean BOTLIB_ClimbIs(int from, int to)
{
	if (!upl_num || strcmp(upl_map, level.mapname) || from < 0 || from >= MAX_PNODES || !upl_at[from])
		return false;
	for (int i = 0; i < upl_num; i++)
		if (upl_climb[i] && upl_from[i] == from && upl_to[i] == to)
			return true;
	return false;
}

// bot_dclimb_team 1 or 2, for tests of one team against the other: only that team takes the climbs (0 = both)
qboolean BOTLIB_ClimbNotForTeam(const edict_t *ent, int from, int to)
{
	static cvar_t *cv;

	if (!cv)
		cv = gi.cvar("bot_dclimb_team", "0", 0);
	return cv->value > 0.f && ent->client && ent->client->resp.team != (int)cv->value && BOTLIB_ClimbIs(from, to);
}

// The link's simulated take-off point and variant (from the mined human take-off)
qboolean BOTLIB_UplinkTakeoff(int from, int to, vec3_t out, int *variant)
{
	if (!upl_num || strcmp(upl_map, level.mapname))
		return false;
	for (int i = 0; i < upl_num; i++)
		if (upl_from[i] == from && upl_to[i] == to && upl_tovar[i] >= 0)
		{
			VectorCopy(upl_takeoff[i], out);
			if (variant)
				*variant = upl_tovar[i];
			return true;
		}
	return false;
}

qboolean BOTLIB_UplinkIs(int from, int to)
{
	// bit 2: any jump link higher than a plain jump plus a step is handled like an
	// added up-link (60 u also caught the 64-72 u crate jumps the blind jump makes)
	if (((int)bot_uplinks->value & 2) && from >= 0 && to >= 0 && nodes[to].origin[2] - nodes[from].origin[2] > NODE_MAX_JUMP_HEIGHT + STEPSIZE)
		return true;
	if (!upl_num || strcmp(upl_map, level.mapname))
		return false;
	for (int i = 0; i < upl_num; i++)
		if (upl_from[i] == from && upl_to[i] == to)
			return true;
	return false;
}

static qboolean upl_ladderish(int n)
{
	if (nodes[n].type == NODE_LADDER || nodes[n].type == NODE_WATER || nodes[n].type == NODE_POI_LOOKAT)
		return true;
	for (int l = 0; l < nodes[n].num_links; l++)
		if (nodes[n].links[l].targetNodeType == NODE_LADDER || nodes[n].links[l].targetNodeType == NODE_LADDER_UP || nodes[n].links[l].targetNodeType == NODE_LADDER_DOWN)
			return true;
	return false;
}

void BOTLIB_UplinksRepair(void)
{
	char filename[MAX_QPATH * 2], line[256];
	cvar_t *game_dir = gi.cvar("game", "action", 0);
	cvar_t *botdir = gi.cvar("botdir", "bots", 0);
	upl_num = 0;
	memset(upl_at, 0, sizeof(upl_at));
	Q_strlcpy(upl_map, level.mapname, sizeof(upl_map));
	BOTLIB_UplinkReplayReset();
	if (!bot_uplinks || !((int)bot_uplinks->value & 1) || !numnodes)
		return;
	Q_snprintf(filename, sizeof(filename), "./%s/%s/human/%s.uplinks", game_dir->string, botdir->string, level.mapname);
	// bot_uplinks_dir (v92post): a <map>.uplinks in this folder is read instead of bots/human's
	cvar_t *upl_dir = gi.cvar("bot_uplinks_dir", "", 0);
	if (upl_dir->string[0])
	{
		char alt[sizeof(filename)];
		Q_snprintf(alt, sizeof(alt), "%s/%s.uplinks", upl_dir->string, level.mapname);
		FILE *t = fopen(alt, "r");
		if (t)
		{
			fclose(t);
			Q_strlcpy(filename, alt, sizeof(filename));
		}
	}
	FILE *f = fopen(filename, "r");
	if (!f)
	{
		Com_Printf("%s INFO: %s: no %s\n", __func__, level.mapname, filename);
		return;
	}
	unsigned t0 = hum_ms();
	int tops = 0, no_node = 0, tried = 0, added = 0, failed = 0;
	while (fgets(line, sizeof(line), f) && upl_num < UPL_MAX)
	{
		float p[3], count = 0, to[3];
		int nf = line[0] == '#' ? 0 : sscanf(line, "%f %f %f %f %f %f %f", &p[0], &p[1], &p[2], &count, &to[0], &to[1], &to[2]);
		if (nf < 3)
			continue;
		tops++;
		int top = INVALID;
		float bd = 1e30f;
		for (int i = 0; i < numnodes; i++)
		{
			if (!nodes[i].inuse || upl_ladderish(i))
				continue;
			float dxy = VectorDistanceXY(nodes[i].origin, p), dz = fabsf(nodes[i].origin[2] - p[2]);
			if (dxy > 48.f || dz > 32.f)
				continue;
			if (dxy + dz < bd)
			{
				bd = dxy + dz;
				top = i;
			}
		}
		if (top == INVALID)
		{
			no_node++;
			Com_Printf("%s INFO: %s: top (%.0f %.0f %.0f) x%.0f has no node\n", __func__, level.mapname, p[0], p[1], p[2], count);
			continue;
		}
		// Lines with a take-off: jump from the human take-off point (it, 16 u around it, or up to
		// 32 u further back from the top for more run), base node = the nearest node level with it
		if (nf >= 7 && upl_num < UPL_MAX)
		{
			static const float offs[][3] = { { 0, 0, 0 }, { 0, 0, 1 }, { 0, 0, 2 }, { 16, 0, 0 }, { -16, 0, 0 }, { 0, 16, 0 }, { 0, -16, 0 },
				{ 16, 16, 0 }, { 16, -16, 0 }, { -16, 16, 0 }, { -16, -16, 0 } };
			vec3_t back = { to[0] - nodes[top].origin[0], to[1] - nodes[top].origin[1], 0 }, s;
			VectorNormalize(back);
			int v = -1;
			qboolean ok = false;
			for (int k = 0; k < (int)(sizeof(offs) / sizeof(offs[0])) && !ok; k++)
			{
				VectorMA(to, 16.f * offs[k][2], back, s);
				s[0] += offs[k][0];
				s[1] += offs[k][1];
				// a mined take-off hugging a wall can put the player box in solid (1768 at (1674 96 32));
				// the box is 1 u short at the feet because a box resting exactly on the floor tests solid
				trace_t st = gi.trace(s, tv(-16, -16, -23), tv(16, 16, 32), s, NULL, MASK_PLAYERSOLID & ~CONTENTS_MONSTER);
				if (st.startsolid || st.allsolid)
					continue;
				ok = BOTLIB_PredictJumpFromPoint(s, nodes[top].origin, &v);
			}
			int base = INVALID;
			float bb = 1e30f;
			for (int i = 0; ok && i < numnodes; i++)
			{
				if (i == top || !nodes[i].inuse || upl_ladderish(i) || fabsf(nodes[i].origin[2] - s[2]) > UPL_TO_Z)
					continue;
				float dxy = VectorDistanceXY(nodes[i].origin, s);
				if (dxy <= UPL_TO_XY && dxy < bb)
				{
					bb = dxy;
					base = i;
				}
			}
			if (!ok || base == INVALID)
				Com_Printf("%s INFO: %s: take-off (%.0f %.0f %.0f) -> top %d: %s\n", __func__, level.mapname, to[0], to[1], to[2], top, ok ? "no base node" : "no landing");
			else if (hum_link_exists(base, top) || upl_add_takeoff_link(base, top))
			{
				// an existing base->top jump link (169->2371) gets the take-off too
				upl_from[upl_num] = base;
				upl_to[upl_num] = top;
				upl_tovar[upl_num] = v;
				upl_climb[upl_num] = false;
				VectorCopy(s, upl_takeoff[upl_num]);
				BOTLIB_UplinkReplayStore(base, top, s, nodes[top].origin, v);
				upl_num++;
				added++;
				Com_Printf("%s INFO: %s: added uplink %d->%d from take-off (%.0f %.0f %.0f), base %.0f u away, dz %.0f variant %d, top x%.0f\n", __func__, level.mapname, base, top,
					s[0], s[1], s[2], bb, nodes[top].origin[2] - s[2], v, count);
				continue;
			}
		}
		// lower nodes around the top, nearest first
		int cand[64], nc = 0;
		float cd[64];
		for (int i = 0; i < numnodes; i++)
		{
			if (i == top || !nodes[i].inuse || upl_ladderish(i))
				continue;
			float dz = nodes[top].origin[2] - nodes[i].origin[2], dxy = VectorDistanceXY(nodes[i].origin, nodes[top].origin);
			if (dz < UPL_MIN_DZ || dz > UPL_MAX_DZ || dxy < UPL_MIN_XY || dxy > UPL_MAX_XY || hum_link_exists(i, top))
				continue;
			int k;
			if (nc < 64) k = nc++;
			else if (dxy < cd[63]) k = 63;
			else continue;
			while (k > 0 && cd[k - 1] > dxy) { cd[k] = cd[k - 1]; cand[k] = cand[k - 1]; k--; }
			cd[k] = dxy; cand[k] = i;
		}
		int here = 0;
		for (int c = 0; c < nc && here < UPL_PER_TOP && upl_num < UPL_MAX; c++)
		{
			int a = cand[c], v = -1;
			tried++;
			if (!BOTLIB_PredictJumpFromPoint(nodes[a].origin, nodes[top].origin, &v))
			{
				failed++;
				continue;
			}
			if (!BOTLIB_AddNodeLink(a, top, NODE_JUMP, true))
				continue;
			upl_from[upl_num] = a;
			upl_to[upl_num] = top;
			upl_tovar[upl_num] = -1;
			upl_climb[upl_num] = false;
			upl_num++;
			here++;
			added++;
			Com_Printf("%s INFO: %s: added uplink %d->%d (%.0f %.0f %.0f)->(%.0f %.0f %.0f) dz %.0f dxy %.0f variant %d, top x%.0f\n", __func__, level.mapname, a, top,
				nodes[a].origin[0], nodes[a].origin[1], nodes[a].origin[2], nodes[top].origin[0], nodes[top].origin[1], nodes[top].origin[2],
				nodes[top].origin[2] - nodes[a].origin[2], cd[c], v, count);
		}
	}
	fclose(f);
	if (added)
		BOTLIB_NAV_GraphChanged();
	Com_Printf("%s INFO: %s: %d tops (%d without node), %d base nodes tried, %d no landing, %d uplinks added; %u ms\n", __func__, level.mapname, tops, no_node, tried, failed, added, hum_ms() - t0);
}

// bot_dclimb 32: "cut x y z X Y Z" after a "spot" group of climbs: a straight jump link bots fail at gives way to people's climbs
// there. Kept until the nav hull check has run, then taken out only if the way still goes from the one node to the other (it can be
// the only way up), and never the link of a climb or up-link. "late x y z X Y Z": a jump link nobody lands, without a climb in its place;
// it goes once people's drops are in the graph, as they can be the other way there (tokyo: a rung and the landing behind the ladder),
// and only if a way stays that link_open lets through (a bot with 25 health or less takes no drop link at all).
#define CUT_MAX 32
static int cut_num, cut_link[CUT_MAX][2];	// kept for the whole map: the ways up BOTLIB_ClimbLastWay looks after
static qboolean cut_late[CUT_MAX];

static void climb_cut(const char *args, qboolean late)
{
	vec3_t end[2];
	int n[2] = { INVALID, INVALID };
	if (cut_num >= CUT_MAX || sscanf(args, "%f %f %f %f %f %f", &end[0][0], &end[0][1], &end[0][2], &end[1][0], &end[1][1], &end[1][2]) < 6)
		return;
	for (int e = 0; e < 2; e++)
	{
		float best = 8.f;
		for (int i = 0; i < numnodes; i++)
			if (nodes[i].inuse && Distance(nodes[i].origin, end[e]) < best)
			{
				best = Distance(nodes[i].origin, end[e]);
				n[e] = i;
			}
	}
	if (n[0] == INVALID || n[1] == INVALID)
		return;
	cut_late[cut_num] = late;
	cut_link[cut_num][0] = n[0];
	cut_link[cut_num++][1] = n[1];
}

// A link that is open all through a match: no climb, no strafe jump over a gap, no countdown drop, no drop that costs health
static qboolean link_open(int from, int to)
{
	return !BOTLIB_ClimbIs(from, to) && !BOTLIB_GapIs(from, to) && !BOTLIB_NAV_CountdownLink(from, to) && BOTLIB_PDropBound(from, to) <= 0.f;
}

// A way over the graph from one node to another without the link a->b; a link priced out of every route is no way
static qboolean climb_way(int from, int to, int no_a, int no_b, qboolean open)
{
	static qboolean seen[MAX_PNODES];
	static int queue[MAX_PNODES];
	int head = 0, tail = 0;
	memset(seen, 0, sizeof(seen));
	seen[from] = true;
	queue[tail++] = from;
	while (head < tail)
	{
		const int a = queue[head++];
		for (int l = 0; l < nodes[a].num_links; l++)
		{
			const int b = nodes[a].links[l].targetNode;
			if (b < 0 || b >= numnodes || seen[b] || !nodes[b].inuse || (a == no_a && b == no_b) ||
				nodes[a].links[l].targetNodeType == NODE_POI_LOOKAT || nodes[a].links[l].cost >= NAV_INFINITE || (open && !link_open(a, b)))
				continue;
			if (b == to)
				return true;
			seen[b] = true;
			queue[tail++] = b;
		}
	}
	return false;
}

void BOTLIB_ClimbCuts(qboolean late)
{
	for (int c = 0; c < cut_num; c++)
	{
		if (cut_late[c] != late)
			continue;
		const int from = cut_link[c][0], to = cut_link[c][1];
		qboolean kept = false;
		for (int i = 0; i < upl_num; i++)
			kept |= upl_from[i] == from && upl_to[i] == to;
		if (kept)
			continue;
		for (int l = 0; l < nodes[from].num_links; l++)
			if (nodes[from].links[l].targetNode == to && nodes[from].links[l].targetNodeType == NODE_JUMP)
			{
				const qboolean way = climb_way(from, to, from, to, late);
				if (way)
					hum_remove_link(from, l);
				Com_Printf("%s INFO: %s: link %d->%d %s\n", __func__, level.mapname, from, to, !way ? "stays, it is the only way" : late ? "taken out, there is another way" : "gives way to the climbs beside it");
				break;
			}
	}
}

// Would pricing out the climb from->to leave a place whose straight link was cut without a way up? A shaky climb is better than none.
qboolean BOTLIB_ClimbLastWay(int from, int to)
{
	for (int c = 0; c < cut_num; c++)
		if (!cut_late[c] && !climb_way(cut_link[c][0], cut_link[c][1], from, to, false) && climb_way(cut_link[c][0], cut_link[c][1], INVALID, INVALID, false))
			return true;
	return false;
}

// bot_dclimb 1 (v93climb): people's double-jump climbs into the high places bots never enter, from <bot_dclimb_dir>/<map>.climbs
// ("tx ty tz yaw lx ly lz n": take-off, approach heading, landing on the top, uses; mined from 10 Hz frames). For each, the take-off
// along people's approach line from which the reactive re-jump lands on the top (BOTLIB_ClimbSearch), a NODE_JUMP link from the node
// level with it to the node at the landing, and the climb kept for the up-link replay, which re-jumps on the bot's own ground contacts.
// After a line "new" (bot_dclimb 128) the take-offs are proven beforehand and only checked once. On a map with that line bot_dclimb 128 also
// takes the surcharge off all its climbs; every other map stays as without it.
int BOTLIB_ClimbProven(vec3_t start, float yaw, const vec3_t land);
void BOTLIB_ClimbUnstore(void);
void BOTLIB_ClimbFloor(qboolean on);
void BOTLIB_ClimbsRepair(void)
{
	cut_num = 0;
	cvar_t *cv = gi.cvar("bot_dclimb", "0", 0), *cd = gi.cvar("bot_dclimb_dir", "", 0);
	if (!((int)cv->value & 1) || !numnodes || !cd->string[0])
		return;
	if (strcmp(upl_map, level.mapname))
	{
		upl_num = 0;
		memset(upl_at, 0, sizeof(upl_at));
		Q_strlcpy(upl_map, level.mapname, sizeof(upl_map));
	}
	char filename[MAX_QPATH * 2], line[256];
	Q_snprintf(filename, sizeof(filename), "%s/%s.climbs", cd->string, level.mapname);
	FILE *f = fopen(filename, "r");
	if (!f)
	{
		Com_Printf("%s INFO: %s: no %s\n", __func__, level.mapname, filename);
		return;
	}
	unsigned t0 = hum_ms();
	int climbs = 0, no_top = 0, no_land = 0, no_base = 0, added = 0;
	qboolean loose = false;	// a line "loose": the file's next climbs may take bot_dclimb 16's check
	int spot = 0;	// bot_dclimb 32: climbs added before the last line "spot"
	qboolean fresh = false;
	int bits = cv->value;	// a line "old": this map stays as without bot_dclimb 32
	if (bits & 128)
	{
		qboolean any = false;
		while (!any && fgets(line, sizeof(line), f))
			any = !strncmp(line, "new", 3);
		rewind(f);
		if (!any)
			bits &= ~128;
	}
	while (fgets(line, sizeof(line), f) && upl_num < UPL_MAX)
	{
		float to[3], yaw, land[3], cnt = 0;
		if (!strncmp(line, "loose", 5))
		{
			loose = true;
			continue;
		}
		if (!strncmp(line, "new", 3))
		{
			if (!(bits & 128))
				break;
			fresh = true;
			continue;
		}
		if (!strncmp(line, "old", 3))
		{
			bits &= ~32;
			continue;
		}
		if (!strncmp(line, "spot", 4))
		{
			spot = added;
			continue;
		}
		if (!strncmp(line, "cut ", 4))
		{
			if ((bits & (32 | 4)) == (32 | 4) && added > spot)
				climb_cut(line + 4, false);
			continue;
		}
		if (!strncmp(line, "late ", 5))
		{
			if (bits & 32)
				climb_cut(line + 5, true);
			continue;
		}
		if (line[0] == '#' || sscanf(line, "%f %f %f %f %f %f %f %f", &to[0], &to[1], &to[2], &yaw, &land[0], &land[1], &land[2], &cnt) < 7)
			continue;
		if (!(fabsf(to[0]) <= 8192.f && fabsf(to[1]) <= 8192.f && fabsf(to[2]) <= 8192.f && fabsf(yaw) <= 360.f && fabsf(land[0]) <= 8192.f && fabsf(land[1]) <= 8192.f && fabsf(land[2]) <= 8192.f))
			continue;	// not a place on any map, nan too
		climbs++;
		int top = INVALID;
		float bd = 1e30f;
		for (int i = 0; i < numnodes; i++)
		{
			if (!nodes[i].inuse || upl_ladderish(i))
				continue;
			float dxy = VectorDistanceXY(nodes[i].origin, land), dz = fabsf(nodes[i].origin[2] - land[2]);
			if (dxy > 64.f || dz > 32.f)
				continue;
			if (dxy + 2 * dz < bd)
			{
				bd = dxy + 2 * dz;
				top = i;
			}
		}
		if (top == INVALID)
		{
			no_top++;
			Com_Printf("%s INFO: %s: climb (%.0f %.0f %.0f) -> (%.0f %.0f %.0f) x%.0f: no node at the top\n", __func__, level.mapname, to[0], to[1], to[2], land[0], land[1], land[2], cnt);
			continue;
		}
		vec3_t s;
		float syaw;
		int start_kind;
		BOTLIB_ClimbFloor((bits & 128) != 0);
		if (fresh)
		{
			VectorCopy(to, s);
			syaw = yaw;
			start_kind = BOTLIB_ClimbProven(s, yaw, land);
			if (!start_kind)
			{
				no_land++;
				Com_Printf("%s INFO: %s: new climb (%.0f %.0f %.0f) yaw %.0f -> top %d: no landing\n", __func__, level.mapname, to[0], to[1], to[2], yaw, top);
				continue;
			}
		}
		else if (!BOTLIB_ClimbSearch(to, yaw, land, loose, bits, s, &syaw, &start_kind))
		{
			no_land++;
			Com_Printf("%s INFO: %s: climb (%.0f %.0f %.0f) yaw %.0f -> top %d: no landing\n", __func__, level.mapname, to[0], to[1], to[2], yaw, top);
			if (((int)cv->value & 2) && no_land <= 2)
				BOTLIB_ClimbDebug(to, yaw, land);
			continue;
		}
		int base = INVALID;
		float bb = 1e30f;
		for (int i = 0; i < numnodes; i++)
		{
			if (i == top || !nodes[i].inuse || upl_ladderish(i) || fabsf(nodes[i].origin[2] - s[2]) > (fresh ? 20.f : UPL_TO_Z))
				continue;
			float dxy = VectorDistanceXY(nodes[i].origin, s);
			if (dxy <= UPL_TO_XY && dxy < bb)
			{
				bb = dxy;
				base = i;
			}
		}
		qboolean dup = false;
		for (int i = 0; i < upl_num && base != INVALID; i++)
			if (upl_from[i] == base && upl_to[i] == top)
				dup = true;
		if (base == INVALID || dup)
		{
			no_base += base == INVALID;
			continue;
		}
		// the replay first (it needs a free run-up behind the take-off), then the link
		if (!BOTLIB_ClimbStore(base, top, s, syaw, land, start_kind))
		{
			no_land++;
			Com_Printf("%s INFO: %s: climb (%.0f %.0f %.0f) yaw %.0f -> top %d: no run-up\n", __func__, level.mapname, s[0], s[1], s[2], syaw, top);
			continue;
		}
		if (!hum_link_exists(base, top))
		{
			// the up-links' run-in cost (bot_dclimb_cost, default UPL_TAKEOFF_COST); a drill sets 0 so the route takes the climb
			if (!BOTLIB_AddNodeLink(base, top, NODE_JUMP, true))
			{
				BOTLIB_ClimbUnstore();
				continue;
			}
			if (!(bits & 128))
				nodes[base].links[nodes[base].num_links - 1].cost += gi.cvar("bot_dclimb_cost", va("%d", (int)UPL_TAKEOFF_COST), 0)->value;
		}
		upl_from[upl_num] = base;
		upl_to[upl_num] = top;
		upl_tovar[upl_num] = 0;
		upl_climb[upl_num] = true;
		upl_at[base] = 1;
		VectorCopy(s, upl_takeoff[upl_num]);
		upl_num++;
		added++;
		Com_Printf("%s INFO: %s: added climb %d->%d from take-off (%.0f %.0f %.0f) yaw %.0f (people (%.0f %.0f %.0f) yaw %.0f), dz %.0f, x%.0f%s\n", __func__, level.mapname,
			base, top, s[0], s[1], s[2], syaw, to[0], to[1], to[2], yaw, nodes[top].origin[2] - s[2], cnt, start_kind == 0 ? "" : start_kind == 1 ? ", with the lift" : ", without the lift");
	}
	fclose(f);
	if (added)
		BOTLIB_NAV_GraphChanged();
	Com_Printf("%s INFO: %s: %d climbs, %d no top node, %d no landing, %d no base node, %d added; %u ms\n", __func__, level.mapname, climbs, no_top, no_land, no_base, added, hum_ms() - t0);
}
