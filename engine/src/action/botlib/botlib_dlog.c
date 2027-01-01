// botlib_dlog.c -- bot_tele_why: what each bot chose and why, as 'why' rows in the telemetry file.
//
// The bot code leaves notes as it decides (BOTLIB_DLog*, behind the DLOG macro); BOTLIB_DLogFrame, right before the command is
// played, compares the bot's state with the last row of each topic and writes a row where it changed.
// Nothing here may change a match: no random numbers, no va(), no calls that cache, count or trace, no writes to the bot.

#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"
#include "botlib_model.h"

enum { DT_GOAL, DT_ENEMY, DT_HEAR, DT_SHOT, DT_MOVE, DT_JUMP, DT_GUN, DT_HEAL, DT_LINK, DT_NUM };
static const char *const dt_name[DT_NUM] = { "goal", "enemy", "hear", "shot", "move", "jump", "gun", "heal", "link" };

#define DL_OPTS 4
#define DL_ROUTE 12			// points of a route, first and last kept
#define DL_LIST 128
#define DL_STEADY 3			// frames a flickering state must stand before it counts
#define DL_CAP 30			// rows a bot may write in a second

typedef struct
{
	int n;
	float sum;
	const char *scale;		// "p" = weights become shares of their sum, "" = as they are
	float roll;				// the number the draw used, plus 1 (0 = none)
	struct { char name[12], parts[BOTLIB_DLOG_PARTS]; float w; vec3_t at; qboolean has, pick; } o[DL_OPTS];
} dl_opts_t;

typedef struct
{
	const char *src;
	char nums[96];
	int other;
	qboolean has_enemy_at;
	vec3_t enemy_at;
	dl_opts_t opts;
} dl_plan_t;

// A piece of the way that is not plain running, from the moment it is the bot's next to where it ended
typedef struct
{
	qboolean on, air, up, done, stood, passed;	// passed: the route went on past the link's end
	int from, to, at, type, t0, air_hp, tries, hp, shot;	// air_hp: health on the last frame of a flight
	vec3_t a, b, off, ground;	// the link's two ends, where he left the ground, where he last stood
	float v, vmin, top;
} dl_link_t;

typedef struct { const char *rule; int frame; char nums[64]; } dl_note_t;
#define DL_NOTES 12

typedef struct
{
	struct { char id[64]; int other, frame; } last[DT_NUM];

	bot_way_t way;
	dl_link_t link;
	int stuck_t0, stuck_n;
	const char *stuck_by, *stuck_did;
	vec3_t stuck_at;

	dl_note_t note[DL_NOTES];	// the numbers a rule weighed when it spoke
	const char *lift_by, *lift_of;
	int lift_frame;

	int cond_frame, cond_n;
	struct { const char *name; float v, lim; signed char ok; qboolean num; } cond[8];

	int pick_frame;
	const char *pick_by;
	int ray_frame, ray_slot;
	const char *ray, *ray_met;
	vec3_t ray_from, ray_end;

	dl_plan_t plan, src;
	dl_opts_t drawn[2];		// what the last 5 s goal and the last sniper's post were drawn from
	int drawn_frame[2];
	const char *end;
	int goal, goal_gone, nlist, way_frame;
	vec3_t goal_at;
	short list[DL_LIST];

	int hold_until, speed, dodge;
	const char *hold_by, *walk_by, *dodge_by;

	qboolean bi_go, bi_jump, c_go, c_jump, c_fire;
	const char *stop_by, *jump_by, *nojump_by, *fire_by, *nofire_by, *hop_why;
	int hop_n;
	int still;

	int enemy, seen_since, seen_last, lost_frame;
	vec3_t enemy_at;

	int shot_frame, shot_told, clear_since, blind;
	float settle_yaw, settle_pitch, settle_tol;

	const char *gun_wait;
	int gun_frame, weapon, wstate, gun_rounds;
	qboolean topup;

	int heal_frame;
	float heal_near;
	int heal_ok_frame;
	const char *heal_ok;
	qboolean heal_cover, hurt;

	int cap_sec, cap_n, lost;
} dl_t;

static dl_t dl[MAX_CLIENTS + 1];
SEAT_STATE(dl, 0)

static dl_t *dl_of(const edict_t *self)
{
	const int i = (int)(self - g_edicts);
	return i >= 1 && i <= MAX_CLIENTS ? &dl[i] : &dl[0];
}

static int dl_slot(const edict_t *e)
{
	const int i = e ? (int)(e - g_edicts) : 0;
	return i >= 1 && i <= game.maxclients ? i - 1 : -1;
}

static void dl_cat(char *buf, size_t size, const char *fmt, ...) q_printf(3, 4);
static void dl_cat(char *buf, size_t size, const char *fmt, ...)
{
	const size_t n = strlen(buf);
	va_list ap;
	if (n + 1 >= size)
		return;
	va_start(ap, fmt);
	Q_vsnprintf(buf + n, size - n, fmt, ap);
	va_end(ap);
}

static void dl_num(char *buf, size_t size, const char *name, float v)
{
	const char *sp = *buf ? " " : "";
	if (fabsf(v - rintf(v)) < 0.005f || fabsf(v) >= 100.f)
		dl_cat(buf, size, "%s%s=%d", sp, name, (int)rintf(v));
	else
		dl_cat(buf, size, "%s%s=%.*f", sp, name, fabsf(v) < 10.f ? 2 : 1, v);
}

// a word of the code as a word of the format: no spaces, commas or marks the row uses
static void dl_word(char *out, size_t size, const char *s)
{
	size_t n = 0;
	for (; s && *s && n + 1 < size; s++)
		if (Q_isalnum(*s) || *s == '-')
			out[n++] = Q_tolower(*s);
		else if (n && out[n - 1] != '-')
			out[n++] = '-';
	out[n] = 0;
}

static void dl_by(char *buf, size_t size, const char *name, const char *s)
{
	char w[32];
	if (!s)
		return;
	dl_word(w, sizeof(w), s);
	dl_cat(buf, size, "%s%s=%s", *buf ? " " : "", name, w);
}

static void dl_pt(char *buf, size_t size, const char *name, const vec3_t p)
{
	dl_cat(buf, size, "%s%s:%d:%d:%d", *buf ? ";" : "", name, (int)rintf(p[0]), (int)rintf(p[1]), (int)rintf(p[2]));
}

static void dl_opts(char *opts, size_t osize, char *pts, size_t psize, const dl_opts_t *o)
{
	const float div = o->scale && *o->scale == 'p' && o->sum > 0.f ? o->sum : 1.f;
	for (int i = 0; i < o->n; i++)
	{
		const float w = o->o[i].w / div;
		dl_cat(opts, osize, w >= 10.f ? "%s%s%s=%.0f%s" : "%s%s%s=%.2f%s", *opts ? ";" : "", o->o[i].pick ? "*" : "", o->o[i].name, w, o->o[i].parts);
		if (o->o[i].has)
			dl_pt(pts, psize, o->o[i].name, o->o[i].at);
	}
}

// best: more is better (else less); the chosen one stays in the list whatever its weight
static void dl_opt(dl_opts_t *o, const char *name, float w, const float *at, qboolean pick, qboolean more, const char *parts)
{
	int k = o->n;
	o->sum += w;
	while (k > 0 && (more ? o->o[k - 1].w < w : o->o[k - 1].w > w))
		k--;
	if (k >= DL_OPTS)
	{
		if (!pick)
			return;
		k = DL_OPTS - 1;
	}
	int last = o->n < DL_OPTS ? o->n : DL_OPTS - 1;
	if (o->n == DL_OPTS && o->o[last].pick)
	{
		if (k == last)
			return;
		o->o[last - 1] = o->o[last];
		last--;
	}
	for (int i = last; i > k; i--)
		o->o[i] = o->o[i - 1];
	Q_strlcpy(o->o[k].name, name, sizeof(o->o[k].name));
	Q_strlcpy(o->o[k].parts, parts ? parts : "", sizeof(o->o[k].parts));
	o->o[k].w = w;
	o->o[k].pick = pick;
	o->o[k].has = at != NULL;
	if (at)
		VectorCopy(at, o->o[k].at);
	if (o->n < DL_OPTS)
		o->n++;
}

static qboolean dl_live(void)
{
	return !teamplay->value || team_round_going || lights_camera_action > 0;
}

// One row. id = what must differ from the topic's last row for this one to be written (NULL: always)
static void dl_row(edict_t *self, dl_t *d, int topic, const char *id, int other, const char *code, const char *nums, const char *pts, const char *opts)
{
	char val[2048];
	const int sec = level.framenum / HZ;
	if (id)
	{
		if (d->last[topic].frame && d->last[topic].other == other && !strcmp(d->last[topic].id, id))
			return;
	}
	if (d->cap_sec != sec)
	{
		d->cap_sec = sec;
		d->cap_n = 0;
		if (d->lost)
		{
			char n[24] = "";
			dl_num(n, sizeof(n), "n", d->lost);
			Q_snprintf(val, sizeof(val), "lost|%s", n);
			TELE_Why(self, -1, "log", val, 0);
			d->lost = 0;
		}
	}
	const int tick = HZ / 10 > 0 ? HZ / 10 : 1;
	const int held = d->last[topic].frame ? (level.framenum - d->last[topic].frame) / tick : 0;
	d->last[topic].frame = level.framenum;
	d->last[topic].other = other;
	Q_strlcpy(d->last[topic].id, id ? id : "", sizeof(d->last[topic].id));
	if (d->cap_n++ >= DL_CAP)
	{
		d->lost++;
		return;
	}
	if (opts && *opts)
		Q_snprintf(val, sizeof(val), "%s|%s|%s|%s", code, nums ? nums : "", pts ? pts : "", opts);
	else if (pts && *pts)
		Q_snprintf(val, sizeof(val), "%s|%s|%s", code, nums ? nums : "", pts);
	else if (nums && *nums)
		Q_snprintf(val, sizeof(val), "%s|%s", code, nums);
	else
		Q_snprintf(val, sizeof(val), "%s", code);
	TELE_Why(self, other, dt_name[topic], val, held);
}

