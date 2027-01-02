#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

void BOTLIB_Init(edict_t* self)
{
	self->classname = "bot";
	self->suicide_timeout = level.framenum + 15.0 * HZ;
	BOTLIB_SteadyReset(self);
	BOTLIB_FirstReset(self);

	self->nav = NULL; //rekkie -- surface data

	self->enemy = NULL;
	self->movetarget = NULL;
	self->last_jumppad_node = INVALID;
	self->bot_strafe = 0;
	self->show_node_links = INVALID;
	self->show_node_links_time = 0;

	// Create dummy spawnpoint in non-training modes
	if (!training->value) {
		self->bot_spawnpoint = G_Spawn();
		self->bot_spawnpoint->botflags = 0;
	}

	//RiEvEr - new node pathing system
	memset(&(self->pathList), 0, sizeof(self->pathList));
	self->pathList.head = self->pathList.tail = NULL;
	//R

	self->client->resp.radio.gender = (self->client->pers.gender == GENDER_FEMALE) ? 1 : 0;

	// Save previous data across the respawn memset
	bot_skill_t prev_skill = self->bot.skill;
	int pId = self->bot.personality.pId;

	memset(&self->bot, 0, sizeof(bot_t));

	// Restore previous data
	self->bot.skill = prev_skill;
	self->bot.personality.pId = pId;

	// Re-derive the aim profile from the restored skills (the profile lives
	// inside bot_t and was just wiped; engagement state correctly starts fresh)
	BOTLIB_AIM_InitProfile(self);

	// Ping
	// Set the average ping this bot will see
	int rng_ping_range = rand() % 5;
	if (rng_ping_range == 0)
		self->bot.bot_baseline_ping = (int)(3 + (random() * 33)); // Low ping bastard
	else if (rng_ping_range <= 3)
		self->bot.bot_baseline_ping = (int)(3 + (random() * 66)); // Average pinger
	else
		self->bot.bot_baseline_ping = (int)(7 + (random() * 227)); // High ping bastard

	// Enemies
	self->bot.old_enemy = NULL;
	self->bot.enemy_in_xhair = false;
	self->bot.enemy_dist = 0;
	self->bot.enemy_height_diff = 0;
	self->bot.enemy_seen_time = 0;
	self->bot.enemy_chase_time = 0;

	//memset(&self->bot.noises, 0, sizeof(int) * MAX_CLIENTS);
	//memset(&self->bot.noise_time, 0, sizeof(int) * MAX_CLIENTS);

	// Nav
	self->bot.state = BOT_MOVE_STATE_NONE; // Init bot navigation
	self->bot.prev_node = INVALID;
	self->bot.current_node = INVALID;
	self->bot.next_node = INVALID;
	self->bot.goal_node = INVALID;
	self->bot.stuck_node = INVALID;
	self->bot.walknode.touched_node = INVALID;
	self->bot.walknode.highlighted_node = INVALID;
	self->bot.walknode.prev_highlighted_node = INVALID;


	// Weapons
	self->bot.last_sniper_zoom_time = 0;
	self->bot.last_weapon_change_time = 0;

	if (teamplay->value) // Reset bot radio at the start of each round
	{
		// Radio
		BOTLIB_PrecacheRadioSounds();
		self->bot.radioTeamReportedIn = false;
		self->bot.radioLastSawAllyTime = 0;
		self->bot.radioTeamReportedInDelay = 75 + (rand() % 101); // Add a random delay between 75 and 175 ricks
		self->bot.radioReportIn = false;
		self->bot.radioReportInTime = 0;
		self->bot.radioReportInDelay = 30 + (rand() % 60); // Add a random delay between 30 and 90 ticks
		self->bot.radioBandaging = false;
		self->bot.radioLastHumanMsg[0] = '\0';
		self->bot.radioReportKills = (rand() % 2); // RNG if this bot will report its kills or not

		// Enemies
		if (ff_afterround->value)
			self->bot.ff_allies_after_rnd = ((rand() % 2) == 0); // 50% chance the bot will attack allies after a TP round ends

		// Update skin to match TP skins
		const char* s = Info_ValueForKey(self->client->pers.userinfo, "skin");
		AssignSkin(self, s, false /* nickChanged */);
	}

	// Bot personalities
	if (bot_personality->value) {
		BOTLIB_LoadBotPersonality(self);

		// Bot skill adjustment based on map and other prefs
		// Simple adjustments for now
		int skillPlus = 0;
		skillPlus += self->bot.personality.map_prefs;
		self->bot.skill.overall += skillPlus; // This will decrease skill if map_prefs is negative, max -1
		if (self->bot.skill.overall > MAX_BOTSKILL)
			self->bot.skill.overall = MAX_BOTSKILL;
	}
}

