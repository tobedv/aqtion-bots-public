// botlib_hunt.c -- hunting drive.
//
// Without it, botlib bots pick roaming goals (items, POIs, spawn spots, human
// hotspots) and simply never go looking for the enemy: in bot-only rounds on
// wfall they met so rarely that rounds ran to the time limit (2 rounds and 5
// kills per 4 minutes, identical with or without the human-data goals).
// Humans converge on the fight. This gives bots the same drive, growing with
// time since they last had contact:
//
//   * not in the first 15 s of a teamplay round (approach routes rule there),
//   * not within 10 s of last seeing an enemy (chase/aim logic owns that),
//   * afterwards, with a chance rising from 20% to 90% over 30 s, pick a random
//     living enemy and path to the node they're at (or a neighbouring node, so
//     the approach isn't a laser-straight beeline).
//
// Knowing roughly where enemies are is the same simplification every shipped
// FPS bot makes once a round has run long enough; the fuzz and the delay keep
// it from reading as omniscient.

#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

#define HUNT_MIN_ROUND_SECONDS   12.0f   // positioning phase: spread out first
#define HUNT_MIN_NO_CONTACT      6.0f
#define HUNT_FULL_NO_CONTACT     25.0f

// Debug note for every place a TAC-mode bot drops to the legacy ACE behaviour
void BOTLIB_LegacyNote(edict_t *self, const char *why)
{
	if (bot_debug->value && BOTLIB_TAC_On() && self->waterlevel <= 1 && IS_ALIVE(self) && team_round_going && lights_camera_action <= 0)
		gi.dprintf("%s legacy: %s (role %d, hs %d idx %d cl %d, wl %d node %d rdy %d lc %d, round %.1fs)\n", self->client->pers.netname, why, self->bot.aim.role,
			self->bot.aim.hs_state, self->bot.aim.hs_idx, self->bot.aim.cl_state, self->waterlevel, self->bot.current_node,
			BOTLIB_TAC_Ready(self->client->resp.team), BOTLIB_SniperLifecycle(self), BOTLIB_TAC_SecondsSinceAction());
}

qboolean BOTLIB_HuntGoal(edict_t *self)
{
	if (!bot_aim->value || !numnodes)
		return false;
	if (ctf->value)
		return false; // CTF has its own goals
	if (self->waterlevel > 1)
		return false; // out of the water first
	// The sniper is the team's eagle eye: it does not go hunting unless the
	// round has gone quiet for a long time
	if (BOTLIB_IsSniperRole(self) && teamplay->value && BOTLIB_RoundFrames() < 45 * HZ)
		return false;

	if (teamplay->value)
	{
		if (!team_round_going || lights_camera_action > 0)
			return false;
		if (BOTLIB_RoundFrames() < HUNT_MIN_ROUND_SECONDS * HZ)
			return false;
	}

	// Time since last contact (last_seen_frame is 0 until the first sighting)
	float since_contact;
	if (self->bot.aim.last_seen_frame > 0)
		since_contact = (level.framenum - self->bot.aim.last_seen_frame) * FRAMETIME;
	else
		since_contact = teamplay->value ? BOTLIB_RoundFrames() * FRAMETIME : HUNT_FULL_NO_CONTACT;
	// With roles the riflemen have already spent the opening on their chain: go looking sooner
	float min_nc = BOTLIB_TAC_On() ? 3.0f : HUNT_MIN_NO_CONTACT, full_nc = BOTLIB_TAC_On() ? 15.0f : HUNT_FULL_NO_CONTACT;
	if (since_contact < min_nc)
		return false;

	float chance = 0.3f + 0.6f * (since_contact - min_nc) / (full_nc - min_nc);
	if (chance > 0.9f) chance = 0.9f;
	if (random() > chance)
		return false;

	// Living enemies; note which ones a teammate is currently fighting
	edict_t *enemies[MAX_CLIENTS];
	qboolean contested[MAX_CLIENTS];
	int n_enemies = 0;
	for (int i = 0; i < num_players && n_enemies < MAX_CLIENTS; i++)
	{
		edict_t *e = players[i];
		if (!e || !e->inuse || !e->client || e == self)
			continue;
		if (e->solid != SOLID_BBOX || e->deadflag != DEAD_NO || e->health <= 0)
			continue;
		if (!ACEAI_IsEnemy(self, e))
			continue;
		contested[n_enemies] = false;
		for (int j = 0; j < num_players; j++)
		{
			edict_t *m = players[j];
			if (!m || !m->inuse || m == self || !m->is_bot || !m->client || m->health <= 0) continue;
			if (teamplay->value && m->client->resp.team != self->client->resp.team) continue;
			if (m->bot.aim.engaged && m->bot.aim.percept_enemy == e &&
				(level.framenum - m->bot.aim.last_seen_frame) * FRAMETIME < 3.0f)
				contested[n_enemies] = true;
		}
		enemies[n_enemies++] = e;
	}
	if (!n_enemies)
		return false;

	// Nearest enemy (humans go where the fight is closest), with a little
	// variety; stick to the same target across re-plans so the approach reads
	// as intent rather than wandering.
	edict_t *target = NULL;
	if (self->bot.hunt_target && self->bot.hunt_target->inuse && self->bot.hunt_target->health > 0 &&
		self->bot.hunt_target->solid == SOLID_BBOX && ACEAI_IsEnemy(self, self->bot.hunt_target) && random() < 0.8f)
		target = self->bot.hunt_target;
	if (!target)
	{
		// Rounds are a few 1v1s; the free player goes to help a teammate who
		// is in one. An enemy a teammate is fighting counts as much closer.
		float best = 1e30f;
		for (int i = 0; i < n_enemies; i++)
		{
			float raw = VectorDistance(self->s.origin, enemies[i]->s.origin);
			float d = raw * (0.7f + 0.6f * random());
			// With roles on, a teammate's fight only pulls us in from within ~600u (and never the sniper)
			if (contested[i] && (!BOTLIB_TAC_On() || (raw < 600.f && !BOTLIB_IsSniperRole(self)))) d *= 0.35f;
			if (d < best) { best = d; target = enemies[i]; }
		}
	}
	self->bot.hunt_target = target;

	// Node the enemy is at (humans get current_node updated in ClientThink)
	int node = target->bot.current_node;
	if (node == INVALID || node >= numnodes)
	{
		const vec3_t mins = { -16, -16, -24 }, maxs = { 16, 16, 32 };
		int nodelist[MAX_NODELIST];
		int touched = BOTLIB_NodeTouchNodes(target->s.origin, (float *)vec3_origin, 96, (float *)mins, (float *)maxs, nodelist, MAX_NODELIST, INVALID);
		if (touched > 0)
			node = nodelist[0];
	}
	if (node == INVALID || node >= numnodes)
		return false;

	// With roles on, go to a vantage over the enemy instead of its street
	int vant = BOTLIB_TAC_On() ? BOTLIB_TAC_HuntNode(self, node, target->s.origin) : INVALID;
	if (vant != INVALID)
		node = vant;
	// Fuzz: often approach a neighbouring node rather than the exact spot
	else if (random() < 0.6f && nodes[node].num_links)
	{
		int t = nodes[node].links[rand() % nodes[node].num_links].targetNode;
		if (t != INVALID && t < numnodes && nodes[t].type != NODE_LADDER)
			node = t;
	}
	if (node == self->bot.current_node)
		return false;

	if (BOTLIB_CanGotoNode(self, nodes[node].nodenum, rand() % 2))
	{
		if (bot_debug->value)
			gi.dprintf("%s %s hunting %s (no contact %.0fs) -> node %d\n", __func__, self->client->pers.netname,
				target->client->pers.netname, since_contact, node);
		return true;
	}
	return false;
}


// ---------------------------------------------------------------------------
// Team loadouts. Pickup reality (human demos): M4 + kevlar is the default,
// one sniper (SSG + kevlar) per team holds the long sightlines, MP5 + kevlar
// shows up occasionally. Called at spawn before the generic weapon selection.
// ---------------------------------------------------------------------------
// Persona teams (#328): the team's sniper is drawn once per between-rounds
// period, weighted by each bot's persona sniper share (PERSONA_SNIPER_REF for
// a bot without one), so who snipes follows the roster, not who spawned first.
// A new round keeps the last sniper with bot_persona_snipekeep and otherwise
// redraws; a changed team always redraws. A human teammate on the SSG takes it.
// bot_persona_snipepow sharpens the draw: weight = share^pow. In human pickups
// the team's keenest sniper is on the SSG more often than share weighting gives.
static struct { int round, frame; uint64_t mask; int pick; qboolean set; } persona_snipe[TEAM_TOP];

static float BOTLIB_PERSONA_SniperWeight(const edict_t *e)
{
	const bot_persona_t *p = e->is_bot ? BOTLIB_PERSONA_Get(e->bot.skill.persona) : NULL;
	const float share = p ? BOTLIB_PERSONA_SniperShare(p) : PERSONA_SNIPER_REF;
	const float k = bot_persona_snipepow->value;
	return k == 1.f ? share : powf(share, fmaxf(0.f, k));
}

// The edict number of the team's sniper, 0 for none; -1 when no bot on the team has a persona
static int BOTLIB_PERSONA_TeamSniper(int team)
{
	if (team <= 0 || team >= TEAM_TOP)
		return -1;
	uint64_t mask = 0;
	int n = 0, any = 0, human_sniper = 0;
	for (int i = 0; i < num_players; i++)
	{
		edict_t *e = players[i];
		if (!e || !e->inuse || !e->client || e->client->resp.team != team) continue;
		mask |= 1ULL << ((e - g_edicts) & 63);
		n++;
		if (e->is_bot && e->bot.skill.persona) any = 1;
		if (!e->is_bot && e->client->pers.chosenWeapon == FindItemByNum(SNIPER_NUM)) human_sniper = 1;
	}
	if (!any)
		return -1;
	if (human_sniper || n < 2)
		return 0;
	if (persona_snipe[team].frame > level.framenum)	// a new map: nothing carries over
		persona_snipe[team].set = false;
	persona_snipe[team].frame = level.framenum;
	if (persona_snipe[team].set && persona_snipe[team].mask == mask)
	{
		if (persona_snipe[team].round == game.roundNum)
			return persona_snipe[team].pick;
		if (persona_snipe[team].pick > 0 && random() < bot_persona_snipekeep->value)
		{
			persona_snipe[team].round = game.roundNum;
			return persona_snipe[team].pick;
		}
	}
	float tot = 0;
	for (int i = 0; i < num_players; i++)
	{
		edict_t *e = players[i];
		if (e && e->inuse && e->client && e->client->resp.team == team && e->is_bot)
			tot += BOTLIB_PERSONA_SniperWeight(e);
	}
	float r = random() * tot;
	int pick = 0;
	for (int i = 0; i < num_players && tot > 0; i++)
	{
		edict_t *e = players[i];
		if (!e || !e->inuse || !e->client || e->client->resp.team != team || !e->is_bot) continue;
		pick = e - g_edicts;
		r -= BOTLIB_PERSONA_SniperWeight(e);
		if (r < 0) break;
	}
	persona_snipe[team].set = true;
	persona_snipe[team].mask = mask;
	persona_snipe[team].round = game.roundNum;
	persona_snipe[team].pick = pick;
	if (bot_debug->value && pick > 0)
		gi.dprintf("PERSONA sniper team %d round %d: %s (weight %.2f of %.2f)\n", team, game.roundNum,
			g_edicts[pick].client->pers.netname, BOTLIB_PERSONA_SniperWeight(&g_edicts[pick]), tot);
	return pick;
}

