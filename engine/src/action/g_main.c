//-----------------------------------------------------------------------------
//
//
// $Id: g_main.c,v 1.73 2004/04/08 23:19:51 slicerdw Exp $
//
//-----------------------------------------------------------------------------
// $Log: g_main.c,v $
// Revision 1.73  2004/04/08 23:19:51  slicerdw
// Optimized some code, added a couple of features and fixed minor bugs
//
// Revision 1.72  2004/01/18 11:25:31  igor_rock
// added flashgrenades
//
// Revision 1.71  2003/06/16 18:16:06  igor
// added IRC_poll to enable IRC mode (i had overseen it the first time)
//
// Revision 1.70  2003/06/15 21:43:53  igor
// added IRC client
//
// Revision 1.69  2003/06/15 15:34:32  igor
// - removed the zcam code from this branch (see other branch)
// - added fixes from 2.72 (source only) version
// - resetted version number to 2.72
// - This version should be exactly like the release 2.72 - just with a few
//   more fixes (which whoever did the source only variant didn't get because
//   he didn't use the CVS as he should. Shame on him.
//
// Revision 1.68  2002/09/04 11:23:10  ra
// Added zcam to TNG and bumped version to 3.0
//
// Revision 1.67  2002/08/12 09:36:34  freud
// Fixed the maxclients = 20 bug. G_RunEntity was not run if maxclients
// 20, very weird code.. :)
//
// Revision 1.66  2002/03/30 17:20:59  ra
// New cvar use_buggy_bandolier to control behavior of dropping bando and grenades
//
// Revision 1.65  2002/03/28 12:10:11  freud
// Removed unused variables (compiler warnings).
// Added cvar mm_allowlock.
//
// Revision 1.64  2002/03/28 11:46:03  freud
// stat_mode 2 and timelimit 0 did not show stats at end of round.
// Added lock/unlock.
// A fix for use_oldspawns 1, crash bug.
//
// Revision 1.63  2002/03/27 15:16:56  freud
// Original 1.52 spawn code implemented for use_newspawns 0.
// Teamplay, when dropping bandolier, your drop the grenades.
// Teamplay, cannot pick up grenades unless wearing bandolier.
//
// Revision 1.62  2002/03/25 23:35:19  freud
// Ghost code, use_ghosts and more stuff..
//
// Revision 1.61  2002/03/25 18:32:11  freud
// I'm being too productive.. New ghost command needs testing.
//
// Revision 1.60  2002/03/25 15:16:24  freud
// use_newspawns had a typo in g_main.c fixed.
//
// Revision 1.58  2002/02/19 09:32:47  freud
// Removed PING PONGs from CVS, not fit for release.
//
// Revision 1.57  2002/02/18 23:17:55  freud
// Polling tweaks for PINGs
//
// Revision 1.56  2002/02/18 20:33:48  freud
// PING PONG Change polling times
//
// Revision 1.55  2002/02/18 20:21:36  freud
// Added PING PONG mechanism for timely disconnection of clients. This is
// based on a similar scheme as the scheme used by IRC. The client has
// cvar ping_timeout seconds to reply or will be disconnected.
//
// Revision 1.54  2002/02/18 19:44:45  freud
// Fixed the teamskin/teamname bug after softmap/map_restart
//
// Revision 1.53  2002/02/17 20:10:09  freud
// Better naming of auto_items is auto_equip, requested by Deathwatch.
//
// Revision 1.52  2002/02/17 20:01:32  freud
// Fixed stat_mode overflows, finally.
// Added 2 new cvars:
// 	auto_join (0|1), enables auto joining teams from previous map.
// 	auto_items (0|1), enables weapon and items caching between maps.
//
// Revision 1.51  2002/02/17 19:04:14  freud
// Possible bugfix for overflowing clients with stat_mode set.
//
// Revision 1.50  2002/02/03 01:07:28  freud
// more fixes with stats
//
// Revision 1.49  2002/02/01 15:02:43  freud
// More stat_mode fixes, stat_mode 1 would overflow clients at EndDMLevel.
//
// Revision 1.48  2002/02/01 12:54:08  ra
// messin with stat_mode
//
// Revision 1.47  2002/01/24 11:29:34  ra
// Cleanup's in stats code
//
// Revision 1.46  2002/01/24 02:24:56  deathwatch
// Major update to Stats code (thanks to Freud)
// new cvars:
// stats_afterround - will display the stats after a round ends or map ends
// stats_endmap - if on (1) will display the stats scoreboard when the map ends
//
// Revision 1.45  2002/01/23 01:29:07  deathwatch
// rrot should be a lot more random now (hope it works under linux as well)
//
// Revision 1.44  2002/01/22 16:55:49  deathwatch
// fixed a bug with rrot which would make it override sv softmap (moved the dosoft check up in g_main.c
// fixed a bug with rrot which would let it go to the same map (added an if near the end of the rrot statement in the EndDMLevel function)
//
// Revision 1.43  2001/12/24 18:06:05  slicerdw
// changed dynamic check for darkmatch only
//
// Revision 1.41  2001/12/09 14:02:11  slicerdw
// Added gl_clear check -> video_check_glclear cvar
//
// Revision 1.40  2001/11/29 17:58:31  igor_rock
// TNG IRC Bot - First Version
//
// Revision 1.39  2001/11/25 19:09:25  slicerdw
// Fixed Matchtime
//
// Revision 1.38  2001/11/10 14:00:14  deathwatch
// Fixed resetting of teamXscores
//
// Revision 1.37  2001/11/09 23:58:12  deathwatch
// Fiixed the %me command to display '[DEAD]' properly
// Added the resetting of the teamXscore cvars at the exitlevel function where the team scores are reset as well. (not sure if that is correct)
//
// Revision 1.36  2001/11/08 10:05:09  igor_rock
// day/night changing smoothened
// changed default for day_cycle to 10 (because of more steps)
//
// Revision 1.35  2001/11/04 15:15:19  ra
// New server commands: "sv softmap" and "sv map_restart".  sv softmap
// takes one map as argument and starts is softly without restarting
// the server.   map_restart softly restarts the current map.
//
// Revision 1.34  2001/11/02 16:07:47  ra
// Changed teamplay spawn code so that teams dont spawn in the same place
// often in a row
//
// Revision 1.33  2001/09/30 03:09:34  ra
// Removed new stats at end of rounds and created a new command to
// do the same functionality.   Command is called "time"
//
// Revision 1.32  2001/09/29 19:54:04  ra
// Made a CVAR to turn off extratimingstats
//
// Revision 1.31  2001/09/28 13:48:34  ra
// I ran indent over the sources. All .c and .h files reindented.
//
// Revision 1.30  2001/09/28 13:44:23  slicerdw
// Several Changes / improvements
//
// Revision 1.29  2001/09/02 20:33:34  deathwatch
// Added use_classic and fixed an issue with ff_afterround, also updated version
// nr and cleaned up some commands.
//
// Updated the VC Project to output the release build correctly.
//
// Revision 1.28  2001/08/18 15:22:28  deathwatch
// fixed the if in CycleLights to prevent the lights from cycling in other modes
//
// Revision 1.27  2001/08/18 01:28:06  deathwatch
// Fixed some stats stuff, added darkmatch + day_cycle, cleaned up several files, restructured ClientCommand
//
// Revision 1.26  2001/08/15 14:50:48  slicerdw
// Added Flood protections to Radio & Voice, Fixed the sniper bug AGAIN
//
// Revision 1.25  2001/08/08 12:42:22  slicerdw
// Ctf Should finnaly be fixed now, lets hope so
//
// Revision 1.24  2001/08/06 14:38:45  ra
// Adding UVtime for ctf
//
// Revision 1.23  2001/08/06 03:00:49  ra
// Added FF after rounds. Please someone look at the EVIL if statments for me :)
//
// Revision 1.22  2001/07/25 23:02:02  slicerdw
// Fixed the source, added the weapons and items capping to choose command
//
// Revision 1.21  2001/07/20 11:56:04  slicerdw
// Added a check for the players spawning during countdown on ctf ( lets hope it works )
//
// Revision 1.19  2001/06/26 21:19:31  ra
// Adding timestamps to gameendings.
//
// Revision 1.18  2001/06/25 11:44:47  slicerdw
// New Video Check System - video_check and video_check_lockpvs no longer latched
//
// Revision 1.17  2001/06/23 14:09:17  slicerdw
// Small fix on the Time Reporting on matchmode
//
// Revision 1.16  2001/06/22 16:34:05  slicerdw
// Finished Matchmode Basics, now with admins, Say command tweaked...
//
// Revision 1.15  2001/06/21 00:05:30  slicerdw
// New Video Check System done -  might need some revision but works..
//
// Revision 1.12  2001/06/20 07:21:21  igor_rock
// added use_warnings to enable/disable time/frags left msgs
// added use_rewards to enable/disable eimpressive, excellent and accuracy msgs
// change the configfile prefix for modes to "mode_" instead "../mode-" because
// they don't have to be in the q2 dir for doewnload protection (action dir is sufficient)
// and the "-" is bad in filenames because of linux command line parameters start with "-"
//
// Revision 1.11  2001/06/18 12:36:40  igor_rock
// added new irvision mode (with reddish screen and alpha blend) and corresponding
// new cvar "new_irvision" to enable the new mode
//
// Revision 1.10  2001/06/13 08:39:13  igor_rock
// changed "cvote" to "use_cvote" (like the other votecvars)
//
// Revision 1.9  2001/06/01 19:18:42  slicerdw
// Added Matchmode Code
//
// Revision 1.8  2001/05/31 16:58:14  igor_rock
// conflicts resolved
//
// Revision 1.7.2.3  2001/05/25 18:59:52  igor_rock
// Added CTF Mode completly :)
// Support for .flg files is still missing, but with "real" CTF maps like
// tq2gtd1 the ctf works fine.
// (I hope that all other modes still work, just tested DM and teamplay)
//
// Revision 1.7.2.2  2001/05/20 18:54:19  igor_rock
// added original ctf code snippets from zoid. lib compilesand runs but
// doesn't function the right way.
// Jsut committing these to have a base to return to if something wents
// awfully wrong.
//
// Revision 1.7.2.1  2001/05/20 15:17:31  igor_rock
// removed the old ctf code completly
//
// Revision 1.7  2001/05/14 21:10:16  igor_rock
// added wp_flags support (and itm_flags skeleton - doesn't disturb in the moment)
//
// Revision 1.6  2001/05/13 01:23:01  deathwatch
// Added Single Barreled Handcannon mode, made the menus and scoreboards
// look nicer and made the voice command a bit less loud.
//
// Revision 1.5  2001/05/12 21:19:51  ra
//
//
// Added punishkills.
//
// Revision 1.4  2001/05/12 20:58:22  ra
//
//
// Adding public mapvoting and kickvoting. Its controlable via cvar's mv_public
// and vk_public (both default off)
//
// Revision 1.3  2001/05/07 21:18:35  slicerdw
// Added Video Checking System
//
// Revision 1.2  2001/05/07 08:32:17  mort
// Basic CTF code
// No spawns etc
// Just the cvars and flag entity
//
// Revision 1.1.1.1  2001/05/06 17:31:37  igor_rock
// This is the PG Bund Edition V1.25 with all stuff laying around here...
//
//-----------------------------------------------------------------------------

