// botlib_steady.c -- bot_steady (bits, default 0 = off): a bot no longer turns round from one tenth to the next. Five places decided
// their direction afresh every frame and steered a full step with it (bots 17-21 such turns a minute, people 0.2-0.3):
//  1 = bot_outnumbered 8: the part of the path that is left beside a known enemy keeps its size instead of being blown up to full
//      speed, and the side is picked for half a second; nearly nothing left = the bot waits, or walks out of the enemy's line
//  2 = dodge legs: a leg lasts 0.3 s at least, and one that goes the other way because of a wall does so until the leg's end
//  4 = path and fight step: a turn round that comes from the change between them waits until half a second after the last one
//  8 = cover post: after a step that would have been seen, the bot stays in for 0.8 s before it tries again
// 16 = route: a plain point just passed counts as reached
// 32 = route: the bot settles on its goal for half a second at most instead of running over it again and again
// 64 = part 4 with the gun empty or busy: a way is kept a second (bot_steady_busy), and a hit frees no turn
// 128 = part 1 out of the enemy's sight with no way left: he walks to a side instead of waiting
// 256 = part 1 out of his sight: a way is kept a second and a wait lasts 0.3 s; "back within a second" counts from the way's start
//       and makes him wait once
#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

static cvar_t *bot_steady, *bot_steady_b, *bot_steady_meet, *bot_steady_path, *bot_steady_busy;
static struct
{
	vec3_t dir; int frame, turn, owner;		// the move that left the arbiter and the outnumbered rule
	vec3_t on_dir, on_to; int on_until, on_frame, on_move, on_from, wait; qboolean on_go;	// bit 1
	int dg_run, dg_since, dg_frame; qboolean dg_flip;	// bit 2
	int cv_until; vec3_t cv_dir;	// bit 8
	int own_now, own_frame;
	int goal, goal_n, goal_frame;	// bit 32
	int slow, slow_frame;			// frames a held way made no headway
} st_s[MAX_CLIENTS + 1];
SEAT_STATE(st_s, 0)
static unsigned long st_n[8];
static int st_next;
static qboolean st_off;	// this map is in bot_steady_off_maps

// At every map start. bot_steady_off_maps: maps that play as with bot_steady 0, whole names with spaces or commas between
void BOTLIB_SteadyMap(void)
{
	const size_t len = strlen(level.mapname);
	st_off = false;
	for (const char *s = gi.cvar("bot_steady_off_maps", "", 0)->string; *s; )
	{
		s += strspn(s, " ,");
		const size_t n = strcspn(s, " ,");
		if (n && n == len && !Q_strncasecmp(s, level.mapname, n))
			st_off = true;
		s += n;
	}
	if (st_off)
		Com_Printf("STEADY off on %s\n", level.mapname);
}

// bot_steady_b: team 2's value in a match of one side against the other (-1 = as bot_steady)
int BOTLIB_SteadyBits(const edict_t *self)
{
	if (st_off)
		return 0;
	if (!bot_steady)
	{
		bot_steady = gi.cvar("bot_steady", "0", 0);
		bot_steady_b = gi.cvar("bot_steady_b", "-1", 0);
		bot_steady_meet = gi.cvar("bot_steady_meet", "0.5", 0);	// bit 4: seconds between two turns, path against fight step
		bot_steady_path = gi.cvar("bot_steady_path", "0.3", 0);	// the same on the path and beside a close enemy
		bot_steady_busy = gi.cvar("bot_steady_busy", "1", 0);	// bit 64: the same while the gun is busy
	}
	return (int)(bot_steady_b->value >= 0.f && self->client && self->client->resp.team == TEAM2 ? bot_steady_b->value : bot_steady->value);
}

// bot_hand (bits, default 0 = off): the last word on the finished command. A bot sends one command of 100 ms, so a turn round takes it
// from 300 u/s one way to 180 the other within a frame; a person's keys take about 0.15 s, with a slow moment in between.
// 1 = a turn round at speed goes through that slow moment, at people's speeds: slow ones on the line, faster ones round the side
// 2 = dodge at people's rhythm with floor all round: side legs 0.2 s shorter, the same side again one time in ten, bit 8 only for
//     changes within 0.3 s and its pause 0.2 s. Beside an edge bit 8's own numbers stay
// 4 = a new goal behind a running bot waits one decision (a second), unless an enemy is in sight, near or hitting
// 8 = dodge: a side leg that changes sides twice within 0.6 s has no room to either side: no side leg for 0.8 s
// 16 = the last steps to the goal or to a gun on the floor get slower, so that the bot doesn't run over it and back
// 256 = a jump up that doesn't land from here starts again from the take-off, once; 512 = "no progress" also beside a ladder brush
// 8192 = floor all round: every change of the way takes the time a person's keys take. A person's 8 ms commands need .1 to .2 s for a
//        start, a stop, a corner or a turn round, one command of 100 ms does it at once (300 u/s within a tenth)
// 16384 = with 32: over the lip of a hole slow enough to fall in. At 200 u/s a bot crosses a 29 u hole in the 8 u it falls, steps up
//        the far side and turns round, every 0.3 s
// 4096 = the spray that runs on past a lost or killed enemy ends at a wall within 100 units, after its first 0.2 s
static cvar_t *bot_hand, *bot_hand_b, *bot_hand_gap, *bot_hand_room, *bot_hand_sharp;
static struct { int side, side_at, side_seen, shut, open_at; qboolean open; } hd_s[MAX_CLIENTS + 1];
SEAT_STATE(hd_s, 0)
static struct { int node; float z, wide; qboolean hole; vec3_t mid; } hl_s[MAX_CLIENTS + 1];
SEAT_STATE(hl_s, 0)
static struct { vec3_t v, out, w; int frame, seen; float gap; } he_s[MAX_CLIENTS + 1];
SEAT_STATE(he_s, 0)

