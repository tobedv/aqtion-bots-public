#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <time.h>
#else
#include <sys/time.h>
#endif

/*
This file is for common utilities that are used by the botlib functions
*/

#ifdef _WIN32
void seed_random_number_generator(void) {
    srand((unsigned int)time(NULL));
}
#else
void seed_random_number_generator(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    srand(tv.tv_usec * tv.tv_sec);
}
#endif


// bot_difficulty (#236) levels 1 easy, 2 normal, 3 hard: the aim and reaction
// skill draws (in [0,1]) are squeezed into [lo,hi], then reaction time and the
// aim error spread are scaled. Golden-1 bots out-hit humans under 600u (M4
// hits per targeted shot 37 vs 28%) mostly from crouching through every burst
// (spread x0.65) and stay far below them past 600u (11 vs 20%), so the close
// error and the crouch rate carry the level; hard gets quicker reactions and
// a slightly tighter long-range error but no close edge over humans.
// Easy also pulls less against the M4 climb, so its close bursts walk up off
// the target (loop-2230: error alone barely moved easy below normal close).
// bot_diffhard 1 swaps row 3 for row 4. Level 0 already out-hits humans close up (M4 <300u 43 vs 27%) and a person
// still finds it easy; bots trail people in shooting soon after a sighting (sniper shot within 1 s <600u 0.46 vs 0.67)
// and at range (M4 1000u+ 10.6 vs 12.2%). So close error x1 and crouch 1 (= level 0's always), the reaction draw
// in the top 40% of the range and its time x0.85 (mean ~0.21 s at the roster's median, human simple visual reaction),
// the aim draw in the upper half (roster median plays like its top quarter), and x0.9 error from 900u.
static const float bot_diff_tab[4][9] = {
	// aim lo, aim hi, react lo, react hi, reaction time x, error x <=400u, error x >=900u, crouch per burst, recoil pull x
	{ 0.0f, 0.4f, 0.0f, 0.4f, 1.35f, 3.00f, 1.40f, 0.10f, 0.50f },	// 1 easy
	{ 0.0f, 0.8f, 0.1f, 0.8f, 1.10f, 1.40f, 1.00f, 0.50f, 1.00f },	// 2 normal (humans crouch for about half their bursts)
	{ 0.0f, 1.0f, 0.5f, 1.0f, 1.00f, 1.60f, 0.90f, 0.60f, 1.00f },	// 3 hard: close no better than humans
	{ 0.5f, 1.0f, 0.6f, 1.0f, 0.85f, 1.00f, 0.90f, 1.00f, 1.00f },	// 3 hard with bot_diffhard 1: level 0 or better everywhere
};

static float BOTLIB_SKILL_DiffLerp(float d, qboolean hard, int col)
{
	if (d < 1.f) d = 1.f;
	if (d > 3.f) d = 3.f;
	int i = (int)d - 1;
	if (i > 1) i = 1;
	float f = d - 1.f - i;
	int j = (i == 1 && hard) ? 3 : i + 1;
	return bot_diff_tab[i][col] + (bot_diff_tab[j][col] - bot_diff_tab[i][col]) * f;
}

void BOTLIB_SKILL_DifficultyScales(float difficulty, qboolean hard, float* react_scale, float* err_close, float* err_far, float* crouch, float* recoil)
{
	*react_scale = BOTLIB_SKILL_DiffLerp(difficulty, hard, 4);
	*err_close = BOTLIB_SKILL_DiffLerp(difficulty, hard, 5);
	*err_far = BOTLIB_SKILL_DiffLerp(difficulty, hard, 6);
	*crouch = BOTLIB_SKILL_DiffLerp(difficulty, hard, 7);
	*recoil = BOTLIB_SKILL_DiffLerp(difficulty, hard, 8);
}

// A test cvar for team 2 counts when it is set and not negative
static qboolean BOTLIB_SKILL_TeamB(const cvar_t* cv)
{
	return cv && cv->string[0] && cv->value >= 0;
}

