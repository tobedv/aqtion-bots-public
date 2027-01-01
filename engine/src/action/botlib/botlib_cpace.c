// botlib_cpace.c -- bot_cpace (bits, default 0 = off): running speed and contact pace at each player's own level (v76pace).
//
// People against the V73-k2 bots (8 gate blocks, 44 personas; v76pace an/spx.py, an/ctx.py):
//  - speed_mean 204 against the players' 227 u/s. Ground running, turns, corners, strafe runs and the run-up after a stop are at
//    people's level; the gap is in the air: a strafe-jump chain starts from 200 u/s (people's first take-offs 323 u/s mean, 68%
//    at 300+; the bots' 279, 48%), and bots make many slow jumps (chain-like take-offs at 226 u/s against people's 394).
//  - after a lost sight every healthy spray-gun bot presses the last-seen spot for 2 s within 700 u (the rule director): the
//    bots close on it after 26.5% of losses against people's 21.5%, and who does it carries no person (rho -0.08; people's
//    split-half 0.90).
//  - the cover leave draws the player's contact length (bot_pers 8; the table follows the player's contact runs, rho +0.70) but
//    waits for the burst to end, so the realized contact runs follow it at +0.22 (runs 1.48 s against people's 1.27).
//
//  1 = a strafe-jump chain starts only at a take-off speed drawn from the player's own first take-offs (out of contact or in it;
//      bins under 160 u/s left out, at most bot_cpace_cap); one draw holds until a chain starts
//  2 = the press after a lost sight goes with the player's chance (drawn once a loss) and lasts the player's window
//  4 = with bot_cover 1: the leave starts at the drawn contact length whether or not the trigger is down
//  32 = with bot_react 2: after a lost sight, a bot on its way (not only a standing one) goes the lost-contact move to a spot the
//       lost one cannot see when its player's draw says no chase (1 - the hunt row's chance, drawn once a loss). The bots' closing
//       on the last-seen spot is their route running on (route_run 56%, route_hop 16% of the hunts), not the press of bit 2
//  16 = the fight legs' forward share times the player's push factor and the back share over it (people push within 3 s of a
//       sighting 71% of the time, split-half rho 0.93; the bots' push share follows their players at rho +0.30)
//
// <bot_cpace_file> (an/cpbuild.py, ids only, built from names outside git):
//   "<persona id> tko0 <12 CDF values>"  first take-offs out of contact, pre-speed bins 0 40 100 160 200 250 280 300 320 350 400 450
//   "<persona id> tko1 <12 CDF values>"  the same in contact
//   "<persona id> hunt <chance> <window s>"
//   "<persona id> push <factor>"
#include "../g_local.h"
#include "botlib.h"

#define CP_MAXP 256
#define CP_NB 12

static cvar_t *bot_cpace, *bot_cpace_file, *bot_cpace_cap, *bot_cpace_nck;
static char cp_path[MAX_OSPATH];
static qboolean cp_read;
static float cp_tko[CP_MAXP + 1][2][CP_NB];
static qboolean cp_have_tko[CP_MAXP + 1];
static float cp_hunt[CP_MAXP + 1][2];
static float cp_push[CP_MAXP + 1];
static qboolean cp_have_hunt[CP_MAXP + 1];
static const float cp_edge[CP_NB + 1] = { 0, 40, 100, 160, 200, 250, 280, 300, 320, 350, 400, 450, 500 };
static float cp_thr[MAX_CLIENTS + 1];
SEAT_STATE(cp_thr, 0)
static int cp_loss_frame[MAX_CLIENTS + 1];
SEAT_STATE(cp_loss_frame, 0)
static qboolean cp_press[MAX_CLIENTS + 1];
SEAT_STATE(cp_press, 0)
static float cp_win[MAX_CLIENTS + 1];
SEAT_STATE(cp_win, 0)

int BOTLIB_CpaceBits(void)
{
	if (!bot_cpace)
	{
		bot_cpace = gi.cvar("bot_cpace", "0", 0);
		bot_cpace_file = gi.cvar("bot_cpace_file", "", 0);
		bot_cpace_cap = gi.cvar("bot_cpace_cap", "290", 0);
		bot_cpace_nck = gi.cvar("bot_cpace_nck", "1", 0);	// bit 32: no chase unless a draw falls under the chance to this power
	}
	return (int)bot_cpace->value;
}