#include <time.h>
#include "g_local.h"
#include "a_game.h"

// Demo recording state
extern qboolean is_demo_recording;

game_locals_t game;
level_locals_t level;
game_import_t gi;
game_export_t globals;
const game_import_ex_t *gix;
spawn_temp_t st;

int sm_meat_index;
int meansOfDeath;
int locOfDeath;
int stopAP;

edict_t *g_edicts;

//FIREBLADE
/* LRCON cvars */
cvar_t *lrcon_config;
cvar_t *lrcon_claimer_name;
cvar_t *lrcon_claimer_ip;

cvar_t *hostname;
cvar_t *teamplay;
cvar_t *radiolog;
cvar_t *motd_time;
cvar_t *actionmaps;
cvar_t *roundtimelimit;
cvar_t *maxteamkills;
cvar_t *twbanrounds;
cvar_t *tkbanrounds;
cvar_t *limchasecam;
cvar_t *roundlimit;
cvar_t *skipmotd;
cvar_t *nohud;
cvar_t *hud_team_icon;
cvar_t *hud_items_cycle;
cvar_t *noscore;
cvar_t *hud_noscore;
cvar_t *use_newscore;
cvar_t *scoreboard;
cvar_t *actionversion;
cvar_t *net_port;
cvar_t *needpass;
cvar_t *use_voice;
cvar_t *ppl_idletime;
cvar_t *use_buggy_bandolier;
cvar_t *use_tourney;
cvar_t *use_3teams;
cvar_t *use_randoms; // Random weapons and items mode
cvar_t *use_kickvote;
cvar_t *mv_public;		// AQ:TNG - JBravo adding public voting
cvar_t *vk_public;		// AQ:TNG - JBravo adding public voting
cvar_t *punishkills;		// AQ:TNG - JBravo adding punishkills
cvar_t *mapvote_waittime;
cvar_t *ff_afterround;
cvar_t *uvtime;			// CTF Invunerability Time
cvar_t *sv_gib;
cvar_t *sv_crlf;		// Allow Control Char
cvar_t *vrot;			// Vote Rotation
cvar_t *rrot;			// Random Rotation
cvar_t *empty_rotate;   // Minutes of empty server to automatically rotate map.
cvar_t *sv_matchexit;	// N = quit with exit code 0 when the Nth map of this process ends (portal)
cvar_t *sv_portalstate;	// 1 = print PORTALSTATE when humans/bots per team change (portal)
cvar_t *sv_reporthint;	// N > 0 = tell players about !report when they join, then every N s, four times at most, never in a fight; 0 = off
cvar_t *sv_portalwait;	// N > 0 = a new server starts no round and no map clock until its first human joins a team or has been in for N s (portal)
cvar_t *empty_exec;     // Config to exec when empty rotation occurs.
cvar_t *strtwpn;		// Start DM Weapon
cvar_t *llsound;
cvar_t *loud_guns;
cvar_t *sync_guns;
cvar_t *silentwalk;
cvar_t *slopefix;
cvar_t *use_cvote;
cvar_t *new_irvision;
cvar_t *use_rewards;
cvar_t *use_warnings;
cvar_t *use_mapvote;
cvar_t *use_scramblevote;
cvar_t *deathmatch;
cvar_t *coop;
cvar_t *dmflags;
cvar_t *fraglimit;
cvar_t *timelimit;
cvar_t *maptime;
cvar_t *capturelimit;
cvar_t *password;
cvar_t *maxclients;
cvar_t *maxentities;
cvar_t *g_select_empty;
cvar_t *g_protocol_extensions;
cvar_t *dedicated;
cvar_t *steamid;
cvar_t *filterban;
cvar_t *silenceban; //rekkie -- silence ban
cvar_t *sv_maxvelocity;
cvar_t *sv_gravity;
cvar_t *sv_rollspeed;
cvar_t *sv_rollangle;
cvar_t *gun_x;
cvar_t *gun_y;
cvar_t *gun_z;
cvar_t *run_pitch;
cvar_t *run_roll;
cvar_t *bob_up;
cvar_t *bob_pitch;
cvar_t *bob_roll;
cvar_t *sv_cheats;
cvar_t *flood_threshold;
cvar_t *unique_weapons;
cvar_t *unique_items;
cvar_t *ir;
cvar_t *knifelimit;
cvar_t *tgren;
//SLIC2
/*cvar_t *flashgren;
cvar_t *flashradius;
cvar_t *flashtime;*/
//SLIC2
cvar_t *allweapon;
cvar_t *allitem;
cvar_t *allow_hoarding;
cvar_t *sv_shelloff;
cvar_t *shelllimit;
cvar_t *shelllife;
cvar_t *bholelimit;
cvar_t *splatlimit;
cvar_t *bholelife;
cvar_t *splatlife;
cvar_t *check_time;		// Time to wait before checks start ?
cvar_t *video_check;
cvar_t *video_checktime;
cvar_t *video_max_3dfx;
cvar_t *video_max_3dfxam;
cvar_t *video_max_opengl;
cvar_t *video_force_restart;
cvar_t *video_check_lockpvs;
cvar_t *video_check_glclear;
cvar_t *hc_single;
cvar_t *hc_boost; //rekkie -- allow HC to 'boost' the player
cvar_t *hc_boost_percent; //rekkie -- allow HC to 'boost' the player
cvar_t *hc_silencer;
cvar_t *wp_flags;		// Weapon Banning
cvar_t *itm_flags;		// Item Banning
cvar_t *matchmode;
cvar_t *darkmatch;		// Darkmatch
cvar_t *day_cycle;		// If darkmatch is on, this value is the nr of seconds between each interval (day, dusk, night, dawn)
cvar_t *use_flashlight;         // Allow flashlight when not darkmatch?
cvar_t *hearall;		// used for matchmode
cvar_t *deadtalk;
cvar_t *force_skin;

cvar_t *mm_forceteamtalk;
cvar_t *mm_adminpwd;
cvar_t *mm_allowlock;
cvar_t *mm_pausecount;
cvar_t *mm_pausetime;
cvar_t *mm_timeoutcount;
cvar_t *mm_timeouttime;
cvar_t *use_forfeit;
cvar_t *forfeit_abandon_time;

cvar_t *teamdm;
cvar_t *teamdm_respawn;
cvar_t *respawn_effect;

cvar_t *dm_shield;

cvar_t *tourney_lca;	// Enables lights camera action for tourney mode

cvar_t *item_respawnmode;

cvar_t *use_mvd2;	// JBravo: activate mvd2 recording on servers running q2pro

cvar_t *item_respawn;
cvar_t *weapon_respawn;
cvar_t *ammo_respawn;

cvar_t *wave_time;

/*cvar_t *team1score;
cvar_t *team2score;
cvar_t *team3score;*/
cvar_t *stats_endmap; // If on (1) show the fpm/etc stats when the map ends
cvar_t *stats_afterround;     // Collect TNG stats between rounds

cvar_t *auto_join;
cvar_t *auto_equip;
cvar_t *auto_menu;

cvar_t *dm_choose;

//TNG:Freud - new spawning system
cvar_t *use_oldspawns;
//TNG:Freud - ghosts
cvar_t *use_ghosts;

cvar_t *use_punch;

cvar_t *radio_max;		// max nr Radio and Voice requests
cvar_t *radio_time;		// max nr of time for the radio_max
cvar_t *radio_ban;		// silence for xx nr of secs
cvar_t *radio_repeat;		// same as radio_max, only for repeats
//SLIC2
cvar_t *radio_repeat_time;

cvar_t *use_classic;		// Used to reset spread/gren strength to 1.52
cvar_t *use_gren_bonk;

cvar_t *warmup;
cvar_t *warmup_bots;
cvar_t *round_begin;
cvar_t *spectator_hud;

cvar_t *medkit_drop;
cvar_t *medkit_time;
cvar_t *medkit_instant;
cvar_t *medkit_max;
cvar_t *medkit_value;

