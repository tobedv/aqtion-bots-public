// botlib_weap.c -- bot_weap (bits, default 0 = off; v109weap): weapon handling from people's games, after a
// playtest of V102 (a sniper out of bullets kept trying to shoot; snipers went to the pistol with rounds left; rifle accuracy
// felt low and even; pistol fights were full auto). People: the gate's 40 pickups a map (720 games, compute path); V102: 414 gate
// games. Every number below is from v109weap (an/weapev.py, an/weapread.py).
//
//  1 = an empty magazine with spare mags and an enemy in sight: the bot does what people do at that distance, at once. People
//      leave an empty rifle in 0.2-0.4 s (median) when the enemy is under 1000 u, almost always for the pistol or knife (reload
//      5% of those spells under 500 u, 14% at 500-1000, 43% beyond); with an M4 they reload (76% / 91% / 95%). V102 held the empty
//      rifle (median 2.5 s) because the rifle is never reloaded with an enemy seen in 1.5 s, and the pistol needed the enemy
//      within 200 u facing it; an empty M4 waited up to 1-2.5 s to break the line. The draw is made once per empty spell, at the
//      first frame with an enemy in sight: "reload" starts the reload now (the fight gates and the cover hold are skipped for
//      this spell), "pistol" draws the pistol while the threat lasts (3 s), then the usual rule takes the rifle back and reloads
//  2 = a rifle with 1-2 rounds and an enemy close goes to the pistol at people's rate per second for its rounds and the enemy's
//      distance, in place of at once (V102: every time within 500 u, back to the rifle in 80% of cases; people 20%). Held while
//      the threat lasts, as before
//  4 = rifle shots wait for the aim to sit within a distance in units of the target (bot_weap_snlin, x the bot's aim skill and
//      bot_staraim), not within fixed angles: V102's settle (3 deg) and cone (+1 deg) let far shots go 27 u off (median) and near
//      ones 17 u, so its hits per shot ran .46 / .36 / .28 / .22 by distance band (people flat at .31-.33)
//  16 = MK23 rhythm: after a shot the trigger stays up for a pause drawn from the bot's player's (bot_weap_file: the share of
//      their in-sight gaps of 0.5 s or more, people .43, V102 .21, player SD .175; the pooled shape of those pauses). The
//      pause is drawn with the chance that lifts the bot's own share of long gaps to its player's
//  32 = console line BOTWEAP with the counters every 60 s (no effect on play)
//
// bot_weap_file: "<persona id> pis <long-gap share>" lines (ids only, built from names: keep outside git), one
// "* pis <pooled share> <bot share> c1 .. c8" line (the pooled long gaps' CDF at 0.5 0.6 0.7 0.8 1.0 1.2 1.5 2.0 s) and one
// "* snr ..." line (bit 2's rates).
#include "../g_local.h"
#include "botlib.h"

#define WP_MAXP 256
#define WP_NB 8

static cvar_t *bot_weap, *bot_weap_file, *bot_weap_snlin, *bot_weap_pcycle, *bot_weap_snrate, *bot_weap_b;
static cvar_t *bot_rifar, *bot_rifar_b, *bot_rifar_file;
static float wp_rifar[WP_MAXP + 1];	// per persona: the player's trigger pace (0 = not in the file)
static float wp_pis[WP_MAXP + 1];	// per persona: the player's long-gap share (<0 = not in the file)
static float wp_pis_pool = 0.43f, wp_pis_bot = 0.21f;
static float wp_cdf[WP_NB] = { 0.30f, 0.50f, 0.60f, 0.68f, 0.78f, 0.85f, 0.92f, 1.0f };
static const float wp_edge[WP_NB + 1] = { 0.45f, 0.55f, 0.65f, 0.75f, 0.95f, 1.15f, 1.45f, 2.0f, 2.0f };
static float wp_snrate[2][3] = { { 0.20f, 0.08f, 0.02f }, { 0.12f, 0.05f, 0.01f } };	// bit 2 defaults; "* snr" line
static char wp_path[MAX_OSPATH];
static qboolean wp_read;

