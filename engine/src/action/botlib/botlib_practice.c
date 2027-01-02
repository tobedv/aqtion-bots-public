// The practice modes: duels at the places pickup players fight at (practice 1) and the gauntlet of ever stronger bots (practice 2).
// Off (0) by default. The places are read from <practice_dir>/<map>.spots, written by tools/practice/mkspots.py; a run is told to the
// server's log only, as PRACTICE lines.
#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"
#include "../m_player.h"
#include <stdint.h>
#include <time.h>

#define PR_SHORT	12		// the review's ticks count from here
#define PR_PRE		45		// tenths recorded before the line of sight opens
#define PR_TICKS	(PR_PRE + 1)
#define PR_SPOTS	256
#define PR_TAKES	2048
#define PR_FOES		2
#define PR_MEN		5		// a side of the gauntlet
#define PR_STEPS	20
#define PR_GAP		(HZ * 2 / 5)
#define PR_VOID		(15 * HZ)
#define PR_VOID_SNIPER	(20 * HZ)	// two snipers mostly see and miss each other: at 10 s 4 in 10 fights had no end, and fewer were finished in a run
#define PR_LATE		(HZ * 3 / 2)	// no line by then: he comes
#define PR_TRAIL_SHORT	192
#define PR_TRAIL	280		// two snipers, the walk in, a wait and a trade
#define PR_WAY		48
#define PR_CELLS	1600
#define PR_PART		200
#define PR_BRUSH	(CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_PLAYERCLIP)

typedef struct { short p[3], yaw, pitch, crouch; } pr_pt_t;
typedef struct {
	int spot, gun[4], n;				// tracks: A, B, B's mate, A's mate
	uint64_t air[4], ok[2][PR_FOES];		// [side the person plays][opponents - 1]: start ticks that pass every check
	uint64_t may[2];				// the same from the review of the recordings (mkspots.py)
	pr_pt_t t[4][PR_TICKS];
} pr_take_t;
typedef struct { int weight, first, n, dist, set; } pr_spot_t;		// set: 0 mixed primary weapons, 1 M4 v M4, 2 sniper v sniper

typedef struct {
	float aim, react, react_x, err_close, err_far, crouch, recoil, rifle_err, rifle_tol, spread;
	float h_react, h_turn, h_err, h_recoil, h_head;		// the hand: s, degrees/s, degrees, shares; h_react 0 = none, the bot aims itself
} pr_step_t;

// Steps 1 to 7 turn the ordinary bot's own knobs, 7 is the 5.6 bot unchanged. From 8 on the hand (pr_hand) aims and shoots:
// up to about 12 like a very good person, above that quicker and truer than anybody
static const pr_step_t pr_steps[PR_STEPS] = {
	{ -0.90f, -0.90f, 1.90f, 5.00f, 2.40f, 0.05f, 0.40f, 25.0f, 3.00f, 1.60f, 0.000f, 0.f, 0.00f, 0.00f, 0.00f },
	{ -0.90f, -0.90f, 1.60f, 4.00f, 1.90f, 0.05f, 0.40f, 20.0f, 2.50f, 1.40f, 0.000f, 0.f, 0.00f, 0.00f, 0.00f },
	{ -0.90f, -0.90f, 1.35f, 3.00f, 1.40f, 0.10f, 0.50f, 15.0f, 2.00f, 1.20f, 0.000f, 0.f, 0.00f, 0.00f, 0.00f },
	{ -0.90f, -0.90f, 1.26f, 2.30f, 1.28f, 0.25f, 0.62f, 10.5f, 1.60f, 1.10f, 0.000f, 0.f, 0.00f, 0.00f, 0.00f },
	{ -0.80f, -0.80f, 1.15f, 1.60f, 1.15f, 0.48f, 0.78f, 6.0f, 1.20f, 1.00f, 0.000f, 0.f, 0.00f, 0.00f, 0.00f },
	{ -0.42f, -0.42f, 1.07f, 1.25f, 1.08f, 0.75f, 0.90f, 2.7f, 1.00f, 1.00f, 0.000f, 0.f, 0.00f, 0.00f, 0.00f },
	{ 0.00f, 0.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.0f, 1.00f, 1.00f, 0.000f, 0.f, 0.00f, 0.00f, 0.00f },
	{ 0.60f, 0.60f, 1.00f, 0.85f, 0.85f, 1.00f, 1.00f, 0.5f, 1.00f, 0.95f, 0.300f, 420.f, 2.40f, 0.65f, 0.15f },
	{ 0.65f, 0.65f, 1.00f, 0.81f, 0.81f, 1.00f, 1.00f, 0.5f, 1.00f, 0.84f, 0.267f, 530.f, 2.13f, 0.69f, 0.20f },
	{ 0.69f, 0.69f, 1.00f, 0.77f, 0.77f, 1.00f, 1.00f, 0.5f, 1.00f, 0.73f, 0.234f, 690.f, 1.85f, 0.73f, 0.25f },
	{ 0.74f, 0.74f, 1.00f, 0.73f, 0.73f, 1.00f, 1.00f, 0.5f, 1.00f, 0.61f, 0.197f, 900.f, 1.55f, 0.77f, 0.31f },
	{ 0.78f, 0.78f, 1.00f, 0.69f, 0.69f, 1.00f, 1.00f, 0.5f, 1.00f, 0.51f, 0.166f, 1130.f, 1.29f, 0.81f, 0.36f },
	{ 0.83f, 0.83f, 1.00f, 0.65f, 0.65f, 1.00f, 1.00f, 0.5f, 1.00f, 0.41f, 0.136f, 1420.f, 1.04f, 0.85f, 0.40f },
	{ 0.86f, 0.86f, 1.00f, 0.62f, 0.62f, 1.00f, 1.00f, 0.5f, 1.00f, 0.32f, 0.108f, 1740.f, 0.81f, 0.88f, 0.45f },
	{ 0.90f, 0.90f, 1.00f, 0.59f, 0.59f, 1.00f, 1.00f, 0.5f, 1.00f, 0.24f, 0.084f, 2090.f, 0.61f, 0.91f, 0.49f },
	{ 0.93f, 0.93f, 1.00f, 0.57f, 0.57f, 1.00f, 1.00f, 0.5f, 1.00f, 0.18f, 0.064f, 2410.f, 0.45f, 0.93f, 0.52f },
	{ 0.95f, 0.95f, 1.00f, 0.55f, 0.55f, 1.00f, 1.00f, 0.5f, 1.00f, 0.13f, 0.049f, 2700.f, 0.32f, 0.95f, 0.54f },
	{ 0.96f, 0.96f, 1.00f, 0.53f, 0.53f, 1.00f, 1.00f, 0.5f, 1.00f, 0.08f, 0.035f, 2980.f, 0.21f, 0.97f, 0.56f },
	{ 0.98f, 0.98f, 1.00f, 0.51f, 0.51f, 1.00f, 1.00f, 0.5f, 1.00f, 0.04f, 0.022f, 3290.f, 0.10f, 0.99f, 0.58f },
	{ 1.00f, 1.00f, 1.00f, 0.50f, 0.50f, 1.00f, 1.00f, 0.5f, 1.00f, 0.00f, 0.010f, 3600.f, 0.00f, 1.00f, 0.60f },
};

// Where in pr_steps each strength of Duel spots stands, for the other guns and for the sniper: 1 to 7 as they are, from there each
// harder than the one before, by one round in a hundred at first. Measured in rounds won by a bot of strength 7, for whom 8 and 9 of the table are
// easier than 7, and 14 with the sniper is easier than 13. The Gauntlet has levels of its own
static const float pr_levels[2][PR_STEPS] = {
	{ 1, 2, 3, 4, 5, 6, 7, 10.12f, 10.25f, 10.4f, 10.58f, 10.78f, 11.01f, 11.26f, 11.55f, 11.88f, 12.27f, 12.73f, 13.29f, 14 },
	{ 1, 2, 3, 4, 5, 6, 7, 8.6f, 8.81f, 9.03f, 9.26f, 9.5f, 9.77f, 10.07f, 10.41f, 10.79f, 11.22f, 11.71f, 12.3f, 13 },
};
#define PR_REACT_MIN	(pr_steps[11].h_react)	// nobody below 20 reacts quicker than a very good person
static pr_step_t pr_duel[1 + PR_FOES];
static uint32_t pr_seed;

typedef enum { PRP_WAIT, PRP_COUNT, PRP_READY, PRP_ROUNDS, PRP_FIGHT, PRP_GAP, PRP_END } pr_phase_t;
typedef struct {
	edict_t *e;
	int track, lead, gun;
	// how he comes: 0 at once, 1 later, 2 waits at his corner first, 3 peeks and goes back first; wait in tenths
	int play, wait, stop, peek, wait_until, back, back_to, back_until;	// stop: the recording's tick he waits at; back: points left on the trail
	int health0, their_shots;
	qboolean coming;
	qboolean loose, dead;
	int died, shots0, hits0, heads0, shot, hit, sight, unseen;
	float moved;
	int h_seen, h_from, h_next;		// the hand: last frame of sight, first frame it acts, next draw of its miss
	float h_miss[2];
	vec3_t last;
	bot_input_t route;
	qboolean route_ok;
	vec3_t start_ang, trail[PR_TRAIL], seen_at;	// where he was, a tenth each; where the other one was last seen
	vec3_t way[PR_WAY];		// the floor's way to where he can see the other one from
	int nway, way_at, way_next;
	qboolean searching;
	int ntrail, saw, hold, stuck, nav, past;		// saw: the trail's point of the last sight
	qboolean still;
} pr_man_t;

void CleanLevel(void);


int practice_on;
static cvar_t *practice_level, *practice_play;
static cvar_t *practice, *practice_dir, *practice_weapon, *practice_opponents, *practice_step, *practice_minutes, *practice_ranked,
	*practice_run, *practice_code, *practice_self, *practice_log, *practice_foe_weapon, *practice_ready, *practice_rest, *practice_lca, *practice_mark, *practice_straight, *practice_sweep;
static char pr_map[MAX_QPATH];
static pr_spot_t pr_spot[PR_SPOTS];
static pr_take_t pr_take[PR_TAKES];
static int pr_nspot, pr_ntake, pr_ver, pr_layout;
// practice_lca: a run of duel spots begins with lights, camera, action
// practice_straight: tests, the stand-in for the person walks straight at the mark, 2 = stays at its start; in the gauntlet it stands still from a second less than that on
static struct {
	pr_phase_t phase;
	int since, begun, start, open, next, tries;
	int n, won, lost, both, voids, falls, shots, hits, heads, streak, best, sumhit, nhit;
	int step, from, high, lives, deaths, top;
	int spot[3], take, side, foes, gun;
	int want[1 + PR_FOES], sets, far;		// the guns drawn for this fight, the sets of places that suit them (bits), how far at most
	int death_frame, own, fell, out;	// out: of a round, after so many frames
	int played;					// frames of fighting: the run's clock stands still in the breaks
	int hold, cmds, cmd_frame;			// frames left until the go; the person's commands
	qboolean fire, intro, late;
	char result[96], text[400];
	edict_t *mark[4];
	vec3_t mark_at, mark_eye;
	char token[17];		// whose run it is, as signed in at its start
	pr_man_t m[1 + PR_MEN];				// 0 = the person
	int again, over, pair, flip;			// the gauntlet: losses at this step, the frame its run ends, the spawns
	qboolean drawn, cut;
} pr;

static qboolean ga_on(void)
{
	return practice && practice->value == 2;
}

// The gauntlet: whole rounds by the game's own rules against a fixed ladder of bots, read from practice_ladder. Step GA_STEPS + 1 is
// the boss of the overtime, who gets stronger by the same amount every round
#define GA_STEPS	15
#define GA_PAIRS	64
typedef struct { int persona, gun; } ga_man_t;
typedef struct { float level, mates; int strength, n; char type[24]; ga_man_t man[PR_MEN]; } ga_step_t;
static struct ga_list_s {
	int version, steps, mates, over;
	float over_level, mate_level;		// mates: those of the list, until a step has its own
	char boss[16];
	ga_step_t step[GA_STEPS + 1];
	ga_man_t mate[PR_MEN];
	int pairs, pair[GA_PAIRS][2];
} ga, ga_list[2];		// the one in use; M4's (or five a side's) and sniper's
static struct { int persona, gun; float level; pr_step_t row; pr_man_t hand; } ga_seat[MAX_CLIENTS + 1];
static edict_t *ga_mate[PR_MEN];
static int ga_seen;		// the last frame in which a bot saw an enemy, for the log
static cvar_t *practice_ladder, *practice_best, *practice_self_bot, *practice_foe_bot, *practice_mates;

static void pr_box(const pr_pt_t *p, vec3_t at, vec3_t lo, vec3_t hi)
{
	VectorSet(at, p->p[0], p->p[1], p->p[2] + 1.f);
	VectorSet(lo, -16, -16, -24);
	VectorSet(hi, 16, 16, p->crouch ? 4 : 32);
}

static qboolean pr_fits(const pr_pt_t *p)
{
	vec3_t at, lo, hi;
	pr_box(p, at, lo, hi);
	return !gi.trace(at, lo, hi, at, NULL, PR_BRUSH).startsolid;
}

static float pr_height(const pr_pt_t *p)
{
	vec3_t at, lo, hi, dn;
	pr_box(p, at, lo, hi);
	VectorSet(dn, at[0], at[1], at[2] - 512.f);
	const trace_t tr = gi.trace(at, lo, hi, dn, NULL, PR_BRUSH);
	return tr.startsolid ? 0.f : at[2] - tr.endpos[2];
}

static qboolean pr_clear(const vec3_t a, const vec3_t b)
{
	vec3_t s, e;
	VectorCopy(a, s);
	VectorCopy(b, e);
	return gi.trace(s, NULL, NULL, e, NULL, MASK_OPAQUE).fraction == 1.f;
}

static qboolean pr_line(const pr_pt_t *a, const pr_pt_t *b)
{
	const vec3_t ea = { a->p[0], a->p[1], a->p[2] + (a->crouch ? -2.f : 22.f) }, eb = { b->p[0], b->p[1], b->p[2] + (b->crouch ? -2.f : 22.f) };
	const vec3_t ca = { a->p[0], a->p[1], a->p[2] - 4.f }, cb = { b->p[0], b->p[1], b->p[2] - 4.f };
	if (pr_clear(ea, eb) || pr_clear(ea, cb) || pr_clear(eb, ca))
		return true;
	// a shoulder at a corner
	const float d = max(hypotf(eb[0] - ea[0], eb[1] - ea[1]), 1.f), x = (eb[1] - ea[1]) / d * 14.f, y = (ea[0] - eb[0]) / d * 14.f;
	for (int s = -1; s <= 1; s += 2)
	{
		const vec3_t sb = { cb[0] + s * x, cb[1] + s * y, cb[2] + 12.f }, sa = { ca[0] + s * x, ca[1] + s * y, ca[2] + 12.f };
		if (pr_clear(ea, sb) || pr_clear(eb, sa))
			return true;
	}
	return false;
}

// both a little further the way they were going when the recording says the line opened: it is sure to a tenth or two only
static qboolean pr_opens(const pr_take_t *k, int a, int b)
{
	for (int j = PR_PRE - 2; j <= PR_PRE + 3; j++)
	{
		pr_pt_t p[2] = { k->t[a][min(j, PR_PRE)], k->t[b][min(j, PR_PRE)] };
		for (int w = 0; w < 2 && j > PR_PRE; w++)
			for (int x = 0; x < 2; x++)
				p[w].p[x] += (k->t[w ? b : a][PR_PRE].p[x] - k->t[w ? b : a][PR_PRE - 1].p[x]) * (j - PR_PRE);
		if (pr_line(&p[0], &p[1]))
			return true;
	}
	return false;
}

static qboolean pr_sees(const edict_t *a, const edict_t *b)
{
	const vec3_t e = { a->s.origin[0], a->s.origin[1], a->s.origin[2] + a->viewheight };
	const vec3_t h = { b->s.origin[0], b->s.origin[1], b->s.origin[2] + b->viewheight }, c = { b->s.origin[0], b->s.origin[1], b->s.origin[2] - 4.f };
	return pr_clear(e, h) || pr_clear(e, c);
}

// A sight on the way in rules out every earlier start.
static uint64_t pr_long_starts(const pr_take_t *k)
{
	uint64_t ok = 0;
	for (int i = PR_PRE - 3; i >= PR_PRE - min(k->n, 40); i--)
	{
		const pr_pt_t *a = &k->t[0][i], *b = &k->t[1][i];
		if (pr_line(a, b))
			break;
		if (i <= PR_PRE - 20 && pr_fits(a) && pr_height(a) < 8.f && pr_fits(b) && pr_height(b) < 8.f)
			ok |= UINT64_C(1) << i;
	}
	return ok;
}

