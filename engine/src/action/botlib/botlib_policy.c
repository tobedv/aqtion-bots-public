// botlib_policy.c -- situation-conditioned movement policy from human demos
// (<game>/<botdir>/human/<map>.policy, tools/demomine/policyagg.py; format in its docstring).
//
// For a bot's own situation (cell, round phase, alive advantage, the last kill it knows about) the
// file gives the hold probability and where humans stopped next. BOTLIB_POLICY_Goal is a goal-picker
// hook: it takes a rifleman over from the hotspot lifecycle when a kill it knows about happens
// while it holds, and drives idle bots with sampled destinations and human-length holds.
// Only legit knowledge is used: alive counts (obituaries are public), kill positions within hearing
// range or in line of sight at the moment of the kill.

#include "../g_local.h"
#include "botlib.h"
#include "../acesrc/acebot.h"

#define POL_K				5
#define POL_LEVELS			5
#define POL_KEY_SHIFT		1			// key region = (cx >> 1, cy >> 1, cz), as policyagg.py
#define POL_HEAR			1200.f
#define POL_NEAR			600.f
#define POL_MEMORY			12.f		// seconds a kill stays the last event
#define POL_MAX_ROUND		45.f		// seconds into the round after which the role logic hunts again
#define POL_ARRIVE			110.f
#define POL_PAUSE			0.3f		// share of arrivals that pause (human stationary share is ~7 %)
#define POL_HOLD_SCALE		0.4f		// hold3 counts time inside stops too; scaled for a per-decision roll
#define POL_SPREAD			400.f		// min distance between a pick and every teammate / teammate goal

typedef struct { int cx, cy, cz; float w; } pol_dest_t;

typedef struct
{
	int rx, ry, rz, ph, adv, ev, rec, quad;
	int n;
	float hold3, hold6, dwell, travel;
	int nm, ns;
	pol_dest_t mv[POL_K], st[POL_K];
} pol_rec_t;

typedef struct
{
	int frame;			// level.framenum of the kill, 0 = none this round
	int kk;				// 1 own team died, 2 enemy died
	qboolean known;		// position known to this bot
	vec3_t pos;
} pol_know_t;

enum { POL_NONE, POL_TRAVEL, POL_HOLD };

typedef struct
{
	int mode, until, dest, round;
	qboolean active;	// the policy owns this bot's goals this round
	int rolled_kill;	// kill frame the takeover roll was made for
} pol_state_t;

static pol_rec_t* pol_recs;
static int pol_n, pol_cellsize = 64;
static char pol_map[MAX_QPATH];
static pol_state_t pol_st[MAX_EDICTS];
SEAT_STATE(pol_st, 0)
static pol_know_t pol_know[MAX_EDICTS];
SEAT_STATE(pol_know, 0)
static vec3_t pol_lastpos[MAX_EDICTS];
SEAT_STATE(pol_lastpos, 0)
static byte pol_alive[MAX_EDICTS];
SEAT_STATE(pol_alive, 0)
static int pol_update_frame = -1, pol_round, pol_prev_rf;
static int pol_team_alive[MAX_TEAMS + 1];
static cvar_t* pol_on;

static int pol_cmp(const void* pa, const void* pb)
{
	const pol_rec_t *a = pa, *b = pb;
	if (a->rx != b->rx) return a->rx < b->rx ? -1 : 1;
	if (a->ry != b->ry) return a->ry < b->ry ? -1 : 1;
	if (a->rz != b->rz) return a->rz < b->rz ? -1 : 1;
	if (a->ph != b->ph) return a->ph - b->ph;
	if (a->adv != b->adv) return a->adv - b->adv;
	if (a->ev != b->ev) return a->ev - b->ev;
	if (a->rec != b->rec) return a->rec - b->rec;
	return a->quad - b->quad;
}

static const char* pol_list(const char* p, pol_dest_t* out, int* count)
{
	int k = 0, used = 0;
	*count = 0;
	if (sscanf(p, "%d %n", &k, &used) < 1)
		return NULL;
	p += used;
	for (int i = 0; i < k; i++)
	{
		pol_dest_t d;
		if (sscanf(p, "%d %d %d %f %n", &d.cx, &d.cy, &d.cz, &d.w, &used) < 4)
			return NULL;
		p += used;
		if (i < POL_K)
			out[(*count)++] = d;
	}
	return p;
}

