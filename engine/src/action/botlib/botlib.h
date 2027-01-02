#ifndef _BOTLIB_H
#define _BOTLIB_H

#define BOT_AAS_VERSION 1

#define BOT_NAV_VERSION 2
#define BOT_NAV_VERSION_1 1
#define BOT_NAV_VERSION_2 2
#define BOT_NAV_VERSION_MAX BOT_NAV_VERSION_2

#define IS_BOT(ent) (ent->is_bot)

// Bot move states
typedef enum
{
	BOT_MOVE_STATE_NONE = 0,    // Bot is booting up :-)
	BOT_MOVE_STATE_NAV = 1,         // Getting a navigational path
	//BOT_MOVE_STATE_NAV_NEXT,  // Getting next navigational path (if any)
	BOT_MOVE_STATE_MOVE = 3,        // Standard movement
	BOT_MOVE_STATE_WANDER,      // No navigation and no movement, try wandering around
	BOT_MOVE_STATE_STAND,       // Stand still and hold a position
	BOT_MOVE_STATE_FLEE,        // Running away from enemy force
	BOT_MOVE_STATE_COVER        // Under fire, take cover
} bot_move_state_t;


typedef struct bot_connections_s
{
	qboolean tried_adding_prev_bots; // Flag if we tried to add any bots from a previous map. Only called once per map.
	qboolean auto_balance_bots; // If the spawn manager should try to auto balance bots on teams
	qboolean scale_up; // If the manager should scale up the bots
	qboolean scale_dn; // If the manager should scale down the bots

	int total_bots;
	int total_humans; // Total humans in server
	int total_humans_playing; // Total humans in server and playing

	int total_team1; // Bots & Humans
	int total_team2;
	int total_team3;

	int spec_bots; // TP and DM
	int team1_bots; // TP and DM
	int team2_bots; // TP and 3T
	int team3_bots; // TP and 3T

	
	int spec_humans; // TP and DM
	int team1_humans; // TP and DM
	int team2_humans; // TP and 3T
	int team3_humans; // TP and 3T

	int desire_bots;	// How many bots we desire
	int desire_team1;
	int desire_team2;
	int desire_team3;
} bot_connections_t;
extern bot_connections_t bot_connections;

//the bot input, will be converted to a usercmd_t
typedef struct bot_input_s
{
	float thinktime;		//time since last output (in seconds)
	vec3_t dir;				//movement direction
	float speed;			//speed in the range [0, 400]
	vec3_t viewangles;		//the view angles
	int actionflags;		//one of the ACTION_? flags
	int radioflags;			//one of the aq2 radio flags (i.e. RADIO_REPORTIN)
	int weapon;				//weapon to use
	vec3_t look_at;			//location to look at
	int look_at_time;	//time spent looking at location
} bot_input_t;





// ===========================================================================
// botlib_aim.c -- humanlike aim/perception/combat movement (doc/bots-spec.md)
// ===========================================================================
void BOTLIB_AIM_InitProfile(edict_t* bot);			// Derive per-bot aim profile from bot_skill_t
void BOTLIB_AIM_Perceive(edict_t* self);			// Per-think enemy snapshot ring + engagement bookkeeping
qboolean BOTLIB_AIM_Think(edict_t* self);			// Drive view angles at the perceived target; true if it drove the view
qboolean BOTLIB_AIM_CoverState(edict_t* self);			// 0 none, 1 heading to / peeking from cover, 2 arrived in cover
void BOTLIB_AIM_LookLevel(vec3_t look);				// Idle look pitch: a little below chest height at typical range
void BOTLIB_AIM_ViewFilter(edict_t* self);			// Bounded angular velocity/acceleration on the final command angles
void BOTLIB_AIM_LookArbiter(edict_t* self);			// Look intent priority after all look_at writers ran
void BOTLIB_AIM_WallStat(edict_t* self);			// bot_wallaim 128: WALLAIM counters
int BOTLIB_WallAimBits(void);
void BOTLIB_AIM_ViewStat(edict_t* self);			// bot_view 16: VIEWDBG counts after the command was applied
qboolean BOTLIB_AIM_SuppressFiring(edict_t* self);		// bot_view 8: the trigger is down for suppression only (no walk cap)
void BOTLIB_AIM_SightNote(edict_t* self, edict_t* enemy);	// bot_sight 2: a bot's sighting goes into its team's picture after a callout delay
void BOTLIB_AIM_Suppress(edict_t* self);			// bot_view 8: keep the trigger down on the corner after losing sight
void BOTLIB_AIM_BeliefFire(edict_t* self);		// bot_fire 2/4: bursts at a believed enemy spot or the corner next to it, no enemy in sight
void BOTLIB_AIM_FireCrouchRelease(edict_t *self);	// bot_fire 64: a spray gun's fight crouch ends when the trigger goes up
void BOTLIB_AIM_NearCheck(edict_t* self);			// Debug: near visible enemy not being shot at
void BOTLIB_AIM_ShotLog(edict_t* self, const vec3_t start, const vec3_t forward, int spread, int hit);	// bot_aimlog: one line per M4 shot
void BOTLIB_AIM_TeleState(edict_t* self, edict_t* target, char* buf, size_t size);	// bot_tele_aim: the aim state behind a shot
qboolean BOTLIB_AIM_CanFire(edict_t* self);			// Reaction + angular fire gate (replaces enemy_in_xhair box)
void BOTLIB_AIM_AcqZoomBlocked(edict_t* self);		// Stats: a fresh acquisition waits on the sniper zoom timer (#252)
void BOTLIB_AIM_AcqTravel(qboolean unscoped);		// Stats: bot_acquire 2 sniper travel starts, scoped or unscoped (#252)
void BOTLIB_CombatMove(edict_t* self);				// Dodge state machine while engaged
qboolean BOTLIB_FightSenseMove(edict_t* self);
qboolean BOTLIB_FightSenseBandage(edict_t* self);
qboolean BOTLIB_FightSenseLadder(edict_t* self);
const char* BOTLIB_FightSenseName(edict_t* self);
void BOTLIB_FightStats(qboolean reset);
#define BOTLIB_HEAR_FIRE	0
#define BOTLIB_HEAR_STEP	1
#define BOTLIB_HEAR_LAND	2
#define BOTLIB_HEAR_RELOAD	3
#define BOTLIB_HEAR_JUMP	4
#define BOTLIB_HEAR_DOOR	5
void BOTLIB_Hear(edict_t* who, const vec3_t where, int kind);	// An enemy-audible sound: bots in earshot learn a fuzzy position
void BOTLIB_SniperHit(edict_t* attacker, edict_t* victim);		// A bot's rifle hit a victim in the body (bleeding)
qboolean BOTLIB_Doomed(edict_t* self, edict_t* victim);			// victim is bleeding out from our hit: not worth shooting
void BOTLIB_Footsteps(edict_t* self);				// Record footstep noises for bot hearing

// ===========================================================================
// botlib_human.c -- mined human positioning data (doc/bots-plan.md Phase 3)
// ===========================================================================
void BOTLIB_HUMAN_Load(void);						// Load bots/human/<map>.hum after nav nodes exist
void BOTLIB_HUMAN_SeedNodes(void);
void BOTLIB_HUMAN_PhysicalLinks(void);			// Autogen: simulate every link (step/jump/drop), reject impossible ones, close gaps, add water exits
void BOTLIB_HUMAN_RoofNav(void);					// bot_roofnav: drop known-dead links at nav load (#258)
void BOTLIB_HUMAN_NavHull(void);					// bot_navhull: drop links whose hull path is blocked, at nav load (#387)
void BOTLIB_HUMAN_FarLinks(void);					// bot_farlink: drop saved links whose length is far beyond their stored cost (#297)
void BOTLIB_HUMAN_LadderLinks(void);				// Autogen: find CONTENTS_LADDER volumes, add ladder node pairs and link them to the ground
void BOTLIB_HUMAN_NavCheck(const char *stage);		// Build mode: NAVCHECK validator lines, returns nothing; PASS/FAIL in the summary line
void BOTLIB_HUMAN_RepairFromHumans(void);			// Build mode: connect human-occupied cells the graph cannot reach
void BOTLIB_HUMAN_RepairLinks(void);				// Autogen: add links for human cell-to-cell traversals (after linking)					// Autogen: add ground-snapped nodes at human-visited cells (before linking)
// botlib_sight.c -- where humans first saw enemies from, per cell and round phase (<map>.sight)
#define BOT_SIGHT_K 4
typedef struct { float yaw, elev, dist, w; } bot_sight_t;	// world bearing eye->enemy chest (deg), median distance, share of the cell's weight
int BOTLIB_SIGHT_Lookup(const vec3_t pos, int phase, bot_sight_t out[BOT_SIGHT_K]);	// phase 1 early, 2 mid, 3 late (falls back to all); count, 0 = no data
void BOTLIB_SIGHT_Load(void);							// (Re)load bots/human/<map>.sight now (bot_preload)
double BOTLIB_LoadClock(void);						// Monotonic microseconds, for LOADPROF lines (#397)
void BOTLIB_LoadProf(const char* part, double t0);	// bot_debug: print LOADPROF framenum part us since t0
// bot_leth (botlib_leth.c): lethality per player, items, aim height, the rifle's first sights; 0 = off
int BOTLIB_LethBits(void);
int BOTLIB_LETH_Item(edict_t* self, int item);
void BOTLIB_LETH_Guns(edict_t* self, float* w4, float* w5, float* w3);
void BOTLIB_LETH_TargetZ(edict_t* self, edict_t* enemy, const vec3_t eyes, vec3_t out);
qboolean BOTLIB_LETH_RifleLook(edict_t* self, qboolean holding, float sp2, float* yaw, float* pitch, float* dwell);
void BOTLIB_LETH_RifleFollow(edict_t* self, float* yaw, float* pitch);
qboolean BOTLIB_LETH_RifleWatch(edict_t* self, vec3_t look_at);

// botlib_policy.c -- situation-conditioned movement policy from human demos (<map>.policy, bot_policy)
qboolean BOTLIB_POLICY_Next(edict_t* self, int* out_node, float* hold_prob);	// Sample the next destination node (out_node may be NULL) and hold probability for the bot's own situation; false: no data
qboolean BOTLIB_POLICY_Goal(edict_t* self);										// Goal picker hook: takes over after a known kill, then hold-or-move with human timing; true if it owns the goal

qboolean BOTLIB_HUMAN_PickGoal(edict_t* self);
qboolean BOTLIB_HUMAN_Loaded(void);
int BOTLIB_RoundFrames(void);
float BOTLIB_HUMAN_NodeSniperWeight(int node);
float BOTLIB_HUMAN_NodeKillWeight(int node);
float BOTLIB_HUMAN_NodeEarlyWeight(int node);		// [0,1] early-round occupancy (approach routes)
float BOTLIB_HUMAN_NodeLateWeight(int node);
int BOTLIB_HUMAN_FlowWalk(const vec3_t pos, const vec3_t heading, float dist, int* out_nodes, float* out_dist, int max);	// Random walk over human E transition edges: nodes passed and distance at each
void BOTLIB_HUMAN_LoadLearned(void);				// Apply per-map learned bad links (bots/human/<map>.learn)
void BOTLIB_HUMAN_SaveLearned(void);
void BOTLIB_HUMAN_EndLevel(void);
void BOTLIB_HUMAN_LearnBadLink(int from, int to);		// [0,1] how much human snipers use this spot					// Human data active for goal selection		// Human-weighted roaming goal; true if a goal was set