// skill in [-1,1] -> its [0,1] position mapped into [lo,hi] -> back to [-1,1]
static float BOTLIB_SKILL_Squeeze(float skill, float lo, float hi)
{
	float u = (skill + 1.f) * 0.5f;
	return 2.f * (lo + (hi - lo) * u) - 1.f;
}

// ---------------------------------------------------------------------------
// Persona roster (#25). One persona per line, '#' starts a comment:
//   id name skill aim reaction movement spread w_m4 w_mp5 w_m3 w_sniper f0 .. f7
// name is fictional and has no spaces; aim/reaction/movement are the centre
// of the per-bot [-1,1] draw, spread the half width of its uniform jitter.
// ---------------------------------------------------------------------------
#define MAX_PERSONAS 64
static bot_persona_t personas[MAX_PERSONAS];
static int num_personas = 0;
static byte persona_team[MAX_PERSONAS];	// the team sv addbot put each persona on, 0 = none
static char personas_loaded_from[MAX_OSPATH];
int bot_persona_joining = 0;
int bot_skill_joining_team = 0;
float bot_persona_joining_jitter[3];
qboolean bot_persona_joining_keep = false;

static void BOTLIB_PERSONA_Load(void)
{
	char path[MAX_OSPATH];
	const char* file = bot_persona_file->string;
	if (file[0] == '/')
		Q_strlcpy(path, file, sizeof(path));
	else
		Q_snprintf(path, sizeof(path), "./%s/%s/%s", gi.cvar("game", "action", 0)->string, gi.cvar("botdir", "bots", 0)->string, file);
	if (num_personas > 0 && strcmp(path, personas_loaded_from) == 0)
		return;
	num_personas = 0;
	memset(persona_team, 0, sizeof(persona_team));
	Q_strlcpy(personas_loaded_from, path, sizeof(personas_loaded_from));
	FILE* f = fopen(path, "r");
	if (!f) {
		gi.dprintf("PERSONA: can't open roster %s\n", path);
		return;
	}
	char line[1024];
	while (fgets(line, sizeof(line), f) && num_personas < MAX_PERSONAS) {
		char* hash = strchr(line, '#');
		if (hash) *hash = 0;
		bot_persona_t* p = &personas[num_personas];
		float* s = p->style;
		p->star = 0;
		int n = sscanf(line, "%31s %31s %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f", p->id, p->name, &p->skill, &p->aim, &p->reaction,
			&p->movement, &p->spread, &p->w_m4, &p->w_mp5, &p->w_m3, &p->w_sniper, &s[0], &s[1], &s[2], &s[3], &s[4], &s[5], &s[6], &s[7], &p->star);
		if (n < 20 || !(p->star == p->star))
			p->star = 0;
		if (n <= 0)
			continue;
		if (n < 11) {
			gi.dprintf("PERSONA: skipping short line in %s: %s\n", path, line);
			continue;
		}
		for (int i = n - 11; i < BOT_PERSONA_STYLE; i++)
			if (i >= 0) s[i] = 0;
		// sscanf reads "nan" as a number, and an aim of nan looks at the floor
		float* const num[] = { &p->skill, &p->aim, &p->reaction, &p->movement, &p->spread, &p->w_m4, &p->w_mp5, &p->w_m3, &p->w_sniper };
		int bad = 0;
		for (int i = 0; i < (int)q_countof(num); i++)
			if (!isfinite(*num[i])) *num[i] = 0, bad++;
		for (int i = 0; i < BOT_PERSONA_STYLE; i++)
			if (!isfinite(s[i])) s[i] = 0, bad++;
		if (bad)
			gi.dprintf("PERSONA: %s has %d values that are no numbers, taken as 0\n", p->id, bad);
		num_personas++;
	}
	fclose(f);
	gi.dprintf("PERSONA: %d personas from %s\n", num_personas, path);
}

