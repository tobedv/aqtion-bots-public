// g_tele.c -- combat and decision telemetry for bot-lab matches.
//
// bot_telemetry 1 writes <homedir>/<game>/telemetry/<bot_telemetry_file>.tele.csv, one row per
// shot, hit, damage, death and per bot decision change. Frames are those of an MVD2 recording that
// covers the level from its start (the bot lab's +map X +mvdrecord S), so rows join the demomine
// extracts on (frame, slot). Format: tools/demomine/README.md, "Telemetry sidecar".

#include "g_local.h"
#include "cgf_sfx_glass.h"
#ifndef NO_BOTS
#include "botlib/botlib.h"
#endif
#include <errno.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define tele_mkdir(p) _mkdir(p)
#else
#define tele_mkdir(p) mkdir(p, 0755)
#endif

#define TELE_FRAME_BASE		1	// MVD frame index = game frame - 1 (measured: kills, fire, deaths all line up)
#define TELE_SOUND_LAG		1	// sounds reach the MVD in the datagram, one frame after the game frame
#define TELE_FIELDS			9

static cvar_t *bot_telemetry, *bot_telemetry_file, *bot_telemetry_next;

static struct
{
	FILE *fp;
	char name[MAX_QPATH];
	int round, lights_f, action_f;
	qboolean why_open;		// bot_tele_why: this level's first row is written
	const char *last[MAX_CLIENTS][TELE_FIELDS];
	int last_target[MAX_CLIENTS];
	int input_msec[MAX_CLIENTS];	// running command time since level start; not reset between rounds
	int shot_hits[MAX_CLIENTS], shot_mod[MAX_CLIENTS], shot_loc[MAX_CLIENTS];	// bot_tele_aim: weapon hits since the shooter's last shot row
	const char *own_cur[MAX_CLIENTS][TOWN_NUM], *own_last[MAX_CLIENTS][TOWN_NUM];	// bot_tele_own: this sample's owners, the last written
} tele = { NULL, "", 0, -1, -1 };

static const char *const tele_field[TELE_FIELDS] = { "role", "goal", "mode", "move", "aim", "combat", "sense", "blind", "lane" };
static const char *const tele_goal_name[] = { "legacy", "equip", "sniper", "policy", "rifle", "hunt", "human" };

static int tele_frame(void)
{
	int div = game.framediv > 0 ? game.framediv : 1;
	return (level.realFramenum + div - 1) / div - (TELE_FRAME_BASE + div - 1) / div;
}

static float tele_round_t(int f);

// Where the recording is now: its frame (ten a second), the round's number and the seconds into it, as the rows have them
int TELE_Now(int *round, float *round_t)
{
	int f = tele_frame();
	*round = tele.round;
	*round_t = tele_round_t(f);
	return f;
}

static float tele_round_t(int f)
{
	if (tele.action_f >= 0)
		return (f - tele.action_f) * 0.1f;
	if (tele.lights_f >= 0)
	{
		float r = (f - tele.lights_f) * 0.1f - 4.1f;
		return r < -0.1f ? r : -0.1f;
	}
	return -99.f;
}

static int tele_slot(const edict_t *ent)
{
	int n = ent ? (int)(ent - g_edicts) : 0;
	return (n >= 1 && n <= game.maxclients) ? n - 1 : -1;
}

static const char *tele_weapon(int mod)
{
	switch (mod & ~MOD_FRIENDLY_FIRE)
	{
	case MOD_MK23: return "mk23";
	case MOD_MP5: return "mp5";
	case MOD_M4: return "m4";
	case MOD_M3: return "m3";
	case MOD_HC: return "hc";
	case MOD_SNIPER: return "sniper";
	case MOD_DUAL: return "dual";
	case MOD_KNIFE: return "knife";
	case MOD_KNIFE_THROWN: return "knife_thrown";
	case MOD_GRENADE: case MOD_G_SPLASH: case MOD_HANDGRENADE: case MOD_HG_SPLASH:
	case MOD_HELD_GRENADE: case MOD_GRENADE_IMPACT: return "grenade";
	case MOD_PUNCH: return "punch";
	case MOD_KICK: return "kick";
	case MOD_FALLING: return "fall";
	case MOD_TELEFRAG: return "telefrag";
	case MOD_SUICIDE: return "suicide";
	case MOD_WATER: case MOD_SLIME: case MOD_LAVA: return "liquid";
	case MOD_BREAKINGGLASS: return "glass";
	}
	return "world";
}

