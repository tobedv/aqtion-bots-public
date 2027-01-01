#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

// bot_empty (v190empty, bits, default 0 = off): what the bot's player does when the gun runs dry in a fight, from his own games.
//  1 = an empty rifle with an enemy in sight: reload, pistol or a thrown knife at his shares for the gun and the distance
//      (takes the place of bot_weap 1's average)
//  2 = the change before it is empty, with M4_LOW or SN_LOW rounds left: pistol or knife at his rates (takes the place of bot_weap 2)
//  4 = without the knife: the pistol where he would take it
//  8 = BOTEMPTY lines (counts, no names), 16 = a line for every throw
// bot_empty_file, ids only: "<id> e <gun> <band> <reload> <pistol> <knife>", "<id> l <gun> <pistol x> <knife x>",
// "* h <gun> <rounds> <band> <pistol per s> <knife per s>"; id * = everybody. gun 0 = M4 and MP5, 1 = sniper, 2 = M4 and MP5 without a magazine left; band: under 300, 500, 1000, beyond.
// A drawn knife is thrown as soon as it is up: at the enemy, or where he was last seen a moment ago; else back to the rifle.
#define EM_MAXP 256
#define EM_BANDS 4
#define M4_LOW 7
#define SN_LOW 2
#define KNIFE_SPEED 1200.f
#define KNIFE_UP 0.17f				// Knife_Fire
#define KNIFE_LAST 105				// the frame it leaves the hand
#define KNIFE_OUT 2.0f				// s in hand without a throw: back to the rifle
#define KNIFE_BLIND 1.0f			// s since the enemy was in sight
#define EM_HOLD 3.0f				// s since the enemy was in sight: the fight is over

typedef struct { float e[3][EM_BANDS][3], l[2][2]; } empty_row_t;
typedef struct
{
	int low, low_gun, low_frame;		// bit 2: the answer in force (2 pistol, 3 knife), the rifle it is for, the last draw's frame
	int knife, up_frame, throws, count;	// the knife is meant for a throw; the frame it was ready
	vec3_t seen, vel;
	int seen_frame, hand;				// hand: the frame his hand has got to the next weapon
	float ey, ep;						// this throw's error, units across and up at the target
	float off;							// degrees the view is still away from it
} empty_bot_t;

static cvar_t *bot_empty, *bot_empty_b, *bot_empty_file, *bot_empty_err, *bot_empty_lowk;
static empty_row_t er[EM_MAXP + 1];	// 0 = everybody
static float eh[2][M4_LOW + 1][EM_BANDS][2];
static empty_bot_t eb[MAX_CLIENTS + 1];
SEAT_STATE(eb, 0)
static char em_path[MAX_OSPATH];
static qboolean em_read;
static struct { unsigned long e[4], low[4], up, thrown, blind, back, dead; } es;

static int empty_num(const edict_t *self)
{
	const int cn = (int)(self - g_edicts);
	return (cn > 0 && cn <= MAX_CLIENTS && self->client && self->is_bot) ? cn : 0;
}

int BOTLIB_EmptyBits(const edict_t *self)
{
	if (!bot_empty)
	{
		bot_empty = gi.cvar("bot_empty", "0", 0);
		bot_empty_b = gi.cvar("bot_empty_b", "-1", 0);	// test only: team 2's bits; negative = bot_empty
		bot_empty_file = gi.cvar("bot_empty_file", "", 0);
		bot_empty_err = gi.cvar("bot_empty_err", "1", 0);	// scale on the knife's error
		bot_empty_lowk = gi.cvar("bot_empty_lowk", "1", 0);	// bit 2: scale on people's rates (a bot's last rounds are gone sooner)
	}
	if (!empty_num(self))
		return 0;
	return (int)(bot_empty_b->value >= 0 && self->client->resp.team == TEAM2 ? bot_empty_b->value : bot_empty->value);
}

static int empty_gun(int num)
{
	return num == M4_NUM || num == MP5_NUM ? 0 : num == SNIPER_NUM ? 1 : -1;
}

static int empty_band(float d)
{
	return d < 300.f ? 0 : d < 500.f ? 1 : d < 1000.f ? 2 : 3;
}