qboolean BOTLIB_RoleLoadoutForTeam(edict_t *self, int team)
{
	if (!bot_loadouts->value || !self->client)
		return false;
	if (teamplay->value && team <= 0)
	{
		// No team yet (ClientBegin): placeholder M4 + kevlar so the generic
		// random picker can't hand out snipers; the role is decided at the
		// round spawn once the team is known.
		ACEAI_Cmd_Choose_Weapon_Num(self, M4_NUM);
		ACEAI_Cmd_Choose_Item_Num(self, KEV_NUM);
		return true;
	}

	int snipers = 0, teammates = 0;
	for (int i = 0; i < num_players; i++)
	{
		edict_t *e = players[i];
		if (!e || !e->inuse || !e->client || e == self) continue;
		if (teamplay->value && e->client->resp.team != team) continue;
		teammates++;
		if (e->client->pers.chosenWeapon && e->client->pers.chosenWeapon == FindItemByNum(SNIPER_NUM))
			snipers++;
	}

	// Keep the current role between rounds unless the team composition changed.
	// If two teammates both hold the sniper role, the lower entity number keeps
	// it (deterministic, so the re-evaluation converges in one pass).
	qboolean was_sniper = self->client->pers.chosenWeapon && self->client->pers.chosenWeapon == FindItemByNum(SNIPER_NUM);
	qboolean other_sniper_wins = false;
	if (was_sniper && snipers > 0)
	{
		for (int i = 0; i < num_players; i++)
		{
			edict_t *e = players[i];
			if (!e || !e->inuse || !e->client || e == self) continue;
			if (teamplay->value && e->client->resp.team != team) continue;
			if (e->client->pers.chosenWeapon == FindItemByNum(SNIPER_NUM) && (e - g_edicts) < (self - g_edicts))
				other_sniper_wins = true;
		}
	}
	gitem_t *cur = self->client->pers.chosenWeapon;
	int weapon;
	const bot_persona_t *persona = BOTLIB_PERSONA_Get(self->bot.skill.persona);
	int team_sniper = (bot_persona->value > 0 && teamplay->value) ? BOTLIB_PERSONA_TeamSniper(team) : -1;
	if (team_sniper >= 0)
	{
		float w4 = persona ? persona->w_m4 : 0.8f, w5 = persona ? persona->w_mp5 : 0.2f, w3 = persona ? persona->w_m3 : 0;
		if (persona)
			BOTLIB_LETH_Guns(self, &w4, &w5, &w3);	// bot_leth 8: the player's own spray gun
		float tot = w4 + w5 + w3, r = random() * (tot > 0 ? tot : 1.f);
		if (team_sniper == self - g_edicts)
			weapon = SNIPER_NUM;
		else if (cur && (cur == FindItemByNum(M4_NUM) || cur == FindItemByNum(MP5_NUM) || cur == FindItemByNum(M3_NUM)))
			weapon = (cur == FindItemByNum(M4_NUM)) ? M4_NUM : (cur == FindItemByNum(MP5_NUM)) ? MP5_NUM : M3_NUM;
		else if (tot <= 0 || r < w4)
			weapon = M4_NUM;
		else if (r < w4 + w5)
			weapon = MP5_NUM;
		else
			weapon = M3_NUM;
	}
	else if (persona)
	{
		// Persona (#25): its sniper share sets how keenly it takes the team's
		// sniper role (golden 0.85 at the human mean share), its spray shares
		// the M4/MP5/M3 pick; a spray weapon is kept between rounds as golden.
		float p_snipe = 0.85f * BOTLIB_PERSONA_SniperShare(persona) / PERSONA_SNIPER_REF;
		float w4 = persona->w_m4, w5 = persona->w_mp5, w3 = persona->w_m3;
		BOTLIB_LETH_Guns(self, &w4, &w5, &w3);	// bot_leth 8: the player's own spray gun
		float tot = w4 + w5 + w3;
		float r = random() * (tot > 0 ? tot : 1.f);
		if (p_snipe > 0.95f) p_snipe = 0.95f;
		if (was_sniper && !other_sniper_wins)
			weapon = SNIPER_NUM;
		else if (snipers == 0 && (teammates >= 1 || !teamplay->value) && random() < p_snipe)
			weapon = SNIPER_NUM;
		else if (cur && (cur == FindItemByNum(M4_NUM) || cur == FindItemByNum(MP5_NUM) || cur == FindItemByNum(M3_NUM)))
			weapon = (cur == FindItemByNum(M4_NUM)) ? M4_NUM : (cur == FindItemByNum(MP5_NUM)) ? MP5_NUM : M3_NUM;
		else if (tot <= 0 || r < w4)
			weapon = M4_NUM;
		else if (r < w4 + w5)
			weapon = MP5_NUM;
		else
			weapon = M3_NUM;
	}
	else if (was_sniper && !other_sniper_wins)
		weapon = SNIPER_NUM;
	else if (snipers == 0 && (teammates >= 1 || !teamplay->value) && random() < 0.85f)
		weapon = SNIPER_NUM;			// the team's eagle eye
	else if (cur && (cur == FindItemByNum(M4_NUM) || cur == FindItemByNum(MP5_NUM)))
		weapon = (cur == FindItemByNum(M4_NUM)) ? M4_NUM : MP5_NUM;	// keep the spray weapon between rounds
	else if (random() < 0.8f)
		weapon = M4_NUM;
	else
		weapon = MP5_NUM;

	qboolean changed = (self->client->pers.chosenWeapon != FindItemByNum(weapon));
	ACEAI_Cmd_Choose_Weapon_Num(self, weapon);
	ACEAI_Cmd_Choose_Item_Num(self, BOTLIB_NadeItem(self, BOTLIB_LETH_Item(self, KEV_NUM)));	// bot_leth 1: the player's own item

	if (bot_debug->value && changed)
		gi.dprintf("%s loadout: %s + kevlar (team %d: %d teammates, %d snipers)\n", self->client->pers.netname,
			weapon == SNIPER_NUM ? "SSG" : weapon == M4_NUM ? "M4" : weapon == M3_NUM ? "M3" : "MP5", team, teammates, snipers);
	return true;
}

qboolean BOTLIB_RoleLoadout(edict_t *self)
{
	return BOTLIB_RoleLoadoutForTeam(self, self->client ? self->client->resp.team : 0);
}

qboolean BOTLIB_IsSniperRole(edict_t *self)
{
	return self->client && self->client->pers.chosenWeapon && self->client->pers.chosenWeapon == FindItemByNum(SNIPER_NUM);
}


// Re-evaluate the team loadout between rounds (players joined/left, a sniper
// died and switched, etc.). Called from BOTLIB_Think every frame; acts at
// most once per second while the round isn't running.
void BOTLIB_RoleLoadoutBetweenRounds(edict_t *self)
{
	if (!bot_loadouts->value || !teamplay->value || !self->client)
		return;
	if (team_round_going || lights_camera_action > 0)
		return;
	if (self->client->resp.team <= 0)
		return;
	if (level.framenum < self->bot.aim.loadout_next_frame)
		return;
	self->bot.aim.loadout_next_frame = level.framenum + (int)(1 * HZ);
	BOTLIB_RoleLoadoutForTeam(self, self->client->resp.team);
}


// ---------------------------------------------------------------------------
// Sniper lifecycle (Phase D, doc/bots-spec.md section 25). With roles on the
// team's sniper works from perches on its own side of the map, picked from the
// mined tactical data (botlib_tac.c):
//
//   TRAVEL    path to the perch picked at round start (no hunting, no helping)
//   HOLD      crouched and scoped at the perch, sweeping 2-3 watch points
//   RELOCATE  after a kill or two shots, or when nothing shows up: next perch
//             within ~500u on our side
//   RETREAT   enemy close or hurt: a perch further back, then HOLD again
//
// Fights are detours: combat code leaves the goal and the state alone (see
// BOTLIB_CombatMove), so the bot resumes its role when the engagement ends.
// Late in the round the clearing loop takes over.
// ---------------------------------------------------------------------------
#define SN_LATE_SECONDS		45
#define SN_HOLD_MIN			1.0f	// seconds at a perch before a kill/shots may move us on
#define SN_THREAT_DIST		400.f
#define SN_STALE_SECONDS	8.0f	// nothing seen this long and the watch points long past their threat time: move
#define RF_LATE_SECONDS		45
#define RF_BOUND_GAP		1.5f
#define RF_HELP_DIST		600.f
#define RF_OPEN_PASS_MARGIN	2.0f	// seconds ahead of the enemy: the opening spot is only a waypoint
#define CL_TRAVEL			1
#define CL_LOOK				2

static const char *sn_state_name(int st)
{
	switch (st)
	{
	case BOTLIB_SN_TRAVEL: return "TRAVEL";
	case BOTLIB_SN_HOLD: return "HOLD";
	case BOTLIB_SN_RELOCATE: return "RELOCATE";
	case BOTLIB_SN_RETREAT: return "RETREAT";
	}
	return "NONE";
}

static void sn_set_state(edict_t *self, int st, int perch)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (bot_debug->value)
	{
		float m = (perch != INVALID && perch >= 0) ? BOTLIB_TAC_Margin(self->client->resp.team, perch) : 0;
		gi.dprintf("%s sniper %s -> %s perch %d margin %.1fs (frame %d, round %.1fs)\n", self->client->pers.netname, sn_state_name(a->sn_state),
			sn_state_name(st), perch, m, level.framenum, BOTLIB_TAC_SecondsSinceAction());
	}
	a->sn_state = st;
	a->sn_state_frame = level.framenum;
	if (perch != INVALID)
		a->sn_perch = perch;
}

// bot_acquire 2: a sniper stays scoped between nearby perches like a player, but runs unscoped on a long path
// (> ACQ_LONG_PATH, or bot_acqrun). False (golden: unscope) when the bit is off.
#define ACQ_LONG_PATH 2200
static qboolean acq_stay_scoped(edict_t *self, int st, int goal)
{
	if (!((int)bot_acquire->value & 2))
		return false;
	float len = 0;
	float *from = self->s.origin;
	for (int i = 0; i < self->bot.node_list_count && i < MAX_NODELIST; i++)
	{
		int n = self->bot.node_list[i];
		if (n < 0 || n >= numnodes)
			break;
		len += VectorDistance(from, nodes[n].origin);
		from = nodes[n].origin;
	}
	if (from == self->s.origin && goal >= 0 && goal < numnodes)
		len = VectorDistance(self->s.origin, nodes[goal].origin);
	int run = bot_acqrun->value > 0 ? (int)bot_acqrun->value : ACQ_LONG_PATH;
	qboolean stay = (!(run / 10000 && st == BOTLIB_SN_RELOCATE) && len <= run % 10000);
	if (bot_debug->value || bot_pick_stats->value)
		gi.dprintf("ACQTRAV %s st %d len %.0f %s\n", self->client->pers.netname, st, len, stay ? "scoped" : "unscoped");
	if (!stay)
		self->bot.aim.acq_run_frame = level.framenum;
	BOTLIB_AIM_AcqTravel(!stay);
	return stay;
}

qboolean BOTLIB_AcqLongTravel(edict_t *self)
{
	const bot_aim_state_t *a = &self->bot.aim;
	if (!a->acq_run_frame)
		return false;
	if ((a->sn_state == BOTLIB_SN_TRAVEL || a->sn_state == BOTLIB_SN_RELOCATE || a->sn_state == BOTLIB_SN_RETREAT) && a->sn_state_frame == a->acq_run_frame)
		return true;
	return a->cl_state == CL_TRAVEL && a->cl_frame == a->acq_run_frame;
}

static void sn_end(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (a->sn_state != BOTLIB_SN_NONE)
		sn_set_state(self, BOTLIB_SN_NONE, INVALID);
	a->overwatch_until = 0;
	BOTLIB_TAC_ReleasePerch(self);
}

void BOTLIB_SniperRoundStart(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	a->sn_state = BOTLIB_SN_NONE;
	a->sn_perch = INVALID;
	a->sn_last_perch = INVALID;
	for (int i = 0; i < 4; i++) a->sn_bad[i] = INVALID;
	a->sn_round = BOTLIB_TAC_Round();
	a->overwatch_until = 0;
	a->sn_retreat_frame = 0;
	a->sn_repath_frame = 0;
	BOTLIB_TAC_ReleasePerch(self);
	if (IS_ALIVE(self) && BOTLIB_IsSniperRole(self))
	{
		// Whatever opening goal the spawn picked: replan from the role table
		self->bot.state = BOT_MOVE_STATE_NAV;
		self->bot.goal_node = INVALID;
		self->bot.node_list_count = 0;
	}
}

// A long round: the clearing loop takes over
static qboolean sn_late(void)
{
	if (BOTLIB_RoundFrames() > SN_LATE_SECONDS * HZ)
		return true;
	return false;
}

// Living teammates other than self (rifles: only bots in a rifle role)
static int cl_mates(edict_t *self, qboolean rifles)
{
	int n = 0;
	for (int i = 0; i < num_players; i++)
	{
		edict_t *e = players[i];
		if (!e || e == self || !e->inuse || !e->client || !IS_ALIVE(e) || e->health <= 0 || e->client->resp.team != self->client->resp.team) continue;
		if (rifles)
		{
			int r = e->is_bot ? e->bot.aim.role : BOTLIB_ROLE_NONE;
			if (r != BOTLIB_ROLE_PAIR && r != BOTLIB_ROLE_SOLO && r != BOTLIB_ROLE_FLANK) continue;
		}
		n++;
	}
	return n;
}

static float seen_ago(const bot_aim_state_t *a)
{
	return a->last_seen_frame > 0 ? (level.framenum - a->last_seen_frame) * FRAMETIME : 999.f;
}

qboolean BOTLIB_SniperLifecycle(edict_t *self)
{
	if (!self->is_bot || !self->client || !bot_aim->value || !BOTLIB_TAC_On() || !BOTLIB_IsSniperRole(self))
		return false;
	if (self->bot.aim.role != BOTLIB_ROLE_SNIPER || !BOTLIB_TAC_Ready(self->client->resp.team))
		return false;
	if (BOTLIB_RoundFrames() > 10 * HZ && cl_mates(self, false) == 0)
		return false;			// the last one alive goes looking
	return !sn_late();
}

static void sn_mark_bad(bot_aim_state_t *a, int node)
{
	for (int i = 3; i > 0; i--) a->sn_bad[i] = a->sn_bad[i - 1];
	a->sn_bad[0] = node;
}

static qboolean sn_arrived(edict_t *self, int perch)
{
	if (perch == INVALID || perch >= numnodes)
		return false;
	if (self->bot.current_node == perch && VectorDistanceXY(self->s.origin, nodes[perch].origin) < 80.f)
		return true;
	if ((int)bot_goalarrive->value & 1)
	{
		// The path ends on a touch of the node's box, up to ~51 u off on a diagonal, or below a goal on a step the nav can't climb
		// (gangsta 1726->1722, 48 u up); a stricter test re-paths to the same goal, which ends at once again, and the bot stands
		// until the stuck watchdog
		const float dz = nodes[perch].origin[2] - (self->s.origin[2] - 24.f);
		return VectorDistanceXY(self->s.origin, nodes[perch].origin) < 56.f && dz > -40.f &&
			(dz < 40.f || (self->bot.node_list_count == 0 && dz < 80.f));
	}
	return VectorDistanceXY(self->s.origin, nodes[perch].origin) < 44.f && fabsf(self->s.origin[2] - 24.f - nodes[perch].origin[2]) < 40.f;
}

// ---------------------------------------------------------------------------
// Idle-hold motion and the clearing loop (Phase C). A hold never stands still
// for long: a sidestep of 60-120u (the side that opens more view), a few tenths
// out, back toward the anchor node. Clearing walks to the nearest node an enemy
// could be at (BOTLIB_TAC_ClearTarget), looks around there, and picks the next.
// ---------------------------------------------------------------------------
static qboolean peek_visible(edict_t *self, const vec3_t from, const vec3_t to)
{
	return gi.trace(from, NULL, NULL, to, self, MASK_SHOT).fraction >= 1.0f;
}