//rekkie -- Quake3 -- s
//==============
// BOTLIB_BotInputToUserCommand
// Translates bot input to actual Q2 movement calls
//==============
void BOTLIB_BotInputToUserCommand(edict_t* ent, bot_input_t* bi, usercmd_t* ucmd, vec3_t delta_angles, int time)
{
	vec3_t angles, forward, right;
	float f, r, u, m;

	//clear the whole structure
	//memset(ucmd, 0, sizeof(usercmd_t));

	//the duration for the user command in milli seconds
	//ucmd->serverTime = time;
	//ucmd->weapon = bi->weapon;



	//set the buttons
	if (bi->actionflags & ACTION_RESPAWN) ucmd->buttons = BUTTON_ATTACK;
	if (bi->actionflags & ACTION_ATTACK) ucmd->buttons |= BUTTON_ATTACK;
	if (ent->is_bot && BOTLIB_PersKillTail(ent)) ucmd->buttons |= BUTTON_ATTACK;	// bot_ktail (botlib_pers.c)
	if (ent->is_bot) BOTLIB_PersLossTail(ent, ucmd);	// bot_ktail 4 (botlib_pers.c)
	bi->actionflags &= ~ACTION_ATTACK;

	/*
	if (bi->actionflags & ACTION_TALK) ucmd->buttons |= BUTTON_TALK;
	if (bi->actionflags & ACTION_GESTURE) ucmd->buttons |= BUTTON_GESTURE;
	if (bi->actionflags & ACTION_USE) ucmd->buttons |= BUTTON_USE_HOLDABLE;
	if (bi->actionflags & ACTION_WALK) ucmd->buttons |= BUTTON_WALKING;
	if (bi->actionflags & ACTION_AFFIRMATIVE) ucmd->buttons |= BUTTON_AFFIRMATIVE;
	if (bi->actionflags & ACTION_NEGATIVE) ucmd->buttons |= BUTTON_NEGATIVE;
	if (bi->actionflags & ACTION_GETFLAG) ucmd->buttons |= BUTTON_GETFLAG;
	if (bi->actionflags & ACTION_GUARDBASE) ucmd->buttons |= BUTTON_GUARDBASE;
	if (bi->actionflags & ACTION_PATROL) ucmd->buttons |= BUTTON_PATROL;
	if (bi->actionflags & ACTION_FOLLOWME) ucmd->buttons |= BUTTON_FOLLOWME;
	*/



	// Radio wave animations
	// Enemy interaction
	if (bi->radioflags & RADIO_ENEMY_DOWN) BOTLIB_Wave(ent, WAVE_POINT);
	else if (bi->radioflags & RADIO_ENEMY_SIGHTED) BOTLIB_Wave(ent, WAVE_FLIPOFF);
	// Assistance required
	else if (bi->radioflags & RADIO_TAKING_FIRE) BOTLIB_Wave(ent, WAVE_FLIPOFF);
	else if (bi->radioflags & RADIO_IM_HIT) BOTLIB_Wave(ent, WAVE_TAUNT);
	else if (bi->radioflags & RADIO_COVER) BOTLIB_Wave(ent, WAVE_TAUNT);
	// Team reporting
	else if (bi->radioflags & RADIO_TEAM_REPORT_IN) BOTLIB_Wave(ent, WAVE_WAVE);
	else if (bi->radioflags & RADIO_REPORTIN) BOTLIB_Wave(ent, WAVE_SALUTE);
	else if (bi->radioflags & RADIO_TEAMMATE_DOWN) BOTLIB_Wave(ent, WAVE_SALUTE);
	// Directions
	else if (bi->radioflags & RADIO_BACK) BOTLIB_Wave(ent, WAVE_POINT);
	else if (bi->radioflags & RADIO_FORWARD) BOTLIB_Wave(ent, WAVE_POINT);
	else if (bi->radioflags & RADIO_UP) BOTLIB_Wave(ent, WAVE_POINT);
	else if (bi->radioflags & RADIO_DOWN) BOTLIB_Wave(ent, WAVE_POINT);
	else if (bi->radioflags & RADIO_LEFT) BOTLIB_Wave(ent, WAVE_POINT);
	else if (bi->radioflags & RADIO_RIGHT) BOTLIB_Wave(ent, WAVE_POINT);







	ent->bot.bi.radioflags = 0; // Clear radio flags


	// Adjust throwing pitch if using throwing knives
	//if (ent->client->weapon == FindItemByNum(KNIFE_NUM) && ent->client->pers.knife_mode == 1) // Throwing knives
	//	bi->viewangles[PITCH] = BOTLIB_ThrowingKnifePitch(ent);


	//set the view angles
	//NOTE: the ucmd->angles are the angles WITHOUT the delta angles
	ucmd->angles[PITCH] = ANGLE2SHORT(bi->viewangles[PITCH]);
	ucmd->angles[YAW] = ANGLE2SHORT(bi->viewangles[YAW]);
	ucmd->angles[ROLL] = ANGLE2SHORT(bi->viewangles[ROLL]);
	/*
	//subtract the delta angles
	for (j = 0; j < 3; j++) {
		temp = ucmd->angles[j] - delta_angles[j];
		ucmd->angles[j] = temp;
	}
	*/


	if (bi->dir[2])
		angles[PITCH] = bi->viewangles[PITCH];
	else
		angles[PITCH] = 0;
	angles[YAW] = bi->viewangles[YAW];
	angles[ROLL] = 0;

	// No movement
	//if (VectorEmpty(bi->dir)) return;
	if (bi->actionflags & ACTION_HOLDPOS)
	{
		// Kill velocity (a hold that asked for crouch still crouches)
		qboolean hold_crouch = (bi->actionflags & ACTION_CROUCH) != 0;
		bi->actionflags = 0;
		bi->speed = 0;
		if (hold_crouch)
			ucmd->upmove = -SPEED_RUN;
		ent->velocity[0] *= 0.9;
		ent->velocity[1] *= 0.9;
		ent->velocity[2] *= 0.9;

		return;
	}
	else
	{
		//NOTE: movement is relative to the REAL view angles
		//get the horizontal forward and right vector
		AngleVectors(angles, forward, right, NULL);
		//bot input speed is in the range [0, 400] - SPEED_RUN
		//bi->speed = bi->speed * 127 / SPEED_RUN;

		// Cap max speed
		if (bi->speed > SPEED_RUN) bi->speed = SPEED_RUN;
		else if (bi->speed < -SPEED_RUN) bi->speed = -SPEED_RUN;

		//set the view independent movement
		f = DotProduct(forward, bi->dir);
		r = DotProduct(right, bi->dir);
		u = fabs(forward[2]) * bi->dir[2];
		m = fabs(f);

		if (fabs(r) > m) {
			m = fabs(r);
		}

		if (fabs(u) > m) {
			m = fabs(u);
		}

		if (m > 0) {
			f *= bi->speed / m;
			r *= bi->speed / m;
			u *= bi->speed / m;
		}

		if (ent->client->leg_damage && ent->waterlevel < 2) // No jumping if legs are broken (swimming up is still fine)
			u = 0;

		ucmd->forwardmove = f;
		ucmd->sidemove = r;
		ucmd->upmove = u;
	}

	if (bi->actionflags & ACTION_MOVEFORWARD) ucmd->forwardmove = SPEED_RUN; // 127
	if (bi->actionflags & ACTION_MOVEBACK) ucmd->forwardmove = -SPEED_RUN; // -127
	if (bi->actionflags & ACTION_MOVELEFT) ucmd->sidemove = -SPEED_RUN; // -127
	if (bi->actionflags & ACTION_MOVERIGHT) ucmd->sidemove = SPEED_RUN; // 127


	//jump/moveup
//if (bi->actionflags & ACTION_JUMP && ent->client->leg_damage == 0) ucmd->upmove = SPEED_RUN; // 127

	if ((bi->actionflags & ACTION_HOLDJUMP) && (ent->groundentity)) // Stop holding jump if on ground
	{
		bi->actionflags &= ~ACTION_HOLDJUMP;
	}
	if ((bi->actionflags & ACTION_HOLDJUMP)) // Hold jump if in air
	{
		if (ent->groundentity == NULL)
			ucmd->upmove = SPEED_RUN;
		else
			bi->actionflags &= ~ACTION_HOLDJUMP;
	}
	if (bi->actionflags & ACTION_JUMP && ent->client->leg_damage == 0) // Initiate jump if no leg damage
	{
		// Slow down
		//ucmd->forwardmove = 0;
		//ucmd->sidemove = 0;
		//ucmd->upmove = 0;

		//bi->actionflags &= ~ACTION_JUMP;
		//bi->actionflags |= ACTION_HOLDJUMP;
		ucmd->upmove = SPEED_RUN;
		if (ent->groundentity) // Give a slight boost if on ground (bot_subcmd: the same arc at the sub-command length)
			ent->velocity[2] += BOTLIB_SubJumpBoost(), BOTLIB_SubBoostMark(ent);

		ucmd->forwardmove = SPEED_RUN;
	}
	if (bi->actionflags & ACTION_BOXJUMP && ent->client->leg_damage == 0) // Initiate jump if no leg damage
	{
		// Slow down
		//ucmd->forwardmove = 0;
		//ucmd->sidemove = 0;
		//ucmd->upmove = 0;

		//bi->actionflags &= ~ACTION_JUMP;
		//bi->actionflags |= ACTION_HOLDJUMP;
		ucmd->upmove = SPEED_RUN;
		if (ent->groundentity) // Give a slight boost if on ground
			ent->velocity[2] += 325; // 400

		ucmd->forwardmove = SPEED_RUN;
	}
	if (bi->actionflags & ACTION_JUMPPAD && ent->client->leg_damage == 0) // Initiate jump if no leg damage
	{
		// Check the bot is touching a jump node before attempting to jump
		int nodelist[MAX_NODELIST];
		int nodes_touched = BOTLIB_NodeTouchNodes(ent->s.origin, vec3_origin, 8, ent->mins, ent->maxs, nodelist, MAX_NODELIST, INVALID);
		if (nodes_touched && ent->bot.current_node != INVALID && ent->bot.next_node != INVALID)
		{
			for (int i = 0; i < nodes_touched; i++)
			{
				//Com_Printf("%s %s touched node %d\n", __func__, ent->client->pers.netname, nodelist[i]);
				//if (nodes[nodelist[i]].type & NODE_JUMPPAD)
				if (nodes[nodelist[i]].nodenum == ent->bot.current_node)
				{
					//Com_Printf("%s %s touched jump node %d\n", __func__, ent->client->pers.netname, nodelist[i]);
					// Attempt jump
					BOTLIB_DoParabolaJump(ent, nodes[ent->bot.next_node].origin);
					bi->actionflags &= ~ACTION_JUMPPAD;
					break;
				}
			}
		}
	}
	//crouch/movedown
	if (bi->actionflags & ACTION_CROUCH) ucmd->upmove = -SPEED_RUN; // -127

	//ladder - movedown, moveup
	if (bi->actionflags & ACTION_MOVEDOWN)
	{
		ucmd->forwardmove = 50; // jump/move up
		ucmd->upmove = -SPEED_WALK; // crouch

		// Climb velocity only while a ladder (or water) holds the bot
		if (OnLadder(ent) || ent->waterlevel > 0)
		{
			ent->velocity[0] *= 0.25;
			ent->velocity[1] *= 0.25;
			ent->velocity[2] = -100; // Slow decent
		}

		//Com_Printf("%s %s ladder down\n", __func__, ent->client->pers.netname);

		//vec3_t dist;
		//VectorNormalize(dist);
		//VectorScale(dist, 20, ent->velocity); // Apply it
	}
	if (bi->actionflags & ACTION_MOVEUP)
	{
		/*
		// Check we're looking in the direction of a ladder
		qboolean on_ladder = false;
		{
			float yaw_rad = 0;
			vec3_t fwd = { 0 }, end = { 0 };
			trace_t tr;

			yaw_rad = DEG2RAD(ent->s.angles[YAW]);
			fwd[0] = cos(yaw_rad);
			fwd[1] = sin(yaw_rad);

			VectorMA(ent->s.origin, 16, fwd, end);

			tr = gi.trace(ent->s.origin, ent->mins, ent->maxs, end, ent, MASK_PLAYERSOLID);

			on_ladder = ((tr.fraction < 1) && (tr.contents & CONTENTS_LADDER));
		}

		if (on_ladder)
		{
			ent->velocity[2] += 10;
			ucmd->upmove = SPEED_WALK;
			Com_Printf("%s %s ladder up\n", __func__, ent->client->pers.netname);
		}
		*/

		//Com_Printf("%s %s ladder up\n", __func__, ent->client->pers.netname);

		ucmd->forwardmove = SPEED_RUN; // jump/move up
		ucmd->upmove = SPEED_RUN; // jump/move up

		if (OnLadder(ent) || ent->waterlevel > 0)
		{
			ent->velocity[0] *= 0.25;
			ent->velocity[1] *= 0.25;
			ent->velocity[2] = 200; // Slow upward movement
		}

		/*
		// Check if touching ladder with an overly large hitbox
		if (0)
		{
			vec3_t min = { -32, -32, -60 };
			vec3_t max = { 32, 32, 60 };
			trace_t tr = gi.trace(ent->s.origin, min, max, ent->s.origin, ent, MASK_PLAYERSOLID);
			if ((tr.contents & CONTENTS_LADDER) || tr.contents & CONTENTS_SOLID)
			{
				ent->velocity[2] = 200; // Slow upward movement

				//Com_Printf("%s %s ladder up\n", __func__, ent->client->pers.netname);
				return;
			}
		}
		*/

		//ent->movetype == MOVETYPE_FLY;

		/*
		vec3_t dist;
		VectorNormalize(dist);
		VectorScale(dist, 20, ent->velocity); // Apply it

		for (int i = 0; i < 3; i++)
			ent->velocity[i] = 200 * bi->dir[i];
		*/
	}


	// Air control
	//if ((bi->actionflags & ACTION_JUMP) || (bi->actionflags & ACTION_HOLDJUMP))
	//if (ent->groundentity == NULL)
	if (bi->actionflags & ACTION_JUMP)
		//if (0)
	{
		float wishspeed, addspeed, accelspeed, currentspeed;

		wishspeed = VectorNormalize(bi->dir);
		if (wishspeed > SPEED_RUN) wishspeed = SPEED_RUN;

		currentspeed = DotProduct(ent->velocity, bi->dir);

		addspeed = wishspeed - currentspeed;
		addspeed *= 10.1;
		if (addspeed <= 0) {
			return;
		}

		//accelspeed = ent->accel * FRAMETIME * wishspeed;
		accelspeed = SPEED_RUN * FRAMETIME * wishspeed;
		if (accelspeed > addspeed) {
			accelspeed = addspeed;
		}


		/*
		float z = accelspeed * bi->dir[2];
		if (z < 0)
		{
			// Slow down velocity
			//Com_Printf("%s %s velocity %f\n", __func__, ent->client->pers.netname, z);
			ent->velocity[2] += z;
		}
		*/

		ent->velocity[0] += accelspeed * bi->dir[0];
		ent->velocity[1] += accelspeed * bi->dir[1];
		ent->velocity[2] += accelspeed * bi->dir[2];

		//for (i = 0; i < 3; i++) {
		//	ent->velocity[i] += accelspeed * bi->dir[i];
		//	//ent->velocity[i] = accelspeed * bi->dir[i];
		//}
		//Com_Printf("%s %s velocity[%f %f %f]\n", __func__, ent->client->pers.netname, ent->velocity[0], ent->velocity[1], ent->velocity[2]);
	}

	//bi->actionflags = 0; // Clear action flags
	ent->bot.bi.actionflags = 0;
}

