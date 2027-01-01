// botlib_leth.c -- bot_leth (bits, default 0 = off, plays as v5.1): lethality per player (v5.2; v52leth).
// V5.1 needs 5.0 hits per kill against people's 4.2: every bot wears the vest (people 90% of lives), its spray hits land low
// (head 11% / legs 32% of M4 hits, people 15.5% / 25%, 4.7 M hits of 7,045 quality games), and the rifle's first sights are
// 31 / 22 / 22 deg off by distance band against people's 16 / 10 / 8.
//
//  1 = items: the round's item is drawn from the persona's player's shares of rounds (vest, helmet, laser, silencer, slippers,
//      bandolier); it is kept from round to round as people keep theirs (97.7% of lives), else drawn afresh
//  2 = aim height, spray guns and pistols: the aim point moves up by the player's own shift for the gun and distance band
//      (< 600, 600-1200, 1200+ u). The shifts are fitted on V51's shots: each shot's aim height (bot_tele_aim zrel) moved by the
//      shift, its outcome taken from the shots aimed there, so the head / chest / stomach / legs shares of hits match the player's
//      (people's level: +12.5 / +12 / +5.5 u for the M4). Half on a crouched target, as aim_hb. x bot_leth_zk.
//      bot_leth_zrel 1: only the player's shift less people's level (the "*" line), so the level stays V51's. The full shift cost
//      M4 hits per shot 0.147 -> 0.136 and kills per alive minute 2.46 -> 2.24 in 18 matches: hits moved from the legs (22 hp and a
//      bleed) to the vest (9 hp, no bleed) and over the head
//  4 = the rifle's first sights: with the rifle in hand and no enemy in view, the rest look takes the top lane of people's rifle
//      first sights at the bot's cell (<bot_leth_dir>/<map>.ssight, ssight.py: the .sight format from rifle sights only) among the
//      lanes the rifle covers (median distance 600 u+), follows it cell by cell, and keeps it while zoomed. In the sniper's hold
//      (the sniper lifecycle, not run in the v5.1 line) the watch sweep takes the same lane. The placement pick is not touched
//  8 = spray gun: the persona's M4 / MP5 / M3 pick (the persona file's shares) from the player's own shares (gun_* of the clone
//      persona file); the rifle role is decided as before
//  32 = aim height, rifle: per shot a vertical offset drawn from N(shift, sd) for the band, fitted as bit 2 with the sd free
//  128 = LETHDBG counters at round ends (no effect on play)
//
// <bot_leth_file>: "<persona id> <key> <numbers>" (build_leth.py, ids only); a "*" line gives people's own level for bots without
// a persona line:
//  aimz  shift sd  x  spray, rifle, pistol  x  band 0..2 (18 numbers)
//  item  vest helm laser sil slip band  (shares of rounds)
//  gun   m4 mp5 m3                      (shares among the spray guns)
#include "../g_local.h"
#include "botlib.h"

#define LB_ITEM		1
#define LB_AIMZ		2
#define LB_RIFLE	4
#define LB_GUN		8
#define LB_RIFLEZ	32
#define LB_DEBUG	128
#define LB_MAXP		256

static cvar_t *bot_leth, *bot_leth_file, *bot_leth_dir, *bot_leth_zk, *bot_leth_zrel;

int BOTLIB_LethBits(void)
{
	if (!bot_leth)
	{
		bot_leth = gi.cvar("bot_leth", "0", 0);
		bot_leth_file = gi.cvar("bot_leth_file", "", 0);
		bot_leth_dir = gi.cvar("bot_leth_dir", "", 0);
		bot_leth_zk = gi.cvar("bot_leth_zk", "1", 0);
		bot_leth_zrel = gi.cvar("bot_leth_zrel", "0", 0);
	}
	return (int)bot_leth->value;
}

typedef struct
{
	qboolean have_z, have_item, have_gun;
	float z[3][3][2];		// gun class (spray, rifle, pistol), band, (shift, sd)
	float item[6];			// vest helm laser sil slip band
	float gun[3];			// m4 mp5 m3
} leth_pers_t;
static leth_pers_t lp[LB_MAXP + 1], lp_pop;
static qboolean lp_read;
static char lp_path[MAX_OSPATH];

