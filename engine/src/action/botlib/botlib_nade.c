#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

// bot_nade (bits, default 0 = off): opening a round with a hand grenade, for the personas in bot_nade_ids.
//  1 = in bot_nade_share of the rounds the bot takes the bandolier, has the grenade out in the countdown and throws one of the recorded
//      throws for this map and spawn (bot_nade_dir/<map>.tsv); no fitting throw, no throw
//  2 = a grenade he still has after the opening goes where he last saw an enemy, when that is far enough away
//  8 = BOTNADE lines (counts and one line a throw, persona ids only)
// Grenades come with the bandolier when tgren is above 0. No other bot takes one in hand: BOTLIB_NadeBar, whatever the switch says.
#define NADE_MAX 1600
#define NADE_FUSE 2.0f
#define NADE_NEAR_SPAWN 160.f
#define NADE_NEAR_SPAWN2 320.f
#define NADE_FIT 160.f				// a throw fits when it goes off this close to where the recorded one did
#define NADE_FIT_ENEMY 170.f
#define NADE_SELF 400.f				// never closer to himself, now or where he is heading
#define NADE_KEEP 470.f				// until it has gone off he walks no nearer than this
#define NADE_MATE 500.f				// its reach (GRENADE_DAMRAD x 2)
#define NADE_MATE_WALL 200.f		// a mate behind a wall
#define NADE_OPEN_UNTIL 6.f			// s after the go signal

enum { NP_IDLE, NP_TAKE, NP_AIM, NP_PULL, NP_THROW, NP_BACK };

typedef struct { vec3_t spawn, from, bang; float yaw, pitch; int mode; } nade_throw_t;
typedef struct
{
	int persona, round, drawn_round, dry;	// dry: rounds in a row without a throw
	int rounds, throws;						// this map's
	qboolean want, lca, thrown, late;
	int phase, since, cand[24], ncand, target, tries;
	vec3_t at;								// what the throw is meant for
	float yaw, pitch, err;
	int mode;
	qboolean fit;
	vec3_t seen;
	int seen_frame;
	int go_frame;
	vec3_t pred;							// where it should go off, as it left the hand
	int bang_frame;							// when
	unsigned int rng;
} nade_bot_t;

static cvar_t *bot_nade, *bot_nade_share, *bot_nade_ids, *bot_nade_dir;
static nade_throw_t nt[NADE_MAX];
static int nt_n;
static char nt_map[MAX_QPATH];
static nade_bot_t nb[MAX_CLIENTS + 1];
SEAT_STATE(nb, 0)
static struct { unsigned long rounds, want, out, nofit, open, late, put, other, mate, near, wall, wait; } ns;
static char ns_map[MAX_QPATH];

static int nade_bits(void)
{
	if (!bot_nade)
	{
		bot_nade = gi.cvar("bot_nade", "0", 0);
		bot_nade_share = gi.cvar("bot_nade_share", "0.5", 0);
		bot_nade_ids = gi.cvar("bot_nade_ids", "", 0);
		bot_nade_dir = gi.cvar("bot_nade_dir", "", 0);
	}
	return (int)bot_nade->value;
}

static nade_bot_t *nade_get(const edict_t *self)
{
	const int i = (int)(self - g_edicts);
	if (!nade_bits() || !self->is_bot || !self->client || i < 1 || i > MAX_CLIENTS || self->bot.skill.persona <= 0)
		return NULL;
	nade_bot_t *b = &nb[i];
	if (b->persona != self->bot.skill.persona)
	{
		memset(b, 0, sizeof(*b));
		b->persona = self->bot.skill.persona;
		b->drawn_round = b->round = -1;
		b->rng = 2463534242u + (unsigned int)level.framenum * 7919u + (unsigned int)i * 104729u;
	}
	const bot_persona_t *p = BOTLIB_PERSONA_Get(b->persona);
	char ids[512], *id;
	Q_strlcpy(ids, bot_nade_ids->string, sizeof(ids));
	for (id = strtok(ids, " ,"); id; id = strtok(NULL, " ,"))
		if (p && !Q_stricmp(id, p->id))
			return b;
	return NULL;
}

// Own numbers, so that the shared random stream stays as it is
static float nade_rnd(nade_bot_t *b)
{
	b->rng ^= b->rng << 13;
	b->rng ^= b->rng >> 17;
	b->rng ^= b->rng << 5;
	return (float)(b->rng & 0xffffff) / 16777216.f;
}