// ===========================================================================
// botlib_tac.c -- mined tactical data (.tac), sides/front, role table (doc/bots-spec.md section 25)
// ===========================================================================
#define BOTLIB_ROLE_NONE		0
#define BOTLIB_ROLE_SNIPER		1
#define BOTLIB_ROLE_PAIR		2	// two riflemen sharing a hotspot (role_mate)
#define BOTLIB_ROLE_SOLO		3	// lone rifleman, or a pair whose partner died
#define BOTLIB_ROLE_FLANK		4	// rifleman on a different corridor
#define BOTLIB_PERCH_OPEN		0
#define BOTLIB_PERCH_RELOCATE	1
#define BOTLIB_PERCH_RETREAT	2
void BOTLIB_TAC_Load(void);							// Load bots/human/<map>.tac after the .hum (also lazily at round start)
qboolean BOTLIB_TAC_On(void);						// bot_roles && bot_aim && bot_humandata && teamplay
void BOTLIB_TAC_Update(edict_t* self);				// Per think: round start -> sides + roles, role refresh on deaths
qboolean BOTLIB_TAC_Ready(int team);				// Sides and roles built for the running round
int BOTLIB_TAC_Round(void);							// Round serial (bumps at every round start)
float BOTLIB_TAC_Margin(int team, int node);		// Enemy first-reach minus own, seconds (> 0: we get there first)
float BOTLIB_TAC_OwnReach(int team, int node);		// Seconds after ACTION the team's group first reaches the node
float BOTLIB_TAC_EnemyReach(int team, int node);
int BOTLIB_TAC_Side(int team, int node);			// +1 own side (margin > 1 s), 0 contested, -1 enemy side
int BOTLIB_TAC_Danger(int node, int i, vec3_t out);	// i-th strongest killer cell for victims at node (count, 0 = none)
int BOTLIB_TAC_Openings(int group, vec3_t* pos, int* count, int max);	// Where a team from the group stood at first kill
int BOTLIB_TAC_OwnGroup(int team);
void BOTLIB_TAC_TravelTimes(int from, float* out);	// Graph walking seconds from a node to all nodes
float BOTLIB_TAC_SecondsSinceAction(void);			// Negative during the countdown
int BOTLIB_LPBits(void);					// bot_lp (botlib_lp.c, v68lp): the learned realization model of the view
enum { LPF_GUARDED = 1, LPF_THREAT = 2, LPF_PURSUIT = 4, LPF_HEAD = 8 };
int BOTLIB_LPStep(edict_t *self, const float look[2], int flags, float *want_yaw, float *want_pitch);	// 1 yaw drawn, 2 pitch too, 4 cone cut
int BOTLIB_LPSeen(edict_t *self, float en[3]);	// v70mv: enemies in line of sight this frame (as BOTLIB_LPStep counted them), the nearest one's bearing
void BOTLIB_RoutePreview(edict_t *self, float *yaw);
int BOTLIB_LMBits(void);				// bot_lm (botlib_lm.c, v70mv): the learned realization model of the movement
enum { LMK_NONE, LMK_RUN, LMK_WALK, LMK_VIS, LMK_HOP, LMK_HOLD, LMK_STOP, LMK_FIGHT, LMK_AIR };
void BOTLIB_LMKind(edict_t *self, int kind, float cap);	// the arbiter's branch this frame and its speed cap
int BOTLIB_LMCmd(edict_t *self, usercmd_t *ucmd, qboolean guard_moved);	// 1 = the model wrote the move
int BOTLIB_SjxBits(void);			// bot_sjx (botlib_sjx.c, v71mv): per-player chain, air and fight-leg handles
void BOTLIB_SjxChain(edict_t *self, int *max_hops, float *peak);
float BOTLIB_SjxHoldYaw(float vel_yaw, float err, float speed);
void BOTLIB_SjxStats(void);
float BOTLIB_SjxSpread(float x, int which);
float BOTLIB_SjxSoftChance(edict_t *self);
void BOTLIB_SjxCrouch(edict_t *self, usercmd_t *ucmd);
void BOTLIB_SjxAir(edict_t *self, usercmd_t *ucmd);
void BOTLIB_SjxEnd(edict_t *self, int hops, int max_hops, float start, float peak, float pcap, const char *why, const float *extra);
qboolean BOTLIB_LPTarget(edict_t *self, float target[2], int flags);	// bot_lp 512: the learned look target replaces the writers'
const char* BOTLIB_TAC_RoleName(int role);
int BOTLIB_TAC_PickPerch(edict_t* self, int mode, const int* avoid, int navoid, float* out_margin);
int BOTLIB_TAC_SniperWatch(edict_t* self, int node, vec3_t out[3]);
void BOTLIB_TAC_ReservePerch(edict_t* self, int node);
void BOTLIB_TAC_ReleasePerch(edict_t* self);
// Rifle hotspots (D5) and danger-pair gaze (D6)
#define BOTLIB_HS_NONE			0
#define BOTLIB_HS_RUN			1	// travelling to the hotspot (opening run, push)
#define BOTLIB_HS_HOLD			2	// holding and watching
#define BOTLIB_HS_WAIT			3	// bounding: partner moves first
#define BOTLIB_HS_DONE			4	// chain exhausted or round too old: legacy goals
int BOTLIB_TAC_HotspotNode(int team, int idx);
int BOTLIB_TAC_NextHotspot(edict_t* self, int cur_idx, unsigned visited);	// Next hotspot toward the enemy along the corridor, -1 if none
void BOTLIB_TAC_HotspotBad(edict_t* self, int node);							// Path failed or wades: drop the node for the map
void BOTLIB_TAC_HotspotMoved(edict_t* self, int from_idx, int to_idx);		// Paragon priority bookkeeping when a bot changes hotspot
int BOTLIB_TAC_HotspotStand(edict_t* self, int idx, qboolean offset);		// Node to stand at (offset: the pair partner's spot, 150-350u away)
qboolean BOTLIB_TAC_Gaze(edict_t* self);									// Look at the strongest visible danger-pair killer cell of the current/next cell
float BOTLIB_TAC_Threat(int team, int node);					// Seconds after ACTION an enemy could first be at the node (live: prior + contacts)
float BOTLIB_TAC_SafeTime(int team, int node);					// Threat - now: > 0 seconds of safety left, <= 0 an enemy could be there
void BOTLIB_TAC_Contact(int team, const vec3_t pos);			// The team learned an enemy is at pos now (seen, heard firing, teammate killed there)
#define BOTLIB_HUNT_SOUND	1
#define BOTLIB_HUNT_HIT		2
#define BOTLIB_HUNT_DEATH	3
void BOTLIB_ModelHuntContact(int team, edict_t* enemy, const vec3_t pos, int src);	// bot_model_hunt2 16: the team heard, was hit by or lost a mate to an enemy near pos; NULL = the one enemy left, if there is one
int BOTLIB_TAC_ClearTarget(edict_t* self, const int* avoid, int navoid, int wide);	// Node to clear next: nearest reachable node an enemy could be at, preferring fresh contacts; INVALID if none
float BOTLIB_TAC_PosPref(int node, float now);					// Human-phase position preference (occupancy by round phase, height, minus kill zones)
int BOTLIB_TAC_HuntNode(edict_t* self, int enemy_node, const vec3_t enemy_pos);	// Vantage near an enemy to hunt from instead of its exact spot; INVALID if none
qboolean BOTLIB_TAC_IsUp(int team, const vec3_t pos);	// A storey above the team spawn (bot_uprange)
int BOTLIB_TAC_UpRangeNode(edict_t* self, const vec3_t enemy_pos, float maxd);	// Lower ground within maxd of the enemy (bot_uprange)
qboolean BOTLIB_UpRange(edict_t* self);	// bot_uprange: up high and not trading at range, walk down; true while it owns the fight movement
void BOTLIB_UpRangeStat(edict_t* self);
void BOTLIB_UpRangeFireStat(edict_t* self, const char* why);	// bot_debug: fire-gate verdicts up high vs not
qboolean BOTLIB_NearNavLadder(edict_t* self);	// Current or next node is a nav ladder node within 96u (bot_ladderaim)
qboolean BOTLIB_AIM_LadderView(edict_t* self);	// The ladder owns the view (bot_ladderaim 0: whenever the ladder probe hits)
void BOTLIB_UpRangeConeStat(edict_t* self, float hw, qboolean off_cone, const vec3_t to);	// bot_debug: uprange gate counters, printed each minute
// Phase 9 V: visual awareness and team intel (callouts, predicted paths)
#define BOTLIB_IV_NONE			0
#define BOTLIB_IV_VANTAGE		1
#define BOTLIB_IV_INTERCEPT		2
void BOTLIB_TAC_Sight(edict_t* self, edict_t* enemy, const vec3_t enemy_eyes);	// 5 Hz line-of-sight sample of a visible enemy (view cone, callout roll)
void BOTLIB_TAC_IntelThink(edict_t* self);											// Per think: send callouts, own prediction after losing sight, consider team callouts
qboolean BOTLIB_TAC_IntelOrder(edict_t* self, int* kind, int* node, vec3_t look);	// A decided vantage/intercept move (consumed on read)
void BOTLIB_TAC_IntelActed(edict_t* self, int kind, int node);						// The order was taken: stats and debug line
qboolean BOTLIB_TAC_IntelLook(edict_t* self, vec3_t out);							// Entry point of the predicted path of a tracked enemy, in view
qboolean BOTLIB_PathWet(edict_t* self);										// Current node list wades through water

// botlib_stuck.c -- stuck detection/recovery watchdog
void BOTLIB_StuckWatchdog(edict_t* self);
void BOTLIB_StallLog(edict_t* self);												// bot_stalllog: a cause for each MOVE-state stall
void BOTLIB_PathLookAhead(edict_t* self);
void BOTLIB_ResetObstacleAvoidance(void);
void BOTLIB_ResetPathMovement(void);
void BOTLIB_AvoidObstacle(edict_t* self);		// Thin obstacle in the way: deflect +-30/60/90 deg (Pmove-checked) well before the stuck watchdog
void BOTLIB_WaterEscape(edict_t* self);			// Swim for the nearest shore exit; priority over fighting
void BOTLIB_LedgeAssist(edict_t* self);			// Jump toward a next node that sits a little higher
qboolean BOTLIB_MoveSafe(edict_t* self, const vec3_t dir, float seconds);	// Free-move look-ahead veto: no water/lava/slime, no drop past the safe fall height
void BOTLIB_LinkLog(edict_t* self);				// bot_linklog: which link each bot has chosen
void BOTLIB_SpinStall(edict_t* self);			// bot_spinstall: runs back and forth on one spot with nobody about
void BOTLIB_LadderStall(edict_t* self);			// bot_ladderstall: avoid a ladder link that gives no height and re-path
qboolean BOTLIB_LadderStallAvoided(edict_t* ent, int from, int to);	// bot_ladderstall: the avoided link is a ladder that gave no height (priced out, not just dearer)
qboolean BOTLIB_LadderStallBlocked(edict_t* ent, int from, int to);	// bot_ladderstall 2: the rung of a repeated stall is cut from this bot's graph
void BOTLIB_LadderStallCmd(edict_t* self, usercmd_t* ucmd);	// bot_ladderstall 2: climb down after a repeated stall
void BOTLIB_NoSwing(edict_t* self);				// bot_noswing
void BOTLIB_AfterEndFrame(edict_t* self);		// bot_afterend: once a frame and bot, dead ones too
qboolean BOTLIB_AfterEnd(int bit);				// that part is on, a round of this game is over and the next countdown hasn't begun
void BOTLIB_LinkProgress(edict_t* self);			// Mark a link with no progress temporarily bad for this bot and re-path
void BOTLIB_LinkBlock(edict_t* self, int seconds, const char* why);		// Avoid the link the bot is on for a while and re-path
void BOTLIB_AfterEndBlock(edict_t* self, int seconds, const char* why, qboolean jump);	// The same for what bot_afterend gives up: free again when the countdown starts
qboolean BOTLIB_AfterEndAvoided(const edict_t* ent, int from, int to, qboolean jump);
qboolean BOTLIB_LinkAvoided(edict_t* ent, int from, int to);	// Path cost hook: link is on this bot's temporary avoid list

// botlib_predict.c -- Pmove prediction on a copy of the bot's state
#define BP_STOP_ON_LAND		1
#define BP_STOP_ON_HAZARD	2
#define BP_IGNORE_PLAYERS	4
#define BP_DUCK_AFTER_APEX	8	// crouch once airborne and falling (crouch-jump)
typedef struct
{
	vec3_t origin, velocity;		// state after the last predicted frame
	vec3_t land_origin;				// where the first landing happened
	qboolean landed, ground, hazard, water, fell_out;
	int land_frame, frames, waterlevel;
	int fall_damage;				// health the first landing would cost (Q2 rules, x10 zucc scale)
} bot_predict_t;
void BOTLIB_PredictCmd(edict_t* self, usercmd_t* cmd, float yaw, int fwd, int side, int up);
void BOTLIB_PredictSeq(edict_t* self, const usercmd_t* cmds, int ncmds, int frames, int flags, float vz_boost, bot_predict_t* out);
void BOTLIB_Predict(edict_t* self, const usercmd_t* cmd, int frames, bot_predict_t* out);
qboolean BOTLIB_PredictStrafeSafe(edict_t* self, const vec3_t dir, float seconds);	// 300 ms strafe: no fall, fall damage, water, hazard or stuck
qboolean BOTLIB_PredictJumpLink(edict_t* self, int from, int to);					// Search a jump variant that lands at the node; true = jump now
void BOTLIB_PredictJumpReset(edict_t* self);										// bot_drill: forget the jump-link caches and this bot's jump state
qboolean BOTLIB_HopActive(edict_t* self);
void BOTLIB_HopAir(edict_t* self);
void BOTLIB_JumpLinksLoad(void);
float BOTLIB_ModelHopDial(const edict_t *e);	// bot_countdown 8192: the bot's player's hop rate against the average (1 without data)
qboolean BOTLIB_JumpLinkProven(int from, int to);								// bot_hop 2: a hop or edge jump of the data file												// bot_hop 2: jump links from <bot_model_dir>/<map>.jumps												// bot_hop: air input and re-jump of a hop made											// bot_hop: the hop executor owns this bot's jump decision now
void BOTLIB_DrillThink(edict_t* self);											// bot_drill: the drill rig (botlib_drill.c)
qboolean BOTLIB_DrillBot(edict_t* self);
qboolean BOTLIB_DrillGoal(edict_t* self);
void BOTLIB_DrillRoute(edict_t* self);										// bot_drill: route the drill bot to its landing instead of a goal pick
void BOTLIB_PredictJumpAir(edict_t* self, int to);									// Crouch-jump variant: duck past the apex; double-jump variant: press jump again
qboolean BOTLIB_PredictJumpFromPoint(const vec3_t start, const vec3_t target, int *variant);	// Load time: a jump variant from a standing run at start lands at target
void BOTLIB_UplinksRepair(void);											// bot_uplinks: add jump up-links to human ascent tops (after nav load)
qboolean BOTLIB_UplinkIs(int from, int to);									// Link was added by BOTLIB_UplinksRepair
qboolean BOTLIB_UplinkTakeoff(int from, int to, vec3_t out, int *variant);			// bot_uplinks: simulated human take-off point and variant of an added up-link
void BOTLIB_UplinkReplayStore(int from, int to, const vec3_t start, const vec3_t target, int variant);	// Load time: keep the sim's per-frame usercmds of an up-link
qboolean BOTLIB_ClimbSearch(const vec3_t takeoff, float yaw, const vec3_t land, qboolean loose, int bits, vec3_t s_out, float *yaw_out, int *start_out);	// bot_dclimb: take-off on people's approach line from which the re-jump climb lands
qboolean BOTLIB_ClimbStore(int from, int to, const vec3_t start, float yaw, const vec3_t land, int start_kind);	// bot_dclimb: keep the climb for the (reactive) replay
void BOTLIB_ClimbDebug(const vec3_t takeoff, float yaw, const vec3_t land);	// bot_dclimb 2: print the sim frames of a climb
void BOTLIB_ClimbOff(edict_t *self);	// bot_dclimb 32: the fall guard acted, the climb is over
qboolean BOTLIB_ClimbStillLands(edict_t *self, qboolean launched);	// bot_dclimb 32: flying a climb whose rest still lands (the fall guard stays out)
int BOTLIB_ClimbSubsteps(void);	// bot_dclimb 4: commands a frame during a climb (4, else 1)
void BOTLIB_ClimbView(edict_t *self, usercmd_t *cmd, float prior);
qboolean BOTLIB_ClimbThink(edict_t *self, usercmd_t *ucmd);
// bot_subcmd (botlib_subcmd.c): the frame's command as N sub-commands
extern qboolean botlib_sub_quiet;	// ClientThink: not the frame's last sub-command (no weapon think, no jump kick)
int BOTLIB_SubN(void);
int BOTLIB_SubBits(void);
int BOTLIB_SubMsec(int msec, int i, int n);
float BOTLIB_SubJumpBoost(void);
void BOTLIB_SubBoostMark(edict_t *ent);
float BOTLIB_SubArcVz(float vz_after, int msec);
void BOTLIB_PmoveFrame(pmove_t *pm);
qboolean BOTLIB_SubThink(edict_t *self, usercmd_t *ucmd);
qboolean BOTLIB_StairThink(edict_t *self, usercmd_t *ucmd);	// bot_ledgestep 2: a frame up a stair as sub-commands
void BOTLIB_SubSteer(usercmd_t *c, const short *delta, const float *vel, int pmflags, int waterlevel, int msec);	// bot_subcmd 32768/65536
qboolean BOTLIB_GuardActed(const edict_t *self);	// bot_subcmd 131072: the fall guard changed this frame's move
void BOTLIB_SubTag(const edict_t *self, int frame, char *buf, size_t size);	// bot_debug: the layer's state in that frame, for BOTFALL
qboolean BOTLIB_SubChainContact(edict_t *self, usercmd_t *c);
qboolean BOTLIB_SubChainAir(edict_t *self, usercmd_t *c, int n);
qboolean BOTLIB_PlainLink(int a, int b);
qboolean BOTLIB_StepLink(int a, int b);
qboolean BOTLIB_SubGroundFrame(const pmove_state_t *s, const usercmd_t *c);	// bot_dclimb 4: runs a climb frame as sub-step ClientThinks (true = done)
qboolean BOTLIB_ClimbIs(int from, int to);	// bot_dclimb: the link is a climb with a replay (botlib_human.c)
qboolean BOTLIB_ClimbNotForTeam(const edict_t *ent, int from, int to);	// bot_dclimb_team: the climb is the other team's (tests)
qboolean BOTLIB_ClimbLastWay(int from, int to);	// bot_dclimb 32: without this climb a place whose straight link was cut has no way up
void BOTLIB_ClimbCuts(qboolean late);
void BOTLIB_ClimbsRepair(void);	// bot_dclimb 1: links up people's double-jump climbs from <bot_dclimb_dir>/<map>.climbs (after the up-links)
void BOTLIB_UplinkReplayReset(void);
qboolean BOTLIB_UplinkReplayActive(edict_t* self);
void BOTLIB_UplinkReplayPre(edict_t* self);									// Before input -> usercmd: no jump boosts while an up-link replay runs
void BOTLIB_StrafeJumpConsider(edict_t* self);										// Travel code: maybe start a strafe-jump chain on a long straight run
void BOTLIB_StringPull(edict_t* self);										// Path following: jump the next-node pointer to the farthest directly walkable plain-move node
qboolean BOTLIB_StrafeJumpActive(edict_t* self);
void BOTLIB_StrafeJumpHold(edict_t *self, int until);	// bot_lm 32: no chain planned before frame until
int BOTLIB_StrafeJumpHops(edict_t* self);	// hops so far in the running chain
void BOTLIB_StrafeJumpWhy(edict_t* self, int* why, int* stop);	// bot_model_trace: how the last look at starting a chain ended
void BOTLIB_StrafeJumpEnd(edict_t* self, const char* why);				// End a running hop chain now (aborted)
qboolean BOTLIB_MoveTune(void);													// bot_movetune: mid-round hops, priced drops/climbs (0 = previous behavior, for A/B runs)
int BOTLIB_StringPullFrame(edict_t* self);									// Last frame this bot's next-node pointer was string-pulled
int BOTLIB_AvoidFrame(edict_t* self);										// Last frame an obstacle deflection steered this bot
void BOTLIB_FallGuard(edict_t* self, usercmd_t* ucmd);						// Stand still when the next stretch of the commanded move ends in fall damage
void BOTLIB_LadderBack(edict_t* self, usercmd_t* ucmd);						// bot_ladderback: get onto a ladder from its top
void BOTLIB_LadderExit(edict_t* self, usercmd_t* ucmd);						// bot_ladderexit 1: finish a ladder's top exit
void BOTLIB_LipGrab(edict_t* self, usercmd_t* ucmd);						// bot_lipguard 2: off a floor link's ledge onto its ladder face: climb back
void BOTLIB_FallTrack(edict_t* self, const usercmd_t* ucmd);										// Per frame: remember takeoff point and which movement code was driving
void BOTLIB_NoteFall(edict_t* self, float delta, int damage);				// Fall damage applied to a bot (bot_debug line + stats)
void BOTLIB_StrafeJumpCmd(edict_t* self, usercmd_t* ucmd);							// After input -> usercmd: drive the hops while a chain runs