static const char *tele_loc(int loc)
{
	switch (loc)
	{
	case LOC_HDAM: return "head";
	case LOC_CDAM: return "chest";
	case LOC_SDAM: return "stomach";
	case LOC_LDAM: return "legs";
	case LOC_KVLR_HELMET: return "kevlar_helmet";
	case LOC_KVLR_VEST: return "kevlar_vest";
	}
	return "body";
}

void TELE_Init(void)
{
	bot_telemetry = gi.cvar("bot_telemetry", "0", 0);
	bot_telemetry_file = gi.cvar("bot_telemetry_file", "", 0);
	bot_telemetry_next = gi.cvar("bot_telemetry_next", "", 0);
}

void TELE_Shutdown(void)
{
	if (tele.fp)
		fclose(tele.fp);
	tele.fp = NULL;
	tele.name[0] = 0;
}

static qboolean tele_open(void)
{
	char name[MAX_QPATH], path[MAX_OSPATH];
	const char *s = bot_telemetry_file->string;
	int n = 0;

	for (; *s && n < (int)sizeof(name) - 1; s++)
		if (Q_isalnum(*s) || *s == '_' || *s == '-' || *s == '.')
			name[n++] = *s;
	name[n] = 0;
	if (!n)
		Q_snprintf(name, sizeof(name), "tele_%s", level.mapname);
	if (tele.fp && !strcmp(name, tele.name))
		return true;
	TELE_Shutdown();

	cvar_t *home = gi.cvar("homedir", "", 0), *gamedir = gi.cvar("game", "", 0);
	Q_snprintf(path, sizeof(path), "%s/%s", *home->string ? home->string : ".", *gamedir->string ? gamedir->string : "action");
	tele_mkdir(path);
	Q_strlcat(path, "/telemetry", sizeof(path));
	if (tele_mkdir(path) && errno != EEXIST)
	{
		gi.dprintf("bot_telemetry: cannot create %s\n", path);
		gi.cvar_set("bot_telemetry", "0");
		return false;
	}
	Q_strlcat(path, va("/%s.tele.csv", name), sizeof(path));
	tele.fp = fopen(path, "a");
	if (!tele.fp)
	{
		gi.dprintf("bot_telemetry: cannot open %s\n", path);
		gi.cvar_set("bot_telemetry", "0");
		return false;
	}
	// with bot_tele_why a whole round fits, so the file is written between rounds only
	setvbuf(tele.fp, NULL, _IOFBF, bot_tele_why->value ? 1 << 20 : 1 << 16);
	if (ftell(tele.fp) == 0)
		fprintf(tele.fp, "frame,t,round,round_t,kind,slot,other,weapon,key,val,amount,hp\n");
	Q_strncpyz(tele.name, name, sizeof(tele.name));
	gi.dprintf("bot_telemetry: writing %s\n", path);
	return true;
}

static qboolean tele_on(void)
{
	return bot_telemetry && bot_telemetry->value && (tele.fp || tele_open()) &&
		(!bot_telemetry_file->modified || (bot_telemetry_file->modified = false, tele_open()));
}

static void tele_row_at(int f, const char *kind, int slot, int other, const char *weapon, const char *key, const char *val, int amount, int hp)
{
	fprintf(tele.fp, "%d,%.1f,%d,%.1f,%s,%d,%d,%s,%s,%s,%d,%d\n", f, f * 0.1f, tele.round, tele_round_t(f),
		kind, slot, other, weapon, key, val, amount, hp);
}