static void nade_load(void)
{
	if (!strcmp(nt_map, level.mapname))
		return;
	Q_strlcpy(nt_map, level.mapname, sizeof(nt_map));
	nt_n = 0;
	char path[MAX_OSPATH], line[256];
	Q_snprintf(path, sizeof(path), "%s/%s.tsv", bot_nade_dir->string, level.mapname);
	FILE *f = bot_nade_dir->string[0] ? fopen(path, "r") : NULL;
	if (!f)
	{
		gi.dprintf("BOTNADE no table for %s\n", level.mapname);
		return;
	}
	while (nt_n < NADE_MAX && fgets(line, sizeof(line), f))
	{
		nade_throw_t *t = &nt[nt_n];
		if (line[0] == '#' || sscanf(line, "%f %f %f %f %f %f %f %f %d %f %f %f", &t->spawn[0], &t->spawn[1], &t->spawn[2], &t->from[0], &t->from[1],
			&t->from[2], &t->yaw, &t->pitch, &t->mode, &t->bang[0], &t->bang[1], &t->bang[2]) != 12 || t->mode < 0 || t->mode > 2)
			continue;
		nt_n++;
	}
	fclose(f);
	gi.dprintf("BOTNADE map %s throws %d\n", level.mapname, nt_n);
}

// A bot's hand is barred from the grenade: every bot, always. The habit below puts it there itself
qboolean BOTLIB_NadeBar(const edict_t *self, int item_num)
{
	return self->is_bot && item_num == GRENADE_NUM;
}

// The habit has the hands: no other code changes the gun, reloads or bandages
qboolean BOTLIB_NadeHands(const edict_t *self)
{
	const int i = (int)(self - g_edicts);
	return bot_nade && bot_nade->value && self->is_bot && i >= 1 && i <= MAX_CLIENTS && nb[i].phase != NP_IDLE && nb[i].phase != NP_BACK;
}

// The round's item: the bandolier in a grenade round
int BOTLIB_NadeItem(edict_t *self, int item)
{
	nade_bot_t *b = nade_get(self);
	if (!b || tgren->value <= 0 || !ITF_ALLOWED(BAND_NUM) || !WPF_ALLOWED(GRENADE_NUM))
		return item;
	if (b->drawn_round != game.roundNum)
	{
		b->drawn_round = game.roundNum;
		// steers on throws, not on tries: some rounds have no safe throw. Never more than two rounds in a row without the habit
		const float sh = bot_nade_share->value;
		b->want = sh > 0.f && (nade_rnd(b) < sh + 0.35f * (sh * b->rounds - b->throws) || b->dry >= 2);
	}
	// the other rounds draw their items as before
	return b->want ? BAND_NUM : item == BAND_NUM ? KEV_NUM : item;
}

// ---------------------------------------------------------------------------- the arc
static const float nade_speed[3] = { 400.f, 720.f, 920.f };

// The grenade's way from a player at org who looks along yaw, pitch: gas_fire, fire_grenade2 and SV_Physics_Bounce; su, sr = their scatter.
// False when it meets the sky or a wall close by. way: its place 0.1 s apart
static qboolean nade_fly(const edict_t *self, const vec3_t org, float yaw, float pitch, int mode, float su, float sr, vec3_t end, vec3_t *way, int *nway)
{
	vec3_t ang = { pitch, yaw, 0.f }, fw, rt, up, off = { 8.f, 8.f, 14.f }, p, v, q, eye;
	AngleVectors(ang, fw, rt, up);
	VectorCopy(org, q);
	P_ProjectSource(self->client, q, off, fw, rt, p);
	VectorCopy(org, eye);
	eye[2] += 14.f;
	if (gi.trace(eye, NULL, NULL, p, (edict_t *)self, MASK_SOLID).fraction < 1.f)
		return false;
	VectorScale(fw, nade_speed[mode], v);
	VectorMA(v, 200.f + su, up, v);
	VectorMA(v, sr, rt, v);
	const int n = (int)(NADE_FUSE * HZ);
	*nway = 0;
	for (int k = 0; k < n; k++)
	{
		v[2] -= sv_gravity->value * FRAMETIME;
		float left = FRAMETIME;
		qboolean lies = false;
		for (int hit = 0; hit < 8 && left > 0.f && !lies; hit++)
		{
			VectorMA(p, left, v, q);
			const trace_t tr = gi.trace(p, NULL, NULL, q, (edict_t *)self, MASK_SOLID);
			VectorCopy(tr.endpos, p);
			if (tr.startsolid || (tr.fraction < 1.f && tr.surface && (tr.surface->flags & SURF_SKY)))
				return false;
			if (tr.fraction < 1.f)
			{
				vec3_t nv, pv;
				VectorScale(tr.plane.normal, DotProduct(tr.plane.normal, v), nv);
				VectorSubtract(v, nv, pv);
				VectorScale(pv, 0.75f, pv);
				VectorMA(pv, -0.6f, nv, v);
				lies = tr.plane.normal[2] > 0.7f && v[0] * v[0] + v[1] * v[1] < 400.f && v[2] < sv_gravity->value * FRAMETIME * 1.5f;
			}
			left *= 1.f - tr.fraction;
		}
		if ((k + 1) % game.framediv == 0 && *nway < 20)
		{
			VectorCopy(p, way[*nway]);
			(*nway)++;
		}
		if (lies)
			break;
	}
	for (; *nway < 20; (*nway)++)
		VectorCopy(p, way[*nway]);
	VectorCopy(p, end);
	VectorSubtract(way[4], org, q);
	return VectorLength(q) >= 220.f;	// half a second on it's well clear of him
}