typedef struct
{
	int persona;			// whose state this is (a slot can be taken by another bot)
	int item;				// the item drawn last round (0 = none yet)
	int item_round;			// the round it was drawn for (the loadout is re-evaluated every second between rounds)
	float rz;				// the rifle's vertical offset for the current shot
	int rz_fire;			// last_fire_frame the offset was drawn after
	int rl_until;			// the rest look's decision end (hl_next) while the rifle look holds it
	float rl_yaw, rl_pitch;
	int rl_rank_dist;		// the held bearing's median distance
} leth_bot_t;
static leth_bot_t lb[MAX_CLIENTS + 1];
SEAT_STATE(lb, 0)
static int lc_item[6], lc_kept, lc_drawn, lc_z, lc_znovis, lc_rz, lc_rl_pick, lc_rl_keep, lc_rl_none, lc_rl_watch, lc_gun;

static void lp_load(void)
{
	lp_read = true;
	memset(lp, 0, sizeof(lp));
	memset(&lp_pop, 0, sizeof(lp_pop));
	Q_strlcpy(lp_path, bot_leth_file->string, sizeof(lp_path));
	if (!lp_path[0])
		return;
	FILE* f = fopen(lp_path, "r");
	if (!f)
	{
		gi.dprintf("BOTLETH: can't open %s\n", lp_path);
		return;
	}
	char line[1024], id[64], key[32];
	int rows = 0, bad = 0;
	while (fgets(line, sizeof(line), f))
	{
		int used = 0;
		if (line[0] == '#' || sscanf(line, "%63s %31s%n", id, key, &used) != 2)
			continue;
		leth_pers_t* p = NULL;
		if (!strcmp(id, "*"))
			p = &lp_pop;
		else
		{
			const int k = BOTLIB_PERSONA_Find(id);
			if (k > 0 && k <= LB_MAXP)
				p = &lp[k];
		}
		float v[32];
		int n = 0, u = 0;
		const char* s = line + used;
		while (n < 32 && sscanf(s, "%f%n", &v[n], &u) == 1)
		{
			n++;
			s += u;
		}
		if (!p)
		{
			bad++;
			continue;
		}
		if (!strcmp(key, "aimz") && n == 18)
		{
			memcpy(p->z, v, sizeof(p->z));
			p->have_z = true;
		}
		else if (!strcmp(key, "item") && n == 6)
		{
			memcpy(p->item, v, sizeof(p->item));
			p->have_item = true;
		}
		else if (!strcmp(key, "gun") && n == 3)
		{
			memcpy(p->gun, v, sizeof(p->gun));
			p->have_gun = true;
		}
		else
		{
			bad++;
			continue;
		}
		rows++;
	}
	fclose(f);
	gi.dprintf("BOTLETH: %s: %d rows, %d not used\n", lp_path, rows, bad);
}

static const leth_pers_t* lp_get(edict_t* self)
{
	if (!lp_read || strcmp(lp_path, bot_leth_file->string))
		lp_load();
	int k = self->bot.skill.persona;
	if (k > 0 && k <= LB_MAXP)
		return &lp[k];
	return NULL;
}

// bit 128: counters, cumulative, once a minute
static int lc_next;
static void leth_stat(void)
{
	if (!(BOTLIB_LethBits() & LB_DEBUG) || level.framenum < lc_next)
		return;
	if (lc_next > level.framenum + 120 * HZ || !lc_next)
	{
		lc_next = level.framenum + 60 * HZ;
		return;
	}
	lc_next = level.framenum + 60 * HZ;
	gi.dprintf("LETHDBG items drawn %d kept %d (vest %d helm %d laser %d sil %d slip %d band %d) guns %d aimz moved %d not in line %d rifle-z %d "
		"rifle look picks %d kept zoomed %d watch %d none %d\n", lc_drawn, lc_kept, lc_item[0], lc_item[1], lc_item[2], lc_item[3], lc_item[4],
		lc_item[5], lc_gun, lc_z, lc_znovis, lc_rz, lc_rl_pick, lc_rl_keep, lc_rl_watch, lc_rl_none);
}