static void pol_load(void)
{
	char filename[MAX_QPATH * 2], line[2048], tag[8], mapname[MAX_QPATH];
	cvar_t* game_dir = gi.cvar("game", "action", 0);
	cvar_t* botdir = gi.cvar("botdir", "bots", 0);

	free(pol_recs);
	pol_recs = NULL;
	pol_n = 0;
	memset(pol_st, 0, sizeof(pol_st));
	memset(pol_know, 0, sizeof(pol_know));
	Q_strlcpy(pol_map, level.mapname, sizeof(pol_map));
	if (!bot_humandata->value)
		return;
	Q_snprintf(filename, sizeof(filename), "./%s/%s/human/%s.policy", game_dir->string, botdir->string, level.mapname);
	FILE* f = fopen(filename, "r");
	if (!f)
	{
		Com_Printf("%s INFO: no policy data for %s (%s)\n", __func__, level.mapname, filename);
		return;
	}
	int nlines = 0, minn = 0;
	while (fgets(line, sizeof(line), f) && line[0] == '#')
		;
	if (sscanf(line, "%7s %63s %d %d %d", tag, mapname, &pol_cellsize, &minn, &nlines) < 5 || strcmp(tag, "POLICY1") != 0 || nlines <= 0 ||
		pol_cellsize != 64)
	{
		Com_Printf("%s WARNING: bad header in %s\n", __func__, filename);
		fclose(f);
		return;
	}
	pol_recs = malloc(sizeof(pol_rec_t) * nlines);
	while (pol_n < nlines && fgets(line, sizeof(line), f))
	{
		pol_rec_t* r = &pol_recs[pol_n];
		int off = 0;
		if (line[0] != 'P' || sscanf(line + 1, "%d %d %d %d %d %d %d %d %d %f %f %f %f %n", &r->rx, &r->ry, &r->rz, &r->ph, &r->adv, &r->ev,
				&r->rec, &r->quad, &r->n, &r->hold3, &r->hold6, &r->dwell, &r->travel, &off) < 13)
			continue;
		const char* p = pol_list(line + 1 + off, r->mv, &r->nm);
		if (!p || !pol_list(p, r->st, &r->ns))
			continue;
		pol_n++;
	}
	fclose(f);
	qsort(pol_recs, pol_n, sizeof(pol_rec_t), pol_cmp);
	Com_Printf("%s INFO: %s: %d policy records\n", __func__, level.mapname, pol_n);
}

// Situation of a bot as the key chain of the file, finest first
static const pol_rec_t* pol_lookup(const vec3_t pos, float round_s, int own, int enemy, const pol_know_t* kn, float now_s)
{
	int cx = (int)floorf(pos[0] / pol_cellsize), cy = (int)floorf(pos[1] / pol_cellsize), cz = (int)floorf(pos[2] / pol_cellsize);
	int ph = round_s < 8.f ? 0 : round_s < 20.f ? 1 : 2;
	int adv = (own - enemy < -2 ? -2 : own - enemy > 2 ? 2 : own - enemy) + 2;
	int ev = 0, rec = 0, quad = 4;
	if (kn && kn->frame && now_s - kn->frame * FRAMETIME <= POL_MEMORY)
	{
		float age = now_s - kn->frame * FRAMETIME;
		int near = 0;
		if (kn->known)
		{
			float dx = kn->pos[0] - pos[0], dy = kn->pos[1] - pos[1];
			near = sqrtf(dx * dx + dy * dy) < POL_NEAR ? 2 : 1;
			float ang = atan2f(dy, dx) * (180.f / (float)M_PI);
			if (ang < 0) ang += 360.f;
			quad = ((int)((ang + 45.f) / 90.f)) & 3;
		}
		ev = 1 + (kn->kk - 1) * 3 + near;
		rec = age < 5.f ? 1 : 2;
	}
	pol_rec_t key;
	key.rx = cx >> POL_KEY_SHIFT;
	key.ry = cy >> POL_KEY_SHIFT;
	key.rz = cz;
	for (int lv = 0; lv < POL_LEVELS; lv++)
	{
		key.ph = lv <= 3 ? ph : -1;
		key.adv = lv <= 1 ? adv : -1;
		key.ev = lv <= 2 ? ev : -1;
		key.rec = lv <= 1 ? rec : -1;
		key.quad = lv == 0 ? quad : -1;
		const pol_rec_t* r = bsearch(&key, pol_recs, pol_n, sizeof(pol_rec_t), pol_cmp);
		if (r)
			return r;
	}
	return NULL;
}