static void tele_row(const char *kind, int slot, int other, const char *weapon, const char *key, const char *val, int amount, int hp)
{
	tele_row_at(tele_frame(), kind, slot, other, weapon, key, val, amount, hp);
}

// bot_tele_bot's rows, made in g_portal.c
void TELE_Sample(const char *kind, int slot, int other, const char *weapon, const char *key, const char *val, int amount, int hp)
{
	if (tele_on())
		tele_row(kind, slot, other, weapon, key, val, amount, hp);
}

static void tele_forget(void)
{
	memset(tele.last, 0, sizeof(tele.last));
	memset(tele.own_last, 0, sizeof(tele.own_last));
	for (int i = 0; i < MAX_CLIENTS; i++)
		tele.last_target[i] = -2;
}

void TELE_LevelStart(void)
{
	tele.round = 0;
	tele.lights_f = tele.action_f = -1;
	tele.why_open = false;
	memset(tele.input_msec, 0, sizeof(tele.input_msec));
	tele_forget();
	// bot_telemetry_next: the file from the next map on, taken once
	if (*bot_telemetry_next->string)
	{
		gi.cvar_set("bot_telemetry_file", bot_telemetry_next->string);
		gi.cvar_set("bot_telemetry_next", "");
	}
	if (!tele_on())
		return;
	tele_row("map", -1, -1, "", level.mapname, va("%d", game.framediv), 0, 0);
}

// Called after Pmove's origin, velocity and true view angles have been copied back.
void TELE_Input(edict_t *ent, const usercmd_t *ucmd)
{
	char key[16], val[512];
	int slot = tele_slot(ent);
	const int bits = (int)bot_tele_input->value;	// 1 = people, 2 = bots
	// not ent->solid: players are not solid during the countdown, and the way out of the spawn is wanted
	if (slot < 0 || slot >= MAX_CLIENTS || !ent->client || !(bits & (ent->is_bot ? 2 : 1)) ||
		ent->client->resp.team == NOTEAM ||
		ent->movetype == MOVETYPE_NOCLIP || ent->deadflag || ent->health <= 0 ||
		level.intermission_framenum || !tele_on())
		return;

	tele.input_msec[slot] += ucmd->msec;
	Q_snprintf(key, sizeof(key), "%d", ucmd->buttons);
	Q_snprintf(val, sizeof(val), "%.3f:%.3f:%d:%d:%d:%.1f:%.1f:%.1f:%.1f:%.1f:%.1f",
		ent->client->v_angle[PITCH], ent->client->v_angle[YAW],
		ucmd->forwardmove, ucmd->sidemove, ucmd->upmove,
		ent->s.origin[0], ent->s.origin[1], ent->s.origin[2],
		ent->velocity[0], ent->velocity[1], ent->velocity[2]);
	tele_row("in", slot, ucmd->msec, "", key, val, tele.input_msec[slot], ent->health);
}

void TELE_Round(int what)
{
	int f = tele_frame();
	if (what == TELE_LIGHTS)
	{
		tele.lights_f = f + TELE_SOUND_LAG;
		tele.action_f = -1;
		tele_forget();
#ifndef NO_BOTS
		BOTLIB_DLogReset();
#endif
	}
	else if (what == TELE_ACTION)
		tele.action_f = f + TELE_SOUND_LAG;
	if (!tele_on())
	{
		if (what == TELE_END)
		{
			tele.round++;
			tele.lights_f = tele.action_f = -1;
		}
		return;
	}
	// lights/action are stamped where the extract sees their sounds
	tele_row_at(what == TELE_END ? f : f + TELE_SOUND_LAG, "round", -1, -1, "", what == TELE_LIGHTS ? "lights" : what == TELE_ACTION ? "action" : "end", "", 0, 0);
	if (what == TELE_LIGHTS)
	{
		for (int i = 1; i <= game.maxclients; i++)
		{
			edict_t *e = &g_edicts[i];
			char nm[64];
			int n = 0;
			if (!e->inuse || !e->client || e->client->resp.team == NOTEAM)
				continue;
			for (const char *s = e->client->pers.netname; *s && n < (int)sizeof(nm) - 1; s++)
				if (*s != ',' && *s != '"' && *s != '\n' && *s != '\r')
					nm[n++] = *s;
			nm[n] = 0;
			tele_row("player", i - 1, -1, "", e->is_bot ? "bot" : "human", nm, e->client->resp.team, e->health);
		}
	}
	else if (what == TELE_END)
	{
		tele.round++;
		tele.lights_f = tele.action_f = -1;
		fflush(tele.fp);
	}
}