#ifndef NO_BOTS
cvar_t *ltk_jumpy;
cvar_t *ltk_skill;
cvar_t *ltk_showpath;
cvar_t *ltk_chat;
cvar_t *ltk_routing;
cvar_t *ltk_botfile;
cvar_t *ltk_loadbots;
//rekkie -- DEV_1 -- s
cvar_t* bot_enable;		// Enable/Disable bots
cvar_t* bot_showpath;
cvar_t* bot_skill;		// Skill setting for bots, range 0-10. 0 = easy, 10 = aimbot!
cvar_t* bot_skill_threshold; // Dynamic skill adjustment kicks in if a threshold has been hit
cvar_t* bot_remember;	// How long (in seconds) the bot remembers an enemy after visibility has been lost
cvar_t* bot_reaction;	// How long (in seconds) until the bot reacts to an enemy in sight
cvar_t* bot_cleannames;
cvar_t* bot_ledgeassist;
cvar_t* bot_loadouts;	// 1 = pickup-style team loadouts
cvar_t* bot_humangoals;	// 1 = human-weighted goals + camp POIs, 0 = nav repair only
cvar_t* bot_humandata;	// 1 = use mined human positioning data (bots/human/<map>.hum)
cvar_t* bot_preload;		// 1 = load .tac and .sight tables at map spawn instead of in the first bot frame (#397)
cvar_t* bot_roles;		// 1 = Phase D roles + sniper lifecycle (needs bot_aim, bot_humandata)
cvar_t* bot_strafejump;	// 1 = strafe-jump chains on long straight runs (before ACTION most often), double-jump links
cvar_t* bot_hopfree;	// 1 = strafe-jump chains in live play whenever no enemy is in sight (prediction vetoes stay); longer chains, short cooldown
cvar_t* bot_nocrouch;	// 1 = no forced crouch for spray weapons at range
cvar_t* bot_fastrecover;	// 1 = stall recovery before the 1 s stop threshold; no empty input frame when a goal runs out
cvar_t* bot_platescape;	// 1 = a grounded bot off the graph for 1 s crawls/walks a trace-checked line to a node it can reach on foot or by a safe drop (tokyo spawn box)
cvar_t* bot_stalllog;	// 1 = log a cause for each MOVE-state stall (telemetry kind stall, console with bot_debug)
cvar_t* bot_goalpick_bound;	// 1 = the goal picker's last-resort random route stops at the first route found and keeps it
cvar_t* bot_pick_stats;	// 1 = time every goal pick, by step, in the console
cvar_t* bot_intent;	// 1 = one intent struct and arbiter decide speed, hops, holds and crouch in team rounds, filled by the rule director
cvar_t* bot_model;	// 1 = with bot_intent, the learned director when bots/model/<map>.bm loads at map start
cvar_t* bot_model_stats;	// 1 = time the model per tick, BOTLIB_MODEL STATS in the console
cvar_t* bot_model_trace;	// a file: per bot per 0.1 s, what the model said, what the arbiter and the movement layer did (botlib_modeldir.c)
cvar_t* bot_model_dir;	// where <map>.bm is, when not in bots/model: a batch brings its files with its build
cvar_t* bot_model_dir_b;	// where team 2's <map>.bm is, for a brain against brain match; "" = every bot uses bot_model_dir's
cvar_t* bot_model_link;	// 1 = a model route finishes the link the bot is on
cvar_t* bot_model_onward;	// 1 = a goal that runs out goes on to the model's next zone
cvar_t* bot_model_chain;	// 1 = a hop chain the model started runs its course
cvar_t* bot_intent_sink;	// 1 = under the seam, a bot with no goal and no way out of its node walks to a node with one
cvar_t* bot_model_leg;	// 1 = a model route goes on to the model's next zone
cvar_t* bot_model_route;	// 1 = the model picks routes; 0 = only speed, hops and stops, the goal chain routes
cvar_t* bot_model_goal5;	// bits: 1 = the v2 goal5 head picks the zone the model's legs go on to, for 5 s; 2 = the contact head instead, after 3 s without a sighting
cvar_t* bot_mate_gap;	// bits: 1 model path keeps personal space from live mates outside fights (walk when one is ahead, re-spot off one when holding)
cvar_t* bot_mate_gap_u;	// the gap in u for bot_mate_gap
cvar_t* bot_model_spread;	// k > 0: live mates' zones and where they head weigh a model bot's next and goal5 zone down by exp(-k) each (in the countdown only where they head), no enemy in sight
cvar_t* bot_model_holdfrac;	// 1 = a hold is as long as humans' still time within a hold; 0 = the whole second
cvar_t* bot_model_hop;	// bits, bot_model 1 only: 1 = a hop draw stands until two hops; 2 = a chain's plan runs over steps, drops and slopes; 4 = countdown chains as live ones
cvar_t* bot_model_hopexec;	// 1 = bot_model 1 only: a hop the model asks for runs on past the route's end and through softer takeoff vetoes
cvar_t* bot_model_style;	// 1 = a persona bot's style f0..f7 fills the model's style inputs (#329); 0 = they stay 0
cvar_t* bot_model_dump;	// a file: every row and its features as the game computed them, for tools/humanmodel/modelfile.py
cvar_t* bot_postkill;	// 1 = after a kill, with no other enemy in sight, bots that know of it keep moving instead of holding
cvar_t* bot_pathcut;	// 1 = string-pulling: skip path nodes that can be walked past directly
cvar_t* bot_aim;		// 1 = humanlike aim/perception/combat-move pipeline (doc/bots-spec.md), 0 = legacy
cvar_t* bot_humanlook;	// 1 = out of a fight, one look decision and turns sampled from human data (BOTLIB_AIM_HL*); water and ladder yaw go through the rate limit, and a turn's kept speed is cut to that limit's cap. 0 = off
cvar_t* bot_vispoints;
cvar_t* bot_guardsteer;	// 1 = when the fall guard would stop a grounded bot on its path, try the path's turn at the next node and slower approaches first (#212)
cvar_t* bot_fightledge;	// bits (#278): 1 = fighting or stuck-wiggling grounded bots refuse moves and jumps over a damaging drop and step back off a lip when hit; 2 = no jump anywhere on a ladder-down link while engaged; 4 = while engaged, the run-in to a ladder descent's lip (the jump up onto it, or in the air) is capped at 200 u/s on the ground and 150 u/s in the air. 0 = off
cvar_t* bot_roundspread;	// 1 = hotspot water/ledge probes spread over frames and kept per map (#395)
cvar_t* bot_hotspotledge;	// 1 = no tactical hotspot within 96 u of a drop with no floor 400 u down (#212)
cvar_t* bot_fightsense;
cvar_t* bot_outnumbered;
cvar_t* bot_hop;	// bits: 1 = hop executor on up-hop jump links (no blind jump, live search, slow line-up)
cvar_t* bot_uplinks;	// 1 = load-time jump/double-jump up-links to human ascent tops in bots/human/<map>.uplinks (#218)
cvar_t* bot_aimrange;
cvar_t* bot_bandage;	// bits: 1 = bandaging as people do it (maintenance.md): per hit the bot draws the seconds it waits from the last hit and out of an enemy's view from the human distributions (leg hits apart), bandages once both have passed and it is out of the last enemy's line, with no omniscient distance check; about to bleed out it skips the wait but still gets out of every line first, under 7 hp it bandages at once; 2 = with 1, a rifle carrier with leg damage bandages as soon as it is out of view and line (no wait from the hit, the shorter half of the out-of-view wait). 0 = off (v1)
cvar_t* bot_aimshape;	// bits: 1 = the M4 climb is pulled down in full for the coming shot at every range and in step with it (added after the view spring), the vertical miss the part pull-down left goes sideways; 2 = sustained-fire pitch wander at half size without its downward drift, three times its variance goes to the yaw wander; 4 = after a target's sideways reversal the aim keeps the old motion for a human pursuit latency (0.15 s) before it follows. The sideways transfer and bit 4 act in full under 600u and fade out by 900u. 0 = off (v1)
cvar_t* bot_countdown;	// bits: 1 = while falls do no damage (LIGHTS-CAMERA-ACTION, spawn shield) a route may take a drop of any height at plain distance cost, no fall surcharge and no lane hard cost, when the bot reaches it and lands with 0.5 s to spare (at 260 u/s and the drop's fall time), not into water, slime or lava and not onto a dead end; 2 = lane routes (bot_lanes 8) do not count such a drop as a hard link, and a lane waypoint beside a drop (not water) is not skipped while the bot gets there 1 s before the shield ends; 4 = drop links where people drop in the countdown (<bot_model_dir>/<map>.cddrop), added at nav load when a walk off the edge reaches the landing, used only as such free drops (needs 1), and a route with one still ahead when falls hurt again is planned afresh; 8 = with 4, once a round in the countdown a model bot draws one of those drops it can reach and land from in time, at people's rate there (share x players / players who could reach it), and routes to its landing while the lane waits; 16 = a bot on its lane (bot_lanes) whose next waypoint lies 96 u+ below runs that leg straight off the edge, the way the person did, while falls are free, when the straight line holds: clear walk to the edge, a dry landing off hurt triggers near a nav node at the waypoint's height, landing 0.4 s before the free falls end at the bot's speed; ledge assist and link progress stay out of that leg (the fall guard still checks its landing time); 32 = in the countdown a bot on its lane leaves the spawn at its first sample and runs without the persona pace cap; 4096 = up to 4 route requests a frame in the countdown (else 1), so every bot's first lane route goes out in the first samples; 8192 = with 2048, the drops go by persona: <bot_model_dir>/cddial.txt gives each persona id its player's countdown drop rate against the average; 2048 = (with 16 and 64) people's countdown drops by spawn spot (<bot_model_dir>/<map>.cdx): at the team's lane draw a drop goes to the bots nearest it at people's rate there and runs as a lane leg (route to its run-up, the leg tests, then the lane from the waypoint nearest the landing); 16384 = (with 16 and 64 or 2048) from further than 480 u or another level, the run to a countdown drop's run-up point (or a lane's takeoff) goes straight when the straight line holds on the ground step by step and lands in time, instead of the nav route; 32768 = with 2048, a drop given up (late, at the edge, stalled, abandoned) puts the bot back on the lane it drew, at the waypoint for that second, not the lane switched to for the drop; 65536 = a stand or crouch drop of less than 96 u is no hard link for lane and post routes (hazel's spawn left by a 40 u stand drop stood bots still until ACTION); 131072 = (with 16) in the countdown a bot on its lane runs straight at its waypoint, hops and all, while the straight line on the ground holds (tested every other sample); 262144 = with 65536, only small drops a walk off them gets down (else hard as before); 524288 = a bot pressed for 0.3 s against the edge of a stand drop of 18-96 u that it wants to take hops toward the next node (hazel's spawn rail); 1048576 = the countdown run test lifts only to the ceiling and passes crouched where the standing hull is blocked, and the leg crouches there; 2097152 = with 2048, each drop runs people's approach (<bot_model_dir>/<map>.cdxa) through the via points the walk holds between, hopping steps up to 40 u, with players out of the tests; 4194304 = drill: every drop of the spot is drawn every round and teams spawn at the drop spots in turn (BOTCDXD lines per drop). 0 = off
cvar_t* bot_aimlog;
cvar_t* bot_maxteam;	// Max bots allowed in autoteam, default 10 (10 max bots per team)
cvar_t* bot_playercount;  // Preferred number of total clients (bots + humans) on the server
cvar_t* bot_rush;		// Bots rush players by going directly for them
cvar_t* bot_randvoice;	// Bots use random user voice wavs - percentage [min: 0 max: 100]
cvar_t* bot_randskill;	// When random bot join a game, they pick a random skill [min: 1, max: 10]. Using 0 will turn this off.
cvar_t* bot_randname;	// Allow bots to pick a random name
cvar_t* bot_chat; 		// Enable generic bot chat
cvar_t* bot_personality;   // Enable bot personality functionality [0 disable, 1 enable, 2 mixed with random bots]
cvar_t* bot_ragequit;	// Enable bot rage quitting (requires bot_personality to be enabled as well)
cvar_t* bot_countashuman;	// Allows bots to play teamplay games without humans (see a_vote.c _numclients() ) also enforces timelimit on DM games
cvar_t* bot_debug;		// Enable bot debug mode
cvar_t* bot_count_min;	// Minimum number of bots to keep on the server (will range between this and bot_count_max)
cvar_t* bot_count_max;	// Maximum number of bots to keep on the server (will range between this and bot_count_min)
cvar_t* bot_rotate;		// Disable/enable rotating bots on the server
cvar_t* bot_reportasclient; // Report bots as clients to the server browser
cvar_t* bot_reportpings; // Report bots simulated pings
cvar_t* bot_navautogen;	// Enable/Disable automatic generation of navigation files
cvar_t* bot_navbuild;	// Build mode: autogen, validate, repair from human data, save the .nav
cvar_t* bot_linklog;	// Print each link a bot chooses (1), plus a per-frame trace near the node in bot_linklog_node (2)
cvar_t* bot_linklog_node;
cvar_t* bot_uprange;	// N > 0: a rifleman a storey up whose visible enemy stays farther than N (u) for 2 s, who sees one 3 s without firing or hitting, or who lost sight of one 3-8 s ago, walks down to ground within N (#233)
cvar_t* bot_ladderaim;	// 1: a bot standing next to a ladder (the tall ladder probe hits, but he is on the ground and not on the ladder) still aims and fires; 2: and fight-strafes there too; 0 skips the aim pipeline there (#233)
cvar_t* bot_acquire;	// Bits: 1 = an unscoped sniper scopes in after recognising the enemy, no fixed 1 s fire block; 2 = snipers stay scoped between perches (#252)
cvar_t* bot_acqrun;	// bot_acquire 2: N + 10000*R, unscoped run when the path is > N u (or a relocation if R); 0 = built-in 2200 u, R 0 (#252)
cvar_t* bot_uprole;	// > 0: riflemen get no height bonus and at most this share of a team's riflemen take hotspots a storey above spawn (#220)
cvar_t* bot_climb;	// Bits: 2 walk onto a ladder facing it instead of jumping, 8 step onto a ladder from the top facing it, 16 climb round lips and slabs to the landing (#103, #215)
cvar_t* bot_laddertop;	// Bits, going up a ladder: 1 = stay beside a slab that covers part of the way up to the landing, 2 = the landing counts as reached only once the bot stands (one second at most). 0 = off
cvar_t* bot_laddertop_maps;	// The maps bot_laddertop works on, whole names with spaces or commas between, read at every map start. Empty = none
cvar_t* bot_topout;	// Bits: 1 at a ladder top, climb on into the face until grounded before turning to the landing (feet clear 24 u, not 12), 2 FallGuard runs for a grounded bot off the rungs whose current node is a rung (#122)
cvar_t* bot_snreload;	// 1 = the SSG reloads only when empty, or with 1 round after 8 s with no enemy seen or heard (#309); 2 = no SSG top-up (rounds > 0) near a fight: enemy seen/heard within 3 s and 1000 u or a mate fighting within 1000 u, unless in cover out of his line; 0 = down to 2 rounds out of sight; 3 = top-ups as people make them (maintenance.md): up to 4 rounds left, the quiet before it growing with the rounds left (1 s without an enemy in view for 1 round, 5 s for 4), out of the last enemy's line, not while leg-damaged or bleeding (the bandage comes first), and not again before the rifle has fired
cvar_t* bot_zoomfire;	// 1 = a rifle scoped in at 4x (bot_hab 8) may shoot; without it only 2x gets to the shot check. 0
cvar_t* bot_zoomfire_b;	// team 2's, -1 = the same
cvar_t* bot_dryfire;	// bit 1: never pull the trigger on an empty weapon with mags left, reload it at once out of a fight; bit 2: a DRYFIRE console line per empty pull (also with bot_debug)
cvar_t* bot_lipguard;	// Bits: 1 FallGuard runs for a grounded bot on a ladder brush off ladder paths, vetoes a move it can't stop after and brakes against a slide over the edge, 4 the stop check everywhere on the ground, 2 a bot off a floor link's ledge onto its ladder face climbs back (wizs beam 1773-1784, #285), 8 a bot knocked or hopped off such a ledge steers back over its takeoff spot (#286)
cvar_t* bot_lcadrop;	// 1 = in LCA / spawn shield the fall guard prices every move and lets it stand only when the landing comes before the shield ends, not when it is past the guard's horizon (wfall 2352->2485, #334). 0 = golden-10
cvar_t* bot_lcaguard;	// 1 = the fall guard runs during LIGHTS-CAMERA-ACTION (and spawn shield) when the fall would land after it ends (#319, rok round-start jump chain). 0 = golden-7
cvar_t* bot_spinstall;	// a bot that runs back and forth on one spot with nobody about: 1 = only a line in the log, 2 = avoid the link and take a new route
cvar_t* bot_ladfoot;	// foot of a ladder, bits: 1 = rungs overhead don't count as reached from the floor and a bot under them takes a new route, 2 = one ladder face until it is on the ladder
cvar_t* bot_ladderstall;	// 1 = a climber that gains no height toward a higher ladder node for 2 s avoids the link 20 s and re-paths (#320, urban2 south face under the z 384 slab). Bit 2: a second stall into the same rung within 6 s cuts that rung from the bot's graph for 15 s (goals only reached through it are dropped) and climbs down. 0 = off (golden-13)
cvar_t* bot_stopbrake;	// 1 = after a fall-guard stop on the ground, when even the empty move still falls, push one frame away from the edge (#324, rok 1027->1157, 862->976). 0 = golden-10
cvar_t* bot_perchescape;	// 1 = a bot perched with no ground (wedged between a steep slope and a wall) steers off along the freest probed direction, and when that left it in place, is moved to the nearest clear spot (wfall 688 -656, #357). 0 = random wiggle (golden-13)
cvar_t* bot_seedonce;	// 1 = seed the game RNG once instead of on every bot name draw (srand per add correlated skill draws), and bots take client slots maxclients..1 (#401). 0 = golden-15
cvar_t* bot_thinkshuffle;	// 1 = bots think, move and fire in a random order each server frame instead of edict order, which made the first-added bots act last (#377). 0 = edict order
cvar_t* bot_poilive;	// bitmask (#316): 1 = a POI hold set during lights-camera-action (30 s) is clipped to 4 s after ACTION, 2 = a POI hold ends when tactics set a new goal. 0 = off
cvar_t* bot_hitlaunch;	// 1 = from a hit whose knockback lifts a bot off the floor (+0.4 up on every hit) until it lands, the fall guard prices and brakes the flight even on or beside a ladder path, where it skips otherwise (urban2 347<->2197, #327). 0 = off
cvar_t* bot_ladderlip;	// Bits (#314): 1 = a fighting bot within 64 u of a ladder descent's rung turns and steps onto it as bot_ladderback does outside a fight, instead of standing at the lip; 2 = farther out on the descent link, a fight move the fall guard would stop becomes a walk toward the rung when the bot can still stop after a frame of it. 0 = off
cvar_t* bot_sinkexit;	// 1 = at nav load, a node in a sink (cannot reach the largest SCC) within 128 u of a core ladder rung 0-48 u above it gets a link onto the rung (wizs shaft ledge, #442). Bit 2 (any nonzero value adds the links): a grounded bot on such a link walks back onto its node first, stands there in a fight, and steps for the rung only turned to it, held facing it; each move is predicted (pmove) and not made if it would fall. 0 = off
cvar_t* bot_huntnav;	// bits (T10): 1 = count the model path's route requests while hunting, how many found no route and the commonest failing node pairs, BOTLIB_HUNTNAV lines every 60 s and at shutdown; 2 = also a BOTLIB_HUNTNAV FAIL line per failed request. Counts only. 0 = off
cvar_t* bot_ledgeback;	// 1 = a fighting bot the fall guard stops on the ground with a damaging drop within 64 u steps back from it instead of standing still, so weapon knockback has margin (#306); 2 = not at a ladder lip (a ladder node or ladder link next), where it keeps the plain stop (#312). 0 = off
cvar_t* bot_pistolswitch;	// 0 = golden-7: a dry primary near a seen enemy goes to the pistol (dual first). 1 = it reloads unless the enemy is visible, within 200 u, in front of the bot, facing it and not reloading; MK23 before dual; no mags at all still goes to the pistol (#308)
cvar_t* bot_ladderhold;	// 1 = on a ladder, a landing above the feet doesn't count as reached (#152; 2 = going down, a lower rung or an exit off it counts only near the rung's height (#292)
cvar_t* bot_aimsteady;	// 0 = off; 0-1 narrows each bot's aim/reaction draw toward the middle by that fraction (#260)
cvar_t* bot_fightedge;	// bits (T4, #255): 1 = a bot that cannot fire (reloading, empty, bolt, bandaging, switching) with the fought enemy seen in the last second strafes to the side where a step breaks his line of sight (traced from his eyes), holds there until the gun is ready, then strafes out; 2 = the first sideways strafe of a fight starts on that side. 0 = off
cvar_t* bot_acqframe;	// 1 = BOTLIB_FindEnemy reports a newly picked target that is in sight on that frame; it returned false there, a leftover of the commented-out legacy reaction wait, so engagement and the reaction delay began one frame late (bot_tele_blind 'acquire', F16). 0 = off (v1)
cvar_t* bot_tele_aim;	// 1 = with bot_telemetry, an 'aim' row after every gun shot (bots and humans): where the fire direction passes the target body and the bot's aim state. No behaviour change. 0 = off; bit 2 = a wpn row per bot per frame (TELE_Weapon)
cvar_t* bot_tele_own;	// v67real: with bot_telemetry, 'own' rows (on change): which code owned each bot's view and movement this sample. No behaviour change. 0 = off
cvar_t* bot_tele_input;	// with bot_telemetry, an 'in' row per executed user command of a playing client: bit 1 = people (at their own rate), bit 2 = bots (one a server frame). No behaviour change. 0 = off
cvar_t* bot_tele_why;	// with bot_telemetry, 'why' rows (on change): what each bot chose and why, by topic (botlib_dlog.c). Changes nothing in the match. 0 = off
cvar_t* bot_tele_bot;	// with bot_telemetry: 1 = a 'bot' row per living bot twice a second in a round, a 'ping' row per person every 5 s, a 'srv' row every 10 s (g_portal.c). No behaviour change. 0 = off
cvar_t* bot_tele_blind;	// 1 = with bot_telemetry, a 'blind' decision row: why the aim system has no target while an enemy within 45 degrees of the view has line of sight (T5, F16). No behaviour change. 0 = off
cvar_t* bot_model_hunt;	// bits: 1 = after the first death, a model bot on the side ahead that has seen no enemy for 5 s routes to where its team last saw or heard one (#398); 2 = also a lone bot after 8 s; 4 = with nothing known in the last 15 s, the nearest live enemy's zone; 8 = only the 2 live mates nearest the target go; 16 = pincer: the nearest goes straight, the others to different zones next to the target; 32 = walk, no run or hop, within 512 u of the target. 0 = off
cvar_t* bot_model_hunt2;	// bits: 1 = with one enemy left the side ahead hunts after 1.5 s without a sighting, not 5 s; 2 = the team memory is one entry per enemy, dropped when he dies, a hunter goes to the newest; 4 = a flanker within 128 u of its flank zone goes on to the target; 8 = a lone bot hunts in a 1v1 only, after 3 s; 16 = sounds, hits from out of view and a mate's death write the memory too (a sighting under 3 s old stands); 32 = a live enemy's entry never expires (needs 2); 64 = a reached spot is marked searched for 20 s and hunters go to different unsearched zones around it (needs 2). Needs bot_model_hunt. 0 = off
cvar_t* bot_persona_zones;	// k > 0: a persona bot weighs the model's next and goal5 zones by its player's zone lift^k on this map (<persona file>.zones, #371). 0 = off
cvar_t* bot_model_open;	// bits: 1 = each model bot draws its opening zone from the human zones of its spawn spot (<map>.open beside the .bm); 2 = the team draws one human team-round and its bots take its zones, favourite zones first (wins over 1). 4 = with 1 or 2: route straight to the zone, no model stops on the way. 8 = contact does not end it. 16 = arriving does not end it: the zone stays the goal until the clock. Held until in the zone, contact after ACTION (enemy within 1000 u or a fight) or 12 s after ACTION. 0 = off
cvar_t* bot_lanes;	// bits: 1 = a team's model bots leave the spawn by different human lanes (<map>.lanes beside the .bm), drawn without replacement by share, until the lane ends, contact after ACTION, 10 s after ACTION or a stall; 2 = contact does not end it; 4 = with an enemy in sight the lane waits and the model moves the bot; 8 = lane routes walk round jumps, drops, ladders and water when the way round is short, skip a waypoint that still needs one, keep off waypoints beside drops or water, and a lane ended with one ahead is routed afresh; 16 = with 8, those skips do not count to the 3 that end a lane; 32 = with 8, a link dropping more than 160 u counts as hard too, and a hard skip right after another one counts even with 16; 64 = lanes by weapon (version 2 file): rifle carriers draw by rifle share, the others off sniper lanes; 128 = (version 2 file) each rifle carrier first takes a sniper lane of its spot and lanes ending within 300 u of its end are out of the draw; 256 = a LANEDBG console line per lane bot each second (debug). 0 = off
cvar_t* bot_snpos;	// bits, team sniper on the model path: 1 = zones lean to human sniper zones (<map>.snz) and away from mates; 2 = routes to a sniper post away from mates, redrawn after a while; 4 = no hunting closer past M4 range with the spot in its line; 8 = post routes walk round jumps, drops, ladders and water, a post still needing a jump, drop or water link is drawn again, post nodes are not at drops or water; 16 = a persona bot carrying the rifle drops its player's favourite zones (bot_persona_zones counts them over every weapon he carried, mostly the M4's places) so the sniper zones lead; 32 = posts are drawn only in the team's own half (from its spawn toward the enemy's) for the first 12 s after ACTION and up to 0.7 of the way after (human snipers stand 0.27 of the way forward at 10 s and 0.41 at 20 s, M4 carriers 0.51 and 0.54), and a post the sniper makes no way toward for 3 s is dropped for another. 0 = off
cvar_t* bot_teamfill;	// N > 0, teamplay: keep N players a side, bots leaving as humans join and coming back as they go; owns the counts over bot_countmanager and sv bots (portal). 0 = off
cvar_t* bot_teamfill_b;	// N > 0 with bot_teamfill: team 2 keeps N players instead of bot_teamfill's count (uneven sides)
cvar_t* bot_countmanager;	// 1 = the game adds and removes bots to reach its counts (sv bots, scaling). 0 = never: a launcher adds exactly the bots it wants (portal, #368)
cvar_t* bot_persona;	// 0 = off. 1 = sv addbot <persona> [team] adds a roster persona (name, aim/reaction draw, weapon shares held for the match); 2 = also every other bot takes the next roster persona (#25)
cvar_t* bot_persona_traits;	// bitmask: persona style f5/f1 into duck/hold knobs, 16 = MP5 share discounts the sniper share (#354)
cvar_t* bot_persona_snipepow;	// exponent on each bot's persona sniper share in the team's sniper draw (#328): 1 = share-weighted, higher = the keenest sniper more often
cvar_t* bot_persona_snipekeep;	// chance a new round keeps last round's team sniper (#328); otherwise the team redraws
cvar_t* bot_persona_pace;	// 1 = persona bots' out-of-contact run speed scales with the movement draw (#333)
cvar_t* bot_persona_file;	// roster file: absolute, or relative to <game>/<botdir> (#25)
cvar_t* bot_difficulty;	// 0 = off (aim/reaction draw as before); 1 easy .. 2 normal .. 3 hard, fractions interpolate (#236)
cvar_t* bot_diffhard;	// 1 = level 3 is at least level 0 everywhere and stronger where bots trail humans: quicker reactions, tighter error at range, aim and reaction draws in the upper range. 0 = off (old hard, weaker than level 0 close up)
cvar_t* bot_difficulty_b;	// test only (mixed-level matches): team 2's bot_difficulty, read at join; negative or "" = bot_difficulty
cvar_t* bot_diffhard_b;	// test only: team 2's bot_diffhard; negative or "" = bot_diffhard
cvar_t* bot_staraim;	// strength s of the stars' aim (v1.8 candidate): a bot whose played aim a is above 0.5 has its aim error, burst wander and track lag times 1 - s (a - 0.5) / 0.5 (at least 0.25), read at join. 0 = off (v1.7)
cvar_t* bot_staraim_b;	// test only: team 2's bot_staraim; negative or "" = bot_staraim
cvar_t* bot_view;	// v5 view, bits (g_save.c). 0 = off (v1.7)
cvar_t* bot_view_track;	// bot_view 4: scale of the on-target lag and wander, 1 = as fitted
cvar_t* bot_view_lookdir;	// bot_view 32: directory of <map>.look tables (people's look modes)
cvar_t* bot_view_file;	// bot_view 4/8: per persona view habits, "name track_m sup_m" lines; "" = none
cvar_t* bot_sight;	// v5 view before the fight, bits (g_save.c). 0 = off (the build's bot_view behaviour)
cvar_t* bot_sight_cue;	// bot_sight 2: chance a rest-look decision takes the team's picture of an enemy
cvar_t* bot_trapspawn;	// 1 = round-based teamplay: a team spot the nav marks TRAPPED (cut off from the main component) is swapped for a free one (#211)
cvar_t* bot_nodefeet;	// 1 = a node of the path counts as reached only with the feet near its height, not from under its ledge
cvar_t* bot_noswing;	// 1 = outside the live round, no running to and fro under a next node that hangs overhead: stop there and give the link up
cvar_t* bot_afterend;	// Bits, after a round's end until the next countdown: 1 the model's last goal isn't asked for again, the goal picker sends the bot on, 2 a link that brings it no nearer is given up as in the round, 4 a planned jump up is carried out as in the round
cvar_t* bot_goalarrive;	// Bits: 1 a hotspot or perch counts as reached within 56 u, or 80 u below it where the path ended, 2 keep the run speed on reaching a goal (#226)
cvar_t* bot_ladderback;	// 1 = back onto a ladder from its top, facing the rungs, instead of walking off the lip (#210)
cvar_t* bot_ladderexit;	// Bits: 1 hold the rungs through a ladder's top exit until the feet clear the lip, then head for the landing; 2 a fighting bot on the ground at a ladder isn't exempt from the fall guard, 4 walking pace and no hops within 192 u of a ladder-top descent, 8 a firm push onto the landing after a top exit (#271)
cvar_t* bot_stuckmoving;	// 1 = a stuck sample whose 3 s window ran 256+ u (XY path) counts as moving even when the bot ended near where it started: no STUCK, no link learned bad (#266)
cvar_t* bot_laddercatch;	// 1 = bot_ladderback descents (#409): on the floor, slow the walk to the rung so a 10 Hz frame does not carry the hull past its xy; off the lip, when the rungs are not in reach along their facing, close on the rung's xy (vz held at -100) until they are. 0 = off (golden-15)
cvar_t* bot_roofnav;	// 1 = urban2: drop the dead roof jump 379<->2237 at nav load; bots pile up on the north lip waiting for it (#258)
cvar_t* bot_farlink;	// 1 = at saved-nav load, drop links far longer than their stored cost (a stale target index: wfall 825->2824 is 1474 u at cost 129), not teleporter/jumppad/grapple (#297)
cvar_t* bot_navhull;	// at nav load (saved or autogen), ground/jump/drop links whose hull path is blocked: 1 = drop where the target stays reachable, else flag (+2000 route cost); 2 = flag all; 3 = report only (#387)
cvar_t* bot_navbuild_quit;	// Quit the server once a bot_navbuild run is done
//cvar_t* bot_randteamskin; // Bots can randomize team skins each map