int BOTLIB_AutoAdjustSkill(edict_t * self)
{
	int highest_score = 0; // Highest player score
	int score_diff = 0; // Difference between player and best player's score
	float score_percent_diff = 1.0; // Difference in percent between player and best player's score 

	//Init the variable bot skill
	if (self->bot.skill.overall < 1)
		self->bot.skill.overall = bot_skill->value;

	if (self->client == NULL)
		return 0;

	// Get highest score
	for (int i = 0; i <= num_players; i++)
	{
		if (players[i] == NULL || players[i]->client == NULL) continue;

		if (players[i]->client->resp.score > highest_score)
			highest_score = players[i]->client->resp.score;
	}

	// Find the difference between highest score and our score (the gap between two scores)
	if (self->client->resp.score < highest_score)
	{
		score_diff = highest_score - self->client->resp.score; // Get score gap

		if (score_diff > (int)bot_skill_threshold->value) // If the score gap is greater than threshold
		{
			// Get the diff in percent: 1.0 is equal, 0.5 is half the score of the best player. Higher is better.
			// > 0.75 is normal
			// > 0.5 is okay
			// < 0.5 is poor
			score_percent_diff = (float)self->client->resp.score / (float)highest_score;

			if (score_percent_diff >= 0.75)
			{
				self->bot.skill.overall = bot_skill->value;
				//Com_Printf("%s %s adjusting bot skill [-] [%f]\n", __func__, self->client->pers.netname, bot_skill->value);
				return 0; // Normal
			}
			else if (score_percent_diff >= 0.5)
			{
				self->bot.skill.overall = self->bot.skill.overall + 0.25; // Increase bot skill slower

				if (self->bot.skill.overall > (MAX_BOTSKILL - 1)) // Max skill
					self->bot.skill.overall = bot_skill->value; // Scale skill back down to base level

				//Com_Printf("%s %s adjusting bot skill [+] [%f]\n", __func__, self->client->pers.netname, self->bot.skill.overall);

				return 1; // Okay
			}
			else if (score_percent_diff < 0.5)
			{
				self->bot.skill.overall = self->bot.skill.overall + 0.5; // Increase bot skill faster

				if (self->bot.skill.overall > (MAX_BOTSKILL - 1)) // Max skill
					self->bot.skill.overall = bot_skill->value; // Scale skill back down to base level

				//Com_Printf("%s %s adjusting bot skill [+] [%f]\n", __func__, self->client->pers.netname, self->bot.skill.overall);

				return 2; // Poor
			}
		}
	}

	self->bot.skill.overall = bot_skill->value;
	//Com_Printf("%s %s adjusting bot skill [-] [%f]\n", __func__, self->client->pers.netname, bot_skill->value);
	return 0; // Normal

	/*
	PlayerScores player_scores[MAX_CLIENTS]; // All player scores
	int player_id = 0; // Our player id

	// Check if players have completed at least the first round. We only want to adjust skill after players have an established score.
	qboolean completed_a_round = false;
	for (int i = TEAM1; i <= teamCount; i++)
	{
		if (teams[i].score > 0)
		{
			completed_a_round = true;
			break;
		}
	}
	if (completed_a_round == false) // Ignore the first round
		return 0;

	// Init player scores
	for (int i = 0; i <= num_players; i++)
	{
		if (players[i] == self) // If this is us
			player_id = i; // Store our own id

		player_scores[i].playernum = i; // Store the player id

		// Store the score
		if (players[i] == NULL || players[i]->client == NULL)
			player_scores[i].score = 0; // Zero invalid clients
		else
			player_scores[i].score = players[i]->client->resp.score; // Valid client score

		if (player_scores[i].score > highest_score)
			highest_score = player_scores[i].score;
	}

	// Sort scores from highest to lowest
	qsort(player_scores, num_players, sizeof(PlayerScores), BOTLIB_ScoreCompare);

	// Find where we rank
	int rank = 0;
	for (int i = 0; i <= num_players; i++)
	{
		// Only rank against player's with a score
		//if (player_scores[i].score > 0)
			rank++;

		// Break when we find ourself
		if (player_id == player_scores[i].playernum)
			break;
	}

	float percent = ((float)rank / (float)num_players);

	//Com_Printf("%s %s rank[%d of %d] = %f score[%d]\n", __func__, self->client->pers.netname, rank, num_players, percent, self->client->resp.score);

	// If bot score is in the bottom half (50% or greater) adjust its skill so it can aim to be in the top 10%
	if (percent >= 0.75) // Higher is worse
	{
		self->bot.skill.overall = self->bot.skill.overall + 0.5; // Increase bot skill faster

		if (self->bot.skill.overall > MAX_BOTSKILL) // Max skill
			self->bot.skill.overall = MAX_BOTSKILL;

		//Com_Printf("%s %s adjusting bot skill [+] [%d]\n", __func__, self->client->pers.netname, (int)self->bot.skill.overall);
	}
	else if (percent >= 0.5) // Higher is worse
	{
		self->bot.skill.overall = self->bot.skill.overall + 0.25; // Increase bot skill slower

		if (self->bot.skill.overall > MAX_BOTSKILL) // Max skill
			self->bot.skill.overall = MAX_BOTSKILL;

		//Com_Printf("%s %s adjusting bot skill [+] [%d]\n", __func__, self->client->pers.netname, (int)self->bot.skill.overall);
	}
	else // Return skill back to base level
	{
		self->bot.skill.overall = bot_skill->value;
		//Com_Printf("%s %s adjusting bot skill [-] [%d]\n", __func__, self->client->pers.netname, (int)bot_skill->value);
	}

	// Return skill bracket: low, med, high. Used to recommend a weapon and item
	if (percent < 0.25)
		return 0; // Low
	else if (percent < 0.5)
		return 1; // Med

	return 2; // High
	*/
}

static void BOTLIB_Think_Training(edict_t* self)
{
	int botflags = 0;
	
	if (self->bot_spawnpoint)
		botflags = self->bot_spawnpoint->botflags;

	// Do not move if botflags includes BOT_NOMOVE
	if (botflags & BOT_NOMOVE) {
		self->bot.state = BOT_MOVE_STATE_STAND;
	}

	if (botflags & BOT_NOSHOOT) {
		// Does not attack
		self->enemy = NULL;
		self->bot.bi.actionflags &= ~ACTION_ATTACK;
	}

	if (botflags & BOT_IGNORE_PLAYERS) {
		if (self->enemy && !self->enemy->is_bot) {
			self->enemy = NULL;
			self->bot.bi.actionflags &= ~ACTION_ATTACK;
		}
	}

	if (botflags & BOT_IGNORE_BOTS) {
		if (self->enemy && self->enemy->is_bot) {
			self->enemy = NULL;
			self->bot.bi.actionflags &= ~ACTION_ATTACK;
		}
	}
	
}

static void BOTLIB_Think_Client(edict_t* self)
{
	if (level.framenum % 10 == 0) // Update bot info every 10th frame
	{
		// Set self->client->ping to random bot->bot_baseline_ping, then vary by +-3 (ping jitter)
		int ping_jitter = (rand() % 7); // Positive jitter
		if (ping_jitter && (rand() % 1) == 0)
			ping_jitter -= (ping_jitter * 2); // Negative jitter

		self->bot.bot_ping = self->bot.bot_baseline_ping + ping_jitter;
		if (self->bot.bot_ping < 5) self->bot.bot_ping = 1; // Min ping
		self->client->ping = self->bot.bot_ping;
		
		if (bot_reportasclient->value) {
			SV_BotUpdateInfo(self->client->pers.netname, self->bot.bot_ping, self->client->resp.score); // So the server can fake the bot as a 'client'
		}
	}
}