#ifndef NO_BOTS
// The enemy a human's shot is meant for: the living enemy in sight nearest the fire direction, within 30 degrees
static edict_t *tele_aim_target(edict_t *ent, const vec3_t eye, const vec3_t fwd)
{
	edict_t *best = NULL;
	float best_dot = cosf(DEG2RAD(30.f));
	for (int i = 1; i <= game.maxclients; i++)
	{
		edict_t *e = &g_edicts[i];
		vec3_t mid, to;
		if (e == ent || !e->inuse || !e->client || !IS_ALIVE(e) || e->solid == SOLID_NOT || (teamplay->value && OnSameTeam(ent, e)))
			continue;
		VectorCopy(e->s.origin, mid);
		mid[2] += e->maxs[2] == CROUCHING_MAXS2 ? -4.f : 4.f;
		VectorSubtract(mid, eye, to);
		if (VectorNormalize(to) < 1.f)
			continue;
		float dot = DotProduct(fwd, to);
		if (dot <= best_dot)
			continue;
		trace_t tr = gi.trace(eye, NULL, NULL, mid, ent, MASK_SHOT);
		if (tr.fraction < 1.f && tr.ent != e)
		{
			mid[2] = e->s.origin[2] + e->viewheight;
			tr = gi.trace(eye, NULL, NULL, mid, ent, MASK_SHOT);
			if (tr.fraction < 1.f && tr.ent != e)
				continue;
		}
		best_dot = dot;
		best = e;
	}
	return best;
}

