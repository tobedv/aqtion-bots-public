// Hooks for servers that a website starts for its visitors.
// Each is off by default or only acts on input batch servers never see.
#include "g_local.h"
#include "g_portal.h"
#include <time.h>

// Humans count while they are in game, and while they are still connected but loading the next map
// (pers.connected, edict not yet in use; auto_join 1 has restored their team by then). Bots only count
// in game; SpawnEntities disconnects them on a map change.
void Portal_Count(portal_count_t *pc)
{
	memset(pc, 0, sizeof(*pc));
	for (int i = 0; i < game.maxclients; i++) {
		const edict_t *ent = &g_edicts[1 + i];
		const gclient_t *cl = &game.clients[i];
		int team;
		if (ent->inuse && ent->client) {
			if (ent->client->pers.mvdspec)
				continue;
			team = ent->client->resp.team;
			if (team < NOTEAM || team >= TEAM_TOP)
				team = NOTEAM;
			pc->clients++;
			if (ent->is_bot)
				pc->bots[team]++;
			else
				pc->humans[team]++;
		} else if (cl->pers.connected && !cl->pers.mvdspec) {
			team = cl->resp.team;
			if (team < NOTEAM || team >= TEAM_TOP)
				team = NOTEAM;
			pc->clients++;
			pc->humans[team]++;
		}
	}
}

// sv_portalstate 1: one line each time the humans or bots per team change, so a launcher reading stdout
// knows who is on: PORTALSTATE t1h=<humans> t1b=<bots> t2h= t2b= sh=<humans on no team>
void Portal_RunFrame(void)
{
	static int last[5] = { -1, -1, -1, -1, -1 };
	portal_count_t pc;
	int now[5];

	if (!sv_portalstate->value)
		return;
	Portal_Count(&pc);
	now[0] = pc.humans[TEAM1];
	now[1] = pc.bots[TEAM1];
	now[2] = pc.humans[TEAM2];
	now[3] = pc.bots[TEAM2];
	now[4] = pc.humans[NOTEAM];
	if (!memcmp(now, last, sizeof(now)))
		return;
	memcpy(last, now, sizeof(last));
	gi.dprintf("PORTALSTATE t1h=%d t1b=%d t2h=%d t2b=%d sh=%d\n", now[0], now[1], now[2], now[3], now[4]);
}

// sv_portalstate 1: the scoreboard for the launcher, one line per player whose frags or deaths changed, checked
// once a second: PORTALSCORE <frags> <deaths> "<name>". Nobody starts above 0 0, so a fresh player prints nothing.
void Portal_Scores(void)
{
	static int last[MAX_CLIENTS][2];
	static int next;

	if (!sv_portalstate->value)
		return;
	// level.framenum restarts on a map change
	if (level.framenum < next && next - level.framenum <= HZ)
		return;
	next = level.framenum + HZ;
	for (int i = 0; i < game.maxclients && i < MAX_CLIENTS; i++) {
		const edict_t *ent = &g_edicts[1 + i];
		int frags = 0, deaths = 0;
		if (ent->inuse && ent->client && !ent->client->pers.mvdspec) {
			frags = ent->client->resp.score;
			deaths = ent->client->resp.deaths;
		}
		if (frags == last[i][0] && deaths == last[i][1])
			continue;
		last[i][0] = frags;
		last[i][1] = deaths;
		if (ent->inuse && ent->client)
			gi.dprintf("PORTALSCORE %d %d \"%s\"\n", frags, deaths, ent->client->pers.netname);
	}
}

// sv_portalwait N > 0: a server nobody has played on yet starts no round and keeps its map clock at zero, bots
// waiting on their teams, until the first human joins a team, or has been in the game for N seconds without
// one (so a spectator still gets a game). A human still loading the map does not start the count. It prints
// PORTALSTART once and never waits again in this process.
qboolean Portal_Waiting(void)
{
	static qboolean started = false;
	static int first_human = -1;
	int humans = 0, teamed = 0;

	if (started || sv_portalwait->value <= 0)
		return false;
	for (int i = 0; i < game.maxclients; i++) {
		const edict_t *ent = &g_edicts[1 + i];
		if (!ent->inuse || !ent->client || ent->is_bot || ent->client->pers.mvdspec)
			continue;
		humans++;
		if (ent->client->resp.team != NOTEAM)
			teamed++;
	}
	if (!humans) {
		first_human = -1;
		return true;
	}
	if (first_human < 0)
		first_human = level.realFramenum;
	if (!teamed && level.realFramenum - first_human < (int)(sv_portalwait->value * HZ))
		return true;
	started = true;
	gi.dprintf("PORTALSTART %s\n", teamed ? "team" : "spectator");
	return false;
}

