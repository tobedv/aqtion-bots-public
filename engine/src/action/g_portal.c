// Hooks for servers that a website starts for its visitors.
// Each is off by default or only acts on input batch servers never see.
#include "g_local.h"
#include "g_portal.h"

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

// sv msg <text>: a plain chat line to everyone. sv center <text>: a centerprint to every human.
// Both also print to the server console.
qboolean Portal_SV_Cmds(void)
{
	const char *cmd = gi.argv(1);
	qboolean center = !Q_stricmp(cmd, "center");
	char text[MAX_STRING_CHARS];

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