// bot_tele_aim: where the fire direction (view + kick, before the server's spread) crosses the vertical plane through the
// target's origin square to the line of sight. val: dh lat zrel yerr perr k tducked tground tvx tvy tvz dz sspeed sducked
// sground sladder tbot, then the bot's aim state (BOTLIB_AIM_TeleState). amount = this shot's hits, key = the last hit's location.
static void tele_aim(edict_t *ent, int mod, int slot)
{
	vec3_t ang, fwd, eye, mid, to;
	edict_t *t;
	char st[320] = "";
	int hits = 0, loc = 0;

	if (slot >= 0 && slot < MAX_CLIENTS)
	{
		if (tele.shot_mod[slot] == mod)
			hits = tele.shot_hits[slot], loc = tele.shot_loc[slot];
		tele.shot_hits[slot] = tele.shot_loc[slot] = 0;
		tele.shot_mod[slot] = mod;
	}
	VectorAdd(ent->client->v_angle, ent->client->kick_angles, ang);
	AngleVectors(ang, fwd, NULL, NULL);
	VectorCopy(ent->s.origin, eye);
	eye[2] += ent->viewheight;
	t = ent->is_bot ? ent->enemy : NULL;
	if (t && (!t->inuse || !t->client || !IS_ALIVE(t)))
		t = NULL;
	if (!t && ent->is_bot && ent->bot.aim.percept_enemy && ent->bot.aim.percept_enemy->inuse && IS_ALIVE(ent->bot.aim.percept_enemy))
		t = ent->bot.aim.percept_enemy;
	if (!t && !ent->is_bot)
		t = tele_aim_target(ent, eye, fwd);
	if (!t || !t->client)
		return;

	float rx = t->s.origin[0] - eye[0], ry = t->s.origin[1] - eye[1], dh = sqrtf(rx * rx + ry * ry);
	if (dh < 1.f)
		return;
	float ux = rx / dh, uy = ry / dh;
	float along = fwd[0] * ux + fwd[1] * uy, lat = 9999.f, zrel = 9999.f;
	if (along > 0.05f)
	{
		float s = dh / along;
		float px = eye[0] + fwd[0] * s - t->s.origin[0], py = eye[1] + fwd[1] * s - t->s.origin[1];
		lat = uy * px - ux * py;	// + = to the shooter's right
		zrel = eye[2] + fwd[2] * s - t->s.origin[2];
	}
	VectorCopy(t->s.origin, mid);
	mid[2] += t->maxs[2] == CROUCHING_MAXS2 ? -4.f : 4.f;
	VectorSubtract(mid, eye, to);
	vec3_t at;
	vectoangles(to, at);
	float fy = anglemod(ang[YAW]), fp = anglemod(ang[PITCH]), ty = anglemod(at[YAW]), tp = anglemod(at[PITCH]);
	float yerr = anglemod(fy - ty + 180.f) - 180.f, perr = anglemod(fp - tp + 180.f) - 180.f;
	if (ent->is_bot)
		BOTLIB_AIM_TeleState(ent, t, st, sizeof(st));
	tele_row("aim", slot, tele_slot(t), tele_weapon(mod), hits ? tele_loc(loc) : "",
		va("%.0f %.1f %.1f %.2f %.2f %d %d %d %.0f %.0f %.0f %.0f %.0f %d %d %d %d %s", dh, lat, zrel, yerr, perr,
			ent->client->machinegun_shots, t->maxs[2] == CROUCHING_MAXS2 ? 1 : 0, t->groundentity ? 1 : 0,
			t->velocity[0], t->velocity[1], t->velocity[2], t->s.origin[2] - ent->s.origin[2],
			sqrtf(ent->velocity[0] * ent->velocity[0] + ent->velocity[1] * ent->velocity[1]),
			(ent->client->ps.pmove.pm_flags & PMF_DUCKED) ? 1 : 0, ent->groundentity ? 1 : 0, OnLadder(ent) ? 1 : 0,
			t->is_bot ? 1 : 0, st), hits, ent->health);
}
#endif

void TELE_Shot(edict_t *ent, int mod)
{
	int pellets = 1;
	if (!ent->client || !tele_on())
		return;
	if (mod == MOD_M3)
		pellets = 12;
	else if (mod == MOD_HC)
		pellets = ent->client->pers.hc_mode ? 17 : 34;
	qboolean silenced = INV_AMMO(ent, SIL_NUM) && (mod == MOD_MK23 || mod == MOD_MP5 || mod == MOD_SNIPER || mod == MOD_DUAL);
	tele_row("shot", tele_slot(ent), ent->is_bot ? tele_slot(ent->enemy) : -1, tele_weapon(mod),
		silenced ? "silenced" : "", "", pellets, ent->health);
#ifndef NO_BOTS
	if (ent->is_bot)
		DLOG(BOTLIB_DLogShot(ent));
	if (bot_tele_aim && bot_tele_aim->value && mod != MOD_KNIFE && mod != MOD_KNIFE_THROWN)
		tele_aim(ent, mod, tele_slot(ent));
#endif
}

void TELE_Hit(edict_t *attacker, edict_t *targ, int mod, int loc, int damage, int hp, qboolean instant)
{
	if (!tele_on())
		return;
	tele_row("hit", tele_slot(attacker), tele_slot(targ), tele_weapon(mod), tele_loc(loc), instant ? "instant" : "bleed", damage, hp);
	int a = tele_slot(attacker);
	if (a >= 0 && a < MAX_CLIENTS)
	{
		if (tele.shot_mod[a] != mod)
			tele.shot_hits[a] = 0, tele.shot_mod[a] = mod;
		tele.shot_hits[a]++;
		tele.shot_loc[a] = loc;
	}
}