int BOTLIB_PERSONA_Find(const char* key)
{
	BOTLIB_PERSONA_Load();
	for (int i = 0; i < num_personas; i++)
		if (Q_stricmp(key, personas[i].id) == 0 || Q_stricmp(key, personas[i].name) == 0)
			return i + 1;
	return 0;
}

const bot_persona_t* BOTLIB_PERSONA_Get(int persona)
{
	if (persona <= 0 || persona > num_personas)
		return NULL;
	return &personas[persona - 1];
}

static qboolean BOTLIB_PERSONA_InGame(int persona)
{
	for (int i = 1; i <= game.maxclients; i++)
		if (g_edicts[i].inuse && g_edicts[i].is_bot && g_edicts[i].bot.skill.persona == persona)
			return true;
	return false;
}

// bot_persona_zones (#371): <persona file>.zones lists, per persona and map, the zones its player is found in more (or less)
// than players overall: "name map zone:lift zone:lift ...". Read for the current map when first asked.
#define PERSONA_MAX_ZONES 64
static float persona_zone_lift[MAX_PERSONAS][PERSONA_MAX_ZONES];
static qboolean persona_zone_has[MAX_PERSONAS];
static char persona_zones_for[MAX_OSPATH + MAX_QPATH + 2];

static void BOTLIB_PERSONA_LoadZones(void)
{
	char key[sizeof(persona_zones_for)];
	BOTLIB_PERSONA_Load();
	snprintf(key, sizeof(key), "%s|%s", personas_loaded_from, level.mapname);
	if (strcmp(key, persona_zones_for) == 0)
		return;
	Q_strncpyz(persona_zones_for, key, sizeof(persona_zones_for));
	for (int p = 0; p < MAX_PERSONAS; p++) {
		persona_zone_has[p] = false;
		for (int z = 0; z < PERSONA_MAX_ZONES; z++)
			persona_zone_lift[p][z] = 1.f;
	}
	if (!personas_loaded_from[0])
		return;
	char path[MAX_OSPATH + 8];
	snprintf(path, sizeof(path), "%s.zones", personas_loaded_from);
	FILE* f = fopen(path, "r");
	if (!f)
		return;
	char line[4096];
	int with = 0;
	while (fgets(line, sizeof(line), f)) {
		char name[32], map[64];
		int off = 0;
		if (line[0] == '#' || sscanf(line, "%31s %63s%n", name, map, &off) != 2 || Q_stricmp(map, level.mapname) != 0)
			continue;
		const int p = BOTLIB_PERSONA_Find(name);
		if (!p)
			continue;
		const char* s = line + off;
		int z, n;
		float lift;
		while (sscanf(s, " %d:%f%n", &z, &lift, &n) == 2) {
			if (z >= 0 && z < PERSONA_MAX_ZONES && lift > 0.f) {
				persona_zone_lift[p - 1][z] = lift;
				persona_zone_has[p - 1] = true;
			}
			s += n;
		}
		with += persona_zone_has[p - 1];
	}
	fclose(f);
	gi.dprintf("PERSONA zones: %d personas with favourite zones on %s (%s)\n", with, level.mapname, path);
}

// The zone lift of a persona bot's player on this map (1 when unknown).
float BOTLIB_PERSONA_ZoneLift(const edict_t* self, int zone)
{
	if (!self || !self->is_bot || !self->bot.skill.persona || zone < 0 || zone >= PERSONA_MAX_ZONES)
		return 1.f;
	BOTLIB_PERSONA_LoadZones();
	return persona_zone_lift[self->bot.skill.persona - 1][zone];
}

qboolean BOTLIB_PERSONA_HasZones(const edict_t* self)
{
	if (!self || !self->is_bot || !self->bot.skill.persona || self->bot.skill.persona > MAX_PERSONAS)
		return false;
	BOTLIB_PERSONA_LoadZones();
	return persona_zone_has[self->bot.skill.persona - 1];
}