static void dl_id(char *id, size_t size, const char *code, const char *by)
{
	Q_snprintf(id, size, "%s %s", code, by ? by : "");
}

static float dl_s(int frames)
{
	return frames * FRAMETIME;
}

// ---- notes ----

void BOTLIB_DLogReset(void)
{
	memset(dl, 0, sizeof(dl));
	for (int i = 0; i <= MAX_CLIENTS; i++)
	{
		dl[i].goal = INVALID;
		dl[i].enemy = -1;
		dl[i].way.to = INVALID;
		dl[i].plan.other = dl[i].src.other = -1;
	}
}

static void dl_plan(dl_plan_t *p, const char *src)
{
	memset(p, 0, sizeof(*p));
	p->src = src;
	p->other = -1;
	p->opts.scale = "";
}

// The rule that will ask for a route, before its turn comes
void BOTLIB_DLogPlan(edict_t *self, const char *src)
{
	dl_plan(&dl_of(self)->plan, src);
}

// The rule that asks for the route now; NULL = the planned one
void BOTLIB_DLogGoal(edict_t *self, const char *src)
{
	dl_t *d = dl_of(self);
	if (src)
		dl_plan(&d->src, src);
	else
		d->src = d->plan;
}

// Why the goal the bot has is about to end
void BOTLIB_DLogGoalEnd(edict_t *self, const char *why)
{
	dl_of(self)->end = why;
}

// The numbers a rule weighed; the row that names the rule next takes them along
void BOTLIB_DLogRule(edict_t *self, const char *rule, const char *name, float v)
{
	dl_t *d = dl_of(self);
	int k = 0;
	for (int i = 0; i < DL_NOTES; i++)
	{
		if (d->note[i].rule && !strcmp(d->note[i].rule, rule))
		{
			k = i;
			break;
		}
		if (d->note[i].frame < d->note[k].frame)
			k = i;
	}
	dl_note_t *n = &d->note[k];
	if (!n->rule || strcmp(n->rule, rule) || n->frame != level.framenum)
		n->nums[0] = 0;
	n->rule = rule;
	n->frame = level.framenum;
	dl_num(n->nums, sizeof(n->nums), name, v);
}

void BOTLIB_DLogRuleWord(edict_t *self, const char *rule, const char *name, const char *word)
{
	dl_t *d = dl_of(self);
	BOTLIB_DLogRule(self, rule, "n", 0.f);
	for (int i = 0; i < DL_NOTES; i++)
		if (d->note[i].rule && !strcmp(d->note[i].rule, rule))
		{
			d->note[i].nums[0] = 0;
			dl_by(d->note[i].nums, sizeof(d->note[i].nums), name, word);
		}
}

static void dl_noted(const dl_t *d, char *nums, size_t size, const char *rule, float secs)
{
	for (int i = 0; rule && i < DL_NOTES; i++)
		if (d->note[i].rule && !strcmp(d->note[i].rule, rule) && level.framenum - d->note[i].frame <= (int)(secs * HZ) && d->note[i].nums[0])
			dl_cat(nums, size, "%s%s", *nums ? " " : "", d->note[i].nums);
}

// One condition of the trigger, in the order the code asks; name NULL begins a new question
void BOTLIB_DLogCond(edict_t *self, const char *name, qboolean ok, qboolean num, float v, float lim)
{
	dl_t *d = dl_of(self);
	if (!name)
	{
		d->cond_n = 0;
		d->cond_frame = level.framenum;
		return;
	}
	if (d->cond_n >= (int)q_countof(d->cond))
		return;
	d->cond[d->cond_n].name = name;
	d->cond[d->cond_n].ok = ok;
	d->cond[d->cond_n].num = num;
	d->cond[d->cond_n].v = v;
	d->cond[d->cond_n++].lim = lim;
}

static void dl_conds(const dl_t *d, char *opts, size_t size)
{
	static const char *const order[] = { "reaction", "recoil", "settle", "off-cone", "clear" };
	int k = 0, no = -1;
	for (int i = 0; i < d->cond_n; i++)
		if (!d->cond[i].ok)
			no = i;
	dl_cat(opts, size, "sight=1");
	for (int i = 0; i < (int)q_countof(order); i++)
		if (k < d->cond_n && !strcmp(d->cond[k].name, order[i]))
		{
			dl_cat(opts, size, ";%s%s=%d", k == no ? "*" : "", order[i], d->cond[k].ok);
			if (d->cond[k].num)
				dl_cat(opts, size, ":%.1f:%.1f", d->cond[k].v, d->cond[k].lim);
			k++;
		}
		else
			dl_cat(opts, size, ";%s=-", order[i]);
	for (; k < d->cond_n; k++)
	{
		dl_cat(opts, size, ";%s%s=%d", k == no ? "*" : "", d->cond[k].name, d->cond[k].ok);
		if (d->cond[k].num)
			dl_cat(opts, size, ":%.1f:%.1f", d->cond[k].v, d->cond[k].lim);
	}
}

// Why FindEnemy took the one it took
void BOTLIB_DLogPick(edict_t *self, const char *by)
{
	dl_t *d = dl_of(self);
	d->pick_by = by;
	d->pick_frame = level.framenum;
}

// The line that did not reach an enemy. Kept once, from the frame he was lost: later ones would tell where he went
void BOTLIB_DLogRay(edict_t *self, const edict_t *enemy, const char *ray, const vec3_t from, const trace_t *tr)
{
	dl_t *d = dl_of(self);
	const edict_t *e = tr->ent;
	if (dl_slot(enemy) != d->enemy || d->lost_frame || d->ray_frame > d->seen_last)
		return;
	d->ray_frame = level.framenum;
	d->ray_slot = dl_slot(enemy);
	d->ray = ray;
	d->ray_met = !e || e == g_edicts ? (tr->contents & CONTENTS_WINDOW ? "glass" : "world") : e->client && IS_ALIVE(e) ? (OnSameTeam(self, (edict_t *)e) ? "mate" : "body") :
		e->client || (e->svflags & SVF_DEADMONSTER) ? "dead" : e->classname && strstr(e->classname, "door") ? "door" :
		(tr->contents & CONTENTS_WINDOW) || (e->classname && !strcmp(e->classname, "func_explosive")) ? "glass" : "other";
	VectorCopy(from, d->ray_from);
	VectorCopy(tr->endpos, d->ray_end);
}

void BOTLIB_DLogWay(edict_t *self, const bot_way_t *w)
{
	dl_of(self)->way = *w;
}

void BOTLIB_DLogGoalNum(edict_t *self, qboolean plan, const char *name, float v)
{
	dl_plan_t *p = plan ? &dl_of(self)->plan : &dl_of(self)->src;
	dl_num(p->nums, sizeof(p->nums), name, v);
}

// a factor of an option's chance; 1 = it changed nothing and is left out
static void dl_part(char *parts, size_t size, const char *name, float v)
{
	if (fabsf(v - 1.f) >= 0.005f)
		dl_cat(parts, size, v >= 10.f ? ":%s~%.0f" : v >= 0.1f ? ":%s~%.2f" : ":%s~%.4f", name, v);
}

static void dl_chance(dl_opts_t *o, char kind, int num, float w, const float *at, qboolean pick, const char *parts)
{
	char name[12];
	Q_snprintf(name, sizeof(name), "%c%d", kind, num);
	o->scale = "p";
	dl_opt(o, name, w, at, pick, true, parts);
}

// A draw that stands for a while: 0 = the 5 s goal, 1 = the post. num < 0 begins a new one
void BOTLIB_DLogDrawn(const edict_t *self, int which, int num, float w, const float *at, qboolean pick, const char *parts)
{
	dl_t *d = dl_of(self);
	if (num < 0)
	{
		memset(&d->drawn[which], 0, sizeof(d->drawn[which]));
		d->drawn_frame[which] = level.framenum;
	}
	else
		dl_chance(&d->drawn[which], 'z', num, w, at, pick, parts);
}

// The planned route is the one drawn then
void BOTLIB_DLogUseDrawn(edict_t *self, int which)
{
	dl_t *d = dl_of(self);
	d->plan.opts = d->drawn[which];
	BOTLIB_DLogGoalNum(self, true, "drawn", (level.framenum - d->drawn_frame[which]) * FRAMETIME);
}

void BOTLIB_DLogDrawnRoll(const edict_t *self, int which, float u)
{
	dl_of(self)->drawn[which].roll = u + 1.f;
}

void BOTLIB_DLogPart(char *parts, size_t size, const char *name, float v)
{
	dl_part(parts, size, name, v);
}

// Which rule gave which of the zone weights: rule i's are the entries up to dl_zw_to[i]
static const char *const dl_zw_name[4] = { "mate", "zone", "post", "own" };
static int dl_zw_to[4];
void BOTLIB_DLogZoneRule(int rule, const bm_zone_w_t *zw)
{
	dl_zw_to[rule] = zw ? zw->n : 0;
}