// Nearest node in a 64 u cell (XY inside, Z within 1.5 cells of the centre), INVALID if none
static int pol_node_in_cell(int cx, int cy, int cz)
{
	float x0 = (cx + 0.5f) * pol_cellsize, y0 = (cy + 0.5f) * pol_cellsize, z0 = (cz + 0.5f) * pol_cellsize;
	float half = pol_cellsize * 0.5f + 8.f, best_d = 1e30f;
	int best = INVALID;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type == NODE_LADDER) continue;
		if (fabsf(nodes[i].origin[0] - x0) > half || fabsf(nodes[i].origin[1] - y0) > half) continue;
		if (fabsf(nodes[i].origin[2] - z0) > pol_cellsize * 1.5f) continue;
		float dx = nodes[i].origin[0] - x0, dy = nodes[i].origin[1] - y0, dz = nodes[i].origin[2] - z0;
		float d = dx * dx + dy * dy + dz * dz;
		if (d < best_d) { best_d = d; best = i; }
	}
	return best;
}

// Per frame: obituary-level knowledge (who died where, who knew)
static void pol_update(void)
{
	if (pol_update_frame == level.framenum)
		return;
	pol_update_frame = level.framenum;
	if (strcmp(pol_map, level.mapname))
	{
		pol_load();
		pol_prev_rf = 0;
	}
	int rf = BOTLIB_RoundFrames();
	if (rf < pol_prev_rf)
	{
		pol_round++;
		memset(pol_know, 0, sizeof(pol_know));
	}
	pol_prev_rf = rf;
	memset(pol_team_alive, 0, sizeof(pol_team_alive));
	int died[MAX_CLIENTS], ndied = 0;
	for (int i = 0; i < num_players; i++)
	{
		edict_t* e = players[i];
		if (!e || !e->inuse || !e->client)
			continue;
		int idx = e - g_edicts;
		qboolean alive = e->solid == SOLID_BBOX && e->deadflag == DEAD_NO && e->health > 0;
		int team = e->client->resp.team;
		if (alive && team >= 1 && team <= MAX_TEAMS)
			pol_team_alive[team]++;
		if (!alive && pol_alive[idx] && rf > 0 && ndied < MAX_CLIENTS)
			died[ndied++] = idx;
		if (alive)
			VectorCopy(e->s.origin, pol_lastpos[idx]);
		pol_alive[idx] = alive;
	}
	for (int d = 0; d < ndied; d++)
	{
		edict_t* v = &g_edicts[died[d]];
		int vteam = v->client->resp.team;
		for (int i = 0; i < num_players; i++)
		{
			edict_t* b = players[i];
			if (!b || !b->inuse || !b->is_bot || !pol_alive[b - g_edicts] || b == v)
				continue;
			pol_know_t* kn = &pol_know[b - g_edicts];
			kn->frame = level.framenum;
			kn->kk = vteam == b->client->resp.team ? 1 : 2;
			VectorCopy(pol_lastpos[died[d]], kn->pos);
			kn->known = VectorDistance(b->s.origin, kn->pos) < POL_HEAR;
			if (!kn->known)
			{
				vec3_t eye;
				VectorCopy(b->s.origin, eye);
				eye[2] += b->viewheight;
				trace_t tr = gi.trace(eye, NULL, NULL, kn->pos, b, MASK_SOLID);
				kn->known = tr.fraction >= 1.f;
			}
		}
	}
}

static qboolean pol_enabled(edict_t* self)
{
	if (!pol_on)
		pol_on = gi.cvar("bot_policy", "0", 0);
	if (!pol_on->value || !self->is_bot || !self->client || !bot_humandata->value || !teamplay->value || ctf->value)
		return false;
	if (!team_round_going || lights_camera_action > 0 || !IS_ALIVE(self) || self->waterlevel > 1 || self->bot.current_node == INVALID)
		return false;
	return true;
}

static float pol_round_s(void)
{
	return BOTLIB_RoundFrames() * FRAMETIME;
}