// botlib_hunt.c -- hunting drive (go find the enemy when nothing has happened for a while)
qboolean BOTLIB_HuntGoal(edict_t* self);
void BOTLIB_ModelDrillSpawns(edict_t **team_spawn, int nteams, edict_t **pot, int npot);	// bot_countdown 4194304: teams spawn at the drops' spots in turn
qboolean BOTLIB_SpawnTrapped(const vec3_t org);								// Spawn point on a side the nav report marked TRAPPED (this map)
qboolean BOTLIB_RoleLoadout(edict_t* self);		// Team loadouts: one sniper + spray (M4/MP5), all kevlar
qboolean BOTLIB_RoleLoadoutForTeam(edict_t* self, int team);
void BOTLIB_RoleLoadoutBetweenRounds(edict_t* self);
qboolean BOTLIB_IsSniperRole(edict_t* self);
qboolean BOTLIB_IntentOn(void);					// bot_intent in a team round: the seam decides movement (botlib_intent.c)
qboolean BOTLIB_IntentHolding(edict_t* self);
const char* BOTLIB_IntentModeName(edict_t* self);
void BOTLIB_IntentThink(edict_t* self);				// Where Think_Gamemode ran: inputs, director, routes
void BOTLIB_IntentArbiter(edict_t* self);			// After Wander: applies the intent; safety layers run after it
void BOTLIB_ModelShutdown(void);
void BOTLIB_ModelLoad(void);						// Map start: the learned director's file, or the rule director (botlib_modeldir.c)
qboolean BOTLIB_ModelActive(void);
qboolean BOTLIB_ModelAdvHolds(const edict_t *self);	// bot_adv 2: stands on its angle after a lost contact
qboolean BOTLIB_ModelHuntRouted(const edict_t *self);	// bot_huntnav: this frame's model route request is a hunt's
void BOTLIB_HuntNavDecide(edict_t *self, qboolean pending, const vec3_t target);	// bot_huntnav: a hunt decision, route asked for or kept
void BOTLIB_HuntNavPrint(void);						// bot_huntnav: BOTLIB_HUNTNAV stats lines
qboolean BOTLIB_ModelDrives(void);	// bot_model 1: the model plays; 2 is the shadow
const char *BOTLIB_ModelLaneState(const edict_t *self);			// bot_linger 1: on / end<why> / none / lift, NULL when off
void BOTLIB_ModelMoveTag(const edict_t *self, char *buf, size_t size);	// bot_lanes/bot_snpos state for STUCK and BOTFALL lines, "" when both are off
void BOTLIB_ModelRouteStart(void);
void BOTLIB_ModelLaneFollow(edict_t *self, const vec3_t from);	// jump file "follow": landed before the go, away from its lane
// botlib_dial.c: bot_dial, how far forward a bot stands at the go
int BOTLIB_DialBits(const edict_t *self);
qboolean BOTLIB_DialAny(int bit);
void BOTLIB_DialLoad(void);
void BOTLIB_DialLean(const edict_t *self, int spot, int foe, int nl, const float *base, float *hab);
float BOTLIB_DialWay(int spot, int foe, int l);
void BOTLIB_DialPrint(void);
void BOTLIB_DialHalf(const edict_t *self);
void BOTLIB_ModelRouteMark(qboolean routed);
void BOTLIB_ModelGoalMark(void);
qboolean BOTLIB_ModelOnward(edict_t* self, vec3_t pos);	// Where the model last said it goes after this zone
qboolean BOTLIB_IntentModelOnward(edict_t* self);
qboolean BOTLIB_IntentChainOnward(edict_t* self);	// bot_model_hopexec: a hop chain at the route's end goes on
double BOTLIB_GoalPickStart(void);		// bot_model_stats: every goal pick, with or without a model
void BOTLIB_GoalPickDone(double t0);
void BOTLIB_ModelTraceWander(edict_t* self);	// bot_model_trace: what the path code asked for, before the arbiter
void BOTLIB_ModelTrace(edict_t* self);			// bot_model_trace: and what is left of it after the safety layers
void BOTLIB_HoldLook(edict_t* self);				// Watch a visible lane or a sound while holding
void BOTLIB_AIM_CombatBook(edict_t* self);			// Fight bookkeeping and calibration trackers
#define FS_OUTNUM 16	// sense_cover_reason of a bot_outnumbered cover (#296)
void BOTLIB_OutnumberedNoAdvance(edict_t* self);	// bot_outnumbered 2: no closing on known enemies while outnumbered
int BOTLIB_AIM_DodgeSide(edict_t* self);	// INTENT_DODGE_LEFT / _RIGHT as executed, else none
qboolean BOTLIB_AIM_DodgeExec(edict_t* self, int dodge, float speed);	// One view-relative dodge step (INTENT_DODGE_*); false when blocked
void BOTLIB_PostKillDrive(edict_t* self);											// bot_postkill: a known kill and nothing else in sight, move on
void BOTLIB_SniperOverwatch(edict_t* self);		// Sniper holds a vantage point once reached; with roles on: the perch lifecycle driver
#define BOTLIB_SN_NONE			0
#define BOTLIB_SN_TRAVEL		1
#define BOTLIB_SN_HOLD			2
#define BOTLIB_SN_RELOCATE		3
#define BOTLIB_SN_RETREAT		4
qboolean BOTLIB_SniperGoal(edict_t* self);			// Goal picker hook: perch travel / hold; true if it owns the goal
qboolean BOTLIB_AcqLongTravel(edict_t* self);	// bot_acquire 2: on a long relocation that started unscoped (#252)
qboolean BOTLIB_SniperLifecycle(edict_t* self);	// Sniper bot runs the Phase D lifecycle (roles on, table ready)
void BOTLIB_SniperRoundStart(edict_t* self);		// New round: drop perch state and re-plan
qboolean BOTLIB_RifleActive(edict_t* self);		// Rifleman runs the hotspot lifecycle (roles on, assignment made)
void BOTLIB_LegacyNote(edict_t *self, const char *why);	// bot_debug line when a TAC-mode bot falls back to legacy ACE behaviour
qboolean BOTLIB_RifleGoal(edict_t* self);			// Goal picker hook: hotspot run / hold; true if it owns the goal
const char* BOTLIB_ModeName(edict_t* self);			// Telemetry: current decision mode (fight, perch_hold, search_look, ...)
const char* BOTLIB_POLICY_ModeName(edict_t* self);	// Telemetry: policy_hold / policy_travel, NULL when the policy is idle
int BOTLIB_TAC_IntelMode(edict_t* self);			// IN_MODE_* of the last intel order
const char* BOTLIB_AIM_DodgeName(edict_t* self);	// Telemetry: dodge state name
void BOTLIB_RifleDrive(edict_t* self);				// Per-frame: hold, bound, push
void BOTLIB_RifleRoundStart(edict_t* self);
void BOTLIB_PositionHold(edict_t* self);			// Opening: hold and watch after reaching the lane
void BOTLIB_PositionHoldReset(edict_t* self);
qboolean BOTLIB_WatchTarget(edict_t* self, vec3_t out);	// Visible watch point (hotspot with LOS), else enemy-side direction
void BOTLIB_RememberEnemySide(edict_t* self);		// Steer toward the node after next when the shortcut is safe (corner cutting)

// ===========================================================================
// botlib_ai.c
// ===========================================================================
void BOTLIB_Init(edict_t* self); // Initializing... HAL9000 is online.
void BOTLIB_Think(edict_t* self); // Thinking... I'm sorry Rekkie, I can't do that.
void BOTLIB_BotInputToUserCommand(edict_t* ent, bot_input_t* bi, usercmd_t* ucmd, vec3_t delta_angles, int time); // Translates bot input to actual Q2 movement calls
qboolean BOTLIB_Infront(edict_t* self, edict_t* other, float amount); // I see everything... in front of me
qboolean BOTLIB_OriginInfront(edict_t* self, vec3_t origin, float amount);
qboolean BOTLIB_MovingToward(edict_t* self, vec3_t origin, float amount);
qboolean BOTLIB_CanMove(edict_t* self, int direction); // Can bot move in direction
void BOTLIB_TouchingLadder(edict_t* self);
void BOTLIB_LadderProbeLog(edict_t* self, const trace_t* tr);	// bot_debug: ladder probe hits on the ground (#233)
void BOTLIB_ClimbFace(edict_t* self);
float BOTLIB_ThrowingKnifePitch(edict_t* self); // Get pitch required to reach knife throwing target
void BOTLIB_PlayerNoise(edict_t* who, vec3_t where, int type);
int BOTLIB_GetEquipment(edict_t* self); // Does bot need weapons, items, ammo? If so
//void BOTLIB_CheckCurrentWeapon(edict_t* self); //rekkie -- Check to make sure we're using a primary weapon where possible
void BOTLIB_GetWeaponsAndAmmo(edict_t* self); //rekkie -- Locate and pickup a primary weapon if we need one
short BOTLIB_FindVisibleAllies(edict_t* self);
typedef enum
{
	BOT_VIS_NONE,
	BOT_VIS_EYES,
	BOT_VIS_CHEST,
	BOT_VIS_LOWER,
	BOT_VIS_COUNT
} bot_vis_point_t;
qboolean BOTLIB_FindEnemy(edict_t* self);
void BOTLIB_VisPoint(edict_t* enemy, bot_vis_point_t point, vec3_t out);
void BOTLIB_VisStats(qboolean reset);
void BOTLIB_VisAimCount(bot_vis_point_t point);
void BOTLIB_PickLongRangeGoal(edict_t* self);
double BOTLIB_PickClock(void);				// bot_pick_stats: wall clock in us, 0 when off
typedef struct
{
	int routes, expansions, closest, tail_tries;
	double route_us, closest_us;
} bot_pick_count_t;
extern bot_pick_count_t bot_pick_count;		// Work done by the goal pick in progress

// What the bots' code keeps per seat outside bot_t. A seat that gets another player in the middle of a game (the gauntlet) is
// wiped with BOTLIB_ClearSeat; `first`: the index of client 1 (0 = arrays by entity number)
void BOTLIB_SeatState(void *at, size_t size, size_t each, int first);
void BOTLIB_ClearSeat(const edict_t *self);
#define SEAT_NAME2(l)	seat_state_##l
#define SEAT_NAME(l)	SEAT_NAME2(l)
#define SEAT_STATE(a, first) \
	static void __attribute__((constructor)) SEAT_NAME(__LINE__)(void) { BOTLIB_SeatState(a, sizeof(a), sizeof((a)[0]), first); }

typedef struct botlib_noises_s
{
	edict_t* owner[MAX_CLIENTS];	// The ent who made the noise

	// Noise timers
	int self_time[MAX_CLIENTS];
	int weapon_time[MAX_CLIENTS];
	int impact_time[MAX_CLIENTS];

	// Location of noise
	vec3_t self_origin[MAX_CLIENTS];
	vec3_t weapon_origin[MAX_CLIENTS];
	vec3_t impact_origin[MAX_CLIENTS];

} botlib_noises_t;
extern botlib_noises_t botlib_noises;