static leth_bot_t* lb_get(edict_t* self)
{
	int i = self - g_edicts;
	leth_stat();
	if (i < 1 || i > MAX_CLIENTS)
		return NULL;
	if (lb[i].persona != self->bot.skill.persona)
	{
		memset(&lb[i], 0, sizeof(lb[i]));
		lb[i].persona = self->bot.skill.persona;
	}
	return &lb[i];
}

// ---------------------------------------------------------------------------- bit 1: the round's item
static const int lb_items[6] = { KEV_NUM, HELM_NUM, LASER_NUM, SIL_NUM, SLIP_NUM, BAND_NUM };

int BOTLIB_LETH_Item(edict_t* self, int item)
{
	if (!(BOTLIB_LethBits() & LB_ITEM) || !self->is_bot)
		return item;
	const leth_pers_t* p = lp_get(self);
	leth_bot_t* b = lb_get(self);
	if (!p || !p->have_item || !b)
		return item;
	if (b->item && b->item_round == game.roundNum && ITF_ALLOWED(b->item))
		return b->item;
	b->item_round = game.roundNum;
	if (b->item && random() < 0.977f && ITF_ALLOWED(b->item))
	{
		lc_kept++;
		return b->item;
	}
	float tot = 0.f;
	for (int i = 0; i < 6; i++)
		if (ITF_ALLOWED(lb_items[i]))
			tot += p->item[i];
	if (tot <= 0.f)
		return item;
	float r = random() * tot;
	int pick = item;
	for (int i = 0; i < 6; i++)
	{
		if (!ITF_ALLOWED(lb_items[i]))
			continue;
		r -= p->item[i];
		pick = lb_items[i];
		if (r < 0.f)
		{
			lc_item[i]++;
			break;
		}
	}
	lc_drawn++;
	b->item = pick;
	return pick;
}

// ---------------------------------------------------------------------------- bit 8: the spray gun
void BOTLIB_LETH_Guns(edict_t* self, float* w4, float* w5, float* w3)
{
	if (!(BOTLIB_LethBits() & LB_GUN) || !self->is_bot)
		return;
	const leth_pers_t* p = lp_get(self);
	if (!p || !p->have_gun || p->gun[0] + p->gun[1] + p->gun[2] <= 0.f)
		return;
	*w4 = p->gun[0];
	*w5 = p->gun[1];
	*w3 = p->gun[2];
	lc_gun++;
}

// ---------------------------------------------------------------------------- bits 2, 32: the aim height
static int lb_band(float d)
{
	return d < 600.f ? 0 : (d < 1200.f ? 1 : 2);
}

static float lb_gauss(void)
{
	float u1 = ((float)rand() + 1.f) / ((float)RAND_MAX + 2.f), u2 = (float)rand() / (float)RAND_MAX;
	return sqrtf(-2.f * logf(u1)) * cosf(2.f * (float)M_PI * u2);
}

// bot_aimlift k (0 = off, 1 = as measured; bot_aimlift_b: team 2's value, -1 = bot_aimlift): every bot's aim point is raised by
// k times this many units (< 400, 400-1200, 1200+ u), the same for all, on top of the player's own shift. Bots' hits land low:
// 11% head and 31% legs against people's 16% and 24% (v198hits). Spray guns, rifle, pistols. When the raised point is behind
// cover, half the raise is tried, then none.
static const float lift_tab[3][3] = { { 14.f, 12.f, 6.f }, { 8.f, 4.f, 2.f }, { 14.f, 18.f, 18.f } };