static struct
{
	int e_gun, e_choice;	// bit 1: the empty primary of the spell (0 = none), the drawn answer (0 = not drawn, 1 reload, 2 pistol)
	int sl_frame, sl_on;	// bit 2: the last draw's frame; the pistol is held for the low rifle while the threat lasts
	int p_gun, p_rds, p_hold;	// bit 16: the gun and MK23 rounds on the last command, the frame the pause ends
} wp[MAX_CLIENTS + 1];
SEAT_STATE(wp, 0)
static unsigned long wp_stat[10];	// empty spells drawn, reload, pistol; low-rifle draws, switches; pistol shots, pauses, pause frames

int BOTLIB_WeapBits(void)
{
	if (!bot_weap)
	{
		bot_weap = gi.cvar("bot_weap", "0", 0);
		bot_weap_file = gi.cvar("bot_weap_file", "", 0);
		bot_weap_snlin = gi.cvar("bot_weap_snlin", "20", 0);	// bit 4: the rifle's fire tolerance in units at the target
		bot_weap_pcycle = gi.cvar("bot_weap_pcycle", "0.3", 0);	// bit 16: s from a shot to the MK23's next possible one
		bot_weap_snrate = gi.cvar("bot_weap_snrate", "1", 0);	// bit 2: scale on people's switch rates
		bot_weap_b = gi.cvar("bot_weap_b", "-1", 0);	// test only: team 2's bot_weap (head to head); negative = bot_weap
	}
	return (int)bot_weap->value | (bot_weap_b->value > 0 ? (int)bot_weap_b->value : 0);
}

// this bot's bits: bot_weap_b on team 2 when it is set (v96guard's head-to-head form)
int BOTLIB_WeapBitsOf(edict_t *self)
{
	BOTLIB_WeapBits();
	if (bot_weap_b->value >= 0 && self && self->client && self->client->resp.team == TEAM2)
		return (int)bot_weap_b->value;
	return (int)bot_weap->value;
}

static int wp_cn(const edict_t *self)
{
	const int cn = (int)(self - g_edicts);
	return (cn > 0 && cn <= MAX_CLIENTS && self->client) ? cn : 0;
}

static void wp_load(void)
{
	if (wp_read && !strcmp(wp_path, bot_weap_file->string))
		return;
	wp_read = true;
	Q_strlcpy(wp_path, bot_weap_file->string, sizeof(wp_path));
	for (int i = 0; i <= WP_MAXP; i++)
		wp_pis[i] = -1.f;
	if (!wp_path[0])
		return;
	FILE *f = fopen(wp_path, "r");
	if (!f)
	{
		gi.dprintf("BOTWEAP: can't open %s\n", wp_path);
		return;
	}
	char line[512], id[64], key[16];
	int n = 0;
	while (fgets(line, sizeof(line), f))
	{
		float v[2 + WP_NB];
		if (line[0] == '#')
			continue;
		const int k = sscanf(line, "%63s %15s %f %f %f %f %f %f %f %f %f %f", id, key, &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6],
			&v[7], &v[8], &v[9]);
		if (k >= 8 && !strcmp(id, "*") && !strcmp(key, "snr"))
		{
			for (int i = 0; i < 6; i++)
				wp_snrate[i / 3][i % 3] = fmaxf(v[i], 0.f);
			continue;
		}
		if (k < 3 || strcmp(key, "pis"))
			continue;
		if (!strcmp(id, "*"))
		{
			wp_pis_pool = Q_clipf(v[0], 0.f, 1.f);
			if (k >= 4)
				wp_pis_bot = Q_clipf(v[1], 0.f, 0.95f);
			if (k >= 4 + WP_NB)
				for (int b = 0; b < WP_NB; b++)
					wp_cdf[b] = Q_clipf(v[2 + b], 0.f, 1.f);
			continue;
		}
		const int p = BOTLIB_PERSONA_Find(id);
		if (p <= 0 || p > WP_MAXP)
			continue;
		wp_pis[p] = Q_clipf(v[0], 0.f, 1.f);
		n++;
	}
	fclose(f);
	gi.dprintf("BOTWEAP: pistol rhythm of %d personas from %s (pooled long share %.2f, bots' own %.2f)\n", n, wp_path, wp_pis_pool, wp_pis_bot);
}