// What the network was given about a zone it may go to: how often people went there from here, how many mates are there now
static void dl_facts(char *parts, size_t size, const bm_model_t *m, const bm_bot_t *b, const float *F, int zone, int head)
{
	const int k = head < 0 ? 6 : m->k_goal < BM_K_GOAL ? m->k_goal : BM_K_GOAL;
	const short *rank = head < 0 ? m->exit_rank + 6 * b->zone : m->goal_rank[head] + m->k_goal * b->zone;
	const int often = head < 0 ? BM_F_LP0 : head ? BM_F_CONTACTP0 : BM_F_GOALP0;
	for (int i = 0; i < k; i++)
		if (rank[i] == zone)
		{
			dl_cat(parts, size, ":often?%.2f", fmaxf(expf(F[often + i]) - 0.01f, 0.f));
			break;
		}
	const short *exits = m->exit_rank + 6 * b->zone;
	for (int i = 0; i < 6; i++)
		if (exits[i] == zone && F[BM_F_OCC0 + i] > 0.f)
			dl_cat(parts, size, ":mates?%d", (int)rintf(F[BM_F_OCC0 + i] * 3.f));
}

// The model's own choice of next zone or 1 s step with the chances it drew from; goal_zone >= 0: a 5 s goal, kept for later.
// own: the player's habit per step, or NULL; u: the number the draw used; F: what the network was given
void BOTLIB_DLogModel(edict_t *self, const bm_model_t *m, const bm_bot_t *b, const bm_row_t *r, const float *L, const bm_zone_w_t *zw, const bm_decision_t *d, int goal_zone,
	int contact, int step, const float *own, float u, const float *F)
{
	float w[BM_K_GOAL_MAX], raw[BM_K_GOAL_MAX], sum = 0.f;
	short z[BM_K_GOAL_MAX];
	char parts[BOTLIB_DLOG_PARTS];
	dl_opts_t *o = &dl_of(self)->plan.opts;
	if (step)
	{
		double xy[2 * BM_K_DISP];
		BM_DispTargets(m, b, r, xy);
		BM_StepWeights(L, d->mask, w);
		for (int i = 0; i < BM_K_DISP; i++)
			sum += w[i];
		for (int i = 0; i < BM_K_DISP; i++)
			if (w[i] > 0.f)
			{
				const vec3_t at = { (float)xy[2 * i], (float)xy[2 * i + 1], r->z };
				parts[0] = 0;
				dl_part(parts, sizeof(parts), "people", w[i] / sum);
				if (own)
					dl_part(parts, sizeof(parts), "own", own[i]);
				dl_chance(o, 'c', i, w[i] * (own ? own[i] : 1.f), at, i == d->disp, parts);
			}
		o->roll = u + 1.f;
		return;
	}
	const int head = goal_zone < 0 ? -1 : contact ? 1 : 0;
	if (head >= 0)
		BM_GoalWeights(m, b, L, head, NULL, z, raw);
	else
		BM_NextWeights(m, b, L, NULL, z, raw);
	const int n = head >= 0 ? BM_GoalWeights(m, b, L, head, zw, z, w) : BM_NextWeights(m, b, L, zw, z, w);
	const int pick = goal_zone >= 0 ? goal_zone : d->next_zone;
	if (goal_zone >= 0)
	{
		BOTLIB_DLogDrawn(self, 0, -1, 0.f, NULL, false, NULL);
		o = &dl_of(self)->drawn[0];
	}
	for (int i = 0; i < n; i++)
		sum += raw[i];
	for (int i = 0; i < n; i++)
		if (w[i] > 0.f)
		{
			const vec3_t at = { (float)m->zone_centre[3 * z[i]], (float)m->zone_centre[3 * z[i] + 1], (float)m->zone_centre[3 * z[i] + 2] };
			parts[0] = 0;
			dl_part(parts, sizeof(parts), "people", raw[i] / sum);
			for (int k = 0, e = 0; k < 4 && zw; k++)
			{
				float mul = 1.f;
				for (; e < dl_zw_to[k] && e < zw->n; e++)
					if (zw->zone[e] == z[i])
						mul *= zw->mul[e];
				dl_part(parts, sizeof(parts), dl_zw_name[k], mul);
			}
			dl_facts(parts, sizeof(parts), m, b, F, z[i], head);
			dl_chance(o, 'z', z[i], w[i], at, z[i] == pick, parts);
		}
	o->roll = u + 1.f;
}

void BOTLIB_DLogHunt(const edict_t *self, int slot, float age, const vec3_t at, float mates, float enemies)
{
	dl_plan_t *p = &dl_of(self)->plan;
	p->other = slot;
	p->has_enemy_at = true;
	VectorCopy(at, p->enemy_at);
	if (age >= 0.f)
		dl_num(p->nums, sizeof(p->nums), "age", age);
	dl_num(p->nums, sizeof(p->nums), "mates", mates);
	dl_num(p->nums, sizeof(p->nums), "enemies", enemies);
}

// Which layer of the intent now holds the bot, slows it or strafes it
void BOTLIB_DLogLayer(edict_t *self, const char *layer)
{
	dl_t *d = dl_of(self);
	const bot_intent_t *i = &self->bot.intent;
	const qboolean was = d->speed == INTENT_STOP || d->hold_until > level.framenum, is = i->speed == INTENT_STOP || i->hold_until > level.framenum;
	if (is && (!was || i->hold_until != d->hold_until || !d->hold_by))
		d->hold_by = layer;
	if (i->speed == INTENT_WALK && (d->speed != INTENT_WALK || !d->walk_by))
		d->walk_by = layer;
	if (i->dodge != d->dodge)
		d->dodge_by = layer;
	if (was && !is)
	{
		d->lift_by = layer;
		d->lift_of = d->hold_by;
		d->lift_frame = level.framenum;
	}
	d->hold_until = i->hold_until;
	d->speed = i->speed;
	d->dodge = i->dodge;
}

static void dl_step(dl_t *d, qboolean go, qboolean jump, qboolean was_go, qboolean was_jump, const char *by)
{
	if (go)
		d->stop_by = NULL;
	else if (was_go)
		d->stop_by = by;
	if (jump && !was_jump)
	{
		d->jump_by = by;
		d->nojump_by = NULL;
	}
	else if (!jump && was_jump)
		d->nojump_by = by;
}

// Which stage of the thinking stopped the bot or set or took a jump; NULL starts the frame
void BOTLIB_DLogStage(edict_t *self, const char *stage)
{
	dl_t *d = dl_of(self);
	const bot_input_t *bi = &self->bot.bi;
	const qboolean go = bi->speed > 0 && !VectorEmpty(bi->dir), jump = (bi->actionflags & (ACTION_JUMP | ACTION_BOXJUMP)) != 0;
	if (!stage)
		d->stop_by = d->jump_by = d->nojump_by = d->fire_by = d->nofire_by = NULL;
	else
		dl_step(d, go, jump, d->bi_go, d->bi_jump, stage);
	d->bi_go = go;
	d->bi_jump = jump;
}

// The same for the layers that change the finished command; NULL = the command as it was built
void BOTLIB_DLogCmd(edict_t *self, const usercmd_t *c, const char *layer)
{
	dl_t *d = dl_of(self);
	const qboolean go = c->forwardmove || c->sidemove, jump = c->upmove > 0, fire = (c->buttons & BUTTON_ATTACK) != 0;
	if (layer)
	{
		dl_step(d, go, jump, d->c_go, d->c_jump, layer);
		if (fire != d->c_fire)
		{
			d->fire_by = fire ? layer : NULL;
			d->nofire_by = fire ? NULL : layer;
		}
	}
	d->c_go = go;
	d->c_jump = jump;
	d->c_fire = fire;
}

void BOTLIB_DLogHear(edict_t *self, edict_t *who, const char *what, const vec3_t at)
{
	char nums[64] = "", pts[64] = "", code[24];
	const char *s = what[0] == 'a' && what[1] == ' ' ? what + 2 : what;
	if (!dl_live() || !IS_ALIVE(self))
		return;
	dl_word(code, sizeof(code), s);
	dl_num(nums, sizeof(nums), "d", VectorDistance(self->s.origin, (float *)at));
	dl_pt(pts, sizeof(pts), "e", at);
	dl_row(self, dl_of(self), DT_HEAR, NULL, dl_slot(who), code, nums, pts, NULL);
}

void BOTLIB_DLogShot(edict_t *self)
{
	dl_t *d = dl_of(self);
	d->shot_frame = level.framenum;
}

void BOTLIB_DLogSettle(edict_t *self, float yaw, float pitch, float tol)
{
	dl_t *d = dl_of(self);
	d->settle_yaw = yaw;
	d->settle_pitch = pitch;
	d->settle_tol = tol;
}

// A jump, climb or drop that was refused, begun or ended. to: the place it was meant for, or NULL
void BOTLIB_DLogJump(edict_t *self, const char *code, const char *by, const char *name, float v, const float *to)
{
	char id[64], nums[96] = "", pts[48] = "";
	if (!dl_live() || !IS_ALIVE(self))
		return;
	dl_id(id, sizeof(id), code, by);
	dl_by(nums, sizeof(nums), "by", by);
	if (name)
		dl_num(nums, sizeof(nums), name, v);
	dl_num(nums, sizeof(nums), "v", sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]));
	if (to)
		dl_pt(pts, sizeof(pts), "l", to);
	dl_row(self, dl_of(self), DT_JUMP, id, -1, code, nums, pts, NULL);
}