// bot_persona 2: bots without a named persona take a roster persona, first
// the ones nobody plays yet. The pick is random among those that keep the
// team's skill sum near the roster mean per bot (#328), so lineups vary by
// match and the two teams end up close without knowing the other's size.
#define PERSONA_FILL_TOL 0.5f
const bot_persona_t* BOTLIB_PERSONA_Next(int team, int* persona)
{
	BOTLIB_PERSONA_Load();
	*persona = 0;
	if (num_personas <= 0)
		return NULL;
	float mu = 0, sum = 0;
	int n = 0, unplayed = 0;
	for (int i = 0; i < num_personas; i++) {
		mu += personas[i].skill;
		if (!BOTLIB_PERSONA_InGame(i + 1))
			unplayed++;
	}
	mu /= num_personas;
	// bot_teamfill: the teams were picked, so a place goes to a bot picked for that team while one is out
	qboolean own = false;
	if (teamplay->value && bot_teamfill->value > 0 && team > 0)
		for (int i = 0; i < num_personas; i++)
			if (persona_team[i] == team && !BOTLIB_PERSONA_InGame(i + 1))
				own = true;
	for (int i = 1; i <= game.maxclients; i++) {
		const edict_t* e = &g_edicts[i];
		const bot_persona_t* p = e->inuse && e->is_bot && e->client ? BOTLIB_PERSONA_Get(e->bot.skill.persona) : NULL;
		if (p && (!teamplay->value || e->client->resp.team == team)) {
			sum += p->skill;
			n++;
		}
	}
	float dev[MAX_PERSONAS], best = 1e9f;
	for (int i = 0; i < num_personas; i++) {
		dev[i] = -1;
		if (unplayed && BOTLIB_PERSONA_InGame(i + 1))
			continue;
		if (own && persona_team[i] != team)
			continue;
		dev[i] = (teamplay->value && team > 0) ? fabsf(sum + personas[i].skill - (n + 1) * mu) : 0;
		if (dev[i] < best)
			best = dev[i];
	}
	int ok = 0, pick = 0;
	for (int i = 0; i < num_personas; i++)
		if (dev[i] >= 0 && dev[i] <= best + PERSONA_FILL_TOL && rand() % ++ok == 0)
			pick = i;	// reservoir: uniform among the acceptable ones
	*persona = pick + 1;
	if (bot_debug->value)
		gi.dprintf("PERSONA fill team %d: %s (team skill %.2f over %d -> %.2f, target %.2f, %d choices)\n", team, personas[pick].name,
			sum, n, sum + personas[pick].skill, (n + 1) * mu, ok);
	return &personas[pick];
}

// sv addbot <persona> [team]
void BOTLIB_PERSONA_Add(const char* key, int team)
{
	int persona = BOTLIB_PERSONA_Find(key);
	if (!persona) {
		gi.cprintf(NULL, PRINT_HIGH, "PERSONA: no persona '%s' in %s. Known:", key, personas_loaded_from);
		for (int i = 0; i < num_personas; i++)
			gi.cprintf(NULL, PRINT_HIGH, " %s(%s)", personas[i].name, personas[i].id);
		gi.cprintf(NULL, PRINT_HIGH, "\n");
		return;
	}
	if (teamplay->value && (team < TEAM1 || team > (use_3teams->value ? TEAM3 : TEAM2)))
		team = (bot_connections.total_team1 <= bot_connections.total_team2) ? TEAM1 : TEAM2;
	if (!teamplay->value)
		team = 0;
	bot_persona_joining = persona;	// consumed by BOTLIB_SpawnBot
	if (!BOTLIB_SpawnBot(team, INVALID, NULL, NULL)) {
		bot_persona_joining = 0;
		return;
	}
	persona_team[persona - 1] = team;
	// keep the bot count managers from removing the extra bot
	if (teamplay->value && !bot_connections.auto_balance_bots) {
		if (team == TEAM1) bot_connections.desire_team1++;
		else if (team == TEAM2) bot_connections.desire_team2++;
		else if (team == TEAM3) bot_connections.desire_team3++;
	} else
		bot_connections.desire_bots++;
}