// sv_portalstate 1: the round as it is fought, for a launcher's live scoreboard. Checked every frame, printed
// only on a change:
//   PORTALROUND 1 <seconds>   a round started; <seconds> is roundtimelimit (0 = none)
//   PORTALROUND 0             it ended
//   PORTALLIFE <0|1> "<name>" a player on a team came alive (1) or died or left (0)
// A new map starts everyone at 0 again without a line; a '"' in a name prints as "'".
void Portal_Life(void)
{
	static byte alive[MAX_CLIENTS];
	static int going = 0, last_frame = -1;

	if (!sv_portalstate->value)
		return;
	if (level.realFramenum < last_frame) {
		memset(alive, 0, sizeof(alive));
		going = 0;
	}
	last_frame = level.realFramenum;
	if ((team_round_going != 0) != going) {
		going = team_round_going != 0;
		if (going)
			gi.dprintf("PORTALROUND 1 %d\n", (int)(roundtimelimit->value * 60));
		else
			gi.dprintf("PORTALROUND 0\n");
	}
	for (int i = 0; i < game.maxclients && i < MAX_CLIENTS; i++) {
		const edict_t *ent = &g_edicts[1 + i];
		char name[32];
		byte now = ent->inuse && ent->client && !ent->client->pers.mvdspec
			&& ent->client->resp.team != NOTEAM && IS_ALIVE(ent) && ent->health > 0;
		if (now == alive[i])
			continue;
		alive[i] = now;
		// a slot that emptied has no name left: the launcher drops the player on its disconnect line
		if (!ent->inuse || !ent->client)
			continue;
		Q_strlcpy(name, ent->client->pers.netname, sizeof(name));
		for (char *c = name; *c; c++)
			if (*c == '"')
				*c = '\'';
		gi.dprintf("PORTALLIFE %d \"%s\"\n", now, name);
	}
}

void Portal_SetExitReason(const char *reason)
{
	level.exit_reason = reason;
}

// sv_matchexit N: the server plays N maps. When the Nth ends, the intermission shows for 5 s (less if the
// server is empty or a player skips it), then the process quits with exit code 0 instead of loading the
// next map. Returns true from then on, so the caller skips ExitLevel's map change. Earlier maps end as usual
// and the rotation goes on. A new map is seen by the level's frame counter starting over.
qboolean Portal_MatchExitFrame(void)
{
	static qboolean quitting = false;
	static int maps = 0, last_frame = -1;

	if (quitting)
		return true;
	if (last_frame < 0 || level.realFramenum < last_frame)
		maps++;
	last_frame = level.realFramenum;
	if (!sv_matchexit->value || !level.intermission_framenum)
		return false;
	if (maps < (int)sv_matchexit->value)
		return false;
	if (!level.intermission_exit && level.realFramenum < level.intermission_framenum + 5 * HZ)
		return false;
	quitting = true;
	gi.dprintf("MATCHEXIT %s\n", level.exit_reason ? level.exit_reason : "mapend");
	gi.AddCommandString("quit \"match over\"\n");
	return true;
}

// sv holdname <join code> <name in hex>: from now on only who comes with that code carries the name. A player can have
// several codes in one game, one for each time they joined.
#define HELD_NAMES 128
static struct {
	char code[AQTOKEN_MAX + 1];
	char name[sizeof(((gclient_t *)0)->pers.netname)];
} held[HELD_NAMES];
static int held_next;
static const char *bot_coming; // the name of a bot that is joining just now

// Is it somebody else's? A name is held for a code, or another player carries it. A bot's name is the bot's alone: a
// player of that name with a code is told from it by the number, and the site knows them by the code.
static qboolean Portal_NameTaken(edict_t *ent, const char *name, const char *code)
{
	qboolean taken = false;

	if (bot_coming && Portal_SameName(bot_coming, name))
		return true;
	for (int i = 1; i <= game.maxclients; i++) {
		edict_t *other = &g_edicts[i];
		if (other->inuse && other->client && other->is_bot && Portal_SameName(other->client->pers.netname, name))
			return true;
	}
	for (int i = 0; i < HELD_NAMES; i++) {
		if (!held[i].code[0] || !Portal_SameName(held[i].name, name))
			continue;
		if (!Q_stricmp(held[i].code, code))
			return false;
		taken = true;
	}
	for (int i = 1; i <= game.maxclients && !taken; i++) {
		edict_t *other = &g_edicts[i];
		taken = other != ent && other->inuse && other->client && Portal_SameName(other->client->pers.netname, name);
	}
	return taken;
}