cvar_t* gl_shaders;  // Temporarily adding gl_shaders so we can disable it for navmesh generation

//rekkie -- DEV_1 -- e
#endif

cvar_t *jump;			// jumping mod

// BEGIN AQ2 ETE
cvar_t *esp;
cvar_t *esp_atl;
cvar_t *esp_punish;
cvar_t *esp_etv_halftime;
cvar_t *esp_showleader;
cvar_t *esp_showtarget;
cvar_t *esp_leaderequip;
cvar_t *esp_leaderenhance;
cvar_t *esp_enhancedslippers;
cvar_t *esp_matchmode;
cvar_t *esp_respawn_uvtime;
cvar_t *esp_debug;
// END AQ2 ETE

// 2022

cvar_t *sv_limp_highping;
cvar_t *server_id;
cvar_t *stat_logs;
cvar_t *mapvote_next_limit;
cvar_t *stat_apikey;
cvar_t *stat_url;
cvar_t *gm;
cvar_t *gmf;
cvar_t *sv_idleremove;
cvar_t *g_spawn_items;

// 2023
cvar_t *use_killcounts;  // Display kill counts in console to clients on frag
cvar_t *zoom_comp; // Compensates zoom-in frames with ping (high ping = fewer frames)
cvar_t *item_kit_mode;  // Toggles item kit mode
cvar_t *gun_dualmk23_enhance; // Enables laser sight for dual mk23 pistols
cvar_t *printrules;  // Centerprint game rules when the countdown begins
cvar_t *timedmsgs; // Toggles timed messages
cvar_t *mm_captain_teamname; // Toggles if we want to use the captain's name for the team in matchmode
cvar_t *sv_killgib; // Gibs on 'kill' command

