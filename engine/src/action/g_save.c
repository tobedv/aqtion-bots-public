//-----------------------------------------------------------------------------
// g_save.c
//
// $Id: g_save.c,v 1.65 2004/04/08 23:19:51 slicerdw Exp $
//
//-----------------------------------------------------------------------------
// $Log: g_save.c,v $
// Revision 1.65  2004/04/08 23:19:51  slicerdw
// Optimized some code, added a couple of features and fixed minor bugs
//
// Revision 1.64  2004/01/18 11:25:31  igor_rock
// added flashgrenades
//
// Revision 1.63  2003/06/15 21:43:53  igor
// added IRC client
//
// Revision 1.62  2003/06/15 15:34:32  igor
// - removed the zcam code from this branch (see other branch)
// - added fixes from 2.72 (source only) version
// - resetted version number to 2.72
// - This version should be exactly like the release 2.72 - just with a few
//   more fixes (which whoever did the source only variant didn't get because
//   he didn't use the CVS as he should. Shame on him.
//
// Revision 1.61  2002/09/04 11:23:10  ra
// Added zcam to TNG and bumped version to 3.0
//
// Revision 1.60  2002/03/30 17:20:59  ra
// New cvar use_buggy_bandolier to control behavior of dropping bando and grenades
//
// Revision 1.59  2002/03/28 12:10:11  freud
// Removed unused variables (compiler warnings).
// Added cvar mm_allowlock.
//
// Revision 1.58  2002/03/28 11:46:03  freud
// stat_mode 2 and timelimit 0 did not show stats at end of round.
// Added lock/unlock.
// A fix for use_oldspawns 1, crash bug.
//
// Revision 1.57  2002/03/25 23:35:19  freud
// Ghost code, use_ghosts and more stuff..
//
// Revision 1.56  2002/03/24 22:45:54  freud
// New spawn code again, bad commit last time..
//
// Revision 1.55  2002/02/26 23:13:41  freud
// Added tgren and use_classic to serverinfo string
//
// Revision 1.54  2002/02/19 09:32:47  freud
// Removed PING PONGs from CVS, not fit for release.
//
// Revision 1.53  2002/02/18 20:21:36  freud
// Added PING PONG mechanism for timely disconnection of clients. This is
// based on a similar scheme as the scheme used by IRC. The client has
// cvar ping_timeout seconds to reply or will be disconnected.
//
// Revision 1.52  2002/02/18 18:25:51  ra
// Bumped version to 2.6, fixed ctf falling and kicking of players in ctf
// uvtime
//
// Revision 1.51  2002/02/17 20:10:09  freud
// Better naming of auto_items is auto_equip, requested by Deathwatch.
//
// Revision 1.50  2002/02/17 20:01:32  freud
// Fixed stat_mode overflows, finally.
// Added 2 new cvars:
// 	auto_join (0|1), enables auto joining teams from previous map.
// 	auto_items (0|1), enables weapon and items caching between maps.
//
// Revision 1.49  2002/01/24 02:24:56  deathwatch
// Major update to Stats code (thanks to Freud)
// new cvars:
// stats_afterround - will display the stats after a round ends or map ends
// stats_endmap - if on (1) will display the stats scoreboard when the map ends
//
// Revision 1.48  2001/12/24 18:06:05  slicerdw
// changed dynamic check for darkmatch only
//
// Revision 1.46  2001/12/23 16:30:50  ra
// 2.5 ready. New stats from Freud. HC and shotgun gibbing seperated.
//
// Revision 1.45  2001/12/09 14:02:11  slicerdw
// Added gl_clear check -> video_check_glclear cvar
//
// Revision 1.44  2001/11/27 19:09:52  igor_rock
// removed tgren, limchasecam and ir from serverinfo
// changed the cvarname of the teamscore to t1, t2 and t3 - the c variables are still team1score and so on.
//
// Revision 1.43  2001/11/08 10:05:09  igor_rock
// day/night changing smoothened
// changed default for day_cycle to 10 (because of more steps)
//
// Revision 1.42  2001/11/07 11:03:35  igor_rock
// corrected some disformatting (removed linebreak at wrong position)
//
// Revision 1.41  2001/11/04 15:18:49  ra
// Unlatch wpn_flag, itm_flag, rrot, vrot
//
// Revision 1.40  2001/10/18 12:04:44  deathwatch
// Fixed sv_crlf's default (0 == dont allow)
//
// Revision 1.39  2001/09/30 03:09:34  ra
// Removed new stats at end of rounds and created a new command to
// do the same functionality.   Command is called "time"
//
// Revision 1.38  2001/09/29 19:54:04  ra
// Made a CVAR to turn off extratimingstats
//
// Revision 1.37  2001/09/28 20:45:55  ra
// Switched punching on by default
//
// Revision 1.36  2001/09/28 13:48:34  ra
// I ran indent over the sources. All .c and .h files reindented.
//
// Revision 1.35  2001/09/28 13:44:23  slicerdw
// Several Changes / improvements
//
// Revision 1.34  2001/09/02 20:33:34  deathwatch
// Added use_classic and fixed an issue with ff_afterround, also updated version
// nr and cleaned up some commands.
//
// Updated the VC Project to output the release build correctly.
//
// Revision 1.33  2001/08/18 01:28:06  deathwatch
// Fixed some stats stuff, added darkmatch + day_cycle, cleaned up several files, restructured ClientCommand
//
// Revision 1.32  2001/08/15 14:50:48  slicerdw
// Added Flood protections to Radio & Voice, Fixed the sniper bug AGAIN
//
// Revision 1.31  2001/08/06 14:38:45  ra
// Adding UVtime for ctf
//
// Revision 1.30  2001/08/06 03:00:49  ra
// Added FF after rounds. Please someone look at the EVIL if statments for me :)
//
// Revision 1.29  2001/07/27 00:20:55  deathwatch
// Latched wp_flags and itm_flags
//
// Revision 1.28  2001/07/16 18:28:46  ra
// Changed a 40 second hard limit on mapvoting into a cvar.
//
// Revision 1.27  2001/06/28 14:36:40  deathwatch
// Updated the Credits Menu a slight bit (added Kobra)
//
// Revision 1.26  2001/06/26 18:47:30  igor_rock
// added ctf_respawn cvar
//
// Revision 1.25  2001/06/25 11:44:47  slicerdw
// New Video Check System - video_check and video_check_lockpvs no longer latched
//
// Revision 1.24  2001/06/22 16:34:05  slicerdw
// Finished Matchmode Basics, now with admins, Say command tweaked...
//
// Revision 1.23  2001/06/21 00:05:30  slicerdw
// New Video Check System done -  might need some revision but works..
//
// Revision 1.22  2001/06/20 07:29:27  igor_rock
// corrected typo
//
// Revision 1.21  2001/06/20 07:21:21  igor_rock
// added use_warnings to enable/disable time/frags left msgs
// added use_rewards to enable/disable eimpressive, excellent and accuracy msgs
// change the configfile prefix for modes to "mode_" instead "../mode-" because
// they don't have to be in the q2 dir for doewnload protection (action dir is sufficient)
// and the "-" is bad in filenames because of linux command line parameters start with "-"
//
// Revision 1.20  2001/06/19 21:26:20  igor_rock
// changed sv_crlf to be 0 as default
//
// Revision 1.19  2001/06/18 12:36:40  igor_rock
// added new irvision mode (with reddish screen and alpha blend) and corresponding
// new cvar "new_irvision" to enable the new mode
//
// Revision 1.18  2001/06/13 08:39:13  igor_rock
// changed "cvote" to "use_cvote" (like the other votecvars)
//
// Revision 1.17  2001/06/06 18:57:14  slicerdw
// Some tweaks on Ctf and related things
//
// Revision 1.14  2001/06/01 19:18:42  slicerdw
// Added Matchmode Code
//
// Revision 1.13  2001/05/31 16:58:14  igor_rock
// conflicts resolved
//
// Revision 1.12.2.5  2001/05/27 13:44:07  igor_rock
// corredted the bug with gi.cvar and ctf_dropflag (mixed paremeters)
//
// Revision 1.12.2.4  2001/05/27 13:41:57  igor_rock
// added ctf_dropflag (default: 1)
//
// Revision 1.12.2.3  2001/05/25 18:59:52  igor_rock
// Added CTF Mode completly :)
// Support for .flg files is still missing, but with "real" CTF maps like
// tq2gtd1 the ctf works fine.
// (I hope that all other modes still work, just tested DM and teamplay)
//
// Revision 1.12.2.2  2001/05/20 18:54:19  igor_rock
// added original ctf code snippets from zoid. lib compilesand runs but
// doesn't function the right way.
// Jsut committing these to have a base to return to if something wents
// awfully wrong.
//
// Revision 1.12.2.1  2001/05/20 15:17:31  igor_rock
// removed the old ctf code completly
//
// Revision 1.12  2001/05/19 19:33:19  igor_rock
// changed itm_flags and wp_flags to Non-CVAR_LATCH (so you can change them without restart
//
// Revision 1.11  2001/05/17 14:54:47  igor_rock
// added itm_flags for teamplay and ctf
//
// Revision 1.10  2001/05/16 13:26:38  slicerdw
// Too Many Userinfo Cvars( commented some) & Enabled death messages on CTF
//
// Revision 1.9  2001/05/15 15:49:14  igor_rock
// added itm_flags for deathmatch
//
// Revision 1.8  2001/05/14 21:10:16  igor_rock
// added wp_flags support (and itm_flags skeleton - doesn't disturb in the moment)
//
// Revision 1.7  2001/05/13 01:23:01  deathwatch
// Added Single Barreled Handcannon mode, made the menus and scoreboards
// look nicer and made the voice command a bit less loud.
//
// Revision 1.6  2001/05/12 21:19:51  ra
//
//
// Added punishkills.
//
// Revision 1.5  2001/05/12 20:58:22  ra
//
//
// Adding public mapvoting and kickvoting. Its controlable via cvar's mv_public
// and vk_public (both default off)
//
// Revision 1.4  2001/05/12 00:37:03  ra
//
//
// Fixing various compilerwarnings.
//
// Revision 1.3  2001/05/07 21:18:35  slicerdw
// Added Video Checking System
//
// Revision 1.2  2001/05/07 08:32:17  mort
// Basic CTF code
// No spawns etc
// Just the cvars and flag entity
//
// Revision 1.1.1.1  2001/05/06 17:29:57  igor_rock
// This is the PG Bund Edition V1.25 with all stuff laying around here...
//
//-----------------------------------------------------------------------------

