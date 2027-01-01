// botlib_still.c -- bot_still (bits, default 0 = off): less standing in contact when not firing (v99still).
//
// The gate's compute path (5 v 5 rounds at ACTION, 10 Hz rows, still = under 20 u/s of horizontal speed) splits still20 into
// alone, in contact (an enemy in sight, seen by one or under fire) not firing, and firing. On 4 V93 blocks against the gate's 40
// pickups a map (v99still an/stillwhy.py), contact-not-firing rows read still 0.072 for the bots and 0.049 for
// people (+2.6 people's game SDs):
//   ladders  0.022 of the bots' contact rows are still rows on a ladder, nearly all climbing (still20 counts a climb as still);
//            people's up-or-down still rows are 0.009. Bots climb about 2.5 times as much as people in and out of contact, and
//            the route search prices a ladder link at 0.75 of its length (bot_movetune)
//   flat     standing still on the ground 0.046 against 0.040: the excess sits in the 0.1-0.3 s after a burst (0.013 against
//            0.005), reloads and weapon switches (0.010 against 0.007), spread over the route, dodge and hold branches and the
//            outnumbered guard's zeroed moves; people stand less there and strafe (side 0.5, forward 0.4 of their moving rows)
//
//  1 = ladder price in contact: while the bot has seen an enemy or been hit in the last bot_still_lsec s (3), every ladder link
//      costs bot_still_ladder more (600 u) in its path searches, except for a bot on a ladder or with a ladder node as its
//      current or next node
//  2 = keep moving in contact: after the guards, a bot that has stood (under 20 u/s) for bot_still_wait s (0.1) in contact (an
//      enemy seen or a hit in the last bot_still_csec s, 1), not shooting, on the ground, off ladders and water, not on the sniper
//      rifle, not in a plant, strafes with the persona's chance (one roll a standing spell): one leg of 0.5-1.5 x bot_still_flip s
//      (0.6), side checked for walls and floor as the fight dodge, uncrouched. Smokes: the stills carry a move command far more
//      often than a stand (blocked by a wall or a mate, crouched after a burst, a reversal, the outnumbered guard), so the spell
//      is read from the bot's own speed, not its command
//  4 = a BOTSTILL line every 2 minutes (counts only)
//  8 = with 1: the ladder price applies always, not only in contact
// 16 = with 2: contact also when an enemy within 2500 u has a line to the bot's eye or chest (the gate's sidecar contact; the bot
//      need not have seen it)
// bot_still_b (test only, default -1 = bot_still): team 2's bot_still, for head-to-head matches of two lines.
// bot_still_file, built outside git from people's games: per persona id the player's still share in contact not firing as a
// deviation in people's between-player SDs, shrunk toward the pooled value by the reliability of the player's own mean:
//   <persona id> <z>          (a persona without a row uses z = 0)
// Chance of a strafe for a standing spell: bot_still_q - bot_still_k x z, clipped to [0, 0.95].
#include "../g_local.h"
#include "botlib.h"

#define ST_LADDER	1
#define ST_MOVE		2
#define ST_LOG		4
#define ST_ALWAYS	8
#define ST_GEO		16
#define ST_MAXP		256

static cvar_t *bot_still, *bot_still_ladder, *bot_still_lsec, *bot_still_csec, *bot_still_file, *bot_still_q, *bot_still_k, *bot_still_flip, *bot_still_wait, *bot_still_b;
static float st_z[ST_MAXP + 1];
static qboolean st_has[ST_MAXP + 1];
static char st_for[MAX_OSPATH + 2];
static int st_rows;

typedef struct
{
	qboolean was;		// standing in contact on the last frame
	qboolean on;		// this spell strafes
	int side;			// INTENT_DODGE_LEFT / RIGHT
	int until;			// frame the strafe leg ends
	int still_n;		// frames stood in contact so far
	int moved;			// frame the layer last wrote the move
	vec3_t pdir[4];		// bot_still 4: the move's direction on the last 4 frames
	int geo_frame;		// bot_still 16: last check of the enemies' lines, and its answer
	qboolean geo;
} st_state_t;
static st_state_t stl[MAX_CLIENTS + 1];
SEAT_STATE(stl, 0)
static unsigned long c_spells, c_moved, c_frames, c_blocked, c_lroutes;
static unsigned long c_still[6], c_mv[5];	// moving command but still: blocked 24 u ahead, direction reversed in 4 frames, speed under 60, crouched, other
	// still frames in contact on the ground, not shooting: command stand, hold flag, trigger down (no shot), moving command, ladder/air/water, sniper