static int hd_bits(const edict_t *self)
{
	if (!bot_hand)
	{
		bot_hand = gi.cvar("bot_hand", "0", 0);
		bot_hand_b = gi.cvar("bot_hand_b", "-1", 0);	// team 2's value in a match of one side against the other
		bot_hand_room = gi.cvar("bot_hand_room", "128", 0);	// bit 8192: no edge within this
		bot_hand_gap = gi.cvar("bot_hand_gap", "0", 0);	// bit 8192: most seconds between the two keys of a turn round
		bot_hand_sharp = gi.cvar("bot_hand_sharp", "0", 0);	// bit 8192: changes under this many u/s stay as they were; below 0 only out of a fight
	}
	return (int)(bot_hand_b->value >= 0.f && self->client && self->client->resp.team == TEAM2 ? bot_hand_b->value : bot_hand->value);
}

// Plain walking: dry floor that doesn't move, no ladder, no lift or jump upwards
static qboolean hd_floor(const edict_t *self)
{
	return self->groundentity && VectorEmpty(self->groundentity->velocity) && !self->waterlevel && !self->bot.touching_ladder && self->velocity[2] < 100.f;
}

// No edge within r: a step down of 48 u is still floor, a wall ends the look
static qboolean hd_open(edict_t *self, int r)
{
	for (int k = 0; k < 8; k++)
	{
		const float x = cosf(k * (float)M_PI / 4.f), y = sinf(k * (float)M_PI / 4.f);
		for (int far = r / 2; far <= r; far += r / 2)
		{
			vec3_t to = { self->s.origin[0] + x * far, self->s.origin[1] + y * far, self->s.origin[2] }, down;
			trace_t tr = gi.trace(self->s.origin, NULL, NULL, to, self, MASK_PLAYERSOLID);
			if (tr.fraction < 1.f)
				break;
			VectorSet(down, to[0], to[1], to[2] - 72.f);
			if (gi.trace(to, NULL, NULL, down, self, MASK_PLAYERSOLID).fraction >= 1.f)
				return false;
		}
	}
	return true;
}

static qboolean hd_room(edict_t *self, int i)
{
	if (hd_s[i].open_at != level.framenum + 1)
	{
		hd_s[i].open = hd_open(self, 128);
		hd_s[i].open_at = level.framenum + 1;	// 0 = never looked
	}
	return hd_s[i].open;
}

qboolean BOTLIB_HandQuick(edict_t *self)
{
	const int i = (int)(self - g_edicts);
	return (hd_bits(self) & 2) && i > 0 && i <= MAX_CLIENTS && hd_room(self, i);
}

// side 0 asks, 1 and 2 tell which way the leg goes now
qboolean BOTLIB_HandLegShut(edict_t *self, int side)
{
	const int i = (int)(self - g_edicts), now = level.framenum;
	if (!(hd_bits(self) & 8) || i <= 0 || i > MAX_CLIENTS)
		return false;
	if (hd_s[i].shut > now + HZ || hd_s[i].side_at > now)
		hd_s[i].shut = hd_s[i].side_at = hd_s[i].side = 0;
	if (now < hd_s[i].shut)
		return true;
	if (!side)
		return false;
	if (now - hd_s[i].side_seen > HZ / 2)
		hd_s[i].side = 0;
	hd_s[i].side_seen = now;
	if (hd_s[i].side == side)
		return false;
	const qboolean again = hd_s[i].side && hd_s[i].side_at && now - hd_s[i].side_at < (6 * HZ) / 10 &&
		(now - hd_s[i].side_at < (3 * HZ) / 10 || !BOTLIB_HandQuick(self));
	hd_s[i].side_at = hd_s[i].side ? now : 0;
	hd_s[i].side = side;
	if (again)
		hd_s[i].shut = now + (BOTLIB_HandQuick(self) ? 2 : 8) * HZ / 10;
	return again;
}

int BOTLIB_HandLeg(edict_t *self, int frames)
{
	return BOTLIB_HandQuick(self) ? max(2 * HZ / 10, frames - 2 * HZ / 10) : frames;
}

// A new goal lies behind and the way under way still leads on
qboolean BOTLIB_HandKeep(edict_t *self, const float *to)
{
	const bot_t *b = &self->bot;
	const int nx = b->next_node, hit = b->aim.last_hit_frame;
	if (!(hd_bits(self) & 4) || !hd_floor(self) || b->stuck_wander_time > 0 || (hit > 0 && level.framenum - hit < HZ) || nx < 0 || nx >= numnodes)
		return false;
	vec3_t v = { self->velocity[0], self->velocity[1], 0 }, d = { to[0] - self->s.origin[0], to[1] - self->s.origin[1], 0 };
	vec3_t n = { nodes[nx].origin[0] - self->s.origin[0], nodes[nx].origin[1] - self->s.origin[1], 0 };
	VectorNormalize(n);
	return VectorNormalize(v) > 150.f && VectorNormalize(d) > 64.f && DotProduct(v, d) < -0.5f && DotProduct(v, n) > 0.f;
}