static void empty_load(void)
{
	if (em_read && !strcmp(em_path, bot_empty_file->string))
		return;
	em_read = true;
	Q_strlcpy(em_path, bot_empty_file->string, sizeof(em_path));
	memset(eh, 0, sizeof(eh));
	for (int i = 0; i <= EM_MAXP; i++)
		er[i].e[0][0][0] = -1.f;
	FILE *f = em_path[0] ? fopen(em_path, "r") : NULL;
	if (!f)
	{
		gi.dprintf("BOTEMPTY: can't open '%s'\n", em_path);
		return;
	}
	char line[256], id[64], key[8];
	int n = 0;
	// everybody's lines come first in the file: a player's row starts as theirs
	while (fgets(line, sizeof(line), f))
	{
		float v[5];
		const int k = sscanf(line, "%63s %7s %f %f %f %f %f", id, key, &v[0], &v[1], &v[2], &v[3], &v[4]);
		if (line[0] == '#' || k < 5)
			continue;
		const int p = strcmp(id, "*") ? BOTLIB_PERSONA_Find(id) : 0, gn = Q_clip((int)v[0], 0, 2), g = gn > 0;
		if (p < 0 || p > EM_MAXP || (!p && strcmp(id, "*")))
			continue;
		if (key[0] == 'h' && k == 7)
		{
			const int r = Q_clip((int)v[1], 0, M4_LOW), b = Q_clip((int)v[2], 0, EM_BANDS - 1);
			eh[g][r][b][0] = v[3];
			eh[g][r][b][1] = v[4];
			continue;
		}
		if (p && er[p].e[0][0][0] < 0.f)
		{
			er[p] = er[0];
			n++;
		}
		if (key[0] == 'e' && k == 7)
			for (int i = 0; i < 3; i++)
				er[p].e[gn][Q_clip((int)v[1], 0, EM_BANDS - 1)][i] = v[2 + i];
		else if (key[0] == 'l')
		{
			er[p].l[g][0] = v[1];
			er[p].l[g][1] = v[2];
		}
	}
	fclose(f);
	gi.dprintf("BOTEMPTY: %d players from %s\n", n, em_path);
}

static const empty_row_t *empty_row(const edict_t *self)
{
	empty_load();
	const int p = self->bot.skill.persona;
	if (p > 0 && p <= EM_MAXP && er[p].e[0][0][0] >= 0.f)
		return &er[p];
	return er[0].e[0][0][0] >= 0.f ? &er[0] : NULL;
}

static float empty_unseen(const edict_t *self)
{
	const empty_bot_t *b = &eb[empty_num(self)];
	return b->seen_frame && b->seen_frame <= level.framenum ? (level.framenum - b->seen_frame) * FRAMETIME : 99.f;
}

static qboolean empty_has(edict_t *self)
{
	return INV_AMMO(self, KNIFE_NUM) > 0 && !(BOTLIB_EmptyBits(self) & 4);
}

static void empty_knife(edict_t *self, qboolean on)
{
	empty_bot_t *b = &eb[empty_num(self)];
	b->knife = on;
	b->up_frame = 0;
	b->count = INV_AMMO(self, KNIFE_NUM);
	if (on)
	{
		// the miss, in units at the target: grows slowly with the distance (people's kills a throw by distance)
		const float u1 = fmaxf(random(), 1e-4f), u2 = random() * 2.f * M_PI, r = sqrtf(-2.f * logf(u1));
		b->ey = r * cosf(u2);
		b->ep = r * sinf(u2);
	}
}

// An enemy in sight within the last second: the fight people's answers were counted in
qboolean BOTLIB_EmptySeen(const edict_t *self, float *dist)
{
	if (dist)
	{
		vec3_t d;
		VectorSubtract(eb[empty_num(self)].seen, self->s.origin, d);
		*dist = VectorLength(d);
	}
	return empty_unseen(self) <= 1.f;
}

qboolean BOTLIB_EmptyWatch(const edict_t *self)
{
	if (!(BOTLIB_EmptyBits(self) & 2))
		return false;
	if (eb[empty_num(self)].low)
		return true;
	const int num = self->client->weapon ? self->client->weapon->typeNum : 0, g = empty_gun(num);
	if (g < 0 || !BOTLIB_EmptySeen(self, NULL))
		return false;
	return BOTLIB_CheckWeaponLoadedAmmo((edict_t *)self, num) <= (g ? SN_LOW : M4_LOW);
}