static float BOTLIB_PERSONA_Clamp(float v)
{
	return v < -1.f ? -1.f : (v > 1.f ? 1.f : v);
}

// bot_persona_traits (#354): the roster's style scores (z units, +-1.5 at most) reach the gamelib only
// through these, so with the cvar 0 every caller gets golden's value back.
float BOTLIB_PERSONA_Style(const edict_t* self, int axis, int trait)
{
	if (!self || !self->is_bot || bot_persona->value <= 0 || !((int)bot_persona_traits->value & trait) || axis < 0 || axis >= BOT_PERSONA_STYLE)
		return 0.f;
	const bot_persona_t* p = BOTLIB_PERSONA_Get(self->bot.skill.persona);
	if (!p)
		return 0.f;
	float s = p->style[axis];
	return s < -1.5f ? -1.5f : (s > 1.5f ? 1.5f : s);
}

// Hold-time multiplier x0.6-1.8 by f1 (still_frac/stop_dur), 1 without the hold trait. Scales the clear-look, sniper/
// investigate perch and opening position holds where they are set (#354 0810: a cut or linger on overwatch_until did
// little, since the hold code refreshes it every frame and ends holds on its own timers).
float BOTLIB_PERSONA_HoldScale(const edict_t* self)
{
	const float cl = BOTLIB_CloneBits() & 512 ? BOTLIB_CloneHold(self) : 0.f;	// bot_clone 512: the player's own still share
	if (cl > 0.f)
		return cl;
	const float f = BOTLIB_PERSONA_Style(self, 1, PERSONA_TRAIT_HOLD);
	return f != 0.f ? fmaxf(0.6f, fminf(1.8f, 1.f + 0.6f * f)) : 1.f;
}

// An MP5 camper's (MP5 share over its sniper share) sniper share is mostly its camping, not the rifle: weight it by the
// rifle's part of the two. Only campers lose share, so the team pick scales everyone else up proportionally (#354: the
// 0530 run's hand-off to below-reference personas flattened the sniper persona's separation).
float BOTLIB_PERSONA_SniperShare(const bot_persona_t* p)
{
	if (!p)
		return PERSONA_SNIPER_REF;
	if (!((int)bot_persona_traits->value & PERSONA_TRAIT_SNIPER) || p->w_mp5 <= p->w_sniper)
		return p->w_sniper;
	float k = p->w_sniper / (p->w_sniper + p->w_mp5);
	return p->w_sniper * k * k;
}

static struct { void *at; size_t each; int n, first; } seat_state[256];
static int num_seat_state;

void BOTLIB_SeatState(void *at, size_t size, size_t each, int first)
{
	if (num_seat_state < (int)(sizeof(seat_state) / sizeof(*seat_state)))
	{
		seat_state[num_seat_state].at = at;
		seat_state[num_seat_state].each = each;
		seat_state[num_seat_state].n = size / each;
		seat_state[num_seat_state++].first = first;
	}
}

void BOTLIB_ClearSeat(const edict_t *self)
{
	const int e = self - g_edicts;
	for (int i = 0; i < num_seat_state; i++)
		if (e - seat_state[i].first >= 0 && e - seat_state[i].first < seat_state[i].n)
			memset((byte *)seat_state[i].at + seat_state[i].each * (e - seat_state[i].first), 0, seat_state[i].each);
}