// The speed for the last steps: half the way that is left in a frame, never under a slow walk
float BOTLIB_HandArrive(edict_t *self, const float *at, float speed)
{
	if (!(hd_bits(self) & 16))
		return speed;
	const float d = hypotf(at[0] - self->s.origin[0], at[1] - self->s.origin[1]);
	return d < 60.f ? fminf(speed, fmaxf(60.f, d * 5.f)) : speed;
}

static int st_idx(const edict_t *self)
{
	const int i = (int)(self - g_edicts);
	if (i <= 0 || i > MAX_CLIENTS)
		return 0;
	if (st_s[i].cv_until > level.framenum + HZ || st_s[i].on_until > level.framenum + HZ || st_s[i].turn > level.framenum || st_s[i].frame > level.framenum || st_s[i].dg_frame > level.framenum || st_s[i].on_frame > level.framenum || st_s[i].own_frame > level.framenum)
		memset(&st_s[i], 0, sizeof(st_s[i]));	// a new map
	return i;
}

// bit 64: how far a bot that backed over a ladder's lip reaches for the rungs. It walks 10 u a frame, so the last step
// on the floor left it 17 to 27 u off them by chance; past 24 it fell the whole ladder (187city 1619->1618). Beside a narrow
// ladder (rcity 2651->2650) it slides back over the rung once its feet are under the lip
float BOTLIB_HandReach(const edict_t *self)
{
	return hd_bits(self) & 64 ? 40.f : 24.f;
}

// bit 128: the last steps to a planned drop are part of it (the guard takes 205 u for a hurt, the path 231)
qboolean BOTLIB_HandAhead(const edict_t *self)
{
	return (hd_bits(self) & 128) != 0;
}

// bit 256: a jump up that does not land from here (botlib_predict.c). NULL: does either team have it
qboolean BOTLIB_HandJumpUp(const edict_t *self)
{
	if (!self)
	{
		const int bits = hd_bits(g_edicts);	// sets bot_hand_b on the first call
		return ((bits | (int)fmaxf(bot_hand_b->value, 0.f)) & 256) != 0;
	}
	return (hd_bits(self) & 256) != 0;
}

// bit 4096: people fire into a near wall only for a moment (botlib_pers.c)
qboolean BOTLIB_HandWallShot(const edict_t *self)
{
	return (hd_bits(self) & 4096) != 0;
}

// bit 512: no progress beside a ladder brush is noticed too, as long as there is ground under the bot
qboolean BOTLIB_HandLadderSide(const edict_t *self)
{
	return (hd_bits(self) & 512) != 0;
}

void BOTLIB_SteadyReset(edict_t *self)
{
	const int i = (int)(self - g_edicts);
	if (i > 0 && i <= MAX_CLIENTS)
	{
		memset(&st_s[i], 0, sizeof(st_s[i]));
		memset(&hd_s[i], 0, sizeof(hd_s[i]));
		BOTLIB_JumpUpReset(self);
		hl_s[i].node = INVALID;	// node numbers mean another place on the next map
	}
}

static void st_stats(void)
{
	if (level.framenum >= st_next || st_next > level.framenum + 60 * HZ)
	{
		if (st_next && bot_debug->value)
		{
			BOTLIB_JumpUpStats();
			gi.dprintf("STEADY outn moves %lu held %lu waits %lu | legs kept %lu flipped %lu | turns kept %lu | cover waits %lu | points passed %lu\n",
				st_n[0], st_n[1], st_n[2], st_n[3], st_n[4], st_n[5], st_n[6], st_n[7]);
		}
		memset(st_n, 0, sizeof(st_n));
		st_next = level.framenum + 60 * HZ;
	}
}

static qboolean st_hit(const edict_t *self)
{
	return self->bot.aim.last_hit_frame && level.framenum - self->bot.aim.last_hit_frame < 3;
}

// The way is free, on dry ground, with floor a step below at most
static qboolean st_clear(edict_t *self, const vec3_t dir)
{
	vec3_t end, down;
	if (!self->groundentity || self->waterlevel)
		return false;
	VectorMA(self->s.origin, 32.f, dir, end);
	trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
	if (tr.fraction * 32.f < 20.f)
		return false;
	VectorCopy(tr.endpos, end);
	VectorCopy(end, down);
	down[2] -= 26.f;
	tr = gi.trace(end, self->mins, self->maxs, down, self, MASK_PLAYERSOLID);
	return tr.fraction < 1.f && BOTLIB_MoveSafe(self, dir, 0.3f) && BOTLIB_PredictStrafeSafe(self, dir, 0.3f);
}

// A held way that makes under a third of its speed for two frames is let go
static qboolean st_stalled(edict_t *self, int i, const vec3_t dir, float speed)
{
	const int now = level.framenum;
	if (now - st_s[i].slow_frame > 1 || st_s[i].slow_frame > now)
		st_s[i].slow = 0;
	if (st_s[i].slow_frame != now)
		st_s[i].slow = self->velocity[0] * dir[0] + self->velocity[1] * dir[1] < fminf(speed, 300.f) / 3.f ? st_s[i].slow + 1 : 0;
	st_s[i].slow_frame = now;
	return st_s[i].slow >= 2;
}

static qboolean st_gun_busy(const edict_t *self)
{
	const weaponstate_t w = self->client->weaponstate;
	return self->client->bandaging || w == WEAPON_ACTIVATING || w == WEAPON_DROPPING || w == WEAPON_END_MAG || w == WEAPON_RELOADING || w == WEAPON_BANDAGING;
}

// Which part wrote the arbiter's move (0 = the path)
void BOTLIB_SteadyOwner(edict_t *self, int owner)
{
	const int i = st_idx(self);
	st_s[i].own_now = owner;
	st_s[i].own_frame = level.framenum;
}