// Half a second to a second before the line opens, with at least four tenths of no sight ahead
static uint64_t pr_starts(const pr_take_t *k, int me, int foe, int foe2)
{
	uint64_t ok = 0;
	for (int i = PR_PRE - 10; i <= PR_PRE - 5; i++)
	{
		qboolean good = true;
		const int who[3] = { me, foe, foe2 };
		for (int w = 0; w < 3 && good; w++)
			if (who[w] >= 0)
				good = pr_fits(&k->t[who[w]][i]) && pr_height(&k->t[who[w]][i]) < 8.f;
		for (int j = i; j < i + 4 && good; j++)
			good = !pr_line(&k->t[me][j], &k->t[foe][j]) && (foe2 < 0 || !pr_line(&k->t[me][j], &k->t[foe2][j]));
		if (good)
			ok |= UINT64_C(1) << i;
	}
	return ok;
}

static const char *pr_seat(void)
{
	return va("\"run\":\"%s\",\"try\":%d,\"seat\":%d", practice_run->string, pr.tries, pr.m[0].e ? (int)(pr.m[0].e - g_edicts) - 1 : -1);
}

static void pr_load(void)
{
	char path[MAX_OSPATH], line[512], map[64];
	int ver = 0, ns, never = 0, nostart = 0;
	pr_nspot = pr_ntake = pr_layout = 0;
	Q_strlcpy(pr_map, level.mapname, sizeof(pr_map));
	if (practice_dir->string[0])
		Q_snprintf(path, sizeof(path), "%s/%s.spots", practice_dir->string, level.mapname);
	else
		Q_snprintf(path, sizeof(path), "%s/practice/%s.spots", gi.cvar("game", "action", 0)->string, level.mapname);
	FILE *f = fopen(path, "r");
	if (!f)
	{
		gi.dprintf("PRACTICE error {%s,\"why\":\"no spots\",\"map\":\"%s\"}\n", pr_seat(), level.mapname);
		return;
	}
	pr_take_t *k = NULL;
	int row = PR_TICKS;
	while (fgets(line, sizeof(line), f))
	{
		int w, g[4];
		const char *s = line;
		while (*s == ' ' || *s == '\t')
			s++;
		if (*s == '#')
			continue;
		if (sscanf(s, "spots %d %63s %d %d", &ver, map, &ns, &w) == 4)
		{
			if (w != PR_SHORT + 1 || Q_stricmp(map, level.mapname))
				break;
			pr_layout = 1;
			continue;
		}
		if (sscanf(s, "ways %d %d %63s %d", &w, &ver, map, &ns) == 4)
		{
			if (w != 2 || Q_stricmp(map, level.mapname))
				break;
			pr_layout = 2;
			continue;
		}
		if (!pr_layout)
			continue;
		if (*s == 's' || *s == 't')
			k = NULL;		// an unfinished recording never counts
		int dist = 0, set = 0, may[2] = { -1, -1 }, n = PR_SHORT;
		if (*s == 's' && sscanf(s, "s %d %d %d", &w, &dist, &set) >= 1 && pr_nspot < PR_SPOTS)
		{
			pr_spot[pr_nspot++] = (pr_spot_t) { w, pr_ntake, 0, dist, set };
			continue;
		}
		if (*s == 't' && pr_nspot && pr_ntake < PR_TAKES)
		{
			const int got = sscanf(s, "t %d %d %d %d %*d %d %d %d", &g[0], &g[1], &g[2], &g[3], &may[0], &may[1], &n);
			if (got < (pr_layout == 2 ? 7 : 4) || n < PR_SHORT || n > PR_PRE)
				continue;
			k = &pr_take[pr_ntake];
			memset(k, 0, sizeof(*k));
			memcpy(k->gun, g, sizeof(g));
			for (int i = 0; i < 2; i++)
				k->may[i] = (uint64_t)may[i] << (PR_PRE - PR_SHORT);
			k->spot = pr_nspot - 1;
			k->n = n;
			row = PR_PRE - n;
			continue;
		}
		if (!k)
			continue;
		const int who[4] = { 0, 1, k->gun[2] ? 2 : 3, 3 }, num = 2 + (k->gun[2] != 0) + (k->gun[3] != 0);
		for (int i = 0; i < num; i++)
		{
			int v[6], used = 0;
			if (sscanf(s, "%d %d %d %d %d %d%n", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &used) != 6)
			{
				k = NULL;
				break;
			}
			k->t[who[i]][row] = (pr_pt_t) { { v[0], v[1], v[2] }, v[3], v[4], v[5] };
			s += used;
		}
		if (k && ++row == PR_TICKS)
		{
			pr_spot[k->spot].n++;
			pr_ntake++;
			k = NULL;
		}
	}
	fclose(f);
	pr_ver = ver;
	for (int i = 0; i < pr_ntake; i++)
	{
		k = &pr_take[i];
		for (int w = 0; w < 4; w++)
		{
			const int first = PR_PRE - k->n;
			for (int j = 0; j < first; j++)
				k->t[w][j] = k->t[w][first];
			for (int j = first; j < PR_TICKS && (w < 2 || k->gun[w]); j++)
				if (pr_height(&k->t[w][j]) > 20.f)
					k->air[w] |= UINT64_C(1) << j;
		}
		if (!pr_opens(k, 0, 1))
		{
			never++;
			continue;
		}
		if (k->n > PR_SHORT)
		{
			const uint64_t starts = pr_long_starts(k);
			for (int w = 0; w < 2; w++)
				if (k->may[w])
					k->ok[w][0] = starts;
		}
		else
		{
			k->ok[0][0] = pr_starts(k, 0, 1, -1);
			k->ok[1][0] = k->ok[0][0] & k->may[1];
			k->ok[0][0] &= k->may[0];
		}
		if (k->n == PR_SHORT && k->gun[2])
			k->ok[0][1] = pr_starts(k, 0, 1, 2) & k->may[0];
		if (k->n == PR_SHORT && k->gun[3])
			k->ok[1][1] = pr_starts(k, 1, 0, 3) & k->may[1];
		nostart += !k->ok[0][0] && !k->ok[1][0];
	}
	int left[3] = { 0, 0, 0 }, two = 0;
	for (int i = 0; i < pr_nspot; i++)
	{
		uint64_t a = 0;
		int far = 0;		// enough ways in from further back: one opponent comes on those alone
		for (int j = pr_spot[i].first; j < pr_spot[i].first + pr_spot[i].n; j++)
			far += pr_take[j].n > PR_SHORT && (pr_take[j].ok[0][0] || pr_take[j].ok[1][0]);
		for (int j = pr_spot[i].first; j < pr_spot[i].first + pr_spot[i].n; j++)
		{
			if (far >= 2 && pr_take[j].n == PR_SHORT)
				pr_take[j].ok[0][0] = pr_take[j].ok[1][0] = 0;
			a |= pr_take[j].ok[0][0] | pr_take[j].ok[1][0];
			two += pr_take[j].ok[0][1] || pr_take[j].ok[1][1];
		}
		left[Q_clip(pr_spot[i].set, 0, 2)] += a != 0;
	}
	gi.dprintf("PRACTICE spots {\"run\":\"%s\",\"map\":\"%s\",\"version\":%d,\"spots\":%d,\"takes\":%d,\"never\":%d,\"nostart\":%d,\"m4\":%d,\"sniper\":%d,\"mixed\":%d,\"takes2\":%d}\n", practice_run->string,
		level.mapname, ver, pr_nspot, pr_ntake, never, nostart, left[1], left[2], left[0], two);
}

static const struct { const char *n, *say; int w; } pr_guns[] = { { "m4", "M4", M4_NUM }, { "sniper", "SSG", SNIPER_NUM }, { "mp5", "MP5", MP5_NUM }, { "m3", "M3", M3_NUM },
	{ "hc", "HC", HC_NUM }, { "dual", "Akimbo", DUAL_NUM }, { "mk23", "MK23", MK23_NUM }, { "knife", "Knife", KNIFE_NUM } };

static int pr_gun_of(const char *s)
{
	for (int i = 0; i < (int)(sizeof(pr_guns) / sizeof(*pr_guns)); i++)
		if (!Q_stricmp(s, pr_guns[i].n))
			return pr_guns[i].w;
	return 0;
}

static const char *pr_gun_name(int w)
{
	for (int i = 0; i < (int)(sizeof(pr_guns) / sizeof(*pr_guns)); i++)
		if (pr_guns[i].w == w)
			return pr_guns[i].say;
	return "M4";
}

// The weapons of a run: 0 = mixed, each fight has a pair people carried at that place
static int pr_gun(qboolean foe)
{
	const int mine = pr_gun_of(practice_weapon->string), his = pr_gun_of(practice_foe_weapon->string);
	return foe && mine && his ? his : mine;
}

// Boards are for the weapons of pickup games: M4 v M4 and sniper v sniper
static qboolean pr_pair(void)		// M4 v M4 or sniper v sniper: what can be ranked
{
	const int w = pr_gun(false);
	return (!practice_foe_weapon->string[0] || pr_gun_of(practice_foe_weapon->string)) && w == pr_gun(true) && (w == M4_NUM || w == SNIPER_NUM);
}

static qboolean pr_ranked(void)
{
	return practice_ranked->value && pr_pair();
}

static int pr_foes(void)
{
	return ga_on() ? (practice_opponents->value >= PR_MEN ? PR_MEN : 1) : pr_ranked() ? 1 : Q_clip((int)practice_opponents->value, 1, PR_FOES);
}

// Places where the other one's weapon was fought with; a weapon for short range gets the nearer ones of them
// "both" = M4 or sniper, "mixed" = any primary weapon, by chance, for everybody and each fight anew
static int pr_gun_from(const char *s)
{
	static const int any[] = { M4_NUM, SNIPER_NUM, MP5_NUM, M3_NUM, HC_NUM };
	return !Q_stricmp(s, "both") ? any[rand() % 2] : !Q_stricmp(s, "mixed") ? any[rand() % 5] : pr_gun_of(s);
}

static qboolean pr_suits(const pr_spot_t *s)
{
	return (pr.sets & (1 << s->set)) && s->dist <= pr.far;
}

static int pr_suiting(int sets, int far)
{
	int n = 0;
	pr.sets = sets;
	pr.far = far;
	for (int i = 0; i < pr_nspot; i++)
	{
		qboolean ok = false;
		for (int j = pr_spot[i].first; j < pr_spot[i].first + pr_spot[i].n && !ok; j++)
			ok = pr_take[j].ok[0][pr.foes - 1] || pr_take[j].ok[1][pr.foes - 1];
		n += ok && pr_suits(&pr_spot[i]);
	}
	return n;
}

// Everybody's gun for the next fight, and which places suit it: snipers' for snipers only, near ones with a shotgun in it
static void pr_draw(void)
{
	const char *mine = practice_weapon->string, *his = practice_foe_weapon->string;
	qboolean snipers = true, near = false;
	pr.want[0] = pr_gun_from(mine);
	for (int w = 1; w <= pr.foes; w++)
		pr.want[w] = pr_gun_from(his[0] ? his : mine);
	for (int w = 0; w <= pr.foes; w++)
	{
		snipers &= pr.want[w] == SNIPER_NUM;
		near |= pr.want[w] == M3_NUM || pr.want[w] == HC_NUM || pr.want[w] == KNIFE_NUM;
	}
	if (snipers ? !pr_suiting(4, 99999) : near ? pr_suiting(3, 600) < 4 : !pr_suiting(2, 99999))
		if (!pr_suiting(3, 99999))
			pr_suiting(7, 99999);
}

static pr_man_t *pr_man(const edict_t *e)
{
	for (int i = 0; i <= PR_FOES; i++)
		if (pr.m[i].e == e && e)
			return &pr.m[i];
	return NULL;
}

static void ga_row(float level, pr_step_t *to);

static void pr_rows(void)
{
	for (int i = 0; i <= PR_FOES; i++)
	{
		const int step = Q_clip(i ? pr.step : (int)practice_self->value, 1, PR_STEPS);
		const qboolean test = i && practice_level->value != 0;		// under 0: without the least reaction time
		const float l = test ? fabsf(practice_level->value) : pr_levels[pr.m[i].gun == SNIPER_NUM][step - 1];
		if (l <= 7 && l == (int)l)
			pr_duel[i] = pr_steps[(int)l - 1];
		else
			ga_row(l, &pr_duel[i]);
		if (l >= 8 && (test ? practice_level->value > 0 : step < 20))
			pr_duel[i].h_react = max(pr_duel[i].h_react, PR_REACT_MIN);
	}
}

static int pr_rounds(const gclient_t *c);
static const pr_step_t *pr_row(const edict_t *e)
{
	if (ga_on())
		return ga_seat[e - g_edicts].persona ? &ga_seat[e - g_edicts].row : &pr_steps[6];
	if (!pr.step)
		return &pr_steps[0];		// they join before the run begins, and get theirs at its first place
	const pr_man_t *m = pr_man(e);
	return &pr_duel[m ? m - pr.m : 1];
}

static int pr_heads(const edict_t *e)
{
	int n = 0;
	for (int i = 0; i < MAX_GUNSTAT; i++)
		n += e->client->resp.gunstats[i].headshots;
	return n;
}

// In PutClientInServer: the kit of the fight in place of what anybody chose
qboolean PRACTICE_Loadout(edict_t *ent)
{
	const pr_man_t *m = pr_man(ent);
	if (ga_on() && ent->is_bot)
	{
		const int gun = ga_seat[ent - g_edicts].gun;
		ent->client->pers.chosenWeapon = GET_ITEM(gun ? gun : M4_NUM);
		ent->client->pers.chosenItem = GET_ITEM(KEV_NUM);
		return true;
	}
	if (!m || (ga_on() && !m->gun))		// five a side: anybody's own choice
		return false;
	ent->client->pers.chosenWeapon = GET_ITEM(m->gun ? m->gun : M4_NUM);
	ent->client->pers.chosenItem = GET_ITEM(KEV_NUM);
	ent->client->pers.chosenItem2 = NULL;
	return true;
}

static void pr_gun_ready(edict_t *ent)
{
	gclient_t *c = ent->client;
	static const struct { int w, idle; } f[] = { { MK23_NUM, 13 }, { MP5_NUM, 13 }, { M4_NUM, 13 }, { M3_NUM, 16 }, { HC_NUM, 18 }, { SNIPER_NUM, 22 }, { DUAL_NUM, 11 }, { KNIFE_NUM, 13 } };
	for (int i = 0; i < (int)(sizeof(f) / sizeof(*f)); i++)
		if (f[i].w == c->curr_weap)
			c->ps.gunframe = f[i].idle;
	c->weaponstate = WEAPON_READY;
	c->newweapon = NULL;
	c->resp.sniper_mode = SNIPER_1X;
	c->desired_fov = c->ps.fov = 90;
}