// Where a player will be t seconds on, going as he does now
static void nade_ahead(const edict_t *e, float t, vec3_t out)
{
	vec3_t v = { e->velocity[0], e->velocity[1], 0.f }, to;
	VectorMA(e->s.origin, t, v, to);
	VectorCopy(gi.trace(e->s.origin, NULL, NULL, to, (edict_t *)e, MASK_SOLID).endpos, out);
}

static qboolean nade_reach(const vec3_t bang, const vec3_t at)
{
	vec3_t d;
	VectorSubtract(bang, at, d);
	const float l = VectorLength(d);
	if (l < NADE_MATE_WALL)
		return true;
	if (l >= NADE_MATE)
		return false;
	vec3_t a, c;
	VectorCopy(bang, a);
	VectorCopy(at, c);
	a[2] += 4.f;
	return gi.trace(a, NULL, NULL, c, NULL, MASK_SOLID).fraction >= 1.f;
}

// Nobody of his own side in the way or in its reach when it goes off, and not himself. wait: s until it leaves the hand
static qboolean nade_safe(const edict_t *self, const vec3_t org, const vec3_t end, vec3_t *way, float wait, qboolean count)
{
	vec3_t d, at;
	VectorSubtract(end, org, d);
	nade_ahead(self, wait + NADE_FUSE, at);
	vec3_t e;
	VectorSubtract(end, at, e);
	if (VectorLength(d) < NADE_SELF || VectorLength(e) < NADE_SELF)
	{
		ns.near += count;
		return false;
	}
	for (int i = 0; i < num_players; i++)
	{
		const edict_t *m = players[i];
		if (!m || m == self || !m->inuse || !m->client || !IS_ALIVE(m) || m->solid == SOLID_NOT || m->client->resp.team != self->client->resp.team)
			continue;
		if (!teamplay->value)
			continue;
		for (int k = 0; k < 14; k++)
		{
			if (k % 4 == 0)
				nade_ahead(m, wait + 0.1f * k, at);
			VectorSubtract(way[k], at, d);
			if (d[0] * d[0] + d[1] * d[1] < 64.f * 64.f && fabsf(d[2]) < 64.f)
			{
				ns.mate += count;
				return false;
			}
		}
		if (nade_reach(end, m->s.origin))
		{
			ns.mate += count;
			return false;
		}
		nade_ahead(m, wait + NADE_FUSE * 0.5f, at);
		if (nade_reach(end, at))
		{
			ns.mate += count;
			return false;
		}
		nade_ahead(m, wait + NADE_FUSE, at);
		if (nade_reach(end, at))
		{
			ns.mate += count;
			return false;
		}
	}
	return true;
}