// bit 1. left = the unit path move less its parts away from the mate and towards the enemy, side = the outnumbered rule's own pick of a
// side (hidden first), zero without one, NULL = not asked for yet. False = the side is needed. True = bi is set.
qboolean BOTLIB_SteadyOutn(edict_t *self, const vec3_t left, float speed, const vec3_t to, const vec3_t side, qboolean hidden)
{
	const int i = st_idx(self), now = level.framenum;
	bot_input_t *bi = &self->bot.bi;
	if (!i)
		return true;
	st_stats();
	const float r = sqrtf(left[0] * left[0] + left[1] * left[1]);
	const qboolean live = now < st_s[i].on_until && now - st_s[i].on_frame <= 2, fight = self->bot.see_enemies;
	const int bits = BOTLIB_SteadyBits(self);
	if (now - st_s[i].on_frame > 2)
		st_s[i].wait = 0;
	VectorCopy(to, st_s[i].on_to);
	const qboolean tired = st_s[i].wait && now - st_s[i].wait >= HZ;	// a wait lasts a second at most
	if (live && st_s[i].on_go && st_s[i].on_dir[0] * to[0] + st_s[i].on_dir[1] * to[1] <= 0.3f && !st_stalled(self, i, st_s[i].on_dir, speed) && st_clear(self, st_s[i].on_dir))
	{
		st_n[1]++;
		st_s[i].on_frame = st_s[i].on_move = now;
		VectorCopy(st_s[i].on_dir, bi->dir);
		bi->speed = speed;
		return true;
	}
	if (live && !st_s[i].on_go && !st_hit(self) && !fight && !tired)
	{
		st_n[2]++;
		st_s[i].on_frame = now;
		VectorClear(bi->dir);
		bi->speed = 0;
		return true;
	}
	vec3_t d = { 0, 0, 0 };
	if (r >= 0.5f)
		VectorSet(d, left[0] / r, left[1] / r, 0);
	else if (!hidden || fight || tired || (bits & 128))
	{
		if (!side)
			return false;
		VectorCopy(side, d);
	}
	st_n[0]++;
	st_s[i].on_frame = now;
	st_s[i].on_go = VectorLength(d) > 0.5f;
	// back the way he came within a second: wait instead
	if (st_s[i].on_go && !fight && !tired && !((bits & 256) && st_s[i].wait) && !st_hit(self) && st_s[i].on_move && now - ((bits & 256) ? st_s[i].on_from : st_s[i].on_move) < HZ && DotProduct(d, st_s[i].on_dir) < -0.5f)
		st_s[i].on_go = false;
	st_s[i].on_until = now + ((bits & 256) && !fight ? st_s[i].on_go ? HZ : (3 * HZ) / 10 : HZ / 2);
	if (st_s[i].on_go)
	{
		if (!st_s[i].on_move || now - st_s[i].on_move > HZ || DotProduct(d, st_s[i].on_dir) < 0.5f)
			st_s[i].on_from = now;
		st_s[i].wait = 0;
		st_s[i].on_move = now;
		VectorCopy(d, st_s[i].on_dir);
		VectorCopy(d, bi->dir);
		bi->speed = r >= 0.5f ? speed * fminf(1.f, r + 0.3f) : speed;
	}
	else
	{
		st_n[2]++;
		if (!st_s[i].wait)
			st_s[i].wait = now;
		VectorClear(bi->dir);
		bi->speed = 0;
	}
	return true;
}

// bit 2, before the wall check: the leg to run for the one asked for
int BOTLIB_SteadyDodge(edict_t *self, int dodge)
{
	const int i = st_idx(self), now = level.framenum;
	if (!(BOTLIB_SteadyBits(self) & 2) || !i)
		return dodge;
	st_stats();
	const qboolean on = st_s[i].dg_frame && now - st_s[i].dg_frame <= 1;
	st_s[i].dg_frame = now;
	if (on && dodge != st_s[i].dg_run && now - st_s[i].dg_since < (int)(0.3f * HZ + 0.5f))
	{
		st_n[3]++;
		return st_s[i].dg_run;
	}
	if (!on || dodge != st_s[i].dg_run)
	{
		st_s[i].dg_run = dodge;
		st_s[i].dg_since = now;
		st_s[i].dg_flip = false;
	}
	return dodge;
}

// The wall check refused both ways: the leg did not run
void BOTLIB_SteadyDodgeOff(edict_t *self)
{
	const int i = st_idx(self);
	st_s[i].dg_frame = 0;
	st_s[i].dg_flip = false;
}

qboolean BOTLIB_SteadyFlipped(edict_t *self)
{
	const int i = st_idx(self);
	return (BOTLIB_SteadyBits(self) & 2) && i && st_s[i].dg_flip;
}

void BOTLIB_SteadyFlip(edict_t *self, qboolean flip)
{
	const int i = st_idx(self);
	if (flip != st_s[i].dg_flip)
		st_n[4]++;
	st_s[i].dg_flip = flip;
}