static float lb_lift(edict_t* self, int wc, float dist)
{
	static cvar_t *lift, *lift_b, *sn, *sn_b;
	if (!lift)
	{
		lift = gi.cvar("bot_aimlift", "0", 0);
		lift_b = gi.cvar("bot_aimlift_b", "-1", 0);
		sn = gi.cvar("bot_aimlift_sn", "-1", 0);	// the rifle's raise under 400 u instead of the table's, -1 = the table's
		sn_b = gi.cvar("bot_aimlift_sn_b", "-1", 0);	// team 2's, -1 = the same
	}
	const float k = lift_b->value >= 0.f && self->client->resp.team == TEAM2 ? lift_b->value : lift->value;
	const float s = sn_b->value >= 0.f && self->client->resp.team == TEAM2 ? sn_b->value : sn->value;
	if (k > 0.f && wc == 1 && dist < 400.f && s >= 0.f)
		return k * s;
	return k > 0.f ? k * lift_tab[wc][dist < 400.f ? 0 : (dist < 1200.f ? 1 : 2)] : 0.f;
}

// bot_aimlift_file ("" = off): "<persona id> <units>" lines, the player's own correction to the M4's raise, the same at every
// distance; a "*" line for everybody else. The raise alone blurs who hits the head and the legs more (v199aim). Only where
// bot_aimlift is on; ids only.
static float lb_lift_own(edict_t* self)
{
	static cvar_t* file;
	static float own[LB_MAXP + 1];
	static char path[MAX_OSPATH];
	if (!file)
		file = gi.cvar("bot_aimlift_file", "", 0);
	if (strcmp(path, file->string))
	{
		Q_strlcpy(path, file->string, sizeof(path));
		memset(own, 0, sizeof(own));
		FILE* f = path[0] ? fopen(path, "r") : NULL;
		if (path[0] && !f)
			gi.dprintf("BOTLIFT: can't open %s\n", path);
		char line[128], id[64];
		float v;
		int rows = 0;
		while (f && fgets(line, sizeof(line), f))
		{
			if (line[0] == '#' || sscanf(line, "%63s %f", id, &v) != 2)
				continue;
			const int k = strcmp(id, "*") ? BOTLIB_PERSONA_Find(id) : 0;
			if (k < 0 || k > LB_MAXP || (!k && id[0] != '*'))
				continue;
			if (!k)
				for (int i = 0; i <= LB_MAXP; i++)
					own[i] = v;
			else
				own[k] = v;
			rows++;
		}
		if (f)
		{
			fclose(f);
			gi.dprintf("BOTLIFT: %s: %d rows\n", path, rows);
		}
	}
	const int k = self->bot.skill.persona;
	return k > 0 && k <= LB_MAXP ? own[k] : own[0];
}