static void pr_place(pr_man_t *m, const pr_take_t *k)
{
	edict_t *e = m->e;
	const pr_pt_t *p = &k->t[m->track][m->lead];
	if (e->is_bot)
	{
		if (e->bot_spawnpoint && e->bot_spawnpoint->inuse)
			G_FreeEdict(e->bot_spawnpoint);		// BOTLIB_Init takes a new one at every spawn
		e->bot_spawnpoint = NULL;
		e->bot.bot_type = BOT_TYPE_BOTLIB;		// Init wipes it
		e->think = BOTLIB_Think;
		e->nextthink = level.framenum + 1;
	}
	e->client->resp.subteam = 0;
	PutClientInServer(e);
	gclient_t *c = e->client;
	VectorSet(e->s.origin, p->p[0], p->p[1], p->p[2] + 1.f);
	VectorCopy(e->s.origin, e->s.old_origin);
	VectorCopy(e->s.origin, e->old_origin);
	VectorClear(e->velocity);
	vec3_t ang = { p->pitch, p->yaw, 0 };
	if (m == pr.m)		// looks at the spot where the other one will appear
	{
		const pr_pt_t *o = &k->t[pr.m[1].track][PR_PRE];
		vec3_t d;
		VectorSet(pr.mark_eye, e->s.origin[0], e->s.origin[1], e->s.origin[2] + e->viewheight);
		VectorSet(pr.mark_at, o->p[0], o->p[1], o->p[2] - 4.f);
		VectorSubtract(pr.mark_at, pr.mark_eye, d);
		vectoangles(d, ang);
		ang[PITCH] = ang[PITCH] > 180.f ? ang[PITCH] - 360.f : ang[PITCH];
	}
	VectorSet(e->s.angles, 0, ang[YAW], 0);
	VectorCopy(ang, c->ps.viewangles);
	VectorCopy(ang, c->v_angle);
	if (e->is_bot)
		VectorCopy(ang, e->bot.bi.viewangles);
	for (int i = 0; i < 3; i++)
	{
		c->ps.pmove.origin[i] = e->s.origin[i] * 8;
		c->ps.pmove.velocity[i] = e->velocity[i] * 8;
		c->ps.pmove.delta_angles[i] = ANGLE2SHORT(ang[i] - c->resp.cmd_angles[i]);
	}
	if (p->crouch)
	{
		c->ps.pmove.pm_flags |= PMF_DUCKED;
		e->maxs[2] = 4;
		e->viewheight = -2;
	}
	c->old_pmove = c->ps.pmove;
	e->solid = SOLID_BBOX;
	for (int i = 0; i < ANTILAG_MAX; i++)		// a shot that looks back past the start finds him at the start
	{
		VectorCopy(e->s.origin, c->antilag_state.hist_origin[i]);
		VectorCopy(e->mins, c->antilag_state.hist_mins[i]);
		VectorCopy(e->maxs, c->antilag_state.hist_maxs[i]);
	}
	pr_gun_ready(e);
	gi.linkentity(e);
	if (e->is_bot)
	{
		BOTLIB_PredictJumpReset(e);
		c->pers.antilag_optout = pr_row(e)->h_react > 0;	// the hand aims at where he is now; the made-up ping would look back
	}
	VectorCopy(e->s.origin, m->last);
	VectorCopy(ang, m->start_ang);
	m->shots0 = c->resp.shotsTotal;
	m->hits0 = c->resp.hitsTotal;
	m->heads0 = pr_heads(e);
}

static void pr_take_up(int j)
{
	pr.take = j;
	pr.spot[2] = pr.spot[1];
	pr.spot[1] = pr.spot[0];
	pr.spot[0] = pr_take[j].spot;
	const pr_take_t *k = &pr_take[pr.take];
	const int f = pr.foes - 1;
	pr.side = !k->ok[0][f] ? 1 : !k->ok[1][f] ? 0 : rand() & 1;
	int ks[PR_TICKS], nk = 0;
	for (int t = PR_PRE - k->n; t < PR_TICKS; t++)
		if (k->ok[pr.side][f] & (UINT64_C(1) << t))
			ks[nk++] = t;
	const int lead = ks[rand() % nk];
	pr_man_t *m = pr.m;
	m[0].track = pr.side;
	m[1].track = !pr.side;
	m[2].track = pr.side ? 3 : 2;
	for (int w = 0; w <= pr.foes; w++)
	{
		m[w].lead = lead;
		m[w].gun = pr.want[w] ? pr.want[w] : M4_NUM;
	}
	const int l2 = lead + rand() % 3 - 1;		// his peek comes a tenth early or late, so it can't be learned
	if (l2 >= PR_PRE - k->n && pr_fits(&k->t[m[1].track][l2]) && pr_height(&k->t[m[1].track][l2]) < 8.f &&
		(lead <= PR_PRE - 20 || (k->may[pr.side] & (UINT64_C(1) << l2))) &&
		!pr_line(&k->t[pr.side][lead], &k->t[m[1].track][l2]) && !pr_line(&k->t[pr.side][lead + 1], &k->t[m[1].track][l2 + 1]))
		m[1].lead = l2;
}

static int pr_extra(const pr_man_t *m)
{
	return max(PR_PRE - m->lead - PR_SHORT, 0);
}

static qboolean pr_pick(void)
{
	static int swept;
	int sum = 0;
	for (int i = 0; practice_sweep->value && i < 2 * pr_ntake; i++)		// tests: every recording from both sides in turn
	{
		const int j = swept / 2 % pr_ntake, side = swept++ & 1;
		if (pr_suits(&pr_spot[pr_take[j].spot]) && pr_take[j].ok[side][pr.foes - 1])
		{
			pr_take_up(j);
			if (pr.side == side)
				return true;
			i--, swept--;
		}
	}
	for (int pass = 0; pass < 2; pass++)
	{
		int r = pass ? rand() % sum : 0;
		for (int i = 0; i < pr_nspot; i++)
		{
			int n = 0, seen = pr_nspot > 6 ? 3 : 1;
			for (int j = 0; j < seen; j++)
				if (pr.spot[j] == i)
					n = -1;
			if (!pr_suits(&pr_spot[i]))
				n = -1;
			for (int j = pr_spot[i].first; n >= 0 && j < pr_spot[i].first + pr_spot[i].n; j++)
				n += pr_take[j].ok[0][pr.foes - 1] || pr_take[j].ok[1][pr.foes - 1];
			if (n <= 0)
				continue;
			if (!pass)
				sum += pr_spot[i].weight;
			else if ((r -= pr_spot[i].weight) < 0)
			{
				r = rand() % n;
				int j = pr_spot[i].first;
				while (!(pr_take[j].ok[0][pr.foes - 1] || pr_take[j].ok[1][pr.foes - 1]) || r-- > 0)
					j++;
				pr_take_up(j);
				return true;
			}
		}
		if (!sum)
		{
			if (pr.spot[0] < 0)
				return false;
			pr.spot[0] = pr.spot[1] = pr.spot[2] = -1;
			pass = -1;
		}
	}
	return false;
}

static edict_t *pr_mark_new(int i)
{
	edict_t *e = pr.mark[i] = G_Spawn();
	e->classname = "practice_mark";
	e->movetype = MOVETYPE_NONE;
	e->solid = SOLID_NOT;
	return e;
}

// What shows the person, while everybody is held, where the other one will appear. practice_mark 1: a see-through figure there,
// through walls too; 2: a ring of four beams on the last wall on the way there; 0: nothing
static void pr_marks(qboolean on)
{
	for (int i = 0; i < 4; i++)
	{
		if (pr.mark[i] && pr.mark[i]->inuse)
			G_FreeEdict(pr.mark[i]);
		pr.mark[i] = NULL;
	}
	if (!on || practice->value != 1 || !practice_mark->value || (pr.m[0].e->is_bot && practice_log->value < 2))
		return;
	if (practice_mark->value != 2)
	{
		const pr_pt_t *o = &pr_take[pr.take].t[pr.m[1].track][PR_PRE];
		edict_t *e = pr_mark_new(0);
		e->s.modelindex = 255;
		e->s.skinnum = pr.m[1].e - g_edicts - 1;
		e->s.frame = FRAME_stand01;
		e->s.effects = EF_SPHERETRANS;
		e->s.renderfx = RF_TRANSLUCENT | RF_FULLBRIGHT | RF_DEPTHHACK;
		e->s.angles[YAW] = RAD2DEG(atan2f(pr.mark_eye[1] - o->p[1], pr.mark_eye[0] - o->p[0]));
		VectorCopy(pr.mark_eye, e->s.origin);		// linked where the person is, or the server leaves it out behind a wall
		gi.linkentity(e);
		VectorSet(e->s.origin, o->p[0], o->p[1], o->p[2]);
		VectorCopy(e->s.origin, e->s.old_origin);
		return;
	}
	trace_t tr = gi.trace(pr.mark_eye, NULL, NULL, pr.mark_at, pr.m[0].e, MASK_SOLID);
	vec3_t d, right, up, at, ang;
	VectorSubtract(pr.mark_at, pr.mark_eye, d);
	vectoangles(d, ang);
	AngleVectors(ang, d, right, up);
	const float dist = VectorDistance(tr.endpos, pr.mark_eye), size = Q_clipf(dist * 0.035f, 3.f, 40.f);
	VectorMA(tr.endpos, -min(size + 2.f, dist * 0.3f), d, at);
	for (int i = 0; i < 4; i++)
	{
		static const int c[5][2] = { { 0, 1 }, { 1, 0 }, { 0, -1 }, { -1, 0 }, { 0, 1 } };
		edict_t *b = pr_mark_new(i);
		b->s.modelindex = 1;
		b->s.renderfx = RF_BEAM | RF_TRANSLUCENT;
		b->s.frame = Q_clip((int)(size / 5.f + 0.5f), 1, 8);
		b->s.skinnum = 0xdcdddedf;
		VectorMA(at, c[i][0] * size, right, b->s.origin);
		VectorMA(b->s.origin, c[i][1] * size, up, b->s.origin);
		VectorMA(at, c[i + 1][0] * size, right, b->s.old_origin);
		VectorMA(b->s.old_origin, c[i + 1][1] * size, up, b->s.old_origin);
		VectorSet(b->mins, -8, -8, -8);
		VectorSet(b->maxs, 8, 8, 8);
		gi.linkentity(b);
	}
}

static int pr_wait(const cvar_t *v)
{
	return (int)(Q_clipf(v->value, 0.1f, 10.f) * HZ + 0.5f);
}

// Leave the draws of places, guns and shots alone.
static int pr_roll(int n)
{
	pr_seed ^= pr_seed << 13;
	pr_seed ^= pr_seed >> 17;
	pr_seed ^= pr_seed << 5;
	return pr_seed % n;
}

static void pr_play(pr_man_t *m, const pr_take_t *k)
{
	m->play = (int)practice_play->value;
	if (m->play < 0 || m->play > 3)
	{
		const int r = pr_roll(100);		// what people did in the 4 s before such a fight: 443 pickup games on cloud2
		m->play = r < 55 ? 0 : r < 80 ? 1 : r < 90 ? 2 : 3;
	}
	if (m->play == 1)
	{
		m->stop = m->lead;
		m->wait = 5 + pr_roll(16);
	}
	else if (m->play == 2)
	{
		m->wait = 20 + pr_roll(21);
		for (m->stop = PR_PRE - 1; m->stop > max(m->lead, PR_PRE - 20); m->stop--)
		{
			int j = PR_PRE - (pr_extra(m) ? k->n : PR_SHORT);
			while (j < PR_TICKS && !pr_line(&k->t[m->track][m->stop], &k->t[pr.m[0].track][j]))
				j++;
			if (j == PR_TICKS)
				break;
		}
	}
	else if (m->play == 3)
	{
		m->stop = PR_PRE;
		m->peek = 2 + pr_roll(3);
		m->wait = 5 + pr_roll(11);
	}
}

// The next place, everybody held there for `hold` frames
static void pr_next(int hold)
{
	pr.foes = pr_foes();
	for (int i = 0; i <= PR_FOES; i++)
	{
		edict_t *e = pr.m[i].e;
		memset(&pr.m[i], 0, sizeof(pr.m[i]));
		pr.m[i].e = e;
	}
	pr_draw();
	if (!pr_pick())
	{
		gi.dprintf("PRACTICE error {%s,\"why\":\"no usable spot\",\"map\":\"%s\",\"opponents\":%d}\n", pr_seat(), level.mapname, pr.foes);
		pr.phase = PRP_WAIT;
		pr_nspot = 0;
		return;
	}
	pr_marks(false);
	CleanLevel();
	for (int i = 0; i < MAX_CLIENTS; i++)
		botlib_noises.self_time[i] = botlib_noises.weapon_time[i] = botlib_noises.impact_time[i] = 0;
	team_round_going = 1;
	team_game_going = 1;
	team_round_countdown = 0;
	pr_rows();
	for (int i = 1; i <= pr.foes; i++)
		pr_play(&pr.m[i], &pr_take[pr.take]);
	for (int i = 0; i <= pr.foes; i++)
		pr_place(&pr.m[i], &pr_take[pr.take]);
	if (hold >= 12 * HZ / 10)
		pr_marks(true);
	pr.phase = PRP_READY;
	pr.hold = hold;
	pr.start = level.framenum;
	pr.open = pr.death_frame = pr.own = pr.fell = 0;
	pr.late = (pr.step == 6 || pr.step == 7) && pr_spot[pr.spot[0]].set != 2 && rand() % 10 < 7;
	pr.result[0] = 0;
	pr.intro &= hold > pr_wait(practice_ready);
	pr.n++;
}

// Held at the place. Lights, camera, action as in a normal round before the first fight, a short second before the others
static void pr_hold(void)
{
	const int left = pr.hold--;
	if (left == HZ)
		pr_marks(false);
	if (pr.intro && left == 40 * HZ / 10)
		gi.sound(&g_edicts[0], CHAN_VOICE | CHAN_NO_PHS_ADD, level.snd_lights, 1.0, ATTN_NONE, 0.0);
	else if (pr.intro && left == 20 * HZ / 10)
		gi.sound(&g_edicts[0], CHAN_VOICE | CHAN_NO_PHS_ADD, level.snd_camera, 1.0, ATTN_NONE, 0.0);
	// one frame of it makes the bots' code start a new round; always as long before the go, so that every fight begins alike for them
	lights_camera_action = left == min(pr_wait(practice_ready), HZ) ? 4 : 0;
	current_round_length = 10 * HZ;		// not an opening: those have their own reactions and lanes
	if (left > 0)
		return;
	for (int i = 1; i <= pr.foes; i++)
	{
		pr.m[i].health0 = pr.m[i].e->health;
		pr.m[i].their_shots = pr.m[0].e->client->resp.shotsTotal;
	}
	if (pr.intro)
		gi.sound(&g_edicts[0], CHAN_VOICE | CHAN_NO_PHS_ADD, level.snd_action, 1.0, ATTN_NONE, 0.0);
	else
		unicastSound(pr.m[0].e, gi.soundindex("misc/talk1.wav"), 1.0);
	lights_camera_action = 0;
	pr.phase = PRP_FIGHT;
	pr.start = level.framenum;
}

static float pr_minutes(void)
{
	return practice->value == 2 ? 0.f : pr_ranked() ? 3.f : practice_minutes->value;
}

static const char *pr_clock(int frames)
{
	return va("%.1f", (float)frames / HZ);
}

// practice_step 6 or 11: from a checkpoint, for M4 v M4 and sniper v sniper only. Who has earned it is the site's business
static int ga_first(void)
{
	const int n = (int)practice_step->value;
	if ((n == 6 || n == 11) && ga.steps >= n && pr_foes() == 1 && pr_pair())
		return n;
	if (n != 1)
		gi.dprintf("PRACTICE note {%s,\"why\":\"from the first step\",\"asked\":%d}\n", pr_seat(), n);
	return 1;
}

static void pr_begin(void)
{
	edict_t *me = pr.m[0].e;
	pr_man_t keep[1 + PR_MEN];
	const int tries = pr.tries + 1, s0 = pr.spot[0], cmds = pr.cmds;
	memcpy(keep, pr.m, sizeof(keep));
	memset(&pr, 0, sizeof(pr));
	memcpy(pr.m, keep, sizeof(keep));
	pr.tries = tries;
	pr.cmds = cmds;
	pr.spot[0] = s0;
	pr.spot[1] = pr.spot[2] = -1;
	pr.lives = 3;
	pr.step = pr.from = practice->value == 2 ? ga_first() : Q_clip((int)practice_step->value, 1, PR_STEPS);
	if (!ga_on())
	{
		pr_seed = (uint32_t)time(NULL) ^ (uint32_t)level.framenum;
		for (const char *s = practice_run->string; *s; s++)
			pr_seed = pr_seed * 33u + (unsigned char)*s;
		if (!pr_seed)
			pr_seed = 1;
	}
	pr.begun = level.framenum;
	teams[TEAM1].score = teams[TEAM2].score = 0;
	Q_strlcpy(pr.token, me->client->pers.aqtoken, sizeof(pr.token));
	const int mine = pr_gun_from(practice_weapon->string);
	const qboolean five = ga_on() && pr_foes() > 1;
	// Boards show the highest version only: two snipers got other places and twenty seconds, M4's runs still compare
	const int board = pr_ver + (!ga_on() && pr_pair() && pr_gun(false) == SNIPER_NUM);
	gi.dprintf("PRACTICE start {%s,\"token\":\"%s\",\"mode\":\"%s\",\"map\":\"%s\",\"spots\":%d,\"steps\":%d,\"weapon\":\"%s\",\"foe_weapon\":\"%s\",\"opponents\":%d,\"step\":%d,\"minutes\":%g,\"ranked\":%d,\"ladder\":%d%s}\n",
		pr_seat(), pr.token, practice->value == 2 ? "gauntlet" : "duel", level.mapname, board, ga_on() ? 2 : 3, five ? "usual" : mine ? practice_weapon->string : "mixed",
		five ? "usual" : !mine ? "mixed" : pr_gun_from(practice_foe_weapon->string) ? practice_foe_weapon->string : practice_weapon->string, pr_foes(), pr.step,
		pr_minutes(), five ? practice_ranked->value > 0 : pr_ranked(), ga_on() ? ga.version : 0, ga_on() ? "" : pr_layout == 2 ? ",\"layout\":2" : ",\"layout\":1");
}