static void hold_stand(edict_t *self, qboolean crouch)
{
	self->bot.bi.speed = 0;
	VectorClear(self->bot.bi.dir);
	self->bot.bi.actionflags |= ACTION_HOLDPOS;
	if (crouch && self->client->weapon != FindItemByNum(SNIPER_NUM)) self->bot.bi.actionflags |= ACTION_CROUCH;
}

// A sound from an enemy a moment ago: look toward it (only without a fight; hearing never aims or fires)
static void hear_look(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (level.framenum >= a->heard_look_until || a->engaged || self->bot.see_enemies || !a->heard_who || !a->heard_who->inuse)
		return;
	vec3_t eye;
	VectorCopy(self->s.origin, eye);
	eye[2] += self->viewheight;
	VectorSubtract(a->heard_pos, eye, self->bot.bi.look_at);
}

// Victim of our bleeding body shot: not a target for ~5 s unless it is still a threat
qboolean BOTLIB_Doomed(edict_t *self, edict_t *victim)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (!self->is_bot || a->doom_ent != victim || level.framenum >= a->doom_until)
		return false;
	if (!victim->inuse || victim->health <= 0 || VectorDistance(self->s.origin, victim->s.origin) < 400.f || victim->enemy == self)
		return false;
	return true;
}

void BOTLIB_SniperHit(edict_t *attacker, edict_t *victim)
{
	bot_aim_state_t *a = &attacker->bot.aim;
	if (!bot_aim->value || victim == attacker || victim->health <= 0 || !victim->client || !ACEAI_IsEnemy(attacker, victim))
		return;
	// bleeding counts the raw damage, a vest soaks the hit itself: only a victim left low is doomed
	if (victim->health > 40 || victim->client->bleeding / BLEED_TIME < victim->health * 0.7f)
		return;
	a->doom_ent = victim;
	a->doom_until = level.framenum + 5 * HZ;
	a->doom_pending = true;
	if (attacker->enemy == victim)
		attacker->enemy = NULL;
	if (bot_debug->value)
		gi.dprintf("%s doomed: %s is bleeding (hp %d), dropped as target for 5s\n", attacker->client->pers.netname,
			victim->client ? victim->client->pers.netname : "?", victim->health);
}

// Engaged and the enemy seen a moment ago: the fight owns the bot, a lost enemy does not freeze a hold
static qboolean in_fight(bot_aim_state_t *a)
{
	return a->engaged && (level.framenum - a->last_seen_frame) * FRAMETIME < 1.5f;
}

// Call after look_at is set. crouch: stand crouched between peeks
static void hold_peek(edict_t *self, int anchor, qboolean crouch, const char *tag)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (level.framenum < a->sn_peek_until)
	{
		if (VectorLength(a->sn_peek_dir) > 0.1f)
		{
			VectorCopy(a->sn_peek_dir, self->bot.bi.dir);
			self->bot.bi.speed = 200;
		}
		else
			hold_stand(self, false);		// a crouch-peek: up for a moment
		return;
	}
	if (anchor != INVALID && anchor < numnodes && self->groundentity && !in_fight(a))
	{
		vec3_t back;
		VectorSubtract(nodes[anchor].origin, self->s.origin, back);
		back[2] = 0;
		float d = VectorNormalize(back);
		if (d > 32.f && d < 250.f)
		{
			VectorCopy(back, self->bot.bi.dir);
			self->bot.bi.speed = 160;
			return;
		}
	}
	hold_stand(self, crouch);
	if (in_fight(a) || self->bot.see_enemies || level.framenum < a->sn_peek_next || !self->groundentity ||
		level.framenum - a->last_fire_frame < HZ / 2)
		return;

	if (crouch && random() < 0.1f)
	{
		VectorClear(a->sn_peek_dir);
		a->sn_peek_until = level.framenum + (int)(0.5f * HZ);
		a->sn_peek_next = a->sn_peek_until + (int)((0.1f + 0.4f * random()) * HZ);
		if (bot_debug->value)
			gi.dprintf("%s %s crouch-peek (round %.1fs)\n", self->client->pers.netname, tag, BOTLIB_TAC_SecondsSinceAction());
		return;
	}

	vec3_t ang = { 0, self->s.angles[YAW], 0 }, right, eye, watch, now_eye;
	AngleVectors(ang, NULL, right, NULL);
	VectorCopy(self->s.origin, eye);
	eye[2] += self->viewheight;
	VectorAdd(eye, self->bot.bi.look_at, watch);
	qboolean vis_now = peek_visible(self, eye, watch);
	float best = -1.f, best_side = 0, best_len = 0;
	for (int k = 0; k < 2; k++)
	{
		float side = k ? a->sn_peek_side : -a->sn_peek_side;
		vec3_t dir, end;
		VectorScale(right, side, dir);
		VectorMA(self->s.origin, 120.f, dir, end);
		trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
		float room = 120.f * tr.fraction - 8.f;
		if (room < 60.f || !BOTLIB_MoveSafe(self, dir, 0.5f)) continue;
		float len = fminf(room, 60.f + 60.f * random());
		VectorMA(eye, len, dir, now_eye);
		float sc = (k ? 0.f : 0.4f) + (tr.fraction >= 1.0f ? 0.3f : 0.f);
		if (peek_visible(self, now_eye, watch)) sc += vis_now ? 0.5f : 1.5f;
		if (sc > best) { best = sc; best_side = side; best_len = len; }
	}
	if (best < 0)
	{
		a->sn_peek_next = level.framenum + HZ / 3;
		return;
	}
	VectorScale(right, best_side, a->sn_peek_dir);
	a->sn_peek_side = best_side;
	a->sn_peek_until = level.framenum + (int)(best_len / 200.f * HZ);
	a->sn_peek_next = a->sn_peek_until + (int)((0.1f + 0.4f * random()) * HZ);
	if (bot_debug->value)
		gi.dprintf("%s %s peeks %s %.0fu (round %.1fs)\n", self->client->pers.netname, tag, best_side > 0 ? "right" : "left", best_len,
			BOTLIB_TAC_SecondsSinceAction());
}

// Who clears: a sniper that is the last one alive or in a late round; a rifleman whose chain is
// done, in a late round, or the last rifleman standing
static qboolean cl_eligible(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (!self->is_bot || !self->client || !bot_aim->value || !BOTLIB_TAC_On() || !IS_ALIVE(self) || !team_round_going || lights_camera_action > 0)
		return false;
	if (!BOTLIB_TAC_Ready(self->client->resp.team))
		return false;
	if (a->role == BOTLIB_ROLE_SNIPER)
		return sn_late() || (BOTLIB_RoundFrames() > 10 * HZ && cl_mates(self, false) == 0);
	if (a->role != BOTLIB_ROLE_PAIR && a->role != BOTLIB_ROLE_SOLO && a->role != BOTLIB_ROLE_FLANK)
		return false;
	if (a->hs_round != BOTLIB_TAC_Round() || a->hs_idx < 0)
		return false;
	return a->hs_state == BOTLIB_HS_DONE || BOTLIB_RoundFrames() > RF_LATE_SECONDS * HZ ||
		(BOTLIB_RoundFrames() >= 15 * HZ && cl_mates(self, true) == 0);
}

// The path can end next to the target without the node test passing (a neighbour node, a step up)
static qboolean cl_arrived(edict_t *self, int node)
{
	return sn_arrived(self, node) || (self->bot.node_list_count == 0 && level.framenum - self->bot.aim.cl_frame > HZ &&
		VectorDistance(self->s.origin, nodes[node].origin) < 100.f);
}

static void cl_sync(bot_aim_state_t *a)
{
	if (a->cl_round == BOTLIB_TAC_Round())
		return;
	a->cl_round = BOTLIB_TAC_Round();
	a->cl_state = 0;
	a->cl_node = INVALID;
	for (int i = 0; i < 4; i++) a->cl_last[i] = INVALID;
}

static void cl_next(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	a->cl_state = 0;
	a->overwatch_until = 0;
	self->bot.state = BOT_MOVE_STATE_NAV;
	self->bot.goal_node = INVALID;
	self->bot.node_list_count = 0;
}

static void cl_remember(bot_aim_state_t *a, int node)
{
	for (int i = 3; i > 0; i--) a->cl_last[i] = a->cl_last[i - 1];
	a->cl_last[0] = node;
}

static void cl_look(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	a->cl_state = CL_LOOK;
	a->cl_frame = level.framenum;
	a->cl_look_until = level.framenum + (int)((0.8f + 0.7f * random()) * HZ * BOTLIB_PERSONA_HoldScale(self));
	a->cl_yaw = self->s.angles[YAW];
	a->sn_peek_next = level.framenum + (int)(0.3f * HZ);
	a->sn_peek_until = 0;
	a->sn_peek_side = random() < 0.5f ? 1.f : -1.f;
	self->bot.state = BOT_MOVE_STATE_NAV;
	self->bot.goal_node = INVALID;
	self->bot.node_list_count = 0;
	if (bot_debug->value)
		gi.dprintf("%s clear: looks around at node %d for %.1fs (round %.1fs)\n", self->client->pers.netname, a->cl_node,
			(a->cl_look_until - level.framenum) * FRAMETIME, BOTLIB_TAC_SecondsSinceAction());
}

// Goal hook: pick the next node to clear (false: not eligible or nothing reachable)
static qboolean cl_goal(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (!cl_eligible(self) || self->bot.current_node == INVALID || self->waterlevel > 1)
		return false;
	cl_sync(a);
	if (a->cl_state == CL_LOOK)
		return true;
	if (a->cl_state == CL_TRAVEL)
	{
		if (cl_arrived(self, a->cl_node))
		{
			cl_look(self);
			return true;
		}
		if (BOTLIB_CanGotoNode(self, nodes[a->cl_node].nodenum, false) && !BOTLIB_PathWet(self))
			return true;
		self->bot.goal_node = INVALID;
		self->bot.node_list_count = 0;
		a->cl_state = 0;
	}
	if (a->role == BOTLIB_ROLE_SNIPER)
	{
		if (a->sn_state != BOTLIB_SN_NONE)
			sn_end(self);
	}
	else if (a->hs_state != BOTLIB_HS_DONE)
		a->hs_state = BOTLIB_HS_DONE;
	int avoid[8], navoid = 0;
	for (int i = 0; i < 4; i++) if (a->cl_last[i] != INVALID) avoid[navoid++] = a->cl_last[i];
	int wide = 0;
	for (int attempt = 0; attempt < 6; attempt++)
	{
		int node = BOTLIB_TAC_ClearTarget(self, avoid, navoid, wide);
		if (node == INVALID && wide < 2)
		{
			wide++;
			if (wide == 2)
				navoid = 0;
			continue;
		}
		if (node == INVALID)
		{
			BOTLIB_LegacyNote(self, "clear target INVALID");
			return false;
		}
		if (BOTLIB_CanGotoNode(self, nodes[node].nodenum, false) && !BOTLIB_PathWet(self))
		{
			cl_remember(a, node);
			a->cl_node = node;
			a->cl_state = CL_TRAVEL;
			a->cl_frame = level.framenum;
			a->cl_repath_frame = level.framenum + HZ;
			if (a->role == BOTLIB_ROLE_SNIPER && !acq_stay_scoped(self, 0, node) && self->client->resp.sniper_mode != SNIPER_1X && self->client->weapon == FindItemByNum(SNIPER_NUM) &&
				self->client->weaponstate == WEAPON_READY)
				_SetSniper(self, 1);	// run unscoped
			if (bot_debug->value)
				gi.dprintf("%s clear: target node %d (safe %.1fs, %.0fu away, %s, round %.1fs)\n", self->client->pers.netname, node,
					BOTLIB_TAC_SafeTime(self->client->resp.team, node), VectorDistance(self->s.origin, nodes[node].origin),
					a->role == BOTLIB_ROLE_SNIPER ? "sniper" : "rifle", BOTLIB_TAC_SecondsSinceAction());
			return true;
		}
		self->bot.goal_node = INVALID;
		self->bot.node_list_count = 0;
		if (navoid < 8) avoid[navoid++] = node;
	}
	return false;
}

// Per-frame driver of the clearing loop (after combat, so postures win)
static void cl_drive(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (!cl_eligible(self))
		return;
	cl_sync(a);
	if (a->cl_state == 0 || a->engaged || self->bot.touching_ladder || self->waterlevel > 1)
		return;
	// A sound far from where we are headed: the contact feed has moved the threat, pick again
	if (a->heard_frame > a->heard_cl_frame && level.framenum - a->heard_frame < HZ && a->heard_who && a->heard_who->inuse)
	{
		a->heard_cl_frame = a->heard_frame;
		if (VectorDistance(a->heard_pos, nodes[a->cl_node].origin) > 400.f && level.framenum - a->cl_frame > HZ)
		{
			if (bot_debug->value)
				gi.dprintf("%s clear: heard %s, drops node %d and re-picks\n", self->client->pers.netname,
					a->heard_who->client ? a->heard_who->client->pers.netname : "?", a->cl_node);
			cl_next(self);
			return;
		}
	}
	if (a->cl_state == CL_TRAVEL)
	{
		if (cl_arrived(self, a->cl_node))
		{
			cl_look(self);
			return;
		}
		if (level.framenum - a->cl_frame > 25 * HZ)
		{
			if (bot_debug->value)
				gi.dprintf("%s clear: gives up on node %d\n", self->client->pers.netname, a->cl_node);
			cl_next(self);
			return;
		}
		if (self->bot.goal_node != a->cl_node && level.framenum >= a->cl_repath_frame)
		{
			a->cl_repath_frame = level.framenum + HZ;
			if (!BOTLIB_CanGotoNode(self, nodes[a->cl_node].nodenum, false) || BOTLIB_PathWet(self))
				cl_next(self);
		}
		return;
	}

	// ---- LOOK
	a->overwatch_until = level.framenum + (int)(2 * HZ);
	float t = (level.framenum - a->cl_frame) * FRAMETIME;
	vec3_t ang = { 0, a->cl_yaw + 110.f * sinf(t * 4.0f), 0 }, fwd;
	AngleVectors(ang, fwd, NULL, NULL);
	VectorScale(fwd, 512.f, self->bot.bi.look_at);
	hear_look(self);
	hold_peek(self, a->cl_node, INV_AMMO(self, KEV_NUM) > 0, "clear");
	if (a->role == BOTLIB_ROLE_SNIPER)
		BOTLIB_SniperZoom(self);
	if (level.framenum >= a->cl_look_until)
		cl_next(self);
}

