// botlib_first.c -- bot_snfirst (default 0 = off): with the rifle a bot's first shot at an enemy waits as long as people's. 17% of
// bots' first shots left within 0.2 s of him being in line and in the picture, people's 4.5% (under 400 u 32% and 9%); most of them
// when the bot had noticed him outside its scoped picture and fired as he came in. Only the trigger waits; turn, zoom and moves go on
#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

#define FS_T 9
#define FS_MAXP 256
#define FS_VIEWS 6

static cvar_t *bot_snfirst, *bot_snfirst_b, *bot_snfirst_max, *bot_snfirst_gap, *bot_snfirst_file;
typedef struct { int start, in, line, hold; qboolean known, fired; } fs_sight_t;
static fs_sight_t fs_s[MAX_CLIENTS + 1][MAX_CLIENTS + 1];
SEAT_STATE(fs_s, 0)
static struct { int frame; vec3_t fwd[FS_VIEWS]; } fs_v[MAX_CLIENTS + 1];
SEAT_STATE(fs_v, 0)
static float fs_own[FS_MAXP + 1];
static unsigned long fs_n[5];	// sights, with a wait, tenths waited in all, shots held back (frames), shots
static int fs_next;

// share of waits of at most 0, 0.1 ... 0.8 s, so that the longer of the wait and the bot's own time is people's time; new and expected
// (seen in the last 3 s, or looking there half a second before), under 400, 800, 1200 u and beyond
static const float fs_tab[2][4][FS_T] = {
	{ { .25f, .25f, .25f, .45f, .67f, .85f, .89f, .90f, 1.f }, { .18f, .18f, .18f, .36f, .63f, .82f, .93f, .97f, 1.f },
	  { .20f, .20f, .20f, .35f, .57f, .75f, .88f, .93f, 1.f }, { .29f, .29f, .29f, .29f, .42f, .57f, .69f, .78f, 1.f } },
	{ { .26f, .26f, .26f, .56f, .86f, .95f, .97f, 1.f, 1.f }, { .28f, .28f, .28f, .58f, .94f, 1.f, 1.f, 1.f, 1.f },
	  { .33f, .33f, .33f, .65f, .94f, 1.f, 1.f, 1.f, 1.f }, { .39f, .39f, .39f, .66f, .95f, 1.f, 1.f, 1.f, 1.f } } };

static qboolean fs_on(const edict_t *self)
{
	if (!bot_snfirst)
	{
		bot_snfirst = gi.cvar("bot_snfirst", "0", 0);
		bot_snfirst_b = gi.cvar("bot_snfirst_b", "-1", 0);	// team 2's value in a match of one side against the other, -1 = the same
		bot_snfirst_max = gi.cvar("bot_snfirst_max", "0.4", 0);	// the longest wait, s
		bot_snfirst_gap = gi.cvar("bot_snfirst_gap", "0.5", 0);	// gone for less than this long: the same sight, no new wait
		bot_snfirst_file = gi.cvar("bot_snfirst_file", "", 0);	// "<roster id> <rank>": where the player's times lie among people's, 0.5 = the middle
	}
	return (bot_snfirst_b->value >= 0.f && self->client->resp.team == TEAM2 ? bot_snfirst_b->value : bot_snfirst->value) > 0.f;
}

static void fs_load(void)
{
	static char path[MAX_OSPATH], roster[MAX_OSPATH];
	char line[256], id[64];
	float k;
	if (!strcmp(path, bot_snfirst_file->string) && !strcmp(roster, bot_persona_file->string))
		return;
	Q_strlcpy(path, bot_snfirst_file->string, sizeof(path));
	Q_strlcpy(roster, bot_persona_file->string, sizeof(roster));
	memset(fs_own, 0, sizeof(fs_own));
	FILE *f = path[0] ? fopen(path, "r") : NULL;
	if (path[0] && !f)
		gi.dprintf("BOTFIRST: can't open %s\n", path);
	int n = 0;
	while (f && fgets(line, sizeof(line), f))
	{
		if (line[0] == '#' || sscanf(line, "%63s %f", id, &k) != 2 || !(k > 0.2f && k < 0.8f))
			continue;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p > 0 && p <= FS_MAXP)
			fs_own[p] = k, n++;
	}
	if (f)
	{
		fclose(f);
		gi.dprintf("BOTFIRST: %d personas %s\n", n, path);
	}
}

// its own generator: rand() stays as it is for everything else
static float fs_random(int a, int b)
{
	unsigned int h = (unsigned int)level.framenum * 2654435761u ^ (unsigned int)a * 40503u ^ (unsigned int)b * 9973u ^ (unsigned int)(int)g_edicts[a].s.origin[0] * 31u;
	h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16;
	return (h & 0xffffff) / 16777216.f;
}

void BOTLIB_FirstReset(edict_t *self)
{
	const int i = (int)(self - g_edicts);
	if (i <= 0 || i > MAX_CLIENTS)
		return;
	memset(fs_s[i], 0, sizeof(fs_s[i]));
	memset(&fs_v[i], 0, sizeof(fs_v[i]));
	for (int j = 0; j <= MAX_CLIENTS; j++)
		memset(&fs_s[j][i], 0, sizeof(fs_s[j][i]));
}

static qboolean fs_line(edict_t *self, edict_t *e, const vec3_t eye)
{
	const float z[3] = { 11.f, e->maxs[2] - 4.f, -14.f };
	for (int i = 0; i < 3; i++)
	{
		vec3_t to;
		VectorCopy(e->s.origin, to);
		to[2] += z[i];
		trace_t tr = gi.trace(eye, NULL, NULL, to, self, MASK_OPAQUE);
		if (tr.fraction == 1.f || tr.ent == e)
			return true;
	}
	return false;
}