static void pr_end(const char *why)
{
	char hit[16] = "null";
	if (ga_on())
		pr.n = pr.won + pr.lost + pr.both;		// without one that was broken off
	if (pr.nhit)
		Q_snprintf(hit, sizeof(hit), "%.2f", (float)pr.sumhit / pr.nhit / HZ);
	gi.dprintf("PRACTICE end {%s,\"token\":\"%s\",\"why\":\"%s\",\"time\":%s,\"span\":%s,\"fights\":%d,\"won\":%d,\"lost\":%d,\"both\":%d,\"void\":%d,\"fell\":%d,\"shots\":%d,\"hits\":%d,"
		"\"heads\":%d,\"first_hit\":%s,\"best_streak\":%d,\"step\":%d,\"beaten\":%d,\"top\":%d,\"deaths\":%d,\"draws\":%d,\"from\":%d}\n", pr_seat(), pr.token, why, pr_clock(pr.played), pr_clock(level.framenum - pr.begun),
		pr.n, pr.won, pr.lost, pr.both, pr.voids, pr.fell, pr.shots, pr.hits, pr.heads, hit, pr.best, pr.step, pr.high, pr.top, pr.deaths, pr.both, pr.from);
	if (ga_on())
		Q_snprintf(pr.result, sizeof(pr.result), "%s\n%d won, %d lost", pr.high > GA_STEPS ? va("Gauntlet passed +%d", pr.high - GA_STEPS) : pr.high == GA_STEPS ? "Gauntlet passed" : pr.high ? va("Step %d beaten", pr.high) : "No step beaten",
			pr.won, pr.lost);
	else
		Q_snprintf(pr.result, sizeof(pr.result), "%d won, %d lost\n%d hits of %d shots, %d heads", pr.won, pr.lost, pr.hits, pr.shots, pr.heads);
	pr_marks(false);
	team_round_going = team_game_going = team_round_countdown = lights_camera_action = holding_on_tie_check = 0;
	MakeAllLivePlayersObservers();
	pr.phase = PRP_END;
	pr.since = level.framenum;
}

static void pr_eye(const edict_t *me, const edict_t *foe)
{
	if (practice_log->value > 1 && !me->is_bot)		// for a test client without a picture: the angles to send so that it looks at him
	{
		vec3_t d, a;
		VectorSubtract(foe->s.origin, me->s.origin, d);
		d[2] -= me->viewheight - 4.f;
		vectoangles(d, a);
		gi.dprintf("PRACTICE eye %d %d %d %d %.0f %.0f\n", (short)(ANGLE2SHORT(a[PITCH]) - me->client->ps.pmove.delta_angles[PITCH]),
			(short)(ANGLE2SHORT(a[YAW]) - me->client->ps.pmove.delta_angles[YAW]), pr_sees(me, foe) && IS_ALIVE(foe), pr.m[0].dead, me->client->v_angle[YAW], a[YAW]);
	}
}

// Reads everybody's shots, hits and sight once a frame
static void pr_watch(void)
{
	for (int i = 0; i <= pr.foes; i++)
	{
		pr_man_t *m = &pr.m[i];
		edict_t *e = m->e;
		m->moved += VectorDistance(e->s.origin, m->last);
		VectorCopy(e->s.origin, m->last);
		if (m->ntrail < (pr_extra(m) ? PR_TRAIL : PR_TRAIL_SHORT))
		{
			VectorCopy(e->s.origin, m->trail[m->ntrail]);
			m->ntrail++;
		}
		if (!m->shot && e->client->resp.shotsTotal > m->shots0)
			m->shot = level.framenum;
		if (!m->hit && e->client->resp.hitsTotal > m->hits0)
			m->hit = level.framenum;
		if (i && !m->dead && !pr.m[0].dead && pr_sees(pr.m[0].e, e))
		{
			m->sight = m->sight ? m->sight : level.framenum;
			m->unseen = 0;
			m->hold = HZ / 2 + rand() % (HZ / 2 + 1);
			VectorCopy(pr.m[0].e->s.origin, m->seen_at);
			VectorCopy(e->s.origin, pr.m[0].seen_at);
			m->saw = m->ntrail - 1;
			pr.m[0].saw = pr.m[0].ntrail - 1;
		}
		else if (i)
			m->unseen++;
		if (m->sight && !pr.open)
			pr.open = m->sight;
	}
	const edict_t *me = pr.m[0].e, *foe = pr.m[1].dead && pr.foes > 1 ? pr.m[2].e : pr.m[1].e;
	if (practice_log->value > 2)
		for (int i = 0; i <= pr.foes; i++)
		{
			const edict_t *e = pr.m[i].e;
			gi.dprintf("PRACTICE tick %d %d %d %.0f %.0f %.0f yaw %.0f sees %d knows %d loose %d away %d nav %d stuck %d ws %d rds %d shots %d hp %d\n", pr.n, level.framenum - pr.start, i, e->s.origin[0], e->s.origin[1],
				e->s.origin[2], e->client->v_angle[YAW], i ? pr.m[i].unseen == 0 : 0, e->bot.see_enemies, pr.m[i].loose, pr.m[i].unseen, max(pr.m[i].nav - level.framenum, 0), pr.m[i].stuck, e->client->weaponstate,
				pr_rounds(e->client), e->client->resp.shotsTotal - pr.m[i].shots0, e->health);
		}
	pr_eye(me, foe);
}

static const char *pr_since(int frame)
{
	return frame && pr.open ? va("%.1f", (float)(frame - pr.open) / HZ) : "null";
}

// Floor all the way from one to the other, over steps, with no drop and no gap
static qboolean pr_floored(const vec3_t from, const vec3_t to)
{
	const float dx = to[0] - from[0], dy = to[1] - from[1], len = hypotf(dx, dy);
	float z = from[2] - 24.f;
	for (float at = 12.f; at < len; at += 12.f)
		for (int side = 0; side < 3; side++)
		{
			const float off = side == 2 ? -18.f : 18.f * side;		// past a corner that stands in the line
			const vec3_t a = { from[0] + (dx * at - dy * off) / len, from[1] + (dy * at + dx * off) / len, z + 20.f }, b = { a[0], a[1], z - 40.f };
			const trace_t tr = gi.trace(a, NULL, NULL, b, NULL, PR_BRUSH);
			if (tr.startsolid)
				continue;
			if (tr.fraction == 1.f)
				return false;
			z = tr.endpos[2];
			break;
		}
	return fabsf(to[2] - 24.f - z) < 40.f;
}

// One can walk straight to it, or to a point beside it past a corner: then that is where to go. He slides along what he touches
static qboolean pr_walkable(const vec3_t from, vec3_t to)
{
	const vec3_t lo = { -4, -4, -6 }, hi = { 4, 4, 30 };
	const float dx = to[0] - from[0], dy = to[1] - from[1], len = max(hypotf(dx, dy), 1.f);
	for (int side = 0; side < 3; side++)
	{
		const float off = side == 2 ? -20.f : 20.f * side;
		vec3_t b = { to[0] - dy / len * off, to[1] + dx / len * off, to[2] + 1.f };
		if (gi.trace(from, lo, hi, b, NULL, PR_BRUSH).fraction == 1.f && pr_floored(from, b))
		{
			VectorCopy(b, to);
			return true;
		}
	}
	return false;
}

static void pr_settle(qboolean timeout)
{
	pr_man_t *me = &pr.m[0];
	const gclient_t *c = me->e->client;
	int down = 0;
	for (int i = 1; i <= pr.foes; i++)
		down += pr.m[i].dead;
	const qboolean won = down == pr.foes, lost = me->dead;
	const char *res = timeout ? "void" : won && lost ? "both" : lost ? (pr.own ? "fell" : "lost") : pr.fell ? "slip" : "won";
	const int shots = c->resp.shotsTotal - me->shots0, heads = pr_heads(me->e) - me->heads0, hits = min(c->resp.hitsTotal - me->hits0, shots);
	int fshots = 0, fhits = 0, fshot = 0;
	for (int i = 1; i <= pr.foes; i++)
	{
		const client_respawn_t *r = &pr.m[i].e->client->resp;
		fshots += r->shotsTotal - pr.m[i].shots0;
		fhits += r->hitsTotal - pr.m[i].hits0;
		if (pr.m[i].shot && (!fshot || pr.m[i].shot < fshot))
			fshot = pr.m[i].shot;
	}
	fhits = min(fhits, fshots);
	pr.shots += shots;
	pr.hits += hits;
	pr.heads += heads;
	if (me->hit && pr.open && me->hit >= pr.open)
	{
		pr.sumhit += me->hit - pr.open;
		pr.nhit++;
	}
	char open[16], shot[16], hit[16], bshot[16];
	Q_strlcpy(open, pr.open ? pr_clock(pr.open - pr.start) : "null", sizeof(open));
	Q_strlcpy(shot, pr_since(me->shot), sizeof(shot));
	Q_strlcpy(hit, pr_since(me->hit), sizeof(hit));
	Q_strlcpy(bshot, pr_since(fshot), sizeof(bshot));
	const int step = pr.step;
	if (!strcmp(res, "won"))
	{
		pr.won++;
		pr.streak++;
		pr.best = max(pr.best, pr.streak);
	}
	else if (lost && !won)
	{
		pr.lost++;
		pr.deaths++;
		pr.streak = 0;
		pr.falls += pr.own;
	}
	else if (won)
		pr.both++;
	else
		pr.voids++;
	gi.dprintf("PRACTICE fight {%s,\"n\":%d,\"spot\":%d,\"take\":%d,\"side\":%d,\"gun\":%d,\"foe_gun\":%d,\"step\":%d,\"res\":\"%s\",\"time\":%s,\"open\":%s,\"shot\":%s,"
		"\"hit\":%s,\"shots\":%d,\"hits\":%d,\"heads\":%d,\"health\":%d,\"foe_shot\":%s,\"foe_shots\":%d,\"foe_hits\":%d,\"play\":%d,\"wait\":%d,\"lead\":%d}\n", pr_seat(), pr.n, pr.spot[0],
		pr.take - pr_spot[pr.spot[0]].first, pr.side, me->gun, pr.m[1].gun, step, res, pr_clock((pr.death_frame ? pr.death_frame : level.framenum) - pr.start),
		open, shot, hit, shots, hits, heads, lost ? 0 : me->e->health, bshot, fshots, fhits, pr.m[1].play, pr.m[1].wait, PR_PRE - me->lead);
	if (practice_log->value)
	{
		const pr_pt_t *a = &pr_take[pr.take].t[0][PR_PRE], *b = &pr_take[pr.take].t[1][PR_PRE];
		const vec3_t pa = { a->p[0], a->p[1], a->p[2] }, pb = { b->p[0], b->p[1], b->p[2] };
		gi.dprintf("PRACTICE walk {\"n\":%d,\"walk\":%d}\n", pr.n, pr_floored(pa, pb) && pr_floored(pb, pa));
		for (int i = 0; i <= pr.foes; i++)
			gi.dprintf("PRACTICE man {\"n\":%d,\"who\":%d,\"lead\":%d,\"moved\":%.0f,\"dead\":%d,\"mod\":%d,\"unseen\":%d,\"at\":[%.0f,%.0f,%.0f]}\n", pr.n, i, pr.m[i].lead - (PR_PRE - pr_take[pr.take].n),
				pr.m[i].moved, pr.m[i].dead, pr.m[i].died, pr.m[i].unseen, pr.m[i].last[0], pr.m[i].last[1], pr.m[i].last[2]);
	}
	teams[TEAM1].score = pr.won;
	teams[TEAM2].score = pr.lost;
	if (!me->e->is_bot && practice->value == 1)
	{
		const int left = pr_minutes() > 0 ? (int)(pr_minutes() * 60) - pr.played / HZ : 0;
		gi.cprintf(me->e, PRINT_HIGH, left > 0 ? "%d won, %d lost, %d:%02d left\n" : "%d won, %d lost\n", pr.won, pr.lost, left / 60, left % 60);
	}
}

// In player_die, at the first call for a death
void PRACTICE_Death(edict_t *self, edict_t *attacker)
{
	pr_man_t *m = pr_man(self);
	if (!m || pr.phase != PRP_FIGHT || m->dead || self->client->resp.team == NOTEAM)
		return;
	m->dead = true;
	m->died = (meansOfDeath & ~MOD_FRIENDLY_FIRE) + 1;
	const edict_t *by = attacker && attacker->client && attacker != self ? attacker : self->client->attacker;	// a fall after a hit is the shooter's
	if (m == pr.m)
		pr.own = !by || by == self;
	else if (!by || by == self)
		pr.fell = 1;
	pr.death_frame = level.framenum;
}

// practice_code: whose seat it is. Empty = anybody's (a server at home); one no client can send, such as "-" = nobody's yet.
// Who has been let in keeps the right to the seat when the setting changes
static qboolean pr_known(const edict_t *e)
{
	static char seated[sizeof(pr.token)];
	const char *code = e->client->pers.aqtoken;
	if (!practice_code->string[0])
		return true;
	if (!code[0] || (strcmp(code, practice_code->string) && strcmp(code, seated)))
		return false;
	Q_strlcpy(seated, code, sizeof(seated));
	return true;
}

// Every way to a side goes through JoinTeam: the bots', and the one person's own
qboolean PRACTICE_MayJoin(edict_t *ent, int team)
{
	if (ent->is_bot || team == NOTEAM || (ent == pr.m[0].e && team == TEAM1))
		return true;
	if (!practice_code || !pr_known(ent))
		gi.centerprintf(ent, "This server is somebody's own.\nYou can watch.");
	return false;
}

// The newest of them: who comes back after a torn connection must not wait until the server gives up on their old one
static edict_t *pr_find(void)
{
	edict_t *best = NULL;
	for (int i = 1; i <= game.maxclients; i++)
	{
		edict_t *e = &g_edicts[i];
		if (e->inuse && e->client && e->client->pers.connected && !e->is_bot && !e->client->pers.mvdspec && pr_known(e)
			&& (!best || e->client->resp.enterframe > best->client->resp.enterframe))
			best = e;
	}
	return best;
}

// A run begins: with lights, camera, action at the first place, or after a count
static void pr_start(int count)
{
	if (practice_lca->value)
	{
		pr_begin();
		pr.intro = true;
		pr_next(4 * HZ);
		return;
	}
	pr.phase = PRP_COUNT;
	pr.since = level.framenum + count;
}

static int pr_void(void)
{
	const int wait = max(pr.m[1].wait, pr.m[2].wait);		// what he waits at first is no time to fight in
	return (pr.m[0].gun == SNIPER_NUM && pr.m[1].gun == SNIPER_NUM ? PR_VOID_SNIPER : PR_VOID) + wait + pr_extra(pr.m);
}

static void pr_result(qboolean won)
{
	const pr_man_t *me = &pr.m[0];
	int left = 0;
	for (int i = 1; i <= pr.foes; i++)
		left += pr.m[i].dead ? 0 : pr.m[i].e->health;
	if (won && me->dead)
		Q_strlcpy(pr.result, "Both down", sizeof(pr.result));
	else if (won)
		Q_snprintf(pr.result, sizeof(pr.result), "%s\nYou have %d health left", pr.fell ? "The bot fell" : "Won", max(me->e->health, 0));
	else
		Q_snprintf(pr.result, sizeof(pr.result), "%s\nThe bot has %d health left", pr.own ? "You fell" : "Lost", left);
}

static void pr_line_of(char *to, size_t size, int y, const char *text)
{
	Q_strlcat(to, va("xv 0 yv %d cstring \"%s\" ", y, text), size);
}

// from the upper edge: clear of the place where the other one appears, whatever the size of the screen
static void pr_line_top(char *to, size_t size, int y, const char *text)
{
	Q_strlcat(to, va("xv 0 yt %d cstring \"%s\" ", y, text), size);
}

static void ga_text(char *now, size_t size);