// ---- bit 1
// people's share of reloads among the spells that end in a reload or a switch, by gun and the enemy's distance at the start
static float wp_reload_share(int gun, float dist)
{
	if (gun == SNIPER_NUM)
		return dist < 500.f ? 0.05f : dist < 1000.f ? 0.14f : 0.43f;
	if (gun == M4_NUM || gun == MP5_NUM)
		return dist < 500.f ? 0.76f : dist < 1000.f ? 0.91f : 0.95f;
	return 1.f;
}

int BOTLIB_WeapEmpty(edict_t *self, int primary, qboolean pistol_ok, qboolean threat, qboolean clips)
{
	const int cn = wp_cn(self);
	const qboolean own = (BOTLIB_EmptyBits(self) & 1) != 0;	// bot_empty 1: his player's answer, the knife too
	if ((!(BOTLIB_WeapBitsOf(self) & 1) && !own) || !cn)
		return 0;
	if (wp[cn].e_gun != primary)
	{
		wp[cn].e_gun = primary;
		wp[cn].e_choice = 0;
	}
	if (!wp[cn].e_choice)
	{
		edict_t *en = self->enemy;
		const qboolean seen = self->bot.see_enemies && en && en->inuse;
		if (!seen && own && !BOTLIB_EmptySeen(self, NULL) && BOTLIB_EmptyFight(self))
			return clips ? wp[cn].e_choice = 1 : 0;	// the enemy went a second ago or more: people reload
		if (!seen && !(own && BOTLIB_EmptySeen(self, NULL)))
			return 0;
		float d;
		if (seen)
			d = VectorDistance(self->s.origin, en->s.origin);
		else
			BOTLIB_EmptySeen(self, &d);
		wp[cn].e_choice = own ? BOTLIB_EmptyDraw(self, primary, d, pistol_ok, clips) : 0;
		if (!wp[cn].e_choice && !clips)
			return 0;
		if (!wp[cn].e_choice)
			wp[cn].e_choice = random() < wp_reload_share(primary, d) ? 1 : 2;
		wp_stat[0]++;
		wp_stat[min(wp[cn].e_choice, 2)]++;
		if (bot_debug->value)
			gi.dprintf("%s WEAP empty %s at %.0f u: %s\n", self->client->pers.netname, FindItemByNum(primary)->pickup_name, d,
				wp[cn].e_choice == 1 ? "reload" : wp[cn].e_choice == 2 ? "pistol" : "knife");
	}
	if (wp[cn].e_choice == 3)
		wp[cn].e_choice = BOTLIB_EmptyKnife(self);
	if (wp[cn].e_choice == 3)
		return 3;
	if (own)
		threat = BOTLIB_EmptyFight(self);
	if (wp[cn].e_choice == 2 && !pistol_ok)
		wp[cn].e_choice = 1;	// the pistol is dry too
	if (wp[cn].e_choice == 1 && !clips)
		return 0;
	if (wp[cn].e_choice == 2 && !threat)
		return 0;	// the fight is over: the usual rule takes the rifle back and reloads it
	return wp[cn].e_choice;
}

int BOTLIB_WeapEmptyChoice(edict_t *self)
{
	const int cn = wp_cn(self);
	return cn && self->client->weapon && self->client->weapon->typeNum == wp[cn].e_gun ? wp[cn].e_choice : 0;
}

void BOTLIB_WeapEmptyEnd(edict_t *self)
{
	const int cn = wp_cn(self);
	if (cn)
		wp[cn].e_gun = wp[cn].e_choice = 0;
}

qboolean BOTLIB_WeapReloadNow(edict_t *self)
{
	const int cn = wp_cn(self);
	return ((BOTLIB_WeapBitsOf(self) | BOTLIB_EmptyBits(self)) & 1) && cn && wp[cn].e_choice == 1 && self->client->weapon &&
		self->client->weapon->typeNum == wp[cn].e_gun;
}