// Whoever carries this name and may not lets go of it
static void Portal_FreeName(const char *name)
{
	for (int i = 1; i <= game.maxclients; i++) {
		edict_t *ent = &g_edicts[i];
		if (ent->inuse && ent->client && ent->client->pers.connected && !ent->is_bot &&
			Portal_SameName(ent->client->pers.netname, name))
			ClientUserinfoChanged(ent, ent->client->pers.userinfo);
	}
}

// Gives a player who comes with somebody else's name a number behind it, in the userinfo itself: the engine reads the
// name from there too. Only on the portal's servers, which are the ones with held names.
void Portal_HoldName(edict_t *ent, char *userinfo)
{
	char name[sizeof(ent->client->pers.netname)], code[AQTOKEN_MAX + 1], other[sizeof(name)];
	const char *tok;

	if (!held[0].code[0])
		return;
	Q_strlcpy(name, Info_ValueForKey(userinfo, "name"), sizeof(name));
	if (ent->is_bot) {
		// before the log hears that the bot has connected: it goes by names
		bot_coming = name;
		Portal_FreeName(name);
		bot_coming = NULL;
		return;
	}
	tok = Info_ValueForKey(userinfo, "aqtoken");
	Q_strlcpy(code, Portal_TokenValid(tok) ? tok : "", sizeof(code));
	if (!name[0] || !Portal_NameTaken(ent, name, code))
		return;
	for (int n = 2; n < 100; n++) {
		const char *end = va("(%d)", n);
		Q_strlcpy(other, name, sizeof(other) - strlen(end));
		Q_strlcat(other, end, sizeof(other));
		if (!Portal_NameTaken(ent, other, code))
			break;
	}
	Info_SetValueForKey(userinfo, "name", other);
}

static void Portal_HoldName_f(void)
{
	const char *code = gi.argv(2);
	char name[sizeof(held[0].name)];
	int i;

	if (gi.argc() != 4 || !Portal_TokenValid(code) || !Portal_Unhex(name, sizeof(name), gi.argv(3))) {
		gi.cprintf(NULL, PRINT_HIGH, "Usage: sv holdname <code> <name in hex>\n");
		return;
	}
	for (i = 0; i < HELD_NAMES && Q_stricmp(held[i].code, code); i++)
		;
	if (i == HELD_NAMES) {
		i = held_next;
		held_next = (held_next + 1) % HELD_NAMES;
	}
	Q_strlcpy(held[i].code, code, sizeof(held[i].code));
	Q_strlcpy(held[i].name, name, sizeof(held[i].name));
	Portal_FreeName(name);
}

// A client's userinfo key aqtoken, 4-16 characters of [A-Za-z0-9], prints
// AQTOKEN <clientnum> "<netname>" <token>
// once each time it changes (connect included). Bots and invalid values print nothing.
void Portal_UserinfoToken(edict_t *ent, const char *userinfo)
{
	gclient_t *cl = ent->client;
	const char *tok;
	char name[sizeof(cl->pers.netname)];

	if (!cl || ent->is_bot)
		return;
	tok = Info_ValueForKey(userinfo, "aqtoken");
	if (!Portal_TokenValid(tok)) {
		cl->pers.aqtoken[0] = 0;
		return;
	}
	if (!strcmp(tok, cl->pers.aqtoken))
		return;
	Q_strlcpy(cl->pers.aqtoken, tok, sizeof(cl->pers.aqtoken));
	Q_strlcpy(name, cl->pers.netname, sizeof(name));
	for (char *c = name; *c; c++)
		if (*c == '"')
			*c = '\'';
	gi.dprintf("AQTOKEN %d \"%s\" %s\n", (int)(ent - g_edicts - 1), name, cl->pers.aqtoken);
}