// In G_SetStats: the mode's own lines. They go by the layout, as centre prints wait for one another
qboolean PRACTICE_Text(edict_t *ent)
{
	static char shown[sizeof(pr.text)];
	char now[sizeof(pr.text)] = "", guns[64];
	if (ent != pr.m[0].e || ent->is_bot || ent->client->layout != LAYOUT_NONE)
	{
		if (ent == pr.m[0].e)
			shown[0] = 0;
		return false;
	}
	switch (pr.phase)
	{
	case PRP_COUNT:
		pr_line_top(now, sizeof(now), 60, va("%d", (pr.since - level.framenum + HZ - 1) / HZ));
		break;
	case PRP_READY:
		if (pr.intro)
			pr_line_top(now, sizeof(now), 48, pr.hold >= 2 * HZ ? "LIGHTS..." : "CAMERA...");
		Q_snprintf(guns, sizeof(guns), "%s vs %s", pr_gun_name(pr.m[0].gun), pr_gun_name(pr.m[1].gun));
		pr_line_top(now, sizeof(now), 60, guns);
		break;
	case PRP_ROUNDS:
		ga_text(now, sizeof(now));
		break;
	case PRP_FIGHT:
	case PRP_GAP:
	case PRP_END:
	{
		if (pr.phase == PRP_FIGHT && pr.intro && level.framenum - pr.start < HZ)
			pr_line_top(now, sizeof(now), 48, "ACTION!");
		char copy[sizeof(pr.result)], *p = copy;
		Q_strlcpy(copy, pr.result, sizeof(copy));
		for (int y = 48; p && *p; y += 12)
		{
			char *end = strchr(p, '\n');
			if (end)
				*end++ = 0;
			pr_line_top(now, sizeof(now), y, p);
			p = end;
		}
		if (pr.phase == PRP_END)
			pr_line_of(now, sizeof(now), 140, "Press fire to go again");
		break;
	}
	default:
		break;
	}
	if (!now[0])
	{
		shown[0] = 0;
		return false;
	}
	if (strcmp(now, shown) || level.framenum % (3 * HZ) == 0)
	{
		Q_strlcpy(shown, now, sizeof(shown));
		gi.WriteByte(svc_layout);
		gi.WriteString(now);
		gi.unicast(ent, true);
	}
	return true;
}

// In ClientThink: nobody moves or shoots before the go. Without prediction the client keeps the view free and smooth
void PRACTICE_Hold(edict_t *ent, usercmd_t *ucmd)
{
	pr_man_t *m = pr_man(ent);
	if (m == pr.m && !ent->is_bot)
	{
		pr.cmds++;
		pr.cmd_frame = level.framenum;
	}
	if (m && pr.phase == PRP_READY)
	{
		m->still = true;
		VectorClear(ent->velocity);
		ucmd->forwardmove = ucmd->sidemove = ucmd->upmove = 0;
		ucmd->buttons &= ~BUTTON_ATTACK;
		ent->client->ps.pmove.pm_flags |= PMF_NO_PREDICTION;
	}
	else if (m && m->still)
	{
		m->still = false;
		ent->client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;
	}
}

static qboolean pr_ready(void)
{
	static const char *names[] = { "Rival", "Rival 2" };
	pr_man_t *m = pr.m;
	const int foes = pr_foes();
	if (level.framenum < 20 || !pr_nspot)
		return false;
	for (int i = 0; i <= foes; i++)
	{
		if (m[i].e && m[i].e->inuse && m[i].e->client->resp.team == (i ? TEAM2 : TEAM1))
			continue;
		if (i || practice_self->value)
		{
			m[i].e = NULL;
			if (level.framenum % 5)		// one bot at a time
				return false;
			m[i].e = BOTLIB_SpawnBot(i ? TEAM2 : TEAM1, INVALID, (char *)(i ? names[i - 1] : "Tester"), NULL);
			return false;
		}
		if ((m[0].e = pr_find()))
		{
			pr.cmds = 0;
			m[0].e->client->pers.menu_shown = true;
			JoinTeam(m[0].e, TEAM1, 1);
			m[0].e->client->layout = LAYOUT_NONE;
		}
		return false;
	}
	return true;
}

// ---- the gauntlet

static int ga_persona(const char *id)
{
	const int p = BOTLIB_PERSONA_Find(id);
	if (!p)
		gi.dprintf("PRACTICE error {%s,\"why\":\"no such bot\",\"bot\":\"%s\"}\n", pr_seat(), id);
	return p;
}

static ga_step_t *ga_step(int n)
{
	return &ga.step[min(n, GA_STEPS + 1) - 1];
}

static float ga_level(int n)
{
	return ga_step(n)->level + max(0, n - GA_STEPS - 1) * ga.over_level;
}

static int ga_strength(int n)
{
	return n > GA_STEPS ? 100 + (n - GA_STEPS) * ga.over : ga_step(n)->strength;
}

// The list of this mode and weapon from the ladder file; its form is told in the file itself
static void ga_load(qboolean sniper)
{
	char line[1024], a[64], b[64], c[64], list[64];
	const qboolean five = pr_foes() > 1;
	ga_step_t *s = NULL;
	qboolean mine = false;
	memset(&ga, 0, sizeof(ga));
	ga.mate_level = 7.f;
	Q_snprintf(list, sizeof(list), "%s %s", five ? "5v5" : "1v1", five ? "usual" : sniper ? "sniper" : "m4");
	FILE *f = practice_ladder->string[0] ? fopen(practice_ladder->string, "r") : NULL;
	while (f && fgets(line, sizeof(line), f))
	{
		int n, str;
		float l;
		if (sscanf(line, "ladder %d", &n) == 1)
			ga.version = n;
		else if (sscanf(line, "list %63s %63s", a, b) == 2)
			mine = !strcmp(va("%s %s", a, b), list);
		else if (sscanf(line, "pairs %63s", a) == 1)
		{
			if (Q_stricmp(a, level.mapname))
				continue;
			ga.pairs = 0;
			for (char *p = strstr(line, a) + strlen(a); ga.pairs < GA_PAIRS && sscanf(p, " %d:%d%n", &ga.pair[ga.pairs][0], &ga.pair[ga.pairs][1], &n) == 2; p += n)
				ga.pairs++;
		}
		else if (!mine)
			continue;
		else if (sscanf(line, "step %d %d %63s %63s %f", &n, &str, a, b, &l) == 5 && n == ga.steps + 1 && n <= GA_STEPS)
		{
			s = &ga.step[ga.steps++];
			s->strength = str;
			s->level = l;
			s->mates = ga.mate_level;
			Q_strlcpy(s->type, b, sizeof(s->type));
			s->man[0].persona = ga_persona(a);
		}
		else if (sscanf(line, "over %d %f", &n, &l) == 2)
		{
			ga.over = n;
			ga.over_level = l;
		}
		else if (sscanf(line, "boss %63s %63s %63s %f", c, a, b, &l) == 4)
		{
			s = &ga.step[GA_STEPS];
			s->level = l;
			s->mates = ga.mate_level;
			Q_strlcpy(s->type, b, sizeof(s->type));
			Q_strlcpy(ga.boss, c, sizeof(ga.boss));
			s->man[0].persona = ga_persona(a);
		}
		else if (sscanf(line, "man %63s %63s", a, b) == 2 && s && s->n < PR_MEN)
		{
			s->man[s->n].persona = ga_persona(a);
			s->man[s->n++].gun = pr_gun_of(b);
		}
		else if (sscanf(line, "mates %f", &l) == 1)
			*(s ? &s->mates : &ga.mate_level) = l;
		else if (sscanf(line, "mate %63s %63s", a, b) == 2 && ga.mates < PR_MEN - 1)
		{
			ga.mate[ga.mates].persona = ga_persona(a);
			ga.mate[ga.mates++].gun = pr_gun_of(b);
		}
	}
	if (f)
		fclose(f);
	for (int i = 0; i <= GA_STEPS; i++)
	{
		for (char *p = ga.step[i].type; *p; p++)
			*p = *p == '_' ? ' ' : *p;
		for (int k = 0; k < (five ? PR_MEN : 1); k++)
			if (!ga.step[i].man[k].persona)
				ga.steps = 0;
	}
	for (char *p = ga.boss; *p; p++)
		*p = *p == '_' ? ' ' : *p;
	if (ga.steps < GA_STEPS || (five && ga.mates < PR_MEN - 1))
	{
		gi.dprintf("PRACTICE error {%s,\"why\":\"no ladder\",\"list\":\"%s\",\"file\":\"%s\",\"steps\":%d}\n", pr_seat(), list, practice_ladder->string, ga.steps);
		ga.steps = 0;
	}
	ga_list[sniper] = ga;
}

static void ga_row(float level, pr_step_t *to)
{
	level = Q_clipf(level, -4.f, PR_STEPS);		// under 1 on along the first two steps
	const int i = Q_clip((int)level, 1, PR_STEPS - 1) - 1;
	const float *a = (const float *)&pr_steps[i], *b = (const float *)&pr_steps[i + 1];
	float *o = (float *)to;
	for (size_t k = 0; k < sizeof(*to) / sizeof(float); k++)
		o[k] = a[k] + (b[k] - a[k]) * (level - 1 - i);
	to->crouch = max(to->crouch, 0.f);
	to->recoil = max(to->recoil, 0.f);
	if (level < 8.f)
		to->h_react = to->h_turn = to->h_err = to->h_recoil = to->h_head = 0;
}

// A seat gets a player: who stays in the game is another one from the next spawn on. Nothing of the one before may be left
static void ga_take(edict_t *e, ga_man_t who, float level, const char *name)
{
	const int i = e - g_edicts;
	const bot_persona_t *p = BOTLIB_PERSONA_Get(who.persona);
	if (!p)
		return;
	name = name ? name : p->name;
	const qboolean other = ga_seat[i].persona != who.persona || strcmp(e->client->pers.netname, name);
	ga_seat[i].persona = who.persona;
	ga_seat[i].gun = who.gun;
	ga_seat[i].level = level;
	ga_row(level, &ga_seat[i].row);
	if (other)
	{
		char info[MAX_INFO_STRING];
		BOTLIB_ClearSeat(e);
		e->bot.skill.persona = who.persona;
		e->bot.skill.persona_keep = true;
		memset(e->bot.skill.persona_jitter, 0, sizeof(e->bot.skill.persona_jitter));	// everybody meets the same one
		Q_strlcpy(info, e->client->pers.userinfo, sizeof(info));
		Info_SetValueForKey(info, "name", name);
		e->client->pers.netname[0] = 0;		// no word about a new name
		ClientUserinfoChanged(e, info);
	}
	BOTLIB_SKILL_Init(e);
}

// "id:level id:level ...", tests: in turn. s5 for an id: the men of step 5
static qboolean ga_named(const char *list, int n, int man, ga_man_t *who, float *level)
{
	char id[64];
	int len, all = 0;
	for (const char *p = list; sscanf(p, " %63[^: ]:%f%n", id, level, &len) == 2; p += len)
		all++;
	n = all ? n % all : 0;
	for (const char *p = list; all && sscanf(p, " %63[^: ]:%f%n", id, level, &len) == 2; p += len)
		if (!n--)
		{
			if (id[0] != 's')
				return (who->persona = ga_persona(id)) != 0;
			*who = ga_step(Q_clip(atoi(id + 1), 1, GA_STEPS))->man[man];
			return true;
		}
	return false;
}

// practice_mates: tests, the mates' level round by round
static float ga_mates(const ga_step_t *s)
{
	float l;
	int len, all = 0;
	for (const char *p = practice_mates->string; sscanf(p, " %f%n", &l, &len) == 1; p += len)
		all++;
	int n = all ? (pr.n - 1) % all : 0;
	for (const char *p = practice_mates->string; all && sscanf(p, " %f%n", &l, &len) == 1; p += len)
		if (!n--)
			return l;
	return s->mates;
}

static const char *ga_his_gun(void)
{
	return practice_foe_weapon->string[0] ? practice_foe_weapon->string : practice_weapon->string;
}

static void ga_lists(void)
{
	const char *his = ga_his_gun();
	const qboolean any = !Q_stricmp(his, "both") || !Q_stricmp(his, "mixed"), sniper = pr_foes() == 1 && (any || pr_gun_of(his) == SNIPER_NUM);
	if (sniper)
		ga_load(true);
	if (!sniper || (any && ga.steps))
		ga_load(false);
}

static edict_t *ga_bot(int team, int persona)
{
	bot_persona_joining = persona;
	edict_t *e = BOTLIB_SpawnBot(team, INVALID, NULL, NULL);
	bot_persona_joining = 0;
	if (e)
		memset(&ga_seat[e - g_edicts], 0, sizeof(ga_seat[0]));
	return e;
}

static qboolean ga_there(const edict_t *e, int team)
{
	return e && e->inuse && e->client->resp.team == team;
}

// Everybody has his seat, and the person is really in the game
static qboolean ga_ready(void)
{
	pr_man_t *m = pr.m;
	if (level.framenum < 20 || !ga.steps)
		return false;
	for (int i = 1; i <= pr_foes(); i++)
		if (!ga_there(m[i].e, TEAM2))
		{
			if (level.framenum % 5 == 0)		// one bot at a time
				m[i].e = ga_bot(TEAM2, ga.step[0].man[i - 1].persona);
			return false;
		}
	for (int i = 0; i < (pr_foes() > 1 ? PR_MEN - 1 : 0); i++)
		if (!ga_there(ga_mate[i], TEAM1))
		{
			if (level.framenum % 5 == 0)
				ga_mate[i] = ga_bot(TEAM1, ga.mate[i].persona);
			return false;
		}
	if (ga_there(m[0].e, TEAM1))
		return m[0].e->is_bot || (pr.cmds > 5 && level.framenum - pr.cmd_frame <= HZ / 5
			&& (m[0].e->client->layout != LAYOUT_MENU || level.framenum - pr.since > 15 * HZ));	// five a side: he chooses his weapon first
	if (practice_self->value)
	{
		ga_man_t who = { 0 };
		float l;
		if (level.framenum % 5 == 0 && ga_named(practice_self_bot->string, 0, 0, &who, &l))
			m[0].e = ga_bot(TEAM1, who.persona);
		return false;
	}
	if ((m[0].e = pr_find()))
	{
		pr.cmds = 0;
		pr.since = level.framenum;
		m[0].e->client->pers.menu_shown = true;
		JoinTeam(m[0].e, TEAM1, 1);
		m[0].e->client->layout = LAYOUT_NONE;
		if (pr_foes() > 1)
		{
			if (!m[0].e->client->pers.chosenWeapon)
				m[0].e->client->pers.chosenWeapon = GET_ITEM(M4_NUM);
			if (!m[0].e->client->pers.chosenItem)
				m[0].e->client->pers.chosenItem = GET_ITEM(KEV_NUM);
			OpenWeaponMenu(m[0].e);
		}
	}
	return false;
}

// Who and what comes next is told for a few seconds, then the game's own round begins
static void ga_next(int wait)
{
	pr.n++;
	pr.out = 0;
	pr.m[0].gun = pr_foes() > 1 ? 0 : pr_gun_from(practice_weapon->string);
	pr.m[1].gun = pr_foes() > 1 ? 0 : pr_gun_from(ga_his_gun());
	ga = ga_list[pr.m[1].gun == SNIPER_NUM];
	team_round_going = lights_camera_action = holding_on_tie_check = 0;
	team_round_countdown = min(wait, 40);		// from 41 up the game has its own words for it
}

// In SpawnPlayers: the same start for everybody at a step, another one after a loss
void PRACTICE_Spawns(edict_t **spawns, edict_t **all, int num)
{
	if (!ga_on() || pr.phase != PRP_ROUNDS || num < 2)
		return;
	if (!ga.pairs)		// without a list: each spawn and the one farthest from it, as the game itself would pair them
		for (int i = 0; i < num && ga.pairs < GA_PAIRS; i++)
		{
			int far = -1;
			float best = 0;
			for (int k = 0; k < num; k++)
			{
				const float d = VectorDistance(all[i]->s.origin, all[k]->s.origin);
				if (d > best && !BOTLIB_SpawnTrapped(all[k]->s.origin))
				{
					best = d;
					far = k;
				}
			}
			if (far < 0 || BOTLIB_SpawnTrapped(all[i]->s.origin))
				continue;
			qboolean had = false;
			for (int k = 0; k < ga.pairs; k++)
				had |= ga.pair[k][0] == far && ga.pair[k][1] == i;
			if (had)
				continue;
			ga.pair[ga.pairs][0] = i;
			ga.pair[ga.pairs++][1] = far;
		}
	if (ga.pairs)
	{
		pr.pair = (practice_sweep->value ? rand() : (pr.step - 1) * 2 + (pr.again & 1)) % ga.pairs;
		pr.flip = practice_sweep->value ? rand() & 1 : 0;
		const int *p = ga.pair[pr.pair];
		if (max(p[0], p[1]) < num && min(p[0], p[1]) >= 0)
		{
			spawns[0] = all[p[pr.flip]];
			spawns[1] = all[p[!pr.flip]];
		}
	}
	const ga_step_t *s = ga_step(pr.step);
	for (int i = 1; i <= pr_foes(); i++)
	{
		ga_man_t who = s->man[i - 1];
		float l = ga_level(pr.step);
		if (pr_foes() == 1)
			who.gun = pr.m[1].gun;
		const qboolean test = ga_named(practice_foe_bot->string, pr.n - 1, i - 1, &who, &l);
		if (ga_there(pr.m[i].e, TEAM2))
			ga_take(pr.m[i].e, who, l, i == 1 && pr.step > GA_STEPS && !test ? ga.boss : NULL);
	}
	for (int i = 0; i < ga.mates && pr_foes() > 1; i++)
		if (ga_there(ga_mate[i], TEAM1))
			ga_take(ga_mate[i], ga.mate[i], ga_mates(s), NULL);
	if (pr.m[0].e->is_bot)
	{
		ga_man_t who = { 0, pr_foes() > 1 ? M4_NUM : pr.m[0].gun };
		float l;
		if (ga_named(practice_self_bot->string, 0, 0, &who, &l))
			ga_take(pr.m[0].e, who, l, NULL);
	}
	pr.m[0].shots0 = pr.m[0].e->client->resp.shotsTotal;
	pr.m[0].hits0 = pr.m[0].e->client->resp.hitsTotal;
	pr.m[0].heads0 = pr_heads(pr.m[0].e);
}

