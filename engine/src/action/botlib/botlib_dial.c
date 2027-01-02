// botlib_dial.c -- bot_dial: the opening dial, part 1: how far forward a bot stands at the go (the time the countdown ends).
//   1  his player's own place: the draw of the opening way (bot_lanes) leans to ways that lie further forward or back at the go, so that the
//      mean of his draws lies at the mean for his gun plus his player's own difference (dial.tsv)
//   2  the same lean for everybody, bot_dial_all hundredths of the way
//   4  his player's own ways from bot_dial_dir/<map>.lanep in place of bot_route_dir's
// Files in bot_dial_dir: <map>.way (own spot, other side's spot, for each way of <map>.lanes the share of the way to the other start that lies
// behind it at the go) and bot_dial_file (persona id, hundredths, rounds). Both are made from people's matches (rating of the way: walking).

#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"
#include "botlib_model.h"

#define DIAL_MEN 1024
#define DIAL_PULL 20.f		// the strongest lean: e^(20 x .1) = 7.4 times the weight for a way a tenth further on

static cvar_t *bot_dial, *bot_dial_b, *bot_dial_k, *bot_dial_all;
static struct { short persona; float go; } dial[DIAL_MEN];
static int dial_n;
static float dial_way[BM_LANES_MAX_SPOTS][BM_LANES_MAX_SPOTS][BM_LANES_MAX];
static qboolean dial_ok;
static struct { unsigned long draws, asked, pulled; double want, got; } dst;

int BOTLIB_DialBits(const edict_t *self)
{
	if (!bot_dial)
	{
		bot_dial = gi.cvar("bot_dial", "0", 0);
		bot_dial_b = gi.cvar("bot_dial_b", "-1", 0);	// team 2's, -1 = the same
		bot_dial_k = gi.cvar("bot_dial_k", "1", 0);	// times the player's own difference
		bot_dial_all = gi.cvar("bot_dial_all", "0", 0);
	}
	return (int)(self && self->client && bot_dial_b->value >= 0.f && self->client->resp.team == TEAM2 ? bot_dial_b->value : bot_dial->value);
}

qboolean BOTLIB_DialAny(int bit)
{
	BOTLIB_DialBits(NULL);
	return ((int)bot_dial->value & bit) || (bot_dial_b->value >= 0.f && ((int)bot_dial_b->value & bit));
}

void BOTLIB_DialLoad(void)
{
	char path[MAX_OSPATH], line[1024], id[64];
	const cvar_t *dir = gi.cvar("bot_dial_dir", "", 0), *file = gi.cvar("bot_dial_file", "dial.tsv", 0);
	BOTLIB_DialBits(NULL);
	dial_n = 0;
	dial_ok = false;
	memset(&dst, 0, sizeof(dst));
	for (int a = 0; a < BM_LANES_MAX_SPOTS; a++)
		for (int b = 0; b < BM_LANES_MAX_SPOTS; b++)
			for (int l = 0; l < BM_LANES_MAX; l++)
				dial_way[a][b][l] = -1.f;
	if (!dir->string[0] || (!bot_dial->value && bot_dial_b->value <= 0.f))
		return;
	Q_snprintf(path, sizeof(path), "%s/%s", dir->string, file->string);
	FILE *f = fopen(path, "r");
	if (f)
	{
		float go;
		while (fgets(line, sizeof(line), f) && dial_n < DIAL_MEN)
			if (line[0] != '#' && sscanf(line, "%63s %f", id, &go) == 2 && (dial[dial_n].persona = (short)BOTLIB_PERSONA_Find(id)) > 0)
				dial[dial_n++].go = go * 0.01f;
		fclose(f);
	}
	Q_snprintf(path, sizeof(path), "%s/%s.way", dir->string, level.mapname);
	int rows = 0;
	if ((f = fopen(path, "r")))
	{
		while (fgets(line, sizeof(line), f))
		{
			int a, b, n, at;
			if (line[0] == '#' || sscanf(line, "%d %d %d%n", &a, &b, &n, &at) != 3 || a < 0 || b < 0 || a >= BM_LANES_MAX_SPOTS || b >= BM_LANES_MAX_SPOTS || n > BM_LANES_MAX)
				continue;
			const char *p = line + at;
			for (int l = 0, used; l < n && sscanf(p, "%f%n", &dial_way[a][b][l], &used) == 1; l++)
				p += used;
			rows++;
		}
		fclose(f);
	}
	dial_ok = rows > 0;
	gi.dprintf("BOTDIAL: %s, %d men, %d pairs of starts\n", level.mapname, dial_n, rows);
}

