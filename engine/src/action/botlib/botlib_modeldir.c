// botlib_modeldir.c -- the learned director in the game (bot_model 1, on top of bot_intent 1). The model file loads at map start
// (BOTLIB_ModelLoad, from SpawnEntities); a missing or bad file leaves the rule director running, with one line in the console.
//
// Every 0.1 s each bot's row goes through BM_Observe: position, what it knows, line of sight. Only that part reads the game. Every
// second or so one forward pass picks an intent and it stands: resampling at 10 Hz is what killed movement offline (#15). A route
// only changes when the intent disagrees with the running one, at most one bot per tick, from the node the bot is at.
// The model has no outputs for a fight, crouch or aim, so the rule director keeps those: it runs first, and the model only
// overrides speed, hop, hold and route when the bot isn't in a firefight. Nothing here allocates after the load.

#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"
#include "botlib_model.h"

#include <time.h>

#ifdef _WIN32
#include <windows.h>
static double clock_us(void)
{
	LARGE_INTEGER c, f;
	QueryPerformanceCounter(&c);
	QueryPerformanceFrequency(&f);
	return c.QuadPart * 1e6 / (double)f.QuadPart;
}
#else
static double clock_us(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}
#endif

#define MAX_BOTS 64
#define MAX_ENEMIES 16
#define MAX_TRACES 6			// per bot per 0.1 s; an enemy not reached keeps its last answer, and is first in line next time
#define FIGHT_LINGER_S 0.7f		// botlib_director.c: a moment after a burst is still the fight
#define TG_POST_R 64.f
#define TG_BACK_W 0.02f		// bot_topgoal: weight of a draw that leads back down
#define ROUTE_MIN_DIST 96.f		// a shorter displacement is no reason to change the route
#define ROUTE_KEEP_COS 0.5f		// nor is one within 60 degrees of where the route goes next
#define ONSET_MIN_SAMPLES 3		// a new sighting can cut a commitment short, after this long
#define HOPEXEC_ROUTE_END 320.f	// u to the goal: a chain this close to it takes a fresh route
#define HOP_DRAW_SAMPLES 20		// the planner needs speed, a straight stretch and its timers; the draw shouldn't lapse waiting
#define EYE 22.f				// botlib_los.c, what training saw
#define CHEST 11.f
#define STAT_BINS 512
#define STAT_BIN_US 10.0

#define LEG_VIA_MAX 8	// bit 2097152 runs people's approach through up to 8 points; the lane legs use 1, the run-up 3
typedef struct
{
	bm_bot_t bot;
	int kills_last;
	bm_decision_t d;
	qboolean has_decision;
	qboolean route_pending;		// one path search per tick across all bots: the rest wait for the next
	int hop_until;				// sample: a draw of hop stands until its chain has started, or this
	int keep_until;				// bot_hand 4: a route back was put off once, until this sample
	vec3_t route_target;
	unsigned char los[MAX_BOTS];	// enemy slot: in sight at the last look
	int los_turn;
	// bot_model_goal5: the zone the legs go on to, while it stands
	int goal_zone, goal_from, goal_until, goal_round;
	qboolean goal_place;		// bot_place 16: the place weights changed this goal5 pick, so the bot routes to it
	// bot_model_trace only
	float p_hold, p_hop, p_near, wander_speed;
	int tr_fight, tr_won, tr_routed, tr_frame_decided, tr_live, tr_t10;
	// bot_model_gap: walking to a re-spot away from a mate until this sample; the next re-spot not before gap_next
	int gap_until, gap_next, gap_round;
	// bot_model_hunt: the last decision hunts, to here
	qboolean hunt_on;
	vec3_t hunt_pos;
	int hunt_route_frame;		// bot_huntnav: the frame a hunt's route request went out
	// bot_model_hunt2: the nearest enemy in sight at the last look (client number, -1 none); the flank zone passed for the target of
	// this enemy (-1 legacy spot) in this zone and round; the flank zone the last decision goes to and its target's key; the zone the last
	// decision searches, -1 none
	int h2_vis;
	qboolean h2_passed;
	int h2_pass_enemy, h2_pass_zone, h2_pass_round;
	int h2_flank_zone, h2_flank_enemy, h2_flank_tz;
	int h2_search_zone;
	// bot_adv: this bot's own last sighting (enemy client, -1 none), and what its lost contact drew (ADV_*) until adv_until
	int adv_enemy, adv_frame, adv_round, adv_drawn, adv_pick, adv_until, adv_hp, adv_multi;	// adv_multi: the last sample two or more were in sight
	float adv_pos[3];
	qboolean adv_late, adv_route;	// adv_route: the first way of an early hunt is still to be asked for
	// bot_model_open: the opening zone held this round, while open_on
	qboolean open_on, open_far_seen, open_arrived, open_at10;
	int open_zone, open_round;
	// bot_lanes: the human lane this bot leaves the spawn by, while lane_on; lane_wp the waypoint it heads for, best the nearest it has
	// been to it since lane_gain_frame
	qboolean lane_on, lane_route;
	int lane_round, lane_spot, lane_id, lane_wp, lane_gain_frame, lane_skips, lane_nopath, lane_routed;	// lane_routed: the sample a lane route went out, -1 none since the last request
	float lane_best;
	int lane_end_frame, lane_end_why;	// the last lane's end, for the STUCK and BOTFALL lines
	int why_enemy;					// bot_tele_why: the last hunt's enemy, how old his place was, by which rule
	float why_age;
	const char *why_code;
	qboolean lane_reroute;				// bit 8: the next decision routes afresh
	int lane_said;						// bit 256: the round the place at the go was logged
	int lane_last_hard;					// bit 32: the waypoint the last hard-link skip left
	// bot_snpos: the team sniper's post zone this round, while snp_on; snp_until the sample it is drawn again
	qboolean snp_on;
	int snp_zone, snp_round, snp_until, snp_from;
	qboolean snp_route_pending;	// the pending route is the post's
	int snp_routed;				// bit 8: the sample a post route went out, -1 none since
	int snp_bad_round, snp_hard_n;	// bit 8: post zones whose route needed a hard link this round, and how many
	unsigned char snp_bad[BM_SNZ_MAX_ZONES / 8];
	// bot_countdown 8: one of people's countdown drops drawn for this round, while cd_on; cd_route: a route to its landing is due
	qboolean cd_on, cd_route;
	int cd_round, cd_from, cd_to;
// bot_countdown 16: a lane leg run straight off an edge to leg_to while falls are free (leg_on); leg_air once it left the ground
	qboolean leg_on, leg_air;
	int leg_round, leg_start;
	vec3_t leg_to;
	int snp_still_frame;		// bit 32: the sample the sniper last moved SNP_STALL_D on its way to the post
	float snp_still_pos[2];
	// bot_countdown 64: the leg runs on the ground through the lane's waypoints leg_via[leg_vi..leg_nvia-1] to its takeoff waypoint leg_k
	// first; leg_pred the free seconds the test left at the landing
	int leg_nvia, leg_vi, leg_k;
	float leg_via[LEG_VIA_MAX][3];
	float leg_pred;
	// bit 64: the lane's route goes to its drop's takeoff (leg_takeoff) while leg_head; nearest to it leg_head_best since leg_head_frame;
	// leg_skip_round: no more of that this round
	qboolean leg_head, leg_jump;	// leg_jump: bit 256, the leg jumps off the edge
	qboolean leg_flat;			// bit 131072: the leg runs on the ground straight to lane waypoint leg_flat_wp (no drop)
	int leg_flat_wp, flat_next;
	qboolean leg_cdx;			// bit 2048: the leg is a .cdx drop
	int leg_hops;				// bit 2097152: hops on its approach so far
	int cdx_replans;			// bit 2097152: legs of this drop ended on the approach and planned again
	int cdx_start;				// bit 2097152: the first point of people's approach the bot runs to straight from its spawn
	int cdx_cool;				// bit 2097152: no new leg of the drop before this sample (after one ended on the approach)
	qboolean leg_hop_duck;		// ... the last one crouched (held in the air)
	int leg_head_round, leg_head_frame, leg_skip_round;
	float leg_head_best;
	// bot_countdown 2048: one of people's countdown drops (<bot_model_dir>/<map>.cdx) drawn for this round (cdx_round); the lane goes on at
	// waypoint cdx_wp after the landing, or ends there when -1
	int cdx, cdx_round, cdx_wp, cdx_i0, cdx_rr_frame;	// cdx_i0: the first point of its approach not passed yet
	int cdx_own;		// bit 32768: the lane the bot drew before the drop's lane switch
	float rv_h[2], rv_v[2];	// LANEDBG rev: heading and speed one and two samples back
	// bot_linger 2: the model's hold run after a lane ended with no contact (start sample, cap in samples), the last sample an
	// enemy was in view (and its round), and a lift for the next decision
	int lg_run, lg_cap, lg_seen, lg_seen_round;
	qboolean lg_force, lg_lifted;
	qboolean tg_free;		// bot_topgoal: the route asked for is a free draw
	// bot_reach 2: the forced-goal trip to zone rc_zone while rc_on (round rc_round, from sample rc_start); the nearest it came and when;
	// rc_seq counts trips; the last sample's state, for the line at the trip's end
	qboolean rc_on;
	int rc_zone, rc_round, rc_start, rc_best_frame, rc_seq, rc_prev_zone;
	int rc_req, rc_req_frame, rc_fail_noreach, rc_fail_other, rc_samples, rc_onroute, rc_why[8], rc_fight;
	float rc_d0, rc_best;
} slot_t;

static bm_model_t *model;			// the bot in hand's: model_a, or model_b for a team 2 bot when bot_model_dir_b loaded one
static bm_model_t *model_a, *model_b;
// bot_model_dir_b: team 2 plays its own model (brain against brain). Every zone id a bot reads or shares stays within its team (spread, gap,
// goal5 and hunt read mates only; hunt memory holds positions), so two models with different zone tables don't mix.
static inline void use_model(const edict_t *self)
{
	model = model_b && self->client && self->client->resp.team == TEAM2 ? model_b : model_a;
}
static slot_t slots[MAX_BOTS];
static unsigned long cdd_rounds, cdd_drawn, cdd_arrived, cdd_late, cdd_inreach;	// bot_countdown 8
static FILE *dump_file;
static FILE *trace_file;
static int round_id;
static qboolean was_countdown;
static int round_action_frame = -1;
static int route_frame = -1;
static int route_frame_n;	// bot_countdown 4096: routes that went out this frame
// bot_countdown 4096: one route request goes out a frame (CPU), so at the round start the tenth bot's first lane route waits about a second
// while it walks the model's route; in the countdown, where nothing else runs, CD_ROUTES_FRAME a frame
#define CD_ROUTES_FRAME 4
static inline qboolean route_slot_free(void)
{
	if (route_frame != level.framenum)
		return true;
	return bot_countdown && ((int)bot_countdown->value & 4096) && lights_camera_action > 0 && route_frame_n < CD_ROUTES_FRAME;
}
static inline void route_slot_take(void)
{
	route_frame_n = route_frame == level.framenum ? route_frame_n + 1 : 1;
	route_frame = level.framenum;
}

static struct
{
	unsigned long picks, contact, stay, none, used, arrived;
} g5;		// bot_model_goal5 counts, this map

static void goal5_print(void)
{
	if (bot_model_goal5 && bot_model_goal5->value && model)
		gi.dprintf("BOTLIB_MODEL GOAL5: bits %g heads %d/%d picks %lu (contact %lu, stay %lu, none %lu, arrived %lu) decisions led by the goal zone %lu\n",
			bot_model_goal5->value, model->head_k[BM_H_GOAL5] > 0, model->head_k[BM_H_CONTACT] > 0, g5.picks, g5.contact, g5.stay, g5.none, g5.arrived, g5.used);
}

static struct
{
	unsigned long decisions, countdown, in_sight, alone, weighted, mates, zones, next_changed, goal_picks, goal_changed;
} spr;		// bot_model_spread counts, this map
static struct { unsigned long decisions, weighted, next_changed, rifle_skips; } pz;	// bot_persona_zones counts, this map (#371)

// bot_model_hunt (#398): after the first death of a round, the side ahead (bit 1) and lone bots (bit 2) that have gone a while without a
// sighting route to where their team last saw or heard an enemy; bit 4, with nothing known lately, to the nearest live enemy's zone;
// bit 8 caps it at the HUNT_CAP live mates nearest the target, so the rest keep their own plan instead of all converging on one spot;
// bit 16 makes it a pincer: the mate nearest the target goes straight there, each further one to a different zone next to the target's,
// those farthest from the mates nearer in first (bots after the first kill already have a mate within 96 u 3x as often as humans).
// bit 32: within HUNT_WALK_R of the target a hunter walks, no run or hop: hunters met the enemy moving and spent longer turning and settling
// their aim in view (idle share of in-view time on a hunt arrival 16% -> 18-19%).
// Measured against human pickups: bots stall 30 s+ after the first kill in 8.4% of rounds (humans 3.1%), half of them with one side ahead.
#define HUNT_AHEAD_AFTER 50		// samples without a sighting of the bot's own
#define HUNT_LONE_AFTER 80
#define HUNT_MEM_MAX 150		// a team's last sighting or shot heard is good for this long
#define HUNT_CLEAR_R 200.f		// a mate this close to it, seeing nobody, used it up
#define HUNT_ARRIVED_R 128.f
#define HUNT_CAP 2
#define HUNT_WALK_R 512.f
static struct { float pos[3]; int frame, round, src; } hunt_mem[TEAM_TOP + 1];	// src: bot_model_hunt2 only
static int hunt_alive0, hunt_alive0_round = -1;
static struct { unsigned long decisions, ahead, lone, mem, nearest, cleared, capped, flank, walked; } hst;	// bot_model_hunt counts, this map

// bot_adv (v187mind, bits, default 0 = off): what a bot does after it lost sight of an enemy while its side is ahead. Until the hunt opened
// (1.5 s with one enemy left, 5 s with more) the model's own draw picked the way, and bots turned away more than people do: one left,
// 0.5-1.5 s after the last own sighting 31% against 23%; two or more left, 1.5-5 s after 27% against 22%.
//  1 = one draw per lost contact, ADV_AFTER after the bot's own last sighting: with chance bot_adv_q + bot_adv_k x z the hunt opens at
//      once, on the enemy it lost itself; otherwise as without the switch. bot_adv_q2 instead of bot_adv_q with two or more left; never
//      with two or more in sight at once in the last second
//  2 = the same draw: with chance bot_adv_h + bot_adv_hk x zh the bot stands and keeps the angle, if it has one, for as long as people do
//  4 = what mates see or hear counts for a bot 1 s later, at the place it had then; its own sightings count at once
//  8 = a BOTADV line with every BOTMODEL report (counts only)
// bot_adv_file: "<persona id> <z> <zh>". bot_adv_late: with two or more enemies left, the chance that the hunt opens after the old wait.
// bot_adv_b (test only, default -1 = bot_adv): team 2's bits
#define ADV_AFTER 5
#define ADV_DELAY 10
#define ADV_HIST 16
#define ADV_ANGLE_R 96.f
#define ADV_MAXP 256
enum { ADV_NONE, ADV_GO, ADV_HOLD, ADV_MODEL };
static cvar_t *bot_adv, *bot_adv_b, *bot_adv_q, *bot_adv_q2, *bot_adv_k, *bot_adv_h, *bot_adv_hk, *bot_adv_late, *bot_adv_file;
static struct { float pos[3]; int frame, round; } adv_hist[TEAM_TOP + 1][MAX_BOTS][ADV_HIST];
static float adv_z[ADV_MAXP + 1][2];
static char adv_for[MAX_OSPATH + 2];
static int adv_rows;
static struct { unsigned long draws, go, hold, no_angle, two, model, seen, hold_time, hold_hit, hold_over, late_shut, hunts; } ast;

// bot_model_hunt2 (findings T1-T3): the last-seen spot of a live enemy stays within 600-800 u of him for 30 s+, so no prediction
#define HUNT2_AHEAD1_AFTER 15
#define HUNT2_LONE1_AFTER 30
#define HUNT2_SIGHT_KEEP 30		// a sighting this fresh is not overwritten by a sound, a hit or a mate's death
#define HUNT2_SEARCH_LIFE 200
#define HUNT2_MAX_ZONES 256
#define HUNT2_SEARCH_N 24
enum { H2_SIGHT, H2_SOUND = BOTLIB_HUNT_SOUND, H2_HIT = BOTLIB_HUNT_HIT, H2_DEATH = BOTLIB_HUNT_DEATH, H2_NSRC };
typedef struct { float pos[3]; int frame, round, src; } hunt2_t;
static hunt2_t hunt2_mem[TEAM_TOP + 1][MAX_BOTS];	// per team, per enemy client
static struct { int set[HUNT2_MAX_ZONES]; int round, cleared; } hunt2_search[TEAM_TOP + 1];	// sample a zone was found empty; marks older than cleared don't count
static struct
{
	unsigned long decisions, quick1, lone1, no_target, src[H2_NSRC], contacts[H2_NSRC], written[H2_NSRC], kept_sight, dropped, flank_passed, flank_on, search_marks, search_targets;
} h2st;	// bot_model_hunt2 counts, this map

static inline int hunt2_bits(void)
{
	return bot_model_hunt2 ? (int)bot_model_hunt2->value : 0;
}

// bot_model_open (T6): bots open a round the way human teams from the same spawn spot did. <map>.open (tools/humanmodel/openings.py) lists
// per spawn spot up to 500 real human team-rounds as the zones their players held 10 s after ACTION. At the countdown each team finds its
// spot (its live players' mean position, the nearest listed spot within OPEN_SPOT_R); bit 1: each bot draws a zone from the spot's pooled
// zones; bit 2: the team draws one row and its bots take its zones, a persona's favourite zones first, another row for bots left over.
// bit 16: arriving doesn't end it: the zone stays the goal until the clock (or contact), so a bot that drifts out is led back; the
// model moves and stops freely inside it. Humans hold their 10 s zones; bots that arrived early walked on into the popular ones.
// bit 8: contact doesn't end it either, only arrival or the clock. Fights are the rule director's in any case; humans open through the
// first contact (first kill at 1.3 s median) and still spread by 10 s.
// bit 4: the route goes straight to the zone's centre and the model's stops wait, instead of the zone only being where the model's 1 s legs go
// on to (as goal5): with that alone the legs still follow the net's own displacement, and bits 1 and 2 moved nothing (9 maps, 4 min).
// The zone stands in for the goal5 zone until the bot is in it, has an enemy in sight within OPEN_CONTACT_D or a fight after ACTION, or OPEN_END_T after ACTION; then the model decides as before.
#define OPEN_END_T 12.f
#define OPEN_SPOT_R 384.f		// zs count double, as the zone lookup does
#define OPEN_DRAWS 4
#define OPEN_CONTACT_D 1000.f	// botlib_model.c CONTACT_D
static bm_open_t open_tab;
static qboolean open_ok;
static unsigned open_rng;
static int open_team_round[TEAM_TOP + 1];
static struct { unsigned long team_draws, extra_draws, pool_draws, assigned, arrived, sighted, sighted_far, timed, no_spot, other_model, used, at10, in10; } ost;	// this map

static void open_print(void)
{
	if (bot_model_open && bot_model_open->value && model)
		gi.dprintf("BOTLIB_MODEL OPEN: bits %d file rows %d (spots %d%s) team draws %lu (extra %lu) bot draws %lu bots assigned %lu arrived %lu "
			"ended by sighting %lu (bots that saw one and went on %lu) ended by time %lu no spawn match %lu other model %lu decisions led %lu; in its zone at 10 s %lu of %lu\n", (int)bot_model_open->value,
			open_tab.total_rows, open_tab.n_spots, open_ok ? "" : ", not loaded", ost.team_draws, ost.extra_draws, ost.pool_draws, ost.assigned,
			ost.arrived, ost.sighted, ost.sighted_far, ost.timed, ost.no_spot, ost.other_model, ost.used, ost.in10, ost.at10);
}

// bot_lanes: a team's bots leave the spawn by different ways, the ways real human players left that spawn spot. <map>.lanes
// (tools/humanmodel/lanes.py) lists per spawn spot the lanes human paths cluster into, with how often each was taken and its waypoints
// 1 s apart from 3 s into the countdown to 8 s after ACTION. At the countdown each team finds its spot (as bot_model_open) and draws one
// lane per bot without replacement by share (a team larger than the lanes starts a second draw); bots are matched to the drawn lanes by
// the shortest total way to their first waypoints. A bot then routes waypoint to waypoint (the model's stops and 1 s legs wait) until the
// lane ends, contact after ACTION, LANE_END_T after ACTION or it stops gaining on a waypoint; then the model decides as before, from a
// place humans were at that time. The zone choice was never the cause (bot_model_open, F17): bots sent to different zones still left the
// spawn by one route, the shortest. Measured offline (wfall, 26 bot team-rounds): bots' paths fall on 2 of a spot's 6-9 human lanes for
// half their team-rounds and 30-60% are on no human lane at all; teams of human paths on lanes drawn this way are within 400 u at 5 s
// half as often as recorded teams.
// bit 1: on. bit 2: contact does not end it (only the lane's end, the clock or LANE_SKIPS skipped waypoints). bit 4: while an enemy is in
// sight the lane waits and the model moves the bot (forced runs through an enemy's view lengthened exposure locally). bit 256: LANEDBG lines.
// bit 64: lanes by weapon, see LANE_SN_MAX.
// bit 8: lane routes price hard links (jumps, drops, ladders, water: BOTLIB_NAV_LinkHard) up by LANE_HARD_COST, so they walk round
// when the way round is short; a lane route that still has one within LANE_LADDER_LOOK nodes skips that waypoint, as a ladder does,
// and a lane that ends with one ahead on its route is routed afresh by the model. Test (108 matches an arm): lanes 3 added 72
// real stuck events, 44 of them on jump links and 15 on drop links, most at sites with none without lanes (wfall 735->792, hazel
// 631->1328 and 19->1752, oyea 808->1578), during the lane's first seconds; rok's extra falls were on a drop link 3 s in.
// bit 16 (with 8): a hard-link skip does not count to LANE_SKIPS. With 8 alone 45% of lanes ended on skips and the test pair
// measure at 5 s lost the old lanes' spread (off 23.6%, lanes 3 21.7%, lanes 11 23.5%, 36 matches an arm).
// bit 32 (with 8): a link losing more than LANE_HARD_DROP of height is hard whatever its type, and a hard-link skip right after
// another one counts to LANE_SKIPS even with 16. With 16 alone (54 matches) the spread came back (5 s: 20.4%) but bots ran on
// through chains of skips into the jumps they skipped, and fell off MOVE-typed links that drop 190-330 u (cliff2, cloud2, oyea, hazel).
// bit 64: lanes by weapon (lanes file version 2: per lane the share of its human paths that carried the sniper rifle, and a hold flag).
// Lanes were weapon-blind: wfall's commonest lane from its first spawn spot (share 0.24) climbs to a high post that 82% of the people
// on it took with the rifle, and with five bots drawing without replacement an M4 bot usually got it and fought at range from there.
// Now the team's rifle carriers draw first, by share x rifle share (where people with the rifle went from this spot); the others
// draw by share x (1 - rifle share) among lanes under LANE_SN_MAX rifle share and without the hold flag; when none of those is left
// they draw by the same weight among the lanes not taken (a sniper lane people also took without the rifle), then double up on a
// fitting lane, and only a spot without any takes the old draw by share. Bots are matched to lanes within their class (LANE_WPN_COST).
// 18 matches an arm: with a doubled fitting lane before any sniper lane, airport (sniper lanes 47% of the share; people's M4s
// take them 30% of the time) doubled in 14 of 24 team draws and cliff2 in 11 of 15, and mates within 400 u at 5 s rose 20.9 -> 24.4%.
// bit 128 (version 2 file): the sniper claims the vantage point. Drawn by share x rifle share over all lanes, the rifle carrier left wfall
// by an ordinary route from four of six spawn spots a third of the time, and an M4 bot often stood on the barn roof (a playtest). Now each
// rifle carrier first draws among its spot's sniper lanes (rifle share LANE_SN_MAX+) by share x rifle share, which is where people with
// the rifle went from there (the top lane holds 28-68% of that weight on wfall, so not always the top one); that lane's end is then
// occupied: every lane of the spot ending within LANE_CLAIM_R of it is out of the draw as a drawn lane is. The others draw as bits 1-64
// say among the rest. A spot without a sniper lane left, or a team without the rifle, draws as before. A vantage lane's end is the
// sniper's bot_snpos post (lane_end).
#define LANE_SN_MAX 0.5f
#define LANE_CLAIM_R 300.f	// 3D; sniper lane ends and other lanes' ends of one spot: no gap below 800 u, 56 pairs within 300 u over 18 maps
#define LANE_WPN_COST 100000.f
#define LANE_HARD_COST 600.f
#define LANE_HARD_DROP 160.f
#define LANE_END_T 10.f
#define LANE_PASS_R 160.f
#define LANE_GAIN 48.f
#define LANE_STALL 25		// samples without getting LANE_GAIN closer (an enemy in sight stops the clock): skip that waypoint
#define LANE_NOPATH 10		// samples on a lane without a path: the waypoint has no route, skip it
#define LANE_SKIPS 3		// this many skips end the lane
#define LANE_EDGE_R 56.f		// a waypoint with a drop of LANE_EDGE_DROP this near is not walked to: bots fall where humans stand
#define LANE_EDGE_DROP 240.f	// (test pair: falls 13 -> 21 in 18 matches, most at cliff and ledge edges near lane ends, many in fights)
#define LANE_LADDER_LOOK 32	// path nodes ahead checked for a ladder: a lane is not worth a climb (hazel: 5 falls at one ladder top in 18 matches)
#define LANE_SPOT_R 384.f
#define LANE_CONTACT_D 1000.f
#define LANE_MATCH_MAX 6
static bm_lanes_t lanes_tab;
static unsigned char lane_edge[BM_LANES_MAX_SPOTS][BM_LANES_MAX][BM_LANE_PTS];	// lane_at_edge
static qboolean lanes_checked;	// bot_route 512: lanes_validate ran on this map
typedef struct
{
	signed char st, k;	// st 0 not looked at, 1 none, 2 the takeoff t of the drop from waypoint k
	float t[3];
} leg_tk_t;
static leg_tk_t leg_tk[BM_LANES_MAX_SPOTS][BM_LANES_MAX];	// bot_countdown 64: leg_takeoff
// bot_countdown 2048: people's countdown drops by spawn spot, <bot_model_dir>/<map>.cdx (spawn, takeoff, landing, share of that spot's
// player-rounds); st 0 not looked at, 1 refused (why), 2 the floor takeoff t holds
#define CDX_MAX 64
#define CDXA_PTS 64
typedef struct
{
	int spot;
	float sp[3], t0[3], land[3], share;
	signed char st, why;
	float t[3];
	int np;				// pts[0..np-1]: people's approach (0.8 s and 0.4 s before the takeoff) on its floor, then the takeoff t
	float a[2][3], pts[LEG_VIA_MAX][3];
	// bit 2097152: people's whole approach (<map>.cdxa, every 0.1 s from the ground after the spawn), simplified at prep to the points the
	// walk test holds between; appr_used: pts came from it
	int appr_n;
	float appr[CDXA_PTS][3];
	qboolean appr_used;
	// per drop (BOTCDXD): given at draws, none of the team in time, legs, landed (late), given up late / at the edge / stalled, abandoned
	unsigned short n_given, n_none, n_legs, n_landed, n_miss, n_late, n_up_late, n_up_edge, n_stalled, n_aband, n_timeout;
} cdx_t;
static cdx_t cdx_tab[CDX_MAX];
static int cdx_n;
// bot_countdown 8192: how much more or less than the average player a persona's player takes countdown drops, by persona id
// (<bot_model_dir>/cddial.txt; people repeat it: split-half Spearman 0.61, hops 0.79)
#define CDX_DIAL_MAX 128
static struct
{
	char id[32];
	float f, hop;	// hop: the player's hops against the average (4th column), for proven hop links on lane routes
} cdx_dial[CDX_DIAL_MAX];
static int cdx_dial_n;
static void cdx_load(void);
static void cdxa_load(void);
static void lanep_load(void);
static qboolean lanes_ok;
static unsigned lanes_rng;
static int lanes_team_round[TEAM_TOP + 1];
static int lanes_meas_round[2];
static struct
{
	unsigned long team_draws, no_spot, assigned, distinct, passed, skipped, finished, contact, timed, stalled, hunted, routes, lane_decisions, paused, ladders, edges, hard, rerouted;
	unsigned long p5, n5, p10, n10;
	unsigned long w_rifle, w_rifle_sn, w_other, w_other_sn, w_double, w_blind;	// bit 64 or a version 2 file: lanes by weapon
	unsigned long joint;	// bot_route 256: team draws made jointly
	unsigned long w_claim, w_claim_none, w_claim_out, w_held;	// bit 128: vantage lanes claimed, rifle carriers without one, lanes put out by a claim, ends made posts
} lst;	// this map

// bot_snpos: the team sniper's place. Human snipers first see an enemy at a median 1,280 u with their nearest mate 783 u away; bot
// snipers at 932 u and 496 u, and die seen by 2+ enemies in 41% of deaths (humans 25%): they fight at M4 range, with the pack
// On wfall human snipers spend 62% of their live time in the 13 zones they use most over everyone (lift 1.3+), bot
// snipers 35%. <map>.snz (tools/humanmodel/snzones.py) lists per zone the human snipers' share of live time and its lift.
// bit 1: the sniper's 1 s next zone and goal5 zone are weighed by lift^SNP_K, and by SNP_MATE_W for zones within SNP_MATE_R of a live mate.
// bit 2: a post: a zone drawn by sniper share among those with lift SNP_POST_LIFT+, a mate near it SNP_MATE_W, far ones less, routed to
//   straight (no model stops on the way); once there the model moves freely in it, is led back when it leaves, and after SNP_STAY
//   samples (or SNP_TRIP without getting there) another post is drawn, nearer ones first. Not while a lane runs or an enemy is in sight.
// bit 4: a hunt whose target the sniper has a line to from where it stands, past SNP_KEEP_D, is not walked into; one it has no line to
//   goes to the nearest post zone with a line to the target from SNP_KEEP_D to SNP_LINE_MAX, when there is one.
// bit 8: post routes price hard links as bot_lanes bit 8 does, one that still needs a jump, drop or water link draws another post (not
//   for a ladder), at most SNP_HARD_MAX times a round, and a post's node is not one at a drop or water (LANE_EDGE_*).

#define SNP_K 1.f
#define SNP_MATE_R 600.f
#define SNP_MATE_W 0.2f
#define SNP_POST_LIFT 1.2f
#define SNP_POST_SHARE 0.01f
#define SNP_NEAR_D 1200.f	// a post this far weighs half: bots cover about 170 u/s after ACTION, and a post is redrawn after SNP_TRIP
#define SNP_STAY 150
#define SNP_TRIP 120
#define SNP_KEEP_D 800.f
#define SNP_LINE_MAX 2200.f
#define SNP_LINE_FROM 1500.f	// a post for a hunt: this near the sniper
#define SNP_HALF 0.5f		// bit 32: posts no further toward the enemy spawn than this until SNP_UP_T (human snipers: 0.27 at 10 s)...
#define SNP_UP_T 12.f
#define SNP_UP 0.7f		// ... and this after it (0.41 at 20 s, p75 0.66: people move up once the opening is over)
#define SNP_STALL_D 48.f	// bit 32: on the way to a post, no move this far in SNP_STALL samples drops the post for another
#define SNP_STALL 30
#define SNP_HARD_MAX 3		// bit 8: hard-link redraws in a round before the sniper goes without a post for SNP_TRIP
static bm_snz_t snz_tab;
static qboolean snz_ok, snz_nodes_done;
static int snz_node[BM_SNZ_MAX_ZONES];	// a plain node inside each zone, nearest its centre; INVALID for none
static unsigned snz_rng;
static struct
{
	unsigned long decisions, weighted, posts, redraws, post_none, arrived, led_back, routes, kept_back, redirected, hunts_seen, hard, stalled;
	unsigned long samples, in_zones, mate_n;
	double mate_d;
} sst;	// this map

static inline int snpos_bits(void)
{
	return bot_snpos ? (int)bot_snpos->value : 0;
}

static inline int lanes_bits(void)
{
	return bot_lanes ? (int)bot_lanes->value : 0;
}

static void lanes_route_print(void);
static void lanes_route_reset(void);

// ---------------------------------------------------------------------------
// bot_linger (bits, default 0 = V53): bots waiting where their drawn lane ended. V53's extra still time against V51's code is
// "ready" still 10 s+ after the last sight in mid-round (campsite, wizs, countryside), with the intent layer's stop (the model's
// hold decision) holding it.
//  1 = telemetry: a "lane" decision field per bot, on / end<why> (0 reached its end, 1 contact, 2 timed, 3 stalled, 4 a hunt) /
//      none, and "lift" on the sample bit 2 lifts a hold
//  2 = after a lane ended with no contact and no enemy seen since, a hold run of the model lasts at most a length drawn from the
//      player's own first holds of a round (bot_linger_file; people hold 1 s+ in 22% of rounds, median 1.5 s), then the next
//      decision takes no hold and routes to the model's next zone at once
// bot_linger_file: "<persona id> <holds> <q10> <q25> <q50> <q75> <q90>" in seconds, "*" = everyone pooled (ids only).
// ---------------------------------------------------------------------------
#define LG_MAX_PERSONAS 256
static inline float rnd(bm_bot_t *b);
static cvar_t *bot_linger, *bot_linger_file;
static float lg_q[LG_MAX_PERSONAS + 1][5];
static qboolean lg_have[LG_MAX_PERSONAS + 1], lg_read;
static const float lg_pop[5] = { 1.0f, 1.1f, 1.5f, 2.6f, 5.0f };
static struct { unsigned long runs, lifts, own; } lgst;

static inline int linger_bits(void)
{
	if (!bot_linger)
	{
		bot_linger = gi.cvar("bot_linger", "0", 0);
		bot_linger_file = gi.cvar("bot_linger_file", "", 0);
	}
	return (int)bot_linger->value;
}

static void linger_load(void)
{
	lg_read = true;
	memset(lg_have, 0, sizeof(lg_have));
	for (int k = 0; k < 5; k++)
		lg_q[0][k] = lg_pop[k];
	lg_have[0] = true;
	if (!bot_linger_file->string[0])
		return;
	FILE *f = fopen(bot_linger_file->string, "r");
	if (!f)
	{
		gi.dprintf("BOTLINGER: can't open %s\n", bot_linger_file->string);
		return;
	}
	char line[256], id[64];
	float n, q[5];
	int got = 0;
	while (fgets(line, sizeof(line), f))
	{
		if (line[0] == '#' || sscanf(line, "%63s %f %f %f %f %f %f", id, &n, &q[0], &q[1], &q[2], &q[3], &q[4]) != 7)
			continue;
		if (q[0] < 0.5f || q[4] < q[0] || q[4] > 30.f)
			continue;
		const int p = strcmp(id, "*") ? BOTLIB_PERSONA_Find(id) : 0;
		if (p < 0 || p > LG_MAX_PERSONAS || (p == 0 && strcmp(id, "*")))
			continue;
		memcpy(lg_q[p], q, sizeof(q));
		lg_have[p] = true;
		got++;
	}
	fclose(f);
	gi.dprintf("BOTLINGER: %d hold rows from %s\n", got, bot_linger_file->string);
}

// a hold length in samples, by the inverse of the player's quantiles (10/25/50/75/90), straight lines between, 1 s and 1.5 x q90 at the ends
static int linger_draw(const edict_t *self, bm_bot_t *b)
{
	if (!lg_read)
		linger_load();
	const int p = self->bot.skill.persona;
	const float *q = p > 0 && p <= LG_MAX_PERSONAS && lg_have[p] ? lg_q[p] : lg_q[0];
	if (q != lg_q[0])
		lgst.own++;
	static const float at[7] = { 0.f, 0.10f, 0.25f, 0.50f, 0.75f, 0.90f, 1.f };
	const float v[7] = { q[0] < 1.f ? q[0] : 1.f, q[0], q[1], q[2], q[3], q[4], q[4] * 1.5f };
	const float u = rnd(b);
	float s = v[6];
	for (int k = 1; k < 7; k++)
		if (u <= at[k])
		{
			s = v[k - 1] + (v[k] - v[k - 1]) * (u - at[k - 1]) / (at[k] - at[k - 1]);
			break;
		}
	const int n = (int)rintf(s * 10.f);
	return n > 1 ? n : 1;
}

static void lanes_print(void)
{
	if (lanes_bits() && model)
		gi.dprintf("BOTLIB_LANES: bits %d file spots %d lanes %d%s; team draws %lu no spawn match %lu bots assigned %lu distinct lanes %lu; waypoints passed %lu "
			"skipped %lu; ended at the lane's end %lu by contact %lu by time %lu stalled %lu by a hunt %lu; lane routes %lu decisions led %lu; paused in sight %lu; ladder skips %lu; edge waypoints skipped %lu; "
			"hard-link skips %lu rerouted at the end %lu; mates within 400 u at 5 s %lu of %lu pairs, at 10 s %lu of %lu; file version %d: rifle carriers %lu on "
			"sniper lanes %lu, others %lu on sniper lanes %lu, doubled %lu, weapon-blind %lu; vantage claimed %lu none %lu lanes out %lu ends made posts %lu; joint draws %lu\n", lanes_bits(), lanes_tab.n_spots, lanes_tab.total_lanes, lanes_ok ? "" : " (not loaded)",
			lst.team_draws, lst.no_spot, lst.assigned, lst.distinct, lst.passed, lst.skipped, lst.finished, lst.contact, lst.timed, lst.stalled, lst.hunted,
			lst.routes, lst.lane_decisions, lst.paused, lst.ladders, lst.edges, lst.hard, lst.rerouted, lst.p5, lst.n5, lst.p10, lst.n10, lanes_tab.version,
			lst.w_rifle, lst.w_rifle_sn, lst.w_other, lst.w_other_sn, lst.w_double, lst.w_blind, lst.w_claim, lst.w_claim_none, lst.w_claim_out, lst.w_held, lst.joint);
	lanes_route_print();
	if (linger_bits() & 2)
		gi.dprintf("BOTLINGER: hold runs after a no-contact lane end %lu, lifted %lu, drawn from the player's own %lu\n", lgst.runs, lgst.lifts, lgst.own);
	memset(&lgst, 0, sizeof(lgst));
}

static void snpos_print(void);
static void rc_print(void);

static void spread_print(void)
{
	BOTLIB_ReactPrint();
	lanes_print();
	BOTLIB_DialPrint();
	snpos_print();
	open_print();
	BOTLIB_PlacePrint();
	rc_print();
	if (bot_persona_zones && bot_persona_zones->value > 0.f && model)
		gi.dprintf("BOTLIB_MODEL PERSONA ZONES: k %g decisions %lu weighted %lu next zone changed %lu rifle skips %lu\n", bot_persona_zones->value, pz.decisions,
			pz.weighted, pz.next_changed, pz.rifle_skips);
	memset(&pz, 0, sizeof(pz));
	if (bot_adv && ((int)bot_adv->value | (bot_adv_b->value > 0.f ? (int)bot_adv_b->value : 0)) & 8)
		gi.dprintf("BOTADV map %s personas %d: lost contacts drawn %lu, go %lu, hold %lu (no angle %lu), two in sight %lu, as before %lu; early hunts %lu; ended by sight %lu, hold: time %lu hit %lu over %lu; late hunts shut %lu\n",
			level.mapname, adv_rows, ast.draws, ast.go, ast.hold, ast.no_angle, ast.two, ast.model, ast.hunts, ast.seen, ast.hold_time, ast.hold_hit, ast.hold_over, ast.late_shut);
	memset(&ast, 0, sizeof(ast));
	if (bot_model_hunt && bot_model_hunt->value && model)
		gi.dprintf("BOTLIB_MODEL HUNT: bits %g decisions %lu (ahead %lu, lone %lu; to a sighting or shot %lu, to the nearest enemy's zone %lu) memories used up %lu; left to nearer mates %lu, flanking %lu; walking in %lu\n",
			bot_model_hunt->value, hst.decisions, hst.ahead, hst.lone, hst.mem, hst.nearest, hst.cleared, hst.capped, hst.flank, hst.walked);
	memset(&hst, 0, sizeof(hst));
	if (hunt2_bits() && model)
		gi.dprintf("BOTLIB_MODEL HUNT2: bits %d decisions %lu (quick one left %lu, lone 1v1 %lu) no target %lu; targets by source sight %lu sound %lu hit %lu "
			"mate death %lu; contacts sound %lu hit %lu mate death %lu, written sound %lu hit %lu mate death %lu, sighting kept %lu; dropped on death %lu; "
			"flank waypoints passed %lu, on to the target %lu; search marks %lu, search targets %lu\n", hunt2_bits(), h2st.decisions, h2st.quick1, h2st.lone1,
			h2st.no_target, h2st.src[H2_SIGHT], h2st.src[H2_SOUND], h2st.src[H2_HIT], h2st.src[H2_DEATH], h2st.contacts[H2_SOUND], h2st.contacts[H2_HIT],
			h2st.contacts[H2_DEATH], h2st.written[H2_SOUND], h2st.written[H2_HIT], h2st.written[H2_DEATH], h2st.kept_sight,
			h2st.dropped, h2st.flank_passed, h2st.flank_on, h2st.search_marks, h2st.search_targets);
	memset(&h2st, 0, sizeof(h2st));
	if (bot_model_spread && bot_model_spread->value && model)
		gi.dprintf("BOTLIB_MODEL SPREAD: k %g decisions %lu (in countdown %lu, enemy in sight %lu, no mate %lu, weighted %lu: mates %lu zones %lu) "
			"next zone changed %lu; goal picks %lu changed %lu\n", bot_model_spread->value, spr.decisions, spr.countdown, spr.in_sight, spr.alone,
			spr.weighted, spr.mates, spr.zones, spr.next_changed, spr.goal_picks, spr.goal_changed);
}

static struct
{
	unsigned long checks, near, yields, respots, respot_none, respot_walks;
} gapst;	// bot_model_gap counts, this map

static void gap_print(void)
{
	if (bot_mate_gap && bot_mate_gap->value && model)
		gi.dprintf("BOTLIB_MODEL GAP: bits %d gap %g checks %lu mate near %lu yields %lu re-spots %lu (no spot %lu) re-spot frames %lu\n",
			(int)bot_mate_gap->value, bot_mate_gap_u->value, gapst.checks, gapst.near, gapst.yields, gapst.respots, gapst.respot_none, gapst.respot_walks);
}

static struct
{
	int frame;
	double us, route_us;
	int traces, bots;
	unsigned long ticks, tick_bots, traces_total, decisions, overridden, fight_frames, routes, routes_kept, nonfinite, cap_hit;
	double us_total, route_total, us_max, route_max, tick_all_max;
	double route_search_us, route_search_max, goal_us, goal_max;
	unsigned long goals;
	int traces_tick_max, traces_bot_max;
	unsigned hist[STAT_BINS], route_hist[STAT_BINS];
	// the same for ticks with ten or more bots observed, which is what the budget is about
	unsigned long full_ticks;
	double full_us, full_all_us, full_max, full_all_max;
	unsigned full_hist[STAT_BINS], full_all_hist[STAT_BINS];
	int next_print;
} mst;

static inline qboolean stats_on(void)
{
	return bot_model_stats->value != 0;
}

qboolean BOTLIB_ModelActive(void)
{
	return model != NULL && bot_model->value;
}

qboolean BOTLIB_ModelHuntRouted(const edict_t *self)
{
	const int i = (int)(self - g_edicts) - 1;
	return i >= 0 && i < MAX_BOTS && slots[i].hunt_on && slots[i].hunt_route_frame == level.framenum;
}

// bot_linger 1: the lane state for the telemetry's "lane" field
const char *BOTLIB_ModelLaneState(const edict_t *self)
{
	static const char *const ends[] = { "end0", "end1", "end2", "end3", "end4" };
	const int i = (int)(self - g_edicts) - 1;
	if (!(linger_bits() & 1) || !model || i < 0 || i >= MAX_BOTS)
		return NULL;
	slot_t *sl = &slots[i];
	if (sl->lg_lifted)
	{
		sl->lg_lifted = false;
		return "lift";
	}
	if (sl->lane_on && sl->lane_round == round_id)
		return "on";
	if (sl->lane_round == round_id && sl->lane_end_frame >= 0 && sl->lane_end_why >= 0 && sl->lane_end_why <= 4)
		return ends[sl->lane_end_why];
	return "none";
}

// bot_linger 2: before the model decides; a hold run after a no-contact lane end past its drawn length makes this sample a decision
static void linger_tick(slot_t *sl, bm_bot_t *b, const edict_t *self, int vis_n, int frame)
{
	if (vis_n > 0)
	{
		sl->lg_seen = frame;
		sl->lg_seen_round = round_id;
	}
	const qboolean post = sl->lane_round == round_id && !sl->lane_on && sl->lane_end_frame >= 0 && sl->lane_end_why != 1 && vis_n == 0 &&
		(sl->lg_seen_round != round_id || sl->lg_seen < sl->lane_end_frame);
	if (!post || !sl->has_decision || !sl->d.hold)
	{
		sl->lg_run = -1;
		return;
	}
	if (sl->lg_run < 0)
	{
		sl->lg_run = frame;
		sl->lg_cap = linger_draw(self, b);
		lgst.runs++;
		return;
	}
	if (frame - sl->lg_run >= sl->lg_cap)
	{
		sl->lg_force = true;
		sl->lg_lifted = true;
		sl->lg_run = -1;
		b->next_decision = frame;
		lgst.lifts++;
	}
}

// bot_topgoal: decide again at the next step, and route to what comes of it
void BOTLIB_ModelRedraw(edict_t *self)
{
	const int i = (int)(self - g_edicts) - 1;
	if (i < 0 || i >= MAX_BOTS || !model)
		return;
	slots[i].lg_force = true;
	slots[i].bot.next_decision = 0;
}

// The sniper has reached its post and the post still stands
qboolean BOTLIB_ModelAtPost(const edict_t *self)
{
	const int i = (int)(self - g_edicts) - 1;
	return i >= 0 && i < MAX_BOTS && snpos_bits() && slots[i].snp_on && slots[i].snp_round == round_id && slots[i].snp_from >= 0 &&
		slots[i].bot.zone_valid && slots[i].bot.zone == slots[i].snp_zone;
}

qboolean BOTLIB_ModelRouteFree(const edict_t *self)
{
	const int i = (int)(self - g_edicts) - 1;
	return i >= 0 && i < MAX_BOTS && slots[i].tg_free;
}

static qboolean tg_zone_back(const edict_t *self, int z)
{
	const double *c = model->zone_centre + 3 * z;
	vec3_t p;
	VectorSet(p, (float)c[0], (float)c[1], (float)c[2]);
	return BOTLIB_TopGoalBack(self, p);
}

static qboolean tg_draw_back(const edict_t *self, const bm_decision_t *d)
{
	vec3_t p;
	if (d->distance < ROUTE_MIN_DIST && d->next_zone >= 0)
		return tg_zone_back(self, d->next_zone);
	VectorSet(p, (float)d->target[0], (float)d->target[1], (float)d->target[2]);
	return BOTLIB_TopGoalBack(self, p);
}

// For the STUCK and BOTFALL lines while bot_lanes or bot_snpos is on: " lane on|endW+Ss|none t T post Z|none"
void BOTLIB_ModelMoveTag(const edict_t *self, char *buf, size_t size)
{
	const int i = (int)(self - g_edicts) - 1, tick = HZ / 10 > 0 ? HZ / 10 : 1;
	buf[0] = 0;
	if (!model || i < 0 || i >= MAX_BOTS || (!lanes_bits() && !snpos_bits()))
		return;
	const slot_t *sl = &slots[i];
	char lane[32];
	if (sl->lane_on && sl->lane_round == round_id)
		Q_snprintf(lane, sizeof(lane), "on");
	else if (sl->lane_round == round_id && sl->lane_end_frame >= 0)
		Q_snprintf(lane, sizeof(lane), "end%d+%.1fs", sl->lane_end_why, (level.framenum / tick - sl->lane_end_frame) * 0.1f);
	else
		Q_snprintf(lane, sizeof(lane), "none");
	Q_snprintf(buf, size, " lane %s t %.1f post %d", lane, sl->tr_t10 * 0.1f, sl->snp_on && sl->snp_round == round_id ? sl->snp_zone : -1);
	if (BOTLIB_RouteBits() & RT_DEBUG)
	{
		const size_t l = strlen(buf);
		Q_snprintf(buf + l, size - l, " rc %s hunt %d", BOTLIB_ReactWay(self), sl->hunt_on ? 1 : 0);
	}
}

qboolean BOTLIB_ModelDrives(void)
{
	return model != NULL && bot_model->value == 1;
}

static void stat_close_tick(void)
{
	if (mst.frame < 0)
		return;
	mst.ticks++;
	mst.tick_bots += mst.bots;
	mst.traces_total += mst.traces;
	mst.us_total += mst.us;
	mst.route_total += mst.route_us;
	mst.us_max = mst.us > mst.us_max ? mst.us : mst.us_max;
	mst.route_max = mst.route_us > mst.route_max ? mst.route_us : mst.route_max;
	mst.tick_all_max = mst.us + mst.route_us > mst.tick_all_max ? mst.us + mst.route_us : mst.tick_all_max;
	mst.traces_tick_max = mst.traces > mst.traces_tick_max ? mst.traces : mst.traces_tick_max;
	int b = (int)(mst.us / STAT_BIN_US), r = (int)((mst.us + mst.route_us) / STAT_BIN_US);
	mst.hist[b < STAT_BINS ? b : STAT_BINS - 1]++;
	mst.route_hist[r < STAT_BINS ? r : STAT_BINS - 1]++;
	if (mst.bots >= 10)
	{
		mst.full_ticks++;
		mst.full_us += mst.us;
		mst.full_all_us += mst.us + mst.route_us;
		mst.full_max = mst.us > mst.full_max ? mst.us : mst.full_max;
		mst.full_all_max = mst.us + mst.route_us > mst.full_all_max ? mst.us + mst.route_us : mst.full_all_max;
		mst.full_hist[b < STAT_BINS ? b : STAT_BINS - 1]++;
		mst.full_all_hist[r < STAT_BINS ? r : STAT_BINS - 1]++;
	}
	mst.us = mst.route_us = 0.0;
	mst.traces = mst.bots = 0;
}

static double hist_q(const unsigned *h, unsigned long n, double q)
{
	unsigned long want = (unsigned long)(q * n), acc = 0;
	for (int i = 0; i < STAT_BINS; i++)
	{
		acc += h[i];
		if (acc > want)
			return (i + 1) * STAT_BIN_US;
	}
	return STAT_BINS * STAT_BIN_US;
}

static void stat_print(void)
{
	if (!mst.ticks)
		return;
	gi.dprintf("BOTLIB_MODEL STATS: ticks %lu bots/tick %.1f model us mean %.1f p50<%.0f p99<%.0f max %.0f; with routes and goals mean %.1f p50<%.0f p90<%.0f p99<%.0f max %.0f; route search n %lu mean %.0f max %.0f; goal pick n %lu mean %.0f max %.0f; traces/tick mean %.1f max %d, per bot max %d (cap %d, hit %lu); decisions %lu overridden %lu in-fight %lu routes %lu kept %lu nonfinite %lu\n",
		mst.ticks, (double)mst.tick_bots / mst.ticks, mst.us_total / mst.ticks, hist_q(mst.hist, mst.ticks, 0.5), hist_q(mst.hist, mst.ticks, 0.99), mst.us_max,
		(mst.us_total + mst.route_total) / mst.ticks, hist_q(mst.route_hist, mst.ticks, 0.5), hist_q(mst.route_hist, mst.ticks, 0.9), hist_q(mst.route_hist, mst.ticks, 0.99), mst.tick_all_max,
		mst.routes, mst.routes ? mst.route_search_us / mst.routes : 0.0, mst.route_search_max, mst.goals, mst.goals ? mst.goal_us / mst.goals : 0.0, mst.goal_max,
		(double)mst.traces_total / mst.ticks, mst.traces_tick_max, mst.traces_bot_max, MAX_TRACES, mst.cap_hit, mst.decisions, mst.overridden, mst.fight_frames, mst.routes, mst.routes_kept, mst.nonfinite);
}

static void stat_print_full(void)
{
	if (mst.full_ticks)
		gi.dprintf("BOTLIB_MODEL STATS 10 bots: ticks %lu model us mean %.1f p50<%.0f p99<%.0f max %.0f; with routes and goals mean %.1f p50<%.0f p90<%.0f p99<%.0f max %.0f\n",
			mst.full_ticks, mst.full_us / mst.full_ticks, hist_q(mst.full_hist, mst.full_ticks, 0.5), hist_q(mst.full_hist, mst.full_ticks, 0.99), mst.full_max,
			mst.full_all_us / mst.full_ticks, hist_q(mst.full_all_hist, mst.full_ticks, 0.5), hist_q(mst.full_all_hist, mst.full_ticks, 0.9), hist_q(mst.full_all_hist, mst.full_ticks, 0.99), mst.full_all_max);
}

static void stat_enter(void)
{
	if (mst.frame == level.framenum)
		return;
	stat_close_tick();
	mst.frame = level.framenum;
	if (level.framenum >= mst.next_print)
	{
		stat_print();
		stat_print_full();
		mst.next_print = level.framenum + 30 * HZ;
		goal5_print();
		spread_print();
		gap_print();
	}
}

static struct
{
	unsigned long n, slow;
	double us, max;
	unsigned hist[STAT_BINS];
	int next_print;
} gp;

double BOTLIB_GoalPickStart(void)
{
	return bot_model_stats->value ? clock_us() : 0.0;
}

static void goal_pick_print(void)
{
	if (gp.n)
		gi.dprintf("BOTLIB_GOALPICK: n %lu mean %.0f us p50<%.0f p99<%.0f max %.0f; over 1 ms %lu (bot_model %g)\n", gp.n, gp.us / gp.n, hist_q(gp.hist, gp.n, 0.5) * 10, hist_q(gp.hist, gp.n, 0.99) * 10, gp.max, gp.slow, bot_model->value);
}

void BOTLIB_GoalPickDone(double t0)
{
	if (!bot_model_stats->value)
		return;
	const double d = clock_us() - t0;
	const int bin = (int)(d / (STAT_BIN_US * 10));	// the top of the histogram is 51 ms
	gp.n++;
	gp.us += d;
	gp.max = d > gp.max ? d : gp.max;
	gp.slow += d > 1000.0;
	gp.hist[bin < STAT_BINS ? bin : STAT_BINS - 1]++;
	if (level.framenum >= gp.next_print)
	{
		goal_pick_print();
		gp.next_print = level.framenum + 30 * HZ;
	}
}

// bot_model_dump with one "%s" gets one file per map load: the %s becomes the session's telemetry name (bot_telemetry_file,
// basename, the characters g_tele.c keeps, without a ".tele.csv"), else <map>_<time>; an existing file gets _2, _3, ... The
// cvar is never a format string: any other % is literal, a second %s or an overlong path means no dump.
static const char *dump_path(char *out, size_t size)
{
	const char *fmt = bot_model_dump->string, *at = strstr(fmt, "%s");
	char name[MAX_QPATH], base[MAX_QPATH];
	size_t n = 0;

	if (!at)
		return fmt;
	if (strstr(at + 2, "%s"))
	{
		Com_Printf("BOTLIB_MODEL: bot_model_dump takes one %%s, no dump\n");
		return NULL;
	}
	const char *t = gi.cvar("bot_telemetry_file", "", 0)->string, *slash = strrchr(t, '/');
	if (slash || (slash = strrchr(t, '\\')))
		t = slash + 1;
	for (; *t && n < sizeof(name) - 1; t++)
		if (Q_isalnum(*t) || *t == '_' || *t == '-' || *t == '.')
			name[n++] = *t;
	name[n] = 0;
	if (n > 9 && !strcmp(name + n - 9, ".tele.csv"))
		name[n - 9] = 0;
	if (!name[0])
	{
		time_t now = time(NULL);
		char stamp[32];
		strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", localtime(&now));
		Q_snprintf(name, sizeof(name), "%s_%s", level.mapname, stamp);
	}
	Q_strlcpy(base, name, sizeof(base));
	for (int k = 2; k < 100; k++)
	{
		size_t pre = (size_t)(at - fmt);
		if (pre + strlen(name) + strlen(at + 2) >= size)
		{
			Com_Printf("BOTLIB_MODEL: bot_model_dump path too long, no dump\n");
			return NULL;
		}
		memcpy(out, fmt, pre);
		strcpy(out + pre, name);
		strcat(out, at + 2);
		FILE *f = fopen(out, "rb");
		if (!f)
			return out;
		fclose(f);
		Q_snprintf(name, sizeof(name), "%s_%d", base, k);
	}
	Com_Printf("BOTLIB_MODEL: bot_model_dump: 99 files named %s already, no dump\n", base);
	return NULL;
}

void BOTLIB_ModelLoad(void)
{
	char path[512], err[256];
	cvar_t *game_dir = gi.cvar("game", "action", 0);
	cvar_t *botdir = gi.cvar("botdir", "bots", 0);

	BM_Free(model_a);
	BM_Free(model_b);
	model = model_a = model_b = NULL;
	if (dump_file)
	{
		fclose(dump_file);
		dump_file = NULL;
	}
	if (trace_file)
	{
		fclose(trace_file);
		trace_file = NULL;
	}
	memset(&mst, 0, sizeof(mst));
	memset(&gp, 0, sizeof(gp));
	memset(&g5, 0, sizeof(g5));
	memset(&spr, 0, sizeof(spr));
	memset(&gapst, 0, sizeof(gapst));
	if (bot_model_open->value || open_ok)
	{
		memset(&ost, 0, sizeof(ost));
		memset(&open_tab, 0, sizeof(open_tab));
		open_ok = false;
		for (int t = 0; t <= TEAM_TOP; t++)
			open_team_round[t] = -1;
		for (int i = 0; i < MAX_BOTS; i++)
		{
			slots[i].open_on = false;
			slots[i].open_round = -1;
		}
	}
	if (lanes_bits() || lanes_ok)
	{
		memset(&lst, 0, sizeof(lst));
		lanes_route_reset();
		memset(&lanes_tab, 0, sizeof(lanes_tab));
		memset(lane_edge, 0, sizeof(lane_edge));
		memset(leg_tk, 0, sizeof(leg_tk));
		memset(cdx_tab, 0, sizeof(cdx_tab));
		cdx_n = 0;
		cdx_dial_n = 0;
		lanes_ok = false;
		lanes_checked = false;
		for (int t = 0; t <= TEAM_TOP; t++)
			lanes_team_round[t] = -1;
		lanes_meas_round[0] = lanes_meas_round[1] = -1;
		for (int i = 0; i < MAX_BOTS; i++)
		{
			slots[i].lane_on = slots[i].lane_route = slots[i].lane_reroute = false;
			slots[i].lane_round = slots[i].lane_end_frame = -1;
			slots[i].lg_run = slots[i].lg_seen_round = -1;
			slots[i].cdx_round = -1;
		}
	}
	if (snpos_bits() || snz_ok)
	{
		memset(&sst, 0, sizeof(sst));
		memset(&snz_tab, 0, sizeof(snz_tab));
		snz_ok = snz_nodes_done = false;
		for (int i = 0; i < MAX_BOTS; i++)
		{
			slots[i].snp_on = slots[i].snp_route_pending = false;
			slots[i].snp_round = slots[i].snp_routed = slots[i].snp_bad_round = -1;
		}
	}
	mst.frame = -1;
	cdd_rounds = cdd_drawn = cdd_arrived = cdd_late = cdd_inreach = 0;
	for (int i = 0; i < MAX_BOTS; i++)
	{
		slots[i].cd_on = slots[i].cd_route = false;
		slots[i].cd_round = -1;
	}
	for (int i = 0; i < MAX_BOTS; i++)
		BM_Reset(&slots[i].bot);
	round_id = 0;
	was_countdown = false;
	round_action_frame = -1;
	route_frame = -1;
	if (!bot_model->value)
		return;
	if (bot_model_dir->string[0])
		Q_snprintf(path, sizeof(path), "%s/%s.bm", bot_model_dir->string, level.mapname);
	else
		Q_snprintf(path, sizeof(path), "./%s/%s/model/%s.bm", game_dir->string, botdir->string, level.mapname);
	const double t0 = clock_us();
	model = model_a = BM_Load(path, level.mapname, err, sizeof(err));
	if (!model)
	{
		Com_Printf("BOTLIB_MODEL: no model, the rule director stays: %s\n", err);
		return;
	}
	Com_Printf("BOTLIB_MODEL: loaded %s (%s, v%d, %d inputs, %d outputs, %d zones) in %.1f ms\n", path, model->id, model->version, model->n_in, model->n_out, model->Z,
		(clock_us() - t0) / 1000.0);
	if (bot_model_dir_b && bot_model_dir_b->string[0])
	{
		char path_b[512];
		Q_snprintf(path_b, sizeof(path_b), "%s/%s.bm", bot_model_dir_b->string, level.mapname);
		model_b = BM_Load(path_b, level.mapname, err, sizeof(err));
		if (model_b)
			Com_Printf("BOTLIB_MODEL: TEAMS team 1 %s (%s, %d zones), team 2 %s (%s, %d zones)\n", path, model_a->id, model_a->Z, path_b, model_b->id,
				model_b->Z);
		else
			Com_Printf("BOTLIB_MODEL: TEAMS no team 2 model, both teams play %s: %s\n", model_a->id, err);
	}
	if (lanes_bits())
	{
		char lanes_path[512];
		if (bot_model_dir->string[0])
			Q_snprintf(lanes_path, sizeof(lanes_path), "%s/%s.lanes", bot_model_dir->string, level.mapname);
		else
			Q_snprintf(lanes_path, sizeof(lanes_path), "./%s/%s/model/%s.lanes", game_dir->string, botdir->string, level.mapname);
		lanes_ok = BM_LanesLoad(lanes_path, level.mapname, &lanes_tab, err, sizeof(err));
		if (lanes_ok)
			Com_Printf("BOTLIB_MODEL: LANES %s: %d spawn spots, %d lanes\n", lanes_path, lanes_tab.n_spots, lanes_tab.total_lanes);
		else
			Com_Printf("BOTLIB_MODEL: LANES refused, bots leave the spawn as before: %s\n", err);
			lanes_rng = 3141592653u + (unsigned)time(NULL);
		if (lanes_ok)
			cdx_load();
		if (lanes_ok)
			lanep_load();
		BOTLIB_DialLoad();
	}
	if (snpos_bits())
	{
		char snz_path[512];
		if (bot_model_dir->string[0])
			Q_snprintf(snz_path, sizeof(snz_path), "%s/%s.snz", bot_model_dir->string, level.mapname);
		else
			Q_snprintf(snz_path, sizeof(snz_path), "./%s/%s/model/%s.snz", game_dir->string, botdir->string, level.mapname);
		snz_ok = BM_SnzLoad(snz_path, model_a, &snz_tab, err, sizeof(err));
		if (snz_ok)
			Com_Printf("BOTLIB_MODEL: SNPOS %s: %d zones\n", snz_path, snz_tab.n);
		else
			Com_Printf("BOTLIB_MODEL: SNPOS refused, snipers place themselves as before: %s\n", err);
		snz_rng = 1103515245u + (unsigned)time(NULL);
	}
	if (bot_model_open->value)
	{
		char open_path[512];
		if (bot_model_dir->string[0])
			Q_snprintf(open_path, sizeof(open_path), "%s/%s.open", bot_model_dir->string, level.mapname);
		else
			Q_snprintf(open_path, sizeof(open_path), "./%s/%s/model/%s.open", game_dir->string, botdir->string, level.mapname);
		open_ok = BM_OpenLoad(open_path, model_a, &open_tab, err, sizeof(err));
		if (open_ok)
			Com_Printf("BOTLIB_MODEL: OPEN %s: %d spawn spots, %d human team-rounds at %g s\n", open_path, open_tab.n_spots, open_tab.total_rows, open_tab.t);
		else
			Com_Printf("BOTLIB_MODEL: OPEN refused, bots open as before: %s\n", err);
		open_rng = 2891336453u + (unsigned)time(NULL);
	}
	for (int i = 0; i < MAX_BOTS; i++)
		slots[i].bot.rng = 2463534242u + 17u * i + (unsigned)time(NULL);
	const char *dump = bot_model_dump->string[0] ? dump_path(path, sizeof(path)) : NULL;
	if (dump)
	{
		dump_file = fopen(dump, "wb");
		Com_Printf("BOTLIB_MODEL: dumping rows to %s%s\n", dump, dump_file ? "" : " FAILED");
	}
	if (bot_model_trace->string[0])
	{
		trace_file = fopen(bot_model_trace->string, "wb");
		if (trace_file)
			fputs("frame,round,client,t10,live,x,y,z,vel,ground,see,firing,engaged,fight,won,decided,next,joint,disp,hop,hold,mode,dist,zone,p_hold,p_hop,p_near,i_speed,i_hold,i_hopok,routed,state,goal,cur,next_node,nodes,goal_dist,wander_speed,bi_speed,bi_dir,flags,chain,stuckw,movew,poi,bandage,reload,ladder,water,travel,pause,link,cur_dist,next_dist,next_idx,cur_type,next_type,sj_why,sj_stop\n", trace_file);
	}
}

void BOTLIB_ModelShutdown(void)
{
	BOTLIB_SinkExitPrint();
	BOTLIB_HuntNavPrint();
	goal5_print();
	spread_print();
	gap_print();
	if (bot_model_stats && bot_model_stats->value)
		goal_pick_print();
	if (model && stats_on())
	{
		stat_close_tick();
		stat_print();
		stat_print_full();
	}
	BM_Free(model_a);
	BM_Free(model_b);
	model = model_a = model_b = NULL;
	if (dump_file)
	{
		fclose(dump_file);
		dump_file = NULL;
	}
	if (trace_file)
	{
		fclose(trace_file);
		trace_file = NULL;
	}
}

static inline float rnd(bm_bot_t *b);

// bot_model_goal5: hold a zone from the 5 s head (or, bit 2, the next-contact head while no enemy has been seen for 3 s) for up to 5 s, and let it
// stand in for the 1 s next zone, which is where the model's routes go on to (route target when the displacement is short, onward leg, goal run out)
#define GOAL5_COMMIT 50
#define GOAL5_CONTACT_AFTER 30
static int pl_zw_n0;
static void goal5_step(slot_t *sl, bm_bot_t *b, const bm_row_t *r, const float *L, int frame, qboolean onset, const bm_zone_w_t *zw, const float *F)
{
	const qboolean arrived = sl->goal_zone >= 0 && sl->goal_zone != sl->goal_from && b->zone == sl->goal_zone;
	if (sl->goal_round != b->round || frame >= sl->goal_until || arrived || onset)
	{
		const qboolean contact = ((int)bot_model_goal5->value & 2) && model->head_k[BM_H_CONTACT] && r->t >= 0.f &&
			(b->last_vis_frame < 0 || r->frame - b->last_vis_frame >= GOAL5_CONTACT_AFTER);
		const float u = rnd(b);
		sl->goal_zone = BM_SampleGoal(model, b, L, contact ? 1 : 0, u, zw);
		DLOG(if (sl->goal_zone >= 0) BOTLIB_DLogModel(&g_edicts[sl - slots + 1], model, b, r, L, zw, &sl->d, sl->goal_zone, contact, false, NULL, u, F));
		if (zw && pl_zw_n0 >= 0)
		{
			bm_zone_w_t *ww = (bm_zone_w_t *)zw;
			const int n = ww->n;
			ww->n = pl_zw_n0;
			const int g0 = BM_SampleGoal(model, b, L, contact ? 1 : 0, u, pl_zw_n0 > 0 ? ww : NULL);
			BOTLIB_PlaceStats()->goal_changed += sl->goal_zone != g0;
			sl->goal_place = (BOTLIB_PlaceBits() & 16) && sl->goal_zone >= 0 && sl->goal_zone != g0;
			ww->n = n;
		}
		if (zw)
		{
			spr.goal_picks++;
			spr.goal_changed += sl->goal_zone != BM_SampleGoal(model, b, L, contact ? 1 : 0, u, NULL);
		}
		if (!zw || pl_zw_n0 < 0)
			sl->goal_place = false;
		sl->goal_from = b->zone;
		sl->goal_until = frame + GOAL5_COMMIT;
		sl->goal_round = b->round;
		g5.picks++;
		g5.contact += contact;
		g5.stay += sl->goal_zone >= 0 && sl->goal_zone == b->zone;
		g5.none += sl->goal_zone < 0;
		g5.arrived += arrived;
	}
	if (sl->goal_zone >= 0 && sl->goal_zone != b->zone)
	{
		sl->d.next_zone = sl->goal_zone;
		g5.used++;
	}
}

// bot_persona_zones (#371): a persona bot leans toward its player's favourite zones on this map: each zone's lift (the player's
// share of live time there over everyone's, from the demos) to the power k weighs the 1 s next zone and the goal5 zone, on top of
// any spread weights. Not with an enemy in sight. Returns the weights to use (zw when nothing applies).
static qboolean snp_sniper(const edict_t *self);

static const bm_zone_w_t *persona_zone_weights(edict_t *self, const bm_row_t *r, bm_zone_w_t *w, const bm_zone_w_t *zw)
{
	const float k = bot_persona_zones ? bot_persona_zones->value : 0.f;
	if (k <= 0.f || !self->bot.skill.persona)
		return zw;
	// bot_snpos 16: the player's zones are counted over every weapon he carried, mostly the M4's places; with the rifle the human
	// sniper zones (bit 1) lead instead
	if ((snpos_bits() & 16) && snp_sniper(self))
	{
		pz.rifle_skips++;
		return zw;
	}
	pz.decisions++;
	if (r->vis_n > 0 || !BOTLIB_PERSONA_HasZones(self))
		return zw;
	if (!zw)
	{
		w->n = 0;
		zw = w;
	}
	for (int z = 0; z < model->Z && w->n < BM_ZONE_W_MAX; z++)
	{
		const float lift = BOTLIB_PERSONA_ZoneLift(self, z);
		if (lift != 1.f)
		{
			w->zone[w->n] = (short)z;
			w->mul[w->n++] = powf(lift, k);
		}
	}
	pz.weighted++;
	return zw;
}

// bot_place bit 1 (botlib_place.c): the player's places weigh the 1 s next zone and the goal5 zone by exp(k x log share ratio) at each
// zone's centre, on top of the weights before. Not with an enemy in sight. pl_zw_n0: the entries before these (-1: none added), so the
// counts can tell what the place weights changed.
static const bm_zone_w_t *place_zone_weights(edict_t *self, const bm_row_t *r, bm_zone_w_t *w, const bm_zone_w_t *zw)
{
	pl_zw_n0 = -1;
	if (!(BOTLIB_PlaceBits() & 1) || r->vis_n > 0 || !BOTLIB_PlaceActs(self))
		return zw;
	const float k = BOTLIB_PlaceK();
	if (!zw)
	{
		w->n = 0;
		zw = w;
	}
	pl_zw_n0 = w->n;
	for (int z = 0; z < model->Z && w->n < BM_ZONE_W_MAX; z++)
	{
		const double *c = model->zone_centre + 3 * z;
		const float lw = BOTLIB_PlaceLogW(self, (float)c[0], (float)c[1], (float)c[2], k);
		if (fabsf(lw) > 0.01f)
		{
			w->zone[w->n] = (short)z;
			w->mul[w->n++] = expf(lw);
		}
	}
	return zw;
}

// the same draw without the place weights (the entries past pl_zw_n0 left out for the call)
static int place_unweighted_next(const bm_bot_t *b, const float *L, float u, bm_zone_w_t *w)
{
	const int n = w->n;
	w->n = pl_zw_n0;
	const int z = BM_SampleNext(model, b, L, u, pl_zw_n0 > 0 ? w : NULL);
	w->n = n;
	return z;
}

// bot_model_spread: live mates' zones, and the zones the bots among them are heading to (1 s next zone and goal5 zone), weigh down a bot's own next zone and goal5 zone
// by exp(-k) each (k the cvar), so teammates in one zone stop all drawing the same popular way. In the countdown the whole team shares the
// spawn, so only where mates already head counts there (the first goal5 picks of a round are where one shared plan starts). Not with an
// enemy in sight. No random draws: the same uniforms are used. NULL when nothing applies.
static const bm_zone_w_t *spread_weights(edict_t *self, const bm_row_t *r, bm_zone_w_t *w)
{
	const float k = bot_model_spread->value;
	const qboolean countdown = r->t < 0.f;
	spr.decisions++;
	spr.countdown += countdown;
	if (r->vis_n > 0)
	{
		spr.in_sight++;
		return NULL;
	}
	const int team = self->client->resp.team;
	int n_mates = 0;
	w->n = 0;
	for (int p = 0; p < num_players; p++)
	{
		edict_t *e = players[p];
		if (e == self || !e->inuse || !e->client || e->client->resp.team != team || e->deadflag != DEAD_NO || e->health <= 0 ||
			(lights_camera_action <= 0 && e->solid == SOLID_NOT))
			continue;
		const int j = (int)(e - g_edicts) - 1;
		const slot_t *ms = e->is_bot && j >= 0 && j < MAX_BOTS ? &slots[j] : NULL;
		const qboolean known = ms && ms->bot.round == round_id && ms->bot.zone_valid;
		const int here = known ? ms->bot.zone : BM_ZoneAt(model, e->s.origin[0], e->s.origin[1], e->s.origin[2], -1);
		const int to = known && ms->has_decision ? ms->d.next_zone : -1;
		const int goal = known && ms->goal_round == ms->bot.round ? ms->goal_zone : -1;
		const int zs[3] = { countdown ? -1 : here, to != here ? to : -1, goal != here && goal != to ? goal : -1 };
		n_mates++;
		for (int q = 0; q < 3; q++)
		{
			if (zs[q] < 0)
				continue;
			int i = 0;
			while (i < w->n && w->zone[i] != zs[q])
				i++;
			if (i == w->n)
			{
				if (w->n >= BM_ZONE_W_MAX)
					continue;
				w->zone[w->n] = (short)zs[q];
				w->mul[w->n++] = 1.f;
			}
			w->mul[i] *= expf(-k);
		}
	}
	if (!n_mates)
	{
		spr.alone++;
		return NULL;
	}
	spr.weighted++;
	spr.mates += n_mates;
	spr.zones += w->n;
	return w;
}

static inline float rnd(bm_bot_t *b)
{
	unsigned x = b->rng;	// not the game's rand(): the model must not change what anything else rolls
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	b->rng = x;
	return (x >> 8) * (1.f / 16777216.f);
}

static inline float open_rnd(void)
{
	unsigned x = open_rng;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	open_rng = x;
	return (x >> 8) * (1.f / 16777216.f);
}

// The best match of up to OPEN_MATCH_MAX bots to a row's zones: most persona lift (product), the first found on ties. Every zone gets a
// bot when there are enough; zones beyond the bots are dropped. got[i]: the zone index for bot i, or -1.
#define OPEN_MATCH_MAX 8
typedef struct
{
	float lg[OPEN_MATCH_MAX][BM_OPEN_ROW];
	int nb, k, cur[BM_OPEN_ROW], best[BM_OPEN_ROW];
	unsigned used;
	float best_score;
} open_match_t;

static void open_search(open_match_t *m, int j, int skips, float score)
{
	if (j == m->k)
	{
		if (score > m->best_score)
		{
			m->best_score = score;
			memcpy(m->best, m->cur, sizeof(m->cur));
		}
		return;
	}
	for (int i = 0; i < m->nb; i++)
		if (!(m->used & (1u << i)))
		{
			m->used |= 1u << i;
			m->cur[j] = i;
			open_search(m, j + 1, skips, score + m->lg[i][j]);
			m->used &= ~(1u << i);
		}
	if (skips > 0)
	{
		m->cur[j] = -1;
		open_search(m, j + 1, skips - 1, score);
	}
}

static void open_match(edict_t *const *bot, int nb, const short *zone, int k, int *got)
{
	open_match_t m;
	m.nb = nb < OPEN_MATCH_MAX ? nb : OPEN_MATCH_MAX;
	m.k = k;
	m.used = 0;
	m.best_score = -1e30f;
	for (int i = 0; i < nb; i++)
		got[i] = -1;
	for (int i = 0; i < m.nb; i++)
	{
		const qboolean has = BOTLIB_PERSONA_HasZones(bot[i]);
		for (int j = 0; j < k; j++)
			m.lg[i][j] = has ? logf(BOTLIB_PERSONA_ZoneLift(bot[i], zone[j])) : 0.f;
	}
	open_search(&m, 0, k > m.nb ? k - m.nb : 0, 0.f);
	for (int j = 0; j < k; j++)
		if (m.best[j] >= 0)
			got[m.best[j]] = j;
}

// The countdown of a new round, once per team: find the spawn spot, draw, and hand each of the team's model bots its opening zone
static void open_round_start(const edict_t *self, const bm_row_t *r)
{
	const int team = r->team;
	if (team < 0 || team > TEAM_TOP || open_team_round[team] == round_id)
		return;
	open_team_round[team] = round_id;
	if (r->t >= 0.f)
		return;		// first seen after ACTION: not this round
	if (strcmp(model->id, open_tab.id))
	{
		ost.other_model++;
		return;
	}
	edict_t *bot[MAX_BOTS];
	int nb = 0;
	double c[3] = { 0, 0, 0 };
	int n = 0;
	for (int p = 0; p < num_players; p++)
	{
		edict_t *e = players[p];
		if (!e->inuse || !e->client || e->client->resp.team != team || e->deadflag != DEAD_NO || e->health <= 0)
			continue;
		for (int q = 0; q < 3; q++)
			c[q] += e->s.origin[q];
		n++;
		const int j = (int)(e - g_edicts) - 1;
		if (e->is_bot && j >= 0 && j < MAX_BOTS)
		{
			int at = nb++;
			for (; at > 0 && bot[at - 1] > e; at--)
				bot[at] = bot[at - 1];
			bot[at] = e;
		}
	}
	if (!n || !nb)
		return;
	int spot = -1;
	float best = OPEN_SPOT_R * OPEN_SPOT_R;
	for (int s = 0; s < open_tab.n_spots; s++)
	{
		const float dx = open_tab.spot[s][0] - (float)(c[0] / n), dy = open_tab.spot[s][1] - (float)(c[1] / n), dz = 2.f * (open_tab.spot[s][2] - (float)(c[2] / n));
		const float d = dx * dx + dy * dy + dz * dz;
		if (d < best)
		{
			best = d;
			spot = s;
		}
	}
	if (spot < 0)
	{
		ost.no_spot++;
		return;
	}
	const int rows = open_tab.n_rows[spot];
	int zone_of[MAX_BOTS];
	for (int i = 0; i < nb; i++)
		zone_of[i] = -1;
	if ((int)bot_model_open->value & 2)
	{
		edict_t *left[MAX_BOTS];
		int idx[MAX_BOTS], nl = nb;
		for (int i = 0; i < nb; i++)
		{
			left[i] = bot[i];
			idx[i] = i;
		}
		for (int d = 0; d < OPEN_DRAWS && nl > 0; d++)
		{
			int row = (int)(open_rnd() * rows);
			row = row < rows ? row : rows - 1;
			const short *zs = open_tab.row[spot][row];
			int got[MAX_BOTS];
			open_match(left, nl, zs, open_tab.row_n[spot][row], got);
			if (d == 0)
				ost.team_draws++;
			else
				ost.extra_draws++;
			int m = 0;
			for (int i = 0; i < nl; i++)
			{
				if (got[i] >= 0)
					zone_of[idx[i]] = zs[got[i]];
				else
				{
					left[m] = left[i];
					idx[m++] = idx[i];
				}
			}
			nl = m;
		}
	}
	else
	{
		int pool = 0;
		for (int q = 0; q < rows; q++)
			pool += open_tab.row_n[spot][q];
		for (int i = 0; i < nb; i++)
		{
			int k = (int)(open_rnd() * pool);
			k = k < pool ? k : pool - 1;
			for (int q = 0; q < rows; q++)
			{
				if (k < open_tab.row_n[spot][q])
				{
					zone_of[i] = open_tab.row[spot][q][k];
					break;
				}
				k -= open_tab.row_n[spot][q];
			}
			ost.pool_draws++;
		}
	}
	for (int i = 0; i < nb; i++)
	{
		slot_t *s = &slots[(int)(bot[i] - g_edicts) - 1];
		s->open_on = zone_of[i] >= 0;
		s->open_zone = zone_of[i];
		s->open_round = round_id;
		s->open_far_seen = s->open_arrived = s->open_at10 = false;
		ost.assigned += s->open_on;
	}
	(void)self;
}

// Every sample: the opening ends once the bot is in its zone, sees an enemy, or the clock passes OPEN_END_T
static void open_check(slot_t *sl, const bm_bot_t *b, const bm_row_t *r, const bot_intent_input_t *in)
{
	if (sl->open_round == round_id && sl->open_zone >= 0 && !sl->open_at10 && r->t >= 10.f)
	{
		sl->open_at10 = true;
		ost.at10++;
		ost.in10 += b->zone_valid && b->zone == sl->open_zone;
	}
	if (!sl->open_on)
		return;
	if (sl->open_round != round_id)
	{
		sl->open_on = false;
		return;
	}
	// Contact ends it: after ACTION, an enemy in sight within OPEN_CONTACT_D or a fight. From most spawns some enemy is in view across the
	// map in the countdown and at ACTION (smoke, any sighting after ACTION: 76 of 115 openings ended by it, 4-14 arrived), which humans open through as well.
	const qboolean sight = r->vis_n > 0 || in->enemy_visible;
	const qboolean contact = r->t >= 0.f && !((int)bot_model_open->value & 8) && ((r->vis_n > 0 && r->vis_d < OPEN_CONTACT_D) || (in->enemy_visible && in->enemy_dist < OPEN_CONTACT_D) ||
		(in->enemy_visible && (in->firing || in->since_fire < FIGHT_LINGER_S)));
	if (sight && !contact && !sl->open_far_seen)
	{
		sl->open_far_seen = true;
		ost.sighted_far++;
	}
	const qboolean in_zone = b->zone_valid && b->zone == sl->open_zone;
	if (in_zone && !sl->open_arrived)
	{
		sl->open_arrived = true;
		ost.arrived++;
	}
	if (in_zone && !((int)bot_model_open->value & 16))
		;
	else if (contact)
		ost.sighted++;
	else if (r->t >= OPEN_END_T)
		ost.timed++;
	else
		return;
	sl->open_on = false;
	sl->goal_round = -1;	// goal5 draws afresh at the next decision
}

// At a decision: the opening zone is the goal zone while it stands
static qboolean open_hold(slot_t *sl, const bm_bot_t *b, int frame)
{
	if (!sl->open_on)
		return false;
	sl->goal_zone = sl->open_zone;
	sl->goal_from = b->zone;
	sl->goal_round = b->round;
	sl->goal_until = frame + GOAL5_COMMIT;
	if (sl->open_zone != b->zone)
		sl->d.next_zone = sl->open_zone;
	ost.used++;
	return true;
}

static inline float lanes_rnd(void)
{
	unsigned x = lanes_rng;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	lanes_rng = x;
	return (x >> 8) * (1.f / 16777216.f);
}

static inline float dist2d(const float *a, const float *b)
{
	return sqrtf((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]));
}

typedef struct
{
	float cost[LANE_MATCH_MAX][LANE_MATCH_MAX];
	int n, cur[LANE_MATCH_MAX], best[LANE_MATCH_MAX];
	unsigned used;
	float best_cost;
} lane_match_t;

static void lane_search(lane_match_t *m, int i, float c)
{
	if (c >= m->best_cost)
		return;
	if (i == m->n)
	{
		m->best_cost = c;
		memcpy(m->best, m->cur, sizeof(m->cur));
		return;
	}
	for (int j = 0; j < m->n; j++)
		if (!(m->used & (1u << j)))
		{
			m->used |= 1u << j;
			m->cur[i] = j;
			lane_search(m, i + 1, c + m->cost[i][j]);
			m->used &= ~(1u << j);
		}
}

static inline qboolean lane_rifle(const edict_t *e)
{
	return e->client && e->client->pers.chosenWeapon == FindItemByNum(SNIPER_NUM);
}

static inline qboolean lane_sniper(int spot, int l)
{
	return lanes_tab.sn[spot][l] >= LANE_SN_MAX || lanes_tab.hold[spot][l];
}

// One lane drawn by the weights w (left their sum, > 0)
// bot_route 1: the persona's own lanes. <bot_route_dir>/<map>.lanep lists per persona id, spawn spot and lane (this map's .lanes
// order) how many of its player's recorded team-rounds took that lane (an/route_data.py; people_lanes.py assigns each path to its
// nearest lane). People repeat their lane: two of a player's own rounds from a spot share a lane 0.25-0.31 of the time against
// 0.13-0.19 by share (18 maps). A bot's weight on a lane is its share times (n_lane + K share) / (n_spot + K) / share: its
// player's own rate there, shrunk to the share by LANEP_K rounds. Its drawn lane also counts in the matching (LANEP_U u a unit of
// the log rate), so the distance to the first waypoint does not hand it to a mate.
#define LANEP_MAX 32768
// one pair of constants for every lane habit: bot_pers_lanek (rounds, default 8) and bot_pers_laneu (u, default 200)
static float lanep_k(void)
{
	return BOTLIB_PersLaneK();
}
static float lanep_u(void)
{
	return BOTLIB_PersLaneU();
}
#define LANEP_K lanep_k()
#define LANEP_U lanep_u()
static struct lanep_s { short persona, spot, lane, n; } lanep[LANEP_MAX], lanep_dial[LANEP_MAX];	// lanep_dial: bot_dial 4's table
static int lanep_n, lanep_dial_n;
static struct { unsigned long bots, with_data; double ratio; } lpst;	// lanes drawn, by bots with data, sum of their lane's rate

static int lanep_read(const char *dir, struct lanep_s *to)
{
	char path[MAX_OSPATH], line[256], id[64];
	Q_snprintf(path, sizeof(path), "%s/%s.lanep", dir, level.mapname);
	FILE *f = fopen(path, "r");
	if (!f)
	{
		gi.dprintf("BOTROUTE: no persona lanes for %s (%s)\n", level.mapname, path);
		return 0;
	}
	int sp, la, n, bad = 0, rows = 0;
	while (fgets(line, sizeof(line), f) && rows < LANEP_MAX)
	{
		if (line[0] == '#' || sscanf(line, "%63s %d %d %d", id, &sp, &la, &n) != 4)
			continue;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p <= 0 || sp < 0 || sp >= lanes_tab.n_spots || la < 0 || la >= lanes_tab.n_lanes[sp] || n <= 0)
		{
			bad++;
			continue;
		}
		to[rows].persona = (short)p;
		to[rows].spot = (short)sp;
		to[rows].lane = (short)la;
		to[rows++].n = (short)(n < 32767 ? n : 32767);
	}
	fclose(f);
	gi.dprintf("BOTROUTE: persona lanes for %s: %d rows (%d not this roster or not this file's lanes)\n", level.mapname, rows, bad);
	return rows;
}

static void lanep_load(void)
{
	lanep_n = lanep_dial_n = 0;
	BOTLIB_RouteBits();
	const cvar_t *dir = gi.cvar("bot_route_dir", "", 0), *own = gi.cvar("bot_dial_dir", "", 0);
	if (!(BOTLIB_RouteBits() & RT_LANES))
		return;
	if (dir->string[0])
		lanep_n = lanep_read(dir->string, lanep);
	if (BOTLIB_DialAny(4) && own->string[0])
		lanep_dial_n = lanep_read(own->string, lanep_dial);
}

// the matching's habit term, kept at 0..4 LANEP_U so the search's bound (costs never negative) holds; 2 LANEP_U at the share
static float lanep_cost(float r)
{
	if (!(BOTLIB_RouteBits() & RT_LANES))
		return 0.f;
	const float u = LANEP_U;
	const float c = -u * logf(r > 1e-3f ? r : 1e-3f);
	return 2.f * u + (c < -2.f * u ? -2.f * u : c > 2.f * u ? 2.f * u : c);
}

// the persona's rate on each lane of the spot against the share (1 without data)
static void lanep_ratio(const edict_t *e, int spot, int nl, float *out)
{
	for (int l = 0; l < nl; l++)
		out[l] = 1.f;
	const qboolean own = lanep_dial_n && (BOTLIB_DialBits(e) & 4);
	const struct lanep_s *t = own ? lanep_dial : lanep;
	const int rows = own ? lanep_dial_n : lanep_n;
	if (!(BOTLIB_RouteBits() & RT_LANES) || !rows || !e->bot.skill.persona)
		return;
	float cnt[BM_LANES_MAX] = { 0 }, tot = 0.f;
	for (int k = 0; k < rows; k++)
		if (t[k].persona == e->bot.skill.persona && t[k].spot == spot)
		{
			cnt[t[k].lane] += t[k].n;
			tot += t[k].n;
		}
	if (tot <= 0.f)
		return;
	for (int l = 0; l < nl; l++)
	{
		const float sh = lanes_tab.share[spot][l] > 1e-3f ? lanes_tab.share[spot][l] : 1e-3f;
		const float k = LANEP_K;
		out[l] = (cnt[l] + k * sh) / (tot + k) / sh;
	}
}

static int lane_draw(const float *w, int nl, float left)
{
	const float u = lanes_rnd() * left;
	float acc = 0.f;
	int l = 0;
	for (int q = 0; q < nl; q++)
		if (w[q] > 0.f)
		{
			l = q;
			acc += w[q];
			if (u < acc)
				break;
		}
	return l;
}

// bit 128: a rifle carrier's vantage lane among the sniper lanes not taken, by share x rifle share; its end and every lane of the spot
// ending within LANE_CLAIM_R of it join taken. -1 when none is left.
static int lane_claim(int spot, int nl, unsigned *taken, const float *hw)
{
	float w[BM_LANES_MAX], left = 0.f;
	for (int l = 0; l < nl; l++)
	{
		w[l] = lanes_tab.sn[spot][l] >= LANE_SN_MAX && !(*taken & (1u << l)) ? lanes_tab.share[spot][l] * lanes_tab.sn[spot][l] : 0.f;
		if (hw && (BOTLIB_RouteBits() & RT_LANEID))
			w[l] *= hw[l];	// bot_route 256: the vantage by the player's own habit too
		left += w[l];
	}
	if (left <= 0.f)
	{
		lst.w_claim_none++;
		return -1;
	}
	const int l = lane_draw(w, nl, left);
	const float *e = lanes_tab.pt[spot][l][lanes_tab.n_pts[spot][l] - 1];
	*taken |= 1u << l;
	for (int q = 0; q < nl; q++)
		if (!(*taken & (1u << q)) && Distance(e, lanes_tab.pt[spot][q][lanes_tab.n_pts[spot][q] - 1]) < LANE_CLAIM_R)
		{
			*taken |= 1u << q;
			lst.w_claim_out++;
		}
	lst.w_claim++;
	return l;
}

// bit 64: one lane for a bot with (rifle) or without the sniper rifle; taken holds the lanes drawn so far. pass 0: by weapon among
// lanes not taken (without the rifle: not a sniper lane); 1 and 2 (not a rifle carrier): by share x (1 - rifle share) among all lanes
// not taken, then among fitting lanes taken or not; 3: by share among lanes not taken; 4: by share
static int lane_pick(int spot, int nl, qboolean rifle, unsigned *taken, int *pass_out, const float *hw)
{
	float w[BM_LANES_MAX];
	for (int pass = 0; pass < 5; pass++)
	{
		if (rifle && (pass == 1 || pass == 2))
			continue;
		float left = 0.f;
		for (int l = 0; l < nl; l++)
		{
			const float sh = lanes_tab.share[spot][l], sn = lanes_tab.sn[spot][l];
			w[l] = pass >= 3 ? sh : rifle ? sh * sn : (pass != 1 && lane_sniper(spot, l)) ? 0.f : sh * (1.f - sn);
			if (pass != 2 && pass != 4 && (*taken & (1u << l)))
				w[l] = 0.f;
			if (hw[l] != 1.f)
				w[l] *= hw[l];
			left += w[l];
		}
		if (left <= 0.f)
			continue;
		const int l = lane_draw(w, nl, left);
		*taken |= 1u << l;
		*pass_out = pass;
		return l;
	}
	*pass_out = 4;
	return 0;
}

// bot_route 256: the team's lanes drawn jointly. Each assignment of distinct lanes to the bots not claimed weighs the product
// of each bot's weight: lane_pick's first pass (by weapon) times its player's habit times exp(-way to the first waypoint /
// LANEP_U), the matching's own terms. The sequential draw left a late bot the lanes its mates did not take, and the matching
// then traded lanes by distance: of the lanes the bots drew at 1.52 times the share of their player's habit, the ones they
// ran came to 1.09 (v5clone4 an/lane_real.py, 54 matches). False when there are fewer lanes than bots (the old way runs).
static float lj_w[LANE_MATCH_MAX][BM_LANES_MAX];
static int lj_n, lj_who[LANE_MATCH_MAX], lj_cur[LANE_MATCH_MAX], lj_pick[LANE_MATCH_MAX], lj_nl;
static double lj_tot, lj_u;
static qboolean lj_done;
static void lj_walk(int k, unsigned used, double w)
{
	if (lj_done)
		return;
	if (k == lj_n)
	{
		lj_tot += w;
		if (lj_u >= 0.0 && lj_tot >= lj_u)
		{
			memcpy(lj_pick, lj_cur, sizeof(lj_cur));
			lj_done = true;
		}
		return;
	}
	for (int l = 0; l < lj_nl; l++)
		if (!(used & (1u << l)) && lj_w[k][l] > 0.f)
		{
			lj_cur[k] = l;
			lj_walk(k + 1, used | (1u << l), w * lj_w[k][l]);
		}
}
static qboolean lane_joint(int spot, int nl, int nb, edict_t **bot, const qboolean *rifle, const qboolean *claimed,
	float hab[][BM_LANES_MAX], unsigned *taken, int *drawn)
{
	lj_n = 0;
	lj_nl = nl;
	for (int i = 0; i < nb; i++)
	{
		if (claimed[i])
			continue;
		const int k = lj_n++;
		lj_who[k] = i;
		float tot = 0.f;
		for (int pass = 0; pass < 2 && tot <= 0.f; pass++)
			for (int l = 0; l < nl; l++)
			{
				const float sh = lanes_tab.share[spot][l], sn = lanes_tab.sn[spot][l];
				float w = pass ? sh : rifle[i] ? sh * sn : lane_sniper(spot, l) ? 0.f : sh * (1.f - sn);
				if (*taken & (1u << l))
					w = 0.f;
				w *= hab[i][l] * expf(-dist2d(bot[i]->s.origin, lanes_tab.pt[spot][l][0]) / LANEP_U);
				lj_w[k][l] = w;
				tot += w;
			}
		if (tot <= 0.f)
			return false;
	}
	int free_l = 0;
	for (int l = 0; l < nl; l++)
		free_l += !(*taken & (1u << l));
	if (!lj_n || free_l < lj_n)
		return lj_n == 0;
	lj_tot = 0.0;
	lj_u = -1.0;
	lj_done = false;
	lj_walk(0, *taken, 1.0);
	if (lj_tot <= 0.0)
		return false;
	lj_u = lanes_rnd() * lj_tot;
	lj_tot = 0.0;
	lj_done = false;
	lj_walk(0, *taken, 1.0);
	if (!lj_done)
		return false;
	for (int k = 0; k < lj_n; k++)
	{
		drawn[lj_who[k]] = lj_pick[k];
		*taken |= 1u << lj_pick[k];
	}
	lst.joint++;
	return true;
}

static inline int cd_bits(void);
static void lanes_cd_switch(int spot, int nb, edict_t **bot, int *lane_of, const qboolean *claimed, unsigned out);
static void cdx_draw(int spot, int nb, edict_t **bot, int *lane_of, const qboolean *claimed, int *cdx_of, int *cdx_wp_of);
static int cdx_start_of[MAX_BOTS];	// bit 2097152: cdx_draw's start point of the approach for each bot drawn
static const float *lane_target(const slot_t *sl);

// The countdown of a new round, once per team: find the spawn spot, draw a lane per bot, and match bots to lanes
// bot_route 512: a lane a player ran is handed to a bot only as far as the bot can run it. Once a map, before the first draw, each
// lane's waypoints and the legs between them (every LANE_OK_STEP u) are tested for liquid at the waist (a person swims there; a
// bot's water escape may not get it out: tropical's lake, where lanes 0.5, 1.0 and 2.6 swim across, took 20 of l1's 25 STUCK and
// all 6 suicides when the joint draw handed them to their players, 3.7 times V51's bot-rounds in the lake) and for hurt
// triggers. The lane is cut at its last good waypoint; one with fewer than LANE_OK_MIN good waypoints is dropped (share 0), unless
// that would leave its spot fewer than LANE_OK_KEEP lanes.
#define LANE_OK_STEP 32.f
#define LANE_OK_MIN 2
#define LANE_OK_KEEP 5
#define LANE_OK_WAIST 4.f	// below the origin: pmove's waterlevel 2 (the bot swims)
static qboolean leg_hurt_at(const vec3_t p);
static struct { int lanes, cut, dropped, kept, wet, hurt, wps, wetstart; } lok;
static int lane_ok_bad(const float *p)
{
	vec3_t q = { p[0], p[1], p[2] - LANE_OK_WAIST };
	if (gi.pointcontents(q) & (CONTENTS_WATER | CONTENTS_SLIME | CONTENTS_LAVA))
		return 1;
	return leg_hurt_at(p) ? 2 : 0;
}
static void lanes_validate(void)
{
	lanes_checked = true;
	memset(&lok, 0, sizeof(lok));
	for (int s = 0; s < lanes_tab.n_spots; s++)
	{
		const int nl = lanes_tab.n_lanes[s];
		int live = 0;
		for (int l = 0; l < nl; l++)
			live += lanes_tab.share[s][l] > 0.f;
		for (int l = 0; l < nl; l++)
		{
			const int np = lanes_tab.n_pts[s][l];
			float (*pt)[3] = lanes_tab.pt[s][l];
			int good = np, why = 0, k0 = 0;
			lok.lanes++;
			while (k0 < np && lane_ok_bad(pt[k0]) == 1)
				k0++;	// people who start in the water (cliff2's spots 1 and 6): the lane leads the bot out; only a dry-to-wet step cuts
			if (k0 > 0)
				lok.wetstart++;
			for (int k = k0; k < np && good == np; k++)
			{
				if ((why = lane_ok_bad(pt[k])) != 0)
				{
					good = k;
					break;
				}
				if (k + 1 < np)
				{
					const float d = VectorDistance(pt[k], pt[k + 1]);
					const int ns = (int)(d / LANE_OK_STEP);
					for (int j = 1; j < ns; j++)
					{
						const float f = (float)j / ns;
						vec3_t q;
						for (int c = 0; c < 3; c++)
							q[c] = pt[k][c] + f * (pt[k + 1][c] - pt[k][c]);
						if ((why = lane_ok_bad(q)) != 0)
						{
							good = k + 1;	// the leg is wet: the lane ends at its start
							break;
						}
					}
				}
			}
			if (good == np)
				continue;
			lok.wet += why == 1;
			lok.hurt += why == 2;
			lok.wps += np - good;
			if (good < LANE_OK_MIN && live > LANE_OK_KEEP && lanes_tab.share[s][l] > 0.f)
			{
				lanes_tab.share[s][l] = 0.f;
				live--;
				lok.dropped++;
			}
			else if (good < LANE_OK_MIN)
			{
				lanes_tab.n_pts[s][l] = (unsigned char)(good > 0 ? good : 1);
				lok.kept++;
			}
			else
			{
				lanes_tab.n_pts[s][l] = (unsigned char)good;
				lok.cut++;
			}
			if (BOTLIB_RouteBits() & RT_DEBUG)
				gi.dprintf("BOTROUTE: lane %d.%d (share %.3f) %s at waypoint %d of %d (%s at %.0f %.0f %.0f)\n", s, l, lanes_tab.share[s][l],
					good < LANE_OK_MIN ? "dropped" : "cut", good, np, why == 1 ? "liquid" : "hurt", pt[good < np ? good : np - 1][0],
					pt[good < np ? good : np - 1][1], pt[good < np ? good : np - 1][2]);
		}
	}
	gi.dprintf("BOTROUTE: lanes checked on %s: %d lanes, cut %d, dropped %d, kept short %d (liquid %d, hurt %d, waypoints off %d; starting in water %d)\n",
		level.mapname, lok.lanes, lok.cut, lok.dropped, lok.kept, lok.wet, lok.hurt, lok.wps, lok.wetstart);
}

// bot_dial: the spot the other side starts from, -1 none
static int lanes_foe_spot(int team)
{
	double c[3] = { 0, 0, 0 };
	int n = 0, spot = -1;
	for (int p = 0; p < num_players; p++)
	{
		const edict_t *e = players[p];
		if (!e->inuse || !e->client || e->client->resp.team == team || e->client->resp.team < TEAM1 || e->client->resp.team > TEAM_TOP || e->deadflag != DEAD_NO || e->health <= 0)
			continue;
		for (int q = 0; q < 3; q++)
			c[q] += e->s.origin[q];
		n++;
	}
	float best = LANE_SPOT_R * LANE_SPOT_R;
	for (int s = 0; s < lanes_tab.n_spots && n; s++)
	{
		const float dx = lanes_tab.spot[s][0] - (float)(c[0] / n), dy = lanes_tab.spot[s][1] - (float)(c[1] / n), dz = 2.f * (lanes_tab.spot[s][2] - (float)(c[2] / n));
		if (dx * dx + dy * dy + dz * dz < best)
		{
			best = dx * dx + dy * dy + dz * dz;
			spot = s;
		}
	}
	return spot;
}

// bot_dial: the weights bot e's draw has without his own habits (lane_claim, lane_joint, lane_pick)
static void lanes_base(const edict_t *e, int spot, int nl, qboolean rifle, float *w)
{
	const qboolean by_wpn = (lanes_bits() & 64) && lanes_tab.version >= 2, near = (BOTLIB_RouteBits() & (RT_LANES | RT_LANEID)) == (RT_LANES | RT_LANEID);
	for (int pass = 0; pass < 3; pass++)
	{
		float tot = 0.f;
		for (int l = 0; l < nl; l++)
		{
			const float sh = lanes_tab.share[spot][l], sn = lanes_tab.sn[spot][l];
			w[l] = pass == 2 || !by_wpn ? sh : !rifle ? lane_sniper(spot, l) ? 0.f : sh * (1.f - sn) : pass || !(lanes_bits() & 128) || sn >= LANE_SN_MAX ? sh * sn : 0.f;
			if (near && !(rifle && pass == 0 && (lanes_bits() & 128)))
				w[l] *= expf(-dist2d(e->s.origin, lanes_tab.pt[spot][l][0]) / LANEP_U);
			tot += w[l];
		}
		if (tot > 0.f)
			return;
	}
}

static void lanes_round_start(const bm_row_t *r)
{
	if ((BOTLIB_RouteBits() & RT_LANEOK) && !lanes_checked)
		lanes_validate();
	const int team = r->team;
	if (team < 0 || team > TEAM_TOP || lanes_team_round[team] == round_id)
		return;
	lanes_team_round[team] = round_id;
	if (r->t >= 0.f)
		return;		// first seen after ACTION: not this round
	edict_t *bot[MAX_BOTS];
	int nb = 0, n = 0;
	double c[3] = { 0, 0, 0 };
	for (int p = 0; p < num_players; p++)
	{
		edict_t *e = players[p];
		if (!e->inuse || !e->client || e->client->resp.team != team || e->deadflag != DEAD_NO || e->health <= 0)
			continue;
		for (int q = 0; q < 3; q++)
			c[q] += e->s.origin[q];
		n++;
		const int j = (int)(e - g_edicts) - 1;
		if (e->is_bot && j >= 0 && j < MAX_BOTS)
			bot[nb++] = e;
	}
	if (!n || !nb)
		return;
	int spot = -1;
	float best = LANE_SPOT_R * LANE_SPOT_R;
	for (int s = 0; s < lanes_tab.n_spots; s++)
	{
		const float dx = lanes_tab.spot[s][0] - (float)(c[0] / n), dy = lanes_tab.spot[s][1] - (float)(c[1] / n), dz = 2.f * (lanes_tab.spot[s][2] - (float)(c[2] / n));
		const float d = dx * dx + dy * dy + dz * dz;
		if (d < best)
		{
			best = d;
			spot = s;
		}
	}
	if (spot < 0)
	{
		lst.no_spot++;
		return;
	}
	lst.team_draws++;
	const int nl = lanes_tab.n_lanes[spot];
	int lane_of[MAX_BOTS], drawn[MAX_BOTS];
	float w[BM_LANES_MAX];
	float left = 0.f;
	unsigned seen = 0;
	const qboolean by_wpn = (lanes_bits() & 64) && lanes_tab.version >= 2;
	qboolean rifle[MAX_BOTS], claimed[MAX_BOTS];
	unsigned taken = 0;
	float hab[MAX_BOTS][BM_LANES_MAX];
	const int foe = BOTLIB_DialBits(bot[0]) ? lanes_foe_spot(team) : -1;
	for (int i = 0; i < nb; i++)
	{
		rifle[i] = lane_rifle(bot[i]);
		claimed[i] = false;
		lanep_ratio(bot[i], spot, nl, hab[i]);
		if (foe >= 0)
		{
			lanes_base(bot[i], spot, nl, rifle[i], w);
			BOTLIB_DialLean(bot[i], spot, foe, nl, w, hab[i]);
		}
	}
	if ((lanes_bits() & 128) && lanes_tab.version >= 2)
		for (int i = 0; i < nb; i++)
			if (rifle[i] && (drawn[i] = lane_claim(spot, nl, &taken, hab[i])) >= 0)
			{
				claimed[i] = true;
				seen |= 1u << drawn[i];
				lst.distinct++;
			}
	const qboolean joint = (BOTLIB_RouteBits() & (RT_LANES | RT_LANEID)) == (RT_LANES | RT_LANEID) && nb <= LANE_MATCH_MAX &&
		lane_joint(spot, nl, nb, bot, rifle, claimed, hab, &taken, drawn);
	if (joint)
		for (int i = 0; i < nb; i++)
		{
			if (!(seen & (1u << drawn[i])))
			{
				seen |= 1u << drawn[i];
				lst.distinct++;
			}
		}
	else if (by_wpn)
	{
		for (int k = 0; k < 2; k++)		// rifle carriers first
			for (int i = 0; i < nb; i++)
				if (rifle[i] == !k && !claimed[i])
				{
					int pass;
					drawn[i] = lane_pick(spot, nl, rifle[i], &taken, &pass, hab[i]);
					lst.w_double += pass == 2;
					lst.w_blind += pass >= 3;
					if (!(seen & (1u << drawn[i])))
					{
						seen |= 1u << drawn[i];
						lst.distinct++;
					}
				}
	}
	for (int l = 0; l < nl && taken; l++)	// bit 128: the claimed lanes are drawn already
		left += w[l] = taken & (1u << l) ? 0.f : lanes_tab.share[spot][l];
	for (int i = 0; i < nb && !by_wpn && !joint; i++)
	{
		if (claimed[i])
			continue;
		if (left <= 0.f)
		{
			left = 0.f;
			for (int l = 0; l < nl; l++)
				left += w[l] = lanes_tab.share[spot][l];
		}
		float wi[BM_LANES_MAX], li = 0.f;
		for (int l = 0; l < nl; l++)
			li += wi[l] = w[l] * hab[i][l];
		const int l = (BOTLIB_RouteBits() & RT_LANES) && li > 0.f ? lane_draw(wi, nl, li) : lane_draw(w, nl, left);
		drawn[i] = l;
		left -= w[l];
		w[l] = 0.f;
		if (!(seen & (1u << l)))
		{
			seen |= 1u << l;
			lst.distinct++;
		}
	}
	// bots to the drawn lanes: the least total way to each lane's first waypoint; past LANE_MATCH_MAX bots in the order drawn
	lane_match_t m;
	m.n = nb < LANE_MATCH_MAX ? nb : LANE_MATCH_MAX;
	m.used = 0;
	m.best_cost = 1e30f;
	for (int i = 0; i < m.n; i++)
		for (int j = 0; j < m.n; j++)
			m.cost[i][j] = dist2d(bot[i]->s.origin, lanes_tab.pt[spot][drawn[j]][0]) + ((by_wpn && rifle[i] != rifle[j]) || claimed[i] != claimed[j] ? LANE_WPN_COST : 0.f) +
				lanep_cost(hab[i][drawn[j]]);
	if (!joint)
		lane_search(&m, 0, 0.f);
	for (int i = 0; i < nb; i++)
		lane_of[i] = i < m.n && !joint ? drawn[m.best[i]] : drawn[i];
	if ((cd_bits() & 80) == 80)
		lanes_cd_switch(spot, nb, bot, lane_of, claimed, taken);
	int cdx_of[MAX_BOTS], cdx_wp_of[MAX_BOTS], own_of[MAX_BOTS];
	for (int i = 0; i < nb; i++)
	{
		cdx_of[i] = cdx_wp_of[i] = -1;
		cdx_start_of[i] = 0;
		own_of[i] = lane_of[i];
	}
	if ((cd_bits() & 2064) == 2064 && cdx_n > 0)
		cdx_draw(spot, nb, bot, lane_of, claimed, cdx_of, cdx_wp_of);
	if (lanes_tab.version >= 2)
		for (int i = 0; i < nb; i++)
		{
			const qboolean sl = lane_sniper(spot, lane_of[i]);
			if (rifle[i])
			{
				lst.w_rifle++;
				lst.w_rifle_sn += sl;
			}
			else
			{
				lst.w_other++;
				lst.w_other_sn += sl;
			}
		}
	for (int i = 0; i < nb; i++)
	{
		slot_t *s = &slots[(int)(bot[i] - g_edicts) - 1];
		s->lane_on = true;
		s->lane_route = true;
		s->lane_round = round_id;
		s->lane_spot = spot;
		s->lane_id = lane_of[i];
		s->lane_wp = 0;
		s->lane_skips = s->lane_nopath = 0;
		s->lane_routed = -1;
		s->lane_reroute = false;
		s->lane_last_hard = -1;
		s->lane_best = 1e30f;
		s->lane_gain_frame = -1;
		s->cdx = cdx_of[i];
		s->cdx_wp = cdx_wp_of[i];
		s->cdx_round = cdx_of[i] >= 0 ? round_id : -1;
		s->cdx_start = cdx_of[i] >= 0 ? cdx_start_of[i] : 0;
		s->cdx_i0 = s->cdx_start;
		s->cdx_replans = 0;
		s->cdx_cool = 0;
		s->cdx_rr_frame = -1000;
		s->cdx_own = own_of[i];
		if (cdx_of[i] >= 0)
		{
			// the first route goes to the drop's run-up, not to the lane's first waypoint
			s->leg_head = true;
			s->leg_head_round = round_id;
			s->leg_head_best = 1e30f;
			s->leg_head_frame = r->frame;
			s->leg_skip_round = -1;
		}
		lst.assigned++;
		lpst.bots++;
		if (hab[i][0] != 1.f || (nl > 1 && hab[i][1] != 1.f))
		{
			lpst.with_data++;
			lpst.ratio += hab[i][lane_of[i]];
		}
		if (lanes_bits() & 256)
			gi.dprintf("LANEDBG draw round %d slot %d lane %d.%d rifle %d claimed %d\n", round_id, (int)(s - slots), spot, lane_of[i], rifle[i], claimed[i]);
	}
}

enum { PATH_LADDER, PATH_HARD, PATH_HARD_NO_LADDER };
static qboolean path_hard(const edict_t *self, int what);
static qboolean snp_sniper(const edict_t *self);
static void snp_nodes(void);
static void snp_set(slot_t *sl, int z, int frame);

static void lane_end(const edict_t *self, slot_t *sl, bm_bot_t *b, int frame, unsigned long *why)
{
	sl->lane_end_why = why == &lst.finished ? 0 : why == &lst.contact ? 1 : why == &lst.timed ? 2 : why == &lst.stalled ? 3 : 4;
	sl->lane_end_frame = frame;
	DLOG(static const char *const why_name[] = { "lane-done", "lane-contact", "lane-timed", "lane-stalled", "lane-hunt" };
		BOTLIB_DLogGoalEnd((edict_t *)self, why_name[sl->lane_end_why]));
	if (lanes_bits() & 256)
		gi.dprintf("LANEDBG end round %d slot %d lane %d.%d wp %d why %d frame %d\n", round_id, (int)(sl - slots), sl->lane_spot, sl->lane_id, sl->lane_wp,
			sl->lane_end_why, frame);
	// bit 8: the lane's route runs on after its end unless the model routes again; one with a hard link ahead is not left to run
	if ((lanes_bits() & 8) && self->bot.state == BOT_MOVE_STATE_MOVE && path_hard(self, PATH_HARD))
	{
		sl->lane_reroute = true;
		lst.rerouted++;
	}
	// bit 128: the sniper reached its vantage lane's end; with bot_snpos 2 its zone is the post, arrived now (else a post is drawn at
	// once by sniper share and the sniper walked off wfall's barn roof 1-2 s after getting there)
	if ((lanes_bits() & 128) && why == &lst.finished && (snpos_bits() & 2) && snz_ok && lanes_tab.sn[sl->lane_spot][sl->lane_id] >= LANE_SN_MAX &&
		snp_sniper(self) && b->zone_valid && b->zone >= 0 && b->zone < model->Z && b->zone < BM_SNZ_MAX_ZONES)
	{
		snp_nodes();
		if (snz_node[b->zone] != INVALID)
		{
			snp_set(sl, b->zone, frame);
			sl->snp_from = frame;
			sl->snp_until = frame + SNP_STAY;
			lst.w_held++;
		}
	}
	sl->lane_on = false;
	sl->lane_route = false;
	sl->leg_on = sl->leg_flat = false;
	sl->goal_round = -1;	// goal5 draws afresh
	if (b->next_decision > frame)
		b->next_decision = frame;
	(*why)++;
}

// A drop of LANE_EDGE_DROP or more within LANE_EDGE_R of the waypoint, in any of 8 directions; looked at once per waypoint and map
// A drop of LANE_EDGE_DROP or more within LANE_EDGE_R of p, in any of 8 directions; with water, also water under any of them
// within that depth (bit 8: campsite's and tropical's ponds by the lanes held bots that fell in, 2 in 3 of their extra stuck events)
static qboolean pos_at_edge(const float *p, qboolean water)
{
	for (int k = 0; k < 8; k++)
	{
		const float a = k * (float)M_PI / 4.f;
		vec3_t from, to;
		VectorSet(from, p[0] + LANE_EDGE_R * cosf(a), p[1] + LANE_EDGE_R * sinf(a), p[2]);
		VectorSet(to, from[0], from[1], p[2] - 24.f - LANE_EDGE_DROP);
		const trace_t tr = gi.trace(from, NULL, NULL, to, NULL, MASK_PLAYERSOLID);
		if (!tr.startsolid && !tr.allsolid && tr.fraction >= 1.f)
			return true;
		if (water && !tr.startsolid && !tr.allsolid)
		{
			const trace_t tw = gi.trace(from, NULL, NULL, tr.endpos, NULL, MASK_WATER);
			if (tw.fraction < 1.f || (tw.contents & MASK_WATER))
				return true;
		}
	}
	return false;
}

// lane_edge: 0 not looked at, else 1 | 2 at a drop | 4 at a drop or water
static qboolean lane_at_edge(int spot, int lane, int wp)
{
	unsigned char *e = &lane_edge[spot][lane][wp];
	if (!*e)
	{
		const float *p = lanes_tab.pt[spot][lane][wp];
		const qboolean drop = pos_at_edge(p, false);
		*e = 1 | (drop ? 6 : 0) | (!drop && (lanes_bits() & 8) && pos_at_edge(p, true) ? 4 : 0);
	}
	return (*e & 2) || ((lanes_bits() & 8) && (*e & 4));
}

// bot_countdown 131072: in the countdown a bot on its lane runs straight at its waypoint while the straight line on the ground holds
// (the hull, step by step, stairs up and down within a step, no edge, no deep water), hops and all, instead of the nav route's
// node-to-node line. The lane's waypoints are people's positions a second apart; bots' countdown paths turned 0.4-0.5 times a round
// against people's 0.14 and lost 40-75 u a round to that zigzag (urban2, tokyo, hazel, wfall, cliff2, rok). The line is tested again
// every other sample on the ground; a mate or a wall in it ends the run and the nav route takes over.
#define FLAT_MIN 96.f
#define FLAT_MAX 800.f
#define FLAT_DZ 64.f
#define FLAT_SAMPLES 30
static int path_hard_from = -1, path_hard_to = -1, path_hard_type = -1, path_hard_k = -1;	// the link path_hard found (LANEDBG)
// A ladder, any hard link, or a hard link but a ladder (PATH_*) within LANE_LADDER_LOOK nodes of the route ahead
// bot_countdown 2: a drop the bot gets to and lands from while falls are free is no hard link
static qboolean path_hard(const edict_t *self, int what)
{
	const bot_t *bt = &self->bot;
	const int end = bt->node_list_count < MAX_NODELIST ? bt->node_list_count : MAX_NODELIST;
	const float cd_free = what != PATH_LADDER && ((int)bot_countdown->value & 2) ? BOTLIB_CountdownFreeS(self) : 0.f;
	int prev = bt->current_node;
	vec3_t org;
	VectorCopy(self->s.origin, org);
	float run = prev != INVALID && prev >= 0 && prev < numnodes ? VectorDistance(org, nodes[prev].origin) : 0.f;
	for (int i = bt->node_list_current > 0 ? bt->node_list_current : 0, k = 0; i < end && k < LANE_LADDER_LOOK; i++, k++)
	{
		const int n = bt->node_list[i];
		if (n == INVALID || n < 0 || n >= numnodes)
			break;
		const int t = nodes[n].type;
		const qboolean ladder_node = t == NODE_LADDER || t == NODE_LADDER_UP || t == NODE_LADDER_DOWN;
		path_hard_from = prev;
		path_hard_to = n;
		path_hard_type = -1;
		path_hard_k = k;
		if (ladder_node && what != PATH_HARD_NO_LADDER)
			return true;
		if (prev != INVALID && prev >= 0 && prev < numnodes)
			for (int l = 0; l < nodes[prev].num_links; l++)
			{
				const int lt = nodes[prev].links[l].targetNodeType;
				if (nodes[prev].links[l].targetNode != n)
					continue;
				if (cd_free > 0.f && BOTLIB_NAV_CountdownDrop(cd_free, prev, n, lt, run / CD_SPEED))
					continue;
				if (BOTLIB_GapSill(prev, n))
					continue;
				path_hard_type = lt;
				if (what == PATH_HARD_NO_LADDER ? !ladder_node && lt != NODE_LADDER && lt != NODE_LADDER_UP && lt != NODE_LADDER_DOWN &&
					BOTLIB_NAV_LinkHard(prev, n, lt) : lt == NODE_LADDER || (what == PATH_HARD && BOTLIB_NAV_LinkHard(prev, n, lt)))
					return true;
			}
		if (prev != INVALID && prev >= 0 && prev < numnodes)
			run += VectorDistance(nodes[prev].origin, nodes[n].origin);
		prev = n;
	}
	return false;
}

// bot_countdown 2: while falls are free, a waypoint beside a plain drop (lane_edge bit 2; water alone is bit 4) that the bot gets to
// a second before they end is walked to: people stand at those edges in the countdown and drop from them
static qboolean lane_edge_free(const edict_t *self, int spot, int lane, int wp)
{
	if (!((int)bot_countdown->value & 2) || !(lane_edge[spot][lane][wp] & 2))
		return false;
	const float free_s = BOTLIB_CountdownFreeS(self);
	return free_s > 0.f && dist2d(self->s.origin, lanes_tab.pt[spot][lane][wp]) / CD_SPEED + 1.f <= free_s;
}

// bot_countdown 16: people's countdown drops are in their lanes (wfall: 14 of 50 lanes have a leg losing 190 u+ that ends by ACTION,
// a median 350-580 u of run in that second), but the lane follower routes each leg over the nav, where a drop is a hard link: the bot
// walks round or loses the lane at the ledge. While falls are free, a leg to a waypoint LEG_DROP+ below is run the way the person ran
// it, straight off the edge, when the straight line holds: walk (steps up and down) until the ground ends, fall at the bot's speed, land
// dry, off a hurt trigger, near a nav node, at the waypoint's height, walk on to it, all before the free falls end with LEG_MARGIN.
#define LEG_DROP 96.f
#define LEG_STEP 24.f
#define LEG_WALK_MAX 768.f
#define LEG_LAND_R 100.f		// a fall that carries past the waypoint lands this near it
#define LEG_LAND_UP 48.f		// the landing at most this over the waypoint (a step and a bit) ...
#define LEG_LAND_DOWN 128.f		// ... and this under it (a 1 s waypoint can be in the air)
#define LEG_NODE_R 128.f
#define LEG_MARGIN 0.25f		// the fall guard (bot_lcadrop) wants 0.3 s against LCA, which runs 0.1 s past BOTLIB_CountdownFreeS
#define LEG_SPEED_MAX 320.f
#define LEG_MAX_SAMPLES 40
#define LEG_VIA_EDGE 96.f		// bit 64: the ground may end this short of the takeoff waypoint (people's waypoints lie 1 s apart, often in the air)
#define LEG_PATH_MAX 1600.f		// bit 64: the run on the ground through the waypoints to the edge
#define LEG_PLAN_V 300.f		// bit 64: the speed a bot on its lane runs at in the countdown (it moves at 300-330 u/s; it stands at the first sample)
#define LEG_PLAN_LAST 4			// bit 64: legs that end by this waypoint (3 is ACTION) are planned
#define LEG_SWITCH_H 190.f		// bit 64: a lane whose countdown drop hurts after ACTION, from rest, may be swapped for one the bot can make
#define LEG_VIA_NEAR 480.f		// bit 64: the takeoff waypoint is run to straight from this near; from further the lane routes there over the nav
#define LEG_DETOUR 1.2f
#define LEG_JUMP_V 270.f		// bit 256: pmove's jump
#define LEG_JUMP_AHEAD 24.f		// bit 256: the jump goes off when the ground ends this far ahead
#define LEG_ALT_R1 128.f		// bit 1024: landings this far ...
#define LEG_ALT_R2 256.f		// ... and this far off the waypoint are tried			// bit 64: a route over the nav to a waypoint against the straight line (estimates only)
enum { LT_OK, LT_NEAR, LT_BLOCKED, LT_NOEDGE, LT_LATE, LT_WALL, LT_WET, LT_HURT, LT_HIGH, LT_LOW, LT_ONWARD, LT_NONODE, LT_EARLY, LT_FAR, LT_N };
static const char *const lt_name[LT_N] = { "ok", "near", "blocked", "no-edge", "late", "wall", "wet", "hurt", "high", "low", "onward", "no-node", "early", "far" };
static struct
{
	char map[64];
	unsigned long tests, why[LT_N], started, landed, late, abandoned, timeout, rounds_leg;
	unsigned long plans, plan_legs, switch_tries, switched, pwhy[LT_N], heads, head_stalls, takeoffs, takeoffs_none, jumps, alts;
	double fall_h;
	// bot_countdown 2048: team draws at a spot with drops, drops given, lane switched to one passing the landing, lane ends at the landing; legs
	// started, landed, late; given up before the edge (LT_*: late, or a line that does not hold within LANE_PASS_R of the takeoff, i.e. a turn
	// back at the edge), stalled on the way, abandoned on the run
	unsigned long cdx_teams, cdx_given, cdx_switched, cdx_ends, cdx_legs, cdx_landed, cdx_late, cdx_why[LT_N], cdx_edge, cdx_stalled, cdx_abandoned, cdx_reroutes;
	unsigned long cdx_back;	// bit 32768: given up, back on the lane drawn
	unsigned long cdx_replans;	// bit 2097152: legs ended on the approach, the drop planned again
	unsigned long cdx_held;		// bit 2097152: legs not started (a U-turn, or just after one ended)
	unsigned long straight;	// bit 16384: legs started from beyond LEG_VIA_NEAR or another level, straight to the run-up
	unsigned long flats, flat_broken, flat_samples;	// bit 131072: straight runs to a lane waypoint, ended because the line broke, samples on one
} lgs;

// bot_countdown 65536: a stand or crouch drop of less than CD_SMALL_DROP is no hard link for lane (and post) routes. Hazel's spawn at
// (-872, 104): lanes 4.0 and 4.1 leave it by a 40 u stand drop (nav 19 -> 1752); as a hard link it made every waypoint skip, the lane ended
// stalled at node 19 and the bot stood there about 3 s until ACTION (58 of 660 bot-rounds). Lane routes also paid LANE_HARD_COST for such
// steps and went round. Falls this small never hurt
#define CD_SMALL_DROP 96.f
static inline int cd_bits(void)
{
	return bot_countdown ? (int)bot_countdown->value : 0;
}

static const vec3_t leg_mins = { -16.f, -16.f, -24.f }, leg_maxs = { 16.f, 16.f, 32.f };

// p onto the ground within a step under it
static qboolean leg_ground_h(edict_t *self, vec3_t p, const float *mx)
{
	vec3_t dn;
	VectorSet(dn, p[0], p[1], p[2] - STEPSIZE - 1.f);
	const trace_t tr = gi.trace(p, leg_mins, mx, dn, self, MASK_PLAYERSOLID);
	if (tr.startsolid || tr.allsolid || tr.fraction >= 1.f || tr.plane.normal[2] < 0.7f)
		return false;
	VectorCopy(tr.endpos, p);
	return true;
}

static qboolean leg_step_down;	// bit 2048: on the way to the takeoff a step down of up to LEG_STEP_DOWN is walked on (people hop it)
#define LEG_STEP_DOWN 48.f

// One step of st along (ux, uy) on the ground, up a stair if need be. 1 on the ground, 0 blocked, -1 the ground ended (p is over it)
static const vec3_t leg_maxs_duck = { 16.f, 16.f, 4.f };
static int leg_walk_step_h(edict_t *self, vec3_t p, float ux, float uy, float st, const float *mx)
{
	vec3_t q;
	VectorSet(q, p[0] + ux * st, p[1] + uy * st, p[2]);
	if (gi.pointcontents(q) & MASK_WATER)
		return 0;	// water to the waist; shallower is a floor
	trace_t tr = gi.trace(p, leg_mins, mx, q, self, MASK_PLAYERSOLID);
	if (tr.startsolid || tr.allsolid)
		return 0;
	if (tr.fraction < 1.f)
	{
		vec3_t pu, qu;
		VectorSet(pu, p[0], p[1], p[2] + STEPSIZE);
		// bit 1048576: lift only as far as the ceiling lets, as pmove's step does (urban2's street drop: a doorway with a sill a few u
		// high and the lintel 2 u above the hull blocked the full lift, so every straight run to the run-up read blocked)
		if (cd_bits() & 1048576)
		{
			const trace_t tu = gi.trace(p, leg_mins, mx, pu, self, MASK_PLAYERSOLID);
			if (!tu.startsolid && !tu.allsolid)
				VectorCopy(tu.endpos, pu);
		}
		VectorSet(qu, q[0], q[1], pu[2]);
		tr = gi.trace(pu, leg_mins, mx, qu, self, MASK_PLAYERSOLID);
		if (tr.startsolid || tr.allsolid || tr.fraction < 1.f || !leg_ground_h(self, qu, mx))
			return 0;
		VectorCopy(qu, p);
		return 1;
	}
	VectorCopy(q, p);
	if (leg_ground_h(self, p, mx))
		return 1;
	if (leg_step_down)
	{
		vec3_t dn;
		VectorSet(dn, p[0], p[1], p[2] - LEG_STEP_DOWN);
		const trace_t td = gi.trace(p, leg_mins, mx, dn, self, MASK_PLAYERSOLID);
		if (!td.startsolid && !td.allsolid && td.fraction < 1.f && td.plane.normal[2] >= 0.7f)
		{
			VectorCopy(td.endpos, p);
			return 1;
		}
	}
	return -1;
}

// bit 1048576: where the standing hull is blocked, the crouched one may pass (urban2's ramp top: people crouch through a low opening
// to the street drop's run-up; the leg crouches there, BOTLIB_ModelLegSteer)
// bit 2097152: the hull slid from a by (vx, vy), clipped to the walls it meets as pmove's slide move does (4 bumps); the way it made
static float leg_slide(edict_t *self, vec3_t a, float vx, float vy, const float *mx)
{
	const float ux = vx, uy = vy;
	float made = 0.f;
	for (int k = 0; k < 4; k++)
	{
		const float len = sqrtf(vx * vx + vy * vy);
		if (len < 0.1f)
			break;
		vec3_t b;
		VectorSet(b, a[0] + vx, a[1] + vy, a[2]);
		const trace_t tr = gi.trace(a, leg_mins, mx, b, self, MASK_PLAYERSOLID);
		if (tr.allsolid || tr.startsolid)
			return made;
		made += tr.fraction * len;
		VectorCopy(tr.endpos, a);
		if (tr.fraction >= 1.f || fabsf(tr.plane.normal[2]) >= 0.7f)
			break;
		const float r = 1.f - tr.fraction;
		vx *= r;
		vy *= r;
		const float dn = (vx * tr.plane.normal[0] + vy * tr.plane.normal[1]) * 1.001f;
		vx -= dn * tr.plane.normal[0];
		vy -= dn * tr.plane.normal[1];
		if (vx * ux + vy * uy <= 0.f)
			break;
	}
	return made;
}

// bit 2097152: one step as pmove's step-slide move takes it: slid flat, or lifted a step (as far as the ceiling lets), slid and set down,
// whichever gets further; half the step made counts (a wall met at a slant is run along, as people's approach does)
static int leg_walk_step_s(edict_t *self, vec3_t p, float ux, float uy, float st, const float *mx)
{
	vec3_t q, a1, a2, pu;
	VectorSet(q, p[0] + ux * st, p[1] + uy * st, p[2]);
	if (gi.pointcontents(q) & MASK_WATER)
		return 0;
	VectorCopy(p, a1);
	const float m1 = leg_slide(self, a1, ux * st, uy * st, mx);
	float m2 = -1.f;
	if (m1 < st - 0.5f)
	{
		VectorSet(pu, p[0], p[1], p[2] + STEPSIZE);
		const trace_t tu = gi.trace(p, leg_mins, mx, pu, self, MASK_PLAYERSOLID);
		if (!tu.startsolid && !tu.allsolid)
		{
			VectorCopy(tu.endpos, a2);
			m2 = leg_slide(self, a2, ux * st, uy * st, mx);
			if (!leg_ground_h(self, a2, mx))
				m2 = -1.f;
		}
	}
	if (m2 > m1 + 0.5f && m2 >= 0.5f * st)
	{
		VectorCopy(a2, p);
		return 1;
	}
	if (m1 < 0.5f * st)
		return 0;
	VectorCopy(a1, p);
	if (leg_ground_h(self, p, mx))
		return 1;
	if (leg_step_down)
	{
		vec3_t dn;
		VectorSet(dn, p[0], p[1], p[2] - LEG_STEP_DOWN);
		const trace_t td = gi.trace(p, leg_mins, mx, dn, self, MASK_PLAYERSOLID);
		if (!td.startsolid && !td.allsolid && td.fraction < 1.f && td.plane.normal[2] >= 0.7f)
		{
			VectorCopy(td.endpos, p);
			return 1;
		}
	}
	return -1;
}

static int leg_walk_step1(edict_t *self, vec3_t p, float ux, float uy, float st)
{
	vec3_t p0;
	VectorCopy(p, p0);
	const qboolean sl = (cd_bits() & 2097152) != 0;
	const int s = sl ? leg_walk_step_s(self, p, ux, uy, st, leg_maxs) : leg_walk_step_h(self, p, ux, uy, st, leg_maxs);
	if (s != 0 || !(cd_bits() & 1048576))
		return s;
	VectorCopy(p0, p);
	return sl ? leg_walk_step_s(self, p, ux, uy, st, leg_maxs_duck) : leg_walk_step_h(self, p, ux, uy, st, leg_maxs_duck);
}

static qboolean leg_cdx_now;	// bit 2048: the test is a .cdx drop's

// bit 2097152, a .cdx drop's tests: a step up of STEPSIZE..LEG_HOP_H that pmove does not climb is hopped (people hop onto tokyo's spawn
// ledge, 24 -> 56, on the way to its drops). 2 = on the ground past it; 0 no
#define LEG_HOP_H 40.f
#define LEG_HOP_MIN 24.f	// a riser of a stair is no hop
static int leg_hop_h(edict_t *self, vec3_t p, float ux, float uy, float st, const float *mx)
{
	vec3_t pu, qu, dn, f;
	// to the face first, then over it
	VectorSet(f, p[0] + ux * st, p[1] + uy * st, p[2]);
	const trace_t tf = gi.trace(p, leg_mins, mx, f, self, MASK_PLAYERSOLID);
	if (tf.startsolid || tf.allsolid)
		return 0;
	st = 12.f;
	VectorSet(pu, tf.endpos[0] - ux * 0.5f, tf.endpos[1] - uy * 0.5f, p[2]);
	VectorCopy(pu, p);
	VectorSet(pu, p[0], p[1], p[2] + LEG_HOP_H);
	const trace_t tu = gi.trace(p, leg_mins, mx, pu, self, MASK_PLAYERSOLID);
	if (tu.startsolid || tu.allsolid || tu.fraction < 1.f)
		return 0;
	VectorSet(qu, p[0] + ux * st, p[1] + uy * st, pu[2]);
	const trace_t tr = gi.trace(pu, leg_mins, mx, qu, self, MASK_PLAYERSOLID);
	if (tr.startsolid || tr.allsolid || tr.fraction < 1.f)
		return 0;
	VectorSet(dn, qu[0], qu[1], p[2] + LEG_HOP_MIN);
	const trace_t td = gi.trace(qu, leg_mins, mx, dn, self, MASK_PLAYERSOLID);
	if (td.startsolid || td.allsolid || td.fraction >= 1.f || td.plane.normal[2] < 0.7f)
		return 0;
	VectorCopy(td.endpos, p);
	return 2;
}

// 3: hopped crouched (an opening over the step too low for the standing hull)
static int leg_hop_step(edict_t *self, vec3_t p, float ux, float uy, float st)
{
	vec3_t p0;
	VectorCopy(p, p0);
	if (leg_hop_h(self, p, ux, uy, st, leg_maxs))
		return 2;
	VectorCopy(p0, p);
	return leg_hop_h(self, p, ux, uy, st, leg_maxs_duck) ? 3 : 0;
}

// bit 2097152: a blocked step is tried again in thirds: a 24 u step meets two risers of a stair crossed at a slant (urban2's ramp from the
// south-east spawn read blocked, "clear at +32"), which pmove climbs one at a time
static int leg_walk_step(edict_t *self, vec3_t p, float ux, float uy, float st)
{
	vec3_t p0;
	VectorCopy(p, p0);
	int s = leg_walk_step1(self, p, ux, uy, st);
	if (s != 0 || !(cd_bits() & 2097152) || st < 12.f)
		return s;
	VectorCopy(p0, p);
	const int nsub = (int)ceilf(st / 4.f);	// pmove moves about 5 u a command at run speed
	s = 1;
	for (int k = 0; k < nsub && s == 1; k++)
		s = leg_walk_step1(self, p, ux, uy, st / nsub);
	if (s != 0 || !leg_cdx_now)
		return s;
	VectorCopy(p0, p);
	return leg_hop_step(self, p, ux, uy, st);
}

static qboolean leg_hurt_at(const vec3_t p)
{
	edict_t *list[32];
	vec3_t mn, mx;
	VectorSet(mn, p[0] - 40.f, p[1] - 40.f, p[2] - 40.f);
	VectorSet(mx, p[0] + 40.f, p[1] + 40.f, p[2] + 48.f);
	const int n = gi.BoxEdicts(mn, mx, list, 32, AREA_TRIGGERS);
	for (int i = 0; i < n; i++)
		if (list[i]->touch == hurt_touch)
			return true;
	return false;
}

static qboolean leg_node_near(edict_t *self, const vec3_t p)
{
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type == NODE_WATER || nodes[i].type == NODE_LADDER || fabsf(nodes[i].origin[2] - p[2]) > 64.f ||
			dist2d(nodes[i].origin, p) > LEG_NODE_R || !BOTLIB_NAV_InDryCore(i))
			continue;
		const trace_t tr = gi.trace(p, NULL, NULL, nodes[i].origin, self, MASK_PLAYERSOLID);
		if (tr.fraction >= 1.f)
			return true;
	}
	return false;
}

static float leg_dbg_t;
static qboolean leg_jump_now;	// bit 256: the tests below leave the edge with a jump, from the last step on the ground

// The straight line from start (on the ground, run0 u of run behind it) to `to` (LT_*); *fall_h the height it falls
static int leg_test_from(edict_t *self, const float *start, float run0, const float *to, float free_s, float *fall_h, float vmin)
{
	vec3_t p;
	VectorCopy(start, p);
	const float dx = to[0] - p[0], dy = to[1] - p[1], hd = sqrtf(dx * dx + dy * dy);
	if (hd < 2.f * LEG_STEP)
		return LT_NEAR;
	const float ux = dx / hd, uy = dy / hd;
	float v = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	v = v < vmin ? vmin : v > LEG_SPEED_MAX ? LEG_SPEED_MAX : v;
	float run = 0.f;
	for (;;)
	{
		if (run >= hd || run >= LEG_WALK_MAX)
			return LT_NOEDGE;
		const float st = hd - run < LEG_STEP ? hd - run : LEG_STEP;
		vec3_t last;
		VectorCopy(p, last);
		const int s = leg_walk_step(self, p, ux, uy, st);
		run += st;
		if (s == 0)
			return LT_BLOCKED;
		if (s < 0)
		{
			if (leg_jump_now)
			{
				VectorCopy(last, p);
				run -= st;
			}
			break;
		}
	}
	const float top = p[2];
	const float g = sv_gravity->value > 0.f ? sv_gravity->value : 800.f, dt = 0.05f;
	float vx = ux * v, vy = uy * v, vz = leg_jump_now ? LEG_JUMP_V : 0.f, t_fall = 0.f;
	int walls = 0;
	for (int k = 0;; k++)
	{
		if (k >= 60)
			return LT_LOW;
		vec3_t q;
		VectorSet(q, p[0] + vx * dt, p[1] + vy * dt, p[2] + vz * dt - 0.5f * g * dt * dt);
		const trace_t tr = gi.trace(p, leg_mins, leg_maxs, q, self, MASK_PLAYERSOLID);
		if (tr.startsolid || tr.allsolid)
			return LT_BLOCKED;
		t_fall += dt * tr.fraction;
		vz -= g * dt * tr.fraction;
		VectorCopy(tr.endpos, p);
		if (tr.fraction >= 1.f)
			continue;
		if (tr.plane.normal[2] >= 0.7f)
			break;
		// a steep face: slide along it as pmove does
		if (++walls > 20)
			return LT_WALL;
		const float dn = vx * tr.plane.normal[0] + vy * tr.plane.normal[1] + vz * tr.plane.normal[2];
		vx -= dn * tr.plane.normal[0];
		vy -= dn * tr.plane.normal[1];
		vz -= dn * tr.plane.normal[2];
	}
	*fall_h = top - p[2];
	leg_dbg_t = (run0 + run) / v + t_fall;
	if (leg_dbg_t + LEG_MARGIN > free_s)
		return LT_LATE;
	if (p[2] > to[2] + LEG_LAND_UP)
		return LT_HIGH;
	if (p[2] < to[2] - LEG_LAND_DOWN)
		return LT_LOW;
	// water on the way down is no matter (wfall's falls brush the waterfall); at the landing, water to the waist, lava or slime is
	vec3_t feet;
	VectorSet(feet, p[0], p[1], p[2] + leg_mins[2] + 1.f);
	if ((gi.pointcontents(p) & MASK_WATER) || (gi.pointcontents(feet) & (CONTENTS_LAVA | CONTENTS_SLIME)))
		return LT_WET;
	if (leg_hurt_at(p))
		return LT_HURT;
	// on from the landing to the waypoint, on the ground; a fall that carried past it lands near it
	const float ex = to[0] - p[0], ey = to[1] - p[1], ed = sqrtf(ex * ex + ey * ey);
	if (ex * ux + ey * uy < 0.f)
	{
		if (ed > LEG_LAND_R)
			return LT_ONWARD;
	}
	else if (ed > LEG_STEP)
	{
		float w = 0.f;
		while (w < ed - LEG_STEP)
		{
			const float st = ed - LEG_STEP - w < LEG_STEP ? ed - LEG_STEP - w : LEG_STEP;
			if (leg_walk_step(self, p, ex / ed, ey / ed, st) <= 0)
				return LT_ONWARD;
			w += st;
			if (st < 1.f)
				break;
		}
	}
	if (!leg_node_near(self, p))
		return LT_NONODE;
	return LT_OK;
}

static int leg_test(edict_t *self, const float *to, float free_s, float *fall_h)
{
	return leg_test_from(self, self->s.origin, 0.f, to, free_s, fall_h, CD_SPEED);
}

// bit 64: on the ground through via[0..nvia-1] (the ground may end only within LEG_VIA_EDGE of the last), then straight on to `to` as above
static int leg_path_test_from(edict_t *self, const float *start, const float (*via)[3], int nvia, const float *to, float free_s, float *fall_h)
{
	vec3_t p, last;
	VectorCopy(start, p);
	float run0 = 0.f;
	for (int i = 0; i < nvia; i++)
	{
		const float dx = via[i][0] - p[0], dy = via[i][1] - p[1], d = sqrtf(dx * dx + dy * dy);
		if (d < LEG_STEP)
			continue;
		float ux = dx / d, uy = dy / d;
		float w = 0.f;
		const qboolean re = (cd_bits() & 2097152) != 0;
		int guard = 0;
		while (w < d - 1.f)
		{
			float st = d - w < LEG_STEP ? d - w : LEG_STEP;
			if (re)
			{
				// bit 2097152: aimed at the via point from where the last step (slid along a wall) left it
				const float rx = via[i][0] - p[0], ry = via[i][1] - p[1], rd = sqrtf(rx * rx + ry * ry);
				if (rd < 1.f)
					break;
				if (++guard > 2 * (int)(d / LEG_STEP) + 8)
					return LT_BLOCKED;	// slid about without getting there
				ux = rx / rd;
				uy = ry / rd;
				st = rd < LEG_STEP ? rd : LEG_STEP;
				w = d - rd;
			}
			VectorCopy(p, last);
			leg_step_down = leg_cdx_now && (i < nvia - 1 || d - w > 2.f * LEG_VIA_EDGE);
			const int s = leg_walk_step(self, p, ux, uy, st);
			leg_step_down = false;
			if (s == 0 && leg_cdx_now && (cd_bits() & 128))
			{
				// debug: how high the obstacle is (the hull clears it at +h)
				int hc = -1;
				for (int h = 24; h <= 72 && hc < 0; h += 8)
				{
					vec3_t pu, qu;
					VectorSet(pu, p[0], p[1], p[2] + h);
					VectorSet(qu, p[0] + ux * st, p[1] + uy * st, p[2] + h);
					const trace_t th = gi.trace(pu, leg_mins, leg_maxs, qu, self, MASK_PLAYERSOLID);
					if (!th.startsolid && !th.allsolid && th.fraction >= 1.f)
						hc = h;
				}
				gi.dprintf("BOTCDXDBG blocked at %.0f %.0f %.0f toward %.0f %.0f %.0f (via %d of %d, %.0f u in): clear at +%d\n", p[0], p[1], p[2], via[i][0], via[i][1], via[i][2], i, nvia, w, hc);
			}
			if (s == 0)
				return LT_BLOCKED;
			if (s < 0)
			{
				if (i < nvia - 1 || d - w > LEG_VIA_EDGE)
					return LT_EARLY;
				VectorCopy(last, p);	// the edge before the takeoff waypoint: on from here
				break;
			}
			w += st;
			if (re)
				w = d - dist2d(p, via[i]);
		}
		run0 += w;
		if (run0 > LEG_PATH_MAX)
			return LT_NOEDGE;
	}
	return leg_test_from(self, p, run0, to, free_s, fall_h, LEG_PLAN_V);
}

static int leg_path_test(edict_t *self, const float (*via)[3], int nvia, const float *to, float free_s, float *fall_h)
{
	return leg_path_test_from(self, self->s.origin, via, nvia, to, free_s, fall_h);
}

// bit 256: a run off the edge that lands in water, on another level or short of the waypoint may make it with a jump off the edge, as
// people's do (wfall's pool); leg_jumped tells whether the last test needed one
static qboolean leg_jumped;
static vec3_t leg_plan_to;	// leg_plan: the landing its test aimed at (bit 1024: a little off the waypoint)
static int leg_try_jump(int t, edict_t *self, const float (*via)[3], int nvia, const float *to, float free_s, float *fall_h)
{
	leg_jumped = false;
	if (!(cd_bits() & 256) || (t != LT_WET && t != LT_HIGH && t != LT_LOW && t != LT_ONWARD && t != LT_WALL))
		return t;
	const float dbg = leg_dbg_t;
	float hj = 0.f;
	leg_jump_now = true;
	const int tj = leg_path_test(self, via, nvia, to, free_s, &hj);
	leg_jump_now = false;
	if (tj != LT_OK)
	{
		leg_dbg_t = dbg;
		return t;
	}
	*fall_h = hj;
	leg_jumped = true;
	return LT_OK;
}

// bit 64: where the lane's countdown drop leaves the ground. The drop is the lane's first leg (k to k+1, by LEG_PLAN_LAST) losing LEG_DROP+;
// its takeoff the edge a walk from waypoint k, or from k-1 when k is in the air past the edge (people's waypoints lie a second apart),
// toward k+1 comes to. Looked at once per lane and map
static const leg_tk_t *leg_takeoff(edict_t *self, int spot, int lane)
{
	leg_tk_t *c = &leg_tk[spot][lane];
	if (c->st)
		return c->st == 2 ? c : NULL;
	c->st = 1;
	const int np = lanes_tab.n_pts[spot][lane];
	float (*pt)[3] = lanes_tab.pt[spot][lane];
	int k = 0;
	for (; k + 1 < np && k + 1 <= LEG_PLAN_LAST; k++)
		if (pt[k][2] - pt[k + 1][2] >= LEG_DROP)
			break;
	if (k + 1 >= np || k + 1 > LEG_PLAN_LAST)
		return NULL;
	for (int j = k; j >= k - 1 && j >= 0; j--)
	{
		vec3_t p, dn, last;
		VectorCopy(pt[j], p);
		VectorSet(dn, p[0], p[1], p[2] - 64.f);
		const trace_t tr = gi.trace(p, leg_mins, leg_maxs, dn, self, MASK_PLAYERSOLID);
		if (tr.startsolid || tr.allsolid || tr.fraction >= 1.f || tr.plane.normal[2] < 0.7f)
			continue;
		VectorCopy(tr.endpos, p);
		const float dx = pt[k + 1][0] - p[0], dy = pt[k + 1][1] - p[1], d = sqrtf(dx * dx + dy * dy);
		if (p[2] - pt[k + 1][2] < LEG_DROP || d < 2.f * LEG_STEP)
			continue;
		int st = 1;
		VectorCopy(p, last);
		for (float run = 0.f; run < LEG_WALK_MAX && st > 0; run += LEG_STEP)
		{
			VectorCopy(p, last);
			st = leg_walk_step(self, p, dx / d, dy / d, LEG_STEP);
		}
		if (st >= 0 || last[2] - pt[k + 1][2] < LEG_DROP)
			continue;
		c->st = 2;
		c->k = (signed char)k;
		VectorCopy(last, c->t);
		lgs.takeoffs++;
		if (cd_bits() & 128)
			gi.dprintf("BOTCDLEGDBG takeoff spot %d lane %d k %d from wp %d at %.0f %.0f %.0f to %.0f %.0f %.0f\n", spot, lane, k, j, c->t[0], c->t[1], c->t[2],
				pt[k + 1][0], pt[k + 1][1], pt[k + 1][2]);
		return c;
	}
	lgs.takeoffs_none++;
	return NULL;
}

// bit 64: the lane's countdown drop for a bot heading for waypoint from_wp. LT_N: none, or the lane is past it; LT_LATE: the estimate
// (straight to the takeoff, LEG_DETOUR for a route over the nav, at LEG_PLAN_V, and the fall) does not land in time; LT_FAR: on to the
// takeoff (further than LEG_VIA_NEAR or on another level); else the test of the run through the takeoff and off the edge
// The run to the takeoff tko and off its edge to land (LT_* as leg_plan's); via[] the takeoff when the bot runs through it first
// bit 2048: pts[0..np-1] people's approach to the takeoff, the takeoff last; *i0 the first the bot has not passed (the head target when far)
static int leg_plan_at(edict_t *self, const float (*pts)[3], int np, int *i0, const float *land, float free_s, float (*via)[3], int *nvia, float *fall_h)
{
	const float *o = self->s.origin, *tko = pts[np - 1];
	int i = 0;
	if ((cd_bits() & 2097152) && np > 2)
	{
		// bit 2097152: the last point of people's approach the bot is at (64 u) or past along the stretch to the next and near it; the run from
		// the bot to a point it stands beside can read blocked (urban2's spawn)
		for (int j = np - 2; j >= 0; j--)
		{
			const float sx = pts[j + 1][0] - pts[j][0], sy = pts[j + 1][1] - pts[j][1], sd = sqrtf(sx * sx + sy * sy) + 0.01f;
			const float along = ((o[0] - pts[j][0]) * sx + (o[1] - pts[j][1]) * sy) / sd, side = fabsf((o[0] - pts[j][0]) * sy - (o[1] - pts[j][1]) * sx) / sd;
			if (fabsf(o[2] - pts[j][2]) < 48.f && (dist2d(o, pts[j]) < 64.f || (along > 0.f && along < sd && side < 48.f)))
			{
				i = j + 1;
				break;
			}
		}
		if (!i)	// off people's path (another spawn of the spot): the first point it is nearer to the next than that one is
			while (i < np - 1 && dist2d(o, pts[i + 1]) < dist2d(pts[i], pts[i + 1]))
				i++;
	}
	else
		while (i < np - 1 && dist2d(o, pts[i + 1]) < dist2d(pts[i], pts[i + 1]))
			i++;
	*i0 = i;
	const float d = dist2d(o, pts[i]), g = sv_gravity->value > 0.f ? sv_gravity->value : 800.f;
	float rest = 0.f;
	for (int j = i; j < np - 1; j++)
		rest += dist2d(pts[j], pts[j + 1]);
	// bit 2048 (np > 1): at the bot's own pace, as the run's test takes it
	float v = LEG_PLAN_V;
	if (np > 1)
	{
		v = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
		v = v < LEG_PLAN_V ? LEG_PLAN_V : v > LEG_SPEED_MAX ? LEG_SPEED_MAX : v;
	}
	const float t_fall = sqrtf(2.f * fmaxf(tko[2] - land[2], 0.f) / g);
	leg_dbg_t = ((d > LEG_VIA_NEAR ? d * LEG_DETOUR : d) + rest) / v + t_fall;
	*nvia = 0;
	// bit 2048: a bot already on the takeoff's level and near it may run straight through the takeoff, short of the run-up point
	if (np > 1 && i < np - 1 && dist2d(o, tko) <= LEG_VIA_NEAR && fabsf(o[2] - tko[2]) <= 40.f)
	{
		const float dbg = leg_dbg_t;
		vec3_t v1[1];
		VectorCopy(tko, v1[0]);
		const int td = leg_try_jump(leg_path_test(self, (const float (*)[3])v1, 1, land, free_s, fall_h), self, (const float (*)[3])v1, 1, land, free_s, fall_h);
		if (td == LT_OK)
		{
			VectorCopy(tko, via[0]);
			*nvia = 1;
			VectorCopy(land, leg_plan_to);
			return LT_OK;
		}
		leg_dbg_t = dbg;
	}
	// bit 16384: from further or another level, the straight run to the run-up point (or the lane's takeoff) when it holds on the ground
	// step by step (the hull, stairs up, steps down for a .cdx drop), then through the takeoff and off the edge, landing in time: people run
	// there straight where the nav route detours (urban2's street drop: the nearest bot came to its run-up 0.3-0.4 s late)
	if ((cd_bits() & 16384) && (d > LEG_VIA_NEAR || fabsf(o[2] - pts[i][2]) > 40.f))
	{
		const float dbg = leg_dbg_t;
		float v2[LEG_VIA_MAX][3];
		int n2 = 0;
		for (int j = i; j < np && n2 < LEG_VIA_MAX; j++)
		{
			VectorCopy(pts[j], v2[n2]);
			n2++;
		}
		float h2 = 0.f;
		const int ts = leg_try_jump(leg_path_test(self, (const float (*)[3])v2, n2, land, free_s, &h2), self, (const float (*)[3])v2, n2, land, free_s, &h2);
		if (cd_bits() & 128)
			gi.dprintf("BOTCDXDBG straight from %.0f %.0f %.0f via %d to %.0f %.0f %.0f free %.1f: %s\n", o[0], o[1], o[2], n2, v2[0][0], v2[0][1], v2[0][2], free_s, lt_name[ts]);
		if (ts == LT_OK)
		{
			memcpy(via, v2, sizeof(v2));
			*nvia = n2;
			*fall_h = h2;
			VectorCopy(land, leg_plan_to);
			lgs.straight++;
			return LT_OK;
		}
		leg_dbg_t = dbg;
	}
	if (leg_dbg_t + LEG_MARGIN > free_s)
		return LT_LATE;
	if (d > LEG_VIA_NEAR || fabsf(o[2] - pts[i][2]) > 40.f)
		return LT_FAR;
	if (np > 1)
		for (int j = i; j < np && *nvia < LEG_VIA_MAX; j++)
		{
			VectorCopy(pts[j], via[*nvia]);
			(*nvia)++;
		}
	else
	{
		const float ax = tko[0] - o[0], ay = tko[1] - o[1], lx = land[0] - tko[0], ly = land[1] - tko[1];
		if (ax * ax + ay * ay >= 4.f * LEG_STEP * LEG_STEP && ax * lx + ay * ly > 0.f)
		{
			VectorCopy(tko, via[0]);
			*nvia = 1;
		}
	}
	VectorCopy(land, leg_plan_to);
	const int t = leg_try_jump(leg_path_test(self, (const float (*)[3])via, *nvia, land, free_s, fall_h), self, (const float (*)[3])via, *nvia, land, free_s,
		fall_h);
	// bit 1024: a line that lands in water, on another level or where the bot cannot walk on may land well a little off the waypoint (wfall's
	// pool lies in the line people clear at strafe-jump speed): dry floor at its height LEG_ALT_R1 or LEG_ALT_R2 from it, 8 ways each
	if (!(cd_bits() & 1024) || (t != LT_WET && t != LT_HIGH && t != LT_LOW && t != LT_ONWARD && t != LT_WALL && t != LT_NOEDGE && t != LT_HURT))
		return t;
	const float dbg = leg_dbg_t;
	for (int r = 0; r < 2; r++)
		for (int a = 0; a < 8; a++)
		{
			const float rad = r ? LEG_ALT_R2 : LEG_ALT_R1, ang = a * (float)M_PI / 4.f + (r ? (float)M_PI / 8.f : 0.f);
			vec3_t c, up, dn, feet;
			VectorSet(c, land[0] + rad * cosf(ang), land[1] + rad * sinf(ang), land[2]);
			VectorSet(up, c[0], c[1], c[2] + 32.f);
			VectorSet(dn, c[0], c[1], c[2] - 96.f);
			const trace_t tr = gi.trace(up, leg_mins, leg_maxs, dn, self, MASK_PLAYERSOLID | MASK_WATER);
			if (tr.startsolid || tr.allsolid || tr.fraction >= 1.f || tr.plane.normal[2] < 0.7f || (tr.contents & MASK_WATER) ||
				fabsf(tr.endpos[2] - land[2]) > LEG_LAND_UP)
				continue;
			VectorSet(feet, tr.endpos[0], tr.endpos[1], tr.endpos[2] + leg_mins[2] + 1.f);
			if (gi.pointcontents(feet) & (MASK_WATER | CONTENTS_LAVA | CONTENTS_SLIME))
				continue;
			float h = 0.f;
			const int ta = leg_try_jump(leg_path_test(self, (const float (*)[3])via, *nvia, tr.endpos, free_s, &h), self, (const float (*)[3])via, *nvia, tr.endpos,
				free_s, &h);
			if (ta == LT_OK)
			{
				*fall_h = h;
				VectorCopy(tr.endpos, leg_plan_to);
				lgs.alts++;
				return LT_OK;
			}
		}
	leg_dbg_t = dbg;
	return t;
}

static int leg_plan(edict_t *self, int spot, int lane, int from_wp, float free_s, int *k_out, float (*via)[3], int *nvia, float *fall_h)
{
	const leg_tk_t *tk = leg_takeoff(self, spot, lane);
	if (!tk || tk->k + 1 < from_wp)
		return LT_N;
	*k_out = tk->k;
	int i0;
	return leg_plan_at(self, (const float (*)[3])tk->t, 1, &i0, lanes_tab.pt[spot][lane][tk->k + 1], free_s, via, nvia, fall_h);
}

static void leg_stats_map(void);

// bot_countdown 2048 (with 16): people's countdown drops that gain most are often in no lane or nav link (urban2's street drop from the
// south-east spawn: 18% of that spot's player-rounds take it, bots never; v5 moves). <bot_model_dir>/<map>.cdx lists them by spawn spot
// with people's rate there. At the team's lane draw a drop goes to the bots nearest its takeoff, as
// many as people's rate gives, and runs as a lane leg (bit 64): the lane's route goes to the takeoff, the run off the edge starts when the
// leg test holds (dry landing near a nav node, 0.25 s before falls hurt). After the landing the lane goes on from the waypoint nearest it.
#define CDX_TK_BACK 160.f	// people's takeoff (last ground sample, or a jump apex past the lip) moved back toward the spawn this far to find its floor
#define CDX_LANE_R 400.f	// a lane of the spot whose waypoint 1..CDX_LANE_WP lies this near the landing carries on after it
#define CDX_LANE_WP 6
#define CDX_START_S 0.4f
#define CDX_TEST_NEAR 64.f	// a run that does not hold from this near the run-up point (or the takeoff) is given up
#define CDX_RUNUP_D 192.f	// the run-up point lies at most this far behind the takeoff	// bots stand about this long after the spawn fall before the lane takes them

static void cdx_load(void)
{
	cdx_n = 0;
	if (!(cd_bits() & 2048) || !bot_model_dir || !bot_model_dir->string[0])
		return;
	char path[512], ln[512];
	Q_snprintf(path, sizeof(path), "%s/%s.cdx", bot_model_dir->string, level.mapname);
	FILE *f = fopen(path, "r");
	if (!f)
	{
		Com_Printf("BOTCDX map %s: no %s\n", level.mapname, path);
		return;
	}
	int bad = 0, nospot = 0;
	while (fgets(ln, sizeof(ln), f) && cdx_n < CDX_MAX)
	{
		cdx_t *c = &cdx_tab[cdx_n];
		if (ln[0] == '#' || ln[0] == '\n')
			continue;
		float t0, t1, vmax, nn;
		const int got = sscanf(ln, "drop %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f", &c->sp[0], &c->sp[1], &c->sp[2], &c->t0[0], &c->t0[1], &c->t0[2],
			&c->land[0], &c->land[1], &c->land[2], &c->share, &t0, &t1, &vmax, &nn, &c->a[0][0], &c->a[0][1], &c->a[0][2], &c->a[1][0], &c->a[1][1], &c->a[1][2]);
		if (got < 10 || c->share <= 0.f || c->share > 1.f)
		{
			bad++;
			continue;
		}
		c->np = got >= 20 ? 2 : 0;	// the file lists 0.4 s then 0.8 s before; pts runs 0.8, 0.4, takeoff
		c->spot = -1;
		float best = LANE_SPOT_R * LANE_SPOT_R;
		for (int k = 0; k < lanes_tab.n_spots; k++)
		{
			const float dx = lanes_tab.spot[k][0] - c->sp[0], dy = lanes_tab.spot[k][1] - c->sp[1], dz = 2.f * (lanes_tab.spot[k][2] - c->sp[2]);
			if (dx * dx + dy * dy + dz * dz < best)
			{
				best = dx * dx + dy * dy + dz * dz;
				c->spot = k;
			}
		}
		if (c->spot < 0)
		{
			nospot++;
			continue;
		}
		c->st = 0;
		cdx_n++;
	}
	fclose(f);
	Com_Printf("BOTCDX map %s: %d drops from %s (unreadable %d, no lane spot %d)\n", level.mapname, cdx_n, path, bad, nospot);
	if ((cd_bits() & 2097152) && cdx_n > 0)
		cdxa_load();
	cdx_dial_n = 0;
	if (!(cd_bits() & 8192))
		return;
	Q_snprintf(path, sizeof(path), "%s/cddial.txt", bot_model_dir->string);
	f = fopen(path, "r");
	if (!f)
	{
		Com_Printf("BOTCDX dial: no %s, every persona at 1\n", path);
		return;
	}
	while (fgets(ln, sizeof(ln), f) && cdx_dial_n < CDX_DIAL_MAX)
	{
		float v, n, hop = 1.f;
		char id[32];
		const int got = ln[0] == '#' ? 0 : sscanf(ln, "%31s %f %f %f", id, &v, &n, &hop);
		if (got < 2 || v <= 0.f || v > 4.f)
			continue;
		Q_strlcpy(cdx_dial[cdx_dial_n].id, id, sizeof(cdx_dial[0].id));
		cdx_dial[cdx_dial_n].hop = got >= 4 && hop > 0.f && hop <= 4.f ? hop : 1.f;
		cdx_dial[cdx_dial_n++].f = v;
	}
	fclose(f);
	Com_Printf("BOTCDX dial: %d personas from %s\n", cdx_dial_n, path);
}

// bit 2097152: <bot_model_dir>/<map>.cdxa, one line a drop: appr <takeoff x y z as in the .cdx row> <n> <x y z ducked> * n (people's medoid
// path to it)
static void cdxa_load(void)
{
	char path[512];
	Q_snprintf(path, sizeof(path), "%s/%s.cdxa", bot_model_dir->string, level.mapname);
	FILE *f = fopen(path, "r");
	if (!f)
	{
		Com_Printf("BOTCDX map %s: no %s, approaches as computed\n", level.mapname, path);
		return;
	}
	static char ln[8192];
	int got = 0;
	while (fgets(ln, sizeof(ln), f))
	{
		if (strncmp(ln, "appr ", 5))
			continue;
		char *q = ln + 5, *e;
		float t[3];
		int n, ok = 1;
		for (int k = 0; k < 3 && ok; k++)
		{
			t[k] = strtof(q, &e);
			ok = e != q;
			q = e;
		}
		n = (int)strtol(q, &e, 10);
		if (!ok || e == q || n < 2)
			continue;
		q = e;
		cdx_t *c = NULL;
		for (int i = 0; i < cdx_n && !c; i++)
			if (fabsf(cdx_tab[i].t0[0] - t[0]) < 2.f && fabsf(cdx_tab[i].t0[1] - t[1]) < 2.f && fabsf(cdx_tab[i].t0[2] - t[2]) < 2.f && !cdx_tab[i].appr_n)
				c = &cdx_tab[i];
		if (!c)
			continue;
		const int skip = n > CDXA_PTS ? n - CDXA_PTS : 0;	// the end nearest the takeoff counts
		int m = 0;
		for (int j = 0; j < n && ok; j++)
		{
			float v[4];
			for (int k = 0; k < 4 && ok; k++)
			{
				v[k] = strtof(q, &e);
				ok = e != q;
				q = e;
			}
			if (ok && j >= skip)
			{
				VectorCopy(v, c->appr[m]);
				m++;
			}
		}
		c->appr_n = ok ? m : 0;
		got += ok;
	}
	fclose(f);
	Com_Printf("BOTCDX map %s: %d approaches from %s\n", level.mapname, got, path);
}

// bot_countdown 4194304 (drill): each round the teams spawn at the spots of the map's drops in turn (the spawn point nearest a drop's
// spawn spot), so every listed drop is drawn often (a_team.c SpawnPlayers)
void BOTLIB_ModelDrillSpawns(edict_t **team_spawn, int nteams, edict_t **pot, int npot)
{
	static int turn;
	if (!(cd_bits() & 4194304) || !(cd_bits() & 2048) || cdx_n <= 0 || npot <= 0)
		return;
	int rep[CDX_MAX], nr = 0;
	for (int i = 0; i < cdx_n; i++)
	{
		if (cdx_tab[i].st == 1)
			continue;
		qboolean seen = false;
		for (int k = 0; k < nr && !seen; k++)
			seen = cdx_tab[rep[k]].spot == cdx_tab[i].spot;
		if (!seen)
			rep[nr++] = i;
	}
	if (!nr)
		return;
	for (int t = 0; t < nteams; t++)
	{
		const float *sp = cdx_tab[rep[turn++ % nr]].sp;
		edict_t *best = NULL;
		float bd = 384.f * 384.f;
		for (int i = 0; i < npot; i++)
		{
			const float dx = pot[i]->s.origin[0] - sp[0], dy = pot[i]->s.origin[1] - sp[1], dz = 2.f * (pot[i]->s.origin[2] - sp[2]);
			qboolean taken = false;
			for (int o = 0; o < t; o++)
				taken |= team_spawn[o] == pot[i];
			if (!taken && dx * dx + dy * dy + dz * dz < bd)
			{
				bd = dx * dx + dy * dy + dz * dz;
				best = pot[i];
			}
		}
		if (best)
			team_spawn[t] = best;
	}
}

// bot_countdown 8192 with bot_hop 2: how readily the bot's player hops, against the average (cddial.txt's 4th column; 1 without data)
float BOTLIB_ModelHopDial(const edict_t *e)
{
	if (!(cd_bits() & 8192) || !cdx_dial_n || !e || !e->bot.skill.persona)
		return 1.f;
	const bot_persona_t *p = BOTLIB_PERSONA_Get(e->bot.skill.persona);
	if (!p)
		return 1.f;
	for (int i = 0; i < cdx_dial_n; i++)
		if (!Q_stricmp(cdx_dial[i].id, p->id))
			return cdx_dial[i].hop;
	return 1.f;
}

static float cdx_dial_of(const edict_t *e)
{
	if (!(cd_bits() & 8192) || !cdx_dial_n || !e->bot.skill.persona)
		return 1.f;
	const bot_persona_t *p = BOTLIB_PERSONA_Get(e->bot.skill.persona);
	if (!p)
		return 1.f;
	for (int i = 0; i < cdx_dial_n; i++)
		if (!Q_stricmp(cdx_dial[i].id, p->id))
			return cdx_dial[i].f;
	return 1.f;
}

// bit 2097152: the tests of a .cdx drop's run read the map, not the players on it: mates at the spawn and on the same approach blocked the
// walk from the spawn (urban2's street drop, "blocked" 20 u from the spawn) and abandoned legs on the run. Players are taken out of the
// world for the test (off) and put back (on)
static int ghost_n;
static edict_t *ghost_e[MAX_CLIENTS];
SEAT_STATE(ghost_e, 1)
static solid_t ghost_s[MAX_CLIENTS];
SEAT_STATE(ghost_s, 1)
static void legs_ghost(qboolean off)
{
	if (!(cd_bits() & 2097152))
		return;
	if (off)
	{
		ghost_n = 0;
		for (int i = 1; i <= game.maxclients && ghost_n < MAX_CLIENTS; i++)
		{
			edict_t *e = &g_edicts[i];
			if (!e->inuse || e->solid == SOLID_NOT)
				continue;
			ghost_s[ghost_n] = e->solid;
			ghost_e[ghost_n++] = e;
			e->solid = SOLID_NOT;
			gi.linkentity(e);
		}
		return;
	}
	for (int i = 0; i < ghost_n; i++)
	{
		ghost_e[i]->solid = ghost_s[i];
		gi.linkentity(ghost_e[i]);
	}
	ghost_n = 0;
}

// bit 2097152: out on the floor under people's point a (the crouched hull where only it fits: a low opening); false over a gap or water
static qboolean cdxa_floor(edict_t *e, const float *a, vec3_t out)
{
	vec3_t p, dn;
	VectorSet(p, a[0], a[1], a[2] + 8.f);
	VectorSet(dn, a[0], a[1], a[2] - 72.f);
	trace_t tr = gi.trace(p, leg_mins, leg_maxs, dn, e, MASK_PLAYERSOLID);
	if (tr.startsolid || tr.allsolid)
	{
		VectorSet(p, a[0], a[1], a[2] + 2.f);
		tr = gi.trace(p, leg_mins, leg_maxs_duck, dn, e, MASK_PLAYERSOLID);
	}
	if (tr.startsolid || tr.allsolid || tr.fraction >= 1.f || tr.plane.normal[2] < 0.7f || (gi.pointcontents(tr.endpos) & MASK_WATER))
		return false;
	VectorCopy(tr.endpos, out);
	return true;
}

// bit 2097152: the walk on the ground from a straight to b holds (stairs up, steps down, crouched where the hull needs it with 1048576)
// last: b is the takeoff, near which the run test walks no step down (leg_path_test_from)
static vec3_t cdxa_end;	// where the last walk stopped
static int cdxa_hops;	// hops the walks took (debug)
static int cdxa_how;
static qboolean cdxa_walk(edict_t *e, const float *a, const float *b, qboolean last)
{
	float *p = cdxa_end;
	VectorCopy(a, p);
	const float d = dist2d(a, b);
	for (int guard = 0; guard < 2 * (int)(d / LEG_STEP) + 8; guard++)
	{
		const float rx = b[0] - p[0], ry = b[1] - p[1], rd = sqrtf(rx * rx + ry * ry);
		if (rd < 1.f)
			break;
		const float st = rd < LEG_STEP ? rd : LEG_STEP;
		leg_step_down = !last || rd > 2.f * LEG_VIA_EDGE;
		const int r = leg_walk_step(e, p, rx / rd, ry / rd, st);
		leg_step_down = false;
		cdxa_how = r;
		if (r <= 0)
			return false;
		cdxa_hops += r >= 2;
	}
	cdxa_how = 2;
	return dist2d(p, b) <= LEG_STEP && fabsf(p[2] - b[2]) <= 24.f;
}

// bit 2097152: people's approach (c->appr) on its floor up to the takeoff c->t, cut to the points the walk holds between (the farthest one
// in reach, at most 1.2 s of their path on), the last LEG_VIA_MAX of them; kept when the run through them and off the edge lands well.
// A real path passes the openings people use (urban2's street drop: crouched through a low doorway on the ramp top), where a run-up
// computed back from the takeoff ran into the wall beside it
#define CDXA_REACH 12
// The via points through P[0..m-1] (the walk holds between them; where it cannot go on, the path starts again at the next point, which the
// nav takes the bot to) and the run off the edge from the last; *restarts: how often it started again
static int cdxa_fit(edict_t *e, cdx_t *c, const vec3_t *P, int m, vec3_t *v, int *nv_out, int *s0_out, int *restarts, float *h)
{
	int nv = 0, cur = 0;
	*restarts = 0;
	leg_cdx_now = true;
	VectorCopy(P[0], v[nv]);
	nv++;
	while (cur < m - 1)
	{
		int j = cur + CDXA_REACH < m - 1 ? cur + CDXA_REACH : m - 1;
		while (j > cur && !cdxa_walk(e, P[cur], P[j], j == m - 1))
			j--;
		if (j == cur)
		{
			if (cd_bits() & 128)
			{
				cdxa_walk(e, P[cur], P[cur + 1], cur + 1 == m - 1);
				gi.dprintf("BOTCDXDBG appr %d: walk %.0f %.0f %.0f -> %.0f %.0f %.0f stops at %.0f %.0f %.0f (%s)\n", (int)(c - cdx_tab), P[cur][0], P[cur][1], P[cur][2],
					P[cur + 1][0], P[cur + 1][1], P[cur + 1][2], cdxa_end[0], cdxa_end[1], cdxa_end[2], cdxa_how == 0 ? "blocked" : cdxa_how < 0 ? "ground ends" : "off height");
				// the floor (a point trace) every 4 u along it, and the lowest ceiling over the hull's height
				char prof[512];
				int pn = 0;
				const float fx = P[cur + 1][0] - P[cur][0], fy = P[cur + 1][1] - P[cur][1], fd = sqrtf(fx * fx + fy * fy) + 0.01f;
				for (float w = 0.f; w <= fd + 8.f && pn < (int)sizeof(prof) - 16; w += 4.f)
				{
					vec3_t a, b2;
					VectorSet(a, P[cur][0] + fx / fd * w, P[cur][1] + fy / fd * w, P[cur][2] + 64.f);
					VectorSet(b2, a[0], a[1], P[cur][2] - 96.f);
					const trace_t tp = gi.trace(a, NULL, NULL, b2, e, MASK_PLAYERSOLID);
					pn += Q_snprintf(prof + pn, sizeof(prof) - pn, " %.0f", tp.endpos[2] - (P[cur][2] - 24.f));
				}
				gi.dprintf("BOTCDXDBG appr %d: floor every 4 u (over the start's floor):%s\n", (int)(c - cdx_tab), prof);
				{
					vec3_t q, qu, pu;
					VectorSet(q, cdxa_end[0] + fx / fd * 8.f, cdxa_end[1] + fy / fd * 8.f, cdxa_end[2]);
					const trace_t t1 = gi.trace(cdxa_end, leg_mins, leg_maxs, q, e, MASK_PLAYERSOLID);
					const trace_t t2 = gi.trace(cdxa_end, leg_mins, leg_maxs, q, e, MASK_SOLID);
					VectorSet(pu, cdxa_end[0], cdxa_end[1], cdxa_end[2] + STEPSIZE);
					const trace_t t3 = gi.trace(cdxa_end, leg_mins, leg_maxs, pu, e, MASK_PLAYERSOLID);
					VectorSet(qu, q[0], q[1], t3.endpos[2]);
					const trace_t t4 = gi.trace(t3.endpos, leg_mins, leg_maxs, qu, e, MASK_PLAYERSOLID);
					gi.dprintf("BOTCDXDBG appr %d: 8 u on: playersolid %.2f%s ent %s contents %x n %.2f %.2f %.2f; solid %.2f; lift %.1f; lifted on %.2f%s ent %s\n", (int)(c - cdx_tab),
						t1.fraction, t1.startsolid ? " start" : "", t1.ent && t1.ent->classname ? t1.ent->classname : "-", t1.contents, t1.plane.normal[0], t1.plane.normal[1],
						t1.plane.normal[2], t2.fraction, t3.endpos[2] - cdxa_end[2], t4.fraction, t4.startsolid ? " start" : "", t4.ent && t4.ent->classname ? t4.ent->classname : "-");
				}
			}
			cur++;
			nv = 0;
			VectorCopy(P[cur], v[nv]);
			nv++;
			(*restarts)++;
			continue;
		}
		if ((cd_bits() & 128) && cdxa_walk(e, P[cur], P[j], j == m - 1) && (cdxa_hops = 0, cdxa_walk(e, P[cur], P[j], j == m - 1), cdxa_hops))
			gi.dprintf("BOTCDXDBG appr %d: hop between %.0f %.0f %.0f and %.0f %.0f %.0f\n", (int)(c - cdx_tab), P[cur][0], P[cur][1], P[cur][2], P[j][0], P[j][1], P[j][2]);
		VectorCopy(P[j], v[nv]);
		nv++;
		cur = j;
	}
	const int s0 = nv > LEG_VIA_MAX ? nv - LEG_VIA_MAX : 0;
	*h = 0.f;
	const int t = leg_path_test_from(e, v[s0], (const float (*)[3])v[s0 + 1], nv - s0 - 1, c->land, 99.f, h);
	leg_cdx_now = false;
	*nv_out = nv;
	*s0_out = s0;
	return t;
}

static qboolean cdxa_build(edict_t *e, cdx_t *c)
{
	static vec3_t P[CDXA_PTS + 1], v[CDXA_PTS + 1], v2[CDXA_PTS + 1];
	const float lx = c->land[0] - c->t[0], ly = c->land[1] - c->t[1];
	int m = 0;
	for (int j = 0; j < c->appr_n; j++)
	{
		const float *a = c->appr[j];
		if (dist2d(a, c->t) < LEG_STEP || (a[0] - c->t[0]) * lx + (a[1] - c->t[1]) * ly > 0.f)
			continue;	// at or past the takeoff
		vec3_t f;
		if (!cdxa_floor(e, a, f) || (m && dist2d(f, P[m - 1]) < 8.f))
			continue;
		VectorCopy(f, P[m]);
		m++;
	}
	if (m < 1)
		return false;
	// A: people's floor points, then the takeoff on its floor; B: people's floor points, off the edge after the last (the takeoff found on
	// the floor can lie below people's: tokyo's spawn ledge, where it is the slope under the lip)
	int nv = 0, s0 = 0, ra = 0, nv2 = 0, s02 = 0, rb = 0;
	float h = 0.f, h2 = 0.f;
	VectorCopy(c->t, P[m]);
	const int ta = cdxa_fit(e, c, P, m + 1, v, &nv, &s0, &ra, &h);
	const qboolean a_full = ta == LT_OK && nv - s0 >= 2;
	int tb = LT_N;
	if (!a_full && m >= 2)
		tb = cdxa_fit(e, c, P, m, v2, &nv2, &s02, &rb, &h2);
	if (cd_bits() & 128)
		gi.dprintf("BOTCDXDBG appr %d: %d points on the floor; to the takeoff: %d via (restarts %d) %s fall %.0f; off people's last: %d via (restarts %d) %s fall %.0f\n",
			(int)(c - cdx_tab), m, nv - s0, ra, lt_name[ta], h, tb == LT_N ? 0 : nv2 - s02, rb, tb == LT_N ? "-" : lt_name[tb], h2);
	const vec3_t *src = v;
	if (!a_full && tb == LT_OK && nv2 - s02 >= 2)
	{
		src = v2;
		nv = nv2;
		s0 = s02;
	}
	else if (ta != LT_OK)
		return false;
	c->np = nv - s0;
	for (int k = 0; k < c->np; k++)
		VectorCopy(src[s0 + k], c->pts[k]);
	c->appr_used = true;
	return true;
}

// The drop's takeoff on its floor, and the run off it at LEG_PLAN_V landing well (no timing); once per drop and map
static qboolean cdx_prep(edict_t *e, cdx_t *c)
{
	if (c->st)
		return c->st == 2;
	c->st = 1;
	c->why = LT_NOEDGE;
	float ux = c->t0[0] - c->land[0], uy = c->t0[1] - c->land[1];
	const float d = sqrtf(ux * ux + uy * uy);
	if (d < 1.f)
		return false;
	ux /= d;
	uy /= d;
	for (float back = 0.f; back <= CDX_TK_BACK; back += 16.f)
	{
		vec3_t p, dn;
		VectorSet(p, c->t0[0] + ux * back, c->t0[1] + uy * back, c->t0[2] + 8.f);
		VectorSet(dn, p[0], p[1], c->t0[2] - 96.f);
		const trace_t tr = gi.trace(p, leg_mins, leg_maxs, dn, e, MASK_PLAYERSOLID);
		if (tr.startsolid || tr.allsolid || tr.fraction >= 1.f || tr.plane.normal[2] < 0.7f || (gi.pointcontents(tr.endpos) & MASK_WATER))
			continue;
		float h = 0.f;
		int t = leg_test_from(e, tr.endpos, 0.f, c->land, 99.f, &h, LEG_PLAN_V);
		if (t == LT_OK && h < fmaxf(LEG_DROP, 0.5f * (c->t0[2] - c->land[2])))
			t = LT_LOW;	// a walk down most of the way, not people's drop
		if (cd_bits() & 128)
			gi.dprintf("BOTCDXDBG prep %d spot %d back %.0f floor %.0f %.0f %.0f to %.0f %.0f %.0f fall %.0f: %s\n", (int)(c - cdx_tab), c->spot, back, tr.endpos[0],
				tr.endpos[1], tr.endpos[2], c->land[0], c->land[1], c->land[2], h, lt_name[t]);
		if (t == LT_OK)
		{
			VectorCopy(tr.endpos, c->t);
			// the run-up: a point on the takeoff's floor RUNUP_D back along people's way in (their position 0.4 s before the takeoff), from
			// which the walk through the takeoff and off the edge holds; the lane's route goes there first
			int n = 0;
			if (c->np)
			{
				float rx = c->a[0][0] - c->t[0], ry = c->a[0][1] - c->t[1];
				const float rd = sqrtf(rx * rx + ry * ry);
				if (rd > 1.f)
				{
					rx /= rd;
					ry /= rd;
				}
				for (float back = CDX_RUNUP_D; rd > 1.f && back >= 64.f && !n; back -= 32.f)
				{
					vec3_t ap, ad;
					VectorSet(ap, c->t[0] + rx * back, c->t[1] + ry * back, c->t[2] + 24.f);
					VectorSet(ad, ap[0], ap[1], c->t[2] - 24.f);
					const trace_t ta = gi.trace(ap, leg_mins, leg_maxs, ad, e, MASK_PLAYERSOLID);
					if (ta.startsolid || ta.allsolid || ta.fraction >= 1.f || ta.plane.normal[2] < 0.7f || (gi.pointcontents(ta.endpos) & MASK_WATER))
						continue;
					float h2 = 0.f;
					leg_cdx_now = true;
					const int ta2 = leg_path_test_from(e, ta.endpos, (const float (*)[3])c->t, 1, c->land, 99.f, &h2);
					leg_cdx_now = false;
					if (cd_bits() & 128)
						gi.dprintf("BOTCDXDBG prep %d run-up %.0f at %.0f %.0f %.0f: %s\n", (int)(c - cdx_tab), back, ta.endpos[0], ta.endpos[1], ta.endpos[2], lt_name[ta2]);
					if (ta2 == LT_OK)
					{
						VectorCopy(ta.endpos, c->pts[n]);
						n++;
					}
				}
			}
			VectorCopy(c->t, c->pts[n]);
			n++;
			c->np = n;
			c->st = 2;
			if ((cd_bits() & 2097152) && c->appr_n >= 2)
				cdxa_build(e, c);
			if (cd_bits() & 128)
			{
				int nb = -1;
				float bd = 1e30f;
				for (int i = 0; i < numnodes; i++)
					if (nodes[i].inuse && nodes[i].type != NODE_WATER && nodes[i].type != NODE_LADDER && VectorDistance(c->t, nodes[i].origin) < bd)
					{
						bd = VectorDistance(c->t, nodes[i].origin);
						nb = i;
					}
				if (nb >= 0)
					gi.dprintf("BOTCDXDBG node %d near takeoff %d: %.0f %.0f %.0f type %d, %.0f u\n", nb, (int)(c - cdx_tab), nodes[nb].origin[0], nodes[nb].origin[1],
						nodes[nb].origin[2], nodes[nb].type, bd);
			}
			return true;
		}
		c->why = (signed char)t;
	}
	return false;
}

// At the team's lane draw: each drop of the spot goes to share x bots of them (the fraction by chance), the nearest to its takeoff that
// get there with time to land, no claimed vantage sniper, one drop a bot. Its lane becomes the one of its kind passing nearest the landing

// bit 2097152: the first point of the drop's approach that a straight run from where the bot stands reaches on the ground; -1 none.
// People spawn across the spot: a bot that took the nav route to the first point went round the spawn's wall and turned back on itself
static int cdxa_start(edict_t *e, const cdx_t *c)
{
	vec3_t o;
	if (!cdxa_floor(e, e->s.origin, o))
		VectorCopy(e->s.origin, o);
	leg_cdx_now = true;
	int k = 0;
	for (; k < c->np - 1; k++)
		if (dist2d(o, c->pts[k]) < LEG_STEP || cdxa_walk(e, o, c->pts[k], false))
			break;
	leg_cdx_now = false;
	return k < c->np - 1 ? k : -1;
}

static void cdx_draw(int spot, int nb, edict_t **bot, int *lane_of, const qboolean *claimed, int *cdx_of, int *cdx_wp_of)
{
	const float g = sv_gravity->value > 0.f ? sv_gravity->value : 800.f;
	qboolean any = false;
	if (cd_bits() & 128)	// debug: every drop's takeoff and landing looked at once
		for (int i = 0; i < cdx_n; i++)
		{
			legs_ghost(true);
			cdx_prep(bot[0], &cdx_tab[i]);
			legs_ghost(false);
		}
	for (int i = 0; i < cdx_n; i++)
	{
		cdx_t *c = &cdx_tab[i];
		if (c->spot != spot)
			continue;
		any = true;
		legs_ghost(true);
		const qboolean prep_ok = cdx_prep(bot[0], c);
		legs_ghost(false);
		if (!prep_ok)
			continue;
		// bit 8192: people's rate at the spot scaled by the team's dials; within it the bots whose players drop more go first
		float x = 0.f;
		for (int j = 0; j < nb; j++)
			x += c->share * cdx_dial_of(bot[j]);
		int take = (int)x + (lanes_rnd() < x - (int)x);
		if (cd_bits() & 4194304)
			take = 1;	// drill: every drop of the spot to one bot, every round
		while (take-- > 0)
		{
			int best = -1;
			float bd = 1e30f;
			for (int j = 0; j < nb; j++)
			{
				if (claimed[j] || cdx_of[j] >= 0)
					continue;
				int k0 = 0;
				if ((cd_bits() & 2097152) && c->appr_used)
				{
					legs_ghost(true);
					k0 = cdxa_start(bot[j], c);
					legs_ghost(false);
					if (k0 < 0)
						continue;	// no straight way onto people's approach from this bot's spawn
				}
				float d = dist2d(bot[j]->s.origin, c->pts[k0]) * (k0 || !((cd_bits() & 2097152) && c->appr_used) ? LEG_DETOUR : 1.f);
				for (int k = k0; k < c->np - 1; k++)
					d += dist2d(c->pts[k], c->pts[k + 1]);
				const float need = CDX_START_S + d / LEG_PLAN_V + sqrtf(2.f * fmaxf(c->t[2] - c->land[2], 0.f) / g) + LEG_MARGIN;
				if (cd_bits() & 128)
					gi.dprintf("BOTCDXDBG need drop %d bot %d at %.0f %.0f %.0f pts0 %.0f %.0f %.0f np %d path %.0f need %.2f free %.1f\n", i, j, bot[j]->s.origin[0], bot[j]->s.origin[1],
						bot[j]->s.origin[2], c->pts[0][0], c->pts[0][1], c->pts[0][2], c->np, d, need, BOTLIB_CountdownFreeS(bot[j]));
				const float dd = d / cdx_dial_of(bot[j]);
				if (need <= BOTLIB_CountdownFreeS(bot[j]) && dd < bd)
				{
					bd = dd;
					best = j;
					cdx_start_of[j] = k0;
				}
			}
			if (best < 0)
			{
				c->n_none++;
				if (cd_bits() & 128)
					gi.dprintf("BOTCDXDBG draw round %d spot %d drop %d: no bot gets there in time (bots %d, free %.1f)\n", round_id, spot, i, nb,
						BOTLIB_CountdownFreeS(bot[0]));
				break;
			}
			cdx_of[best] = i;
			lgs.cdx_given++;
			c->n_given++;
			const int own = lane_of[best];
			int bl = -1, bw = -1;
			float bdist = CDX_LANE_R;
			for (int pass = 0; pass < 2 && bl < 0; pass++)
				for (int l = 0; l < lanes_tab.n_lanes[spot]; l++)
				{
					if ((pass == 0) != (l == own) || (lanes_tab.version >= 2 && !lane_sniper(spot, l) != !lane_sniper(spot, own)))
						continue;
					qboolean mate = false;
					for (int j = 0; j < nb; j++)
						mate |= j != best && lane_of[j] == l;
					const int np = lanes_tab.n_pts[spot][l];
					for (int w = 1; w < np && w <= CDX_LANE_WP; w++)
					{
						const float *q = lanes_tab.pt[spot][l][w];
						const float dd = dist2d(q, c->land) + 2.f * fabsf(q[2] - c->land[2]) + (mate ? 150.f : 0.f);
						if (dd < bdist)
						{
							bdist = dd;
							bl = l;
							bw = w;
						}
					}
				}
			if (bl >= 0)
			{
				lgs.cdx_switched += bl != own;
				lane_of[best] = bl;
			}
			else
				lgs.cdx_ends++;
			cdx_wp_of[best] = bw;
			if (cd_bits() & 128)
				gi.dprintf("BOTCDXDBG draw round %d slot %d spot %d drop %d share %.2f d %.0f free %.1f lane %d -> %d wp %d\n", round_id, (int)(bot[best] - g_edicts) - 1,
					spot, i, c->share, bd, BOTLIB_CountdownFreeS(bot[best]), own, lane_of[best], bw);
		}
	}
	lgs.cdx_teams += any;
}

static inline qboolean cdx_on(const slot_t *sl)
{
	return sl->cdx_round == round_id && sl->cdx >= 0 && sl->cdx < cdx_n && cdx_tab[sl->cdx].st == 2;
}

// bit 64 (with 16), at the team's lane draw: a bot whose lane has a countdown drop of LEG_SWITCH_H+ it cannot make from its spawn takes a
// lane of its spot no mate drew, of the same kind (sniper lane or not, on version 2 files), with a drop it can make; the most shared one.
// With bot_lanes 128 a claimed vantage lane stays its sniper's, and no bot switches to a lane the claim put out of the draw (out)
static void lanes_cd_switch(int spot, int nb, edict_t **bot, int *lane_of, const qboolean *claimed, unsigned out)
{
	const int nl = lanes_tab.n_lanes[spot];
	leg_stats_map();
	for (int i = 0; i < nb; i++)
	{
		edict_t *e = bot[i];
		const float free_s = BOTLIB_CountdownFreeS(e);
		if (free_s <= 0.f || claimed[i])
			continue;
		const int own = lane_of[i];
		const leg_tk_t *tk = leg_takeoff(e, spot, own);
		if (!tk || tk->t[2] - lanes_tab.pt[spot][own][tk->k + 1][2] < LEG_SWITCH_H)
			continue;	// no countdown drop on its lane that hurts after ACTION
		int k, nvia;
		float via[LEG_VIA_MAX][3], h;
		if (leg_plan(e, spot, own, 0, free_s, &k, via, &nvia, &h) != LT_LATE)
			continue;	// one it can make
		const float t_own = leg_dbg_t;
		lgs.switch_tries++;
		int best = -1;
		float best_sh = 0.f;
		for (int l = 0; l < nl; l++)
		{
			qboolean taken = (out & (1u << l)) != 0;
			for (int j = 0; j < nb; j++)
				taken |= lane_of[j] == l;
			if (taken || lanes_tab.share[spot][l] <= best_sh || (lanes_tab.version >= 2 && !lane_sniper(spot, l) != !lane_sniper(spot, own)))
				continue;
			const leg_tk_t *tl = leg_takeoff(e, spot, l);
			if (!tl || tl->t[2] - lanes_tab.pt[spot][l][tl->k + 1][2] < LEG_SWITCH_H)
				continue;
			const int t = leg_plan(e, spot, l, 0, free_s, &k, via, &nvia, &h);
			if (t != LT_LATE && t != LT_N)
			{
				best = l;
				best_sh = lanes_tab.share[spot][l];
			}
		}
		if (cd_bits() & 128)
			gi.dprintf("BOTCDLEGDBG switch round %d slot %d spot %d lane %d (needs %.1f s of %.1f) -> %d\n", round_id, (int)(e - g_edicts) - 1, spot, own, t_own, free_s, best);
		if (best >= 0)
		{
			lane_of[i] = best;
			lgs.switched++;
		}
	}
}

static void leg_stats_map(void)
{
	if (strcmp(lgs.map, level.mapname))
	{
		memset(&lgs, 0, sizeof(lgs));
		Q_strlcpy(lgs.map, level.mapname, sizeof(lgs.map));
	}
}

static int leg_walk_step(edict_t *self, vec3_t p, float ux, float uy, float st);
static qboolean flat_test(edict_t *self, const float *to)
{
	vec3_t p;
	VectorCopy(self->s.origin, p);
	const float dx = to[0] - p[0], dy = to[1] - p[1], d = sqrtf(dx * dx + dy * dy);
	if (d < FLAT_MIN || d > FLAT_MAX || fabsf(to[2] - p[2]) > FLAT_DZ)
		return false;
	for (float w = 0.f; w < d - 1.f;)
	{
		const float st = d - w < LEG_STEP ? d - w : LEG_STEP;
		if (leg_walk_step(self, p, dx / d, dy / d, st) != 1)
			return false;
		w += st;
	}
	return fabsf(p[2] - to[2]) <= 40.f;
}

// bot_countdown 32768: a .cdx drop given up (late, at the edge, stalled on the way, abandoned on the run) leaves the bot on the lane it was
// switched to for the drop, whose waypoints lie below the edge: its route goes over the drop links there (hard, so they are skipped and the
// lane ends stalled at the edge), and the bot fell off them later (start1's gate: revolution's 25->74 drop link 0 -> 6 falls of 10 hp).
// It goes back to the lane it drew, at the waypoint for this second (they lie a second apart from 3 s before ACTION)
static void cdx_back(slot_t *sl, int frame)
{
	if (!(cd_bits() & 32768) || sl->cdx_own < 0 || sl->cdx_own == sl->lane_id || sl->cdx_own >= lanes_tab.n_lanes[sl->lane_spot])
		return;
	const int np = lanes_tab.n_pts[sl->lane_spot][sl->cdx_own];
	const float t = lights_camera_action > 0 ? -0.1f * (float)(lights_camera_action - 3) : 0.f;
	int k = (int)ceilf(t + 3.f + 0.5f);
	k = k < 0 ? 0 : k > np - 1 ? np - 1 : k;
	sl->lane_id = sl->cdx_own;
	sl->lane_wp = k;
	sl->lane_skips = sl->lane_nopath = 0;
	sl->lane_last_hard = -1;
	sl->lane_best = 1e30f;
	sl->lane_gain_frame = frame;
	sl->lane_route = true;
	sl->lane_routed = -1;
	lgs.cdx_back++;
}

// Jump file word "follow": a listed jump before the go, from "from" to where the bot stands, led away from its lane. It takes the lane of
// its spot that leads on from here best, if that one is nearer than it was from the take-off. A rifle carrier keeps its vantage lane
#define FOLLOW_WP 5		// two seconds after ACTION: where a lane leads
void BOTLIB_ModelLaneFollow(edict_t *self, const vec3_t from)
{
	const int i = (int)(self - g_edicts) - 1;
	if (i < 0 || i >= MAX_BOTS || slots[i].lane_round != round_id || slots[i].leg_on || lane_rifle(self))
		return;
	slot_t *sl = &slots[i];
	const int spot = sl->lane_spot, own = sl->lane_id;
	int best = -1;
	float bd = 1e30f;
	for (int l = 0; l < lanes_tab.n_lanes[spot]; l++)
	{
		const int np = lanes_tab.n_pts[spot][l];
		const float *e = lanes_tab.pt[spot][l][np > FOLLOW_WP ? FOLLOW_WP : np - 1];
		const float d = Distance(self->s.origin, e), was = Distance(from, e);
		if (l == own && d <= was)
			return;
		if (d < was && d < bd && lanes_tab.share[spot][l] > 0.f && ((lanes_bits() & 64) == 0 || lanes_tab.sn[spot][l] < LANE_SN_MAX))
		{
			bd = d;
			best = l;
		}
	}
	if (best < 0)
		return;
	if (bot_debug->value)
		gi.dprintf("GAPJ follow bot %d lane %d.%d -> %d at %.0f %.0f %.0f lca %d\n", (int)(self - g_edicts), spot, own, best, self->s.origin[0], self->s.origin[1], self->s.origin[2], lights_camera_action);
	const int np = lanes_tab.n_pts[spot][best], k = (int)ceilf(3.5f - 0.1f * (float)(lights_camera_action - 3));
	sl->lane_on = true;
	sl->lane_id = best;
	sl->lane_wp = k < 0 ? 0 : k > np - 1 ? np - 1 : k;
	sl->lane_skips = sl->lane_nopath = 0;
	sl->lane_last_hard = -1;
	sl->lane_best = 1e30f;
	sl->lane_gain_frame = -1;
	sl->lane_route = true;
	sl->lane_routed = -1;
	sl->lane_reroute = sl->leg_head = false;
	sl->lane_end_frame = -1;
}

// bit 2097152: a .cdx leg in the air on people's approach (a step or a hop on the way, not below the floor of the stretch it runs: the
// lower of the via points before and after it, 48 u under), not yet off the edge
static qboolean appr_on_way(const edict_t *self, const slot_t *sl)
{
	if (!(cd_bits() & 2097152) || !sl->leg_cdx || sl->leg_vi >= sl->leg_nvia || sl->leg_nvia < 1)
		return false;
	const float z1 = sl->leg_via[sl->leg_vi][2], z0 = sl->leg_vi > 0 ? sl->leg_via[sl->leg_vi - 1][2] : z1;
	return self->s.origin[2] >= fminf(z0, z1) - 48.f;
}

// While on a leg: true when it still runs (the lane's other checks wait). Off a leg: try one when the waypoint lies below.
// plan (bit 64, before the lane passes and skips waypoints): the lane's next drop through its waypoints (leg_plan)
static qboolean leg_check(edict_t *self, slot_t *sl, bm_bot_t *b, int frame, qboolean plan)
{
	if (!(cd_bits() & 16) || (plan && !(cd_bits() & 64)))
		return false;
	leg_stats_map();
	const float free_s = BOTLIB_CountdownFreeS(self);
	if (sl->leg_on)
	{
		if (sl->leg_round != round_id || !IS_ALIVE(self))
		{
			sl->leg_on = sl->leg_flat = false;
			return false;
		}
		if (sl->leg_flat)
		{
			const float *o = self->s.origin;
			const int np = lanes_tab.n_pts[sl->lane_spot][sl->lane_id];
			float (*pt)[3] = lanes_tab.pt[sl->lane_spot][sl->lane_id];
			const int wp = sl->leg_flat_wp;
			qboolean end = lights_camera_action <= 0 || sl->lane_wp != wp || frame - sl->leg_start > FLAT_SAMPLES || self->waterlevel > 0 ||
				self->bot.touching_ladder || (dist2d(o, pt[wp]) < LANE_PASS_R && fabsf(o[2] - pt[wp][2]) < 64.f) ||
				(wp + 1 < np && dist2d(o, pt[wp + 1]) < dist2d(pt[wp], pt[wp + 1]));
			if (!end && self->groundentity && ((frame - sl->leg_start) & 1) && !flat_test(self, sl->leg_to))
			{
				end = true;
				lgs.flat_broken++;
			}
			if (!end)
			{
				lgs.flat_samples++;
				return true;
			}
			sl->leg_on = sl->leg_flat = false;
			sl->lane_route = true;	// the nav route from where the run ended
			sl->lane_best = 1e30f;
			sl->lane_gain_frame = frame;
			sl->lane_routed = -1;
			sl->flat_next = frame + 2;
			return false;
		}
		// bit 2097152: a step down on people's approach is no takeoff; the leg is in the air off the edge once past the approach or below it
		const qboolean appr_air = !appr_on_way(self, sl);
		if (!self->groundentity && self->waterlevel == 0 && appr_air)
			sl->leg_air = true;
		qboolean end = false, cdx_end = false;
		if (sl->leg_air && (self->groundentity || self->waterlevel > 0))
		{
			lgs.landed++;
			lgs.late += free_s <= 0.f;
			end = true;
			if (cd_bits() & 128)
				gi.dprintf("BOTCDLEGDBG landed round %d slot %d lane %d.%d k %d at %.0f %.0f %.0f free %.1f predicted %.2f\n", round_id, (int)(sl - slots), sl->lane_spot,
					sl->lane_id, sl->leg_k, self->s.origin[0], self->s.origin[1], self->s.origin[2], free_s, sl->leg_pred);
			if (sl->leg_k >= 0 && sl->lane_wp < sl->leg_k + 1)
				sl->lane_wp = sl->leg_k + 1;
			sl->leg_skip_round = round_id;
			if (sl->leg_cdx)
			{
				lgs.cdx_landed++;
				lgs.cdx_late += free_s <= 0.f;
				if (sl->cdx >= 0 && sl->cdx < cdx_n)
				{
					// on the level the leg aimed at (the height as the test's), within 400 u: a shorter fall than people's at bot speed is a fine drop
					const float *o = self->s.origin;
					if (dist2d(o, sl->leg_to) <= 4.f * LEG_LAND_R && o[2] <= sl->leg_to[2] + LEG_LAND_UP && o[2] >= sl->leg_to[2] - LEG_LAND_DOWN)
						cdx_tab[sl->cdx].n_landed++;
					else
					{
						cdx_tab[sl->cdx].n_miss++;
						if (cd_bits() & 4194304)
							gi.dprintf("BOTCDXDRILL elsewhere drop %d at %.0f %.0f %.0f (aimed %.0f %.0f %.0f) via %d of %d hops %d free %.1f\n", sl->cdx, o[0], o[1], o[2], sl->leg_to[0],
								sl->leg_to[1], sl->leg_to[2], sl->leg_vi, sl->leg_nvia, sl->leg_hops, free_s);
					}
					cdx_tab[sl->cdx].n_late += free_s <= 0.f;
				}
				sl->cdx = -1;
				if (sl->cdx_wp < 0)
					cdx_end = true;
			}
		}
		else if (frame - sl->leg_start > (sl->leg_cdx && sl->leg_nvia > 3 ? LEG_MAX_SAMPLES + 15 : LEG_MAX_SAMPLES))
		{
			lgs.timeout++;
			end = true;
			if (sl->leg_cdx && sl->cdx >= 0 && sl->cdx < cdx_n)
				cdx_tab[sl->cdx].n_timeout++;
		}
		else if (!sl->leg_air)
		{
			float h;
			int t = LT_LATE;
			leg_jump_now = sl->leg_jump;
			leg_cdx_now = sl->leg_cdx;
			const qboolean appr_leg = (cd_bits() & 2097152) && sl->leg_cdx;
			if (!self->groundentity && !appr_air && free_s > 0.f)
				t = LT_OK;	// bit 2097152: over a step of the approach (or wading on it)
			else if (self->groundentity && (!self->bot.touching_ladder || appr_leg) && free_s > 0.f)
			{
				if (sl->leg_cdx)
					legs_ghost(true);
				t = sl->leg_k < 0 && !sl->leg_jump && !sl->leg_cdx ? leg_test(self, sl->leg_to, free_s, &h) : sl->leg_vi < sl->leg_nvia ?
					leg_path_test(self, (const float (*)[3])sl->leg_via[sl->leg_vi], sl->leg_nvia - sl->leg_vi, sl->leg_to, free_s, &h) :
					leg_test_from(self, self->s.origin, 0.f, sl->leg_to, free_s, &h, sl->leg_k < 0 && !sl->leg_cdx ? CD_SPEED : LEG_PLAN_V);
				legs_ghost(false);
				if (sl->leg_hops > 3)
					t = LT_BLOCKED;	// bit 2097152: the hop does not take it up
			}
			leg_jump_now = false;
			leg_cdx_now = false;
			if (t != LT_OK)
			{
				lgs.abandoned++;
				lgs.why[t]++;
				end = true;
				if (sl->leg_cdx && (cd_bits() & (128 | 4194304)))
					gi.dprintf("BOTCDXDBG abandon round %d slot %d drop %d at %.0f %.0f %.0f via %d of %d (%.0f %.0f %.0f) hops %d free %.1f need %.2f ground %d water %d ladder %d air %d: %s\n", round_id, (int)(sl - slots), sl->cdx,
						self->s.origin[0], self->s.origin[1], self->s.origin[2], sl->leg_vi, sl->leg_nvia, sl->leg_vi < sl->leg_nvia ? sl->leg_via[sl->leg_vi][0] : sl->leg_to[0],
						sl->leg_vi < sl->leg_nvia ? sl->leg_via[sl->leg_vi][1] : sl->leg_to[1], sl->leg_vi < sl->leg_nvia ? sl->leg_via[sl->leg_vi][2] : sl->leg_to[2], sl->leg_hops, free_s, leg_dbg_t, self->groundentity != NULL, self->waterlevel, self->bot.touching_ladder, appr_air, lt_name[t]);
				if (sl->leg_cdx && (cd_bits() & 2097152) && t != LT_LATE && sl->leg_vi < sl->leg_nvia && sl->cdx_replans < 3 && sl->leg_hops <= 3)
				{
					// bit 2097152: off the line on people's approach (a stair taken at a slant, a mate's bump): the drop is planned again from here
					// (the nav to its next point, or a new leg), not given up
					sl->cdx_replans++;
					sl->cdx_cool = frame + 10;
					lgs.cdx_replans++;
				}
				else if (sl->leg_cdx)
				{
					lgs.cdx_abandoned++;
					if (sl->cdx >= 0 && sl->cdx < cdx_n)
						cdx_tab[sl->cdx].n_aband++;
					sl->cdx = -1;
					cdx_back(sl, frame);
				}
			}
		}
		if (!end)
			return true;
		sl->leg_on = false;
		sl->leg_cdx = false;
		if (cdx_end)
		{
			lane_end(self, sl, b, frame, &lst.finished);
			return true;
		}
		sl->lane_route = true;
		sl->lane_best = 1e30f;
		sl->lane_gain_frame = frame;
		sl->lane_routed = -1;
		if (b->next_decision > frame)
			b->next_decision = frame;
		return false;
	}
	if (free_s <= 0.f || !self->groundentity || self->waterlevel > 0 || self->bot.touching_ladder)
		return false;
	if (plan)
	{
		int k = -1, nvia = 0;
		float via[LEG_VIA_MAX][3], h = 0.f;
		leg_dbg_t = -1.f;
		const qboolean cx = cdx_on(sl) && sl->leg_skip_round != round_id;
		if (cx)
			k = sl->cdx_wp >= 1 ? sl->cdx_wp - 1 : -1;
		int i0 = 0;
		leg_cdx_now = cx;
		if (cx)
			legs_ghost(true);
		const int c0 = cx && sl->cdx_start > 0 && sl->cdx_start < cdx_tab[sl->cdx].np ? sl->cdx_start : 0;
		int t = sl->leg_skip_round == round_id ? LT_N : cx ? leg_plan_at(self, (const float (*)[3])(cdx_tab[sl->cdx].pts + c0), cdx_tab[sl->cdx].np - c0, &i0,
			cdx_tab[sl->cdx].land, free_s, via, &nvia, &h) : leg_plan(self, sl->lane_spot, sl->lane_id, sl->lane_wp, free_s, &k, via, &nvia, &h);
		legs_ghost(false);
		leg_cdx_now = false;
		i0 += c0;
		if (cx && t == LT_OK && (cd_bits() & 2097152))
		{
			// bit 2097152: no leg right after one ended on the approach (it would flip between the leg and the nav route), and none that
			// turns a running bot back on itself: it keeps heading for the approach over the nav
			const float *f = nvia > 0 ? via[0] : leg_plan_to;
			const float fx = f[0] - self->s.origin[0], fy = f[1] - self->s.origin[1], fd = sqrtf(fx * fx + fy * fy);
			const float vx = self->velocity[0], vy = self->velocity[1], vs = sqrtf(vx * vx + vy * vy);
			const qboolean uturn = vs >= 150.f && fd >= LEG_STEP && (fx * vx + fy * vy) / (fd * vs) < -0.35f;
			if (frame < sl->cdx_cool || uturn)
			{
				t = LT_FAR;
				lgs.cdx_held++;
			}
		}
		if (cx && sl->cdx_i0 != i0)
		{
			sl->cdx_i0 = i0;
			sl->lane_route = true;	// on to the next point of the approach
		}
		if (t == LT_N)
		{
			sl->leg_head = false;
			return false;
		}
		const float *tk = cx ? cdx_tab[sl->cdx].pts[i0] : leg_tk[sl->lane_spot][sl->lane_id].t;
		const float d = dist2d(self->s.origin, tk);
		if (cd_bits() & 128)
			gi.dprintf("BOTCDLEGDBG plan round %d slot %d lane %d.%d wp %d k %d cdx %d via %d at %.0f %.0f %.0f takeoff %.0f %.0f %.0f d %.0f free %.1f need %.2f fall %.0f: %s; goal %d next %d nodes %d\n",
				round_id, (int)(sl - slots), sl->lane_spot, sl->lane_id, sl->lane_wp, k, cx ? sl->cdx : -1, nvia, self->s.origin[0], self->s.origin[1], self->s.origin[2], tk[0],
				tk[1], tk[2], d, free_s, leg_dbg_t, h, lt_name[t], self->bot.goal_node, self->bot.next_node, self->bot.node_list_count);
		lgs.plans++;
		lgs.pwhy[t]++;
		if (t == LT_OK)
		{
			sl->leg_head = false;
			sl->leg_on = true;
			sl->leg_air = false;
			sl->leg_round = round_id;
			sl->leg_start = frame;
			sl->leg_k = k;
			sl->leg_nvia = nvia;
			sl->leg_vi = 0;
			sl->leg_jump = leg_jumped;
			sl->leg_cdx = cx;
			sl->leg_hops = 0;
			sl->leg_hop_duck = false;
			lgs.cdx_legs += cx;
			if (cx)
				cdx_tab[sl->cdx].n_legs++;
			lgs.jumps += leg_jumped;
			memcpy(sl->leg_via, via, sizeof(via));
			sl->leg_pred = free_s - leg_dbg_t;
			VectorCopy(leg_plan_to, sl->leg_to);
			lgs.started++;
			lgs.plan_legs++;
			lgs.fall_h += h;
			return true;
		}
		// on to the takeoff while the drop can be made; a line that does not hold may come right nearer, but not within LANE_PASS_R of
		// the takeoff, and no gain on it for half of LANE_STALL gives the drop up for the round
		// bit 2048: a line that does not hold yet is run on over the nav to the run-up point (people hop the lips and rails on the way
		// there), and given up only when the bot stands at it
		if (t == LT_LATE || (t != LT_FAR && d < (cx ? CDX_TEST_NEAR : LANE_PASS_R)))
		{
			if (sl->leg_head)
				sl->lane_route = true;
			sl->leg_head = false;
			sl->leg_skip_round = round_id;
			if (cx)
			{
				lgs.cdx_why[t]++;
				lgs.cdx_edge += t != LT_LATE;
				if (cd_bits() & 4194304)
					gi.dprintf("BOTCDXDRILL given up drop %d at %.0f %.0f %.0f point %d of %d (%.0f %.0f %.0f) d %.0f free %.1f: %s\n", sl->cdx, self->s.origin[0], self->s.origin[1],
						self->s.origin[2], i0, cdx_tab[sl->cdx].np, tk[0], tk[1], tk[2], d, free_s, lt_name[t]);
				if (t == LT_LATE)
					cdx_tab[sl->cdx].n_up_late++;
				else
					cdx_tab[sl->cdx].n_up_edge++;
				sl->cdx = -1;
				cdx_back(sl, frame);
			}
			return false;
		}
		if (!sl->leg_head || sl->leg_head_round != round_id)
		{
			sl->leg_head = true;
			sl->leg_head_round = round_id;
			sl->leg_head_best = d;
			sl->leg_head_frame = frame;
			sl->lane_route = true;
			if (b->next_decision > frame)
				b->next_decision = frame;
			lgs.heads++;
		}
		else if (d < sl->leg_head_best - LANE_GAIN)
		{
			sl->leg_head_best = d;
			sl->leg_head_frame = frame;
		}
		else if (frame - sl->leg_head_frame > LANE_STALL / 2)
		{
			sl->leg_head = false;
			sl->leg_skip_round = round_id;
			sl->lane_route = true;
			lgs.head_stalls++;
			if (cx)
			{
				lgs.cdx_stalled++;
				cdx_tab[sl->cdx].n_stalled++;
				if (cd_bits() & 4194304)
					gi.dprintf("BOTCDXDRILL stalled drop %d at %.0f %.0f %.0f point %d of %d (%.0f %.0f %.0f) d %.0f free %.1f\n", sl->cdx, self->s.origin[0], self->s.origin[1],
						self->s.origin[2], i0, cdx_tab[sl->cdx].np, tk[0], tk[1], tk[2], d, free_s);
				sl->cdx = -1;
				cdx_back(sl, frame);
			}
			return false;
		}
		// bit 2048: other route requests (route extensions, the model) may take the bot's route elsewhere; while it heads for a drop its
		// route goes to the drop's next point
		if (cx && frame - sl->cdx_rr_frame >= 3)
		{
			const int gn = self->bot.goal_node;
			if (gn == INVALID || gn < 0 || gn >= numnodes || VectorDistance(nodes[gn].origin, (float *)tk) > 128.f)
			{
				sl->cdx_rr_frame = frame;
				sl->lane_route = true;
				lgs.cdx_reroutes++;
			}
		}
		return true;
	}
	const float *to = lanes_tab.pt[sl->lane_spot][sl->lane_id][sl->lane_wp];
	if (to[2] > self->s.origin[2] - LEG_DROP)
		return false;
	float h = 0.f;
	leg_dbg_t = -1.f;
	int t = leg_test(self, to, free_s, &h);
	leg_jumped = false;
	if (cd_bits() & 256)
		t = leg_try_jump(t, self, NULL, 0, to, free_s, &h);
	if (cd_bits() & 128)
		gi.dprintf("BOTCDLEGDBG round %d slot %d lane %d.%d wp %d at %.0f %.0f %.0f to %.0f %.0f %.0f free %.1f need %.2f fall %.0f: %s\n", round_id,
			(int)(sl - slots), sl->lane_spot, sl->lane_id, sl->lane_wp, self->s.origin[0], self->s.origin[1], self->s.origin[2], to[0], to[1], to[2], free_s,
			leg_dbg_t, h, lt_name[t]);
	lgs.tests++;
	lgs.why[t]++;
	if (t != LT_OK)
		return false;
	sl->leg_on = true;
	sl->leg_air = false;
	sl->leg_cdx = false;
	sl->leg_round = round_id;
	sl->leg_start = frame;
	sl->leg_k = -1;
	sl->leg_nvia = sl->leg_vi = 0;
	sl->leg_jump = leg_jumped;
	lgs.jumps += leg_jumped;
	sl->leg_pred = free_s - leg_dbg_t;
	VectorCopy(to, sl->leg_to);
	lgs.started++;
	lgs.fall_h += h;
	return true;
}

qboolean BOTLIB_ModelLegOn(const edict_t *self)
{
	const int i = (int)(self - g_edicts) - 1;
	return i >= 0 && i < MAX_BOTS && slots[i].leg_on && slots[i].leg_round == round_id && (cd_bits() & 16);
}

// After the arbiter: a bot on a leg runs straight at the waypoint, on the ground and in the air; nothing jumps, crouches or holds
// bot_countdown 524288: a bot that pushes into the edge of a small stand drop and does not move hops toward the next node. At hazel's
// spawn (-936, 200) the 40 u "drop" 19 -> 1752 is a low rail people hop over; bots pressed into it at 0 u/s for about 3 s (two or
// three a round there, 9% of the rounds) until the lanes gave up, and STUCK there after ACTION
static int sd_stall_since[MAX_EDICTS];
SEAT_STATE(sd_stall_since, 0)
static unsigned long sd_hops;
static void small_drop_hop(edict_t *self)
{
	bot_t *b = &self->bot;
	const int ei = (int)(self - g_edicts);
	const int cn = b->current_node, nn = b->next_node;
	qboolean on = (cd_bits() & 524288) && self->groundentity && self->waterlevel == 0 && b->bi.speed >= 100.f && !VectorEmpty(b->bi.dir) &&
		cn != INVALID && nn != INVALID && cn >= 0 && nn >= 0 && cn < numnodes && nn < numnodes && !self->bot.touching_ladder;
	if (on)
	{
		const float dz = nodes[cn].origin[2] - nodes[nn].origin[2];
		int lt = -1;
		for (int l = 0; l < nodes[cn].num_links; l++)
			if (nodes[cn].links[l].targetNode == nn)
			{
				lt = nodes[cn].links[l].targetNodeType;
				break;
			}
		on = (lt == NODE_STAND_DROP || lt == NODE_CROUCH_DROP) && dz > STEPSIZE && dz < CD_SMALL_DROP && dist2d(self->s.origin, nodes[nn].origin) < 192.f;
	}
	if (!on || self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1] > 40.f * 40.f)
	{
		sd_stall_since[ei] = 0;
		return;
	}
	if (!sd_stall_since[ei])
		sd_stall_since[ei] = level.framenum;
	if (level.framenum - sd_stall_since[ei] < (int)(0.3f * HZ))
		return;
	const float dx = nodes[nn].origin[0] - self->s.origin[0], dy = nodes[nn].origin[1] - self->s.origin[1], d = sqrtf(dx * dx + dy * dy);
	if (d < 1.f)
		return;
	VectorSet(b->bi.dir, dx / d, dy / d, 0.f);
	b->bi.speed = SPEED_RUN;
	b->bi.actionflags |= ACTION_JUMP;
	b->bi.actionflags &= ~(ACTION_HOLDPOS | ACTION_CROUCH);
	sd_stall_since[ei] = level.framenum;	// the next one after another 0.3 s still
	sd_hops++;
	if (bot_debug && bot_debug->value && sd_hops % 20 == 1)
		gi.dprintf("BOTSMALLDROP hop %lu at %.0f %.0f %.0f link %d -> %d\n", sd_hops, self->s.origin[0], self->s.origin[1], self->s.origin[2], cn, nn);
}

qboolean BOTLIB_ModelLegSteer(edict_t *self)
{
	if (IS_ALIVE(self) && !BOTLIB_ModelLegOn(self))
		small_drop_hop(self);
	if (!BOTLIB_ModelLegOn(self) || !IS_ALIVE(self))
		return false;
	slot_t *sl = &slots[(int)(self - g_edicts) - 1];
	bot_t *b = &self->bot;
	if (sl->leg_flat)
	{
		// bit 131072: only the heading; the hops of the countdown (bit 512) go on
		const float dx = sl->leg_to[0] - self->s.origin[0], dy = sl->leg_to[1] - self->s.origin[1], d = sqrtf(dx * dx + dy * dy);
		if (d >= 8.f)
		{
			VectorSet(b->bi.dir, dx / d, dy / d, 0.f);
			if (b->bi.speed < SPEED_RUN)
				b->bi.speed = SPEED_RUN;
		}
		b->bi.actionflags &= ~(ACTION_CROUCH | ACTION_HOLDPOS);
		b->aim.position_hold_until = 0;
		return true;
	}
	// bit 64: through the waypoints on the ground, each passed once the bot is nearer the next than it is; in the air on to the landing
	if (!self->groundentity && !appr_on_way(self, sl))
		sl->leg_vi = sl->leg_nvia;
	while (sl->leg_vi < sl->leg_nvia)
	{
		const float *v = sl->leg_via[sl->leg_vi], *nx = sl->leg_vi + 1 < sl->leg_nvia ? sl->leg_via[sl->leg_vi + 1] : sl->leg_to;
		if ((cd_bits() & 2097152) && sl->leg_cdx)
		{
			// bit 2097152: people's approach winds (stairs, a doorway): a point is passed when reached, or when the bot is past it along the
			// stretch to the next and near that stretch, not merely nearer to the next point than it is
			const float *o = self->s.origin;
			const float sx = nx[0] - v[0], sy = nx[1] - v[1], sd = sqrtf(sx * sx + sy * sy) + 0.01f;
			const float along = ((o[0] - v[0]) * sx + (o[1] - v[1]) * sy) / sd, side = fabsf((o[0] - v[0]) * sy - (o[1] - v[1]) * sx) / sd;
			if ((dist2d(o, v) >= 32.f && !(along > 0.f && side < 48.f)) || o[2] < v[2] - 20.f)
				break;	// not reached, nor passed on its level (below a ledge it hops onto, the via is still ahead)
		}
		else if (dist2d(self->s.origin, v) >= LEG_STEP && dist2d(self->s.origin, nx) >= dist2d(v, nx))
			break;
		sl->leg_vi++;
	}
	const float *tgt = sl->leg_vi < sl->leg_nvia ? sl->leg_via[sl->leg_vi] : sl->leg_to;
	const float dx = tgt[0] - self->s.origin[0], dy = tgt[1] - self->s.origin[1], d = sqrtf(dx * dx + dy * dy);
	if (d < 8.f)
	{
		VectorClear(b->bi.dir);
		b->bi.speed = 0;
	}
	else
	{
		VectorSet(b->bi.dir, dx / d, dy / d, 0.f);
		b->bi.speed = SPEED_RUN;
	}
	b->bi.actionflags &= ~(ACTION_JUMP | ACTION_BOXJUMP | ACTION_CROUCH | ACTION_HOLDPOS | ACTION_MOVEFORWARD | ACTION_MOVEBACK | ACTION_MOVELEFT | ACTION_MOVERIGHT);
	// bit 1048576: crouch through a low opening the run test passed crouched
	if ((cd_bits() & 1048576) && self->groundentity && d >= 8.f)
	{
		vec3_t pu, q, qu;
		VectorSet(pu, self->s.origin[0], self->s.origin[1], self->s.origin[2] + STEPSIZE);
		VectorSet(q, self->s.origin[0] + dx / d * 32.f, self->s.origin[1] + dy / d * 32.f, self->s.origin[2]);
		VectorSet(qu, q[0], q[1], pu[2]);
		const trace_t ts = gi.trace(self->s.origin, leg_mins, leg_maxs, q, self, MASK_PLAYERSOLID);
		const trace_t tsu = gi.trace(pu, leg_mins, leg_maxs, qu, self, MASK_PLAYERSOLID);
		if ((ts.startsolid || ts.fraction < 1.f) && (tsu.startsolid || tsu.fraction < 1.f))
		{
			vec3_t p = { self->s.origin[0], self->s.origin[1], self->s.origin[2] };
			if (leg_walk_step_h(self, p, dx / d, dy / d, 32.f, leg_maxs_duck) != 0)
				b->bi.actionflags |= ACTION_CROUCH;
		}
	}
	// bit 2097152: a hop up a step on people's approach that pmove does not climb (the test passed it with leg_hop_step)
	if ((cd_bits() & 2097152) && sl->leg_cdx && self->groundentity && sl->leg_vi < sl->leg_nvia && d >= 8.f)
	{
		vec3_t p1, p2;
		VectorCopy(self->s.origin, p1);
		VectorCopy(self->s.origin, p2);
		const float ux = dx / d, uy = dy / d;
		int hs;
		if (leg_walk_step(self, p1, ux, uy, LEG_STEP) == 0 && (hs = leg_hop_step(self, p2, ux, uy, 32.f)) >= 2)
		{
			b->bi.actionflags |= ACTION_JUMP | (hs == 3 ? ACTION_CROUCH : 0);
			sl->leg_hops++;
			sl->leg_hop_duck = hs == 3;
		}
	}
	if ((cd_bits() & 2097152) && sl->leg_cdx && !self->groundentity && sl->leg_hop_duck && appr_on_way(self, sl))
		b->bi.actionflags |= ACTION_CROUCH;
	// bit 256: off the edge with a jump where the ground ends just ahead
	if (sl->leg_jump && self->groundentity && sl->leg_vi >= sl->leg_nvia && d >= 8.f)
	{
		vec3_t a, dn;
		VectorSet(a, self->s.origin[0] + b->bi.dir[0] * LEG_JUMP_AHEAD, self->s.origin[1] + b->bi.dir[1] * LEG_JUMP_AHEAD, self->s.origin[2]);
		VectorSet(dn, a[0], a[1], a[2] - STEPSIZE - 1.f);
		const trace_t tr = gi.trace(a, leg_mins, leg_maxs, dn, self, MASK_PLAYERSOLID);
		if (!tr.startsolid && !tr.allsolid && tr.fraction >= 1.f)
			b->bi.actionflags |= ACTION_JUMP;
	}
	b->aim.position_hold_until = 0;
	return true;
}

// bot_countdown 32: in the countdown a bot on its lane (or a leg) runs at full speed: no persona pace cap
qboolean BOTLIB_ModelCountdownRun(const edict_t *self)
{
	if (BOTLIB_ModelLegOn(self))
		return true;
	const int i = (int)(self - g_edicts) - 1;
	return (cd_bits() & 32) && lights_camera_action > 0 && i >= 0 && i < MAX_BOTS && slots[i].lane_on && slots[i].lane_round == round_id;
}

static void leg_print(void)
{
	if (!(cd_bits() & 16))
		return;
	leg_stats_map();
	char why[512];
	int n = 0;
	why[0] = 0;
	for (int k = 1; k < LT_N && n < (int)sizeof(why) - 32; k++)
		n += Q_snprintf(why + n, sizeof(why) - n, " %s %lu", lt_name[k], lgs.why[k]);
	gi.dprintf("BOTCDLEG map %s: tests %lu, legs %lu (mean fall %.0f u), landed %lu (late %lu), abandoned %lu, timed out %lu; not taken or abandoned:%s\n",
		level.mapname, lgs.tests, lgs.started, lgs.started ? lgs.fall_h / lgs.started : 0.0, lgs.landed, lgs.late, lgs.abandoned, lgs.timeout, why);
	if (cd_bits() & 64)
	{
		n = 0;
		why[0] = 0;
		for (int k = 1; k < LT_N && n < (int)sizeof(why) - 32; k++)
			n += Q_snprintf(why + n, sizeof(why) - n, " %s %lu", lt_name[k], lgs.pwhy[k]);
		gi.dprintf("BOTCDPLAN map %s: takeoffs %lu (lanes without %lu); plan tests %lu, legs %lu, runs to a takeoff %lu (stalled %lu); legs jumped %lu, off the waypoint %lu; "
			"lanes swapped %lu of %lu tried; straight from far %lu; flat runs %lu (line broke %lu, samples %lu); plans not taken:%s\n", level.mapname, lgs.takeoffs, lgs.takeoffs_none, lgs.plans, lgs.plan_legs, lgs.heads, lgs.head_stalls, lgs.jumps,
			lgs.alts, lgs.switched, lgs.switch_tries, lgs.straight, lgs.flats, lgs.flat_broken, lgs.flat_samples, why);
	}
	if (cd_bits() & 2048)
	{
		int ok = 0;
		for (int i = 0; i < cdx_n; i++)
			ok += cdx_tab[i].st == 2;
		n = 0;
		why[0] = 0;
		for (int k = 1; k < LT_N && n < (int)sizeof(why) - 32; k++)
			n += Q_snprintf(why + n, sizeof(why) - n, " %s %lu", lt_name[k], lgs.cdx_why[k]);
		gi.dprintf("BOTCDX map %s: drops %d (takeoff and landing hold %d); team draws at their spots %lu, given %lu (lane switched %lu, lane ends at the landing %lu); legs %lu, "
			"landed %lu (late %lu), abandoned on the run %lu; given up before the edge:%s (at the edge %lu), stalled %lu; routes asked again %lu; back on the lane drawn %lu; planned again on the approach %lu; legs held %lu\n", level.mapname, cdx_n, ok, lgs.cdx_teams, lgs.cdx_given,
			lgs.cdx_switched, lgs.cdx_ends, lgs.cdx_legs, lgs.cdx_landed, lgs.cdx_late, lgs.cdx_abandoned, why, lgs.cdx_edge, lgs.cdx_stalled, lgs.cdx_reroutes, lgs.cdx_back, lgs.cdx_replans, lgs.cdx_held);
		for (int i = 0; i < cdx_n; i++)
		{
			const cdx_t *c = &cdx_tab[i];
			gi.dprintf("BOTCDXD map %s drop %d takeoff %.0f %.0f %.0f: prep %s%s via %d, given %u, none in time %u, legs %u, landed %u (elsewhere %u, late %u), given up late %u, at the edge %u, "
				"stalled %u, abandoned %u, timed out %u\n", level.mapname, i, c->t0[0], c->t0[1], c->t0[2], c->st == 2 ? "ok" : c->st == 1 ? lt_name[(int)c->why] : "-",
				c->appr_used ? " appr" : "", c->np, c->n_given, c->n_none, c->n_legs, c->n_landed, c->n_miss, c->n_late, c->n_up_late, c->n_up_edge, c->n_stalled, c->n_aband, c->n_timeout);
		}
	}
}

// bot_debug: countdown drops as people's are counted (a fall of CD_DROP_H+ from rest hurts after ACTION): bot-rounds, rounds with such
// a drop started in the countdown and landed while falls were free, those drops, and the ones that landed hurt. A BOTCDDROP line a minute
#define CD_DROP_H 190.f
static struct
{
	char map[64];
	unsigned long rounds, rounds_drop, drops, hurt;
	int next, round_no, lca_prev, lca_frame, seen[MAX_EDICTS], seen_frame[MAX_EDICTS], dropped[MAX_EDICTS];
} cdq;

// air_frame: when the air phase began; one that began by the bot's first frame of the round is the spawn (from the last round's ground)
void BOTLIB_ModelCdDropTick(edict_t *self, qboolean landed, float drop, qboolean hurt, int air_frame)
{
	if (!bot_debug || !bot_debug->value || !teamplay->value || !self->client)
		return;
	if (strcmp(cdq.map, level.mapname))
	{
		memset(&cdq, 0, sizeof(cdq));
		Q_strlcpy(cdq.map, level.mapname, sizeof(cdq.map));
		cdq.next = level.framenum + 60 * HZ;
	}
	if (cdq.lca_frame != level.framenum)
	{
		cdq.lca_frame = level.framenum;
		if (lights_camera_action > 0 && cdq.lca_prev <= 0)
			cdq.round_no++;
		cdq.lca_prev = lights_camera_action;
	}
	const int ei = (int)(self - g_edicts);
	if (lights_camera_action > 0 && cdq.seen[ei] != cdq.round_no && self->deadflag == DEAD_NO && self->client->resp.team != NOTEAM)
	{
		cdq.seen[ei] = cdq.round_no;
		cdq.seen_frame[ei] = level.framenum;
		cdq.rounds++;
	}
	if (landed && drop >= CD_DROP_H && cdq.seen[ei] == cdq.round_no && air_frame > cdq.seen_frame[ei])
	{
		cdq.drops++;
		cdq.hurt += hurt;
		if (!hurt && cdq.dropped[ei] != cdq.round_no)
		{
			cdq.dropped[ei] = cdq.round_no;
			cdq.rounds_drop++;
		}
	}
	if (level.framenum >= cdq.next)
	{
		cdq.next = level.framenum + 60 * HZ;
		gi.dprintf("BOTCDDROP map %s: bot-rounds %lu, with a countdown drop of %.0f u+ landed unhurt %lu (%.1f%%), drops %lu, hurt %lu\n", level.mapname, cdq.rounds,
			CD_DROP_H, cdq.rounds_drop, cdq.rounds ? 100.0 * cdq.rounds_drop / cdq.rounds : 0.0, cdq.drops, cdq.hurt);
	}
}

// Where the lane's route goes: its waypoint, or (bot_countdown 64) the takeoff of its countdown drop
static const float *lane_target(const slot_t *sl)
{
	if (sl->leg_head && sl->leg_head_round == round_id && cdx_on(sl))
		return cdx_tab[sl->cdx].pts[sl->cdx_i0 >= 0 && sl->cdx_i0 < cdx_tab[sl->cdx].np ? sl->cdx_i0 : 0];
	if (sl->leg_head && sl->leg_head_round == round_id && leg_tk[sl->lane_spot][sl->lane_id].st == 2)
		return leg_tk[sl->lane_spot][sl->lane_id].t;
	return lanes_tab.pt[sl->lane_spot][sl->lane_id][sl->lane_wp];
}

// Every sample: on to the next waypoint once this one is reached or passed; the end conditions
static void lanes_check(edict_t *self, slot_t *sl, bm_bot_t *b, const bm_row_t *r, const bot_intent_input_t *in, int frame)
{
	if (!sl->lane_on)
		return;
	if (sl->lane_round != round_id)
	{
		sl->lane_on = sl->lane_route = sl->leg_on = sl->leg_flat = false;
		return;
	}
	if (leg_check(self, sl, b, frame, true))
		return;
	const int np = lanes_tab.n_pts[sl->lane_spot][sl->lane_id];
	float (*pt)[3] = lanes_tab.pt[sl->lane_spot][sl->lane_id];
	const float *o = self->s.origin;
	const int was = sl->lane_wp;
	while (sl->lane_wp < np - 1)
	{
		const float *p = pt[sl->lane_wp], *q = pt[sl->lane_wp + 1];
		const float here = dist2d(o, p), to_next = dist2d(o, q), leg = dist2d(p, q);
		if ((here < LANE_PASS_R && fabsf(o[2] - p[2]) < 64.f) || to_next < leg)
		{
			sl->lane_wp++;
			lst.passed++;
		}
		else
			break;
	}
	while (sl->lane_wp < np - 1 && lane_at_edge(sl->lane_spot, sl->lane_id, sl->lane_wp) && !lane_edge_free(self, sl->lane_spot, sl->lane_id, sl->lane_wp))
	{
		sl->lane_wp++;
		lst.edges++;
	}
	if (sl->lane_wp == np - 1 && lane_at_edge(sl->lane_spot, sl->lane_id, sl->lane_wp) && !lane_edge_free(self, sl->lane_spot, sl->lane_id, sl->lane_wp))
	{
		lst.edges++;
		lane_end(self, sl, b, frame, &lst.finished);
		return;
	}
	if (sl->lane_wp != was)
	{
		sl->lane_best = 1e30f;
		sl->lane_gain_frame = frame;
		sl->lane_route = true;
	}
	if (leg_check(self, sl, b, frame, false))
		return;
	if ((cd_bits() & 131088) == 131088 && lights_camera_action > 0 && !sl->leg_on && frame >= sl->flat_next && !cdx_on(sl) &&
		!(sl->leg_head && sl->leg_head_round == round_id) && self->groundentity && !self->bot.touching_ladder && self->waterlevel == 0 && !in->enemy_visible)
	{
		// not where the lane's countdown drop is still ahead (bit 64 plans it)
		const leg_tk_t *tk = (cd_bits() & 64) && sl->leg_skip_round != round_id ? leg_takeoff(self, sl->lane_spot, sl->lane_id) : NULL;
		if ((!tk || tk->k + 1 < sl->lane_wp) && flat_test(self, pt[sl->lane_wp]))
		{
			sl->leg_on = sl->leg_flat = true;
			sl->leg_air = sl->leg_jump = sl->leg_cdx = false;
			sl->leg_round = round_id;
			sl->leg_start = frame;
			sl->leg_k = -1;
			sl->leg_nvia = sl->leg_vi = 0;
			sl->leg_flat_wp = sl->lane_wp;
			VectorCopy(pt[sl->lane_wp], sl->leg_to);
			lgs.flats++;
			return;
		}
		sl->flat_next = frame + 2;
	}
	const float d = dist2d(o, pt[sl->lane_wp]);
	if ((lanes_bits() & 256) && (r->frame % 10) == 0)
		gi.dprintf("LANEDBG at round %d slot %d lane %d.%d t %.1f wp %d/%d d %.0f pos %.0f %.0f %.0f speed %.0f\n", round_id, (int)(sl - slots), sl->lane_spot, sl->lane_id, r->t,
			sl->lane_wp, np, d, o[0], o[1], o[2], sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]));
	if (sl->lane_wp == np - 1 && d < LANE_PASS_R)
	{
		lane_end(self, sl, b, frame, &lst.finished);
		return;
	}
	const qboolean contact = r->t >= 0.f && !(lanes_bits() & 2) && ((r->vis_n > 0 && r->vis_d < LANE_CONTACT_D) ||
		(in->enemy_visible && in->enemy_dist < LANE_CONTACT_D) || (in->enemy_visible && (in->firing || in->since_fire < FIGHT_LINGER_S)));
	if (contact)
	{
		lane_end(self, sl, b, frame, &lst.contact);
		return;
	}
	if (r->t >= LANE_END_T)
	{
		lane_end(self, sl, b, frame, &lst.timed);
		return;
	}
	sl->lane_nopath = sl->has_decision && !in->has_path && self->groundentity ? sl->lane_nopath + 1 : 0;
	const qboolean ladder = sl->lane_routed >= 0 && frame > sl->lane_routed && in->has_path && !self->bot.touching_ladder && path_hard(self, lanes_bits() & 8 ? PATH_HARD : PATH_LADDER);
	if (ladder)
	{
		if (lanes_bits() & 8)
			lst.hard++;
		else
			lst.ladders++;
		sl->lane_routed = -1;
		sl->lane_gain_frame = frame - LANE_STALL - 1;	// skipped below
	}
	if (sl->lane_gain_frame < 0 || d < sl->lane_best - LANE_GAIN || (in->enemy_visible && !ladder))
	{
		if (d < sl->lane_best)
			sl->lane_best = d;
		sl->lane_gain_frame = frame;
	}
	// bit 8: at once; through the stall clock a bot still gaining on the waypoint ran on into the hard link
	const qboolean hard_skip = ladder && (lanes_bits() & 8);
	if (ladder && (lanes_bits() & 256) && path_hard_from >= 0 && path_hard_from < numnodes && path_hard_to >= 0 && path_hard_to < numnodes)
		gi.dprintf("LANEDBG hard round %d slot %d lane %d.%d wp %d t %.1f at %.0f %.0f %.0f link %d -> %d type %d (%d nodes ahead) %.0f %.0f %.0f -> %.0f %.0f %.0f free %.1f\n",
			round_id, (int)(sl - slots), sl->lane_spot, sl->lane_id, sl->lane_wp, r->t, o[0], o[1], o[2], path_hard_from, path_hard_to, path_hard_type, path_hard_k,
			nodes[path_hard_from].origin[0], nodes[path_hard_from].origin[1], nodes[path_hard_from].origin[2], nodes[path_hard_to].origin[0], nodes[path_hard_to].origin[1],
			nodes[path_hard_to].origin[2], BOTLIB_CountdownFreeS(self));
	if (hard_skip || frame - sl->lane_gain_frame > LANE_STALL || sl->lane_nopath >= LANE_NOPATH)
	{
		lst.skipped++;
		sl->lane_nopath = 0;
		if (!(hard_skip && (lanes_bits() & 16)) || (hard_skip && (lanes_bits() & 32) && sl->lane_last_hard == sl->lane_wp))
			sl->lane_skips++;
		if (hard_skip)
			sl->lane_last_hard = sl->lane_wp + 1;
		if (sl->lane_skips >= LANE_SKIPS || sl->lane_wp >= np - 1)
		{
			lane_end(self, sl, b, frame, &lst.stalled);
			return;
		}
		sl->lane_wp++;
		sl->lane_best = 1e30f;
		sl->lane_gain_frame = frame;
		sl->lane_route = true;
		sl->lane_routed = -1;
	}
}

// bot_countdown 8: in the countdown people take the drops near their spawn far more often than the routes send bots there (wfall: a
// third of player-rounds, bots none). Once a round, while falls stay free for long enough, a bot draws one of people's countdown drop
// links (bot_countdown 4) it can reach and land from in time: link l with the chance share_l x players / players who could reach l,
// so a spot a few spawns share is taken as often as people take it, scaled up (at most 4x) to people's rate on the map, since only
// some of their drop spots become links. The bot then routes to the landing (the lane waits) until it is there or falls hurt again.
static qboolean cd_reach(edict_t *e, int from, int to, float free_s)
{
	const float fall = nodes[from].origin[2] - nodes[to].origin[2];
	const float g = sv_gravity->value > 0.f ? sv_gravity->value : 800.f;
	return VectorDistance(e->s.origin, nodes[from].origin) / CD_SPEED + VectorDistanceXY(nodes[from].origin, nodes[to].origin) / CD_SPEED +
		sqrtf(2.f * (fall > 0.f ? fall : 0.f) / g) + CD_MARGIN <= free_s;
}

static void cd_draw(edict_t *self, slot_t *sl, bm_bot_t *b, int frame)
{
	if (!((int)bot_countdown->value & 8))
		return;
	const float free_s = BOTLIB_CountdownFreeS(self);
	if (sl->cd_on)
	{
		const float *o = self->s.origin, *l = nodes[sl->cd_to].origin;
		const qboolean there = dist2d(o, l) < 96.f && fabsf(o[2] - l[2]) < 48.f;
		if (there || free_s <= 0.f || sl->cd_round != round_id)
		{
			sl->cd_on = sl->cd_route = false;
			if (there)
				cdd_arrived++;
			else
				cdd_late++;
			sl->goal_round = -1;
			if (b->next_decision > frame)
				b->next_decision = frame;
		}
		return;
	}
	if (sl->cd_round == round_id || free_s < 1.5f || !self->groundentity)
		return;
	sl->cd_round = round_id;
	cdd_rounds++;
	int from, to, n = 0;
	float share;
	float u = rnd(b), cum = 0.f;
	for (int i = 0; BOTLIB_NAV_CountdownLinkGet(i, &from, &to, &share); i++)
	{
		if (!cd_reach(self, from, to, free_s))
			continue;
		cdd_inreach++;
		int reach = 0, all = 0;
		for (int p = 0; p < num_players; p++)
		{
			edict_t *e = players[p];
			if (!e->inuse || !e->client || e->deadflag != DEAD_NO || e->client->resp.team == NOTEAM)
				continue;
			all++;
			reach += cd_reach(e, from, to, free_s);
		}
		cum += share * BOTLIB_NAV_CountdownDrawScale() * all / (reach > 0 ? reach : 1);
		n++;
		if (u < cum)
		{
			sl->cd_on = sl->cd_route = true;
			sl->cd_from = from;
			sl->cd_to = to;
			cdd_drawn++;
			return;
		}
	}
	(void)n;
}

void BOTLIB_ModelCountdownPrint(void)
{
	leg_print();
	if ((int)bot_countdown->value & 8)
		gi.dprintf("BOTCDDRAW map %s: bot-rounds %lu, drops in reach %lu, drawn %lu, landed %lu, not there in time %lu\n", level.mapname, cdd_rounds, cdd_inreach,
			cdd_drawn, cdd_arrived, cdd_late);
}

// Mates within 400 u at 5 and 10 s after ACTION, teams with 4 or more alive (the opening grouping measure, F7)
static void lanes_measure(const bm_row_t *r)
{
	for (int k = 0; k < 2; k++)
	{
		const float at = k ? 10.f : 5.f;
		if (r->t < at || r->t >= at + 1.f || lanes_meas_round[k] == round_id)
			continue;
		lanes_meas_round[k] = round_id;
		for (int team = TEAM1; team <= TEAM2; team++)
		{
			const edict_t *e[MAX_BOTS];
			int n = 0;
			for (int p = 0; p < num_players && n < MAX_BOTS; p++)
			{
				const edict_t *x = players[p];
				if (x->inuse && x->client && x->client->resp.team == team && x->deadflag == DEAD_NO && x->health > 0)
					e[n++] = x;
			}
			if (n < 4)
				continue;
			for (int i = 0; i < n; i++)
				for (int j = i + 1; j < n; j++)
				{
					const qboolean near = dist2d(e[i]->s.origin, e[j]->s.origin) < 400.f;
					if (k)
					{
						lst.p10 += near;
						lst.n10++;
					}
					else
					{
						lst.p5 += near;
						lst.n5++;
					}
				}
		}
	}
}

static void snpos_print(void)
{
	if (snpos_bits() && model)
		gi.dprintf("BOTLIB_SNPOS: bits %d file zones %d%s; sniper decisions %lu weighted %lu; posts drawn %lu (redraws %lu, none %lu) arrived %lu led back %lu "
			"post routes %lu; hunts %lu kept back on a line %lu sent to a post with a line %lu; sniper samples %lu in human sniper zones %lu (%.0f%%) "
			"nearest mate mean %.0f u; hard-link redraws %lu; stalled posts dropped %lu\n", snpos_bits(), snz_tab.n, snz_ok ? "" : " (not loaded)", sst.decisions, sst.weighted, sst.posts, sst.redraws, sst.post_none,
			sst.arrived, sst.led_back, sst.routes, sst.hunts_seen, sst.kept_back, sst.redirected, sst.samples, sst.in_zones,
			sst.samples ? 100.0 * sst.in_zones / sst.samples : 0.0, sst.mate_n ? sst.mate_d / sst.mate_n : 0.0, sst.hard, sst.stalled);
}

static inline float snz_rnd(void)
{
	unsigned x = snz_rng;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	snz_rng = x;
	return (x >> 8) * (1.f / 16777216.f);
}

// The team's sniper: the rifle chosen and still carried
static qboolean snp_sniper(const edict_t *self)
{
	return model == model_a && teamplay->value && self->client && self->client->pers.chosenWeapon == FindItemByNum(SNIPER_NUM) && INV_AMMO(self, SNIPER_NUM) > 0;
}

static qboolean snp_mate_near(const edict_t *self, const float *pos, float r)
{
	const int team = self->client->resp.team;
	for (int p = 0; p < num_players; p++)
	{
		const edict_t *e = players[p];
		if (e == self || !e->inuse || !e->client || e->client->resp.team != team || e->deadflag != DEAD_NO || e->health <= 0)
			continue;
		if (dist2d(e->s.origin, pos) < r)
			return true;
	}
	return false;
}

static inline void zone_pos(int z, float *out)
{
	const double *c = model->zone_centre + 3 * z;
	out[0] = (float)c[0];
	out[1] = (float)c[1];
	out[2] = (float)c[2];
}

// Once per map, when the nodes are there: the node a post routes to, one the zone lookup puts in that zone
static void snp_nodes(void)
{
	if (snz_nodes_done || numnodes <= 0)
		return;
	snz_nodes_done = true;
	const qboolean no_edge = (snpos_bits() & 8) != 0;
	float best[BM_SNZ_MAX_ZONES];
	for (int z = 0; z < BM_SNZ_MAX_ZONES; z++)
	{
		snz_node[z] = INVALID;
		best[z] = 1e30f;
	}
	for (int n = 0; n < numnodes; n++)
	{
		const node_t *nd = &nodes[n];
		if (!nd->inuse || nd->type != NODE_MOVE || !nd->num_links)
			continue;
		const int z = BM_ZoneAt(model, nd->origin[0], nd->origin[1], nd->origin[2], -1);
		if (z < 0 || z >= model->Z || z >= BM_SNZ_MAX_ZONES)
			continue;
		float c[3];
		zone_pos(z, c);
		const float d = dist2d(c, nd->origin) + 2.f * fabsf(c[2] - nd->origin[2]);
		if (d < best[z] && !(no_edge && pos_at_edge(nd->origin, true)))
		{
			best[z] = d;
			snz_node[z] = n;
		}
	}
}

static qboolean snp_line(const edict_t *self, const float *from, const float *to)
{
	vec3_t a, b;
	VectorSet(a, from[0], from[1], from[2] + EYE);
	VectorSet(b, to[0], to[1], to[2] + EYE);
	return gi.trace(a, NULL, NULL, b, (edict_t *)self, MASK_SOLID).fraction >= 1.f;
}

// bit 1: weights on the next and goal zones, appended to w (duplicates multiply, as the draw reads them)
static const bm_zone_w_t *snp_zone_weights(edict_t *self, const bm_row_t *r, bm_zone_w_t *w, const bm_zone_w_t *zw)
{
	if (!(snpos_bits() & 1) || !snz_ok || !snp_sniper(self))
		return zw;
	sst.decisions++;
	if (r->vis_n > 0)
		return zw;
	if (!zw)
	{
		w->n = 0;
		zw = w;
	}
	for (int z = 0; z < model->Z && w->n < BM_ZONE_W_MAX; z++)
	{
		float c[3];
		zone_pos(z, c);
		float mul = snz_tab.lift[z] > 0.f ? powf(snz_tab.lift[z], SNP_K) : 0.05f;
		if (snp_mate_near(self, c, SNP_MATE_R))
			mul *= SNP_MATE_W;
		if (mul != 1.f)
		{
			w->zone[w->n] = (short)z;
			w->mul[w->n++] = mul;
		}
	}
	sst.weighted++;
	return zw;
}

// bot_snpos 32: each team's spawn centre this round (the live players' mean in the first second of the countdown), so a post can be
// kept to the team's own half; ok[] false when the round was not seen that early
static struct { int round; qboolean ok[3]; float c[3][2]; float t; } snsp = { -1 };

static void snp_spawns(const bm_row_t *r)
{
	snsp.t = r->t;
	if (snsp.round == round_id)
		return;
	snsp.round = round_id;
	snsp.ok[1] = snsp.ok[2] = false;
	if (r->t > -3.0f)
		return;
	int n[3] = { 0, 0, 0 };
	float sx[3] = { 0.f, 0.f, 0.f }, sy[3] = { 0.f, 0.f, 0.f };
	for (int p = 0; p < num_players; p++)
	{
		const edict_t *e = players[p];
		if (!e->inuse || !e->client || e->client->resp.team < 1 || e->client->resp.team > 2 || e->deadflag != DEAD_NO)
			continue;
		const int t = e->client->resp.team;
		sx[t] += e->s.origin[0];
		sy[t] += e->s.origin[1];
		n[t]++;
	}
	for (int t = 1; t <= 2; t++)
		if (n[t])
		{
			snsp.c[t][0] = sx[t] / n[t];
			snsp.c[t][1] = sy[t] / n[t];
		}
	snsp.ok[1] = snsp.ok[2] = n[1] > 0 && n[2] > 0;
}

// How far along the line from the team's spawn to the enemy's a point is (0 at its own, 1 at the enemy's); -1 when unknown
static float snp_progress(const edict_t *self, const float *pos)
{
	const int t = self->client->resp.team;
	if (!(snpos_bits() & 32) || snsp.round != round_id || t < 1 || t > 2 || !snsp.ok[t])
		return -1.f;
	const float *o = snsp.c[t], *e = snsp.c[3 - t];
	const float vx = e[0] - o[0], vy = e[1] - o[1], l2 = vx * vx + vy * vy;
	if (l2 < 1.f)
		return -1.f;
	return ((pos[0] - o[0]) * vx + (pos[1] - o[1]) * vy) / l2;
}

// A post zone: by sniper share, mates and distance; with target, only zones with a line to it from SNP_KEEP_D to SNP_LINE_MAX within
// SNP_LINE_FROM of the sniper, the nearest first. -1 when none.
static int snp_draw(const edict_t *self, int avoid, const float *target, const slot_t *sl)
{
	float wsum = 0.f, wz[BM_SNZ_MAX_ZONES];
	// bot_place 32: the player's places weigh the posts (lr_z: his log ratio at each post's node; u0/u1 the unweighted draw's sums)
	const qboolean post_place = !target && (BOTLIB_PlaceBits() & 32) && BOTLIB_PlaceActs(self);
	float lr_z[BM_SNZ_MAX_ZONES];
	double u0 = 0., u1 = 0.;
	int best = -1;
	float best_d = SNP_LINE_FROM;
	snp_nodes();
	const int cur = self->bot.current_node;
	for (int z = 0; z < model->Z && z < BM_SNZ_MAX_ZONES; z++)
	{
		wz[z] = 0.f;
		if (snz_tab.lift[z] < SNP_POST_LIFT || snz_tab.share[z] < SNP_POST_SHARE || snz_node[z] == INVALID)
			continue;
		if (sl && sl->snp_bad_round == round_id && (sl->snp_bad[z >> 3] & (1 << (z & 7))))
			continue;
		if (cur != INVALID && cur >= 0 && cur < numnodes && !BOTLIB_NAV_CanReach(cur, snz_node[z]))
			continue;
		const float *c = nodes[snz_node[z]].origin;
		const float d = dist2d(self->s.origin, c);
		if (snp_progress(self, c) > (snsp.t < SNP_UP_T ? SNP_HALF : SNP_UP))
			continue;
		if (target)
		{
			const float dt = dist2d(c, target);
			if (d < best_d && dt >= SNP_KEEP_D && dt <= SNP_LINE_MAX && !snp_mate_near(self, c, SNP_MATE_R) && snp_line(self, c, target))
			{
				best_d = d;
				best = z;
			}
			continue;
		}
		float w = snz_tab.share[z];
		if (z == avoid)
			w *= 0.1f;
		if (snp_mate_near(self, c, SNP_MATE_R))
			w *= SNP_MATE_W;
		w /= 1.f + (d / SNP_NEAR_D) * (d / SNP_NEAR_D);
		if (post_place)
		{
			lr_z[z] = BOTLIB_PlaceLR(self, c[0], c[1], c[2]);
			u0 += w;
			u1 += w * lr_z[z];
			w *= expf(BOTLIB_PlaceLogW(self, c[0], c[1], c[2], BOTLIB_PlaceSK()));
		}
		wz[z] = w;
		wsum += w;
	}
	if (target || wsum <= 0.f)
	{
		DLOG(BOTLIB_DLogDrawn(self, 1, -1, 0.f, NULL, false, NULL));
		return best;
	}
	const float u = snz_rnd() * wsum;
	float acc = 0.f;
	for (int z = 0; z < model->Z && z < BM_SNZ_MAX_ZONES; z++)
		if (wz[z] > 0.f)
		{
			best = z;
			acc += wz[z];
			if (u < acc)
				break;
		}
	DLOG(BOTLIB_DLogDrawn(self, 1, -1, 0.f, NULL, false, NULL);
		for (int z = 0; z < model->Z && z < BM_SNZ_MAX_ZONES; z++)
			if (wz[z] > 0.f)
			{
				const float *c = nodes[snz_node[z]].origin;
				const float near = dist2d(self->s.origin, c) / SNP_NEAR_D;
				char parts[BOTLIB_DLOG_PARTS] = "";
				BOTLIB_DLogPart(parts, sizeof(parts), "people", snz_tab.share[z]);
				BOTLIB_DLogPart(parts, sizeof(parts), "again", z == avoid ? 0.1f : 1.f);
				BOTLIB_DLogPart(parts, sizeof(parts), "mate", snp_mate_near(self, c, SNP_MATE_R) ? SNP_MATE_W : 1.f);
				BOTLIB_DLogPart(parts, sizeof(parts), "dist", 1.f / (1.f + near * near));
				BOTLIB_DLogPart(parts, sizeof(parts), "own", post_place ? expf(BOTLIB_PlaceLogW(self, c[0], c[1], c[2], BOTLIB_PlaceSK())) : 1.f);
				BOTLIB_DLogDrawn(self, 1, z, wz[z], c, z == best, parts);
			}
		BOTLIB_DLogDrawnRoll(self, 1, u / wsum));
	if (post_place && best >= 0 && u0 > 0.)
	{
		botlib_place_stats_t *pst = BOTLIB_PlaceStats();
		pst->post_draws++;
		pst->post_lr_w += lr_z[best];
		pst->post_lr_u += u1 / u0;
	}
	return best;
}

static void snp_set(slot_t *sl, int z, int frame)
{
	sl->snp_on = z >= 0;
	sl->snp_zone = z;
	sl->snp_round = round_id;
	sl->snp_until = frame + SNP_TRIP;
	sl->snp_from = -1;
}

// Every sample, for the sniper: the post's clock, arrival, and the in-game measures. Returns whether the post leads this sample.
static void snp_check(edict_t *self, slot_t *sl, bm_bot_t *b, const bm_row_t *r, int frame)
{
	const qboolean sniper = snp_sniper(self);
	snp_spawns(r);
	if (sniper && r->t >= 0.f && b->zone_valid)
	{
		sst.samples++;
		sst.in_zones += b->zone >= 0 && b->zone < BM_SNZ_MAX_ZONES && snz_tab.lift[b->zone] >= 1.3f;
		float md = 1e30f;
		const int team = self->client->resp.team;
		for (int p = 0; p < num_players; p++)
		{
			const edict_t *e = players[p];
			if (e != self && e->inuse && e->client && e->client->resp.team == team && e->deadflag == DEAD_NO && e->health > 0)
			{
				const float d = dist2d(e->s.origin, self->s.origin);
				md = d < md ? d : md;
			}
		}
		if (md < 1e29f)
		{
			sst.mate_d += md;
			sst.mate_n++;
		}
	}
	if (!(snpos_bits() & 2))
		return;
	if (!sniper || sl->snp_round != round_id)
	{
		sl->snp_on = false;
		if (!sniper)
			return;
	}
	if (sl->lane_on || r->vis_n > 0)
		return;
	if (sl->snp_round != round_id || frame >= sl->snp_until)
	{
		const int was = sl->snp_round == round_id ? sl->snp_zone : -1;
		const int z = snp_draw(self, was, NULL, sl);
		snp_set(sl, z, frame);
		sst.posts += z >= 0;
		sst.redraws += z >= 0 && was >= 0;
		sst.post_none += z < 0;
		return;
	}
	if ((snpos_bits() & 128) && sl->snp_on && (r->frame % 10) == 0)
		gi.dprintf("SNPDBG round %d slot %d t %.1f post %d node %d d %.0f zone %d from %d until %d goal %d state %d\n", round_id, (int)(sl - slots), r->t, sl->snp_zone,
			snz_node[sl->snp_zone], snz_node[sl->snp_zone] != INVALID ? dist2d(self->s.origin, nodes[snz_node[sl->snp_zone]].origin) : -1.f, b->zone, sl->snp_from,
			sl->snp_until - frame, self->bot.goal_node, self->bot.state);
	if (sl->snp_on && b->zone_valid && b->zone == sl->snp_zone && sl->snp_from < 0)
	{
		sl->snp_from = frame;
		sl->snp_until = frame + SNP_STAY;
		sst.arrived++;
	}
	// bit 8: a post route that still needs a jump, drop or water link draws another post (oyea 808->1578, revolution 2344->2360: stuck
	// events with snpos 3 at jump links bots without it rarely take). Ladders stay: posts are often up one, and redrawing those left
	// snipers in their zones 3% of the time (20% with snpos 3)
	// bit 32: a post the sniper makes no way toward (wizs: a bot held at a node with no route to it) is dropped for another
	if ((snpos_bits() & 32) && sl->snp_on && sl->snp_from < 0 && r->vis_n == 0)
	{
		if (sl->snp_still_frame <= 0 || sl->snp_still_frame > frame ||
			hypotf(self->s.origin[0] - sl->snp_still_pos[0], self->s.origin[1] - sl->snp_still_pos[1]) > SNP_STALL_D)
		{
			sl->snp_still_frame = frame;
			sl->snp_still_pos[0] = self->s.origin[0];
			sl->snp_still_pos[1] = self->s.origin[1];
		}
		else if (frame - sl->snp_still_frame >= SNP_STALL)
		{
			if (sl->snp_bad_round != round_id)
			{
				memset(sl->snp_bad, 0, sizeof(sl->snp_bad));
				sl->snp_bad_round = round_id;
				sl->snp_hard_n = 0;
			}
			if (sl->snp_zone >= 0 && sl->snp_zone < BM_SNZ_MAX_ZONES)
				sl->snp_bad[sl->snp_zone >> 3] |= 1 << (sl->snp_zone & 7);
			snp_set(sl, snp_draw(self, sl->snp_zone, NULL, sl), frame);
			sl->snp_still_frame = frame;
			sst.stalled++;
			if (b->next_decision > frame)
				b->next_decision = frame;
			return;
		}
	}
	if ((snpos_bits() & 8) && sl->snp_on && sl->snp_routed >= 0 && frame > sl->snp_routed && self->bot.state == BOT_MOVE_STATE_MOVE &&
		!self->bot.touching_ladder && path_hard(self, PATH_HARD_NO_LADDER))
	{
		sl->snp_routed = -1;
		if (sl->snp_bad_round != round_id)
		{
			memset(sl->snp_bad, 0, sizeof(sl->snp_bad));
			sl->snp_bad_round = round_id;
			sl->snp_hard_n = 0;
		}
		if (sl->snp_zone >= 0 && sl->snp_zone < BM_SNZ_MAX_ZONES)
			sl->snp_bad[sl->snp_zone >> 3] |= 1 << (sl->snp_zone & 7);
		snp_set(sl, ++sl->snp_hard_n < SNP_HARD_MAX ? snp_draw(self, sl->snp_zone, NULL, sl) : -1, frame);
		sst.hard++;
		if (b->next_decision > frame)
			b->next_decision = frame;
	}
}

// As the demos and the extract store them: 1/8 unit, then one decimal
static inline float quant_pos(float v)
{
	const double e = rint((double)v * 8.0) / 8.0;
	return (float)(rint(e * 10.0) / 10.0);
}

static inline float wrap_deg(float a)
{
	a = fmodf(a + 180.f, 360.f);
	if (a < 0.f)
		a += 360.f;
	return (float)(rint((a - 180.f) * 10.0) / 10.0);
}

// INTENT_GUN_* are the rule director's groups; the model uses director.GUNS
static int gun_of(const edict_t *self)
{
	const gitem_t *w = self->client->weapon;
	if (w == FindItemByNum(M4_NUM) || w == FindItemByNum(MP5_NUM))
		return 0;
	if (w == FindItemByNum(SNIPER_NUM))
		return 1;
	if (w == FindItemByNum(HC_NUM) || w == FindItemByNum(M3_NUM) || w == FindItemByNum(KNIFE_NUM))
		return 2;
	if (w == FindItemByNum(MK23_NUM) || w == FindItemByNum(DUAL_NUM))
		return 3;
	return 4;
}

// bits 1: eye to eye, 2: eye to chest, as botlib_los.c; any of them is in sight. Bodies don't block: the replay training saw had none.
static int sees(edict_t *self, const vec3_t eye, const vec3_t org, int *traces)
{
	vec3_t tgt;
	VectorCopy(org, tgt);
	tgt[2] += EYE;
	if (!gi.inPVS(eye, tgt))
		return 0;
	(*traces)++;
	if (gi.trace(eye, NULL, NULL, tgt, self, CONTENTS_SOLID | CONTENTS_WINDOW).fraction >= 1.f)
		return 1;
	if (*traces >= MAX_TRACES)
		return 0;
	tgt[2] = org[2] + CHEST;
	(*traces)++;
	return gi.trace(eye, NULL, NULL, tgt, self, CONTENTS_SOLID | CONTENTS_WINDOW).fraction >= 1.f;
}

// Everything the row holds; the only part of the model that reads the game. Traces are the costly bit, capped.
static void fill_row(edict_t *self, slot_t *sl, bm_row_t *r, int frame)
{
	gclient_t *cl = self->client;
	const int team = cl->resp.team;
	vec3_t eye;
	float near[MAX_ENEMIES];
	edict_t *enemy[MAX_ENEMIES];
	int n_enemy = 0;

	memset(r, 0, sizeof(*r));
	r->frame = frame;
	r->round = round_id;
	r->client = (int)(self - g_edicts) - 1;
	r->team = team;
	r->gun = gun_of(self);
	// A bot thinks on the position two demo frames back, and the training row of that position has this clock (measured, dumpcheck)
	r->t = (lights_camera_action > 0 ? -0.1f * (lights_camera_action - 3) : (level.framenum - round_action_frame) * FRAMETIME) - 0.2f;
	r->x = quant_pos(self->s.origin[0]);
	r->y = quant_pos(self->s.origin[1]);
	r->z = quant_pos(self->s.origin[2]);
	r->yaw = wrap_deg(cl->ps.viewangles[YAW]);
	r->pitch = wrap_deg(cl->ps.viewangles[PITCH]);
	r->fov = cl->ps.fov;
	r->health = (float)self->health;
	r->kills = cl->resp.kills > sl->kills_last ? cl->resp.kills - sl->kills_last : 0;
	sl->kills_last = cl->resp.kills;
	const qboolean h2 = hunt2_bits() != 0;
	if (h2)
		sl->h2_vis = -1;

	for (int p = 0; p < num_players; p++)
	{
		edict_t *e = players[p];
		// Everyone is non-solid in the countdown, and the dead stay on their team non-solid after it (frames.py counts the same way)
		if (e == self || !e->inuse || !e->client || e->client->resp.team == NOTEAM || e->deadflag != DEAD_NO || e->health <= 0 ||
			(lights_camera_action <= 0 && e->solid == SOLID_NOT))
			continue;
		if (e->client->resp.team == team)
		{
			r->mates_alive += 1.f;
			if (r->n_mates < BM_MAX_PEERS)
			{
				r->mate[r->n_mates][0] = quant_pos(e->s.origin[0]);
				r->mate[r->n_mates][1] = quant_pos(e->s.origin[1]);
				r->mate[r->n_mates][2] = quant_pos(e->s.origin[2]);
				r->mate_gun[r->n_mates] = gun_of(e);
				r->n_mates++;
			}
		}
		else
		{
			r->enemies_alive += 1.f;
			if (n_enemy < MAX_ENEMIES)
			{
				const float dx = e->s.origin[0] - self->s.origin[0], dy = e->s.origin[1] - self->s.origin[1];
				const float d = dx * dx + dy * dy;
				int at = n_enemy++;
				for (; at > 0 && near[at - 1] > d; at--)
				{
					near[at] = near[at - 1];
					enemy[at] = enemy[at - 1];
				}
				near[at] = d;
				enemy[at] = e;
			}
		}
	}

	VectorCopy(self->s.origin, eye);
	eye[2] += EYE;
	if (sl->bot.round != round_id)
		memset(sl->los, 0, sizeof(sl->los));

	// What was in sight first, nearest first; the rest take turns
	int traces = 0;
	for (int i = 0; i < n_enemy && traces < MAX_TRACES; i++)
	{
		const int e = (int)(enemy[i] - g_edicts) - 1;
		if (e >= 0 && e < MAX_BOTS && sl->los[e])
			sl->los[e] = (unsigned char)sees(self, eye, enemy[i]->s.origin, &traces);
	}
	if (n_enemy)
	{
		sl->los_turn = (sl->los_turn + 1) % n_enemy;
		for (int k = 0; k < n_enemy && traces < MAX_TRACES; k++)
		{
			const int i = (sl->los_turn + k) % n_enemy, e = (int)(enemy[i] - g_edicts) - 1;
			if (e >= 0 && e < MAX_BOTS && !sl->los[e])
				sl->los[e] = (unsigned char)sees(self, eye, enemy[i]->s.origin, &traces);
		}
		if (traces >= MAX_TRACES)
			mst.cap_hit++;
	}
	for (int i = 0; i < n_enemy; i++)
	{
		const int e = (int)(enemy[i] - g_edicts) - 1;
		if (e < 0 || e >= MAX_BOTS || !sl->los[e])
			continue;
		if (!r->vis_n)		// the nearest in sight: the list is sorted
		{
			const float pos[3] = { r->x, r->y, r->z };
			r->ve[0] = quant_pos(enemy[i]->s.origin[0]);
			r->ve[1] = quant_pos(enemy[i]->s.origin[1]);
			r->ve[2] = quant_pos(enemy[i]->s.origin[2]);
			r->vis_d = sqrtf((r->ve[0] - pos[0]) * (r->ve[0] - pos[0]) + (r->ve[1] - pos[1]) * (r->ve[1] - pos[1]));
			r->vis_off = BM_ViewOff(r->yaw, r->pitch, pos, r->ve);
			if (h2)
				sl->h2_vis = e;
		}
		r->vis_n++;
	}
	mst.traces += traces;
	mst.traces_bot_max = traces > mst.traces_bot_max ? traces : mst.traces_bot_max;
}

static qboolean hunt2_live(int team, int ci)
{
	if (ci < 0 || ci >= MAX_BOTS || ci >= game.maxclients)
		return false;
	const edict_t *e = g_edicts + 1 + ci;
	return e->inuse && e->client && e->client->resp.team != NOTEAM && e->client->resp.team != team && e->deadflag == DEAD_NO && e->health > 0;
}

static qboolean hunt2_searched(int team, int z, int frame)
{
	const int s = z >= 0 && z < HUNT2_MAX_ZONES && hunt2_search[team].round == round_id ? hunt2_search[team].set[z] : -1;
	return s >= 0 && s > hunt2_search[team].cleared && frame - s < HUNT2_SEARCH_LIFE;
}

static void hunt2_mark(int team, int z, int frame)
{
	if (z < 0 || z >= HUNT2_MAX_ZONES || hunt2_searched(team, z, frame))
		return;
	if (hunt2_search[team].round != round_id)
	{
		for (int i = 0; i < HUNT2_MAX_ZONES; i++)
			hunt2_search[team].set[i] = -1;
		hunt2_search[team].round = round_id;
		hunt2_search[team].cleared = -1;
	}
	hunt2_search[team].set[z] = frame;
	h2st.search_marks++;
}

static int adv_bits(int team)
{
	if (!bot_adv)
	{
		bot_adv = gi.cvar("bot_adv", "0", 0);
		bot_adv_b = gi.cvar("bot_adv_b", "-1", 0);
		bot_adv_q = gi.cvar("bot_adv_q", "0.55", 0);
		bot_adv_q2 = gi.cvar("bot_adv_q2", "0.35", 0);
		bot_adv_k = gi.cvar("bot_adv_k", "0", 0);
		bot_adv_h = gi.cvar("bot_adv_h", "0.05", 0);
		bot_adv_hk = gi.cvar("bot_adv_hk", "0", 0);
		bot_adv_late = gi.cvar("bot_adv_late", "1", 0);
		bot_adv_file = gi.cvar("bot_adv_file", "", 0);
	}
	return (int)(team == TEAM2 && bot_adv_b->value >= 0.f ? bot_adv_b->value : bot_adv->value);
}

static void adv_load(void)
{
	if (!strcmp(adv_for, bot_adv_file->string))
		return;
	Q_strlcpy(adv_for, bot_adv_file->string, sizeof(adv_for));
	memset(adv_z, 0, sizeof(adv_z));
	adv_rows = 0;
	FILE *f = adv_for[0] ? fopen(adv_for, "r") : NULL;
	if (!f)
	{
		if (adv_for[0])
			gi.dprintf("BOTADV: can't open %s\n", adv_for);
		return;
	}
	char line[256], id[64];
	float z, zh;
	while (fgets(line, sizeof(line), f))
	{
		if (line[0] == '#' || sscanf(line, "%63s %f %f", id, &z, &zh) != 3)
			continue;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p <= 0 || p > ADV_MAXP)
			continue;
		adv_z[p][0] = z;
		adv_z[p][1] = zh;
		adv_rows++;
	}
	fclose(f);
	gi.dprintf("BOTADV: %d personas from %s\n", adv_rows, adv_for);
}

static float adv_chance(const edict_t *self, float q, float k, int which)
{
	const int p = self->bot.skill.persona;
	const float c = q + (p > 0 && p <= ADV_MAXP ? k * adv_z[p][which] : 0.f);
	return c < 0.f ? 0.f : c > 0.95f ? 0.95f : c;
}

static void adv_note(int team, int ci, const float *pos, int frame)
{
	const int i = frame % ADV_HIST;
	VectorCopy(pos, adv_hist[team][ci][i].pos);
	adv_hist[team][ci][i].frame = frame;
	adv_hist[team][ci][i].round = round_id;
}

static void adv_forget(int team, int ci)
{
	for (int i = 0; i < ADV_HIST; i++)
		adv_hist[team][ci][i].round = -1;
}

// Where this bot may know enemy ci to be: its own last sighting, or the team's newest entry of a second ago or older. Its sample, -1 none
static int adv_known(const slot_t *sl, int team, int ci, int frame, float *pos)
{
	int best = -1;
	for (int i = 0; i < ADV_HIST; i++)
		if (adv_hist[team][ci][i].round == round_id && adv_hist[team][ci][i].frame <= frame - ADV_DELAY && adv_hist[team][ci][i].frame > best)
		{
			best = adv_hist[team][ci][i].frame;
			VectorCopy(adv_hist[team][ci][i].pos, pos);
		}
	if (sl->adv_enemy == ci && sl->adv_round == round_id && sl->adv_frame > best)
	{
		best = sl->adv_frame;
		VectorCopy(sl->adv_pos, pos);
	}
	return best;
}

static void hunt2_write(int team, int ci, const float *pos, int frame, int src)
{
	hunt2_t *m = &hunt2_mem[team][ci];
	if (src != H2_SIGHT && m->round == round_id && m->frame >= 0 && m->src == H2_SIGHT && frame - m->frame < HUNT2_SIGHT_KEEP)
	{
		h2st.kept_sight++;
		return;
	}
	VectorCopy(pos, m->pos);
	m->frame = frame;
	m->round = round_id;
	m->src = src;
	h2st.written[src]++;
	if (adv_bits(team) & 4)
		adv_note(team, ci, pos, frame);
	if (hunt2_search[team].round == round_id)
		hunt2_search[team].cleared = frame;
}

// bot_model_hunt2 16: what the team heard, a hit from out of view, a mate's death; called next to BOTLIB_TAC_Contact with its position
void BOTLIB_ModelHuntContact(int team, edict_t *enemy, const vec3_t pos, int src)
{
	const int h2 = hunt2_bits();
	if (!(h2 & 16) || !bot_model_hunt->value || !model_a || team < 0 || team > TEAM_TOP || src <= H2_SIGHT || src >= H2_NSRC ||
		hunt_alive0_round != round_id || round_action_frame < 0 || lights_camera_action > 0)
		return;
	const int tick = HZ / 10 > 0 ? HZ / 10 : 1, frame = level.framenum / tick;
	h2st.contacts[src]++;
	if (h2 & 2)
	{
		int ci = enemy ? (int)(enemy - g_edicts) - 1 : -1;
		if (!enemy)
			for (int i = 0, n = 0; i < MAX_BOTS && i < game.maxclients; i++)
				if (hunt2_live(team, i))
					ci = ++n == 1 ? i : -1;
		if (hunt2_live(team, ci))
			hunt2_write(team, ci, pos, frame, src);
		return;
	}
	if (hunt_mem[team].frame >= 0 && hunt_mem[team].round == round_id && hunt_mem[team].src == H2_SIGHT && frame - hunt_mem[team].frame < HUNT2_SIGHT_KEEP)
	{
		h2st.kept_sight++;
		return;
	}
	VectorCopy(pos, hunt_mem[team].pos);
	hunt_mem[team].frame = frame;
	hunt_mem[team].round = round_id;
	hunt_mem[team].src = src;
	h2st.written[src]++;
}

// bot_model_hunt2 2: entries of dead enemies go; a sighting writes its enemy's entry; a mate seeing nobody near an entry 2 s+ old uses it
// up, or with 64 marks its zone searched, and marks the zone it was sent to search once it gets there
static void hunt2_observe(const edict_t *self, slot_t *sl, const bm_row_t *r, int h2)
{
	const int team = r->team;
	for (int ci = 0; ci < MAX_BOTS; ci++)
	{
		hunt2_t *m = &hunt2_mem[team][ci];
		if (m->round == round_id && m->frame >= 0 && !hunt2_live(team, ci))
		{
			m->frame = -1;
			h2st.dropped++;
		}
	}
	if (r->vis_n > 0)
	{
		if (sl->h2_vis >= 0 && hunt2_live(team, sl->h2_vis))
			hunt2_write(team, sl->h2_vis, r->ve, r->frame, H2_SIGHT);
		return;
	}
	for (int ci = 0; ci < MAX_BOTS; ci++)
	{
		hunt2_t *m = &hunt2_mem[team][ci];
		if (m->round != round_id || m->frame < 0 || r->frame - m->frame < 20)
			continue;
		const float dx = m->pos[0] - self->s.origin[0], dy = m->pos[1] - self->s.origin[1];
		if (dx * dx + dy * dy >= HUNT_CLEAR_R * HUNT_CLEAR_R)
			continue;
		const int z = (h2 & 64) ? BM_ZoneAt(model, m->pos[0], m->pos[1], m->pos[2], -1) : -1;
		if (z >= 0 && z < HUNT2_MAX_ZONES)
			hunt2_mark(team, z, r->frame);
		else
		{
			m->frame = -1;
			hst.cleared++;
			adv_forget(team, ci);
		}
	}
	if ((h2 & 64) && sl->hunt_on && sl->h2_search_zone >= 0 && sl->h2_search_zone < model->Z)
	{
		const double *c = model->zone_centre + 3 * sl->h2_search_zone;
		const float dx = (float)c[0] - self->s.origin[0], dy = (float)c[1] - self->s.origin[1];
		if (dx * dx + dy * dy < HUNT_CLEAR_R * HUNT_CLEAR_R)
			hunt2_mark(team, sl->h2_search_zone, r->frame);
	}
}

// Keep each team's last sighting or enemy shot heard, and use it up when a mate gets there and sees nobody
static void hunt_observe(const edict_t *self, slot_t *sl, const bm_row_t *r)
{
	const int team = r->team;
	if (team < 0 || team > TEAM_TOP)
		return;
	if (hunt_alive0_round != round_id)
	{
		hunt_alive0_round = round_id;
		hunt_alive0 = 0;
		for (int t = 0; t <= TEAM_TOP; t++)
			hunt_mem[t].frame = -1;
	}
	const int alive = (int)(r->mates_alive + r->enemies_alive) + 1;
	if (r->t < 0.f || alive > hunt_alive0)
		hunt_alive0 = alive > hunt_alive0 ? alive : hunt_alive0;
	if (r->t < 0.f)
		return;
	const int h2 = hunt2_bits();
	if ((h2 & 4) && sl->hunt_on && sl->h2_flank_zone >= 0 && sl->h2_flank_zone < model->Z)
	{
		const double *c = model->zone_centre + 3 * sl->h2_flank_zone;
		const float dx = (float)c[0] - self->s.origin[0], dy = (float)c[1] - self->s.origin[1];
		if (dx * dx + dy * dy < HUNT_ARRIVED_R * HUNT_ARRIVED_R)
		{
			sl->h2_passed = true;
			sl->h2_pass_round = round_id;
			sl->h2_pass_enemy = sl->h2_flank_enemy;
			sl->h2_pass_zone = sl->h2_flank_tz;
			sl->h2_flank_zone = -1;
			h2st.flank_passed++;
		}
	}
	if (h2 & 2)
	{
		hunt2_observe(self, sl, r, h2);
		return;
	}
	if (r->vis_n > 0 || r->heard)
	{
		const float *p = r->vis_n > 0 ? r->ve : r->he;
		VectorCopy(p, hunt_mem[team].pos);
		hunt_mem[team].frame = r->frame;
		hunt_mem[team].round = round_id;
		if (h2)
			hunt_mem[team].src = r->vis_n > 0 ? H2_SIGHT : H2_SOUND;
		return;
	}
	if (hunt_mem[team].frame >= 0 && hunt_mem[team].round == round_id && r->frame - hunt_mem[team].frame >= 20)
	{
		const float dx = hunt_mem[team].pos[0] - self->s.origin[0], dy = hunt_mem[team].pos[1] - self->s.origin[1];
		if (dx * dx + dy * dy < HUNT_CLEAR_R * HUNT_CLEAR_R)
		{
			hunt_mem[team].frame = -1;
			hst.cleared++;
		}
	}
}

// bot_model_hunt2 64: unsearched zones around tz, its neighbours first, then theirs, in exit_rank order so every hunter reads the same list
static int hunt2_search_list(int team, int tz, int frame, int *out)
{
	int q[HUNT2_SEARCH_N + 1], nq = 0, n = 0;
	q[nq++] = tz;
	for (int head = 0, depth_end = 1, depth = 0; head < nq && depth < 2; head++)
	{
		if (head == depth_end)
		{
			depth++;
			depth_end = nq;
			if (depth >= 2)
				break;
		}
		for (int i = 0; i < 6 && nq <= HUNT2_SEARCH_N; i++)
		{
			const int z = model->exit_rank[6 * q[head] + i];
			qboolean dup = z < 0 || z >= model->Z;
			for (int j = 0; j < nq && !dup; j++)
				dup = q[j] == z;
			if (dup)
				continue;
			q[nq++] = z;
			if (!hunt2_searched(team, z, frame))
				out[n++] = z;
		}
	}
	return n;
}

static float adv_hold_s(float u)
{
	// how long people hold (3 s+ holds left out of the unknown: v187mind, quantiles 0 25 50 75 90 100)
	static const float q[6] = { 0.f, .25f, .5f, .75f, .9f, 1.f }, s[6] = { 1.f, 1.7f, 2.8f, 4.2f, 6.1f, 8.f };
	int i = 0;
	while (i < 4 && u > q[i + 1])
		i++;
	return s[i] + (s[i + 1] - s[i]) * (u - q[i]) / (q[i + 1] - q[i]);
}

// Every sample: keep the bot's own last sighting, draw once per lost contact while ahead, end a hold
static void adv_tick(const edict_t *self, slot_t *sl, bm_bot_t *b, const bm_row_t *r)
{
	const int bits = adv_bits(r->team), frame = r->frame;
	if (r->vis_n > 0)
	{
		if (r->vis_n > 1)
			sl->adv_multi = frame;
		if (sl->h2_vis >= 0)
		{
			sl->adv_enemy = sl->h2_vis;
			VectorCopy(r->ve, sl->adv_pos);
			sl->adv_frame = frame;
			sl->adv_round = round_id;
		}
		ast.seen += sl->adv_pick == ADV_GO || sl->adv_pick == ADV_HOLD;
		sl->adv_pick = ADV_NONE;
		sl->adv_drawn = -1;
		return;
	}
	const qboolean ahead = r->t >= 0.f && r->enemies_alive >= 1.f && r->mates_alive + 1.f > r->enemies_alive &&
		hunt_alive0_round == round_id && (int)(r->mates_alive + r->enemies_alive) + 1 < hunt_alive0;
	if (!ahead || sl->adv_round != round_id)
	{
		ast.hold_over += sl->adv_pick == ADV_HOLD;
		sl->adv_pick = ADV_NONE;
		return;
	}
	if (sl->adv_pick == ADV_HOLD && (frame >= sl->adv_until || self->health < sl->adv_hp))
	{
		if (frame >= sl->adv_until)
			ast.hold_time++;
		else
			ast.hold_hit++;
		sl->adv_pick = ADV_MODEL;
		b->next_decision = frame;
	}
	const int since = frame - sl->adv_frame;
	if (sl->adv_drawn == sl->adv_frame || since < ADV_AFTER || since >= HUNT_AHEAD_AFTER)
		return;
	adv_load();
	sl->adv_drawn = sl->adv_frame;
	ast.draws++;
	const float p = (bits & 1) ? adv_chance(self, r->enemies_alive >= 2.f ? bot_adv_q2->value : bot_adv_q->value, bot_adv_k->value, 0) : 0.f;
	const float h = (bits & 2) ? adv_chance(self, bot_adv_h->value, bot_adv_hk->value, 1) : 0.f;
	const float u = rnd(b), u2 = rnd(b), u3 = rnd(b);
	sl->adv_late = u3 < bot_adv_late->value;
	sl->adv_pick = ADV_MODEL;
	const qboolean two = r->enemies_alive >= 2.f && sl->adv_multi > 0 && sl->adv_frame - sl->adv_multi < 10 && sl->adv_multi <= sl->adv_frame;
	if (u < p && two)
		ast.two++;
	else if (u < p)
	{
		sl->adv_pick = ADV_GO;
		sl->adv_route = true;
		ast.go++;
		b->next_decision = frame;
	}
	else if (u >= 1.f - h)
	{
		// an angle: nothing in the way to where the enemy was last seen, or only right in front of it
		vec3_t eye, to;
		VectorCopy(self->s.origin, eye);
		eye[2] += EYE;
		VectorCopy(sl->adv_pos, to);
		const trace_t tr = gi.trace(eye, NULL, NULL, to, (edict_t *)self, MASK_OPAQUE);
		VectorSubtract(tr.endpos, to, eye);
		if (VectorLength(eye) <= ADV_ANGLE_R && self->groundentity && !self->client->bandaging)
		{
			sl->adv_pick = ADV_HOLD;
			sl->adv_until = frame + (int)(adv_hold_s(u2) * 10.f);
			sl->adv_hp = self->health;
			ast.hold++;
			b->next_decision = frame;
		}
		else
			ast.no_angle++;
	}
	ast.model += sl->adv_pick == ADV_MODEL;
}

static qboolean hunt_target(const edict_t *self, slot_t *sl, const bm_bot_t *b, const bm_row_t *r, vec3_t out)
{
	const int bits = (int)bot_model_hunt->value;
	if (!bits || r->t < 0.f || r->enemies_alive < 1.f || r->team < 0 || r->team > TEAM_TOP || hunt_alive0_round != round_id)
		return false;
	if ((int)(r->mates_alive + r->enemies_alive) + 1 >= hunt_alive0)
		return false;	// nobody has died yet
	const int h2 = hunt2_bits();
	if (h2 & 64)
		sl->h2_search_zone = -1;
	if (h2 & 4)
		sl->h2_flank_zone = -1;
	const qboolean ahead = r->mates_alive + 1.f > r->enemies_alive, lone = r->mates_alive < 1.f;
	const qboolean lone1 = (h2 & 8) && lone && r->enemies_alive == 1.f;
	const qboolean use_ahead = (bits & 1) && ahead, use_lone = ((bits & 2) || lone1) && lone && !use_ahead;
	if (!use_ahead && !use_lone)
		return false;
	int wait = use_ahead ? HUNT_AHEAD_AFTER : HUNT_LONE_AFTER;
	const qboolean quick1 = use_ahead && (h2 & 1) && r->enemies_alive == 1.f;
	if (quick1)
		wait = HUNT2_AHEAD1_AFTER;
	else if (use_lone && lone1)
		wait = HUNT2_LONE1_AFTER;
	const int adv = adv_bits(r->team);
	const qboolean adv_go = (adv & 1) && use_ahead && sl->adv_pick == ADV_GO;
	if (adv_go)
		wait = ADV_AFTER;
	else if ((adv & 1) && use_ahead && r->enemies_alive >= 2.f && sl->adv_pick == ADV_MODEL && !sl->adv_late)
	{
		ast.late_shut++;
		return false;
	}
	if (b->last_vis_frame >= 0 && r->frame - b->last_vis_frame < wait)
		return false;
	const int team = r->team;
	qboolean found = false;
	int tgt_enemy = -1, tgt_src = -1;
	if (h2 & 2)
	{
		int best = -1, adv_best = -1;
		float adv_at[3];
		for (int ci = 0; ci < MAX_BOTS; ci++)
		{
			hunt2_t *m = &hunt2_mem[team][ci];
			if (m->round != round_id || m->frame < 0)
				continue;
			if (!hunt2_live(team, ci))
			{
				m->frame = -1;
				h2st.dropped++;
				continue;
			}
			if (adv & 4)
			{
				const int f = adv_known(sl, team, ci, r->frame, adv_at);
				if (f < 0)
					continue;
				if (adv_go && ci == sl->adv_enemy)
				{
					best = ci;
					break;
				}
				if (f > adv_best)
				{
					adv_best = f;
					best = ci;
				}
				continue;
			}
			if (adv_go && ci == sl->adv_enemy)
			{
				best = ci;
				break;
			}
			if ((h2 & 32) || r->frame - m->frame <= HUNT_MEM_MAX)
				best = best < 0 || m->frame > hunt2_mem[team][best].frame ? ci : best;
		}
		if (best >= 0)
		{
			VectorCopy(hunt2_mem[team][best].pos, out);
			if (adv & 4)
				adv_known(sl, team, best, r->frame, out);
			found = true;
			hst.mem++;
			tgt_enemy = best;
			tgt_src = hunt2_mem[team][best].src;
		}
	}
	else if (hunt_mem[team].frame >= 0 && hunt_mem[team].round == round_id && r->frame - hunt_mem[team].frame <= HUNT_MEM_MAX)
	{
		VectorCopy(hunt_mem[team].pos, out);
		found = true;
		hst.mem++;
		if (h2)
			tgt_src = hunt_mem[team].src;
	}
	if (!found && (bits & 4))
	{
		float best = 1e30f;
		for (int p = 0; p < num_players; p++)
		{
			const edict_t *e = players[p];
			if (!e->inuse || !e->client || e->client->resp.team == NOTEAM || e->client->resp.team == team || e->deadflag != DEAD_NO || e->health <= 0)
				continue;
			const float dx = e->s.origin[0] - self->s.origin[0], dy = e->s.origin[1] - self->s.origin[1];
			if (dx * dx + dy * dy < best)
			{
				best = dx * dx + dy * dy;
				const int z = BM_ZoneAt(model, e->s.origin[0], e->s.origin[1], e->s.origin[2], -1);
				if (z >= 0)
					VectorSet(out, (float)model->zone_centre[3 * z], (float)model->zone_centre[3 * z + 1], (float)model->zone_centre[3 * z + 2]);
				else
					VectorCopy(e->s.origin, out);
				found = true;
			}
		}
		hst.nearest += found;
	}
	if (!found)
	{
		if (h2)
			h2st.no_target++;
		return false;
	}
	const float dx = out[0] - self->s.origin[0], dy = out[1] - self->s.origin[1];
	const float mine = dx * dx + dy * dy;
	const int tz2 = (h2 & (4 | 64)) ? BM_ZoneAt(model, out[0], out[1], out[2], -1) : -1;
	qboolean searching = false;
	if ((h2 & 64) && (h2 & 2) && tgt_enemy >= 0 && hunt2_searched(team, tz2, r->frame))
	{
		// the k-th hunter by distance to the spot takes the k-th unsearched zone around it
		int zl[HUNT2_SEARCH_N], k = 0;
		const int n = hunt2_search_list(team, tz2, r->frame, zl);
		for (int p = 0; p < num_players && n > 0; p++)
		{
			const edict_t *e = players[p];
			if (e == self || !e->inuse || !e->client || e->client->resp.team != team || e->deadflag != DEAD_NO || e->health <= 0)
				continue;
			const float ex = out[0] - e->s.origin[0], ey = out[1] - e->s.origin[1], d = ex * ex + ey * ey;
			k += d < mine || (d == mine && e < self);
		}
		if (n > 0)
		{
			const double *c = model->zone_centre + 3 * zl[k % n];
			VectorSet(out, (float)c[0], (float)c[1], (float)c[2]);
			sl->h2_search_zone = zl[k % n];
			searching = true;
			h2st.search_targets++;
			const float sx = out[0] - self->s.origin[0], sy = out[1] - self->s.origin[1];
			if (sx * sx + sy * sy < HUNT_ARRIVED_R * HUNT_ARRIVED_R)
				return false;
		}
	}
	if (!searching && mine < HUNT_ARRIVED_R * HUNT_ARRIVED_R)
		return false;
	if (!searching && (bits & (8 | 16)))
	{
		int nearer = 0;
		const edict_t *near_e[BM_MAX_PEERS + 1];
		for (int p = 0; p < num_players; p++)
		{
			const edict_t *e = players[p];
			if (e == self || !e->inuse || !e->client || e->client->resp.team != team || e->deadflag != DEAD_NO || e->health <= 0)
				continue;
			const float ex = out[0] - e->s.origin[0], ey = out[1] - e->s.origin[1], d = ex * ex + ey * ey;
			if ((d < mine || (d == mine && e < self)) && nearer <= BM_MAX_PEERS)
				near_e[nearer++] = e;
		}
		if ((bits & 8) && nearer >= HUNT_CAP)
		{
			hst.capped++;
			return false;
		}
		if ((bits & 16) && nearer > 0)
		{
			// the target zone's neighbours, by distance to the nearest of the mates nearer in, farthest first; this bot takes the nearer-th
			const int tz = BM_ZoneAt(model, out[0], out[1], out[2], -1);
			int nz[6], n = 0;
			float sc[6];
			for (int i = 0; tz >= 0 && i < 6; i++)
			{
				const int z = model->exit_rank[6 * tz + i];
				if (z < 0 || z == tz)
					continue;
				const double *c = model->zone_centre + 3 * z;
				float m = 1e30f;
				for (int j = 0; j < nearer; j++)
				{
					const float ex = (float)c[0] - near_e[j]->s.origin[0], ey = (float)c[1] - near_e[j]->s.origin[1], d = ex * ex + ey * ey;
					m = d < m ? d : m;
				}
				int k = n++;
				for (; k > 0 && sc[k - 1] < m; k--)
				{
					sc[k] = sc[k - 1];
					nz[k] = nz[k - 1];
				}
				sc[k] = m;
				nz[k] = z;
			}
			const qboolean passed = (h2 & 4) && sl->h2_passed && sl->h2_pass_round == round_id && sl->h2_pass_enemy == tgt_enemy && sl->h2_pass_zone == tz2;
			if (n > 0 && passed)
				h2st.flank_on++;
			else if (n > 0)
			{
				const double *c = model->zone_centre + 3 * nz[(nearer - 1) % n];
				const float fx = (float)c[0] - self->s.origin[0], fy = (float)c[1] - self->s.origin[1];
				if (fx * fx + fy * fy < HUNT_ARRIVED_R * HUNT_ARRIVED_R)
				{
					if (!(h2 & 4))
						return false;
					// a waypoint: from here on to the target itself, until the target's enemy or zone changes
					sl->h2_passed = true;
					sl->h2_pass_round = round_id;
					sl->h2_pass_enemy = tgt_enemy;
					sl->h2_pass_zone = tz2;
					h2st.flank_passed++;
					h2st.flank_on++;
				}
				else
				{
					VectorSet(out, (float)c[0], (float)c[1], (float)c[2]);
					hst.flank++;
					if (h2 & 4)
					{
						sl->h2_flank_zone = nz[(nearer - 1) % n];
						sl->h2_flank_enemy = tgt_enemy;
						sl->h2_flank_tz = tz2;
					}
				}
			}
		}
	}
	DLOG(sl->why_enemy = tgt_enemy; sl->why_age = tgt_enemy >= 0 ? (r->frame - hunt2_mem[team][tgt_enemy].frame) * 0.1f : -1.f; sl->why_code = searching ? "hunt-search" : adv_go ? "hunt-go" : use_ahead ? "hunt-ahead" : "hunt-alone");
	hst.decisions++;
	ast.hunts += adv_go;
	hst.ahead += use_ahead;
	hst.lone += use_lone;
	if (h2)
	{
		h2st.decisions++;
		h2st.quick1 += quick1;
		h2st.lone1 += use_lone && lone1;
		if (tgt_src >= 0 && tgt_src < H2_NSRC)
			h2st.src[tgt_src]++;
	}
	return true;
}

// The running route already heads about that way: a path search would change little, and it is the costly part of a decision
static qboolean route_agrees(const edict_t *self, const bot_intent_input_t *in, const vec3_t target)
{
	const bot_t *b = &self->bot;
	if (!in->has_path || b->next_node == INVALID || b->next_node >= numnodes)
		return false;
	const float ax = target[0] - self->s.origin[0], ay = target[1] - self->s.origin[1];
	const float bx = nodes[b->next_node].origin[0] - self->s.origin[0], by = nodes[b->next_node].origin[1] - self->s.origin[1];
	const float la = sqrtf(ax * ax + ay * ay), lb = sqrtf(bx * bx + by * by);
	return la > 1.f && lb > 1.f && (ax * bx + ay * by) / (la * lb) >= ROUTE_KEEP_COS;
}

// bot_route 2: the opening carries the lane through contact. After ACTION the lane bots stood where the first contact found them
// (v51lanes, LANEDBG: 1,000 u from the spawn at ACTION and 1,144 at 5 s, people on the same lanes 1,150 and 1,496; the team's spread
// stayed at 450 u against people's 600-730), because a fight hands the move to the fight code and the lane's route is not sent on.
// While a lane runs after ACTION, a fight frame keeps routing it waypoint to waypoint, lifts holds, and keeps only the fight's
// strafe legs that go the lane's way (a leg against it gives the frame to the route). Firing still walks and crouches as the fight
// code says, a hit dodge still owns the move, and the guards check every step.
static struct { unsigned long frames, routes, legs_kept, legs_dropped, unheld; } rost;
static void lane_open_fight(edict_t *self, slot_t *sl, const bot_intent_input_t *in, bot_intent_t *out, int frame)
{
	const float *tg = lane_target(sl);
	rost.frames++;
	if ((sl->lane_route || !route_agrees(self, in, tg)) && route_slot_free() && self->groundentity && !self->bot.touching_ladder)
	{
		route_slot_take();
		sl->lane_route = false;
		sl->route_pending = false;
		out->has_target_pos = true;
		DLOG(BOTLIB_DLogGoal(self, "lane-fight"));
		VectorCopy(tg, out->target_pos);
		VectorCopy(tg, sl->route_target);
		sl->lane_routed = frame;
		if (lanes_bits() & 8)
			out->hard_cost = LANE_HARD_COST;
		const int np = lanes_tab.n_pts[sl->lane_spot][sl->lane_id];
		out->has_onward_pos = sl->lane_wp + 1 < np;
		if (out->has_onward_pos)
			VectorCopy(lanes_tab.pt[sl->lane_spot][sl->lane_id][sl->lane_wp + 1], out->onward_pos);
		lst.routes++;
		rost.routes++;
	}
	if (out->hold_until > level.framenum || out->speed == INTENT_STOP)
		rost.unheld++;
	out->hold_until = 0;
	self->bot.director.hold_until = 0;
	if (out->speed < INTENT_RUN)
		out->speed = INTENT_RUN;
	if (out->dodge != INTENT_DODGE_NONE)
	{
		vec3_t yaw_only = { 0, self->s.angles[YAW], 0 }, f, r, dir;
		AngleVectors(yaw_only, f, r, NULL);
		if (out->dodge == INTENT_DODGE_LEFT || out->dodge == INTENT_DODGE_RIGHT)
			VectorScale(r, out->dodge == INTENT_DODGE_RIGHT ? 1.f : -1.f, dir);
		else
			VectorScale(f, out->dodge == INTENT_DODGE_FORWARD ? 1.f : -1.f, dir);
		const float tx = tg[0] - self->s.origin[0], ty = tg[1] - self->s.origin[1];
		if (dir[0] * tx + dir[1] * ty < 0.f)
		{
			out->dodge = INTENT_DODGE_NONE;
			rost.legs_dropped++;
		}
		else
			rost.legs_kept++;
	}
}

static void lanes_route_print(void)
{
	if (BOTLIB_RouteBits() & RT_LANES)
		gi.dprintf("BOTROUTE LANES: map %s persona rows %d; lanes drawn %lu, by bots with their player's lanes %lu, mean rate of the lane got %.2f\n", level.mapname,
			lanep_n, lpst.bots, lpst.with_data, lpst.with_data ? lpst.ratio / lpst.with_data : 0.0);
	if (BOTLIB_RouteBits() & RT_OPEN)
		gi.dprintf("BOTROUTE OPEN: lane fight frames %lu routes %lu holds lifted %lu legs kept %lu dropped %lu\n", rost.frames, rost.routes, rost.unheld,
			rost.legs_kept, rost.legs_dropped);
}

static void lanes_route_reset(void)
{
	memset(&rost, 0, sizeof(rost));
	memset(&lpst, 0, sizeof(lpst));
}

static void apply_decision(edict_t *self, slot_t *sl, const bot_intent_input_t *in, bot_intent_t *out, int frames_left, int frame)
{
	const bm_decision_t *d = &sl->d;
	out->dodge = INTENT_DODGE_NONE;
	out->target_node = INVALID;
	out->has_target_pos = false;
	if (d->hold)
	{
		out->speed = INTENT_STOP;
		out->hop_allowed = false;
		out->hold_until = in->frame + frames_left;
		out->new_goal = false;
		BOTLIB_TravelNote(self, TW_HOLD, true);
		return;
	}
	out->hold_until = 0;
	out->new_goal = in->needs_goal;
	// One draw of hop is one chain: the label is "any hop in the next second", which a second-long bot in a chain would have to win again and again.
	// bot_model_hop 1: a chain is two hops, as the label's own detector counts them. Most end sooner, and a draw spent on those is lost.
	if (in->chain_active && (!((int)bot_model_hop->value & 1) || BOTLIB_StrafeJumpHops(self) >= 2))
		sl->hop_until = 0;
	// Mode 3 is 330 u/s and up, which a bot only reaches hopping. bot_model_hopexec: past the detector's two hops the model's own decisions
	// keep the chain going or end it, as they started it
	const qboolean chain_holds = in->chain_active && bot_model_chain->value && (!bot_model_hopexec->value || BOTLIB_StrafeJumpHops(self) < 2);
	if (d->hop || d->mode == 3 || frame < sl->hop_until || chain_holds)
	{
		out->speed = INTENT_HOP;
		out->hop_allowed = true;
	}
	else
	{
		out->speed = d->mode <= 1 && !((BOTLIB_TravelBits() & TV_RUN) && BOTLIB_TravelLift(self)) ? INTENT_WALK : INTENT_RUN;
		out->hop_allowed = false;
	}
	BOTLIB_TravelNote(self, out->speed == INTENT_WALK ? TW_NETWALK : 0, true);
}

// bot_mate_gap bit 1: personal space from mates in the live round, no enemy in sight, out of fights. Humans trail at a distance and don't
// park on each other; bots walk onto a slow or still mate and stay (#37). With the nearest live mate within bot_mate_gap_u:
// - moving with a moving mate ahead (within 60 degrees of the travel direction, going the same way): walk, so the gap opens;
// - holding, or heading for a spot within the gap of a still mate: the higher entity number of two bots (a human mate never moves for
//   a bot) walks to the nearest plain node in sight on its own floor at gap+64 u or more from every live mate, within gap+256 u.
// Team plans, routes and zones stay as the model picked them.
static int gap_spot(edict_t *self, const edict_t *mate, float gap)
{
	const int team = self->client->resp.team;
	const float lo = gap + 64.f, reach = gap + 256.f;
	enum { NB = 4 };
	int cand[NB];
	float cd[NB];
	int nc = 0;
	for (int n = 0; n < numnodes; n++)
	{
		const node_t *nd = &nodes[n];
		if (!nd->inuse || nd->type != NODE_MOVE || fabsf(nd->origin[2] - self->s.origin[2]) > 40.f)
			continue;
		vec3_t v;
		VectorSubtract(nd->origin, self->s.origin, v);
		const float ds = VectorLength(v);
		if (ds > reach || (nc == NB && ds >= cd[NB - 1]))
			continue;
		VectorSubtract(nd->origin, mate->s.origin, v);
		if (VectorLength(v) < lo)
			continue;
		qboolean clear = true;
		for (int p = 0; p < num_players && clear; p++)
		{
			const edict_t *e = players[p];
			if (e == self || e == mate || !e->inuse || !e->client || e->client->resp.team != team || e->deadflag != DEAD_NO || e->health <= 0)
				continue;
			VectorSubtract(nd->origin, e->s.origin, v);
			clear = VectorLength(v) >= lo;
		}
		if (!clear)
			continue;
		// the nearest few such nodes, nearest first
		int i = nc < NB ? nc++ : NB - 1;
		while (i > 0 && cd[i - 1] > ds)
		{
			cand[i] = cand[i - 1];
			cd[i] = cd[i - 1];
			i--;
		}
		cand[i] = n;
		cd[i] = ds;
	}
	// the nearest one in plain sight: a short walk, not a detour through the map
	for (int i = 0; i < nc; i++)
	{
		vec3_t a, b;
		VectorCopy(self->s.origin, a);
		VectorCopy(nodes[cand[i]].origin, b);
		a[2] += 8.f;
		b[2] += 8.f;
		if (gi.trace(a, NULL, NULL, b, self, MASK_SOLID).fraction >= 1.f)
			return cand[i];
	}
	return INVALID;
}

static void gap_apply(edict_t *self, slot_t *sl, const bot_intent_input_t *in, bot_intent_t *out, int frame)
{
	const float gap = bot_mate_gap_u->value;
	if (sl->gap_round != sl->bot.round)
	{
		sl->gap_round = sl->bot.round;
		sl->gap_until = sl->gap_next = 0;
	}
	if (lights_camera_action > 0 || in->enemy_visible || gap <= 0.f || !self->groundentity || self->bot.touching_ladder)
		return;
	gapst.checks++;
	if (frame < sl->gap_until)
	{
		// on the way to a re-spot: the model's hold waits until it is there
		if (out->speed == INTENT_STOP || out->hold_until > level.framenum)
		{
			out->hold_until = 0;
			out->speed = INTENT_WALK;
		}
		gapst.respot_walks++;
		BOTLIB_TravelNote(self, TW_GAPWALK, false);
		return;
	}
	const int team = self->client->resp.team;
	edict_t *mate = NULL;
	float md = gap;
	for (int p = 0; p < num_players; p++)
	{
		edict_t *e = players[p];
		if (e == self || !e->inuse || !e->client || e->client->resp.team != team || e->deadflag != DEAD_NO || e->health <= 0 || e->solid == SOLID_NOT)
			continue;
		vec3_t v;
		VectorSubtract(e->s.origin, self->s.origin, v);
		const float d = VectorLength(v);
		if (d < md)
		{
			md = d;
			mate = e;
		}
	}
	if (!mate)
		return;
	gapst.near++;
	const float mate_speed = sqrtf(mate->velocity[0] * mate->velocity[0] + mate->velocity[1] * mate->velocity[1]);
	const qboolean mate_still = mate_speed < 40.f;
	const qboolean holding = out->speed == INTENT_STOP || out->hold_until > level.framenum;
	const qboolean i_move = (mate->is_bot && self > mate) || !mate->is_bot;
	qboolean respot = holding && i_move;
	if (!holding)
	{
		const float dx = mate->s.origin[0] - self->s.origin[0], dy = mate->s.origin[1] - self->s.origin[1];
		const float dl = sqrtf(dx * dx + dy * dy);
		const qboolean ahead = in->speed > 40.f && dl > 1.f && (dx * in->velocity[0] + dy * in->velocity[1]) / (dl * in->speed) >= 0.5f;
		// trailing a mate that moves on the same way: walk, so the gap opens. Not behind a still mate: slowing there only stays longer near it
		const qboolean trailing = ahead && mate_speed >= 100.f && mate->velocity[0] * in->velocity[0] + mate->velocity[1] * in->velocity[1] > 0.f;
		if (trailing)
		{
			if (out->speed > INTENT_WALK)
				out->speed = INTENT_WALK;
			out->hop_allowed = false;
			gapst.yields++;
			BOTLIB_TravelNote(self, TW_GAPWALK, false);
		}
		// the spot it is going for is the mate's: pick another
		if (ahead && mate_still && sl->d.distance >= 1.f)
		{
			const float tx = (float)sl->d.target[0] - mate->s.origin[0], ty = (float)sl->d.target[1] - mate->s.origin[1];
			respot = tx * tx + ty * ty < gap * gap;
		}
	}
	if (!respot || frame < sl->gap_next || route_frame == level.framenum)
		return;
	sl->gap_next = frame + BM_COMMIT_SAMPLES;
	const int n = gap_spot(self, mate, gap);
	if (n == INVALID)
	{
		gapst.respot_none++;
		return;
	}
	gapst.respots++;
	BOTLIB_TravelNote(self, TW_GAPWALK, false);
	route_slot_take();
	sl->route_pending = false;
	out->hold_until = 0;
	out->speed = INTENT_WALK;
	out->hop_allowed = false;
	out->has_target_pos = true;
	out->has_onward_pos = false;
	VectorCopy(nodes[n].origin, out->target_pos);
	DLOG(BOTLIB_DLogGoal(self, "mate-gap"));
	sl->gap_until = frame + BM_COMMIT_SAMPLES;
	// the model decides again once it is there, not on its way
	if (sl->bot.next_decision < sl->gap_until)
		sl->bot.next_decision = sl->gap_until;
}

// bot_react (botlib_react.c): the model's zones and the team's newest memory of a live enemy
// bot_reach (v92post): why bots do not reach zones people use. Off (0) nothing runs. bot_reach_file lists "<map> <zone>" lines.
//  1 = once per map, per zone: the nav nodes the zone lookup puts in it (and in the core), and per spawn side the cheapest path from
//      its spawns' nodes to one (cost, jump-ups, ladders, drops, box jumps, jump pads) and whether the node gets back
//  2 = forced-goal trips: from the round's start every bot routes to a listed zone of the map, one after another; a REACH trip line
//      says how each ended (arrived, died, fell, stalled, timeout, over)
//  8 = per listed zone: the director's own next-zone picks of it, decisions with it as the goal5 zone, and entries
static cvar_t *bot_reach, *bot_reach_file;
#define RC_LIST 16
#define RC_STALL 80		// samples without getting RC_GAIN nearer
#define RC_GAIN 48.f
#define RC_TIMEOUT 450
#define RC_SPAWNS 32
static struct
{
	char map[MAX_QPATH];
	int n, zone[RC_LIST], node[BM_SNZ_MAX_ZONES];
	qboolean nodes_done, static_done;
	unsigned long next[RC_LIST], goal[RC_LIST], enter[RC_LIST], decisions;
} rch;

static int rc_bits(void)
{
	if (!bot_reach)
	{
		bot_reach = gi.cvar("bot_reach", "0", 0);
		bot_reach_file = gi.cvar("bot_reach_file", "", 0);
	}
	return (int)bot_reach->value;
}

static int rc_listed(int z)
{
	for (int i = 0; i < rch.n; i++)
		if (rch.zone[i] == z)
			return i;
	return -1;
}

// the map's list, and once the nodes are there the node each zone routes to (the zone lookup puts it in the zone, nearest its centre)
static qboolean rc_ready(void)
{
	if (!rc_bits() || !model || model != model_a)
		return false;
	if (strcmp(rch.map, level.mapname))
	{
		memset(&rch, 0, sizeof(rch));
		Q_strlcpy(rch.map, level.mapname, sizeof(rch.map));
		FILE *f = bot_reach_file->string[0] ? fopen(bot_reach_file->string, "r") : NULL;
		char line[256], mp[MAX_QPATH];
		int z;
		while (f && fgets(line, sizeof(line), f))
			if (sscanf(line, "%63s %d", mp, &z) == 2 && !Q_stricmp(mp, level.mapname) && z >= 0 && z < model->Z && rch.n < RC_LIST && rc_listed(z) < 0)
				rch.zone[rch.n++] = z;
		if (f)
			fclose(f);
		gi.dprintf("REACH list %s: %d zones from %s\n", level.mapname, rch.n, bot_reach_file->string);
	}
	if (!rch.nodes_done && numnodes > 0)
	{
		rch.nodes_done = true;
		float best[BM_SNZ_MAX_ZONES];
		for (int z = 0; z < BM_SNZ_MAX_ZONES; z++)
		{
			rch.node[z] = INVALID;
			best[z] = 1e30f;
		}
		for (int n = 0; n < numnodes; n++)
		{
			const node_t *nd = &nodes[n];
			if (!nd->inuse || nd->type != NODE_MOVE || !nd->num_links)
				continue;
			const int z = BM_ZoneAt(model, nd->origin[0], nd->origin[1], nd->origin[2], -1);
			if (z < 0 || z >= model->Z || z >= BM_SNZ_MAX_ZONES)
				continue;
			float c[3];
			zone_pos(z, c);
			const float d = dist2d(c, nd->origin) + 2.f * fabsf(c[2] - nd->origin[2]);
			if (d < best[z])
			{
				best[z] = d;
				rch.node[z] = n;
			}
		}
	}
	return rch.nodes_done;
}

static int rc_near_node(vec3_t p)
{
	int best = INVALID;
	float bd = 200.f;
	for (int i = 0; i < numnodes; i++)
	{
		if (!nodes[i].inuse || nodes[i].type == NODE_WATER || nodes[i].type == NODE_LADDER || !nodes[i].num_links)
			continue;
		const float d = VectorDistance(p, nodes[i].origin);
		if (d < bd)
		{
			bd = d;
			best = i;
		}
	}
	return best;
}

// bit 1: per zone and spawn side, the cheapest path (the nav's base link costs) from the side's spawn nodes and what it needs
static void rc_static(void)
{
	if (rch.static_done || !(rc_bits() & 1) || !rch.nodes_done)
		return;
	rch.static_done = true;
	const int N = numnodes;
	int sp[2][RC_SPAWNS], nsp[2] = { 0, 0 };
	for (int i = game.maxclients + 1; i < globals.num_edicts; i++)
	{
		edict_t *e = &g_edicts[i];
		if (!e->inuse || !e->classname)
			continue;
		const int s = !strcmp(e->classname, "info_player_deathmatch") || !strcmp(e->classname, "info_player_team1") || !strcmp(e->classname, "info_player_team2") ? 0 : -1;
		if (s < 0 || nsp[s] >= RC_SPAWNS)
			continue;
		const int n = rc_near_node(e->s.origin);
		if (n != INVALID)
			sp[s][nsp[s]++] = n;
	}
	float *dist = malloc(sizeof(float) * N * 2);
	int *prev = malloc(sizeof(int) * N * 2);
	byte *ptype = malloc(N * 2), *done = malloc(N);
	for (int s = 0; s < 1; s++)
	{
		float *D = dist + s * N;
		int *P = prev + s * N;
		byte *T = ptype + s * N;
		for (int i = 0; i < N; i++)
		{
			D[i] = 1e30f;
			P[i] = INVALID;
			T[i] = 0;
			done[i] = 0;
		}
		for (int k = 0; k < nsp[s]; k++)
			D[sp[s][k]] = 0.f;
		for (;;)
		{
			int u = INVALID;
			float du = 1e29f;
			for (int i = 0; i < N; i++)
				if (!done[i] && D[i] < du)
				{
					du = D[i];
					u = i;
				}
			if (u == INVALID)
				break;
			done[u] = 1;
			for (int l = 0; l < nodes[u].num_links; l++)
			{
				const int t = nodes[u].links[l].targetNode;
				if (t < 0 || t >= N || !nodes[t].inuse || nodes[u].links[l].targetNodeType == NODE_POI_LOOKAT)
					continue;
				float c = nodes[u].links[l].cost;
				if (c < 1.f)
					c = VectorDistance(nodes[u].origin, nodes[t].origin);
				if (c < 1.f)
					c = 1.f;
				if (du + c < D[t])
				{
					D[t] = du + c;
					P[t] = u;
					T[t] = nodes[u].links[l].targetNodeType;
				}
			}
		}
	}
	gi.dprintf("REACH static %s: nodes %d zones %d spawn nodes %d %d\n", level.mapname, N, model->Z, nsp[0], nsp[1]);
	for (int z = 0; z < model->Z && z < BM_SNZ_MAX_ZONES; z++)
	{
		int n_in = 0, n_core = 0, best[2] = { INVALID, INVALID };
		for (int n = 0; n < N; n++)
		{
			if (!nodes[n].inuse || !nodes[n].num_links || nodes[n].type == NODE_LADDER || nodes[n].type == NODE_WATER ||
				BM_ZoneAt(model, nodes[n].origin[0], nodes[n].origin[1], nodes[n].origin[2], -1) != z)
				continue;
			n_in++;
			n_core += BOTLIB_NAV_InCore(n);
			for (int s = 0; s < 2; s++)
				if (dist[s * N + n] < 1e29f && (best[s] == INVALID || dist[s * N + n] < dist[s * N + best[s]]))
					best[s] = n;
		}
		float c[3];
		zone_pos(z, c);
		char buf[2][160] = { "", "" };
		for (int s = 0; s < 1; s++)
		{
			if (best[s] == INVALID)
			{
				snprintf(buf[s], sizeof(buf[s]), "none");
				continue;
			}
			int up = 0, lad = 0, drop = 0, box = 0, pad = 0, len = 0, back = 0;
			for (int v = best[s]; v != INVALID && prev[s * N + v] != INVALID && len < N; v = prev[s * N + v], len++)
			{
				const int u = prev[s * N + v], lt = ptype[s * N + v];
				const float dz = nodes[v].origin[2] - nodes[u].origin[2];
				up += lt == NODE_JUMP && dz > STEPSIZE;
				lad += lt == NODE_LADDER || lt == NODE_LADDER_UP || lt == NODE_LADDER_DOWN;
				drop += dz < -60.f;
				box += lt == NODE_BOXJUMP;
				pad += lt == NODE_JUMPPAD;
			}
			for (int k = 0; k < nsp[s] && !back; k++)
				back = BOTLIB_NAV_CanReach(best[s], sp[s][k]);
			snprintf(buf[s], sizeof(buf[s]), "cost %.0f links %d up %d ladder %d drop %d box %d pad %d back %d at %.0f %.0f %.0f",
				dist[s * N + best[s]], len, up, lad, drop, box, pad, back, nodes[best[s]].origin[0], nodes[best[s]].origin[1], nodes[best[s]].origin[2]);
		}
		const int cn = rc_near_node(c);
		// with no way in from the spawns: the nearest node the spawns reach, from the zone's post node (the gap a link would close)
		int gn = INVALID;
		float gd = 1e30f;
		const int pn = rch.node[z];
		if (best[0] == INVALID && pn != INVALID)
			for (int n = 0; n < N; n++)
				if (dist[n] < 1e29f && nodes[n].type != NODE_LADDER && nodes[n].type != NODE_WATER)
				{
					const float d = VectorDistance(nodes[n].origin, nodes[pn].origin);
					if (d < gd)
					{
						gd = d;
						gn = n;
					}
				}
		if (gn != INVALID)
			snprintf(buf[1], sizeof(buf[1]), "gap node %d xy %.0f dz %.0f out %d", gn, dist2d(nodes[gn].origin, nodes[pn].origin), nodes[pn].origin[2] - nodes[gn].origin[2],
				nsp[0] > 0 && BOTLIB_NAV_CanReach(pn, sp[0][0]));
		gi.dprintf("REACH zone %s z %d listed %d centre %.0f %.0f %.0f nodes %d core %d post %d centre_node_zone %d dz %.0f | %s | %s\n", level.mapname, z,
			rc_listed(z) >= 0, c[0], c[1], c[2], n_in, n_core, rch.node[z],
			cn != INVALID ? BM_ZoneAt(model, nodes[cn].origin[0], nodes[cn].origin[1], nodes[cn].origin[2], -1) : -1,
			cn != INVALID ? nodes[cn].origin[2] - c[2] : 0.f, buf[0], buf[1]);
	}
	free(dist);
	free(prev);
	free(ptype);
	free(done);
}

static void rc_end(edict_t *self, slot_t *sl, const char *why, int frame)
{
	const int t = rch.node[sl->rc_zone], cur = self->bot.current_node, goal = self->bot.goal_node;
	const int nn = self->bot.next_node;
	int lt = -1;
	if (cur >= 0 && cur < numnodes && nn >= 0 && nn < numnodes)
		for (int l = 0; l < nodes[cur].num_links; l++)
			if (nodes[cur].links[l].targetNode == nn)
				lt = nodes[cur].links[l].targetNodeType;
	gi.dprintf("REACH trip %s z %d slot %d pers %d end %s t %.1f d0 %.0f best %.0f d %.0f at %.0f %.0f %.0f dz %.0f zone %d goal %d target %d canreach %d path %d/%d next_link %d "
		"req %d fail_noreach %d fail_other %d onroute %d/%d why %d %d %d %d %d %d %d %d fight %d\n",
		level.mapname, sl->rc_zone, (int)(sl - slots), self->bot.skill.persona, why, (frame - sl->rc_start) * 0.1f, sl->rc_d0, sl->rc_best,
		t != INVALID ? VectorDistance(self->s.origin, nodes[t].origin) : -1.f, self->s.origin[0], self->s.origin[1], self->s.origin[2],
		t != INVALID ? self->s.origin[2] - nodes[t].origin[2] : 0.f, sl->bot.zone_valid ? sl->bot.zone : -1, goal, t,
		cur >= 0 && cur < numnodes && t != INVALID ? BOTLIB_NAV_CanReach(cur, t) : -1, self->bot.node_list_current, self->bot.node_list_count, lt,
		sl->rc_req, sl->rc_fail_noreach, sl->rc_fail_other, sl->rc_onroute, sl->rc_samples, sl->rc_why[0], sl->rc_why[1], sl->rc_why[2], sl->rc_why[3],
		sl->rc_why[4], sl->rc_why[5], sl->rc_why[6], sl->rc_why[7], sl->rc_fight);
	sl->rc_on = false;
}

// every sample: the trip's clock and end; whether it routes this sample
static qboolean rc_trip(edict_t *self, slot_t *sl, const bm_bot_t *b, const bm_row_t *r, int frame)
{
	if (!(rc_bits() & 2) || !rc_ready() || rch.n <= 0 || r->t < 0.f)
		return false;
	if (sl->rc_on && sl->rc_round != round_id)
		rc_end(self, sl, "over", frame);
	if (!sl->rc_on)
	{
		const int z = rch.zone[(sl->rc_seq++ + (int)(sl - slots)) % rch.n];
		if (rch.node[z] == INVALID)
			return false;
		sl->rc_on = true;
		sl->rc_zone = z;
		sl->rc_round = round_id;
		sl->rc_start = sl->rc_best_frame = frame;
		sl->rc_d0 = sl->rc_best = VectorDistance(self->s.origin, nodes[rch.node[z]].origin);
		sl->rc_req = sl->rc_fail_noreach = sl->rc_fail_other = sl->rc_samples = sl->rc_onroute = 0;
		memset(sl->rc_why, 0, sizeof(sl->rc_why));
		sl->rc_fight = 0;
		sl->rc_req_frame = -1;
	}
	{
		const int t = rch.node[sl->rc_zone], cur = self->bot.current_node;
		sl->rc_samples++;
		sl->rc_onroute += self->bot.goal_node == t;
		if (sl->rc_req_frame >= 0 && frame > sl->rc_req_frame)
		{
			if (self->bot.goal_node != t)
			{
				if (cur >= 0 && cur < numnodes && !BOTLIB_NAV_CanReach(cur, t))
					sl->rc_fail_noreach++;
				else
					sl->rc_fail_other++;
			}
			sl->rc_req_frame = -1;
		}
	}
	const float d = VectorDistance(self->s.origin, nodes[rch.node[sl->rc_zone]].origin);
	if (r->vis_n > 0)
	{
		// an enemy in sight: the fight has the bot, so the stall and timeout clocks wait
		sl->rc_best_frame++;
		sl->rc_start++;
		sl->rc_fight++;
	}
	if (d < sl->rc_best - RC_GAIN)
	{
		sl->rc_best = d;
		sl->rc_best_frame = frame;
	}
	if (b->zone_valid && b->zone == sl->rc_zone)
		rc_end(self, sl, "arrived", frame);
	else if (frame - sl->rc_best_frame >= RC_STALL)
		rc_end(self, sl, "stalled", frame);
	else if (frame - sl->rc_start >= RC_TIMEOUT)
		rc_end(self, sl, "timeout", frame);
	return sl->rc_on;
}

void BOTLIB_ModelReachRouted(const edict_t *self, int node, int why)
{
	const int si = (int)(self - g_edicts) - 1;
	if (!bot_reach || !(rc_bits() & 2) || si < 0 || si >= MAX_BOTS || !slots[si].rc_on || slots[si].rc_round != round_id || node != rch.node[slots[si].rc_zone])
		return;
	if (why >= 0 && why < 8)
		slots[si].rc_why[why]++;
}

void BOTLIB_ModelReachDeath(edict_t *self)
{
	const int si = (int)(self - g_edicts) - 1;
	if (!bot_reach || !(rc_bits() & 2) || si < 0 || si >= MAX_BOTS || !slots[si].rc_on || slots[si].rc_round != round_id)
		return;
	const int tick = HZ / 10 > 0 ? HZ / 10 : 1;
	rc_end(self, &slots[si], meansOfDeath == MOD_FALLING ? "fell" : "died", level.framenum / tick);
}

// bit 8: the director's own picks of the listed zones, and entries
static void rc_count(const slot_t *sl, const bm_bot_t *b, qboolean decided)
{
	if (!(rc_bits() & 8) || !rc_ready() || rch.n <= 0)
		return;
	if (decided)
	{
		rch.decisions++;
		int i = rc_listed(sl->d.next_zone);
		if (i >= 0)
			rch.next[i]++;
		i = sl->goal_round == b->round ? rc_listed(sl->goal_zone) : -1;
		if (i >= 0)
			rch.goal[i]++;
	}
}

static void rc_enter(slot_t *sl, const bm_bot_t *b)
{
	if (!(rc_bits() & 8) || !rc_ready() || rch.n <= 0 || !b->zone_valid)
		return;
	if (b->zone != sl->rc_prev_zone)
	{
		const int i = rc_listed(b->zone);
		if (i >= 0)
			rch.enter[i]++;
		sl->rc_prev_zone = b->zone;
	}
}

static void rc_print(void)
{
	if (!bot_reach || !(rc_bits() & 8) || rch.n <= 0)
		return;
	for (int i = 0; i < rch.n; i++)
		gi.dprintf("REACH pick %s z %d next %lu goal %lu enter %lu of decisions %lu\n", rch.map, rch.zone[i], rch.next[i], rch.goal[i], rch.enter[i], rch.decisions);
	memset(rch.next, 0, sizeof(rch.next));
	memset(rch.goal, 0, sizeof(rch.goal));
	memset(rch.enter, 0, sizeof(rch.enter));
	rch.decisions = 0;
}

int BOTLIB_ModelZoneN(void)
{
	return model ? model->Z : 0;
}

void BOTLIB_ModelZoneCentre(int z, vec3_t out)
{
	const double *c = model->zone_centre + 3 * z;
	VectorSet(out, (float)c[0], (float)c[1], (float)c[2]);
}

qboolean BOTLIB_ModelEnemyKnown(int team, vec3_t out, float *age_s)
{
	if (!model || team < 0 || team > TEAM_TOP)
		return false;
	const int tick = HZ / 10 > 0 ? HZ / 10 : 1, frame = level.framenum / tick;
	int best = -1;
	if (hunt2_bits() & 2)
	{
		for (int ci = 0; ci < MAX_BOTS; ci++)
		{
			const hunt2_t *m = &hunt2_mem[team][ci];
			if (m->round == round_id && m->frame >= 0 && hunt2_live(team, ci) && (best < 0 || m->frame > hunt2_mem[team][best].frame))
				best = ci;
		}
		if (best < 0)
			return false;
		VectorCopy(hunt2_mem[team][best].pos, out);
		*age_s = (frame - hunt2_mem[team][best].frame) * 0.1f;
		return true;
	}
	if (hunt_mem[team].frame < 0 || hunt_mem[team].round != round_id)
		return false;
	VectorCopy(hunt_mem[team].pos, out);
	*age_s = (frame - hunt_mem[team].frame) * 0.1f;
	return true;
}

// bot_adv 2: this bot stands on its angle
qboolean BOTLIB_ModelAdvHolds(const edict_t *self)
{
	const int i = (int)(self - g_edicts) - 1;
	return bot_adv && i >= 0 && i < MAX_BOTS && slots[i].adv_pick == ADV_HOLD;
}

void BOTLIB_ModelDirect(edict_t *self, const bot_intent_input_t *in, bot_intent_t *out)
{
	const int slot_i = (int)(self - g_edicts) - 1;
	const qboolean timing = stats_on();
	if (slot_i < 0 || slot_i >= MAX_BOTS)
		return;
	use_model(self);
	if (timing)
		stat_enter();
	const double t0 = timing ? clock_us() : 0.0;

	if (lights_camera_action > 0 && !was_countdown)
		round_id++;
	if (lights_camera_action <= 3 && was_countdown && round_action_frame < 0)
		round_action_frame = level.framenum - (3 - (lights_camera_action > 0 ? lights_camera_action : 0)) * (HZ / 10 > 0 ? HZ / 10 : 1);
	if (lights_camera_action > 3)
		round_action_frame = -1;
	was_countdown = lights_camera_action > 0;

	if (!(team_round_going || lights_camera_action > 0) || (lights_camera_action <= 0 && round_action_frame < 0))
	{
		if (timing)
			mst.us += clock_us() - t0;
		return;
	}

	slot_t *sl = &slots[slot_i];
	bm_bot_t *b = &sl->bot;
	const int tick = HZ / 10 > 0 ? HZ / 10 : 1;
	const int frame = level.framenum / tick;
	bm_row_t row;
	const int was_round = b->round;
	fill_row(self, sl, &row, frame);
	BM_Observe(model, b, &row);
	if (bot_model_hunt->value)
		hunt_observe(self, sl, &row);
	if (bot_model_hunt->value && adv_bits(row.team))
		adv_tick(self, sl, b, &row);
	{
		const bot_persona_t *p = bot_model_style->value ? BOTLIB_PERSONA_Get(self->bot.skill.persona) : NULL;
		for (int k = 0; k < 8; k++)
			b->style[k] = p ? p->style[k] : 0.f;
	}
	if (timing)
		mst.bots++;
	if (was_round != b->round)
	{
		sl->has_decision = false;
		sl->hop_until = 0;
		b->next_decision = frame + slot_i % BM_COMMIT_SAMPLES;	// spread the passes over the second
		if ((cd_bits() & 32) && lights_camera_action > 0)
			b->next_decision = frame;	// bot_countdown 32: off at once in the countdown, as people leave the spawn
		b->last_vis_n = 0;
		sl->goal_zone = sl->goal_from = sl->goal_round = -1;
		sl->hunt_on = false;
	}
	if (bot_model_open->value && open_ok)
	{
		open_round_start(self, &row);
		open_check(sl, b, &row, in);
	}
	BOTLIB_NAV_SetHardDrop(lanes_ok && (lanes_bits() & 40) == 40 ? LANE_HARD_DROP : 0.f);
	BOTLIB_NAV_SetSmallDrop((cd_bits() & 65536) ? CD_SMALL_DROP : 0.f, (cd_bits() & 262144) != 0);
	if ((lanes_bits() & 256) && lights_camera_action > 0)
	{
		// debug: a turn back (heading 135 deg+ off within 0.2 s, both 150 u/s+) in the countdown, with what the lane and the route did
		const float v = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]), h = atan2f(self->velocity[1], self->velocity[0]);
		float dh = fabsf(h - sl->rv_h[1]);
		dh = dh > (float)M_PI ? 2.f * (float)M_PI - dh : dh;
		if (v >= 150.f && sl->rv_v[1] >= 150.f && dh > 2.356f && self->groundentity)
		{
			const bot_t *bt = &self->bot;
			const int cn = bt->current_node, nn = bt->next_node;
			gi.dprintf("LANEDBG rev round %d slot %d t %.1f at %.0f %.0f %.0f lane_on %d lane %d.%d wp %d d_wp %.0f routed %d samples ago leg %d head %d cdx %d chain %d cur %d (%.0f u, %.0f %.0f) next %d (%.0f u, %.0f %.0f) goal %d list %d/%d\n",
				round_id, slot_i, row.t, self->s.origin[0], self->s.origin[1], self->s.origin[2], sl->lane_on, sl->lane_spot, sl->lane_id, sl->lane_wp,
				sl->lane_on ? dist2d(self->s.origin, lanes_tab.pt[sl->lane_spot][sl->lane_id][sl->lane_wp]) : -1.f, sl->lane_routed >= 0 ? frame - sl->lane_routed : -1,
				sl->leg_on, sl->leg_head, sl->cdx, in->chain_active, cn, cn >= 0 && cn < numnodes ? VectorDistance(self->s.origin, nodes[cn].origin) : -1.f,
				cn >= 0 && cn < numnodes ? nodes[cn].origin[0] : 0.f, cn >= 0 && cn < numnodes ? nodes[cn].origin[1] : 0.f, nn,
				nn >= 0 && nn < numnodes ? VectorDistance(self->s.origin, nodes[nn].origin) : -1.f, nn >= 0 && nn < numnodes ? nodes[nn].origin[0] : 0.f,
				nn >= 0 && nn < numnodes ? nodes[nn].origin[1] : 0.f, bt->goal_node, bt->node_list_current, bt->node_list_count);
		}
		sl->rv_h[1] = sl->rv_h[0];
		sl->rv_v[1] = sl->rv_v[0];
		sl->rv_h[0] = h;
		sl->rv_v[0] = v;
	}
	if ((lanes_bits() & 256) && lights_camera_action <= 0 && lights_camera_action > -2 && sl->lane_round == round_id && sl->lane_said != round_id)
	{
		sl->lane_said = round_id;
		const bot_persona_t *me = BOTLIB_PERSONA_Get(self->bot.skill.persona);
		gi.dprintf("LANEDBG go round %d slot %d team %d lane %d.%d rifle %d at %.0f %.0f %.0f way_on %d wp %d why %d cdx %d own %d who %s hp %d\n", round_id, slot_i, row.team, sl->lane_spot, sl->lane_id,
			lane_rifle(self), self->s.origin[0], self->s.origin[1], self->s.origin[2], sl->lane_on, sl->lane_wp, sl->lane_on ? -1 : sl->lane_end_why, sl->cdx, sl->cdx_own, me ? me->id : "-", self->health);
	}
	if (lanes_bits() && lanes_ok)
	{
		lanes_round_start(&row);
		lanes_check(self, sl, b, &row, in, frame);
		lanes_measure(&row);
	}
	cd_draw(self, sl, b, frame);
	// bot_lanes bit 4: with an enemy in sight the model moves the bot as usual; the lane picks up again after (bot_countdown 8: and a drawn drop)
	const qboolean lane_live = sl->lane_on && !sl->cd_on && !((lanes_bits() & 4) && row.vis_n > 0);
	if (sl->lane_on && !lane_live)
	{
		sl->lane_route = true;
		lst.paused++;
	}
	if (snpos_bits() && snz_ok)
		snp_check(self, sl, b, &row, frame);
	const qboolean rc_go = rc_bits() && rc_trip(self, sl, b, &row, frame);
	if (rc_bits())
	{
		rc_enter(sl, b);
		rc_static();
	}
	if (linger_bits() & 2)
		linger_tick(sl, b, self, (int)row.vis_n, frame);

	if (row.t >= 0.f && BOTLIB_PlaceHas(self))
	{
		botlib_place_stats_t *pst = BOTLIB_PlaceStats();
		pst->samples++;
		pst->lr_here += BOTLIB_PlaceLR(self, row.x, row.y, row.z);
	}
	float F[BM_NF];
	qboolean have_features = false;
	const qboolean onset = row.vis_n > 0 && b->last_vis_n == 0 && sl->has_decision && frame >= b->next_decision - BM_COMMIT_SAMPLES + ONSET_MIN_SAMPLES;
	b->last_vis_n = row.vis_n;
	const qboolean won = row.t >= 0.f && row.enemies_alive == 0.f;
	const qboolean fight = (in->enemy_visible && (in->firing || in->since_fire < FIGHT_LINGER_S)) || out->edge;
	sl->tr_fight = fight;
	sl->tr_won = won;
	sl->tr_routed = 0;
	sl->tr_live = 1;
	sl->tr_t10 = (int)rint(row.t * 10.f);

	if (!won && !fight && (frame >= b->next_decision || onset))
	{
		float L[BM_MAX_OUT], u[4];
		BM_Features(model, b, &row, F);
		have_features = true;
		BM_Forward(model, F, L);
		qboolean ok = true;
		for (int i = 0; i < model->n_out; i++)
			if (!isfinite(L[i]))
				ok = false;
		if (ok)
		{
			for (int i = 0; i < 4; i++)
				u[i] = rnd(b);
			bm_zone_w_t zw_buf;
			const bm_zone_w_t *zw_spread = bot_model_spread->value > 0.f ? spread_weights(self, &row, &zw_buf) : NULL;
			DLOG(BOTLIB_DLogZoneRule(0, zw_spread));
			const bm_zone_w_t *zw = persona_zone_weights(self, &row, &zw_buf, zw_spread);
			DLOG(BOTLIB_DLogZoneRule(1, zw));
			if (snpos_bits() & 1)
				zw = snp_zone_weights(self, &row, &zw_buf, zw);
			DLOG(BOTLIB_DLogZoneRule(2, zw));
			// bot_topgoal: up a ladder, the draws that lead back down it weigh little until the bot has gone on
			const qboolean tg_on = BOTLIB_TopGoalBits() && BOTLIB_TopGoalOn(self);
			bm_decision_t tg_d0;
			if (tg_on)
			{
				BM_DecideW(model, b, &row, L, u, &tg_d0, zw, NULL);
				if (BOTLIB_TopGoalActs(self))
				{
					if (!zw)
						zw_buf.n = 0, zw = &zw_buf;
					for (int z = 0; z < model->Z && zw_buf.n < BM_ZONE_W_MAX; z++)
						if (tg_zone_back(self, z))
						{
							zw_buf.zone[zw_buf.n] = (short)z;
							zw_buf.mul[zw_buf.n++] = TG_BACK_W;
						}
					if (sl->goal_zone >= 0 && tg_zone_back(self, sl->goal_zone))
						sl->goal_until = frame;
				}
			}
			// bot_place: the player's places weigh the zones (bit 1), the 1 s displacement (bit 2) and the hold (bit 4)
			const int plb = BOTLIB_PlaceBits();
			const qboolean place_on = plb > 0 && row.vis_n == 0 && BOTLIB_PlaceActs(self);
			botlib_place_stats_t *pst = BOTLIB_PlaceStats();
			if (plb > 0 && self->bot.skill.persona)
				pst->decisions++;
			zw = place_zone_weights(self, &row, &zw_buf, zw);
			DLOG(BOTLIB_DLogZoneRule(3, zw));
			float dispw[BM_K_DISP];
			double dxy[2 * BM_K_DISP];
			const qboolean place_disp = place_on && (plb & 2);
			if (place_disp)
			{
				BM_DispTargets(model, b, &row, dxy);
				for (int i = 0; i < BM_K_DISP; i++)
					dispw[i] = expf(BOTLIB_PlaceLogW(self, (float)dxy[2 * i], (float)dxy[2 * i + 1], row.z, BOTLIB_PlaceK()));
			}
			const qboolean tg_disp = tg_on && BOTLIB_TopGoalActs(self);
			if (tg_disp)
			{
				BM_DispTargets(model, b, &row, dxy);
				for (int i = 0; i < BM_K_DISP; i++)
				{
					vec3_t p;
					VectorSet(p, (float)dxy[2 * i], (float)dxy[2 * i + 1], row.z);
					dispw[i] = (place_disp ? dispw[i] : 1.f) * (BOTLIB_TopGoalBack(self, p) ? TG_BACK_W : 1.f);
				}
			}
			BM_DecideW(model, b, &row, L, u, &sl->d, zw, place_disp || tg_disp ? dispw : NULL);
			if (place_on)
			{
				pst->weighted++;
				bm_decision_t d0;
				BM_DecideW(model, b, &row, L, u, &d0, zw, NULL);
				pst->disp_changed += d0.disp != sl->d.disp;
				pst->lr_end_w += BOTLIB_PlaceLR(self, (float)sl->d.target[0], (float)sl->d.target[1], row.z);
				pst->lr_end_u += BOTLIB_PlaceLR(self, (float)d0.target[0], (float)d0.target[1], row.z);
				if (pl_zw_n0 >= 0)
					pst->next_changed += sl->d.next_zone != place_unweighted_next(b, L, u[3], &zw_buf);
				if (plb & 4)
				{
					const float ph = model->hold_given_joint[sl->d.joint];
					const float e = expf(BOTLIB_PlaceLogW(self, row.x, row.y, row.z, BOTLIB_PlaceHK()));
					const qboolean h2 = u[1] < ph * e / (1.f - ph + ph * e);
					pst->hold_added += h2 && !sl->d.hold;
					pst->hold_dropped += !h2 && sl->d.hold;
					sl->d.hold = h2;
				}
			}
			if (zw_spread)
				spr.next_changed += sl->d.next_zone != BM_SampleNext(model, b, L, u[3], NULL);
			else if (zw)
				pz.next_changed += sl->d.next_zone != BM_SampleNext(model, b, L, u[3], NULL);
			sl->has_decision = true;
			qboolean laning = lane_live;
			if (laning)
			{
				sl->d.hold = 0;
				lst.lane_decisions++;
			}
			const qboolean lifted = sl->lg_force;
			if (lifted)
			{
				sl->d.hold = 0;
				sl->lg_force = false;
			}
			const qboolean opening = !laning && bot_model_open->value && open_hold(sl, b, frame);
			if (opening)
			{
				if (((int)bot_model_open->value & 4) && sl->open_zone != b->zone)
					sl->d.hold = 0;
			}
			else if (bot_model_goal5->value && model->head_k[BM_H_GOAL5])
				goal5_step(sl, b, &row, L, frame, onset, zw, F);
			vec3_t hunt_pos;
			qboolean hunting = bot_model_hunt->value && hunt_target(self, sl, b, &row, hunt_pos);
			if (hunting && (snpos_bits() & 4) && snz_ok && snp_sniper(self))
			{
				sst.hunts_seen++;
				if (dist2d(self->s.origin, hunt_pos) > SNP_KEEP_D && snp_line(self, self->s.origin, hunt_pos))
				{
					hunting = false;
					sst.kept_back++;
				}
				else
				{
					const int z = snp_draw(self, -1, hunt_pos, sl);
					if (z >= 0)
					{
						if (!sl->snp_on || sl->snp_zone != z || sl->snp_round != round_id)
							snp_set(sl, z, frame);
						hunting = false;
						sst.redirected++;
					}
				}
			}
			const qboolean adv_hold = sl->adv_pick == ADV_HOLD && row.vis_n == 0 && !laning && !sl->cd_on && adv_bits(row.team);
			if (adv_hold)
				hunting = false;
			sl->hunt_on = hunting;
			if (hunting && laning)
			{
				lane_end(self, sl, b, frame, &lst.hunted);
				laning = false;
			}
			if (hunting)
			{
				VectorCopy(hunt_pos, sl->hunt_pos);
				sl->d.hold = 0;
				const int hz = BM_ZoneAt(model, hunt_pos[0], hunt_pos[1], hunt_pos[2], -1);
				if (hz >= 0)
					sl->d.next_zone = hz;
			}
			const qboolean adv_new = hunting && sl->adv_pick == ADV_GO && sl->adv_route;
			// bot_snpos: on the way to the post (or back to it) the model's stops and 1 s legs wait
			const qboolean post_route = snpos_bits() && !laning && !hunting && sl->snp_on && sl->snp_round == round_id && row.vis_n == 0 &&
				b->zone_valid && b->zone != sl->snp_zone;
			if (post_route)
			{
				sl->d.hold = 0;
				sl->d.next_zone = sl->snp_zone;
				sst.routes++;
				sst.led_back += sl->snp_from >= 0;
			}
			// bot_reach 2: the forced-goal trip routes over everything else
			const qboolean reach_route = rc_go && row.vis_n == 0;
			if (reach_route)
			{
				sl->d.hold = 0;
				hunting = laning = false;
				sl->hunt_on = false;
			}
			if (rc_bits())
				rc_count(sl, b, true);
			if (trace_file)
			{
				float top = L[0], sum = 0.f, hop = 0.f, nearly = 0.f;
				for (int i = 1; i < BM_K_JOINT; i++)
					top = L[i] > top ? L[i] : top;
				for (int i = 0; i < BM_K_JOINT; i++)
				{
					const float p = expf(L[i] - top), cx = model->centres[2 * (i % BM_K_DISP)], cy = model->centres[2 * (i % BM_K_DISP) + 1];
					sum += p;
					if (i >= BM_K_DISP)
						hop += p;
					if (cx * cx + cy * cy < ROUTE_MIN_DIST * ROUTE_MIN_DIST)
						nearly += p;
				}
				sl->p_hop = hop / sum;
				sl->p_near = nearly / sum;
				sl->p_hold = 1.f / (1.f + expf(-L[BM_K_JOINT + BM_K_NEXT + BM_K_MODE]));
				sl->tr_frame_decided = frame;
			}
			b->next_decision = frame + BM_COMMIT_SAMPLES;
			// The label is "stays within 64 u for the next second". In humans that is rarely a frozen second: still frames in it are about uniform on
			// 0-100% (mean 47-55%, 13-19% all still, wfall, urban2). So stand for that long, then decide again.
			if (sl->d.hold && bot_model_holdfrac->value)
			{
				const int n = 1 + (int)(rnd(b) * BM_COMMIT_SAMPLES);
				b->next_decision = frame + (n < BM_COMMIT_SAMPLES ? n : BM_COMMIT_SAMPLES);
			}
			sl->hop_until = sl->d.hold ? 0 : (sl->d.hop || sl->d.mode == 3) && bot_model_chain->value ? frame + HOP_DRAW_SAMPLES : sl->hop_until;
			if (timing)
				mst.decisions++;
			sl->route_pending = false;
			sl->snp_route_pending = false;
			const qboolean open_route = opening && ((int)bot_model_open->value & 4) && sl->open_zone != b->zone;
			// bot_place 16: a goal5 zone the place weights chose is where the route goes, until the bot is there or the goal lapses
			const qboolean place_route = !opening && !laning && !hunting && !post_route && !sl->cd_on && sl->goal_place && row.vis_n == 0 &&
				sl->goal_round == b->round && frame < sl->goal_until && sl->goal_zone >= 0 && b->zone_valid && b->zone != sl->goal_zone;
			if (place_route)
			{
				sl->d.hold = 0;
				BOTLIB_PlaceStats()->goal_routes++;
			}
			// bot_lanes bit 8: a lane ended with a hard link ahead on its route; the model's route replaces it
			const qboolean reroute = sl->lane_reroute && !laning;
			if (reroute)
			{
				sl->lane_reroute = false;
				sl->d.hold = 0;
			}
			const qboolean cdgo = sl->cd_on && !hunting;
			if (cdgo)
				sl->d.hold = 0;
			if (adv_hold && !reach_route)
			{
				sl->d.hold = 1;
				sl->hop_until = 0;
				b->next_decision = sl->adv_until < frame + BM_COMMIT_SAMPLES ? sl->adv_until : frame + BM_COMMIT_SAMPLES;
			}
			sl->tg_free = !reach_route && !cdgo && !hunting && !open_route && !laning && !post_route;
			if (tg_on && sl->tg_free && !sl->d.hold)
				BOTLIB_TopGoalLog(self, "draw", tg_draw_back(self, &tg_d0), tg_draw_back(self, &sl->d));
			// at a post up a ladder the draw that still leads down goes to the post's own spot, or stays there
			const qboolean tg_post = tg_disp && sl->tg_free && !sl->d.hold && BOTLIB_ModelAtPost(self) && snz_node[sl->snp_zone] != INVALID && tg_draw_back(self, &sl->d);
			if (tg_post)
			{
				sl->d.hold = dist2d(self->s.origin, nodes[snz_node[sl->snp_zone]].origin) < TG_POST_R;
				BOTLIB_TopGoalLog(self, sl->d.hold ? "stay" : "topost", true, false);
			}
			if (bot_model_route->value && !sl->d.hold && (reach_route || cdgo || hunting || open_route || place_route || laning || post_route || tg_post || reroute || lifted || sl->d.distance >= ROUTE_MIN_DIST || !in->has_path))
			{
				// where the displacement ends; with no displacement worth a route and none running, the next zone
				VectorSet(sl->route_target, (float)sl->d.target[0], (float)sl->d.target[1], (float)sl->d.target[2]);
				if (reach_route)
					VectorCopy(nodes[rch.node[sl->rc_zone]].origin, sl->route_target);
				else if (cdgo)
					VectorCopy(nodes[sl->cd_to].origin, sl->route_target);
				else if (hunting)
					VectorCopy(hunt_pos, sl->route_target);
				else if (open_route)
					VectorSet(sl->route_target, (float)model->zone_centre[3 * sl->open_zone], (float)model->zone_centre[3 * sl->open_zone + 1], (float)model->zone_centre[3 * sl->open_zone + 2]);
				else if (place_route)
					VectorSet(sl->route_target, (float)model->zone_centre[3 * sl->goal_zone], (float)model->zone_centre[3 * sl->goal_zone + 1], (float)model->zone_centre[3 * sl->goal_zone + 2]);
				else if (laning)
					VectorCopy(lane_target(sl), sl->route_target);
				else if (post_route || tg_post)
					VectorCopy(nodes[snz_node[sl->snp_zone]].origin, sl->route_target);
				else if (sl->d.distance < ROUTE_MIN_DIST && sl->d.next_zone >= 0)
					VectorSet(sl->route_target, (float)model->zone_centre[3 * sl->d.next_zone], (float)model->zone_centre[3 * sl->d.next_zone + 1], (float)model->zone_centre[3 * sl->d.next_zone + 2]);
				DLOG(
					const qboolean step = sl->d.distance >= ROUTE_MIN_DIST || sl->d.next_zone < 0;
					const qboolean goal5 = !step && sl->goal_round == b->round && sl->goal_zone >= 0 && sl->goal_zone == sl->d.next_zone;
					const qboolean own = !reach_route && !cdgo && !hunting && !open_route && !laning && !post_route;
					BOTLIB_DLogPlan(self, reach_route ? "forced" : cdgo ? "countdown-drop" : hunting ? sl->why_code : open_route ? "opening" : place_route ? "place" : laning ? "lane" :
						post_route ? "post" : reroute || lifted ? "reroute" : step ? "step" : goal5 ? "goal5" : "zone");
					if (hunting)
						BOTLIB_DLogHunt(self, sl->why_enemy, sl->why_age, hunt_pos, row.mates_alive, row.enemies_alive);
					else if (own && (place_route || goal5))
						BOTLIB_DLogUseDrawn(self, 0);
					else if (own)
						BOTLIB_DLogModel(self, model, b, &row, L, zw, &sl->d, -1, false, step, place_disp ? dispw : NULL, step ? u[0] : u[3], F);
					else if (laning)
						BOTLIB_DLogGoalNum(self, true, "lane", (float)sl->lane_id), BOTLIB_DLogGoalNum(self, true, "wp", (float)sl->lane_wp);
					else if (post_route)
						BOTLIB_DLogUseDrawn(self, 1));
				// bot_model_hopexec: a chain near its route's end takes the new route, which it runs on along
				const qboolean chain_end = bot_model_hopexec->value && in->chain_active && in->has_path && in->goal_dist < HOPEXEC_ROUTE_END;
				// a post's route is the post's: a running route that only heads the same way goes somewhere else
				const qboolean post_new = post_route && (self->bot.goal_node == INVALID || self->bot.goal_node >= numnodes ||
					VectorDistance(nodes[self->bot.goal_node].origin, nodes[snz_node[sl->snp_zone]].origin) > 256.f);
				const qboolean reach_new = reach_route && self->bot.goal_node != rch.node[sl->rc_zone];
				sl->route_pending = (chain_end || !route_agrees(self, in, sl->route_target) || (laning && sl->lane_route) || (cdgo && sl->cd_route) || post_new || reach_new || adv_new || reroute || lifted) &&
					!(in->chain_active && bot_model_chain->value && !chain_end);
				const qboolean must = reach_route || cdgo || adv_new || open_route || laning || reroute || lifted || chain_end || row.t < 0.f;
				const qboolean kept = frame < sl->keep_until + 2 && frame >= sl->keep_until - BM_COMMIT_SAMPLES;
				if (sl->route_pending && !must && !kept && in->has_path && !in->needs_goal && in->goal_dist > 64.f && !in->enemy_visible && !row.vis_n && !row.heard &&
					BOTLIB_HandKeep(self, sl->route_target))
				{
					sl->keep_until = frame + BM_COMMIT_SAMPLES;
					sl->route_pending = false;
				}
				if (sl->route_pending)
					sl->adv_route = false;
				if (cdgo)
					sl->cd_route = false;
				sl->snp_route_pending = post_route && sl->route_pending;
				if (laning)
					sl->lane_route = false;
				if (timing && !sl->route_pending)
					mst.routes_kept++;
			}
			if (hunting && bot_huntnav->value)
				BOTLIB_HuntNavDecide(self, sl->route_pending, hunt_pos);
		}
		else if (timing)
			mst.nonfinite++;
	}

	if (fight && timing)
		mst.fight_frames++;
	// bot_countdown 8: a drop drawn between decisions is routed to at once
	if (sl->cd_on && sl->cd_route && sl->has_decision && !won && !fight)
	{
		VectorCopy(nodes[sl->cd_to].origin, sl->route_target);
		DLOG(BOTLIB_DLogPlan(self, "countdown-drop"));
		sl->route_pending = true;
		sl->cd_route = false;
	}
	// bot_lanes: a waypoint reached between decisions routes on to the next at once
	else if (lane_live && sl->lane_route && sl->has_decision && !won && !fight)
	{
		VectorCopy(lane_target(sl), sl->route_target);
		DLOG(BOTLIB_DLogPlan(self, "lane"); BOTLIB_DLogGoalNum(self, true, "lane", (float)sl->lane_id); BOTLIB_DLogGoalNum(self, true, "wp", (float)sl->lane_wp));
		sl->route_pending = true;
		sl->lane_route = false;
	}
	if ((BOTLIB_RouteBits() & RT_OPEN) && lane_live && fight && !out->edge && row.t >= 0.f && sl->has_decision && !won && bot_model->value != 2)
		lane_open_fight(self, sl, in, out, frame);
	if (sl->has_decision && !won && !fight && bot_model->value != 2)	// 2: think and log, the rule director plays
	{
		apply_decision(self, sl, in, out, (b->next_decision - frame) * tick, frame);
		DLOG(BOTLIB_DLogLayer(self, sl->adv_pick == ADV_HOLD && sl->hunt_on == false && sl->d.hold ? "wait-for-him" : "model"));
		self->bot.director.hold_until = 0;	// its stops are the rule director's own, and would still stand when a fight hands it the bot back
		if (sl->route_pending && route_slot_free() && self->groundentity && !self->bot.touching_ladder)
		{
			route_slot_take();
			sl->route_pending = false;
			if (sl->rc_on && sl->rc_round == round_id && rc_bits() && VectorCompare(sl->route_target, nodes[rch.node[sl->rc_zone]].origin))
			{
				sl->rc_req++;
				sl->rc_req_frame = frame;
			}
			out->has_target_pos = true;
			DLOG(BOTLIB_DLogGoal(self, NULL));
			VectorCopy(sl->route_target, out->target_pos);
			if (sl->hunt_on && bot_huntnav->value)
				sl->hunt_route_frame = level.framenum;
			if (sl->snp_route_pending && (snpos_bits() & 8) && !sl->lane_on)
			{
				out->hard_cost = LANE_HARD_COST;
				sl->snp_routed = frame;
			}
			else
				sl->snp_routed = -1;
			sl->snp_route_pending = false;
			if (sl->lane_on)
			{
				sl->lane_routed = frame;
				if (lanes_bits() & 8)
					out->hard_cost = LANE_HARD_COST;
				const int np = lanes_tab.n_pts[sl->lane_spot][sl->lane_id];
				out->has_onward_pos = sl->lane_wp + 1 < np;
				if (out->has_onward_pos)
					VectorCopy(lanes_tab.pt[sl->lane_spot][sl->lane_id][sl->lane_wp + 1], out->onward_pos);
				lst.routes++;
			}
			else if (sl->d.next_zone >= 0)
			{
				const double *c = model->zone_centre + 3 * sl->d.next_zone;
				out->has_onward_pos = true;
				VectorSet(out->onward_pos, (float)c[0], (float)c[1], (float)c[2]);
			}
			sl->tr_routed = 1;
		}
		// bot_lanes: no stop or walk on the way out; humans run their first legs
		if (lane_live && out->speed < INTENT_RUN)
		{
			out->speed = INTENT_RUN;
			out->hold_until = 0;
		}
		// bot_countdown 512: people strafe-jump out of the spawn (1,200-1,500 u by ACTION, bots 1,000-1,250); a bot on its lane hops too
		if ((cd_bits() & 512) && lane_live && lights_camera_action > 0)
		{
			out->speed = INTENT_HOP;
			out->hop_allowed = true;
			out->hold_until = 0;
		}
		if (BOTLIB_ModelLegOn(self) && !sl->leg_flat)
		{
			out->speed = INTENT_RUN;
			out->hold_until = 0;
			out->hop_allowed = false;
			out->dodge = INTENT_DODGE_NONE;
		}
		if (bot_mate_gap->value && ((int)bot_mate_gap->value & 1) && row.t >= 0.f && row.vis_n == 0)
		{
			gap_apply(self, sl, in, out, frame);
			DLOG(BOTLIB_DLogLayer(self, "mate-gap"));
		}
		if (((int)bot_model_hunt->value & 32) && sl->hunt_on && out->speed != INTENT_STOP && self->groundentity && !self->bot.touching_ladder)
		{
			const float dx = sl->hunt_pos[0] - self->s.origin[0], dy = sl->hunt_pos[1] - self->s.origin[1];
			if (dx * dx + dy * dy < HUNT_WALK_R * HUNT_WALK_R)
			{
				out->speed = INTENT_WALK;
				out->hop_allowed = false;
				sl->hop_until = 0;
				hst.walked++;
				BOTLIB_TravelNote(self, TW_HUNTWALK, false);
			}
		}
		if (timing)
			mst.overridden++;
	}

	// bot_react: reactions to events, after the model's decision (off: nothing is called)
	if (BOTLIB_ReactBits())
	{
		const qboolean post = snpos_bits() && sl->snp_on && sl->snp_round == round_id;
		bot_react_ctx_t rc = { 0 };
		rc.round = round_id;
		rc.kills = row.kills;
		rc.vis_n = row.vis_n;
		rc.ve = row.ve;
		rc.t = row.t;
		rc.dt = tick * FRAMETIME;
		rc.mates_alive = row.mates_alive;
		rc.enemies_alive = row.enemies_alive;
		rc.goal_dist = in->goal_dist;
		rc.has_path = in->has_path;
		rc.apply = sl->has_decision && !won && !fight && bot_model->value != 2;
		rc.won = won;
		rc.locked = lights_camera_action > 0 || lane_live || sl->cd_on || BOTLIB_ModelLegOn(self) || (post && b->zone_valid && b->zone != sl->snp_zone) ||
			(rc_go && sl->rc_on);
		rc.adv = adv_bits(row.team) && row.vis_n == 0 && (sl->adv_pick == ADV_HOLD || (sl->adv_pick == ADV_GO && sl->hunt_on));
		rc.hunting = sl->hunt_on;
		rc.sniper_post = post;
		rc.route_free = route_slot_free() && self->groundentity && !self->bot.touching_ladder;
		DLOG(BOTLIB_DLogLayer(self, "hunt-walk"));
		const int rr = BOTLIB_React(self, &rc, out);
		DLOG(BOTLIB_DLogLayer(self, "react"));
		if (rr & REACT_ROUTED)
			route_slot_take();
		if (rr)
			sl->route_pending = sl->snp_route_pending = false;
		if (rr & REACT_ENDPOST)
			sl->snp_on = false;
		if (rc.next_decision_at && rc.next_decision_at / tick > b->next_decision)
			b->next_decision = rc.next_decision_at / tick;
	}

	if (dump_file)
	{
		// outside the budget: only a check does this
		const double td = timing ? clock_us() : 0.0;
		if (!have_features)
			BM_Features(model, b, &row, F);
		fwrite(&row, sizeof(row), 1, dump_file);
		fwrite(F, sizeof(F), 1, dump_file);
		if (timing)
			mst.us -= clock_us() - td;
	}
	if (timing)
		mst.us += clock_us() - t0;
}

void BOTLIB_ModelTraceWander(edict_t *self)
{
	const int i = (int)(self - g_edicts) - 1;
	if (trace_file && model && i >= 0 && i < MAX_BOTS)
		slots[i].wander_speed = self->bot.bi.speed;
}

void BOTLIB_ModelTrace(edict_t *self)
{
	const int i = (int)(self - g_edicts) - 1, tick = HZ / 10 > 0 ? HZ / 10 : 1;
	if (!trace_file || !model || i < 0 || i >= MAX_BOTS || level.framenum % tick)
		return;
	use_model(self);
	slot_t *sl = &slots[i];
	const bot_t *b = &self->bot;
	const bm_decision_t *d = &sl->d;
	const bot_intent_t *in = &b->intent;
	const float vel = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	const int has_goal = b->goal_node != INVALID && b->goal_node >= 0 && b->goal_node < numnodes;
	const int cur_ok = b->current_node >= 0 && b->current_node < numnodes, next_ok = b->next_node >= 0 && b->next_node < numnodes;
	int link = -1, next_idx = -1;
	if (cur_ok && next_ok)
		for (int l = 0; l < nodes[b->current_node].num_links; l++)
			if (nodes[b->current_node].links[l].targetNode == b->next_node)
				link = nodes[b->current_node].links[l].targetNodeType;
	for (int l = 0; l < b->node_list_count; l++)
		if (b->node_list[l] == b->next_node)
		{
			next_idx = l;
			break;
		}
	int sj_why, sj_stop;
	BOTLIB_StrafeJumpWhy(self, &sj_why, &sj_stop);
	fprintf(trace_file, "%d,%d,%d,%d,%d,%.1f,%.1f,%.1f,%.0f,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%.0f,%d,%.3f,%.3f,%.3f,%d,%d,%d,%d,%d,%d,%d,%d,%d,%.0f,%.0f,%.0f,%d,%u,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%.0f,%.0f,%d,%d,%d,%d,%d\n",
		level.framenum / tick, round_id, i, sl->tr_t10, team_round_going && lights_camera_action <= 0, self->s.origin[0], self->s.origin[1], self->s.origin[2], vel,
		self->groundentity != NULL, b->see_enemies, (self->client->buttons & BUTTON_ATTACK) != 0, b->aim.engaged, sl->tr_fight, sl->tr_won,
		sl->has_decision, sl->bot.next_decision - level.framenum / tick, d->joint, d->disp, d->hop, d->hold, d->mode, d->distance, d->next_zone, sl->p_hold, sl->p_hop, sl->p_near,
		in->speed, in->hold_until > level.framenum, in->hop_allowed, sl->tr_routed, b->state, b->goal_node, b->current_node, b->next_node, b->node_list_count,
		has_goal ? VectorDistance(self->s.origin, nodes[b->goal_node].origin) : -1.f, sl->wander_speed, b->bi.speed, !VectorEmpty(b->bi.dir), (unsigned)b->bi.actionflags,
		BOTLIB_StrafeJumpActive(self), b->stuck_wander_time > 0, b->move_wander_time > 0, b->node_poi_holding, self->client->bandaging != 0,
		self->client->weaponstate == WEAPON_RELOADING, b->touching_ladder, self->waterlevel, b->node_travel_time, b->pause_time,
		link, cur_ok ? VectorDistance(self->s.origin, nodes[b->current_node].origin) : -1.f, next_ok ? VectorDistance(self->s.origin, nodes[b->next_node].origin) : -1.f, next_idx,
		cur_ok ? nodes[b->current_node].type : -1, next_ok ? nodes[b->next_node].type : -1, sj_why, sj_stop);
}

qboolean BOTLIB_ModelOnward(edict_t *self, vec3_t pos)
{
	const int i = (int)(self - g_edicts) - 1;
	if (i < 0 || i >= MAX_BOTS || bot_model->value == 2 || !bot_model_route->value || !slots[i].has_decision || slots[i].d.hold || slots[i].d.next_zone < 0)
		return false;
	const double *c = model->zone_centre + 3 * slots[i].d.next_zone;
	VectorSet(pos, (float)c[0], (float)c[1], (float)c[2]);
	return true;
}

static double route_t0;

void BOTLIB_ModelRouteStart(void)
{
	route_t0 = stats_on() ? clock_us() : 0.0;
}

void BOTLIB_ModelRouteMark(qboolean routed)
{
	if (!stats_on())
		return;
	const double now = clock_us(), d = now - route_t0;
	mst.route_us += d;
	route_t0 = now;
	if (routed)
	{
		mst.routes++;
		mst.route_search_us += d;
		mst.route_search_max = d > mst.route_search_max ? d : mst.route_search_max;
	}
}

void BOTLIB_ModelGoalMark(void)
{
	if (!stats_on())
		return;
	const double d = clock_us() - route_t0;
	mst.route_us += d;
	mst.goals++;
	mst.goal_us += d;
	mst.goal_max = d > mst.goal_max ? d : mst.goal_max;
}