static void sn_start_hold(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	qboolean was_reloc = (a->sn_state == BOTLIB_SN_RELOCATE);
	sn_set_state(self, BOTLIB_SN_HOLD, a->sn_perch);
	a->sn_kills0 = self->client->resp.kills;
	a->sn_shots = 0;
	a->sn_firing = false;
	a->sn_hp = self->health;
	// Half of the relocations are pass-throughs: a short pause and on to the next perch
	a->sn_hold_len = (int)(((was_reloc && random() < 0.65f) ? 0.6f : 0.9f + 1.0f * random()) * HZ);
	a->sn_peek_next = level.framenum + (int)((0.6f + 0.6f * random()) * HZ);
	a->sn_peek_until = 0;
	a->sn_peek_side = random() < 0.5f ? 1.f : -1.f;
	a->sn_repath_frame = 0;
	a->sn_watch_count = BOTLIB_TAC_SniperWatch(self, a->sn_perch, a->sn_watch);
	a->sn_watch_index = 0;
	a->sn_watch_switch = level.framenum;
	a->overwatch_until = level.framenum + (int)(2 * HZ);
	self->bot.state = BOT_MOVE_STATE_NAV;
	self->bot.goal_node = INVALID;
	self->bot.node_list_count = 0;
	VectorClear(self->velocity);
}

// Pick a perch (mode) and path to it; true if a path was set
static qboolean sn_pick(edict_t *self, int mode, int new_state)
{
	bot_aim_state_t *a = &self->bot.aim;
	int avoid[6], navoid = 0;
	for (int i = 0; i < 4; i++) if (a->sn_bad[i] != INVALID) avoid[navoid++] = a->sn_bad[i];
	if (a->sn_perch != INVALID) avoid[navoid++] = a->sn_perch;
	if (a->sn_last_perch != INVALID) avoid[navoid++] = a->sn_last_perch;
	for (int attempt = 0; attempt < 3; attempt++)
	{
		float margin = 0;
		int node = BOTLIB_TAC_PickPerch(self, mode, avoid, navoid, &margin);
		if (node == INVALID)
			return false;
		if (BOTLIB_CanGotoNode(self, nodes[node].nodenum, false) && !BOTLIB_PathWet(self))
		{
			a->sn_last_perch = a->sn_perch;
			BOTLIB_TAC_ReservePerch(self, node);
			a->overwatch_until = 0;
			sn_set_state(self, new_state, node);
			if (!acq_stay_scoped(self, new_state, node) && self->client->resp.sniper_mode != SNIPER_1X && self->client->weapon == FindItemByNum(SNIPER_NUM) &&
				self->client->weaponstate == WEAPON_READY)
				_SetSniper(self, 1);	// run unscoped
			return true;
		}
		self->bot.goal_node = INVALID;			// a wet path leaves its goal set
		self->bot.node_list_count = 0;
		sn_mark_bad(a, node);
		if (navoid < 6) avoid[navoid++] = node;
	}
	return false;
}

// Team callout: a vantage over the predicted path becomes the next perch (relocation)
static qboolean sn_intel(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	int kind, node;
	vec3_t look;
	if (a->engaged || !BOTLIB_TAC_IntelOrder(self, &kind, &node, look) || kind != BOTLIB_IV_VANTAGE)
		return false;
	if (!BOTLIB_CanGotoNode(self, nodes[node].nodenum, false) || BOTLIB_PathWet(self))
	{
		self->bot.goal_node = INVALID;
		self->bot.node_list_count = 0;
		sn_mark_bad(a, node);
		return false;
	}
	a->sn_last_perch = a->sn_perch;
	BOTLIB_TAC_ReservePerch(self, node);
	a->overwatch_until = 0;
	sn_set_state(self, BOTLIB_SN_RELOCATE, node);
	if (!acq_stay_scoped(self, BOTLIB_SN_RELOCATE, node) && self->client->resp.sniper_mode != SNIPER_1X && self->client->weapon == FindItemByNum(SNIPER_NUM) && self->client->weaponstate == WEAPON_READY)
		_SetSniper(self, 1);
	BOTLIB_TAC_IntelActed(self, kind, node);
	return true;
}

qboolean BOTLIB_SniperGoal(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (!BOTLIB_SniperLifecycle(self))
	{
		if (a->sn_state != BOTLIB_SN_NONE)
			sn_end(self);
		return a->role == BOTLIB_ROLE_SNIPER && cl_goal(self);
	}
	if (self->bot.current_node == INVALID || self->waterlevel > 1)
		return false;
	if (a->sn_round != BOTLIB_TAC_Round())
		BOTLIB_SniperRoundStart(self);

	switch (a->sn_state)
	{
	case BOTLIB_SN_HOLD:
		return true;			// BOTLIB_SniperOverwatch decides when to move on
	case BOTLIB_SN_TRAVEL:
	case BOTLIB_SN_RELOCATE:
	case BOTLIB_SN_RETREAT:
		if (sn_arrived(self, a->sn_perch))
		{
			sn_start_hold(self);
			return true;
		}
		if (a->sn_perch != INVALID && BOTLIB_CanGotoNode(self, nodes[a->sn_perch].nodenum, false))
			return true;		// goal was lost (fight, stuck recovery): keep going
		sn_mark_bad(a, a->sn_perch);
		a->sn_state = BOTLIB_SN_NONE;
		break;
	default:
		break;
	}
	if (sn_pick(self, a->sn_last_perch == INVALID ? BOTLIB_PERCH_OPEN : BOTLIB_PERCH_RELOCATE, BOTLIB_SN_TRAVEL))
		return true;
	if (sn_pick(self, BOTLIB_PERCH_OPEN, BOTLIB_SN_TRAVEL))
		return true;
	return false;
}

// Take the reaction to a doomed mark: another visible enemy is already the target, else get out of sight
static void doom_react(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (!a->doom_pending)
		return;
	if (level.framenum > a->doom_until - 3 * HZ)
	{
		a->doom_pending = false;
		return;
	}
	if (a->sn_state != BOTLIB_SN_HOLD)
		return;
	a->doom_pending = false;
	if (self->bot.see_enemies && self->enemy)
	{
		if (bot_debug->value)
			gi.dprintf("%s doomed: retargets %s\n", self->client->pers.netname, self->enemy->client ? self->enemy->client->pers.netname : "?");
		return;
	}
	a->sn_retreat_frame = level.framenum;
	if (sn_pick(self, BOTLIB_PERCH_RETREAT, BOTLIB_SN_RETREAT))
	{
		if (bot_debug->value)
			gi.dprintf("%s doomed: retreats to perch %d\n", self->client->pers.netname, a->sn_perch);
		return;
	}
	vec3_t ang = { 0, self->s.angles[YAW], 0 }, right, dir, end;
	AngleVectors(ang, NULL, right, NULL);
	VectorScale(right, a->sn_peek_side, dir);
	VectorMA(self->s.origin, 70.f, dir, end);
	trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
	if (tr.fraction >= 1.0f && BOTLIB_MoveSafe(self, dir, 0.5f))
	{
		VectorCopy(dir, a->sn_peek_dir);
		a->sn_peek_until = level.framenum + (int)(0.7f * HZ);
		if (bot_debug->value)
			gi.dprintf("%s doomed: sidesteps out of sight\n", self->client->pers.netname);
	}
	else if (bot_debug->value)
		gi.dprintf("%s doomed: stays put (no retreat perch, no room)\n", self->client->pers.netname);
}

#define SN_SHIFT_SPEED 130

// Per-frame driver of the lifecycle (after combat, so postures win)
static void sn_drive(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (teamplay->value && (!team_round_going || lights_camera_action > 0) && a->sn_state != BOTLIB_SN_HOLD)
		return;
	if (self->bot.touching_ladder || self->waterlevel > 1)
	{
		a->overwatch_until = 0;
		return;
	}
	if (a->sn_round != BOTLIB_TAC_Round())
		BOTLIB_SniperRoundStart(self);

	qboolean firing = (self->client->weaponstate == WEAPON_FIRING);
	if (firing && !a->sn_firing) a->sn_shots++;
	a->sn_firing = firing;
	qboolean hurt = (self->health < a->sn_hp);
	a->sn_hp = self->health;
	if (!self->groundentity || self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1] >= 1600.f) a->sn_still_frame = level.framenum;

	if (a->sn_state == BOTLIB_SN_TRAVEL || a->sn_state == BOTLIB_SN_RELOCATE || a->sn_state == BOTLIB_SN_RETREAT)
	{
		if (sn_arrived(self, a->sn_perch))
		{
			sn_start_hold(self);
			return;
		}
		// Never arrived (blocked link, bad path): give this perch up for the round
		if (level.framenum - a->sn_state_frame > 25 * HZ)
		{
			if (bot_debug->value)
				gi.dprintf("%s sniper gives up on perch %d (%.0fu away)\n", self->client->pers.netname, a->sn_perch,
					VectorDistance(self->s.origin, nodes[a->sn_perch].origin));
			sn_mark_bad(a, a->sn_perch);
			a->sn_state = BOTLIB_SN_NONE;
			self->bot.state = BOT_MOVE_STATE_NAV;
			return;
		}
		// A fight (or anything else) took the goal: head for the perch again
		if (!a->engaged && a->sn_perch != INVALID && self->bot.goal_node != a->sn_perch && level.framenum >= a->sn_repath_frame)
		{
			a->sn_repath_frame = level.framenum + (int)(1.0f * HZ);
			if (!BOTLIB_CanGotoNode(self, nodes[a->sn_perch].nodenum, false))
			{
				sn_mark_bad(a, a->sn_perch);
				a->sn_state = BOTLIB_SN_NONE;
				self->bot.state = BOT_MOVE_STATE_NAV;
			}
		}
		return;
	}
	if (a->sn_state != BOTLIB_SN_HOLD)
		return;

	// ---- HOLD
	float dwell = (level.framenum - a->sn_state_frame) * FRAMETIME;
	a->overwatch_until = level.framenum + (int)(2 * HZ);
	if (sn_intel(self))
		return;
	// Humans shoot and shift: after a shot step 60-120u sideways, otherwise keep
	// a slow shuffle; stand (crouched, scoped) only to hold aim on a visible
	// enemy, and never longer than 1.5-3 s.
	qboolean legging = (level.framenum < a->sn_peek_until);
	if (!legging)
	{
		qboolean fresh_shot = (!firing && level.framenum - a->last_fire_frame < (int)(2.f * HZ));
		qboolean aim_hold = (firing || (self->bot.see_enemies && !fresh_shot && level.framenum < a->sn_peek_next));
		if (!aim_hold && self->groundentity)
		{
			vec3_t ang = { 0, self->s.angles[YAW], 0 }, right, dir, end, home;
			AngleVectors(ang, NULL, right, NULL);
			VectorSubtract(nodes[a->sn_perch].origin, self->s.origin, home);
			home[2] = 0;
			float drift = VectorLength(home);
			float side = -a->sn_peek_side;
			if (drift > 110.f && DotProduct(home, right) * side < 0)
				side = -side;
			for (int k = 0; k < 2; k++, side = -side)
			{
				VectorScale(right, side, dir);
				VectorMA(self->s.origin, 120.f, dir, end);
				trace_t tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);
				float len = fminf(120.f * tr.fraction - 8.f, 60.f + 60.f * random());
				if (len < 40.f || !BOTLIB_MoveSafe(self, dir, 0.5f)) continue;
				VectorCopy(dir, a->sn_peek_dir);
				a->sn_peek_side = side;
				a->sn_peek_until = level.framenum + (int)(len / SN_SHIFT_SPEED * HZ);
				a->sn_peek_next = a->sn_peek_until + (int)((1.5f + 1.5f * random()) * HZ);
				legging = true;
				if (bot_debug->value && fresh_shot)
					gi.dprintf("%s sniper shifts %s %.0fu after a shot\n", self->client->pers.netname, side > 0 ? "right" : "left", len);
				break;
			}
		}
	}
	if (legging)
	{
		VectorCopy(a->sn_peek_dir, self->bot.bi.dir);
		self->bot.bi.speed = SN_SHIFT_SPEED;
		if (!((int)bot_acquire->value & 2) && self->client->resp.sniper_mode != SNIPER_1X && self->client->weapon == FindItemByNum(SNIPER_NUM) &&
			self->client->weaponstate == WEAPON_READY && !a->engaged)
			_SetSniper(self, 1);
	}
	else
	{
		self->bot.bi.speed = 0;
		VectorClear(self->bot.bi.dir);
		self->bot.bi.actionflags |= ACTION_HOLDPOS;
		if (self->bot.see_enemies)
			BOTLIB_SniperZoom(self);
	}

	vec3_t ilook;
	if (!a->engaged && BOTLIB_TAC_IntelLook(self, ilook))
	{
		// A tracked enemy: scope on where his predicted path comes into view
		vec3_t eyes;
		VectorCopy(self->s.origin, eyes);
		eyes[2] += self->viewheight;
		VectorSubtract(ilook, eyes, self->bot.bi.look_at);
	}
	else if (!a->engaged)
	{
		// Sweep the watch points, 2-4 s each
		if (BOTLIB_LETH_RifleWatch(self, self->bot.bi.look_at))
			;	// bot_leth 4: a lane of people's rifle first sights, held while zoomed
		else if (a->sn_watch_count > 0)
		{
			if (level.framenum - a->sn_watch_switch > (int)((2.f + 2.f * random()) * HZ))
			{
				a->sn_watch_index = (a->sn_watch_index + 1) % a->sn_watch_count;
				a->sn_watch_switch = level.framenum;
			}
			vec3_t eyes;
			VectorCopy(self->s.origin, eyes);
			eyes[2] += self->viewheight;
			VectorSubtract(a->sn_watch[a->sn_watch_index], eyes, self->bot.bi.look_at);
		}
		else
		{
			vec3_t watch;
			if (BOTLIB_WatchTarget(self, watch))
				VectorCopy(watch, self->bot.bi.look_at);
		}
	}

	hear_look(self);
	doom_react(self);

	// Threatened: enemy close, or we took a hit -> a perch further back
	qboolean close = (a->engaged && self->bot.see_enemies && self->enemy && self->bot.enemy_dist < SN_THREAT_DIST);
	if ((close || hurt) && level.framenum - a->sn_retreat_frame > (int)(3 * HZ))
	{
		a->sn_retreat_frame = level.framenum;
		if (sn_pick(self, BOTLIB_PERCH_RETREAT, BOTLIB_SN_RETREAT))
			return;
	}

	qboolean killed = (self->client->resp.kills > a->sn_kills0);
	qboolean spent = (a->sn_shots >= 2 || (a->sn_shots >= 1 && !self->bot.see_enemies && dwell >= 1.5f));
	qboolean quick = (a->sn_hold_len <= (int)(1.0f * HZ));
	qboolean bored = (level.framenum - a->sn_state_frame > (int)(a->sn_hold_len * BOTLIB_PERSONA_HoldScale(self))) &&
		(quick ? !self->bot.see_enemies : (level.framenum - a->last_seen_frame) * FRAMETIME > 1.2f);
	qboolean stale = false;
	if (dwell >= SN_STALE_SECONDS && seen_ago(a) >= SN_STALE_SECONDS && level.framenum >= a->sn_repath_frame)
	{
		// the enemy should have shown up at every watch point by now: they are elsewhere
		stale = a->sn_watch_count > 0;
		for (int w = 0; w < a->sn_watch_count && stale; w++)
		{
			int best = INVALID;
			float bd = 1e30f;
			for (int n = 0; n < numnodes; n++)
			{
				if (!nodes[n].inuse) continue;
				float d = VectorDistance(a->sn_watch[w], nodes[n].origin);
				if (d < bd) { bd = d; best = n; }
			}
			if (best == INVALID || BOTLIB_TAC_SafeTime(self->client->resp.team, best) > -5.f)
				stale = false;
		}
	}
	if ((dwell >= SN_HOLD_MIN || (quick && bored)) && (killed || spent || bored || stale) && level.framenum >= a->sn_repath_frame)
	{
		a->sn_repath_frame = level.framenum + (int)(1.2f * HZ);
		if (stale && bot_debug->value)
			gi.dprintf("%s sniper relocates: nothing for %.0fs, watch points long past (round %.1fs)\n", self->client->pers.netname, dwell,
				BOTLIB_TAC_SecondsSinceAction());
		if (sn_pick(self, BOTLIB_PERCH_RELOCATE, BOTLIB_SN_RELOCATE) || (stale && sn_pick(self, BOTLIB_PERCH_OPEN, BOTLIB_SN_RELOCATE)))
			return;
		// Nowhere better within reach: stay and keep watching
		a->sn_kills0 = self->client->resp.kills;
		a->sn_shots = 0;
	}
}

