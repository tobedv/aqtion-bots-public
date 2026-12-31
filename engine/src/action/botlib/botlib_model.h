// botlib_model.h -- the learned director's maths: model file, online features, forward pass. No game headers: this and botlib_model.c
// also build into tools/humanmodel/model_parity.c, which runs recorded rows through them to check they match director.py.
// File format and the Python side: tools/humanmodel/modelfile.py.

#ifndef BOTLIB_MODEL_H
#define BOTLIB_MODEL_H

#define BM_MAGIC "AQBM"
#define BM_VERSION 2		// reads 1 and 2: version 2 adds heads after the first four and their rank tables
#define BM_MAX_FILE (96 * 1024 * 1024)
#define BM_MAX_IN 192
#define BM_MAX_LAYERS 4
#define BM_MAX_WIDTH 512
#define BM_K_DISP 16
#define BM_K_JOINT (2 * BM_K_DISP)
#define BM_K_NEXT 7
#define BM_K_MODE 4
#define BM_N_OUT (BM_K_JOINT + BM_K_NEXT + BM_K_MODE + 1)	// the four heads every file has, first, in this order
#define BM_MAX_OUT 128
#define BM_K_GOAL_MAX 32
#define BM_K_GOAL 16		// director2.K_GOAL: the inputs are laid out for this many ranks
#define BM_GEO_GOAL 8
#define BM_GEO_CONTACT 6

// heads a version 2 file may add after the first four, in this order (director2.NET2_HEADS)
enum { BM_H_GOAL5, BM_H_CONTACT, BM_H_HOLDLEN, BM_H_EXTRA };
#define BM_MAX_PEERS 15
#define BM_RING 64			// samples of position kept; 10 Hz
#define BM_ARC_SPAN 60		// director.MAX_ARC_SPAN
#define BM_VISITS 32
#define BM_COMMIT_SAMPLES 10	// an intent stands for about 1 s (#15: resampling at 10 Hz loses the movement)

// Every input director.make_features can produce, in its order
enum {
	BM_F_SPEED2, BM_F_SPEED1, BM_F_SPEED5, BM_F_SPEED10, BM_F_V5X, BM_F_V5Y, BM_F_V10X, BM_F_V10Y, BM_F_VZ, BM_F_AIR, BM_F_DZ1S,
	BM_F_REL_SIN, BM_F_REL_COS, BM_F_TURN, BM_F_TURN_ABS, BM_F_PITCH, BM_F_HEAD_SIN, BM_F_HEAD_COS,
	BM_F_S_ARC, BM_F_ARCS2, BM_F_STILL_DUR, BM_F_S_STILL,
	BM_F_PRE, BM_F_T, BM_F_RAMP,
	BM_F_G0, BM_F_G1, BM_F_G2, BM_F_G3, BM_F_G4, BM_F_ZOOM,
	BM_F_HP, BM_F_HFALL,
	BM_F_MATES, BM_F_ENEMIES, BM_F_DIFF, BM_F_S_MATE, BM_F_S_ENEMY, BM_F_S_KILL,
	BM_F_M1X, BM_F_M1Y, BM_F_M1D, BM_F_M2X, BM_F_M2Y, BM_F_M2D, BM_F_CX, BM_F_CY, BM_F_NEAR500, BM_F_MATES_HAS,
	BM_F_VIS_N, BM_F_VIS_HAS, BM_F_VIS_EX, BM_F_VIS_EY, BM_F_VIS_ED, BM_F_VIS_OFF, BM_F_VIS_SINCE, BM_F_VIS_NEVER, BM_F_VIS_CLOSE, BM_F_VIS_S_CLOSE,
	BM_F_ZONE_AGE, BM_F_SPAWNX, BM_F_SPAWNY, BM_F_SPAWND, BM_F_SPAWN_KNOWN,
	BM_F_R0, BM_F_R45, BM_F_R90, BM_F_R135, BM_F_R180, BM_F_R225, BM_F_R270, BM_F_R315,
	BM_F_CELL_LOGN, BM_F_CELL_DIST, BM_F_CELL_HOP, BM_F_CELL_HOLD, BM_F_CELL_STOP, BM_F_CELL_FLOWX, BM_F_CELL_FLOWY, BM_F_CELL_COH,
	BM_F_LP0, BM_F_LP1, BM_F_LP2, BM_F_LP3, BM_F_LP4, BM_F_LP5, BM_F_LP6,
	BM_F_E0C, BM_F_E0S, BM_F_E0D, BM_F_E1C, BM_F_E1S, BM_F_E1D, BM_F_E2C, BM_F_E2S, BM_F_E2D,
	BM_F_ABS_X, BM_F_ABS_Y, BM_F_ABS_Z,		// never exported: 0 in the game
	BM_F_HAS_WS, BM_F_RELOAD, BM_F_FIRING, BM_F_DROPPING, BM_F_ACTIVATING, BM_F_DUCKED,	// nor these
	// director2.new_features (v2 inputs)
	BM_F_V2, BM_F_MATE_SNIPER = BM_F_V2,
	BM_F_BEL_X, BM_F_BEL_Y, BM_F_BEL_D, BM_F_BEL_AGE, BM_F_BEL_W, BM_F_BEL_HAS,
	BM_F_HEARD_X, BM_F_HEARD_Y, BM_F_HEARD_D, BM_F_HEARD_AGE, BM_F_HEARD_W, BM_F_HEARD_HAS, BM_F_HEARD_AVAIL,
	BM_F_OCC0, BM_F_OCC1, BM_F_OCC2, BM_F_OCC3, BM_F_OCC4, BM_F_OCC5, BM_F_OCC_HERE,
	BM_F_PDIFF1, BM_F_PDIFF2, BM_F_PDIFF3, BM_F_PDIFF4,
	BM_F_STYLE0, BM_F_STYLE7 = BM_F_STYLE0 + 7,
	BM_F_GOALP0, BM_F_CONTACTP0 = BM_F_GOALP0 + BM_K_GOAL + 1,			// log P(rank | side, phase, prev, zone) + .01
	BM_F_GOALGEO0 = BM_F_CONTACTP0 + BM_K_GOAL + 1,						// cos, sin, distance of the 8 commonest goal5 destinations
	BM_F_CONTACTGEO0 = BM_F_GOALGEO0 + 3 * BM_GEO_GOAL,				// and of the 6 commonest contact zones
	BM_NF = BM_F_CONTACTGEO0 + 3 * BM_GEO_CONTACT
};
#define BM_F_USABLE BM_F_ABS_X	// a model may only read inputs below this, or from BM_F_V2 on