void BOTLIB_SKILL_Init(edict_t* bot)
{
	bot->bot.skill.difficulty = 0;
	bot->bot.skill.diff_hard = false;
	bot->bot.skill.star_m = 0;
    // Initialize random skill levels
	if (!bot_personality->value) {
		bot->bot.skill.overall = ((float)rand() / RAND_MAX) * 2 - 1;
		bot->bot.skill.aim = ((float)rand() / RAND_MAX) * 2 - 1;
		bot->bot.skill.reaction = ((float)rand() / RAND_MAX) * 2 - 1;
		bot->bot.skill.movement = ((float)rand() / RAND_MAX) * 2 - 1;
		bot->bot.skill.teamwork = ((float)rand() / RAND_MAX) * 2 - 1;
		bot->bot.skill.communication = ((float)rand() / RAND_MAX) * 2 - 1;
		bot->bot.skill.map_skill = ((float)rand() / RAND_MAX) * 2 - 1;
		int i;
		for (i = 0; i < WEAPON_COUNT; i++) {
			bot->bot.skill.weapon_skill[i] = ((float)rand() / RAND_MAX) * 2 - 1;
		}
		// After all draws, so the RNG stream is the same as with it off.
		// bot_aimsteady (#260): golden bots' close-range hit rate spreads twice
		// as wide between bots as between human players (per-player excess SD
		// 11-15 vs 6 pts), so pull both draws toward the middle.
		if (bot_aimsteady->value > 0) {
			float w = 1.f - (bot_aimsteady->value > 1.f ? 1.f : bot_aimsteady->value);
			bot->bot.skill.aim *= w;
			bot->bot.skill.reaction *= w;
		}
		// Persona (#25): its own aim/reaction draw, held for the match; extra
		// rand() only with a persona, so bots without one keep the stream.
		const bot_persona_t* persona = BOTLIB_PERSONA_Get(bot->bot.skill.persona);
		if (persona) {
			float* j = bot->bot.skill.persona_jitter;
			if (!bot->bot.skill.persona_keep) {
				j[0] = ((float)rand() / RAND_MAX) * 2 - 1;
				j[1] = ((float)rand() / RAND_MAX) * 2 - 1;
				j[2] = ((float)rand() / RAND_MAX) * 2 - 1;
			}
			float ja = j[0], jr = j[1], jm = j[2];
			bot->bot.skill.aim = BOTLIB_PERSONA_Clamp(persona->aim + persona->spread * ja);
			bot->bot.skill.reaction = BOTLIB_PERSONA_Clamp(persona->reaction + persona->spread * jr);
			// skill.movement gates fight hops and strafe-jump skill
			bot->bot.skill.movement = BOTLIB_PERSONA_Clamp(persona->movement + persona->spread * jm);
		}
		float d = bot_difficulty->value;
		qboolean hard = bot_diffhard->value > 0;
		const int team = bot_skill_joining_team ? bot_skill_joining_team : (bot->client ? bot->client->resp.team : 0);
		// bot_lift_a / bot_lift_b (v96guard, test only, default 0 = off): team 1's / team 2's offset on aim and reaction, as the
		// league's lift offset on a persona's aim and reaction (league_plan.py), for a head-to-head of a known strength gap
		static cvar_t *bot_lift_a, *bot_lift_b;
		if (!bot_lift_b)
		{
			bot_lift_a = gi.cvar("bot_lift_a", "0", 0);
			bot_lift_b = gi.cvar("bot_lift_b", "0", 0);
		}
		const float lift = team == TEAM1 ? bot_lift_a->value : team == TEAM2 ? bot_lift_b->value : 0.f;
		if (lift != 0.f)
		{
			bot->bot.skill.aim = BOTLIB_PERSONA_Clamp(bot->bot.skill.aim + lift);
			bot->bot.skill.reaction = BOTLIB_PERSONA_Clamp(bot->bot.skill.reaction + lift);
			gi.dprintf("BOTLIB_LIFT: team %d lift %.2f aim %.3f reaction %.3f\n", team, lift, bot->bot.skill.aim, bot->bot.skill.reaction);
		}
		const qboolean test_b = BOTLIB_SKILL_TeamB(bot_difficulty_b) || BOTLIB_SKILL_TeamB(bot_diffhard_b);
		if (team == TEAM2 && BOTLIB_SKILL_TeamB(bot_difficulty_b))
			d = bot_difficulty_b->value;
		if (team == TEAM2 && BOTLIB_SKILL_TeamB(bot_diffhard_b))
			hard = bot_diffhard_b->value > 0;
		if (d > 0) {
			if (d < 1.f) d = 1.f;
			if (d > 3.f) d = 3.f;
			bot->bot.skill.difficulty = d;
			bot->bot.skill.diff_hard = hard;
			bot->bot.skill.aim = BOTLIB_SKILL_Squeeze(bot->bot.skill.aim, BOTLIB_SKILL_DiffLerp(d, hard, 0), BOTLIB_SKILL_DiffLerp(d, hard, 1));
			bot->bot.skill.reaction = BOTLIB_SKILL_Squeeze(bot->bot.skill.reaction, BOTLIB_SKILL_DiffLerp(d, hard, 2), BOTLIB_SKILL_DiffLerp(d, hard, 3));
		}
		if (test_b || hard)
			gi.dprintf("BOTLIB_DIFF: team %d level %.2f hard %d aim %.3f reaction %.3f\n", team, bot->bot.skill.difficulty,
				bot->bot.skill.diff_hard ? 1 : 0, bot->bot.skill.aim, bot->bot.skill.reaction);
		// bot_staraim (v1.8 candidate): above a played aim of 0.5 more aim and reaction stopped paying (run star1); the
		// fixed parts of the miss (error floor, burst wander, track lag) keep shrinking with the aim instead
		float star = bot_staraim ? bot_staraim->value : 0.f;
		if (team == TEAM2 && BOTLIB_SKILL_TeamB(bot_staraim_b))
			star = bot_staraim_b->value;
		bot->bot.skill.star_m = 0;
		// the league's aim ask above the 1.0 ceiling, if it sent one; negative when it centres a team's lever on its mean
		const float excess = persona ? persona->star : 0.f;
		const float x = fmaxf(0.f, bot->bot.skill.aim - 0.5f) + excess;
		if (star > 0 && x != 0.f)
		{
			bot->bot.skill.star_m = fmaxf(0.25f, fminf(1.5f, 1.f - star * x));
			gi.dprintf("BOTLIB_STAR: team %d aim %.3f excess %.3f strength %.2f multiplier %.3f\n", team, bot->bot.skill.aim, excess, star, bot->bot.skill.star_m);
		}
	} else {  // We know what values to provide if we have a personality
		//copy the personality data when it's implemented
	}
	BOTLIB_AIM_InitProfile(bot); // Derive the humanlike aim profile from the skills above
	if (bot->bot.skill.persona) {
		const bot_persona_t* p = BOTLIB_PERSONA_Get(bot->bot.skill.persona);
		if (p)
			gi.dprintf("PERSONA %s id=%s skill=%.2f aim=%.3f reaction=%.3f movement=%.3f (centre %.2f/%.2f/%.2f +-%.2f) difficulty=%.2f weapons m4 %.2f mp5 %.2f m3 %.2f ssg %.2f style %.2f %.2f %.2f %.2f %.2f %.2f %.2f %.2f%s\n",
				bot->client->pers.netname, p->id, p->skill, bot->bot.skill.aim, bot->bot.skill.reaction, bot->bot.skill.movement, p->aim, p->reaction, p->movement, p->spread,
				bot->bot.skill.difficulty, p->w_m4, p->w_mp5, p->w_m3, p->w_sniper,
				p->style[0], p->style[1], p->style[2], p->style[3], p->style[4], p->style[5], p->style[6], p->style[7],
				bot->bot.skill.persona_keep ? " kept" : "");
	}
    if (bot_debug->value) {
	    gi.dprintf("%s's bot skills:\noverall: %f\naim: %f\nreaction: %f\nmovement: %f\nteamwork: %f\ncommunication: %f\nmap_skill: %f\n",
		    bot->client->pers.netname, bot->bot.skill.overall, bot->bot.skill.aim, bot->bot.skill.reaction, bot->bot.skill.movement, bot->bot.skill.teamwork, bot->bot.skill.communication, bot->bot.skill.map_skill);
    }
}

