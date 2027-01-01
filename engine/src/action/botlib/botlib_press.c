// botlib_press.c -- bot_press (bits, default 0 = off): the player's press in a fight, after the enemy drops out of sight (v94fight).
//
// People, 10 Hz frames, 18 maps (v94fight, an/fightfeat.py): when a living enemy drops out of a player's sight, people
// move on toward it (speed along the view at the loss over the next 2 s: people 64 u/s, V93 bots 29; 150 u or more toward it
// within 2 s: people 0.37 of losses, bots 0.27; 100 u or more away: people 0.13, bots 0.18). How much a player presses is one of
// the most reliable fight habits (one-game ICC 0.31, a 20-game mean 0.90) and goes with closing after first sight and pushing in
// sight (r 0.75-0.90 over players). V93's personas barely carry it (spread 0.21 of people's): bot_cover's leave runs every bot
// back along its trail with people's pooled timing, and nothing else acts on the player's own press.
//
// bot_press_file, built outside git from people's games (presstab.py): per persona id the player's press as a deviation in
// people's between-player SDs, shrunk toward people's pooled value by the reliability of the player's own mean:
//   <persona id> <z>          (a persona without a row presses at the pooled value, z = 0)
// Chance of a press for a persona: bot_press_q + bot_press_k x z, clipped to [0, 0.95].
//
//  1 = chase: when a living enemy drops out of sight (the bot alive, on the ground, not bandaging, not on a sniper rifle, not in a
//      cover move for a break, a reload or a bandage), with the persona's chance the bot runs to where it last saw the enemy for
//      up to bot_press_t s (2), until it sees an enemy again, arrives, the step is not safe or the enemy is dead. The chase owns
//      the move after bot_fightmove's hit dodge and before bot_cover; it never touches the trigger or the view
//  2 = with bot_cover 1: a contact draws the persona's chance once; a pressed contact is not left by the peek leave (a break,
//      a reload or a bandage still leave)
//  4 = a BOTPRESS line every 2 minutes (counts only)
//  8 = safe press (v95bundle). In v94fight's screen the exposure cost (exposed 2 s+ +1.0%) came from bit 2, not the chase: PB's
//      excess sat in exposure runs of 5 s or more and in runs with two or more enemies on the bot, while the 3 s after a loss of
//      sight carried a fifth of it. With 8: a pressed contact skips the peek leave only while at most one enemy has a line on the
//      bot and for at most bot_press_hold s (1) past the drawn leave time; a chase does not start when two or more enemies were in
//      sight at once in the last 1 s
#include "../g_local.h"
#include "botlib.h"

#define PR_CHASE	1
#define PR_NOLEAVE	2
#define PR_LOG		4
#define PR_SAFE		8
#define PR_MAXP		256

static cvar_t *bot_press, *bot_press_file, *bot_press_q, *bot_press_k, *bot_press_t, *bot_press_hold, *bot_press_b;
static float pr_z[PR_MAXP + 1];
static qboolean pr_has[PR_MAXP + 1];
static char pr_for[MAX_OSPATH + 2];
static int pr_rows;

typedef struct
{
	qboolean saw;
	edict_t *enemy;
	vec3_t enemy_pos;
	int chase_until;
	vec3_t goal;
	int contact, contact_draw;	// the contact (cover's exposure start) drawn for bit 2, and its draw (1 press, 2 not)
	int multi_frame;			// bit 8: last frame two or more enemies were in sight at once
} pr_state_t;
static pr_state_t pr[MAX_CLIENTS + 1];
SEAT_STATE(pr, 0)
static unsigned long st_loss, st_elig, st_chase, st_resight, st_arrive, st_time, st_unsafe, st_dead, st_frames, st_cdraw, st_cpress, st_noleave;
static unsigned long st_multi, st_safe_lines, st_safe_time;

static void press_cvars(void)
{
	if (bot_press)
		return;
	bot_press = gi.cvar("bot_press", "0", 0);
	bot_press_file = gi.cvar("bot_press_file", "", 0);
	bot_press_q = gi.cvar("bot_press_q", "0.25", 0);
	bot_press_k = gi.cvar("bot_press_k", "0.1", 0);
	bot_press_t = gi.cvar("bot_press_t", "2", 0);
	bot_press_hold = gi.cvar("bot_press_hold", "1", 0);
	bot_press_b = gi.cvar("bot_press_b", "-1", 0);
}

int BOTLIB_PressBits(void)
{
	press_cvars();
	return (int)bot_press->value | (bot_press_b->value > 0 ? (int)bot_press_b->value : 0);
}