// Turns yaw, pitch until the grenade thrown from org goes off as near as it can to at. The miss, or a big number
static float nade_solve(const edict_t *self, const vec3_t org, const vec3_t at, int mode, float *yaw, float *pitch, vec3_t end, vec3_t *way)
{
	float best = 1e6f, y = *yaw, p = *pitch, step = 8.f;
	vec3_t e, w[20], d;
	int n;
	for (int k = 0; k < 9; k++)
	{
		const float cy = y, cp = p;
		static const float dir[5][2] = { { 0.f, 0.f }, { 1.f, 0.f }, { -1.f, 0.f }, { 0.f, 1.f }, { 0.f, -1.f } };
		qboolean moved = false;
		for (int j = k ? 1 : 0; j < 5; j++)
		{
			const float ty = cy + dir[j][0] * step, tp = cp + dir[j][1] * step;
			if (tp < -70.f || tp > 45.f || !nade_fly(self, org, ty, tp, mode, 0.f, 0.f, e, w, &n))
				continue;
			VectorSubtract(e, at, d);
			const float l = VectorLength(d);
			if (l < best)
			{
				best = l;
				y = ty;
				p = tp;
				moved = true;
				VectorCopy(e, end);
				memcpy(way, w, sizeof(w));
			}
		}
		if (best < 40.f)
			break;
		if (!moved)
		{
			step *= 0.5f;
			if (step < 1.f)
				break;
		}
	}
	*yaw = y;
	*pitch = p;
	return best;
}

// The same throw with the hand's scatter and a step to either side: still near enough, still safe
static qboolean nade_sure(const edict_t *self, const vec3_t org, const vec3_t at, float yaw, float pitch, int mode, float wait, float fit, qboolean count)
{
	static const float dev[6][4] = { { 10.f, 10.f, 20.f, 0.f }, { -10.f, 10.f, -20.f, 0.f }, { 10.f, -10.f, -20.f, 0.f }, { -10.f, -10.f, 20.f, 0.f },
		{ 0.f, 0.f, 0.f, 24.f }, { 0.f, 0.f, 0.f, -24.f } };	// up, right, along his way, across it
	for (int k = 0; k < 6; k++)
	{
		vec3_t o, e, w[20], d, v = { self->velocity[0], self->velocity[1], 0.f };
		int n;
		VectorNormalize(v);
		VectorMA(org, dev[k][2], v, o);
		o[0] -= v[1] * dev[k][3];
		o[1] += v[0] * dev[k][3];
		if (!nade_fly(self, o, yaw, pitch, mode, dev[k][0], dev[k][1], e, w, &n))
			return false;
		VectorSubtract(e, at, d);
		if (VectorLength(d) > fit * 1.6f || !nade_safe(self, o, e, w, wait, count))
			return false;
	}
	return true;
}

static float nade_yaw(const vec3_t from, const vec3_t to)
{
	return RAD2DEG(atan2f(to[1] - from[1], to[0] - from[0]));
}

// The throws from this spawn, in a drawn order
static void nade_cands(nade_bot_t *b, const edict_t *self)
{
	b->ncand = 0;
	for (int pass = 0; pass < 2 && !b->ncand; pass++)
	{
		const float r = pass ? NADE_NEAR_SPAWN2 : NADE_NEAR_SPAWN;
		int seen = 0;
		for (int i = 0; i < nt_n; i++)
		{
			vec3_t d;
			VectorSubtract(nt[i].spawn, self->s.origin, d);
			if (d[0] * d[0] + d[1] * d[1] > r * r || fabsf(d[2]) > 64.f)
				continue;
			seen++;
			if (b->ncand < 24)
				b->cand[b->ncand++] = i;
			else
			{
				const int k = (int)(nade_rnd(b) * seen);
				if (k < 24)
					b->cand[k] = i;
			}
		}
	}
	for (int i = b->ncand - 1; i > 0; i--)
	{
		const int k = (int)(nade_rnd(b) * (i + 1)), t = b->cand[i];
		b->cand[i] = b->cand[k];
		b->cand[k] = t;
	}
	b->target = 0;
}

// One throw tried from where he will be when it leaves the hand. True and set in b when it fits and is safe
static qboolean nade_try(nade_bot_t *b, const edict_t *self, const vec3_t at, float yaw, float pitch, int mode, float wait, float fit, qboolean count)
{
	vec3_t org, end, way[20];
	nade_ahead(self, wait, org);
	const float err = nade_solve(self, org, at, mode, &yaw, &pitch, end, way);
	if (err > fit)
	{
		ns.wall += count;
		return false;
	}
	if (!nade_safe(self, org, end, way, wait, count) || !nade_sure(self, org, at, yaw, pitch, mode, wait, fit, count))
		return false;
	VectorCopy(at, b->at);
	b->yaw = yaw;
	b->pitch = pitch;
	b->mode = mode;
	b->err = err;
	return true;
}