// 2024
cvar_t *warmup_unready; // Toggles warmup if captains unready
// cURL integration / tng_net.c
cvar_t *sv_curl_enable;					// Enable cURL integration
cvar_t *sv_discord_announce_enable;		// Enable Discord announcements
cvar_t *sv_curl_stat_enable;			// Enable cURL stat logging
cvar_t *sv_aws_access_key;				// AWS Access Key (stat logs)
cvar_t *sv_aws_secret_key;				// AWS Secret Key (stat logs)
cvar_t *sv_curl_discord_info_url;		// Discord webhook (#info-feed channel)
cvar_t *sv_curl_discord_pickup_url;		// Discord webhook (#pickup channel)
cvar_t *server_ip;						// Server IP
cvar_t *server_port;					// Server port
cvar_t *sv_last_announce_interval;		// Interval between announcements
cvar_t *sv_last_announce_time;			// Last announcement time
cvar_t *server_announce_url;			// Server announce URL
cvar_t *msgflags;						// Message flags (like dmflags) see Discord_Notifications enum for more info
cvar_t *use_pickup;						// Enable pickup notifications from the server
// end cURL integration cvars

cvar_t *training; // Sets training mode vars
cvar_t *g_highscores_dir; // Sets the highscores directory
cvar_t *g_highscores_countbots; // Toggles if we save highscores achieved by bots
cvar_t *lca_grenade; // Allows grenade pin pulling during LCA
cvar_t *breakableglass; // Moved from cgf_sfx_glass, enables breakable glass (0,1,2)
cvar_t *glassfragmentlimit; // Moved from cgf_sfx_glass, sets glass fragment limit
cvar_t *knife_catch; // Enables knife catching
cvar_t *grenade_drop; // Allows grenades to be dropped on death

// 2025
cvar_t *ctf_rewards; // Enables CTF awards
cvar_t *bots; 		// If bots are enabled and in the server

// 2026
cvar_t *use_buggy_ent_hitbox;  // Enables classic dead entity hitbox
cvar_t *mm_carryover; // Carry over team scores across maps in matchmode

#ifdef AQTION_EXTENSION
cvar_t *use_newirvision;
cvar_t *use_indicators;
cvar_t *use_xerp;
cvar_t *force_cl_xerp;
#endif

// Discord SDK integration with Q2Pro
cvar_t *cl_discord;
cvar_t *cl_discord_id;
cvar_t *cl_discord_discriminator;
cvar_t *cl_discord_username;
cvar_t *cl_discord_avatar;

void SpawnEntities (const char *mapname, const char *entities, const char *spawnpoint);
void ClientThink (edict_t * ent, usercmd_t * cmd);
qboolean ClientConnect (edict_t * ent, char *userinfo);
void ClientUserinfoChanged (edict_t * ent, char *userinfo);
void ClientDisconnect (edict_t * ent);
void ClientBegin (edict_t * ent);
void ClientCommand (edict_t * ent);
void CheckNeedPass (void);
void RunEntity (edict_t * ent);
void WriteGame (const char *filename, qboolean autosave);
void ReadGame (const char *filename);
void WriteLevel (const char *filename);
void ReadLevel (const char *filename);
void InitGame (void);
void G_RunFrame (void);

qboolean CheckTimelimit(void);
int dosoft;
int softquit = 0;


gghost_t ghost_players[MAX_GHOSTS];
int num_ghost_players;


//===================================================================