extern const char *const bm_feature_names[BM_NF];

// One player at one 10 Hz sample: the columns of the frames table. The game fills this; so does the parity tool, from parquet rows.
// Fixed layout (little endian, no padding): modelfile.py reads and writes it with the same offsets.
typedef struct bm_row_s
{
	int frame, round, client, team, gun, vis_n, kills, n_mates;
	float t, x, y, z, yaw, pitch, fov, health, mates_alive, enemies_alive;
	float vis_d, vis_off, ve[3];		// nearest enemy in line of sight: 2D distance, view angle off it, where; ignored when vis_n is 0
	float mate[BM_MAX_PEERS][3];
	// version 2 inputs
	int mate_gun[BM_MAX_PEERS];		// gun group of each mate above
	int heard;						// an enemy fired within BM_HEAR_R on this frame: he is the nearest one
	float he[3];
	int flags;						// BM_ROW_NOFIRE: the source logs no gunfire (demos without fire events); the game leaves it 0
} bm_row_t;
#define BM_ROW_NOFIRE 1
#define BM_HEAR_R 1500.f

typedef struct bm_visit_s { short zone; short len; } bm_visit_t;

// What one bot remembers between samples. Plain data, no pointers.
typedef struct bm_bot_s
{
	int n;					// samples in this segment; a segment is an unbroken run of frames in one round
	int round, frame;		// of the last sample; frame -1 when none
	int total;				// samples ever, for ring indexing
	double x[BM_RING], y[BM_RING], z[BM_RING];
	float health[11];
	double yaw_last, dyaw;
	int s_arc, s_still, still_dur, s_mate, s_enemy, s_kill, s_close, age;	// frames since, -1 = not yet in this segment
	unsigned landed;		// bit i: an arc landed i samples ago
	float mates_last, enemies_last;
	int run_open, run_i0, raw_valid, raw_s, raw_e;	// sample numbers within the segment
	int zone, prev, zone_valid, n_visits;
	bm_visit_t visits[BM_VISITS];
	int side, has_spawn;
	double spawn[3];
	int last_vis_frame;		// this round; -1 = never
	int close_now;
	int seen_n, heard_n;	// segment sample number of the last sighting and of the last enemy shot heard; -1 = none in this segment
	float seen[3], heard[3];
	float style[8];			// BM_F_STYLE0..7 as given (bot_model_style: the persona's f0..f7); BM_Reset zeroes it
	// the bot's own, not part of the features
	int next_decision, last_vis_n;
	unsigned rng;
} bm_bot_t;

