// botlib_tac.c -- tactical data and team roles (doc/bots-spec.md, Phase D).
//
// Loads <game>/<botdir>/human/<map>.tac (tools/demomine/README.md section 4a)
// and maps it onto the nav graph:
//
//   R  first-reach seconds per spawn group and node (holes filled by graph
//      travel time from the nodes that do have data)
//   D  strongest killer cells per victim node
//   S/K  where human snipers sat still, and what they killed from where
//   O  where a team from each group stands at the round's first kill
//
// Per round (at the start of lights-camera-action) every team works out its
// own spawn group and the group farthest from it (the enemy's), from its own
// players' positions only. margin(node) = enemy first-reach - own first-reach:
// positive means we get there first. On top of that sits the role table
// (sniper / pair / solo / flank) and the sniper's perch picker. Without a
// .tac the reach arrays come from graph travel time from the spawn points.

#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

#define TAC_FAR				90.0f	// seconds for nodes no data or graph path reaches
#define TAC_SPEED			300.0f	// u/s for graph travel time
#define TAC_MAX_GROUPS		16
#define TAC_NDANGER			4
#define TAC_NWATCH			3
#define TAC_MAX_APPROACH	96
#define TAC_MAX_RES			8
#define TAC_MAX_HS			24
#define TAC_HS_SPACING		300.0f	// minimum distance between hotspots
#define TAC_UP_STOREY		96.0f	// a hotspot this far above the team spawn counts as up (bot_uprole)
#define TAC_MAX_SEEDS		16		// recent enemy contacts per team
#define TAC_SEED_LIFE		10.0f	// seconds a contact keeps lowering the threat field
#define TAC_THREAT_EVERY	0.5f	// seconds between threat field recomputes
#define TAC_CLEAR_RADIUS	400.f	// a teammate this close has cleared a node
#define TAC_CLEAR_MEMORY	8.0f	// seconds a cleared node stays cleared
#define TAC_UNLIKELY_LAG	2.5f	// seconds added to the reach of plausible but not believed enemy groups
#define TAC_BELIEF_MARGIN	3.5f	// seconds the new group must fit the first contact better than the current one
#define TAC_PERCH_TOP		16
#define TAC_PERCH_CAP		7.0f	// seconds: perches farther than this only when none is closer

typedef struct { int cx, cy, cz; float a, b; } tac_cell_t;						// S: a = still, b = scoped seconds
typedef struct { int cx, cy, cz; int g; float med; } tac_rrec_t;
typedef struct { int vx, vy, vz; int kx, ky, kz; int count; } tac_drec_t;		// sorted by victim cell
typedef struct { int kx, ky, kz; int vx, vy, vz; int count; } tac_krec_t;		// sorted by killer cell
typedef struct { vec3_t pos; int count; } tac_dpair_t;
typedef struct { vec3_t pos; int g; int count; } tac_open_t;

typedef struct { int node; float t; vec3_t pos; int frame; } tac_seed_t;		// enemy contact: seconds after ACTION, where
typedef struct { int node; float base, prio, margin, ang, power, open; qboolean up; } tac_hs_t;	// up: a storey above the team spawn (bot_uprole)		// rifle hotspot (prio decays as bots are assigned)

typedef struct
{
	qboolean valid;
	int round;
	int own_g, enemy_g;			// spawn groups (-1 = graph fallback)
	qboolean fallback;
	const float *own, *enemy;	// first-reach seconds per node
	float *fb_own, *fb_enemy;	// storage for the fallback
	int nmembers;
	unsigned alive_sig;
	vec3_t centroid;
	int approach[TAC_MAX_APPROACH];	// enemy-side nodes the enemy reaches early (what a perch should see)
	int napproach;
	float axis_s;				// own spawn -> enemy spawn walking time (margin at the own spawn)
	vec3_t enemy_pos;			// where the enemy group spawns (push direction)
	tac_hs_t hs[TAC_MAX_HS];
	int nhs;
	int hs_size;				// team size at round start (Paragon decay = 1 / size per assigned bot)
	int plaus[TAC_MAX_GROUPS];	// groups the enemy could have spawned at
	int nplaus;
	float *prior, *threat;		// per node: first enemy reach over plausible groups / live field with contacts
	float *cleared;				// per node: seconds after ACTION a teammate last stood near it
	int clr_frame;
	float kscale;				// calibration of the believed enemy group
	tac_seed_t seeds[TAC_MAX_SEEDS];
	int nseeds;
	qboolean dirty, contacted;
	int thr_frame, win_frame, win_count;
} tac_team_t;

static int in_hyp_points(edict_t *self, vec3_t *out);	// predicted path the bot still believes (Phase 9 intel), count
static qboolean in_adv(void);
#define IN_PTS 14

static qboolean tac_loaded = false;
static char tac_loaded_map[MAX_QPATH];
static int tac_loaded_nodes = 0;
static int tac_cellsize = 64;

static tac_cell_t *tac_s = NULL;	static int tac_ns = 0;
static tac_rrec_t *tac_r = NULL;	static int tac_nr = 0;
static tac_drec_t *tac_d = NULL;	static int tac_nd = 0;
static tac_krec_t *tac_k = NULL;	static int tac_nk = 0;
static tac_open_t *tac_o = NULL;	static int tac_no = 0;
typedef struct { int g, bx, by, i; } tac_okey_t;
static tac_okey_t *tac_okey = NULL;	// tac_o by (group, 128 u xy bucket), built on first use (#395)
static float *tac_oown[TAC_MAX_GROUPS];	// tac_own_open per group and node, kept for the map; < 0 = not counted yet
static int tac_oown_n = 0, tac_oown_next = 0;
#define TAC_OPEN_PER_FRAME	32
static byte *tac_probe = NULL;		// bot_roundspread: per node TAC_PROBE_* bits, kept for the map (#395)
static int tac_probe_next = 0, tac_probe_n = 0, tac_probe_left = 0, tac_probe_fresh = 0;
#define TAC_PROBE_DONE	1
#define TAC_PROBE_WET	2
#define TAC_PROBE_LEDGE	4
#define TAC_PROBE_PER_FRAME	48

static vec3_t tac_gpos[TAC_MAX_GROUPS];
static int tac_ngroups = 0;
static float *tac_reach[TAC_MAX_GROUPS];		// per node, seconds after ACTION (estimated where no data)
static byte *tac_est[TAC_MAX_GROUPS];			// 1 = estimated from the graph
static int tac_group_cells[TAC_MAX_GROUPS];		// R cells per group (data quality)
static float tac_kscale[TAC_MAX_GROUPS];		// demo seconds = a + k * graph seconds, per group
static float tac_aoff[TAC_MAX_GROUPS];
static int tac_ksamples[TAC_MAX_GROUPS];
static float tac_scale = 1.0f;					// multiplies graph seconds in tac_dijkstra

static tac_dpair_t *tac_danger = NULL;			// [node * TAC_NDANGER + i]
static float *tac_still = NULL;					// per node: sniper still seconds (scoped weighs more), normalised
static float *tac_deaths = NULL;				// per node: victims killed here (all D records), normalised
static float *tac_kfrom = NULL;					// per node: sniper kills scored from here, normalised
static tac_dpair_t *tac_kvict = NULL;			// [node * TAC_NWATCH + i]: strongest victim cells of those kills
static int tac_perch_nodes = 0;

static tac_team_t tac_team[MAX_TEAMS + 1];
static int tac_round = 0;
static int tac_update_frame = -1;
static qboolean tac_prev_lca = false, tac_pending = false, tac_built = false;
static int tac_pend_frame = 0;

static struct { int node, owner, team, round; } tac_res[TAC_MAX_RES];

// Hotspot/stand nodes whose path failed or wades, remembered for the map (the hotspot list is rebuilt every round)
#define TAC_MAX_BAD			48
static int tac_bad[TAC_MAX_BAD], tac_nbad = 0;

extern const float *node_hum_danger_public;	// botlib_human.c: per-node kill-zone danger [0,1] or NULL

static qboolean tac_is_bad(int node)
{
	for (int i = 0; i < tac_nbad; i++) if (tac_bad[i] == node) return true;
	return false;
}

// ---------------------------------------------------------------------------
// Cell tables
// ---------------------------------------------------------------------------
static int tac_cellcmp(const int *a, const int *b)
{
	if (a[0] != b[0]) return a[0] - b[0];
	if (a[1] != b[1]) return a[1] - b[1];
	return a[2] - b[2];
}

// Every record starts with its sort key: three ints (the cell)
static int tac_rec_cmp(const void *a, const void *b) { return tac_cellcmp((const int *)a, (const int *)b); }

static int tac_lb(const void *base, int n, size_t sz, int cx, int cy, int cz)
{
	int key[3] = { cx, cy, cz };
	int lo = 0, hi = n;
	while (lo < hi)
	{
		int mid = (lo + hi) / 2;
		if (tac_cellcmp((const int *)((const char *)base + mid * sz), key) < 0) lo = mid + 1;
		else hi = mid;
	}
	return lo;
}

static int tac_floor_div(float v)
{
	return (int)floorf(v / (float)tac_cellsize);
}

// The cell a human standing on this node would be reported in (player origins
// sit about 24u above the floor the node is placed on)
static void tac_node_cell(int node, int *cx, int *cy, int *cz)
{
	*cx = tac_floor_div(nodes[node].origin[0]);
	*cy = tac_floor_div(nodes[node].origin[1]);
	*cz = tac_floor_div(nodes[node].origin[2] + 24.f);
}

static void tac_cell_center(int cx, int cy, int cz, vec3_t out)
{
	out[0] = (cx + 0.5f) * tac_cellsize;
	out[1] = (cy + 0.5f) * tac_cellsize;
	out[2] = (cz + 0.5f) * tac_cellsize;
}

// ---------------------------------------------------------------------------
// Graph travel time (Dijkstra over links, straight-line length / 300 u/s)
// ---------------------------------------------------------------------------
typedef struct { float d; int n; } tac_hent_t;
static tac_hent_t *tac_heap = NULL;
static int tac_heap_n = 0, tac_heap_cap = 0;

static void tac_heap_push(float d, int n)
{
	if (tac_heap_n >= tac_heap_cap)
	{
		tac_heap_cap = tac_heap_cap ? tac_heap_cap * 2 : 4096;
		tac_heap = realloc(tac_heap, sizeof(tac_hent_t) * tac_heap_cap);
	}
	int i = tac_heap_n++;
	while (i > 0 && tac_heap[(i - 1) / 2].d > d)
	{
		tac_heap[i] = tac_heap[(i - 1) / 2];
		i = (i - 1) / 2;
	}
	tac_heap[i].d = d;
	tac_heap[i].n = n;
}

static tac_hent_t tac_heap_pop(void)
{
	tac_hent_t top = tac_heap[0], last = tac_heap[--tac_heap_n];
	int i = 0;
	for (;;)
	{
		int c = 2 * i + 1;
		if (c >= tac_heap_n) break;
		if (c + 1 < tac_heap_n && tac_heap[c + 1].d < tac_heap[c].d) c++;
		if (tac_heap[c].d >= last.d) break;
		tac_heap[i] = tac_heap[c];
		i = c;
	}
	if (tac_heap_n > 0) tac_heap[i] = last;
	return top;
}

// dist[] holds start values (>= TAC_FAR = not a source). lock[n] != 0 pins a
// node's value (it still propagates). Result: seconds, TAC_FAR if unreachable.
static void tac_dijkstra(float *dist, const byte *lock)
{
	tac_heap_n = 0;
	for (int i = 0; i < numnodes; i++)
		if (dist[i] < TAC_FAR) tac_heap_push(dist[i], i);
	while (tac_heap_n)
	{
		tac_hent_t h = tac_heap_pop();
		if (h.d > dist[h.n]) continue;
		node_t *nd = &nodes[h.n];
		for (int l = 0; l < nd->num_links; l++)
		{
			int t = nd->links[l].targetNode;
			if (t < 0 || t >= numnodes || !nodes[t].inuse || nd->links[l].targetNodeType == NODE_POI_LOOKAT) continue;
			if (lock && lock[t]) continue;
			float len = VectorDistance(nd->origin, nodes[t].origin) / TAC_SPEED * tac_scale;
			if (nodes[t].type == NODE_WATER) len *= 3.f;
			float nd2 = h.d + len;
			if (nd2 < dist[t])
			{
				dist[t] = nd2;
				tac_heap_push(nd2, t);
			}
		}
	}
}

// ---------------------------------------------------------------------------
// Loader
// ---------------------------------------------------------------------------
static void tac_free(void)
{
	free(tac_okey); tac_okey = NULL;
	for (int g = 0; g < TAC_MAX_GROUPS; g++) { free(tac_oown[g]); tac_oown[g] = NULL; }
	tac_oown_n = tac_oown_next = 0;
	free(tac_probe); tac_probe = NULL; tac_probe_next = tac_probe_n = tac_probe_left = 0;
	free(tac_s); free(tac_r); free(tac_d); free(tac_k); free(tac_o);
	tac_s = NULL; tac_r = NULL; tac_d = NULL; tac_k = NULL; tac_o = NULL;
	tac_ns = tac_nr = tac_nd = tac_nk = tac_no = 0;
	for (int g = 0; g < TAC_MAX_GROUPS; g++)
	{
		free(tac_reach[g]); free(tac_est[g]);
		tac_reach[g] = NULL; tac_est[g] = NULL;
	}
	free(tac_danger); free(tac_still); free(tac_kfrom); free(tac_kvict); free(tac_deaths);
	tac_danger = NULL; tac_still = NULL; tac_kfrom = NULL; tac_kvict = NULL; tac_deaths = NULL;
	tac_ngroups = 0;
	tac_perch_nodes = 0;
	tac_loaded = false;
	memset(tac_group_cells, 0, sizeof(tac_group_cells));
	memset(tac_ksamples, 0, sizeof(tac_ksamples));
	memset(tac_aoff, 0, sizeof(tac_aoff));
	for (int g = 0; g < TAC_MAX_GROUPS; g++) tac_kscale[g] = 1.0f;
	for (int t = 0; t <= MAX_TEAMS; t++)
	{
		free(tac_team[t].fb_own); free(tac_team[t].fb_enemy);
		free(tac_team[t].prior); free(tac_team[t].threat); free(tac_team[t].cleared);
	}
	memset(tac_team, 0, sizeof(tac_team));
	memset(tac_res, 0, sizeof(tac_res));
	tac_nbad = 0;
}

static void tac_grow(void **arr, int *n, int *cap, size_t sz)
{
	if (*n >= *cap)
	{
		*cap = *cap ? *cap * 2 : 1024;
		*arr = realloc(*arr, sz * *cap);
	}
}

static qboolean tac_parse(const char *filename)
{
	FILE *f = fopen(filename, "r");
	if (!f)
		return false;
	char line[256], tag[8], mapname[MAX_QPATH];
	int ndemos = 0, nrounds = 0;
	if (!fgets(line, sizeof(line), f) || sscanf(line, "%7s %63s %d %d %d", tag, mapname, &tac_cellsize, &ndemos, &nrounds) < 4 ||
		strcmp(tag, "TAC1") != 0 || tac_cellsize <= 0)
	{
		Com_Printf("%s WARNING: bad header in %s\n", __func__, filename);
		fclose(f);
		return false;
	}
	int cap_s = 0, cap_r = 0, cap_d = 0, cap_k = 0, cap_o = 0;
	while (fgets(line, sizeof(line), f))
	{
		if (line[0] == '#' || line[0] == '\n')
			continue;
		if (line[0] == 'G' && line[1] == ' ')
		{
			int id, starts, np; float x, y, z;
			if (sscanf(line, "G %d %f %f %f %d %d", &id, &x, &y, &z, &starts, &np) >= 4 && id >= 0 && id < TAC_MAX_GROUPS)
			{
				VectorSet(tac_gpos[id], x, y, z);
				if (id >= tac_ngroups) tac_ngroups = id + 1;
			}
		}
		else if (line[0] == 'R' && line[1] == ' ')
		{
			tac_rrec_t r; int rounds; float p25;
			if (sscanf(line, "R %d %d %d %d %d %f %f", &r.g, &r.cx, &r.cy, &r.cz, &rounds, &r.med, &p25) >= 6 && r.g >= 0 && r.g < TAC_MAX_GROUPS)
			{
				tac_grow((void **)&tac_r, &tac_nr, &cap_r, sizeof(tac_rrec_t));
				tac_r[tac_nr++] = r;
				tac_group_cells[r.g]++;
			}
		}
		else if (line[0] == 'D' && line[1] == ' ')
		{
			tac_drec_t d; float med;
			if (sscanf(line, "D %d %d %d %d %d %d %d %f", &d.vx, &d.vy, &d.vz, &d.kx, &d.ky, &d.kz, &d.count, &med) >= 7)
			{
				tac_grow((void **)&tac_d, &tac_nd, &cap_d, sizeof(tac_drec_t));
				tac_d[tac_nd++] = d;
			}
		}
		else if (line[0] == 'S' && line[1] == ' ')
		{
			tac_cell_t c;
			if (sscanf(line, "S %d %d %d %f %f", &c.cx, &c.cy, &c.cz, &c.a, &c.b) >= 5)
			{
				tac_grow((void **)&tac_s, &tac_ns, &cap_s, sizeof(tac_cell_t));
				tac_s[tac_ns++] = c;
			}
		}
		else if (line[0] == 'K' && line[1] == ' ')
		{
			tac_krec_t k;
			if (sscanf(line, "K %d %d %d %d %d %d %d", &k.kx, &k.ky, &k.kz, &k.vx, &k.vy, &k.vz, &k.count) >= 7)
			{
				tac_grow((void **)&tac_k, &tac_nk, &cap_k, sizeof(tac_krec_t));
				tac_k[tac_nk++] = k;
			}
		}
		else if (line[0] == 'O' && line[1] == ' ')
		{
			int g, cx, cy, cz, n;
			if (sscanf(line, "O %d %d %d %d %d", &g, &cx, &cy, &cz, &n) >= 5)
			{
				tac_grow((void **)&tac_o, &tac_no, &cap_o, sizeof(tac_open_t));
				tac_cell_center(cx, cy, cz, tac_o[tac_no].pos);
				tac_o[tac_no].g = g;
				tac_o[tac_no].count = n;
				tac_no++;
			}
		}
	}
	fclose(f);
	// R sorts by cell then group (the group sits after the cell key)
	// a list without rows is NULL, which qsort must not get
	if (tac_nr) qsort(tac_r, tac_nr, sizeof(tac_rrec_t), tac_rec_cmp);
	if (tac_ns) qsort(tac_s, tac_ns, sizeof(tac_cell_t), tac_rec_cmp);
	if (tac_nd) qsort(tac_d, tac_nd, sizeof(tac_drec_t), tac_rec_cmp);
	if (tac_nk) qsort(tac_k, tac_nk, sizeof(tac_krec_t), tac_rec_cmp);
	return tac_ngroups > 0 && tac_nr > 0;
}