void TELE_Dmg(edict_t *targ, edict_t *attacker, int mod, const char *cause, int amount, int hp)
{
	if (amount <= 0 || hp <= 0 || !tele_on())
		return;
	if (amount > hp)
		amount = hp;
	tele_row("dmg", tele_slot(targ), attacker == targ ? -1 : tele_slot(attacker), tele_weapon(mod), cause, "", amount, hp);
}

void TELE_Death(edict_t *targ, edict_t *attacker, int mod, int loc)
{
	if (!tele_on())
		return;
	tele_row("death", tele_slot(targ), attacker == targ ? -1 : tele_slot(attacker), tele_weapon(mod),
		loc ? tele_loc(loc) : "", "", 0, 0);
}

// A reload or a bandage starting, for people and bots alike: the weapon in hand, its rounds (a reload) or the health still to
// bleed away (a bandage), and "legs" / "bleed" / "legs+bleed" / "-" for the state it starts in
void TELE_State(edict_t *ent, const char *what)
{
	gclient_t *cl = ent ? ent->client : NULL;
	int slot = tele_slot(ent), rounds = -1;
	const char *w = "none";

	if (!cl || slot < 0 || !tele_on())
		return;
	if (cl->weapon)
	{
		switch (cl->weapon->typeNum)
		{
		case MK23_NUM: w = "mk23"; rounds = cl->mk23_rds; break;
		case DUAL_NUM: w = "dual"; rounds = cl->dual_rds; break;
		case MP5_NUM: w = "mp5"; rounds = cl->mp5_rds; break;
		case M4_NUM: w = "m4"; rounds = cl->m4_rds; break;
		case M3_NUM: w = "m3"; rounds = cl->shot_rds; break;
		case HC_NUM: w = "hc"; rounds = cl->cannon_rds; break;
		case SNIPER_NUM: w = "sniper"; rounds = cl->sniper_rds; break;
		case KNIFE_NUM: w = "knife"; break;
		case GRENADE_NUM: w = "grenade"; break;
		}
	}
	if (!strcmp(what, "bandage"))
		rounds = (cl->bleeding + cl->bleed_remain + BLEED_TIME - 1) / BLEED_TIME;
	tele_row("state", slot, -1, w, what, cl->leg_damage ? (cl->bleeding ? "legs+bleed" : "legs") : cl->bleeding ? "bleed" : "-",
		rounds, ent->health);
}

#ifndef NO_BOTS
// bot_tele_aim 2: one 'wpn' row per bot per recorded frame while alive in a round: the gun in hand, the weapon state (key), its
// rounds (amount) and "rounds spare-mags fov pull held seen enemy-dist" (val; pull = the bot wanted the trigger, held = bot_dryfire
// took it away). Bots' demo rows carry no playerstate, so this is the bots' side of people's ammo / weaponstate / fov columns.
void TELE_Weapon(edict_t *self, int pull, int held)
{
	static int last_f[MAX_CLIENTS];
	static const char *const ws_name[] = { "ready", "activating", "dropping", "firing", "lastround", "reloading", "bursting", "busy", "bandaging" };
	gclient_t *cl = self ? self->client : NULL;
	int slot = tele_slot(self), rounds = -1, f;
	const char *w = "none";

	if (!cl || slot < 0 || slot >= MAX_CLIENTS || !bot_tele_aim || !((int)bot_tele_aim->value & 2) || self->deadflag != DEAD_NO ||
		cl->resp.team == NOTEAM || tele.action_f < 0 || !tele_on())
		return;
	f = tele_frame();
	if (last_f[slot] == f + 1)
		return;
	last_f[slot] = f + 1;
	if (cl->weapon)
	{
		switch (cl->weapon->typeNum)
		{
		case MK23_NUM: w = "mk23"; rounds = cl->mk23_rds; break;
		case DUAL_NUM: w = "dual"; rounds = cl->dual_rds; break;
		case MP5_NUM: w = "mp5"; rounds = cl->mp5_rds; break;
		case M4_NUM: w = "m4"; rounds = cl->m4_rds; break;
		case M3_NUM: w = "m3"; rounds = cl->shot_rds; break;
		case HC_NUM: w = "hc"; rounds = cl->cannon_rds; break;
		case SNIPER_NUM: w = "sniper"; rounds = cl->sniper_rds; break;
		case KNIFE_NUM: w = "knife"; break;
		case GRENADE_NUM: w = "grenade"; break;
		}
	}
	int clips = (cl->weapon && cl->weapon->ammo) ? cl->inventory[ITEM_INDEX(FindItem(cl->weapon->ammo))] : -1;
	int ws = (int)cl->weaponstate;
	tele_row("wpn", slot, tele_slot(self->enemy), w, (ws >= 0 && ws <= WEAPON_BANDAGING) ? ws_name[ws] : "other",
		va("%d %d %d %d %d %d %.0f", rounds, clips, (int)cl->ps.fov, pull, held, self->bot.see_enemies ? 1 : 0,
			self->enemy ? self->bot.enemy_dist : -1.f), rounds, self->health);
}