// Actionable flags
#define ACTION_NONE				BIT(0)	// No action taken
#define ACTION_ATTACK			BIT(1)	// Tap the attack button
#define ACTION_USE				BIT(2)
#define ACTION_RESPAWN			BIT(3)
#define ACTION_JUMP				BIT(4)	// Small jumps - tapping the jump button
#define ACTION_MOVEUP			BIT(5)
#define ACTION_CROUCH			BIT(7)
#define ACTION_MOVEDOWN			BIT(8)
#define ACTION_MOVEFORWARD		BIT(9)
#define ACTION_MOVEBACK			BIT(11)
#define ACTION_MOVELEFT			BIT(12)
#define ACTION_MOVERIGHT		BIT(13)
#define ACTION_BOXJUMP			BIT(15)	// Higher jumps
#define ACTION_TALK				BIT(16)
#define ACTION_GESTURE			BIT(17)
#define ACTION_WALK				BIT(19)
#define ACTION_AFFIRMATIVE		BIT(20)
#define ACTION_NEGATIVE			BIT(21)
#define ACTION_GETFLAG			BIT(23)
#define ACTION_GUARDBASE		BIT(24)
#define ACTION_PATROL			BIT(25)
#define ACTION_FOLLOWME			BIT(27)
#define ACTION_HOLDJUMP			BIT(28)	// Hold the jump button and release when touching ground
#define ACTION_HOLDPOS			BIT(29)	// Hold position
#define ACTION_JUMPPAD			BIT(30)


// ===========================================================================
// botlib_ctf.c
// ===========================================================================
qboolean BOTLIB_Carrying_Flag(edict_t* self);
int BOTLIB_InterceptFlagCarrier(edict_t* self, int team, float distance);
qboolean BOTLIB_IsFlagHome(edict_t* self, int team, float distance);
qboolean BOTLIB_IsFlagDropped(edict_t* self, int team, float distance);
void BOTLIB_Update_Flags_Status(void);
int BOTLIB_CTF_Get_Flag_Node(edict_t* ent);
int BOTLIB_NearestFlag(edict_t* self);
float BOTLIB_DistanceToFlag(edict_t* self, int flagType);
void BOTLIB_CTF_Goals(edict_t* self);

// ===========================================================================
// botlib_esp.c
// ===========================================================================
int BOTLIB_ESPGetTargetNode(edict_t *ent, edict_t* leader);
float BOTLIB_DistanceToLeader(edict_t* self, edict_t* leader);
int BOTLIB_FindMyLeaderNode(edict_t* self);
int BOTLIB_FindEnemyLeaderNode(edict_t* self, int teamNum);
void BOTLIB_ESP_Goals(edict_t* self);

typedef struct ctf_status_s
{
	edict_t* flag1; // Red flag
	edict_t* flag2; // Blue flag
	int flag1_home_node; // The node where the red flag initially spawns
	int flag2_home_node; // The node where the blue flag initially spawns
	int flag1_curr_node; // The node where the red flag currently resides
	int flag2_curr_node; // The node where the blue flag currently resides
	qboolean flag1_is_home; // If the red flag is home
	qboolean flag2_is_home; // If the blue flag is home
	qboolean flag1_is_dropped; // If the red flag was dropped
	qboolean flag2_is_dropped; // If the blue flag was dropped
	qboolean flag1_is_carried; // If the red flag is being carried
	qboolean flag2_is_carried; // If the blue flag is being carried
	edict_t* player_has_flag1; // If any ent has the red flag
	edict_t* player_has_flag2; // If any ent has the blue flag
	float team1_carrier_dist_to_home; // How close the red team carrier is to the home red flag node
	float team2_carrier_dist_to_home; // How close the blue team carrier is to the home blue flag node
} ctf_status_t;
extern ctf_status_t bot_ctf_status;

// ===========================================================================
// botlib_esp.c
// ===========================================================================
int BOTLIB_ESP_Get_Target_Node(edict_t* ent);
int BOTLIB_InterceptLeader(edict_t* self, int team, float distance);

typedef struct esp_status_s
{
	edict_t* esp_target; // ETV: target edict
	int esp_target_node; // ETV: the closest node where the target resides
	qboolean esp_target_captured; // ETV: if we've already captured the target this round
	float esp_leader_dist_to_target; // ETV: how close team1 leader is from the target
	int esp_team1_leader_area; // ATL: Approximate area where team1 leader is (helps bots find the bad guy)
	int esp_team2_leader_area; // ATL: Approximate area where team1 leader is (helps bots find the bad guy)
	int esp_team3_leader_area; // ATL: Approximate area where team1 leader is (helps bots find the bad guy)
} esp_status_t;
extern esp_status_t bot_esp_status;

// Get flag, retrieve flag, intercept flag carrier, etc.
typedef enum
{
	BOT_ESP_STATE_NONE, // No / Normal state (both teams actively attacking)
	BOT_ESP_COVER_TEAM_LEADER, // Cover the team leader
	BOT_ESP_ATTACK_TARGET, // Attack the target (enemy leader or target area)
	BOT_ESP_DEFEND_TARGET, // Defend the target (team leader or target area)
	BOT_ESP_RETREAT, // Retreat from the target (enemy leader or target area)
	BOT_ESP_WANDER, // Wander around, find enemies, equipment, etc
} bot_esp_state_t;

// Get flag, retrieve flag, intercept flag carrier, etc.
typedef enum
{
	BOT_CTF_STATE_NONE, // No state
	BOT_CTF_STATE_GET_ENEMY_FLAG, // Get enemy flag sitting in its home location
	BOT_CTF_STATE_GET_DROPPED_ENEMY_FLAG, // Get dropped enemy flag
	BOT_CTF_STATE_CAPTURE_ENEMY_FLAG, // Got flag, now capture it
	BOT_CTF_STATE_ATTACK_ENEMY_CARRIER, // Enemy has our flag, go after them
	BOT_CTF_STATE_RETURN_TEAM_FLAG, // Our team flag is on the ground, go return it
	BOT_CTF_STATE_COVER_FLAG_CARRIER, // We have the enemy flag, cover the bot who has it
	BOT_CTF_STATE_FORCE_MOVE_TO_FLAG, // Special case. Bot is forced to move in direction of flag.
	BOT_CTF_STATE_GET_DROPPED_ITEMS // Gets dropped weapons, items, etc from ground

} bot_ctf_state_t;

// ===========================================================================
// botlib_cmd.c
// ===========================================================================
qboolean BOTLIB_SV_Cmds(void);	// Server commands
void BOTLIB_LOS_Replay(const char* in_path, const char* out_path);	// botlib_los.c
qboolean BOTLIB_Commands(edict_t* ent); // Client commands


// ===========================================================================
// botlib_communication.c
// ===========================================================================
typedef enum
{
	CHAT_WELCOME,
	CHAT_KILLED,
	CHAT_INSULTS,
	CHAT_GOODBYE,
	CHAT_VICTORY,
	CHAT_RAGE,
} bot_chat_types_t;

void UpdateBotChat(void);
void BOTLIB_Wave(edict_t* ent, int type);
void BOTLIB_PrecacheRadioSounds(void);
void BOTLIB_AddRadioMsg(radio_t* radio, int sndIndex, int len, edict_t* from_player);
void BOTLIB_Radio(edict_t* self, usercmd_t* ucmd);
void BOTLIB_Chat(edict_t *bot, bot_chat_types_t chattype);
void BOTLIB_Say(edict_t* ent, char* pMsg, qboolean team_message);

// Wave (gesture) types
#define WAVE_FLIPOFF			1
#define WAVE_SALUTE				2
#define WAVE_TAUNT				3
#define WAVE_WAVE				4
#define WAVE_POINT				5

// Radio flags
#define RADIO_1					BIT(0)
#define RADIO_2					BIT(1)
#define RADIO_3					BIT(2)
#define RADIO_4					BIT(3)
#define RADIO_5					BIT(4)
#define RADIO_6					BIT(5)
#define RADIO_7					BIT(6)
#define RADIO_8					BIT(7)
#define RADIO_9					BIT(8)
#define RADIO_10				BIT(9)
#define RADIO_BACK				BIT(10)
#define RADIO_COVER				BIT(11)
#define RADIO_DOWN				BIT(12)
#define RADIO_ENEMY_DOWN		BIT(13)
#define RADIO_ENEMY_SIGHTED		BIT(14)
#define RADIO_FORWARD			BIT(15)
#define RADIO_GO				BIT(16)
#define RADIO_IM_HIT			BIT(17)
#define RADIO_LEFT				BIT(18)
#define RADIO_REPORTIN			BIT(19)
#define RADIO_RIGHT				BIT(20)
#define RADIO_TAKING_FIRE		BIT(21)
#define RADIO_TEAMMATE_DOWN		BIT(22)
#define RADIO_TEAM_REPORT_IN	BIT(23)
#define RADIO_UP				BIT(24)

// Each of the possible radio messages and their length
typedef struct bot_radio_msg_s
{
	char* msg;			// the msg name 
	int length;			// length in server frames (ie tenths of a second), rounded up
	int sndIndex;
} bot_radio_msg_t;

static bot_radio_msg_t bot_male_radio_msgs[] = {
  {"1", 6, 0},
  {"2", 6, 0},
  {"3", 8, 0},
  {"4", 7, 0},
  {"5", 8, 0},
  {"6", 9, 0},
  {"7", 8, 0},
  {"8", 7, 0},
  {"9", 7, 0},
  {"10", 6, 0},
  {"back", 6, 0},
  {"cover", 7, 0},
  {"down", 13, 0},
  {"enemyd", 10, 0},
  {"enemys", 9, 0},
  {"forward", 6, 0},
  {"go", 6, 0},
  {"im_hit", 7, 0},
  {"left", 7, 0},
  {"reportin", 9, 0},
  {"right", 6, 0},
  {"taking_f", 22, 0},
  {"teamdown", 13, 0},
  {"treport", 12, 0},
  {"up", 4, 0}
};

static bot_radio_msg_t bot_female_radio_msgs[] = {
  {"1", 5, 0},
  {"2", 5, 0},
  {"3", 5, 0},
  {"4", 5, 0},
  {"5", 5, 0},
  {"6", 8, 0},
  {"7", 7, 0},
  {"8", 5, 0},
  {"9", 5, 0},
  {"10", 5, 0},
  {"back", 6, 0},
  {"cover", 5, 0},
  {"down", 6, 0},
  {"enemyd", 9, 0},
  {"enemys", 9, 0},
  {"forward", 8, 0},
  {"go", 6, 0},
  {"im_hit", 7, 0},
  {"left", 8, 0},
  {"reportin", 9, 0},
  {"right", 5, 0},
  {"taking_f", 22, 0},
  {"teamdown", 10, 0},
  {"treport", 12, 0},
  {"up", 6, 0}
};
static const int bot_numMaleSnds = (sizeof(bot_male_radio_msgs) / sizeof(bot_male_radio_msgs[0]));
static const int bot_numFemaleSnds = (sizeof(bot_female_radio_msgs) / sizeof(bot_female_radio_msgs[0]));


// ===========================================================================
// botlib_items.c
// ===========================================================================


// ===========================================================================
// botlib_math.c
// ===========================================================================
qboolean BOTLIB_VectorCompare(vec3_t v1, vec3_t v2, const float epsilon);
bool	 BOTLIB_BoxIntersection(vec3_t amins, vec3_t amaxs, vec3_t bmins, vec3_t bmaxs);
qboolean BOTLIB_IsAimingAt(edict_t* self, edict_t* other);

// ===========================================================================
// botlib_movement.c
// ===========================================================================
qboolean BOTLIB_DoParabolaJump(edict_t* self, vec3_t targetpoint);
void BOTLIB_Look(edict_t* self, usercmd_t* ucmd);


// ===========================================================================
// botlib_nav.c
// ===========================================================================
// Find all possible paths -- s

#define MAX_NAV_AREAS 32
#define MAX_NAV_AREAS_EDGES 64
#define MAX_NAV_AREAS_PATHS 512 //512
#define MAX_NAV_AREAS_NODES 4096
extern int DFS_area_nodes[MAX_NAV_AREAS][MAX_NAV_AREAS_NODES]; // Area nodes - [(32 * 1024) * 4 bytes = 132k]
extern int DFS_area_edges[MAX_NAV_AREAS][MAX_NAV_AREAS_EDGES]; // Area edge nodes (area edges that connect to other areas) - [(32 * 64) * 4 bytes = 8k]



typedef struct {

	// Areas
	int total_areas; // Total number of areas
	//int area_nodes[MAX_NAV_AREAS][MAX_NAV_AREAS_NODES]; // A collection of all nodes in an area
	int** area_nodes;

	int adjacency_matrix[MAX_NAV_AREAS][MAX_NAV_AREAS]; // Store adjacency matrix of areas

	// Depth-first Search
	bool dfs_visited[MAX_NAV_AREAS]; // Visited areas
	int dfs_len; // 
	int dfs_path[MAX_NAV_AREAS]; // Temp path
	int dfs_paths[MAX_NAV_AREAS_PATHS][MAX_NAV_AREAS]; // Full path array [(512 * 32) * 4 bytes = 64k]
	int dfs_path_count; // Total unique paths found



} nav_area_t;
extern nav_area_t nav_area;

void BOTLIB_MallocAreaNodes(void);
void BOTLIB_FreeAreaNodes(void);

