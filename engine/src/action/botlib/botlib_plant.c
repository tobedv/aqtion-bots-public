// botlib_plant.c -- bot_plant (bits, default 0 = off): the player's plant, standing still for a burst at a visible enemy (v95bundle).
//
// People, 10 Hz frames, 18 maps (v94fight an/fightfeat.py): a player stands still (< 40 u/s) on 16% of the frames he
// fires at an enemy in sight; how much is one of the most reliable fight habits (one-game ICC 0.29, a 20-game mean 0.89; with the
// M4 0.30 / 0.90) and goes with standing still under fire. V93's bots stand on 12.6% (-0.94 people's between-player SD) and their
// personas barely carry the player's own level (spread 0.24, slope 0.20): the mover's still class and the directors' walk-on-fire
// set it, and neither holds a stop for a burst.
//
// bot_plant_file, built outside git from people's games (presstab.py --feat still_fire): per persona id the player's plant as a
// deviation in people's between-player SDs, shrunk toward people's pooled value by the reliability of the player's own mean:
//   <persona id> <z>          (a persona without a row plants at the pooled value, z = 0)
// Chance of a plant for a persona: bot_plant_q + bot_plant_k x z, clipped to [0, 0.95].
//
//  1 = plant: at the start of a burst at a visible enemy (the trigger down after bot_plant_gap s (0.4) without it; on the ground,
//      not on a sniper rifle, not bandaging, not hit in the last 1 s, not in a press chase), with the persona's chance the bot holds
//      still for the burst: until the trigger has been up for bot_plant_tail s (0.15), at most bot_plant_max s (1.5). The hit
//      dodge and cover's moves still go first; aim, reaction and the trigger are untouched
//  4 = a BOTPLANT line every 2 minutes (counts only)
// bot_plant_b (v96guard, test only, default -1 = bot_plant): team 2's bot_plant, for head-to-head matches of two lines.
// bot_plant_spread (v96guard, default 0 = off): 1 = a planted burst's shots leave the muzzle with the stance spread of the speed the
// bot had when the plant began (AdjustSpread), so the plant keeps the stop people make but not its accuracy gain.
#include "../g_local.h"
#include "botlib.h"

#define PL_PLANT	1
#define PL_LOG		4
#define PL_MAXP		256

static cvar_t *bot_plant, *bot_plant_file, *bot_plant_q, *bot_plant_k, *bot_plant_gap, *bot_plant_tail, *bot_plant_max, *bot_plant_b, *bot_plant_spread;
static float pl_z[PL_MAXP + 1];
static qboolean pl_has[PL_MAXP + 1];
static char pl_for[MAX_OSPATH + 2];
static int pl_rows;

typedef struct
{
	int last_fire;		// last frame with the trigger down
	int start, until;	// the planted burst: its start and the frame the stop ends
	float pre_speed;	// horizontal speed when the plant began (bot_plant_spread)
} pl_state_t;
static pl_state_t pl[MAX_CLIENTS + 1];
SEAT_STATE(pl, 0)
static unsigned long st_bursts, st_elig, st_plants, st_frames, st_cut_hit, st_cut_max;

static void plant_cvars(void)
{
	if (bot_plant)
		return;
	bot_plant = gi.cvar("bot_plant", "0", 0);
	bot_plant_file = gi.cvar("bot_plant_file", "", 0);
	bot_plant_q = gi.cvar("bot_plant_q", "0.1", 0);
	bot_plant_k = gi.cvar("bot_plant_k", "0.1", 0);
	bot_plant_gap = gi.cvar("bot_plant_gap", "0.4", 0);
	bot_plant_tail = gi.cvar("bot_plant_tail", "0.15", 0);
	bot_plant_max = gi.cvar("bot_plant_max", "1.5", 0);
	bot_plant_b = gi.cvar("bot_plant_b", "-1", 0);
	bot_plant_spread = gi.cvar("bot_plant_spread", "0", 0);
}

int BOTLIB_PlantBits(void)
{
	plant_cvars();
	return (int)bot_plant->value | (bot_plant_b->value > 0 ? (int)bot_plant_b->value : 0);
}

static int plant_bits(edict_t *self)
{
	plant_cvars();
	if (bot_plant_b->value >= 0 && self && self->client && self->client->resp.team == TEAM2)
		return (int)bot_plant_b->value;
	return (int)bot_plant->value;
}