qboolean BOTLIB_EmptyHand(const edict_t *self)
{
	return !(BOTLIB_EmptyBits(self) & 1) || level.framenum >= eb[empty_num(self)].hand;
}

qboolean BOTLIB_EmptyAway(edict_t *self)
{
	if (!BOTLIB_EmptyBits(self))
		return false;
	return BOTLIB_WeapEmptyChoice(self) > 1 || (eb[empty_num(self)].low && self->client->weapon && empty_gun(self->client->weapon->typeNum) >= 0);
}

qboolean BOTLIB_EmptyFight(const edict_t *self)
{
	return empty_unseen(self) < EM_HOLD;
}

// Bit 1: this empty rifle's answer at this distance: 1 reload, 2 pistol, 3 knife
int BOTLIB_EmptyDraw(edict_t *self, int primary, float dist, qboolean pistol_ok, qboolean clips)
{
	const int g = empty_gun(primary);
	const empty_row_t *r = g < 0 ? NULL : empty_row(self);
	if (!r)
		return 0;
	const float *e = r->e[!clips && !g ? 2 : g][empty_band(dist)];
	const float rl = clips ? e[0] : 0.f;	// no magazine left: his pistol or his knife
	const float u = random() * max(rl + e[1] + e[2], 0.0001f);
	int c = u < e[2] ? 3 : u < e[2] + e[1] || !clips ? 2 : 1;
	if (c == 3 && !empty_has(self))
		c = 2;
	if (c == 2 && !pistol_ok)
		c = clips ? 1 : 0;
	if (!c)
		return 0;
	eb[empty_num(self)].hand = level.framenum + (int)((0.1f + 0.2f * random()) * HZ);	// people leave an empty rifle after 0.2-0.4 s
	es.e[c]++;
	es.e[0]++;
	empty_knife(self, c == 3);
	return c;
}

// Bit 1 while the answer is the knife: 3 = still to be thrown, 2 = thrown, 1 = nobody to throw it at
int BOTLIB_EmptyKnife(edict_t *self)
{
	const empty_bot_t *b = &eb[empty_num(self)];
	if (INV_AMMO(self, KNIFE_NUM) < b->count || INV_AMMO(self, KNIFE_NUM) < 1)
		return 2;
	return b->knife ? 3 : 1;
}

// Bit 2: 0 = stay with the rifle, 2 pistol, 3 knife; held until the fight is over
int BOTLIB_EmptyLow(edict_t *self, int primary, int rounds, float dist, qboolean pistol_ok)
{
	empty_bot_t *b = &eb[empty_num(self)];
	const int g = empty_gun(primary);
	const int now = level.framenum;
	if (g < 0 || rounds < 1 || rounds > (g ? SN_LOW : M4_LOW))
	{
		b->low = 0;
		return 0;
	}
	if (b->low && (b->low_gun != primary || empty_unseen(self) > EM_HOLD))
		b->low = 0;
	if (b->low == 3)
	{
		const int k = BOTLIB_EmptyKnife(self);
		if (k != 3)
			b->low = k == 2 && pistol_ok ? 2 : 0;
	}
	if (b->low == 2 && !pistol_ok)
		b->low = 0;
	if (b->low)
		return b->low;
	const float dt = b->low_frame && now > b->low_frame ? min((now - b->low_frame) * FRAMETIME, 0.2f) : FRAMETIME;
	b->low_frame = now;
	const empty_row_t *r = empty_unseen(self) <= 1.f ? empty_row(self) : NULL;
	if (!r || self->client->weapon != FindItemByNum(primary))
		return 0;
	const float *h = eh[g][rounds][empty_band(dist)];
	const float k = h[1] * r->l[g][1], hk = empty_has(self) ? k : 0.f;
	const float hp = pistol_ok ? h[0] * r->l[g][0] + (BOTLIB_EmptyBits(self) & 4 ? k : 0.f) : 0.f;
	if (hp + hk <= 0.f || random() >= 1.f - expf(-(hp + hk) * dt * bot_empty_lowk->value))
		return 0;
	b->low_gun = primary;
	b->low = random() * (hp + hk) < hk ? 3 : 2;
	es.low[0]++;
	es.low[b->low]++;
	empty_knife(self, b->low == 3);
	return b->low;
}

