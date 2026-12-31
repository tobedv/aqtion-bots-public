// The practice modes: duels at the places pickup players fight at (practice 1) and the gauntlet of ever stronger bots (practice 2).
// Off (0) by default. The places are read from <practice_dir>/<map>.spots, written by tools/practice/mkspots.py; a run is told to the
// server's log only, as PRACTICE lines.
#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

#define PR_PRE		12		// tenths recorded before the line of sight opens
#define PR_TICKS	(PR_PRE + 1)
#define PR_SPOTS	128
#define PR_TAKES	1024
#define PR_FOES		2
#define PR_STEPS	20
#define PR_GAP		(HZ * 2 / 5)
#define PR_VOID		(20 * HZ)
#define PR_BRUSH	(CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_PLAYERCLIP)

typedef struct { short p[3], yaw, pitch, crouch; } pr_pt_t;
typedef struct {
	int spot, gun[4], n;				// tracks: A, B, B's mate, A's mate
	int air[4], ok[2][PR_FOES];			// [side the person plays][opponents - 1]: start ticks that pass every check
	pr_pt_t t[4][PR_TICKS];
} pr_take_t;
typedef struct { int weight, first, n; } pr_spot_t;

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

typedef enum { PRP_WAIT, PRP_COUNT, PRP_FIGHT, PRP_GAP, PRP_END } pr_phase_t;
typedef struct {
	edict_t *e;
	int track, lead, gun;
	qboolean loose, dead;
	int died, shots0, hits0, heads0, shot, hit, sight, unseen;
	float moved;
	int h_seen, h_from, h_next;		// the hand: last frame of sight, first frame it acts, next draw of its miss
	float h_miss[2];
	vec3_t last;
	bot_input_t route;
	qboolean route_ok;
} pr_man_t;

void CleanLevel(void);


int practice_on;
static cvar_t *practice, *practice_dir, *practice_weapon, *practice_opponents, *practice_step, *practice_minutes, *practice_ranked,
	*practice_run, *practice_code, *practice_self, *practice_log;
static char pr_map[MAX_QPATH];
static pr_spot_t pr_spot[PR_SPOTS];
static pr_take_t pr_take[PR_TAKES];
static int pr_nspot, pr_ntake, pr_ver;
static struct {
	pr_phase_t phase;
	int since, begun, start, open, next, tries;
	int n, won, lost, both, voids, falls, shots, hits, heads, streak, best, sumhit, nhit;
	int step, high, lives, deaths, top;
	int spot[3], take, side, foes, gun;
	int death_frame, own, fell;
	qboolean fire;
	char token[17];		// whose run it is, as signed in at its start
	pr_man_t m[1 + PR_FOES];			// 0 = the person
} pr;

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