// Moves the aim point out[2] (on the enemy's visible chest) by the player's shift, when the moved point is still in the line.
void BOTLIB_LETH_TargetZ(edict_t* self, edict_t* enemy, const vec3_t eyes, vec3_t out)
{
	int bits = BOTLIB_LethBits();
	if (!(bits & (LB_AIMZ | LB_RIFLEZ)) || !self->is_bot || !enemy || !self->client->weapon)
		return;
	gitem_t* w = self->client->weapon;
	int wc = (w == FindItemByNum(M4_NUM) || w == FindItemByNum(MP5_NUM)) ? 0 : (w == FindItemByNum(SNIPER_NUM)) ? 1 :
		(w == FindItemByNum(MK23_NUM) || w == FindItemByNum(DUAL_NUM)) ? 2 : -1;
	if (wc < 0)
		return;
	vec3_t d;
	VectorSubtract(enemy->s.origin, self->s.origin, d);
	const float dist = sqrtf(d[0] * d[0] + d[1] * d[1]);
	float lift = lb_lift(self, wc, dist);
	const qboolean own = (bits & (wc == 1 ? LB_RIFLEZ : LB_AIMZ)) != 0;
	if (!own && lift == 0.f)
		return;
	const leth_pers_t* p = lp_get(self);
	if (!p || !p->have_z)
		p = lp_pop.have_z ? &lp_pop : NULL;
	leth_bot_t* b = lb_get(self);
	if ((!p || !b) && lift == 0.f)
		return;
	int bd = lb_band(dist);
	float dz = 0.f;
	if (!own || !p || !b)
		;
	else if (wc == 1)
	{
		// a new draw after every rifle shot (each bolt cycle aims afresh)
		if (b->rz_fire != self->bot.aim.last_fire_frame || !b->rz_fire)
		{
			b->rz = p->z[1][bd][0] + p->z[1][bd][1] * fmaxf(-2.f, fminf(2.f, lb_gauss()));
			b->rz_fire = self->bot.aim.last_fire_frame ? self->bot.aim.last_fire_frame : -1;
		}
		dz = b->rz;
		lc_rz++;
	}
	else if (bot_leth_zrel->value)
	{
		// the player's shift less people's level: V51's aim height for a player whose shares are people's average
		if (p != &lp_pop && lp_pop.have_z)
			dz = (p->z[wc][bd][0] - lp_pop.z[wc][bd][0]) * bot_leth_zk->value;
	}
	else
		dz = p->z[wc][bd][0] * bot_leth_zk->value;
	if (lift > 0.f && w == FindItemByNum(M4_NUM))
		dz += lb_lift_own(self);
	if (enemy->maxs[2] == CROUCHING_MAXS2)
		dz *= 0.5f, lift *= 0.5f;
	for (int i = lift > 0.f ? 0 : 2; i < 3; i++)
	{
		const float up = i < 2 ? lift / (i + 1) : 0.f;
		if (fabsf(dz + up) < 0.05f)
			return;
		vec3_t sample;
		VectorCopy(out, sample);
		sample[2] += dz + up;
		trace_t tr = gi.trace(eyes, NULL, NULL, sample, self, MASK_SHOT);
		if (tr.ent == enemy || tr.fraction == 1.f)
		{
			VectorCopy(sample, out);
			self->bot.aim.lift_z = up;
			lc_z++;
			return;
		}
	}
	lc_znovis++;
}

// ---------------------------------------------------------------------------- bit 4: the rifle's first sights
typedef struct
{
	int cx, cy, cz, phase, k;
	bot_sight_t s[BOT_SIGHT_K];
} ss_cell_t;
static ss_cell_t* ss_cells;
static int ss_n, ss_cs = 64;
static char ss_map[MAX_QPATH], ss_dir[MAX_OSPATH];

static int ss_cmp(const void* pa, const void* pb)
{
	const ss_cell_t *a = pa, *b = pb;
	if (a->cx != b->cx) return a->cx < b->cx ? -1 : 1;
	if (a->cy != b->cy) return a->cy < b->cy ? -1 : 1;
	if (a->cz != b->cz) return a->cz < b->cz ? -1 : 1;
	return a->phase - b->phase;
}

static void ss_load(void)
{
	char path[MAX_OSPATH * 2], line[512], tag[8], mapname[MAX_QPATH];
	free(ss_cells);
	ss_cells = NULL;
	ss_n = 0;
	Q_strlcpy(ss_map, level.mapname, sizeof(ss_map));
	Q_strlcpy(ss_dir, bot_leth_dir->string, sizeof(ss_dir));
	if (!ss_dir[0])
		return;
	Q_snprintf(path, sizeof(path), "%s/%s.ssight", ss_dir, level.mapname);
	FILE* f = fopen(path, "r");
	if (!f)
	{
		gi.dprintf("BOTLETH: no rifle sights for %s (%s)\n", level.mapname, path);
		return;
	}
	int nlines = 0;
	if (!fgets(line, sizeof(line), f) || sscanf(line, "%7s %63s %d %d", tag, mapname, &ss_cs, &nlines) < 4 || strcmp(tag, "SIGHT1") ||
		nlines <= 0 || ss_cs <= 0)
	{
		gi.dprintf("BOTLETH: bad header in %s\n", path);
		fclose(f);
		return;
	}
	ss_cells = malloc(sizeof(ss_cell_t) * nlines);
	while (ss_n < nlines && fgets(line, sizeof(line), f))
	{
		ss_cell_t* c = &ss_cells[ss_n];
		float neff;
		int off = 0;
		if (line[0] != 'C' || sscanf(line + 1, "%d %d %d %d %f %d %n", &c->cx, &c->cy, &c->cz, &c->phase, &neff, &c->k, &off) < 6)
			continue;
		if (c->k < 1 || c->k > BOT_SIGHT_K)
			continue;
		const char* p = line + 1 + off;
		int ok = 1;
		for (int i = 0; i < c->k && ok; i++)
		{
			int used = 0;
			ok = sscanf(p, "%f %f %f %f %n", &c->s[i].yaw, &c->s[i].elev, &c->s[i].dist, &c->s[i].w, &used) >= 4;
			p += used;
		}
		if (ok)
			ss_n++;
	}
	fclose(f);
	qsort(ss_cells, ss_n, sizeof(ss_cell_t), ss_cmp);
	gi.dprintf("BOTLETH: %s: %d rifle sight cells\n", level.mapname, ss_n);
}