// A chain was asked for and why it did not start. The reasons flicker while a bot gets up to speed: one counts when it stands
void BOTLIB_DLogNoChain(edict_t *self, const char *why)
{
	dl_t *d = dl_of(self);
	d->hop_n = why && d->hop_why == why ? d->hop_n + 1 : 1;
	d->hop_why = why;
	if (why && d->hop_n == DL_STEADY)
		BOTLIB_DLogJump(self, "nochain", why, NULL, 0.f, NULL);
}

// Why the magazine is not filled now
qboolean BOTLIB_DLogReloadNo(edict_t *self, const char *why)
{
	dl_t *d = dl_of(self);
	if (bot_tele_why->value)
	{
		d->gun_wait = why;
		d->gun_frame = level.framenum;
	}
	return false;
}

void BOTLIB_DLogLoot(edict_t *self, const char *code, const char *why, float chance, float way, const float *at)
{
	char id[64], nums[96] = "", pts[48] = "";
	dl_id(id, sizeof(id), code, why);
	dl_by(nums, sizeof(nums), "by", why);
	if (chance >= 0.f)
	{
		dl_num(nums, sizeof(nums), "chance", chance);
		dl_num(nums, sizeof(nums), "way", way);
	}
	if (at)
		dl_pt(pts, sizeof(pts), "l", at);
	dl_row(self, dl_of(self), DT_GUN, id, -1, code, nums, pts, NULL);
}

// BOTLIB_Healing got as far as weighing the bandage: the nearest enemy, and later whether the cover rule put it off
void BOTLIB_DLogHeal(edict_t *self, float near)
{
	dl_t *d = dl_of(self);
	d->heal_frame = level.framenum;
	d->heal_near = near;
	d->heal_cover = false;
}

qboolean BOTLIB_DLogHealCover(edict_t *self, qboolean held)
{
	if (held)
		dl_of(self)->heal_cover = true;
	return held;
}

// ---- the frame ----

static const char *dl_weapon(const gitem_t *w)
{
	switch (w ? w->typeNum : 0)
	{
	case MK23_NUM: return "mk23";
	case DUAL_NUM: return "dual";
	case MP5_NUM: return "mp5";
	case M4_NUM: return "m4";
	case M3_NUM: return "m3";
	case HC_NUM: return "hc";
	case SNIPER_NUM: return "sniper";
	case KNIFE_NUM: return "knife";
	case GRENADE_NUM: return "grenade";
	}
	return "none";
}

static int dl_rounds(const gclient_t *cl, int *max)
{
	*max = 0;
	switch (cl->weapon ? cl->weapon->typeNum : 0)
	{
	case MK23_NUM: *max = cl->mk23_max; return cl->mk23_rds;
	case DUAL_NUM: *max = cl->dual_max; return cl->dual_rds;
	case MP5_NUM: *max = cl->mp5_max; return cl->mp5_rds;
	case M4_NUM: *max = cl->m4_max; return cl->m4_rds;
	case M3_NUM: *max = cl->shot_max; return cl->shot_rds;
	case HC_NUM: *max = 2; return cl->cannon_rds;
	case SNIPER_NUM: *max = cl->sniper_max; return cl->sniper_rds;
	}
	return -1;
}

static qboolean dl_node(int n)
{
	return n != INVALID && n >= 0 && n < numnodes;
}

// *r0 = the way taken, x1 x2 = side ways it beat, as whole ways: cost and the parts that add up to it. n1.. = a link on the way he could not take
static void dl_way(const bot_way_t *w, char *opts, size_t osize, char *pts, size_t psize)
{
	static const char *const part[WAY_PARTS] = { "len", "link", "fall", "hard", "ladder", "mate", "busy", "avoid", "other" };
	char name[8];
	for (int i = 0; i < w->n; i++)
	{
		Q_snprintf(name, sizeof(name), "%c%d", i ? 'x' : 'r', i);
		dl_cat(opts, osize, "%s%s%s=%.0f", *opts ? ";" : "", i ? "" : "*", name, w->cost[i]);
		for (int k = 0; k < WAY_PARTS; k++)
			if (fabsf(w->part[i][k]) >= 1.f)
				dl_cat(opts, osize, ":%s~%.0f", part[k], w->part[i][k]);
		if (i)
		{
			dl_pt(pts, psize, name, nodes[w->meet[i]].origin);
			name[0] = 'y';
			dl_pt(pts, psize, name, nodes[w->mid[i]].origin);
		}
	}
	for (int i = 0; i < w->n_no; i++)
	{
		char why[24];
		dl_word(why, sizeof(why), w->no_why[i]);
		Q_snprintf(name, sizeof(name), "n%d", i + 1);
		dl_cat(opts, osize, ";%s=-:%s:%d-%d", name, why, w->no_from[i], w->no_to[i]);
		dl_pt(pts, psize, name, nodes[w->no_to[i]].origin);
	}
}

static void dl_goal(edict_t *self, dl_t *d)
{
	const bot_t *b = &self->bot;
	const int goal = b->state == BOT_MOVE_STATE_MOVE && dl_node(b->goal_node) ? b->goal_node : INVALID;
	int list[MAX_NODELIST], n = 0;
	char nums[224] = "", pts[900] = "", opts[800] = "";

	if (goal == INVALID)
	{
		if (d->goal != INVALID && ++d->goal_gone >= DL_STEADY)
		{
			dl_by(nums, sizeof(nums), "end", d->end ? d->end : "gone");
			dl_pt(pts, sizeof(pts), "o", d->goal_at);
			dl_row(self, d, DT_GOAL, NULL, -1, "none", nums, pts, NULL);
			d->goal = INVALID;
			d->nlist = 0;
			d->end = NULL;
		}
		return;
	}
	d->goal_gone = 0;
	for (int i = b->node_list_current > 0 ? b->node_list_current : 0; i < b->node_list_count && i < MAX_NODELIST && dl_node(b->node_list[i]); i++)
		if (!n || list[n - 1] != b->node_list[i])
			list[n++] = b->node_list[i];

	const qboolean fresh = goal != d->goal;
	if (!fresh)
	{
		// the same goal: a row only when the way there leaves the one written
		int k = 0;
		qboolean other_way = false;
		for (int i = 0; i < n && i < 8 && d->nlist < DL_LIST && !other_way; i++)
		{
			int j = k;
			while (j < d->nlist && d->list[j] != list[i])
				j++;
			if (j == d->nlist)
				other_way = true;
			else
				k = j;
		}
		if (!other_way || level.framenum - d->way_frame < HZ)
			return;
	}
	const char *code = fresh ? (d->src.src ? d->src.src : d->last[DT_GOAL].frame ? "other" : "spawn") : "way";
	float len = n ? VectorDistance(self->s.origin, nodes[list[0]].origin) : 0.f;
	for (int i = 1; i < n; i++)
		len += VectorDistance(nodes[list[i - 1]].origin, nodes[list[i]].origin);
	dl_num(nums, sizeof(nums), "d", VectorDistance(self->s.origin, nodes[goal].origin));
	dl_num(nums, sizeof(nums), "len", len);
	if (!fresh)
		dl_by(nums, sizeof(nums), "by", d->end ? d->end : d->src.src);
	dl_pt(pts, sizeof(pts), "g", nodes[goal].origin);
	if (fresh)
	{
		if (d->src.nums[0])
			dl_cat(nums, sizeof(nums), " %s", d->src.nums);
		if (d->goal != INVALID)
		{
			const float left = VectorDistance(self->s.origin, d->goal_at);
			dl_by(nums, sizeof(nums), "end", left < 128.f ? "reached" : d->end ? d->end : "new");
			dl_num(nums, sizeof(nums), "left", left);
			dl_pt(pts, sizeof(pts), "o", d->goal_at);
		}
		if (d->src.has_enemy_at)
			dl_pt(pts, sizeof(pts), "e", d->src.enemy_at);
	}
	for (int i = 0, m = n < DL_ROUTE ? n : DL_ROUTE; i < m; i++)
		dl_pt(pts, sizeof(pts), "r", nodes[list[m > 1 ? i * (n - 1) / (m - 1) : 0]].origin);
	if (fresh)
	{
		if (d->src.opts.roll > 0.f)
			dl_num(nums, sizeof(nums), "roll", d->src.opts.roll - 1.f);
		else if (d->src.src)
			dl_by(nums, sizeof(nums), "roll", "rule");
		dl_opts(opts, sizeof(opts), pts, sizeof(pts), &d->src.opts);
	}
	if (d->way.to == goal && d->way.n)
		dl_way(&d->way, opts, sizeof(opts), pts, sizeof(pts));
	dl_row(self, d, DT_GOAL, NULL, fresh ? d->src.other : -1, code, nums, pts, opts);

	d->goal = goal;
	VectorCopy(nodes[goal].origin, d->goal_at);
	d->way_frame = level.framenum;
	d->end = NULL;
	d->nlist = n < DL_LIST ? n : DL_LIST;
	for (int i = 0; i < d->nlist; i++)
		d->list[i] = (short)list[i];
}