void BOTLIB_InitAreaNodes(void); // Init area nodes to INVALID
void BOTLIB_InitAreaConnections(void); // Init and make area connections
qboolean BOTLIB_CanGotoNode(edict_t* self, int goal_node, qboolean path_randomization); // Supports new and old pathing methods
void BOTLIB_NAV_GraphChanged(void);					// Call after any link/node change: drops cached reachability
const byte *BOTLIB_NAV_ReachableFrom(int node);		// Forward-reachable set (byte per node), cached; NULL if node invalid
qboolean BOTLIB_NAV_CanReach(int from, int to);
qboolean BOTLIB_NAV_LinkHard(int from, int to, int type);	// a jump, drop, ladder or water link
void BOTLIB_NAV_SetHardCost(float cost);			// Dijkstra adds this to every hard link until set back to 0
void BOTLIB_NAV_SetMateCost(int n, const vec3_t* pos, float k, float r);	// bot_react 64: links near these places cost up to 1 + k times; n 0 = off
void BOTLIB_NAV_SetHardDrop(float drop);			// > 0: a link that loses more height than this is hard too
void BOTLIB_NAV_SetSmallDrop(float drop, qboolean walk);			// > 0: a stand or crouch drop that loses less height than this is not hard
#define CD_SPEED 280.f		// bot_countdown: u/s a bot's countdown path averages (bots 1,160-1,190 u in 4.1 s, people 1,300), routes are a little longer
#define CD_MARGIN 0.5f		// bot_countdown: s between the estimated landing and the end of the free falls
float BOTLIB_CountdownFreeS(const edict_t *self);	// bot_countdown: seconds of damage-free falls left (LCA, spawn shield); 0 when off
qboolean BOTLIB_NAV_CountdownDrop(float free_s, int from, int to, int type, float secs_to_from);	// a drop that lands in time onto a spot with a way on
void BOTLIB_NAV_CountdownPrint(void);				// bot_countdown: a BOTCD line a minute
void BOTLIB_NAV_CountdownLinks(void);				// bot_countdown 4: drop links from <bot_model_dir>/<map>.cddrop, at nav load
qboolean BOTLIB_NAV_CountdownLink(int from, int to);	// bot_countdown 4: from->to is one of them
int BOTLIB_NAV_CountdownLinkGet(int i, int *from, int *to, float *share);	// bot_countdown 4: link i of them (returns their count, 0 past the end)
float BOTLIB_NAV_CountdownDrawScale(void);			// bot_countdown 8: people's map rate over the linked drops' shares (1-4)
void BOTLIB_ModelCountdownPrint(void);				// bot_countdown 8: the BOTCDDRAW line; 16: the BOTCDLEG line
qboolean BOTLIB_ModelLegOn(const edict_t *self);	// bot_countdown 16: the bot runs a lane leg straight off an edge
qboolean BOTLIB_ModelLegSteer(edict_t *self);		// bot_countdown 16: steer that leg (after the arbiter); true while one runs
qboolean BOTLIB_ModelCountdownRun(const edict_t *self);	// bot_countdown 16/32: no persona pace cap (on a leg; 32: on a lane in the countdown)
void BOTLIB_ModelCdDropTick(edict_t *self, qboolean landed, float drop, qboolean hurt, int air_frame);	// bot_debug: the BOTCDDROP line (countdown drops of 190 u+), each FallTrack
void BOTLIB_NAV_CountdownTick(edict_t *self);		// bot_countdown 4: a route with one of them ahead when falls hurt again is planned afresh
qboolean BOTLIB_NAV_InCore(int node);					// In the largest strongly connected component (can get there and back)
void BOTLIB_NAV_SinkExitLinks(void);				// bot_sinkexit (#442): links out of sinks onto a nearby core ladder rung, at nav load
void BOTLIB_NAV_SinkExitTick(edict_t *self);		// bot_sinkexit: per-frame counters for those links
qboolean BOTLIB_NAV_SinkExitIsLink(int from, int to);	// bot_sinkexit: from->to is one of those links
int BOTLIB_NAV_SinkExitCounts(int *tries, int *climbs, int *exits);	// bot_sinkexit: links added this map (returned) and their counters
void BOTLIB_SinkExitPrint(void);					// bot_sinkexit: BOTLIB_SINKEXIT stats line, at shutdown
int BOTLIB_NAV_ComputeSCC(int *comp);				// Tarjan SCC: comp[node] ids, returns the count
qboolean BOTLIB_NAV_InDryCore(int node);			// in the biggest land-only component (no swim needed to leave)
int BOTLIB_NAV_ComputeSCCDry(int *comp);			// the same over land nodes only (water nodes get INVALID)
qboolean BOTLIB_CanVisitAreaNode(edict_t* self, int goal_node); // Checks if possible to traverse from current node to goal_node
void BOTLIB_GetAreaPath(edict_t* self, int goal_node); // Sets a path from area-to-area
qboolean BOTLIB_GetNextAreaNode(edict_t* self);
void BOTLIB_UpdateAllAreaEdges(void); // Stores all the nodes within an area that connect to an external area (edge nodes)
int BOTLIB_GetRandomEdgeConnection(int area_1, int area_2); // Returns a random edge node that is inside the second area (so the bot traverses just inside the next area)
void BOTLIB_DepthFirstSearch(edict_t* self, int current, int destination); // Finds ALL possible paths from current to destination using the Depth-First Search (DFS) algorithm
void BOTLIB_RandomizeAreaColors(void); // Randomize area colors
void BOTLIB_AutoArea(edict_t* self);
qboolean BOTLIB_DijkstraAreaPath(edict_t* ent, int from, int to, qboolean path_randomization, int area, qboolean build_new_path);
qboolean BOTLIB_DijkstraPath(edict_t* ent, int from, int to, qboolean path_randomization);
void BOTLIB_NAV_SetFloor(float z);	// bot_height: path searches stay on nodes at least this high; -99999 = off
// Find all possible paths -- e

// Forward declaration
struct botlib_sll_t;

// // Node data for our linked list
// typedef struct {
// 	struct botlib_sll_t* next;	// Next node
// 	int	node;			// Node number
// 	float cost;			// Cost from previous node to this node
// 	int parent_node;	//rekkie -- the node we came from
// } botlib_sll_nodes_t;

// Copilot suggestion
typedef struct botlib_sll_nodes_t {
    struct botlib_sll_nodes_t* next;	// Next node
    int	node;			// Node number
    float cost;			// Cost from previous node to this node
    int parent_node;	//rekkie -- the node we came from
} botlib_sll_nodes_t;

// A double-ended singly linked list
// This allows data to be added to the front or back of the list.
typedef struct {
	botlib_sll_nodes_t* head; // Front
	botlib_sll_nodes_t* tail; // Back
} botlib_sll_t;
//}	ltklist_t;

// ===========================================================================
// botlib_nodes.c
// ===========================================================================
void BOTLIB_LinkNodesNearbyNode(edict_t* ent, int from);
qboolean BOTLIB_CanVisitNode(edict_t* self, int goal_node, qboolean path_randomization, int area, qboolean build_new_path);

void BOTLIB_GroupConnectedNodeArea(edict_t* self, int start_node);
void BOTLIB_SetAllNodeNormals(void);

// ===========================================================================
// botlib_spawn.c
// ===========================================================================
qboolean BOTLIB_SaveBotsFromPreviousMap(void);
qboolean BOTLIB_AddBotsFromPreviousMap(float percent, int saved);
void BOTLIB_RandomizeTeamNames(edict_t* bot); // Randomize team names in teamplay
void BOTLIB_RandomizeTeamSkins(edict_t* bot); // Randomize team skins in teamplay
int BOTLIB_RandomSkin(edict_t* bot, char* skin, int force_gender); // Pick a random skin and return the skin's gender
edict_t* BOTLIB_SpawnBot(int team, int force_gender, char* force_name, char* force_skin); // Spawn a bot
void BOTLIB_PutClientInServer(edict_t* bot, qboolean respawn, int team);
void BOTLIB_RemoveBot(char* name); // Remove bot by name or 'ALL' to remove all bots
void BOTLIB_RemoveTeamplayBot(int team); // Remove bot from team
void BOTLIB_ChangeBotTeam(int from_team, int to_team); // Change a bot [from team] ==> [to team]
void BOTLIB_CheckBotRules(void); // Adding/Removing/Auto-balance bots
void BOTLIB_SetUserinfo(edict_t* bot, const int team, int force_gender, char* force_name, char* force_skin);

// ===========================================================================
// botlib_spawnpoints.c
// ===========================================================================

// Custom spawnpoints
typedef struct {
	qboolean inuse;		// If the spawn point is in use, or has been deleted and is now free to replace
	vec3_t origin;		// Spawn point location
	vec3_t angles;		// Spawn point direction
} dc_sp_t;
extern dc_sp_t* dc_sp;
extern int dc_sp_count; // Total spawn points
extern qboolean dc_sp_edit; // If the spawn points have been made visible for editing
#define DC_SP_LIMIT 255 // Maximum spawn points
#define DC_SP_VERSION 1 // Version of spawn point file
void DC_Init_Spawnpoints(void); // Initialise spawn points
void DC_Free_Spawnpoints(void); // Free the spawn points
void DC_Add_Spawnpoint(edict_t* ent); // Add a spawn point at the player location
void DC_Remove_Spawnpoint(edict_t* self); // Remove a spawn point at the player location
void DC_Get_Map_Spawnpoints(void); // Find and add all the map spawn points to the dc_sp[] array
void BOTLIB_Show_Spawnpoints(void); // Find and display (as visible ents) all spawn points (map and custom)
void DC_Save_Spawnpoints(void);	// Save the spawn points
void DC_Load_Spawnpoints(void);	// Load the spawn points


// ===========================================================================
// botlib_weapons.c
// ===========================================================================
int BOTLIB_CheckWeaponLoadedAmmo(edict_t* self, int item_num);
qboolean BOTLIB_ChangeSpecialWeapon(edict_t* ent, int item_num);
void BOTLIB_ReadyWeapon(edict_t* self);
void BOTLIB_HumanStateTick(edict_t* self);
qboolean BOTLIB_HumanBandage(edict_t* self);
qboolean BOTLIB_ChooseWeapon(edict_t* self);
void BOTLIB_Reload(edict_t* self);
void BOTLIB_DryFire(edict_t* self, usercmd_t* ucmd);
// botlib_weap.c -- bot_weap (v109weap): weapon handling from people's games
int BOTLIB_WeapBits(void);
int BOTLIB_WeapBitsOf(edict_t *self);	// this bot's bits (bot_weap_b on team 2 when set)
int BOTLIB_WeapEmpty(edict_t *self, int primary, qboolean pistol_ok, qboolean threat, qboolean clips);	// bit 1: 0 = the usual rule, 1 reload now, 2 pistol
void BOTLIB_WeapEmptyEnd(edict_t *self);
int BOTLIB_WeapEmptyChoice(edict_t *self);
qboolean BOTLIB_EmptySeen(const edict_t *self, float *dist);	// an enemy in sight a moment ago; how far he was
qboolean BOTLIB_WeapReloadNow(edict_t *self);
qboolean BOTLIB_WeapSnLow(edict_t *self, int rounds, float dist, qboolean threat);	// bit 2
float BOTLIB_WeapRifleTol(edict_t *self, float dist);	// bit 4
// bot_nade (botlib_nade.c): an opening grenade
int BOTLIB_EmptyBits(const edict_t *self);	// bot_empty: his player's answer to an empty gun
int BOTLIB_EmptyDraw(edict_t *self, int primary, float dist, qboolean pistol_ok, qboolean clips);
qboolean BOTLIB_EmptyWatch(const edict_t *self);	// the last rounds in a fight: the weapon choice looks every 0.2 s
int BOTLIB_EmptyKnife(edict_t *self);
qboolean BOTLIB_EmptyFight(const edict_t *self);
int BOTLIB_EmptyLow(edict_t *self, int primary, int rounds, float dist, qboolean pistol_ok);
qboolean BOTLIB_EmptyAway(edict_t *self);	// the rifle in hand is about to be put away
qboolean BOTLIB_EmptyHand(const edict_t *self);	// the hand is as quick as a player's
void BOTLIB_EmptyCmd(edict_t *self, usercmd_t *ucmd);

// bot_loot: a dead player's gun in passing
void BOTLIB_LootThink(edict_t *self);
qboolean BOTLIB_LootOn(const edict_t *self);		// bit 4: it goes for guns
qboolean BOTLIB_LootGoing(const edict_t *self);
qboolean BOTLIB_LootRoute(edict_t *self);			// after the directors: true = its route is the gun's
qboolean BOTLIB_LootExec(edict_t *self);			// in the arbiter: true = the move is the gun's
qboolean BOTLIB_IntentGoto(edict_t *self, int node);	// the usual route search, drops that hurt last
qboolean BOTLIB_NadeBar(const edict_t *self, int item_num);	// a bot never takes a grenade in hand by any other code
qboolean BOTLIB_NadeHands(const edict_t *self);				// the habit has the hands: no weapon change, reload or bandage
int BOTLIB_NadeItem(edict_t *self, int item);
void BOTLIB_NadeCmd(edict_t *self, usercmd_t *ucmd);
void BOTLIB_NadeThrown(edict_t *self, edict_t *grenade, int speed);
void BOTLIB_NadeBang(edict_t *grenade);
void BOTLIB_NadeHurt(const edict_t *targ, const edict_t *attacker, int take, int health);
void BOTLIB_WeapPistolCmd(edict_t *self, usercmd_t *ucmd);	// bit 16
void BOTLIB_WeapReport(void);
qboolean BOTLIB_SniperZoom(edict_t* self);
//rekkie -- collecting weapons, items, ammo -- s
qboolean BOTLIB_CanTouchItem(edict_t* self, int typeNum);
qboolean BOTLIB_Need_Weapons(edict_t* self, int* primary_weapon, int* secondary_weapon);
qboolean BOTLIB_Need_Grenades(edict_t* self);
qboolean BOTLIB_Need_Knives(edict_t* self);
qboolean BOTLIB_Need_Dual_MK23(edict_t* self);
int BOTLIB_Need_Ammo(edict_t* self, int* primary_weapon, int* secondary_weapon);
int BOTLIB_Need_Special(edict_t* self, int* primary_weapon, int* secondary_weapon);
int BOTLIB_LocateFloorItem(edict_t* self, int* items_to_get, int items_counter);
int BOTLIB_GetEquipment(edict_t* self);
//rekkie -- collecting weapons, items, ammo -- e

