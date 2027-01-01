// botlib_bandage.c -- bot_band (bits, default 0 = off): how a bot moves while it bandages and while the weapon is still down after
// the bleeding has stopped (client->bandage_stopped, about 2.8 s). People, 720 pickups against V522 (v174people and
// v177sight, no enemy in sight): under 40 u/s on 19% of the first second, 35% of the rest of the bleeding and 33% after it (bots
// 18 / 18 / 9), at 260+ u/s 29 / 22 / 36% (41 / 39 / 6), crouched 8 / 16 / 19% (1 / 1 / 86).
//  1 = no forced crouch: BOTLIB_Healing held the crouch for as long as the weapon was down; bot_fightmove 4 lifted it only while
//      bandaging, so every bot crouch-walked the 2.8 s after it
//  2 = one style a bandage: stand (from about a second in), a walk under a drawn cap, or the bot's own pace. When the bleeding stops
//      most run again. A style never acts with an enemy in sight or in the 0.5 s after, off plain ground, on a link that is not a
//      plain walk, or over a guard, a cover move, a dodge or the stuck watchdog
//  4 = with 2: some standing bandages are crouched and some slow walks are crouch walks, one draw a bandage
// bot_band_file: per persona id "p <id> band <stand> <free>", the player's own shares of the two styles (shrunk to the pool)
#include "../g_local.h"
#include "botlib.h"

#define BD_NOCROUCH	1
#define BD_STYLE	2
#define BD_DUCK		4
#define BD_MAXP		256

// fitted on V522's own spells: the mix whose speeds read like people's (v177sight/an/fitstyle.py)
#define BD_STAND	0.22f
#define BD_FREE		0.49f
#define BD_SLOW		120.f	// u/s: a cap this low is a slow walk

enum { BS_NONE, BS_FREE, BS_CAP, BS_STAND };

static cvar_t *bot_band, *bot_band_file, *bot_bleedout;
static struct
{
	int style, start, stand_from, frame;
	float cap;
	qboolean duck;
	qboolean after;		// the bleeding has stopped
} bd_s[MAX_CLIENTS + 1];
SEAT_STATE(bd_s, 0)
static float bd_share[BD_MAXP + 1][2];
static qboolean bd_have[BD_MAXP + 1], bd_read;
static char bd_path[MAX_OSPATH];
static unsigned long bd_n[10];	// spells, stand, cap, free, frames down, held, capped, yielded, after the bleeding held, crouched
static int bd_next;

int BOTLIB_BandBits(void)
{
	if (!bot_band)
	{
		bot_band = gi.cvar("bot_band", "0", 0);
		bot_band_file = gi.cvar("bot_band_file", "", 0);
	}
	return (int)bot_band->value;
}

// bot_fstop yields to the bandage for as long as the weapon is down, also in the 2.8 s after the bleeding
qboolean BOTLIB_BandOwns(edict_t *self)
{
	return BOTLIB_BandBits() && self->client && (self->client->bandaging || self->client->bandage_stopped);
}

// bot_bleedout 1: no bandage when the bleeding kills first (Do_Bleeding's own steps over the shortest time a bandage takes to stop
// it: BANDAGE_TIME and the frames that put the gun away); the bot keeps its gun for its last seconds. 0 = off
qboolean BOTLIB_BleedsOut(edict_t *self)
{
	if (!bot_bleedout)
		bot_bleedout = gi.cvar("bot_bleedout", "0", 0);
	if (!bot_bleedout->value || !self->client->bleeding)
		return false;
	int bleeding = self->client->bleeding, remain = self->client->bleed_remain, health = self->health;
	const int busy = esp->value && esp_leaderenhance->value && IS_LEADER(self) ? ENHANCED_BANDAGE_TIME : BANDAGE_TIME;
	for (int k = 0; k < busy + 2 && bleeding; k++)
	{
		int step = (int)(bleeding * .2);
		bleeding -= step;
		remain += step > 0 ? step : 1;
		health -= remain / BLEED_TIME;
		remain %= BLEED_TIME;
		if (health <= 0)
			return true;
	}
	return false;
}

qboolean BOTLIB_BandNoCrouch(void)
{
	return (BOTLIB_BandBits() & BD_NOCROUCH) != 0;
}

static void bd_load(void)
{
	if (bd_read && !strcmp(bd_path, bot_band_file->string))
		return;
	bd_read = true;
	Q_strlcpy(bd_path, bot_band_file->string, sizeof(bd_path));
	memset(bd_have, 0, sizeof(bd_have));
	if (!bd_path[0])
		return;
	FILE *f = fopen(bd_path, "r");
	if (!f)
	{
		gi.dprintf("BAND: can't open %s\n", bd_path);
		return;
	}
	char line[256];
	int n = 0;
	while (fgets(line, sizeof(line), f))
	{
		char id[64];
		float st, fr;
		if (sscanf(line, "p %63s band %f %f", id, &st, &fr) != 3)
			continue;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p < 1 || p > BD_MAXP)
			continue;
		bd_share[p][0] = Q_clipf(st, 0.f, 0.6f);
		bd_share[p][1] = Q_clipf(fr, 0.f, 0.95f - bd_share[p][0]);
		bd_have[p] = true;
		n++;
	}
	fclose(f);
	gi.dprintf("BAND: %d rows from %s\n", n, bd_path);
}

static void bd_stats(void)
{
	if (level.framenum < bd_next && bd_next - level.framenum <= 60 * HZ)
		return;
	if (bd_n[0])
		gi.dprintf("BAND bits %d: spells %lu stand %lu cap %lu free %lu | frames %lu held %lu (after the bleeding %lu) capped %lu yielded %lu crouched %lu\n",
			BOTLIB_BandBits(), bd_n[0], bd_n[1], bd_n[2], bd_n[3], bd_n[4], bd_n[5], bd_n[8], bd_n[6], bd_n[7], bd_n[9]);
	bd_next = level.framenum + 60 * HZ;
}