static void tac_top_insert(tac_dpair_t *list, int n, const vec3_t pos, int count)
{
	for (int i = 0; i < n; i++)
		if (count > list[i].count)
		{
			for (int m = n - 1; m > i; m--) list[m] = list[m - 1];
			VectorCopy(pos, list[i].pos);
			list[i].count = count;
			return;
		}
}

static int tac_nearest_node(const vec3_t pos);

static int tac_floatcmp(const void *a, const void *b)
{
	float d = *(const float *)a - *(const float *)b;
	return d < 0 ? -1 : (d > 0 ? 1 : 0);
}

// Fit demo first-reach seconds = a + k * graph seconds from the group's spawn
// nodes over the nodes that have data (median ratio / median offset)
static void tac_calibrate(int g, const byte *has)
{
	float *gd = malloc(sizeof(float) * numnodes), *v = malloc(sizeof(float) * numnodes);
	for (int i = 0; i < numnodes; i++) gd[i] = TAC_FAR;
	int srcs = 0;
	static const char *classes[] = { "info_player_deathmatch", "info_player_team1", "info_player_team2", "info_player_team3" };
	for (int c = 0; c < 4; c++)
	{
		edict_t *spot = NULL;
		while ((spot = G_Find(spot, FOFS(classname), (char *)classes[c])) != NULL)
			if (VectorDistance(spot->s.origin, tac_gpos[g]) < 400.f)
			{
				int n = tac_nearest_node(spot->s.origin);
				if (n != INVALID) { gd[n] = 0; srcs++; }
			}
	}
	if (!srcs)
	{
		int n = tac_nearest_node(tac_gpos[g]);
		if (n != INVALID) { gd[n] = 0; srcs++; }
	}
	tac_kscale[g] = 1.0f;
	tac_aoff[g] = 0;
	tac_ksamples[g] = 0;
	if (srcs)
	{
		float save = tac_scale;
		tac_scale = 1.0f;
		tac_dijkstra(gd, NULL);
		tac_scale = save;
		int n = 0;
		for (int i = 0; i < numnodes; i++)
			if (has[i] && gd[i] >= 3.f && gd[i] < TAC_FAR && tac_reach[g][i] >= 2.f && tac_reach[g][i] < TAC_FAR)
				v[n++] = tac_reach[g][i] / gd[i];
		if (n >= 8)
		{
			qsort(v, n, sizeof(float), tac_floatcmp);
			float k = fminf(fmaxf(v[n / 2], 0.5f), 3.0f);
			int m = 0;
			for (int i = 0; i < numnodes; i++)
				if (has[i] && gd[i] < TAC_FAR && tac_reach[g][i] < TAC_FAR)
					v[m++] = tac_reach[g][i] - k * gd[i];
			qsort(v, m, sizeof(float), tac_floatcmp);
			tac_kscale[g] = k;
			tac_aoff[g] = fminf(fmaxf(v[m / 2], 0.f), 4.f);
			tac_ksamples[g] = n;
		}
	}
	free(gd); free(v);
}

// Map the cell tables onto nodes
static void tac_map_nodes(void)
{
	int n = numnodes;
	for (int g = 0; g < tac_ngroups; g++)
	{
		tac_reach[g] = malloc(sizeof(float) * n);
		tac_est[g] = calloc(n, 1);
		byte *has = calloc(n, 1);
		for (int i = 0; i < n; i++) tac_reach[g][i] = TAC_FAR;
		if (tac_group_cells[g] > 0)
		{
			for (int i = 0; i < n; i++)
			{
				if (!nodes[i].inuse) continue;
				int cx, cy, cz;
				tac_node_cell(i, &cx, &cy, &cz);
				static const int dzs[3] = { 0, 1, -1 };
				for (int k = 0; k < 3 && !has[i]; k++)
				{
					int j = tac_lb(tac_r, tac_nr, sizeof(tac_rrec_t), cx, cy, cz + dzs[k]);
					for (; j < tac_nr && tac_r[j].cx == cx && tac_r[j].cy == cy && tac_r[j].cz == cz + dzs[k]; j++)
						if (tac_r[j].g == g) { tac_reach[g][i] = tac_r[j].med; has[i] = 1; break; }
				}
			}
			// Holes: graph travel time (scaled to how fast humans really get there) from the nodes that have data
			tac_calibrate(g, has);
			tac_scale = tac_kscale[g];
			tac_dijkstra(tac_reach[g], has);
			tac_scale = 1.0f;
			for (int i = 0; i < n; i++) tac_est[g][i] = !has[i];
		}
		free(has);
	}

	tac_danger = calloc((size_t)n * TAC_NDANGER, sizeof(tac_dpair_t));
	tac_still = calloc(n, sizeof(float));
	tac_kfrom = calloc(n, sizeof(float));
	tac_deaths = calloc(n, sizeof(float));
	tac_kvict = calloc((size_t)n * TAC_NWATCH, sizeof(tac_dpair_t));
	float max_still = 0, max_k = 0, max_dead = 0;
	for (int i = 0; i < n; i++)
	{
		if (!nodes[i].inuse) continue;
		int cx, cy, cz;
		tac_node_cell(i, &cx, &cy, &cz);
		// D: strongest killer cells over this node's cell and the one above/below
		for (int dz = -1; dz <= 1; dz++)
		{
			int j = tac_lb(tac_d, tac_nd, sizeof(tac_drec_t), cx, cy, cz + dz);
			for (; j < tac_nd && tac_d[j].vx == cx && tac_d[j].vy == cy && tac_d[j].vz == cz + dz; j++)
			{
				vec3_t kp;
				tac_cell_center(tac_d[j].kx, tac_d[j].ky, tac_d[j].kz, kp);
				tac_top_insert(&tac_danger[i * TAC_NDANGER], TAC_NDANGER, kp, tac_d[j].count * (dz ? 1 : 2));
				tac_deaths[i] += tac_d[j].count * (dz ? 0.5f : 1.f);
			}
		}
		// S: sniper time on this spot (scoped time is the real perch signal)
		for (int dz = -1; dz <= 1; dz++)
		{
			int j = tac_lb(tac_s, tac_ns, sizeof(tac_cell_t), cx, cy, cz + dz);
			if (j < tac_ns && tac_s[j].cx == cx && tac_s[j].cy == cy && tac_s[j].cz == cz + dz)
				tac_still[i] += (tac_s[j].b + 0.3f * tac_s[j].a) * (dz ? 0.5f : 1.f);
		}
		// K: kills scored from the surrounding 3x3 cells (sparse events)
		for (int dx = -1; dx <= 1; dx++)
			for (int dy = -1; dy <= 1; dy++)
				for (int dz = -1; dz <= 1; dz++)
				{
					int j = tac_lb(tac_k, tac_nk, sizeof(tac_krec_t), cx + dx, cy + dy, cz + dz);
					float w = ((dx == 0 && dy == 0) ? 1.f : 0.5f) * (dz ? 0.5f : 1.f);
					for (; j < tac_nk && tac_k[j].kx == cx + dx && tac_k[j].ky == cy + dy && tac_k[j].kz == cz + dz; j++)
					{
						tac_kfrom[i] += tac_k[j].count * w;
						vec3_t vp;
						tac_cell_center(tac_k[j].vx, tac_k[j].vy, tac_k[j].vz, vp);
						tac_top_insert(&tac_kvict[i * TAC_NWATCH], TAC_NWATCH, vp, (int)(tac_k[j].count * w * 4));
					}
				}
		if (tac_deaths[i] > max_dead) max_dead = tac_deaths[i];
		if (tac_still[i] > max_still) max_still = tac_still[i];
		if (tac_kfrom[i] > max_k) max_k = tac_kfrom[i];
	}
	for (int i = 0; i < n; i++)
	{
		if (max_still > 0) tac_still[i] /= max_still;
		if (max_k > 0) tac_kfrom[i] /= max_k;
		if (max_dead > 0) tac_deaths[i] /= max_dead;
		if (tac_still[i] > 0.02f || tac_kfrom[i] > 0.02f) tac_perch_nodes++;
	}
}

void BOTLIB_TAC_Load(void)
{
	char filename[MAX_QPATH * 2];
	cvar_t *game_dir = gi.cvar("game", "action", 0);
	cvar_t *botdir = gi.cvar("botdir", "bots", 0);

	tac_free();
	Q_strlcpy(tac_loaded_map, level.mapname, sizeof(tac_loaded_map));
	tac_loaded_nodes = numnodes;
	if (!numnodes || !bot_humandata->value)
		return;

	Q_snprintf(filename, sizeof(filename), "./%s/%s/human/%s.tac", game_dir->string, botdir->string, level.mapname);
	double t0 = BOTLIB_LoadClock();
	qboolean parsed = tac_parse(filename);
	BOTLIB_LoadProf("tac_parse", t0);
	if (!parsed)
	{
		Com_Printf("%s INFO: no tactical data for %s (%s); roles use graph travel times\n", __func__, level.mapname, filename);
		free(tac_s); free(tac_r); free(tac_d); free(tac_k); free(tac_o);
		tac_s = NULL; tac_r = NULL; tac_d = NULL; tac_k = NULL; tac_o = NULL;
		tac_ns = tac_nr = tac_nd = tac_nk = tac_no = 0;
		tac_ngroups = 0;
		return;
	}
	t0 = BOTLIB_LoadClock();
	tac_map_nodes();
	BOTLIB_LoadProf("tac_map_nodes", t0);
	tac_loaded = true;

	Com_Printf("%s INFO: %s: %d spawn groups, %d reach cells, %d danger pairs, %d sniper cells, %d sniper kill pairs, %d opening cells; %d perch nodes\n",
		__func__, level.mapname, tac_ngroups, tac_nr, tac_nd, tac_ns, tac_nk, tac_no, tac_perch_nodes);
	if (bot_debug->value)
		for (int g = 0; g < tac_ngroups; g++)
		{
			int have = 0, est = 0;
			if (tac_reach[g])
				for (int i = 0; i < numnodes; i++) { if (!nodes[i].inuse) continue; if (tac_est[g][i]) est++; else have++; }
			Com_Printf("%s group %d at [%.0f %.0f %.0f]: %d cells, %d nodes with data, %d estimated, calibration k %.2f a %.1fs (%d samples)\n", __func__, g,
				tac_gpos[g][0], tac_gpos[g][1], tac_gpos[g][2], tac_group_cells[g], have, est, tac_kscale[g], tac_aoff[g], tac_ksamples[g]);
		}
}

static void tac_ensure_loaded(void)
{
	if (tac_loaded_nodes == numnodes && !strcmp(tac_loaded_map, level.mapname))
		return;
	BOTLIB_TAC_Load();
}

// ---------------------------------------------------------------------------
// Round setup: sides and front
// ---------------------------------------------------------------------------
static int tac_nearest_node(const vec3_t pos)
{
	int best = INVALID;
	float bd = 1e30f;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type == NODE_WATER || nodes[i].type == NODE_LADDER) continue;
		float d = VectorDistance((float *)pos, nodes[i].origin);
		if (d < bd) { bd = d; best = i; }
	}
	return best;
}

static qboolean tac_member(edict_t *e, int team)
{
	return e && e->inuse && e->client && e->client->resp.team == team && e->solid != SOLID_NOT &&
		e->deadflag == DEAD_NO && e->health > 0;
}

static unsigned tac_team_sig(int team)
{
	unsigned sig = 0;
	for (int i = 0; i < num_players; i++)
		if (tac_member(players[i], team))
			sig |= 1u << ((players[i] - g_edicts) & 31);
	return sig;
}

// Graph fallback: own = travel time from where the team stands, enemy = travel
// time from the spawn point farthest from it (the game seats the other team
// on the farthest spawns)
static void tac_fallback_reach(tac_team_t *t, int team)
{
	free(t->fb_own); free(t->fb_enemy);
	t->fb_own = malloc(sizeof(float) * numnodes);
	t->fb_enemy = malloc(sizeof(float) * numnodes);
	for (int i = 0; i < numnodes; i++) t->fb_own[i] = t->fb_enemy[i] = TAC_FAR;
	for (int i = 0; i < num_players; i++)
		if (tac_member(players[i], team))
		{
			int n = tac_nearest_node(players[i]->s.origin);
			if (n != INVALID) t->fb_own[n] = 0;
		}
	vec3_t far_pos = { 0, 0, 0 };
	float far_d = -1;
	const char *classes[] = { "info_player_deathmatch", "info_player_team1", "info_player_team2", "info_player_team3" };
	for (int c = 0; c < 4; c++)
	{
		edict_t *spot = NULL;
		while ((spot = G_Find(spot, FOFS(classname), (char *)classes[c])) != NULL)
		{
			float d = VectorDistance(spot->s.origin, t->centroid);
			if (d > far_d) { far_d = d; VectorCopy(spot->s.origin, far_pos); }
		}
	}
	VectorCopy(far_pos, t->enemy_pos);
	int en = far_d > 0 ? tac_nearest_node(far_pos) : INVALID;
	if (en != INVALID) t->fb_enemy[en] = 0;
	tac_dijkstra(t->fb_own, NULL);
	tac_dijkstra(t->fb_enemy, NULL);
	t->own = t->fb_own;
	t->enemy = t->fb_enemy;
	t->own_g = t->enemy_g = -1;
	t->fallback = true;
}

// ---------------------------------------------------------------------------
// Rifle hotspots (D5): where humans stood early and fought (occupancy + kills
// + deaths from the .hum/.tac), spaced out, with the side margin attached
// ---------------------------------------------------------------------------
static qboolean tac_hs_type(int type)
{
	return type == NODE_MOVE || type == NODE_STEP || type == NODE_ITEM || type == NODE_JUMP;
}

static qboolean tac_wet(const vec3_t pos)
{
	vec3_t p;
	VectorCopy(pos, p);
	p[2] += 24.f;
	return (gi.pointcontents(p) & MASK_WATER) != 0;
}

// bot_hotspotledge: a hotspot whose floor ends within 96 u in a drop with no floor 400 u down (tropical's
// pyramid steps over the void) sends a rifle at round start along 32 u ledges and a 64 u jump; most of
// the map's void deaths start there
static qboolean tac_ledge(const vec3_t pos)
{
	const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
	for (int a = 0; a < 8; a++)
	{
		const float yaw = a * (float)M_PI / 4.f;
		for (int r = 48; r <= 96; r += 48)
		{
			vec3_t from = { pos[0], pos[1], pos[2] + 2.f }, out = { pos[0] + cosf(yaw) * r, pos[1] + sinf(yaw) * r, pos[2] + 2.f }, down;
			trace_t tr = gi.trace(from, mins, maxs, out, NULL, MASK_PLAYERSOLID);
			if (tr.startsolid || tr.fraction < 1.f)
				break; // a wall that way: no drop
			VectorCopy(out, down);
			down[2] -= 400.f;
			tr = gi.trace(out, mins, maxs, down, NULL, MASK_PLAYERSOLID);
			if (!tr.startsolid && tr.fraction >= 1.f)
				return true;
		}
	}
	return false;
}

static int tac_okey_cmp(const void *pa, const void *pb)
{
	const tac_okey_t *a = pa, *b = pb;
	if (a->g != b->g) return a->g - b->g;
	if (a->bx != b->bx) return a->bx - b->bx;
	return a->by - b->by;
}

static int tac_obucket(float v)
{
	return (int)floorf(v / 128.f);
}

// Our group's humans standing here at the first kill (O records within 128u), as a count. Only the 3x3
// 128 u buckets around the node can hold such records; counts are integers, so the sum is exact in any order.
static float tac_count_open(int g, int node)
{
	float sum = 0;
	if (!tac_no)
		return 0;
	if (!tac_okey)
	{
		tac_okey = malloc(sizeof(tac_okey_t) * tac_no);
		for (int i = 0; i < tac_no; i++)
		{
			tac_okey[i].g = tac_o[i].g;
			tac_okey[i].bx = tac_obucket(tac_o[i].pos[0]);
			tac_okey[i].by = tac_obucket(tac_o[i].pos[1]);
			tac_okey[i].i = i;
		}
		qsort(tac_okey, tac_no, sizeof(tac_okey_t), tac_okey_cmp);
	}
	const int nbx = tac_obucket(nodes[node].origin[0]), nby = tac_obucket(nodes[node].origin[1]);
	for (int bx = nbx - 1; bx <= nbx + 1; bx++)
		for (int by = nby - 1; by <= nby + 1; by++)
		{
			tac_okey_t key = { g, bx, by, 0 };
			int lo = 0, hi = tac_no;
			while (lo < hi)
			{
				int mid = (lo + hi) / 2;
				if (tac_okey_cmp(&tac_okey[mid], &key) < 0) lo = mid + 1;
				else hi = mid;
			}
			for (; lo < tac_no && !tac_okey_cmp(&tac_okey[lo], &key); lo++)
			{
				const tac_open_t *o = &tac_o[tac_okey[lo].i];
				float dx = o->pos[0] - nodes[node].origin[0], dy = o->pos[1] - nodes[node].origin[1];
				if (dx * dx + dy * dy < 128.f * 128.f && fabsf(o->pos[2] - (nodes[node].origin[2] + 24.f)) < 80.f)
					sum += o->count;
			}
		}
	return sum;
}

// The count per group and node is the same all map long
static float tac_own_open(int g, int node)
{
	if (g < 0 || g >= TAC_MAX_GROUPS)
		return 0;
	if (tac_oown_n != numnodes)
	{
		for (int k = 0; k < TAC_MAX_GROUPS; k++) { free(tac_oown[k]); tac_oown[k] = NULL; }
		tac_oown_n = numnodes;
		tac_oown_next = 0;
	}
	if (!tac_oown[g])
	{
		tac_oown[g] = malloc(sizeof(float) * numnodes);
		for (int i = 0; i < numnodes; i++) tac_oown[g][i] = -1.f;
	}
	if (tac_oown[g][node] < 0.f)
		tac_oown[g][node] = tac_count_open(g, node);
	return tac_oown[g][node];
}

