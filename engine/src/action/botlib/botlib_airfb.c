// botlib_airfb.c -- bot_airfb (bits, default 0 = off; v78air): each bot's time at hop speed held to its own player's by feedback.
//
// On V73-k2 the bots are 22.8 u/s slower than their own players (rho +0.80), -19.9 of it in the air; their time at 350+ u/s out
// of contact is half of people's, while their jumps a minute run above their players' (v74ex: chain rules that are the same for
// every bot move bots toward people in general, and jump_pm overshoots). Here each bot measures, out of contact (no enemy in view
// in the last 3 s, not hurt, not firing), its own running share of time at 350+ u/s, its mean air speed (|vz| > 50) and its jumps
// a minute (ground to air at vz > 100, not on a ladder), and compares them with its player's (bot_airfb_file, people's 10 Hz frames,
// an/afbtab.py). Two PI controllers turn the errors into u_s (speed: + = the bot is slower than its player) and u_j (jumps: - = the
// bot jumps more than its player), each within +-bot_airfb_umax. A slow player's bot, at or over its target, gets u_s <= 0 and hops less.
//
//  1 = the soft-chain chance (bot_sjx 2048's draw at a chain's start) moved by u_s on the log-odds scale (bot_airfb_ks a unit)
//  2 = the chain start: the director's hop draw (bot_travel 4's chance) times exp(bot_airfb_kp * u_s) and its retry wait over it;
//      with u_s > 0 a chain may also start out of contact on a run leg the director did not ask to hop, at bot_airfb_rate * u_s a second
//  4 = the take-off speed a chain waits for: base - bot_airfb_kf * u_s (140..300 u/s)
//  8 = the jump controller: u_j < 0 also scales the chain start (2) and the follow-on (32) down, and holds path jump links (16) longer
// 16 = path jump links: on the ground on a NODE_JUMP link under the player's jump take-off speed (table jfl, 200..300), with the floor
//      0.3 s ahead safe, the link's end 96 u+ away and at most 48 u up, the jump waits up to bot_airfb_jhold s for speed (the
//      re-jumps from 137 u/s); not on repaired up-links (their own take-off points)
// 32 = the second take-off: at a chain's end a follow-on is drawn with chance sigmoid(u_s (+ u_j)): drawn, a new chain may start
//      within 1.5 s even unasked (as 2's unasked start); not drawn, no chain starts for 1.5 s
// 64 = the levers act in contact too (default: out of contact only; the measure is always out of contact)
// 256 = targets centered in the match: each bot's target is the mean of what the match's bots measure plus bot_airfb_spread times its
//      player's offset from the mean of the players present (target - mean target), for all three quantities. The bots' level is
//      left where it is (the push averages zero); only their order and spread follow the players', and map effects cancel. Round 1:
//      people's own targets saturated every bot's controller (even the slowest player is above every bot), so all hopped more alike
// 128 = an AFB console line per bot every 30 s: client, persona, measured / target 350+ share, air speed, jumps a minute, u_s, u_j
//
// bot_airfb_file: "AFB1 n", then "p <persona id> <s350> <airsp> <jpm> <s400> <jfl>" (ids only; built from names outside git)
#include "../g_local.h"
#include "botlib.h"

#define AF_MAXP 256

static cvar_t *bot_airfb, *bot_airfb_file, *bot_airfb_tau, *bot_airfb_ki, *bot_airfb_kpe, *bot_airfb_umax, *bot_airfb_ks, *bot_airfb_kp,
	*bot_airfb_rate, *bot_airfb_kf, *bot_airfb_jhold, *bot_airfb_kj, *bot_airfb_spread;
