// botlib_hab.c -- bot_hab (bits, default 0 = off): the player's own habits where V75's bots follow nobody or sit off people's
// level, from people's 10 Hz frames (v79map, an/habx.py, an/habtab.py). bot_hab_file holds, per persona id, rows
//   p <id> legs <hold> <fwd> <back> <rev> <leg>      factors on the fight legs' still / forward / back shares, reversal chance and
//                                                    side leg length (1 = today's legs)
//   p <id> duck <out> <in>                           extra chance to crouch through a still spell out of view / in view
//   p <id> snl <c0> <c1> <c2> <c3> <c4>              cumulative shares of the most rounds a rifle top-up may leave (0..4)
//   p <id> zoom <deep>                               share of zoom-ins that go to 4x
// Measured on V75 against the bots' own players (5 blocks, 45 personas; people's split-half rho in brackets):
//  1 = fight legs: with an enemy in view and the trigger down (or in the second after), bots' sideways legs last 2.7 samples
//      (people 3.1 [0.89], rho 0.04), sideways 0.62 of moving samples (0.68 [0.95]); heading reversals in view 17 a minute (10).
//      fight_move's shares and timing take the player's factors.
//  2 = in view with the trigger up (spray, pistol): bots keep running the route (sideways 0.54 of moving samples, people 0.61
//      [0.92]; back 0.15 against 0.09); legs across the line at the player's chance (row "ulegs <chance> <reversal>")
// 16 = crouch while still out of view: people crouch on 0.38 of their still samples out of view [0.88], bots 0.13 (rho 0.77)
// 32 = the same in view: people 0.69 [0.93], bots 0.46
//  4 = rifle top-ups: under bot_snreload 2 every top-up is at 2 rounds (53% of reloads, people 16%), none at 3+ (people 21%); a
//      limit per magazine is drawn from the player's own rounds-left shares, the fight checks stay; the reload asks from 4 rounds
//      down as bot_snreload 3 does
//  8 = zoom depth: people zoom to 4x/6x in 4% of their scoped time (players' SD 6%), bots never; a zoom-in goes to 4x at the
//      player's share
#include "../g_local.h"
#include "botlib.h"

#define HB_MAXP 256

static cvar_t *bot_hab, *bot_hab_file;
static float hb_uleg[HB_MAXP + 1][2];
static qboolean hb_have_uleg[HB_MAXP + 1];
static float hb_legs[HB_MAXP + 1][5], hb_duck[HB_MAXP + 1][2], hb_snl[HB_MAXP + 1][5], hb_deep[HB_MAXP + 1];
static qboolean hb_have_legs[HB_MAXP + 1], hb_have_duck[HB_MAXP + 1], hb_have_snl[HB_MAXP + 1], hb_have_zoom[HB_MAXP + 1];
static char hb_path[MAX_OSPATH];
static qboolean hb_read;
static struct
{
	int still_frame;	// last frame the bot was still (bits 16/32)
	qboolean duck_ep;	// this still spell crouches
	int carry_until;	// bot_mvh 4: the crouch carried into the next move until this frame
	int snl_lim;		// bit 4: this magazine's top-up limit + 1, 0 = draw one
	qboolean deep;		// bit 8: this zoom-in goes deep
} hb_s[MAX_CLIENTS + 1];
SEAT_STATE(hb_s, 0)
static unsigned long hb_n[8];	// legs scaled, still spells, crouched spells, crouched samples, limits drawn, top-ups held, deep zooms, zooms
static int hb_next;

int BOTLIB_HabBits(void)
{
	if (!bot_hab)
	{
		bot_hab = gi.cvar("bot_hab", "0", 0);
		bot_hab_file = gi.cvar("bot_hab_file", "", 0);
	}
	return (int)bot_hab->value;
}