// Nodes that can ever be a hotspot, whatever the round (the rest of tac_build_hotspots' filter changes per round)
static qboolean tac_hs_static(int i)
{
	return nodes[i].inuse && tac_hs_type(nodes[i].type) && nodes[i].num_links >= 2;
}

// Any solid entity (player, body, door, glass) inside the volume tac_wet and tac_ledge sample at this node.
// Those traces and pointcontents only differ from world-only results when one is, so a probe made with the
// volume empty holds for any later frame whose volume is empty too (#400).
static qboolean tac_probe_ents(int i)
{
	static edict_t *touch[MAX_EDICTS];
	const float *o = nodes[i].origin;
	const vec3_t mins = { o[0] - 114.f, o[1] - 114.f, o[2] - 424.f }, maxs = { o[0] + 114.f, o[1] + 114.f, o[2] + 36.f };
	return gi.BoxEdicts(mins, maxs, touch, MAX_EDICTS, AREA_SOLID) > 0;
}

static byte tac_probe_now(int i)
{
	byte b = TAC_PROBE_DONE;
	if (tac_wet(nodes[i].origin)) b |= TAC_PROBE_WET;
	else if (tac_ledge(nodes[i].origin)) b |= TAC_PROBE_LEDGE;
	return b;
}

static void tac_probe_alloc(void)
{
	if (tac_probe && tac_probe_n == numnodes)
		return;
	free(tac_probe);
	tac_probe = calloc(numnodes, 1);
	tac_probe_n = numnodes;
	tac_probe_next = tac_probe_left = 0;
}

// bot_roundspread: water and ledge probes for one node. Probes made with no entity in the node's volume are
// kept for the map (tac_probe_step fills them a few nodes a frame); a node with an entity in its volume now,
// or not cached yet, is probed here, so the result is the same as probing every node this frame (#400).
static byte tac_probe_node(int i)
{
	tac_probe_alloc();
	if (tac_probe_ents(i))
	{
		tac_probe_fresh++;
		return tac_probe_now(i);
	}
	if (!(tac_probe[i] & TAC_PROBE_DONE))
	{
		tac_probe_fresh++;
		tac_probe[i] = tac_probe_now(i);
	}
	return tac_probe[i];
}

// Fill the cache a few nodes a frame; nodes with an entity in their volume are skipped and retried on the next pass
static void tac_probe_step(void)
{
	if (!bot_roundspread->value || !bot_hotspotledge->value || numnodes > MAX_PNODES)
		return;
	tac_probe_alloc();
	for (int done = 0, seen = 0; seen < numnodes && done < TAC_PROBE_PER_FRAME; seen++, tac_probe_next++)
	{
		if (tac_probe_next >= numnodes)
		{
			if (!tac_probe_left)
				return;
			tac_probe_next = 0;
			tac_probe_left = 0;
		}
		const int i = tac_probe_next;
		if ((tac_probe[i] & TAC_PROBE_DONE) || !tac_hs_static(i) || tac_is_bad(i))
			continue;
		done++;
		if (tac_probe_ents(i))
			tac_probe_left++;
		else
			tac_probe[i] = tac_probe_now(i);
	}
}

// Count a few nodes a frame before the round needs them
static void tac_open_step(void)
{
	if (!tac_no || !BOTLIB_HUMAN_Loaded() || numnodes > MAX_PNODES)
		return;
	for (int done = 0; tac_oown_next < numnodes && done < TAC_OPEN_PER_FRAME; tac_oown_next++)
	{
		if (!tac_hs_static(tac_oown_next) || tac_is_bad(tac_oown_next))
			continue;
		done++;
		for (int g = 0; g < tac_ngroups; g++)
			if (tac_reach[g])
				tac_own_open(g, tac_oown_next);
	}
}

static float tac_open_bonus(const tac_team_t *t, int node);
static void tac_build_hotspots(tac_team_t *t)
{
	static float score[MAX_PNODES], oown[MAX_PNODES];
	t->nhs = 0;
	if (!BOTLIB_HUMAN_Loaded() || numnodes > MAX_PNODES)
		return;
	int home = tac_nearest_node(t->centroid);
	const byte *reach = home != INVALID ? BOTLIB_NAV_ReachableFrom(home) : NULL;
	if (!reach)
		return;
	float top = 0, omax = 0;
	for (int i = 0; i < numnodes; i++)
	{
		score[i] = oown[i] = 0;
		if (!nodes[i].inuse || !reach[i] || !tac_hs_type(nodes[i].type) || nodes[i].num_links < 2 || tac_is_bad(i)) continue;
		if (t->own[i] >= TAC_FAR || t->enemy[i] >= TAC_FAR) continue;
		if (VectorDistance(nodes[i].origin, t->centroid) < 500.f) continue;
		if (bot_roundspread->value && bot_hotspotledge->value)
		{
			if (tac_probe_node(i) & (TAC_PROBE_WET | TAC_PROBE_LEDGE)) continue;
		}
		else
		{
			if (tac_wet(nodes[i].origin)) continue;
			if (bot_hotspotledge->value && tac_ledge(nodes[i].origin)) continue;
		}
		oown[i] = tac_own_open(t->own_g, i);
		if (oown[i] > omax) omax = oown[i];
		score[i] = 1.f;
	}
	for (int i = 0; i < numnodes; i++)
	{
		if (score[i] <= 0.f) continue;
		float hgt = bot_uprole->value > 0.f ? 0.f : fmaxf(0.f, fminf((nodes[i].origin[2] - t->enemy_pos[2]) / 300.f, 1.f));
		float s = 0.35f * BOTLIB_HUMAN_NodeEarlyWeight(i) + 0.35f * BOTLIB_HUMAN_NodeKillWeight(i) + (tac_deaths ? 0.35f * tac_deaths[i] : 0.f)
			+ (omax > 0.f ? 1.0f * oown[i] / omax : 0.f) + 0.5f * hgt * (BOTLIB_HUMAN_NodeEarlyWeight(i) + BOTLIB_HUMAN_NodeLateWeight(i) > 0.1f)
			- (node_hum_danger_public ? 0.6f * node_hum_danger_public[i] : 0.f);
		if (s < 0.f) s = 0.f;
		score[i] = s;
		if (s > top) top = s;
	}
	if (top <= 0.f)
		return;
	while (t->nhs < TAC_MAX_HS)
	{
		int best = INVALID;
		float bs = 0.03f * top;
		for (int i = 0; i < numnodes; i++)
			if (score[i] > bs) { bs = score[i]; best = i; }
		if (best == INVALID)
			break;
		tac_hs_t *h = &t->hs[t->nhs++];
		h->node = best;
		h->base = h->prio = score[best] / top;
		h->power = omax > 0.f ? oown[best] / omax : 0.f;
		h->open = tac_open_bonus(t, best);
		h->up = nodes[best].origin[2] > t->centroid[2] + TAC_UP_STOREY;
		h->margin = t->enemy[best] - t->own[best];
		if (bot_debug->value)
			gi.dprintf("BOTLIB_TAC g%d hotspot %d node %d (%.0f %.0f %.0f) prio %.2f power %.2f margin %+.1fs\n", t->own_g, t->nhs - 1, best, nodes[best].origin[0], nodes[best].origin[1], nodes[best].origin[2], h->base, h->power, h->margin);
		h->ang = atan2f(nodes[best].origin[1] - t->centroid[1], nodes[best].origin[0] - t->centroid[0]);
		for (int i = 0; i < numnodes; i++)
			if (score[i] > 0 && VectorDistance(nodes[i].origin, nodes[best].origin) < TAC_HS_SPACING)
				score[i] = 0;
	}
}

static void tac_build_prior(tac_team_t *t)
{
	for (int i = 0; i < numnodes; i++)
	{
		float m = t->enemy[i];
		for (int k = 0; k < t->nplaus; k++)
			if (t->plaus[k] != t->enemy_g && tac_reach[t->plaus[k]][i] + TAC_UNLIKELY_LAG < m)
				m = tac_reach[t->plaus[k]][i] + TAC_UNLIKELY_LAG;
		t->prior[i] = t->threat[i] = m;
	}
}

static void tac_build_team(int team)
{
	tac_team_t *t = &tac_team[team];
	t->valid = false;
	vec3_t sum = { 0, 0, 0 };
	int n = 0;
	for (int i = 0; i < num_players; i++)
		if (tac_member(players[i], team))
		{
			VectorAdd(sum, players[i]->s.origin, sum);
			n++;
		}
	t->nmembers = n;
	if (!n || !numnodes)
		return;
	VectorScale(sum, 1.0f / n, t->centroid);
	t->round = tac_round;
	t->alive_sig = tac_team_sig(team);
	t->fallback = false;

	if (tac_loaded)
	{
		int og = -1, eg = -1;
		float bd = 1e30f, fd = -1;
		for (int g = 0; g < tac_ngroups; g++)
		{
			if (!tac_reach[g]) continue;
			float d = VectorDistance(t->centroid, tac_gpos[g]);
			if (d < bd) { bd = d; og = g; }
		}
		for (int g = 0; g < tac_ngroups && og >= 0; g++)
		{
			if (g == og || !tac_reach[g]) continue;
			float d = VectorDistance(tac_gpos[og], tac_gpos[g]);
			if (d > fd) { fd = d; eg = g; }
		}
		if (og >= 0 && eg >= 0)
		{
			t->own_g = og; t->enemy_g = eg;
			t->own = tac_reach[og]; t->enemy = tac_reach[eg];
			VectorCopy(tac_gpos[eg], t->enemy_pos);
		}
		else
			tac_fallback_reach(t, team);
	}
	else
		tac_fallback_reach(t, team);

	// Threat field: the believed enemy group, the other plausible ones a little later
	t->nplaus = 0;
	t->kscale = (t->enemy_g >= 0) ? tac_kscale[t->enemy_g] : 1.0f;
	if (t->own_g >= 0 && t->enemy_g >= 0)
	{
		float far_d = VectorDistance(tac_gpos[t->own_g], tac_gpos[t->enemy_g]);
		for (int g = 0; g < tac_ngroups; g++)
			if (g != t->own_g && tac_reach[g] && VectorDistance(tac_gpos[t->own_g], tac_gpos[g]) >= 0.6f * far_d)
				t->plaus[t->nplaus++] = g;
	}
	free(t->prior); free(t->threat); free(t->cleared);
	t->prior = malloc(sizeof(float) * numnodes);
	t->threat = malloc(sizeof(float) * numnodes);
	t->cleared = malloc(sizeof(float) * numnodes);
	for (int i = 0; i < numnodes; i++) t->cleared[i] = -TAC_FAR;
	t->clr_frame = 0;
	tac_build_prior(t);
	t->nseeds = 0;
	t->dirty = t->contacted = false;
	t->thr_frame = t->win_frame = t->win_count = 0;

	int home = tac_nearest_node(t->centroid);
	t->axis_s = home != INVALID ? t->enemy[home] - t->own[home] : 0;
	if (t->axis_s < 8.f) t->axis_s = 8.f;
	if (t->axis_s > 40.f) t->axis_s = 40.f;

	// What a perch should overlook: nodes the enemy reaches early, on or near its side
	t->napproach = 0;
	int cand[4096], nc = 0;
	for (int i = 0; i < numnodes && nc < 4096; i++)
	{
		if (!nodes[i].inuse || nodes[i].type == NODE_WATER || nodes[i].type == NODE_LADDER) continue;
		if (t->enemy[i] >= 1.f && t->enemy[i] <= 18.f && t->enemy[i] - t->own[i] <= 1.0f)
			cand[nc++] = i;
	}
	int stride = nc / TAC_MAX_APPROACH + 1;
	for (int i = 0; i < nc && t->napproach < TAC_MAX_APPROACH; i += stride)
		t->approach[t->napproach++] = cand[i];
	tac_build_hotspots(t);
	t->valid = true;
}

// ---------------------------------------------------------------------------
// Role table
// ---------------------------------------------------------------------------
const char *BOTLIB_TAC_RoleName(int role)
{
	switch (role)
	{
	case BOTLIB_ROLE_SNIPER: return "sniper";
	case BOTLIB_ROLE_PAIR: return "pair";
	case BOTLIB_ROLE_SOLO: return "solo";
	case BOTLIB_ROLE_FLANK: return "flank";
	}
	return "-";
}

static void tac_set_role(edict_t *e, int role, int slot, edict_t *mate)
{
	e->bot.aim.role = role;
	e->bot.aim.role_slot = slot;
	e->bot.aim.role_mate = mate ? (int)(mate - g_edicts) : 0;
}

static void tac_print_table(int team)
{
	tac_team_t *t = &tac_team[team];
	char buf[512];
	buf[0] = 0;
	for (int i = 0; i < num_players; i++)
	{
		edict_t *e = players[i];
		if (!tac_member(e, team)) continue;
		char one[96];
		Q_snprintf(one, sizeof(one), " %s(%s%s%s)", e->client->pers.netname, BOTLIB_TAC_RoleName(e->bot.aim.role),
			e->bot.aim.role == BOTLIB_ROLE_PAIR || e->bot.aim.role == BOTLIB_ROLE_FLANK ? va(" #%d", e->bot.aim.role_slot) : "",
			e->is_bot ? "" : ", human");
		Q_strlcat(buf, one, sizeof(buf));
	}
	gi.dprintf("BOTLIB_TAC round %d team %d: own group %d, enemy group %d%s, %d players:%s\n", tac_round, team,
		t->own_g, t->enemy_g, t->fallback ? " (graph fallback)" : "", t->nmembers, buf);
}

// Where the second pair member stands: 150-350 u from the hotspot, same side of the front
static int tac_offset_node(const tac_team_t *t, int hs_node, const byte *reach)
{
	int best = INVALID;
	float bs = -1e30f, hm = t->enemy[hs_node] - t->own[hs_node];
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || i == hs_node || (reach && !reach[i]) || !tac_hs_type(nodes[i].type) || nodes[i].num_links < 2 || tac_is_bad(i)) continue;
		float d = VectorDistance(nodes[i].origin, nodes[hs_node].origin);
		if (d < 150.f || d > 350.f) continue;
		float m = t->enemy[i] - t->own[i];
		if (m - hm > 2.0f || m - hm < -1.0f || tac_wet(nodes[i].origin)) continue;
		float s = -fabsf(d - 240.f) + 40.f * random();
		if (s > bs) { bs = s; best = i; }
	}
	return best;
}

static float tac_hs_factor(float margin)
{
	if (margin >= 1.0f) return 1.0f;		// ours first
	if (margin >= -1.0f) return 0.8f;		// contested
	return 0.1f;							// enemy gets there >1 s earlier: only as a later push
}

// Cells where teams from our group stood at the first kill (O), as a prior
static float tac_open_bonus(const tac_team_t *t, int node)
{
	int mx = 0, sum = 0;
	for (int i = 0; i < tac_no; i++)
	{
		if (tac_o[i].g != t->own_g) continue;
		if (tac_o[i].count > mx) mx = tac_o[i].count;
		if (VectorDistance(tac_o[i].pos, nodes[node].origin) < 300.f) sum += tac_o[i].count;
	}
	return mx > 0 ? fminf((float)sum / mx, 1.f) : 0.f;
}

static float tac_angdiff(float a, float b)
{
	float d = fabsf(a - b);
	while (d > 2 * M_PI) d -= 2 * M_PI;
	return d > M_PI ? 2 * M_PI - d : d;
}

static void tac_hs_reset(edict_t *e)
{
	bot_aim_state_t *a = &e->bot.aim;
	a->hs_state = BOTLIB_HS_NONE;
	a->hs_idx = -1;
	a->hs_node = INVALID;
	a->hs_offset = false;
	a->hs_visited = 0;
	a->hs_round = tac_round;
	a->hs_pushes = 0;
	a->hs_help_until = 0;
	for (int i = 0; i < 4; i++) a->hs_bad[i] = INVALID;
}

// bot_uprole: how many of a team's riflemen may hold hotspots a storey up (humans: 15-36% of rifle time up on urban2/gangsta)
static int tac_up_cap(int riflemen)
{
	return (int)floorf(bot_uprole->value * riflemen + 0.5f);
}