// Returns true or false depending on if the bot passes the skill check
// Higher values of skilltype will have better chance of returning true
qboolean BOTLIB_SkillChance(float skill_level)
{
    // Normalize skill_level from range [-1, 1] to [0, 1]
    float normalized_skill_level = (skill_level + 1) / 2.0;

    // Generate a random float between 0 and 1
    float random_value = (float)rand() / RAND_MAX;

    // Return true if random_value is less than or equal to normalized_skill_level
    return random_value <= normalized_skill_level;
}

// This function will return a multiplier based on the skill level
// Set increase_with_skill to true if you want the multiplier to increase with skill level (ex: aim)
// Set increase_with_skill to false if you want the multiplier to decrease with skill level (ex: reaction time)
float BOTLIB_SkillMultiplier(float skill_level, bool increase_with_skill)
{
    // NOTE: this used to call seed_random_number_generator() (srand) on every
    // invocation, which reset the global RNG stream for the entire game DLL.

    // Normalize the skill level to be between 0.0 and 1.0
    if (skill_level < -1.0)
        skill_level = -1.0;
    else if (skill_level > 1.0)
        skill_level = 1.0;

    // Define the base multiplier range
    float min_multiplier = 1.0;
    float max_multiplier = 2.0;

    // Generate a random base multiplier
    float base_multiplier = min_multiplier + ((float)rand() / RAND_MAX) * (max_multiplier - min_multiplier);

    // Adjust the multiplier based on the normalized skill level
    float final_multiplier;
    if (increase_with_skill)
    {
        final_multiplier = base_multiplier * (1.0 + skill_level);
    }
    else
    {
        final_multiplier = base_multiplier * (1.0 - skill_level);
    }

    return final_multiplier;
}