// every frame after the enemies are looked up: which of them are in line and in the picture, and since when
void BOTLIB_FirstThink(edict_t *self)
{
	if (!self->client || !fs_on(self))
		return;
	const int i = (int)(self - g_edicts), now = level.framenum;
	if (i <= 0 || i > MAX_CLIENTS)
		return;
	if (fs_v[i].frame > now)
		BOTLIB_FirstReset(self);	// a new map
	vec3_t eye, fwd, was;
	AngleVectors(self->client->v_angle, fwd, NULL, NULL);
	const qboolean old = fs_v[i].frame == now - 1;
	VectorCopy(fs_v[i].fwd[(now + 1) % FS_VIEWS], was);	// five frames ago
	if (!old)
		for (int k = 0; k < FS_VIEWS; k++)
			VectorClear(fs_v[i].fwd[k]);
	VectorCopy(fwd, fs_v[i].fwd[now % FS_VIEWS]);
	fs_v[i].frame = now;
	if (self->client->weapon != FindItemByNum(SNIPER_NUM) || !IS_ALIVE(self))
		return;
	fs_load();
	VectorCopy(self->s.origin, eye);
	eye[2] += self->viewheight;
	const float half = (self->client->ps.fov > 1.f ? self->client->ps.fov : 90.f) * 0.5f;
	for (int p = 0; p < num_players; p++)
	{
		edict_t *e = players[p];
		const int j = e ? (int)(e - g_edicts) : 0;
		if (j <= 0 || j > MAX_CLIENTS || e == self || !e->inuse || !e->client || !IS_ALIVE(e) || e->solid == SOLID_NOT || OnSameTeam(self, e))
			continue;
		if (!fs_line(self, e, eye))
			continue;
		fs_sight_t *s = &fs_s[i][j];
		if (!s->line || now - s->line > HZ / 2)
			s->known = s->line && now - s->line <= 3 * HZ;	// how fresh the last line was when this one opened
		s->line = now;
		vec3_t d;
		VectorSubtract(e->s.origin, eye, d);
		d[2] += 11.f;
		const float dist = VectorNormalize(d);
		if (RAD2DEG(acosf(Q_clipf(DotProduct(d, fwd), -1.f, 1.f))) > half + RAD2DEG(atan2f(14.f, fmaxf(dist, 1.f))))
			continue;
		if (!s->in || now - s->in > (int)(bot_snfirst_gap->value * HZ + 0.5f))
		{
			const qboolean known = s->known || (old && DotProduct(was, was) > 0.5f && DotProduct(d, was) >= 0.98481f);	// 10 deg
			const float *t = fs_tab[known ? 1 : 0][dist < 400.f ? 0 : dist < 800.f ? 1 : dist < 1200.f ? 2 : 3];
			const int q = self->bot.skill.persona;
			float u = fs_random(i, j);
			if (q > 0 && q <= FS_MAXP && fs_own[q] > 0.f)
				u = powf(u, 1.f / fs_own[q] - 1.f);
			int w = 0;
			while (w < FS_T - 1 && t[w] < u)
				w++;
			s->start = now;
			s->hold = min(w * HZ / 10, (int)(bot_snfirst_max->value * HZ + 0.5f));
			s->fired = false;
			fs_n[0]++;
			fs_n[1] += s->hold > 0;
			fs_n[2] += s->hold;
		}
		s->in = now;
	}
	if (now >= fs_next || fs_next > now + 60 * HZ)
	{
		fs_next = now + 60 * HZ;
		gi.dprintf("BOTFIRST: cum sights %lu waits %lu tenths %lu frames held %lu shots %lu\n", fs_n[0], fs_n[1], fs_n[2] * 10 / HZ, fs_n[3], fs_n[4]);
	}
}

// the trigger's last word, asked only when everything else would fire
qboolean BOTLIB_FirstHold(edict_t *self)
{
	if (!self->client || !fs_on(self) || !self->enemy || self->client->weapon != FindItemByNum(SNIPER_NUM))
		return false;
	const int i = (int)(self - g_edicts), j = (int)(self->enemy - g_edicts);
	if (i <= 0 || i > MAX_CLIENTS || j <= 0 || j > MAX_CLIENTS)
		return false;
	const fs_sight_t *s = &fs_s[i][j];
	if (!s->in || s->fired || level.framenum - s->in > (int)(bot_snfirst_gap->value * HZ + 0.5f) || level.framenum - s->start >= s->hold)
		return false;
	fs_n[3]++;
	return true;
}

void BOTLIB_FirstShot(edict_t *self, edict_t *enemy)
{
	if (!self->client || !fs_on(self))
		return;
	const int i = (int)(self - g_edicts), j = enemy ? (int)(enemy - g_edicts) : 0;
	if (i <= 0 || i > MAX_CLIENTS)
		return;
	fs_n[4]++;
	if (j > 0 && j <= MAX_CLIENTS)
		fs_s[i][j].fired = true;
}

float BOTLIB_FirstLeft(const edict_t *self)
{
	const int i = (int)(self - g_edicts), j = self->enemy ? (int)(self->enemy - g_edicts) : 0;
	if (i <= 0 || i > MAX_CLIENTS || j <= 0 || j > MAX_CLIENTS)
		return 0.f;
	const fs_sight_t *s = &fs_s[i][j];
	const int left = s->hold - (level.framenum - s->start);
	return left > 0 ? left * FRAMETIME : 0.f;
}
