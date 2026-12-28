// botlib_place.c -- bot_place: where a persona bot spends its time leans toward where its player does (v90place).
//
// bot_place_file lists, per persona id and map, the player's log share of in-round time per cell over everyone's pooled share
// (cells 256 x 256 u, 192 u high, as the occupancy measure counts them), shrunk for players with few games on the map:
//   <persona id> <map> <cell>:<log ratio> <cell>:<log ratio> ...      (a pair may continue on further lines)
// The model director reads it (botlib_modeldir.c): each choice it already makes is weighted by exp(k x log ratio) of where the
// choice ends, so the bot keeps its usual options and only prefers its player's places. Bits:
//   1 = the 1 s next zone and the goal5 zone, by the log ratio at the zone's centre
//   2 = the model's 1 s displacement, by the log ratio where each displacement ends
//   4 = the model's hold, its odds by exp(hk x log ratio) of where the bot stands
//   16 = with 1, a goal5 zone the weights changed becomes the route target (not only the onward leg) until reached or lapsed
//   8 = the rows of id "*" add, for every bot, ck x people's pooled share over the bots' pooled share (the common offset) to each weight
//   32 = the sniper's post draw (bot_snpos 2): each post zone's weight times exp(sk x log ratio at the post's node) (v92post)
// Not with an enemy in sight. Off (0) nothing is read.
#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

#define PLACE_MAX_CELLS 8192
#define PLACE_MAX_ROWS 128
#define PLACE_LR_CLIP 3.f
#define PLACE_CXY 256.f
#define PLACE_CZ 192.f

static cvar_t *bot_place, *bot_place_k, *bot_place_hk, *bot_place_ck, *bot_place_sk, *bot_place_file;
static float pl_common[PLACE_MAX_CELLS];
static qboolean pl_has_common;
static int pl_cells[PLACE_MAX_CELLS], pl_ncells;
static float pl_lr[PLACE_MAX_ROWS][PLACE_MAX_CELLS];
static int pl_row_of[PLACE_MAX_ROWS + 1];	// persona -> row + 1 (0 none); personas past PLACE_MAX_ROWS have none
static int pl_nrows;
static char pl_for[MAX_OSPATH + MAX_QPATH + 2];
static botlib_place_stats_t pl_st;

static void place_cvars(void)
{
	if (bot_place)
		return;
	bot_place = gi.cvar("bot_place", "0", 0);
	bot_place_k = gi.cvar("bot_place_k", "1", 0);
	bot_place_hk = gi.cvar("bot_place_hk", "-1", 0);	// < 0: the same as bot_place_k
	bot_place_file = gi.cvar("bot_place_file", "", 0);
	bot_place_ck = gi.cvar("bot_place_ck", "1", 0);	// bit 8: strength of the common row
	bot_place_sk = gi.cvar("bot_place_sk", "-1", 0);	// bit 32: strength on the sniper's posts; < 0: the same as bot_place_k
}

int BOTLIB_PlaceBits(void)
{
	place_cvars();
	return (int)bot_place->value;
}

float BOTLIB_PlaceK(void)
{
	place_cvars();
	return bot_place_k->value;
}

float BOTLIB_PlaceHK(void)
{
	place_cvars();
	return bot_place_hk->value < 0.f ? bot_place_k->value : bot_place_hk->value;
}

float BOTLIB_PlaceSK(void)
{
	place_cvars();
	return bot_place_sk->value < 0.f ? bot_place_k->value : bot_place_sk->value;
}

botlib_place_stats_t *BOTLIB_PlaceStats(void)
{
	return &pl_st;
}

static int cell_code(float x, float y, float z)
{
	const int ix = (int)floorf(x / PLACE_CXY) + 64, iy = (int)floorf(y / PLACE_CXY) + 64, iz = (int)floorf(z / PLACE_CZ) + 64;
	if (ix < 0 || ix > 127 || iy < 0 || iy > 127 || iz < 0 || iz > 127)
		return -1;
	return (ix * 128 + iy) * 128 + iz;
}