// bit 4, after the arbiter and the outnumbered rule, before the guards against falls, ledges and water
void BOTLIB_SteadyMeet(edict_t *self)
{
	const int i = st_idx(self), now = level.framenum;
	bot_input_t *bi = &self->bot.bi;
	if (!(BOTLIB_SteadyBits(self) & 4) || !i)
		return;
	st_stats();
	const int own = st_s[i].own_frame == now ? st_s[i].own_now : 0;
	const qboolean ok = self->groundentity && self->waterlevel <= 1 && !self->bot.touching_ladder && bi->speed > 0 && !VectorEmpty(bi->dir);
	if (!ok)
	{
		st_s[i].frame = 0;
		return;
	}
	vec3_t d = { bi->dir[0], bi->dir[1], 0 };
	if (VectorNormalize(d) < 0.1f)
		return;
	if (st_s[i].frame && now - st_s[i].frame <= 1 && DotProduct(d, st_s[i].dir) < -0.5f)
	{
		// between path and fight step bot_steady_meet after the last turn, on the path and beside a close enemy bot_steady_path; a hit frees one turn
		const float secs = (own || st_s[i].owner) && !(self->bot.see_enemies && self->bot.enemy_dist < 200.f) ? bot_steady_meet->value : bot_steady_path->value;
		const qboolean busy = (BOTLIB_SteadyBits(self) & 64) && st_gun_busy(self);
		const int len = (int)((busy ? fmaxf(secs, bot_steady_busy->value) : secs) * HZ + 0.5f);
		const qboolean hit = !busy && self->bot.aim.last_hit_frame >= st_s[i].turn && st_hit(self);
		if (st_s[i].turn && now - st_s[i].turn < len && now >= st_s[i].turn && !hit &&
			(st_s[i].on_frame != now || DotProduct(st_s[i].dir, st_s[i].on_to) <= 0.3f) && !st_stalled(self, i, st_s[i].dir, bi->speed) && st_clear(self, st_s[i].dir))
		{
			st_n[5]++;
			VectorCopy(st_s[i].dir, bi->dir);
			st_s[i].frame = now;
			return;
		}
		st_s[i].turn = now;
	}
	VectorCopy(d, st_s[i].dir);
	st_s[i].owner = own;
	st_s[i].frame = now;
}

// bit 8. After a step the post took back: true while the bot stays in, seen = this frame's step would be seen
qboolean BOTLIB_SteadyPost(edict_t *self, qboolean seen)
{
	const int i = st_idx(self), now = level.framenum;
	if (!(BOTLIB_SteadyBits(self) & 8) || !i)
		return seen;
	st_stats();
	if (st_s[i].cv_until > now + HZ)
		st_s[i].cv_until = 0;
	if (seen)
		st_s[i].cv_until = now + (int)(0.8f * HZ);
	if (!seen && now < st_s[i].cv_until)
	{
		st_n[6]++;
		self->bot.bi.speed = 0;
		VectorClear(self->bot.bi.dir);
	}
	return seen;
}

static qboolean st_plain(int a, int c)
{
	if (a < 0 || c < 0 || a >= numnodes || c >= numnodes || nodes[c].type != NODE_MOVE)
		return false;
	for (int l = 0; l < nodes[a].num_links; l++)
		if (nodes[a].links[l].targetNode == c)
			return nodes[a].links[l].targetNodeType == NODE_MOVE;
	return false;
}

// bit 16, after the path wrote its move
void BOTLIB_SteadyRoute(edict_t *self)
{
	bot_t *b = &self->bot;
	const int nx = b->next_node, cur = b->current_node;
	const int bits = BOTLIB_SteadyBits(self), i = st_idx(self);
	if (i && (hd_bits(self) & 16) && hd_floor(self) && b->state == BOT_MOVE_STATE_MOVE && !b->node_poi_holding && nx >= 0 &&
		nx < numnodes && nx == b->goal_node && b->bi.speed > 0 && (cur == nx || st_plain(cur, nx)) && fabsf(nodes[nx].origin[2] - self->s.origin[2]) <= 24.f)
	{
		b->bi.speed = BOTLIB_HandArrive(self, nodes[nx].origin, b->bi.speed);
		return;
	}
	if (!(bits & 48) || !i || !self->groundentity || b->touching_ladder || self->waterlevel > 0 || b->state != BOT_MOVE_STATE_MOVE ||
		b->node_poi_holding || nx < 0 || nx >= numnodes || b->bi.speed <= 0)
		return;
	st_stats();
	const float *o = self->s.origin, *q = nodes[nx].origin;
	const float dx = q[0] - o[0], dy = q[1] - o[1], d = sqrtf(dx * dx + dy * dy), sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	if (d > 40.f || fabsf(q[2] - o[2]) > 24.f || sp < 100.f || dx * self->velocity[0] + dy * self->velocity[1] > -0.5f * d * sp)
		return;
	if (nx == b->goal_node)
	{
		if (st_s[i].goal != nx || level.framenum - st_s[i].goal_frame > 2 * HZ || level.framenum < st_s[i].goal_frame)
			st_s[i].goal_n = 0;
		st_s[i].goal = nx;
		st_s[i].goal_frame = level.framenum;
		if (!(bits & 32) || ++st_s[i].goal_n > HZ / 2)
			return;
		st_n[7]++;
		b->bi.speed = d < 16.f ? 0.f : fminf(b->bi.speed, d * 5.f);
		if (d < 16.f)
			VectorClear(b->bi.dir);
		return;
	}
	if (!(bits & 16))
		return;
	int k = b->node_list_current;
	if (b->node_list_count > MAX_NODELIST || k < 0)
		return;
	if (k < b->node_list_count && b->node_list[k] != nx)
		k++;
	if (k + 1 >= b->node_list_count || b->node_list[k] != nx || !st_plain(cur, nx) || !st_plain(nx, b->node_list[k + 1]))
		return;
	const int after = b->node_list[k + 1];
	const float *r = nodes[after].origin;
	vec3_t dir = { r[0] - o[0], r[1] - o[1], 0 };
	if (fabsf(r[2] - o[2]) > 48.f || VectorNormalize(dir) < 1.f || !BOTLIB_StringPullWalkable(self, o, r) || !BOTLIB_PredictStrafeSafe(self, dir, 0.4f))
		return;
	// he still slides on for a moment: the way must be free from there as well
	vec3_t on;
	VectorMA(self->s.origin, 0.1f, self->velocity, on);
	on[2] = o[2];
	if (!BOTLIB_StringPullWalkable(self, on, r))
		return;
	st_n[7]++;
	b->prev_node = cur;
	b->current_node = nx;
	b->next_node = after;
	b->node_list_current = k + 1;
	b->node_travel_time = 0;
	VectorCopy(dir, b->bi.dir);
}