// One destination from a record: stop list first, the 6 s list when the key has no stops
// Distance from a node to the nearest living teammate or teammate goal (bots only for goals), ignoring self
static float pol_mate_gap(edict_t* self, int node)
{
	float gap = 1e30f;
	for (int i = 0; i < num_players; i++)
	{
		edict_t* m = players[i];
		if (!m || m == self || !m->inuse || !m->client || !IS_ALIVE(m) || m->client->resp.team != self->client->resp.team)
			continue;
		float d = VectorDistance(m->s.origin, nodes[node].origin);
		if (d < gap) gap = d;
		int g = m->is_bot ? (pol_st[m - g_edicts].mode == POL_TRAVEL && pol_st[m - g_edicts].active ? pol_st[m - g_edicts].dest : m->bot.goal_node) : INVALID;
		if (g != INVALID && g >= 0 && g < numnodes)
		{
			d = VectorDistance(nodes[g].origin, nodes[node].origin);
			if (d < gap) gap = d;
		}
	}
	return gap;
}

// One destination from a record: stop list first, the 6 s list when the key has no stops. Teammates are
// spread (>= POL_SPREAD from every mate and mate goal) except to trade at a known team death site.
static qboolean pol_sample(const pol_rec_t* r, edict_t* self, int* out_node)
{
	const pol_dest_t* list = r->ns ? r->st : r->mv;
	int n = r->ns ? r->ns : r->nm;
	const byte* reach = BOTLIB_NAV_ReachableFrom(self->bot.current_node);
	const pol_know_t* kn = &pol_know[self - g_edicts];
	if (!n || !reach)
		return false;
	int best = INVALID;
	float best_gap = -1.f;
	for (int attempt = 0; attempt < 8; attempt++)
	{
		float x = random(), acc = 0;
		int pick = rand() % n;			// leftover mass: any listed destination
		for (int i = 0; i < n; i++)
		{
			acc += list[i].w;
			if (x < acc) { pick = i; break; }
		}
		int node = pol_node_in_cell(list[pick].cx, list[pick].cy, list[pick].cz);
		if (node == INVALID || node == self->bot.current_node || !reach[node])
			continue;
		float gap = pol_mate_gap(self, node);
		if (kn->frame && kn->known && kn->kk == 1 && VectorDistance((float*)kn->pos, nodes[node].origin) < 600.f && gap > 150.f)
			gap = POL_SPREAD;		// a trade toward the site is fine
		if (gap >= POL_SPREAD)
		{
			*out_node = node;
			return true;
		}
		if (gap > best_gap) { best_gap = gap; best = node; }
	}
	if (best != INVALID && best_gap >= 200.f)
	{
		*out_node = best;
		return true;
	}
	return false;
}

qboolean BOTLIB_POLICY_Next(edict_t* self, int* out_node, float* hold_prob)
{
	if (!pol_enabled(self))
		return false;
	pol_update();
	if (!pol_n)
		return false;
	int team = self->client->resp.team, own = pol_team_alive[team], enemy = 0;
	for (int t = 1; t <= MAX_TEAMS; t++)
		if (t != team)
			enemy += pol_team_alive[t];
	float now_s = level.framenum * FRAMETIME;
	const pol_rec_t* r = pol_lookup(self->s.origin, pol_round_s(), own, enemy, &pol_know[self - g_edicts], now_s);
	if (!r)
		return false;
	if (hold_prob)
		*hold_prob = r->hold3;
	return out_node ? pol_sample(r, self, out_node) : true;
}

static qboolean pol_hold(edict_t* self, pol_state_t* st, float seconds, const char* why)
{
	st->mode = POL_HOLD;
	st->until = level.framenum + (int)(seconds * HZ);
	self->bot.goal_node = INVALID;
	self->bot.node_list_count = 0;
	if (bot_debug->value)
		gi.dprintf("%s policy: holds %.1fs (%s, round %.1fs)\n", self->client->pers.netname, seconds, why, pol_round_s());
	return true;
}

// Telemetry: "policy_hold" / "policy_travel" while the policy owns the bot this round, else NULL
const char* BOTLIB_POLICY_ModeName(edict_t* self)
{
	int n = self - g_edicts;
	if (n < 0 || n >= MAX_EDICTS)
		return NULL;
	const pol_state_t* st = &pol_st[n];
	if (!st->active || st->round != pol_round)
		return NULL;
	if (st->mode == POL_HOLD)
		return level.framenum < st->until ? "policy_hold" : NULL;
	return st->mode == POL_TRAVEL ? "policy_travel" : NULL;
}