// bot_press_b (v96guard, test only, default -1 = bot_press): team 2's bot_press, for head-to-head matches of two lines
static int press_bits(edict_t *self)
{
	press_cvars();
	if (bot_press_b->value >= 0 && self && self->client && self->client->resp.team == TEAM2)
		return (int)bot_press_b->value;
	return (int)bot_press->value;
}

static void press_load(void)
{
	if (!strcmp(pr_for, bot_press_file->string))
		return;
	Q_strlcpy(pr_for, bot_press_file->string, sizeof(pr_for));
	memset(pr_has, 0, sizeof(pr_has));
	pr_rows = 0;
	if (!pr_for[0])
		return;
	FILE *f = fopen(pr_for, "r");
	if (!f)
	{
		gi.dprintf("BOTPRESS: can't open %s\n", pr_for);
		return;
	}
	char line[256], id[64];
	float z;
	while (fgets(line, sizeof(line), f))
	{
		if (line[0] == '#' || sscanf(line, "%63s %f", id, &z) != 2)
			continue;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p <= 0 || p > PR_MAXP)
			continue;
		pr_z[p] = z;
		pr_has[p] = true;
		pr_rows++;
	}
	fclose(f);
	gi.dprintf("BOTPRESS: %d personas from %s\n", pr_rows, pr_for);
}

static pr_state_t *pr_of(edict_t *self)
{
	const int i = (int)(self - g_edicts);
	return i > 0 && i <= MAX_CLIENTS ? &pr[i] : NULL;
}

static float press_chance(edict_t *self)
{
	press_load();
	const int p = self->bot.skill.persona;
	const float z = p > 0 && p <= PR_MAXP && pr_has[p] ? pr_z[p] : 0.f;
	float q = bot_press_q->value + bot_press_k->value * z;
	return q < 0.f ? 0.f : q > 0.95f ? 0.95f : q;
}

static void press_stats(void)
{
	if (!(BOTLIB_PressBits() & PR_LOG))
		return;
	gi.dprintf("BOTPRESS: personas %d; losses %lu eligible %lu chases %lu (ended: resight %lu arrive %lu time %lu unsafe %lu dead %lu) "
		"chase frames %lu; contacts drawn %lu pressed %lu leaves skipped %lu; safe: no chase after 2+ enemies %lu, left at 2+ lines %lu, left on time %lu\n",
		pr_rows, st_loss, st_elig, st_chase, st_resight, st_arrive, st_time, st_unsafe, st_dead, st_frames, st_cdraw, st_cpress, st_noleave,
		st_multi, st_safe_lines, st_safe_time);
}

// bit 2: once per contact (cover's exposure start), whether this persona presses it. True = do not leave it by the peek.
// lines: enemies with a line on the bot; over: seconds the contact has run past the drawn leave time (bit 8)
qboolean BOTLIB_PressSkipLeave(edict_t *self, int contact, int lines, float over)
{
	pr_state_t *s;
	const int bits = press_bits(self);
	if (!(bits & PR_NOLEAVE) || !(s = pr_of(self)) || !contact)
		return false;
	if (s->contact != contact)
	{
		s->contact = contact;
		s->contact_draw = random() < press_chance(self) ? 1 : 2;
		st_cdraw++;
		st_cpress += s->contact_draw == 1;
	}
	if (s->contact_draw == 1 && (bits & PR_SAFE))
	{
		if (lines >= 2)
		{
			st_safe_lines++;
			return false;
		}
		if (over >= bot_press_hold->value)
		{
			st_safe_time++;
			return false;
		}
	}
	if (s->contact_draw == 1)
		st_noleave++;
	return s->contact_draw == 1;
}

static qboolean press_ground_ok(edict_t *self)
{
	return self->groundentity && !self->bot.touching_ladder && self->waterlevel <= 1;
}

// a run this way for 0.4 s is safe: no wall at once, a floor under the first step, no drop or hazard ahead
static qboolean press_safe(edict_t *self, const vec3_t dir)
{
	vec3_t end, down;
	VectorMA(self->s.origin, 32.f, dir, end);
	trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
	if (tr.fraction < 1.f)
		return false;
	VectorCopy(end, down);
	down[2] -= 72.f;
	tr = gi.trace(end, self->mins, self->maxs, down, self, MASK_PLAYERSOLID | MASK_WATER);
	if (tr.fraction == 1.f || (tr.contents & (CONTENTS_LAVA | CONTENTS_SLIME | MASK_WATER)))
		return false;
	return BOTLIB_MoveSafe(self, dir, 0.4f) && BOTLIB_PredictStrafeSafe(self, dir, 0.4f);
}