static float hd_rand(void)	// its own numbers: the game's stay as they are
{
	static unsigned n = 7;
	n = n * 1664525u + 1013904223u;
	return (n >> 8) / 16777216.f;
}

// The command's way in the world and back; PM_AirMove takes a third of the view's pitch
static void hd_axes(const edict_t *self, const usercmd_t *c, vec3_t f, vec3_t r)
{
	const float yaw = DEG2RAD(SHORT2ANGLE((short)(c->angles[YAW] + self->client->ps.pmove.delta_angles[YAW])));
	const float pitch = SHORT2ANGLE((short)(c->angles[PITCH] + self->client->ps.pmove.delta_angles[PITCH]));
	const float cp = cosf(DEG2RAD(Q_clipf(pitch, -89.f, 89.f) / 3.f));
	VectorSet(f, cosf(yaw) * cp, sinf(yaw) * cp, 0);
	VectorSet(r, sinf(yaw), -cosf(yaw), 0);
}

static float hd_wish(const edict_t *self, const usercmd_t *c, vec3_t w)
{
	vec3_t f, r;
	hd_axes(self, c, f, r);
	VectorSet(w, f[0] * c->forwardmove + r[0] * c->sidemove, f[1] * c->forwardmove + r[1] * c->sidemove, 0);
	return VectorNormalize(w);
}

static usercmd_t hd_cmd(const edict_t *self, const usercmd_t *c, const vec3_t dir, float speed)
{
	usercmd_t n = *c;
	vec3_t f, r;
	hd_axes(self, c, f, r);
	n.forwardmove = (short)lroundf(speed * (dir[0] * f[0] + dir[1] * f[1]) / (f[0] * f[0] + f[1] * f[1]));
	n.sidemove = (short)lroundf(speed * (dir[0] * r[0] + dir[1] * r[1]));
	return n;
}

usercmd_t BOTLIB_HandMove(const edict_t *self, const usercmd_t *c, const vec3_t dir, float speed)
{
	return hd_cmd(self, c, dir, speed);
}

static int hd_link(int a, int c)
{
	for (int l = 0; l < nodes[a].num_links; l++)
		if (nodes[a].links[l].targetNode == c)
			return nodes[a].links[l].targetNodeType;
	return INVALID;
}

// line: beside a drop, where the slow moment has no room to the side
static qboolean hd_plain(edict_t *self, const usercmd_t *c, qboolean *line)
{
	const int cur = self->bot.current_node, nx = self->bot.next_node;
	*line = false;
	// the last steps before a jump, ladder or lift are the path's own
	if (cur >= 0 && nx >= 0 && nx < numnodes && nx != cur && !st_plain(cur, nx) &&
		hypotf(nodes[nx].origin[0] - self->s.origin[0], nodes[nx].origin[1] - self->s.origin[1]) < 64.f)
	{
		const int t = hd_link(cur, nx);
		if (nodes[nx].type != NODE_MOVE || (t != NODE_STAND_DROP && t != NODE_CROUCH_DROP && t != NODE_UNSAFE_DROP))
			return false;
		*line = true;
	}
	return hd_floor(self) && c->upmove == 0 && !(self->client->ps.pmove.pm_flags & PMF_DUCKED) && !BOTLIB_GuardActed(self) &&
		!BOTLIB_UplinkReplayActive(self) && !BOTLIB_StrafeJumpActive(self) && !BOTLIB_HopActive(self) && !BOTLIB_NadeHands(self);
}

// bit 32: a drop through a hole in the floor. The node below can sit under the hole's corner (urban 536->547: hole
// x -48..-19, node -48), and bots that aim there step past it to and fro. The middle of the open floor is the aim
#define HL_N 11
#define HL_STEP 8.f