static void still_cvars(void)
{
	if (bot_still)
		return;
	bot_still = gi.cvar("bot_still", "0", 0);
	bot_still_ladder = gi.cvar("bot_still_ladder", "600", 0);
	bot_still_lsec = gi.cvar("bot_still_lsec", "3", 0);
	bot_still_csec = gi.cvar("bot_still_csec", "1", 0);
	bot_still_file = gi.cvar("bot_still_file", "", 0);
	bot_still_q = gi.cvar("bot_still_q", "0.5", 0);
	bot_still_k = gi.cvar("bot_still_k", "0.15", 0);
	bot_still_flip = gi.cvar("bot_still_flip", "0.6", 0);
	bot_still_wait = gi.cvar("bot_still_wait", "0.1", 0);
	bot_still_b = gi.cvar("bot_still_b", "-1", 0);
}

int BOTLIB_StillBits(void)
{
	still_cvars();
	return (int)bot_still->value | (bot_still_b->value > 0 ? (int)bot_still_b->value : 0);
}

static int still_bits(edict_t *self)
{
	still_cvars();
	if (bot_still_b->value >= 0 && self && self->client && self->client->resp.team == TEAM2)
		return (int)bot_still_b->value;
	return (int)bot_still->value;
}

static void still_load(void)
{
	if (!strcmp(st_for, bot_still_file->string))
		return;
	Q_strlcpy(st_for, bot_still_file->string, sizeof(st_for));
	memset(st_has, 0, sizeof(st_has));
	st_rows = 0;
	if (!st_for[0])
		return;
	FILE *f = fopen(st_for, "r");
	if (!f)
	{
		gi.dprintf("BOTSTILL: can't open %s\n", st_for);
		return;
	}
	char line[256], id[64];
	float z;
	while (fgets(line, sizeof(line), f))
	{
		if (line[0] == '#' || sscanf(line, "%63s %f", id, &z) != 2)
			continue;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p <= 0 || p > ST_MAXP)
			continue;
		st_z[p] = z;
		st_has[p] = true;
		st_rows++;
	}
	fclose(f);
	gi.dprintf("BOTSTILL: %d personas from %s\n", st_rows, st_for);
}

static float still_chance(edict_t *self)
{
	still_load();
	const int p = self->bot.skill.persona;
	const float z = p > 0 && p <= ST_MAXP && st_has[p] ? st_z[p] : 0.f;
	const float q = bot_still_q->value - bot_still_k->value * z;
	return q < 0.f ? 0.f : q > 0.95f ? 0.95f : q;
}

static qboolean in_contact(edict_t *self, float secs)
{
	const bot_aim_state_t *a = &self->bot.aim;
	const int w = (int)(secs * HZ + 0.5f);
	return self->bot.see_enemies || (a->last_seen_frame > 0 && level.framenum - a->last_seen_frame <= w) ||
		(a->last_hit_frame > 0 && level.framenum - a->last_hit_frame <= w);
}