static void dl_enemy(edict_t *self, dl_t *d)
{
	const bot_t *b = &self->bot;
	const bot_aim_state_t *a = &b->aim;
	const edict_t *en = b->see_enemies ? self->enemy : NULL;
	const int now = level.framenum, slot = dl_slot(en);
	char nums[128] = "", pts[256] = "", opts[128] = "";

	if (slot >= 0)
	{
		const qboolean gone = d->lost_frame != 0;
		const float dist = VectorDistance(self->s.origin, (float *)en->s.origin);
		if (slot != d->enemy || gone)
		{
			const edict_t *old = d->enemy >= 0 && slot != d->enemy && !gone ? &g_edicts[d->enemy + 1] : NULL;
			const qboolean change = old && old->inuse && IS_ALIVE(old) && now - d->seen_last <= DL_STEADY;
			const qboolean picked = d->pick_by && d->pick_frame && now - d->pick_frame <= DL_STEADY && (d->pick_frame == now || d->pick_frame >= d->seen_last);
			dl_opts_t o = { 0 };
			o.scale = "";
			dl_num(nums, sizeof(nums), "d", dist);
			dl_num(nums, sizeof(nums), "hp", en->health);
			if (change)
			{
				dl_by(nums, sizeof(nums), "by", picked ? d->pick_by : "unclear");
				dl_num(nums, sizeof(nums), "old", d->enemy);
			}
			else if (picked)
				dl_by(nums, sizeof(nums), "by", d->pick_by);
			if (!change && slot == d->enemy && gone)
				dl_num(nums, sizeof(nums), "gone", dl_s(now - d->seen_last));
			if (a->react_done_frame > now)
				dl_num(nums, sizeof(nums), "react", dl_s(a->react_done_frame - now));
			dl_num(nums, sizeof(nums), "n", b->enemies_num);
			dl_pt(pts, sizeof(pts), "e", en->s.origin);
			if (b->enemies_num > 1)
				for (int i = 0; i < b->enemies_num; i++)
				{
					const edict_t *c = players[b->enemies[i]];
					char name[12];
					if (!c || !c->inuse || dl_slot(c) < 0)
						continue;
					Q_snprintf(name, sizeof(name), "%c%d", b->enemies_weight[i] >= 150 ? 's' : 'b', dl_slot(c));
					vec3_t fwd, to;
					char aim[24];
					AngleVectors(c->client->v_angle, fwd, NULL, NULL);
					VectorSubtract(self->s.origin, c->s.origin, to);
					VectorNormalize(to);
					Q_snprintf(aim, sizeof(aim), ":aim?%.0f", RAD2DEG(acosf(Q_clipf(DotProduct(fwd, to), -1.f, 1.f))));
					dl_opt(&o, name, VectorDistance(self->s.origin, (float *)c->s.origin), c->s.origin, c == en, false, aim);
				}
			dl_opts(opts, sizeof(opts), pts, sizeof(pts), &o);
			dl_row(self, d, DT_ENEMY, NULL, slot, change ? "switch" : "seen", nums, pts, opts);
			d->seen_since = now;
		}
		d->enemy = slot;
		d->seen_last = now;
		d->lost_frame = 0;
		VectorCopy(en->s.origin, d->enemy_at);
		return;
	}
	if (d->enemy < 0 || d->lost_frame || now - d->seen_last < DL_STEADY)
		return;
	const edict_t *old = &g_edicts[d->enemy + 1];
	const qboolean dead = !old->inuse || !IS_ALIVE(old);
	dl_num(nums, sizeof(nums), "ago", dl_s(now - d->seen_last));
	dl_num(nums, sizeof(nums), "seen", dl_s(d->seen_last - d->seen_since + 1));
	dl_num(nums, sizeof(nums), "d", VectorDistance(self->s.origin, d->enemy_at));
	dl_pt(pts, sizeof(pts), "e", d->enemy_at);
	dl_row(self, d, DT_ENEMY, NULL, d->enemy, dead ? "dead" : "lost", nums, pts, NULL);
	d->lost_frame = now;
	if (dead)
	{
		d->enemy = -1;
		d->lost_frame = 0;
	}
}

static void dl_shot(edict_t *self, dl_t *d, const usercmd_t *c, const char *fire_why)
{
	const bot_t *b = &self->bot;
	const bot_aim_state_t *a = &b->aim;
	const gclient_t *cl = self->client;
	const int now = level.framenum, ws = cl->weaponstate;
	const edict_t *en = b->see_enemies ? self->enemy : NULL;
	int max;
	const int rounds = dl_rounds(cl, &max);
	const qboolean rifle = cl->weapon && cl->weapon->typeNum == SNIPER_NUM;
	char nums[160] = "", id[64];
	const char *code = NULL, *by = NULL;

	if (lights_camera_action > 0)
		return;
	if (!en || dl_slot(en) < 0)
	{
		const edict_t *near = NULL;
		float nd = 1e9f;
		qboolean front = false;
		for (int i = 0; i < b->enemies_num; i++)
		{
			const edict_t *e = players[b->enemies[i]];
			const float dist = e && e->inuse && IS_ALIVE(e) ? VectorDistance(self->s.origin, (float *)e->s.origin) : 1e9f;
			if (dist < nd)
			{
				nd = dist;
				near = e;
				front = b->enemies_weight[i] >= 150;
			}
		}
		if (++d->blind < DL_STEADY)
			return;
		if (near)
		{
			by = front ? "not-chosen" : "not-in-front";
			dl_by(nums, sizeof(nums), "by", by);
			dl_num(nums, sizeof(nums), "d", nd);
			dl_id(id, sizeof(id), "unnoticed", by);
			dl_row(self, d, DT_SHOT, id, dl_slot(near), "unnoticed", nums, NULL, NULL);
		}
		else if (d->clear_since)
		{
			char pts[96] = "";
			if (d->ray_slot >= 0 && d->ray_frame && d->ray_slot == d->enemy && now - d->ray_frame <= DL_STEADY + 1)
			{
				dl_by(nums, sizeof(nums), "ray", d->ray);
				dl_by(nums, sizeof(nums), "met", d->ray_met);
				dl_pt(pts, sizeof(pts), "f", d->ray_from);
				dl_pt(pts, sizeof(pts), "m", d->ray_end);
				dl_pt(pts, sizeof(pts), "e", d->enemy_at);
			}
			dl_row(self, d, DT_SHOT, "none", -1, "none", nums, pts, *pts ? "*sight=0" : NULL);
		}
		d->clear_since = 0;
		return;
	}
	if (!d->clear_since)
		d->clear_since = now;
	d->blind = 0;

	const char *why = a->tele_why_frame == now && a->tele_why ? a->tele_why : fire_why;
	// the gun itself goes off after this frame's row is written: the shot is told on the next
	if (d->shot_frame != d->shot_told || (d->shot_frame && !rifle && now - d->shot_frame <= DL_STEADY))
	{
		code = "fires";
		d->shot_told = d->shot_frame;
	}
	else if (cl->bandaging || cl->bandage_stopped)
		code = "bandaging";
	else if (ws == WEAPON_RELOADING)
		code = "reload";
	else if (ws == WEAPON_ACTIVATING || ws == WEAPON_DROPPING)
		code = "switching";
	else if (rounds == 0)
		code = "empty";
	else if (rifle && (ws == WEAPON_FIRING || ws == WEAPON_BUSY))
		code = ws == WEAPON_BUSY && now - d->shot_frame > 2 * HZ ? "zoom" : "bolt";
	else if (rifle && (!why || !strcmp(why, "uncalled")) && cl->resp.sniper_mode != SNIPER_2X)
	{
		code = "zoom";
		by = cl->resp.sniper_mode == SNIPER_1X ? "scoping-in" : "deep-zoom";
	}
	else if (d->nofire_by)
	{
		code = "held";
		by = d->nofire_by;
	}
	else if (c && (c->buttons & BUTTON_ATTACK))
	{
		code = "trigger";
		by = d->fire_by;
	}
	else
		code = !why || !strcmp(why, "uncalled") ? "unasked" : !strcmp(why, "ok") ? "trigger" : why;

	dl_by(nums, sizeof(nums), "by", by);
	dl_num(nums, sizeof(nums), "wait", dl_s(now - d->clear_since));
	dl_num(nums, sizeof(nums), "d", b->enemy_dist);
	if (!strcmp(code, "reaction") || !strcmp(code, "acq-recognise"))
		dl_num(nums, sizeof(nums), "left", dl_s(a->react_done_frame > now ? a->react_done_frame - now : 0));
	else if (!strcmp(code, "unsettled"))
	{
		dl_num(nums, sizeof(nums), "yaw", d->settle_yaw);
		dl_num(nums, sizeof(nums), "pitch", d->settle_pitch);
		dl_num(nums, sizeof(nums), "tol", d->settle_tol);
	}
	else if (!strcmp(code, "off-cone"))
	{
		dl_num(nums, sizeof(nums), "off", a->dbg_off);
		dl_num(nums, sizeof(nums), "tol", a->dbg_hw);
	}
	else if (!strcmp(code, "first-sight"))
		dl_num(nums, sizeof(nums), "left", BOTLIB_FirstLeft(self));
	else if (!strcmp(code, "reload"))
		dl_num(nums, sizeof(nums), "rounds", rounds);
	else if (!strcmp(code, "zoom"))
		dl_num(nums, sizeof(nums), "fov", cl->desired_fov);
	char opts[256] = "";
	if (d->cond_frame == now)
		dl_conds(d, opts, sizeof(opts));
	else
		Q_strlcpy(opts, "sight=1;*asked=0", sizeof(opts));
	dl_id(id, sizeof(id), code, by);
	dl_row(self, d, DT_SHOT, id, dl_slot(en), code, nums, NULL, opts);
}

