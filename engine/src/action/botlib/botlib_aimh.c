// botlib_aimh.c -- bot_aimh (bits, default 0 = off): the player's own hand in the aim spring while an enemy is in sight (v75aim).
// The spring (botlib_aim.c ViewFilter0) tracks a seen enemy with one population controller, so its samples carry no persona
// (ownership budget on V73-k2: the largest view owner, rho -0.10; its share sits in reversals, still, micro and small steps).
// Bot_aimh_file holds per persona id, per weapon (spray, sniper, other), the player's in-sight step shares (yaw and pitch steps
// under 5 deg, fov-scaled: still, 0.05-0.2, 0.2-0.5, 0.5-1, 1-2, 2-3.5, 3.5-5) and same-direction share of hand steps, from
// people's recordings with an enemy in sight past the first two samples of the sighting (v75aim an/aimx.py, an/aimtab.py);
// then the share of the start offset their first 1+ deg step after a sighting closes (8 bins). Line "_bot" holds the bots' own.
// Where the aim ends up is kept: a changed step may leave the view at most bot_aimh_tol deg further off the spring's point than
// the spring's own step would.
//  1 = yaw: a spring step under 5 deg takes the player's own size by quantile mapping from the bots' in-sight sizes; direction kept
//  2 = pitch the same
//  4 = direction: a yaw hand step keeps the last hand step's sign at the player's same-direction share (flips at the difference)
//  8 = first step: the spring's first step after the onset (the view 5+ deg off the aim's point) closes the player's own share
//      of the offset, by quantile mapping from the bots' shares
// 16 = while the trigger is down (a shot this frame or the last, or the weapon firing) the tolerance is bot_aimh_ftol instead
//      (round 2: tol 2 read -1.5 ranks against V73-k2 at M4 hits per shot -0.006; tol 1 kept M4 level at -0.5)
#include "../g_local.h"
#include "botlib.h"

#define AH_HB 7
#define AH_W 3
#define AH_FS 8
#define AH_PERW (2 * AH_HB + 1)
#define AH_NCOL (AH_W * AH_PERW)
#define AH_NCOL2 (AH_NCOL + AH_FS)
#define AH_MAXP 256

typedef struct
{
	float hy[AH_W][AH_HB], hp[AH_W][AH_HB], same[AH_W], fs[AH_FS];
	qboolean set, ext;
} aimh_persona_t;

static const float ah_edge[AH_HB + 1] = { 0.f, 0.05f, 0.2f, 0.5f, 1.f, 2.f, 3.5f, 5.f };
static const float ah_fedge[AH_FS + 1] = { 0.f, 0.3f, 0.5f, 0.7f, 0.85f, 1.f, 1.15f, 1.4f, 1.7f };
static cvar_t *bot_aimh, *bot_aimh_file, *bot_aimh_tol, *bot_aimh_ftol;
static aimh_persona_t ah_p[AH_MAXP + 1], ah_bot;
static char ah_path[MAX_OSPATH];
static qboolean ah_read;
static struct
{
	int hand_frame;		// the last frame a yaw hand step was taken in sight
	float hand_sign;
	int onset_frame;	// the last frame the aim was in its onset
	qboolean first_done;
} ah_s[MAX_CLIENTS + 1];
SEAT_STATE(ah_s, 0)
static unsigned ah_stat[6];	// mapped, clamped, flipped, first steps, first clamped, calls
void BOTLIB_AimHReport(void);

int BOTLIB_AimHBits(void)
{
	if (!bot_aimh)
	{
		bot_aimh = gi.cvar("bot_aimh", "0", 0);
		bot_aimh_file = gi.cvar("bot_aimh_file", "", 0);
		bot_aimh_tol = gi.cvar("bot_aimh_tol", "1", 0);
		bot_aimh_ftol = gi.cvar("bot_aimh_ftol", "1", 0);
	}
	return (int)bot_aimh->value;
}