// the start ticks at which everybody stands free on the ground, half a second to a second before the line opens and with at
// least four tenths of no sight ahead
static int pr_starts(const pr_take_t *k, int me, int foe, int foe2)
{
	int ok = 0;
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
			ok |= 1 << i;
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
	int ver = 0, ns, nt = 0, never = 0, nostart = 0;
	pr_nspot = pr_ntake = 0;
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
		if (line[0] == '#')
			continue;
		if (sscanf(line, "spots %d %63s %d %d", &ver, map, &ns, &w) == 4)
		{
			if (w != PR_TICKS || Q_stricmp(map, level.mapname))
				break;
			continue;
		}
		if (line[0] == 's' && sscanf(line, "s %d", &w) == 1 && pr_nspot < PR_SPOTS)
		{
			pr_spot[pr_nspot++] = (pr_spot_t) { w, pr_ntake, 0 };
			continue;
		}
		if (line[0] == 't' && sscanf(line, "t %d %d %d %d", &g[0], &g[1], &g[2], &g[3]) == 4 && pr_nspot && pr_ntake < PR_TAKES)
		{
			k = &pr_take[pr_ntake++];
			memset(k, 0, sizeof(*k));
			memcpy(k->gun, g, sizeof(g));
			k->spot = pr_nspot - 1;
			pr_spot[pr_nspot - 1].n++;
			row = 0;
			nt++;
			continue;
		}
		if (!k || row >= PR_TICKS)
			continue;
		const char *s = line;
		const int who[4] = { 0, 1, k->gun[2] ? 2 : 3, 3 }, num = 2 + (k->gun[2] != 0) + (k->gun[3] != 0);
		for (int i = 0; i < num; i++)
		{
			int v[6], used = 0;
			if (sscanf(s, "%d %d %d %d %d %d%n", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &used) != 6)
				break;
			k->t[who[i]][row] = (pr_pt_t) { { v[0], v[1], v[2] }, v[3], v[4], v[5] };
			s += used;
		}
		row++;
	}
	fclose(f);
	pr_ver = ver;
	for (int i = 0; i < pr_ntake; i++)
	{
		k = &pr_take[i];
		for (int w = 0; w < 4; w++)
			for (int j = 0; j < PR_TICKS && (w < 2 || k->gun[w]); j++)
				if (pr_height(&k->t[w][j]) > 20.f)
					k->air[w] |= 1 << j;
		if (!pr_opens(k, 0, 1))
		{
			never++;
			continue;
		}
		k->ok[0][0] = k->ok[1][0] = pr_starts(k, 0, 1, -1);
		if (k->gun[2])
			k->ok[0][1] = pr_starts(k, 0, 1, 2);
		if (k->gun[3])
			k->ok[1][1] = pr_starts(k, 1, 0, 3);
		nostart += !k->ok[0][0];
	}
	int left[2] = { 0, 0 }, two = 0;
	for (int i = 0; i < pr_nspot; i++)
	{
		int a = 0, b = 0;
		for (int j = pr_spot[i].first; j < pr_spot[i].first + pr_spot[i].n; j++)
		{
			a += pr_take[j].ok[0][0] != 0;
			b += pr_take[j].ok[0][1] || pr_take[j].ok[1][1];
		}
		left[0] += a > 0;
		left[1] += b > 0;
		two += b;
	}
	gi.dprintf("PRACTICE spots {\"run\":\"%s\",\"map\":\"%s\",\"version\":%d,\"spots\":%d,\"takes\":%d,\"never\":%d,\"nostart\":%d,\"usable\":%d,\"usable2\":%d,\"takes2\":%d}\n", practice_run->string,
		level.mapname, ver, pr_nspot, nt, never, nostart, left[0], left[1], two);
}

static int pr_gun_of(const char *s)
{
	static const struct { const char *n; int w; } g[] = { { "m4", M4_NUM }, { "mp5", MP5_NUM }, { "m3", M3_NUM }, { "hc", HC_NUM }, { "sniper", SNIPER_NUM },
		{ "dual", DUAL_NUM }, { "mk23", MK23_NUM }, { "knife", KNIFE_NUM } };
	for (int i = 0; i < (int)(sizeof(g) / sizeof(*g)); i++)
		if (!Q_stricmp(s, g[i].n))
			return g[i].w;
	return 0;
}

static pr_man_t *pr_man(const edict_t *e)
{
	for (int i = 0; i <= PR_FOES; i++)
		if (pr.m[i].e == e && e)
			return &pr.m[i];
	return NULL;
}

static const pr_step_t *pr_row(const edict_t *e)
{
	const int s = pr.m[0].e == e ? (int)practice_self->value : pr.step;
	return &pr_steps[Q_clip(s, 1, PR_STEPS) - 1];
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
	if (!m)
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
	const pr_pt_t *p = &k->t[m->track][m->lead], *q = &k->t[m->track][m->lead + 1];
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
	VectorSet(e->velocity, (q->p[0] - p->p[0]) * 10.f, (q->p[1] - p->p[1]) * 10.f, 0);
	const float v = VectorLength(e->velocity);
	if (v > 320.f)
		VectorScale(e->velocity, 320.f / v, e->velocity);
	const vec3_t ang = { p->pitch, p->yaw, 0 };
	VectorSet(e->s.angles, 0, p->yaw, 0);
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
	m->shots0 = c->resp.shotsTotal;
	m->hits0 = c->resp.hitsTotal;
	m->heads0 = pr_heads(e);
}