static qboolean hl_find(edict_t *self, int node, vec3_t mid, float *wide)
{
	qboolean open[HL_N][HL_N];
	const float *at = nodes[node].origin, z = self->s.origin[2];
	const int half = HL_N / 2, mask = CONTENTS_SOLID | CONTENTS_PLAYERCLIP | CONTENTS_WINDOW;
	int best = 999, bx = 0, by = 0;
	for (int x = 0; x < HL_N; x++)
		for (int y = 0; y < HL_N; y++)
		{
			vec3_t a = { at[0] + (x - half) * HL_STEP, at[1] + (y - half) * HL_STEP, z + 1.f }, b;
			VectorCopy(a, b);
			b[2] = z - 40.f;
			const trace_t tr = gi.trace(a, self->mins, self->maxs, b, self, mask);
			open[x][y] = !tr.startsolid && tr.fraction >= 1.f;
			const int d = abs(x - half) + abs(y - half);
			if (open[x][y] && d < best)
				best = d, bx = x, by = y;
		}
	if (best > 3)
		return false;
	int qx[HL_N * HL_N], qy[HL_N * HL_N], n = 1, sx = 0, sy = 0, x0 = bx, x1 = bx, y0 = by, y1 = by;
	qx[0] = bx, qy[0] = by, open[bx][by] = false;
	for (int i = 0; i < n; i++)
	{
		const int x = qx[i], y = qy[i];
		if (x == 0 || y == 0 || x == HL_N - 1 || y == HL_N - 1)
			return false;	// a ledge, not a hole
		sx += x, sy += y;
		x0 = min(x0, x), x1 = max(x1, x), y0 = min(y0, y), y1 = max(y1, y);
		static const int dx[] = { 1, -1, 0, 0 }, dy[] = { 0, 0, 1, -1 };
		for (int k = 0; k < 4; k++)
			if (open[x + dx[k]][y + dy[k]])
			{
				open[x + dx[k]][y + dy[k]] = false;
				qx[n] = x + dx[k], qy[n] = y + dy[k], n++;
			}
	}
	*wide = min(x1 - x0, y1 - y0) * HL_STEP;	// at least: the open floor ends within a step on both sides
	VectorSet(mid, at[0] + ((float)sx / n - half) * HL_STEP, at[1] + ((float)sy / n - half) * HL_STEP, z);
	return true;
}

static qboolean hl_cmd(edict_t *self, usercmd_t *ucmd)
{
	const int cur = self->bot.current_node, nx = self->bot.next_node, i = st_idx(self);
	if (!i || cur < 0 || nx < 0 || cur >= numnodes || nx >= numnodes || cur == nx || self->bot.see_enemies || self->bot.aim.engaged ||
		self->bot.state != BOT_MOVE_STATE_MOVE || nodes[nx].type != NODE_MOVE || nodes[nx].origin[2] > self->s.origin[2] - 40.f ||
		hypotf(nodes[nx].origin[0] - self->s.origin[0], nodes[nx].origin[1] - self->s.origin[1]) > 64.f || !hd_floor(self) || BOTLIB_GuardActed(self) ||
		BOTLIB_UplinkReplayActive(self) || BOTLIB_StrafeJumpActive(self) || BOTLIB_HopActive(self) || BOTLIB_NadeHands(self))
		return false;
	const int t = hd_link(cur, nx);
	if (t != NODE_STAND_DROP && t != NODE_CROUCH_DROP)
		return false;
	if (hl_s[i].node != nx || fabsf(hl_s[i].z - self->s.origin[2]) > 4.f)
	{
		hl_s[i].node = nx;
		hl_s[i].z = self->s.origin[2];
		hl_s[i].hole = hl_find(self, nx, hl_s[i].mid, &hl_s[i].wide);
		if (hl_s[i].hole && bot_debug->value)
			gi.dprintf("%s HANDHOLE link %d->%d node [%.0f %.0f] middle [%.0f %.0f]\n", self->client->pers.netname, cur, nx,
				nodes[nx].origin[0], nodes[nx].origin[1], hl_s[i].mid[0], hl_s[i].mid[1]);
	}
	if (!hl_s[i].hole)
		return false;
	vec3_t d = { hl_s[i].mid[0] - self->s.origin[0], hl_s[i].mid[1] - self->s.origin[1], 0 }, v = { self->velocity[0], self->velocity[1], 0 }, a;
	const float dist = VectorNormalize(d), sp = VectorNormalize(v);
	const float rest = fmaxf(0.f, sp - 6.f * fmaxf(sp, 100.f) * ucmd->msec * 0.001f);
	float go = fminf(dist * 10.f, 200.f);
	if (hd_bits(self) & 16384)
	{
		// two tenths of falling clear a step: that long the way must stay within half the hole. Up to its lip as before
		const float slow = Q_clipf(hl_s[i].wide * 2.5f, 40.f, 100.f);
		go = fminf(go, fmaxf(slow, (dist - hl_s[i].wide * 0.5f - HL_STEP) * 10.f));
	}
	VectorScale(d, go, a);
	VectorMA(a, -rest, v, a);
	const float len = VectorNormalize(a);
	*ucmd = hd_cmd(self, ucmd, a, fminf(len, 300.f));
	ucmd->upmove = 0;
	return true;
}

// One step of pmove on dry floor
static void he_step(vec3_t v, const vec3_t w, float wl, float dt)
{
	const float sp = hypotf(v[0], v[1]);
	if (sp > 0.f)
		VectorScale(v, fmaxf(0.f, sp - 6.f * fmaxf(sp, 100.f) * dt) / sp, v);
	const float add = wl - DotProduct(v, w);
	if (wl > 0.f && add > 0.f)
		VectorMA(v, fminf(add, 10.f * dt * wl), w, v);
}

// An enemy in sight, a shot or a hit in the last two seconds
static qboolean he_fight(const edict_t *self, int i)
{
	const int now = level.framenum, at[] = { he_s[i].seen, self->bot.aim.last_fire_frame, self->bot.aim.last_hit_frame };
	for (int k = 0; k < 3; k++)
		if (at[k] > 0 && at[k] <= now && now - at[k] <= 2 * HZ)
			return true;
	return false;
}