static qboolean press_enemy_ok(edict_t *self, edict_t *e)
{
	return e && e->inuse && e->client && IS_ALIVE(e) && !OnSameTeam(self, e);
}

// Before the arbiter applies the intent: watch for the loss of sight and start a chase
void BOTLIB_PressIntent(edict_t *self, struct bot_intent_s *i)
{
	const int bits = press_bits(self);
	pr_state_t *s;
	if (!bits || !(s = pr_of(self)) || !self->client)
		return;
	const int now = level.framenum;
	static int next_print;
	if (now >= next_print || next_print > now + 120 * HZ)
	{
		if (next_print)
			press_stats();
		next_print = now + 120 * HZ;
	}
	if (!IS_ALIVE(self) || (teamplay->value && lights_camera_action > 0))
	{
		memset(s, 0, sizeof(*s));
		return;
	}
	const qboolean see = self->bot.see_enemies && self->enemy;
	if (see)
	{
		if (self->bot.enemies_num >= 2)
			s->multi_frame = now;
		s->saw = true;
		s->enemy = self->enemy;
		VectorCopy(self->enemy->s.origin, s->enemy_pos);
		if (s->chase_until > now)
			st_resight++;
		s->chase_until = 0;
		return;
	}
	if (s->saw)
	{
		s->saw = false;
		st_loss++;
		if ((bits & PR_CHASE) && press_enemy_ok(self, s->enemy) && press_ground_ok(self) && !self->client->bandaging &&
			self->client->weapon != FindItemByNum(SNIPER_NUM) && !BOTLIB_CoverRetreating(self))
		{
			st_elig++;
			if ((bits & PR_SAFE) && s->multi_frame && now - s->multi_frame < HZ)
				st_multi++;
			else
			{
				const float u = random(), chance = press_chance(self);
				if (u < chance)
				{
					st_chase++;
					s->chase_until = now + (int)(bot_press_t->value * HZ + 0.5f);
					VectorCopy(s->enemy_pos, s->goal);
					DLOG(BOTLIB_DLogRule(self, "press", "p", chance); BOTLIB_DLogRule(self, "press", "roll", u));
				}
			}
		}
	}
	if (s->chase_until > now)
	{
		i->hold_until = 0;
		self->bot.director.hold_until = 0;
		i->crouch = false;
		i->walk_on_fire = false;
		i->dodge = INTENT_DODGE_NONE;
		if (i->speed < INTENT_RUN)
			i->speed = INTENT_RUN;
	}
}

// In the arbiter, after the hit dodge and before bot_cover: a chase owns the move this frame. True when it did.
qboolean BOTLIB_PressExec(edict_t *self)
{
	pr_state_t *s;
	if (!(press_bits(self) & PR_CHASE) || !(s = pr_of(self)) || !s->chase_until || !IS_ALIVE(self))
		return false;
	const int now = level.framenum;
	if (self->bot.see_enemies)
	{
		st_resight++;
		s->chase_until = 0;
		return false;
	}
	if (now >= s->chase_until)
	{
		st_time++;
		s->chase_until = 0;
		return false;
	}
	if (!press_enemy_ok(self, s->enemy))
	{
		st_dead++;
		s->chase_until = 0;
		return false;
	}
	vec3_t dir;
	VectorSubtract(s->goal, self->s.origin, dir);
	dir[2] = 0;
	if (VectorNormalize(dir) < 48.f)
	{
		st_arrive++;
		s->chase_until = 0;
		return false;
	}
	if (!press_ground_ok(self) || !press_safe(self, dir))
	{
		st_unsafe++;
		s->chase_until = 0;
		return false;
	}
	bot_input_t *bi = &self->bot.bi;
	VectorCopy(dir, bi->dir);
	bi->speed = SPEED_RUN;
	bi->actionflags &= ~(ACTION_CROUCH | ACTION_JUMP | ACTION_BOXJUMP | ACTION_MOVEFORWARD | ACTION_MOVEBACK | ACTION_MOVELEFT | ACTION_MOVERIGHT | ACTION_HOLDPOS);
	self->bot.node_travel_time = 0;
	st_frames++;
	return true;
}

qboolean BOTLIB_PressChasing(edict_t *self)
{
	pr_state_t *s = pr_of(self);
	return s && s->chase_until > level.framenum;
}