static int ss_lookup(const vec3_t pos, ss_cell_t* out)
{
	if (strcmp(ss_map, level.mapname) || strcmp(ss_dir, bot_leth_dir->string))
		ss_load();
	if (!ss_n)
		return 0;
	float since = BOTLIB_TAC_SecondsSinceAction();
	ss_cell_t key;
	key.cx = (int)floorf(pos[0] / ss_cs);
	key.cy = (int)floorf(pos[1] / ss_cs);
	key.cz = (int)floorf(pos[2] / ss_cs);
	for (key.phase = since < 20.f ? 1 : (since < 60.f ? 2 : 3);; key.phase = 0)
	{
		const ss_cell_t* c = bsearch(&key, ss_cells, ss_n, sizeof(ss_cell_t), ss_cmp);
		if (c)
		{
			*out = *c;
			return c->k;
		}
		if (!key.phase)
			return 0;
	}
}

static qboolean lb_rifle(edict_t* self)
{
	return self->client && self->client->weapon == FindItemByNum(SNIPER_NUM) && !self->bot.see_enemies;
}

static float lb_adiff(float a, float b)
{
	float d = fmodf(a - b + 540.f, 360.f) - 180.f;
	return d;
}

// The bearing for the rifle at pos: the cell's top lane (most of people's rifle sights) among those of 600 u+, moving bots not
// backwards. On V51's rifle first sights (urban2, wfall, tokyo; tables from people's other games) the top lane is 15.5 / 10.1 deg
// off the enemy at 600-1200 / 1200+ u against the bots' own 20 / 20 (people 9 / 8); a draw by weight^4 was 26 / 14, worse than
// the bots' own at 600-1200. Returns the rank or -1.
static int ss_pick(edict_t* self, const vec3_t pos, qboolean moving, ss_cell_t* c)
{
	int n = ss_lookup(pos, c), best = -1;
	if (n <= 0)
		return -1;
	float heading = RAD2DEG(atan2f(self->velocity[1], self->velocity[0])), bw = 0.f;
	for (int i = 0; i < n; i++)
	{
		if (c->s[i].dist < 600.f || (moving && fabsf(lb_adiff(c->s[i].yaw, heading)) > 100.f))
			continue;
		if (c->s[i].w > bw)
		{
			bw = c->s[i].w;
			best = i;
		}
	}
	return best;
}

static qboolean lb_zoomed(edict_t* self)
{
	return self->client->resp.sniper_mode != SNIPER_1X && self->client->desired_fov != 90;
}