// Paragon-style assignment at round start: the pair (or flank/solo) takes the
// best hotspot by priority, margin and walking time; each assignment lowers
// that hotspot's priority by max/team_size per bot. The flank (and a second
// pair) must take a different direction from the spawn (> 45 deg).
static void tac_assign_hotspots(int team, edict_t **members, int nm)
{
	static float tt[MAX_PNODES];
	tac_team_t *t = &tac_team[team];
	for (int i = 0; i < nm; i++)
		tac_hs_reset(members[i]);
	if (!t->nhs || numnodes > MAX_PNODES)
		return;
	t->hs_size = nm > 0 ? nm : 1;
	for (int h = 0; h < t->nhs; h++) t->hs[h].prio = t->hs[h].base;

	edict_t *slots[MAX_CLIENTS][2];
	int ns = 0;
	for (int pass = 0; pass < 2; pass++)
		for (int i = 0; i < nm; i++)
		{
			edict_t *e = members[i];
			int r = e->bot.aim.role;
			if (!e->is_bot) continue;
			if (pass == 0 && r == BOTLIB_ROLE_PAIR)
			{
				edict_t *m = e->bot.aim.role_mate ? &g_edicts[e->bot.aim.role_mate] : NULL;
				if (m && m < e) continue;			// the lower entity leads, handled when it comes up
				slots[ns][0] = e;
				slots[ns][1] = (m && m->is_bot && tac_member(m, team)) ? m : NULL;
				ns++;
			}
			else if (pass == 1 && (r == BOTLIB_ROLE_SOLO || r == BOTLIB_ROLE_FLANK))
			{
				slots[ns][0] = e;
				slots[ns][1] = NULL;
				ns++;
			}
		}
	// a pair whose lower-numbered half is a human still needs a leader
	for (int i = 0; i < nm; i++)
	{
		edict_t *e = members[i];
		if (!e->is_bot || e->bot.aim.role != BOTLIB_ROLE_PAIR) continue;
		edict_t *m = e->bot.aim.role_mate ? &g_edicts[e->bot.aim.role_mate] : NULL;
		if (m && m < e && !m->is_bot)
		{
			slots[ns][0] = e;
			slots[ns][1] = NULL;
			ns++;
		}
	}

	float used_ang[MAX_CLIENTS];
	int nused = 0;
	const qboolean uprole = bot_uprole->value > 0.f;
	int nrifle = 0, nup = 0;
	for (int k = 0; k < ns; k++)
		nrifle += slots[k][1] ? 2 : 1;
	const int upcap = tac_up_cap(nrifle);
	for (int k = 0; k < ns; k++)
	{
		edict_t *lead = slots[k][0], *fol = slots[k][1];
		int from = tac_nearest_node(lead->s.origin);
		if (from == INVALID) continue;
		const byte *reach = BOTLIB_NAV_ReachableFrom(from);
		BOTLIB_TAC_TravelTimes(from, tt);
		int best = -1;
		float bs = -1e30f;
		const int nb0 = slots[k][1] ? 2 : 1;
		for (int relax = 0; relax < (uprole ? 3 : 2) && best < 0; relax++)
			for (int h = 0; h < t->nhs; h++)
			{
				tac_hs_t *hs = &t->hs[h];
				if (tt[hs->node] >= TAC_FAR || (reach && !reach[hs->node])) continue;
				if (uprole && relax < 2 && hs->up && nup + nb0 > upcap) continue;
				float s = hs->prio * tac_hs_factor(hs->margin) + 0.5f * hs->open + 0.8f * hs->power * (hs->base > 0.f ? hs->prio / hs->base : 0.f) * tac_hs_factor(hs->margin) - 0.02f * tt[hs->node];
				if (!relax)
				{
					qboolean near = false;
					for (int u = 0; u < nused; u++)
						if (tac_angdiff(hs->ang, used_ang[u]) <= (float)(45.0 * M_PI / 180.0)) near = true;
					if (near) continue;
				}
				if (s > bs) { bs = s; best = h; }
			}
		if (best < 0) continue;
		used_ang[nused++] = t->hs[best].ang;
		int nb = fol ? 2 : 1;
		if (t->hs[best].up) nup += nb;
		t->hs[best].prio -= nb * (1.0f / t->hs_size);
		edict_t *who[2] = { lead, fol };
		for (int w = 0; w < nb; w++)
		{
			bot_aim_state_t *a = &who[w]->bot.aim;
			a->hs_idx = best;
			a->hs_offset = (w == 1);
			a->hs_node = t->hs[best].node;
			if (w == 1)
			{
				int on = tac_offset_node(t, t->hs[best].node, reach);
				if (on != INVALID) a->hs_node = on;
			}
			a->hs_visited = 1u << best;
			if (bot_debug->value)
				gi.dprintf("BOTLIB_TAC round %d team %d: %s (%s) -> hotspot %d node %d%s margin %+.1fs prio %.2f (%.1fs away)\n", tac_round, team,
					who[w]->client->pers.netname, BOTLIB_TAC_RoleName(a->role), best, a->hs_node, w == 1 ? " (offset)" : "",
					t->hs[best].margin, t->hs[best].base, tt[a->hs_node < numnodes ? a->hs_node : t->hs[best].node]);
		}
	}
}

// Fresh table at round start; afterwards only widows are re-labelled
static void tac_assign_roles(int team, qboolean fresh)
{
	edict_t *members[MAX_CLIENTS], *rifles[MAX_CLIENTS];
	int nm = 0, nr = 0;
	for (int i = 0; i < num_players && nm < MAX_CLIENTS; i++)
		if (tac_member(players[i], team))
			members[nm++] = players[i];

	if (!fresh)
	{
		for (int i = 0; i < nm; i++)
		{
			edict_t *e = members[i];
			if ((e->bot.aim.role == BOTLIB_ROLE_PAIR) && e->bot.aim.role_mate &&
				!tac_member(&g_edicts[e->bot.aim.role_mate], team))
				tac_set_role(e, BOTLIB_ROLE_SOLO, e->bot.aim.role_slot, NULL);
		}
		// Priority of hotspots whose holders died goes back to the pool
		tac_team_t *t = &tac_team[team];
		for (int h = 0; h < t->nhs; h++)
			t->hs[h].prio = t->hs[h].base;
		for (int i = 0; i < nm; i++)
		{
			bot_aim_state_t *a = &members[i]->bot.aim;
			if (members[i]->is_bot && a->hs_round == tac_round && a->hs_idx >= 0 && a->hs_idx < t->nhs)
				t->hs[a->hs_idx].prio -= 1.0f / (t->hs_size ? t->hs_size : 1);
		}
		return;
	}

	edict_t *sniper = NULL;
	for (int i = 0; i < nm; i++)
		if (BOTLIB_IsSniperRole(members[i]) && (!sniper || members[i] < sniper))
			sniper = members[i];
	for (int i = 0; i < nm; i++)
	{
		if (members[i] == sniper)
			tac_set_role(members[i], BOTLIB_ROLE_SNIPER, 0, NULL);
		else
			rifles[nr++] = members[i];
	}

	// Riflemen pair up by spawn proximity (closest two first); a leftover
	// rifleman is the flank (or the solo when alone)
	qboolean used[MAX_CLIENTS] = { false };
	int slot = 0, left = nr;
	if (nr == 1)
		tac_set_role(rifles[0], BOTLIB_ROLE_SOLO, 0, NULL);
	while (nr > 1 && left >= 2)
	{
		int ba = -1, bb = -1;
		float bd = 1e30f;
		for (int a = 0; a < nr; a++)
		{
			if (used[a]) continue;
			for (int b = a + 1; b < nr; b++)
			{
				if (used[b]) continue;
				float d = VectorDistance(rifles[a]->s.origin, rifles[b]->s.origin);
				if (d < bd) { bd = d; ba = a; bb = b; }
			}
		}
		if (ba < 0) break;
		used[ba] = used[bb] = true;
		tac_set_role(rifles[ba], BOTLIB_ROLE_PAIR, slot, rifles[bb]);
		tac_set_role(rifles[bb], BOTLIB_ROLE_PAIR, slot, rifles[ba]);
		slot++;
		left -= 2;
	}
	for (int a = 0; a < nr; a++)
		if (nr > 1 && !used[a])
			tac_set_role(rifles[a], BOTLIB_ROLE_FLANK, slot++, NULL);
	tac_assign_hotspots(team, members, nm);
}

// ---------------------------------------------------------------------------
// Per-think update: detects round start (LCA), builds sides and roles,
// refreshes the table when a role holder dies
// ---------------------------------------------------------------------------
qboolean BOTLIB_TAC_On(void)
{
	return bot_roles->value && bot_aim->value && bot_humandata->value && teamplay->value && !ctf->value && numnodes > 0;
}

int BOTLIB_TAC_Round(void)
{
	return tac_round;
}

// Ground a teammate walked over is cleared for a while (ClearTarget skips it)
static void tac_mark_cleared(tac_team_t *t, int team)
{
	if (!t->cleared || level.framenum - t->clr_frame < HZ / 2)
		return;
	t->clr_frame = level.framenum;
	float now = BOTLIB_TAC_SecondsSinceAction();
	for (int p = 0; p < num_players; p++)
	{
		edict_t *m = players[p];
		if (!tac_member(m, team) || !IS_ALIVE(m)) continue;
		for (int i = 0; i < numnodes; i++)
			if (nodes[i].inuse && fabsf(nodes[i].origin[2] - m->s.origin[2]) < 100.f &&
				VectorDistance(nodes[i].origin, m->s.origin) < TAC_CLEAR_RADIUS)
				t->cleared[i] = now;
	}
}

void BOTLIB_TAC_Update(edict_t *self)
{
	if (!BOTLIB_TAC_On())
		return;
	if (tac_update_frame == level.framenum)
		return;
	tac_update_frame = level.framenum;
	tac_ensure_loaded();

	qboolean lca = lights_camera_action > 0;
	if (lca && !tac_prev_lca)
	{
		tac_pending = true;
		tac_pend_frame = level.framenum;
		tac_built = false;
	}
	tac_prev_lca = lca;
	if (!tac_pending)
	{
		tac_probe_step();
		tac_open_step();
	}
	if (bot_debug->value)
	{
		static int eg_round = -1;
		static float eg_t, eg_last;
		if (team_round_going && tac_built)
		{
			int alive = 0;
			for (int i = 0; i < num_players; i++)
				if (players[i] && players[i]->client && players[i]->client->resp.team && IS_ALIVE(players[i])) alive++;
			eg_last = BOTLIB_TAC_SecondsSinceAction();
			if (alive <= 3 && eg_round != tac_round)
			{
				eg_round = tac_round;
				eg_t = eg_last;
				gi.dprintf("BOTLIB_ENDGAME round %d start at %.1fs (%d alive)\n", tac_round, eg_t, alive);
			}
		}
		else if (eg_round == tac_round && !lca)
		{
			gi.dprintf("BOTLIB_ENDGAME round %d duration %.1fs (round end %.1fs)\n", tac_round, eg_last - eg_t, eg_last);
			eg_round = -1;
		}
	}
	if (!team_round_going && !lca)
	{
		tac_pending = false;
		tac_built = false;
		return;
	}
	if (team_round_going && !tac_built && !tac_pending)
	{
		tac_pending = true;
		tac_pend_frame = level.framenum - 1;
	}

	// One frame after the spawn so every teammate stands on its start point
	if (tac_pending && level.framenum > tac_pend_frame)
	{
		tac_pending = false;
		tac_built = true;
		tac_round++;
		tac_probe_fresh = 0;
		for (int team = 1; team <= MAX_TEAMS; team++)
		{
			tac_build_team(team);
			if (!tac_team[team].valid) continue;
			tac_assign_roles(team, true);
			if (bot_debug->value)
				tac_print_table(team);
			for (int i = 0; i < num_players; i++)
				if (tac_member(players[i], team) && players[i]->is_bot && !BOTLIB_IntentOn())
				{
					BOTLIB_SniperRoundStart(players[i]);
					BOTLIB_RifleRoundStart(players[i]);
				}
		}
		if (bot_debug->value && bot_roundspread->value && bot_hotspotledge->value)
			gi.dprintf("BOTLIB_TAC round %d hotspot probes fresh %d\n", tac_round, tac_probe_fresh);
		return;
	}

	if (!tac_built)
		return;
	for (int team = 1; team <= MAX_TEAMS; team++)
	{
		tac_team_t *t = &tac_team[team];
		if (!t->valid || t->round != tac_round) continue;
		tac_mark_cleared(t, team);
		unsigned sig = tac_team_sig(team);
		if (sig == t->alive_sig) continue;
		unsigned died = t->alive_sig & ~sig;
		t->alive_sig = sig;
		// a teammate died: its killer was in sight of the spot
		for (int i = 0; i < num_players && died; i++)
		{
			edict_t *v = players[i];
			if (v && v->inuse && v->client && v->client->resp.team == team && (died & (1u << ((v - g_edicts) & 31))))
				BOTLIB_TAC_Contact(team, v->s.origin);
		}
		tac_assign_roles(team, false);
		if (bot_debug->value)
			tac_print_table(team);
	}
}

// ---------------------------------------------------------------------------
// Sides and front helpers
// ---------------------------------------------------------------------------
static const tac_team_t *tac_get(int team)
{
	if (!tac_built || team < 1 || team > MAX_TEAMS || !tac_team[team].valid || tac_team[team].round != tac_round)
		return NULL;
	return &tac_team[team];
}

qboolean BOTLIB_TAC_Ready(int team)
{
	return BOTLIB_TAC_On() && tac_get(team) != NULL;
}

float BOTLIB_TAC_OwnReach(int team, int node)
{
	const tac_team_t *t = tac_get(team);
	if (!t || node < 0 || node >= numnodes) return TAC_FAR;
	return t->own[node];
}

float BOTLIB_TAC_EnemyReach(int team, int node)
{
	const tac_team_t *t = tac_get(team);
	if (!t || node < 0 || node >= numnodes) return TAC_FAR;
	return t->enemy[node];
}

// ---------------------------------------------------------------------------
// Enemy spawn belief and threat field
// ---------------------------------------------------------------------------
// First contact of the round: the plausible group whose first-reach at the
// contact is closest to the time it happened becomes the believed enemy spawn
static void tac_pick_belief(tac_team_t *t, int team, int node, float now)
{
	if (t->own_g < 0 || t->nplaus < 2)
		return;
	int best = -1;
	float be = 1e30f, bfar = -1;
	for (int k = 0; k < t->nplaus; k++)
	{
		int g = t->plaus[k];
		float e = fabsf(tac_reach[g][node] - now);
		float far_d = VectorDistance(tac_gpos[t->own_g], tac_gpos[g]);
		if (e < be - 0.01f || (e <= be + 0.01f && far_d > bfar)) { be = e; bfar = far_d; best = g; }
	}
	// The farthest group is right most of the time and the demo times are noisy for bots: switch only on a clear misfit
	if (best < 0 || best == t->enemy_g || fabsf(tac_reach[t->enemy_g][node] - now) - be < TAC_BELIEF_MARGIN)
		return;
	if (bot_debug->value)
		gi.dprintf("BOTLIB_TAC round %d team %d: enemy spawn belief group %d -> %d (contact at node %d, %.1fs after ACTION, reach %.1fs vs %.1fs)\n",
			tac_round, team, t->enemy_g, best, node, now, tac_reach[best][node], tac_reach[t->enemy_g][node]);
	t->enemy_g = best;
	t->enemy = tac_reach[best];
	t->kscale = tac_kscale[best];
	VectorCopy(tac_gpos[best], t->enemy_pos);
	for (int h = 0; h < t->nhs; h++)
		t->hs[h].margin = t->enemy[t->hs[h].node] - t->own[t->hs[h].node];
	tac_build_prior(t);
	t->dirty = true;
	t->thr_frame = 0;
}

static void tac_threat_update(tac_team_t *t)
{
	for (int i = 0; i < t->nseeds; i++)
		if (level.framenum - t->seeds[i].frame > (int)(TAC_SEED_LIFE * HZ))
		{
			t->seeds[i--] = t->seeds[--t->nseeds];
			t->dirty = true;
		}
	if (!t->dirty || level.framenum - t->thr_frame < (int)(TAC_THREAT_EVERY * HZ))
		return;
	t->thr_frame = level.framenum;
	t->dirty = false;
	for (int i = 0; i < numnodes; i++) t->threat[i] = TAC_FAR;
	for (int i = 0; i < t->nseeds; i++)
		if (t->seeds[i].t < t->threat[t->seeds[i].node])
			t->threat[t->seeds[i].node] = t->seeds[i].t;
	tac_scale = t->kscale;
	const unsigned long long view = BOTLIB_GapViewSet(0);	// the enemy's times, for the whole team
	tac_dijkstra(t->threat, NULL);
	BOTLIB_GapViewSet(view);
	tac_scale = 1.0f;
	for (int i = 0; i < numnodes; i++)
		if (t->prior[i] < t->threat[i]) t->threat[i] = t->prior[i];
}

float BOTLIB_TAC_Threat(int team, int node)
{
	tac_team_t *t = (tac_team_t *)tac_get(team);
	if (!t || node < 0 || node >= numnodes) return TAC_FAR;
	tac_threat_update(t);
	return t->threat[node];
}

float BOTLIB_TAC_SafeTime(int team, int node)
{
	return BOTLIB_TAC_Threat(team, node) - BOTLIB_TAC_SecondsSinceAction();
}

void BOTLIB_TAC_Contact(int team, const vec3_t pos)
{
	tac_team_t *t = (tac_team_t *)tac_get(team);
	if (!t || lights_camera_action > 0)
		return;
	float now = BOTLIB_TAC_SecondsSinceAction();
	if (level.framenum - t->win_frame >= HZ) { t->win_frame = level.framenum; t->win_count = 0; }
	if (t->contacted && t->win_count >= 4)
		return;
	t->win_count++;
	int node = tac_nearest_node(pos);
	if (node == INVALID)
		return;
	if (!t->contacted && now >= 2.f)		// sightings at ACTION are of countdown walkers, not spawn positions
	{
		t->contacted = true;
		tac_pick_belief(t, team, node, now);
	}
	// A contact near a fresh one refreshes it, else take a free slot or the oldest
	int slot = -1;
	for (int i = 0; i < t->nseeds; i++)
		if (level.framenum - t->seeds[i].frame < HZ && VectorDistance(t->seeds[i].pos, (float *)pos) < 150.f) { slot = i; break; }
	if (slot < 0)
	{
		if (t->nseeds < TAC_MAX_SEEDS) slot = t->nseeds++;
		else
		{
			slot = 0;
			for (int i = 1; i < t->nseeds; i++) if (t->seeds[i].t < t->seeds[slot].t) slot = i;
		}
	}
	t->seeds[slot].node = node;
	t->seeds[slot].t = now;
	t->seeds[slot].frame = level.framenum;
	VectorCopy(pos, t->seeds[slot].pos);
	t->dirty = true;
	if (bot_debug->value)
		gi.dprintf("BOTLIB_TAC round %d team %d: contact at node %d, %.1fs after ACTION (%d seeds)\n", tac_round, team, node, now, t->nseeds);
}