static void G_FrameStatsFlush (void);

void ShutdownGame (void)
{
	G_FrameStatsFlush();
	gi.dprintf ("==== ShutdownGame ====\n");
	IRC_printf (IRC_T_SERVER, "==== ShutdownGame ====");
	IRC_exit ();
#ifndef NO_BOTS
	ACECM_Store();
	BOTLIB_ModelShutdown();
	BOTLIB_FreeNodes(); //rekkie -- DEV_1 -- Hard map change. Free any existing node memory used
	BOTLIB_FreeAreaNodes(); //rekkie -- DEV_1 -- Soft map change. Free all area node memory used
	DC_Free_Spawnpoints();  //rekkie -- DEV_1 -- Hard map change. Free any existing spawnpoint memory used
	BOTLIB_SaveBotsFromPreviousMap(); //rekkie -- Hard map change.
#endif
	TELE_Shutdown();
	//PG BUND
	vExitGame ();
	gi.FreeTags (TAG_LEVEL);
	gi.FreeTags (TAG_GAME);

	gi.cvar_forceset("g_features", "0");
}


/*
  =================
  GetGameAPI
  
  Returns a pointer to the structure with all entry points
  and global variables
  =================
*/
q_exported game_export_t *GetGameAPI(game_import_t *import)
{
	gi = *import;
#ifndef NO_BOTS
	/* proxy ent printf calls trough the bot safe functions */
	real_cprintf = gi.cprintf;
	real_centerprintf = gi.centerprintf;
	gi.cprintf = safe_cprintf;
	gi.centerprintf = safe_centerprintf;
#endif
	globals.apiversion = GAME_API_VERSION;
	globals.Init = InitGame;
	globals.Shutdown = ShutdownGame;
	globals.SpawnEntities = SpawnEntities;

	globals.WriteGame = WriteGame;
	globals.ReadGame = ReadGame;
	globals.WriteLevel = WriteLevel;
	globals.ReadLevel = ReadLevel;

	globals.ClientThink = ClientThink;
	globals.ClientConnect = ClientConnect;
	globals.ClientUserinfoChanged = ClientUserinfoChanged;
	globals.ClientDisconnect = ClientDisconnect;
	globals.ClientBegin = ClientBegin;
	globals.ClientCommand = ClientCommand;

	globals.RunFrame = G_RunFrame;

	globals.ServerCommand = ServerCommand;

	globals.edict_size = sizeof (edict_t);

	return &globals;
}

const game_export_ex_t gex = {
    .apiversion = GAME_API_VERSION_EX,
    .structsize = sizeof(game_export_ex_t),

	// // Functionality examples?
	// // https://github.com/skullernet/q2pro/issues/294#issuecomment-1476818818
    .GetExtension = G_FetchGameExtension,

};

q_exported const game_export_ex_t *GetGameAPIEx(game_import_ex_t *importx)
{
    gix = importx;   // assign pointer, don't copy!
	
	//gex.GetExtension = G_FetchGameExtension;
	G_InitExtEntrypoints();
	engine_Client_GetProtocol = gix->GetExtension("Client_GetProtocol");
	engine_Client_GetVersion = gix->GetExtension("Client_GetVersion");

	engine_Ghud_ClearForClient = gix->GetExtension("Ghud_ClearForClient");
	engine_Ghud_NewElement = gix->GetExtension("Ghud_NewElement");
	engine_Ghud_RemoveElement = gix->GetExtension("Ghud_RemoveElement");
	engine_Ghud_SetFlags = gix->GetExtension("Ghud_SetFlags");
	engine_Ghud_SetInt = gix->GetExtension("Ghud_SetInt");
	engine_Ghud_SetText = gix->GetExtension("Ghud_SetText");
	engine_Ghud_SetPosition = gix->GetExtension("Ghud_SetPosition");
	engine_Ghud_SetAnchor = gix->GetExtension("Ghud_SetAnchor");
	engine_Ghud_SetColor = gix->GetExtension("Ghud_SetColor");
	engine_Ghud_SetSize = gix->GetExtension("Ghud_SetSize");

	engine_CvarSync_Set = gix->GetExtension("CvarSync_Set");

	SV_BSP = gix->GetExtension("Bsp");
	CS_NAV = gix->GetExtension("Nav");
	CS_DebugDraw = gix->GetExtension("DebugDraw");
	SV_BotConnect = gix->GetExtension("SV_BotConnect");
	SV_BotDisconnect = gix->GetExtension("SV_BotDisconnect");
	SV_BotUpdateInfo = gix->GetExtension("SV_BotUpdateInfo");
	SV_BotClearClients = gix->GetExtension("SV_BotClearClients");

    return &gex;
}

#ifndef GAME_HARD_LINKED
// this is only here so the functions in q_shared.c can link
void Com_LPrintf(print_type_t type, const char *fmt, ...)
{
    va_list     argptr;
    char        text[MAX_STRING_CHARS];

    if (type == PRINT_DEVELOPER) {
        return;
    }

    va_start(argptr, fmt);
    Q_vsnprintf(text, sizeof(text), fmt, argptr);
    va_end(argptr);

    gi.dprintf("%s", text);
}

void Com_Error(error_type_t type, const char *fmt, ...)
{
    va_list     argptr;
    char        text[MAX_STRING_CHARS];

    va_start(argptr, fmt);
    Q_vsnprintf(text, sizeof(text), fmt, argptr);
    va_end(argptr);

    gi.error("%s", text);
}

// // this is only here so the functions in q_shared.c and q_shwin.c can link
// void Sys_Error (const char *error, ...)
// {
//   va_list argptr;
//   char text[1024];

//   va_start (argptr, error);
//   vsnprintf (text, sizeof(text),error, argptr);
//   va_end (argptr);

//   gi.error("%s", text);
// }

// void Com_Printf (const char *msg, ...)
// {
//   va_list argptr;
//   char text[1024];

//   va_start (argptr, msg);
//   vsnprintf (text, sizeof(text), msg, argptr);
//   va_end (argptr);

//   gi.dprintf("%s", text);
// }

#endif


//======================================================================


/*
  =================
  ClientEndServerFrames
  =================
*/
void ClientEndServerFrames (void)
{
	int i, updateLayout = 0, spectators = 0;
	edict_t *ent;

	// Stagger intermission scoreboard sends across frames
	if (level.intermission_framenum) {
		for (i = 0, ent = g_edicts + 1; i < game.maxclients; i++, ent++) {
			if (!ent->inuse || !ent->client)
				continue;

			ClientEndServerFrame(ent);

			if (ent->client->needs_intermission_scoreboard) {
				int frames_since = level.realFramenum - level.intermission_framenum;
				int my_slot = i % 4;
				if (frames_since >= my_slot) {
					DeathmatchScoreboardMessage(ent, NULL);
#ifndef NO_BOTS
					if (!ent->is_bot)
#endif
					gi.unicast(ent, true);
					ent->client->needs_intermission_scoreboard = false;
				}
			}
		}
		return;
	}

	// teams_changed forces immediate update for all clients
	if( teams_changed && FRAMESYNC )
	{
		updateLayout = 1;
		teams_changed = false;
		UpdateJoinMenu();
	}

	// calc the player views now that all pushing
	// and damage has been added
	for (i = 0, ent = g_edicts + 1; i < game.maxclients; i++, ent++)
	{
		if (!ent->inuse || !ent->client)
			continue;

		ClientEndServerFrame(ent);

		// Stagger periodic layout updates: each client on a different frame
		// within the cycle, unless forced by teams_changed.
		// Cycle = max(3*HZ, maxclients) so every client gets a unique slot.
		// When maxclients <= 3*HZ (typical), cycle stays 3s and the refresh
		// rate is unchanged. When maxclients > 3*HZ (e.g., 64-player server
		// at HZ=10 gives 3*HZ=30), the cycle expands to maxclients frames
		// so refresh slows slightly but no two clients collide into the
		// same frame slot (which previously left some slots empty and
		// others double-loaded).
		int stagger_cycle = (game.maxclients > 3 * HZ) ? game.maxclients : 3 * HZ;
		int clientUpdate = updateLayout ||
			((level.realFramenum % stagger_cycle) == (i % stagger_cycle));

		if (clientUpdate && ent->client->layout) {
			if (ent->client->layout == LAYOUT_MENU)
				PMenu_Update(ent);
			else
				DeathmatchScoreboardMessage(ent, ent->enemy);

#ifndef NO_BOTS
			if( ! ent->is_bot )
#endif
			gi.unicast(ent, false);
		}
		if (teamplay->value && !ent->client->resp.team)
			spectators++;
	}

	int updateSpectators = updateLayout || !(level.realFramenum % (3 * HZ));
	if (updateSpectators && spectators && spectator_hud->value >= 0) {
		G_UpdateSpectatorStatusbar();
		if (level.spec_statusbar_lastupdate >= level.realFramenum - 3 * HZ)
		{
			for (i = 0, ent = g_edicts + 1; i < game.maxclients; i++, ent++)
			{
				if (!ent->inuse || !ent->client)
					continue;

				if (spectator_hud->value == 0 && !(ent->client->pers.spec_flags & SPECFL_SPECHUD))
					continue;

				if (!ent->client->resp.team)
					G_UpdatePlayerStatusbar(ent, 0);
			}
		}
	}

	for (i = 0, ent = g_edicts + 1; i < game.maxclients; i++, ent++)
	{
		if (!ent->inuse || !ent->client)
			continue;

		if (ent->client->chase_target)
			UpdateChaseCam(ent);
	}

	if (timedmsgs->value)
		FireTimedMessages();

	// Botlib chat
	UpdateBotChat();
}