static void cp_load(void)
{
	if (cp_read && !strcmp(cp_path, bot_cpace_file->string))
		return;
	cp_read = true;
	Q_strlcpy(cp_path, bot_cpace_file->string, sizeof(cp_path));
	memset(cp_have_tko, 0, sizeof(cp_have_tko));
	memset(cp_have_hunt, 0, sizeof(cp_have_hunt));
	for (int i = 0; i <= CP_MAXP; i++)
		cp_push[i] = 1.f;
	if (!cp_path[0])
		return;
	FILE *f = fopen(cp_path, "r");
	if (!f)
	{
		gi.dprintf("CPACE: can't open %s\n", cp_path);
		return;
	}
	char line[512], id[64], key[16];
	int nt = 0, nh = 0;
	while (fgets(line, sizeof(line), f))
	{
		if (line[0] == '#')
			continue;
		int off = 0;
		if (sscanf(line, "%63s %15s%n", id, key, &off) != 2)
			continue;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p <= 0 || p > CP_MAXP)
			continue;
		const char *r = line + off;
		if (!strcmp(key, "tko0") || !strcmp(key, "tko1"))
		{
			const int c = key[3] - '0';
			float v[CP_NB];
			int k = 0, n;
			while (k < CP_NB && sscanf(r, "%f%n", &v[k], &n) == 1)
			{
				r += n;
				k++;
			}
			if (k == CP_NB)
			{
				memcpy(cp_tko[p][c], v, sizeof(v));
				if (c == 1)
				{
					cp_have_tko[p] = true;
					nt++;
				}
			}
		}
		else if (!strcmp(key, "push"))
		{
			float a;
			if (sscanf(r, "%f", &a) == 1 && a > 0.f)
				cp_push[p] = a;
		}
		else if (!strcmp(key, "hunt"))
		{
			float a, b;
			if (sscanf(r, "%f %f", &a, &b) == 2)
			{
				cp_hunt[p][0] = a;
				cp_hunt[p][1] = b;
				cp_have_hunt[p] = true;
				nh++;
			}
		}
	}
	fclose(f);
	gi.dprintf("CPACE: %s: take-offs for %d personas, hunts for %d\n", cp_path, nt, nh);
}

static int cp_idx(edict_t *self)
{
	const int i = (int)(self - g_edicts);
	return i > 0 && i <= MAX_CLIENTS ? i : 0;
}

// bit 1: the take-off speed this bot waits for before a chain starts; base when the bit is off or the persona has no row
float BOTLIB_CpaceTakeoff(edict_t *self, float base)
{
	if (!(BOTLIB_CpaceBits() & 1) || !self->client)
		return base;
	cp_load();
	const int p = self->bot.skill.persona, i = cp_idx(self);
	if (!i || p <= 0 || p > CP_MAXP || !cp_have_tko[p])
		return base;
	if (cp_thr[i] <= 0.f)
	{
		const int c = self->bot.see_enemies || self->bot.aim.engaged ? 1 : 0;
		const float *cdf = cp_tko[p][c];
		const float lo = cdf[2];	// bins under 160 u/s are standing jumps, not chain starts
		const float u = lo + (1.f - lo) * random();
		int k = 3;
		while (k < CP_NB - 1 && cdf[k] < u)
			k++;
		const float prev = cdf[k - 1], w = cdf[k] - prev > 1e-6f ? (u - prev) / (cdf[k] - prev) : 0.5f;
		float t = cp_edge[k] + w * (cp_edge[k + 1] - cp_edge[k]);
		if (t > bot_cpace_cap->value)
			t = bot_cpace_cap->value;
		cp_thr[i] = t > base ? t : base;
	}
	return cp_thr[i];
}

// bit 1: a chain started, the next one draws afresh
void BOTLIB_CpaceTakeoffUsed(edict_t *self)
{
	cp_thr[cp_idx(self)] = 0.f;
}

// bit 2: may the bot press the spot it last saw an enemy at, since_sight s after the loss (loss_frame: the frame it was last seen)
qboolean BOTLIB_CpaceHunt(edict_t *self, float since_sight, int loss_frame, float base_win)
{
	if (!(BOTLIB_CpaceBits() & 2) || !self->client)
		return since_sight < base_win;
	cp_load();
	const int p = self->bot.skill.persona, i = cp_idx(self);
	if (!i || p <= 0 || p > CP_MAXP || !cp_have_hunt[p])
		return since_sight < base_win;
	if (cp_loss_frame[i] != loss_frame)
	{
		cp_loss_frame[i] = loss_frame;
		cp_press[i] = random() < cp_hunt[p][0];
		cp_win[i] = cp_hunt[p][1];
	}
	return cp_press[i] && since_sight < cp_win[i];
}

// bit 4: the cover leave does not wait for the burst to end
qboolean BOTLIB_CpaceLeaveFiring(void)
{
	return (BOTLIB_CpaceBits() & 4) != 0;
}

// bit 16: the factor on the fight legs' forward share (1 without the bit or a row)
float BOTLIB_CpacePushK(edict_t *self)
{
	if (!(BOTLIB_CpaceBits() & 16) || !self->client)
		return 1.f;
	cp_load();
	const int p = self->bot.skill.persona;
	return p > 0 && p <= CP_MAXP ? cp_push[p] : 1.f;
}

// bit 32: no chase after the loss at loss_frame, by the player's draw (false without the bit or a hunt row)
static int cp_nc_frame[MAX_CLIENTS + 1];
SEAT_STATE(cp_nc_frame, 0)
static qboolean cp_nc[MAX_CLIENTS + 1];
SEAT_STATE(cp_nc, 0)
qboolean BOTLIB_CpaceNoChase(edict_t *self, int loss_frame)
{
	if (!(BOTLIB_CpaceBits() & 32) || !self->client)
		return false;
	cp_load();
	const int p = self->bot.skill.persona, i = cp_idx(self);
	if (!i || p <= 0 || p > CP_MAXP || !cp_have_hunt[p])
		return false;
	if (cp_nc_frame[i] != loss_frame)
	{
		cp_nc_frame[i] = loss_frame;
		cp_nc[i] = random() >= powf(cp_hunt[p][0], bot_cpace_nck->value);
	}
	return cp_nc[i];
}