static void tele_set(edict_t *self, int slot, int field, const char *val)
{
	const char *old = tele.last[slot][field];
	if (old == val || (old && !strcmp(old, val)))
		return;
	tele.last[slot][field] = val;
	tele_row("decision", slot, tele_slot(self->enemy), "", tele_field[field], val, 0, self->health);
}

// A MOVE-state stall that ended ago frames back (bot_stalllog)
void TELE_Stall(edict_t *self, const char *cause, const char *mode, int frames, int ago)
{
	int slot = tele_slot(self);

	if (slot < 0 || slot >= MAX_CLIENTS || !tele_on())
		return;
	tele_row_at(tele_frame() - ago - frames, "stall", slot, -1, "", cause, mode, frames, self->health);
}

void TELE_BotState(edict_t *self, const char *fire_why)
{
	static const char *const move_name[] = { "none", "nav", "nav", "move", "wander", "stand", "flee", "cover" };
	bot_aim_state_t *a = &self->bot.aim;
	int slot = tele_slot(self), target;

	if (slot < 0 || slot >= MAX_CLIENTS || !tele_on())
		return;
	target = tele_slot(self->enemy);
	if (target != tele.last_target[slot])
	{
		tele.last_target[slot] = target;
		tele_row("decision", slot, target, "", "target", va("%d", target), 0, self->health);
	}
	tele_set(self, slot, 0, a->role ? BOTLIB_TAC_RoleName(a->role) : "none");
	tele_set(self, slot, 1, (unsigned)self->bot.tele_goal < sizeof(tele_goal_name) / sizeof(tele_goal_name[0]) ? tele_goal_name[self->bot.tele_goal] : "legacy");
	tele_set(self, slot, 2, BOTLIB_ModeName(self));
	tele_set(self, slot, 3, (unsigned)self->bot.state < sizeof(move_name) / sizeof(move_name[0]) ? move_name[self->bot.state] : "none");
	tele_set(self, slot, 4, a->engaged ? (fire_why && strcmp(fire_why, "uncalled") ? fire_why : "no-sight") : "idle");
	tele_set(self, slot, 5, a->engaged ? BOTLIB_AIM_DodgeName(self) : "none");
	tele_set(self, slot, 6, BOTLIB_FightSenseName(self));
	// bot_tele_blind: on "idle" and "no-sight", why an enemy in front is not the target; "-" in every other aim state
	if (bot_tele_blind && bot_tele_blind->value)
		tele_set(self, slot, 7, !a->engaged || !fire_why || !strcmp(fire_why, "uncalled") ? BOTLIB_BlindWhy(self) : "-");
	// bot_linger 1: the drawn lane's state (botlib_modeldir.c)
	const char *lane = BOTLIB_ModelLaneState(self);
	if (lane)
		tele_set(self, slot, 8, lane);
}