// HL decision hook: with the rifle in hand, a bearing of people's rifle first sights. Sets yaw, pitch and the dwell (s).
qboolean BOTLIB_LETH_RifleLook(edict_t* self, qboolean holding, float sp2, float* yaw, float* pitch, float* dwell)
{
	if (!(BOTLIB_LethBits() & LB_RIFLE) || !self->is_bot || !lb_rifle(self))
		return false;
	leth_bot_t* b = lb_get(self);
	bot_aim_state_t* a = &self->bot.aim;
	if (!b)
		return false;
	// zoomed with a pick held: keep it
	if (lb_zoomed(self) && b->rl_until && b->rl_until == a->hl_next)
	{
		*yaw = b->rl_yaw;
		*pitch = b->rl_pitch;
		*dwell = 1.f + random();
		lc_rl_keep++;
		b->rl_until = -1;	// latched by RifleFollow once the caller has set hl_next
		return true;
	}
	ss_cell_t c;
	vec3_t pos;
	VectorCopy(self->s.origin, pos);
	int nn = self->bot.next_node;
	qboolean moving = !holding && sp2 >= 100.f * 100.f;
	if (moving && nn != INVALID && nn >= 0 && nn < numnodes && VectorDistance(nodes[nn].origin, self->s.origin) < 400.f)
		VectorCopy(nodes[nn].origin, pos);
	int k = ss_pick(self, pos, moving, &c);
	if (k < 0)
	{
		lc_rl_none++;
		b->rl_until = 0;
		return false;
	}
	b->rl_yaw = *yaw = c.s[k].yaw;
	b->rl_pitch = *pitch = -fminf(fmaxf(c.s[k].elev, -20.f), 15.f);
	b->rl_rank_dist = (int)c.s[k].dist;
	*dwell = 1.5f + 2.f * random();
	b->rl_until = -1;
	lc_rl_pick++;
	return true;
}

// Every frame while the rifle look holds the decision: follow the held lane from the cell the bot is in now. The first call after
// the rifle look's decision (the same frame) latches the decision's end, so a later decision by another look ends the follow.
void BOTLIB_LETH_RifleFollow(edict_t* self, float* yaw, float* pitch)
{
	leth_bot_t* b = lb_get(self);
	if (!b || !(BOTLIB_LethBits() & LB_RIFLE))
		return;
	if (b->rl_until == -1)
		b->rl_until = self->bot.aim.hl_next;
	if (b->rl_until <= 0 || b->rl_until != self->bot.aim.hl_next || !lb_rifle(self))
		return;
	ss_cell_t c;
	int n = ss_lookup(self->s.origin, &c), best = -1;
	float bd = 30.f;
	for (int i = 0; i < n; i++)
	{
		float d = fabsf(lb_adiff(c.s[i].yaw, b->rl_yaw));
		if (c.s[i].dist >= 600.f && d < bd)
		{
			bd = d;
			best = i;
		}
	}
	if (best >= 0)
	{
		b->rl_yaw = c.s[best].yaw;
		b->rl_pitch = -fminf(fmaxf(c.s[best].elev, -20.f), 15.f);
	}
	*yaw = b->rl_yaw;
	*pitch = b->rl_pitch;
}

// The sniper hold's watch: the same bearing, re-picked every 2-4 s unless zoomed. Sets look_at (eye to a point along it).
static int rw_next[MAX_CLIENTS + 1];
SEAT_STATE(rw_next, 0)
qboolean BOTLIB_LETH_RifleWatch(edict_t* self, vec3_t look_at)
{
	if (!(BOTLIB_LethBits() & LB_RIFLE) || !self->is_bot || !lb_rifle(self))
		return false;
	leth_bot_t* b = lb_get(self);
	int i = self - g_edicts;
	if (!b)
		return false;
	if (level.framenum >= rw_next[i] && !(lb_zoomed(self) && rw_next[i] && b->rl_rank_dist > 0))
	{
		ss_cell_t c;
		int k = ss_pick(self, self->s.origin, false, &c);
		if (k < 0)
		{
			b->rl_rank_dist = 0;
			rw_next[i] = level.framenum + HZ;
			lc_rl_none++;
			return false;
		}
		b->rl_yaw = c.s[k].yaw;
		b->rl_pitch = -fminf(fmaxf(c.s[k].elev, -20.f), 15.f);
		b->rl_rank_dist = (int)c.s[k].dist;
		rw_next[i] = level.framenum + (int)((2.f + 2.f * random()) * HZ);
		lc_rl_watch++;
	}
	else if (level.framenum >= rw_next[i])
		lc_rl_keep++;
	if (b->rl_rank_dist <= 0)
		return false;
	vec3_t ang = { b->rl_pitch, b->rl_yaw, 0 }, fwd;
	AngleVectors(ang, fwd, NULL, NULL);
	VectorScale(fwd, (float)b->rl_rank_dist, look_at);
	return true;
}