static void BOTLIB_Think_Respawn(edict_t* self, usercmd_t* ucmd)
{

	// If the bot is dead and we're not respawning, then we're leaving the server
	if (self->bot_spawnpoint && self->bot_spawnpoint->botflags & BOT_NORESPAWN) {
		BOTLIB_RemoveBot(self->client->pers.netname);
	}
	// Let's respawn!
	self->client->buttons = 0;
	ucmd->buttons = BUTTON_ATTACK;
}


static void BOTLIB_Think_Gamemode(edict_t* self)
{
	if (BOTLIB_IntentOn()) {
		BOTLIB_IntentThink(self);
		return;
	}
	if (ctf->value) { // CTF Goals
		BOTLIB_CTF_Goals(self);
	} else if (esp->value) { // ESP Goals
		// Do nothing until this is fixed
		BOTLIB_ESP_Goals(self);
	}
	// If nothing else, bot will go into search & destroy mode
	// Check if the bot is in a NAV state (I need a nav) or if NONE
	else if (self->bot.state == BOT_MOVE_STATE_NAV || self->bot.state == BOT_MOVE_STATE_NONE){
		BOTLIB_PickLongRangeGoal(self);
	}

	// Non-teamplay stuck suicide and no training mode
	if (!teamplay->value) {
		if (self->bot.node_travel_time > 120) {
			if (!training->value) {
				killPlayer(self, true);
			}
		}
		// Too often teamplay bots will suicide because there's a bit of waiting around
	} else if (self->bot.node_travel_time > 160 && 
		BOTLIB_RoundFrames() > 60 && 
		!lights_camera_action &&
		!holding_on_tie_check) {
			BOTLIB_PickLongRangeGoal(self);
	}
}

// bot_debug + bot_humanlook: every frame over the spin rate with the filter path that produced it
static void BOTLIB_HLSnapLog(edict_t* self, float view)
{
	float d = anglemod(self->client->ps.viewangles[YAW] - view + 180.f) - 180.f;
	if (fabsf(d) < 300.f * FRAMETIME || !IS_ALIVE(self))
		return;
	gi.dprintf("HLSNAP %d f%d d %.1f path %s step %.1f target %.1f cur %.1f view %.1f cap %.0f vel %.0f age %d fast %.2f turning %d lad %d wl %d eng %d see %d\n",
		self->s.number, level.framenum, d, hl_snap.path, hl_snap.step, hl_snap.target, hl_snap.cur, view, hl_snap.cap, hl_snap.vel, hl_snap.age, hl_snap.fast, hl_snap.turning,
		self->bot.touching_ladder, self->waterlevel, self->bot.aim.engaged, self->bot.see_enemies);
}

///////////////////////////////////////////////////////////////////////
// Main Think function for bot
// bot_jsrc 1 (v76pace, default 0): a tele own field 'mjump' on each ground take-off, naming the stage that set it (path = the
// path follower, directors and arbiter; guard = ledge / link / water guards; pers = persona pace layers; unstick = the stuck
// watchdog; late = the look and climb layers after it; sj = the strafe-jump executor's command; other = an upmove without a jump
// flag) and the route link it is on (jump, pad, box, drop, move, none). Telemetry only: it changes no move.
static cvar_t *bot_jsrc;
static const char *jsrc_link(edict_t *self)
{
	const int cur = self->bot.current_node, next = self->bot.next_node;
	if (self->bot.state != BOT_MOVE_STATE_MOVE || cur == INVALID || next == INVALID || cur >= numnodes || next >= numnodes)
		return "none";
	for (int i = 0; i < nodes[cur].num_links; i++)
		if (nodes[cur].links[i].targetNode == next)
		{
			const int t = nodes[cur].links[i].targetNodeType;
			return t == NODE_JUMP ? "jump" : t == NODE_JUMPPAD ? "pad" : t == NODE_BOXJUMP ? "box" :
				t == NODE_STAND_DROP || t == NODE_CROUCH_DROP ? "drop" : "move";
		}
	return "none";
}
static void jsrc_note(edict_t *self, const usercmd_t *uc, const bot_input_t *s0, const bot_input_t *s1, const bot_input_t *s2,
	const bot_input_t *s3, const usercmd_t *c0, const usercmd_t *c1)
{
	static const char *const stg[7] = { "path", "guard", "pers", "unstick", "late", "sj", "other" };
	static const char *const lnk[6] = { "jump", "pad", "box", "drop", "move", "none" };
	static char tab[7][6][24];
	static qboolean built;
	if (!bot_jsrc)
		bot_jsrc = gi.cvar("bot_jsrc", "0", 0);
	if (!bot_jsrc->value || !self->groundentity || uc->upmove <= 0 || !TELE_OwnOn())
		return;
	if (!built)
	{
		for (int a = 0; a < 7; a++)
			for (int b = 0; b < 6; b++)
				Q_snprintf(tab[a][b], sizeof(tab[a][b]), "%s_%s", stg[a], lnk[b]);
		built = true;
	}
	const int J = ACTION_JUMP | ACTION_BOXJUMP | ACTION_JUMPPAD;
	const int fb = self->bot.bi.actionflags & J;
	int a = c1->upmove != c0->upmove && c1->upmove > 0 ? 5 : (s0->actionflags & J) ? 0 : (s1->actionflags & J) ? 1 :
		(s2->actionflags & J) ? 2 : (s3->actionflags & J) ? 3 : fb ? 4 : 6;
	const char *l = jsrc_link(self);
	int b = 5;
	for (int k = 0; k < 6; k++)
		if (!strcmp(l, lnk[k]))
			b = k;
	TELE_Own(self, TOWN_MJUMP, tab[a][b]);
}

///////////////////////////////////////////////////////////////////////

// bot_tele_own 2: a guard changed the move (the same test as the mmod snapshots)
static qboolean guard_moved(const bot_input_t *x, const bot_input_t *y)
{
	return x->speed != y->speed || !VectorCompare(x->dir, y->dir) ||
		((x->actionflags ^ y->actionflags) & (ACTION_JUMP | ACTION_CROUCH | ACTION_MOVEFORWARD | ACTION_MOVEBACK | ACTION_MOVELEFT | ACTION_MOVERIGHT | ACTION_BOXJUMP));
}

#include "botlib_feedback.inc"