// Some of the throws a frame: two of this spawn's, two made nearest to where the bot will be
static qboolean nade_pick(nade_bot_t *b, const edict_t *self, float wait)
{
	vec3_t org, d;
	int near[12], n = 0;
	float dist[12];
	nade_ahead(self, wait, org);
	for (int i = 0; i < nt_n; i++)
	{
		VectorSubtract(nt[i].from, org, d);
		const float l = VectorLength(d);
		if (l > 260.f || (n == 12 && l >= dist[11]))
			continue;
		int k = n < 12 ? n++ : 11;
		for (; k > 0 && dist[k - 1] > l; k--)
		{
			dist[k] = dist[k - 1];
			near[k] = near[k - 1];
		}
		dist[k] = l;
		near[k] = i;
	}
	for (int k = 0; k < 4; k++, b->target++)
	{
		if (k < 2 ? !n : !b->ncand)
			continue;
		const nade_throw_t *t = &nt[k < 2 ? near[b->target % n] : b->cand[b->target % b->ncand]];
		const float turn = nade_yaw(org, t->bang) - nade_yaw(t->from, t->bang);
		if (nade_try(b, self, t->bang, t->yaw + turn, t->pitch, t->mode, wait, NADE_FIT, true))
			return true;
	}
	return false;
}

// The pin is out and none of them fits: any safe way, the one ahead first
static qboolean nade_any(nade_bot_t *b, const edict_t *self, float wait, qboolean leaving)
{
	static const float turn[7] = { 0.f, 25.f, -25.f, 55.f, -55.f, 90.f, -90.f };
	vec3_t org, end, way[20];
	int n;
	nade_ahead(self, wait, org);
	const float base = !leaving && VectorLength(self->velocity) > 60.f ? RAD2DEG(atan2f(self->velocity[1], self->velocity[0])) : self->client->v_angle[YAW];
	for (int k = 0; k < (leaving ? 3 : 7); k++)	// already leaving the hand: only what he can still turn to
		for (int j = 0; j < 2; j++)
		{
			const float yaw = base + turn[k], pitch = j ? -32.f : -14.f;
			if (!nade_fly(self, org, yaw, pitch, 2, 0.f, 0.f, end, way, &n) || !nade_safe(self, org, end, way, wait, false) ||
				!nade_sure(self, org, end, yaw, pitch, 2, wait, 200.f, false))
				continue;
			VectorCopy(end, b->at);
			b->yaw = yaw;
			b->pitch = pitch;
			b->mode = 2;
			b->err = 0.f;
			return true;
		}
	return false;
}

static qboolean nade_at(nade_bot_t *b, const edict_t *self, const vec3_t at, float wait)
{
	vec3_t org, d;
	nade_ahead(self, wait, org);
	VectorSubtract(at, org, d);
	if (VectorLength(d) < 480.f || VectorLength(d) > 1500.f)
		return false;
	for (int mode = 2; mode >= 0; mode--)
		for (int k = 0; k < 3; k++)
			if (nade_try(b, self, at, nade_yaw(org, at), -5.f - 18.f * k, mode, wait, NADE_FIT_ENEMY, false))
				return true;
	return false;
}

static void nade_phase(nade_bot_t *b, int phase)
{
	b->phase = phase;
	b->since = level.framenum;
}

static gitem_t *nade_gun(const edict_t *self)
{
	static const int nums[6] = { SNIPER_NUM, M4_NUM, M3_NUM, HC_NUM, MP5_NUM, DUAL_NUM };
	for (int i = 0; i < 6; i++)
		if (INV_AMMO((edict_t *)self, nums[i]) > 0)
			return FindItemByNum(nums[i]);
	return FindItemByNum(MK23_NUM);
}

static void nade_print(void)
{
	if (!strcmp(ns_map, level.mapname))
		return;
	Q_strlcpy(ns_map, level.mapname, sizeof(ns_map));
	memset(&ns, 0, sizeof(ns));
	for (int i = 0; i <= MAX_CLIENTS; i++)
	{
		nb[i].persona = 0;
		nb[i].phase = NP_IDLE;
	}
}

static void nade_line(void)
{
	if (nade_bits() & 8)
		gi.dprintf("BOTNADE N rounds %lu wanted %lu out %lu none fits %lu thrown open %lu later %lu put away %lu | refused: mate %lu, himself %lu, no arc %lu | frames kept back %lu | by others %lu\n",
			ns.rounds, ns.want, ns.out, ns.nofit, ns.open, ns.late, ns.put, ns.mate, ns.near, ns.wall, ns.wait, ns.other);
}