static int cell_cmp(const void *a, const void *b)
{
	const int x = *(const int *)a, y = *(const int *)b;
	return x < y ? -1 : x > y;
}

static int cell_find(int code)
{
	int lo = 0, hi = pl_ncells - 1;
	while (lo <= hi)
	{
		const int mid = (lo + hi) / 2;
		if (pl_cells[mid] == code)
			return mid;
		if (pl_cells[mid] < code)
			lo = mid + 1;
		else
			hi = mid - 1;
	}
	return -1;
}

// one pass over the file's rows for this map: collect the cells (fill false) or the log ratios (fill true)
static int place_pass(FILE *f, qboolean fill)
{
	char line[8192], id[64], map[64];
	int pairs = 0;
	rewind(f);
	while (fgets(line, sizeof(line), f))
	{
		int off = 0;
		if (line[0] == '#' || sscanf(line, "%63s %63s%n", id, map, &off) != 2 || Q_stricmp(map, level.mapname) != 0)
			continue;
		const qboolean common = strcmp(id, "*") == 0;
		const int p = common ? 0 : BOTLIB_PERSONA_Find(id);
		if (!common && (p <= 0 || p > PLACE_MAX_ROWS))
			continue;
		if (fill && common && !pl_has_common)
		{
			pl_has_common = true;
			for (int c = 0; c < pl_ncells; c++)
				pl_common[c] = 0.f;
		}
		if (fill && !common && !pl_row_of[p])
		{
			if (pl_nrows >= PLACE_MAX_ROWS)
				continue;
			pl_row_of[p] = ++pl_nrows;
			for (int c = 0; c < pl_ncells; c++)
				pl_lr[pl_nrows - 1][c] = 0.f;
		}
		const char *s = line + off;
		int code, n;
		float lr;
		while (sscanf(s, " %d:%f%n", &code, &lr, &n) == 2)
		{
			s += n;
			if (!fill)
			{
				if (pl_ncells < PLACE_MAX_CELLS)
					pl_cells[pl_ncells++] = code;
				continue;
			}
			const int c = cell_find(code);
			if (c < 0)
				continue;
			lr = lr > PLACE_LR_CLIP ? PLACE_LR_CLIP : lr < -PLACE_LR_CLIP ? -PLACE_LR_CLIP : lr;
			if (common)
				pl_common[c] = lr;
			else
				pl_lr[pl_row_of[p] - 1][c] = lr;
			pairs++;
		}
	}
	return pairs;
}

static void place_load(void)
{
	char key[sizeof(pl_for)];
	place_cvars();
	snprintf(key, sizeof(key), "%s|%s", bot_place_file->string, level.mapname);
	if (strcmp(key, pl_for) == 0)
		return;
	Q_strncpyz(pl_for, key, sizeof(pl_for));
	pl_ncells = pl_nrows = 0;
	pl_has_common = false;
	memset(pl_row_of, 0, sizeof(pl_row_of));
	if (!bot_place_file->string[0])
		return;
	FILE *f = fopen(bot_place_file->string, "r");
	if (!f)
	{
		gi.dprintf("BOTPLACE: can't open %s\n", bot_place_file->string);
		return;
	}
	place_pass(f, false);
	qsort(pl_cells, pl_ncells, sizeof(pl_cells[0]), cell_cmp);
	int u = 0;
	for (int i = 0; i < pl_ncells; i++)
		if (!u || pl_cells[i] != pl_cells[u - 1])
			pl_cells[u++] = pl_cells[i];
	pl_ncells = u;
	const int pairs = place_pass(f, true);
	fclose(f);
	gi.dprintf("BOTPLACE: map %s personas %d common %d cells %d entries %d (%s)\n", level.mapname, pl_nrows, pl_has_common, pl_ncells, pairs,
		bot_place_file->string);
}