static void BOTLIB_AimHLoad(void)
{
	if (ah_read && !strcmp(ah_path, bot_aimh_file->string))
		return;
	ah_read = true;
	Q_strlcpy(ah_path, bot_aimh_file->string, sizeof(ah_path));
	memset(ah_p, 0, sizeof(ah_p));
	memset(&ah_bot, 0, sizeof(ah_bot));
	if (!ah_path[0])
		return;
	FILE *f = fopen(ah_path, "r");
	if (!f)
	{
		gi.dprintf("BOTAIMH: can't open %s\n", ah_path);
		return;
	}
	char line[2048];
	int n = 0;
	while (fgets(line, sizeof(line), f))
	{
		char id[64];
		int used = 0;
		if (line[0] == '#' || sscanf(line, "%63s%n", id, &used) != 1)
			continue;
		float v[AH_NCOL2];
		const char *s = line + used;
		int k = 0;
		for (; k < AH_NCOL2; k++)
		{
			int u = 0;
			if (sscanf(s, "%f%n", &v[k], &u) != 1)
				break;
			s += u;
		}
		const int p = strcmp(id, "_bot") ? BOTLIB_PERSONA_Find(id) : -1;
		if ((k != AH_NCOL && k != AH_NCOL2) || p == 0 || p > AH_MAXP)
			continue;
		aimh_persona_t *c = p < 0 ? &ah_bot : &ah_p[p];
		for (int w = 0; w < AH_W; w++)
		{
			const float *b = v + w * AH_PERW;
			float sy = 0.f, sp = 0.f;
			for (int i = 0; i < AH_HB; i++)
			{
				sy += c->hy[w][i] = fmaxf(b[i], 0.f);
				sp += c->hp[w][i] = fmaxf(b[AH_HB + i], 0.f);
			}
			for (int i = 0; i < AH_HB; i++)
			{
				c->hy[w][i] = sy > 0.f ? c->hy[w][i] / sy : 1.f / AH_HB;
				c->hp[w][i] = sp > 0.f ? c->hp[w][i] / sp : 1.f / AH_HB;
			}
			c->same[w] = Q_clipf(b[2 * AH_HB], 0.02f, 0.98f);
		}
		c->ext = k == AH_NCOL2;
		if (c->ext)
		{
			float sf = 0.f;
			for (int i = 0; i < AH_FS; i++)
				sf += c->fs[i] = fmaxf(v[AH_NCOL + i], 0.f);
			for (int i = 0; i < AH_FS; i++)
				c->fs[i] = sf > 0.f ? c->fs[i] / sf : 1.f / AH_FS;
		}
		c->set = true;
		n += p > 0;
	}
	fclose(f);
	gi.dprintf("BOTAIMH: in-sight hand habits of %d personas from %s%s\n", n, ah_path, ah_bot.set ? "" : " (no _bot line: off)");
}

static float AH_Cdf(const float *share, const float *edge, int nb, float x)
{
	float acc = 0.f;
	for (int i = 0; i < nb; i++)
	{
		if (x < edge[i + 1] || i == nb - 1)
			return acc + share[i] * Q_clipf((x - edge[i]) / (edge[i + 1] - edge[i]), 0.f, 1.f);
		acc += share[i];
	}
	return 1.f;
}

static float AH_Inv(const float *share, const float *edge, int nb, float u)
{
	float acc = 0.f;
	for (int i = 0; i < nb; i++)
	{
		if (u <= acc + share[i] || i == nb - 1)
			return edge[i] + (edge[i + 1] - edge[i]) * Q_clipf(share[i] > 0.f ? (u - acc) / share[i] : 0.f, 0.f, 1.f);
		acc += share[i];
	}
	return edge[nb];
}

static const aimh_persona_t *AH_Of(const edict_t *self)
{
	if (!BOTLIB_AimHBits() || !self->is_bot || !self->client)
		return NULL;
	BOTLIB_AimHLoad();
	const int p = self->bot.skill.persona;
	return ah_bot.set && p > 0 && p <= AH_MAXP && ah_p[p].set ? &ah_p[p] : NULL;
}

// the aim's onset is running this frame (the turn toward a new enemy has not started)
void BOTLIB_AimHOnset(edict_t *self)
{
	const int cn = (int)(self - g_edicts);
	if (cn <= 0 || cn > MAX_CLIENTS || !BOTLIB_AimHBits())
		return;
	ah_s[cn].onset_frame = level.framenum;
	ah_s[cn].first_done = false;
}