// Eases the view to the throw and keeps the way he runs
static void nade_view(edict_t *self, const nade_bot_t *b, usercmd_t *ucmd, float *left)
{
	const float y0 = self->client->v_angle[YAW], p0 = self->client->v_angle[PITCH], own = SHORT2ANGLE(ucmd->angles[YAW]);
	float dy = anglemod(b->yaw - y0), dp = b->pitch - p0;
	if (dy > 180.f)
		dy -= 360.f;
	*left = max(fabsf(dy), fabsf(dp));
	const float cap = 420.f * FRAMETIME, part = 1.f - powf(0.4f, FRAMETIME * 10.f);
	float sy = fabsf(dy) < 3.f ? dy : dy * part, sp = fabsf(dp) < 3.f ? dp : dp * part;
	sy = sy > cap ? cap : sy < -cap ? -cap : sy;
	sp = sp > cap ? cap : sp < -cap ? -cap : sp;
	*left = max(fabsf(dy - sy), fabsf(dp - sp));
	const float ny = y0 + sy, turn = DEG2RAD(own - ny);
	const float f = ucmd->forwardmove, s = ucmd->sidemove;
	ucmd->forwardmove = (short)(f * cosf(turn) + s * sinf(turn));
	ucmd->sidemove = (short)(s * cosf(turn) - f * sinf(turn));
	ucmd->angles[YAW] = ANGLE2SHORT(ny);
	ucmd->angles[PITCH] = ANGLE2SHORT(p0 + sp);
}