static char af_path[MAX_OSPATH];
static qboolean af_read;
static float af_tgt[AF_MAXP + 1][5];	// s350, airsp, jpm, s400, jfl
static qboolean af_have[AF_MAXP + 1];
typedef struct
{
	int persona, last_frame, vis_frame, hurt_frame, health, follow_until, hold_frame, hold_link;
	qboolean was_ground;
	float t, t350, ta, sa, nj;	// EMA sums out of contact: time, time at 350+, air time, air speed x time, jumps
	float is, ij, us, uj;		// integrators and outputs
	float m[3];			// the running measures (s350, air speed, jumps a minute), for bit 256's match means
	int next_log;
} af_state_t;
static af_state_t af_st[MAX_CLIENTS + 1];
SEAT_STATE(af_st, 0)
static int af_c[8];
static int af_jr[7];	// bit 16 passes: uplink, near the end, waited out, fast enough, unsafe ahead, no floor ahead, high	// soft draws moved, starts scaled, unasked starts, floors moved, jump holds, follow-ons drawn, follow-on holds, no row

int BOTLIB_AirfbBits(void)
{
	if (!bot_airfb)
	{
		bot_airfb = gi.cvar("bot_airfb", "0", 0);
		bot_airfb_file = gi.cvar("bot_airfb_file", "", 0);
		bot_airfb_tau = gi.cvar("bot_airfb_tau", "90", 0);		// s of out-of-contact time the running measure forgets over
		bot_airfb_ki = gi.cvar("bot_airfb_ki", "0.02", 0);		// integrator gain a second per unit of error
		bot_airfb_kpe = gi.cvar("bot_airfb_kpe", "0.3", 0);		// proportional gain
		bot_airfb_umax = gi.cvar("bot_airfb_umax", "2", 0);
		bot_airfb_ks = gi.cvar("bot_airfb_ks", "1.2", 0);		// bit 1: log-odds a unit of u_s
		bot_airfb_kp = gi.cvar("bot_airfb_kp", "0.5", 0);		// bit 2: log chain-start factor a unit
		bot_airfb_rate = gi.cvar("bot_airfb_rate", "0.25", 0);		// bit 2: unasked starts a second a unit of u_s
		bot_airfb_kf = gi.cvar("bot_airfb_kf", "30", 0);		// bit 4: u/s a unit
		bot_airfb_jhold = gi.cvar("bot_airfb_jhold", "0.35", 0);	// bit 16: longest wait for speed on a jump link (s)
		bot_airfb_kj = gi.cvar("bot_airfb_kj", "1", 0);		// bit 8: weight of u_j in the start and follow-on
		bot_airfb_spread = gi.cvar("bot_airfb_spread", "1", 0);	// bit 256: the players' offsets times this
	}
	return (int)bot_airfb->value;
}

static void af_load(void)
{
	if (af_read && !strcmp(af_path, bot_airfb_file->string))
		return;
	af_read = true;
	Q_strlcpy(af_path, bot_airfb_file->string, sizeof(af_path));
	memset(af_have, 0, sizeof(af_have));
	if (!af_path[0])
		return;
	FILE *f = fopen(af_path, "r");
	if (!f)
	{
		gi.dprintf("AIRFB: can't open %s\n", af_path);
		return;
	}
	char line[256], id[64];
	int np = 0;
	float v[5];
	while (fgets(line, sizeof(line), f))
	{
		if (line[0] != 'p')
			continue;
		if (sscanf(line, "p %63s %f %f %f %f %f", id, &v[0], &v[1], &v[2], &v[3], &v[4]) != 6)
			continue;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p <= 0 || p > AF_MAXP)
			continue;
		memcpy(af_tgt[p], v, sizeof(v));
		af_have[p] = true;
		np++;
	}
	fclose(f);
	gi.dprintf("AIRFB: %s: %d personas with their player's targets\n", af_path, np);
}

static af_state_t *af_get(edict_t *self)
{
	const int cl = (int)(self - g_edicts);
	if (cl <= 0 || cl > MAX_CLIENTS || !self->client)
		return NULL;
	af_load();
	const int p = self->bot.skill.persona;
	if (p <= 0 || p > AF_MAXP || !af_have[p])
		return NULL;
	return &af_st[cl];
}

static qboolean af_contact(edict_t *self, const af_state_t *s)
{
	return level.framenum - s->vis_frame < 3 * HZ || level.framenum - s->hurt_frame < 3 * HZ;
}