// at map start, not at the first bot's first look in the first countdown
void BOTLIB_PlacePreload(void)
{
	if (BOTLIB_PlaceBits() > 0)
		place_load();
}

// does this bot's persona have a row on this map
qboolean BOTLIB_PlaceHas(const edict_t *self)
{
	if (!self || !self->is_bot || BOTLIB_PlaceBits() <= 0)
		return false;
	place_load();
	const int p = self->bot.skill.persona;
	return p > 0 && p <= PLACE_MAX_ROWS && pl_row_of[p] > 0;
}

// the log weight bot_place puts on a point: k x the player's log share ratio there, plus with bit 8 ck x the common row's
float BOTLIB_PlaceLogW(const edict_t *self, float x, float y, float z, float k)
{
	if (!self || !self->is_bot || BOTLIB_PlaceBits() <= 0)
		return 0.f;
	place_load();
	const int code = cell_code(x, y, z);
	const int c = code >= 0 ? cell_find(code) : -1;
	if (c < 0)
		return 0.f;
	const int p = self->bot.skill.persona;
	float w = p > 0 && p <= PLACE_MAX_ROWS && pl_row_of[p] ? k * pl_lr[pl_row_of[p] - 1][c] : 0.f;
	if ((BOTLIB_PlaceBits() & 8) && pl_has_common)
		w += bot_place_ck->value * pl_common[c];
	return w;
}

// the term acts on this bot: its persona has a row, or bit 8 and a common row
qboolean BOTLIB_PlaceActs(const edict_t *self)
{
	if (BOTLIB_PlaceHas(self))
		return true;
	return self && self->is_bot && (BOTLIB_PlaceBits() & 8) && pl_has_common;
}

// the player's log share ratio at a point (0 off his table or off the map's cells)
float BOTLIB_PlaceLR(const edict_t *self, float x, float y, float z)
{
	if (!BOTLIB_PlaceHas(self))
		return 0.f;
	const int code = cell_code(x, y, z);
	const int c = code >= 0 ? cell_find(code) : -1;
	return c >= 0 ? pl_lr[pl_row_of[self->bot.skill.persona] - 1][c] : 0.f;
}

void BOTLIB_PlacePrint(void)
{
	if (BOTLIB_PlaceBits() > 0)
		gi.dprintf("BOTPLACE: bits %d k %g hk %g ck %g personas %d cells %d; decisions %lu weighted %lu; displacement changed %lu (log ratio at the end %.3f vs %.3f "
			"unweighted); next zone changed %lu goal zone changed %lu routed to %lu; holds added %lu dropped %lu; in-round samples %lu log ratio here %.3f\n",
			BOTLIB_PlaceBits(), BOTLIB_PlaceK(), BOTLIB_PlaceHK(), bot_place_ck->value, pl_nrows, pl_ncells, pl_st.decisions, pl_st.weighted, pl_st.disp_changed,
			pl_st.weighted ? pl_st.lr_end_w / pl_st.weighted : 0., pl_st.weighted ? pl_st.lr_end_u / pl_st.weighted : 0., pl_st.next_changed,
			pl_st.goal_changed, pl_st.goal_routes, pl_st.hold_added, pl_st.hold_dropped, pl_st.samples, pl_st.samples ? pl_st.lr_here / pl_st.samples : 0.);
	if (BOTLIB_PlaceBits() & 32)
		gi.dprintf("BOTPLACE posts: sk %g draws %lu log ratio at the drawn post %.3f vs %.3f unweighted\n", BOTLIB_PlaceSK(), pl_st.post_draws,
			pl_st.post_draws ? pl_st.post_lr_w / pl_st.post_draws : 0., pl_st.post_draws ? pl_st.post_lr_u / pl_st.post_draws : 0.);
	memset(&pl_st, 0, sizeof(pl_st));
}