// ===========================================================================
// botlib_utils.c and botlib_win.c
// ===========================================================================
void seed_random_number_generator(void);
void BOTLIB_SKILL_Init(edict_t* bot);
// Persona roster (#25)
#define BOT_PERSONA_STYLE 8
#define PERSONA_SNIPER_REF 0.20f	// human mean sniper share; a persona at it takes the sniper role as golden does
typedef struct bot_persona_s
{
	char id[32];
	char name[32];
	float skill;					// lobby-adjusted skill z of the archetype (reported; aim/reaction carry it)
	float aim, reaction, movement;	// centre of the per-bot draw, [-1,1] as skill.aim/reaction/movement
	float spread;					// half width of the uniform per-bot jitter around the centre
	float w_m4, w_mp5, w_m3, w_sniper;	// primary weapon shares
	float style[BOT_PERSONA_STYLE];	// style factor scores f0..f7 (styles.py); for the director's style slots, not read in golden
	float star;					// optional 20th field: the league's aim ask above 1.0 (the star excess), 0 when absent; read by bot_staraim, may be negative
} bot_persona_t;
int BOTLIB_PERSONA_Find(const char* key);
// botlib_cpace.c -- bot_cpace (bits, default 0): running speed and contact pace at each player's own level (v76pace)
int BOTLIB_AirfbBits(void);	// bot_airfb (botlib_airfb.c, v78air): time at hop speed held to the player's by feedback
void BOTLIB_AirfbFrame(edict_t *self, const usercmd_t *ucmd);
float BOTLIB_AirfbSoft(edict_t *self, float base);
float BOTLIB_AirfbStartK(edict_t *self);
qboolean BOTLIB_AirfbUnasked(edict_t *self);
qboolean BOTLIB_AirfbKeep(edict_t *self);
float BOTLIB_AirfbFloor(edict_t *self, float base);
void BOTLIB_AirfbChainEnd(edict_t *self, int *next_try);
qboolean BOTLIB_AirfbJumpHold(edict_t *self, int cur, int next);
void BOTLIB_AirfbStats(void);
int BOTLIB_CpaceBits(void);
float BOTLIB_CpaceTakeoff(edict_t *self, float base);						// bit 1: the chain-start speed drawn from the player's
void BOTLIB_CpaceTakeoffUsed(edict_t *self);
qboolean BOTLIB_CpaceHunt(edict_t *self, float since_sight, int loss_frame, float base_win);	// bit 2: the player's press after a loss
qboolean BOTLIB_CpaceLeaveFiring(void);
float BOTLIB_CpacePushK(edict_t *self);
int BOTLIB_HabBits(void);										// bot_hab (botlib_hab.c): the player's own habits, default 0
void BOTLIB_HabLegs(edict_t *self, float *k);
void BOTLIB_HabULegs(edict_t *self, float *u);
void BOTLIB_HabCmd(edict_t *self, usercmd_t *ucmd);
struct bot_intent_s;
int BOTLIB_BandBits(void);										// bot_band (botlib_bandage.c): people's movement while bandaging
qboolean BOTLIB_BleedsOut(edict_t *self);						// bot_bleedout 1: the bleeding kills before a bandage would stop it
qboolean BOTLIB_BandNoCrouch(void);								// bit 1: no forced crouch while the weapon is down
qboolean BOTLIB_BandOwns(edict_t *self);						// with bot_band: the weapon is down, no stop to shoot and no strafe out of a stand
void BOTLIB_BandIntent(edict_t *self, struct bot_intent_s *in);	// bit 2: the style's draw, and its hold in the arbiter
void BOTLIB_BandCmd(edict_t *self, usercmd_t *ucmd, qboolean protected_move);	// bit 2: the drawn cap
int BOTLIB_HabSnLimit(edict_t *self, int rounds, int max);
int BOTLIB_HabZoomLevel(edict_t *self);
qboolean BOTLIB_HabZoomed(edict_t *self);
int BOTLIB_SteadyBits(const edict_t *self);								// bot_steady (botlib_steady.c): no turning round every frame, default 0
void BOTLIB_SteadyReset(edict_t *self);
void BOTLIB_SteadyMap(void);
void BOTLIB_FirstReset(edict_t *self);									// bot_snfirst (botlib_first.c)
void BOTLIB_FirstThink(edict_t *self);
qboolean BOTLIB_FirstHold(edict_t *self);
void BOTLIB_FirstShot(edict_t *self, edict_t *enemy);
void BOTLIB_SteadyDodgeOff(edict_t *self);
void BOTLIB_SteadyOwner(edict_t *self, int owner);
qboolean BOTLIB_SteadyOutn(edict_t *self, const vec3_t left, float speed, const vec3_t to, const vec3_t side, qboolean hidden);
int BOTLIB_SteadyDodge(edict_t *self, int dodge);
qboolean BOTLIB_SteadyFlipped(edict_t *self);
void BOTLIB_SteadyFlip(edict_t *self, qboolean flip);
void BOTLIB_SteadyMeet(edict_t *self);
qboolean BOTLIB_SteadyPost(edict_t *self, qboolean seen);
void BOTLIB_SteadyRoute(edict_t *self);
void BOTLIB_HandCmd(edict_t *self, usercmd_t *ucmd);						// bot_hand (botlib_steady.c): the last word on a turn round, default 0
qboolean BOTLIB_HandLegShut(edict_t *self, int side);
int BOTLIB_HandLeg(edict_t *self, int frames);
float BOTLIB_HandReach(const edict_t *self);
qboolean BOTLIB_HandAhead(const edict_t *self);
qboolean BOTLIB_HandJumpUp(const edict_t *self);
qboolean BOTLIB_HandLadderSide(const edict_t *self);
qboolean BOTLIB_HandWallShot(const edict_t *self);
usercmd_t BOTLIB_HandMove(const edict_t *self, const usercmd_t *c, const vec3_t dir, float speed);
void BOTLIB_JumpUpFrame(void);
void BOTLIB_JumpUpReset(edict_t *self);
qboolean BOTLIB_JumpUpActive(const edict_t *self);
qboolean BOTLIB_JumpUpAvoided(const edict_t *ent, int from, int to);
qboolean BOTLIB_JumpUpCmd(edict_t *self, usercmd_t *ucmd);
void BOTLIB_JumpUpStats(void);
qboolean BOTLIB_HandQuick(edict_t *self);
qboolean BOTLIB_HandKeep(edict_t *self, const float *to);
float BOTLIB_HandArrive(edict_t *self, const float *at, float speed);
qboolean BOTLIB_GuardCanStop(edict_t *self, const usercmd_t *ucmd);
int BOTLIB_MvhBits(void);										// bot_mvh (botlib_mvh.c): movement habits, default 0
float BOTLIB_MvhStillSpeed(void);
float BOTLIB_MvhCarrySeconds(void);
void BOTLIB_MvhCarryCount(void);
qboolean BOTLIB_MvhCarryDrop(edict_t *self);					// bot_mvh 128: a threat cue ends the carried crouch
qboolean BOTLIB_AIM_ThreatView(edict_t *self);
qboolean BOTLIB_MvhBehind(edict_t *self);
void BOTLIB_MvhBehindLate(edict_t *self);
void BOTLIB_MvhLegDir(edict_t *self, qboolean side, vec3_t dir);
void BOTLIB_MvhLegFlip(edict_t *self, const vec3_t dir);
qboolean BOTLIB_MvhAirLean(edict_t *self, float *yaw, int src_threat);
void BOTLIB_MvhDiag(edict_t *self);
void BOTLIB_MvhRouteHold(edict_t *self, qboolean after);
void BOTLIB_MvhOutnSteady(edict_t *self, float *dir, const float *to);
qboolean BOTLIB_StringPullWalkable(edict_t *self, const vec3_t o, const vec3_t to);
qboolean BOTLIB_CpaceNoChase(edict_t *self, int loss_frame);					// bit 32: the player's draw says no chase after this loss										// bit 16: the fight legs' forward share factor										// bit 4: the cover leave does not wait for the burst
const bot_persona_t* BOTLIB_PERSONA_Get(int persona);
const bot_persona_t* BOTLIB_PERSONA_Next(int team, int* persona);
void BOTLIB_PERSONA_Add(const char* key, int team);
void BOTLIB_PERSONA_Pace(edict_t* self);	// route walking stretches by the movement draw (#328)
void BOTLIB_PERSONA_RunPace(edict_t* self);
// bot_fightmove (botlib_fightmove.c): movement in fights and after hits from people's numbers; 0 = off
struct bot_intent_s;
int BOTLIB_FightMoveBits(void);
void BOTLIB_FightMoveIntent(edict_t* self, struct bot_intent_s* i);	// the arbiter's intent, rewritten before it is applied
qboolean BOTLIB_FightMoveExec(edict_t* self);					// a hit dodge owns the move this frame
qboolean BOTLIB_FightMoveNoCrouch(edict_t* self);				// no burst crouch from the persona traits
float BOTLIB_FightMovePaceSlope(void);							// the persona pace cap's slope (60, or people's 17)
void BOTLIB_FightMoveCmd(edict_t* self, const usercmd_t* ucmd);	// last before ClientThink: the limp's command phase