qboolean BOTLIB_POLICY_Goal(edict_t* self)
{
	if (!pol_enabled(self) || BOTLIB_IsSniperRole(self))
		return false;
	pol_update();
	if (!pol_n)
		return false;
	int n = self - g_edicts;
	pol_state_t* st = &pol_st[n];
	if (st->round != pol_round)
	{
		memset(st, 0, sizeof(*st));
		st->round = pol_round;
	}
	if (pol_round_s() > POL_MAX_ROUND)
		return false;				// the hunting drive finishes long rounds
	bot_aim_state_t* a = &self->bot.aim;
	int team = self->client->resp.team, own = pol_team_alive[team], enemy = 0;
	for (int t = 1; t <= MAX_TEAMS; t++)
		if (t != team)
			enemy += pol_team_alive[t];
	if (enemy <= 1 && own <= 1 && pol_round_s() >= 8.f)
	{
		st->active = false;
		return false;				// 1v1: the hunting drive goes for the enemy
	}
	float now_s = level.framenum * FRAMETIME;
	const pol_rec_t* r = pol_lookup(self->s.origin, pol_round_s(), own, enemy, &pol_know[n], now_s);

	if (!st->active)
	{
		if (BOTLIB_RifleActive(self))
		{
			// The hotspot lifecycle keeps its opening run; a kill we know about while it holds or waits hands over,
			// unless humans in this situation mostly stand still
			const pol_know_t* kn = &pol_know[n];
			if ((a->hs_state != BOTLIB_HS_HOLD && a->hs_state != BOTLIB_HS_WAIT) || !kn->frame || kn->frame == st->rolled_kill)
				return false;
			st->rolled_kill = kn->frame;
			if (!r || random() < r->hold3)
				return false;
			a->hs_state = BOTLIB_HS_DONE;
			if (bot_debug->value)
				gi.dprintf("%s policy: takes over from the hotspot after a %s kill (round %.1fs, %d v %d)\n", self->client->pers.netname,
					kn->kk == 1 ? "team" : "enemy", pol_round_s(), own, enemy);
		}
		else if (BOTLIB_TAC_On() && a->role != BOTLIB_ROLE_NONE && a->hs_round == BOTLIB_TAC_Round() && a->hs_state != BOTLIB_HS_DONE)
			return false;
		st->active = true;
		st->mode = POL_NONE;
	}

	if (st->mode == POL_HOLD)
	{
		if (level.framenum < st->until)
		{
			self->bot.goal_node = INVALID;
			self->bot.node_list_count = 0;
			return true;
		}
		st->mode = POL_NONE;
	}
	else if (st->mode == POL_TRAVEL)
	{
		if (st->dest != INVALID && VectorDistance(self->s.origin, nodes[st->dest].origin) < POL_ARRIVE)
		{
			st->mode = POL_NONE;
			if (random() < POL_PAUSE)	// humans pause rarely: most arrivals flow straight into the next move
				return pol_hold(self, st, 0.5f + 0.7f * random(), "arrived");
		}
		if (st->dest != INVALID && BOTLIB_CanGotoNode(self, nodes[st->dest].nodenum, false) && !BOTLIB_PathWet(self))
			return true;
		st->mode = POL_NONE;
	}

	if (!r)
		return false;
	if (random() < r->hold3 * POL_HOLD_SCALE)
		return pol_hold(self, st, 0.5f + 0.7f * random(), "situation");
	int node;
	if (pol_sample(r, self, &node) && BOTLIB_CanGotoNode(self, nodes[node].nodenum, false) && !BOTLIB_PathWet(self))
	{
		st->mode = POL_TRAVEL;
		st->dest = node;
		if (bot_debug->value)
			gi.dprintf("%s policy: -> node %d (%.0fu, hold %.2f, n %d, ph %d adv %d ev %d, round %.1fs)\n", self->client->pers.netname, node,
				VectorDistance(self->s.origin, nodes[node].origin), r->hold3, r->n, r->ph, r->adv, r->ev, pol_round_s());
		return true;
	}
	self->bot.goal_node = INVALID;
	self->bot.node_list_count = 0;
	return false;
}