// the levers act out of contact only, unless bit 64
static qboolean af_free(edict_t *self, const af_state_t *s)
{
	return (BOTLIB_AirfbBits() & 64) || !af_contact(self, s);
}

// After ClientThink, every bot every frame: the running measure and the two controllers
void BOTLIB_AirfbFrame(edict_t *self, const usercmd_t *ucmd)
{
	if (!BOTLIB_AirfbBits())
		return;
	af_state_t *s = af_get(self);
	if (!s)
	{
		af_c[7]++;
		return;
	}
	const int p = self->bot.skill.persona;
	if (s->persona != p || level.framenum < s->last_frame)
	{
		memset(s, 0, sizeof(*s));
		s->persona = p;
		s->vis_frame = s->hurt_frame = -100000;
		// a prior of 20 s at the player's own values: the controllers start from zero error
		s->t = 20.f;
		s->t350 = 20.f * af_tgt[p][0];
		s->ta = 20.f * 0.35f;
		s->sa = s->ta * af_tgt[p][1];
		s->nj = 20.f * af_tgt[p][2] / 60.f;
		s->health = self->health;
	}
	s->last_frame = level.framenum;
	if (self->bot.see_enemies || (ucmd->buttons & BUTTON_ATTACK))
		s->vis_frame = level.framenum;
	if (self->health < s->health)
		s->hurt_frame = level.framenum;
	s->health = self->health;
	const qboolean ground = self->groundentity != NULL;
	const qboolean jumped = s->was_ground && !ground && self->velocity[2] > 100.f && !self->bot.touching_ladder && self->waterlevel < 2;
	s->was_ground = ground;
	if (!IS_ALIVE(self) || (teamplay->value && (!team_round_going || lights_camera_action)) || af_contact(self, s))
		return;
	const float dt = 1.f / HZ, k = expf(-dt / fmaxf(5.f, bot_airfb_tau->value));
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	const qboolean air = fabsf(self->velocity[2]) > 50.f;
	s->t = s->t * k + dt;
	s->t350 = s->t350 * k + (sp >= 350.f ? dt : 0.f);
	s->ta = s->ta * k + (air ? dt : 0.f);
	s->sa = s->sa * k + (air ? sp * dt : 0.f);
	s->nj = s->nj * k + (jumped ? 1.f : 0.f);
	float T[3] = { af_tgt[p][0], af_tgt[p][1], af_tgt[p][2] };
	const float m350 = s->t350 / s->t, mair = s->ta > 1.f ? s->sa / s->ta : T[1], mjpm = 60.f * s->nj / s->t;
	s->m[0] = m350;
	s->m[1] = mair;
	s->m[2] = mjpm;
	if (BOTLIB_AirfbBits() & 256)
	{
		// the bots in this match with a row and some measure of their own (t past the 20 s prior)
		float M[3] = { 0 }, P[3] = { 0 };
		int n = 0;
		for (int i = 1; i <= game.maxclients && i <= MAX_CLIENTS; i++)
		{
			const af_state_t *o = &af_st[i];
			const edict_t *e = g_edicts + i;
			if (!e->inuse || !e->client || o->persona <= 0 || o->persona != e->bot.skill.persona || o->t < 25.f || level.framenum - o->last_frame > HZ)
				continue;
			for (int k = 0; k < 3; k++)
			{
				M[k] += o->m[k];
				P[k] += af_tgt[o->persona][k];
			}
			n++;
		}
		if (n < 3 || s->t < 25.f)
			return;
		const float g = bot_airfb_spread->value;
		for (int k = 0; k < 3; k++)
			T[k] = M[k] / n + g * (T[k] - P[k] / n);
	}
	// errors in people's between-player SDs (afbtab.py: 0.042, 15.8 u/s, 1.9 a minute)
	const float es = 0.5f * ((T[0] - m350) / 0.042f + (T[1] - mair) / 15.8f), ej = (T[2] - mjpm) / 1.9f;
	const float U = bot_airfb_umax->value, ki = bot_airfb_ki->value * dt, kpe = bot_airfb_kpe->value;
	s->is = Q_clipf(s->is + ki * es, -U, U);
	s->ij = Q_clipf(s->ij + ki * ej, -U, U);
	s->us = Q_clipf(kpe * es + s->is, -U, U);
	s->uj = Q_clipf(kpe * ej + s->ij, -U, U);
	if ((BOTLIB_AirfbBits() & 128) && level.framenum >= s->next_log)
	{
		s->next_log = level.framenum + 30 * HZ;
		gi.dprintf("AFB %d %d %.3f %.3f %.0f %.0f %.1f %.1f %.2f %.2f %.0f\n", (int)(self - g_edicts), p, m350, T[0], mair, T[1], mjpm, T[2],
			s->us, s->uj, s->t);
	}
}