void BOTLIB_Think(edict_t* self)
{
	usercmd_t ucmd;
	bot_input_t own_s0 = self->bot.bi, own_s1 = own_s0, own_s2 = own_s0, lm_s3 = own_s0;	// bot_tele_own / bot_lm snapshots of the move

	//rekkie -- Fake Bot Client -- s
	const char *fire_why = NULL;
	BOTLIB_Think_Client(self);
	//rekkie -- Fake Bot Client -- e

	// Set up client movement
	VectorCopy(self->client->ps.viewangles, self->s.angles);
	VectorSet(self->client->ps.pmove.delta_angles, 0, 0, 0);
	memset(&ucmd, 0, sizeof(ucmd));
	float view_yaw = self->s.angles[YAW];

	// Make bots end intermission and enter the next map (especially useful to change maps when no 'human' players are around)
	if (level.intermission_framenum)
	{
		ucmd.buttons = BUTTON_ANY; // This button is pressed to end the intermission
		goto end_think;
	}

	// Between rounds: settle the team loadout (one sniper + spray) before the
	// next spawn hands out weapons, and reset the per-round opening hold
	BOTLIB_RoleLoadoutBetweenRounds(self);
	if (bot_afterend->value)
		BOTLIB_AfterEndFrame(self);
	BOTLIB_TAC_Update(self); // sides, role table (once per frame, whichever bot thinks first)
	BOTLIB_GapViewFor(self);	// after what is planned for both teams
	if (teamplay->value && !team_round_going)
		BOTLIB_PositionHoldReset(self);

	// Stop trying to think if the bot can't respawn.
	if (!IS_ALIVE(self) && ((gameSettings & GS_ROUNDBASED) || (self->client->respawn_framenum > level.framenum)))
	{
		goto end_think;
	}

	// Respawn logic
	if (self->deadflag == DEAD_DEAD) {
		BOTLIB_Think_Respawn(self, &ucmd);
	}

	// Don't execute thinking code if not alive
	if (self->deadflag != DEAD_NO || self->health <= 0)
	{
		goto end_think;
	}

	// Make the bot brain dead for a period of time
	if (self->bot.pause_time)
	{
		self->bot.pause_time--; // Reduce timer to zero
		self->bot.bi.speed = 0;
		goto end_think; // Skip bot logic
	}

	// darksaint: reduced this to 15 because bots aren't moving quickly enough on spawn and telefrags are happening
	// Original value was 75
	if (level.framenum < 15) // Wait for a little before processing AI on a new map
		goto end_think; // Skip bot logic

	DLOG(BOTLIB_DLogStage(self, NULL));
	BOTLIB_PersKillTailMask(self, true);	// bot_ktail 2 (botlib_pers.c); undone before the command is built
	// Make decisions based on gamemode
	BOTLIB_Think_Gamemode(self);

	if (0) // Always follow player -- && (level.framenum % HZ == 0))
	{
		for (int p = 0; p < num_players; p++) // Cycle based on how many players we find
		{
			if (players[p]->is_bot == false && players[p]->bot.current_node != 0 && players[p]->solid == SOLID_BBOX && players[p]->deadflag == DEAD_NO)
			{
				// Get friendly node
				int n = players[p]->bot.current_node;	// This is for bots and humans. For humans their current node is now updated in p_client.c ClientThink()
				if (n == INVALID)
					continue;

				if (self->bot.goal_node != n)
				{
					Com_Printf("%s %s following %s node %i at %f %f %f\n", __func__, self->client->pers.netname, players[p]->client->pers.netname, n, nodes[n].origin[0], nodes[n].origin[1], nodes[n].origin[2]);
					//BOTLIB_SetGoal(self, n);
				}
			}
		}
	}

	BOTLIB_FindVisibleAllies(self); // Find visible allies
	BOTLIB_Radio(self, &ucmd);
	self->bot.see_enemies = BOTLIB_FindEnemy(self); // Find visible enemies
	BOTLIB_FirstThink(self); // bot_snfirst: who is in the rifle's picture, and since when
	BOTLIB_DrillThink(self); // bot_drill: off unless set
	BOTLIB_AIM_Perceive(self); // Update the perception snapshot ring / engagement state
	if (BOTLIB_GapThink(self))	// bot_gapj: the jump owns the frame, moves included
	{
		BOTLIB_PersKillTailMask(self, false);
		DLOG(BOTLIB_DLogFrame(self, NULL, NULL));
		self->nextthink = level.framenum + 1;
		return;
	}
	if (!BOTLIB_IntentOn())
		BOTLIB_PostKillDrive(self);
	BOTLIB_Reload(self); // Reload the weapon if needed

	// This doesn't mean that the bot sees itself as an enemy
	// self->enemy is which bot the current self->bot is targeting
	if (self->enemy && !BOTLIB_IntentOn())
	{
		// Chase after the new enemy
		if (self->bot.enemy_chase_time < level.framenum && self->enemy->bot.current_node != self->bot.goal_node)
		{
			qboolean chase_enemy = false;
			if ((FindItem(HC_NAME) == self->client->weapon ||
				FindItem(M3_NAME) == self->client->weapon ||
				FindItem(DUAL_NAME) == self->client->weapon ||
				FindItem(KNIFE_NAME) == self->client->weapon)
				&& self->bot.enemy_dist > 200)
			{
				chase_enemy = true;
				self->bot.enemy_chase_time = level.framenum + 1 * HZ; // Delay next call
			}
			else if (FindItem(SNIPER_NAME) == self->client->weapon)// && self->bot.enemy_dist > 1500)
			{
				chase_enemy = false;
				self->bot.enemy_chase_time = level.framenum + (((rand() % 20) + 10) * HZ); // Delay next call
			}
			else if ((FindItem(M4_NAME) == self->client->weapon || FindItem(MP5_NAME) == self->client->weapon) && self->bot.enemy_dist > 1024)
			{
				chase_enemy = true;
				self->bot.enemy_chase_time = level.framenum + (((rand() % 10) + 10) * HZ); // Delay next call
			}

			if (chase_enemy)
			{
				// Get enemy node
				if (BOTLIB_CanGotoNode(self, self->enemy->bot.current_node, false)) // Make sure we can visit the node they're at
				{
					//self->bot.state = BOT_MOVE_STATE_MOVE;
					//BOTLIB_SetGoal(self, self->enemy->bot.current_node);
					//Com_Printf("%s %s visiting enemy %s node %i [delay: %i vs %i] [wep: %s]\n", __func__, self->client->pers.netname, self->enemy->client->pers.netname, self->enemy->bot.current_node, self->bot.enemy_chase_time, level.framenum, self->client->weapon->pickup_name);
				}
			}
		}
	}

	// If the bot is on a slope, raise it up depending on the slope normal and the bot mins/maxs hit box
	{
		self->bot.touch_ground = gi.trace(self->s.origin, self->mins, self->maxs, tv(self->s.origin[0], self->s.origin[1], self->s.origin[2] - 48), self, (MASK_PLAYERSOLID | MASK_OPAQUE));
	}

	BOTLIB_DrillRoute(self); // bot_drill: keep the drill bot on its route
	if (practice_on)
		PRACTICE_Route(self);
	if (self->bot.state == BOT_MOVE_STATE_MOVE || self->bot.state == BOT_MOVE_STATE_WANDER || self->bot.state == BOT_MOVE_STATE_STAND)
	{
		if (!BOTLIB_FightSenseLadder(self))
		{
			BOTLIB_FollowPath(self); // Get current and next node back from nav code.
			BOTLIB_Wander(self, &ucmd);
		}
		if (bot_aim->value)
			BOTLIB_SteadyRoute(self);	// bot_steady 16
		if (bot_aim->value)
			BOTLIB_PathLookAhead(self); // cut corners toward the node after next when safe
		if (bot_aim->value)
			BOTLIB_AvoidObstacle(self); // sidestep poles and posts when forward progress stalls
	}

	if (practice_on)
		PRACTICE_Walk(self, false);

	DLOG(BOTLIB_DLogStage(self, "path"));
	BOTLIB_TouchingLadder(self);
	BOTLIB_Look(self, &ucmd);

	BOTLIB_HumanStateTick(self);
	BOTLIB_LootThink(self);	// bot_loot: a dead player's gun in passing
	BOTLIB_ChooseWeapon(self);
	if (((int)bot_fightsense->value & 2) && self->bot.see_enemies)
		BOTLIB_FightSenseBandage(self);

	// When out of sight of enemies
	if (self->bot.see_enemies == false)
	{
		BOTLIB_Healing(self, &ucmd); // Check if bot needs to heal
		BOTLIB_ReadyWeapon(self); // Change to a better weapon

		// Sniper bots should zoom in before an encounter
		if ((rand() % 10) == 0 && (((int)bot_acquire->value & 2) ? !BOTLIB_AcqLongTravel(self) : (!BOTLIB_IntentOn() && !BOTLIB_SniperLifecycle(self) &&
			!(self->bot.aim.cl_state != 0 && self->bot.aim.cl_round == BOTLIB_TAC_Round()))))
			BOTLIB_SniperZoom(self);	// scoped at the perch, not while running between perches

	}

	if (self->bot.see_enemies)
	{
		// Under bot_aim the fire decision lives in BOTLIB_AIM_CanFire (inside
		// BOTLIB_Attack); the legacy path keeps the enemy_in_xhair pre-gate.
		if (bot_aim->value && self->enemy)
			BOTLIB_Attack(self, &ucmd);

		else if (self->bot.enemy_in_xhair)
			BOTLIB_Attack(self, &ucmd);

		else if (self->client->weapon == FindItemByNum(HC_NUM) && BOTLIB_Infront(self, self->enemy, 0.3))
			BOTLIB_Attack(self, &ucmd);

		else if (self->client->weapon == FindItemByNum(GRENADE_NUM) && BOTLIB_Infront(self, self->enemy, 0.3))
			BOTLIB_Attack(self, &ucmd);
	}
	BOTLIB_AIM_Suppress(self);
	BOTLIB_AIM_BeliefFire(self);

	fire_why = self->bot.aim.fire_why;	// NearCheck resets it
	BOTLIB_AIM_NearCheck(self);

	// Combat movement runs for the whole engagement, including while line of
	// sight is broken (that's when the cover/peek playbook does its work)
	if (BOTLIB_FightSenseMove(self))
		TELE_Own(self, TOWN_MOWN, "fightsense");
	else if (BOTLIB_IntentOn())
	{
		BOTLIB_ModelTraceWander(self);
		BOTLIB_IntentArbiter(self);   // one decision for speed, hops, holds and crouch; safety layers below
		BOTLIB_CoverPost(self);       // bot_cover: a dwell out of an enemy's line stays out of it
		BOTLIB_ModelLegSteer(self);   // bot_countdown 16: a lane leg run straight off an edge while falls are free
	}
	else
	{
		BOTLIB_CombatMove(self);
		BOTLIB_SniperOverwatch(self); // sniper holds a vantage point when nothing is happening
		BOTLIB_PositionHold(self);    // everyone else: hold the lane after the opening, then hunt
	}
	if (practice_on)
		PRACTICE_Walk(self, true);
	DLOG(BOTLIB_DLogStage(self, "arbiter"));
	BOTLIB_MvhBehindLate(self);	// bot_mvh 1: a rebuilt route that starts behind the bot goes on from the node after
	BOTLIB_DialHalf(self);	// bot_dial_log
	// bot_tele_own: snapshots of the move after the arbiter, the guards, the persona pace and the stuck watchdog
	own_s0 = self->bot.bi;
	// bot_tele_own 2: which guard changed the move first (mmod names it instead of "guard")
	const qboolean gsplit = TELE_OwnOn() && TELE_OwnSplit();
	const char *gown = NULL;
	bot_input_t gs = self->bot.bi;
	#define GUARD_STEP(nm) do { if (gsplit && !gown && guard_moved(&gs, &self->bot.bi)) gown = (nm); gs = self->bot.bi; } while (0)
	BOTLIB_OutnumberedNoAdvance(self);
	BOTLIB_SteadyMeet(self);	// bot_steady 4
	GUARD_STEP("g_outnum");
	BOTLIB_TAC_Gaze(self);        // navigating or holding, not engaged: look at where humans died
	BOTLIB_UpRangeStat(self);
	GUARD_STEP("g_gaze");

	DLOG(BOTLIB_DLogStage(self, "outnumbered"));
	// Ledges: jump when the next node is a little higher and we're blocked
	if (bot_aim->value && !BOTLIB_ModelLegOn(self))
		BOTLIB_LedgeAssist(self);
	GUARD_STEP("g_ledge");
	DLOG(BOTLIB_DLogStage(self, "ledge"));

	if (bot_linklog->value)
		BOTLIB_LinkLog(self);

	// Blocked link: no progress for ~1.5 s marks it temporarily bad and re-paths
	if (bot_noswing->value && bot_aim->value && !BOTLIB_ModelLegOn(self))
		BOTLIB_NoSwing(self);
	if (bot_aim->value && !BOTLIB_ModelLegOn(self))
		BOTLIB_LinkProgress(self);
	GUARD_STEP("g_link");
	BOTLIB_LadderStall(self);
	BOTLIB_SpinStall(self);
	GUARD_STEP("g_ladder");
	DLOG(BOTLIB_DLogStage(self, "link"));

	// Water: get out before anything else
	if (bot_aim->value)
		BOTLIB_WaterEscape(self);
	GUARD_STEP("g_water");
	DLOG(BOTLIB_DLogStage(self, "water"));
	#undef GUARD_STEP

	own_s1 = self->bot.bi;
	BOTLIB_PERSONA_RunPace(self);
	BOTLIB_PERSONA_ClonePause(self);
	BOTLIB_PERSONA_Traits(self);
	own_s2 = self->bot.bi;
	DLOG(BOTLIB_DLogStage(self, "player-pause"));
	const qboolean still_moved = BOTLIB_StillMove(self);	// bot_still 2: a stand in contact strafes instead

	DLOG(BOTLIB_DLogStage(self, "keep-moving"));
	// Stuck watchdog: overrides movement with a wiggle when a bot has stopped moving
	BOTLIB_StuckWatchdog(self);
	DLOG(BOTLIB_DLogStage(self, "unstick"));
	lm_s3 = self->bot.bi;
	if (TELE_OwnOn())
	{
		#define OWN_MOVED(x, y) ((x).speed != (y).speed || !VectorCompare((x).dir, (y).dir) || \
			(((x).actionflags ^ (y).actionflags) & (ACTION_JUMP | ACTION_CROUCH | ACTION_MOVEFORWARD | ACTION_MOVEBACK | ACTION_MOVELEFT | ACTION_MOVERIGHT | ACTION_BOXJUMP)))
		TELE_Own(self, TOWN_MMOD, still_moved && !OWN_MOVED(self->bot.bi, lm_s3) ? "keepmove" : OWN_MOVED(self->bot.bi, own_s2) ? "unstick" : OWN_MOVED(own_s2, own_s1) ? "pers" : OWN_MOVED(own_s1, own_s0) ? (gown ? gown : "guard") : "-");
		#undef OWN_MOVED
	}
	BOTLIB_StallLog(self);
	BOTLIB_ModelTrace(self);
	TELE_BotState(self, fire_why);

	// Training mode overrides
	if (training->value) {
		BOTLIB_Think_Training(self);
	}

	// Remember where we were, to check if we got stuck.
	//VectorCopy( self->s.origin, self->lastPosition );

	// set bot's view angle
	ucmd.angles[PITCH] = ANGLE2SHORT(self->s.angles[PITCH]);
	ucmd.angles[YAW] = ANGLE2SHORT(self->s.angles[YAW]);
	ucmd.angles[ROLL] = ANGLE2SHORT(self->s.angles[ROLL]);