// bot_react (botlib_react.c): reactions to events from people's numbers; 0 = off. The model director fills the context each look.
typedef struct bot_react_ctx_s
{
	int round, kills, vis_n;
	float t, dt, mates_alive, enemies_alive, goal_dist;
	const float *ve;			// the nearest enemy in the line, when vis_n > 0
	qboolean apply;				// the model's decision stands this look (not in a fight)
	qboolean won, locked, hunting, sniper_post, route_free, has_path, adv;
	int next_decision_at;		// out: a level frame the model's next decision waits for, 0 = no change
} bot_react_ctx_t;
#define REACT_ROUTED	1		// a route went out: the path search of this tick is used
#define REACT_ENDPOST	2		// a sniper left its post
int BOTLIB_ReactBits(void);
int BOTLIB_React(edict_t* self, bot_react_ctx_t* c, struct bot_intent_s* out);
void BOTLIB_ReactPrint(void);
void BOTLIB_ReactRouteCost(edict_t* self, qboolean on);	// bot_react 64: around the model's path searches
int BOTLIB_ModelZoneN(void);
void BOTLIB_ModelZoneCentre(int z, vec3_t out);
int BOTLIB_IntentRouteWhy(void);	// bot_reach: how the last model route call ended (botlib_intent.c RW_*: 0 ok 1 same 2/3 far ok/fail 4 ladder 5 noreach 6 dijkstra 7 wet)
void BOTLIB_ModelReachDeath(edict_t *self);
void BOTLIB_HUMAN_DropHighJumps(void);	// bot_nav_maxjump (botlib_human.c)
void BOTLIB_ModelReachRouted(const edict_t *self, int node, int why);	// bot_reach 2: how a trip's route request ended	// bot_reach 2: a bot on a forced-goal trip died (botlib_modeldir.c)
qboolean BOTLIB_ModelEnemyKnown(int team, vec3_t out, float* age_s);	// the team's newest live memory of an enemy
// bot_travel (botlib_travel.c, v5 piece 7): travel with no enemy around
#define TV_RUN		1
#define TV_PACE		2
#define TV_HOP		4
#define TV_BACK		8
#define TV_DEBUG	128
#define TW_HOLD		1
#define TW_NETWALK	2
#define TW_GAPWALK	4
#define TW_HUNTWALK	8
#define TW_PACEWALK	16
#define TW_RUNPACE	32
qboolean BOTLIB_FightMoveNearLadder(edict_t* self);
// botlib_cover.c -- bot_cover (bits, default 0): fights without standing in the open (v5.1)
int BOTLIB_CoverBits(void);
void BOTLIB_CoverIntent(edict_t* self, struct bot_intent_s* i);	// after bot_fightmove's: holds and walks lifted in fights
qboolean BOTLIB_CoverExec(edict_t* self);						// a move to cover owns the move this frame
qboolean BOTLIB_CoverRetreating(edict_t* self);					// a cover move of any kind is under way (bot_press)
int BOTLIB_CoverModeNum(edict_t* self);							// the cover move under way: 0 none, 1 go, 2 dwell, 3 side step, 4 retreat
int BOTLIB_PressBits(void);									// bot_press (botlib_press.c): the player's press after a loss of sight
void BOTLIB_PressIntent(edict_t* self, struct bot_intent_s* i);
qboolean BOTLIB_PressExec(edict_t* self);
qboolean BOTLIB_PressSkipLeave(edict_t* self, int contact, int lines, float over);
qboolean BOTLIB_PressChasing(edict_t* self);
int BOTLIB_StillBits(void);									// bot_still (botlib_still.c): less standing in contact when not firing
void BOTLIB_StillRouteCost(edict_t* self, qboolean on);
qboolean BOTLIB_StillMove(edict_t* self);
int BOTLIB_PDropBits(void);									// bot_pdrop (botlib_pdrop.c): people's drops as nav links
int BOTLIB_PDropLink(int from, int to);
float BOTLIB_PDropBound(int from, int to);
qboolean BOTLIB_GapIs(int from, int to);	// bot_gapj: the link is a strafe jump over a gap
int BOTLIB_PDropTo(const vec3_t T, const vec3_t L);
qboolean BOTLIB_PDropAimAhead(const edict_t *self);
qboolean BOTLIB_PDropShut(const edict_t *ent, int from, int to);
float BOTLIB_PDropCost(const edict_t *ent, int from, int to);
float BOTLIB_PDropLadderExtra(const edict_t *ent, int from, int to);
void BOTLIB_PDropLinks(void);
void BOTLIB_PDropCmd(edict_t *self, usercmd_t *ucmd);
qboolean BOTLIB_PDropGuardOk(edict_t *self, const vec3_t land, qboolean ground);
qboolean BOTLIB_PDropLanded(edict_t *self, int damage);
void BOTLIB_PDropFrame(edict_t *self);
void BOTLIB_PDropFire(edict_t *self, usercmd_t *ucmd);
void BOTLIB_WallCmd(edict_t *self, usercmd_t *ucmd);							// bot_wall (botlib_wall.c)
void BOTLIB_GapLinks(void);									// bot_gapj (botlib_gapj.c): people's jumps over wide gaps
float BOTLIB_GapCost(const edict_t *ent, int from, int to, float at_s);
qboolean BOTLIB_GapSill(int from, int to);
qboolean BOTLIB_GapRoll(const edict_t *ent, int group);		// a "roll" group of the .gapj: may this bot, now?
qboolean BOTLIB_GapThink(edict_t *self);
qboolean BOTLIB_GapRungs(void);								// the word "rungs" of the .gapj
void BOTLIB_GapGuard(edict_t *self, usercmd_t *ucmd);
#define GAP_VIEW_OWN	(1ull << 63)						// a "view" file's lines are for this bot (which ones: the other bits)
void BOTLIB_GapViewFor(edict_t *self);						// the graph as this bot has it, until BOTLIB_GapViewSet(0)
unsigned long long BOTLIB_GapViewSet(unsigned long long v);	// 0 = the map's graph without any line; returns the view before
unsigned long long BOTLIB_GapViewId(void);
unsigned long long BOTLIB_GapViewAll(void);					// every line open
void BOTLIB_GapWay(const edict_t *self, qboolean found);		// counts route requests by team, for the log
void BOTLIB_HUMAN_RemoveLink(int a, int l);
int BOTLIB_LadBits(void);										// bot_lad (botlib_ladder.c): ladder use at people's level
void BOTLIB_LadderRouteBegin(edict_t* ent);
float BOTLIB_LadderLinkExtra(int n, int t, int lt);
void BOTLIB_LadderRouteDone(edict_t* ent, int from, int to);
void BOTLIB_LadderCmd(edict_t* self, usercmd_t* ucmd);
void BOTLIB_LadderPost(edict_t* self);
qboolean BOTLIB_LadderThink(edict_t* self, usercmd_t* ucmd);
void BOTLIB_NAV_SetLadderCost(float cost);					// Dijkstra adds this to every ladder link until set back to 0
void BOTLIB_FstopIntent(edict_t* self, struct bot_intent_s* i);
qboolean BOTLIB_FstopOwes(edict_t* self);					// bot_fstop 2: a stand in contact without firing is strafed out of
void BOTLIB_FstopPaid(edict_t* self, int frames);
int BOTLIB_PlantBits(void);									// bot_plant (botlib_plant.c): the player's still burst at a visible enemy
void BOTLIB_PlantIntent(edict_t* self, struct bot_intent_s* i);
qboolean BOTLIB_Planting(edict_t* self);
float BOTLIB_PlantSpreadSpeed(edict_t* self);					// bot_plant_spread: a planted bot's pre-plant speed for the stance spread, else -1
void BOTLIB_CoverPost(edict_t* self);							// after the arbiter: the dwell out of the line stays out of it
qboolean BOTLIB_CoverExposed(edict_t* self);					// an enemy has a line to the bot (in a fight)
qboolean BOTLIB_CoverReloadHold(edict_t* self, int rounds);		// a reload in an enemy's line waits while the bot gets out
qboolean BOTLIB_CoverBandageHold(edict_t* self);				// a bandage in an enemy's line waits while the bot gets out				// on or within 128 u of a ladder (bot_fightmove's rule)
int BOTLIB_FallSpeedBits(void);									// bot_fallspeed (botlib_stuck.c)
int BOTLIB_WaterBits(void);										// bot_water (botlib_stuck.c)
qboolean BOTLIB_WaterUnpinOn(const edict_t *self);				// bot_water 1: a pinned swimmer is being moved out from under an overhang
int BOTLIB_TravelBits(void);
// bot_clone (botlib_clone.c, v5 clone track): the persona's own view habits from bot_clone_file; 0 = off
int BOTLIB_CloneBits(void);
float BOTLIB_CloneMap(edict_t* self, int axis, float step);	// bit 1: a sample's step under 5 deg mapped onto the player's sizes
float BOTLIB_ClonePitch(edict_t* self, float pitch);	// bit 2: the resting pitch outside fights
float BOTLIB_ClonePull(edict_t* self, float d);	// bit 2: a pitch drift toward the rest while not turning
float BOTLIB_CloneTurn(edict_t* self);	// bit 4: the multiplier on a turn's peak rate, 1 when off
float BOTLIB_CloneDwell(edict_t* self);	// bit 16: the factor on a look decision's dwell, 1 when off
qboolean BOTLIB_CloneSnap(edict_t* self, float d, float* step);	// bit 32: a yaw turn of d deg taken as one sample's snap
float BOTLIB_CloneReturn(edict_t* self);	// bit 32: the way back from a snap's overshoot, this sample
qboolean BOTLIB_CloneRest(edict_t* self);	// bit 64: the hand rests on both axes this frame
float BOTLIB_CloneSign(edict_t* self, float step);	// bit 128: a yaw hand step's sign by the player's same-direction share
void BOTLIB_CloneSignNote(edict_t* self, float step);	// bit 65536: a turn sample's direction becomes bit 128's last sign
float BOTLIB_CloneHop(edict_t* self);	// bit 256: the factor on bot_travel 4's hop chain chance, 1 when off
float BOTLIB_CloneHold(const edict_t* self);	// bit 512: the hold-time multiplier, 0 when off
qboolean BOTLIB_CloneFightRest(edict_t* self, float dy, float dp);	// bit 1024: the view holds this sample with an enemy in sight
int BOTLIB_CloneJump(edict_t* self, float dy, float dp, float* k, float* scat);	// bit 2048: in sight, 0 = the aim's step, 1 = rest (step x k), 2 = jump (way x k, yaw + scat)
float BOTLIB_CloneJumpErr(edict_t* self);	// bit 2048: the factor on the aim's spread, 1 when off
int BOTLIB_CloneJumpReact(edict_t* self);	// bit 2048: samples earlier the reaction gate opens, 0 when off
int BOTLIB_CloneXBits(void);				// bot_clone_x (round 6 of the clone track), default 0
// bot_mover (botlib_mover.c, round 7 of the clone track): the learned mover over the intent's own choices; 0 = off
int BOTLIB_MoverBits(void);
struct bot_intent_input_s;
void BOTLIB_MoverIntent(edict_t* self, const struct bot_intent_input_s* in, struct bot_intent_s* out);	// after the directors, at 10 Hz
qboolean BOTLIB_MoverOwnsFight(edict_t* self);	// bot_mover 2: the legs in view are the mover's (bot_fightmove 1 yields)
float BOTLIB_LevelPitch(void);	// bot_level_pitch (botlib_mover.c): the share of the player's resting-pitch spread out of fights, 0.3 = before
float BOTLIB_LevelDwell(void);
float BOTLIB_PitchSlope(edict_t* self, float pitch);	// bot_pslope / bot_pslope_lvl (botlib_mover.c, round 10): out-of-view pitch on the route's slope, 0 = off
qboolean BOTLIB_ChainLook(edict_t* self, float* yaw);	// bot_chainlook (botlib_mover.c, round 10): a chain's air time looks along the velocity, 0 = off
float BOTLIB_LevelNovis(void);	// bot_level_novis: a factor on the corner burst's time after a loss (bot_view 8), 1 = before	// bot_level_dwell: one factor on every look decision's dwell out of fights (bot_clone 16), 1 = before
int BOTLIB_VHeadBits(void);	// bot_vhead (botlib_vhead.c): the learned view head out of view, default 0 = off
void BOTLIB_VHeadNote(edict_t* self);	// every frame before the view filter: the realized view change feeds the head's history
int BOTLIB_VHeadStep(edict_t* self, const float target[2], qboolean threat, int src, float step[2]);	// HL filter: axes the head owns (1 yaw, 2 pitch) and their steps
qboolean BOTLIB_VHeadCornerNear(edict_t* self);
int BOTLIB_VHeadFs(void);	// bot_vhead_fs: a VHFS line at each first sight (telemetry)
int BOTLIB_VHeadFsVis(edict_t* self, int* vis_frame);	// bot_vhead_fs's line of sight this sample (-1 = not computed) and its last frame
// bot_look (botlib_look.c, v5 look track): the look policy per player; all off by default
int BOTLIB_LookTel(void);	// bot_look_tel: LOOKT telemetry lines
void BOTLIB_LookNote(edict_t* self);	// every frame after BOTLIB_VHeadNote
void BOTLIB_LookMark(edict_t* self, int writer);	// the writer of this frame's view command
void BOTLIB_LookTarget(edict_t* self, float tyaw, int src);	// the HL filter's look target and source
enum { LKW_NONE, LKW_AIM, LKW_FORCED, LKW_HEAD, LKW_SNAP, LKW_TURN, LKW_IDLE, LKW_NAV };
int BOTLIB_LookBits(void);	// bot_look: 1 ping-pong hold, 4 glance and return
float BOTLIB_LookHold(edict_t* self, float tyaw, int src);	// bit 1: the HL filter's yaw target after the hold
void BOTLIB_LookDecided(edict_t* self, qboolean eligible, qboolean calm);	// bit 4: at a look decision
qboolean BOTLIB_LookPathNow(edict_t* self, qboolean eligible, qboolean calm, float* off, float* dwell);	// bit 4: back to the path now
float BOTLIB_LookSettle(edict_t* self, float step);	// bit 8: the out-of-view yaw step after the settle (0 = held)
float BOTLIB_FStep(void);	// bot_fstep (botlib_look.c, v58int's screen): rests and one-sample landings in a fight's trigger-up second, 0 = off
float BOTLIB_FStepYaw(edict_t* self, float step, float cur, qboolean* reset);
int BOTLIB_AimHBits(void);	// bot_aimh (botlib_aimh.c, v75aim): the player's own hand in the aim spring while an enemy is in sight, 0 = off
void BOTLIB_AimHOnset(edict_t* self);
float BOTLIB_AimHStep(edict_t* self, int axis, float step, float d);
void BOTLIB_AimHReport(void);
float BOTLIB_LookDwell(edict_t* self);	// bit 2: the factor on a look decision's dwell after a sight
int BOTLIB_VHeadOwnTag(edict_t* self, int* rsn);	// bot_tele_own
void BOTLIB_MoverLegOutcome(edict_t* self, int out, int dodge);	// bot_mover 128: where its fight legs go
const char* BOTLIB_MoverOwnTag(edict_t* self);	// bot_tele_own
qboolean BOTLIB_MoverRifleWalk(edict_t* self);		// bot_fdodge 4: the rifle is about to fire in a sideways leg, at a walk
qboolean BOTLIB_MoverLegRunning(edict_t* self);		// bot_fdodge: a sideways leg is under way
float BOTLIB_MoverLegWall(edict_t* self);			// how much room a fight leg needs ahead (u): 40, less for a running leg of bot_fdodge
void BOTLIB_VHeadFsMark(edict_t* self, int src, const float target[2], qboolean threat, int own);	// the path turns within bot_vhead_corner u: the path look counts as a threat bearing
qboolean BOTLIB_CloneXCornerNear(edict_t* self, float within);
void BOTLIB_CloneXFireNote(edict_t* self, qboolean ok);
float BOTLIB_CloneXGlanceFight(edict_t* self);	// bit 1: a glance's yaw offset from the aim's point, 0 = none
float BOTLIB_CloneXGlance(edict_t* self, float target_yaw);	// bit 2: out of view, a glance's yaw offset, 0 = none
float BOTLIB_CloneXTrail(edict_t* self, qboolean fired_before);	// bit 4: the corner burst's time factor, 0 = none
int BOTLIB_CloneXReload(edict_t* self, int rounds, int max);	// bit 8: -1 no opinion, 0 no, 1 reload now
qboolean BOTLIB_CloneXAhead(edict_t* self, float* dwell);	// bit 16: this travel look decision looks ahead
qboolean BOTLIB_CloneXAheadCut(edict_t* self);
qboolean BOTLIB_CloneXAheadOn(edict_t* self);	// bit 16: an ahead look runs	// bit 16: a corner within 400 u ends the ahead look
float BOTLIB_CloneXFast(edict_t* self);
void BOTLIB_CloneXFrame(edict_t* self);		// bit 128: counters only		// bit 32: the hop chain's planning waits are divided by this
qboolean BOTLIB_CloneCommitOn(edict_t* self);	// bit 131072: the fire decision reads the aim's point this frame
void BOTLIB_CloneCommitFire(edict_t* self);
float BOTLIB_CloneCueLeanW(edict_t* self, float side);	// bit 262144: the share of its angle off the heading the call look keeps	// bit 131072: a shot went from a rest: the view lands this sample
float BOTLIB_CloneLean(edict_t* self);	// bit 4096: the heading lean's width from the player's off-heading, 0 when off
float BOTLIB_CloneHopExcess(edict_t* self, float c);	// bit 8192: the player's chain chance past the 0.95 cap, 1 = none
qboolean BOTLIB_ClonePause(edict_t* self);	// bit 16384: a short pause at a path corner this frame
void BOTLIB_PERSONA_ClonePause(edict_t* self);	// bit 16384's hook (botlib_movement.c): out of contact on a plain link
qboolean BOTLIB_TravelLift(edict_t* self);
float BOTLIB_TravelHopBase(edict_t* self);					// bot_travel 4's chance before persona factors
float BOTLIB_TravelHopChance(edict_t* self);					// bot_travel 4: the chance a travel hop chain the director asks for starts; -1 = off
#define TV_HOP_RETRY 1.0f					// bot_travel 1/2 may lift the speed here: no ladder near, no drop 0.5 s ahead
qboolean BOTLIB_TravelReverse(edict_t* self, float heading, float head);	// bot_travel 8: a reversal out of contact
qboolean BOTLIB_TravelLetGo(edict_t* self, float since, const vec3_t spot);	// bot_travel 8: stop looking back at the last-seen spot
void BOTLIB_TravelNote(edict_t* self, int why, qboolean director_pass);						// TRAVELDBG: what lowered the speed this frame
void BOTLIB_TravelStat(edict_t* self, const usercmd_t* ucmd);			// TRAVELDBG: after ClientThink
// bot_route (botlib_route.c): where bots go and how they travel there, apart from each other (v5.1); 0 = off
#define RT_LANES	1
#define RT_OPEN		2
#define RT_LETGO	4
#define RT_CRAB		8
#define RT_PERSONA	16
#define RT_DROP		32
#define RT_DEBUG	128
#define RT_LANEID	256
#define RT_LANEOK	512	// lanes cut where a bot cannot run them (liquid at the waist, hurt triggers)
int BOTLIB_RouteBits(void);
// bot_pers (botlib_pers.c): the v5.1 layers draw from the persona's own player (v5.2); 0 = off
int BOTLIB_PersBits(void);
float BOTLIB_PersLaneU(void);											// bot_pers_laneu: the lane habit's weight in the matching, u
float BOTLIB_PersLaneK(void);											// bot_pers_lanek: bot_route 1's lane-rate shrink, rounds
qboolean BOTLIB_PersTrigger(edict_t* self, qboolean r, const char** why, float off, float half_width);	// 1: burst length and gap
void BOTLIB_PersKillNote(edict_t* victim, edict_t* attacker);	// bot_ktail (v75aim): the spray past a kill, 0 = off
qboolean BOTLIB_PersKillTail(edict_t* self);
void BOTLIB_PersKillTailMask(edict_t *self, qboolean on);	// bot_ktail 2: hide a kill tail's trigger from the bot's own think
void BOTLIB_PersLossTail(edict_t *self, usercmd_t *ucmd);	// bot_ktail 4: the run past a loss of sight
void BOTLIB_TelePairOpen(edict_t *self, int kind, int grp, edict_t *ce);	// bot_tele_pair (v84pair): event counters, no behaviour
void BOTLIB_TelePairDeath(edict_t *victim, edict_t *attacker);
int BOTLIB_TelePairOn(void);
int BOTLIB_PersFirstShift(edict_t* self);								// 2: the reaction gate's shift, frames
float BOTLIB_PersTrailTime(edict_t* self, float t);						// 4: the corner burst's time past the loss
qboolean BOTLIB_PersOwnTrail(edict_t* self, float* t);
qboolean BOTLIB_PersPausing(edict_t* self);								// 512+2048: in the player's pause between bursts					// 512+1024: the drawn burst's rest runs on past the loss
float BOTLIB_PersBlindRate(edict_t* self);								// 4: belief burst rate multiplier
float BOTLIB_PersBlindBurst(edict_t* self, float t);					// 4: belief burst length
float BOTLIB_PersLeave(edict_t* self, qboolean late);					// 8: contact time before the leave, -1 not this bit's
float BOTLIB_PersDwell(edict_t* self);									// 8: time out of the line
float BOTLIB_PersSameEdge(edict_t* self);								// 8: same-edge share of re-peeks
float BOTLIB_PersSideStep(edict_t* self);								// 8: the wide re-peek's side step, u
float BOTLIB_PersTopUpShare(edict_t* self, int gun, float share);		// 16: the quiet top-up's magazine share, -1 not this bit's
qboolean BOTLIB_PersLetInLine(edict_t* self, int kind);					// 16/32: let a held reload (0) / bandage (1) start in the line
float BOTLIB_PersHoldScale(edict_t* self, int kind);					// 16/32: the hold's time limit multiplier
int BOTLIB_PersBandageAt(edict_t* self, int cur);						// 32: the frame a bandage may start, 0 not this bit's
qboolean BOTLIB_PersBandageClear(edict_t* self);						// 32: no enemy seen for 1.5 s
float BOTLIB_PersPush(edict_t* self, int dg, qboolean mate_died);		// 64: push rate multiplier, -1 not this bit's
float BOTLIB_RoutePaceCap(edict_t* self);					// bot_route 16: the out-of-contact run cap, -1 = not this bit's
float BOTLIB_RouteHopChance(edict_t* self, float c);		// bot_route 16: bot_travel 4's hop chance by the player's speed
float BOTLIB_RoutePersonaSide(const edict_t* self);		// bot_route 16: the player's sideways share alone, -1 none
float BOTLIB_RouteHurtCost(float fall);					// bot_route 32: extra cost of a damaging drop on a hard-priced route
const char* BOTLIB_ReactWay(const edict_t* self);			// bot_route 128: the react way the bot is on (BOTFALL tag)
float BOTLIB_PERSONA_ZoneLift(const edict_t* self, int zone);	// bot_persona_zones (#371)
qboolean BOTLIB_PERSONA_HasZones(const edict_t* self);	// bot_persona_pace: run speed by the movement draw (#333)
// bot_place (botlib_place.c): the player's places, as a log share ratio per cell over people's pooled share
typedef struct
{
	unsigned long decisions, weighted, disp_changed, next_changed, goal_changed, goal_routes, hold_added, hold_dropped, samples;
	double lr_end_w, lr_end_u, lr_here;
	unsigned long post_draws;		// bit 32: sniper post draws weighted by the player's places
	double post_lr_w, post_lr_u;	// ... the log ratio at the drawn post, and the unweighted draw's expected one
} botlib_place_stats_t;
int BOTLIB_PlaceBits(void);
void BOTLIB_PlacePreload(void);
float BOTLIB_PlaceK(void);
float BOTLIB_PlaceHK(void);
float BOTLIB_PlaceSK(void);
qboolean BOTLIB_PlaceHas(const edict_t* self);
float BOTLIB_PlaceLR(const edict_t* self, float x, float y, float z);
float BOTLIB_PlaceLogW(const edict_t* self, float x, float y, float z, float k);
// botlib_topgoal.c: bot_topgoal, no goal straight back down the ladder just climbed
int BOTLIB_TopGoalBits(void);
void BOTLIB_TopGoalFrame(edict_t *self);
qboolean BOTLIB_TopGoalOn(const edict_t *self);
qboolean BOTLIB_TopGoalBack(const edict_t *self, const vec3_t pos);
qboolean BOTLIB_TopGoalNodeBack(const edict_t *self, int node);
void BOTLIB_TopGoalFree(edict_t *self);
qboolean BOTLIB_TopGoalAsked(const edict_t *self, int frames);
qboolean BOTLIB_TopGoalActs(const edict_t *self);
qboolean BOTLIB_TopGoalAsk(edict_t *self, int node, const char *what);
void BOTLIB_TopGoalLog(edict_t *self, const char *what, qboolean would, qboolean got);
void BOTLIB_ModelRedraw(edict_t *self);
qboolean BOTLIB_ModelAtPost(const edict_t *self);
qboolean BOTLIB_ModelRouteFree(const edict_t *self);
qboolean BOTLIB_PlaceActs(const edict_t* self);
botlib_place_stats_t* BOTLIB_PlaceStats(void);
void BOTLIB_PlacePrint(void);
// bot_persona_traits (#354): bits for the style axes the gamelib acts on
#define PERSONA_TRAIT_DUCK		1	// f5 duck_still/duck_frac: crouch per burst and per hold; duck and hold do nothing within 128u of a ladder
#define PERSONA_TRAIT_HOLD		2	// f1 still_frac/stop_dur: hold-time multiplier on the holds' own timers (BOTLIB_PERSONA_HoldScale)
// 4 (range: approach distance) and 8 (pace) are reserved no-ops: #354 M1 found no persona separation from either
#define PERSONA_TRAIT_SNIPER	16	// an MP5 camper (MP5 over sniper share) has its sniper share cut by the rifle part of the two
float BOTLIB_PERSONA_Style(const edict_t* self, int axis, int trait);	// the style score, clamped, 0 without the trait
float BOTLIB_PERSONA_SniperShare(const bot_persona_t* p);
float BOTLIB_PERSONA_HoldScale(const edict_t* self);	// hold-time multiplier, 1 without the trait
void BOTLIB_PERSONA_Traits(edict_t* self);	// after RunPace, before the stuck watchdog: duck and hold traits
extern int bot_persona_joining;	// sv addbot's persona for the next BOTLIB_SpawnBot
extern float bot_persona_joining_jitter[3];	// with bot_persona_joining_keep: the draw a bot from the previous map had (#325)
extern qboolean bot_persona_joining_keep;
qboolean BOTLIB_SkillChance(float skilltype);
float BOTLIB_SkillMultiplier(float skill_level, bool increase_with_skill);
float BOTLIB_SKILL_Reaction(float reaction_skill);
void BOTLIB_SKILL_DifficultyScales(float difficulty, qboolean hard, float* react_scale, float* err_close, float* err_far, float* crouch, float* recoil);
extern int bot_skill_joining_team;	// the team BOTLIB_SpawnBot is adding the bot to, for BOTLIB_SKILL_Init (bot_difficulty_b)
void BOTLIB_Debug(const char *debugmsg, ...);
edict_t* BOTLIB_GetRandomBot(int team, qboolean filtered);