// In WonGame
void PRACTICE_Won(int winner)
{
	if (!ga_on() || pr.phase != PRP_ROUNDS || pr.over)
		return;
	const edict_t *me = pr.m[0].e;
	const int step = pr.step, shots = me->client->resp.shotsTotal - pr.m[0].shots0, hits = min(me->client->resp.hitsTotal - pr.m[0].hits0, shots),
		heads = pr_heads(me) - pr.m[0].heads0, health = IS_ALIVE(me) && me->solid != SOLID_NOT ? max(me->health, 0) : 0;
	const qboolean won = winner == TEAM1, lost = winner == TEAM2, test = practice_foe_bot->string[0] != 0;
	const qboolean free = !won && !lost && !pr.drawn;
	const char *note = "";
	pr.played += current_round_length;
	pr.shots += shots;
	pr.hits += hits;
	pr.heads += heads;
	if (won)
	{
		pr.won++;
		pr.streak++;
		pr.best = max(pr.best, pr.streak);
		if (pr.streak % 3 == 0 && pr.lives < 3)
		{
			pr.lives = 3;
			note = "All three lives back";
		}
		pr.high = max(pr.high, step);
		pr.top = max(0, pr.high - GA_STEPS);
		note = step == GA_STEPS ? "You have passed the Gauntlet!" : step == (int)practice_best->value + 1 && step > 1 ? "Further than ever before" :
			step == 10 ? "Ten beaten. From here on it gets hard" : note;
		pr.step += !test;
		pr.again = 0;
		pr.drawn = false;
	}
	else
	{
		pr.lost += !free;		// what cost a life
		pr.both += free;
		pr.deaths += lost;
		if (!free)
			pr.lives -= !test;
		if (lost)
			pr.streak = 0;
		else
		{
			pr.drawn = true;
			note = free ? "This one is free, play it again" : "";
		}
		pr.again++;
	}
	Q_snprintf(pr.result, sizeof(pr.result), "%s%s%s", won ? "Won" : lost ? "Lost" : "Draw", note[0] ? "\n" : "", note);
	gi.dprintf("PRACTICE round {%s,\"n\":%d,\"step\":%d,\"res\":\"%s\",\"free\":%d,\"time\":%s,\"health\":%d,\"lives\":%d,\"shots\":%d,\"hits\":%d,\"heads\":%d}\n",
		pr_seat(), pr.n, step, won ? "won" : lost ? "lost" : "draw", free, pr_clock(current_round_length), health, pr.lives, shots, hits, heads);
	if (practice_log->value)
	{
		const bot_persona_t *p = BOTLIB_PERSONA_Get(ga_seat[pr.m[1].e - g_edicts].persona);
		int left[2] = { 0, 0 };
		for (int i = 1; i <= game.maxclients; i++)
		{
			const edict_t *e = &g_edicts[i];
			if (e->inuse && IS_ALIVE(e) && e->solid != SOLID_NOT && e->client->resp.team >= TEAM1 && e->client->resp.team <= TEAM2)
				left[e->client->resp.team - TEAM1]++;
		}
		gi.dprintf("PRACTICE pair {\"n\":%d,\"foe\":\"%s\",\"level\":%.2f,\"pair\":%d,\"a\":%d,\"b\":%d,\"flip\":%d,\"mates\":%.2f,\"alive\":[%d,%d],\"out\":%s,\"quiet\":%d,\"gun\":%d,\"foe_gun\":%d}\n", pr.n, p ? p->id : "", ga_seat[pr.m[1].e - g_edicts].level,
			pr.pair, ga.pair[pr.pair][0], ga.pair[pr.pair][1], pr.flip, pr_foes() > 1 && ga_mate[0] ? ga_seat[ga_mate[0] - g_edicts].level : 0.f, left[0], left[1],
			pr.out ? pr_clock(pr.out) : "null", (level.framenum - ga_seen) / HZ, pr.m[0].gun, pr.m[1].gun);
	}
	pr.cut = true;
	if (pr.lives <= 0)
		pr.over = level.framenum + 3 * HZ;
}

static void ga_text(char *now, size_t size)
{
	char guns[64] = "", res[sizeof(pr.result)], *note;
	if (team_round_going)
		return;
	if (pr.result[0] && !lights_camera_action)
	{
		Q_strlcpy(res, pr.result, sizeof(res));
		if ((note = strchr(res, '\n')))
			*note++ = 0;
		pr_line_of(now, size, 68, res);
		if (note)
			pr_line_of(now, size, 80, note);
	}
	if (pr.over)
		return;
	const ga_step_t *s = ga_step(pr.step);
	const bot_persona_t *p = BOTLIB_PERSONA_Get(s->man[0].persona);
	if (pr_foes() == 1)
		Q_snprintf(guns, sizeof(guns), "    %s vs %s", pr_gun_name(pr.m[0].gun), pr_gun_name(pr.m[1].gun));
	pr_line_of(now, size, 148, va("%s%s", pr.step > GA_STEPS ? va("Overtime %d", pr.step - GA_STEPS) : va("Step %d of %d", pr.step, GA_STEPS), guns));
	const char *who = pr.step > GA_STEPS ? ga.boss : p ? p->name : "";
	pr_line_of(now, size, 160, pr_foes() > 1 ? va("Against %s's team    Strength %d%%", who, ga_strength(pr.step)) : va("%s    %s    Strength %d%%", who, s->type, ga_strength(pr.step)));
	pr_line_of(now, size, 172, va("Lives %d", pr.lives));
}

// True: no rounds now
// the node he goes to (ga_node), and those he was at in vain
static struct {
	int to, n, been[8], begun, still, loose, last;	// still, loose: since when he stands, until when he goes his own way
	vec3_t at, from, here;
} ga_way;

static qboolean ga_frame(void)
{
	edict_t *me = pr.m[0].e;
	if (pr.phase != PRP_ROUNDS)
	{
		pr.phase = PRP_WAIT;
		if (!ga_ready())
			return true;
		pr_begin();
		pr.foes = pr_foes();
		pr.phase = PRP_ROUNDS;
		ga_next(4 * HZ);
		return false;
	}
	if (pr.over)
	{
		if (level.framenum >= pr.over)
			pr_end("lives");
		return true;
	}
	if (pr.cut)
	{
		pr.cut = false;
		ga_next(4 * HZ);
	}
	if (team_round_going && !lights_camera_action)
	{
		if (!holding_on_tie_check)
			pr.result[0] = 0;
		if (!pr.out && !IS_ALIVE(me))
			pr.out = current_round_length;
		for (int i = 1; practice_log->value && i <= game.maxclients; i++)
			if (g_edicts[i].inuse && g_edicts[i].is_bot && IS_ALIVE(&g_edicts[i]) && g_edicts[i].bot.see_enemies)
				ga_seen = level.framenum;
		if (pr_foes() == 1)
			pr_eye(me, pr.m[1].e);
		if (practice_log->value > 2 && pr_foes() == 1 && level.framenum % HZ == 0)
		{
			const edict_t *b = pr.m[1].e;
			gi.dprintf("PRACTICE where %d %d %.0f %.0f %.0f | %.0f %.0f %.0f state %d node %d next %d goal %d to %d sees %d\n", pr.n, current_round_length / HZ, me->s.origin[0], me->s.origin[1], me->s.origin[2],
				b->s.origin[0], b->s.origin[1], b->s.origin[2], b->bot.state, b->bot.current_node, b->bot.next_node, b->bot.goal_node, ga_way.to, b->bot.see_enemies);
		}
	}
	return false;
}

const char *PRACTICE_NameOf(const edict_t *bot)
{
	const bot_persona_t *p = BOTLIB_PERSONA_Get(bot->bot.skill.persona);
	return p ? p->name : bot->client->pers.netname;
}

// First thing in CheckTeamRules; true: the mode runs the game, no rounds
qboolean PRACTICE_Frame(void)
{
	if (!practice)
	{
		practice = gi.cvar("practice", "0", 0);
		practice_dir = gi.cvar("practice_dir", "", 0);
		practice_weapon = gi.cvar("practice_weapon", "m4", 0);
		practice_foe_weapon = gi.cvar("practice_foe_weapon", "", 0);
		practice_ready = gi.cvar("practice_ready", "1", 0);
		practice_rest = gi.cvar("practice_rest", "1", 0);
		practice_lca = gi.cvar("practice_lca", "0", 0);
		practice_mark = gi.cvar("practice_mark", "1", 0);
		practice_straight = gi.cvar("practice_straight", "0", 0);
		practice_sweep = gi.cvar("practice_sweep", "0", 0);
		practice_opponents = gi.cvar("practice_opponents", "1", 0);
		practice_step = gi.cvar("practice_step", "7", 0);
		practice_level = gi.cvar("practice_level", "0", 0);
		practice_play = gi.cvar("practice_play", "-1", 0);
		practice_minutes = gi.cvar("practice_minutes", "3", 0);
		practice_ranked = gi.cvar("practice_ranked", "0", 0);
		practice_run = gi.cvar("practice_run", "", 0);
		practice_code = gi.cvar("practice_code", "", 0);
		practice_self = gi.cvar("practice_self", "0", 0);
		practice_log = gi.cvar("practice_log", "0", 0);
		practice_ladder = gi.cvar("practice_ladder", "", 0);
		practice_best = gi.cvar("practice_best", "0", 0);
		practice_self_bot = gi.cvar("practice_self_bot", "", 0);
		practice_foe_bot = gi.cvar("practice_foe_bot", "", 0);
		practice_mates = gi.cvar("practice_mates", "", 0);
	}
	practice_on = practice->value > 0;
	if (!practice_on)
		return false;
	static int last;
	const qboolean fresh = strcmp(pr_map, level.mapname) || level.framenum < last;
	last = level.framenum;
	if (fresh)
	{
		memset(&pr, 0, sizeof(pr));
		pr.spot[0] = -1;
		if (ga_on())
		{
			memset(ga_seat, 0, sizeof(ga_seat));
			memset(ga_mate, 0, sizeof(ga_mate));
			Q_strlcpy(pr_map, level.mapname, sizeof(pr_map));
			ga_lists();
		}
		else
			pr_load();
	}
	in_warmup = 0;
	pr_man_t *me = &pr.m[0];
	if (practice_code->string[0] && me->e && me->e->inuse && !me->e->is_bot && me->e->client->resp.team == TEAM1)
	{
		const edict_t *e = pr_find();
		if (e && e->client->resp.enterframe > me->e->client->resp.enterframe)
			JoinTeam(me->e, NOTEAM, 1);
	}
	if (pr.phase >= PRP_COUNT && !(me->e && me->e->inuse && me->e->client->resp.team == TEAM1))
	{
		if (pr.phase >= PRP_READY && pr.phase <= PRP_GAP)
			pr_end("left");
		me->e = NULL;
		pr.phase = PRP_WAIT;
	}
	if (ga_on() && pr.phase != PRP_END)
		return ga_frame();
	switch (pr.phase)
	{
	case PRP_WAIT:
		// his first commands have come: nobody whose picture is still loading misses the start
		if (pr_ready() && (me->e->is_bot || (pr.cmds > 5 && level.framenum - pr.cmd_frame <= HZ / 5)))
			pr_start(3 * HZ);
		break;
	case PRP_ROUNDS:
		break;
	case PRP_COUNT:
		if (level.framenum >= pr.since)
		{
			pr_begin();
			pr_next(pr_wait(practice_ready));
		}
		break;
	case PRP_READY:
		pr_hold();
		if (pr.phase != PRP_FIGHT)
			break;
		// fall through
	case PRP_FIGHT:
	{
		int down = 0;
		for (int i = 1; i <= pr.foes; i++)
			down += pr.m[i].dead;
		const qboolean over = me->dead || down == pr.foes;
		current_round_length++;
		pr.played += !over;
		pr_watch();
		if (over)		// a trade may still change it
			pr_result(down == pr.foes);
		if (pr_minutes() > 0 && pr.played >= pr_minutes() * 60 * HZ && !over)
		{
			pr.n--;
			pr_end("time");
			break;
		}
		if (over ? level.framenum - pr.death_frame < PR_GAP : level.framenum - pr.start < pr_void())
			break;
		pr_settle(!over);
		pr.next = (over ? pr.death_frame : level.framenum) + pr_wait(practice_rest) + (pr.own ? 2 * HZ : 0);	// dying on purpose is no quick way to another spot
		pr.phase = PRP_GAP;
	}
	// fall through
	case PRP_GAP:
		if (level.framenum >= pr.next)
			pr_next(pr_wait(practice_ready));
		break;
	case PRP_END:
	{
		const qboolean fire = (me->e->client->buttons & BUTTON_ATTACK) != 0;
		if (level.framenum - pr.since > 2 * HZ && ((fire && !pr.fire) || me->e->is_bot))
		{
			if (ga_on())
				pr.phase = PRP_WAIT;
			else
				pr_start(HZ);
		}
		pr.fire = fire;
		break;
	}
	}
	return true;
}

// ---- the bots

void PRACTICE_Skill(edict_t *bot)
{
	const pr_step_t *r = pr_row(bot);
	const bot_persona_t *p = ga_on() ? BOTLIB_PERSONA_Get(bot->bot.skill.persona) : NULL;
	if (p)		// the player's own aim and reaction, moved by the level; the star's share as in BOTLIB_SKILL_Init
	{
		bot->bot.skill.aim = Q_clipf(p->aim + r->aim, -1.f, 1.f);
		bot->bot.skill.reaction = Q_clipf(p->reaction + r->react, -1.f, 1.f);
		const float star = bot_staraim ? bot_staraim->value : 0.f, x = max(0.f, bot->bot.skill.aim - 0.5f) + (r->aim >= 0.f ? p->star : 0.f);
		bot->bot.skill.star_m = star > 0 && x != 0.f ? Q_clipf(1.f - star * x, 0.25f, 1.5f) : 0;
		return;
	}
	bot->bot.skill.aim = r->aim;
	bot->bot.skill.reaction = r->react;
	bot->bot.skill.star_m = 0;
}

void PRACTICE_Profile(edict_t *bot)
{
	const pr_step_t *r = pr_row(bot);
	bot_aim_state_t *a = &bot->bot.aim;
	a->err_close = r->err_close;
	a->err_far = r->err_far;
	a->diff_crouch = r->crouch < 1.f ? r->crouch : 0;
	a->recoil_comp = min(a->recoil_comp * r->recoil, 1.f);
	a->react_mu *= r->react_x;
	a->react_sigma *= r->react_x;
	a->react_tau *= r->react_x;
}


float PRACTICE_RifleErr(const edict_t *bot, qboolean tol)
{
	return tol ? pr_row(bot)->rifle_tol : pr_row(bot)->rifle_err;
}

static qboolean ga_alone(const edict_t *self)
{
	return ga_on() && pr.phase == PRP_ROUNDS && pr_foes() == 1 && self == pr.m[1].e && team_round_going && !lights_camera_action;
}

// Gauntlet, one against one: nobody has to search for long, nor can sit it out. After a while he comes
static qboolean ga_comes(const edict_t *self)
{
	return ga_alone(self) && current_round_length >= (pr.step <= 5 ? 25 : pr.step <= 10 ? 35 : 45) * HZ;
}