// View angles that carry a knife from here to a point; the way must be free of walls and mates
static qboolean empty_solve(edict_t *self, const vec3_t org, const vec3_t at, float slack, float *yaw, float *pitch, float *fly)
{
	vec3_t fw, rt, start, d, ang, off = { 24.f, 8.f, self->viewheight - 8.f };
	vec3_t o;
	VectorCopy(org, o);
	VectorSubtract(at, o, d);
	*yaw = RAD2DEG(atan2f(d[1], d[0]));
	*pitch = 0.f;
	float t = 0.f, ce = 1.f;
	for (int i = 0; i < 6; i++)
	{
		VectorSet(ang, *pitch, *yaw, 0.f);
		AngleVectors(ang, fw, rt, NULL);
		fw[2] += KNIFE_UP;
		Knife_ProjectSource(self->client, o, off, fw, rt, start);
		VectorSubtract(at, start, d);
		const float h = sqrtf(d[0] * d[0] + d[1] * d[1]);
		if (h < 1.f)
			return false;
		t = h / (KNIFE_SPEED * ce);
		const float up = (d[2] + 0.5f * sv_gravity->value * t * t) / max(t, 0.01f) / KNIFE_SPEED;
		if (up > 0.95f || up < -0.95f)
			return false;
		const float e = asinf(up);
		ce = max(cosf(e), 0.2f);
		*yaw = RAD2DEG(atan2f(d[1], d[0]));
		*pitch = -RAD2DEG(e - asinf(KNIFE_UP * cosf(e)));
	}
	*fly = t;
	// the flight
	vec3_t p, v, q;
	VectorSet(ang, *pitch, *yaw, 0.f);
	AngleVectors(ang, fw, rt, NULL);
	fw[2] += KNIFE_UP;
	Knife_ProjectSource(self->client, o, off, fw, rt, p);
	VectorNormalize(fw);
	VectorScale(fw, KNIFE_SPEED, v);
	trace_t tr = gi.trace(o, NULL, NULL, p, self, MASK_SHOT);
	const int n = max(1, (int)(t / 0.05f + 0.99f));
	const float dt = t / n;
	for (int i = 0; i <= n; i++)
	{
		if (tr.fraction < 1.f)
		{
			if (tr.ent && tr.ent->client)
				return !(self->client->resp.team && tr.ent->client->resp.team == self->client->resp.team);
			VectorSubtract(tr.endpos, at, d);
			return VectorLength(d) < slack;
		}
		if (i == n)
			break;
		VectorMA(p, dt, v, q);
		q[2] -= 0.5f * sv_gravity->value * dt * dt;
		v[2] -= sv_gravity->value * dt;
		tr = gi.trace(p, NULL, NULL, q, self, MASK_SHOT);
		VectorCopy(q, p);
	}
	return true;
}

static void empty_print(void)
{
	static int next;
	if (level.framenum < next && next <= level.framenum + 120 * HZ)
		return;
	next = level.framenum + 60 * HZ;
	gi.dprintf("BOTEMPTY cum: empty %lu reload %lu pistol %lu knife %lu | low %lu pistol %lu knife %lu | knife up %lu thrown %lu unseen %lu back %lu\n",
		es.e[0], es.e[1], es.e[2], es.e[3], es.low[0], es.low[2], es.low[3], es.up, es.thrown, es.blind, es.back);
}