// The last word on the command of a frame
void BOTLIB_NadeCmd(edict_t *self, usercmd_t *ucmd)
{
	nade_bot_t *b = nade_get(self);
	if (!b)
		return;
	nade_print();
	const int bits = nade_bits(), now = level.framenum;
	gitem_t *nade = FindItemByNum(GRENADE_NUM);
	gclient_t *c = self->client;
	if (!IS_ALIVE(self) || self->solid == SOLID_NOT)
	{
		b->phase = NP_IDLE;
		return;
	}
	const qboolean lca = lights_camera_action > 0;
	if (lca && !b->lca)
	{
		b->round = game.roundNum;
		b->rounds++;
		b->dry++;
		b->phase = NP_IDLE;
		b->thrown = b->late = false;
		b->seen_frame = -1;
		b->go_frame = -1;
		b->bang_frame = 0;
		b->ncand = 0;
		nade_load();
		ns.rounds++;
		if (c->inventory[ITEM_INDEX(nade)] > 0)
		{
			ns.want++;
			if (bits & 1)
				nade_cands(b, self);
			if (b->ncand)
				nade_phase(b, NP_TAKE);
			else
				b->late = true;
		}
	}
	if (!lca && b->lca)
		b->go_frame = now;
	b->lca = lca;
	if (!lca && !team_round_going)
	{
		if (b->phase == NP_PULL && c->weapon == nade)
			ucmd->buttons |= BUTTON_ATTACK;	// the round is over: the pin stays held
		if (b->phase != NP_IDLE && c->weapon != nade)
			b->phase = NP_IDLE;
		return;
	}
	if (self->bot.see_enemies && self->enemy)
	{
		VectorCopy(self->enemy->s.origin, b->seen);
		b->seen_frame = now;
	}
	if (now < b->bang_frame && !lca && self->groundentity)
	{
		vec3_t d;
		const float yaw = DEG2RAD(SHORT2ANGLE(ucmd->angles[YAW])), f = ucmd->forwardmove, s = ucmd->sidemove;
		VectorSubtract(b->pred, self->s.origin, d);
		const float to = d[0] * (f * cosf(yaw) + s * sinf(yaw)) + d[1] * (f * sinf(yaw) - s * cosf(yaw));
		if (VectorLength(d) < NADE_KEEP + 60.f && to > 0.f)
		{
			ucmd->forwardmove = ucmd->sidemove = 0;
			if (ucmd->upmove > 0)
				ucmd->upmove = 0;
			ns.wait++;
		}
	}
	const float t = b->go_frame > 0 ? (now - b->go_frame) * FRAMETIME : -1.f;
	const qboolean busy = self->bot.touching_ladder || self->waterlevel > 1;
	const int gf = c->ps.gunframe;
	const qboolean held = c->weapon == nade, primed = held && gf >= GRENADE_IDLE_FIRST && gf <= GRENADE_IDLE_LAST;
	float left = 180.f;

	if (b->phase == NP_IDLE)
	{
		// what's left of it: where an enemy just went out of sight
		if (!(bits & 2) || b->thrown || t < 3.f || c->inventory[ITEM_INDEX(nade)] < 1 || self->bot.see_enemies || busy || c->bandaging || c->bleeding ||
			self->health < 50 || c->weaponstate != WEAPON_READY || b->seen_frame < 0 || now - b->seen_frame < (int)(0.6f * HZ) ||
			now - b->seen_frame > (int)(2.f * HZ) || (now - b->seen_frame) % game.framediv || !nade_at(b, self, b->seen, 2.0f))
			return;
		b->late = true;
		nade_phase(b, NP_TAKE);
	}
	if (b->phase == NP_TAKE)
	{
		if (held && c->weaponstate == WEAPON_READY)
		{
			ns.out++;
			nade_phase(b, NP_AIM);
		}
		else if (!held && c->weaponstate == WEAPON_READY && c->newweapon != nade)
			c->newweapon = nade;
		else if (now - b->since > 3 * HZ)
		{
			b->phase = NP_IDLE;
			b->thrown = true;
		}
		ucmd->buttons &= ~BUTTON_ATTACK;
		return;
	}
	if (b->phase == NP_AIM)
	{
		ucmd->buttons &= ~BUTTON_ATTACK;
		if (!held)
		{
			b->phase = NP_IDLE;
			return;
		}
		if (lca)
			return;
		const float wait = 1.3f;
		const qboolean ok = busy ? false : b->late ? nade_at(b, self, b->seen, wait) : nade_pick(b, self, wait);
		// an enemy far off doesn't stop him, one close by does
		const qboolean close = self->bot.see_enemies && self->enemy && VectorDistance(self->enemy->s.origin, self->s.origin) < 600.f;
		if (ok && !close)
		{
			ucmd->buttons |= BUTTON_ATTACK;
			nade_phase(b, NP_PULL);
		}
		else if (close || now - b->since > (int)(1.5f * HZ) + (b->late ? 0 : (int)(NADE_OPEN_UNTIL * HZ)) || (!b->late && t > 4.f))
		{
			// the pin is still in: back to the gun
			ns.put++;
			ns.nofit += !close;
			b->late = true;
			c->newweapon = nade_gun(self);
			nade_phase(b, NP_BACK);
			return;
		}
	}
	if (b->phase == NP_PULL)
	{
		if (!held)
		{
			b->phase = NP_IDLE;
			return;
		}
		ucmd->buttons |= BUTTON_ATTACK;
		if (c->weaponstate == WEAPON_FIRING)
			nade_phase(b, NP_THROW);
		else if (!busy)
		{
			const float wait = primed ? 0.6f : 0.6f + max(0.f, (80 - gf) * 0.1f);
			vec3_t at;
			VectorCopy(b->at, at);
			b->fit = nade_try(b, self, at, b->yaw, b->pitch, b->mode, wait, NADE_FIT * 1.2f, false);
			if (!b->fit && primed)
			{
				// it doesn't go there from here any more: another one, or an enemy in the open
				b->fit = (self->enemy && self->bot.see_enemies && nade_at(b, self, self->enemy->s.origin, wait)) || nade_pick(b, self, wait);
				if (!b->fit && now - b->since > (int)(1.2f * HZ))
					b->fit = nade_any(b, self, wait, false);
			}
			c->pers.grenade_mode = b->mode;
			nade_view(self, b, ucmd, &left);
			if (primed && b->fit && left < 6.f)
				ucmd->buttons &= ~BUTTON_ATTACK;	// lets go: it leaves the hand half a second later
		}
		return;
	}
	if (b->phase == NP_THROW)
	{
		ucmd->buttons &= ~BUTTON_ATTACK;
		if (!held || c->weaponstate != WEAPON_FIRING)
		{
			b->thrown = true;
			b->throws++;
			b->dry = 0;
			nade_phase(b, NP_BACK);
			return;
		}
		vec3_t at, org, end, way[20];
		VectorCopy(b->at, at);
		const float wait = max(0.f, (9 - gf) * 0.1f);
		nade_ahead(self, wait, org);
		float y = b->yaw, p = b->pitch;
		if (nade_solve(self, org, at, b->mode, &y, &p, end, way) < NADE_FIT * 1.5f && nade_safe(self, org, end, way, wait, false))
		{
			b->yaw = y;
			b->pitch = p;
		}
		else if (gf <= 5)
			nade_any(b, self, wait, true);
		nade_view(self, b, ucmd, &left);
		return;
	}
	if (b->phase == NP_BACK)
	{
		// the pistol comes up by itself, then the gun
		gitem_t *gun = nade_gun(self);
		if (c->weapon == gun || now - b->since > 5 * HZ)
			b->phase = NP_IDLE;
		else if (c->weaponstate == WEAPON_READY && c->newweapon != gun)
			c->newweapon = gun;
	}
}