static qboolean pr_pick(void)
{
	const int fixed = pr_gun_of(practice_weapon->string);
	int sum = 0;
	for (int pass = 0; pass < 2; pass++)
	{
		int r = pass ? rand() % sum : 0;
		for (int i = 0; i < pr_nspot; i++)
		{
			int n = 0, seen = pr_nspot > 6 ? 3 : 1;
			for (int j = 0; j < seen; j++)
				if (pr.spot[j] == i)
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
				for (int j = pr_spot[i].first; ; j++)
					if ((pr_take[j].ok[0][pr.foes - 1] || pr_take[j].ok[1][pr.foes - 1]) && r-- == 0)
					{
						pr.take = j;
						break;
					}
				pr.spot[2] = pr.spot[1];
				pr.spot[1] = pr.spot[0];
				pr.spot[0] = i;
				const pr_take_t *k = &pr_take[pr.take];
				const int f = pr.foes - 1;
				pr.side = !k->ok[0][f] ? 1 : !k->ok[1][f] ? 0 : rand() & 1;
				int ks[PR_TICKS], nk = 0;
				for (int t = 0; t < PR_TICKS; t++)
					if (k->ok[pr.side][f] & (1 << t))
						ks[nk++] = t;
				const int lead = ks[rand() % nk];
				pr_man_t *m = pr.m;
				m[0].track = pr.side;
				m[1].track = !pr.side;
				m[2].track = pr.side ? 3 : 2;
				for (int w = 0; w <= pr.foes; w++)
				{
					m[w].lead = lead;
					m[w].gun = fixed ? fixed : k->gun[m[w].track];
				}
				const int l2 = lead + rand() % 3 - 1;		// his peek comes a tenth early or late, so it can't be learned
				if (l2 >= 0 && pr_fits(&k->t[m[1].track][l2]) && pr_height(&k->t[m[1].track][l2]) < 8.f &&
					!pr_line(&k->t[pr.side][lead], &k->t[m[1].track][l2]) && !pr_line(&k->t[pr.side][lead + 1], &k->t[m[1].track][l2 + 1]))
					m[1].lead = l2;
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

static void pr_fight(void)
{
	pr.foes = practice->value == 2 || practice_ranked->value ? 1 : Q_clip((int)practice_opponents->value, 1, PR_FOES);
	for (int i = 0; i <= PR_FOES; i++)
	{
		edict_t *e = pr.m[i].e;
		memset(&pr.m[i], 0, sizeof(pr.m[i]));
		pr.m[i].e = e;
	}
	if (!pr_pick())
	{
		gi.dprintf("PRACTICE error {%s,\"why\":\"no usable spot\",\"map\":\"%s\",\"opponents\":%d}\n", pr_seat(), level.mapname, pr.foes);
		pr.phase = PRP_WAIT;
		pr_nspot = 0;
		return;
	}
	CleanLevel();
	for (int i = 0; i < MAX_CLIENTS; i++)
		botlib_noises.self_time[i] = botlib_noises.weapon_time[i] = botlib_noises.impact_time[i] = 0;
	team_round_going = 1;
	team_game_going = 1;
	team_round_countdown = 0;
	for (int i = 0; i <= pr.foes; i++)
		pr_place(&pr.m[i], &pr_take[pr.take]);
	lights_camera_action = 4;		// one frame of it makes the bots' code start a new round
	pr.phase = PRP_FIGHT;
	pr.start = level.framenum;
	pr.open = pr.death_frame = pr.own = pr.fell = 0;
	pr.n++;
	if (!pr.m[0].e->is_bot && practice->value == 2)
		gi.centerprintf(pr.m[0].e, "Step %d    Lives %d", pr.step, pr.lives);
}

static float pr_minutes(void)
{
	return practice->value == 2 ? 0.f : practice_ranked->value ? 3.f : practice_minutes->value;
}

static const char *pr_clock(int frames)
{
	return va("%.1f", (float)frames / HZ);
}

static void pr_begin(void)
{
	edict_t *me = pr.m[0].e;
	pr_man_t keep[1 + PR_FOES];
	const int tries = pr.tries + 1, s0 = pr.spot[0];
	memcpy(keep, pr.m, sizeof(keep));
	memset(&pr, 0, sizeof(pr));
	memcpy(pr.m, keep, sizeof(keep));
	pr.tries = tries;
	pr.spot[0] = s0;
	pr.spot[1] = pr.spot[2] = -1;
	pr.lives = 3;
	pr.step = practice->value == 2 ? 1 : Q_clip((int)practice_step->value, 1, PR_STEPS);
	pr.begun = level.framenum;
	teams[TEAM1].score = teams[TEAM2].score = 0;
	Q_strlcpy(pr.token, me->client->pers.aqtoken, sizeof(pr.token));
	gi.dprintf("PRACTICE start {%s,\"token\":\"%s\",\"mode\":\"%s\",\"map\":\"%s\",\"spots\":%d,\"steps\":1,\"weapon\":\"%s\",\"opponents\":%d,\"step\":%d,\"minutes\":%g,\"ranked\":%d}\n",
		pr_seat(), pr.token, practice->value == 2 ? "gauntlet" : "duel", level.mapname, pr_ver, pr_gun_of(practice_weapon->string) ? practice_weapon->string : "mixed",
		practice->value == 2 || practice_ranked->value ? 1 : Q_clip((int)practice_opponents->value, 1, PR_FOES), pr.step,
		pr_minutes(), practice_ranked->value ? 1 : 0);
}

static void pr_end(const char *why)
{
	edict_t *me = pr.m[0].e;
	char hit[16] = "null";
	if (pr.nhit)
		Q_snprintf(hit, sizeof(hit), "%.2f", (float)pr.sumhit / pr.nhit / HZ);
	gi.dprintf("PRACTICE end {%s,\"token\":\"%s\",\"why\":\"%s\",\"time\":%s,\"fights\":%d,\"won\":%d,\"lost\":%d,\"both\":%d,\"void\":%d,\"fell\":%d,\"shots\":%d,\"hits\":%d,"
		"\"heads\":%d,\"first_hit\":%s,\"best_streak\":%d,\"step\":%d,\"beaten\":%d,\"top\":%d,\"deaths\":%d}\n", pr_seat(), pr.token, why, pr_clock(level.framenum - pr.begun),
		pr.n, pr.won, pr.lost, pr.both, pr.voids, pr.fell, pr.shots, pr.hits, pr.heads, hit, pr.best, pr.step, pr.high, pr.top, pr.deaths);
	if (me && me->inuse && !me->is_bot)
	{
		if (practice->value == 2)
			gi.centerprintf(me, "%s\n\n%d won, %d lost\n\nPress fire to go again", pr.high ? va("Step %d beaten", pr.high) : "No step beaten", pr.won, pr.lost);
		else
			gi.centerprintf(me, "%d won, %d lost\n\n%d hits of %d shots, %d heads\n\nPress fire to go again", pr.won, pr.lost, pr.hits, pr.shots, pr.heads);
	}
	team_round_going = team_game_going = 0;
	MakeAllLivePlayersObservers();
	pr.phase = PRP_END;
	pr.since = level.framenum;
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
		if (!m->shot && e->client->resp.shotsTotal > m->shots0)
			m->shot = level.framenum;
		if (!m->hit && e->client->resp.hitsTotal > m->hits0)
			m->hit = level.framenum;
		if (i && !m->dead && !pr.m[0].dead && pr_sees(pr.m[0].e, e))
		{
			m->sight = m->sight ? m->sight : level.framenum;
			m->unseen = 0;
		}
		else if (i)
			m->unseen++;
		if (m->sight && !pr.open)
			pr.open = m->sight;
	}
	const edict_t *me = pr.m[0].e, *foe = pr.m[1].dead && pr.foes > 1 ? pr.m[2].e : pr.m[1].e;
	if (practice_log->value > 1 && !me->is_bot)		// for a test client without a picture: the angles to send so that it looks at him
	{
		vec3_t d, a;
		VectorSubtract(foe->s.origin, me->s.origin, d);
		d[2] -= me->viewheight - 4.f;
		vectoangles(d, a);
		gi.dprintf("PRACTICE eye %d %d %d %d %.0f %.0f\n", (short)(ANGLE2SHORT(a[PITCH]) - me->client->ps.pmove.delta_angles[PITCH]),
			(short)(ANGLE2SHORT(a[YAW]) - me->client->ps.pmove.delta_angles[YAW]), pr_sees(me, foe), pr.m[0].dead, me->client->v_angle[YAW], a[YAW]);
	}
}

static const char *pr_since(int frame)
{
	return frame && pr.open ? va("%.1f", (float)(frame - pr.open) / HZ) : "null";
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
		if (practice->value == 2)
		{
			pr.high = max(pr.high, pr.step);
			pr.top += pr.step == PR_STEPS;
			if (pr.streak % 3 == 0)
				pr.lives = 3;
			pr.step = min(pr.step + 1, PR_STEPS);
		}
	}
	else if (lost && !won)
	{
		pr.lost++;
		pr.deaths++;
		pr.streak = 0;
		pr.falls += pr.own;
		pr.lives--;
	}
	else if (won)
		pr.both++;
	else
		pr.voids++;
	gi.dprintf("PRACTICE fight {%s,\"n\":%d,\"spot\":%d,\"take\":%d,\"side\":%d,\"gun\":%d,\"foe_gun\":%d,\"step\":%d,\"res\":\"%s\",\"time\":%s,\"open\":%s,\"shot\":%s,"
		"\"hit\":%s,\"shots\":%d,\"hits\":%d,\"heads\":%d,\"health\":%d,\"foe_shot\":%s,\"foe_shots\":%d,\"foe_hits\":%d}\n", pr_seat(), pr.n, pr.spot[0],
		pr.take - pr_spot[pr.spot[0]].first, pr.side, me->gun, pr.m[1].gun, step, res, pr_clock((pr.death_frame ? pr.death_frame : level.framenum) - pr.start),
		open, shot, hit, shots, hits, heads, lost ? 0 : me->e->health, bshot, fshots, fhits);
	if (practice_log->value)
		for (int i = 0; i <= pr.foes; i++)
			gi.dprintf("PRACTICE man {\"n\":%d,\"who\":%d,\"lead\":%d,\"moved\":%.0f,\"dead\":%d,\"mod\":%d,\"unseen\":%d,\"at\":[%.0f,%.0f,%.0f]}\n", pr.n, i, pr.m[i].lead,
				pr.m[i].moved, pr.m[i].dead, pr.m[i].died, pr.m[i].unseen, pr.m[i].last[0], pr.m[i].last[1], pr.m[i].last[2]);
	teams[TEAM1].score = pr.won;
	teams[TEAM2].score = pr.lost;
	if (!me->e->is_bot && practice->value == 1)
	{
		const int left = pr_minutes() > 0 ? (int)(pr_minutes() * 60) - (level.framenum - pr.begun) / HZ : 0;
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

static qboolean pr_ready(void)
{
	static const char *names[] = { "Rival", "Rival 2" };
	pr_man_t *m = pr.m;
	const int foes = practice->value == 2 || practice_ranked->value ? 1 : Q_clip((int)practice_opponents->value, 1, PR_FOES);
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
			m[0].e->client->pers.menu_shown = true;
			JoinTeam(m[0].e, TEAM1, 1);
		}
		return false;
	}
	return true;
}

// First thing in CheckTeamRules; true: the mode runs the game, no rounds
qboolean PRACTICE_Frame(void)
{
	if (!practice)
	{
		practice = gi.cvar("practice", "0", 0);
		practice_dir = gi.cvar("practice_dir", "", 0);
		practice_weapon = gi.cvar("practice_weapon", "mixed", 0);
		practice_opponents = gi.cvar("practice_opponents", "1", 0);
		practice_step = gi.cvar("practice_step", "7", 0);
		practice_minutes = gi.cvar("practice_minutes", "3", 0);
		practice_ranked = gi.cvar("practice_ranked", "0", 0);
		practice_run = gi.cvar("practice_run", "", 0);
		practice_code = gi.cvar("practice_code", "", 0);
		practice_self = gi.cvar("practice_self", "0", 0);
		practice_log = gi.cvar("practice_log", "0", 0);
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
		if (pr.phase == PRP_FIGHT || pr.phase == PRP_GAP)
			pr_end("left");
		me->e = NULL;
		pr.phase = PRP_WAIT;
	}
	switch (pr.phase)
	{
	case PRP_WAIT:
		if (pr_ready())
		{
			pr.phase = PRP_COUNT;
			pr.since = level.framenum;
		}
		break;
	case PRP_COUNT:
	{
		const int left = pr.since + 3 * HZ - level.framenum;
		if (left <= 0)
		{
			pr_begin();
			pr_fight();
		}
		else if (left % HZ == 0 && !me->e->is_bot)
			gi.centerprintf(me->e, "%d", left / HZ);
		break;
	}
	case PRP_FIGHT:
	{
		if (lights_camera_action)
		{
			lights_camera_action = 0;
			current_round_length = 10 * HZ;		// not an opening: those have their own reactions and lanes
		}
		current_round_length++;
		pr_watch();
		if (pr_minutes() > 0 && level.framenum - pr.begun >= pr_minutes() * 60 * HZ)
		{
			pr.n--;
			pr_end("time");
			break;
		}
		int down = 0;
		for (int i = 1; i <= pr.foes; i++)
			down += pr.m[i].dead;
		const qboolean over = me->dead || down == pr.foes;
		if (over ? level.framenum - pr.death_frame < PR_GAP : level.framenum - pr.start < PR_VOID)
			break;
		pr_settle(!over);
		pr.next = level.framenum + (pr.own ? 2 * HZ : 0);		// dying on purpose is no quick way to another spot
		pr.phase = PRP_GAP;
	}
	// fall through
	case PRP_GAP:
		if (practice->value == 2 && pr.lives <= 0)
			pr_end("lives");
		else if (level.framenum >= pr.next)
			pr_fight();
		break;
	case PRP_END:
	{
		const qboolean fire = (me->e->client->buttons & BUTTON_ATTACK) != 0;
		if (level.framenum - pr.since > 2 * HZ && ((fire && !pr.fire) || me->e->is_bot))
		{
			pr.phase = PRP_COUNT;
			pr.since = level.framenum - HZ;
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

static pr_man_t *pr_fighter(const edict_t *self)
{
	return pr.phase == PRP_FIGHT ? pr_man(self) : NULL;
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

// Before the path following: once the recorded way is done, a bot that sees nobody goes to where the other one is
void PRACTICE_Route(edict_t *self)
{
	pr_man_t *m = pr_fighter(self);
	if (!m)
		return;
	m->route_ok = false;
	edict_t *t = pr_target(m);
	if (!m->loose || self->bot.see_enemies || !t)
		return;
	if ((level.framenum + (int)(self - g_edicts)) % HZ == 0)
		BOTLIB_ModelHuntContact(self->client->resp.team, t, t->s.origin, BOTLIB_HUNT_SOUND);
	const int to = t->bot.current_node;
	if (to != INVALID && to < numnodes && self->bot.goal_node != to && ((level.framenum + (int)(self - g_edicts)) % (HZ / 2) == 0 || self->bot.goal_node == INVALID))
		BOTLIB_CanGotoNode(self, to, false);
	m->route_ok = true;
}

// After it, and again after the layers that hold, wait or keep an angle
void PRACTICE_Walk(edict_t *self, qboolean after)
{
	pr_man_t *m = pr_fighter(self);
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
	for (int i = 0; i <= pr.foes; i++)
	{
		edict_t *e = pr.m[i].e;
		if (pr.m[i].dead || (m == pr.m) == (i == 0) || !IS_ALIVE(e))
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

// The last word on the command: the recorded way in, until he sees somebody
void PRACTICE_Cmd(edict_t *self, usercmd_t *ucmd)
{
	pr_man_t *m = pr_fighter(self);
	if (!m || m->dead || !IS_ALIVE(self))
		return;
	if (m->loose)
	{
		pr_hand(self, m, ucmd);
		return;
	}
	const pr_take_t *k = &pr_take[pr.take];
	const int at = m->lead + (level.framenum - pr.start);
	if (self->bot.see_enemies || at > PR_PRE + 1)
	{
		m->loose = true;
		pr_hand(self, m, ucmd);
		return;
	}
	const int to = min(at, PR_PRE);
	const pr_pt_t *p = &k->t[m->track][to], *q = &k->t[m->track][max(to - 1, 0)];
	vec3_t want = { p->p[0] - self->s.origin[0], p->p[1] - self->s.origin[1], 0 };
	if (at > PR_PRE)		// one tenth more the way he was going
		VectorSet(want, p->p[0] - q->p[0], p->p[1] - q->p[1], 0);
	const float yaw = DEG2RAD(p->yaw), v = min(VectorLength(want) * 12.f, 400.f), dir = atan2f(want[1], want[0]);
	const vec3_t ang = { p->pitch, p->yaw, 0 };
	for (int i = 0; i < 3; i++)
		ucmd->angles[i] = ANGLE2SHORT(ang[i]);
	VectorCopy(ang, self->s.angles);
	VectorCopy(ang, self->bot.bi.viewangles);
	ucmd->forwardmove = v * cosf(dir - yaw);
	ucmd->sidemove = v * sinf(yaw - dir);
	ucmd->upmove = (k->air[m->track] & (1 << to)) && self->groundentity && p->p[2] > q->p[2] + 4 ? 400 : p->crouch ? -400 : 0;
	ucmd->buttons &= ~BUTTON_ATTACK;
}