// Nearest reachable node an enemy could be at (SafeTime <= 0), preferring spots
// next to fresh contacts and ones no teammate covers. wide 1 drops the cleared
// memory and distance filters, wide 2 also the threat-time one
int BOTLIB_TAC_ClearTarget(edict_t *self, const int *avoid, int navoid, int wide)
{
	static float tt[MAX_PNODES];
	int team = self->client ? self->client->resp.team : 0;
	tac_team_t *t = (tac_team_t *)tac_get(team);
	int cur = self->bot.current_node;
	if (!t || numnodes > MAX_PNODES || cur == INVALID || cur >= numnodes)
		return INVALID;
	const byte *reach = BOTLIB_NAV_ReachableFrom(cur);
	if (!reach)
		return INVALID;
	tac_threat_update(t);
	BOTLIB_TAC_TravelTimes(cur, tt);
	float now = BOTLIB_TAC_SecondsSinceAction();
	// Few left on both sides: stop poking at the nearest corner, sweep what the team has not covered and
	// what humans cross late; with nothing fresh known, central high-traffic ground first
	int na = 0, ne = 0;
	for (int p = 0; p < num_players; p++)
	{
		edict_t *m = players[p];
		if (!m || !m->client || !m->client->resp.team || !IS_ALIVE(m)) continue;
		if (tac_member(m, team)) na++; else ne++;
	}
	qboolean eg = na <= 2 && ne <= 2;
	vec3_t hyp_pt[IN_PTS];
	int hyp_n = in_hyp_points(self, hyp_pt);
	float newest = -TAC_FAR;
	for (int k = 0; k < t->nseeds; k++) if (t->seeds[k].t > newest) newest = t->seeds[k].t;
	qboolean quiet = eg && now - newest > 10.f;
	float memory = eg ? 40.f : TAC_CLEAR_MEMORY;
	int best = INVALID;
	float bs = 1e30f;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || !reach[i] || i == cur || tt[i] >= TAC_FAR || (wide < 2 && t->threat[i] - now > 0.f)) continue;
		int ty = nodes[i].type;
		if (ty == NODE_LADDER || ty == NODE_WATER || ty == NODE_POI_LOOKAT || tac_is_bad(i)) continue;
		if (wide < 1 && VectorDistance(self->s.origin, nodes[i].origin) < 400.f) continue;
		if (wide < 1 && t->cleared && now - t->cleared[i] < memory) continue;
		qboolean skip = false;
		for (int k = 0; k < navoid && !skip; k++) if (avoid[k] == i) skip = true;
		if (skip) continue;
		// lean toward the enemy's side, toward where survivors hang out late in
		// human rounds, and toward ground nobody on the team has seen for a while
		float s = (eg ? 0.8f : 1.f) * tt[i] + 0.35f * (t->enemy[i] < TAC_FAR ? t->enemy[i] : 30.f);
		s -= (quiet ? 9.f : (eg ? 6.f : 4.f)) * BOTLIB_HUMAN_NodeLateWeight(i) + (eg ? 3.f : 2.f) * BOTLIB_HUMAN_NodeKillWeight(i);
		s -= 7.f * BOTLIB_TAC_PosPref(i, now);
		float stale = t->cleared ? now - t->cleared[i] : TAC_FAR;
		s -= (eg ? 0.25f : 0.15f) * (stale < (eg ? 60.f : 30.f) ? stale : (eg ? 60.f : 30.f));
		for (int p = 0; p < num_players; p++)
		{
			edict_t *m = players[p];
			if (m == self || !tac_member(m, team)) continue;
			if (VectorDistance(m->s.origin, nodes[i].origin) < 400.f || (m->is_bot && m->bot.goal_node == i)) { s += 3.f; break; }
		}
		for (int k = 0; k < t->nseeds; k++)
			if (now - t->seeds[k].t < (eg ? 15.f : 6.f) && VectorDistance(t->seeds[k].pos, nodes[i].origin) < (eg ? 800.f : 600.f)) { s -= eg ? 6.f : 4.f; break; }
		// older cues still say where the enemy was: a lighter pull so the search drifts to where they were last heard
		for (int k = 0; in_adv() && k < t->nseeds; k++)
			if (now - t->seeds[k].t >= (eg ? 15.f : 6.f) && now - t->seeds[k].t < 25.f && VectorDistance(t->seeds[k].pos, nodes[i].origin) < 600.f) { s -= 1.5f; break; }
		if (hyp_n > 0)
			for (int k = hyp_n > 3 ? hyp_n - 3 : 0; k < hyp_n; k++)
				if (VectorDistance(hyp_pt[k], nodes[i].origin) < 450.f) { s -= 5.f; break; }
		if (s < bs) { bs = s; best = i; }
	}
	return best;
}

// Seconds by which this team gets to the node before the enemy (> 0 = ours first)
float BOTLIB_TAC_Margin(int team, int node)
{
	const tac_team_t *t = tac_get(team);
	if (!t || node < 0 || node >= numnodes) return 0;
	if (t->own[node] >= TAC_FAR && t->enemy[node] >= TAC_FAR) return 0;
	return t->enemy[node] - t->own[node];
}

// +1 own side (margin > 1 s), 0 contested, -1 enemy side
int BOTLIB_TAC_Side(int team, int node)
{
	float m = BOTLIB_TAC_Margin(team, node);
	return m > 1.0f ? 1 : (m < -1.0f ? -1 : 0);
}

// Strongest killer cell (world position) for victims at this node; i < 4, count 0 if none
int BOTLIB_TAC_Danger(int node, int i, vec3_t out)
{
	if (!tac_loaded || !tac_danger || node < 0 || node >= numnodes || i < 0 || i >= TAC_NDANGER) return 0;
	VectorCopy(tac_danger[node * TAC_NDANGER + i].pos, out);
	return tac_danger[node * TAC_NDANGER + i].count;
}

int BOTLIB_TAC_Openings(int group, vec3_t *pos, int *count, int max)
{
	int n = 0;
	for (int i = 0; i < tac_no && n < max; i++)
		if (tac_o[i].g == group)
		{
			VectorCopy(tac_o[i].pos, pos[n]);
			count[n++] = tac_o[i].count;
		}
	return n;
}

int BOTLIB_TAC_OwnGroup(int team)
{
	const tac_team_t *t = tac_get(team);
	return t ? t->own_g : -1;
}

// Seconds of walking from a node to every node (out[] sized numnodes; TAC_FAR if no path)
void BOTLIB_TAC_TravelTimes(int from, float *out)
{
	for (int i = 0; i < numnodes; i++) out[i] = TAC_FAR;
	if (from >= 0 && from < numnodes)
	{
		out[from] = 0;
		tac_dijkstra(out, NULL);
	}
}

float BOTLIB_TAC_SecondsSinceAction(void)
{
	if (lights_camera_action > 0)
		return -(float)lights_camera_action / (float)HZ;
	return (float)BOTLIB_RoundFrames() / (float)HZ;
}

// ---------------------------------------------------------------------------
// Perch reservations (one sniper per perch)
// ---------------------------------------------------------------------------
static qboolean tac_reserved_by_other(int node, edict_t *self)
{
	int me = (int)(self - g_edicts);
	for (int i = 0; i < TAC_MAX_RES; i++)
	{
		if (tac_res[i].node != node + 1 || tac_res[i].owner == me) continue;
		edict_t *o = &g_edicts[tac_res[i].owner];
		if (tac_res[i].round == tac_round && o->inuse && o->client && IS_ALIVE(o) && o->health > 0)
			return true;
	}
	return false;
}

void BOTLIB_TAC_ReleasePerch(edict_t *self)
{
	int me = (int)(self - g_edicts);
	for (int i = 0; i < TAC_MAX_RES; i++)
		if (tac_res[i].owner == me)
			tac_res[i].node = 0;
}

void BOTLIB_TAC_ReservePerch(edict_t *self, int node)
{
	BOTLIB_TAC_ReleasePerch(self);
	int slot = -1;
	for (int i = 0; i < TAC_MAX_RES; i++)
		if (tac_res[i].node == 0) { slot = i; break; }
	if (slot < 0) slot = 0;
	tac_res[slot].node = node + 1;
	tac_res[slot].owner = (int)(self - g_edicts);
	tac_res[slot].team = self->client ? self->client->resp.team : 0;
	tac_res[slot].round = tac_round;
}

// ---------------------------------------------------------------------------
// Perch picker
// ---------------------------------------------------------------------------
static qboolean tac_visible(const vec3_t from, const vec3_t to)
{
	trace_t tr = gi.trace((float *)from, NULL, NULL, (float *)to, NULL, MASK_SOLID);
	return tr.fraction >= 1.0f;
}

typedef struct { float cov, close, height, cover, hide; } tac_pm_t;

// Share of the 8 horizontal directions with a wall within 96u at chest height (cached per node)
static float tac_cover(int node)
{
	static float *cache = NULL;
	static int cache_n = 0;
	static char cache_map[MAX_QPATH];
	if (cache_n != numnodes || strcmp(cache_map, level.mapname))
	{
		Q_strlcpy(cache_map, level.mapname, sizeof(cache_map));
		free(cache);
		cache = malloc(sizeof(float) * (size_t)numnodes);
		for (int i = 0; i < numnodes; i++) cache[i] = -1.f;
		cache_n = numnodes;
	}
	if (cache[node] >= 0.f) return cache[node];
	vec3_t eye, end;
	VectorCopy(nodes[node].origin, eye);
	eye[2] += 24.f;
	int blocked = 0;
	for (int k = 0; k < 8; k++)
	{
		float a = k * (float)(M_PI / 4);
		end[0] = eye[0] + 96.f * cosf(a);
		end[1] = eye[1] + 96.f * sinf(a);
		end[2] = eye[2];
		if (!tac_visible(eye, end)) blocked++;
	}
	return cache[node] = blocked / 8.f;
}

// Where humans are at this point of the round (early occupancy fading into late; the middle is derived), lifted
// by height over the map's usual human level and docked for kill zones and ground humans keep off
float BOTLIB_TAC_PosPref(int node, float now)
{
	static float zmed;
	static int zn;
	static char zmap[MAX_QPATH];
	if (node < 0 || node >= numnodes) return 0.f;
	if (zn != numnodes || strcmp(zmap, level.mapname))
	{
		static float zs[MAX_PNODES];
		int n = 0;
		for (int i = 0; i < numnodes && n < MAX_PNODES; i++)
			if (nodes[i].inuse && BOTLIB_HUMAN_NodeEarlyWeight(i) + BOTLIB_HUMAN_NodeLateWeight(i) > 0.1f) zs[n++] = nodes[i].origin[2];
		qsort(zs, n, sizeof(float), tac_floatcmp);
		zmed = n ? zs[n / 2] : 0.f;
		zn = numnodes;
		Q_strlcpy(zmap, level.mapname, sizeof(zmap));
	}
	float e = BOTLIB_HUMAN_NodeEarlyWeight(node), l = BOTLIB_HUMAN_NodeLateWeight(node);
	float a = fmaxf(0.f, fminf((now - 6.f) / 18.f, 1.f));
	float w = (1.f - a) * e + a * l;
	float up = fmaxf(-1.f, fminf((nodes[node].origin[2] - zmed) / 192.f, 1.f));
	float p = 1.2f * w + (w > 0.08f ? 0.5f + 0.9f * a : 0.15f) * up;
	if (node_hum_danger_public) p -= 1.5f * node_hum_danger_public[node];
	if (e + l < 0.03f) p -= 0.4f;
	return p;
}

// A vantage 250-900u from the enemy that humans use at this point of the round (high, covered, not a kill zone),
// preferably with a line to them, so hunting ends in a shooting position and not in the street next to them
// maxd: farthest from the enemy; maxtt: walking seconds; low_team > 0 (bot_uprange): only nodes below that team's up storey
static int tac_vantage(edict_t *self, const vec3_t enemy_pos, float maxd, float maxtt, int low_team)
{
	static float tt[MAX_PNODES];
	int cur = self->bot.current_node;
	const tac_team_t *lt = low_team > 0 ? tac_get(low_team) : NULL;
	if (numnodes > MAX_PNODES || cur == INVALID || cur >= numnodes || (low_team > 0 && !lt))
		return INVALID;
	const byte *reach = BOTLIB_NAV_ReachableFrom(cur);
	if (!reach)
		return INVALID;
	BOTLIB_TAC_TravelTimes(cur, tt);
	float now = BOTLIB_TAC_SecondsSinceAction();
	int top[8];
	float ts[8];
	int nt = 0;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || !reach[i] || i == cur || tt[i] >= maxtt || nodes[i].num_links < 2) continue;
		int ty = nodes[i].type;
		if (ty == NODE_LADDER || ty == NODE_WATER || ty == NODE_POI_LOOKAT || tac_is_bad(i)) continue;
		if (lt && nodes[i].origin[2] > lt->centroid[2] + TAC_UP_STOREY) continue;
		float d = VectorDistance(nodes[i].origin, (float *)enemy_pos);
		if (d < 250.f || d > maxd) continue;
		float sc = 2.f * BOTLIB_TAC_PosPref(i, now) - 0.05f * tt[i] + 0.4f * random();
		int k;
		if (nt < 8) k = nt++;
		else if (sc > ts[7]) k = 7;
		else continue;
		while (k > 0 && ts[k - 1] < sc) { ts[k] = ts[k - 1]; top[k] = top[k - 1]; k--; }
		ts[k] = sc; top[k] = i;
	}
	int best = INVALID;
	float bs = -1e30f;
	vec3_t eye, tgt;
	VectorCopy(enemy_pos, tgt);
	tgt[2] += 24.f;
	for (int k = 0; k < nt; k++)
	{
		VectorCopy(nodes[top[k]].origin, eye);
		eye[2] += 24.f;
		float sc = ts[k] + 1.5f * tac_visible(eye, tgt) + 1.f * tac_cover(top[k]);
		if (sc > bs) { bs = sc; best = top[k]; }
	}
	return best;
}

int BOTLIB_TAC_HuntNode(edict_t *self, int enemy_node, const vec3_t enemy_pos)
{
	if (enemy_node == INVALID)
		return INVALID;
	return tac_vantage(self, enemy_pos, 900.f, 30.f, 0);
}

// bot_uprange: a storey above the team's spawn, as a hotspot's up flag
qboolean BOTLIB_TAC_IsUp(int team, const vec3_t pos)
{
	const tac_team_t *t = tac_get(team);
	return t && pos[2] > t->centroid[2] + TAC_UP_STOREY;
}

// bot_uprange: a rifleman up high who can't trade at range drops to ground within maxd of the enemy, a short walk away
int BOTLIB_TAC_UpRangeNode(edict_t *self, const vec3_t enemy_pos, float maxd)
{
	return tac_vantage(self, enemy_pos, maxd, 8.f, self->client ? self->client->resp.team : 0);
}

// What a perch sees of the enemy approach: long-range coverage, how much of it is within 700u (the enemy sees
// us as soon as we see them), height over what it sees, wall cover, and whether a linked node within ~1 s hides us
static void tac_perch_metrics(const tac_team_t *t, int node, tac_pm_t *pm)
{
	vec3_t eye, pt, seenpt[6];
	VectorCopy(nodes[node].origin, eye);
	eye[2] += 24.f;
	int seen = 0, tested = 0, close = 0, nseen = 0;
	float dz = 0;
	pm->cov = 0.5f;
	pm->close = 0.f;
	pm->height = 0.f;
	pm->hide = 1.f;
	pm->cover = tac_cover(node);
	if (t->napproach)
	{
		int start = (node * 7) % t->napproach;
		for (int k = 0; k < t->napproach && tested < 16; k++)
		{
			int a = t->approach[(start + k) % t->napproach];
			float d = VectorDistance(eye, nodes[a].origin);
			if (d < 250.f || d > 2000.f) continue;
			VectorCopy(nodes[a].origin, pt);
			pt[2] += 46.f;
			tested++;
			if (!tac_visible(eye, pt)) continue;
			seen++;
			if (d < 700.f) close++;
			dz += eye[2] - nodes[a].origin[2];
			if (nseen < 6)
			{
				VectorCopy(pt, seenpt[nseen]);	// a macro: no ++ in it
				nseen++;
			}
		}
		pm->cov = tested ? (float)seen / tested : 0.f;
		pm->close = tested ? (float)close / tested : 0.f;
		pm->height = seen ? fmaxf(-1.f, fminf(dz / seen / 128.f, 1.f)) : 0.f;
	}
	if (nseen)
	{
		pm->hide = 0.f;
		for (int l = 0; l < nodes[node].num_links && !pm->hide; l++)
		{
			int n = nodes[node].links[l].targetNode;
			if (n < 0 || n >= numnodes || !nodes[n].inuse) continue;
			float d = VectorDistance(nodes[n].origin, nodes[node].origin);
			if (d < 30.f || d > 320.f) continue;
			vec3_t e2;
			VectorCopy(nodes[n].origin, e2);
			e2[2] += 24.f;
			qboolean sees = false;
			for (int k = 0; k < nseen && !sees; k++)
				sees = tac_visible(e2, seenpt[k]);
			if (!sees) pm->hide = 1.f;
		}
	}
}

#define TAC_PERCH_MAXPROG 0.26f

typedef struct { int node; float score; float margin; } tac_cand_t;