// The first two steps are for somebody new: near them he walks upright, and stands still to shoot
static void ga_gentle(edict_t *self, usercmd_t *ucmd)
{
	edict_t *me = pr.m[0].e;
	if (!ga_alone(self) || pr.step > 2 || !self->bot.see_enemies || VectorDistance(self->s.origin, me->s.origin) > 1200.f)
		return;
	const float v = hypotf(ucmd->forwardmove, ucmd->sidemove), most = ucmd->buttons & BUTTON_ATTACK ? 0.f : 180.f;
	if (v > most)
	{
		ucmd->forwardmove *= most / v;
		ucmd->sidemove *= most / v;
	}
	ucmd->upmove = 0;
	if (hypotf(self->velocity[0], self->velocity[1]) > 60.f)
		ucmd->buttons &= ~BUTTON_ATTACK;
}

static pr_man_t *pr_fighter(const edict_t *self)
{
	return pr.phase == PRP_FIGHT || ga_comes(self) ? pr_man(self) : NULL;
}

// A person's node is the last one touched, which may be from before the start here
static int pr_node(edict_t *e)
{
	const int n = e->bot.current_node;
	if (n >= 0 && n < numnodes && nodes[n].inuse && VectorDistance(nodes[n].origin, e->s.origin) < 200.f)
		return n;
	return ACEND_FindClosestReachableNode(e, NODE_DENSITY, NODE_ALL);
}

// Gauntlet: the node he goes to. The person's own is often one no path leads to, and from some nobody sees them:
// so the best one around them that he can reach, and the next when he was there in vain

static int ga_node(edict_t *self, edict_t *t)
{
	const int cur = self->bot.current_node;
	if (VectorDistance(ga_way.here, self->s.origin) > 100.f || level.framenum - ga_way.last > HZ)
	{
		VectorCopy(self->s.origin, ga_way.here);
		ga_way.still = level.framenum;
	}
	else if (level.framenum - ga_way.still > 4 * HZ)
	{
		ga_way.still = level.framenum + 5 * HZ;
		ga_way.loose = level.framenum + 5 * HZ;
	}
	ga_way.last = level.framenum;
	if (ga_way.begun != pr.n || VectorDistance(ga_way.from, t->s.origin) > 200.f)
	{
		ga_way.begun = pr.n;
		ga_way.n = 0;
		ga_way.to = INVALID;
		ga_way.still = level.framenum;
		ga_way.loose = 0;
		VectorCopy(t->s.origin, ga_way.from);
	}
	if (ga_way.to != INVALID && (cur == ga_way.to || VectorDistance(nodes[ga_way.to].origin, self->s.origin) < 64.f))
	{
		if (ga_way.n == q_countof(ga_way.been))
			ga_way.n = 0;
		ga_way.been[ga_way.n++] = ga_way.to;
		ga_way.to = INVALID;
	}
	if (ga_way.to != INVALID && VectorDistance(ga_way.at, t->s.origin) < 64.f)
		return ga_way.to;
	if (cur < 0 || cur >= numnodes)
		return ga_way.to;
	vec3_t him, eye;
	VectorCopy(t->s.origin, him);
	him[2] += t->viewheight;
	float best = 800.f;
	int to = INVALID;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type == NODE_LADDER || i == cur)
			continue;
		const float far = VectorDistance(nodes[i].origin, t->s.origin) + 2.f * fabsf(nodes[i].origin[2] - t->s.origin[2]);
		if (far >= best || !BOTLIB_NAV_CanReach(cur, i))
			continue;
		qboolean been = false;
		for (int k = 0; k < ga_way.n; k++)
			been |= VectorDistance(nodes[ga_way.been[k]].origin, nodes[i].origin) < 96.f;
		if (been)
			continue;
		VectorCopy(nodes[i].origin, eye);
		eye[2] += 22;
		const float cost = far + (pr_clear(eye, him) ? 0.f : 300.f);
		if (cost < best)
		{
			best = cost;
			to = i;
		}
	}
	VectorCopy(t->s.origin, ga_way.at);
	return ga_way.to = to;
}

static edict_t *pr_target(const pr_man_t *m)
{
	if (m != pr.m)
		return pr.m[0].dead ? NULL : pr.m[0].e;
	for (int i = 1; i <= pr.foes; i++)
		if (!pr.m[i].dead)
			return pr.m[i].e;
	return NULL;
}

// Before the path following, when the other one can't be reached along the way he went (pr_come): by the map's own paths
void PRACTICE_Route(edict_t *self)
{
	pr_man_t *m = pr_fighter(self);
	if (!m)
		return;
	m->route_ok = false;
	edict_t *t = pr_target(m);
	if (self->bot.see_enemies || !t || !IS_ALIVE(t) || (pr.phase == PRP_FIGHT && (!m->loose || level.framenum >= m->nav)))
		return;
	if ((level.framenum + (int)(self - g_edicts)) % HZ == 0)
		BOTLIB_ModelHuntContact(self->client->resp.team, t, t->s.origin, BOTLIB_HUNT_SOUND);
	const qboolean turn = (level.framenum + (int)(self - g_edicts)) % (HZ / 2) == 0 || self->bot.goal_node == INVALID;
	if (pr.phase == PRP_ROUNDS && !turn)
	{
		m->route_ok = level.framenum >= ga_way.loose;
		return;
	}
	const int to = pr.phase == PRP_ROUNDS ? ga_node(self, t) : pr_node(t);
	if (pr.phase == PRP_ROUNDS && level.framenum < ga_way.loose)
		return;
	if (to != INVALID && to < numnodes && self->bot.goal_node != to && turn)
		BOTLIB_CanGotoNode(self, to, false);
	m->route_ok = true;
}

// After it, and again after the layers that hold, wait or keep an angle
void PRACTICE_Walk(edict_t *self, qboolean after)
{
	pr_man_t *m = pr_fighter(self);
	if (m && pr.phase == PRP_FIGHT)
		self->bot.stuck_node = 0;	// holding a corner where no node is near is not being stuck: the watchdog would kill him
	if (!m || !m->route_ok)
		return;
	if (!after)
		m->route = self->bot.bi;
	else if (self->bot.state == BOT_MOVE_STATE_MOVE && m->route.speed > 0 && level.framenum - pr.start > 0 && !self->bot.see_enemies)
	{
		VectorCopy(m->route.dir, self->bot.bi.dir);
		self->bot.bi.speed = m->route.speed;
		self->bot.bi.actionflags = m->route.actionflags;
	}
}

// The top steps' rifle is true from the hip, so he takes no time to scope in
qboolean PRACTICE_NoScope(const edict_t *bot)
{
	return pr_row(bot)->h_react > 0 && pr_row(bot)->spread < 0.4f;
}

float PRACTICE_Spread(const edict_t *bot)
{
	const float k = pr_row(bot)->spread;
	return bot->client->curr_weap == SNIPER_NUM && PRACTICE_NoScope(bot) ? k * 0.35f : k;
}

static int pr_rounds(const gclient_t *c)
{
	switch (c->curr_weap)
	{
	case MK23_NUM:		return c->mk23_rds;
	case MP5_NUM:		return c->mp5_rds;
	case M4_NUM:		return c->m4_rds;
	case M3_NUM:		return c->shot_rds;
	case HC_NUM:		return c->cannon_rds;
	case SNIPER_NUM:	return c->sniper_rds;
	case DUAL_NUM:		return c->dual_rds;
	}
	return 0;
}

static float pr_gauss(void)
{
	const float r = random();
	return sqrtf(-2.f * logf(r + 1e-6f)) * cosf(2.f * M_PI * random());
}

static float pr_turn(float from, float to, float most)
{
	const float d = anglemod(to - from + 180.f) - 180.f;
	return from + Q_clipf(d, -most, most);
}

// The top steps' aim and trigger. The bot still walks, dodges, reloads and bandages as always; what he does when he sees
// somebody is quicker and truer than a person can be, with the health and the damage of anybody.
static void pr_hand(edict_t *self, pr_man_t *m, usercmd_t *ucmd)
{
	const pr_step_t *h = pr_row(self);
	gclient_t *c = self->client;
	edict_t *t = NULL;
	qboolean head = false;
	vec3_t eye = { self->s.origin[0], self->s.origin[1], self->s.origin[2] + self->viewheight };
	float best = 1e9f;
	if (h->h_react <= 0)
		return;
	for (int i = 0; i <= (ga_on() ? game.maxclients - 1 : pr.foes); i++)
	{
		edict_t *e = ga_on() ? &g_edicts[1 + i] : pr.m[i].e;
		if (ga_on() ? !e->inuse || !e->client || e->client->resp.team == NOTEAM || e->client->resp.team == self->client->resp.team || e->solid == SOLID_NOT
			: pr.m[i].dead || (m == pr.m) == (i == 0))
			continue;
		if (!IS_ALIVE(e))
			continue;
		const vec3_t hd = { e->s.origin[0], e->s.origin[1], e->s.origin[2] + e->viewheight - 2.f }, ch = { e->s.origin[0], e->s.origin[1], e->s.origin[2] + (e->viewheight > 0 ? 4.f : -10.f) };
		const qboolean a = pr_clear(eye, hd), b = pr_clear(eye, ch);
		const float d = VectorDistance(e->s.origin, self->s.origin);
		if ((a || b) && d < best)
		{
			best = d;
			t = e;
			head = !b || (a && random() < h->h_head);
		}
	}
	if (!t)
	{
		ucmd->buttons &= ~BUTTON_ATTACK;		// no rounds wasted on a wall
		return;
	}
	if (!m->h_seen || level.framenum - m->h_seen > HZ / 2)
	{
		const float w = h->h_react * HZ;
		m->h_from = level.framenum + (int)w + (random() < w - (int)w);
		m->h_next = 0;
	}
	m->h_seen = level.framenum;
	if (level.framenum < m->h_from)
	{
		ucmd->buttons &= ~BUTTON_ATTACK;
		return;
	}
	if (level.framenum >= m->h_next)
	{
		m->h_next = level.framenum + 2 + rand() % 3;
		m->h_miss[0] = pr_gauss() * h->h_err;
		m->h_miss[1] = pr_gauss() * h->h_err * 0.7f;
	}
	const int w = c->curr_weap;
	const qboolean firing = c->weaponstate == WEAPON_FIRING;
	// a shot within a burst leaves a frame after this command; a ready M4 or MP5 fires once with it and once a frame later
	const float ahead = firing ? FRAMETIME : w == M4_NUM || w == MP5_NUM ? FRAMETIME / 2 : 0.f;
	vec3_t at, d, a;
	bot_predict_t next;		// the shot leaves after this command's step
	BOTLIB_Predict(self, ucmd, 1, &next);
	VectorSet(eye, next.origin[0], next.origin[1], next.origin[2] + self->viewheight);
	for (int i = 0; i < 3; i++)
		at[i] = t->s.origin[i] + t->velocity[i] * ahead;
	at[2] += head ? t->viewheight - 2.f : t->viewheight > 0 ? 4.f : -10.f;
	VectorSubtract(at, eye, d);
	const float len = VectorNormalize(d), dist = max(len, 1.f);
	vectoangles(d, a);
	a[PITCH] = a[PITCH] > 180.f ? a[PITCH] - 360.f : a[PITCH];
	const float up = w == M4_NUM ? min(c->machinegun_shots + 1, 23) * 0.7f * h->h_recoil : 0.f;
	const float yaw0 = self->client->v_angle[YAW], pitch0 = self->client->v_angle[PITCH] > 180.f ? self->client->v_angle[PITCH] - 360.f : self->client->v_angle[PITCH];
	const float ty = a[YAW] + m->h_miss[0], tp = a[PITCH] + m->h_miss[1] + up;
	const float yaw = pr_turn(yaw0, ty, h->h_turn * FRAMETIME), pitch = Q_clipf(pr_turn(pitch0, tp, h->h_turn * FRAMETIME), -88.f, 88.f);
	// the walk stays where it was going
	const float mv = atan2f(-ucmd->sidemove, ucmd->forwardmove) + DEG2RAD(SHORT2ANGLE(ucmd->angles[YAW])), sp = hypotf(ucmd->forwardmove, ucmd->sidemove);
	ucmd->forwardmove = sp * cosf(mv - DEG2RAD(yaw));
	ucmd->sidemove = -sp * sinf(mv - DEG2RAD(yaw));
	const vec3_t v = { pitch, yaw, 0 };
	for (int i = 0; i < 3; i++)
		ucmd->angles[i] = ANGLE2SHORT(v[i]);
	VectorCopy(v, self->s.angles);
	VectorCopy(v, self->bot.bi.viewangles);
	if (w == KNIFE_NUM || w == GRENADE_NUM)
		return;
	const float off = hypotf(anglemod(yaw - ty + 180.f) - 180.f, pitch - tp), body = RAD2DEG(atan2f(12.f, dist));
	const float reach = w == HC_NUM ? 400.f : w == M3_NUM ? 700.f : 8192.f;
	if (pr_rounds(c) > 0 && (c->weaponstate == WEAPON_READY || firing) && off < body && dist < reach && !(w == MK23_NUM && c->pers.mk23_mode && c->fired))
		ucmd->buttons |= BUTTON_ATTACK;
	else
		ucmd->buttons &= ~BUTTON_ATTACK;
}

static void pr_look(edict_t *self, usercmd_t *ucmd, const vec3_t at, float most)
{
	const gclient_t *c = self->client;
	vec3_t d, a, v;
	VectorSubtract(at, self->s.origin, d);
	d[2] -= self->viewheight;
	vectoangles(d, a);
	a[PITCH] = a[PITCH] > 180.f ? a[PITCH] - 360.f : a[PITCH];
	VectorSet(v, Q_clipf(pr_turn(c->v_angle[PITCH] > 180.f ? c->v_angle[PITCH] - 360.f : c->v_angle[PITCH], a[PITCH], most), -88.f, 88.f),
		pr_turn(c->v_angle[YAW], a[YAW], most), 0);
	for (int i = 0; i < 3; i++)
		ucmd->angles[i] = ANGLE2SHORT(v[i]);
	VectorCopy(v, self->s.angles);
	VectorCopy(v, self->bot.bi.viewangles);
}

static void pr_step_to(usercmd_t *ucmd, const vec3_t from, const vec3_t to, float speed)
{
	const float yaw = DEG2RAD(SHORT2ANGLE(ucmd->angles[YAW])), dir = atan2f(to[1] - from[1], to[0] - from[0]);
	ucmd->forwardmove = speed * cosf(dir - yaw);
	ucmd->sidemove = speed * sinf(yaw - dir);
}

typedef struct { vec3_t p; short from, x, y, n; } pr_cell_t;

static struct pr_search_s
{
	pr_cell_t q[PR_CELLS];
	unsigned seen[81][81];		// a bit for each floor, 40 units apart
	int at, n;
} pr_search[PR_FOES];

// The shortest way over the floor, round corners too, to a place from where `him` can be seen: who stays at his start must be met
// there, and neither the recordings nor the map's paths know what he sees. Steps of 32 units, each place once; the whole of it can
// take milliseconds, so a part a frame: -1 until it is through
static int pr_way(const edict_t *self, pr_man_t *m, const vec3_t him)
{
	static const int dir[4][2] = { { 1, 0 }, { 0, 1 }, { -1, 0 }, { 0, -1 } };
	const vec3_t lo = { -16, -16, -24 }, hi = { 16, 16, 32 };
	struct pr_search_s *s = &pr_search[Q_clip((int)(m - pr.m) - 1, 0, PR_FOES - 1)];
	pr_cell_t *q = s->q;
	if (!m->searching)
	{
		memset(s->seen, 0, sizeof(s->seen));
		VectorCopy(self->s.origin, q[0].p);
		q[0].from = -1;
		q[0].x = q[0].y = 40;
		q[0].n = 0;
		s->seen[40][40] = 1u << 16;
		s->at = 0;
		s->n = 1;
		m->searching = true;
	}
	const float z0 = q[0].p[2];
	int n = s->n;
	for (int i = s->at, end = s->at + PR_PART; i < n; i++)
	{
		if (i == end)
		{
			s->at = i;
			s->n = n;
			return -1;
		}
		const vec3_t eye = { q[i].p[0], q[i].p[1], q[i].p[2] + 22.f };
		if (i && pr_clear(eye, him))
		{
			for (int k = i; k > 0; k = q[k].from)
				VectorCopy(q[k].p, m->way[q[k].n - 1]);
			m->searching = false;
			return q[i].n;
		}
		for (int a = 0; a < 4 && n < PR_CELLS && q[i].n < PR_WAY; a++)
		{
			const int x = q[i].x + dir[a][0], y = q[i].y + dir[a][1];
			if (x < 0 || y < 0 || x > 80 || y > 80)
				continue;
			const vec3_t up = { q[i].p[0], q[i].p[1], q[i].p[2] + 18.f }, over = { up[0] + dir[a][0] * 32.f, up[1] + dir[a][1] * 32.f, up[2] }, down = { over[0], over[1], over[2] - 114.f };
			if (gi.trace(up, lo, hi, over, NULL, PR_BRUSH).fraction < 1.f)
				continue;
			const trace_t tr = gi.trace(over, lo, hi, down, NULL, PR_BRUSH);
			const unsigned bit = 1u << Q_clip((int)floorf((tr.endpos[2] - z0) / 40.f + 0.5f) + 16, 0, 31);
			if (tr.startsolid || tr.fraction == 1.f || tr.plane.normal[2] < 0.7f || (s->seen[x][y] & bit) || (gi.pointcontents(tr.endpos) & (CONTENTS_LAVA | CONTENTS_SLIME)))
				continue;
			s->seen[x][y] |= bit;
			VectorCopy(tr.endpos, q[n].p);
			q[n].from = i;
			q[n].x = x;
			q[n].y = y;
			q[n++].n = q[i].n + 1;
		}
	}
	m->searching = false;
	return 0;
}