// !report: a player says that something is wrong. The server's console gets, in one go and in this order,
//   PORTALREPORTBOT <n> <key=value ...> "<name>" "<its enemy>"      one line a bot in the game
//   PORTALREPORT <n> <time> <key=value ...> "<watching>" "<in front>" "<name>" "<words>"
// n counts the reports of this process, time is the clock's (seconds since 1970). Player text is cleaned by Portal_Clean,
// so it is always one line and never holds a '"'. Everything here only reads the game.
//   PORTALREPORT: f, t the recording's frame and second; r, rt round and seconds into it (the telemetry's own); map; v the
//     build; team (0 = none); st alive|dead|spec; slot; pos x,y,z; ang pitch,yaw; hp; ping; lag the longest wait between two
//     frames in the last ten seconds, ms; off the degrees between the view and the player in front. That one is the player
//     in a clear line nearest to the middle of the screen, 45 degrees at most.
//   PORTALREPORTBOT: slot; team; up 1|0; pos; ang; v speed over ground and up; hp; bl bleeding (and l with a hurt leg); gun
//     with rounds/spare magazines; ws weapon state; on ground|ladder|water|air; st the bot's state; node from>to>goal; link
//     the way it is on; lt seconds on it; gt seconds since it last got nearer to its end; near seconds spent within 64
//     units; en its enemy's slot (-1), vis whether that one is in a clear line, see what the bot itself holds; ed the
//     distance; fall damage@seconds ago, or -.
#define REPORT_GAP_S	5		// a player's reports: this far apart at least
#define REPORT_MAX		20		// and this many on a map
#define REPORT_ALL		200		// everybody's together
#define HINT_FIRST_S	8		// the map's own text at a join has gone by then
#define HINT_MENU_S		30		// somebody still in the menu hears it then
#define HINT_MORE		4

static struct {
	int cur, next, link_f, gain_f, near_f, fall_f, fall;
	float best;
	vec3_t at;
} trk[MAX_CLIENTS];
// who has reported, for a player who leaves and comes back
static struct { char ip[64], name[16]; int n; } reporter[32];
static int reports;		// everybody's on this map
static int frame_ms[10], frame_s[10];

// Not the time of day: frames are measured with it
static double Portal_Clock(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec * 1e-9;
}

// processor time of this thread: a wait for the next frame does not count, nor does another program on the machine
static double Portal_Work(void)
{
#ifdef CLOCK_THREAD_CPUTIME_ID
	struct timespec ts;
	if (!clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts))
		return ts.tv_sec + ts.tv_nsec * 1e-9;
#endif
	return 0;
}

static float Portal_Ago(int f)
{
	return (level.realFramenum - f) * FRAMETIME;
}

void Portal_Fall(edict_t *ent, int damage)
{
	int i = ent - g_edicts - 1;
	if (i >= 0 && i < MAX_CLIENTS) {
		trk[i].fall = damage;
		trk[i].fall_f = level.realFramenum;
	}
}

static qboolean Portal_InFight(const edict_t *ent)
{
	return ent->client->resp.team != NOTEAM && IS_ALIVE(ent) && (team_round_going || lights_camera_action);
}

static qboolean Portal_Clear(edict_t *from, const vec3_t eye, edict_t *to)
{
	vec3_t at;
	VectorCopy(to->s.origin, at);
	at[2] += to->viewheight;
	trace_t tr = gi.trace(eye, NULL, NULL, at, from, MASK_SHOT);
	if (tr.fraction == 1.f || tr.ent == to)
		return true;
	tr = gi.trace(eye, NULL, NULL, to->s.origin, from, MASK_SHOT);
	return tr.fraction == 1.f || tr.ent == to;
}

#ifndef NO_BOTS
static const char *const ws_name[] = { "ready", "activating", "dropping", "firing", "lastround", "reloading", "bursting", "busy", "bandaging" };
static const char *const move_name[] = { "none", "nav", "nav", "move", "wander", "stand", "flee", "cover" };
static const char *const link_name[] = { "none", "move", "jumppad", "ladder", "water", "crouch", "boxjump", "poi", "lookat", "step", "jump",
	"drop", "crouchdrop", "unsafedrop", "ladderup", "ladderdown", "door", "platform", "teleporter" };
#define NAME_OF(names, n) ((unsigned)(n) < sizeof(names) / sizeof(names[0]) ? names[n] : "other")