// bot_still 16: an enemy within 2500 u has a line (opaque world only, as the gate's sidecar) from its eye to the bot's eye or chest
static qboolean geo_contact(edict_t *self, st_state_t *s)
{
	const int now = level.framenum;
	if (now - s->geo_frame < (HZ / 10 > 0 ? HZ / 10 : 1) && now >= s->geo_frame)
		return s->geo;
	s->geo_frame = now;
	s->geo = false;
	vec3_t me = { self->s.origin[0], self->s.origin[1], self->s.origin[2] + 22.f }, ch = { self->s.origin[0], self->s.origin[1], self->s.origin[2] + 8.f };
	for (int i = 0; i < num_players && !s->geo; i++)
	{
		edict_t *e = players[i];
		if (!e || e == self || !e->inuse || !e->client || !IS_ALIVE(e) || OnSameTeam(self, e) || VectorDistance(self->s.origin, e->s.origin) > 2500.f)
			continue;
		vec3_t he = { e->s.origin[0], e->s.origin[1], e->s.origin[2] + e->viewheight };
		trace_t tr = gi.trace(he, NULL, NULL, me, NULL, MASK_OPAQUE);
		if (tr.fraction < 1.f)
			tr = gi.trace(he, NULL, NULL, ch, NULL, MASK_OPAQUE);
		s->geo = tr.fraction >= 1.f;
	}
	return s->geo;
}

// Around the model's path searches (with BOTLIB_ReactRouteCost): the ladder price, or 0
void BOTLIB_StillRouteCost(edict_t *self, qboolean on)
{
	const int bits = still_bits(self);
	float c = 0.f;
	const bot_t *b = &self->bot;
	// not for a bot on a ladder or at one: priced there it turns back on the rungs (a smoke climbed more, not less)
	const qboolean at_ladder = b->touching_ladder || OnLadder(self) ||
		(b->current_node >= 0 && b->current_node < numnodes && (nodes[b->current_node].type == NODE_LADDER || nodes[b->current_node].type == NODE_LADDER_UP ||
			nodes[b->current_node].type == NODE_LADDER_DOWN)) ||
		(b->next_node >= 0 && b->next_node < numnodes && (nodes[b->next_node].type == NODE_LADDER || nodes[b->next_node].type == NODE_LADDER_UP ||
			nodes[b->next_node].type == NODE_LADDER_DOWN));
	if (on && (bits & ST_LADDER) && self->client && IS_ALIVE(self) && !at_ladder && ((bits & ST_ALWAYS) || in_contact(self, bot_still_lsec->value)))
	{
		c = bot_still_ladder->value;
		c_lroutes++;
	}
	BOTLIB_NAV_SetLadderCost(c);
}