/*
  =================
  EndDMLevel
  
  The timelimit or fraglimit has been exceeded
  -----------------
  =================
*/
void EndDMLevel (void)
{
	edict_t *ent = NULL; // TNG Stats was: edict_t *ent = NULL;
	qboolean byvote = false;
	//votelist_t *maptosort = NULL;
	votelist_t *tmp = NULL;
	//int newmappos; // TNG Stats, was: int newmappos;
	struct tm *now = NULL;
	time_t tnow = 0;
	char ltm[64] = "";
	char mvdstring[512] = "";

#ifndef NO_BOTS
	ACECM_Store();
#endif

	tnow = time ((time_t *) 0);
	now = localtime (&tnow);
	(void) strftime (ltm, 64, "%A %d %B %H:%M:%S", now);
	gi.bprintf (PRINT_HIGH, "Game ending at: %s\n", ltm);
	IRC_printf (IRC_T_GAME, "Game ending at: %s", ltm);

	// High scores from OpenFFA
	if (!matchmode->value) // Non-disruptive matchmode constraint
		G_RegisterScore();

	// JBravo: Stop q2pro MVD2 recording
	if (use_mvd2->value)
	{
		// If we were reecording a demo, stop it here
		StopAutoRecordDemo();
		// Q_snprintf( mvdstring, sizeof(mvdstring), "mvdstop\n" );
		// gi.AddCommandString( mvdstring );
		gi.bprintf( PRINT_HIGH, "Ending MVD recording.\n" );
	}
	// JBravo: End MVD2

	// stay on same level flag
	if (DMFLAGS(DF_SAME_LEVEL))
	{
		ent = G_Spawn ();
		ent->classname = "target_changelevel";
		ent->map = level.mapname;
	}
	//FIREBLADE
	//  else if (!actionmaps->value || num_maps < 1)
	//FIREBLADE
	//Igor[Rock] Begin
	else if (!actionmaps->value || (num_maps < 1 && (map_num_maps < 1 || !vrot->value || !rrot->value)))
	//Igor[Rock] End
	{
		if (level.nextmap[0])
		{			// go to a specific map
			ent = G_Spawn ();
			ent->classname = "target_changelevel";
			ent->map = level.nextmap;
		}
		else
		{			// search for a changelevel
			ent = G_Find (NULL, FOFS (classname), "target_changelevel");
			if (!ent)
			{			// the map designer didn't include a changelevel,
				// so create a fake ent that goes back to the same level
				ent = G_Spawn ();
				ent->classname = "target_changelevel";
				ent->map = level.mapname;
			}
		}
	}
	//FIREBLADE
	else
	{
		//Igor[Rock] BEGIN
		if (dosoft==1)
		{
			team_round_going = 0;
			team_game_going = 0;
			dosoft=0;
			ent = G_Spawn ();
			ent->map = level.nextmap;
		}
		else if( vrot->value && ((tmp = MapWithMostAllVotes())) )
		{
			int i;
			ent = G_Spawn();
			ent->classname = "target_changelevel";
			Q_strncpyz( level.nextmap, tmp->mapname, sizeof(level.nextmap) );
			ent->map = level.nextmap;
			for( i = 0; i < num_maps; i ++ )
			{
				if( Q_stricmp( map_rotation[i], tmp->mapname ) == 0 )
				{
					cur_map = i;
					break;
				}
			}
			/*
			Q_strncpyz(level.nextmap, map_votes->mapname, sizeof(level.nextmap));
			ent->map = level.nextmap;
			maptosort = map_votes;
			map_votes = maptosort->next;
			for (tmp = map_votes; tmp->next != NULL; tmp = tmp->next)
				;
			tmp->next = maptosort;
			maptosort->next = NULL;
			*/
		}
		else
		{
			ent = G_Spawn();
			ent->classname = "target_changelevel";
			if( num_maps > 1 )
			{
				cur_map += rrot->value ? rand_map : 1;
				cur_map %= num_maps;
				rand_map = rand() % (num_maps - 1) + 1;
			}
			else
			{
				cur_map = 0;
				rand_map = 1;
			}
			Q_strncpyz( level.nextmap, map_rotation[cur_map], sizeof(level.nextmap) );
			ent->map = level.nextmap;
		}
	//Igor[Rock] End
	}

	//PG BUND - BEGIN
	level.tempmap[0] = '\0';
	vExitLevel (level.tempmap);
	if (level.tempmap[0])
	{
		// change to new map...
		byvote = true;
		ent->map = level.tempmap;	// TempFile added ent->map to fit 1.52 EndDMLevel() conventions
		if (level.nextmap != NULL)
			level.nextmap[0] = '\0';
	}
	//PG BUND - END

	//Igor[Rock] Begin (we have to change the position in the maplist here, because now the votes are up-to-date
	// Raptor007: Keep votelist alphabetical and use MapWithMostAllVotes() for vrot instead.
	/*
	if ((maptosort != NULL) && (num_allvotes > map_num_maps))
	{				// I inserted the map_num_maps here to block an one user vote rotation...
		newmappos =	(int) (((100.0 - (((float) maptosort->num_allvotes * 100.0) / (float) num_allvotes)) * ((float) map_num_maps - 1.0)) / 100.0);
		if (!(newmappos == (map_num_maps - 1)))
		{
			// Delete the map from the end of the list
			for (tmp = map_votes; tmp->next != maptosort; tmp = tmp->next)
				;

			tmp->next = NULL;
			//insert it at the right position
			if (newmappos == 0)
			{
				maptosort->next = map_votes;
				map_votes = maptosort;
			}
			else
			{
				newmappos--;
				for (tmp = map_votes; newmappos > 0; tmp = tmp->next) {
					newmappos--;
				}
				maptosort->next = tmp->next;
				tmp->next = maptosort;
			}
		}
	}
	*/

	if (level.nextmap != NULL && !byvote) {
		gi.bprintf (PRINT_HIGH, "Next map in rotation is %s.\n", level.nextmap);
		IRC_printf (IRC_T_SERVER, "Next map in rotation is %s.", level.nextmap);
	}

	ReadMOTDFile();
	BeginIntermission(ent);
}


int _numclients( void );  // a_vote.c

/*
  =================
  CheckDMRules
  =================
*/
void CheckDMRules (void)
{
	int i;
	gclient_t *cl;

	if (level.intermission_framenum)
		return;

//rekkie -- DEV_1 -- s
#ifndef NO_BOTS
	if (FRAMESYNC)
	{
		BOTLIB_CheckBotRules();

		// Reduce noise timers
		for (int i = 0; i < MAX_CLIENTS; i++)
		{
			if (botlib_noises.self_time[i] > 0)
				botlib_noises.self_time[i]--;

			if (botlib_noises.weapon_time[i] > 0)
			{
				botlib_noises.weapon_time[i]--;
				//Com_Printf("%s %s counting PNOISE_WEAPON %d\n", __func__, botlib_noises.owner[i]->client->pers.netname, botlib_noises.weapon_time[i]);
			}

			if (botlib_noises.impact_time[i] > 0)
				botlib_noises.impact_time[i]--;
		}
	}
#endif
	//rekkie -- DEV_1 -- e

	//FIREBLADE
	if (teamplay->value)
	{
		if (matchmode->value && team_game_going)
			level.matchTime += FRAMETIME;

		if (!FRAMESYNC)
			return;

		if (CheckTeamRules())
			return;
	}
	else				/* not teamplay */
	{
		if (!FRAMESYNC)
			return;

		if (CheckTimelimit())
			return;

		if (vCheckVote()) {
			EndDMLevel();
			return;
		}
	}

	if (fraglimit->value > 0)
	{
		for (i = 0; i < game.maxclients; i++)
		{
			cl = game.clients + i;
			if (!g_edicts[i + 1].inuse)
				continue;
			if (cl->resp.score >= fraglimit->value)
			{
				gi.bprintf (PRINT_HIGH, "Fraglimit hit.\n");
				IRC_printf (IRC_T_GAME, "Fraglimit hit.");
				Portal_SetExitReason ("fraglimit");
				if (ctf->value || esp->value)
					ResetPlayers ();
				EndDMLevel ();
				return;
			}
		}
	}

	if( _numclients() )
		level.emptyTime = 0.f;
	else
	{
		level.emptyTime += FRAMETIME;

		// If the server is empty for empty_rotate minutes, rotate the map.
		if( empty_rotate->value && (level.emptyTime >= (empty_rotate->value * 60.f)) )
		{
			level.emptyTime = 0.f;

			// Optional empty_exec to revert to default settings, such as after configvote.
			// If you only want this to happen once, the file you exec should clear this cvar.
			if( empty_exec->string && empty_exec->string[0] )
			{
				char buf[ 1000 ] = "";
				Q_snprintf( buf, sizeof(buf), "exec \"%s\"\n", empty_exec->string );
				gi.AddCommandString( buf );
			}

			EndDMLevel();
			return;
		}
	}
}


/*
  =============
  ExitLevel
  =============
*/
void ExitLevel (void)
{
	int i;
	edict_t *ent;
	char command[256];

	BOTLIB_SaveBotsFromPreviousMap(); //rekkie -- Soft map change (timelimit, fraglimit)

	if(softquit) {
		gi.bprintf(PRINT_HIGH, "Soft quit was requested by admin. The server will now exit.\n");
		/* leave clients reconnecting just in case if the server will come back */
		for (i = 1; i <= game.maxclients; i++)
		{
			ent = getEnt (i);
			if(!ent->inuse)
				continue;

			stuffcmd (ent, "reconnect\n");
		}
		Q_snprintf (command, sizeof (command), "quit\n");
		gi.AddCommandString (command);
		level.changemap = NULL;
		level.intermission_exit = 0;
		level.intermission_framenum = 0;
		level.pauseFrames = 0;
		level.timeoutFrames = 0;
		ClientEndServerFrames ();
		return;
	}

	Q_snprintf (command, sizeof (command), "gamemap \"%s\"\n", level.changemap);
	gi.AddCommandString (command);
	level.changemap = NULL;
	level.intermission_exit = 0;
	level.intermission_framenum = 0;
	level.pauseFrames = 0;
	level.timeoutFrames = 0;
	ClientEndServerFrames ();

	// clear some things before going to next level
	if (teamplay->value)
	{
		// Save scores for carryover if enabled in matchmode
		if (mm_carryover->value && matchmode->value && !game.carryover_active)
		{
			for(i=TEAM1; i<TEAM_TOP; i++)
				game.carryover_scores[i] = teams[i].score;
			gi.dprintf("Matchmode carryover: saved scores t1=%d t2=%d t3=%d\n",
				game.carryover_scores[TEAM1],
				game.carryover_scores[TEAM2],
				game.carryover_scores[TEAM3]);
		}

		for(i=TEAM1; i<TEAM_TOP; i++)
		{
			teams[i].score = 0;
			// AQ2 TNG - Reset serverinfo score cvars too
			if (teams[i].teamscore)
				gi.cvar_forceset(teams[i].teamscore->name, "0");
		}
	}
}

// TNG Darkmatch
int day_cycle_at = 0;		// variable that keeps track where we are in the cycle (0 = normal, 1 = darker, 2 = dark, 3 = pitch black, 4 = dark, 5 = darker)
float day_next_cycle = 10.0;

void CycleLights (void)
{
	static const char brightness[] = "mmmlkjihgfedcbaaabcdefghijkl";
	char temp[2];

	if (darkmatch->value != 3 || !day_cycle->value)
		return;

	if (level.time == 10.0)
		day_next_cycle = level.time + day_cycle->value;

	if (day_next_cycle == level.time)
	{
		day_cycle_at++;
		if (day_cycle_at >= strlen(brightness))
		{
			day_cycle_at = 0;
		}
		temp[0] = brightness[day_cycle_at];
		temp[1] = 0;
		gi.configstring (game.csr.lights + 0, temp);
		day_next_cycle = level.time + day_cycle->value;
	}
}


/*
  ================
  G_RunFrame
  
  Advances the world by 0.1 seconds
  ================
*/
static void G_RunFrameInner (void);

// g_framestats 1 (default): per map, the game frame's own run time and the interval between frame starts,
// printed once as a FRAMESTATS line when the intermission begins, or at shutdown (botlab matches end there). Two clock reads a frame.
#define FS_RUN_BINS 5000	// 10 us bins up to 50 ms
#define FS_GAP_BINS 10000	// 0.1 ms bins up to 1 s
static unsigned fs_run[FS_RUN_BINS + 1], fs_gap[FS_GAP_BINS + 1];
static double fs_run_sum, fs_run_max, fs_gap_max, fs_last_start;
static unsigned fs_n, fs_run_over, fs_gap_late;
static int fs_last_frame = -1;
static qboolean fs_done;

static double fs_now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec * 1e-9;
}