static const char *Portal_Gun(const gclient_t *cl, int *rounds, int *spare)
{
	*rounds = *spare = -1;
	if (!cl->weapon)
		return "none";
	if (cl->weapon->ammo)
		*spare = cl->inventory[ITEM_INDEX(FindItem(cl->weapon->ammo))];
	switch (cl->weapon->typeNum) {
	case MK23_NUM: *rounds = cl->mk23_rds; return "mk23";
	case DUAL_NUM: *rounds = cl->dual_rds; return "dual";
	case MP5_NUM: *rounds = cl->mp5_rds; return "mp5";
	case M4_NUM: *rounds = cl->m4_rds; return "m4";
	case M3_NUM: *rounds = cl->shot_rds; return "m3";
	case HC_NUM: *rounds = cl->cannon_rds; return "hc";
	case SNIPER_NUM: *rounds = cl->sniper_rds; return "sniper";
	case KNIFE_NUM: return "knife";
	case GRENADE_NUM: return "grenade";
	}
	return "none";
}

static const char *Portal_Link(int from, int to)
{
	if (from >= 0 && from < numnodes && to >= 0 && to < numnodes)
		for (int l = 0; l < nodes[from].num_links && l < MAXLINKS; l++)
			if (nodes[from].links[l].targetNode == to)
				return NAME_OF(link_name, nodes[from].links[l].targetNodeType);
	return "-";
}

static float Portal_Speed(const edict_t *ent)
{
	return sqrtf(ent->velocity[0] * ent->velocity[0] + ent->velocity[1] * ent->velocity[1]);
}

// A bot_tele_bot row. key = the kind of way it is on, amount = tenths of a second since it last got nearer to that way's end
// (no more than the round is old), val = x y z yaw speed upspeed from to goal g|l|w|a state weaponstate rounds spare
// bleeding(2 = a leg) sees slot:distance. The last is the nearest living enemy in a clear line within 60 degrees of its view,
// whether the bot knows of it or not; -1:-1 = none.
static void Portal_SampleBot(edict_t *ent, float round_t)
{
	const int i = ent - g_edicts - 1;
	const gclient_t *cl = ent->client;
	int rounds, spare, seen = -1;
	float near = 1e9f, tried = 0;
	vec3_t eye, fwd, to;
	const char *gun = Portal_Gun(cl, &rounds, &spare);

	VectorCopy(ent->s.origin, eye);
	eye[2] += ent->viewheight;
	AngleVectors(cl->v_angle, fwd, NULL, NULL);
	// nearest first, so that most samples cost one line
	while (seen < 0) {
		edict_t *e = NULL;
		near = 1e9f;
		for (int k = 1; k <= game.maxclients; k++) {
			edict_t *o = &g_edicts[k];
			if (o == ent || !o->inuse || !o->client || !IS_ALIVE(o) || o->client->resp.team == NOTEAM || OnSameTeam(ent, o))
				continue;
			VectorSubtract(o->s.origin, eye, to);
			const float d = VectorNormalize(to);
			if (d <= tried || d >= near || DotProduct(fwd, to) < 0.5f)
				continue;
			near = d;
			e = o;
		}
		if (!e)
			break;
		tried = near;
		if (Portal_Clear(ent, eye, e))
			seen = e - g_edicts - 1;
	}
	edict_t *en = ent->enemy && ent->enemy->inuse && ent->enemy->client ? ent->enemy : NULL;
	TELE_Sample("bot", i, en ? (int)(en - g_edicts - 1) : -1, gun, Portal_Link(ent->bot.current_node, ent->bot.next_node),
		va("%.0f %.0f %.0f %.0f %.0f %.0f %d %d %d %c %s %s %d %d %d %d %d:%.0f",
			ent->s.origin[0], ent->s.origin[1], ent->s.origin[2], cl->v_angle[YAW], Portal_Speed(ent), ent->velocity[2],
			ent->bot.current_node, ent->bot.next_node, ent->bot.goal_node,
			OnLadder(ent) ? 'l' : ent->waterlevel > 1 ? 'w' : ent->groundentity ? 'g' : 'a',
			NAME_OF(move_name, ent->bot.state), NAME_OF(ws_name, cl->weaponstate), rounds, spare,
			cl->bleeding > 0 ? (cl->leg_damage ? 2 : 1) : 0, ent->bot.see_enemies ? 1 : 0, seen, seen < 0 ? -1.f : near),
		(int)(min(Portal_Ago(trk[i].gain_f), round_t) * 10), ent->health);
}
#endif