// ---------------------------------------------------------------------------
// Sniper overwatch: once the team's sniper reaches a human vantage point it
// stays there for a while -- crouched, scanning -- instead of immediately
// picking the next goal. Contact ends the hold (the fight code takes over).
// ---------------------------------------------------------------------------
void BOTLIB_SniperOverwatch(edict_t *self)
{
	if (!bot_aim->value || !BOTLIB_IsSniperRole(self) || !IS_ALIVE(self))
		return;
	if (BOTLIB_SniperLifecycle(self))
	{
		sn_drive(self);
		return;
	}
	if (self->bot.aim.sn_state != BOTLIB_SN_NONE)
		sn_end(self);
	if (self->bot.aim.role == BOTLIB_ROLE_SNIPER && cl_eligible(self))
	{
		cl_drive(self);		// between targets too: the legacy overwatch would park it for 15-35 s
		return;
	}
	if (self->bot.aim.engaged || self->bot.touching_ladder || self->waterlevel > 1)
	{
		self->bot.aim.overwatch_until = 0;
		return;
	}
	if (teamplay->value && (!team_round_going || lights_camera_action > 0))
		return;
	if (BOTLIB_TAC_On())
		return;			// the lifecycle and the clearing loop cover every TAC-mode sniper

	if (self->bot.aim.overwatch_until > level.framenum)
	{
		self->bot.bi.speed = 0;
		VectorClear(self->bot.bi.dir);
		self->bot.bi.actionflags |= ACTION_HOLDPOS;
		vec3_t watch;
		if (BOTLIB_WatchTarget(self, watch))
			VectorCopy(watch, self->bot.bi.look_at);
		hear_look(self);
		return;
	}

	if (self->bot.state == BOT_MOVE_STATE_NAV && self->bot.goal_node == INVALID && self->bot.current_node != INVALID &&
		self->bot.aim.overwatch_until == 0 && BOTLIB_HUMAN_NodeSniperWeight(self->bot.current_node) > 0.15f)
	{
		self->bot.aim.overwatch_until = level.framenum + (int)((15.f + 20.f * random()) * HZ);
		if (bot_debug->value)
			gi.dprintf("%s sets up overwatch at node %d (sniper weight %.2f)\n", self->client->pers.netname,
				self->bot.current_node, BOTLIB_HUMAN_NodeSniperWeight(self->bot.current_node));
	}
	else if (self->bot.aim.overwatch_until != 0 && self->bot.aim.overwatch_until <= level.framenum && self->bot.goal_node != INVALID)
		self->bot.aim.overwatch_until = 0;
}


// ---------------------------------------------------------------------------
// Rifleman lifecycle (Phase D, doc/bots-spec.md section 25). With roles on each
// rifleman (pair, flank, solo) gets a hotspot at round start (botlib_tac.c) and:
//
//   RUN    runs there, during the countdown too
//   HOLD   2-5 s watching the danger-pair killer cells (gaze), then pushes to the
//          next hotspot toward the enemy along the same corridor (RUN again)
//
// Pair members bound: the lower entity pushes first, its partner follows when it
// has arrived or 1.5 s later. A widow plays by solo rules. Fights are detours
// (the bot walks back to its hotspot afterwards); a teammate's fight within
// ~600u may pull a holding bot in for a few seconds. When the chain is
// exhausted, or after 45 s, the clearing loop takes over.
// ---------------------------------------------------------------------------

static const char *rf_state_name(int st)
{
	switch (st)
	{
	case BOTLIB_HS_RUN: return "RUN";
	case BOTLIB_HS_HOLD: return "HOLD";
	case BOTLIB_HS_WAIT: return "WAIT";
	case BOTLIB_HS_DONE: return "DONE";
	}
	return "NONE";
}

static void rf_set_state(edict_t *self, int st)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (bot_debug->value && st != a->hs_state)
		gi.dprintf("%s rifle %s -> %s hotspot %d node %d margin %.1fs (frame %d, round %.1fs)\n", self->client->pers.netname, rf_state_name(a->hs_state),
			rf_state_name(st), a->hs_idx, a->hs_node, a->hs_node != INVALID ? BOTLIB_TAC_Margin(self->client->resp.team, a->hs_node) : 0.f,
			level.framenum, BOTLIB_TAC_SecondsSinceAction());
	if (a->hs_state == BOTLIB_HS_HOLD && st != BOTLIB_HS_HOLD)
		a->overwatch_until = 0;
	a->hs_state = st;
	a->hs_frame = level.framenum;
}

qboolean BOTLIB_RifleActive(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (!self->is_bot || !self->client || !bot_aim->value || !BOTLIB_TAC_On())
		return false;
	if (a->role != BOTLIB_ROLE_PAIR && a->role != BOTLIB_ROLE_SOLO && a->role != BOTLIB_ROLE_FLANK)
		return false;
	if (a->hs_round != BOTLIB_TAC_Round() || a->hs_idx < 0 || a->hs_state == BOTLIB_HS_DONE || !BOTLIB_TAC_Ready(self->client->resp.team))
		return false;
	return BOTLIB_RoundFrames() <= RF_LATE_SECONDS * HZ && !cl_eligible(self);
}

void BOTLIB_RifleRoundStart(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	a->hs_state = BOTLIB_HS_NONE;
	a->hs_frame = level.framenum;
	a->hs_repath_frame = 0;
	a->overwatch_until = 0;
	a->gaze_next = 0;
	if (IS_ALIVE(self) && a->hs_idx >= 0)
	{
		self->bot.state = BOT_MOVE_STATE_NAV;
		self->bot.goal_node = INVALID;
		self->bot.node_list_count = 0;
	}
}

// Path to the hotspot node; refuses routes that wade
static qboolean rf_goto(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (a->hs_node == INVALID)
		return false;
	if (BOTLIB_CanGotoNode(self, nodes[a->hs_node].nodenum, false) && !BOTLIB_PathWet(self))
		return true;
	self->bot.goal_node = INVALID;
	self->bot.node_list_count = 0;
	return false;
}

static void rf_done(edict_t *self)
{
	rf_set_state(self, BOTLIB_HS_DONE);
	self->bot.aim.overwatch_until = 0;
	self->bot.state = BOT_MOVE_STATE_NAV;
	self->bot.goal_node = INVALID;
	self->bot.node_list_count = 0;
}

// Move on to another hotspot (a push, or an alternative when the path failed)
static qboolean rf_take(edict_t *self, int idx, qboolean offset)
{
	bot_aim_state_t *a = &self->bot.aim;
	int node = BOTLIB_TAC_HotspotStand(self, idx, offset);
	if (node == INVALID)
		return false;
	BOTLIB_TAC_HotspotMoved(self, a->hs_idx, idx);
	a->hs_idx = idx;
	a->hs_node = node;
	a->hs_offset = offset;
	a->hs_visited |= 1u << idx;
	a->hs_pushes++;
	a->hs_repath_frame = 0;
	rf_set_state(self, BOTLIB_HS_RUN);
	return true;
}

// The current hotspot cannot be reached: the next one toward the enemy, or give up
static void rf_failed(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	for (int i = 3; i > 0; i--) a->hs_bad[i] = a->hs_bad[i - 1];
	a->hs_bad[0] = a->hs_node;
	BOTLIB_TAC_HotspotBad(self, a->hs_node);
	int idx = BOTLIB_TAC_NextHotspot(self, a->hs_idx, a->hs_visited);
	if (idx < 0 || a->hs_pushes >= 6 || !rf_take(self, idx, a->hs_offset))
	{
		if (bot_debug->value)
			gi.dprintf("%s rifle: no path to hotspot node %d, clearing\n", self->client->pers.netname, a->hs_node);
		rf_done(self);
	}
	else
		a->hs_pushes--;		// an alternative is not a push
}

static void rf_start_hold(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	rf_set_state(self, BOTLIB_HS_HOLD);
	a->hs_hold_len = (int)((1.5f + 1.5f * random()) * HZ);
	a->sn_peek_next = level.framenum + (int)((0.2f + 0.3f * random()) * HZ);
	a->sn_peek_until = 0;
	a->sn_peek_side = random() < 0.5f ? 1.f : -1.f;
	// Ground the enemy cannot have reached yet: pass through, no hold. The opening
	// spot counts too while it is well on our side (humans are at the front by ACTION)
	if ((a->hs_pushes > 0 || BOTLIB_TAC_Margin(self->client->resp.team, a->hs_node) >= RF_OPEN_PASS_MARGIN) &&
		BOTLIB_TAC_SafeTime(self->client->resp.team, a->hs_node) > 0.5f)
	{
		a->hs_hold_len = 0;
		if (bot_debug->value)
			gi.dprintf("%s rifle: free pass at node %d (safe %.1fs, round %.1fs)\n", self->client->pers.netname, a->hs_node,
				BOTLIB_TAC_SafeTime(self->client->resp.team, a->hs_node), BOTLIB_TAC_SecondsSinceAction());
	}
	a->overwatch_until = level.framenum + (int)(2 * HZ);
	self->bot.state = BOT_MOVE_STATE_NAV;
	self->bot.goal_node = INVALID;
	self->bot.node_list_count = 0;
}

// ---------------------------------------------------------------------------
// Intel detours (Phase 9 V). A rifleman that acts on a team callout walks to the vantage or
// intercept node botlib_tac.c picked, holds there for a moment looking at where the predicted
// path comes into view, then returns to its hotspot / clearing loop.
// ---------------------------------------------------------------------------
#define IV_NONE	0
#define IV_GO	1
#define IV_HOLD	2
#define IV_MAXB	64
static struct { int state, node, kind, until, hold_until, repath; } iv_tab[IV_MAXB];

static int *iv_state(edict_t *self)
{
	int i = (int)(self - g_edicts);
	static int none;
	none = IV_NONE;
	return (i >= 1 && i < IV_MAXB) ? &iv_tab[i].state : &none;
}