// the spring's step on axis i (d = the spring's point off the view, deg) while it tracks a seen enemy past the onset
float BOTLIB_AimHStep(edict_t *self, int axis, float step, float d)
{
	const aimh_persona_t *c = AH_Of(self);
	const int cn = (int)(self - g_edicts);
	if (!c || cn <= 0 || cn > MAX_CLIENTS || !self->bot.see_enemies || game.framediv != 1)
		return step;
	const int bits = BOTLIB_AimHBits();
	const qboolean trig = self->client->weaponstate == WEAPON_FIRING || (self->client->buttons & BUTTON_ATTACK) ||
		self->bot.aim.last_fire_frame >= level.framenum - 1;
	const float tol = fmaxf((bits & 16) && trig ? bot_aimh_ftol->value : bot_aimh_tol->value, 0.f);
	const float fov = self->client->ps.fov > 1.f ? self->client->ps.fov / 90.f : 1.f;
	const int w = self->client->weapon == FindItemByNum(SNIPER_NUM) ? 1 :
		(self->client->weapon == FindItemByNum(M4_NUM) || self->client->weapon == FindItemByNum(MP5_NUM) ||
		 self->client->weapon == FindItemByNum(DUAL_NUM)) ? 0 : 2;
	float out = step;
	static int next_report;
	if (level.framenum >= next_report || next_report > level.framenum + 60 * HZ)
	{
		BOTLIB_AimHReport();
		next_report = level.framenum + 60 * HZ;
	}
	ah_stat[5]++;
	// bit 8: the first step after the onset closes the player's share of the offset
	if (!axis && (bits & 8) && c->ext && ah_bot.ext && !ah_s[cn].first_done && level.framenum - ah_s[cn].onset_frame <= 3)
	{
		ah_s[cn].first_done = true;
		if (fabsf(d) >= 5.f)
		{
			const float cb = Q_clipf(fabsf(step) / fabsf(d), 0.f, ah_fedge[AH_FS] - 0.001f);
			const float u = AH_Cdf(ah_bot.fs, ah_fedge, AH_FS, cb);
			const float cp = AH_Inv(c->fs, ah_fedge, AH_FS, u);
			float s2 = (d < 0.f ? -1.f : 1.f) * cp * fabsf(d);
			// a first step may fall short as far as people's do; past the point it is held to the tolerance beyond the spring's own
			if (fabsf(d - s2) > fabsf(d - step) + tol && cp > 1.f)
			{
				s2 = d - (d - s2 < 0.f ? -1.f : 1.f) * (fabsf(d - step) + tol);
				ah_stat[4]++;
			}
			ah_stat[3]++;
			return s2;
		}
	}
	if (!(bits & (axis ? 2 : 1)))
		return step;
	const float m = fabsf(step) / fov;
	if (m >= ah_edge[AH_HB])
	{
		if (!axis)
			ah_s[cn].hand_frame = -1;
		return step;
	}
	const float *bs = axis ? ah_bot.hp[w] : ah_bot.hy[w];
	const float *ps = axis ? c->hp[w] : c->hy[w];
	const float u = m < ah_edge[1] ? bs[0] * random() : AH_Cdf(bs, ah_edge, AH_HB, m);
	const float x = AH_Inv(ps, ah_edge, AH_HB, u) * fov;
	float sgn = step < 0.f ? -1.f : step > 0.f ? 1.f : (d < 0.f ? -1.f : 1.f);
	if (!axis && (bits & 4) && x >= ah_edge[1] * fov && ah_s[cn].hand_frame == level.framenum - 1)
	{
		const float pb = ah_bot.same[w], pp = c->same[w];
		const qboolean same = sgn == ah_s[cn].hand_sign;
		if ((same && pp < pb && random() < (pb - pp) / pb) || (!same && pp > pb && random() < (pp - pb) / (1.f - pb)))
		{
			sgn = -sgn;
			ah_stat[2]++;
		}
	}
	out = sgn * x;
	ah_stat[0]++;
	if (fabsf(d - out) > fabsf(d - step) + tol)
	{
		out = d - (d - out < 0.f ? -1.f : 1.f) * (fabsf(d - step) + tol);
		ah_stat[1]++;
	}
	if (!axis)
	{
		ah_s[cn].hand_frame = fabsf(out) >= ah_edge[1] * fov ? level.framenum : -1;
		ah_s[cn].hand_sign = out < 0.f ? -1.f : 1.f;
	}
	return out;
}

void BOTLIB_AimHReport(void)
{
	if (!BOTLIB_AimHBits() || !ah_stat[5])
		return;
	gi.dprintf("BOTAIMH calls %u mapped %u clamped %u flipped %u first %u first_clamped %u\n", ah_stat[5], ah_stat[0], ah_stat[1], ah_stat[2],
		ah_stat[3], ah_stat[4]);
	memset(ah_stat, 0, sizeof(ah_stat));
}