end_think:

	ucmd.msec = 1000 / BOT_FPS;
	// pmove skips PM_CheckSpecialMovement (waterjump) while pm_time is nonzero, and
	// the waterjump itself runs on pm_time: clear it while swimming at waist depth
	// (the check needs it), keep pmove's own value once the waterjump is running
	if (self->client->ps.pmove.pm_flags & PMF_TIME_WATERJUMP)
		;
	else if (self->waterlevel == 2 && bot_aim->value)
		self->client->ps.pmove.pm_time = 0;
	else
		self->client->ps.pmove.pm_time = ucmd.msec / 8;

	if (bot_debug->value && self->deadflag == DEAD_NO)
	{
		static int still[64];
		int ci = self->s.number & 63;
		if (self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1] < 40.f * 40.f)
		{
			if (++still[ci] == 10)
			{
				bot_aim_state_t* oa = &self->bot.aim;
				gi.dprintf("ODD stop %s f%d at [%.0f %.0f %.0f] state %d goal %d node %d->%d hold %d/%d sn %d dodge %d eng %d enemy %d seen %d poi %d ground %d\n", self->client->pers.netname, level.framenum,
					self->s.origin[0], self->s.origin[1], self->s.origin[2], self->bot.state, self->bot.goal_node, self->bot.current_node, self->bot.next_node,
					oa->overwatch_until > level.framenum, oa->position_hold_until > level.framenum, oa->sn_state, oa->dodge_state, oa->engaged,
					self->enemy != NULL, self->bot.see_enemies, self->bot.node_poi_holding, self->groundentity != NULL);
			}
		}
		else
			still[ci] = 0;
	}

	BOTLIB_AIM_LookArbiter(self);
	BOTLIB_AIM_ViewFilter(self);
	BOTLIB_ClimbFace(self);
	BOTLIB_UplinkReplayPre(self);
	BOTLIB_AIM_FireCrouchRelease(self);	// bot_fire 64: last word on the crouch before the command is built
	BOTLIB_PersKillTailMask(self, false);
	BOTLIB_BotInputToUserCommand(self, &self->bot.bi, &ucmd, self->bot.bi.viewangles, self->client->ps.pmove.pm_time);
	// bot_lm (botlib_lm.c): the learned movement model draws the move the arbiter chose, before the strafe-jump executor and its guards
	#define LM_MOVED(x, y) ((x).speed != (y).speed || !VectorCompare((x).dir, (y).dir) || \
		(((x).actionflags ^ (y).actionflags) & (ACTION_JUMP | ACTION_CROUCH | ACTION_MOVEFORWARD | ACTION_MOVEBACK | ACTION_MOVELEFT | ACTION_MOVERIGHT | ACTION_BOXJUMP)))
	const int lm_r = BOTLIB_LMCmd(self, &ucmd, LM_MOVED(lm_s3, own_s2) || LM_MOVED(own_s1, own_s0));
	const qboolean protected_move = LM_MOVED(lm_s3, own_s2) || LM_MOVED(own_s1, own_s0);
	#undef LM_MOVED
	DLOG(BOTLIB_DLogCmd(self, &ucmd, NULL));
	const usercmd_t own_lm = ucmd;
	const usercmd_t own_c0 = ucmd;
	BOTLIB_StrafeJumpCmd(self, &ucmd);
	const usercmd_t own_c1 = ucmd;
	BOTLIB_DryFire(self, &ucmd);
	DLOG(BOTLIB_DLogCmd(self, &ucmd, "empty-gun"));
	BOTLIB_WeapPistolCmd(self, &ucmd);	// bot_weap 16: the MK23's pause between shots
	DLOG(BOTLIB_DLogCmd(self, &ucmd, "pistol-pause"));
	BOTLIB_FightMoveCmd(self, &ucmd);
	DLOG(BOTLIB_DLogCmd(self, &ucmd, "fight-step"));
	if (TELE_OwnOn())
	{
		const qboolean fm = ucmd.forwardmove != own_c1.forwardmove || ucmd.sidemove != own_c1.sidemove || ucmd.upmove != own_c1.upmove;
		(void)own_c0;
		if (fm)
			TELE_Own(self, TOWN_MCMD, "fmcmd");
		else if (lm_r && own_c1.forwardmove == own_lm.forwardmove && own_c1.sidemove == own_lm.sidemove)
			TELE_Own(self, TOWN_MCMD, "lm");	// bot_lm: the model's command reached pmove
		jsrc_note(self, &ucmd, &own_s0, &own_s1, &own_s2, &lm_s3, &own_c0, &own_c1);
		TELE_OwnFlush(self);
		BOTLIB_MvhDiag(self);	// bot_mvh 16: smoke diagnostics of slow-ground reversals
	}
	BOTLIB_HabCmd(self, &ucmd);	// bot_hab 16/32: crouch through a still spell at the player's rate
	BOTLIB_LadderCmd(self, &ucmd);	// bot_lad 2: climb at people's rate
	DLOG(BOTLIB_DLogCmd(self, &ucmd, "ladder"));
	BOTLIB_PDropFire(self, &ucmd);	// bot_pdrop 64: no shot in the air on a drop
	DLOG(BOTLIB_DLogCmd(self, &ucmd, "drop"));
	BOTLIB_BandCmd(self, &ucmd, protected_move);	// bot_band 2: the bandage's walk
	DLOG(BOTLIB_DLogCmd(self, &ucmd, "bandage"));
	feedback_input(self, &ucmd, protected_move);
	BOTLIB_ClimbView(self, &ucmd, view_yaw);
	BOTLIB_EmptyCmd(self, &ucmd);	// bot_empty: a drawn knife is thrown
	DLOG(BOTLIB_DLogCmd(self, &ucmd, "knife"));
	BOTLIB_NadeCmd(self, &ucmd);	// bot_nade: his grenade has the last word on view, trigger and gun
	DLOG(BOTLIB_DLogCmd(self, &ucmd, "grenade"));
	BOTLIB_HandCmd(self, &ucmd);	// bot_hand: a turn round as people make it
	DLOG(BOTLIB_DLogCmd(self, &ucmd, "turn"));
	BOTLIB_WallCmd(self, &ucmd);	// bot_wall: no shot into the wall he stands behind
	DLOG(BOTLIB_DLogCmd(self, &ucmd, "wall"));
	BOTLIB_GapGuard(self, &ucmd);	// bot_gapj 512: no step and no jump into a deadly hole
	DLOG(BOTLIB_DLogCmd(self, &ucmd, "hole-guard"));
	if (practice_on)
		PRACTICE_Cmd(self, &ucmd);
	DLOG(BOTLIB_DLogFrame(self, &ucmd, fire_why));
	// bot_dclimb 4: a climb frame runs as sub-steps; bot_lad 2 + bot_lad_sub: a ladder frame; bot_subcmd: the layer's frames
	if (!BOTLIB_ClimbThink(self, &ucmd) && !BOTLIB_LadderThink(self, &ucmd) && !BOTLIB_StairThink(self, &ucmd) && !BOTLIB_SubThink(self, &ucmd))
		ClientThink(self, &ucmd);
	BOTLIB_LadderPost(self);
	BOTLIB_PDropFrame(self);	// bot_pdrop: drop state after the move
	BOTLIB_AirfbFrame(self, &ucmd);
	BOTLIB_TravelStat(self, &ucmd);
	if (bot_debug->value && bot_humanlook->value)
		BOTLIB_HLSnapLog(self, view_yaw);
	BOTLIB_AIM_ViewStat(self);
	BOTLIB_AIM_WallStat(self);	// bot_wallaim 128: WALLAIM counters

	self->nextthink = level.framenum + 1; //(game.framerate / BOT_FPS);
}