// base: the weights of the bot's draw without his own habits; hab: his habits' factors, leaned here
void BOTLIB_DialLean(const edict_t *self, int spot, int foe, int nl, const float *base, float *hab)
{
	const int bits = BOTLIB_DialBits(self);
	if (!(bits & 3) || !dial_ok || spot < 0 || foe < 0 || spot >= BM_LANES_MAX_SPOTS || foe >= BM_LANES_MAX_SPOTS)
		return;
	const float *f = dial_way[spot][foe];
	float want = bits & 2 ? bot_dial_all->value * 0.01f : 0.f, w = 0.f, m = 0.f;
	if (bits & 1)
		for (int i = 0; i < dial_n; i++)
			if (dial[i].persona == self->bot.skill.persona)
				want += bot_dial_k->value * dial[i].go;
	for (int l = 0; l < nl; l++)
		if (f[l] >= 0.f)
			w += base[l], m += base[l] * f[l];
	dst.draws++;
	if (w <= 0.f || want == 0.f)
		return;
	const float to = m / w + want;
	float lo = -DIAL_PULL, hi = DIAL_PULL, mid = 0.f, at = 0.f;
	for (int k = 0; k < 24; k++)
	{
		mid = 0.5f * (lo + hi);
		float s = 0.f, v = 0.f;
		for (int l = 0; l < nl; l++)
			if (f[l] >= 0.f)
			{
				const float q = base[l] * hab[l] * expf(mid * (f[l] - m / w));
				s += q, v += q * f[l];
			}
		if (s <= 0.f)
			return;
		at = v / s;
		if (at < to)
			lo = mid;
		else
			hi = mid;
	}
	for (int l = 0; l < nl; l++)
		if (f[l] >= 0.f)
			hab[l] *= expf(mid * (f[l] - m / w));
	dst.asked++;
	dst.pulled += fabsf(mid) > DIAL_PULL - 0.01f;
	dst.want += want;
	dst.got += at - m / w;
}

// how far forward way l lies at the go, -1 unknown
float BOTLIB_DialWay(int spot, int foe, int l)
{
	return dial_ok && spot >= 0 && foe >= 0 && spot < BM_LANES_MAX_SPOTS && foe < BM_LANES_MAX_SPOTS && l >= 0 && l < BM_LANES_MAX ? dial_way[spot][foe][l] : -1.f;
}

void BOTLIB_DialPrint(void)
{
	if (dst.draws)
		gi.dprintf("BOTDIAL: draws %lu leaned %lu, at the limit %lu, asked for %.2f hundredths a draw, the weights give %.2f\n", dst.draws, dst.asked, dst.pulled,
			dst.asked ? 100.0 * dst.want / dst.asked : 0.0, dst.asked ? 100.0 * dst.got / dst.asked : 0.0);
}

// bot_dial_log 1, for tests: where each bot is, every half second of the countdown
void BOTLIB_DialHalf(const edict_t *self)
{
	static cvar_t *log;
	if (!log)
		log = gi.cvar("bot_dial_log", "0", 0);
	if (log->value && teamplay->value && lights_camera_action > 0 && lights_camera_action < 43 && lights_camera_action % 5 == 1)
		gi.dprintf("AHHALF slot %d team %d lca %d at %.0f %.0f %.0f\n", (int)(self - g_edicts) - 1, self->client->resp.team, lights_camera_action, self->s.origin[0], self->s.origin[1], self->s.origin[2]);
}