// ===========================================================================
// botlib_personality.c
// ===========================================================================
// Copy of bot_personality_t struct
// Most float values here are between -1 and 1
typedef struct temp_bot_personality_s
{
	float weapon_prefs[10];   				//-1 = Will never choose, 1 = Will always choose
	float item_prefs[6];       				//-1 = Will never choose, 1 = Will always choose
	float map_prefs;                        //-1 = Hate, 0 = Neutral, 1 = Love
	float combat_demeanor;                  //-1 = Timid | 1 = Aggressive
	float chat_demeanor;                    //-1 = Quiet | 1 = Chatty
	int leave_percent;                      // Percentage calculated that the bot will leave the map.  Recalculated/increases every time the bot dies.
	char* skin_pref;                        // Skin preference, if DM mode
	int pId;                                // Personality id (used as an index)
	qboolean isActive;                      // Determines if bot is active in game or not (avoid dupes)
} temp_bot_personality_t;

typedef struct {
    char* name;
    temp_bot_personality_t personality;
} temp_bot_mapping_t;
extern temp_bot_mapping_t bot_mappings[100];

void BOTLIB_PersonalityFile(void);
temp_bot_mapping_t* BOTLIB_LoadPersonalities(const char* filename);
void DeactivateBotPersonality(void);
qboolean BOTLIB_SetPersonality(edict_t* bot, int team, int force_gender);
void BOTLIB_LoadBotPersonality(edict_t* self);
void BOTLIB_FreeBotPersonality(edict_t* bot);
qboolean BotRageQuit(edict_t* self, qboolean frag_or_death);
qboolean BOTLIB_DoIChat(edict_t* bot);
void BOTLIB_BotPersonalityChooseWeapon(edict_t* bot);
void BOTLIB_BotPersonalityChooseItem(edict_t* bot);
void BOTLIB_BotPersonalityChooseItemKit(edict_t* bot);
qboolean BOTLIB_SpawnRush(edict_t* bot);

// bot_pace (botlib_pace.c, bits, default 0): kill pace and fights in v5.1
enum { PCS_TRAIL_DRAW, PCS_TRAIL_FIRED, PCS_TRAIL_RDS, PCS_TRAIL_STATE, PCS_TRAIL_CONE, PCS_TRAIL_NEAR, PCS_TRAIL_WALL, PCS_TRAIL_MATE,
	PCS_TRAIL_FLICKER, PCS_TRAIL_WIDE, PCS_STAND_NOW, PCS_STAND_LIP, PCS_STAND_PROBE, PCS_NUM };
extern int pc_stat[PCS_NUM];
int BOTLIB_PaceBits(void);
void BOTLIB_PaceStats(void);
float BOTLIB_PaceTrailTime(edict_t* self, float t);			// bit 2: a trail burst holds through flicker under 0.2 s
float BOTLIB_PaceTrailCone(edict_t* self, float dist);		// bit 2: how near the last perceived point the trail fires
float BOTLIB_PaceTrailWall(edict_t* self);					// bit 2: the nearest wall along the view the trail fires into
qboolean BOTLIB_PaceTrailFlicker(edict_t* self);			// bit 2: sight regained in a flicker keeps the trigger down
qboolean BOTLIB_PaceStandNow(edict_t* self);				// bit 4: the burst crouch ends on the trigger frame, no drop near
qboolean BOTLIB_PaceKeepCrouch(edict_t* self);				// bit 4: no crouch release next to a damaging drop

extern int loaded_bot_personalities;
extern int bot_personality_index;
typedef struct { const char* path; float step, target, cur, cap, vel, fast; int age, turning; } bot_hl_snap_t;
extern bot_hl_snap_t hl_snap;

// bot_tele_why (botlib_dlog.c): the decision log. Codes and words are static strings
#define DLOG(...) do { if (bot_tele_why->value) { __VA_ARGS__; } } while (0)
enum { WAY_LEN, WAY_LINK, WAY_FALL, WAY_HARD, WAY_LADDER, WAY_MATE, WAY_BUSY, WAY_AVOID, WAY_OTHER, WAY_PARTS };
typedef struct
{
	int to, n, meet[3], mid[3];			// 0 = the way taken, 1 and 2 = side ways it beat
	float cost[3], part[3][WAY_PARTS];
	int n_no, no_from[3], no_to[3];		// links off the way the search refused or priced out
	const char* no_why[3];
} bot_way_t;
void BOTLIB_DLogReset(void);
void BOTLIB_DLogWay(edict_t* self, const bot_way_t* w);
void BOTLIB_DLogRule(edict_t* self, const char* rule, const char* name, float v);
void BOTLIB_DLogRuleWord(edict_t* self, const char* rule, const char* name, const char* word);
void BOTLIB_DLogCond(edict_t* self, const char* name, qboolean ok, qboolean num, float v, float lim);
void BOTLIB_DLogPick(edict_t* self, const char* by);
void BOTLIB_DLogRay(edict_t* self, const edict_t* enemy, const char* ray, const vec3_t from, const trace_t* tr);
void BOTLIB_DLogBlocked(edict_t* self, const char* why, int secs);
void BOTLIB_DLogGapEnd(edict_t* self, const char* what, int from, int to, const vec3_t take, const vec3_t land, float v, float want, int tries, int secs10, int hp, qboolean shot);
void BOTLIB_DLogSkip(edict_t* self, const char* by, int from, int to, float secs);
void BOTLIB_DLogFell(edict_t* self, const char* src, const vec3_t from, int hp);
void BOTLIB_DLogStuck(edict_t* self, const char* by, const char* did, float secs);
qboolean BOTLIB_DLogHealOk(edict_t* self, const char* by, qboolean ok);	// passes ok through
const char* BOTLIB_LinkName(int type);
extern const char* bot_rule_stop;
extern float bot_rule_owed[2];
const char* BOTLIB_GapNo(void);
const char* BOTLIB_PDropNo(void);
void BOTLIB_DLogPlan(edict_t* self, const char* src);
void BOTLIB_DLogGoal(edict_t* self, const char* src);
void BOTLIB_DLogGoalEnd(edict_t* self, const char* why);
void BOTLIB_DLogGoalNum(edict_t* self, qboolean plan, const char* name, float v);
void BOTLIB_DLogDrawn(const edict_t* self, int which, int num, float w, const float* at, qboolean pick, const char* parts);
void BOTLIB_DLogDrawnRoll(const edict_t* self, int which, float u);
#define BOTLIB_DLOG_PARTS 96	// every factor and fact of an option at its longest is about 81
void BOTLIB_DLogPart(char* parts, size_t size, const char* name, float v);
void BOTLIB_DLogUseDrawn(edict_t* self, int which);
void BOTLIB_DLogHunt(const edict_t* self, int slot, float age, const vec3_t at, float mates, float enemies);
void BOTLIB_DLogLayer(edict_t* self, const char* layer);
void BOTLIB_DLogStage(edict_t* self, const char* stage);
void BOTLIB_DLogCmd(edict_t* self, const usercmd_t* c, const char* layer);
void BOTLIB_DLogHear(edict_t* self, edict_t* who, const char* what, const vec3_t at);
void BOTLIB_DLogShot(edict_t* self);
void BOTLIB_DLogSettle(edict_t* self, float yaw, float pitch, float tol);
void BOTLIB_DLogJump(edict_t* self, const char* code, const char* by, const char* name, float v, const float* to);
void BOTLIB_DLogHop(edict_t* self);
void BOTLIB_DLogNoChain(edict_t* self, const char* why);
qboolean BOTLIB_DLogReloadNo(edict_t* self, const char* why);	// always false
void BOTLIB_DLogLoot(edict_t* self, const char* code, const char* why, float chance, float way, const float* at);
void BOTLIB_DLogHeal(edict_t* self, float near);
qboolean BOTLIB_DLogHealCover(edict_t* self, qboolean held);
void BOTLIB_DLogFrame(edict_t* self, const usercmd_t* c, const char* fire_why);
int BOTLIB_GapState(const edict_t* self, vec3_t to, int* phase);	// the gap jump a bot is at, or -1; phase 1 = looking for a run-up
int BOTLIB_PDropState(const edict_t* self, vec3_t to, float* bound, qboolean* air);	// the planned drop a bot is on, or -1
float BOTLIB_FirstLeft(const edict_t* self);	// bot_snfirst: seconds the rifle's first shot still waits
const char* BOTLIB_DryName(const edict_t* self);	// what an empty gun led to
#endif // _BOTLIB_H
