// botlib_fstop.c -- bot_fstop (bits, default 0 = off): when the player stops to shoot (v178moves).
//
// People, 10 Hz frames, 18 maps, 3,513 pickups: a player fires 16% of his M4, MP5 and pistol shots at an enemy in sight while
// standing (< 40 u/s), 9-24% from player to player (20-game reliability 0.90). V522's bots stand on 12.6% whoever they play
// (slope 0.10 on their own player). A person's stop comes inside a burst, the later the likelier, and is short: 2 samples in the
// middle, 7 at the 90th percentile. bot_plant (v95bundle) held whole bursts on top of today's standing and failed on kills, M4
// accuracy and standing; here a stop is a short part of a burst, and its time is taken from standing without firing.
//
// bot_fstop_file, built outside git (an/mktab.py), per persona id:
//   <persona id> <stop> <move>	chance of a stop per 0.1 s of a burst; chance to run through a stop today's code asks for
//
//  1 = both chances. With bot_fdodge a stop waits for the end of the running leg. It ends with the trigger, a hit, a cover move, or its drawn length (bot_fstop_len s in the mean)
//  2 = pay back: every sample stood in a stop of bit 1 is owed, and while something is owed a stand in contact without firing is
//      strafed out of (bot_still 2's move); a run-through stop pays too. Ladders are never touched
//  4 = a BOTFSTOP line a minute (cumulative counts)
//  8 = the chance of a stop goes with the range as people's does: they fire .095 / .147 / .224 of these shots standing at under 400,
//      400-800 and over 800 u, the bots without bit 1 .092 / .125 / .138 and with it .111 / .149 / .163. bot_fstop_rk holds the three factors
// bot_fstop_pk (1 = off): factor on the chance of a stop with the MK23. People stand on fewer of their pistol shots (8.5%) than of
//      their M4 shots (10.2%), the table's bots on more (11.2 v 9.6), and the pistol's trigger gaps in a stop are standing without firing
// bot_fstop_b, bot_fstop_pk_b: team 2's values for the head-to-head form (-1 = the same as team 1's)
#include "../g_local.h"
#include "botlib.h"

#define FS_STOP		1
#define FS_PAY		2
#define FS_LOG		4
#define FS_RANGE	8
#define FS_MAXP		256
#define FS_OWE_MAX	(5 * HZ)

static cvar_t *bot_fstop, *bot_fstop_b, *bot_fstop_file, *bot_fstop_len, *bot_fstop_rk, *bot_fstop_pk, *bot_fstop_pk_b;
static float fs_stop[FS_MAXP + 1], fs_move[FS_MAXP + 1];
static char fs_for[MAX_OSPATH + 2];
static int fs_rows;

typedef struct
{
	int last_fire, until, again;	// last trigger-down frame; the running stop's end; no new stop before
	qboolean held, through;			// today's code holds the bot in this burst; the drawn answer to it
	int side, side_until;			// the leg that runs through a stop
	int owe;
	int wait;						// a drawn stop waits for the end of a running leg until this frame
} fs_state_t;
static fs_state_t fs[MAX_CLIENTS + 1];
SEAT_STATE(fs, 0)
static unsigned long n_fire, n_elig, n_stop, n_stopf, n_still, n_cut_trig, n_cut_hit, n_held, n_through, n_paid;

static int fs_bits(edict_t *self)
{
	if (!bot_fstop)
	{
		bot_fstop = gi.cvar("bot_fstop", "0", 0);
		bot_fstop_b = gi.cvar("bot_fstop_b", "-1", 0);
		bot_fstop_file = gi.cvar("bot_fstop_file", "", 0);
		bot_fstop_len = gi.cvar("bot_fstop_len", "0.4", 0);
		bot_fstop_rk = gi.cvar("bot_fstop_rk", "0.15,0.8,3.5", 0);
		bot_fstop_pk = gi.cvar("bot_fstop_pk", "1", 0);
		bot_fstop_pk_b = gi.cvar("bot_fstop_pk_b", "-1", 0);
	}
	if (bot_fstop_b->value >= 0.f && self->client && self->client->resp.team == TEAM2)
		return (int)bot_fstop_b->value;
	return (int)bot_fstop->value;
}