static void dl_move(edict_t *self, dl_t *d, const usercmd_t *c)
{
	const bot_t *b = &self->bot;
	const bot_intent_t *in = &b->intent;
	const int now = level.framenum;
	const char *own = TELE_OwnLast(self, TOWN_MOWN), *code, *by = NULL;
	char nums[288] = "", pts[48] = "", id[64];
	vec3_t to;
	float bound = 0.f;
	int phase = 0;
	qboolean air = false, has_to = false, is_drop = false;
	const char *climb = BOTLIB_UplinkReplayActive(self) ? "human-way" : BOTLIB_JumpUpActive(self) ? "jump-up" : NULL;

	d->still = c && !c->forwardmove && !c->sidemove && self->groundentity ? d->still + 1 : 0;
	if (BOTLIB_GapState(self, to, &phase) >= 0)
	{
		code = phase == 1 ? "gap-wait" : "gap-jump";
		has_to = true;
	}
	else if (b->stuck_wander_time > 0 || (d->stop_by && !strcmp(d->stop_by, "unstick")))
	{
		code = "unstick";
		dl_num(nums, sizeof(nums), "try", b->stuck_node);
		dl_num(nums, sizeof(nums), "left", dl_s(b->stuck_wander_time));
	}
	else if (climb)
	{
		code = "climb";
		by = climb;
		if ((has_to = dl_node(b->next_node)))
			VectorCopy(nodes[b->next_node].origin, to);
	}
	else if (BOTLIB_PDropState(self, to, &bound, &air) >= 0)
	{
		code = "drop";
		is_drop = has_to = true;
	}
	else if (OnLadder(self) || !strcmp(own, "ladder"))
		code = "ladder";
	else if (self->waterlevel > 1)
		code = "water";
	else if (!strcmp(own, "fightmove") || !strcmp(own, "press") || !strcmp(own, "cover") || !strcmp(own, "loot") || !strcmp(own, "fightsense"))
	{
		code = own;
		by = NULL;
	}
	else if (!strcmp(own, "dodge"))
	{
		static const char *const leg[] = { "none", "left", "right", "back", "forward" };
		code = "strafe";
		by = d->dodge_by;
		if (in->dodge > 0 && in->dodge < 5)
			dl_by(nums, sizeof(nums), "leg", leg[in->dodge]);
	}
	else if (!strcmp(own, "hold") || !strcmp(own, "hold_vis") || !strcmp(own, "stop"))
	{
		code = "hold";
		by = d->hold_by;
		if (in->hold_until > now)
			dl_num(nums, sizeof(nums), "left", dl_s(in->hold_until - now));
	}
	else if (b->state != BOT_MOVE_STATE_MOVE && d->still >= DL_STEADY)
		code = "noroute";
	else if (d->still >= DL_STEADY)
	{
		code = "still";
		by = d->stop_by ? d->stop_by : "no-step";
	}
	else if (!self->groundentity || d->still)
		return;		// in the air or just stopped: what stood before goes on
	else if (!strcmp(own, "route_walk"))
	{
		code = "walk";
		by = d->walk_by && in->speed == INTENT_WALK ? d->walk_by : "shooting";
	}
	else
		code = "route";

	if (is_drop)
	{
		dl_num(nums, sizeof(nums), "fall", self->s.origin[2] - to[2]);
		dl_num(nums, sizeof(nums), "cost", bound);
	}
	dl_id(id, sizeof(id), code, by);
	if (d->last[DT_MOVE].frame && !strcmp(d->last[DT_MOVE].id, id))
		return;
	if (by)
	{
		char rest[160];
		Q_strlcpy(rest, nums, sizeof(rest));
		nums[0] = 0;
		dl_by(nums, sizeof(nums), "by", by);
		if (*rest)
			dl_cat(nums, sizeof(nums), " %s", rest);
	}
	dl_noted(d, nums, sizeof(nums), by ? by : code, 2.f);
	if (d->lift_by && d->lift_frame == now)
	{
		dl_by(nums, sizeof(nums), "lifts", d->lift_of ? d->lift_of : "stop");
		dl_by(nums, sizeof(nums), "lifted-by", d->lift_by);
	}
	if (has_to)
		dl_pt(pts, sizeof(pts), "l", to);
	dl_row(self, d, DT_MOVE, id, -1, code, nums, pts, NULL);
}

static void dl_jump(edict_t *self, dl_t *d, const usercmd_t *c)
{
	const bot_t *b = &self->bot;
	const float *to = dl_node(b->next_node) ? nodes[b->next_node].origin : NULL;
	if (!c || !self->groundentity || self->waterlevel > 1 || BOTLIB_StrafeJumpActive(self))
		return;
	if (c->upmove > 0)
	{
		d->last[DT_JUMP].id[0] = 0;	// each take-off is its own row
		BOTLIB_DLogJump(self, "jump", d->jump_by ? d->jump_by : "path", NULL, 0.f, to);
	}
	else if (d->nojump_by)
		BOTLIB_DLogJump(self, "nojump", d->nojump_by, NULL, 0.f, to);
}

static void dl_gun(edict_t *self, dl_t *d)
{
	const gclient_t *cl = self->client;
	int max;
	const int rounds = dl_rounds(cl, &max), ws = cl->weaponstate, weapon = cl->weapon ? cl->weapon->typeNum : 0;
	char nums[128] = "", id[64];

	if (weapon != d->weapon)
	{
		if (d->weapon)
		{
			const qboolean side = d->weapon == MK23_NUM || d->weapon == DUAL_NUM || d->weapon == KNIFE_NUM || d->weapon == GRENADE_NUM;
			dl_by(nums, sizeof(nums), "by", self->bot.aim.oa_state ? BOTLIB_DryName(self) : side ? "back-to-main" : d->gun_rounds > 0 ? "running-low" : "empty");
			dl_by(nums, sizeof(nums), "from", dl_weapon(FindItemByNum(d->weapon)));
			dl_num(nums, sizeof(nums), "left", d->gun_rounds > 0 ? d->gun_rounds : 0);
			if (rounds >= 0)
				dl_num(nums, sizeof(nums), "rounds", rounds);
			if (self->bot.see_enemies)
				dl_num(nums, sizeof(nums), "d", self->bot.enemy_dist);
			dl_row(self, d, DT_GUN, NULL, -1, dl_weapon(cl->weapon), nums, NULL, NULL);
		}
		d->weapon = weapon;
	}
	else if (ws == WEAPON_RELOADING && d->wstate != WEAPON_RELOADING)
	{
		const float unseen = dl_s(level.framenum - self->bot.aim.last_seen_frame);
		dl_by(nums, sizeof(nums), "by", rounds <= 0 || d->wstate == WEAPON_END_MAG ? "empty" : "top-up");
		dl_num(nums, sizeof(nums), "rounds", rounds);
		dl_num(nums, sizeof(nums), "max", max);
		if (unseen < 60.f)
			dl_num(nums, sizeof(nums), "unseen", unseen);
		dl_noted(d, nums, sizeof(nums), "reload", 0.3f);
		dl_row(self, d, DT_GUN, NULL, -1, "reload", nums, NULL, NULL);
	}
	else if (ws != WEAPON_RELOADING && d->wstate == WEAPON_RELOADING)
	{
		dl_num(nums, sizeof(nums), "rounds", rounds);
		dl_row(self, d, DT_GUN, NULL, -1, "loaded", nums, NULL, NULL);
	}
	else if (ws != WEAPON_RELOADING && rounds >= 0 && rounds * 2 <= max && d->gun_wait && d->gun_frame == level.framenum)
	{
		dl_id(id, sizeof(id), "noreload", d->gun_wait);
		dl_by(nums, sizeof(nums), "by", d->gun_wait);
		dl_num(nums, sizeof(nums), "rounds", rounds);
		dl_num(nums, sizeof(nums), "max", max);
		dl_noted(d, nums, sizeof(nums), "reload", 0.f);
		dl_row(self, d, DT_GUN, id, -1, "noreload", nums, NULL, NULL);
	}
	d->wstate = ws;
	d->gun_rounds = rounds;
}

static void dl_heal(edict_t *self, dl_t *d)
{
	const gclient_t *cl = self->client;
	const bot_t *b = &self->bot;
	const int now = level.framenum;
	const qboolean hurt = cl->bleeding || cl->leg_damage, asked = d->heal_frame == now;
	const char *code, *by = NULL;
	char nums[128] = "", id[64];

	if (!hurt && !cl->bandaging)
	{
		if (d->hurt)
			dl_row(self, d, DT_HEAL, NULL, -1, "done", NULL, NULL, NULL);
		d->hurt = false;
		return;
	}
	d->hurt = true;
	if (cl->bandaging)
	{
		code = "bandage";
		if (d->heal_ok_frame && now - d->heal_ok_frame <= 2)
			by = d->heal_ok;
	}
	else
	{
		code = "wait";
		if (b->see_enemies)
			by = "enemy-in-view";
		else if (!asked)
		{
			// he weighs it only on frames he loses health or has a leg wound: between them the last answer stands
			if (d->heal_frame && now - d->heal_frame < 2 * HZ)
				return;
			by = "not-asked";
		}
		else if (d->heal_cover)
			by = "cover-first";
		else if (b->bot_bandage_delay_time >= now)
			by = "delay";
		else
			by = "enemy-near";
	}
	dl_id(id, sizeof(id), code, by);
	dl_by(nums, sizeof(nums), "by", by);
	if (cl->bleeding)
		dl_num(nums, sizeof(nums), "bleed", cl->bleeding);
	if (cl->leg_damage)
		dl_num(nums, sizeof(nums), "legs", 1);
	if (by && !strcmp(by, "delay"))
		dl_num(nums, sizeof(nums), "left", dl_s(b->bot_bandage_delay_time - now));
	if (asked && d->heal_near < 99999.f)
	{
		dl_num(nums, sizeof(nums), "near", d->heal_near);
		dl_num(nums, sizeof(nums), "far", 1024.f);
	}
	dl_row(self, d, DT_HEAL, id, -1, code, nums, NULL, NULL);
}