// Return's the optimal pitch for throwing a knife at an enemy
float BOTLIB_ThrowingKnifePitch(edict_t* self)
{
	if (self->enemy == NULL)
		return 0;

	float gravity = sv_gravity->value; // Gravity
	float distanceXYZ = VectorDistance(self->s.origin, self->enemy->s.origin); // Distance XY
	float distanceXY = VectorDistance(self->s.origin, self->enemy->s.origin); // Distance XYZ
	float height_diff = self->enemy->s.origin[2] - self->s.origin[2]; // Height difference
	float initialSpeed = 1200;

	float timeToMaxHeight = sqrtf((initialSpeed * initialSpeed) / (2 * gravity));
	float totalFlightTime = timeToMaxHeight + sqrtf((distanceXYZ / height_diff) + timeToMaxHeight * timeToMaxHeight);

	// Calculate total flight time
	totalFlightTime = sqrtf((2 * distanceXYZ) / sv_gravity->value);

	float horizontalVelocity = distanceXY / totalFlightTime;
	float verticalVelocity = ((horizontalVelocity * horizontalVelocity) + (initialSpeed * initialSpeed)) / (2 * height_diff);

	float launchAngleDegrees = atan2f(verticalVelocity, horizontalVelocity) * (180 / M_PI);
	launchAngleDegrees += 90;
	if (launchAngleDegrees)
	{
		launchAngleDegrees /= 2;

		if (height_diff > 0)
			launchAngleDegrees -= 90;
	}
	if (launchAngleDegrees > 89 || launchAngleDegrees < -89)
		launchAngleDegrees = 0;

	Com_Printf("%s %s pitch[%f]\n", __func__, self->enemy->client->pers.netname, launchAngleDegrees);

	return launchAngleDegrees;

	//ucmd->angles[PITCH] = launchAngleDegrees;
}

void BOTLIB_TouchingLadder(edict_t* self)
{
	//trace_t tr;

	{
		// Check if touching ladder
		{
			float yaw_rad = 0;
			vec3_t fwd = { 0 }, end = { 0 };
			trace_t tr;

			yaw_rad = DEG2RAD(self->s.angles[YAW]);
			fwd[0] = cos(yaw_rad);
			fwd[1] = sin(yaw_rad);

			//VectorMA(self->s.origin, 1, fwd, end);
			//tr = gi.trace(self->s.origin, self->mins, self->maxs, end, self, MASK_PLAYERSOLID);

			VectorMA(self->s.origin, 1, fwd, end);
			vec3_t lmins = { -16, -16, -96 };
			vec3_t lmaxs = { 16, 16, 96 };
			tr = gi.trace(self->s.origin, lmins, lmaxs, end, self, MASK_PLAYERSOLID);

			self->bot.touching_ladder = ((tr.fraction < 1) && (tr.contents & CONTENTS_LADDER));

			if (self->bot.touching_ladder == false)
			{
				VectorMA(self->s.origin, 8, fwd, end);
				tr = gi.trace(self->s.origin, lmins, lmaxs, end, self, MASK_PLAYERSOLID);
				self->bot.touching_ladder = ((tr.fraction < 1) && (tr.contents & CONTENTS_LADDER));
			}
			if (self->bot.touching_ladder == false)
			{
				VectorMA(self->s.origin, 16, fwd, end);
				tr = gi.trace(self->s.origin, lmins, lmaxs, end, self, MASK_PLAYERSOLID);
				self->bot.touching_ladder = ((tr.fraction < 1) && (tr.contents & CONTENTS_LADDER));
			}
			if (self->bot.touching_ladder == false)
			{
				VectorMA(self->s.origin, 32, fwd, end);
				tr = gi.trace(self->s.origin, lmins, lmaxs, end, self, MASK_PLAYERSOLID);
				self->bot.touching_ladder = ((tr.fraction < 1) && (tr.contents & CONTENTS_LADDER));
			}
			if (bot_debug->value && self->bot.touching_ladder && self->groundentity && !OnLadder(self))
				BOTLIB_LadderProbeLog(self, &tr);
		}
	}
}

// bot_debug: a bot on the ground whose ladder probe hits a ladder brush, with no nav ladder node near (#233). Once per 2 s per bot.
static int lp_next[MAX_CLIENTS];
SEAT_STATE(lp_next, 1)
void BOTLIB_LadderProbeLog(edict_t* self, const trace_t* tr)
{
	const int c = self - g_edicts - 1;
	if (c < 0 || c >= MAX_CLIENTS || level.framenum < lp_next[c])
		return;
	lp_next[c] = level.framenum + 2 * HZ;
	const int cur = self->bot.current_node, nxt = self->bot.next_node;
	const qboolean cv = cur != INVALID && cur >= 0 && cur < numnodes, nv = nxt != INVALID && nxt >= 0 && nxt < numnodes;
	gi.dprintf("%s LADDERPROBE at [%.0f %.0f %.0f] yaw %.0f hit [%.0f %.0f %.0f] frac %.2f contents 0x%x surf %s ent %d normal [%.2f %.2f %.2f] | cur %d type %d (%.0fu) next %d type %d (%.0fu) navladder %d engaged %d enemy %d ladderaim-view %d\n",
		self->client->pers.netname, self->s.origin[0], self->s.origin[1], self->s.origin[2], self->s.angles[YAW],
		tr->endpos[0], tr->endpos[1], tr->endpos[2], tr->fraction, tr->contents, tr->surface ? tr->surface->name : "-", tr->ent ? (int)(tr->ent - g_edicts) : -1,
		tr->plane.normal[0], tr->plane.normal[1], tr->plane.normal[2],
		cur, cv ? nodes[cur].type : -1, cv ? VectorDistance(self->s.origin, nodes[cur].origin) : -1.f,
		nxt, nv ? nodes[nxt].type : -1, nv ? VectorDistance(self->s.origin, nodes[nxt].origin) : -1.f,
		BOTLIB_NearNavLadder(self), self->bot.aim.engaged, self->enemy != NULL, !BOTLIB_AIM_LadderView(self));
}

// Hearing: radius per sound; through a wall it halves. The team learns a position that is off by 10-20%
// of the distance (BOTLIB_TAC_Contact steers the threat field and the clearing loop); a bot that is not
// in a fight turns toward it. Hearing never feeds the aim or fire code.
static const float hear_radius[] = { 1400.f, 450.f, 500.f, 300.f, 350.f, 700.f };
static const char *hear_name[] = { "gunfire", "footsteps", "a landing", "a reload", "a jump", "a door" };
static int hear_contact[MAX_CLIENTS];
SEAT_STATE(hear_contact, 1)