static void bd_draw(edict_t *self, int i)
{
	bd_load();
	const int p = self->bot.skill.persona;
	const qboolean own = p > 0 && p <= BD_MAXP && bd_have[p];
	const float st = own ? bd_share[p][0] : BD_STAND, fr = own ? bd_share[p][1] : BD_FREE, u = random();
	bd_s[i].style = u < st ? BS_STAND : u < st + fr ? BS_FREE : BS_CAP;
	bd_s[i].cap = random() < 0.42f ? 50.f + 60.f * random() : 170.f + 90.f * random();
	bd_s[i].start = level.framenum;
	bd_s[i].stand_from = level.framenum + (int)((0.8f + 0.8f * random()) * HZ);
	bd_s[i].duck = random() < 0.36f;	// people under 40 u/s: 32-37% of the samples
	bd_s[i].after = false;
	bd_n[0]++;
	bd_n[bd_s[i].style == BS_STAND ? 1 : bd_s[i].style == BS_CAP ? 2 : 3]++;
}

// The style that may act this frame
static int bd_style(edict_t *self)
{
	const int i = (int)(self - g_edicts);
	if (!(BOTLIB_BandBits() & BD_STYLE) || i < 1 || i > MAX_CLIENTS || !self->client || bd_s[i].frame != level.framenum || !bd_s[i].style)
		return BS_NONE;
	const bot_t *b = &self->bot;
	const int now = level.framenum;
	if (b->see_enemies || (b->aim.last_seen_frame && now - b->aim.last_seen_frame <= HZ / 2) || !self->groundentity || self->groundentity != g_edicts ||
		self->waterlevel || b->touching_ladder || OnLadder(self) || b->stuck_wander_time > 0 || b->move_wander_time > 0 || BOTLIB_StrafeJumpActive(self) ||
		(b->next_node != INVALID && b->next_node < numnodes && nodes[b->next_node].type != NODE_MOVE))
		return BS_NONE;
	return bd_s[i].style;
}

// In the arbiter, after the layers that lift holds: a standing bandage is a hold, a capped one starts no hop chain
void BOTLIB_BandIntent(edict_t *self, struct bot_intent_s *in)
{
	const int i = (int)(self - g_edicts), now = level.framenum;
	if (!(BOTLIB_BandBits() & BD_STYLE) || i < 1 || i > MAX_CLIENTS || !self->client)
		return;
	const qboolean down = IS_ALIVE(self) && (self->client->bandaging || self->client->bandage_stopped) && (!teamplay->value || team_round_going);
	if (!down)
	{
		bd_s[i].style = BS_NONE;
		return;
	}
	bd_stats();
	if (self->client->bandaging && (!bd_s[i].style || bd_s[i].after || bd_s[i].frame != now - 1))
		bd_draw(self, i);
	else if (!self->client->bandaging && bd_s[i].style && !bd_s[i].after)
	{
		// people run again when the bleeding stops, or stand: a third of the samples after it are under 40 u/s
		bd_s[i].after = true;
		const float u = random();
		if (bd_s[i].style == BS_STAND)
			bd_s[i].style = u < 0.9f ? BS_STAND : BS_FREE;
		else if (bd_s[i].style == BS_CAP && bd_s[i].cap <= BD_SLOW)
			bd_s[i].style = u < 0.3f ? BS_STAND : u < 0.8f ? BS_CAP : BS_FREE;
		else
			bd_s[i].style = u < 0.15f ? BS_STAND : BS_FREE;
	}
	bd_s[i].frame = now;
	bd_n[4]++;
	const int st = bd_style(self);
	bd_n[7] += bd_s[i].style > BS_FREE && !st;
	if (st == BS_CAP && in->speed == INTENT_HOP)
	{
		in->speed = INTENT_RUN;
		in->hop_allowed = false;
	}
	if (st != BS_STAND || now < bd_s[i].stand_from)
		return;
	in->hold_until = now + 1;
	in->hop_allowed = false;
	bd_n[5]++;
	bd_n[8] += bd_s[i].after;
}

// On the finished command: the drawn cap and crouch
void BOTLIB_BandCmd(edict_t *self, usercmd_t *ucmd, qboolean protected_move)
{
	const int cover = BOTLIB_CoverModeNum(self);	// 2 = waiting behind cover; the others are on their way to it
	const int st = bd_style(self);
	if (protected_move || ucmd->upmove != 0 || st <= BS_FREE || BOTLIB_UplinkReplayActive(self) || (cover && cover != 2) || BOTLIB_FightMoveNoCrouch(self))
		return;
	const float wish = sqrtf((float)ucmd->forwardmove * ucmd->forwardmove + (float)ucmd->sidemove * ucmd->sidemove);
	const int i = (int)(self - g_edicts);
	const float cap = bd_s[i].cap;
	if ((BOTLIB_BandBits() & BD_DUCK) && bd_s[i].duck && (st == BS_STAND ? level.framenum >= bd_s[i].stand_from : cap <= BD_SLOW))
	{
		ucmd->upmove = -400;
		bd_n[9]++;
	}
	if (st != BS_CAP)
		return;
	if (wish <= cap)
		return;
	ucmd->forwardmove = (short)(ucmd->forwardmove * cap / wish);
	ucmd->sidemove = (short)(ucmd->sidemove * cap / wish);
	bd_n[6]++;
}
