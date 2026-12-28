// botlib_steady.c -- bot_steady (bits, default 0 = off): a bot no longer turns round from one tenth to the next. Five places decided
// their direction afresh every frame and steered a full step with it (bots 17-21 such turns a minute, people 0.2-0.3):
//  1 = bot_outnumbered 8: the part of the path that is left beside a known enemy keeps its size instead of being blown up to full
//      speed, and the side is picked for half a second; nearly nothing left = the bot waits, or walks out of the enemy's line
//  2 = dodge legs: a leg lasts 0.3 s at least, and one that goes the other way because of a wall does so until the leg's end
//  4 = path and fight step: a turn round that comes from the change between them waits until half a second after the last one
//  8 = cover post: after a step that would have been seen, the bot stays in for 0.8 s before it tries again
// 16 = route: a plain point just passed counts as reached
// 32 = route: the bot settles on its goal for half a second at most instead of running over it again and again
#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

static cvar_t *bot_steady, *bot_steady_b, *bot_steady_meet, *bot_steady_path;
static struct
{
	vec3_t dir; int frame, turn, owner;		// the move that left the arbiter and the outnumbered rule
	vec3_t on_dir, on_to; int on_until, on_frame, on_move, wait; qboolean on_go;	// bit 1
	int dg_run, dg_since, dg_frame; qboolean dg_flip;	// bit 2
	int cv_until; vec3_t cv_dir;	// bit 8
	int own_now, own_frame;
	int goal, goal_n, goal_frame;	// bit 32
	int slow, slow_frame;			// frames a held way made no headway
} st_s[MAX_CLIENTS + 1];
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
	}
	return (int)(bot_steady_b->value >= 0.f && self->client && self->client->resp.team == TEAM2 ? bot_steady_b->value : bot_steady->value);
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

void BOTLIB_SteadyReset(edict_t *self)
{
	const int i = (int)(self - g_edicts);
	if (i > 0 && i <= MAX_CLIENTS)
		memset(&st_s[i], 0, sizeof(st_s[i]));
}

static void st_stats(void)
{
	if (level.framenum >= st_next || st_next > level.framenum + 60 * HZ)
	{
		if (st_next && bot_debug->value)
			gi.dprintf("STEADY outn moves %lu held %lu waits %lu | legs kept %lu flipped %lu | turns kept %lu | cover waits %lu | points passed %lu\n",
				st_n[0], st_n[1], st_n[2], st_n[3], st_n[4], st_n[5], st_n[6], st_n[7]);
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
	else if (!hidden || fight || tired)
	{
		if (!side)
			return false;
		VectorCopy(side, d);
	}
	st_n[0]++;
	st_s[i].on_frame = now;
	st_s[i].on_go = VectorLength(d) > 0.5f;
	// back the way he came within a second: wait instead
	if (st_s[i].on_go && !fight && !tired && !st_hit(self) && st_s[i].on_move && now - st_s[i].on_move < HZ && DotProduct(d, st_s[i].on_dir) < -0.5f)
		st_s[i].on_go = false;
	st_s[i].on_until = now + HZ / 2;
	if (st_s[i].on_go)
	{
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
		const int len = (int)(secs * HZ + 0.5f);
		const qboolean hit = self->bot.aim.last_hit_frame >= st_s[i].turn && st_hit(self);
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