void BOTLIB_Hear(edict_t *who, const vec3_t where, int kind)
{
	if (!who || !who->client || !bot_enable->value || (who->flags & FL_NOTARGET) || !IS_ALIVE(who))
		return;
	if (teamplay->value && (!team_round_going || lights_camera_action > 0))
		return;
	int wi = (int)(who - g_edicts) - 1;
	qboolean contacted = false;
	for (int m = 0; m < num_players; m++)
	{
		edict_t *self = players[m];
		if (!self || self == who || !self->inuse || !self->is_bot || !self->client || !IS_ALIVE(self) || !ACEAI_IsEnemy(self, who))
			continue;
		float dist = VectorDistance(self->s.origin, (float *)where);
		float radius = hear_radius[kind];
		if (dist >= radius)
			continue;
		vec3_t eye;
		VectorCopy(self->s.origin, eye);
		eye[2] += self->viewheight;
		if (dist > radius * 0.5f && gi.trace(eye, NULL, NULL, (float *)where, self, CONTENTS_SOLID).fraction < 1.0f)
			continue;

		vec3_t fuzzy;
		float ang = random() * 2.f * M_PI, off = dist * (0.1f + 0.1f * random());
		fuzzy[0] = where[0] + cosf(ang) * off;
		fuzzy[1] = where[1] + sinf(ang) * off;
		fuzzy[2] = where[2] + crandom() * off * 0.25f;

		bot_aim_state_t *a = &self->bot.aim;
		qboolean fresh = (a->heard_who != who || level.framenum - a->heard_log > 3 * HZ);
		a->heard_who = who;
		a->heard_kind = kind;
		a->heard_frame = level.framenum;
		VectorCopy(fuzzy, a->heard_pos);
		if (fresh)
		{
			a->heard_log = level.framenum;
			a->heard_pending = true;
			DLOG(BOTLIB_DLogHear(self, who, hear_name[kind], fuzzy));
			if (bot_debug->value)
				gi.dprintf("%s hears %s %s at ~[%.0f %.0f %.0f] (%.0f u)\n", self->client->pers.netname, who->client->pers.netname,
					hear_name[kind], fuzzy[0], fuzzy[1], fuzzy[2], dist);
		}
		if (!a->engaged && !self->bot.see_enemies)
			a->heard_look_until = level.framenum + (int)((1.0f + random()) * HZ);

		int team = self->client->resp.team;
		if (!contacted && teamplay->value && team && team != who->client->resp.team &&
			(kind == BOTLIB_HEAR_FIRE || wi < 0 || wi >= MAX_CLIENTS || level.framenum - hear_contact[wi] >= HZ))
		{
			contacted = true;
			if (wi >= 0 && wi < MAX_CLIENTS)
				hear_contact[wi] = level.framenum;
			BOTLIB_TAC_Contact(team, fuzzy);
			BOTLIB_ModelHuntContact(team, who, fuzzy, BOTLIB_HUNT_SOUND);
		}
	}
}

// Record footsteps, landings, jumps and reloads
void BOTLIB_Footsteps(edict_t *self)
{
	static qboolean was_reloading[MAX_EDICTS];
	static qboolean was_jumping[MAX_EDICTS];
	int ei = (int)(self - g_edicts);
	if (!self->client || ei < 0 || ei >= MAX_EDICTS)
		return;
	if (self->s.event == EV_FOOTSTEP)
	{
		PlayerNoise(self, self->s.origin, PNOISE_SELF);
		BOTLIB_Hear(self, self->s.origin, BOTLIB_HEAR_STEP);
	}
	else if (self->s.event == EV_FALLSHORT || self->s.event == EV_FALLFAR)
		BOTLIB_Hear(self, self->s.origin, BOTLIB_HEAR_LAND);

	qboolean jumping = self->client->jumping && !INV_AMMO(self, SLIP_NUM);
	if (jumping && !was_jumping[ei])
		BOTLIB_Hear(self, self->s.origin, BOTLIB_HEAR_JUMP);
	was_jumping[ei] = jumping;

	qboolean reloading = (self->client->weaponstate == WEAPON_RELOADING);
	if (reloading && !was_reloading[ei])
		BOTLIB_Hear(self, self->s.origin, BOTLIB_HEAR_RELOAD);
	was_reloading[ei] = reloading;
}

// Keep a record of player noises and their locations
void BOTLIB_PlayerNoise(edict_t* who, vec3_t where, int type)
{
	// Each player
	for (int i = 0; i < MAX_CLIENTS; i++)
	{
		if (players[i] == who) // Find the right player
		{
			// Humanly plausible localization error: bots know roughly where a
			// sound came from, not the exact origin. (This used to jitter by a
			// map-scale +-512u, and the Z branches wrote to the wrong array.)
			vec3_t noisy;
			VectorCopy(where, noisy);
			noisy[0] += crandom() * 96;
			noisy[1] += crandom() * 96;
			noisy[2] += crandom() * 32;

			// Assign based on type
			if (type == PNOISE_SELF) // Getting in and out of water, drowning, walking
			{
				botlib_noises.self_time[i] = 120;
				botlib_noises.owner[i] = who;
				VectorCopy(noisy, botlib_noises.self_origin[i]);
			}
			else if (type == PNOISE_WEAPON) // Weapons with muzzle flash
			{
				BOTLIB_Hear(who, where, BOTLIB_HEAR_FIRE);
				botlib_noises.weapon_time[i] = 120;
				botlib_noises.owner[i] = who;
				VectorCopy(noisy, botlib_noises.weapon_origin[i]);
			}
			else if (type == PNOISE_IMPACT) // Knife impact, or grenade explosion
			{
				botlib_noises.impact_time[i] = 120;
				botlib_noises.owner[i] = who;
				VectorCopy(noisy, botlib_noises.impact_origin[i]);
			}
		}
	}

	// Code from BASEQ2 -- s
	/*
	edict_t     *noise;

	if (type == PNOISE_WEAPON) {
		if (who->client->silencer_shots) {
			who->client->silencer_shots--;
			return;
		}
	}

	if (deathmatch->value)
		return;

	if (who->flags & FL_NOTARGET)
		return;


	if (!who->mynoise) {
		noise = G_Spawn();
		noise->classname = "player_noise";
		VectorSet(noise->mins, -8, -8, -8);
		VectorSet(noise->maxs, 8, 8, 8);
		noise->owner = who;
		noise->svflags = SVF_NOCLIENT;
		who->mynoise = noise;

		noise = G_Spawn();
		noise->classname = "player_noise";
		VectorSet(noise->mins, -8, -8, -8);
		VectorSet(noise->maxs, 8, 8, 8);
		noise->owner = who;
		noise->svflags = SVF_NOCLIENT;
		who->mynoise2 = noise;
	}

	if (type == PNOISE_SELF || type == PNOISE_WEAPON) {
		noise = who->mynoise;
		level.sound_entity = noise;
		level.sound_entity_framenum = level.framenum;
	} else { // type == PNOISE_IMPACT
		noise = who->mynoise2;
		level.sound2_entity = noise;
		level.sound2_entity_framenum = level.framenum;
	}

	VectorCopy(where, noise->s.origin);
	VectorSubtract(where, noise->maxs, noise->absmin);
	VectorAdd(where, noise->maxs, noise->absmax);
	noise->last_sound_framenum = level.framenum;
	gi.linkentity(noise);
	*/
	// Code from BASEQ2 -- e
}

///////////////////////////////////////////////////////////////////////
// Checks if bot can move (really just checking the ground)
// Also, this is not a real accurate check, but does a
// pretty good job and looks for lava/slime. 
///////////////////////////////////////////////////////////////////////
qboolean BOTLIB_CanMove(edict_t* self, int direction)
{
	vec3_t start, end;
	vec3_t forward, right;
	vec3_t offset;
	vec3_t angles;
	trace_t tr;

	// Now check to see if move will move us off an edge
	VectorCopy(self->s.angles, angles);

	if (direction == MOVE_LEFT)
		angles[1] += 90;
	else if (direction == MOVE_RIGHT)
		angles[1] -= 90;
	else if (direction == MOVE_BACK)
		angles[1] -= 180;

	// Trace ahead to see if safe or hitting wall
	{
		AngleVectors(angles, forward, right, NULL);
		VectorSet(offset, 0, 7, self->viewheight - 8);
		offset[1] = 0;
		G_ProjectSource(self->s.origin, offset, forward, right, start);
		VectorMA(start, 64, forward, end);
		tr = gi.trace(start, NULL, NULL, end, self, MASK_SOLID | MASK_OPAQUE);
		if (tr.fraction < 1.0 || tr.contents & MASK_DEADLY || (tr.ent && (tr.ent->touch == hurt_touch)))
			return false;
	}

	// Trace down to see if safe
	{
		AngleVectors(angles, forward, right, NULL); // Set up the vectors

		//VectorSet(offset, 36, 0, 24);
		//G_ProjectSource(self->s.origin, offset, forward, right, start);

		VectorSet(offset, 36, 0, -110); // RiEvEr reduced drop distance
		G_ProjectSource(self->s.origin, offset, forward, right, end);

		tr = gi.trace(start, NULL, NULL, end, self, MASK_SOLID | MASK_OPAQUE);
		if (((tr.fraction == 1.0) && !((lights_camera_action || self->client->uvTime) && BOTCOL_CanMoveSafely(self, angles))) // avoid falling after LCA
			|| (tr.contents & MASK_DEADLY)							  // avoid SLIME or LAVA
			|| (tr.ent && (tr.ent->touch == hurt_touch)))			  // avoid MOD_TRIGGER_HURT
		{
			return false;
		}
	}


	return true; // yup, can move
}