static void iv_end(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	int i = (int)(self - g_edicts);
	if (i < 1 || i >= IV_MAXB || iv_tab[i].state == IV_NONE)
		return;
	iv_tab[i].state = IV_NONE;
	a->overwatch_until = 0;
	self->bot.state = BOT_MOVE_STATE_NAV;
	self->bot.goal_node = INVALID;
	self->bot.node_list_count = 0;
	if (BOTLIB_RifleActive(self))
	{
		rf_set_state(self, BOTLIB_HS_RUN);		// back to the hotspot
		a->hs_repath_frame = 0;
		a->hs_help_until = 0;
	}
}

static void iv_poll(edict_t *self, int i)
{
	bot_aim_state_t *a = &self->bot.aim;
	int kind, node;
	vec3_t look;
	if (!BOTLIB_TAC_IntelOrder(self, &kind, &node, look) || in_fight(a) || self->bot.touching_ladder || self->waterlevel > 1)
		return;
	if (node != self->bot.current_node && (!BOTLIB_CanGotoNode(self, nodes[node].nodenum, false) || BOTLIB_PathWet(self)))
	{
		self->bot.goal_node = INVALID;
		self->bot.node_list_count = 0;
		return;
	}
	iv_tab[i].state = IV_GO;
	iv_tab[i].node = node;
	iv_tab[i].kind = kind;
	iv_tab[i].until = level.framenum + 9 * HZ;
	iv_tab[i].repath = level.framenum + HZ;
	a->overwatch_until = 0;
	BOTLIB_TAC_IntelActed(self, kind, node);
}

// True while the detour owns the bot (movement and look)
static qboolean iv_drive(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	int i = (int)(self - g_edicts);
	if (i < 1 || i >= IV_MAXB || !self->is_bot)
		return false;
	if (iv_tab[i].state == IV_NONE)
	{
		if (!team_round_going || lights_camera_action > 0)
			return false;
		iv_poll(self, i);
		if (iv_tab[i].state == IV_NONE)
			return false;
	}
	if (!team_round_going || lights_camera_action > 0 || level.framenum > iv_tab[i].until || self->bot.touching_ladder || self->waterlevel > 1)
	{
		iv_end(self);
		return false;
	}
	if (in_fight(a))
		return false;			// the fight owns the bot; the deadline keeps running
	if (iv_tab[i].state == IV_GO)
	{
		if (sn_arrived(self, iv_tab[i].node) || (self->bot.node_list_count == 0 && VectorDistance(self->s.origin, nodes[iv_tab[i].node].origin) < 100.f))
		{
			iv_tab[i].state = IV_HOLD;
			iv_tab[i].hold_until = level.framenum + (int)((2.5f + 2.f * random()) * HZ * BOTLIB_PERSONA_HoldScale(self));
			iv_tab[i].until = iv_tab[i].hold_until + HZ;
			a->sn_peek_next = level.framenum + (int)((0.3f + 0.3f * random()) * HZ);
			a->sn_peek_until = 0;
			a->sn_peek_side = random() < 0.5f ? 1.f : -1.f;
			self->bot.goal_node = INVALID;
			self->bot.node_list_count = 0;
		}
		else
		{
			if (self->bot.goal_node != iv_tab[i].node && level.framenum >= iv_tab[i].repath)
			{
				iv_tab[i].repath = level.framenum + HZ;
				if (!BOTLIB_CanGotoNode(self, nodes[iv_tab[i].node].nodenum, false) || BOTLIB_PathWet(self))
				{
					iv_end(self);
					return false;
				}
			}
			return true;
		}
	}
	a->overwatch_until = level.framenum + (int)(2 * HZ);
	vec3_t watch;
	if (BOTLIB_WatchTarget(self, watch))
		VectorCopy(watch, self->bot.bi.look_at);
	hear_look(self);
	hold_peek(self, iv_tab[i].node, INV_AMMO(self, KEV_NUM) > 0, "intel hold");
	if (level.framenum >= iv_tab[i].hold_until)
		iv_end(self);
	return true;
}

// Telemetry: what the bot is doing now, first match wins (tools/demomine/README.md, telemetry section)
const char *BOTLIB_ModeName(edict_t *self)
{
	static const char *const adv_go[] = { "adv_vantage_go", "adv_ambush_go", "adv_flank_go", "adv_hold_go" };
	static const char *const adv_hold[] = { "adv_vantage_hold", "adv_ambush_hold", "adv_flank_hold", "adv_hold_hold" };
	bot_aim_state_t *a = &self->bot.aim;
	int i = (int)(self - g_edicts), round = BOTLIB_TAC_Round();
	const char *m;

	if (in_fight(a))
		return "fight";
	if (BOTLIB_IntentOn())
		return BOTLIB_IntentModeName(self);
	if (i >= 1 && i < IV_MAXB && iv_tab[i].state != IV_NONE)
	{
		int k = BOTLIB_TAC_IntelMode(self) & 3;
		return iv_tab[i].state == IV_GO ? adv_go[k] : adv_hold[k];
	}
	if (a->sn_state != BOTLIB_SN_NONE && a->sn_round == round)
	{
		switch (a->sn_state)
		{
		case BOTLIB_SN_TRAVEL: return "perch_travel";
		case BOTLIB_SN_HOLD: return "perch_hold";
		case BOTLIB_SN_RELOCATE: return "perch_relocate";
		case BOTLIB_SN_RETREAT: return "perch_retreat";
		}
	}
	if ((m = BOTLIB_POLICY_ModeName(self)) != NULL)
		return m;
	if (a->cl_state != 0 && a->cl_round == round)
		return a->cl_state == CL_LOOK ? "search_look" : "search_go";
	if (a->hs_round == round)
	{
		switch (a->hs_state)
		{
		case BOTLIB_HS_RUN: return "hotspot_run";
		case BOTLIB_HS_HOLD: return "hotspot_hold";
		case BOTLIB_HS_WAIT: return "hotspot_wait";
		}
	}
	if (self->bot.tele_goal == TELE_GOAL_HUNT)
		return "hunt";
	if (a->overwatch_until > level.framenum)
		return "overwatch";
	if (a->position_hold_until > level.framenum)
		return "hold";
	if (a->engaged)
		return "fight_lost";
	return "roam";
}

qboolean BOTLIB_RifleGoal(edict_t *self)
{
	if (*iv_state(self) != IV_NONE)
		return true;			// an intel detour owns the goal (iv_drive paths it)
	bot_aim_state_t *a = &self->bot.aim;
	if (!BOTLIB_RifleActive(self))
		return cl_goal(self);
	if (self->bot.current_node == INVALID || self->waterlevel > 1)
		return false;
	if (a->hs_state == BOTLIB_HS_HOLD || a->hs_state == BOTLIB_HS_WAIT)
		return true;			// BOTLIB_RifleDrive decides when to move on
	if (a->hs_state == BOTLIB_HS_NONE)
		rf_set_state(self, BOTLIB_HS_RUN);
	if (sn_arrived(self, a->hs_node))
	{
		rf_start_hold(self);
		return true;
	}
	if (rf_goto(self))
		return true;
	rf_failed(self);
	return BOTLIB_RifleActive(self) || cl_goal(self);
}

// The pair partner as a driven bot (NULL: solo rules)
static edict_t *rf_mate(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (a->role != BOTLIB_ROLE_PAIR || !a->role_mate)
		return NULL;
	edict_t *m = &g_edicts[a->role_mate];
	if (!m->inuse || !m->is_bot || !m->client || !IS_ALIVE(m) || m->health <= 0 || m->bot.aim.hs_round != a->hs_round ||
		m->bot.aim.role != BOTLIB_ROLE_PAIR || m->bot.aim.hs_state == BOTLIB_HS_DONE || m->bot.aim.hs_idx < 0)
		return NULL;
	return m;
}

// A teammate in a fight within ~600u: go and look (detour of a few seconds)
static qboolean rf_help(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	int team = self->client->resp.team;
	for (int i = 0; i < num_players; i++)
	{
		edict_t *e = players[i];
		if (!e || e == self || !e->inuse || !e->is_bot || !e->client || e->client->resp.team != team || !IS_ALIVE(e)) continue;
		if (!e->bot.aim.engaged || !e->enemy || !e->enemy->inuse || e->enemy->health <= 0) continue;
		if (VectorDistance(self->s.origin, e->s.origin) > RF_HELP_DIST) continue;
		int node = e->enemy->bot.current_node;
		if (node == INVALID || node >= numnodes || node == self->bot.current_node) continue;
		if (BOTLIB_CanGotoNode(self, nodes[node].nodenum, false) && !BOTLIB_PathWet(self))
		{
			a->hs_help_until = level.framenum + (int)(6 * HZ);
			if (bot_debug->value)
				gi.dprintf("%s rifle helps %s (enemy node %d)\n", self->client->pers.netname, e->client->pers.netname, node);
			rf_set_state(self, BOTLIB_HS_RUN);
			return true;
		}
		self->bot.goal_node = INVALID;
		self->bot.node_list_count = 0;
	}
	return false;
}

void BOTLIB_RifleDrive(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (!BOTLIB_RifleActive(self))
		return;
	if (in_fight(a) || self->bot.touching_ladder || self->waterlevel > 1)
		return;

	qboolean live = team_round_going && lights_camera_action <= 0;
	if (a->hs_state == BOTLIB_HS_NONE)
		return;			// BOTLIB_RifleGoal starts it

	if (a->hs_state == BOTLIB_HS_RUN)
	{
		if (sn_arrived(self, a->hs_node))
		{
			rf_start_hold(self);
			return;
		}
		if (level.framenum - a->hs_frame > 25 * HZ && a->hs_help_until < level.framenum)
		{
			rf_failed(self);
			return;
		}
		// A fight (or anything else) took the goal: head for the hotspot again
		if (self->bot.goal_node != a->hs_node && level.framenum >= a->hs_repath_frame && level.framenum >= a->hs_help_until)
		{
			a->hs_repath_frame = level.framenum + (int)(1.0f * HZ);
			if (!rf_goto(self))
				rf_failed(self);
		}
		return;
	}

	// ---- HOLD / WAIT
	if (!live)
		a->hs_frame = level.framenum;		// the hold counts from ACTION
	float dwell = (level.framenum - a->hs_frame) * FRAMETIME;
	a->overwatch_until = level.framenum + (int)(2 * HZ);
	if (VectorDistanceXY(self->s.origin, nodes[a->hs_node].origin) > 200.f)
	{
		rf_set_state(self, BOTLIB_HS_RUN);	// a fight pushed us off the spot: walk back
		a->hs_repath_frame = 0;
		return;
	}
	vec3_t watch;
	if (BOTLIB_WatchTarget(self, watch))
		VectorCopy(watch, self->bot.bi.look_at);		// BOTLIB_TAC_Gaze overrides it when a danger cell is in view
	hear_look(self);
	if (!live)
	{
		hold_stand(self, INV_AMMO(self, KEV_NUM) > 0);
		return;
	}
	hold_peek(self, a->hs_node, INV_AMMO(self, KEV_NUM) > 0, "rifle hold");

	// The enemy should have shown up here by now: they are elsewhere, go find them
	float safe = BOTLIB_TAC_SafeTime(self->client->resp.team, a->hs_node);
	qboolean stale = (dwell >= 1.2f && safe <= -3.f && seen_ago(a) > 2.f);
	edict_t *mate = rf_mate(self);
	qboolean leader = (!mate || self < mate);
	int next = -1;
	if (leader)
	{
		if (dwell < a->hs_hold_len * FRAMETIME && !stale)
		{
			if (dwell >= 1.0f && level.framenum >= a->hs_repath_frame)
			{
				a->hs_repath_frame = level.framenum + (int)(1.0f * HZ);
				if (rf_help(self))
					return;
			}
			return;
		}
		// the partner should be on its spot (or late enough that we go regardless)
		if (!stale && mate && mate->bot.aim.hs_state == BOTLIB_HS_RUN && dwell < a->hs_hold_len * FRAMETIME + 3.0f)
			return;
		if (stale && dwell >= a->hs_hold_len * FRAMETIME && bot_debug->value)
			gi.dprintf("%s rifle hold timeout at node %d (safe %.1fs, unseen %.1fs, round %.1fs)\n", self->client->pers.netname, a->hs_node, safe,
				seen_ago(a), BOTLIB_TAC_SecondsSinceAction());
		next = BOTLIB_TAC_NextHotspot(self, a->hs_idx, a->hs_visited);
		if (next < 0 || a->hs_pushes >= 6)
		{
			if (bot_debug->value)
				gi.dprintf("%s rifle: end of the corridor (%d pushes), clearing\n", self->client->pers.netname, a->hs_pushes);
			rf_done(self);
			return;
		}
	}
	else
	{
		// follower: bound after the leader, never more than ~1.5 s behind its start
		bot_aim_state_t *la = &mate->bot.aim;
		qboolean lead_moved = (la->hs_idx != a->hs_idx && (la->hs_state == BOTLIB_HS_RUN || la->hs_state == BOTLIB_HS_HOLD));
		if (lead_moved && (la->hs_state == BOTLIB_HS_HOLD || (level.framenum - la->hs_frame) * FRAMETIME >= RF_BOUND_GAP))
			next = la->hs_idx;
		else if (dwell > a->hs_hold_len * FRAMETIME + 3.0f)
			next = BOTLIB_TAC_NextHotspot(self, a->hs_idx, a->hs_visited);		// leader stalled: go on our own
		if (next < 0)
			return;
	}
	if (bot_debug->value)
		gi.dprintf("%s rifle pushes %d -> %d (%s%s, round %.1fs)\n", self->client->pers.netname, a->hs_idx, next, mate ? "pair " : "solo",
			mate ? (leader ? "leader" : "follower") : "", BOTLIB_TAC_SecondsSinceAction());
	if (!rf_take(self, next, a->hs_offset))
		rf_done(self);
	else if (!rf_goto(self))
		rf_failed(self);
}