typedef struct bm_model_s
{
	char map[32], id[32];
	int version, n_out;
	int head_k[BM_H_EXTRA], head_off[BM_H_EXTRA];	// size and logit offset of each extra head; 0 and -1 when the file has none
	int k_goal;									// goal5 and contact rank this many destinations per zone, plus other
	const short *goal_rank[2];					// [Z * k_goal] for goal5 and contact; NULL without the head
	const float *goal_p[2];						// [(S + 1) * 5 * (Z + 1) * Z * (k_goal + 1)], as exit_p
	int n_in, n_layers;
	int sizes[BM_MAX_LAYERS + 1];
	const int *feature;
	const float *mean, *std;
	const float *W[BM_MAX_LAYERS], *b[BM_MAX_LAYERS];
	const float *centres, *hold_given_joint, *mode_given_joint;
	int S, Z, lo[3], shape[3], cell_shape[3];
	const short *grid;
	const unsigned char *wide;
	const double *spawn, *zone_centre;
	const short *exit_rank;
	const float *exit_p, *cell, *cell_def;
	void *mem_file, *mem_derived;
} bm_model_t;

// Returns NULL and a reason on anything wrong; never a partial model. Only for map load: this reads and allocates.
bm_model_t *BM_Load(const char *path, const char *map, char *err, int errlen);
void BM_Free(bm_model_t *m);

void BM_Reset(bm_bot_t *b);
void BM_Observe(const bm_model_t *m, bm_bot_t *b, const bm_row_t *row);
void BM_Features(const bm_model_t *m, const bm_bot_t *b, const bm_row_t *row, float out[BM_NF]);
void BM_Forward(const bm_model_t *m, const float features[BM_NF], float logits[BM_MAX_OUT]);	// m->n_out of them

// frames.py's vis_enemy_off: how far the view is off an enemy, eye to chest
float BM_ViewOff(float yaw, float pitch, const float pos[3], const float enemy[3]);

// The heading the model's ego frame uses
double BM_Heading(const bm_bot_t *b, const bm_row_t *row);

// Which displacement bins end on the map: bit i of the result for bin i. All bins if none do.
unsigned BM_NavMask(const bm_model_t *m, const bm_row_t *row, double heading);

typedef struct bm_decision_s
{
	int joint, disp, hop, hold, mode, next_zone;
	unsigned mask;
	double target[3];
	float distance;
} bm_decision_t;

// Weights on destination zones (bot_model_spread): a listed zone's probability is multiplied by its mul before the draw. NULL or n 0: none.
#define BM_ZONE_W_MAX (3 * BM_MAX_PEERS + 3 + 64 + 256)	// mates' zones (spread), a persona's favourite zones (#371), bot_place's zones
typedef struct bm_zone_w_s
{
	int n;
	short zone[BM_ZONE_W_MAX];
	float mul[BM_ZONE_W_MAX];
} bm_zone_w_t;

// The zone of a position, as the bot's own zone is found; keep when nothing is near
int BM_ZoneAt(const bm_model_t *m, double x, double y, double z, int keep);

// A zone from the goal5 (head 0) or contact (head 1) logits: one of this zone's ranked destinations, "other" left out; -1 without the head
int BM_SampleGoal(const bm_model_t *m, const bm_bot_t *b, const float *logits, int head, float u, const bm_zone_w_t *zw);

// The next zone from the 1 s head: one of this zone's exits; -1 when it has none
int BM_SampleNext(const bm_model_t *m, const bm_bot_t *b, const float *logits, float u, const bm_zone_w_t *zw);

// A sample of what to do from the logits, with the bins off the map taken out. u: four uniforms in [0, 1).
void BM_Decide(const bm_model_t *m, const bm_bot_t *b, const bm_row_t *row, const float logits[BM_N_OUT], const float u[4], bm_decision_t *d,
	const bm_zone_w_t *zw);