static void fs_load(void)
{
	if (!strcmp(fs_for, bot_fstop_file->string))
		return;
	Q_strlcpy(fs_for, bot_fstop_file->string, sizeof(fs_for));
	memset(fs_stop, 0, sizeof(fs_stop));
	memset(fs_move, 0, sizeof(fs_move));
	fs_rows = 0;
	FILE *f = fs_for[0] ? fopen(fs_for, "r") : NULL;
	if (!f)
	{
		gi.dprintf("BOTFSTOP: can't open %s\n", fs_for);
		return;
	}
	char line[256], id[64];
	float a, c;
	while (fgets(line, sizeof(line), f))
	{
		if (line[0] == '#' || sscanf(line, "%63s %f %f", id, &a, &c) != 3)
			continue;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p <= 0 || p > FS_MAXP)
			continue;
		fs_stop[p] = Q_clipf(a, 0.f, 0.5f);
		fs_move[p] = Q_clipf(c, 0.f, 0.95f);
		fs_rows++;
	}
	fclose(f);
	gi.dprintf("BOTFSTOP: %d personas from %s\n", fs_rows, fs_for);
}

static float fs_range(edict_t *self)
{
	float k[3] = { 0.15f, 0.8f, 3.5f };
	sscanf(bot_fstop_rk->string, "%f,%f,%f", &k[0], &k[1], &k[2]);
	const float d = VectorDistance(self->s.origin, self->enemy->s.origin);
	return k[d < 400.f ? 0 : d < 800.f ? 1 : 2];
}

static float fs_pistol(edict_t *self)
{
	if (self->client->weapon != FindItemByNum(MK23_NUM))
		return 1.f;
	return bot_fstop_pk_b->value >= 0.f && self->client->resp.team == TEAM2 ? bot_fstop_pk_b->value : bot_fstop_pk->value;
}

static qboolean fs_gun(edict_t *self)
{
	const gitem_t *w = self->client->weapon;
	return w == FindItemByNum(M4_NUM) || w == FindItemByNum(MP5_NUM) || w == FindItemByNum(MK23_NUM) || w == FindItemByNum(DUAL_NUM);
}

static void fs_print(void)
{
	static int next;
	if (level.framenum < next && next <= level.framenum + 60 * HZ)
		return;
	if (next)
		gi.dprintf("BOTFSTOP personas %d firing %lu eligible %lu stops %lu frames %lu still %lu cut by the trigger %lu by a hit %lu | held %lu run through %lu | paid %lu\n",
			fs_rows, n_fire, n_elig, n_stop, n_stopf, n_still, n_cut_trig, n_cut_hit, n_held, n_through, n_paid);
	next = level.framenum + 60 * HZ;
}