// ---------------------------------------------------------------------------
// bot_postkill: a kill ends a fight and changes the round, and humans move on. The killer and the bots
// that heard or saw it leave their holds for a few seconds unless an enemy shows. Hotspot holds hand
// over to the clearing loop, as bot_policy does; snipers have their own relocation after a kill.
// ---------------------------------------------------------------------------
#define PK_HEAR 1200.f		// as POL_HEAR

void BOTLIB_PostKillNote(edict_t *victim, edict_t *attacker)
{
	BOTLIB_PersKillNote(victim, attacker);	// bot_ktail: the killer's spray past the kill (botlib_pers.c)
	// a mate's death: the killer was in sight of the spot (the TAC hook a frame later no longer knows who it was)
	if (victim->client && attacker && attacker != victim && attacker->client && teamplay->value && victim->client->resp.team &&
		attacker->client->resp.team != victim->client->resp.team && attacker->client->resp.team != NOTEAM)
		BOTLIB_ModelHuntContact(victim->client->resp.team, attacker, victim->s.origin, BOTLIB_HUNT_DEATH);
	const qboolean intent = BOTLIB_IntentOn();
	if ((!bot_postkill->value && !intent) || !bot_aim->value || !victim->client || !attacker || attacker == victim || !attacker->client)
		return;
	if (teamplay->value && (!team_round_going || lights_camera_action > 0))
		return;
	for (int i = 0; i < num_players; i++)
	{
		edict_t *b = players[i];
		if (!b || b == victim || !b->inuse || !b->is_bot || !b->client || !IS_ALIVE(b))
			continue;
		if (b != attacker && VectorDistance(b->s.origin, victim->s.origin) >= PK_HEAR)
		{
			vec3_t eye;
			VectorCopy(b->s.origin, eye);
			eye[2] += b->viewheight;
			if (gi.trace(eye, NULL, NULL, victim->s.origin, b, MASK_SOLID).fraction < 1.0f)
				continue;
		}
		if (intent)
			b->bot.intent_kill_frame = level.framenum;
		else
			b->bot.aim.postkill_until = level.framenum + (int)((2.5f + 2.0f * random()) * HZ);
	}
}

void BOTLIB_PostKillDrive(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (!a->postkill_until)
		return;
	if (a->postkill_until <= level.framenum || !bot_postkill->value || (teamplay->value && !team_round_going) || self->bot.see_enemies ||
		(in_fight(a) && a->percept_enemy && a->percept_enemy->inuse && a->percept_enemy->health > 0))
	{
		a->postkill_until = 0;		// time is up, or another enemy: the fight owns the bot
		return;
	}
	if (BOTLIB_IsSniperRole(self) || self->client->bandaging || self->bot.touching_ladder || self->waterlevel > 1)
		return;
	a->engaged = false;
	a->percept_enemy = NULL;
	a->position_hold_until = 0;
	a->overwatch_until = 0;
	if (a->hs_state == BOTLIB_HS_HOLD || a->hs_state == BOTLIB_HS_WAIT)
		a->hs_state = BOTLIB_HS_DONE;
	if (a->cl_state == CL_LOOK)
		a->cl_state = 0;
	if (*iv_state(self) == IV_HOLD)
		iv_end(self);
	if (self->bot.state != BOT_MOVE_STATE_MOVE || self->bot.goal_node == INVALID)
	{
		self->bot.state = BOT_MOVE_STATE_NAV;
		BOTLIB_PickLongRangeGoal(self);
	}
}

// ---------------------------------------------------------------------------
// bot_uprange (#233): riflemen up high trade badly at range (half the human kills per visible minute,
// the nearest visible enemy ~170u farther). A rifleman a storey above his spawn whose target (400u+ away)
// stays farther than N for 2 s, who has seen enemies for 3 s without firing or without landing a hit, or
// who lost sight of a live enemy 3-8 s ago, ends his hotspot hold and walks (up to 9 s) to lower ground within N of the enemy; the fight resumes there.
// ---------------------------------------------------------------------------
// bot_uprange = N (u), the walk-down range
static float ur_range(void)
{
	return bot_uprange->value;
}

// bot_debug: why up-high riflemen with a visible enemy do or don't walk down (frames summed over bots, events counted)
enum { URW_NONE, URW_LASTSEEN, URW_NOTSEE, URW_TIMER, URW_COOL, URW_NONODE, URW_NOGO, URW_WET, URW_FIRED, URW_WALK, URW_N };
static const char *const ur_why_name[URW_N] = { "none", "lastseen", "notsee", "timer", "cool", "nonode", "nogo", "wet", "fired", "walk" };
static unsigned ur_frames[URW_N + 1], ur_ev[URW_N], ur_up, ur_vis, ur_viscone, ur_visoff, ur_see, ur_endwhy[5];
static int ur_last_print;
static qboolean ur_eligible(edict_t *self);
// bot_debug: fire-gate cone frames of riflemen, up high [1] vs not [0]. Off-cone rejects split by cause: on a ladder or in the air,
// the aim not driving the view this frame (stale command), the view lagging the command (cmd-view > cone), the command itself
// off the target (cmd-target > cone), both, neither (the two errors add up)
enum { URC_LAD, URC_AIR, URC_NOAIM, URC_LAG, URC_CMD, URC_BOTH, URC_NEI, URC_N };
static const char *const urc_name[URC_N] = { "ladder", "air", "noaim", "lag", "cmd", "both", "neither" };
// bot_debug: the fire gate's verdict per frame for riflemen with an enemy, up high [1] vs not [0]
static const char *const urf_name[] = { "ok", "reaction", "recoil", "no-cmd", "unsettled", "off-cone", "target-covered", "other" };
#define URF_N ((int)(sizeof(urf_name) / sizeof(urf_name[0])))
static unsigned ur_fw[2][8], ur_nc[2][4], ur_lad[2][2];	// no-cmd: ladder probe on ground / on ladder or air / onset / other; ladder off-cone: on ground / not

void BOTLIB_UpRangeFireStat(edict_t *self, const char *why)
{
	if (!bot_debug->value || !ur_eligible(self) || !self->enemy)
		return;
	int i = 0;
	while (i < URF_N - 1 && (!why || strcmp(why, urf_name[i])))
		i++;
	const int u = BOTLIB_TAC_IsUp(self->client->resp.team, self->s.origin) ? 1 : 0;
	ur_fw[u][i]++;
	if (i == 3)
		ur_nc[u][self->bot.touching_ladder ? (self->groundentity && !OnLadder(self) ? 0 : 1) : level.framenum < self->bot.aim.aim_onset_frame ? 2 : 3]++;
}
static unsigned ur_cn[2], ur_coff[2], ur_cc[2][URC_N], ur_cbig[2][3], ur_cok[2];
static float ur_cdy[2], ur_cdp[2], ur_chw[2], ur_cpit[2], ur_cvy[2], ur_cvp[2], ur_cty[2], ur_ctp[2], ur_ctps[2], ur_cvps[2];
static unsigned ur_caim[2];

static float ur_sp(float a)
{
	a = anglemod(a);
	return a >= 180.f ? a - 360.f : a;
}

// bot_debug: the fire gate's cone check for riflemen, up high [1] vs not [0]; off-cone frames split into yaw and pitch error
void BOTLIB_UpRangeConeStat(edict_t *self, float hw, qboolean off_cone, const vec3_t to)
{
	if (!bot_debug->value || !ur_eligible(self))
		return;
	bot_aim_state_t *a = &self->bot.aim;
	const int u = BOTLIB_TAC_IsUp(self->client->resp.team, self->s.origin) ? 1 : 0;
	vec3_t ang;
	vectoangles((float *)to, ang);
	float tp = ur_sp(ang[PITCH]), vp = ur_sp(self->client->v_angle[PITCH]);
	ur_cn[u]++;
	ur_cpit[u] += tp;	// signed: + target below the eyes
	if (!off_cone)
	{
		ur_cok[u]++;
		return;
	}
	ur_coff[u]++;
	float dy = fabsf(ur_sp(ang[YAW] - self->client->v_angle[YAW]));
	ur_cdy[u] += dy;
	ur_cdp[u] += fabsf(tp - vp);
	ur_chw[u] += hw;
	float tot = sqrtf(dy * dy + (tp - vp) * (tp - vp));
	ur_cbig[u][tot < 20.f ? 0 : tot < 45.f ? 1 : 2]++;
	int c;
	if (self->bot.touching_ladder)
	{
		c = URC_LAD;
		ur_lad[u][self->groundentity && !OnLadder(self) ? 0 : 1]++;
	}
	else if (!self->groundentity)
		c = URC_AIR;
	else if (a->hl_aim_frame != level.framenum)
		c = URC_NOAIM;
	else
	{
		float vy = ur_sp(a->cmd_yaw - self->client->v_angle[YAW]), vpp = a->cmd_pitch - vp;	// command - view
		float ty = ur_sp(a->cmd_yaw - ang[YAW]), tpp = a->cmd_pitch - tp;					// command - target
		ur_caim[u]++;
		ur_cvy[u] += fabsf(vy); ur_cvp[u] += fabsf(vpp); ur_cvps[u] += vpp;
		ur_cty[u] += fabsf(ty); ur_ctp[u] += fabsf(tpp); ur_ctps[u] += tpp;
		qboolean lag = sqrtf(vy * vy + vpp * vpp) > hw, cmd = sqrtf(ty * ty + tpp * tpp) > hw;
		c = lag && cmd ? URC_BOTH : lag ? URC_LAG : cmd ? URC_CMD : URC_NEI;
	}
	ur_cc[u][c]++;
}

static void ur_why(edict_t *self, int why)
{
	self->bot.aim.ur_why = why;
	self->bot.aim.ur_why_frame = level.framenum;
	if (why >= URW_NONODE)
		ur_ev[why]++;
}

static void ur_end(edict_t *self, int why)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (a->ur_until && why >= 0)
		ur_endwhy[why]++;
	a->ur_until = 0;
	a->ur_node = INVALID;
	a->ur_far_frame = a->ur_seen_frame = 0;
}

static qboolean ur_eligible(edict_t *self)
{
	return self->is_bot && self->client && IS_ALIVE(self) && bot_aim->value && !BOTLIB_IsSniperRole(self) &&
		self->client->weapon != FindItemByNum(SNIPER_NUM) && !(teamplay->value && (!team_round_going || lights_camera_action > 0));
}

// Called once per think after the movement layers (bot_debug only)
void BOTLIB_UpRangeStat(edict_t *self)
{
	if (!bot_debug->value || !self->client)
		return;
	if (level.framenum - ur_last_print >= 60 * HZ)
	{
		ur_last_print = level.framenum;
		if (bot_uprange->value > 0.f)
		{
			char buf[512];
			int o = snprintf(buf, sizeof buf, "UPRANGE stats: up %u vis %u viscone %u visoff %u see %u | vis frames by gate:", ur_up, ur_vis, ur_viscone, ur_visoff, ur_see);
			for (int i = 0; i <= URW_N && o < (int)sizeof buf; i++)
				o += snprintf(buf + o, sizeof buf - o, " %s %u", i < URW_N ? ur_why_name[i] : "nocombat", ur_frames[i]);
			gi.dprintf("%s | tries nonode %u nogo %u wet %u fired %u | ends arrived %u close %u timeout %u nogo %u other %u\n", buf,
				ur_ev[URW_NONODE], ur_ev[URW_NOGO], ur_ev[URW_WET], ur_ev[URW_FIRED], ur_endwhy[0], ur_endwhy[1], ur_endwhy[2], ur_endwhy[3], ur_endwhy[4]);
		}
		for (int u = 0; u < 2; u++)
		{
			const float no = (float)(ur_coff[u] ? ur_coff[u] : 1), na = (float)(ur_caim[u] ? ur_caim[u] : 1);
			gi.dprintf("UPRANGE cone %s: n %u offcone %u (%.2f) pitch to target %.1f; offcone mean |dyaw| %.1f |dpitch| %.1f halfwidth %.1f\n", u ? "up" : "down",
				ur_cn[u], ur_coff[u], ur_coff[u] / (float)(ur_cn[u] ? ur_cn[u] : 1), ur_cpit[u] / (ur_cn[u] ? ur_cn[u] : 1),
				ur_cdy[u] / no, ur_cdp[u] / no, ur_chw[u] / no);
			char fb[256];
			int fo = 0;
			for (int i = 0; i < URF_N && fo < (int)sizeof fb; i++)
				fo += snprintf(fb + fo, sizeof fb - fo, " %s %u", urf_name[i], ur_fw[u][i]);
			gi.dprintf("UPRANGE fire %s:%s | no-cmd by ladder-ground %u ladder-on %u onset %u other %u | off-cone ladder ground %u on %u\n", u ? "up" : "down", fb,
				ur_nc[u][0], ur_nc[u][1], ur_nc[u][2], ur_nc[u][3], ur_lad[u][0], ur_lad[u][1]);
			gi.dprintf("UPRANGE split %s: %s %u %s %u %s %u %s %u %s %u %s %u %s %u | err <20 %u 20-45 %u 45+ %u | aimed %u: cmd-view |y| %.1f |p| %.1f p %+.1f; cmd-target |y| %.1f |p| %.1f p %+.1f\n",
				u ? "up" : "down", urc_name[0], ur_cc[u][0], urc_name[1], ur_cc[u][1], urc_name[2], ur_cc[u][2], urc_name[3], ur_cc[u][3], urc_name[4], ur_cc[u][4],
				urc_name[5], ur_cc[u][5], urc_name[6], ur_cc[u][6], ur_cbig[u][0], ur_cbig[u][1], ur_cbig[u][2], ur_caim[u],
				ur_cvy[u] / na, ur_cvp[u] / na, ur_cvps[u] / na, ur_cty[u] / na, ur_ctp[u] / na, ur_ctps[u] / na);
		}
	}
	if (bot_uprange->value <= 0.f)
		return;
	if (!ur_eligible(self) || !self->groundentity || self->bot.touching_ladder || !BOTLIB_TAC_IsUp(self->client->resp.team, self->s.origin))
		return;
	ur_up++;
	qboolean vis = false, cone = false;
	for (int i = 0; i < self->bot.enemies_num; i++)
	{
		if (self->bot.enemies_weight[i] >= 150) cone = vis = true;
		else if (self->bot.enemies_weight[i] >= 100) vis = true;
	}
	if (self->bot.see_enemies) ur_see++;
	if (!vis)
		return;
	ur_vis++;
	if (cone) ur_viscone++; else ur_visoff++;
	bot_aim_state_t *a = &self->bot.aim;
	ur_frames[a->ur_why_frame == level.framenum ? a->ur_why : URW_N]++;
}