// bot_place: the same with a weight per displacement bin (NULL: none); BM_DispTargets gives where each bin ends (x, y)
void BM_DecideW(const bm_model_t *m, const bm_bot_t *b, const bm_row_t *row, const float logits[BM_N_OUT], const float u[4], bm_decision_t *d,
	const bm_zone_w_t *zw, const float *dispw);
void BM_DispTargets(const bm_model_t *m, const bm_bot_t *b, const bm_row_t *row, double xy[2 * BM_K_DISP]);
void BM_StepWeights(const float *logits, unsigned mask, float w[BM_K_DISP]);	// bot_tele_why: what the draws are made from; the counts return
int BM_NextWeights(const bm_model_t *m, const bm_bot_t *b, const float *logits, const bm_zone_w_t *zw, short *zone, float *w);
int BM_GoalWeights(const bm_model_t *m, const bm_bot_t *b, const float *logits, int head, const bm_zone_w_t *zw, short *zone, float *w);
struct edict_s;
void BOTLIB_DLogModel(struct edict_s *self, const bm_model_t *m, const bm_bot_t *b, const bm_row_t *r, const float *L, const bm_zone_w_t *zw, const bm_decision_t *d, int goal_zone,
	int contact, int step, const float *own, float u, const float *F);
void BOTLIB_DLogZoneRule(int rule, const bm_zone_w_t *zw);

// bot_model_open: per spawn spot, the zones real human team-rounds held t s after ACTION (tools/humanmodel/openings.py writes the file)
#define BM_OPEN_MAX_SPOTS 64
#define BM_OPEN_MAX_ROWS 500
#define BM_OPEN_ROW 5
typedef struct bm_open_s
{
	char map[32], id[32];
	float t;
	int n_spots, total_rows;
	float spot[BM_OPEN_MAX_SPOTS][3];
	int n_rows[BM_OPEN_MAX_SPOTS];
	unsigned char row_n[BM_OPEN_MAX_SPOTS][BM_OPEN_MAX_ROWS];
	short row[BM_OPEN_MAX_SPOTS][BM_OPEN_MAX_ROWS][BM_OPEN_ROW];
} bm_open_t;

// 1 when the file is for m's map and model id and every zone is m's; else 0, o left empty and a reason in err. Map load only.
int BM_OpenLoad(const char *path, const bm_model_t *m, bm_open_t *o, char *err, int errlen);

// bot_lanes: per spawn spot, the ways real human players left it, as waypoints 1 s apart from 3 s into the countdown (tools/humanmodel/lanes.py).
// Version 2 adds per lane the share of its human paths that carried the sniper rifle and a hold flag (its takers stay where it ends).
#define BM_LANES_MAX_SPOTS 64
#define BM_LANES_MAX 16
#define BM_LANE_PTS 16
#define BM_SNZ_MAX_ZONES 256	// BM_Load's limit on Z
typedef struct bm_lanes_s
{
	char map[32];
	int n_spots, total_lanes, version;
	float spot[BM_LANES_MAX_SPOTS][3];
	int n_lanes[BM_LANES_MAX_SPOTS], rounds[BM_LANES_MAX_SPOTS];
	float share[BM_LANES_MAX_SPOTS][BM_LANES_MAX];
	float sn[BM_LANES_MAX_SPOTS][BM_LANES_MAX];			// version 2, else 0
	unsigned char hold[BM_LANES_MAX_SPOTS][BM_LANES_MAX];	// version 2, else 0
	unsigned char n_pts[BM_LANES_MAX_SPOTS][BM_LANES_MAX];
	float pt[BM_LANES_MAX_SPOTS][BM_LANES_MAX][BM_LANE_PTS][3];
} bm_lanes_t;

// 1 when the file is for map; else 0, o left empty and a reason in err. Map load only.
int BM_LanesLoad(const char *path, const char *map, bm_lanes_t *o, char *err, int errlen);

// bot_snpos: per zone of m, how much more human snipers are found there than players in general (tools/humanmodel/snzones.py)
typedef struct bm_snz_s
{
	char map[32], id[32];
	int n;					// zones listed
	float lift[BM_SNZ_MAX_ZONES];	// 1 for a zone not listed
	float share[BM_SNZ_MAX_ZONES];	// human snipers' share of their live time in the zone
} bm_snz_t;

// 1 when the file is for m's map and model id and every zone is m's; else 0, o left empty and a reason in err. Map load only.
int BM_SnzLoad(const char *path, const bm_model_t *m, bm_snz_t *o, char *err, int errlen);

#endif