static void plant_load(void)
{
	if (!strcmp(pl_for, bot_plant_file->string))
		return;
	Q_strlcpy(pl_for, bot_plant_file->string, sizeof(pl_for));
	memset(pl_has, 0, sizeof(pl_has));
	pl_rows = 0;
	if (!pl_for[0])
		return;
	FILE *f = fopen(pl_for, "r");
	if (!f)
	{
		gi.dprintf("BOTPLANT: can't open %s\n", pl_for);
		return;
	}
	char line[256], id[64];
	float z;
	while (fgets(line, sizeof(line), f))
	{
		if (line[0] == '#' || sscanf(line, "%63s %f", id, &z) != 2)
			continue;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p <= 0 || p > PL_MAXP)
			continue;
		pl_z[p] = z;
		pl_has[p] = true;
		pl_rows++;
	}
	fclose(f);
	gi.dprintf("BOTPLANT: %d personas from %s\n", pl_rows, pl_for);
}

static float plant_chance(edict_t *self)
{
	plant_load();
	const int p = self->bot.skill.persona;
	const float z = p > 0 && p <= PL_MAXP && pl_has[p] ? pl_z[p] : 0.f;
	const float q = bot_plant_q->value + bot_plant_k->value * z;
	return q < 0.f ? 0.f : q > 0.95f ? 0.95f : q;
}

static qboolean plant_trigger(edict_t *self)
{
	return (self->client->buttons & BUTTON_ATTACK) || self->client->weaponstate == WEAPON_FIRING || (self->bot.bi.actionflags & ACTION_ATTACK);
}

// In the arbiter, after bot_press's intent: a planted burst holds the bot still (the arbiter's hold branch writes the stop)
void BOTLIB_PlantIntent(edict_t *self, struct bot_intent_s *i)
{
	const int bits = plant_bits(self);
	const int cn = (int)(self - g_edicts);
	if (!bits || cn <= 0 || cn > MAX_CLIENTS || !self->client)
		return;
	pl_state_t *s = &pl[cn];
	const int now = level.framenum;
	static int next_print;
	if (now >= next_print || next_print > now + 120 * HZ)
	{
		if (next_print && (bits & PL_LOG))
			gi.dprintf("BOTPLANT: personas %d; bursts in sight %lu eligible %lu planted %lu; planted frames %lu; cut by a hit %lu by the cap %lu\n",
				pl_rows, st_bursts, st_elig, st_plants, st_frames, st_cut_hit, st_cut_max);
		next_print = now + 120 * HZ;
	}
	if (!IS_ALIVE(self) || (teamplay->value && lights_camera_action > 0))
	{
		memset(s, 0, sizeof(*s));
		return;
	}
	const qboolean firing = plant_trigger(self);
	const qboolean hit_recent = self->bot.aim.last_hit_frame > 0 && now - self->bot.aim.last_hit_frame < HZ;
	if (firing && self->bot.see_enemies && self->enemy && now - s->last_fire > (int)(bot_plant_gap->value * HZ + 0.5f))
	{
		st_bursts++;
		if ((bits & PL_PLANT) && self->groundentity && !self->bot.touching_ladder && self->waterlevel <= 1 && !self->client->bandaging &&
			self->client->weapon != FindItemByNum(SNIPER_NUM) && !hit_recent && !BOTLIB_PressChasing(self))
		{
			st_elig++;
			const float u = random(), chance = plant_chance(self);
			if (u < chance)
			{
				DLOG(BOTLIB_DLogRule(self, "plant", "p", chance); BOTLIB_DLogRule(self, "plant", "roll", u));
				st_plants++;
				s->start = now;
				s->until = now + 1;
				s->pre_speed = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
			}
		}
	}
	if (firing)
		s->last_fire = now;
	if (!s->until)
		return;
	if (hit_recent && now > s->start)
	{
		st_cut_hit++;
		s->until = 0;
		return;
	}
	if (now - s->start >= (int)(bot_plant_max->value * HZ + 0.5f))
	{
		st_cut_max++;
		s->until = 0;
		return;
	}
	if (firing)
		s->until = now + (int)(bot_plant_tail->value * HZ + 0.5f) + 1;
	if (s->until <= now)
	{
		s->until = 0;
		return;
	}
	i->hold_until = now + 1;
	i->speed = INTENT_STOP;
	i->dodge = INTENT_DODGE_NONE;
	i->walk_on_fire = false;
	st_frames++;
}

qboolean BOTLIB_Planting(edict_t *self)
{
	const int cn = (int)(self - g_edicts);
	return plant_bits(self) && cn > 0 && cn <= MAX_CLIENTS && pl[cn].until > level.framenum;
}

// bot_plant_spread: the speed AdjustSpread reads for a planted bot (its speed when the plant began); negative = its own velocity
float BOTLIB_PlantSpreadSpeed(edict_t *self)
{
	plant_cvars();
	if (bot_plant_spread->value <= 0 || !self->is_bot || !BOTLIB_Planting(self))
		return -1.f;
	return pl[self - g_edicts].pre_speed;
}