qboolean BOTLIB_UpRange(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	const float range = ur_range();
	if (a->ur_call_frame == level.framenum)
		return a->ur_until > level.framenum;	// CombatMove and PositionHold both ask
	a->ur_call_frame = level.framenum;
	if (range <= 0.f || !ur_eligible(self))
	{
		if (a->ur_until || a->ur_far_frame || a->ur_seen_frame) ur_end(self, 4);
		return false;
	}
	if (a->ur_until > level.framenum)
	{
		const int n = a->ur_node;
		const qboolean arrived = n == INVALID || n >= numnodes || sn_arrived(self, n) ||
			(self->bot.node_list_count == 0 && VectorDistance(self->s.origin, nodes[n].origin) < 100.f);
		if (arrived || (self->bot.see_enemies && self->bot.enemy_dist < 400.f))
		{
			ur_end(self, arrived ? 0 : 1);
			return false;
		}
		if (self->bot.goal_node != n && level.framenum >= a->ur_next)
		{
			a->ur_next = level.framenum + HZ;
			if (!BOTLIB_CanGotoNode(self, nodes[n].nodenum, false))
			{
				ur_end(self, 3);
				return false;
			}
		}
		ur_why(self, URW_WALK);
		return true;
	}
	if (a->ur_until)
		ur_end(self, 2);

	if (self->bot.touching_ladder || !self->groundentity || self->waterlevel > 1 || !BOTLIB_TAC_IsUp(self->client->resp.team, self->s.origin))
	{
		a->ur_far_frame = a->ur_seen_frame = 0;
		return false;
	}
	const float since_seen = (level.framenum - a->last_seen_frame) * FRAMETIME;
	const edict_t *lost = a->contact_enemy;
	vec3_t goal;
	float far_s = 0.f, quiet_s = 0.f, nohit_s = 0.f;
	if (since_seen > 2.f)
	{
		a->ur_far_frame = a->ur_seen_frame = 0;
		// Lost sight of a live enemy 3-8 s ago and nothing since: go down after him instead of holding the ledge
		if (since_seen < 3.f || since_seen > 8.f || !a->snap_count || !lost || !lost->inuse || !lost->client || !IS_ALIVE(lost) ||
			self->bot.see_enemies || level.framenum < a->ur_next)
		{
			ur_why(self, URW_LASTSEEN);
			return false;
		}
		VectorCopy(a->snap_org[a->snap_head], goal);
	}
	else
	{
		if (!self->bot.see_enemies || !self->enemy || !self->enemy->inuse)
		{
			ur_why(self, URW_NOTSEE);
			return false;
		}
		if (!a->ur_seen_frame)
			a->ur_seen_frame = level.framenum;
		if (self->bot.enemy_dist > range)
		{
			if (!a->ur_far_frame)
				a->ur_far_frame = level.framenum;
		}
		else
			a->ur_far_frame = 0;
		far_s = a->ur_far_frame ? (level.framenum - a->ur_far_frame) * FRAMETIME : 0.f;
		const int fired = a->last_fire_frame > a->ur_seen_frame ? a->last_fire_frame : a->ur_seen_frame;
		quiet_s = (level.framenum - fired) * FRAMETIME;
		nohit_s = a->en_hit_frame >= a->ur_seen_frame ? 0.f : (level.framenum - a->ur_seen_frame) * FRAMETIME;
		if ((far_s < 2.f && quiet_s < 3.f && nohit_s < 3.f) || self->bot.enemy_dist < 400.f)
		{
			ur_why(self, URW_TIMER);
			return false;
		}
		if (level.framenum < a->ur_next)
		{
			ur_why(self, URW_COOL);
			return false;
		}
		VectorCopy(self->enemy->s.origin, goal);
	}
	a->ur_next = level.framenum + 2 * HZ;
	const char *why = since_seen > 2.f ? "lost sight" : far_s >= 2.f ? "out of range" : quiet_s >= 3.f ? "not firing" : "no hits";
	const int n = BOTLIB_TAC_UpRangeNode(self, goal, range);
	if (n != INVALID && *iv_state(self) != IV_NONE)
		iv_end(self);		// clears the goal: path after it
	const int fail = n == INVALID ? URW_NONODE : !BOTLIB_CanGotoNode(self, nodes[n].nodenum, false) ? URW_NOGO : BOTLIB_PathWet(self) ? URW_WET : 0;
	if (fail)
	{
		ur_why(self, fail);
		if (bot_debug->value)
			gi.dprintf("%s uprange: %s blocked by %s (far %.1fs quiet %.1fs, enemy %.0fu, z %.0f)\n", self->client->pers.netname,
				why, ur_why_name[fail], far_s, quiet_s, VectorDistance(self->s.origin, goal), self->s.origin[2]);
		if (n != INVALID)
		{
			self->bot.goal_node = INVALID;		// iv_end or the failed path left no goal
			self->bot.node_list_count = 0;
		}
		return false;
	}
	ur_why(self, URW_FIRED);
	if (bot_debug->value)
		gi.dprintf("%s uprange: %s (far %.1fs quiet %.1fs nohit %.1fs, enemy %.0fu), down to node %d\n", self->client->pers.netname,
			why, far_s, quiet_s, nohit_s, VectorDistance(self->s.origin, goal), n);
	a->ur_node = n;
	a->ur_until = level.framenum + 9 * HZ;
	a->ur_far_frame = a->ur_seen_frame = 0;
	if (a->hs_state == BOTLIB_HS_RUN || a->hs_state == BOTLIB_HS_HOLD || a->hs_state == BOTLIB_HS_WAIT)
		rf_set_state(self, BOTLIB_HS_DONE);
	a->overwatch_until = 0;
	a->position_hold_until = 0;
	a->dodge_state = 0;		// DODGE_NONE
	return true;
}

// ---------------------------------------------------------------------------
// Positioning hold. The round opens with everyone spreading to their lane;
// once a bot arrives at its opening goal it holds and watches toward the
// enemy side (crouched with a vest) until contact or a few seconds pass,
// then the hunting/help logic takes over. Snipers use BOTLIB_SniperOverwatch.
// ---------------------------------------------------------------------------
void BOTLIB_PositionHold(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	if (!bot_aim->value || !IS_ALIVE(self))
		return;
	if (teamplay->value && lights_camera_action > 0)
		BOTLIB_RememberEnemySide(self); // map knowledge for the round: which way is the enemy side (snipers too: BOTLIB_WatchTarget fallback)
	if (BOTLIB_IsSniperRole(self))
		return;
	if (BOTLIB_UpRange(self))
		return;			// walking down off the high ground (bot_uprange)
	if (iv_drive(self))
		return;
	if (BOTLIB_RifleActive(self))
	{
		BOTLIB_RifleDrive(self);	// the hotspot lifecycle replaces the opening hold
		return;
	}
	if (cl_eligible(self))
	{
		cl_drive(self);
		return;
	}
	if (BOTLIB_TAC_On())
		return;			// the opening hold is the rifle lifecycle's HOLD
	if (!teamplay->value || !team_round_going || lights_camera_action > 0)
		return;
	if (a->engaged || self->bot.touching_ladder || self->waterlevel > 1)
	{
		a->position_hold_until = 0;
		return;
	}

	if (a->position_hold_until > level.framenum)
	{
		self->bot.bi.speed = 0;
		VectorClear(self->bot.bi.dir);
		self->bot.bi.actionflags |= ACTION_HOLDPOS;
		if (INV_AMMO(self, KEV_NUM) > 0 && self->client->weapon != FindItemByNum(SNIPER_NUM)) self->bot.bi.actionflags |= ACTION_CROUCH;
		// Watch a lane we can actually see, not the enemies through the wall
		vec3_t watch;
		if (BOTLIB_WatchTarget(self, watch))
			VectorCopy(watch, self->bot.bi.look_at);
		hear_look(self);
		return;
	}

	// Arrived at the opening goal during the positioning phase?
	if (BOTLIB_RoundFrames() < 20 * HZ && !a->position_held &&
		self->bot.state == BOT_MOVE_STATE_NAV && self->bot.goal_node == INVALID && self->bot.current_node != INVALID &&
		BOTLIB_RoundFrames() > 3 * HZ)
	{
		a->position_held = true;
		a->position_hold_until = level.framenum + (int)((3.f + 5.f * random()) * HZ * BOTLIB_PERSONA_HoldScale(self));
		if (bot_debug->value)
			gi.dprintf("%s holds position at node %d and watches\n", self->client->pers.netname, self->bot.current_node);
	}
}

// A bot_intent hold: the same watch as the drivers' holds
void BOTLIB_HoldLook(edict_t *self)
{
	vec3_t watch;
	if (BOTLIB_WatchTarget(self, watch))
		VectorCopy(watch, self->bot.bi.look_at);
	hear_look(self);
}

// Called between rounds so each round gets one positioning hold
void BOTLIB_PositionHoldReset(edict_t *self)
{
	self->bot.aim.position_held = false;
	self->bot.aim.position_hold_until = 0;
}


// ---------------------------------------------------------------------------
// Watch direction for holds/overwatch. Never "look at the enemies" through
// walls: pick the human fight hotspots (kills) that are actually VISIBLE from
// here, and sweep between them. Falls back to the direction of the enemy
// team's spawn side as it was at round start (map knowledge, not tracking).
// ---------------------------------------------------------------------------
qboolean BOTLIB_WatchTarget(edict_t *self, vec3_t out)
{
	bot_aim_state_t *a = &self->bot.aim;
	vec3_t eyes;
	VectorCopy(self->s.origin, eyes);
	eyes[2] += self->viewheight;

	// Re-pick watch points every few seconds
	if (level.framenum >= a->watch_next_frame)
	{
		a->watch_next_frame = level.framenum + (int)(4 * HZ);
		a->watch_count = 0;
		float best[3] = { 0, 0, 0 };
		for (int i = 0; i < numnodes && a->watch_count <= 3; i++)
		{
			if (!nodes[i].inuse) continue;
			float d = VectorDistance(self->s.origin, nodes[i].origin);
			if (d < 200.f || d > 1800.f) continue;
			float w = BOTLIB_HUMAN_NodeKillWeight(i) + 0.3f * BOTLIB_HUMAN_NodeLateWeight(i);
			if (w <= 0.05f) continue;
			// must be visible from here (eye to a standing head at the node)
			vec3_t pt; VectorCopy(nodes[i].origin, pt); pt[2] += 22;
			trace_t tr = gi.trace(eyes, NULL, NULL, pt, self, MASK_SHOT);
			if (tr.fraction < 1.0f) continue;
			// keep the top 3 by weight (weight * distance preference for far sightlines)
			float score = w * (0.5f + d / 1800.f);
			for (int k = 0; k < 3; k++)
				if (score > best[k])
				{
					for (int m = 2; m > k; m--) { best[m] = best[m - 1]; a->watch_nodes[m] = a->watch_nodes[m - 1]; }
					best[k] = score; a->watch_nodes[k] = i;
					if (a->watch_count < 3) a->watch_count++;
					break;
				}
		}
		a->watch_index = 0;
		a->watch_switch_frame = level.framenum;
	}

	if (a->watch_count > 0)
	{
		// dwell 2-4 s per point, then move to the next
		if (level.framenum - a->watch_switch_frame > (int)((2.f + 2.f * random()) * HZ))
		{
			a->watch_index = (a->watch_index + 1) % a->watch_count;
			a->watch_switch_frame = level.framenum;
		}
		int n = a->watch_nodes[a->watch_index];
		if (n >= 0 && n < numnodes)
		{
			VectorSubtract(nodes[n].origin, self->s.origin, out);
			out[2] += 22;
			return true;
		}
	}

	// Fallback: enemy spawn side as remembered at round start
	if (a->enemy_side_valid)
	{
		VectorCopy(a->enemy_side_dir, out);
		VectorScale(out, 512.f, out);
		out[0] += 120.f * sinf(level.framenum * 0.03f);
		out[1] += 120.f * cosf(level.framenum * 0.03f);
		return true;
	}
	return false;
}

// Remember where the enemy team spawned this round (called during LCA)
void BOTLIB_RememberEnemySide(edict_t *self)
{
	bot_aim_state_t *a = &self->bot.aim;
	vec3_t centroid = { 0, 0, 0 }; int n = 0;
	for (int i = 0; i < num_players; i++)
	{
		edict_t *e = players[i];
		if (!e || !e->inuse || !e->client || e == self || e->solid != SOLID_BBOX || !ACEAI_IsEnemy(self, e)) continue;
		VectorAdd(centroid, e->s.origin, centroid); n++;
	}
	if (!n) { a->enemy_side_valid = false; return; }
	VectorScale(centroid, 1.0f / n, centroid);
	VectorSubtract(centroid, self->s.origin, a->enemy_side_dir);
	a->enemy_side_dir[2] = 0;
	a->enemy_side_valid = VectorNormalize(a->enemy_side_dir) > 64.f;
}