// mode: BOTLIB_PERCH_OPEN / RELOCATE / RETREAT. avoid[] lists nodes not to pick. Returns INVALID if none.
int BOTLIB_TAC_PickPerch(edict_t *self, int mode, const int *avoid, int navoid, float *out_margin)
{
	static float tt[MAX_PNODES];
	int team = self->client ? self->client->resp.team : 0;
	const tac_team_t *t = tac_get(team);
	int cur = self->bot.current_node;
	if (!t || numnodes > MAX_PNODES || cur == INVALID || cur >= numnodes)
		return INVALID;
	const byte *reach = BOTLIB_NAV_ReachableFrom(cur);
	if (!reach)
		return INVALID;

	BOTLIB_TAC_TravelTimes(cur, tt);
	float now = BOTLIB_TAC_SecondsSinceAction();
	float cur_margin = BOTLIB_TAC_Margin(team, cur);
	float maxrange = (mode == BOTLIB_PERCH_RELOCATE) ? 900.f : (mode == BOTLIB_PERCH_RETREAT ? 720.f : 1e9f);
	float min_margin = fmaxf(1.5f, 0.3f * t->axis_s);
	float band_mid = 0.65f * t->axis_s, band_w = 0.4f * t->axis_s;
	vec3_t ax;
	VectorSubtract(t->enemy_pos, t->centroid, ax);
	ax[2] = 0;
	float ax2 = DotProduct(ax, ax);

	tac_cand_t top[TAC_PERCH_TOP];
	int ntop = 0;
	// First only perches within TAC_PERCH_CAP seconds (retreats are exempt), then any
	for (int cap = (mode != BOTLIB_PERCH_RETREAT); cap >= 0 && ntop == 0; cap--)
	for (int pass = 0; pass < 2 && ntop == 0; pass++)
	{
		// Pass 0: nodes the data says snipers use. Pass 1: any node (thinned), also the whole story without a .tac
		int thin = 0;
		for (int i = 0; i < numnodes; i++)
		{
			if (!nodes[i].inuse || i == cur || !reach[i] || tt[i] >= TAC_FAR || (cap && tt[i] > TAC_PERCH_CAP)) continue;
			int ty = nodes[i].type;
			if (ty == NODE_LADDER || ty == NODE_WATER || ty == NODE_POI_LOOKAT || ty == NODE_POI) continue;	// POI nodes carry their own long hold
			float val = 0;
			if (tac_loaded && tac_still && tac_kfrom)
				val = 3.f * tac_kfrom[i] + 2.f * tac_still[i];
			if (pass == 0 && val <= 0.04f) continue;
			if (pass == 1 && (thin++ % 5)) continue;
			float d = VectorDistance(self->s.origin, nodes[i].origin);
			if (d > maxrange) continue;
			if (mode == BOTLIB_PERCH_RELOCATE && d < 220.f) continue;
			qboolean bad = false;
			for (int k = 0; k < navoid; k++) if (avoid[k] == i) bad = true;
			if (bad || tac_reserved_by_other(i, self)) continue;

			float m = BOTLIB_TAC_Margin(team, i);
			if (m < (mode == BOTLIB_PERCH_RETREAT ? 1.5f : min_margin)) continue;
			if (mode == BOTLIB_PERCH_OPEN && now + tt[i] + 1.5f > t->enemy[i]) continue;	// the enemy would be there first
			if (mode == BOTLIB_PERCH_RETREAT && m < cur_margin + 1.0f) continue;
			if (t->own[i] < 1.5f && mode != BOTLIB_PERCH_RETREAT) continue;					// that is the spawn, not a perch
			// Straight-line progress toward the enemy spawn: walking margins mislead on vertical maps
			float prog = ax2 > 1.f ? ((nodes[i].origin[0] - t->centroid[0]) * ax[0] + (nodes[i].origin[1] - t->centroid[1]) * ax[1]) / ax2 : 0.f;
			if (mode != BOTLIB_PERCH_RETREAT && prog > TAC_PERCH_MAXPROG) continue;

			// Humans sit well behind the riflemen (progress ~0.15 of the spawn-to-spawn axis, margin ~0.7 of it)
			float band = 1.f - fminf(fabsf(m - band_mid) / band_w, 1.f);
			float s = val + 1.5f * band - 0.04f * tt[i] + 0.15f * random() - 6.f * fmaxf(0.f, prog - 0.12f);
			int k;
			if (ntop < TAC_PERCH_TOP) k = ntop++;
			else if (s > top[TAC_PERCH_TOP - 1].score) k = TAC_PERCH_TOP - 1;
			else continue;
			while (k > 0 && top[k - 1].score < s) { top[k] = top[k - 1]; k--; }
			top[k].node = i; top[k].score = s; top[k].margin = m;
		}
	}
	if (!ntop)
		return INVALID;

	int best = INVALID;
	float bs = -1e30f;
	tac_pm_t bpm = { 0 };
	for (int i = 0; i < ntop; i++)
	{
		tac_pm_t pm;
		tac_perch_metrics(t, top[i].node, &pm);
		float s = top[i].score + 1.0f * pm.cov + 2.5f * fminf(pm.cover * 2.f, 1.f) - (pm.cover < 0.1f ? 1.5f : 0.f) + 0.8f * pm.height - 1.5f * pm.close - 1.5f * (pm.cov > 0.f ? 1.f - pm.hide : 0.f) - (pm.cov < 0.1f ? 2.5f : 0.f) - (node_hum_danger_public ? 2.5f * node_hum_danger_public[top[i].node] : 0.f);
		if (s > bs) { bs = s; best = top[i].node; bpm = pm; if (out_margin) *out_margin = top[i].margin; }
	}
	if (bot_debug->value && best != INVALID)
		gi.dprintf("BOTLIB_TAC perch node %d (%.0f %.0f %.0f) score %.2f cov %.2f close %.2f height %+.2f cover %.2f hide %.0f\n", best,
			nodes[best].origin[0], nodes[best].origin[1], nodes[best].origin[2], bs, bpm.cov, bpm.close, bpm.height, bpm.cover, bpm.hide);
	return best;
}

// Up to three world points a sniper on this node should sweep: where human
// snipers killed from here, then the early enemy approach, all with a clear view
int BOTLIB_TAC_SniperWatch(edict_t *self, int node, vec3_t out[3])
{
	int team = self->client ? self->client->resp.team : 0;
	const tac_team_t *t = tac_get(team);
	if (node < 0 || node >= numnodes)
		return 0;
	vec3_t eye;
	VectorCopy(nodes[node].origin, eye);
	eye[2] += 24.f;
	int n = 0;
	if (tac_loaded && tac_kvict)
		for (int i = 0; i < TAC_NWATCH && n < 3; i++)
		{
			const tac_dpair_t *p = &tac_kvict[node * TAC_NWATCH + i];
			if (p->count <= 0) continue;
			vec3_t pt;
			VectorCopy(p->pos, pt);
			if (VectorDistance(eye, pt) < 200.f) continue;
			// the cell centre can sit inside geometry: aim at standing head height above the floor under it
			pt[2] = p->pos[2] + 8.f;
			if (!tac_visible(eye, pt)) continue;
			VectorCopy(pt, out[n]);
			n++;
		}
	if (t && t->napproach)
	{
		int start = (node * 13 + level.framenum) % t->napproach;
		for (int k = 0; k < t->napproach && n < 3; k++)
		{
			int a = t->approach[(start + k) % t->napproach];
			float d = VectorDistance(eye, nodes[a].origin);
			if (d < 300.f || d > 2000.f) continue;
			vec3_t pt;
			VectorCopy(nodes[a].origin, pt);
			pt[2] += 46.f;
			if (!tac_visible(eye, pt)) continue;
			VectorCopy(pt, out[n]);
			n++;
		}
	}
	return n;
}

// ---------------------------------------------------------------------------
// Rifle hotspot queries
// ---------------------------------------------------------------------------
int BOTLIB_TAC_HotspotNode(int team, int idx)
{
	const tac_team_t *t = tac_get(team);
	if (!t || idx < 0 || idx >= t->nhs) return INVALID;
	return t->hs[idx].node;
}

// Next hotspot toward the enemy side along the corridor: margin falls, the
// direction agrees with the way to the enemy spawn, and it is a short walk
int BOTLIB_TAC_NextHotspot(edict_t *self, int cur_idx, unsigned visited)
{
	static float tt[MAX_PNODES];
	const tac_team_t *t = tac_get(self->client ? self->client->resp.team : 0);
	if (!t || cur_idx < 0 || cur_idx >= t->nhs || numnodes > MAX_PNODES)
		return -1;
	const tac_hs_t *c = &t->hs[cur_idx];
	BOTLIB_TAC_TravelTimes(c->node, tt);
	vec3_t edir;
	VectorSubtract(t->enemy_pos, nodes[c->node].origin, edir);
	edir[2] = 0;
	if (VectorNormalize(edir) < 100.f)
		return -1;
	int best = -1;
	float bs = -1e30f;
	qboolean up_full = false;
	if (bot_uprole->value > 0.f && !c->up)
	{
		int nrifle = 0, nup = 0;	// teammates on the hotspot lifecycle, and those holding up
		for (int i = 0; i < num_players; i++)
		{
			const edict_t *e = players[i];
			if (!e->inuse || !e->is_bot || !IS_ALIVE(e) || e->client->resp.team != self->client->resp.team) continue;
			int hi = e->bot.aim.hs_idx;
			if (hi < 0 || hi >= t->nhs) continue;
			nrifle++;
			nup += t->hs[hi].up;
		}
		up_full = nup + 1 > tac_up_cap(nrifle);
	}
	for (int h = 0; h < t->nhs; h++)
	{
		if (h == cur_idx || (visited & (1u << h))) continue;
		const tac_hs_t *n = &t->hs[h];
		if (up_full && n->up) continue;
		float d = VectorDistance(nodes[n->node].origin, nodes[c->node].origin);
		if (c->margin - n->margin < 0.3f || d < 200.f || d > 1200.f || tt[n->node] > 8.f) continue;
		vec3_t dir;
		VectorSubtract(nodes[n->node].origin, nodes[c->node].origin, dir);
		dir[2] = 0;
		VectorNormalize(dir);
		float dot = DotProduct(dir, edir);
		if (dot < 0.2f) continue;
		float s = 0.6f * n->prio + 0.3f * dot + 0.5f * BOTLIB_TAC_PosPref(n->node, BOTLIB_TAC_SecondsSinceAction()) - 0.06f * tt[n->node] + 0.1f * random();
		if (s > bs) { bs = s; best = h; }
	}
	return best;
}

// A path to this node failed or wades: never offer it again on this map
void BOTLIB_TAC_HotspotBad(edict_t *self, int node)
{
	tac_team_t *t = (tac_team_t *)tac_get(self->client ? self->client->resp.team : 0);
	if (node < 0 || tac_is_bad(node)) return;
	if (tac_nbad < TAC_MAX_BAD) tac_bad[tac_nbad++] = node;
	if (t)
		for (int h = 0; h < t->nhs; h++)
			if (t->hs[h].node == node) t->hs[h].prio = t->hs[h].base = 0;
}

void BOTLIB_TAC_HotspotMoved(edict_t *self, int from_idx, int to_idx)
{
	tac_team_t *t = (tac_team_t *)tac_get(self->client ? self->client->resp.team : 0);
	if (!t) return;
	float per = 1.0f / (t->hs_size ? t->hs_size : 1);
	if (from_idx >= 0 && from_idx < t->nhs) t->hs[from_idx].prio = fminf(t->hs[from_idx].prio + per, t->hs[from_idx].base);
	if (to_idx >= 0 && to_idx < t->nhs) t->hs[to_idx].prio -= per;
}

int BOTLIB_TAC_HotspotStand(edict_t *self, int idx, qboolean offset)
{
	const tac_team_t *t = tac_get(self->client ? self->client->resp.team : 0);
	if (!t || idx < 0 || idx >= t->nhs) return INVALID;
	int node = t->hs[idx].node;
	if (!offset)
		return node;
	int on = tac_offset_node(t, node, self->bot.current_node != INVALID ? BOTLIB_NAV_ReachableFrom(self->bot.current_node) : NULL);
	return on != INVALID ? on : node;
}

// The path on the node list wades or swims (links through pools, lava, slime)
qboolean BOTLIB_PathWet(edict_t *self)
{
	bot_t *b = &self->bot;
	if (b->current_node != INVALID && b->current_node < numnodes && nodes[b->current_node].type != NODE_WATER && !BOTLIB_NAV_InDryCore(b->current_node))
		return false;	// a pocket only a swim leaves: the swim is the way out
	for (int i = b->node_list_current; i + 1 < b->node_list_count && i < MAX_NODELIST - 1; i++)
	{
		int a = b->node_list[i], c = b->node_list[i + 1];
		if (a < 0 || c < 0 || a >= numnodes || c >= numnodes) break;
		if (nodes[a].type == NODE_WATER || nodes[c].type == NODE_WATER) return true;
		for (int f = 0; f < 3; f++)
		{
			vec3_t p;
			VectorSubtract(nodes[c].origin, nodes[a].origin, p);
			VectorMA(nodes[a].origin, 0.5f * f, p, p);
			if (tac_wet(p)) return true;
		}
	}
	return false;
}

// ---------------------------------------------------------------------------
// D6: gaze. Where humans died is where the killer stood: while navigating or
// holding, look at the strongest danger-pair killer cell of the current or next
// cell that is visible from the eye, rotating every 1.5-3 s.
// ---------------------------------------------------------------------------
qboolean BOTLIB_TAC_Gaze(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (!BOTLIB_TAC_On() || !tac_loaded || !tac_danger || !self->is_bot || !IS_ALIVE(self))
		return false;
	if (a->engaged || self->bot.see_enemies || self->bot.touching_ladder || self->waterlevel > 1 || self->bot.node_poi_holding ||
		a->sn_state == BOTLIB_SN_HOLD)
		return false;
	int cur = self->bot.current_node, next = self->bot.next_node;
	if (cur == INVALID || cur >= numnodes)
		return false;
	if (nodes[cur].type == NODE_LADDER || (next != INVALID && next < numnodes && nodes[next].type == NODE_LADDER))
		return false;

	vec3_t eye;
	VectorCopy(self->s.origin, eye);
	eye[2] += self->viewheight;
	// A tracked enemy: pre-aim at where the predicted path comes into view rather than at generic danger cells
	vec3_t ilook;
	if (BOTLIB_TAC_IntelLook(self, ilook))
	{
		VectorSubtract(ilook, eye, self->bot.bi.look_at);
		return true;
	}
	// Safe to run: nothing could be within ~400 u of the path for 1.5 s, so just look where we go
	int team = self->client ? self->client->resp.team : 0;
	qboolean ready = BOTLIB_TAC_Ready(team);
	if (ready && self->bot.node_list_count > self->bot.node_list_current && self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1] > 100.f * 100.f)
	{
		float minsafe = BOTLIB_TAC_SafeTime(team, cur), dist = 0;
		vec3_t prev;
		VectorCopy(self->s.origin, prev);
		for (int i = self->bot.node_list_current; i < self->bot.node_list_count && i < MAX_NODELIST && dist < 400.f; i++)
		{
			int n = self->bot.node_list[i];
			if (n < 0 || n >= numnodes) break;
			dist += VectorDistance(prev, nodes[n].origin);
			VectorCopy(nodes[n].origin, prev);
			float st = BOTLIB_TAC_SafeTime(team, n);
			if (st < minsafe) minsafe = st;
		}
		if (minsafe > 1.5f)
		{
			a->gaze_index = -1;
			a->gaze_next = level.framenum + HZ / 2;
			return false;
		}
	}
	if (a->gaze_index >= 0 && level.framenum % 10 == 0 && !tac_visible(eye, a->gaze_pos))
		a->gaze_next = 0;		// walked out of its view
	if (level.framenum >= a->gaze_next)
	{
		vec3_t cand[12];
		int ncand = 0;
		for (int k = 0; k < 6; k++)
		{
			int n = k == 0 ? cur : (k == 1 ? next : (self->bot.node_list_current + k < self->bot.node_list_count ? self->bot.node_list[self->bot.node_list_current + k] : INVALID));
			if (n == INVALID || n < 0 || n >= numnodes || (k && n == cur)) continue;
			for (int i = 0; i < TAC_NDANGER && ncand < 12; i++)
			{
				const tac_dpair_t *p = &tac_danger[n * TAC_NDANGER + i];
				if (p->count <= 0) continue;
				vec3_t pt;
				VectorCopy(p->pos, pt);
				pt[2] -= 6.f;
				if (VectorDistance(eye, pt) < 150.f) continue;
				if (ready)
				{
					int cn = tac_nearest_node(p->pos);
					if (cn == INVALID || BOTLIB_TAC_SafeTime(team, cn) > 1.f) continue;	// no enemy could be there yet
				}
				if (!tac_visible(eye, pt)) continue;
				VectorCopy(pt, cand[ncand]);	// a macro: no ++ in it
				ncand++;
			}
		}
		if (ncand)
		{
			// strongest cell first, then another one, then the strongest again
			a->gaze_index = (a->gaze_index != 0 || ncand < 2) ? 0 : 1 + rand() % (ncand - 1);
			VectorCopy(cand[a->gaze_index], a->gaze_pos);
			a->gaze_next = level.framenum + (int)((1.5f + 1.5f * random()) * HZ);
		}
		else
		{
			a->gaze_index = -1;
			a->gaze_next = level.framenum + (int)(0.7f * HZ);
		}
	}
	if (a->gaze_index < 0)
		return false;
	VectorSubtract(a->gaze_pos, eye, self->bot.bi.look_at);
	return true;
}

// ---------------------------------------------------------------------------
// Phase 9 V: visual awareness and team intel (doc/bots-plan.md, Phase 9).
//
// Every bot samples its own line of sight to each enemy at 5 Hz (BOTLIB_TAC_Sight, from
// BOTLIB_FindEnemy) inside its view cone (~110 deg; a scoped sniper: a narrow cone, any range),
// whether or not it shoots. The spotter knows what it sees; the team only gets a callout: one
// fuzzed snapshot sent after a human delay, not always, never tracked afterwards. A receiver
// reasons from experience: it random-walks the human transition edges (.hum E records) from the
// call along the called heading, samples ONE hypothesis for where the enemy is now and going,
// and decides whether to take a vantage over it, intercept it, or keep its role. The hypothesis
// also steers the gaze (look at the entry point of the predicted path) and, via
// BOTLIB_TAC_IntelOrder, botlib_hunt.c moves the bot. Calls age out after IN_CALL_LIFE seconds.
// ---------------------------------------------------------------------------
#define IN_MAXE			64			// edict numbers tracked (players)
#define IN_RING			8			// callouts kept per team
#define IN_PEND			8			// callouts waiting for their send delay
#define IN_SPEED		270.f		// u/s an enemy is assumed to run
#define IN_COOLDOWN		5.0f		// seconds between callouts about one enemy
#define IN_CALL_LIFE	8.0f		// a callout older than this is not acted on
#define IN_CONE			55.f		// half view cone, degrees

typedef struct
{
	int enemy, spotter, serial, sight_frame, send_frame, acted;
	vec3_t pos;
	float yaw;
	qboolean heading, sniper;
} in_call_t;

typedef struct
{
	int vis, frame, sample, ok_frame;	// last LOS sample, last in-cone sample, last 5 Hz tick, next callout roll
	vec3_t pos, vel;
	qboolean lost;
} in_see_t;

typedef struct
{
	qboolean valid;
	qboolean own;				// from the bot's own sighting rather than a callout
	int enemy, born, expire, serial;
	int n, now_i;
	vec3_t pt[IN_PTS];
	float cd[IN_PTS];			// distance along the path at each node
	int node[IN_PTS];
	qboolean has_look;
	vec3_t look;
	int look_frame;
	float age0;
} in_hyp_t;

typedef struct { int kind, node, enemy, frame, serial, mode; vec3_t look; } in_order_t;

typedef struct
{
	in_see_t see[IN_MAXE];
	in_hyp_t hyp;
	in_order_t order;
	int rx_serial;
	int nk_since, nk_found, call_frame, heard_cons, heard_try, heard_seen, heard_burst, setup_frame;	// no-knowledge start, last callout acted on, last heard event/consideration, last order carried out
} in_obs_t;