// bit 8192. Still one command: its velocity is the mean of the tenth a person's commands would make of the same keys
static qboolean he_cmd(edict_t *self, usercmd_t *ucmd)
{
	const int i = st_idx(self), now = level.framenum;
	const vec3_t v0 = { self->velocity[0], self->velocity[1], 0 };
	const int room = bot_hand_room->value;
	if (!i || self->client->leg_damage || VectorLength(v0) > 320.f ||	// a limp: the server cuts the command down itself
		 !(room < 32 || room == 128 ? hd_room(self, i) : hd_open(self, room)))
		return false;
	vec3_t w, v, one, sum = { 0, 0, 0 }, none = { 0, 0, 0 }, a, rest;
	const float wl = fminf(hd_wish(self, ucmd, w), 300.f);
	const qboolean on = he_s[i].frame == now - 1 && Distance(he_s[i].out, v0) < 20.f;
	VectorCopy(on ? he_s[i].v : v0, v);
	if (!on)
		he_s[i].gap = 0.f;
	else if (wl > 40.f && DotProduct(w, he_s[i].w) < -0.5f)
		he_s[i].gap = hd_rand() * bot_hand_gap->value;
	VectorCopy(wl > 40.f ? w : none, he_s[i].w);
	const int n = 12;
	for (int k = 0; k < n; k++)
	{
		const float dt = ucmd->msec * 0.001f / n;
		he_step(v, w, he_s[i].gap > 0.f ? 0.f : wl, dt);
		he_s[i].gap -= dt;
		VectorMA(sum, 1.f / n, v, sum);
	}
	VectorCopy(v0, one);
	he_step(one, none, 0.f, ucmd->msec * 0.001f);
	VectorCopy(one, rest);
	if (wl > 0.f)
	{
		const float add = wl - DotProduct(rest, w);
		if (add > 0.f)
			VectorMA(rest, fminf(add, 10.f * ucmd->msec * 0.001f * wl), w, one);
	}
	const float sharp = bot_hand_sharp->value;
	const qboolean small = !on && Distance(one, v0) < fabsf(sharp) && (sharp > 0.f || !he_fight(self, i));
	he_s[i].frame = small ? 0 : now;
	const float sp = VectorLength(v0), eased = VectorLength(sum);
	if (wl >= 40.f && sp > 100.f && DotProduct(w, v0) < -0.5f * sp && (small || (eased > 100.f && DotProduct(sum, v0) < -0.5f * sp * eased)))
	{
		he_s[i].frame = 0;
		return false;	// a turn back at speed is bit 1's
	}
	VectorCopy(v, he_s[i].v);
	if (small || Distance(one, sum) < 15.f)
	{
		VectorCopy(one, he_s[i].out);
		return true;
	}
	VectorSubtract(sum, rest, a);
	const float len = VectorNormalize(a);
	const usercmd_t c = hd_cmd(self, ucmd, a, fminf(len + fmaxf(0.f, DotProduct(rest, a)), 300.f));
	if (!BOTLIB_GuardCanStop(self, &c))
	{
		he_s[i].frame = 0;
		return false;
	}
	VectorCopy(sum, he_s[i].out);
	*ucmd = c;
	return true;
}

void BOTLIB_HandCmd(edict_t *self, usercmd_t *ucmd)
{
	qboolean line;
	if ((hd_bits(self) & 8192) && self->bot.see_enemies)
		he_s[st_idx(self)].seen = level.framenum;
	if (IS_ALIVE(self) && (hd_bits(self) & 256) && BOTLIB_AfterEnd(4))
		BOTLIB_JumpUpCmd(self, ucmd);
	if (!IS_ALIVE(self) || (teamplay->value && (!team_round_going || lights_camera_action > 0)) || ((hd_bits(self) & 256) && BOTLIB_JumpUpCmd(self, ucmd)) ||
		((hd_bits(self) & 32) && hl_cmd(self, ucmd)))
		return;
	if (!(hd_bits(self) & (1 | 8192)) || !hd_plain(self, ucmd, &line) || ((hd_bits(self) & 8192) && !line && he_cmd(self, ucmd)) || !(hd_bits(self) & 1))
		return;
	vec3_t w, v = { self->velocity[0], self->velocity[1], 0 };
	const float wl = fminf(hd_wish(self, ucmd, w), 300.f), sp = VectorNormalize(v);
	if (wl < 40.f || sp <= 100.f || DotProduct(w, v) >= -0.5f)
		return;
	// friction leaves rest, the command adds its own length: together the slow moment's speed and way
	static const float q[] = { 28, 28, 46, 61, 76, 90, 104, 119, 135, 157, 157 };	// tenths of 40,000 turns of people
	const float at = hd_rand() * 9.99f;
	const int n0 = (int)at;
	const float slow = fminf(q[n0] + (q[n0 + 1] - q[n0]) * (at - n0), wl);
	const float rest = fmaxf(0.f, sp - 6.f * fmaxf(sp, 100.f) * ucmd->msec * 0.001f);
	vec3_t side = { -v[1], v[0], 0 }, half;
	const float lean = DotProduct(w, side);
	if (fabsf(lean) > 0.1f ? lean < 0.f : hd_rand() < 0.5f)
		VectorNegate(side, side);
	VectorAdd(w, v, half);	// between the two ways; straight back leaves only the side
	VectorMA(half, 0.2f, side, half);
	VectorNormalize(half);
	for (int k = slow > 80.f && !line ? 0 : 1; k < 2; k++)	// round the side, or on the line
	{
		vec3_t a;
		VectorScale(k ? w : half, k ? fminf(slow, 80.f) : slow, a);
		VectorMA(a, -rest, v, a);
		const float len = VectorNormalize(a);
		const usercmd_t n = hd_cmd(self, ucmd, a, fminf(len, 300.f));
		if (BOTLIB_GuardCanStop(self, &n))
		{
			*ucmd = n;
			break;
		}
	}
}
