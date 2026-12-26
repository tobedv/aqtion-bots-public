// botlib_sight.c -- loads <game>/<botdir>/human/<map>.sight (tools/demomine/sightagg.py):
// per observer cell and round phase, the top bearings enemies first became visible
// from in human demos. Cells are floor(coord / cellsize), as in the .hum.

#include <time.h>
#include "../g_local.h"
#include "botlib.h"

double BOTLIB_LoadClock(void)
{
#ifdef _WIN32
	return 0.0;
#else
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1e6 + ts.tv_nsec * 1e-3;
#endif
}

void BOTLIB_LoadProf(const char* part, double t0)
{
	if (bot_debug->value)
		Com_Printf("LOADPROF framenum %d part %s us %.0f\n", level.framenum, part, BOTLIB_LoadClock() - t0);
}

typedef struct
{
	int cx, cy, cz, phase;
	int k;
	bot_sight_t s[BOT_SIGHT_K];
} sight_cell_t;

static sight_cell_t* sight_cells;
static int sight_n, sight_cellsize = 64;
static char sight_map[MAX_QPATH];

static int sight_cmp(const void* pa, const void* pb)
{
	const sight_cell_t *a = pa, *b = pb;
	if (a->cx != b->cx) return a->cx < b->cx ? -1 : 1;
	if (a->cy != b->cy) return a->cy < b->cy ? -1 : 1;
	if (a->cz != b->cz) return a->cz < b->cz ? -1 : 1;
	return a->phase - b->phase;
}

static void sight_load(void)
{
	double t0 = BOTLIB_LoadClock();
	char filename[MAX_QPATH * 2], line[512], tag[8], mapname[MAX_QPATH];
	cvar_t* game_dir = gi.cvar("game", "action", 0);
	cvar_t* botdir = gi.cvar("botdir", "bots", 0);

	free(sight_cells);
	sight_cells = NULL;
	sight_n = 0;
	Q_strlcpy(sight_map, level.mapname, sizeof(sight_map));
	if (!bot_humandata->value)
		return;
	Q_snprintf(filename, sizeof(filename), "./%s/%s/human/%s.sight", game_dir->string, botdir->string, level.mapname);
	FILE* f = fopen(filename, "r");
	if (!f)
	{
		Com_Printf("%s INFO: no sight data for %s (%s)\n", __func__, level.mapname, filename);
		return;
	}
	int nlines = 0;
	if (!fgets(line, sizeof(line), f) || sscanf(line, "%7s %63s %d %d", tag, mapname, &sight_cellsize, &nlines) < 4 ||
		strcmp(tag, "SIGHT1") != 0 || nlines <= 0 || sight_cellsize <= 0)
	{
		Com_Printf("%s WARNING: bad header in %s\n", __func__, filename);
		fclose(f);
		return;
	}
	sight_cells = malloc(sizeof(sight_cell_t) * nlines);
	while (sight_n < nlines && fgets(line, sizeof(line), f))
	{
		sight_cell_t* c = &sight_cells[sight_n];
		float neff;
		int off = 0;
		if (line[0] != 'C' || sscanf(line + 1, "%d %d %d %d %f %d %n", &c->cx, &c->cy, &c->cz, &c->phase, &neff, &c->k, &off) < 6)
			continue;
		if (c->k < 1 || c->k > BOT_SIGHT_K)
			continue;
		const char* p = line + 1 + off;
		int ok = 1;
		for (int i = 0; i < c->k && ok; i++)
		{
			int used = 0;
			ok = sscanf(p, "%f %f %f %f %n", &c->s[i].yaw, &c->s[i].elev, &c->s[i].dist, &c->s[i].w, &used) >= 4;
			p += used;
		}
		if (ok)
			sight_n++;
	}
	fclose(f);
	qsort(sight_cells, sight_n, sizeof(sight_cell_t), sight_cmp);
	Com_Printf("%s INFO: %s: %d sight cells\n", __func__, level.mapname, sight_n);
	BOTLIB_LoadProf("sight", t0);
}

void BOTLIB_SIGHT_Load(void)
{
	sight_load();
}

int BOTLIB_SIGHT_Lookup(const vec3_t pos, int phase, bot_sight_t out[BOT_SIGHT_K])
{
	static cvar_t* on;
	if (!on)
		on = gi.cvar("bot_sightlook", "1", 0);
	if (!on->value)
		return 0;
	if (strcmp(sight_map, level.mapname))
		sight_load();
	if (!sight_n)
		return 0;
	sight_cell_t key;
	key.cx = (int)floorf(pos[0] / sight_cellsize);
	key.cy = (int)floorf(pos[1] / sight_cellsize);
	key.cz = (int)floorf(pos[2] / sight_cellsize);
	for (key.phase = phase;; key.phase = 0)
	{
		const sight_cell_t* c = bsearch(&key, sight_cells, sight_n, sizeof(sight_cell_t), sight_cmp);
		if (c)
		{
			memcpy(out, c->s, sizeof(bot_sight_t) * c->k);
			return c->k;
		}
		if (!key.phase)
			return 0;
	}
}