static struct
{
	int sightings, quiet, contacts, preaimed, entry_hits, planned, sent, skipped, considered, acted, ignored, hyps, own_hyps, intercepts, vantages, noact;
	int adv, blind, adv_setup, heard_acts, flanks, ambushes, holds;
} in_stat;

#define IN_MODE_VANTAGE	0
#define IN_MODE_AMBUSH	1
#define IN_MODE_FLANK	2
#define IN_MODE_HOLD	3
static const char *const in_mode_name[] = { "vantage", "ambush", "flank", "hold" };

static in_obs_t in_obs[IN_MAXE];
static in_call_t in_ring[MAX_TEAMS + 1][IN_RING], in_pend[MAX_TEAMS + 1][IN_PEND];
static int in_serial[MAX_TEAMS + 1], in_npend[MAX_TEAMS + 1], in_lastcall[MAX_TEAMS + 1][IN_MAXE], in_flushed[MAX_TEAMS + 1];
static int in_round = -1, in_last_frame = 0, in_next_print = 0;
static cvar_t *in_cvar, *in_adv_cvar;

static qboolean in_on(void)
{
	if (!in_cvar)
		in_cvar = gi.cvar("bot_intel", "1", 0);
	return in_cvar->value != 0;
}

static qboolean in_adv(void)
{
	if (!in_adv_cvar)
		in_adv_cvar = gi.cvar("bot_advantage", "1", 0);
	return in_adv_cvar->value != 0;
}

static qboolean in_live(void)
{
	return bot_aim->value && teamplay->value && team_round_going && lights_camera_action <= 0;
}

static void in_check_round(void)
{
	if (in_round == tac_round && level.framenum >= in_last_frame)
	{
		in_last_frame = level.framenum;
		return;
	}
	in_round = tac_round;
	in_last_frame = level.framenum;
	memset(in_obs, 0, sizeof(in_obs));
	memset(in_ring, 0, sizeof(in_ring));
	memset(in_pend, 0, sizeof(in_pend));
	memset(in_serial, 0, sizeof(in_serial));
	memset(in_npend, 0, sizeof(in_npend));
	memset(in_lastcall, 0, sizeof(in_lastcall));
}

static const char *in_name(const edict_t *e)
{
	return e && e->client ? e->client->pers.netname : "?";
}

static const char *in_heading(float yaw)
{
	static const char *n[8] = { "E", "NE", "N", "NW", "W", "SW", "S", "SE" };
	return n[((int)floorf(anglemod(yaw) / 45.f + 0.5f)) & 7];
}

static float in_angle(const vec3_t fwd, const vec3_t dir)
{
	float d = DotProduct(fwd, dir);
	if (d > 1.f) d = 1.f;
	if (d < -1.f) d = -1.f;
	return acosf(d) * (180.f / (float)M_PI);
}

static qboolean in_scoped(edict_t *e)
{
	return e->client && e->client->weapon == FindItemByNum(SNIPER_NUM) && e->client->resp.sniper_mode != SNIPER_1X;
}

static void in_stats_print(void)
{
	if (level.framenum < in_next_print)
		return;
	in_next_print = level.framenum + 30 * HZ;
	if (!bot_debug->value)
		return;
	gi.dprintf("BOTLIB_INTEL STATS 30s: sightings %d non-engaged %d contacts %d pre-aimed %d on-predicted-entry %d | callouts planned %d sent %d skipped %d | "
		"considered %d acted %d (intercepts %d vantage %d) ignored %d no-move %d | hypotheses %d (own %d) | "
		"first-contact advantage %d (set-up %d) blind %d | heard-driven %d (ambush %d flank %d hold %d)\n",
		in_stat.sightings, in_stat.quiet, in_stat.contacts, in_stat.preaimed, in_stat.entry_hits, in_stat.planned, in_stat.sent, in_stat.skipped,
		in_stat.considered, in_stat.acted, in_stat.intercepts, in_stat.vantages, in_stat.ignored, in_stat.noact, in_stat.hyps, in_stat.own_hyps,
		in_stat.adv, in_stat.adv_setup, in_stat.blind, in_stat.heard_acts, in_stat.ambushes, in_stat.flanks, in_stat.holds);
	memset(&in_stat, 0, sizeof(in_stat));
}

// Path of nodes the enemy is likely to take: human flow from pos along yaw, covering IN_SPEED * (age + extra) units
static void in_build_hyp(in_hyp_t *h, const vec3_t pos, float yaw, qboolean heading, float age, float extra)
{
	int ns[IN_PTS];
	float ds[IN_PTS];
	h->n = 0;
	h->has_look = false;
	h->look_frame = 0;
	int n0 = tac_nearest_node(pos);
	if (n0 == INVALID)
		return;
	float dist = IN_SPEED * (age + extra);
	vec3_t hv = { cosf(yaw * (float)M_PI / 180.f), sinf(yaw * (float)M_PI / 180.f), 0 };
	h->node[0] = n0;
	VectorCopy(nodes[n0].origin, h->pt[0]);
	h->cd[0] = 0;
	h->n = 1;
	int cnt = BOTLIB_HUMAN_FlowWalk(nodes[n0].origin, heading ? hv : NULL, dist, ns, ds, IN_PTS - 1);
	for (int i = 0; i < cnt && h->n < IN_PTS; i++)
	{
		if (ns[i] == h->node[h->n - 1]) continue;
		h->node[h->n] = ns[i];
		VectorCopy(nodes[ns[i]].origin, h->pt[h->n]);
		h->cd[h->n] = ds[i];
		h->n++;
	}
	if (h->n <= 1 && heading)
	{
		vec3_t tgt;
		VectorMA(nodes[n0].origin, dist, hv, tgt);
		int n1 = tac_nearest_node(tgt);
		if (n1 != INVALID && n1 != n0)
		{
			h->node[1] = n1;
			VectorCopy(nodes[n1].origin, h->pt[1]);
			h->cd[1] = VectorDistance(nodes[n0].origin, nodes[n1].origin);
			h->n = 2;
		}
	}
	h->now_i = h->n - 1;
	for (int i = 0; i < h->n; i++)
		if (h->cd[i] >= IN_SPEED * age) { h->now_i = i; break; }
}

static void in_seed_pred(int team, const in_hyp_t *h, float age)
{
	tac_team_t *t = (tac_team_t *)tac_get(team);
	if (!t || h->n < 2 || h->now_i >= h->n - 1)
		return;
	int last = h->n - 1;
	float eta = h->cd[last] / IN_SPEED - age;
	if (eta <= 0.f || eta > 8.f)
		return;
	int slot = -1;
	if (t->nseeds < TAC_MAX_SEEDS) slot = t->nseeds++;
	else
	{
		slot = 0;
		for (int i = 1; i < t->nseeds; i++) if (t->seeds[i].t < t->seeds[slot].t) slot = i;
	}
	t->seeds[slot].node = h->node[last];
	t->seeds[slot].t = BOTLIB_TAC_SecondsSinceAction() + eta;
	t->seeds[slot].frame = level.framenum;
	VectorCopy(h->pt[last], t->seeds[slot].pos);
	t->dirty = true;
}

static void in_alive_counts(int team, int *mine, int *theirs)
{
	*mine = *theirs = 0;
	for (int p = 0; p < num_players; p++)
	{
		edict_t *m = players[p];
		if (!m || !m->client || !m->client->resp.team || !IS_ALIVE(m)) continue;
		if (tac_member(m, team)) (*mine)++; else (*theirs)++;
	}
}

// Measure of the search and of who had the advantage when two sides meet: the bot saw an enemy it had not seen for 3 s
static void in_first_contact(edict_t *self, in_obs_t *o, edict_t *enemy, const vec3_t eye, const vec3_t enemy_eyes, float dist, qboolean pre)
{
	vec3_t ed, ef;
	VectorSubtract(eye, (float *)enemy_eyes, ed);
	VectorNormalize(ed);
	AngleVectors(enemy->client->v_angle, ef, NULL, NULL);
	float eang = in_angle(ef, ed);
	qboolean unaware = eang > 60.f, high = self->s.origin[2] - enemy->s.origin[2] >= 64.f;
	qboolean setup = o->setup_frame && level.framenum - o->setup_frame < 12 * HZ;
	qboolean adv = pre || unaware || high || setup;
	if (adv) in_stat.adv++; else in_stat.blind++;
	if (adv && setup) in_stat.adv_setup++;
	int na, ne;
	in_alive_counts(self->client->resp.team, &na, &ne);
	float nk = o->nk_since ? (level.framenum - o->nk_since) * FRAMETIME : 0.f;
	float lag = o->nk_found ? (level.framenum - o->nk_found) * FRAMETIME : 0.f;
	if (bot_debug->value)
		gi.dprintf("CONTACT %s sees %s first: %s%s%s%s%s (dist %.0f, enemy looks %.0f deg off, %dv%d, round %.1fs)\n", in_name(self), in_name(enemy),
			adv ? "advantage" : "blind", pre ? " pre-aimed" : "", unaware ? " unaware" : "", high ? " height" : "", setup ? " set-up" : "",
			dist, eang, na, ne, BOTLIB_TAC_SecondsSinceAction());
	if (o->nk_since && nk >= 3.f && bot_debug->value)
		gi.dprintf("SEARCH %s finds %s after %.1fs without contact (%.1fs since first cue, %dv%d, round %.1fs)\n", in_name(self), in_name(enemy), nk, lag, na, ne,
			BOTLIB_TAC_SecondsSinceAction());
	o->nk_since = o->nk_found = 0;
}

// 5 Hz line-of-sight sample of one visible enemy (called from BOTLIB_FindEnemy after its trace)
void BOTLIB_TAC_Sight(edict_t *self, edict_t *enemy, const vec3_t enemy_eyes)
{
	if (!self->is_bot || !self->client || !enemy->client || !in_live())
		return;
	int oi = (int)(self - g_edicts), ei = (int)(enemy - g_edicts), team = self->client->resp.team;
	if (oi < 1 || oi >= IN_MAXE || ei < 1 || ei >= IN_MAXE || team < 1 || team > MAX_TEAMS)
		return;
	in_check_round();
	in_obs_t *o = &in_obs[oi];
	in_see_t *s = &o->see[ei];
	if (level.framenum - s->sample < HZ / 5)
		return;
	s->sample = level.framenum;
	bot_aim_state_t *a = &self->bot.aim;

	vec3_t eye, fwd, d;
	VectorCopy(self->s.origin, eye);
	eye[2] += self->viewheight;
	VectorSubtract((float *)enemy_eyes, eye, d);
	float dist = VectorNormalize(d);
	AngleVectors(self->client->v_angle, fwd, NULL, NULL);
	float ang = in_angle(fwd, d);
	qboolean first = (s->vis == 0 || level.framenum - s->vis > 3 * HZ);
	s->vis = level.framenum;
	if (first)
	{
		in_stat.contacts++;
		qboolean pre = ang < 20.f;
		if (pre) in_stat.preaimed++;
		const in_hyp_t *h = &o->hyp;
		if (pre && h->valid && level.framenum < h->expire && h->has_look && VectorDistance((float *)h->look, enemy->s.origin) < 350.f)
			in_stat.entry_hits++;
		in_first_contact(self, o, enemy, eye, enemy_eyes, dist, pre);
		if (!in_on())
			BOTLIB_TAC_Contact(team, enemy->s.origin);		// legacy: the team learns the exact spot at first sight
	}
	if (!in_on())
		return;

	float half = IN_CONE;
	if (in_scoped(self))
	{
		static const float zoom[4] = { 1.f, 2.f, 4.f, 6.f };
		int m = self->client->resp.sniper_mode;
		half = IN_CONE / zoom[m < 0 ? 0 : (m > 3 ? 3 : m)];
	}
	qboolean mine = (self->enemy == enemy && a->engaged);
	if (ang > half && !mine && dist > 250.f)
		return;

	qboolean episode = (s->frame == 0 || level.framenum - s->frame > 3 * HZ);
	s->frame = level.framenum;
	VectorCopy(enemy->s.origin, s->pos);
	VectorCopy(enemy->velocity, s->vel);
	s->lost = false;
	in_stat.sightings++;
	if (!mine) in_stat.quiet++;
	float speed = sqrtf(enemy->velocity[0] * enemy->velocity[0] + enemy->velocity[1] * enemy->velocity[1]);
	float yaw = atan2f(enemy->velocity[1], enemy->velocity[0]) * (180.f / (float)M_PI);
	if (episode && bot_debug->value)
		gi.dprintf("INTEL team %d: %s sees %s at [%.0f %.0f %.0f] heading %s speed %.0f dist %.0f%s%s\n", team, in_name(self), in_name(enemy),
			enemy->s.origin[0], enemy->s.origin[1], enemy->s.origin[2], speed > 100.f ? in_heading(yaw) : "-", speed, dist * 1.f,
			in_scoped(self) ? " (scoped)" : "", mine ? "" : " (not engaged)");

	// Callout roll
	if (level.framenum < s->ok_frame)
		return;
	if (level.framenum - in_lastcall[team][ei] < (int)(IN_COOLDOWN * HZ) && in_lastcall[team][ei] > 0)
	{
		s->ok_frame = in_lastcall[team][ei] + (int)(IN_COOLDOWN * HZ);
		return;
	}
	if (in_npend[team] >= IN_PEND)
		return;
	float skill = 0.5f * (self->bot.skill.communication + self->bot.skill.teamwork);
	if (skill < -1.f) skill = -1.f;
	if (skill > 1.f) skill = 1.f;
	float chance = 0.55f + 0.2f * skill;
	if (a->engaged && level.framenum - a->last_fire_frame < HZ) chance *= 0.45f;		// busy shooting
	if (in_scoped(self) && dist > 800.f) chance *= 1.35f;							// a sniper's view is the team's eyes
	if (chance > 0.9f) chance = 0.9f;
	if (random() > chance)
	{
		s->ok_frame = level.framenum + (int)(2.5f * HZ);
		in_stat.skipped++;
		return;
	}
	in_call_t *c = &in_pend[team][in_npend[team]++];
	memset(c, 0, sizeof(*c));
	c->enemy = ei;
	c->spotter = oi;
	c->sight_frame = level.framenum;
	c->send_frame = level.framenum + (int)((0.3f + 1.2f * random()) * HZ);
	float r = 70.f + 0.07f * dist;
	if (r > 220.f) r = 220.f;
	float fa = random() * 2.f * (float)M_PI, fr = r * sqrtf(random());
	c->pos[0] = enemy->s.origin[0] + cosf(fa) * fr;
	c->pos[1] = enemy->s.origin[1] + sinf(fa) * fr;
	c->pos[2] = enemy->s.origin[2];
	c->heading = speed > 100.f;
	c->yaw = floorf(yaw / 45.f + 0.5f) * 45.f + crandom() * 15.f;		// rough compass heading
	c->sniper = enemy->client->weapon == FindItemByNum(SNIPER_NUM);
	in_lastcall[team][ei] = level.framenum;
	s->ok_frame = level.framenum + (int)(IN_COOLDOWN * HZ);
	in_stat.planned++;
}

// Callouts whose send delay has passed reach the team: ring entry, weak threat seed, one predicted seed
static void in_flush(int team)
{
	if (in_flushed[team] == level.framenum)
		return;
	in_flushed[team] = level.framenum;
	for (int i = 0; i < in_npend[team]; i++)
	{
		in_call_t *c = &in_pend[team][i];
		if (level.framenum < c->send_frame)
			continue;
		in_call_t *r = &in_ring[team][(in_serial[team] + 1) % IN_RING];
		*r = *c;
		r->serial = ++in_serial[team];
		in_pend[team][i--] = in_pend[team][--in_npend[team]];
		in_stat.sent++;
		BOTLIB_TAC_Contact(team, r->pos);
		in_hyp_t h;
		float age = (level.framenum - r->sight_frame) * FRAMETIME;
		in_build_hyp(&h, r->pos, r->yaw, r->heading, age, 2.5f);
		in_seed_pred(team, &h, age);
		if (bot_debug->value)
			gi.dprintf("CALLOUT #%d team %d: %s calls %s%s at ~[%.0f %.0f %.0f] heading %s, %.1fs old\n", r->serial, team,
				in_name(&g_edicts[r->spotter]), in_name(&g_edicts[r->enemy]), r->sniper ? " (sniper)" : "", r->pos[0], r->pos[1], r->pos[2],
				r->heading ? in_heading(r->yaw) : "none", age);
	}
}

static qboolean in_fight(const bot_aim_state_t *a)
{
	return a->engaged && (level.framenum - a->last_seen_frame) * FRAMETIME < 1.5f;
}