// Once per bot and frame, after the last layer. c = NULL: a gap jump owns the frame and plays its own commands
// What let him bandage; passes the condition's answer through
qboolean BOTLIB_DLogHealOk(edict_t *self, const char *by, qboolean ok)
{
	if (ok && bot_tele_why->value)
	{
		dl_t *d = dl_of(self);
		d->heal_ok = by;
		d->heal_ok_frame = level.framenum;
	}
	return ok;
}

static int dl_link_type(int from, int to)
{
	for (int i = 0; dl_node(from) && dl_node(to) && i < nodes[from].num_links; i++)
		if (nodes[from].links[i].targetNode == to)
			return nodes[from].links[i].targetNodeType;
	return -1;
}

static qboolean dl_rung(int from, int to)
{
	const int t = dl_link_type(from, to);
	return t == NODE_LADDER || t == NODE_LADDER_UP || t == NODE_LADDER_DOWN;
}

// kind = the map's own type of the link, sort = what the code makes of it, nodes = its two ends; places f and t
static void dl_link_name(int from, int to, char *nums, size_t nsize, char *pts, size_t psize)
{
	const int type = dl_link_type(from, to);
	if (!dl_node(from) || !dl_node(to))
		return;
	if (type >= 0)
		dl_by(nums, nsize, "kind", BOTLIB_LinkName(type));
	dl_by(nums, nsize, "sort", BOTLIB_GapIs(from, to) ? "gap" : BOTLIB_PDropLink(from, to) >= 0 ? "pdrop" : BOTLIB_ClimbIs(from, to) ? "climb" :
		type == NODE_JUMP && BOTLIB_UplinkIs(from, to) ? "uplink" : NULL);
	dl_cat(nums, nsize, "%snodes=%d-%d", *nums ? " " : "", from, to);
	dl_pt(pts, psize, "f", nodes[from].origin);
	dl_pt(pts, psize, "t", nodes[to].origin);
}

// The bot takes the link it is on out of its way for a while
void BOTLIB_DLogBlocked(edict_t *self, const char *why, int secs)
{
	dl_t *d = dl_of(self);
	const bot_t *b = &self->bot;
	char nums[160] = "", pts[96] = "";
	if (!dl_live() || !IS_ALIVE(self))
		return;
	dl_by(nums, sizeof(nums), "by", why);
	dl_num(nums, sizeof(nums), "secs", secs);
	dl_num(nums, sizeof(nums), "v", hypotf(self->velocity[0], self->velocity[1]));
	if (dl_node(b->next_node))
		dl_pt(pts, sizeof(pts), "l", nodes[b->next_node].origin);
	dl_link_name(b->current_node, b->next_node, nums, sizeof(nums), pts, sizeof(pts));
	dl_row(self, d, DT_JUMP, NULL, -1, "blocked", nums, pts, NULL);
}

// A jump with its own executor (botlib_gapj.c) has ended; what = its own word
void BOTLIB_DLogGapEnd(edict_t *self, const char *what, int from, int to, const vec3_t take, const vec3_t land, float v, float want, int tries, int secs10, int hp, qboolean shot)
{
	dl_t *d = dl_of(self);
	char nums[224] = "", pts[160] = "";
	vec3_t miss;
	if (!dl_live() || !IS_ALIVE(self))
		return;
	VectorSubtract(self->s.origin, land, miss);
	dl_by(nums, sizeof(nums), "out", !strcmp(what, "landed") ? "made" : shot ? "hit" : !strcmp(what, "hung") ? "edge" : !strcmp(what, "past") ? "past" : !strcmp(what, "missed") ? "short" :
		self->bot.see_enemies ? "fight" : "givenup");
	dl_by(nums, sizeof(nums), "word", what);
	dl_num(nums, sizeof(nums), "try", tries);
	dl_num(nums, sizeof(nums), "v", v);
	if (want > 0.f)
		dl_num(nums, sizeof(nums), "want", want);
	dl_num(nums, sizeof(nums), "miss", hypotf(miss[0], miss[1]));
	dl_num(nums, sizeof(nums), "low", -miss[2]);
	dl_num(nums, sizeof(nums), "hp", -hp);
	dl_num(nums, sizeof(nums), "secs", secs10 * 0.1f);
	dl_link_name(from, to, nums, sizeof(nums), pts, sizeof(pts));
	dl_pt(pts, sizeof(pts), "p", take);
	dl_pt(pts, sizeof(pts), "w", land);
	dl_pt(pts, sizeof(pts), "s", self->s.origin);
	dl_row(self, d, DT_LINK, NULL, -1, "end", nums, pts, NULL);
}

// He stands at a jump of his way and does not take it now
void BOTLIB_DLogSkip(edict_t *self, const char *by, int from, int to, float secs)
{
	char nums[160] = "", pts[96] = "";
	if (!dl_live() || !IS_ALIVE(self))
		return;
	dl_by(nums, sizeof(nums), "by", by);
	dl_num(nums, sizeof(nums), "secs", secs);
	dl_link_name(from, to, nums, sizeof(nums), pts, sizeof(pts));
	dl_row(self, dl_of(self), DT_LINK, NULL, -1, "skip", nums, pts, NULL);
}

// A fall that hurt: the link's rows do not cover those off a plain way
void BOTLIB_DLogFell(edict_t *self, const char *src, const vec3_t from, int hp)
{
	dl_t *d = dl_of(self);
	char nums[96] = "", pts[64] = "", by[32];
	Q_strlcpy(by, src, sizeof(by));
	if (strchr(by, '('))
		*strchr(by, '(') = 0;
	if (!dl_live())
		return;
	dl_by(nums, sizeof(nums), "by", by);
	dl_num(nums, sizeof(nums), "hp", hp);
	dl_num(nums, sizeof(nums), "fall", from[2] - self->s.origin[2]);
	dl_pt(pts, sizeof(pts), "p", from);
	dl_pt(pts, sizeof(pts), "s", self->s.origin);
	dl_row(self, d, DT_LINK, NULL, -1, "fell", nums, pts, NULL);
}

// A stuck rule speaks: by = the rule, did = what it tries; secs = how long it has gone on
void BOTLIB_DLogStuck(edict_t *self, const char *by, const char *did, float secs)
{
	dl_t *d = dl_of(self);
	char nums[160] = "", pts[96] = "";
	if (!dl_live() || !IS_ALIVE(self))
		return;
	if (!d->stuck_by)
	{
		d->stuck_t0 = level.framenum - (int)(secs * HZ);
		d->stuck_n = 0;
		VectorCopy(self->s.origin, d->stuck_at);
	}
	d->stuck_by = by;
	d->stuck_did = did;
	dl_by(nums, sizeof(nums), "by", by);
	dl_by(nums, sizeof(nums), "did", did);
	dl_num(nums, sizeof(nums), "n", ++d->stuck_n);
	dl_num(nums, sizeof(nums), "secs", dl_s(level.framenum - d->stuck_t0));
	dl_link_name(self->bot.current_node, self->bot.next_node, nums, sizeof(nums), pts, sizeof(pts));
	dl_pt(pts, sizeof(pts), "s", self->s.origin);
	dl_row(self, d, DT_LINK, NULL, -1, "stuck", nums, pts, NULL);
}

static void dl_link_row(edict_t *self, dl_t *d, const char *code, const char *out, const char *by)
{
	const dl_link_t *l = &d->link;
	char nums[224] = "", pts[128] = "";
	const qboolean end = out != NULL, ladder = dl_rung(l->from, l->to) || (dl_node(l->to) && nodes[l->to].type == NODE_LADDER);
	vec3_t way, d1;
	dl_by(nums, sizeof(nums), "out", out);
	dl_by(nums, sizeof(nums), "by", by);
	if (l->tries)
		dl_num(nums, sizeof(nums), "try", l->tries);
	VectorSubtract(l->b, l->a, way);
	way[2] = 0.f;
	const float len = VectorNormalize(way);
	if (ladder)
		dl_by(nums, sizeof(nums), "came", l->up ? "below" : "above");
	else if (l->tries)
	{
		dl_num(nums, sizeof(nums), "v", l->v);
		if (!end)
		{
			// what a flight from here to the link's end asks for: 270 u/s up at a jump, gravity 800
			const float up = self->velocity[2] > 100.f ? 270.f : 0.f, q = up * up + 1600.f * (l->off[2] - l->b[2]);
			const float t = q >= 0.f ? (up + sqrtf(q)) / 800.f : 0.f;
			if (t > 0.05f)
				dl_num(nums, sizeof(nums), "want", hypotf(l->b[0] - l->off[0], l->b[1] - l->off[1]) / t);
			if (len > 1.f)
				dl_num(nums, sizeof(nums), "off", fabsf((l->off[0] - l->a[0]) * way[1] - (l->off[1] - l->a[1]) * way[0]));
		}
	}
	if (end)
	{
		VectorSubtract(self->s.origin, l->b, d1);
		dl_num(nums, sizeof(nums), "miss", hypotf(d1[0], d1[1]));
		dl_num(nums, sizeof(nums), "low", -d1[2]);
		dl_num(nums, sizeof(nums), "hp", l->hp - self->health);
		if (l->shot)
			dl_num(nums, sizeof(nums), "shot", l->shot);
		dl_num(nums, sizeof(nums), "secs", dl_s(level.framenum - l->t0));
	}
	dl_link_name(l->from, l->to, nums, sizeof(nums), pts, sizeof(pts));
	if (l->tries && !ladder)
		dl_pt(pts, sizeof(pts), "p", l->off);
	if (ladder)
		dl_pt(pts, sizeof(pts), "w", l->b);
	if (end)
		dl_pt(pts, sizeof(pts), "s", self->s.origin);
	dl_row(self, d, DT_LINK, NULL, -1, code, nums, pts, NULL);
}