// Follows what each bot does on its way, for a report; and tells people that they can report. A player hears it once in the
// game, out of the menu if that does not take long, then every sv_reporthint seconds, never in a fight, and no more after a report of their own.
void Portal_ReportFrame(void)
{
	static int last_frame = -1, frames, last_f = -1, waits, late;
	static double before, waited, longest, work_before, work;	// work: the most the server computed from one frame to the next, sending included
	double now = Portal_Clock();
	const double work_now = Portal_Work();
	int s = (int)((long long)now % 10), every = (int)(sv_reporthint->value * HZ);

	if (level.realFramenum < last_frame) {
		memset(trk, 0, sizeof(trk));
		memset(reporter, 0, sizeof(reporter));
		reports = 0;
		before = waited = longest = work = 0;	// a map change is no lag
		waits = late = 0;
		last_f = -1;
	}
	last_frame = level.realFramenum;
	frames++;
	if (frame_s[s] != (int)now) {
		frame_s[s] = (int)now;
		frame_ms[s] = 0;
	}
	if (before > 0) {
		const double ms = (now - before) * 1000;
		frame_ms[s] = max(frame_ms[s], (int)ms);
		waited += ms;
		longest = max(longest, ms);
		waits++;
		late += ms > 150;
		work = max(work, (work_now - work_before) * 1000);
	}
	before = now;
	work_before = work_now;

	int round;
	float round_t;
	const int f = TELE_Now(&round, &round_t);
	const qboolean sample = bot_tele_bot->value && f != last_f && f >= 0;	// once a frame of the recording
	last_f = f;
	if (sample && f > 0 && f % 100 == 0 && waits) {
		TELE_Sample("srv", -1, -1, "", "", va("%d %.1f %d %.1f", waits, waited / waits, late, work), (int)longest, 0);
		waited = longest = work = 0;
		waits = late = 0;
	}

	for (int i = 0; i < game.maxclients && i < MAX_CLIENTS; i++) {
		edict_t *ent = &g_edicts[1 + i];
		if (!ent->inuse || !ent->client || ent->client->pers.mvdspec) {
			trk[i].fall_f = 0;
			continue;
		}
#ifndef NO_BOTS
		if (ent->is_bot) {
			const int cur = ent->bot.current_node, next = ent->bot.next_node;
			vec3_t d;
			VectorSubtract(ent->s.origin, trk[i].at, d);
			if (VectorLength(d) > 64) {
				VectorCopy(ent->s.origin, trk[i].at);
				trk[i].near_f = level.realFramenum;
			}
			if (cur != trk[i].cur || next != trk[i].next) {
				trk[i].cur = cur;
				trk[i].next = next;
				trk[i].link_f = trk[i].gain_f = level.realFramenum;
				trk[i].best = 1e9f;
			}
			if (next >= 0 && next < numnodes) {
				float left = VectorDistance(ent->s.origin, nodes[next].origin);
				if (left < trk[i].best - 8) {
					trk[i].best = left;
					trk[i].gain_f = level.realFramenum;
				}
			}
			// spread over the frames
			if (sample && f % 5 == i % 5 && round_t >= 0 && ent->client->resp.team != NOTEAM && IS_ALIVE(ent))
				Portal_SampleBot(ent, round_t);
			continue;
		}
#endif
		if (sample && f % 50 == i % 50)
			TELE_Sample("ping", i, -1, "", ent->client->resp.team == NOTEAM ? "spec" : IS_ALIVE(ent) ? "alive" : "dead", "", ent->client->ping, 0);
		client_persistant_t *p = &ent->client->pers;
		if (!p->hint_at)
			p->hint_at = frames;
		const int wait = frames - p->hint_at;
		if (every <= 0 || p->report_at || p->hint_n > HINT_MORE || level.intermission_framenum || Portal_InFight(ent) ||
			wait < (p->hint_n ? every : HINT_FIRST_S * HZ) ||
			(!p->hint_n && ent->client->layout == LAYOUT_MENU && wait < HINT_MENU_S * HZ))
			continue;
		p->hint_n++;
		p->hint_at = frames;
		gi.cprintf(ent, PRINT_HIGH, "See something wrong? Type !report, and a few words if you like.\n");
	}
}