// Reaction time in seconds, range [0.2, 1.0], lower with higher skill.
// (Used by the legacy bot_aim 0 path; the humanlike pipeline samples its own
// ex-Gaussian reaction in botlib_aim.c.)
float BOTLIB_SKILL_Reaction(float reaction_skill)
{
    // BOTLIB_SkillMultiplier expects skill in [-1,1] and returns [0,4] for
    // decrease-with-skill; map that onto [0.2, 1.0] seconds.
    float reaction_multiplier = BOTLIB_SkillMultiplier(reaction_skill, false);

    float floor = 0.2;
    float ceiling = 1.0;
    return floor + (reaction_multiplier / 4.0) * (ceiling - floor);
}
// Generic debug function in relation to bots
void BOTLIB_Debug(const char *debugmsg, ...)
{
    if (!bot_debug->value)
        return;
    gi.dprintf("%s", debugmsg);
}


// Function to get a random bot
edict_t* BOTLIB_GetRandomBot(int team, qboolean filtered)
{
    edict_t* bots[MAX_CLIENTS];
    int botCount = 0;

    // Validate team value
    if (team < 0 || team > 3) {
        return NULL; // Invalid team value
    }

    // Populate the bots array with pointers to bots
    for (int i = 0; i < num_players; i++)
    {
        if (players[i]->is_bot && players[i]->inuse)
        {
            // Check team if specified
            if (team > 0 && players[i]->client->resp.team != team) {
                continue;
            }

            // Apply filtering criteria
            if (filtered) {
                if ((ctf->value && players[i]->client->ctf_hasflag) ||
                    (esp->value && IS_LEADER(players[i]))) {
                    continue;
                }
            }

            bots[botCount++] = players[i];
        }
    }

    // If we found any bots, return a random one
    if (botCount > 0)
    {
        int randomIndex = rand() % botCount; // Generate a random index
        return bots[randomIndex];
    }

    // If no bots were found, return NULL
    return NULL;
}