static float af_us(edict_t *self, af_state_t **ps)
{
	af_state_t *s = af_get(self);
	if (ps)
		*ps = s;
	return s && af_free(self, s) ? s->us : 0.f;
}

// u_s plus the jump controller's brake (bit 8: only u_j < 0 counts, scaled by bot_airfb_kj)
static float af_ustart(edict_t *self, const af_state_t *s)
{
	if (!s || !af_free(self, s))
		return 0.f;
	float u = s->us;
	if ((BOTLIB_AirfbBits() & 8) && s->uj < 0.f)
		u += bot_airfb_kj->value * s->uj;
	return u;
}

// bit 1: the soft-chain chance
float BOTLIB_AirfbSoft(edict_t *self, float base)
{
	if (!(BOTLIB_AirfbBits() & 1))
		return base;
	af_state_t *s;
	const float u = af_us(self, &s);
	if (!s)
		return base;
	af_c[0]++;
	const float b = Q_clipf(base, 0.02f, 0.98f);
	const float l = logf(b / (1.f - b)) + bot_airfb_ks->value * u;
	return 1.f / (1.f + expf(-l));
}

// bit 2: the chain start chance's factor (the retry wait divides by it)
float BOTLIB_AirfbStartK(edict_t *self)
{
	if (!(BOTLIB_AirfbBits() & 2))
		return 1.f;
	af_state_t *s = af_get(self);
	if (!s)
		return 1.f;
	af_c[1]++;
	return expf(bot_airfb_kp->value * af_ustart(self, s));
}

// bits 2 / 32: a chain may start on a run leg the director did not ask to hop: out of contact, u > 0 at a rate, or in a drawn follow-on
qboolean BOTLIB_AirfbUnasked(edict_t *self)
{
	const int bits = BOTLIB_AirfbBits();
	if (!(bits & (2 | 32)) || self->bot.intent.speed != INTENT_RUN)
		return false;
	af_state_t *s = af_get(self);
	if (!s || af_contact(self, s))
		return false;
	if ((bits & 32) && level.framenum < s->follow_until)
	{
		af_c[2]++;
		return true;
	}
	if (!(bits & 2))
		return false;
	const float u = af_ustart(self, s);
	if (u <= 0.f || random() >= bot_airfb_rate->value * u / HZ)
		return false;
	af_c[2]++;
	return true;
}

// a chain started unasked keeps running on the ground while the leg is still a run leg out of contact
qboolean BOTLIB_AirfbKeep(edict_t *self)
{
	af_state_t *s = af_get(self);
	return s && self->bot.intent.speed == INTENT_RUN && !af_contact(self, s);
}

// bit 4: the take-off speed a chain waits for
float BOTLIB_AirfbFloor(edict_t *self, float base)
{
	if (!(BOTLIB_AirfbBits() & 4))
		return base;
	af_state_t *s;
	const float u = af_us(self, &s);
	if (!s)
		return base;
	af_c[3]++;
	return Q_clipf(base - bot_airfb_kf->value * u, 140.f, 300.f);
}

// bit 32, at a chain's end: a follow-on within 1.5 s or none
void BOTLIB_AirfbChainEnd(edict_t *self, int *next_try)
{
	if (!(BOTLIB_AirfbBits() & 32))
		return;
	af_state_t *s = af_get(self);
	if (!s || !af_free(self, s))
		return;
	const float u = af_ustart(self, s);
	if (random() < 1.f / (1.f + expf(-u)))
	{
		s->follow_until = level.framenum + (int)(1.5f * HZ);
		af_c[5]++;
	}
	else
	{
		s->follow_until = 0;
		*next_try = level.framenum + (int)(1.5f * HZ);
		af_c[6]++;
	}
}