static double fs_pct(const unsigned *h, int bins, unsigned n, double q, double width)
{
	unsigned want = (unsigned)(q * n), c = 0;
	for (int i = 0; i <= bins; i++)
		if ((c += h[i]) > want)
			return (i + 1) * width;
	return bins * width;
}

static void fs_print(void)
{
	const unsigned gaps = fs_n > 1 ? fs_n - 1 : 0;
	gi.dprintf("FRAMESTATS map %s frames %u budget %.1f ms | run mean %.3f p95 %.3f max %.3f ms over budget %u | "
		"interval p95 %.1f max %.1f ms late (over 1.5 budgets) %u\n", level.mapname, fs_n, FRAMETIME * 1000.0,
		fs_n ? fs_run_sum / fs_n * 1000.0 : 0.0, fs_pct(fs_run, FS_RUN_BINS, fs_n, 0.95, 0.01), fs_run_max * 1000.0, fs_run_over,
		fs_pct(fs_gap, FS_GAP_BINS, gaps, 0.95, 0.1), fs_gap_max * 1000.0, fs_gap_late);
}

static void G_FrameStatsFlush (void)
{
	if (!fs_done && fs_n)
		fs_print();
	fs_done = true;
}

void G_RunFrame (void)
{
	static cvar_t *g_framestats;
	if (!g_framestats)
		g_framestats = gi.cvar("g_framestats", "1", 0);
	if (!g_framestats->value) {
		G_RunFrameInner();
		return;
	}
	if (fs_last_frame < 0 || level.realFramenum < fs_last_frame) {
		memset(fs_run, 0, sizeof(fs_run));
		memset(fs_gap, 0, sizeof(fs_gap));
		fs_run_sum = fs_run_max = fs_gap_max = 0.0;
		fs_n = fs_run_over = fs_gap_late = 0;
		fs_done = false;
	}
	fs_last_frame = level.realFramenum;
	const double t0 = fs_now();
	G_RunFrameInner();
	const double t1 = fs_now(), run = t1 - t0, budget = FRAMETIME;
	if (fs_done)
		return;
	if (fs_n) {
		const double gap = t0 - fs_last_start;
		const int b = (int)(gap * 1e4);
		fs_gap[b < 0 ? 0 : b > FS_GAP_BINS ? FS_GAP_BINS : b]++;
		if (gap > fs_gap_max)
			fs_gap_max = gap;
		if (gap > 1.5 * budget)
			fs_gap_late++;
	}
	fs_last_start = t0;
	const int b = (int)(run * 1e5);
	fs_run[b > FS_RUN_BINS ? FS_RUN_BINS : b]++;
	fs_run_sum += run;
	if (run > fs_run_max)
		fs_run_max = run;
	if (run > budget)
		fs_run_over++;
	fs_n++;
	if (level.intermission_framenum) {
		fs_print();
		fs_done = true;
	}
}

static void G_RunFrameInner (void)
{
	int i;
	edict_t *ent;
	qboolean empty = false;

	// IRC poll
	IRC_poll ();

	// If the server is empty, don't wait at intermission.
	empty = ! _numclients();

	if( level.intermission_framenum && empty )
		level.intermission_exit = 1;

	// TODO #2: Stop demo if no active players (all spectators or empty server)
	if (use_mvd2->value && is_demo_recording) {
		int active_players = CountActivePlayers();
		if (active_players == 0) {
			gi.dprintf("No active players, stopping demo recording\n");
			StopAutoRecordDemo();
		}
	}

	// sv_matchexit quits at the end of the map instead of loading the next one
	if (Portal_MatchExitFrame())
		return;
	Portal_RunFrame();
	Portal_Scores();
	Portal_Life();
	Portal_ReportFrame();
#ifndef NO_BOTS
	if (bot_enable->value)
		BOTLIB_JumpUpFrame();
#endif

	// exit intermissions
	if (level.intermission_exit)
	{
		ExitLevel ();
		return;
	}

	// LRCON quit_on_empty logic.
	// Uses its own quit_empty_time field — sharing level.emptyTime with the
	// empty_rotate accumulator above caused the old comparison
	// `level.time - level.emptyTime > 5.0` to fire after one frame when a
	// player left a long-running server (level.time was already large but
	// emptyTime had just incremented from 0). Sentinel -1.0f means "not
	// currently empty" so we can distinguish from level.time == 0 at start.
	if (game.lrcon_config.quit_on_empty) {
		if (empty) {
			if (level.quit_empty_time < 0) {
				level.quit_empty_time = level.time;
				gi.dprintf("LRCON: Server empty, will quit in 5 seconds\n");
			} else if (level.time - level.quit_empty_time > 5.0f) {
				gi.dprintf("LRCON: Quitting server (empty for 5+ seconds)\n");
				gi.AddCommandString("quit\n");
			}
		} else {
			level.quit_empty_time = -1.0f;
		}
	}

	// TNG Darkmatch Cycle
	if(!level.pauseFrames)
	{
		int updateStatMode = (level.framenum % (80 * FRAMEDIV)) ? 0 : 1;

		CycleLights ();

		//Run pending curl requests
		#if USE_CURL
		#if AQTION_CURL
		if (sv_curl_enable->value)
			lc_once_per_gameframe();
		#endif
		#endif

		//
		// treat each object in turn
		// even the world gets a chance to think
		//
#ifndef NO_BOTS
		// bot_thinkshuffle (#377): bots take each other's place in the loop in a random order
		edict_t *botorig[MAX_CLIENTS], *botshuf[MAX_CLIENTS];
		int nbots = 0, botslot = 0;
		if (bot_thinkshuffle->value)
		{
			for (i = 1; i < globals.num_edicts && i <= game.maxclients + 1 && nbots < MAX_CLIENTS; i++)
				if (g_edicts[i].inuse && g_edicts[i].is_bot)
					botorig[nbots] = botshuf[nbots] = &g_edicts[i], nbots++;
			for (i = nbots - 1; i > 0; i--)
			{
				int j = rand() % (i + 1);
				edict_t *t = botshuf[i];
				botshuf[i] = botshuf[j];
				botshuf[j] = t;
			}
		}
#endif
		for (int n = 0; n < globals.num_edicts; n++)
		{
			i = n;
			ent = &g_edicts[n];
#ifndef NO_BOTS
			if (botslot < nbots && ent == botorig[botslot])
			{
				ent = botshuf[botslot++];
				i = ent - g_edicts;
			}
#endif
			if (!ent->inuse)
				continue;

			level.current_entity = ent;

			VectorCopy( ent->old_origin, ent->s.old_origin );

			// if the ground entity moved, make sure we are still on it
			if (ent->groundentity && ent->groundentity->linkcount != ent->groundentity_linkcount)
			{
				ent->groundentity = NULL;
			}

			if (i > 0 && i <= game.maxclients)
			{
				if (updateStatMode)
					stuffcmd(ent, "cmd_stat_mode $stat_mode\n");

				// TNG Stats End

				ClientBeginServerFrame (ent);

#ifndef NO_BOTS
				// allow bots to think
				if(!ent->is_bot)
#endif
				continue;
			}

			G_RunEntity (ent);
		}

		// see if it is time to end a deathmatch
		CheckDMRules ();
	}

	CheckNeedPass ();

	// build the playerstate_t structures for all players
	ClientEndServerFrames ();

	if (level.pauseFrames) {
		if (level.pauseFrames <= 5 * HZ) {
			if (level.pauseFrames % HZ == 0)
				CenterPrintAll( va( "Game will unpause in %i seconds!", level.pauseFrames / HZ ) );
		}
		else if (level.pauseFrames == 10 * HZ) {
			CenterPrintAll( "Game will unpause in 10 seconds!" );
		}
		else if ((level.pauseFrames % 10 * HZ) == 0) {
			gi.bprintf( PRINT_HIGH, "Game is paused for %i:%02i.\n", (level.pauseFrames / HZ) / 60, (level.pauseFrames / HZ) % 60 );
		}
		level.pauseFrames--;
	}

	if (level.timeoutFrames && !team_round_going) {
		if (level.timeoutFrames <= 5 * HZ) {
			if (level.timeoutFrames % HZ == 0)
				CenterPrintAll( va( "The match will continue in %i seconds!", level.timeoutFrames / HZ ) );
		}
		else if (level.timeoutFrames == 10 * HZ) {
			CenterPrintAll( "Prepare yourselves!\nThe match will continue in 10 seconds!" );
			timeout_requested = false;
		}
		else if ((level.timeoutFrames % (10 * HZ)) == 0) {
			gi.bprintf( PRINT_HIGH, "Match is in timeout for %i:%02i.\n", (level.timeoutFrames / HZ) / 60, (level.timeoutFrames / HZ) % 60 );
		}
		level.timeoutFrames--;
	}

	level.realFramenum++;
	if (!level.pauseFrames)
	{
		// save old_origins for next frame
		ent = &g_edicts[0];
		for(i = 0; i < globals.num_edicts; i++, ent++)
		{
			if (ent->inuse)
				VectorCopy( ent->s.origin, ent->old_origin );
		}
		level.framenum++;
		level.time = level.framenum * FRAMETIME;

		// Raptor007: So we can always use level.matchTime for timelimit / halftime.
		if( ! matchmode->value && ! empty && ! Portal_Waiting() )
			level.matchTime += FRAMETIME;

		if (level.framenum % (5 * HZ) == 0) {
			unsigned int gametime = level.matchTime;
			gi.cvar_forceset(maptime->name, va("%d:%02d", gametime / 60, gametime % 60));
		}
	}
}


//ADDED FROM 3.20 SOURCE -FB
//Commented out spectator_password stuff since we don't have that now.
/*
  =================
  CheckNeedPass
  =================
*/
void CheckNeedPass (void)
{
	int need;

	// if password or spectator_password has changed, update needpass
	// as needed
	if (password->modified /*|| spectator_password->modified */ )
	{
		password->modified = /*spectator_password->modified = */ false;

		need = 0;

		if (*password->string && Q_stricmp (password->string, "none"))
			need |= 1;
		/*
		if (*spectator_password->string && Q_stricmp(spectator_password->string, "none"))
		need |= 2;
		*/

		gi.cvar_set ("needpass", va ("%d", need));
	}
}

//FROM 3.20 END

// This doesn't work yet but I'll keep trying
edict_t *ChooseRandomPlayer(int teamNum, qboolean allowBot)
{
	int i, j;
	edict_t *ent;
	int pcount = 0;
	edict_t *plist[ MAX_CLIENTS ] = {NULL};

	// Supplied paramter must be a valid team number
	if (teamNum < TEAM1 && teamNum > TEAM3)
		return 0;
	if (teamCount == 2 && teamNum == 3) {
		// Somehow passing team 3 in a 2-team match?
		gi.dprintf("Warning: Unable to ChooseRandomPlayer for a team that doesn't exist\n");
		return 0;
	}

	for (i = 0, ent = &g_edicts[1]; i < game.maxclients; i++, ent++)
	{
		// Client must exist and be on a team, and not be a sub
		if (!ent->inuse || !ent->client || !ent->client->resp.team || ent->client->resp.subteam)
			continue;
		if (!allowBot)
			if (ent->is_bot)
				continue;
		pcount++;
		players[i] = ent;
		//gi.dprintf("%s\n", players[i]->client->pers.netname);
	}

	j = rand() % pcount;

	ent = plist[j];
	// Returns a random player
	return ent;
}