// ---- bit 2
// people's switches from the rifle to the pistol per second of rifle time with an enemy in sight, by rounds left (1, 2) and the
// enemy's distance (< 300, 300-500, 500+): bot_weap_file's "* snr r1<300 r1<500 r1+ r2<300 r2<500 r2+" line

// called in place of the SSG-low rule; true = the pistol now. dist < 0: no enemy in sight
qboolean BOTLIB_WeapSnLow(edict_t *self, int rounds, float dist, qboolean threat)
{
	const int cn = wp_cn(self);
	if (!cn)
		return false;
	wp_load();
	if (!threat)
	{
		wp[cn].sl_on = 0;
		wp[cn].sl_frame = 0;
		return false;
	}
	if (wp[cn].sl_on)
		return true;
	if (dist < 0.f || rounds < 1 || rounds > 2)
		return false;
	const float dt = wp[cn].sl_frame ? fminf((level.framenum - wp[cn].sl_frame) * FRAMETIME, 1.f) : 0.2f;
	wp[cn].sl_frame = level.framenum;
	const float h = wp_snrate[rounds - 1][dist < 300.f ? 0 : dist < 500.f ? 1 : 2] * bot_weap_snrate->value;
	wp_stat[3]++;
	if (random() < 1.f - expf(-h * dt))
	{
		wp[cn].sl_on = 1;
		wp_stat[4]++;
		return true;
	}
	return false;
}

// bot_rifar (default 0 = off): factor on the scoped rifle's fire tolerance at 800+ u, blended in from 600 u, nothing nearer.
// bot_rifar_file: "<roster id> <factor>" a line, the player's own trigger pace, times the factor above; no line = 1
// bot_rifar_b (test only, default -1 = bot_rifar): team 2's
static void wp_rifar_load(void)
{
	static char path[MAX_OSPATH], roster[MAX_OSPATH];	// the rows sit at the roster's own numbers: another roster, read again
	char want[MAX_OSPATH], people[MAX_OSPATH], line[256], id[64], rest;
	float k;
	Q_strlcpy(want, bot_rifar_file->string, sizeof(want));
	Q_strlcpy(people, bot_persona_file->string, sizeof(people));
	if (!strcmp(path, want) && !strcmp(roster, people))
		return;
	Q_strlcpy(path, want, sizeof(path));
	Q_strlcpy(roster, people, sizeof(roster));
	memset(wp_rifar, 0, sizeof(wp_rifar));
	FILE *f = path[0] ? fopen(path, "r") : NULL;
	if (path[0] && !f)
		gi.dprintf("BOTRIFAR: can't open %s\n", path);
	int n = 0;
	qboolean cut = false;
	while (f && fgets(line, sizeof(line), f))
	{
		const qboolean tail = cut;	// the rest of a line longer than the buffer is no line of its own
		cut = !strchr(line, '\n');
		if (tail || line[0] == '#' || sscanf(line, "%63s %f %c", id, &k, &rest) != 2 || !(k > 0.f && k < 100.f))
			continue;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p > 0 && p <= WP_MAXP)
			wp_rifar[p] = k, n++;
	}
	if (f)
	{
		fclose(f);
		gi.dprintf("BOTRIFAR: %d personas %s\n", n, path);
	}
}

static float BOTLIB_RifarK(edict_t *self)
{
	if (!bot_rifar)
	{
		bot_rifar = gi.cvar("bot_rifar", "0", 0);
		bot_rifar_b = gi.cvar("bot_rifar_b", "-1", 0);
		bot_rifar_file = gi.cvar("bot_rifar_file", "", 0);
	}
	float k = self->client->resp.team == TEAM2 && bot_rifar_b->value >= 0.f ? bot_rifar_b->value : bot_rifar->value;
	edict_t *e = self->enemy && self->enemy->client ? self->enemy : self->bot.aim.percept_enemy;
	if (k <= 0.f || !e || !e->client || self->client->weapon != FindItemByNum(SNIPER_NUM) || self->client->ps.fov >= 89.f)
		return 1.f;
	wp_rifar_load();
	const int p = self->bot.skill.persona;
	if (p > 0 && p <= WP_MAXP && wp_rifar[p] > 0.f)
		k *= wp_rifar[p];
	return 1.f + (Q_clipf(k, 0.2f, 5.f) - 1.f) * Q_clipf((VectorDistance(self->s.origin, e->s.origin) - 600.f) / 200.f, 0.f, 1.f);
}