#include "g_local.h"
#include "cgf_sfx_glass.h"

extern cvar_t *lrcon_config;
extern cvar_t *lrcon_claimer_name;
extern cvar_t *lrcon_claimer_ip;

void InitCommandList( void );

field_t fields[] = {
  {"classname", FOFS (classname), F_LSTRING},
  {"origin", FOFS (s.origin), F_VECTOR},
  {"model", FOFS (model), F_LSTRING},
  {"spawnflags", FOFS (spawnflags), F_INT},
  {"speed", FOFS (speed), F_FLOAT},
  {"accel", FOFS (accel), F_FLOAT},
  {"decel", FOFS (decel), F_FLOAT},
  {"target", FOFS (target), F_LSTRING},
  {"targetname", FOFS (targetname), F_LSTRING},
  {"pathtarget", FOFS (pathtarget), F_LSTRING},
  {"deathtarget", FOFS (deathtarget), F_LSTRING},
  {"killtarget", FOFS (killtarget), F_LSTRING},
  {"combattarget", FOFS (combattarget), F_LSTRING},
  {"message", FOFS (message), F_LSTRING},
  {"team", FOFS (team), F_LSTRING},
  {"wait", FOFS (wait), F_FLOAT},
  {"delay", FOFS (delay), F_FLOAT},
  {"random", FOFS (random), F_FLOAT},
  {"move_origin", FOFS (move_origin), F_VECTOR},
  {"move_angles", FOFS (move_angles), F_VECTOR},
  {"style", FOFS (style), F_INT},
  {"count", FOFS (count), F_INT},
  {"health", FOFS (health), F_INT},
  {"sounds", FOFS (sounds), F_INT},
  {"light", 0, F_IGNORE},
  {"dmg", FOFS (dmg), F_INT},
  {"angles", FOFS (s.angles), F_VECTOR},
  {"angle", FOFS (s.angles), F_ANGLEHACK},
  {"mass", FOFS (mass), F_INT},
  {"volume", FOFS (volume), F_FLOAT},
  {"attenuation", FOFS (attenuation), F_FLOAT},
  {"map", FOFS (map), F_LSTRING},
  {"botflags", FOFS (botflags), F_INT},

  // temp spawn vars -- only valid when the spawn function is called
  {"lip", STOFS (lip), F_INT, FFL_SPAWNTEMP},
  {"distance", STOFS (distance), F_INT, FFL_SPAWNTEMP},
  {"height", STOFS (height), F_INT, FFL_SPAWNTEMP},
  {"noise", STOFS (noise), F_LSTRING, FFL_SPAWNTEMP},
  {"pausetime", STOFS (pausetime), F_FLOAT, FFL_SPAWNTEMP},
  {"item", STOFS (item), F_LSTRING, FFL_SPAWNTEMP},
  {"gravity", STOFS (gravity), F_LSTRING, FFL_SPAWNTEMP},
  {"sky", STOFS (sky), F_LSTRING, FFL_SPAWNTEMP},
  {"skyrotate", STOFS (skyrotate), F_FLOAT, FFL_SPAWNTEMP},
  {"skyaxis", STOFS (skyaxis), F_VECTOR, FFL_SPAWNTEMP},
  {"minyaw", STOFS (minyaw), F_FLOAT, FFL_SPAWNTEMP},
  {"maxyaw", STOFS (maxyaw), F_FLOAT, FFL_SPAWNTEMP},
  {"minpitch", STOFS (minpitch), F_FLOAT, FFL_SPAWNTEMP},
  {"maxpitch", STOFS (maxpitch), F_FLOAT, FFL_SPAWNTEMP},
  {"nextmap", STOFS (nextmap), F_LSTRING, FFL_SPAWNTEMP},
  {NULL}  // Added NULL terminator for safety -- darksaint
};