static void hb_load(void)
{
	if (hb_read && !strcmp(hb_path, bot_hab_file->string))
		return;
	hb_read = true;
	Q_strlcpy(hb_path, bot_hab_file->string, sizeof(hb_path));
	memset(hb_have_legs, 0, sizeof(hb_have_legs));
	memset(hb_have_duck, 0, sizeof(hb_have_duck));
	memset(hb_have_snl, 0, sizeof(hb_have_snl));
	memset(hb_have_zoom, 0, sizeof(hb_have_zoom));
	memset(hb_have_uleg, 0, sizeof(hb_have_uleg));
	if (!hb_path[0])
		return;
	FILE *f = fopen(hb_path, "r");
	if (!f)
	{
		gi.dprintf("HAB: can't open %s\n", hb_path);
		return;
	}
	char line[512], tag[8], id[64], key[16];
	int n = 0;
	while (fgets(line, sizeof(line), f))
	{
		if (line[0] == '#')
			continue;
		float v[6] = { 0 };
		const int k = sscanf(line, "%7s %63s %15s %f %f %f %f %f %f", tag, id, key, &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]);
		if (k < 4 || strcmp(tag, "p"))
			continue;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p <= 0 || p > HB_MAXP)
			continue;
		if (!strcmp(key, "legs") && k >= 8)
		{
			for (int i = 0; i < 5; i++)
				hb_legs[p][i] = v[i];
			hb_have_legs[p] = true;
		}
		else if (!strcmp(key, "duck") && k >= 5)
		{
			hb_duck[p][0] = Q_clipf(v[0], 0.f, 0.95f);
			hb_duck[p][1] = Q_clipf(v[1], 0.f, 0.95f);
			hb_have_duck[p] = true;
		}
		else if (!strcmp(key, "snl") && k >= 8)
		{
			for (int i = 0; i < 5; i++)
				hb_snl[p][i] = v[i];
			hb_have_snl[p] = true;
		}
		else if (!strcmp(key, "ulegs") && k >= 5)
		{
			hb_uleg[p][0] = Q_clipf(v[0], 0.f, 0.9f);
			hb_uleg[p][1] = Q_clipf(v[1], 0.1f, 0.95f);
			hb_have_uleg[p] = true;
		}
		else if (!strcmp(key, "zoom"))
		{
			hb_deep[p] = Q_clipf(v[0], 0.f, 1.f);
			hb_have_zoom[p] = true;
		}
		else
			continue;
		n++;
	}
	fclose(f);
	gi.dprintf("HAB: %d rows from %s\n", n, hb_path);
}

static int hb_persona(const edict_t *self)
{
	if (!self->client)
		return 0;
	const int p = self->bot.skill.persona;
	return p > 0 && p <= HB_MAXP ? p : 0;
}

static int hb_idx(const edict_t *self)
{
	const int i = (int)(self - g_edicts);
	return i > 0 && i <= MAX_CLIENTS ? i : 0;
}

static void hb_stats(void)
{
	if (level.framenum < hb_next)
		return;
	if (hb_next && (hb_n[0] || hb_n[1] || hb_n[4] || hb_n[7]))
		gi.dprintf("HAB legs %lu | still spells %lu crouched %lu samples %lu | top-up limits %lu held %lu | zooms %lu deep %lu\n",
			hb_n[0], hb_n[1], hb_n[2], hb_n[3], hb_n[4], hb_n[5], hb_n[7], hb_n[6]);
	memset(hb_n, 0, sizeof(hb_n));
	hb_next = level.framenum + 60 * HZ;
}

// bit 1: the fight legs' factors (hold, fwd, back, rev, leg length); all 1 without the bit or a row
void BOTLIB_HabLegs(edict_t *self, float *k)
{
	for (int i = 0; i < 5; i++)
		k[i] = 1.f;
	if (!(BOTLIB_HabBits() & 1))
		return;
	hb_load();
	const int p = hb_persona(self);
	if (!p || !hb_have_legs[p])
		return;
	for (int i = 0; i < 5; i++)
		k[i] = hb_legs[p][i];
	hb_n[0]++;
}

// bit 2: in view with the trigger up, the chance of a sideways leg and its reversal chance; 0 without the bit or a row
void BOTLIB_HabULegs(edict_t *self, float *u)
{
	u[0] = u[1] = 0.f;
	if (!(BOTLIB_HabBits() & 2))
		return;
	hb_load();
	const int p = hb_persona(self);
	if (!p || !hb_have_uleg[p])
		return;
	u[0] = hb_uleg[p][0];
	u[1] = hb_uleg[p][1];
}