// A node from which the enemy's predicted path can be watched: sampled candidates, scored by how much of the path they see
static int in_pick_vantage(edict_t *self, const in_hyp_t *h, const float *tt, const byte *reach, qboolean sniper, qboolean flank)
{
	int team = self->client->resp.team;
	int first = h->now_i;
	if (h->n - first > 6) first = h->n - 6;
	int npts = h->n - first;
	if (npts <= 0) return INVALID;
	static int cand[64];
	int nc = 0, seen = 0;
	float dmin = sniper ? 600.f : 300.f, dmax = sniper ? 3000.f : 1200.f, ttmax = sniper ? 9.f : (flank ? 8.5f : 6.5f);
	vec3_t to_enemy;
	VectorSubtract(h->pt[h->now_i], self->s.origin, to_enemy);
	to_enemy[2] = 0;
	float te_len = VectorNormalize(to_enemy);
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || !reach[i] || tt[i] >= ttmax || i == self->bot.current_node) continue;
		int ty = nodes[i].type;
		if (ty == NODE_LADDER || ty == NODE_WATER || ty == NODE_POI_LOOKAT || tac_is_bad(i)) continue;
		float md = 1e30f;
		for (int k = first; k < h->n; k++)
		{
			float dd = VectorDistance(nodes[i].origin, (float *)h->pt[k]);
			if (dd < md) md = dd;
		}
		if (md < dmin || md > dmax) continue;
		seen++;
		if (nc < 64) cand[nc++] = i;
		else if ((int)(random() * seen) < 64) cand[(int)(random() * 64) & 63] = i;
	}
	int best = INVALID;
	float bs = -1e30f;
	for (int c = 0; c < nc; c++)
	{
		int i = cand[c];
		vec3_t eye, pt;
		VectorCopy(nodes[i].origin, eye);
		eye[2] += 24.f;
		int vis = 0;
		for (int k = first; k < h->n; k++)
		{
			VectorCopy(h->pt[k], pt);
			pt[2] += 22.f;
			if (tac_visible(eye, pt)) vis++;
		}
		if (vis == 0) continue;
		float s = 2.f * vis / npts + (flank ? 0.07f : 0.12f) * -tt[i] + 0.3f * random();
		if (flank && te_len > 1.f)
		{
			vec3_t to_node;
			VectorSubtract(nodes[i].origin, self->s.origin, to_node);
			to_node[2] = 0;
			if (VectorNormalize(to_node) < 1.f) continue;
			float la = in_angle(to_enemy, to_node);
			s += 1.2f * fmaxf(0.f, fminf((la - 30.f) / 60.f, 1.f)) - (la < 30.f ? 0.8f : 0.f);
		}
		if (sniper)
			s += 1.5f * BOTLIB_HUMAN_NodeSniperWeight(i) + 0.4f * (nodes[i].origin[2] > h->pt[h->now_i][2] ? 1.f : 0.f);
		else
			s += 0.8f * tac_cover(i);
		if (BOTLIB_TAC_Side(team, i) >= 0) s += 0.4f;
		for (int p = 0; p < num_players; p++)
		{
			edict_t *m = players[p];
			if (m == self || !m || !m->is_bot || !IS_ALIVE(m) || m->client->resp.team != team) continue;
			int mi = (int)(m - g_edicts);
			if ((mi > 0 && mi < IN_MAXE && in_obs[mi].order.node == i) || VectorDistance(m->s.origin, nodes[i].origin) < 250.f) { s -= 0.6f; break; }
		}
		if (s > bs) { bs = s; best = i; }
	}
	return best;
}

// First node on the path we can reach, and hold for a moment, before the enemy gets there
static int in_pick_intercept(const in_hyp_t *h, float age, const float *tt, const byte *reach)
{
	for (int i = h->now_i; i < h->n; i++)
	{
		int node = h->node[i];
		float theirs = h->cd[i] / IN_SPEED - age, mine = tt[node];
		if (!reach[node] || mine >= TAC_FAR || theirs < 0.3f) continue;
		if (mine >= 0.8f && mine <= 8.f && mine <= theirs + 2.5f)
			return node;
	}
	return INVALID;
}

static qboolean in_decide(edict_t *self, const in_hyp_t *h, float age, int enemy, int serial, int acted, qboolean sniper, qboolean heard);
// A receiver reasons about a callout: samples one hypothesis, then acts on it, or not
static void in_consider(edict_t *self, const in_call_t *c)
{
	int oi = (int)(self - g_edicts), team = self->client->resp.team;
	in_obs_t *o = &in_obs[oi];
	bot_aim_state_t *a = &self->bot.aim;
	float age = (level.framenum - c->sight_frame) * FRAMETIME;
	if (age > IN_CALL_LIFE || c->spotter == oi)
		return;
	if (!BOTLIB_TAC_On() || !BOTLIB_TAC_Ready(team) || BOTLIB_TAC_SecondsSinceAction() < 3.f)
		return;
	edict_t *en = &g_edicts[c->enemy];
	if (!en->inuse || !IS_ALIVE(en))
		return;
	in_stat.considered++;
	o->call_frame = level.framenum;

	in_hyp_t *h = &o->hyp;
	memset(h, 0, sizeof(*h));
	in_build_hyp(h, c->pos, c->yaw, c->heading, age, 1.f + 2.5f * random());
	h->enemy = c->enemy;
	h->serial = c->serial;
	h->born = level.framenum;
	h->expire = c->sight_frame + (int)((IN_CALL_LIFE - 1.f) * HZ);
	h->age0 = age;
	h->valid = h->n > 0;
	in_stat.hyps++;
	if (!h->valid)
		return;
	if (bot_debug->value)
		gi.dprintf("PREDICT %s -> node %d in ~%.1fs (%s from callout #%d, %d path nodes, heard %.1fs late)\n", in_name(en), h->node[h->n - 1],
			h->cd[h->n - 1] / IN_SPEED - age > 0 ? h->cd[h->n - 1] / IN_SPEED - age : 0.f, in_name(self), c->serial, h->n, age);

	qboolean sniper = (a->role == BOTLIB_ROLE_SNIPER && a->sn_state != BOTLIB_SN_NONE);
	if (self->waterlevel > 1 || in_fight(a) || self->bot.touching_ladder || (a->role == BOTLIB_ROLE_SNIPER && !sniper))
		return;
	float p = sniper ? 0.5f : (a->hs_state == BOTLIB_HS_HOLD ? 0.55f : 0.4f);
	p *= 0.7f + 0.6f * random();
	p *= 1.f + 0.3f * self->bot.personality.combat_demeanor;
	for (int k = 0; k < c->acted; k++) p *= 0.4f;			// someone already went for it
	if (random() > p)
	{
		in_stat.ignored++;
		if (bot_debug->value)
			gi.dprintf("%s ignores callout #%d (%s), keeps its role\n", in_name(self), c->serial, in_name(en));
		return;
	}

	in_decide(self, h, age, c->enemy, c->serial, c->acted, sniper, false);
}

// Chooses how to take the fight before it starts and orders the move: an ambush at a corner the path passes, a flank to
// a spot overlooking it from the side, a vantage over it, or (sound close by) a hold right here. false: stays put
static qboolean in_decide(edict_t *self, const in_hyp_t *h, float age, int enemy, int serial, int acted, qboolean sniper, qboolean heard)
{
	(void)acted;
	static float tt[MAX_PNODES];
	int cur = self->bot.current_node;
	const byte *reach = cur != INVALID && cur < numnodes ? BOTLIB_NAV_ReachableFrom(cur) : NULL;
	if (!reach || numnodes > MAX_PNODES)
		return false;
	BOTLIB_TAC_TravelTimes(cur, tt);
	int node = INVALID, kind = BOTLIB_IV_VANTAGE, mode = IN_MODE_VANTAGE;
	float aggr = 0.35f + 0.3f * self->bot.personality.combat_demeanor;
	float r = random(), near = VectorDistanceXY(self->s.origin, (float *)h->pt[h->now_i]);
	qboolean flank = false;
	if (!sniper)
	{
		if (heard && near < 450.f && r < 0.5f)
		{
			node = cur;
			kind = BOTLIB_IV_INTERCEPT;
			mode = IN_MODE_HOLD;
		}
		else if (r < aggr)
		{
			node = in_pick_intercept(h, age, tt, reach);
			if (node != INVALID) { kind = BOTLIB_IV_INTERCEPT; mode = IN_MODE_AMBUSH; }
		}
		else if (in_adv() && r < aggr + 0.25f)
			flank = true;
	}
	if (node == INVALID)
	{
		node = in_pick_vantage(self, h, tt, reach, sniper, flank);
		if (node != INVALID && flank) mode = IN_MODE_FLANK;
	}
	if (node == INVALID || (mode != IN_MODE_HOLD && tt[node] < 0.5f))
	{
		in_stat.noact++;
		if (bot_debug->value)
			gi.dprintf("%s has no better spot for %s, stays\n", in_name(self), heard ? "the sound" : "the callout");
		return false;
	}
	in_order_t *o = &in_obs[(int)(self - g_edicts)].order;
	o->kind = kind;
	o->mode = mode;
	o->node = node;
	o->enemy = enemy;
	o->frame = level.framenum;
	o->serial = heard ? 0 : serial;
	VectorCopy(h->pt[h->now_i], o->look);
	return true;
}

// A sound from an enemy this bot has no line to: sets up for the meeting instead of walking into it
static void in_heard(edict_t *self, in_obs_t *o)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (!in_adv() || !a->heard_frame || !a->heard_who)
		return;
	if (a->heard_frame != o->heard_seen)
	{
		if (level.framenum - o->heard_seen > (int)(1.5f * HZ)) o->heard_burst = a->heard_frame;
		o->heard_seen = a->heard_frame;
	}
	float since = (level.framenum - o->heard_burst) * FRAMETIME;
	if (!o->heard_burst || o->heard_burst == o->heard_cons || since < 0.3f || level.framenum - a->heard_frame > 2 * HZ)
		return;
	o->heard_cons = o->heard_burst;
	int team = self->client->resp.team;
	edict_t *en = a->heard_who;
	if (level.framenum - o->heard_try < 4 * HZ || !en->inuse || !en->client || !IS_ALIVE(en))
		return;
	if (!BOTLIB_TAC_On() || !BOTLIB_TAC_Ready(team) || BOTLIB_TAC_SecondsSinceAction() < 3.f || self->waterlevel > 1 || self->bot.touching_ladder ||
		a->engaged || self->bot.see_enemies || in_fight(a) || o->order.kind)
		return;
	if (a->role == BOTLIB_ROLE_SNIPER && a->sn_state == BOTLIB_SN_NONE)
		return;
	if (o->hyp.valid && level.framenum < o->hyp.expire)
		return;
	o->heard_try = level.framenum;
	int na, ne;
	in_alive_counts(team, &na, &ne);
	qboolean sniper = (a->role == BOTLIB_ROLE_SNIPER);
	float p = a->heard_kind == BOTLIB_HEAR_FIRE || a->heard_kind == BOTLIB_HEAR_STEP ? 0.55f : 0.35f;
	if (na == 1) p *= 1.5f;
	if (na <= 2 && ne <= 2) p *= 1.3f;
	if (BOTLIB_TAC_SecondsSinceAction() < 12.f) p *= 0.4f;
	if (a->hs_state == BOTLIB_HS_HOLD) p *= 0.35f;
	p *= 0.7f + 0.6f * random();
	p *= 1.f + 0.3f * self->bot.personality.combat_demeanor;
	if (random() > p)
		return;
	in_hyp_t *h = &o->hyp;
	memset(h, 0, sizeof(*h));
	in_build_hyp(h, a->heard_pos, 0.f, false, since, 1.f + 2.5f * random());
	h->enemy = (int)(en - g_edicts);
	h->born = level.framenum;
	h->expire = level.framenum + (int)(5.f * HZ);
	h->age0 = since;
	h->valid = h->n > 0;
	if (!h->valid)
		return;
	if (bot_debug->value)
		gi.dprintf("%s heard %s (%.1fs ago) and considers an advantage (%dv%d, round %.1fs)\n", in_name(self), in_name(en), since, na, ne,
			BOTLIB_TAC_SecondsSinceAction());
	in_decide(self, h, since, h->enemy, 0, 0, sniper, true);
}

static qboolean in_knows(edict_t *self, const in_obs_t *o)
{
	const bot_aim_state_t *a = &self->bot.aim;
	if ((a->heard_frame && level.framenum - a->heard_frame < 6 * HZ) || (o->call_frame && level.framenum - o->call_frame < 8 * HZ) ||
		(o->hyp.valid && level.framenum < o->hyp.expire))
		return true;
	for (int e = 1; e < IN_MAXE; e++)
		if (o->see[e].frame && level.framenum - o->see[e].frame < 6 * HZ)
			return true;
	return false;
}

void BOTLIB_TAC_IntelThink(edict_t *self)
{
	if (!self->is_bot || !self->client || !in_live())
		return;
	int oi = (int)(self - g_edicts), team = self->client->resp.team;
	if (oi < 1 || oi >= IN_MAXE || team < 1 || team > MAX_TEAMS)
		return;
	in_check_round();
	in_stats_print();
	if (!in_on() || !IS_ALIVE(self))
		return;
	in_obs_t *o = &in_obs[oi];
	in_flush(team);

	if (in_knows(self, o))
	{
		if (o->nk_since && !o->nk_found) o->nk_found = level.framenum;
	}
	else if (!o->nk_since)
		o->nk_since = level.framenum;
	in_heard(self, o);

	// Lost sight of a mover this bot saw: its own guess where he goes (the spotter knows what it saw)
	if (level.framenum % 4 == oi % 4)
		for (int e = 1; e < IN_MAXE; e++)
		{
			in_see_t *s = &o->see[e];
			if (!s->frame || s->lost || level.framenum - s->frame < HZ / 2)
				continue;
			s->lost = true;
			edict_t *en = &g_edicts[e];
			float speed = sqrtf(s->vel[0] * s->vel[0] + s->vel[1] * s->vel[1]);
			if (level.framenum - s->frame > 3 * HZ || !en->inuse || !IS_ALIVE(en) || speed < 90.f)
				continue;
			float age = (level.framenum - s->frame) * FRAMETIME;
			in_hyp_t *h = &o->hyp;
			memset(h, 0, sizeof(*h));
			in_build_hyp(h, s->pos, atan2f(s->vel[1], s->vel[0]) * (180.f / (float)M_PI), true, age, 1.5f + 2.f * random());
			h->valid = h->n > 1;
			h->own = true;
			h->enemy = e;
			h->born = level.framenum;
			h->expire = level.framenum + (int)(3.5f * HZ);
			h->age0 = age;
			if (h->valid)
			{
				in_stat.own_hyps++;
				in_stat.hyps++;
				if (bot_debug->value)
					gi.dprintf("PREDICT %s -> node %d in ~%.1fs (%s from its own sighting, %.1fs ago)\n", in_name(en), h->node[h->n - 1],
						h->cd[h->n - 1] / IN_SPEED - age > 0 ? h->cd[h->n - 1] / IN_SPEED - age : 0.f, in_name(self), age);
			}
			break;
		}

	// Callouts: one per think, after a hearing/reaction delay of 0.15-0.5 s
	int want = o->rx_serial + 1;
	if (want <= in_serial[team] - IN_RING)
		want = in_serial[team] - IN_RING + 1;
	if (want > in_serial[team] || want < 1)
		return;
	const in_call_t *c = &in_ring[team][want % IN_RING];
	if (c->serial != want)
	{
		o->rx_serial = want;
		return;
	}
	unsigned hsh = ((unsigned)oi * 2654435761u + (unsigned)want * 40503u) >> 8;
	if (level.framenum < c->send_frame + (int)((0.15f + 0.35f * ((hsh & 255) / 255.f)) * HZ))
		return;
	o->rx_serial = want;
	in_consider(self, c);
}

// The order the bot decided on (vantage or intercept node); botlib_hunt.c carries it out. Consumed on read.
qboolean BOTLIB_TAC_IntelOrder(edict_t *self, int *kind, int *node, vec3_t look)
{
	int oi = (int)(self - g_edicts);
	if (oi < 1 || oi >= IN_MAXE)
		return false;
	in_order_t *r = &in_obs[oi].order;
	if (!r->kind)
		return false;
	int k = r->kind;
	r->kind = 0;
	if (level.framenum - r->frame > (int)(1.5f * HZ) || !in_on())
		return false;
	*kind = k;
	*node = r->node;
	VectorCopy(r->look, look);
	return true;
}

void BOTLIB_TAC_IntelActed(edict_t *self, int kind, int node)
{
	int oi = (int)(self - g_edicts);
	if (oi < 1 || oi >= IN_MAXE)
		return;
	in_order_t *r = &in_obs[oi].order;
	int team = self->client->resp.team;
	in_stat.acted++;
	if (kind == BOTLIB_IV_INTERCEPT) in_stat.intercepts++; else in_stat.vantages++;
	if (r->mode == IN_MODE_AMBUSH) in_stat.ambushes++;
	else if (r->mode == IN_MODE_FLANK) in_stat.flanks++;
	else if (r->mode == IN_MODE_HOLD) in_stat.holds++;
	if (!r->serial) in_stat.heard_acts++;
	in_obs[oi].setup_frame = level.framenum;
	if (r->serial > 0)
	{
		in_call_t *c = &in_ring[team][r->serial % IN_RING];
		if (c->serial == r->serial) c->acted++;
	}
	if (bot_debug->value)
		gi.dprintf("ADVANTAGE %s %s at node %d (%.0fu) vs %s (%s %d, round %.1fs)\n", in_name(self), in_mode_name[r->mode], node,
			VectorDistance(self->s.origin, nodes[node].origin), in_name(&g_edicts[r->enemy]), r->serial ? "callout" : "sound", r->serial,
			BOTLIB_TAC_SecondsSinceAction());
}

// IN_MODE_* of the bot's last intel order (vantage, ambush, flank, hold)
int BOTLIB_TAC_IntelMode(edict_t *self)
{
	int oi = (int)(self - g_edicts);
	return (oi >= 1 && oi < IN_MAXE) ? in_obs[oi].order.mode : IN_MODE_VANTAGE;
}

// Where the bot expects the enemy to come into view: the first node of the predicted path it can see from here
qboolean BOTLIB_TAC_IntelLook(edict_t *self, vec3_t out)
{
	int oi = (int)(self - g_edicts);
	if (oi < 1 || oi >= IN_MAXE || !in_on())
		return false;
	in_hyp_t *h = &in_obs[oi].hyp;
	if (!h->valid || level.framenum >= h->expire)
		return false;
	if (level.framenum >= h->look_frame)
	{
		vec3_t eye, pt;
		VectorCopy(self->s.origin, eye);
		eye[2] += self->viewheight;
		h->has_look = false;
		h->look_frame = level.framenum + HZ / 2;
		for (int i = h->now_i; i < h->n; i++)
		{
			VectorCopy(h->pt[i], pt);
			pt[2] += 22.f;
			if (VectorDistance(eye, pt) < 120.f || !tac_visible(eye, pt)) continue;
			VectorCopy(pt, h->look);
			h->has_look = true;
			break;
		}
	}
	if (!h->has_look)
		return false;
	VectorCopy(h->look, out);
	return true;
}

// The last nodes of the path this bot expects an enemy to take (clearing prefers ground near them)
static int in_hyp_points(edict_t *self, vec3_t *out)
{
	int oi = (int)(self - g_edicts);
	if (oi < 1 || oi >= IN_MAXE || !in_on())
		return 0;
	const in_hyp_t *h = &in_obs[oi].hyp;
	if (!h->valid || level.framenum >= h->expire + 6 * HZ)
		return 0;
	for (int i = 0; i < h->n; i++)
		VectorCopy(h->pt[i], out[i]);
	return h->n;
}