#ifndef NO_BOTS
static void Portal_ReportBot(int n, edict_t *ent)
{
	const int i = ent - g_edicts - 1, cur = ent->bot.current_node, next = ent->bot.next_node;
	const gclient_t *cl = ent->client;
	edict_t *en = ent->enemy && ent->enemy->inuse && ent->enemy->client ? ent->enemy : NULL;
	char name[40], enemy[40] = "", fall[24] = "-";
	int rounds, spare;
	const char *gun = Portal_Gun(cl, &rounds, &spare);
	vec3_t eye;

	VectorCopy(ent->s.origin, eye);
	eye[2] += ent->viewheight;
	Portal_Clean(name, sizeof(name), cl->pers.netname, false);
	if (en)
		Portal_Clean(enemy, sizeof(enemy), en->client->pers.netname, false);
	if (trk[i].fall_f)
		Q_snprintf(fall, sizeof(fall), "%d@%.1f", trk[i].fall, Portal_Ago(trk[i].fall_f));
	gi.dprintf("PORTALREPORTBOT %d slot=%d team=%d up=%d pos=%.0f,%.0f,%.0f ang=%.0f,%.0f v=%.0f,%.0f hp=%d bl=%d%s gun=%s,%d/%d ws=%s on=%s st=%s "
		"node=%d>%d>%d link=%s lt=%.1f gt=%.1f near=%.1f en=%d vis=%d see=%d ed=%.0f fall=%s \"%s\" \"%s\"\n",
		n, i, cl->resp.team, IS_ALIVE(ent) ? 1 : 0, ent->s.origin[0], ent->s.origin[1], ent->s.origin[2],
		cl->v_angle[PITCH], cl->v_angle[YAW], Portal_Speed(ent), ent->velocity[2],
		ent->health, cl->bleeding > 0 ? 1 : 0, cl->leg_damage ? "l" : "", gun, rounds, spare, NAME_OF(ws_name, cl->weaponstate),
		OnLadder(ent) ? "ladder" : ent->waterlevel > 1 ? "water" : ent->groundentity ? "ground" : "air", NAME_OF(move_name, ent->bot.state),
		cur, next, ent->bot.goal_node, Portal_Link(cur, next), Portal_Ago(trk[i].link_f), Portal_Ago(trk[i].gain_f), Portal_Ago(trk[i].near_f),
		en ? (int)(en - g_edicts - 1) : -1, en && Portal_Clear(ent, eye, en) ? 1 : 0, ent->bot.see_enemies ? 1 : 0,
		en ? VectorDistance(ent->s.origin, en->s.origin) : -1.f, fall, name, enemy);
}
#endif