// bit 16: on the ground on a jump link from cur to next: true = do not jump yet (run on for speed)
qboolean BOTLIB_AirfbJumpHold(edict_t *self, int cur, int next)
{
	if (!(BOTLIB_AirfbBits() & 16) || cur == INVALID || next == INVALID || cur >= numnodes || next >= numnodes)
		return false;
	af_state_t *s = af_get(self);
	if (!s || !af_free(self, s) || self->bot.bi.speed <= 0 || VectorEmpty(self->bot.bi.dir))
		return false;
	if (BOTLIB_UplinkIs(cur, next) || nodes[next].origin[2] > self->s.origin[2] + 48.f)
	{
		af_jr[BOTLIB_UplinkIs(cur, next) ? 0 : 6]++;
		return false;
	}
	// room to run: the take-off stays at least 96 u (xy) from the link's end
	const float tx = nodes[next].origin[0] - self->s.origin[0], ty = nodes[next].origin[1] - self->s.origin[1];
	if (tx * tx + ty * ty < 96.f * 96.f)
	{
		af_jr[1]++;
		return false;
	}
	float hold = bot_airfb_jhold->value;
	if ((BOTLIB_AirfbBits() & 8) && s->uj < 0.f)
		hold *= 1.f - 0.25f * s->uj;
	const int link = cur * 4096 + next;
	if (s->hold_link != link || level.framenum - s->hold_frame > 2 * HZ)
	{
		s->hold_link = link;
		s->hold_frame = level.framenum;
	}
	if (level.framenum - s->hold_frame >= (int)(hold * HZ))
	{
		af_jr[2]++;
		return false;
	}
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	const float want = Q_clipf(af_tgt[s->persona][4], 200.f, 300.f);
	if (sp >= want)
	{
		af_jr[3]++;
		return false;
	}
	vec3_t d = { self->bot.bi.dir[0], self->bot.bi.dir[1], 0 };
	if (VectorNormalize(d) < 0.1f || !BOTLIB_MoveSafe(self, d, 0.3f))
	{
		af_jr[4]++;
		return false;
	}
	// the floor itself must go on (a gap ahead is not a safe drop here): ground within 24 u under every 16 u of the next 0.3 s + 32 u
	const float run = 0.3f * fmaxf(sp, 200.f) + 32.f;
	for (float x = 16.f; x <= run; x += 16.f)
	{
		vec3_t a = { self->s.origin[0] + d[0] * x, self->s.origin[1] + d[1] * x, self->s.origin[2] + 18.f }, b = { a[0], a[1], self->s.origin[2] - 24.f };
		const trace_t tr = gi.trace(a, self->mins, self->maxs, b, self, MASK_PLAYERSOLID | MASK_WATER);
		if (tr.startsolid || tr.allsolid || tr.fraction >= 1.f || (tr.contents & MASK_WATER))
		{
			af_jr[5]++;
			return false;
		}
	}
	af_c[4]++;
	return true;
}

void BOTLIB_AirfbStats(void)
{
	static int next;
	if (!BOTLIB_AirfbBits() || level.framenum < next)
		return;
	next = level.framenum + 60 * HZ;
	gi.dprintf("AIRFB soft %d, starts %d, unasked %d, floors %d, jump holds %d, follow-ons %d / held %d, no row %d; jump passes: uplink %d near %d waited %d fast %d unsafe %d nofloor %d high %d\n",
		af_c[0], af_c[1], af_c[2], af_c[3], af_c[4], af_c[5], af_c[6], af_c[7], af_jr[0], af_jr[1], af_jr[2], af_jr[3], af_jr[4], af_jr[5], af_jr[6]);
	memset(af_c, 0, sizeof(af_c));
	memset(af_jr, 0, sizeof(af_jr));
}