// bot_tele_own (v67real): which code owned a bot's view and movement on each sample. The bot code names the owner of each part as
// it writes it (TELE_Own, static strings); TELE_OwnFlush, after the last writer and before ClientThink, writes an 'own' row per
// field that changed since the last row (key = field, val = owner), so the rows join the extract on (frame, slot) and are carried
// forward. Fields: vown who owned the yaw step (head / its vetoes / the filter's paths), vmech how the yaw step was made (head draw,
// filter turn, clone snap, rest, dead band; in a fight the aim spring, fight step, clone jump), vsrc the look target's source,
// pown the pitch, mown the movement layer that wrote the move (arbiter branches), mmod a later layer that changed it (guards,
// persona pace, stuck watchdog), mcmd the command-level writers (strafe-jump executor, fight-move command), mvtag what the mover did,
// mjump (bot_jsrc 1) which stage set a ground take-off and on what link, mreq (bot_fdodge, bot_fstop) the leg or stop they ask for
static const char *const tele_own_field[TOWN_NUM] = { "vown", "vmech", "vsrc", "pown", "mown", "mmod", "mcmd", "mvtag", "mjump", "mreq" };

qboolean TELE_OwnOn(void)
{
	return bot_tele_own && (bot_tele_own->value || bot_tele_why->value) && bot_telemetry && bot_telemetry->value;
}

const char *TELE_OwnLast(edict_t *self, int field)	// the owner last written for a field (bot_mvh 16 diagnostics)
{
	const int slot = tele_slot(self);
	if (slot < 0 || slot >= MAX_CLIENTS || field < 0 || field >= TOWN_NUM || !tele.own_last[slot][field])
		return "-";
	return tele.own_last[slot][field];
}

qboolean TELE_OwnSplit(void)	// bot_tele_own 2: the guard stage's owner by function
{
	return bot_tele_own && ((int)bot_tele_own->value & 2);
}

void TELE_Own(edict_t *self, int field, const char *val)
{
	int slot = tele_slot(self);
	if (slot < 0 || slot >= MAX_CLIENTS || field < 0 || field >= TOWN_NUM || !TELE_OwnOn())
		return;
	tele.own_cur[slot][field] = val;
}

void TELE_OwnFlush(edict_t *self)
{
	int slot = tele_slot(self);
	if (slot < 0 || slot >= MAX_CLIENTS || !TELE_OwnOn() || !self->client || self->deadflag != DEAD_NO || self->health <= 0 ||
		level.intermission_framenum || !tele_on())
		return;
	const qboolean vsrc_only = ((int)bot_tele_own->value & 4) != 0;	// the look target's source alone, the other fields are many more bytes
	for (int k = 0; k < TOWN_NUM; k++)
	{
		const char *v = tele.own_cur[slot][k] ? tele.own_cur[slot][k] : "-";
		const char *old = tele.own_last[slot][k];
		tele.own_cur[slot][k] = NULL;
		if (old == v || (old && !strcmp(old, v)))
			continue;
		tele.own_last[slot][k] = v;
		if (!bot_tele_own->value || (vsrc_only && k != TOWN_VSRC))
			continue;
		tele_row("own", slot, -1, "", tele_own_field[k], v, 0, self->health);
	}
}

// bot_tele_why (botlib_dlog.c): one row of the decision log. The level's first says the format's version and the topics
void TELE_Why(edict_t *self, int other, const char *topic, const char *val, int held)
{
	const int slot = tele_slot(self);
	if (slot < 0 || !tele_on())
		return;
	if (!tele.why_open)
	{
		tele.why_open = true;
		tele_row("why", -1, -1, "", "log", "1|goal enemy hear shot move jump gun heal link", 0, 0);
	}
	tele_row("why", slot, other, "", topic, val, held, self->health);
}
#endif