// text: what was typed; more: the rest when "!report" itself was the command. True when it was a report, taken or not.
qboolean Portal_Report(edict_t *ent, const char *text, const char *more)
{
	static int total;	// over all maps, so that no two reports in a log share a number
	const char *words = Portal_ReportWords(text);
	gclient_t *cl = ent->client;
	char ip[64], name[40], said[900], watch[40] = "", front[40] = "", build[32];
	int slot = 0, round, lag = 0;
	float round_t, off = -1, best = cosf(DEG2RAD(45.f));
	vec3_t eye, fwd, to;
	edict_t *watched;
	const int now = (int)time(NULL);

	if (!words || ent->is_bot || cl->pers.mvdspec)
		return false;
	if (more)
		words = more;

	Q_strlcpy(ip, cl->pers.ip, sizeof(ip));
	if (strrchr(ip, ':'))
		*strrchr(ip, ':') = 0;
	for (int i = 0; i < (int)(sizeof(reporter) / sizeof(reporter[0])); i++) {
		if (!strcmp(reporter[i].ip, ip) && !strcmp(reporter[i].name, cl->pers.netname)) {
			slot = i;
			break;
		}
		if (reporter[i].n < reporter[slot].n)
			slot = i;
	}
	if (strcmp(reporter[slot].ip, ip) || strcmp(reporter[slot].name, cl->pers.netname)) {
		Q_strlcpy(reporter[slot].ip, ip, sizeof(reporter[slot].ip));
		Q_strlcpy(reporter[slot].name, cl->pers.netname, sizeof(reporter[slot].name));
		reporter[slot].n = 0;
	}
	if (reporter[slot].n >= REPORT_MAX || reports >= REPORT_ALL) {
		gi.cprintf(ent, PRINT_HIGH, "No more reports on this map, thanks.\n");
		return true;
	}
	if (cl->pers.report_at && now - cl->pers.report_at < REPORT_GAP_S) {
		gi.cprintf(ent, PRINT_HIGH, "One report every %d seconds. Try again in a moment.\n", REPORT_GAP_S);
		return true;
	}
	reporter[slot].n++;
	cl->pers.report_at = now;
	reports++;
	total++;

	watched = cl->chase_target && cl->chase_target->inuse && cl->chase_target->client ? cl->chase_target : NULL;
	VectorCopy(ent->s.origin, eye);
	eye[2] += ent->viewheight;
	AngleVectors(cl->ps.viewangles, fwd, NULL, NULL);
	for (int i = 1; i <= game.maxclients; i++) {
		edict_t *e = &g_edicts[i];
		if (e == ent || e == watched || !e->inuse || !e->client || e->client->pers.mvdspec || e->client->resp.team == NOTEAM ||
			!IS_ALIVE(e) || e->solid == SOLID_NOT)
			continue;
		VectorSubtract(e->s.origin, eye, to);
		if (VectorNormalize(to) < 1 || DotProduct(fwd, to) <= best || !Portal_Clear(watched ? watched : ent, eye, e))
			continue;
		best = DotProduct(fwd, to);
		off = RAD2DEG(acosf(min(best, 1.f)));
		Portal_Clean(front, sizeof(front), e->client->pers.netname, false);
	}
#ifndef NO_BOTS
	for (int i = 1; i <= game.maxclients && i <= MAX_CLIENTS; i++)
		if (g_edicts[i].inuse && g_edicts[i].client && g_edicts[i].is_bot)
			Portal_ReportBot(total, &g_edicts[i]);
#endif
	const int second = (int)Portal_Clock();
	for (int i = 0; i < 10; i++)
		if (second - frame_s[i] < 10)
			lag = max(lag, frame_ms[i]);
	if (watched)
		Portal_Clean(watch, sizeof(watch), watched->client->pers.netname, false);
	Portal_Clean(name, sizeof(name), cl->pers.netname, false);
	Q_strlcpy(build, VERSION, sizeof(build));
	for (char *c = build; *c; c++)
		if (*c == ' ' || *c == '"')
			*c = '_';
	// the words, as long as a chat line can be
	char raw[256];
	Q_strlcpy(raw, words, sizeof(raw));
	size_t len = strlen(raw);
	while (len && (raw[len - 1] == ' ' || (raw[len - 1] == '"' && !more && *text == '"')))
		raw[--len] = 0;
	Portal_Clean(said, sizeof(said), raw, true);
	const int f = TELE_Now(&round, &round_t);
	gi.dprintf("PORTALREPORT %d %d f=%d t=%.1f r=%d rt=%.1f map=%s v=%s team=%d st=%s slot=%d pos=%.0f,%.0f,%.0f ang=%.0f,%.0f hp=%d ping=%d lag=%d off=%.0f \"%s\" \"%s\" \"%s\" \"%s\"\n",
		total, now, f, f * 0.1f, round, round_t, level.mapname, build, cl->resp.team,
		cl->resp.team == NOTEAM ? "spec" : IS_ALIVE(ent) ? "alive" : "dead", (int)(ent - g_edicts - 1),
		ent->s.origin[0], ent->s.origin[1], ent->s.origin[2], cl->ps.viewangles[PITCH], cl->ps.viewangles[YAW],
		ent->health, cl->ping, lag, off, watch, front, name, said);
	gi.cprintf(ent, PRINT_HIGH, "Report saved, thanks. Your nick may be named in the release notes.\n");
	return true;
}

// sv msg <text>: a plain chat line to everyone. sv center <text>: a centerprint to every human.
// Both also print to the server console.
qboolean Portal_SV_Cmds(void)
{
	const char *cmd = gi.argv(1);
	qboolean center = !Q_stricmp(cmd, "center");
	char text[MAX_STRING_CHARS];

	if (!Q_stricmp(cmd, "holdname")) {
		Portal_HoldName_f();
		return true;
	}
	if (!center && Q_stricmp(cmd, "msg"))
		return false;
	text[0] = 0;
	for (int i = 2; i < gi.argc(); i++) {
		if (i > 2)
			Q_strlcat(text, " ", sizeof(text));
		Q_strlcat(text, gi.argv(i), sizeof(text));
	}
	if (!text[0]) {
		gi.cprintf(NULL, PRINT_HIGH, "Usage: sv %s <text>\n", center ? "center" : "msg");
		return true;
	}
	if (center)
		CenterPrintAll(text);
	else
		gi.bprintf(PRINT_CHAT, "%s\n", text);
	return true;
}