/*
  ============
  InitGame
  
  This will be called when the dll is first loaded, which
  only happens when a new game is started or a save game
  is loaded.
  ============
*/
void InitGame( void )
{
	cvar_t *cv;

	int features = G_FEATURES;

	InitCommandList();

	Q_srand(time(NULL));
	
	IRC_init();
	gi.dprintf( "==== InitGame ====\n" );

	ReadConfigFile();
	ReadMOTDFile();
	ReadLrconConfig();

	gun_x = gi.cvar( "gun_x", "0", 0 );
	gun_y = gi.cvar( "gun_y", "0", 0 );
	gun_z = gi.cvar( "gun_z", "0", 0 );

	sv_rollspeed = gi.cvar( "sv_rollspeed", "200", 0 );
	sv_rollangle = gi.cvar( "sv_rollangle", "2", 0 );
	sv_maxvelocity = gi.cvar( "sv_maxvelocity", "2000", 0 );
	sv_gravity = gi.cvar( "sv_gravity", "800", 0 );

	dedicated = gi.cvar( "dedicated", "0", CVAR_NOSET );
	steamid = gi.cvar( "steamid", "0", CVAR_NOSET );

	sv_cheats = gi.cvar( "cheats", "0", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT | CVAR_LATCH );
	gi.cvar( "gamename", GAMEVERSION, CVAR_SERVERINFO | CVAR_SERVERINFO_EXT | CVAR_NOSET ); 	// Removed it from Serverinfo, we already have game and gamedir
	gi.cvar( "gamedate", __DATE__, CVAR_SERVERINFO | CVAR_SERVERINFO_EXT | CVAR_NOSET );
	actionversion = gi.cvar( "actionversion", "TNG " VERSION, CVAR_SERVERINFO | CVAR_SERVERINFO_EXT | CVAR_NOSET );
	gi.cvar_set( "actionversion", "TNG " VERSION );

	net_port = gi.cvar( "net_port", "27910", CVAR_NOSET );

	maxclients = gi.cvar( "maxclients", "8", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT | CVAR_LATCH );
	maxentities = gi.cvar( "maxentities", "1024", CVAR_LATCH );

	deathmatch = gi.cvar( "deathmatch", "1", CVAR_LATCH );
	if (!deathmatch->value) {
		gi.dprintf( "Turning deathmatch on.\n" );
		gi.cvar_forceset( "deathmatch", "1" );
	}
	coop = gi.cvar( "coop", "0", CVAR_LATCH | CVAR_SERVERINFO_EXT);
	// if (cv->value) {
	// 	gi.dprintf( "Turning coop off.\n" );
	// 	gi.cvar_forceset( "coop", "0" );
	// }

	dmflags = gi.cvar( "dmflags", "0", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT );
	fraglimit = gi.cvar( "fraglimit", "0", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT );
	timelimit = gi.cvar( "timelimit", "0", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT );
	maptime = gi.cvar("maptime", "0:00", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT | CVAR_NOSET);
	capturelimit = gi.cvar( "capturelimit", "0", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT );
	password = gi.cvar( "password", "", CVAR_USERINFO );
	filterban = gi.cvar( "filterban", "1", 0 );
	silenceban = gi.cvar( "silenceban", "1", 0); //rekkie -- silence ban
	needpass = gi.cvar( "needpass", "0", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT );
	radiolog = gi.cvar( "radiolog", "0", 0 );
	teamplay = gi.cvar( "teamplay", "0", /*CVAR_SERVERINFO | CVAR_SERVERINFO_EXT | */  CVAR_LATCH | CVAR_SERVERINFO_EXT); //Removed in favor of 'gm' (gamemode)
	motd_time = gi.cvar( "motd_time", "2", 0 );
	hostname = gi.cvar( "hostname", "unnamed", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT );
	strtwpn = gi.cvar( "dmweapon", MK23_NAME, 0 );
	actionmaps = gi.cvar( "actionmaps", "1", 0 );
	if (actionmaps->value && num_maps < 1)
	{
		gi.dprintf( "No maps were read from the config file, \"actionmaps\" won't be used.\n" );
		gi.cvar_forceset( "actionmaps", "0" );
	}
	nohud = gi.cvar( "nohud", "0", CVAR_LATCH );
	hud_team_icon = gi.cvar( "hud_team_icon", "0", 0 );
	hud_items_cycle = gi.cvar( "hud_items_cycle", "20", 0 );
	roundlimit = gi.cvar( "roundlimit", "0", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT );
	limchasecam = gi.cvar( "limchasecam", "0", CVAR_LATCH | CVAR_SERVERINFO_EXT);
	skipmotd = gi.cvar( "skipmotd", "0", 0 );
	roundtimelimit = gi.cvar( "roundtimelimit", "0", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT );
	maxteamkills = gi.cvar( "maxteamkills", "0", 0 );
	twbanrounds = gi.cvar( "twbanrounds", "2", 0 );
	tkbanrounds = gi.cvar( "tkbanrounds", "2", 0 );
	noscore = gi.cvar( "noscore", "0", CVAR_LATCH );	// Was serverinfo
	hud_noscore = gi.cvar( "hud_noscore", "0", CVAR_LATCH ); // Hide score from HUD in teamplay.
	use_newscore = gi.cvar( "use_newscore", "0", 0 );
	scoreboard = gi.cvar( "scoreboard", "", 0 );
	use_voice = gi.cvar( "use_voice", "1", 0 );	//slicer
	ppl_idletime = gi.cvar( "ppl_idletime", "15", 0 );
	use_buggy_bandolier = gi.cvar( "use_buggy_bandolier", "0", 0 );
	use_tourney = gi.cvar( "use_tourney", "0", /*CVAR_SERVERINFO | CVAR_SERVERINFO_EXT | */ CVAR_LATCH | CVAR_SERVERINFO_EXT ); //Removed in favor of 'gm' (gamemode)
	use_3teams = gi.cvar( "use_3teams", "0", /*CVAR_SERVERINFO | CVAR_SERVERINFO_EXT | */ CVAR_LATCH | CVAR_SERVERINFO_EXT); //Removed in favor of 'gmf' (gamemodeflags)
	use_randoms = gi.cvar( "use_randoms", "0", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT | CVAR_LATCH | CVAR_SERVERINFO_EXT); // Random weapons and items mode
	use_kickvote = gi.cvar( "use_kickvote", "1", 0 );	//slicer
	use_mapvote = gi.cvar( "use_mapvote", "1", 0 );	//slicer
	use_scramblevote = gi.cvar( "use_scramblevote", "1", 0 );	//slicer
	ctf = gi.cvar( "ctf", "0", /*CVAR_SERVERINFO | CVAR_SERVERINFO_EXT | */ CVAR_LATCH | CVAR_SERVERINFO_EXT);  //Removed in favor of 'gm' (gamemode)
	ctf_forcejoin = gi.cvar( "ctf_forcejoin", "", 0 );
	ctf_mode = gi.cvar( "ctf_mode", "0", CVAR_LATCH | CVAR_SERVERINFO_EXT); // Repurposed in 2025 -- now toggles between CTF and CTB modes. Rewards now handled via `ctf_rewards` cvar
	ctf_dropflag = gi.cvar( "ctf_dropflag", "1", 0 );
	ctf_respawn = gi.cvar( "ctf_respawn", "4", 0 );
	ctf_model = gi.cvar( "ctf_model", "male", CVAR_LATCH );
	ctf_dyn_respawn = gi.cvar( "ctf_dyn_respawn", "0", 0 );
	medkit_drop = gi.cvar( "medkit_drop", "0", 0 );
	medkit_time = gi.cvar( "medkit_time", "30", 0 );
	medkit_instant = gi.cvar( "medkit_instant", "0", 0 );
	medkit_max = gi.cvar( "medkit_max", "3", 0 );
	medkit_value = gi.cvar( "medkit_value", "25", 0 );
	dom = gi.cvar( "dom", "0", /*CVAR_SERVERINFO | CVAR_SERVERINFO_EXT | */ CVAR_LATCH | CVAR_SERVERINFO_EXT); //Removed in favor of 'gmf' (gamemodeflags)
	use_grapple = gi.cvar( "use_grapple", "0", CVAR_SERVERINFO_EXT );
	mv_public = gi.cvar( "mv_public", "0", 0 );	//slicer 
	vk_public = gi.cvar( "vk_public", "0", 0 );	//slicer
	punishkills = gi.cvar( "punishkills", "1", 0 );	//slicer
	mapvote_waittime = gi.cvar( "mapvote_waittime", "8", 0 );
	ff_afterround = gi.cvar( "ff_afterround", "1", 0 );
	uvtime = gi.cvar( "uvtime", "40", 0 );
	sv_gib = gi.cvar( "sv_gib", "1", 0 );
	sv_crlf = gi.cvar( "sv_crlf", "0", CVAR_LATCH ); // 0 == DONT ALLOW IT
	vrot = gi.cvar( "vrot", "0", 0 );
	rrot = gi.cvar( "rrot", "0", 0 );
	empty_rotate = gi.cvar( "empty_rotate", "0", 0 );
	sv_matchexit = gi.cvar( "sv_matchexit", "0", 0 );
	sv_portalstate = gi.cvar( "sv_portalstate", "0", 0 );
	sv_portalwait = gi.cvar( "sv_portalwait", "0", 0 );
	sv_reporthint = gi.cvar( "sv_reporthint", "0", 0 );
	empty_exec = gi.cvar( "empty_exec", "", 0 );
	llsound = gi.cvar( "llsound", "1", CVAR_SERVERINFO_EXT );
	loud_guns = gi.cvar( "loud_guns", "0", 0 );
	sync_guns = gi.cvar( "sync_guns", "1", 0 );
	silentwalk = gi.cvar( "silentwalk", "0", 0 );
	slopefix = gi.cvar( "slopefix", "1", 0 );
	use_cvote = gi.cvar( "use_cvote", "0", 0 );	// Removed it from Serverinfo
	new_irvision = gi.cvar( "new_irvision", "0", 0 );
	use_rewards = gi.cvar( "use_rewards", "1", 0 );
	use_warnings = gi.cvar( "use_warnings", "1", 0 );
	check_time = gi.cvar( "check_time", "3", 0 );
	video_check = gi.cvar( "video_check", "0", 0 );
	video_max_3dfx = gi.cvar( "video_max_3dfx", "1.5", 0 );
	video_max_3dfxam = gi.cvar( "video_max_3dfxam", "1.5", 0 );
	video_max_opengl = gi.cvar( "video_max_opengl", "3.0", 0 );
	video_force_restart = gi.cvar( "video_force_restart", "0", CVAR_LATCH );
	video_check_lockpvs = gi.cvar( "video_check_lockpvs", "0", 0 );
	video_check_glclear = gi.cvar( "video_check_glclear", "0", 0 );
	video_checktime = gi.cvar( "video_checktime", "15", 0 );
	hc_single = gi.cvar( "hc_single", "1", CVAR_LATCH | CVAR_SERVERINFO_EXT );	//default ON
	hc_boost = gi.cvar("hc_boost", "0", CVAR_LATCH | CVAR_SERVERINFO_EXT); //rekkie -- allow HC to 'boost' the player
	hc_boost_percent = gi.cvar("hc_boost_percent", "100", 0); //rekkie -- allow HC to 'boost' the player
	hc_silencer = gi.cvar("hc_silencer", "0", 0); //rekkie -- allow HC to 'boost' the player
	wp_flags = gi.cvar( "wp_flags", WPF_DEFAULT_STR, 0 );
	itm_flags = gi.cvar( "itm_flags", ITF_DEFAULT_STR, 0 );
	matchmode = gi.cvar( "matchmode", "0", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT | CVAR_LATCH );
	hearall = gi.cvar( "hearall", "0", 0 );	// used in matchmode
	deadtalk = gi.cvar( "deadtalk", "0", 0 );
	force_skin = gi.cvar( "force_skin", "", 0 );

	teamdm = gi.cvar( "teamdm", "0", CVAR_LATCH | CVAR_SERVERINFO_EXT );
	teamdm_respawn = gi.cvar( "teamdm_respawn", "2", 0 );

	respawn_effect = gi.cvar( "respawn_effect", "0", 0 );

	item_respawnmode = gi.cvar( "item_respawnmode", "0", CVAR_LATCH );
	item_respawn = gi.cvar( "item_respawn", "59", 0 );
	weapon_respawn = gi.cvar( "weapon_respawn", "74", 0 );
	ammo_respawn = gi.cvar( "ammo_respawn", "30", 0 );

	wave_time = gi.cvar( "wave_time", "5", 0 );

	mm_forceteamtalk = gi.cvar( "mm_forceteamtalk", "0", 0 );
	mm_adminpwd = gi.cvar( "mm_adminpwd", "0", 0 );
	mm_allowlock = gi.cvar( "mm_allowlock", "1", CVAR_LATCH );
	mm_pausecount = gi.cvar( "mm_allowcount", "3", CVAR_LATCH );
	mm_pausetime = gi.cvar( "mm_pausetime", "2", CVAR_LATCH );
	mm_timeoutcount = gi.cvar( "mm_timeoutcount", "2", CVAR_LATCH ); // 2 timeouts per team per match
	mm_timeouttime = gi.cvar( "mm_timeouttime", "60", CVAR_LATCH ); // 60 seconds
	use_forfeit = gi.cvar( "use_forfeit", "0", 0 ); // Enable forfeit command
	forfeit_abandon_time = gi.cvar( "forfeit_abandon_time", "60", 0 ); // Abandon timer in seconds

	teams[TEAM1].teamscore = gi.cvar("t1", "0", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT | CVAR_NOSET);
	teams[TEAM2].teamscore = gi.cvar("t2", "0", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT | CVAR_NOSET);
	teams[TEAM3].teamscore = gi.cvar("t3", "0", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT | CVAR_NOSET);
	stats_endmap = gi.cvar( "stats_endmap", "1", 0 );
	stats_afterround = gi.cvar( "stats_afterround", "0", 0 );

	auto_join = gi.cvar( "auto_join", "0", 0 );
	auto_equip = gi.cvar( "auto_equip", "0", 0 );
	auto_menu = gi.cvar( "auto_menu", "0", 0 );
	eventeams = gi.cvar( "eventeams", "0", CVAR_SERVERINFO_EXT );
	use_balancer = gi.cvar( "use_balancer", "0", CVAR_SERVERINFO_EXT );
	dm_choose = gi.cvar( "dm_choose", "0", CVAR_LATCH | CVAR_SERVERINFO_EXT );
	dm_shield = gi.cvar( "dm_shield", "0", CVAR_SERVERINFO_EXT );
	tourney_lca = gi.cvar( "tourney_lca", "0", 0 );
	use_punch = gi.cvar( "use_punch", "1", CVAR_SERVERINFO_EXT);

	//TNG:Freud - new spawning system
	use_oldspawns = gi.cvar( "use_oldspawns", "0", CVAR_LATCH );
	//TNG:Freud - ghosts
	use_ghosts = gi.cvar( "use_ghosts", "0", CVAR_LATCH | CVAR_SERVERINFO_EXT);

	radio_max = gi.cvar( "radio_max", "3", 0 );
	radio_time = gi.cvar( "radio_time", "2", 0 );
	radio_ban = gi.cvar( "radio_ban", "15", 0 );
	//SLIC2
	radio_repeat_time = gi.cvar( "radio_repeat_time", "1", 0 );
	radio_repeat = gi.cvar( "radio_repeat", "2", 0 );
	unique_weapons = gi.cvar( "weapons", "1", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT | CVAR_LATCH ); // zucc changed teamplay to 1
	unique_items = gi.cvar( "items", "1", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT | CVAR_LATCH );
	ir = gi.cvar( "ir", "1", 0 );
	knifelimit = gi.cvar( "knifelimit", "40", 0 );
	allweapon = gi.cvar( "allweapon", "0", CVAR_SERVERINFO_EXT ); 	// Removed it from Serverinfo
	allitem = gi.cvar( "allitem", "0", CVAR_SERVERINFO_EXT); 	// Removed it from Serverinfo
	allow_hoarding = gi.cvar( "allow_hoarding", "0", CVAR_LATCH );
	tgren = gi.cvar( "tgren", "0", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT );
	//SLIC2
	/*flashgren = gi.cvar ("flashgren", "1", 0);
	flashradius = gi.cvar ("flashradius", "300", 0);
	flashtime = gi.cvar ("flashtime", "100", 0);*/
	//SLIC2
	sv_shelloff = gi.cvar( "shelloff", "1", 0 );
	shelllimit = gi.cvar( "shelllimit", "30", 0 );
	shelllife = gi.cvar( "shelllife", "1.2", 0 );
	bholelimit = gi.cvar( "bholelimit", "0", 0 );
	splatlimit = gi.cvar( "splatlimit", "0", 0 );
	bholelife = gi.cvar( "bholelife", "20", 0 );
	splatlife = gi.cvar( "splatlife", "25", 0 );
	darkmatch = gi.cvar( "darkmatch", "0", CVAR_LATCH ); // Darkmatch
	day_cycle = gi.cvar( "day_cycle", "10", 0 ); // Darkmatch cycle time.
	use_flashlight = gi.cvar( "use_flashlight", "0", 0 );
	use_classic = gi.cvar( "use_classic", "0", 0 ); // Reset Grenade Strength to 1.52
	use_gren_bonk = gi.cvar( "use_gren_bonk", "0", CVAR_SERVERINFO_EXT ); // Grenade Bonk

	//CGF_SFX_InstallGlassSupport();	// william for CGF (glass fx)
	breakableglass = gi.cvar("breakableglass", "0", CVAR_SERVERINFO_EXT);
  	glassfragmentlimit = gi.cvar("glassfragmentlimit", "30", 0);
	//CGF_SFX_InstallGlassSupport();	// william for CGF (glass fx)

	grenade_drop = gi.cvar( "grenade_drop", "0", CVAR_SERVERINFO_EXT ); // Raptor007 - added grenade drop

	g_select_empty = gi.cvar( "g_select_empty", "0", CVAR_ARCHIVE );
	g_protocol_extensions = gi.cvar("g_protocol_extensions", "0", CVAR_LATCH | CVAR_SERVERINFO_EXT);

	run_pitch = gi.cvar( "run_pitch", "0.002", 0 );
	run_roll = gi.cvar( "run_roll", "0.005", 0 );
	bob_up = gi.cvar( "bob_up", "0.005", 0 );
	bob_pitch = gi.cvar( "bob_pitch", "0.002", 0 );
	bob_roll = gi.cvar( "bob_roll", "0.002", 0 );

	// flood control
	flood_threshold = gi.cvar( "flood_threshold", "4", 0 );

	gi.dprintf( "Reading extra server features\n" );
	cv = gi.cvar( "sv_features", NULL, 0 );
	if (cv) {
		game.serverfeatures = (int)cv->value;

		if (game.serverfeatures & GMF_CLIENTNUM) {
			gi.dprintf( "...server supports GMF_CLIENTNUM\n" );
		}

		if (game.serverfeatures & GMF_PROTOCOL_EXTENSIONS && (int)g_protocol_extensions->value) {
			features |= GMF_PROTOCOL_EXTENSIONS;
			gi.dprintf("...server supports GMF_PROTOCOL_EXTENSIONS\n ...and protocol extensions are enabled\n");
			game.csr = cs_remap_new;
		} else {
			if (game.serverfeatures & GMF_PROTOCOL_EXTENSIONS) {
				gi.dprintf("...server supports GMF_PROTOCOL_EXTENSIONS\n ...but protocol extensions are disabled\n");
			} else {
				gi.dprintf("...server does not support GMF_PROTOCOL_EXTENSIONS\n");
			}
			if ((int)g_protocol_extensions->value) {
				gi.dprintf("...g_protocol_extensions is enabled\n ...but server does not support GMF_PROTOCOL_EXTENSIONS\n");
			}
			game.csr = cs_remap_old;
		}
	}
	jump = gi.cvar ("jump", "0", /*CVAR_SERVERINFO | CVAR_SERVERINFO_EXT|*/ CVAR_LATCH | CVAR_SERVERINFO_EXT); // jumping mod -- removed from serverinfo 2022

	warmup = gi.cvar( "warmup", "0", CVAR_LATCH | CVAR_SERVERINFO_EXT );
	warmup_bots = gi.cvar( "warmup_bots", "0", CVAR_LATCH );
	round_begin = gi.cvar( "round_begin", "15", CVAR_SERVERINFO_EXT );
	spectator_hud = gi.cvar( "spectator_hud", "1", CVAR_LATCH | CVAR_SERVERINFO_EXT);

	use_mvd2 = gi.cvar( "use_mvd2", "0", CVAR_SERVERINFO_EXT );	// JBravo: q2pro MVD2 recording. 0 = off, 1 = on

	// BEGIN AQ2 ETE
	esp = gi.cvar( "esp", "0", /*CVAR_SERVERINFO | CVAR_SERVERINFO_EXT | */ CVAR_LATCH | CVAR_SERVERINFO_EXT);  //Removed in favor of 'gm' (gamemode)
	esp_atl = gi.cvar( "esp_atl", "0", 0 ); // This forces ATL mode even if ETV mode is set in the .esp file
	esp_punish = gi.cvar("esp_punish", "0", 0);
	esp_etv_halftime = gi.cvar("esp_etv_halftime", "0", CVAR_LATCH);
	if (esp->value && esp_etv_halftime->value && roundlimit->value < 4) {
		// Disabling halftime because roundlimit is not set
		disablecvar(esp_etv_halftime, "Roundlimit set too low for halftime, minimum is 4 rounds");
	}
	esp_showleader = gi.cvar("esp_showleader", "1", 0);
	esp_showtarget = gi.cvar("esp_showtarget", "1", 0);
	esp_leaderequip = gi.cvar("esp_leaderequip", "1", 0);
	esp_leaderenhance = gi.cvar("esp_leaderenhance", "0", 0);
	esp_enhancedslippers = gi.cvar("esp_enhancedslippers", "0", 0);
	esp_matchmode = gi.cvar("esp_matchmode", "0", 0);
	esp_respawn_uvtime = gi.cvar("esp_respawn_uvtime", "10", 0);
	if (esp_respawn_uvtime->value > 20) {
		gi.dprintf("esp_respawn_uvtime was set too high, setting to 20 seconds\n");
		gi.cvar_forceset("esp_respawn_uvtime", "20");
	}
	esp_debug = gi.cvar("esp_debug", "0", 0); // Set to 1 to enable debug messages for Espionage
	// END AQ2 ETE

	// 2022
	server_id = gi.cvar( "server_id", "", 0 ); 	// Removed it from Serverinfo
	stat_logs = gi.cvar( "stat_logs", "0", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT);
	if (stat_logs->value)
    {
		gi.dprintf( "stat_logs is enabled, forcing logfile_flush to 2\n" );
        gi.cvar_forceset("logfile_flush", "2");
    }
	sv_antilag = gi.cvar("sv_antilag", "1", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT);
	sv_antilag_interp = gi.cvar("sv_antilag_interp", "0", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT);
	sv_limp_highping = gi.cvar("sv_limp_highping", "70", CVAR_SERVERINFO_EXT); 	// Removed it from Serverinfo
	mapvote_next_limit = gi.cvar( "mapvote_next_limit", "0", 0);
	stat_apikey = gi.cvar("stat_apikey", "none", 0); // Never include this in serverinfo!
	stat_url = gi.cvar("stat_url", "https://apigateway.aq2world.com/api/v1/stats", 0);
	gm = gi.cvar("gm", "dm", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT);
	gmf = gi.cvar("gmf", "0", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT);
	sv_idleremove = gi.cvar("sv_idleremove", "0", CVAR_SERVERINFO_EXT);
	g_spawn_items = gi.cvar("g_spawn_items", "0", CVAR_LATCH);

	// 2023
	use_killcounts = gi.cvar("use_killcounts", "0", CVAR_SERVERINFO_EXT);
	zoom_comp = gi.cvar("zoom_comp", "1", CVAR_SERVERINFO_EXT);
	item_kit_mode = gi.cvar("item_kit_mode", "0", CVAR_LATCH | CVAR_SERVERINFO_EXT);
	gun_dualmk23_enhance = gi.cvar("gun_dualmk23_enhance", "0", CVAR_SERVERINFO_EXT);
	printrules = gi.cvar("printrules", "0", 0);
	timedmsgs = gi.cvar("timedmsgs", "0", 0);
	mm_captain_teamname = gi.cvar("mm_captain_teamname", "0", CVAR_SERVERINFO_EXT);
	sv_killgib = gi.cvar("sv_killgib", "0", CVAR_SERVERINFO_EXT);

	// 2024
	warmup_unready = gi.cvar("warmup_unready", "0", 0);
	// curl / tng_net.c
	sv_curl_enable = gi.cvar("sv_curl_enable", "0", 0);
	sv_discord_announce_enable = gi.cvar("sv_discord_announce_enable", "0", 0);
	sv_curl_stat_enable = gi.cvar("sv_curl_stat_enable", "0", 0);
	sv_aws_access_key = gi.cvar("sv_aws_access_key", "disabled", 0); // Never include this in serverinfo!
	sv_aws_secret_key = gi.cvar("sv_aws_secret_key", "disabled", 0); // Never include this in serverinfo!
	sv_curl_discord_info_url = gi.cvar("sv_curl_discord_info_url", "disabled", 0);
	sv_curl_discord_pickup_url = gi.cvar("sv_curl_discord_pickup_url", "disabled", 0);
	server_ip = gi.cvar("server_ip", "", 0); // Never include this in serverinfo!
	server_port = gi.cvar("server_port", "", 0); // Never include this in serverinfo!
	sv_last_announce_time = gi.cvar("sv_last_announce_time", "0", 0);
	sv_last_announce_interval = gi.cvar("sv_last_announce_interval", "1800", 0);
	server_announce_url = gi.cvar("server_announce_url", "disabled", 0);
	msgflags = gi.cvar("msgflags", "0", 0);
	use_pickup = gi.cvar("use_pickup", "0", 0);

	training = gi.cvar("training_mode", "0", CVAR_LATCH | CVAR_SERVERINFO_EXT);
	if (training->value){
		gi.cvar_forceset("item_respawnmode", "1");
		gi.cvar_forceset("items", "2");
		gi.cvar_forceset("dmweapon", "Combat Knife");
		gi.cvar_forceset("bholelimit", "30");
	}

	/* LRCON persistence cvars */
	lrcon_config = gi.cvar("lrcon_config", "lrcon.cfg", 0);
	lrcon_claimer_name = gi.cvar("lrcon_claimer_name", "", 0);
	lrcon_claimer_ip = gi.cvar("lrcon_claimer_ip", "", 0);

	g_highscores_dir = gi.cvar("g_highscores_dir", "highscores", 0);
	g_highscores_countbots = gi.cvar("g_highscores_countbots", "0", 0);
	lca_grenade = gi.cvar("lca_grenade", "0", CVAR_SERVERINFO_EXT);
	knife_catch = gi.cvar("knife_catch", "0", CVAR_SERVERINFO_EXT);

	// 2025
	ctf_rewards = gi.cvar("ctf_rewards", "1", CVAR_SERVERINFO_EXT);
	bots = gi.cvar("bots", "0", CVAR_SERVERINFO | CVAR_SERVERINFO_EXT);

	// 2026
	use_buggy_ent_hitbox = gi.cvar("use_buggy_ent_hitbox", "1", 0);
	mm_carryover = gi.cvar("mm_carryover", "0", CVAR_LATCH);

	// new AQtion Extension cvars
#ifdef AQTION_EXTENSION
	use_newirvision = gi.cvar("use_newirvision", "1", CVAR_SERVERINFO_EXT);
	use_indicators = gi.cvar("use_indicators", "1", CVAR_SERVERINFO_EXT);
	use_xerp = gi.cvar("use_xerp", "1", CVAR_SERVERINFO_EXT);
	force_cl_xerp = gi.cvar("force_cl_xerp", "0", CVAR_SERVERINFO_EXT);
#endif

	// Discord SDK integration with Q2Pro
	cl_discord = gi.cvar("cl_discord", "0", 0);
	cl_discord_id = gi.cvar("cl_discord_id", "0", 0);
	cl_discord_discriminator = gi.cvar("cl_discord_discriminator", "0", 0);
	cl_discord_username = gi.cvar("cl_discord_username", "", 0);
	cl_discord_avatar = gi.cvar("cl_discord_avatar", "0", 0);

	TELE_Init();

#ifndef NO_BOTS
	// bots
	ltk_skill = gi.cvar( "ltk_skill", "5", 0 );
	ltk_jumpy = gi.cvar( "ltk_jumpy", "1", 0 );
	ltk_showpath = gi.cvar( "ltk_showpath", "0", 0 );
	ltk_chat = gi.cvar( "ltk_chat", "1", 0 );
	ltk_routing = gi.cvar( "ltk_routing", "0", 0 );
	ltk_botfile = gi.cvar( "ltk_botfile", "botdata", 0);
	ltk_loadbots = gi.cvar( "ltk_loadbots", "1", 0);
	//rekkie -- DEV_1 -- s
	bot_enable = gi.cvar("bot_enable", "0", CVAR_LATCH | CVAR_SERVERINFO_EXT);
	bot_skill = gi.cvar("bot_skill", "7", 0); // Skill setting for bots, range 0-10. 0 = easy, 10 = aimbot!
	bot_skill_threshold = gi.cvar("bot_skill_threshold", "0", 0); // Dynamic skill adjustment kicks in if a threshold has been hit
	bot_remember = gi.cvar("bot_remember", "15", 0); // How long (in seconds) the bot remembers an enemy after visibility has been lost
	bot_reaction = gi.cvar("bot_reaction", "0.5", 0); // How long (in seconds) until the bot reacts to an enemy in sight
	bot_humandata = gi.cvar("bot_humandata", "1", 0);
	bot_preload = gi.cvar("bot_preload", "1", 0); // 1 = golden-16 (#402, #411): load .tac and .sight at map spawn (#397). 0 = in the first bot frame (golden-15)
	bot_humangoals = gi.cvar("bot_humangoals", "1", 0);
	bot_loadouts = gi.cvar("bot_loadouts", "1", 0);
	bot_roles = gi.cvar("bot_roles", "1", 0);
	bot_ledgeassist = gi.cvar("bot_ledgeassist", "1", 0);
	bot_cleannames = gi.cvar("bot_cleannames", "1", 0); // 1 = plain nicknames without clan tags/prefixes // 1 = jump toward next path nodes that sit a little higher // 1 = pickup-style team loadouts: one sniper + M4/MP5, all kevlar // 1 = human-weighted goals + camp POIs, 0 = nav repair only // 1 = use mined human positioning data (doc/bots-plan.md Phase 3)
	bot_aim = gi.cvar("bot_aim", "1", 0); // 1 = humanlike aim/perception/combat-move pipeline (doc/bots-spec.md), 0 = legacy
	bot_humanlook = gi.cvar("bot_humanlook", "1", 0); // 1 = out of a fight, one look decision and turns sampled from human data; water and ladder yaw go through the rate limit
	bot_vispoints = gi.cvar("bot_vispoints", "1", 0); // 1 = detect and aim at exposed body points
	bot_guardsteer = gi.cvar("bot_guardsteer", "1", 0); // 1 = fall guard tries the path's turn and slower approaches before standing still
	bot_fightledge = gi.cvar("bot_fightledge", "4", 0); // 4 = golden-5 (#284, #289). 0 = off. bits: 1 keep fighting/wiggling bots off damaging drops, 2 no jump on a ladder-down link while engaged, 4 cap the engaged run-in to a ladder descent lip (#278)
	bot_roundspread = gi.cvar("bot_roundspread", "0", 0); // 1 = hotspot water/ledge probes run a few nodes a frame before the round and are kept for the map (#395). 0 = all at round start
	bot_hotspotledge = gi.cvar("bot_hotspotledge", "1", 0); // 1 = no tactical hotspot within 96 u of a drop with no floor 400 u down
	bot_outnumbered = gi.cvar("bot_outnumbered", "8", 0); // 8 = golden-10 (#323, #336). 0 = off (golden-9). 1 = a bot whose team has fewer alive players breaks line of sight to nearby cover and holds there when it is hit, sees 2+ enemies or spots a new enemy past 500u (#296); 2 = instead: cover only if under 150u, and no closing on known enemies (seen or heard in the last 4 s, alive, within 1500u) while the other team has 2+ alive; 4 = hold only: no cover walk, the same no-closing filter, and out of sight of every enemy it stands and watches the nearest known one; 5 = 2 plus: out of sight of every enemy it stands and watches only where the last known enemy spot cannot see it (at most 7 s, then only on newer news), else short cover from that spot, and with a live mate 300-700u away it keeps from moving further off; 6 = 5 plus: after 1.5 s of a zeroed move it sidesteps across the line to the known spot (hidden side first), and all hold time is capped at 7 s (then 4 s free); 7 = 6 without any cover walk and without the hidden stand: only the no-closing filter, the mate pull, the sidestep and the hold cap; 8 = 7 but a filtered move keeps its speed: the closing part is cut and the rest renormalized, and a move that was all closing becomes a step across the line to the known spot (hidden side first) or back, at once
	bot_fightsense = gi.cvar("bot_fightsense", "0", 0); // Bits: 1 break long duels, 2 bandage in cover, 4 defer ladder starts, 8 fire first (#220)
	bot_hop = gi.cvar("bot_hop", "0", 0); // bits: 1 = hop up onto blocks and ledges on every jump link 20-110 u up (bit 2 alone: only on the links its data file proves): no blind jump, jump only when a live Pmove run of the hop variants lands on the top, else line up and slow; 2 = <bot_model_dir>/<map>.jumps: "up" lines mark the nav's jump links of a hop the drill proved (the hop above runs on them, lanes do not surcharge them), "edge" lines add NODE_JUMP links for running jumps off edges, jumped on the frame a live Pmove run lands at the landing, never walked off; 0 = off
	bot_uplinks = gi.cvar("bot_uplinks", "1", 0); // 1 = add predicted jump/double-jump up-links to human ascent tops at nav load; 2 = no blind jump on any jump link higher than a plain jump
	bot_aimrange = gi.cvar("bot_aimrange", "10", 0); // 10 = golden-3 (#264, #268). 0 = fixed angle, 1 = spray aim error scales with range, 2 = more error close, fire cone and M4 bursts tighten with range, 3 = M4 recoil pull-down toward full past 600u (full at 900u), 4 = 3 + spray yaw error shrinks past 900u (x0.5 from 1600u), 5 = 4 + spray pitch error shrinks past 1200u (x0.5 from 1800u) and the M4 pull-down leads the coming shot, 6 = 5 with the lead only past 600u, pitch floor x0.6, and at 220-600u a per-burst crouch roll at human rates with walk-speed strafing, 8 = 6 + spray aim lags 0.05 s of the target's angular speed under 400u (fading out by 600u), 9 = 8 with 0.08 s (cap 15 deg) under 220u, 1500u+ spray error x0.6 yaw x0.7 pitch, fewer forward rushes under 220u, 10 = 9 with the 0.08 s lag blending out to 400u
	bot_bandage = gi.cvar("bot_bandage", "0", 0); // bits: 1 = bandaging as people do it (maintenance.md): per hit the bot draws the seconds it waits from the last hit and out of an enemy's view from the human distributions (leg hits apart), bandages once both have passed and it is out of the last enemy's line, with no omniscient distance check; about to bleed out it skips the wait but still gets out of every line first, under 7 hp it bandages at once; 2 = with 1, a rifle carrier with leg damage bandages as soon as it is out of view and line (no wait from the hit, the shorter half of the out-of-view wait). 0 = off (v1)
	bot_aimshape = gi.cvar("bot_aimshape", "0", 0); // bits: 1 = the M4 climb is pulled down in full for the coming shot at every range and in step with it (added after the view spring), the vertical miss the part pull-down left goes sideways; 2 = sustained-fire pitch wander at half size without its downward drift, three times its variance goes to the yaw wander; 4 = after a target's sideways reversal the aim keeps the old motion for a human pursuit latency (0.15 s) before it follows. The sideways transfer and bit 4 act in full under 600u and fade out by 900u. 0 = off (v1)
	bot_countdown = gi.cvar("bot_countdown", "0", 0); // bits: 1 = while falls do no damage (LIGHTS-CAMERA-ACTION, spawn shield) a route may take a drop of any height at plain distance cost, no fall surcharge and no lane hard cost, when the bot reaches it and lands with 0.5 s to spare (at 260 u/s and the drop's fall time), not into water, slime or lava and not onto a dead end; 2 = lane routes (bot_lanes 8) do not count such a drop as a hard link, and a lane waypoint beside a drop (not water) is not skipped while the bot gets there 1 s before the shield ends; 4 = drop links where people drop in the countdown (<bot_model_dir>/<map>.cddrop), added at nav load when a walk off the edge reaches the landing, used only as such free drops (needs 1), and a route with one still ahead when falls hurt again is planned afresh; 8 = with 4, once a round in the countdown a model bot draws one of those drops it can reach and land from in time, at people's rate there (share x players / players who could reach it), and routes to its landing while the lane waits; 16 = a bot on its lane (bot_lanes) whose next waypoint lies 96 u+ below runs that leg straight off the edge, the way the person did, while falls are free, when the straight line holds: clear walk to the edge, a dry landing off hurt triggers near a nav node at the waypoint's height, landing 0.4 s before the free falls end at the bot's speed; ledge assist and link progress stay out of that leg (the fall guard still checks its landing time); 32 = in the countdown a bot on its lane leaves the spawn at its first sample and runs without the persona pace cap; 4096 = up to 4 route requests a frame in the countdown (else 1), so every bot's first lane route goes out in the first samples; 8192 = with 2048, the drops go by persona: <bot_model_dir>/cddial.txt gives each persona id its player's countdown drop rate against the average; 2048 = (with 16 and 64) people's countdown drops by spawn spot (<bot_model_dir>/<map>.cdx): at the team's lane draw a drop goes to the bots nearest it at people's rate there and runs as a lane leg (route to its run-up, the leg tests, then the lane from the waypoint nearest the landing); 16384 = (with 16 and 64 or 2048) from further than 480 u or another level, the run to a countdown drop's run-up point (or a lane's takeoff) goes straight when the straight line holds on the ground step by step and lands in time, instead of the nav route; 32768 = with 2048, a drop given up (late, at the edge, stalled, abandoned) puts the bot back on the lane it drew, at the waypoint for that second, not the lane switched to for the drop; 65536 = a stand or crouch drop of less than 96 u is no hard link for lane and post routes (hazel's spawn left by a 40 u stand drop stood bots still until ACTION); 131072 = (with 16) in the countdown a bot on its lane runs straight at its waypoint, hops and all, while the straight line on the ground holds (tested every other sample). 0 = off
	bot_aimlog = gi.cvar("bot_aimlog", "0", 0); // 1 = one AIMSHOT console line per bot M4 shot (diagnostic)
	extern cvar_t *bot_pickup_air;
	bot_pickup_air = gi.cvar("bot_pickup_air", "0", 0); // 1 on, 2 observe, 3 on with diagnostics
	bot_strafejump = gi.cvar("bot_strafejump", "1", 0); // 0 off, 1 skill-scaled strafe-jump chains
	bot_hopfree = gi.cvar("bot_hopfree", "0", 0); // 1 = strafe-jump chains in live play whenever no enemy is in sight
	bot_nocrouch = gi.cvar("bot_nocrouch", "0", 0); // 1 = no forced crouch for spray weapons at range
	bot_fastrecover = gi.cvar("bot_fastrecover", "0", 0); // 1 = stall recovery before the 1 s stop threshold, no empty input frame on a goal change
	bot_platescape = gi.cvar("bot_platescape", "1", 0); // 1 = a grounded bot off the graph for 1 s crawls/walks a trace-checked line to a node it can reach on foot or by a safe drop (tokyo spawn box)
	bot_stalllog = gi.cvar("bot_stalllog", "0", 0); // 1 = log a cause for each MOVE-state stall
	bot_goalpick_bound = gi.cvar("bot_goalpick_bound", "1", 0); // 1 = the goal picker's last-resort random route stops at the first route found and keeps it
	bot_pick_stats = gi.cvar("bot_pick_stats", "0", 0); // 1 = time every goal pick, by step, in the console
	bot_intent = gi.cvar("bot_intent", "0", 0); // 1 = the decision seam, rule director (botlib_intent.c)
	bot_model = gi.cvar("bot_model", "0", 0); // 1 = with bot_intent, the learned director when bots/model/<map>.bm loads at map start (botlib_modeldir.c)
	bot_model_stats = gi.cvar("bot_model_stats", "0", 0); // 1 = time the model per tick, BOTLIB_MODEL STATS in the console
	bot_model_trace = gi.cvar("bot_model_trace", "", 0); // a file: per bot per 0.1 s, what the model said and what became of it
	bot_model_dir = gi.cvar("bot_model_dir", "", 0); // where <map>.bm is, when not in bots/model
	bot_model_dir_b = gi.cvar("bot_model_dir_b", "", 0); // team 2 loads <map>.bm from here instead (head-to-head); "" = one model for all
	bot_model_link = gi.cvar("bot_model_link", "1", 0); // 1 = a model route finishes the link the bot is on
	bot_model_onward = gi.cvar("bot_model_onward", "1", 0); // 1 = a goal that runs out goes on to the model's next zone
	bot_model_chain = gi.cvar("bot_model_chain", "1", 0); // 1 = a hop chain the model started runs its course
	bot_intent_sink = gi.cvar("bot_intent_sink", "1", 0); // 1 = under the seam, a bot with no goal and no way out of its node walks to a node with one
	bot_model_leg = gi.cvar("bot_model_leg", "1", 0); // 1 = a model route goes on to the model's next zone
	bot_model_route = gi.cvar("bot_model_route", "1", 0); // 1 = the model picks routes; 0 = only speed, hops and stops, the goal chain routes
	bot_model_goal5 = gi.cvar("bot_model_goal5", "0", 0); // bits: 1 = the v2 goal5 head picks the zone the model's legs go on to, for 5 s; 2 = the contact head instead, after 3 s without a sighting
	bot_mate_gap = gi.cvar("bot_mate_gap", "1", 0); // 1 = rc-4 (2026-11-20). bits: 1 model path keeps personal space from live mates outside fights (#37)
	bot_mate_gap_u = gi.cvar("bot_mate_gap_u", "224", 0); // 224 = rc-4 (2026-11-20; 160 before). the gap in u for bot_mate_gap
	bot_model_spread = gi.cvar("bot_model_spread", "0", 0); // k > 0: live mates' zones and where they head weigh a model bot's next and goal5 zone down by exp(-k) each (in the countdown only where they head), no enemy in sight
	bot_model_holdfrac = gi.cvar("bot_model_holdfrac", "1", 0); // 1 = a hold is as long as humans' still time within a hold; 0 = the whole second
	bot_model_hop = gi.cvar("bot_model_hop", "7", 0); // bits, bot_model 1 only: 1 = a hop draw stands until two hops; 2 = a chain's plan runs over steps, drops and slopes; 4 = countdown chains as live ones
	bot_model_hopexec = gi.cvar("bot_model_hopexec", "0", 0); // 1 = bot_model 1 only: a hop the model asks for runs on past the route's end and through softer takeoff vetoes; the safety vetoes stay
	bot_model_style = gi.cvar("bot_model_style", "0", 0); // 1 = a persona bot's style f0..f7 fills the model's style inputs (#329)
	bot_model_dump = gi.cvar("bot_model_dump", "", 0); // a file: every row and its features as the game computed them
	bot_postkill = gi.cvar("bot_postkill", "0", 0); // 1 = bots that know of a kill keep moving when no other enemy is in sight
	bot_pathcut = gi.cvar("bot_pathcut", "1", 0); // 1 = string-pull the path: steer at the farthest directly walkable plain-move node
	bot_showpath = gi.cvar("bot_showpath", "0", 0);
	bot_maxteam = gi.cvar("bot_maxteam", "0", 0);
	bot_playercount = gi.cvar("bot_playercount", "0", CVAR_SERVERINFO_EXT);
	bot_rush = gi.cvar("bot_rush", "0", 0);
	bot_randvoice = gi.cvar("bot_randvoice", "5", 0);
	bot_randskill = gi.cvar("bot_randskill", "10", 0);
	bot_randname = gi.cvar("bot_randname", "1", 0);
	bot_chat = gi.cvar("bot_chat", "0", 0);
	bot_personality = gi.cvar("bot_personality", "0", CVAR_LATCH);
	bot_ragequit = gi.cvar("bot_ragequit", "0", 0);
	bot_countashuman = gi.cvar("bot_countashuman", "0", CVAR_SERVERINFO_EXT);
	bot_debug = gi.cvar("bot_debug", "0", 0);
	bot_count_min = gi.cvar("bot_count_min", "0", 0);
	bot_count_max = gi.cvar("bot_count_max", "0", 0);
	bot_rotate = gi.cvar("bot_rotate", "0", 0);
	bot_reportasclient = gi.cvar("bot_reportasclient", "0", CVAR_LATCH | CVAR_SERVERINFO_EXT);
	bot_reportpings = gi.cvar("bot_reportpings", "0", CVAR_SERVERINFO_EXT);
	bot_navautogen = gi.cvar("bot_navautogen", "0", 0);
	bot_navbuild = gi.cvar("bot_navbuild", "0", 0);
	bot_linklog = gi.cvar("bot_linklog", "0", 0);
	bot_linklog_node = gi.cvar("bot_linklog_node", "-1", 0);
	bot_ladderhold = gi.cvar("bot_ladderhold", "3", 0); // 3 = golden-6 (#291, #301). 1 = golden-5 (#152 only), 0 = off (#152, #292)
	bot_laddertop = gi.cvar("bot_laddertop", "0", 0);
	bot_laddertop_maps = gi.cvar("bot_laddertop_maps", "", 0);
	bot_topout = gi.cvar("bot_topout", "3", 0); // 3 = golden-5 (#284, #289). 0 = off (#122, #283)
	bot_pistolswitch = gi.cvar("bot_pistolswitch", "1", 0); // 1 = golden-8 (#313, #318): reload unless the reload would clearly lose (#308). 0 = off (golden-7)
	bot_snreload = gi.cvar("bot_snreload", "2", 0); // 2 = golden-10 (#323, #336): no SSG top-up near a fight (#309). 0 = off (golden-9); 3 = top-ups as people make them (maintenance.md): up to 4 rounds left, the quiet before it growing with the rounds left (1 s without an enemy in view for 1 round, 5 s for 4), out of the last enemy's line, not while leg-damaged or bleeding (the bandage comes first), and not again before the rifle has fired
	bot_zoomfire = gi.cvar("bot_zoomfire", "0", 0); // 1 = a rifle scoped in at 4x may shoot, 0 = only at 2x
	bot_zoomfire_b = gi.cvar("bot_zoomfire_b", "-1", 0); // team 2's, -1 = the same
	bot_dryfire = gi.cvar("bot_dryfire", "0", 0); // 1 = no trigger pull on an empty magazine with mags left; reload at once out of a fight. 2 = log DRYFIRE lines only
	bot_lipguard = gi.cvar("bot_lipguard", "11", 0); // 11 = golden-6 (#291, #301). 0 = off (#285, #286)
	bot_lcadrop = gi.cvar("bot_lcadrop", "1", 0); // 1 = golden-12 (#338, #349): the fall guard in LCA / spawn shield checks the predicted landing time against the shield, at any shield length (#334). 0 = golden-11
	bot_lcaguard = gi.cvar("bot_lcaguard", "1", 0); // 1 = golden-10 (#323, #336): fall guard runs in LCA / spawn shield when the landing would come after it (#319). 0 = off (golden-9)
	bot_spinstall = gi.cvar("bot_spinstall", "0", 0);
	bot_ladfoot = gi.cvar("bot_ladfoot", "0", 0);
	bot_ladderstall = gi.cvar("bot_ladderstall", "2", 0); // 2 = golden-15 (#389, #394). 1 = re-path off a ladder that gives no height for 2 s (#320), bit 2 on a repeat cut the rung 15 s and climb down. 0 = off (golden-14)
	bot_stopbrake = gi.cvar("bot_stopbrake", "1", 0); // 1 = golden-13 (#343, #353): brake away from the edge after a guard stop when the coast still falls (#324). 0 = off (golden-12)
	bot_perchescape = gi.cvar("bot_perchescape", "1", 0); // 1 = golden-14 (#358, #362), #357, see g_main.c. 0 = off (golden-13)
	bot_thinkshuffle = gi.cvar("bot_thinkshuffle", "1", 0); // 1 = golden-15 (#389, #394), #377, see g_main.c. 0 = edict order (golden-14)
	bot_seedonce = gi.cvar("bot_seedonce", "1", 0); // 1 = golden-16 (#402, #411): seed the RNG once, bots take client slots maxclients..1 (#401). 0 = golden-15
	bot_poilive = gi.cvar("bot_poilive", "0", 0); // 0 by default since rc-1 (#365, 2026-11-17: steadier with it off on the model path). 1 = golden-9 (#315, #330): clip LCA POI holds to 4 s after ACTION (#316). Bit 2 ends a POI hold on a new tactics goal. 0 = off (golden-8)
	bot_hitlaunch = gi.cvar("bot_hitlaunch", "1", 0); // 1 = golden-12 (#338, #349), #327, see g_main.c. 0 = off (golden-11)
	bot_ladderlip = gi.cvar("bot_ladderlip", "3", 0); // 3 = golden-9 (#315, #330); bits in g_main.c (#314). 0 = off (golden-8)
	bot_sinkexit = gi.cvar("bot_sinkexit", "0", 0); // 0 = off (golden-20). 1 = sink nodes link onto a nearby core ladder rung at nav load (#442); 3 = also the hold at the sink node before the step onto the rung
	bot_huntnav = gi.cvar("bot_huntnav", "0", 0); // bits in g_main.c: 1 = hunt route counters (T10), 2 = a line per failed hunt route. 0 = off
	bot_ledgeback = gi.cvar("bot_ledgeback", "3", 0); // 3 = golden-8 (#313, #318): a fighting bot the fall guard stops near a damaging drop steps back from it (#306), except at ladder lips (bit 2, #312). 1 = golden-7, 0 = off (golden-6)
	bot_trapspawn = gi.cvar("bot_trapspawn", "1", 0);
	bot_aimsteady = gi.cvar("bot_aimsteady", "0", 0); // read when a bot joins (#260)
	bot_fightedge = gi.cvar("bot_fightedge", "0", 0); // bits in g_main.c: 1 = cover strafe while the gun is not ready, 2 = first strafe of a fight to the cover side. 0 = off (v1)
	bot_acqframe = gi.cvar("bot_acqframe", "0", 0); // 1 = see a new target on the frame it is picked (bits in g_main.c). 0 = off (v1)
	bot_tele_blind = gi.cvar("bot_tele_blind", "0", 0); // 1 = telemetry 'blind' rows (diagnostic only). 0 = off (v1)
	bot_tele_aim = gi.cvar("bot_tele_aim", "0", 0); // 1 = telemetry 'aim' row after every gun shot: exact fire direction against the target body and the bot's aim state (diagnostic only). Bit 2 = a 'wpn' row per bot per frame (gun, rounds, mags, weapon state, fov, fire wanted / held by bot_dryfire; diagnostic only). 0 = off
	bot_tele_own = gi.cvar("bot_tele_own", "0", 0); // 1 = telemetry 'own' rows: the owner of each bot sample's view and movement (diagnostic only), 4 = the look target's source alone. 0 = off
	bot_tele_input = gi.cvar("bot_tele_input", "0", 0); // bits: 1 = telemetry 'in' row per user command of every playing person, 2 = of every bot (diagnostic only). 0 = off
	bot_tele_why = gi.cvar("bot_tele_why", "0", 0); // 1 = telemetry 'why' rows: what each bot chose and why (diagnostic only). 0 = off
	bot_tele_bot = gi.cvar("bot_tele_bot", "0", 0); // 1 = telemetry 'bot', 'ping' and 'srv' rows: where each bot is and what it does, twice a second in a round; pings; frame times (diagnostic only). 0 = off
	bot_difficulty = gi.cvar("bot_difficulty", "0", 0); // read when a bot joins (#236)
	bot_diffhard = gi.cvar("bot_diffhard", "0", 0); // 1 = bot_difficulty 3 is the stronger hard level (bot_difficulty in g_main.c). 0 = off (v1)
	bot_difficulty_b = gi.cvar("bot_difficulty_b", "-1", 0); // test only: team 2's bot_difficulty; negative or "" = bot_difficulty
	bot_diffhard_b = gi.cvar("bot_diffhard_b", "-1", 0); // test only: team 2's bot_diffhard; negative or "" = bot_diffhard
	bot_staraim = gi.cvar("bot_staraim", "0", 0); // read when a bot joins (bot_staraim in g_main.c). 0 = off (v1.7)
	bot_staraim_b = gi.cvar("bot_staraim_b", "-1", 0); // test only: team 2's bot_staraim; negative or "" = bot_staraim
	bot_view = gi.cvar("bot_view", "0", 0); // v5 view, bits: 1 = crosshair placement: with no enemy in view the look rests on where enemies appear from here (the sight bearings of the path ahead, checked in the order they open, followed cell by cell), 2 = turns sized by the human main sequence and big look changes spread out unless hit or heard, 4 = on target a human pursuit lag and wander around the target (spray weapons), 8 = keep the trigger down on the corner for a human time after losing sight (spray weapons, by ammo), 16 = VIEWDBG console lines (big turns and first-sight offset by look source), 32 = with 1, the placement looks where people look from the spot ahead (bot_view_lookdir) instead of where enemies appear. 0 = off (v1.7)
	bot_view_file = gi.cvar("bot_view_file", "", 0); // bot_view 4 and 8: per persona multipliers of the tracking lag and wander (track_m) and of the suppression burst (sup_m), "name track_m sup_m" lines read when a bot joins; "" = all 1
	bot_view_lookdir = gi.cvar("bot_view_lookdir", "", 0); // bot_view 32: directory with <map>.look, where people look from each spot with no enemy in sight (lookagg.py); "" = none
	bot_sight = gi.cvar("bot_sight", "0", 0); // v5 view before the fight, bits (with bot_view 1): 1 = the placement rests on the sight bearings of the spot the bot is at, not 0.35 s and 1 s ahead, and keeps the top one instead of rotating among them, 2 = the team's picture of the enemy (mates' sightings after a callout delay, fuzzed, and the bot's own) pulls the rest look onto the corner it implies (bot_sight_cue), 4 = with 2, the look follows the newest call about that enemy and snaps to a corner only within 12 deg, 8 = the spot an enemy was last seen at keeps the look 6 s instead of 3 (from 3 s on not behind a moving bot), 16 = holding, the placement always picks (no random bearing draws), 32 = with 1, a moving bot's placement prefers bearings near its heading (people's 46% of moving frames sideways to the view), 128 = with bot_view 16, VIEWDBG gate sight: the scorecard's first-sight offset by look source (no effect on play). 0 = off
	bot_sight_cue = gi.cvar("bot_sight_cue", "0.5", 0); // bot_sight 2: chance a rest-look decision takes the team's picture of an enemy
	bot_view_track = gi.cvar("bot_view_track", "1", 0); // bot_view 4: scale of the on-target pursuit lag and wander (1 = as in the code comment, 0 = none)
	bot_model_hunt = gi.cvar("bot_model_hunt", "49", 0); // 49 = rc-4 (2026-11-20, bits 1+16+32). bits: 1 = after the first death, the side ahead hunts the last known enemy after 5 s without a sighting (#398); 2 = a lone bot too, after 8 s; 4 = nearest live enemy's zone when nothing is known; 8 = only the 2 live mates nearest the target hunt; 16 = pincer, mates past the nearest go to different zones next to the target; 32 = walk within 512 u of the target, so contact comes with the aim settled. 0 = off
	bot_model_hunt2 = gi.cvar("bot_model_hunt2", "0", 0); // bits (findings T1-T3): 1 = with one enemy left the side ahead hunts after 1.5 s without a sighting, not 5 s; 2 = the team memory is one entry per enemy, dropped when he dies, a hunter goes to the newest; 4 = a flanker within 128 u of its flank zone goes on to the target; 8 = a lone bot hunts in a 1v1 only, after 3 s; 16 = sounds, hits from out of view and a mate's death write the memory too (a sighting under 3 s old stands); 32 = a live enemy's entry never expires (needs 2); 64 = a reached spot is marked searched for 20 s and hunters go to different unsearched zones around it (needs 2). Needs bot_model_hunt. 0 = off
	bot_persona_zones = gi.cvar("bot_persona_zones", "1", 0); // 1 = rc-4 (2026-11-20). k: favourite zones of the persona's player (#371); 0 = off
	bot_model_open = gi.cvar("bot_model_open", "0", 0); // bits: 1 = each model bot draws its opening zone from the human zones of its spawn spot (<bot_model_dir>/<map>.open); 2 = the team draws one human team-round and its bots take its zones, favourite zones first (wins over 1). 4 = with 1 or 2: route straight to the zone, no model stops on the way. 8 = contact does not end it. 16 = arriving does not end it: the zone stays the goal until the clock. Held until the bot is in the zone, has contact after ACTION (an enemy in sight within 1000 u, or a fight) or 12 s after ACTION. 0 = off
	bot_lanes = gi.cvar("bot_lanes", "0", 0); // bits: 1 = a team's model bots leave the spawn by different human lanes (<bot_model_dir>/<map>.lanes, tools/humanmodel/lanes.py), drawn without replacement by how often humans took them, waypoint to waypoint until the lane ends, contact after ACTION (an enemy in sight within 1000 u, or a fight), 10 s after ACTION or a stall; 2 = contact does not end it; 4 = with an enemy in sight the lane waits and the model moves the bot; 8 = lane routes walk round jumps, drops, ladders and water when the way round is short, skip a waypoint that still needs one, keep off waypoints beside drops or water, and a lane ended with one ahead is routed afresh; 16 = with 8, those skips do not count to the 3 that end a lane; 32 = with 8, a link dropping more than 160 u counts as hard too, and a hard skip right after another one counts even with 16; 64 = lanes by weapon (version 2 file): rifle carriers draw by rifle share, the others off sniper lanes; 128 = (version 2 file) each rifle carrier first takes a sniper lane of its spot and lanes ending within 300 u of its end are out of the draw; 256 = a LANEDBG console line per lane bot each second (debug). 0 = off
	bot_snpos = gi.cvar("bot_snpos", "0", 0); // bits, for the team sniper (rifle chosen and carried) on the model path: 1 = its next and goal zones lean to the zones human snipers use (<bot_model_dir>/<map>.snz, tools/humanmodel/snzones.py) and away from zones near live mates; 2 = it routes to a post: a human sniper zone away from its mates, drawn per round and again after a while there; 4 = with an enemy's last known spot in its line and past M4 range it does not hunt closer, it stays on its post; 8 = post routes walk round jumps, drops, ladders and water, a post still needing a jump, drop or water link is drawn again, and no post node is at a drop or water; 16 = a persona bot carrying the rifle drops its player's favourite zones (bot_persona_zones counts them over every weapon he carried, mostly the M4's places) so the sniper zones lead; 32 = posts are drawn only in the team's own half (from its spawn toward the enemy's) for the first 12 s after ACTION and up to 0.7 of the way after (human snipers stand 0.27 of the way forward at 10 s and 0.41 at 20 s, M4 carriers 0.51 and 0.54), and a post the sniper makes no way toward for 3 s is dropped for another. 0 = off
	bot_teamfill = gi.cvar("bot_teamfill", "0", 0); // N players a side in teamplay, humans plus bots (portal)
	bot_teamfill_b = gi.cvar("bot_teamfill_b", "0", 0); // with bot_teamfill: team 2 keeps this many instead, for uneven sides; 0 = the same as team 1 (portal)
	bot_countmanager = gi.cvar("bot_countmanager", "1", 0); // 0: no automatic bot adds or removals (#368)
	bot_persona = gi.cvar("bot_persona", "0", 0); // read when a bot joins (#25)
	bot_persona_file = gi.cvar("bot_persona_file", "personas.txt", 0);
	bot_persona_traits = gi.cvar("bot_persona_traits", "17", 0); // 17 = golden-14 (#358, #362): 1 duck + 16 sniper. #354 bitmask on persona bots: 1 duck 2 hold 16 sniper (4, 8 reserved); 0 = off (golden-13)
	bot_persona_snipepow = gi.cvar("bot_persona_snipepow", "2.5", 0); // 2.5 = rc-4 (2026-11-20). exponent on the persona sniper share in the team sniper draw; 1 = share-weighted (#328)
	bot_persona_snipekeep = gi.cvar("bot_persona_snipekeep", "0.97", 0); // 0.97 = rc-4 (2026-11-20). chance a new round keeps last round's team sniper (#328)
	bot_persona_pace = gi.cvar("bot_persona_pace", "1", 0); // 1 = golden-11 (#331, #342): acts only on persona bots, bot_persona 1 or 2 (#333). 0 = off (golden-10)
	bot_climb = gi.cvar("bot_climb", "26", 0); // 26 = all bits, see g_main.c (#215, #232)
	bot_nodefeet = gi.cvar("bot_nodefeet", "0", 0);
	bot_noswing = gi.cvar("bot_noswing", "0", 0);
	bot_afterend = gi.cvar("bot_afterend", "0", 0);
	bot_goalarrive = gi.cvar("bot_goalarrive", "1", 0); // (#226)
	bot_ladderback = gi.cvar("bot_ladderback", "1", 0); // (#210, #224, #232)
	bot_stuckmoving = gi.cvar("bot_stuckmoving", "1", 0); // 1 = v2 model path (#273, #288). 0 = off (#266)
	bot_uprange = gi.cvar("bot_uprange", "0", 0); // 0 = off (#233)
	bot_ladderaim = gi.cvar("bot_ladderaim", "0", 0); // 0 = off (#233)
	bot_acquire = gi.cvar("bot_acquire", "3", 0); // 0 = golden-1, 3 = golden-2 (#252)
	bot_acqrun = gi.cvar("bot_acqrun", "0", 0); // bot_acquire 2 tuning, 0 = built-in (#252)
	bot_uprole = gi.cvar("bot_uprole", "0.35", 0); // 0 = old hotspot scoring (#220, #232)
	bot_ladderexit = gi.cvar("bot_ladderexit", "15", 0); // 15 = golden-4 (#272, #279). 0 = off (#271); bits in g_main.c
	bot_laddercatch = gi.cvar("bot_laddercatch", "0", 0); // 0 = off (golden-15); 1 = slow ladder-top approach, steer onto the rung after the lip (#409)
	bot_roofnav = gi.cvar("bot_roofnav", "1", 0); // (#258)
	bot_farlink = gi.cvar("bot_farlink", "1", 0); // 1 = golden-7 (#303, #311). 0 = off (#297)
	bot_navbuild_quit = gi.cvar("bot_navbuild_quit", "0", 0);
	bot_navhull = gi.cvar("bot_navhull", "1", 0); // 1 = golden-16 (#402, #411). 0 = off (golden-15). 1 = drop hull-blocked links (flag the only routes), 2 = flag all, 3 = report (#387)
	//bot_randteamskin = gi.cvar("bot_randteamskin", "0", 0);
	gl_shaders = gi.cvar("gl_shaders", "0", 0);
	//rekkie -- DEV_1 -- e
#endif

	// Initialize libcurl capabilities if enabled
	#ifdef USE_CURL
	#if AQTION_CURL
	if (sv_curl_enable->value)
		lc_init_function();
	#endif
	#endif

	// items
	InitItems();

    // initialize all entities for this game
    game.maxentities = Q_clip(maxentities->value, (int)maxclients->value + 1, game.csr.max_edicts);
    g_edicts = gi.TagMalloc(game.maxentities * sizeof(g_edicts[0]), TAG_GAME);
    globals.edicts = g_edicts;
    globals.max_edicts = game.maxentities;

	// initialize all clients for this game
    game.maxclients = maxclients->value;
    game.clients = gi.TagMalloc(game.maxclients * sizeof(game.clients[0]), TAG_GAME);
    globals.num_edicts = game.maxclients + 1;

	CTFInit();

	//PG BUND - must be at end of gameinit:
	vInitGame();
	// setup framerate parameters

	game.framerate = BASE_FRAMERATE;
	game.frametime = BASE_FRAMETIME_1000;
	game.framediv = 1;

#ifndef NO_FPS
	if( !(game.serverfeatures & GMF_VARIABLE_FPS) )
	{
		cv = gi.cvar( "version", NULL, 0 );
		if( cv && !strncmp( cv->string, "R1Q2 ", 5 ) ) // r1q2 doesnt report fps support
			game.serverfeatures |= GMF_VARIABLE_FPS;
	}
	if( game.serverfeatures & GMF_VARIABLE_FPS )
	{
		gi.dprintf ("...server supports GMF_VARIABLE_FPS\n");
		
		cv = gi.cvar( "sv_fps", NULL, CVAR_SERVERINFO | CVAR_SERVERINFO_EXT );
		if( cv )
		{
			int framediv = (int) cv->value / BASE_FRAMERATE;
			
			Q_clip(framediv, 1, MAX_FRAMEDIV);
			
			game.framerate = framediv * BASE_FRAMERATE;
			game.frametime = BASE_FRAMETIME_1000 / framediv;
			game.framediv = framediv;
			
			gi.dprintf( "sv_fps = %d\n", (int) cv->value );
			if ((int) cv->value > 30) {
				gi.dprintf("Server FPS is %i, optimal values are 10/20/30\n", (int) cv->value);
			}
		}
		else
			gi.dprintf( "sv_fps not set\n" );
		
		gi.dprintf( "game.framerate = %d\n", game.framerate );
		gi.dprintf( "game.frametime = %f\n", game.frametime );
		gi.dprintf( "game.framediv = %d\n", game.framediv );
		gi.dprintf( "BASE_FRAMETIME_1000 = %f\n", BASE_FRAMETIME_1000 );
	}
#endif

	gi.cvar_forceset("g_features", va("%d", features));
	gi.cvar_forceset("g_view_predict", "1");
	gi.cvar_forceset("g_view_high", va("%d", STANDING_VIEWHEIGHT));
	gi.cvar_forceset("g_view_low", va("%d", CROUCHING_VIEWHEIGHT));

#ifdef AQTION_EXTENSION
	CvarSync_Set(clcvar_cl_antilag, "cl_antilag", "1");
	CvarSync_Set(clcvar_cl_indicators, "cl_indicators", "1");
	CvarSync_Set(clcvar_cl_xerp, "cl_xerp", "0");
	CvarSync_Set(clcvar_cl_spectatorhud, "cl_spectatorhud", "1");
	CvarSync_Set(clcvar_cl_spectatorkillfeed, "cl_spectatorkillfeed", "0");
#endif
}

//=========================================================

void WriteGame (const char *filename, qboolean autosave)
{
}

void ReadGame (const char *filename)
{
}

void WriteLevel (const char *filename)
{
}

void ReadLevel (const char *filename)
{
}