// The last word on the command while a knife is meant for a throw, and no shot while the hands change
void BOTLIB_EmptyCmd(edict_t *self, usercmd_t *ucmd)
{
	const int bits = BOTLIB_EmptyBits(self);
	if (!bits)
		return;
	if (bits & 8)
		empty_print();
	empty_bot_t *b = &eb[empty_num(self)];
	gclient_t *c = self->client;
	if (!IS_ALIVE(self) || self->solid == SOLID_NOT || lights_camera_action > 0)
	{
		b->knife = b->low = b->seen_frame = 0;
		return;
	}
	if (self->bot.see_enemies && self->enemy && self->enemy->inuse)
	{
		VectorCopy(self->enemy->s.origin, b->seen);
		VectorCopy(self->enemy->velocity, b->vel);
		if (self->enemy->maxs[2] == CROUCHING_MAXS2)
			b->seen[2] -= 14.f;
		b->seen_frame = level.framenum;
	}
	if (b->low && empty_gun(c->weapon ? c->weapon->typeNum : 0) >= 0)
		ucmd->buttons &= ~BUTTON_ATTACK;	// the rifle goes down with rounds in it
	if (!b->knife)
		return;
	const qboolean held = c->weapon == FindItemByNum(KNIFE_NUM);
	vec3_t d;
	if (INV_AMMO(self, KNIFE_NUM) < b->count)
	{
		b->knife = 0;
		es.thrown++;
		es.blind += !self->bot.see_enemies;
		if (bits & 16)
		{
			VectorSubtract(b->seen, self->s.origin, d);
			gi.dprintf("BOTEMPTY throw at %.0f u, %.1f s after sight, %.1f s in hand, view off %.0f\n", VectorLength(d), empty_unseen(self),
				b->up_frame ? (level.framenum - b->up_frame) * FRAMETIME : 0.f, b->off);
		}
		return;
	}
	if (!held)
	{
		ucmd->buttons &= ~BUTTON_ATTACK;
		if (b->up_frame)
			b->knife = 0;
		return;
	}
	c->pers.knife_mode = 1;
	const qboolean firing = c->weaponstate == WEAPON_FIRING;
	if (!b->up_frame && c->weaponstate == WEAPON_READY)
	{
		b->up_frame = level.framenum;
		es.up++;
	}
	const float unseen = empty_unseen(self);
	if (!firing && (unseen > EM_HOLD || (b->up_frame && (level.framenum - b->up_frame) * FRAMETIME > KNIFE_OUT)))
	{
		b->knife = 0;
		es.back++;
		ucmd->buttons &= ~BUTTON_ATTACK;
		return;
	}
	const float wait = firing ? max(0, KNIFE_LAST - c->ps.gunframe) * 0.1f : 0.4f;
	vec3_t at, org;
	float yaw, pitch, fly = 0.f;
	qboolean ok = false;
	VectorMA(self->s.origin, wait, self->velocity, org);
	org[2] = self->s.origin[2];
	for (int i = 0; i < 2; i++)
	{
		// leads him for what he does now, not beyond half a second and never into the unseen for long
		VectorMA(b->seen, min(min(wait + fly, 0.8f), max(0.3f, 0.8f - unseen)), b->vel, at);
		at[2] = b->seen[2] + 4.f;
		VectorSubtract(at, self->s.origin, d);
		const float r = bot_empty_err->value * 30.f * powf(max(VectorLength(d), 60.f) / 300.f, 0.4f);
		const float a = atan2f(d[1], d[0]);
		at[0] -= sinf(a) * b->ey * r;
		at[1] += cosf(a) * b->ey * r;
		at[2] += b->ep * r;
		ok = empty_solve(self, org, at, unseen > 0.1f ? 150.f : 80.f, &yaw, &pitch, &fly);
	}
	if (!ok && !firing)
	{
		ucmd->buttons &= ~BUTTON_ATTACK;
		return;
	}
	// eases the view there and keeps the way he runs
	const float y0 = c->v_angle[YAW], p0 = c->v_angle[PITCH], own = SHORT2ANGLE(ucmd->angles[YAW]);
	float dy = anglemod(yaw - y0), dp = pitch - p0;
	if (dy > 180.f)
		dy -= 360.f;
	const float cap = 420.f * FRAMETIME, part = 1.f - powf(0.4f, FRAMETIME * 10.f);
	const float sy = Q_clipf(fabsf(dy) < 3.f ? dy : dy * part, -cap, cap), sp = Q_clipf(fabsf(dp) < 3.f ? dp : dp * part, -cap, cap);
	const float ny = y0 + sy, turn = DEG2RAD(own - ny), f = ucmd->forwardmove, s = ucmd->sidemove;
	ucmd->forwardmove = (short)(f * cosf(turn) + s * sinf(turn));
	ucmd->sidemove = (short)(s * cosf(turn) - f * sinf(turn));
	ucmd->angles[YAW] = ANGLE2SHORT(ny);
	ucmd->angles[PITCH] = ANGLE2SHORT(p0 + sp);
	ucmd->buttons &= ~BUTTON_ATTACK;
	b->off = max(fabsf(dy - sy), fabsf(dp - sp));
	if (!firing && c->weaponstate == WEAPON_READY && unseen <= KNIFE_BLIND && b->off < 25.f)
		ucmd->buttons |= BUTTON_ATTACK;	// the arm takes most of a second: the view is there when it leaves the hand
}