// Called by fire_grenade2 for everybody: who threw it
void BOTLIB_NadeThrown(edict_t *self, edict_t *grenade, int speed)
{
	const int bits = nade_bits();
	if (!bits || !self->is_bot || !self->client)
		return;
	nade_bot_t *b = nade_get(self);
	const bot_persona_t *p = BOTLIB_PERSONA_Get(self->bot.skill.persona);
	const qboolean own = b && (b->phase == NP_THROW || speed <= 0);
	if (own)
	{
		vec3_t w[20];
		int n;
		VectorCopy(speed > 0 ? b->at : self->s.origin, b->pred);
		if (speed > 0)
			nade_fly(self, self->s.origin, self->client->v_angle[YAW], self->client->v_angle[PITCH], self->client->pers.grenade_mode, 0.f, 0.f, b->pred, w, &n);
		b->bang_frame = level.framenum + (int)(NADE_FUSE * HZ);
		ns.open += speed > 0 && !b->late;
		ns.late += speed > 0 && b->late;
	}
	else
		ns.other++;
	if (!(bits & 8))
		return;
	if (!own)
	{
		gi.dprintf("BOTNADE X %s speed %d frame %d phase %d\n", p ? p->id : "-", speed, level.framenum, b ? b->phase : -1);
		return;
	}
	gi.dprintf("BOTNADE T %s %s s %.1f speed %d from %.0f %.0f %.0f for %.0f %.0f %.0f miss %.0f rounds %d throws %d | yaw %.0f of %.0f pitch %.0f of %.0f\n", p->id, speed <= 0 ? "dropped" : b->late ? "later" : "open",
		(level.framenum - b->go_frame) * FRAMETIME, speed, self->s.origin[0], self->s.origin[1], self->s.origin[2], b->at[0], b->at[1], b->at[2], b->err, b->rounds, b->throws + 1,
		self->client->v_angle[YAW], b->yaw, self->client->v_angle[PITCH], b->pitch);
	nade_line();
	(void)grenade;
}

void BOTLIB_NadeBang(edict_t *grenade)
{
	if (!grenade->owner || !grenade->owner->is_bot || !(nade_bits() & 8) || !grenade->owner->client)
		return;
	const nade_bot_t *b = nade_get(grenade->owner);
	vec3_t d;
	float mate = 9999.f, foe = 9999.f;
	for (int i = 0; i < num_players; i++)
	{
		const edict_t *e = players[i];
		if (!e || !e->inuse || !e->client || !IS_ALIVE(e) || e == grenade->owner)
			continue;
		VectorSubtract(e->s.origin, grenade->s.origin, d);
		const float l = VectorLength(d);
		if (e->client->resp.team == grenade->owner->client->resp.team)
			mate = min(mate, l);
		else
			foe = min(foe, l);
	}
	VectorSubtract(grenade->s.origin, b ? b->at : grenade->s.origin, d);
	vec3_t o, q;
	VectorSubtract(grenade->s.origin, b ? b->pred : grenade->s.origin, q);
	VectorSubtract(grenade->s.origin, grenade->owner->s.origin, o);
	gi.dprintf("BOTNADE B off %.0f mate %.0f enemy %.0f himself %.0f flight %.0f at %.0f %.0f %.0f\n", VectorLength(d), mate, foe, VectorLength(o), VectorLength(q),
		grenade->s.origin[0], grenade->s.origin[1], grenade->s.origin[2]);
}

void BOTLIB_NadeHurt(const edict_t *targ, const edict_t *attacker, int take, int health)
{
	if (!attacker || !attacker->client || !attacker->is_bot || !targ->client || !(nade_bits() & 8))
		return;
	gi.dprintf("BOTNADE H %s take %d left %d\n", targ == attacker ? "self" : targ->client->resp.team == attacker->client->resp.team ? "mate" : "enemy", take, health - take);
}