// After the guards and the persona pace, before the stuck watchdog: true when this frame's move was written here
qboolean BOTLIB_StillMove(edict_t *self)
{
	const qboolean owes = BOTLIB_FstopOwes(self);
	const int bits = still_bits(self) | (owes ? ST_MOVE : 0);
	const int cn = (int)(self - g_edicts);
	static int next_print;
	const int now = level.framenum;
	if ((BOTLIB_StillBits() & ST_LOG) && (now >= next_print || next_print > now + 120 * HZ))
	{
		if (next_print)
			gi.dprintf("BOTSTILL: bits %d personas %d; standing spells in contact %lu, strafed %lu (%lu frames, blocked %lu); ladder-priced path searches %lu; "
				"still in contact, not shooting: stand %lu hold %lu trigger %lu moving %lu (blocked %lu reversed %lu slow %lu crouched %lu other %lu) off-ground %lu sniper %lu\n",
				bits, st_rows, c_spells, c_moved, c_frames, c_blocked, c_lroutes, c_still[0], c_still[1], c_still[2], c_still[3], c_mv[0], c_mv[1], c_mv[2], c_mv[3], c_mv[4], c_still[4], c_still[5]);
		next_print = now + 120 * HZ;
	}
	if (!(bits & ST_MOVE) || cn <= 0 || cn > MAX_CLIENTS || !self->client)
		return false;
	st_state_t *s = &stl[cn];
	bot_input_t *bi = &self->bot.bi;
	// shooting: a shot is going off (the trigger held while the gun cannot fire is not firing: a reload, a switch, a dry trigger)
	const int ws = self->client->weaponstate;
	const qboolean trig = (bi->actionflags & ACTION_ATTACK) || (self->client->buttons & BUTTON_ATTACK);
	const qboolean firing = ws == WEAPON_FIRING || (trig && ws == WEAPON_READY);
	const qboolean standing = (bi->speed < 1.f || (bi->dir[0] == 0.f && bi->dir[1] == 0.f)) &&
		!(bi->actionflags & (ACTION_MOVEFORWARD | ACTION_MOVEBACK | ACTION_MOVELEFT | ACTION_MOVERIGHT | ACTION_JUMP | ACTION_BOXJUMP | ACTION_MOVEUP | ACTION_MOVEDOWN));
	const qboolean eligible = IS_ALIVE(self) && !(teamplay->value && lights_camera_action > 0) && team_round_going && self->groundentity &&
		!self->bot.touching_ladder && !OnLadder(self) && self->waterlevel <= 1 && !firing && !BOTLIB_Planting(self) &&
		self->client->weapon != FindItemByNum(SNIPER_NUM) && (in_contact(self, bot_still_csec->value) || ((bits & ST_GEO) && geo_contact(self, s)));
	if ((bits & ST_LOG) && IS_ALIVE(self) && team_round_going && !(teamplay->value && lights_camera_action > 0) && !firing && in_contact(self, bot_still_csec->value) &&
		self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1] < 400.f && self->groundentity && !self->bot.touching_ladder &&
		!(bi->actionflags & ACTION_HOLDPOS) && !standing && !trig && self->client->weapon != FindItemByNum(SNIPER_NUM))
	{
		vec3_t end, d2 = { bi->dir[0], bi->dir[1], 0.f };
		VectorNormalize(d2);
		VectorMA(self->s.origin, 24.f, d2, end);
		const trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
		const float pd = DotProduct(d2, s->pdir[0]);
		c_mv[tr.fraction < 1.f ? 0 : pd < 0.f ? 1 : bi->speed < 60.f ? 2 : (bi->actionflags & ACTION_CROUCH) || self->client->ps.pmove.pm_flags & PMF_DUCKED ? 3 : 4]++;
	}
	if (bits & ST_LOG)
	{
		for (int k = 0; k < 3; k++)
			VectorCopy(s->pdir[k + 1], s->pdir[k]);
		VectorSet(s->pdir[3], bi->dir[0], bi->dir[1], 0.f);
		VectorNormalize(s->pdir[3]);
	}
	if ((bits & ST_LOG) && IS_ALIVE(self) && team_round_going && !(teamplay->value && lights_camera_action > 0) && !firing && in_contact(self, bot_still_csec->value) &&
		self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1] < 400.f)
		c_still[!self->groundentity || self->bot.touching_ladder || OnLadder(self) || self->waterlevel > 1 ? 4 :
			self->client->weapon == FindItemByNum(SNIPER_NUM) ? 5 : (bi->actionflags & ACTION_HOLDPOS) ? 1 : standing ? 0 : trig ? 2 : 3]++;
	// a spell: the bot has stood (under 20 u/s) for bot_still_wait s in contact; one roll a spell, then a strafe leg
	const qboolean vstill = self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1] < 400.f;
	if (!eligible)
	{
		s->was = s->on = false;
		s->still_n = 0;
		return false;
	}
	if (s->on && now >= s->until)
	{
		s->on = false;
		s->still_n = 0;
	}
	if (!s->on)
	{
		if (!vstill)
		{
			s->still_n = 0;
			s->was = false;
			return false;
		}
		if (++s->still_n < (int)(bot_still_wait->value * HZ + 0.5f) || s->was)
			return false;
		s->was = true;
		c_spells++;
		if (!owes && random() >= still_chance(self))
			return false;
		if (owes)
			BOTLIB_FstopPaid(self, 2 * (HZ / 10 > 0 ? HZ / 10 : 1));
		c_moved++;
		s->on = true;
		s->side = random() < 0.5f ? INTENT_DODGE_LEFT : INTENT_DODGE_RIGHT;
		s->until = now + (int)((0.5f + random()) * bot_still_flip->value * HZ + 0.5f);
	}
	bi->actionflags &= ~(ACTION_HOLDPOS | ACTION_CROUCH);
	if (!BOTLIB_AIM_DodgeExec(self, s->side, (float)SPEED_RUN))
	{
		c_blocked++;
		s->on = false;
		return false;
	}
	s->moved = now;
	c_frames++;
	return true;
}