// Where he came down against where the link ends
static const char *dl_landed(const edict_t *self, const dl_link_t *l)
{
	vec3_t way, on;
	VectorSubtract(l->b, l->off, way);
	way[2] = 0.f;
	const float len = VectorNormalize(way), low = l->b[2] - self->s.origin[2];
	VectorSubtract(self->s.origin, l->off, on);
	const float along = on[0] * way[0] + on[1] * way[1], side = fabsf(on[0] * way[1] - on[1] * way[0]);
	if (fabsf(low) <= 24.f && (hypotf(self->s.origin[0] - l->b[0], self->s.origin[1] - l->b[1]) <= 64.f || (along >= len - 16.f && side <= 64.f)))
		return "made";
	if (BOTLIB_PDropLink(l->from, l->to) >= 0 && fabsf(low) <= 64.f && hypotf(self->s.origin[0] - l->b[0], self->s.origin[1] - l->b[1]) <= 128.f)
		return "made";		// as BOTPDROP counts them
	if (l->passed && low <= 40.f)
		return "made";
	if (l->b[2] < l->off[2] - 40.f && self->s.origin[2] > l->off[2] - 40.f && hypotf(on[0], on[1]) < 96.f)
		return "stayed";	// a hop at the ledge, still up there
	if (l->shot)
		return "hit";
	if (low > 64.f && l->off[2] - self->s.origin[2] > 64.f)
		return "fell";
	if (side > 48.f)
		return "beside";
	if (along >= len + 48.f)
		return "past";
	return l->vmin < 0.5f * l->v && l->v > 100.f ? "edge" : "short";
}

static void dl_link(edict_t *self, dl_t *d)
{
	dl_link_t *l = &d->link;
	const bot_t *b = &self->bot;
	const int now = level.framenum, cur = b->state == BOT_MOVE_STATE_MOVE ? b->current_node : INVALID, next = b->state == BOT_MOVE_STATE_MOVE ? b->next_node : INVALID;
	const qboolean ground = self->groundentity != NULL, wet = self->waterlevel > 1, rungs = b->touching_ladder && !ground;
	const float v = hypotf(self->velocity[0], self->velocity[1]);
	const qboolean ladder = l->on && dl_node(l->to) && (dl_rung(l->from, l->to) || nodes[l->to].type == NODE_LADDER);
	vec3_t to;
	int phase;

	if (d->stuck_by && VectorDistance(self->s.origin, d->stuck_at) > 64.f)
	{
		char nums[96] = "", pts[32] = "";
		dl_by(nums, sizeof(nums), "by", d->stuck_did);
		dl_num(nums, sizeof(nums), "n", d->stuck_n);
		dl_num(nums, sizeof(nums), "secs", dl_s(now - d->stuck_t0));
		dl_pt(pts, sizeof(pts), "s", self->s.origin);
		dl_row(self, d, DT_LINK, NULL, -1, "free", nums, pts, NULL);
		d->stuck_by = NULL;
	}
	if (BOTLIB_GapState(self, to, &phase) >= 0)
	{
		l->on = false;		// its executor tells its end
		return;
	}
	if (l->on)
	{
		const char *quit = d->end;
		float bound;
		qboolean flying = false;
		if (cur == l->to || (cur != l->from && b->node_list_current > l->at))
			l->passed = true;
		if (l->air && BOTLIB_PDropState(self, to, &bound, &flying) >= 0 && flying)
			VectorCopy(to, l->b);
		const qboolean gone = ladder ? !(cur == l->from && next == l->to) && !dl_rung(cur, next) && !(dl_node(next) && nodes[next].type == NODE_LADDER) : cur != l->from || next != l->to;
		if (ladder)
		{
			if (self->s.origin[2] > l->top)
				l->top = self->s.origin[2];
			if (!l->tries && rungs)
			{
				l->tries = 1;
				l->up = l->b[2] > self->s.origin[2];
				l->top = self->s.origin[2];
				l->t0 = now;
				l->hp = self->health;
				dl_link_row(self, d, "start", NULL, NULL);
			}
			if (gone || (l->tries && !rungs && ground))
			{
				const float low = l->b[2] - self->s.origin[2];
				const qboolean there = fabsf(low) <= 32.f && hypotf(self->s.origin[0] - l->b[0], self->s.origin[1] - l->b[1]) <= 96.f;
				if (rungs && gone && now - l->t0 < 20 * HZ && !quit)
					return;		// still on the rungs
				if (l->tries)
					dl_link_row(self, d, "end", there ? "made" : l->up && low < -40.f ? "passed" : l->top - self->s.origin[2] > 64.f && l->up ? "fell" : b->see_enemies ? "fight" : "givenup", there ? NULL : quit);
				l->on = false;
				l->done = !gone;
			}
		}
		else if (l->air)
		{
			l->vmin = fminf(l->vmin, v);
			if (ground || wet || rungs)
			{
				const char *out = dl_landed(self, l);
				dl_link_row(self, d, "end", out, wet ? "water" : rungs ? "ladder" : NULL);
				l->air = false;
				l->shot = 0;
				l->on = !gone && strcmp(out, "made");
				l->done = !strcmp(out, "made");
				l->hp = self->health;
				l->t0 = now;
			}
			else if (self->health < l->air_hp)
				l->shot += l->air_hp - self->health;
			l->air_hp = self->health;
		}
		else if (l->stood && !ground && !wet && !rungs && VectorDistance(self->s.origin, l->ground) > 4.f)
		{
			l->air = true;
			l->tries++;
			l->v = l->vmin = v;
			l->air_hp = self->health;
			VectorCopy(l->ground, l->off);
			dl_link_row(self, d, "start", NULL, NULL);
		}
		else if (gone)
		{
			const qboolean there = cur == l->to || VectorDistance(self->s.origin, l->b) <= 48.f;
			if (l->type == NODE_CROUCH ? now - l->t0 >= HZ / 2 : !there && (l->tries || now - l->t0 >= HZ))
				dl_link_row(self, d, "end", there ? "made" : b->see_enemies ? "fight" : "givenup", there ? NULL : quit);
			l->on = false;
		}
	}
	if (ground)
	{
		VectorCopy(self->s.origin, l->ground);
		l->stood = true;
	}
	if (l->on || !dl_node(cur) || !dl_node(next) || (l->done && cur == l->from && next == l->to))
		return;
	const int type = dl_link_type(cur, next);
	l->done = false;
	if (type != NODE_JUMP && type != NODE_BOXJUMP && type != NODE_STAND_DROP && type != NODE_CROUCH_DROP && type != NODE_UNSAFE_DROP && type != NODE_CROUCH &&
		!dl_rung(cur, next) && nodes[next].type != NODE_LADDER && BOTLIB_PDropLink(cur, next) < 0)
		return;
	const qboolean stood = l->stood;
	vec3_t ground_at;
	VectorCopy(l->ground, ground_at);
	memset(l, 0, sizeof(*l));
	VectorCopy(ground_at, l->ground);
	l->stood = stood;
	l->on = true;
	l->from = cur;
	l->to = next;
	l->at = b->node_list_current;
	l->type = type;
	l->t0 = now;
	l->hp = self->health;
	VectorCopy(nodes[cur].origin, l->a);
	VectorCopy(nodes[next].origin, l->b);
	if (dl_rung(cur, next) || nodes[next].type == NODE_LADDER)
	{
		// the piece ends where the way leaves the rungs
		int k = b->node_list_current > 0 ? b->node_list_current : 0;
		for (; k < b->node_list_count && k < MAX_NODELIST && dl_node(b->node_list[k]); k++)
		{
			VectorCopy(nodes[b->node_list[k]].origin, l->b);
			if (nodes[b->node_list[k]].type != NODE_LADDER && b->node_list[k] != cur)
				break;
		}
	}
}

void BOTLIB_DLogFrame(edict_t *self, const usercmd_t *c, const char *fire_why)
{
	dl_t *d = dl_of(self);
	if (!self->client || !IS_ALIVE(self) || !dl_live() || level.intermission_framenum || self->client->resp.team == NOTEAM)
	{
		if (d->last[DT_MOVE].frame || d->goal != INVALID)
		{
			memset(d, 0, sizeof(*d));
			d->goal = INVALID;
			d->enemy = -1;
			d->way.to = INVALID;
			d->plan.other = d->src.other = -1;
		}
		return;
	}
	dl_link(self, d);
	dl_goal(self, d);
	dl_enemy(self, d);
	dl_shot(self, d, c, fire_why);
	dl_move(self, d, c);
	dl_jump(self, d, c);
	dl_gun(self, d);
	dl_heal(self, d);
	dl_plan(&d->src, NULL);
}