// bits 16/32: crouch through a still spell at the player's extra chance; runs on the finished command, before pmove
void BOTLIB_HabCmd(edict_t *self, usercmd_t *ucmd)
{
	const int bits = BOTLIB_HabBits();
	if (!(bits & (16 | 32)))
		return;
	hb_load();
	hb_stats();
	const int p = hb_persona(self), i = hb_idx(self);
	if (!p || !i || !hb_have_duck[p] || !IS_ALIVE(self))
		return;
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	// still as people's frames count it: under 40 u/s on the ground (round 1 also asked for no move command: most of the bots'
	// still samples carry one, and the crouch took 0.14 -> 0.18 of a 0.38 target)
	const qboolean still = self->groundentity && sp < BOTLIB_MvhStillSpeed() && ucmd->upmove <= 0 &&
		self->waterlevel == 0 && !self->bot.touching_ladder && !OnLadder(self) && !self->client->bandaging;
	if (!still)
	{
		// bot_tele_pair (v84pair): the end of a still spell out of view, grouped by its crouch (counters only)
		if (hb_s[i].still_frame == level.framenum - 1 && !hb_s[i].carry_until && !self->bot.see_enemies && (bits & 16))
			BOTLIB_TelePairOpen(self, 1, hb_s[i].duck_ep, NULL);
		// bot_mvh 4: out of view a crouched spell carries its crouch into the next move (people crouch-walk out of a hold)
		if (hb_s[i].duck_ep && !self->bot.see_enemies && self->groundentity && ucmd->upmove == 0 && self->waterlevel == 0 &&
			!self->bot.touching_ladder && !self->client->bandaging && !BOTLIB_MvhCarryDrop(self))
		{
			if (!hb_s[i].carry_until)
				hb_s[i].carry_until = level.framenum + (int)(BOTLIB_MvhCarrySeconds() * HZ);
			if (level.framenum < hb_s[i].carry_until)
			{
				hb_s[i].still_frame = level.framenum;	// a stop inside the carry is the same spell
				ucmd->upmove = -400;
				BOTLIB_MvhCarryCount();
				return;
			}
		}
		hb_s[i].still_frame = 0;
		hb_s[i].duck_ep = false;
		hb_s[i].carry_until = 0;
		return;
	}
	hb_s[i].carry_until = 0;
	const int sit = self->bot.see_enemies ? 1 : 0;
	if (!(bits & (sit ? 32 : 16)))
		return;
	if (hb_s[i].still_frame != level.framenum - 1)
	{
		hb_s[i].duck_ep = random() < hb_duck[p][sit];
		hb_n[1]++;
		hb_n[2] += hb_s[i].duck_ep;
	}
	hb_s[i].still_frame = level.framenum;
	if (hb_s[i].duck_ep && ucmd->upmove == 0)
	{
		ucmd->upmove = -400;
		hb_n[3]++;
	}
}

// bit 4: the most rounds a rifle top-up may leave for this magazine (-1 = no opinion: bot_snreload's own rule)
int BOTLIB_HabSnLimit(edict_t *self, int rounds, int max)
{
	if (!(BOTLIB_HabBits() & 4))
		return -1;
	hb_load();
	const int p = hb_persona(self), i = hb_idx(self);
	if (!p || !i || !hb_have_snl[p])
		return -1;
	if (rounds >= max)
	{
		hb_s[i].snl_lim = 0;	// a full magazine: the next one draws again
		return 0;
	}
	if (hb_s[i].snl_lim <= 0 || hb_s[i].snl_lim > 5)
	{
		const float u = random();
		int k = 0;
		while (k < 4 && u > hb_snl[p][k])
			k++;
		hb_s[i].snl_lim = k + 1;
		hb_n[4]++;
	}
	if (rounds > hb_s[i].snl_lim - 1)
		hb_n[5]++;
	return hb_s[i].snl_lim - 1;
}

// bit 8: the zoom a zoom-in goes to (2 or 4); called when the rifle is unscoped and about to scope in
int BOTLIB_HabZoomLevel(edict_t *self)
{
	if (!(BOTLIB_HabBits() & 8))
		return 2;
	hb_load();
	const int p = hb_persona(self), i = hb_idx(self);
	if (!p || !i || !hb_have_zoom[p])
		return 2;
	hb_s[i].deep = random() < hb_deep[p];
	hb_n[7]++;
	hb_n[6] += hb_s[i].deep;
	return hb_s[i].deep ? 4 : 2;
}

qboolean BOTLIB_HabZoomed(edict_t *self)
{
	return (BOTLIB_HabBits() & 8) && self->client && self->client->resp.sniper_mode != SNIPER_1X;
}