// In the arbiter, after bot_plant's intent
void BOTLIB_FstopIntent(edict_t *self, struct bot_intent_s *i)
{
	const int bits = fs_bits(self);
	const int cn = (int)(self - g_edicts);
	if (!(bits & FS_STOP) || cn <= 0 || cn > MAX_CLIENTS || !self->client)
		return;
	fs_load();
	if (bits & FS_LOG)
		fs_print();
	fs_state_t *s = &fs[cn];
	const int now = level.framenum, tick = HZ / 10 > 0 ? HZ / 10 : 1, p = self->bot.skill.persona;
	if (!IS_ALIVE(self) || (teamplay->value && lights_camera_action > 0) || s->last_fire > now)
	{
		memset(s, 0, sizeof(*s));
		return;
	}
	const qboolean fire = (self->client->buttons & BUTTON_ATTACK) || self->client->weaponstate == WEAPON_FIRING || (self->bot.bi.actionflags & ACTION_ATTACK);
	const qboolean hit = self->bot.aim.last_hit_frame > 0 && now - self->bot.aim.last_hit_frame < HZ / 2;
	const float v2 = self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1];
	if (fire)
		s->last_fire = now;
	if (s->until > now)
	{
		if (!fire || hit || BOTLIB_BandOwns(self))
		{
			n_cut_trig += !fire;
			n_cut_hit += fire;
			s->until = 0;
			s->again = now + 3 * tick;
		}
		else
		{
			i->hold_until = now + 1;
			i->speed = INTENT_STOP;
			i->dodge = INTENT_DODGE_NONE;
			i->walk_on_fire = false;
			n_stopf++;
			if (v2 < 1600.f)
			{
				n_still++;
				if (s->owe < FS_OWE_MAX)
					s->owe++;
			}
			if (TELE_OwnOn())
				TELE_Own(self, TOWN_MREQ, "stop");
			return;
		}
	}
	if (!fire || p <= 0 || p > FS_MAXP || !fs_gun(self) || !self->bot.see_enemies || !self->enemy || !self->groundentity || self->bot.touching_ladder ||
		self->waterlevel > 1 || self->client->bandaging || BOTLIB_BandOwns(self) || i->edge || BOTLIB_FightMoveNearLadder(self) || BOTLIB_CoverRetreating(self) || BOTLIB_PressChasing(self))
	{
		s->held = false;
		s->side_until = s->wait = 0;
		return;
	}
	n_fire++;
	const qboolean held = i->hold_until > now || i->speed == INTENT_STOP;
	if (held && !s->held)
	{
		s->through = random() < fs_move[p];
		n_held++;
		n_through += s->through;
		if (s->through && s->owe > -FS_OWE_MAX)
			s->owe -= 3 * tick;
		if (s->through)
		{
			s->side = random() < 0.5f ? INTENT_DODGE_LEFT : INTENT_DODGE_RIGHT;
			s->side_until = now + (int)((0.3f + 0.35f * random()) * HZ);
		}
	}
	s->held = held;
	if ((held && s->through) || now < s->side_until)
	{
		i->hold_until = 0;
		self->bot.director.hold_until = 0;
		i->speed = INTENT_WALK;
		if (i->dodge == INTENT_DODGE_NONE)
			i->dodge = s->side;
		if (TELE_OwnOn())
			TELE_Own(self, TOWN_MREQ, "through");
		return;
	}
	if (held || hit || now < s->again || now % tick)
		return;
	if (now >= s->wait)
	{
		n_elig++;
		const float u = random(), chance = fs_stop[p] * fs_pistol(self) * ((bits & FS_RANGE) ? fs_range(self) : 1.f);
		if (u >= chance)
			return;
		DLOG(BOTLIB_DLogRule(self, "fight-stop", "p", chance); BOTLIB_DLogRule(self, "fight-stop", "roll", u));
		s->wait = now + HZ;
	}
	if (BOTLIB_MoverLegRunning(self))
		return;
	s->wait = 0;
	// the first sample of a stop is the slowing down; the length after it has people's long tail
	const float len = 0.1f + bot_fstop_len->value * (0.4f - 0.6f * logf(fmaxf(random(), 0.02f)));
	s->until = now + (int)(len * HZ + random());
	s->again = s->until + 3 * tick;
	n_stop++;
	i->hold_until = now + 1;
	i->speed = INTENT_STOP;
	i->dodge = INTENT_DODGE_NONE;
	i->walk_on_fire = false;
}

// bot_fstop 2: standing in contact without firing is run out of while a stop is owed
qboolean BOTLIB_FstopOwes(edict_t *self)
{
	const int cn = (int)(self - g_edicts);
	return (fs_bits(self) & FS_PAY) && cn > 0 && cn <= MAX_CLIENTS && fs[cn].owe > 0 && !BOTLIB_BandOwns(self);
}

void BOTLIB_FstopPaid(edict_t *self, int frames)
{
	const int cn = (int)(self - g_edicts);
	if (cn <= 0 || cn > MAX_CLIENTS)
		return;
	fs[cn].owe -= frames;
	n_paid += frames;
}