// The furthest point of his way that he can walk to straight. 0: there is none, -1: he is still looking for it
static int pr_on_way(edict_t *self, pr_man_t *m, const vec3_t him, vec3_t p)
{
	const vec3_t lo = { -16, -16, -6 }, hi = { 16, 16, 32 };
	const float *last = m->nway ? m->way[m->nway - 1] : self->s.origin;
	const vec3_t eye = { last[0], last[1], last[2] + 22.f };
	if (m->searching || ((!m->nway || !pr_clear(eye, him) || hypotf(last[0] - self->s.origin[0], last[1] - self->s.origin[1]) < 8.f) && level.framenum >= m->way_next))
	{
		const int found = pr_way(self, m, him);
		if (found < 0)
			return -1;
		m->nway = found;
		m->way_at = 0;
		m->way_next = level.framenum + HZ / 2;
	}
	if (!m->nway)
		return 0;
	for (int i = m->nway - 1; i > m->way_at; i--)
		if (gi.trace(self->s.origin, lo, hi, m->way[i], NULL, PR_BRUSH).fraction == 1.f && pr_floored(self->s.origin, m->way[i]))
		{
			m->way_at = i;
			break;
		}
	VectorCopy(m->way[m->way_at], p);
	if (m->way_at < m->nway - 1 && hypotf(p[0] - self->s.origin[0], p[1] - self->s.origin[1]) < 12.f)
		VectorCopy(m->way[++m->way_at], p);
	return 1;
}

// He stays in the duel. No line yet, or none any more: he holds his corner for a moment with the view on it. Then he comes the
// shortest way to the same line, along the way the other one went; with a gap between them he looks again from where the line was
static void pr_come(edict_t *self, pr_man_t *m, usercmd_t *ucmd)
{
	const edict_t *t = pr_target(m);
	const pr_take_t *k = &pr_take[pr.take];
	const int away = m == pr.m ? pr.m[1].unseen : m->unseen;
	if (!t || self->bot.see_enemies)
	{
		m->coming = false;
		m->stuck = m->nav = 0;
		return;
	}
	const pr_man_t *o = pr_man(t);
	const pr_pt_t *corner = &k->t[o->track][PR_PRE];
	vec3_t at = { corner->p[0], corner->p[1], corner->p[2] + 10.f };
	if (pr.open && !m->coming)		// the other bot may have opened the fight
		VectorCopy(m->seen_at, at);
	ucmd->buttons &= ~BUTTON_ATTACK;
	if (level.framenum < m->nav && away > 1)
		return;
	const qboolean busy = self->client->weaponstate == WEAPON_RELOADING || self->client->weaponstate == WEAPON_BANDAGING || self->client->bandaging;
	if ((!m->coming && away < (pr.open ? m->hold : (m == pr.m ? PR_LATE : HZ * 7 / 10) + pr_extra(m))) || busy)
	{
		pr_look(self, ucmd, at, 40.f);
		ucmd->forwardmove = ucmd->sidemove = 0;
		ucmd->upmove = 0;
		return;
	}
	// the newest point of the other's way one can walk to straight: what he walked since the go, before that what the recording has
	const int first = PR_PRE - o->lead, n = first + o->ntrail;
	vec3_t p, ahead;
	qboolean go = false;
	if (m != pr.m && !pr.open)
	{
		const vec3_t him = { t->s.origin[0], t->s.origin[1], t->s.origin[2] + t->viewheight };
		const int way = pr_on_way(self, m, him, p);
		if (way < 0)
		{
			pr_look(self, ucmd, at, 40.f);
			ucmd->forwardmove = ucmd->sidemove = 0;
			ucmd->upmove = 0;
			return;
		}
		go = way;
		if (go)
			VectorSet(ahead, him[0], him[1], him[2] - 16.f);
	}
	for (int i = n - 1; i >= 0 && !go && m != pr.m; i -= 2)		// a stand-in for the person leaves the coming to him
	{
		for (int w = 0; w < 2; w++)
		{
			const int j = min(i + w * 4, n - 1);
			float *to = w ? ahead : p;
			if (j >= first)
				VectorCopy(o->trail[j - first], to);
			else
				VectorSet(to, k->t[o->track][PR_PRE - j].p[0], k->t[o->track][PR_PRE - j].p[1], k->t[o->track][PR_PRE - j].p[2]);
		}
		go = pr_walkable(self->s.origin, p);
	}
	if (go)
		ahead[2] += 16.f;
	else if (m != pr.m && !pr.open && hypotf(k->t[m->track][PR_PRE].p[0] - self->s.origin[0], k->t[m->track][PR_PRE].p[1] - self->s.origin[1]) < 32.f)
	{
		m->stuck = 0;
		m->nav = level.framenum + 2 * HZ;		// nothing from here: by the map's own paths
		return;
	}
	else
	{
		const pr_pt_t *own = &k->t[m->track][PR_PRE];
		VectorSet(p, own->p[0], own->p[1], own->p[2]);
		VectorCopy(at, ahead);
		if (m != pr.m && pr.open && away >= 3 * HZ)		// both wait: he steps out to where he can see him
		{
			const vec3_t him = { t->s.origin[0], t->s.origin[1], t->s.origin[2] + t->viewheight };
			float near = 1e9f;
			const int ticks = pr_extra(m) ? k->n : PR_SHORT;
			for (int i = 0; i < m->ntrail + ticks + 1; i++)
			{
				const pr_pt_t *r = &k->t[m->track][PR_PRE - ticks + max(i - m->ntrail, 0)];
				vec3_t c = { r->p[0], r->p[1], r->p[2] };
				if (i < m->ntrail)
					VectorCopy(m->trail[i], c);
				const vec3_t eye = { c[0], c[1], c[2] + 22.f };
				const float d = VectorDistance(c, self->s.origin);
				if (d < near && pr_clear(eye, him) && pr_walkable(self->s.origin, c))
				{
					near = d;
					VectorCopy(c, p);
					VectorCopy(him, ahead);
					go = true;
				}
			}
			if (!go || away >= 5 * HZ)		// nowhere, or the other one isn't there any more: he comes for him by the map's own paths
			{
				m->stuck = 0;
				m->nav = level.framenum + 2 * HZ;
				return;
			}
		}
		if (!go && (!pr.open || m == pr.m || (away / HZ) % 4 >= 2))
			go = pr_walkable(self->s.origin, p);
		for (int i = pr.open ? m->saw : 0; !go && i < m->ntrail; i++)		// back along his own way
		{
			VectorCopy(m->trail[i], p);
			go = pr_walkable(self->s.origin, p);
		}
	}
	if (go)
	{
		const vec3_t d = { p[0] - self->s.origin[0], p[1] - self->s.origin[1], 0 };
		const float len = VectorLength(d);
		pr_look(self, ucmd, ahead, 40.f);
		pr_step_to(ucmd, self->s.origin, p, min(len * 12.f, 400.f));
		vec3_t *tr = m->trail;
		m->stuck = len > 32.f && m->ntrail > 2 && VectorDistance(tr[m->ntrail - 1], tr[m->ntrail - 3]) < 12.f ? m->stuck + 1 : 0;
		ucmd->upmove = m->stuck % 8 == 4 ? 400 : 0;
		if (m->stuck < (pr.open ? 2 * HZ : HZ / 2))
			return;
	}
	m->stuck = 0;
	m->nav = level.framenum + 2 * HZ;		// he has fallen or got stuck somewhere else: by the map's own paths for a while
}

static void pr_corner(edict_t *self, usercmd_t *ucmd)
{
	const pr_pt_t *p = &pr_take[pr.take].t[pr.m[0].track][PR_PRE];
	const vec3_t at = { p->p[0], p->p[1], p->p[2] + 10.f };
	pr_look(self, ucmd, at, 40.f);
	ucmd->buttons &= ~BUTTON_ATTACK;
}

// Count down the outward trail only, even as pr_watch adds to it.
static qboolean pr_back(edict_t *self, pr_man_t *m, usercmd_t *ucmd)
{
	while (m->back > m->back_to)
	{
		const float *p = m->trail[m->back - 1];
		const float d = hypotf(p[0] - self->s.origin[0], p[1] - self->s.origin[1]);
		if (d < 12.f)
		{
			m->back--;
			continue;
		}
		if (!self->bot.see_enemies)
			pr_corner(self, ucmd);
		else if (!m->back_until)
			m->back_until = level.framenum + HZ;
		pr_step_to(ucmd, self->s.origin, p, min(d * 12.f, 400.f));
		ucmd->upmove = self->groundentity && p[2] > self->s.origin[2] + 18.f ? 400 : 0;
		if (self->bot.see_enemies)
		{
			pr_hand(self, m, ucmd);
			if (!pr_sees(self, pr.m[0].e))
				ucmd->buttons &= ~BUTTON_ATTACK;
		}
		return true;
	}
	return false;
}

// False leaves the command to the recording or, once loose, the fight.
static qboolean pr_mixed(edict_t *self, pr_man_t *m, usercmd_t *ucmd, int *at)
{
	const int now = level.framenum;
	const edict_t *me = pr.m[0].e;
	const int shots = me->client->resp.shotsTotal;
	const qboolean shot = shots > m->their_shots && pr_sees(me, self);
	m->their_shots = shots;
	if (now - pr.start >= 6 * HZ + pr_extra(m) || (m->back_until && now >= m->back_until))
		goto come;
	if (!m->back && self->bot.see_enemies)
		goto come;
	if (m->play == 1)
	{
		*at -= m->wait;
		if (*at >= m->lead)
			return false;
	}
	else if (!m->back && !m->wait_until)
	{
		const pr_pt_t *p = &pr_take[pr.take].t[m->track][m->stop];
		const float near = m->play == 2 ? 8.f : 16.f;
		*at = min(*at, m->stop);
		if (!m->past && (*at < m->stop || hypotf(p->p[0] - self->s.origin[0], p->p[1] - self->s.origin[1]) >= near))
			return false;
		if (m->play == 2)
			m->wait_until = now + m->wait;
		else if (++m->past > m->peek)
		{
			m->back = m->ntrail;
			if (pr_extra(m))
				m->back_to = max(0, m->ntrail - 1 - 15);
		}
	}
	if (m->back)
	{
		if (pr_back(self, m, ucmd))
			return true;
		m->back = 0;
		if (m->back_until || self->bot.see_enemies)
			goto come;
		m->stop = min(m->lead + m->back_to, PR_PRE);
		m->wait_until = now + m->wait;
	}
	if (shot || self->health < m->health0 || (m->wait_until && now >= m->wait_until))
		goto come;
	if (m->play == 1)
	{
		for (int i = 0; i < 3; i++)
			ucmd->angles[i] = ANGLE2SHORT(m->start_ang[i]);
		VectorCopy(m->start_ang, self->s.angles);
		VectorCopy(m->start_ang, self->bot.bi.viewangles);
		ucmd->buttons &= ~BUTTON_ATTACK;
	}
	else
		pr_corner(self, ucmd);
	self->velocity[0] = self->velocity[1] = 0;		// or he slides out into the line
	ucmd->forwardmove = ucmd->sidemove = 0;
	ucmd->upmove = pr_take[pr.take].t[m->track][m->stop].crouch ? -400 : 0;
	return true;
come:
	m->loose = m->coming = true;		// he has done his waiting already
	return false;
}

static void pr_cmd(edict_t *self, usercmd_t *ucmd);

// The last word on the command
void PRACTICE_Cmd(edict_t *self, usercmd_t *ucmd)
{
	pr_cmd(self, ucmd);
	// People shoot within .2 s of the line in a quarter of these meetings, he did in half: a tick later in 7 of 10 makes it even
	if (pr.late && pr.phase == PRP_FIGHT && self != pr.m[0].e && pr_man(self) && (ucmd->buttons & BUTTON_ATTACK))
	{
		pr.late = false;
		ucmd->buttons &= ~BUTTON_ATTACK;
	}
}

// The recorded way in, until he sees somebody
static void pr_cmd(edict_t *self, usercmd_t *ucmd)
{
	pr_man_t *m = pr_man(self);
	if (ga_on())
	{
		if (pr.phase == PRP_ROUNDS && team_round_going && IS_ALIVE(self))
			pr_hand(self, &ga_seat[self - g_edicts].hand, ucmd);
		ga_gentle(self, ucmd);
		if (practice_straight->value && self == pr.m[0].e && current_round_length > (practice_straight->value - 1) * HZ)
		{
			ucmd->forwardmove = ucmd->sidemove = ucmd->upmove = 0;
			ucmd->buttons &= ~BUTTON_ATTACK;
		}
		return;
	}
	if (m && pr.phase == PRP_READY)
	{
		for (int i = 0; i < 3; i++)
			ucmd->angles[i] = ANGLE2SHORT(m->start_ang[i]);
		VectorCopy(m->start_ang, self->s.angles);
		VectorCopy(m->start_ang, self->bot.bi.viewangles);
		return;
	}
	if (!m || pr.phase != PRP_FIGHT || m->dead || !IS_ALIVE(self))
		return;
	if (m == pr.m && practice_straight->value && !m->loose && !self->bot.see_enemies)
	{
		for (int i = 0; i < 3; i++)
			ucmd->angles[i] = ANGLE2SHORT(m->start_ang[i]);
		VectorCopy(m->start_ang, self->s.angles);
		VectorCopy(m->start_ang, self->bot.bi.viewangles);
		ucmd->forwardmove = ucmd->sidemove = 0;
		if (practice_straight->value < 2)
			pr_step_to(ucmd, self->s.origin, pr.mark_at, 400.f);
		ucmd->upmove = 0;
		ucmd->buttons &= ~BUTTON_ATTACK;
		m->loose = practice_straight->value < 2 && level.framenum - pr.start >= PR_LATE + pr_extra(m);
		return;
	}
	int at = m->lead + (level.framenum - pr.start);
	if (!m->loose && m->play && pr_mixed(self, m, ucmd, &at))
		return;
	if (m->loose)
	{
		pr_come(self, m, ucmd);
		pr_hand(self, m, ucmd);
		return;
	}
	const pr_take_t *k = &pr_take[pr.take];
	const pr_pt_t *end = &k->t[m->track][PR_PRE];
	if (m->past || (at >= PR_PRE && hypotf(end->p[0] - self->s.origin[0], end->p[1] - self->s.origin[1]) < 16.f) || at > PR_PRE + 5)
		m->past++;
	if (self->bot.see_enemies || m->past > 2)
	{
		m->loose = true;
		pr_come(self, m, ucmd);
		pr_hand(self, m, ucmd);
		return;
	}
	const int to = min(at, PR_PRE);
	const pr_pt_t *p = &k->t[m->track][to], *q = &k->t[m->track][max(to - 1, 0)];
	vec3_t want = { p->p[0] - self->s.origin[0], p->p[1] - self->s.origin[1], 0 };
	if (m->past)		// a little more the way he was going
		VectorSet(want, p->p[0] - q->p[0], p->p[1] - q->p[1], 0);
	const float yaw = DEG2RAD(p->yaw), v = min(VectorLength(want) * 12.f, 400.f), dir = atan2f(want[1], want[0]);
	const vec3_t ang = { p->pitch, p->yaw, 0 };
	for (int i = 0; i < 3; i++)
		ucmd->angles[i] = ANGLE2SHORT(ang[i]);
	VectorCopy(ang, self->s.angles);
	VectorCopy(ang, self->bot.bi.viewangles);
	ucmd->forwardmove = v * cosf(dir - yaw);
	ucmd->sidemove = v * sinf(yaw - dir);
	ucmd->upmove = (k->air[m->track] & (UINT64_C(1) << to)) && self->groundentity && p->p[2] > q->p[2] + 4 ? 400 : p->crouch ? -400 : 0;
	ucmd->buttons &= ~BUTTON_ATTACK;
}