// ---- bit 4
// the rifle's fire tolerance (deg) at this distance: bot_weap_snlin units, wider for weaker aim (x1.2 at the bottom of the skill
// range, x0.8 at the top) and by bot_staraim's factor
float BOTLIB_WeapRifleTol(edict_t *self, float dist)
{
	const float sa = Q_clipf((self->bot.skill.aim + 1.f) * 0.5f, 0.f, 1.f);
	float t = bot_weap_snlin->value * (1.2f - 0.4f * sa);
	if (self->bot.skill.star_m > 0.f)
		t *= self->bot.skill.star_m;
	if (practice_on)
		t *= PRACTICE_RifleErr(self, true);
	t *= BOTLIB_RifarK(self);
	return RAD2DEG(atan2f(t, fmaxf(dist, 1.f)));
}

// ---- bit 16, on the bot's final command
void BOTLIB_WeapPistolCmd(edict_t *self, usercmd_t *ucmd)
{
	const int cn = wp_cn(self);
	if (BOTLIB_WeapBits() & 32)
		BOTLIB_WeapReport();
	if (!(BOTLIB_WeapBitsOf(self) & 16) || !cn || self->deadflag != DEAD_NO)
		return;
	gclient_t *cl = self->client;
	const int gun = cl->weapon ? cl->weapon->typeNum : 0;
	if (gun != MK23_NUM)
	{
		wp[cn].p_gun = gun;
		wp[cn].p_hold = 0;
		return;
	}
	if (wp[cn].p_gun == MK23_NUM && cl->mk23_rds < wp[cn].p_rds && cl->mk23_rds > 0 && self->bot.see_enemies)
	{
		wp_load();
		const int p = self->bot.skill.persona;
		const float s = (p > 0 && p <= WP_MAXP && wp_pis[p] >= 0.f) ? wp_pis[p] : wp_pis_pool;
		const float h = s > wp_pis_bot ? (s - wp_pis_bot) / (1.f - wp_pis_bot) : 0.f;
		wp_stat[5]++;
		if (random() < h)
		{
			const float u = random();
			int b = 0;
			while (b < WP_NB - 1 && u > wp_cdf[b])
				b++;
			const float lo = wp_edge[b], hi = wp_edge[b + 1] > lo ? wp_edge[b + 1] : lo + 0.5f;
			const float gap = lo + (hi - lo) * random();
			const int hold = (int)((gap - bot_weap_pcycle->value) * HZ + 0.5f);
			if (hold > 0)
			{
				wp[cn].p_hold = level.framenum + hold;
				wp_stat[6]++;
				wp_stat[7] += hold;
			}
		}
	}
	wp[cn].p_gun = gun;
	wp[cn].p_rds = cl->mk23_rds;
	if (level.framenum < wp[cn].p_hold)
		ucmd->buttons &= ~BUTTON_ATTACK;
}

void BOTLIB_WeapReport(void)
{
	static int next;
	if (!bot_weap || !((int)bot_weap->value & 32) || (level.framenum < next && next <= level.framenum + 120 * HZ))
		return;
	next = level.framenum + 60 * HZ;
	gi.dprintf("BOTWEAP cum: empty draws %lu reload %lu pistol %lu | low rifle draws %lu to pistol %lu | MK23 shots %lu pauses %lu frames %lu\n",
		wp_stat[0], wp_stat[1], wp_stat[2], wp_stat[3], wp_stat[4], wp_stat[5], wp_stat[6], wp_stat[7]);
}
