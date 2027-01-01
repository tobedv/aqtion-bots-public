// botlib_clone.c -- bot_clone (bits, default 0 = off): the persona's own view habits, drawn from its player's recordings
// (v5 clone track, v5clone). An identifier trained on people's games names a person from one game 87% of the
// time (78 roster players, early games against late); the view as motion carries most of it (56% alone) and v5.0 bots are
// at chance there: every bot moves its view with the same population constants (HLFilter's small motion, its turn peaks,
// LookLevel's resting pitch). Bot_clone_file holds, per persona id, the player's distributions by situation (0 moving alone,
// 1 slow alone; clone_persona.py). Only samples with no enemy in sight are touched: aim at a seen enemy stays as it is.
//
//  1 = the hand: a sample's yaw or pitch step under 5 deg keeps its direction and takes the player's own size, by quantile
//      mapping from the bots' own step sizes in the situation (line "_bot" of the file) onto the player's (still, 0.05-0.2,
//      0.2-0.5, 0.5-1, 1-2, 2-3.5, 3.5-5 deg); timing and direction stay the look's. Bigger steps are turns (bit 4). It runs
//      on every sample with no enemy in sight, as people's numbers are counted, also when the aim still writes the view
//      (a lost contact, a pre-aim); with an enemy in sight the aim is left alone
//  2 = resting pitch: the view rests at the player's own pitch level (people look 4 deg down at the median, bots level),
//      drawn from the player's quantiles every 1.5-4 s at 0.3 of their spread; inside the pitch dead band the view drifts
//      onto it at up to 0.6 deg a sample
//  4 = turn speed: a turn's sampled peak rate is scaled by the player's flick speed against the bots' (0.75-1.8)
//  8 = bit 1 leaves the aim's own writes alone (ViewFilter with no enemy in sight: a lost contact, a pre-aim), so an aim
//      that settles onto a believed spot keeps its speed; only HLFilter's samples are mapped
// Bits 16-128 need the file's longer rows (41 + 2 x 6 numbers; clone_view2.py). Out of sight, people turn 87-97 times a
// minute while moving (bots 68), make 53 flicks (bots 34), finish 55% of their 20-60 deg flicks inside one 10 Hz sample
// (bots 35%) and are still on both axes 9-10% of the time (bots 3%): an identifier names every bot "a bot" by these first.
// 16 = the look-decision rate: HLDecide's dwell times the player's factor by situation (their turn bursts a minute against
//      the bots' own)
// 32 = flick shape: a yaw turn of 20-90 deg starts as one sample's snap with the player's chance by size (20-40, 40-90),
//      landing 88-100% of the way; with the player's overshoot chance it lands 15-35% past and comes back the next sample
// 64 = joint rest: on a sample where neither axis turns, the player's chance that the hand rests on both (no micro, no pitch
//      drift); bit 1 then maps the other samples onto the player's still share less the rests
// 128 = same direction: a yaw hand step outside turns keeps the last one's sign with the player's share
// Bits 256-512 need two more numbers a row (55; clone_move.py): people chain hops 3.2 times a minute (bots 1.6, players
// p10-p90 2.3-4.1) and stand still 12% of the time (bots 14%, players 9-15%), and bots' stops follow nobody (rho 0).
// 256 = hops: bot_travel 4's chance that a travel hop chain starts, times the player's chain rate over the bot persona's own
//       (0.1-0.95)
// 512 = holds: the hold timers (BOTLIB_PERSONA_HoldScale's sites: clear-look, perches, position holds) times the player's
//       factor from their still share against the bot persona's own (0.6-1.5)
// Rows of 58 numbers add, per situation, the share of bit 64's rests that bit 1 takes out of the player's still share (rests
// land on fewer samples than the file's chance says: HLFilter is still turning on many), and the fight rest chance.
// 1024 = fight rests: with an enemy in sight, past the aim's onset and within 8 deg of the aim's point on both axes, the
//       player's chance that the view holds this sample and catches up on the next. People track in steps (44% of their
//       turn bursts in sight last one sample, bots 26%; 70 bursts a minute against 40); where the aim goes is unchanged
// Rows of 72 numbers add, per weapon (spray, sniper), the player's rest lengths between turn bursts in sight (shares of 1, 2,
// 3, 4-5, 6-9, 10+ samples) and the share of their bursts that last one sample (fight_view.py, clone_view5.py).
// 2048 = catch-up jumps: in sight, past the onset and within 45 deg of the aim's point, the aim's smooth pursuit becomes the
//       player's own rhythm: a rest drawn from their rest lengths (by weapon, scaled by range as people's: shorter up close),
//       in which the view drifts at a fraction of the pursuit, then a jump onto the aim's point in one sample (their share)
//       or two. People make 80 turn bursts a minute in sight, 52% one sample long, with rests of 3 samples (39% one sample);
//       V51 bots 43, 34%, 5.0 (15% of rests 10+), and track 2.5 deg tighter (median 7.4 against 10.0). With the trigger down
//       a rest ends early at bot_clone_jfire's chance less than one a sample, so a spray keeps walking onto the target
//       while it fires and lands its jumps within 10%; with the trigger up every rest ends in a jump that lands
//       bot_clone_jscat deg (SD, default 0,
//       x1.5 under 500 u, x0.7 beyond 1000 u) off the aim's point, the wobble people's view has between bursts (median 10
//       deg off a seen enemy, bots 7.4), and the aim's own spread is times bot_clone_jerr (default 1) while bit 2048 runs
// 32768 = with 2048: the scatter only while the trigger could not go anyway (reaction pending, reloading, the M4's burst
//       pause, within 1 s after a burst); a bot ready to fire lands its jump on the aim's point. With 2048 alone (54
//       matches) the scatter kept ready bots outside the fire cone: firing share in sight 0.40 -> 0.35, M4 hits per shot
//       0.147 -> 0.129, kills per alive minute 2.32 -> 1.97. bot_clone_jshort (default 0.5) of the scattered landings fall
//       short of the aim's point, the rest past it
//       bot_clone_jwhen 2 (default 1) also keeps the scatter out of the reaction to a sighting; bot_clone_jpost (s, default
//       1) is how long after a burst the view may still wander (at 1 s it held the next burst back: kills per alive minute
//       2.21 against V51's 2.32 in 18 matches, M4 hits per shot unchanged)
// 65536 = with 128: a turn's direction carries into the hand steps after it (bit 128's last sign is set by turn samples too)
// 524288 = with 2048: the pursuit keeps the star aim's edge (bot_staraim's multiplier m: 0.25-1 for aims over 0.5): a spray keeps a
//       rest while it fires at bot_clone_jfire x m, and a rest drifts 1 - (1 - drift) x m of the pursuit. With the jumps the
//       strength slope by rating flattened (+0.047 KD a round per 100 rating -> +0.011 in s7, 54 matches; -0.06 in 18 matches
//       of 131072) and the 1200+ band's M4 hits per shot fell 0.180 -> 0.14, the other bands' level: the rests do not shrink with
//       the aim as bot_staraim's track lag does. Bit 1024's holds stop while a spray fires (their chance rises with the rating)
// 1048576 = with 2048: while a spray fires the aim's own pursuit runs (no rest, no landing scatter); rests and jumps only between
//       bursts. With rests while firing at 0 (bot_clone_jfire 0) M4 hits per shot stayed 0.139 against 0.148 (36 matches)
// 262144 = the look at a mate's call leans toward the heading while the bot runs alone: it keeps bot_clone_cuelean % of its angle
//       off the heading times the player's sideways share alone over people's median (bot_route 16's persona file;
//       botlib_aim.c BOTLIB_AIM_CueLean)
// 131072 = with 2048: commit and correct in one sample. While the pursuit runs, the fire decision reads the aim's point (the
//       view this sample's jump would land on) in place of the resting view while the trigger is up; a shot it lets go ends the rest, and the view
//       lands on that point in the same sample, so the shot leaves where the aim put it. With 2048 the resting view slid the
//       target out of the 9 deg commit cone: fire waited for the next jump (s7, 54 matches: firing share in sight 0.40 ->
//       0.36, first shot a sample later, kills per alive minute 2.32 -> 2.12 at people's M4 hits per shot)
// Rows of 75 numbers add the player's view off the heading while running against people's median (55 deg), their stops a
// minute against people's (10.9) and their stop length (s) (clone-persona.tsv's look_off_heading, stop_pm, stop_dur).
// 4096 = heading lean: sight's heading lean (bot_sight 32) takes bot_clone_lean deg (default 40) times the square of the
//       player's off-heading ratio (0.6-1.6) as its width, in place of bot_route 16's sideways nudge: V51 bots look 66-68 deg
//       off the heading while running alone, people 55 (players p10-p90 50-60)
// 8192 = after snaps and hop chains: a snap that lands (bit 32, no overshoot) rests on both axes for one or two samples at
//       bot_clone_settle's chance (people settle 0.6-0.9 SD quieter than the bots after a flick); and where the player's
//       chain rate runs past bot_travel 4's 0.95 cap (bit 256), the rest of it shortens the wait after a refused chain and
//       lengthens the chains (people chain 3.1 times a minute, q6 bots 2.3, V51 1.6)
// 16384 = corner pauses: out of contact on a plain link, at a path corner (the next node within 80 u, the path turning 60
//       deg+ there), the bot stops at its player's rate (bot_clone_pause times their stops a minute over people's) for their
//       stop length (x0.5-1.5, 0.2-1.0 s), at most one every 3 s; the stuck guards never see a stop that short
#include "../g_local.h"
#include "../acesrc/acebot.h"
#include "botlib.h"

#define CL_MAXP 256
#define CL_SIT 2
#define CL_HB 7
#define CL_PER_SIT (CL_HB * 2 + 1 + 5)
#define CL_NCOL (CL_PER_SIT * CL_SIT + 1)
#define CL_X 6			// per situation: dwell factor, snap 20-40, snap 40-90, overshoot, rest, same direction
#define CL_NCOL2 (CL_NCOL + CL_X * CL_SIT)
#define CL_NCOL3 (CL_NCOL2 + 2)
#define CL_NCOL4 (CL_NCOL3 + 3)
#define CL_JB 6			// rest-length bins between bursts in sight: 1, 2, 3, 4-5, 6-9, 10+ samples
#define CL_NCOL5 (CL_NCOL4 + 2 * (CL_JB + 1))
#define CL_NCOL6 (CL_NCOL5 + 3)

typedef struct
{
	float hy[CL_SIT][CL_HB], hp[CL_SIT][CL_HB], cy[CL_SIT], pq[CL_SIT][5];
	float fs;
	float dwell[CL_SIT], snap[CL_SIT][2], over[CL_SIT], rest[CL_SIT], same[CL_SIT];
	float hy_nr[CL_SIT][CL_HB], hp_nr[CL_SIT][CL_HB];	// the hand shares of samples that are not rests (bit 64)
	float hop, hold;	// bits 256, 512
	float vrest;		// bit 1024
	float jr[2][CL_JB], one[2];	// bit 2048, per weapon (spray, sniper): rest-length shares, one-sample jump share
	float loh, stop_r, stop_d;	// bits 4096, 16384
	qboolean set, ext, ext2, ext3, ext4, ext5;
} clone_persona_t;

static const float cl_edge[CL_HB + 1] = { 0.f, 0.05f, 0.2f, 0.5f, 1.f, 2.f, 3.5f, 5.f };
static const float cl_q[5] = { 0.10f, 0.25f, 0.5f, 0.75f, 0.90f };

static cvar_t *bot_clone, *bot_clone_file, *bot_clone_jfire, *bot_clone_jrest, *bot_clone_jdrift, *bot_clone_jscat, *bot_clone_jerr, *bot_clone_jshort, *bot_clone_jwhen, *bot_clone_jpost, *bot_clone_jready, *bot_clone_jreact, *bot_clone_jsoft, *bot_clone_lean, *bot_clone_settle, *bot_clone_pause, *bot_clone_cuelean;
static clone_persona_t cl_p[CL_MAXP + 1], cl_bot;
static char cl_path[MAX_OSPATH];
static qboolean cl_read;

static struct
{
	float pitch_off;
	int pitch_next;
	int rest_frame;		// bit 64: this frame's draw was a rest
	int rest_drawn;
	float ret;			// bit 32: the overshoot to take back next sample
	int ret_frame;
	float last_sign;	// bit 128
	int j_left;			// bit 2048: samples left in this rest, -1 = draw one
	int j_frame;		// the last frame bit 2048 ran
	float j_second;		// the landing share of a two-sample jump's second sample, 0 = none
	int j_commit;		// bit 131072: the frame a shot was let go from a rest (the view lands in the same sample)
	int settle_until;	// bit 8192: rest through this frame after a snap
	int pause_until, pause_next;	// bit 16384
} cl_s[MAX_CLIENTS + 1];
SEAT_STATE(cl_s, 0)

int BOTLIB_CloneBits(void)
{
	if (!bot_clone)
	{
		bot_clone = gi.cvar("bot_clone", "0", 0);
		bot_clone_file = gi.cvar("bot_clone_file", "", 0);
		bot_clone_jfire = gi.cvar("bot_clone_jfire", "0.5", 0);
		bot_clone_jrest = gi.cvar("bot_clone_jrest", "1", 0);
		bot_clone_jdrift = gi.cvar("bot_clone_jdrift", "0.35", 0);
		bot_clone_jscat = gi.cvar("bot_clone_jscat", "0", 0);
		bot_clone_jerr = gi.cvar("bot_clone_jerr", "1", 0);
		bot_clone_jshort = gi.cvar("bot_clone_jshort", "0.5", 0);
		bot_clone_jwhen = gi.cvar("bot_clone_jwhen", "1", 0);
		bot_clone_jpost = gi.cvar("bot_clone_jpost", "1", 0);
		bot_clone_jready = gi.cvar("bot_clone_jready", "0", 0);
		bot_clone_jreact = gi.cvar("bot_clone_jreact", "0", 0);
		bot_clone_jsoft = gi.cvar("bot_clone_jsoft", "0", 0);
		bot_clone_lean = gi.cvar("bot_clone_lean", "40", 0);
		bot_clone_settle = gi.cvar("bot_clone_settle", "0.6", 0);
		bot_clone_pause = gi.cvar("bot_clone_pause", "0.15", 0);
		bot_clone_cuelean = gi.cvar("bot_clone_cuelean", "65", 0);
	}
	return (int)bot_clone->value;
}

// "<persona id> <41 numbers>": per situation 7 yaw hand shares, 7 pitch hand shares, the yaw same-direction share, 5 pitch
// offset quantiles (10/25/50/75/90, deg, + = down, already against the bots' own level); then the turn speed multiplier
static void BOTLIB_CloneLoad(void)
{
	if (cl_read && !strcmp(cl_path, bot_clone_file->string))
		return;
	cl_read = true;
	Q_strlcpy(cl_path, bot_clone_file->string, sizeof(cl_path));
	memset(cl_p, 0, sizeof(cl_p));
	memset(&cl_bot, 0, sizeof(cl_bot));
	if (!cl_path[0])
		return;
	FILE *f = fopen(cl_path, "r");
	if (!f)
	{
		gi.dprintf("BOTCLONE: can't open %s\n", cl_path);
		return;
	}
	char line[2048];
	int n = 0;
	while (fgets(line, sizeof(line), f))
	{
		char id[64];
		int used = 0;
		if (line[0] == '#' || sscanf(line, "%63s%n", id, &used) != 1)
			continue;
		float v[CL_NCOL6];
		const char *s = line + used;
		int k = 0;
		for (; k < CL_NCOL6; k++)
		{
			int u = 0;
			if (sscanf(s, "%f%n", &v[k], &u) != 1)
				break;
			s += u;
		}
		const int p = strcmp(id, "_bot") ? BOTLIB_PERSONA_Find(id) : -1;
		if ((k != CL_NCOL && k != CL_NCOL2 && k != CL_NCOL3 && k != CL_NCOL4 && k != CL_NCOL5 && k != CL_NCOL6) || p == 0 || p > CL_MAXP)
			continue;
		clone_persona_t *c = p < 0 ? &cl_bot : &cl_p[p];
		for (int si = 0; si < CL_SIT; si++)
		{
			const float *b = v + si * CL_PER_SIT;
			for (int i = 0; i < CL_HB; i++)
			{
				c->hy[si][i] = b[i];
				c->hp[si][i] = b[CL_HB + i];
			}
			c->cy[si] = b[2 * CL_HB];
			for (int i = 0; i < 5; i++)
				c->pq[si][i] = b[2 * CL_HB + 1 + i];
		}
		c->fs = Q_clipf(v[CL_NCOL - 1], 0.75f, 1.8f);
		c->ext = k >= CL_NCOL2;
		c->ext2 = k >= CL_NCOL3;
		c->ext3 = k >= CL_NCOL4;
		c->ext4 = k >= CL_NCOL5;
		c->ext5 = k == CL_NCOL6;
		c->loh = c->ext5 ? Q_clipf(v[CL_NCOL5], 0.6f, 1.6f) : 1.f;
		c->stop_r = c->ext5 ? Q_clipf(v[CL_NCOL5 + 1], 0.3f, 3.f) : 1.f;
		c->stop_d = c->ext5 ? Q_clipf(v[CL_NCOL5 + 2], 0.2f, 1.f) : 0.5f;
		for (int w = 0; w < 2 && c->ext4; w++)
		{
			const float *x = v + CL_NCOL4 + w * (CL_JB + 1);
			float sum = 0.f;
			for (int i = 0; i < CL_JB; i++)
				sum += c->jr[w][i] = Q_clipf(x[i], 0.f, 1.f);
			for (int i = 0; i < CL_JB; i++)
				c->jr[w][i] = sum > 0.f ? c->jr[w][i] / sum : 1.f / CL_JB;
			c->one[w] = Q_clipf(x[CL_JB], 0.f, 1.f);
		}
		c->vrest = c->ext3 ? Q_clipf(v[CL_NCOL3 + 2], 0.f, 0.4f) : 0.f;
		c->hop = c->ext2 ? Q_clipf(v[CL_NCOL2], 0.2f, 4.f) : 1.f;
		c->hold = c->ext2 ? Q_clipf(v[CL_NCOL2 + 1], 0.6f, 1.5f) : 1.f;
		for (int si = 0; si < CL_SIT && c->ext; si++)
		{
			const float *x = v + CL_NCOL + si * CL_X;
			c->dwell[si] = Q_clipf(x[0], 0.3f, 2.f);
			c->snap[si][0] = Q_clipf(x[1], 0.f, 0.95f);
			c->snap[si][1] = Q_clipf(x[2], 0.f, 0.95f);
			c->over[si] = Q_clipf(x[3], 0.f, 0.5f);
			c->rest[si] = Q_clipf(x[4], 0.f, 0.9f);
			c->same[si] = Q_clipf(x[5], 0.f, 0.97f);
			// the still share left for samples that are not rests: s = q + (1 - q) s'
			for (int ax = 0; ax < 2; ax++)
			{
				const float *h = ax ? c->hp[si] : c->hy[si];
				float *o = ax ? c->hp_nr[si] : c->hy_nr[si];
				const float q = c->ext3 ? Q_clipf(v[CL_NCOL3 + si], 0.f, 0.9f) : c->rest[si], st = q < 1.f ? fmaxf(0.f, (h[0] - q) / (1.f - q)) : 0.f;
				const float rest_sum = 1.f - h[0];
				o[0] = st;
				for (int i = 1; i < CL_HB; i++)
					o[i] = rest_sum > 0.f ? h[i] * (1.f - st) / rest_sum : (1.f - st) / (CL_HB - 1);
			}
		}
		c->set = true;
		n += p > 0;
	}
	fclose(f);
	gi.dprintf("BOTCLONE: view habits of %d personas from %s%s\n", n, cl_path, cl_bot.set ? "" : " (no _bot line: no hand mapping)");
}

static const clone_persona_t *BOTLIB_CloneOf(const edict_t *self)
{
	if (!BOTLIB_CloneBits() || !self->is_bot || !self->client)
		return NULL;
	BOTLIB_CloneLoad();
	const int p = self->bot.skill.persona;
	return p > 0 && p <= CL_MAXP && cl_p[p].set ? &cl_p[p] : NULL;
}

static int BOTLIB_CloneSit(const edict_t *self)
{
	return self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1] >= 100.f * 100.f ? 0 : 1;
}

// the size at cumulative share u of a 7-bin hand distribution (linear inside a bin; the still bin spans 0-0.05)
static float BOTLIB_CloneInv(const float *share, float u)
{
	float acc = 0.f;
	for (int i = 0; i < CL_HB; i++)
	{
		if (u <= acc + share[i] || i == CL_HB - 1)
			return cl_edge[i] + (cl_edge[i + 1] - cl_edge[i]) * Q_clipf(share[i] > 0.f ? (u - acc) / share[i] : 0.f, 0.f, 1.f);
		acc += share[i];
	}
	return cl_edge[CL_HB];
}

static float BOTLIB_CloneCdf(const float *share, float x)
{
	float acc = 0.f;
	for (int i = 0; i < CL_HB; i++)
	{
		if (x < cl_edge[i + 1])
			return acc + share[i] * (x - cl_edge[i]) / (cl_edge[i + 1] - cl_edge[i]);
		acc += share[i];
	}
	return 1.f;
}

// bit 1: a sample's step under 5 deg, its size mapped from the bots' distribution onto the player's (direction kept)
float BOTLIB_CloneMap(edict_t *self, int axis, float step)
{
	const clone_persona_t *c = BOTLIB_CloneOf(self);
	if (!c || !cl_bot.set || !(BOTLIB_CloneBits() & 1) || self->bot.see_enemies || game.framediv != 1)
		return step;
	const float fov = self->client->ps.fov > 1.f ? self->client->ps.fov / 90.f : 1.f;
	const float m = fabsf(step) / fov;	// the hand's size, as the player's is measured unscoped and scoped alike
	if (m >= cl_edge[CL_HB])
		return step;
	const int si = BOTLIB_CloneSit(self);
	const float *bs = axis ? cl_bot.hp[si] : cl_bot.hy[si];
	const float *ps = (BOTLIB_CloneBits() & 64) && c->ext ? (axis ? c->hp_nr[si] : c->hy_nr[si]) : (axis ? c->hp[si] : c->hy[si]);
	// a still sample of the bot sits anywhere in the bot's still share (a draw), others at their own place
	float u = m < cl_edge[1] ? bs[0] * random() : BOTLIB_CloneCdf(bs, m);
	float x = BOTLIB_CloneInv(ps, u) * fov;
	float sgn = step < 0.f ? -1.f : step > 0.f ? 1.f : (random() < 0.5f ? -1.f : 1.f);
	return sgn * x;
}

// bit 2: the resting pitch target outside fights
float BOTLIB_ClonePitch(edict_t *self, float pitch)
{
	const clone_persona_t *c = BOTLIB_CloneOf(self);
	if (!c || !(BOTLIB_CloneBits() & 2) || self->bot.see_enemies || self->bot.aim.engaged)
		return pitch;
	const int cn = (int)(self - g_edicts);
	if (cn <= 0 || cn > MAX_CLIENTS)
		return pitch;
	const int si = BOTLIB_CloneSit(self);
	if (level.framenum >= cl_s[cn].pitch_next || cl_s[cn].pitch_next > level.framenum + 5 * HZ)
	{
		const float *q = c->pq[si];
		float u = cl_q[0] + (cl_q[4] - cl_q[0]) * random(), x = q[2];
		for (int i = 1; i < 5; i++)
			if (u <= cl_q[i])
			{
				x = q[i - 1] + (q[i] - q[i - 1]) * (u - cl_q[i - 1]) / (cl_q[i] - cl_q[i - 1]);
				break;
			}
		cl_s[cn].pitch_off = q[2] + BOTLIB_LevelPitch() * (x - q[2]);	// bot_level_pitch: 0.3 unless set
		cl_s[cn].pitch_next = level.framenum + (int)((1.5f + 2.5f * random()) * HZ);
	}
	return Q_clipf(anglemod(pitch + 180.f) - 180.f + cl_s[cn].pitch_off, -45.f, 45.f);
}

// bit 2: while the pitch is not turning, a drift onto the resting pitch (d = rest - current)
float BOTLIB_ClonePull(edict_t *self, float d)
{
	const clone_persona_t *c = BOTLIB_CloneOf(self);
	if (!c || !(BOTLIB_CloneBits() & 2) || self->bot.see_enemies || self->bot.aim.engaged || !FRAMESYNC)
		return 0.f;
	return Q_clipf(0.25f * d, -0.6f, 0.6f);
}

// bit 4: the multiplier on a turn's sampled peak rate
float BOTLIB_CloneTurn(edict_t *self)
{
	const clone_persona_t *c = BOTLIB_CloneOf(self);
	return c && (BOTLIB_CloneBits() & 4) ? c->fs : 1.f;
}

static int BOTLIB_CloneSlot(const edict_t *self)
{
	const int cn = (int)(self - g_edicts);
	return cn > 0 && cn <= MAX_CLIENTS ? cn : 0;
}

static const clone_persona_t *BOTLIB_CloneExt(edict_t *self, int bit)
{
	const clone_persona_t *c = BOTLIB_CloneOf(self);
	return c && c->ext && (BOTLIB_CloneBits() & bit) && !self->bot.see_enemies && BOTLIB_CloneSlot(self) ? c : NULL;
}

// bit 16: the factor on a look decision's dwell (1 when off)
float BOTLIB_CloneDwell(edict_t *self)
{
	const clone_persona_t *c = BOTLIB_CloneExt(self, 16);
	return c ? c->dwell[BOTLIB_CloneSit(self)] : 1.f;
}

// bit 32: a yaw turn of d deg about to start; true = take it as one sample's snap, *step the move this frame
qboolean BOTLIB_CloneSnap(edict_t *self, float d, float *step)
{
	const clone_persona_t *c = BOTLIB_CloneExt(self, 32);
	const float m = fabsf(d);
	if (!c || m < 20.f || m >= 90.f || game.framediv != 1)
		return false;
	const int si = BOTLIB_CloneSit(self), cn = BOTLIB_CloneSlot(self);
	if (random() >= c->snap[si][m < 40.f ? 0 : 1])
		return false;
	float f = 0.88f + 0.12f * random();
	if (random() < c->over[si])
	{
		f = 1.15f + 0.2f * random();
		cl_s[cn].ret = -(f - 1.f) * d * (0.75f + 0.25f * random());
		cl_s[cn].ret_frame = level.framenum + 1;
	}
	else if ((BOTLIB_CloneBits() & 8192) && random() < bot_clone_settle->value)
		cl_s[cn].settle_until = level.framenum + 1 + (random() < 0.5f);	// bit 8192: the hand rests after the snap lands
	*step = d * f;
	return true;
}

// bit 32: the way back from an overshoot, the sample after the snap (0 when none)
float BOTLIB_CloneReturn(edict_t *self)
{
	const int cn = BOTLIB_CloneSlot(self);
	if (!cn || cl_s[cn].ret_frame != level.framenum || !(BOTLIB_CloneBits() & 32))
		return 0.f;
	cl_s[cn].ret_frame = 0;
	return self->bot.see_enemies ? 0.f : cl_s[cn].ret;
}

// bit 64: this frame, does a hand that is not turning rest on both axes? (one draw a frame)
qboolean BOTLIB_CloneRest(edict_t *self)
{
	const clone_persona_t *c = BOTLIB_CloneExt(self, 64);
	if (!c)
		return false;
	const int cn = BOTLIB_CloneSlot(self);
	if ((BOTLIB_CloneBits() & 8192) && cl_s[cn].settle_until >= level.framenum && cl_s[cn].settle_until <= level.framenum + 2)
		return true;
	if (cl_s[cn].rest_drawn != level.framenum)
	{
		cl_s[cn].rest_drawn = level.framenum;
		cl_s[cn].rest_frame = random() < c->rest[BOTLIB_CloneSit(self)] ? level.framenum : 0;
	}
	return cl_s[cn].rest_frame == level.framenum;
}

// bit 128: the sign of a yaw hand step outside a turn
float BOTLIB_CloneSign(edict_t *self, float step)
{
	const clone_persona_t *c = BOTLIB_CloneExt(self, 128);
	if (!c || fabsf(step) < 0.05f)
		return step;
	const int cn = BOTLIB_CloneSlot(self);
	float sg = cl_s[cn].last_sign;
	if (sg == 0.f)
		sg = step < 0.f ? -1.f : 1.f;
	else if (random() >= c->same[BOTLIB_CloneSit(self)])
		sg = -sg;
	cl_s[cn].last_sign = sg;
	return sg * fabsf(step);
}

// bit 256: the factor on bot_travel 4's hop chain chance (1 when off)
float BOTLIB_CloneHop(edict_t *self)
{
	const clone_persona_t *c = BOTLIB_CloneOf(self);
	return c && c->ext2 && (BOTLIB_CloneBits() & 256) ? BOTLIB_SjxSpread(c->hop, 0) : 1.f;	// bot_sjx 4: spread
}

// bit 512: the hold-time multiplier (0 when off: the caller keeps its own)
float BOTLIB_CloneHold(const edict_t *self)
{
	const clone_persona_t *c = BOTLIB_CloneOf(self);
	return c && c->ext2 && (BOTLIB_CloneBits() & 512) ? c->hold : 0.f;
}

// bit 1024: with an enemy in sight, does the view hold this sample? dy, dp: how far the aim's point is on each axis
qboolean BOTLIB_CloneFightRest(edict_t *self, float dy, float dp)
{
	const clone_persona_t *c = BOTLIB_CloneOf(self);
	if (!c || !c->ext3 || !(BOTLIB_CloneBits() & 1024) || !self->bot.see_enemies || game.framediv != 1)
		return false;
	if (fabsf(dy) >= 8.f || fabsf(dp) >= 8.f || level.framenum < self->bot.aim.aim_onset_frame + 3)
		return false;
	// bit 524288: not while a spray (any gun but the sniper rifle) fires (2048's rests, scaled by the star aim, are the only ones then); its chance rises with
	// the rating (r 0.34), so it held the best aims' views most
	if ((BOTLIB_CloneBits() & 524288) && ((self->client->buttons & BUTTON_ATTACK) || self->client->weaponstate == WEAPON_FIRING) &&
		self->client->weapon != FindItemByNum(SNIPER_NUM))
		return false;
	return random() < c->vrest;
}

// bit 2048: a rest's length in samples, from the player's shares for the weapon, scaled by range as people's rests are
// (spray 0.80 / 1.26 / 1.36 of their mean under 500 u, 500-1000 u, beyond; sniper 0.80 / 1.07 / 1.24)
static int BOTLIB_CloneRestDraw(const clone_persona_t *c, int w, float dist)
{
	static const int lo[CL_JB] = { 1, 2, 3, 4, 6, 10 }, hi[CL_JB] = { 1, 2, 3, 5, 9, 14 };
	static const float rf[2][3] = { { 0.80f, 1.26f, 1.36f }, { 0.80f, 1.07f, 1.24f } };
	float u = random(), acc = 0.f;
	int b = CL_JB - 1;
	for (int i = 0; i < CL_JB; i++)
	{
		acc += c->jr[w][i];
		if (u < acc)
		{
			b = i;
			break;
		}
	}
	const float L = (lo[b] + (int)(random() * (hi[b] - lo[b] + 1) * 0.999f)) * rf[w][dist < 500.f ? 0 : dist < 1000.f ? 1 : 2] * bot_clone_jrest->value;
	return L < 1.f ? 1 : (int)(L + random());
}

// bit 2048: with an enemy in sight, what the view does this sample. dy, dp: how far the aim's point is on each axis.
// 0 = the aim's own step, 1 = rest (the step times *k), 2 = jump (the step is the whole way times *k)
static int cj_stat[8], cj_next;	// bit 2048's frames: calls, onset/far, rest, jump, small, cut by the trigger, second halves
static void BOTLIB_CloneJumpStat(void)
{
	if (level.framenum < cj_next)
		return;
	if (cj_next && cj_stat[0])
		gi.dprintf("BOTCLONE JUMP frames %d: onset/far %d rest %d jump %d small %d trigger-cut %d second %d commit %d\n", cj_stat[0], cj_stat[1],
			cj_stat[2], cj_stat[3], cj_stat[4], cj_stat[5], cj_stat[6], cj_stat[7]);
	cj_next = level.framenum + 60 * HZ;
}

int BOTLIB_CloneJump(edict_t *self, float dy, float dp, float *k, float *scat)
{
	*scat = 0.f;
	BOTLIB_CloneJumpStat();
	const clone_persona_t *c = BOTLIB_CloneOf(self);
	const int cn = BOTLIB_CloneSlot(self);
	if (!c || !c->ext4 || !(BOTLIB_CloneBits() & 2048) || !cn || !self->bot.see_enemies || !self->enemy || game.framediv != 1)
		return 0;
	const qboolean fresh = cl_s[cn].j_frame != level.framenum - 1;
	cl_s[cn].j_frame = level.framenum;
	cj_stat[0]++;
	if (level.framenum < self->bot.aim.aim_onset_frame + 3 || fabsf(dy) >= 45.f || fabsf(dp) >= 45.f)
	{
		cj_stat[1]++;
		cl_s[cn].j_left = -1;
		cl_s[cn].j_second = 0.f;
		return 0;
	}
	const int w = self->client->weapon == FindItemByNum(SNIPER_NUM) ? 1 : 0;
	const float dist = VectorDistance(self->s.origin, self->enemy->s.origin), ad = fmaxf(fabsf(dy), fabsf(dp));
	if ((BOTLIB_CloneBits() & 131072) && cl_s[cn].j_commit == level.framenum)
	{
		cj_stat[7]++;
		cl_s[cn].j_left = BOTLIB_CloneRestDraw(c, w, dist);
		cl_s[cn].j_second = 0.f;
		*k = 1.f;
		return 2;	// the shot went this sample: the view lands on the aim's point with it
	}
	if (cl_s[cn].j_second > 0.f)
	{
		cj_stat[6]++;
		*k = cl_s[cn].j_second;
		cl_s[cn].j_second = 0.f;
		return 2;
	}
	if (fresh || cl_s[cn].j_left < 0)
		cl_s[cn].j_left = BOTLIB_CloneRestDraw(c, w, dist);
	const qboolean firing = (self->client->buttons & BUTTON_ATTACK) || self->client->weaponstate == WEAPON_FIRING;
	// bit 1048576: while a spray fires the aim's own pursuit runs (no rests, no landings); the rhythm is between bursts only
	if ((BOTLIB_CloneBits() & 1048576) && firing && w == 0)
	{
		cl_s[cn].j_left = -1;
		cl_s[cn].j_second = 0.f;
		return 0;
	}
	// ready: the trigger could go now. The scatter (32768) only runs while it could not: the reaction is not done, a reload,
	// the M4's burst pause at range, or within bot_clone_jpost s after a burst (people's view wanders between bursts)
	const bot_aim_state_t *a = &self->bot.aim;
	const qboolean ready = level.framenum >= a->react_done_frame && self->client->weaponstate == WEAPON_READY &&
		level.framenum >= a->burst_hold_frame && (a->last_fire_frame <= 0 ||
		level.framenum - a->last_fire_frame > (int)(Q_clipf(bot_clone_jpost->value, 0.f, 2.f) * HZ + 0.5f));
	// bot_clone_jready 1: a bot ready to fire does not rest off its target; it jumps on and rests there (with a rest drawn
	// first, the firing share in sight fell 0.40 -> 0.36 and kills per alive minute 2.32 -> 2.21 at V51's hits per shot)
	if (cl_s[cn].j_left > 0 && ready && !firing && bot_clone_jready->value > 0.f && (BOTLIB_CloneBits() & 32768) &&
		fmaxf(fabsf(dy), fabsf(dp)) > 3.f)
		cl_s[cn].j_left = 0;
	// bit 524288: the star aim's share (bot_staraim's multiplier, < 1 for the best aims) scales the rests a spray keeps while it
	// fires and how much of the pursuit a rest drifts, so the pursuit keeps the stars' tracking edge
	const float sm = (BOTLIB_CloneBits() & 524288) && self->bot.skill.star_m > 0.f ? Q_clipf(self->bot.skill.star_m, 0.25f, 1.5f) : 1.f;
	if (cl_s[cn].j_left > 0 && firing && w == 0 && random() >= bot_clone_jfire->value * sm)
	{
		cl_s[cn].j_left = 0;	// a spray walks onto the target while it fires: the rest ends early
		cj_stat[5]++;
	}
	if (cl_s[cn].j_left > 0 && ad < (dist < 500.f ? 20.f : 12.f))
	{
		cl_s[cn].j_left--;
		cj_stat[2]++;
		*k = Q_clipf(bot_clone_jdrift->value * (0.5f + random()), 0.f, 1.f);
		if (sm != 1.f)
			*k = Q_clipf(1.f - (1.f - *k) * sm, 0.f, 1.f);
		// bot_clone_jsoft: a bot ready to fire keeps at least this share of the pursuit in a rest, so its view still walks
		// onto the target and the shot is not held back by the rest (s7: firing share in sight 0.40 -> 0.36)
		if (ready && !firing && (BOTLIB_CloneBits() & 32768))
			*k = fmaxf(*k, Q_clipf(bot_clone_jsoft->value, 0.f, 1.f));
		return 1;
	}
	cl_s[cn].j_left = BOTLIB_CloneRestDraw(c, w, dist);
	// bot_clone_jwhen 2: not while the reaction to a sighting runs either (the scatter then cost the first sight 0.7 SD and
	// kills per alive minute 2.32 -> 2.16 in 18 matches): only through a reload, the M4's burst pause and the second after a burst
	const qboolean react = level.framenum < a->react_done_frame;
	const qboolean scatter = !w && !firing && bot_clone_jscat->value > 0.f &&
		(!(BOTLIB_CloneBits() & 32768) || (!ready && (bot_clone_jwhen->value < 2.f || !react)));
	if (ad < 4.f && !scatter)
	{
		cj_stat[4]++;
		return 0;	// nothing to catch up: the aim's own small step, then the next rest
	}
	cj_stat[3]++;
	// the landing: a sniper lands close (its shot waits for the settle), a spray within 20%, within 10% while it fires;
	// with the trigger up a spray lands off the aim's point by the scatter
	const float f = w ? 0.94f + 0.1f * random() : firing ? 0.9f + 0.2f * random() : 0.82f + 0.36f * random();
	if (scatter)
	{
		float sd = Q_clipf(bot_clone_jscat->value, 0.f, 15.f) * (dist < 500.f ? 1.5f : dist < 1000.f ? 1.f : 0.7f);
		const float g = sqrtf(-2.f * logf(fmaxf(random(), 1e-6f))) * cosf(2.f * M_PI * random());
		// bot_clone_jshort: the share of landings short of the aim's point (the drift after it then goes on the same way;
		// one past it turns the view back, a reversal: people reverse 0.127 of their turn samples, s2's bots 0.169)
		const float sg = (dy < 0.f ? -1.f : 1.f) * (random() < Q_clipf(bot_clone_jshort->value, 0.f, 1.f) ? -1.f : 1.f);
		*scat = sg * fabsf(g) * sd;
		if (sg * dy < 0.f && fabsf(*scat) > 0.8f * fabsf(dy))
			*scat = sg * 0.8f * fabsf(dy);	// a short landing still moves the way the jump goes
	}
	if (random() < c->one[w])
	{
		*k = f;
		return 2;
	}
	*k = 0.5f + 0.2f * random();
	cl_s[cn].j_second = f;
	return 2;
}

// bit 131072: true while the pursuit of bit 2048 runs for this bot (it ran last sample past the onset and within 45 deg), so
// the fire decision may read the aim's point; the aim must have written this frame's view already
qboolean BOTLIB_CloneCommitOn(edict_t *self)
{
	if ((BOTLIB_CloneBits() & (2048 | 131072)) != (2048 | 131072) || game.framediv != 1 || !BOTLIB_CloneOf(self))
		return false;
	const int cn = BOTLIB_CloneSlot(self);
	return cn && cl_s[cn].j_frame == level.framenum - 1 && cl_s[cn].j_left >= 0 && self->bot.aim.hl_aim_frame == level.framenum;
}

// bit 131072: the fire decision let a shot go on the aim's point: this sample's view lands there
void BOTLIB_CloneCommitFire(edict_t *self)
{
	const int cn = BOTLIB_CloneSlot(self);
	if (cn)
		cl_s[cn].j_commit = level.framenum;
}

// bit 262144: the share of its angle off the heading the call look keeps, for a player with this sideways share alone (-1 = none:
// people's median)
#define CL_SIDE_MED 0.46f
float BOTLIB_CloneCueLeanW(edict_t *self, float side)
{
	(void)self;
	const float r = side > 0.f ? side / CL_SIDE_MED : 1.f;
	return Q_clipf(0.01f * bot_clone_cuelean->value * r, 0.35f, 1.f);
}

// bit 4096: the heading lean's width (deg) from the player's off-heading ratio, 0 when off
float BOTLIB_CloneLean(edict_t *self)
{
	const clone_persona_t *c = BOTLIB_CloneOf(self);
	if (!c || !c->ext5 || !(BOTLIB_CloneBits() & 4096))
		return 0.f;
	return Q_clipf(bot_clone_lean->value, 15.f, 120.f) * c->loh * c->loh;
}

// bit 8192: how far the player's hop chain chance runs past the 0.95 cap (1 = not past it, up to 3)
float BOTLIB_CloneHopExcess(edict_t *self, float c)
{
	const clone_persona_t *cp = BOTLIB_CloneOf(self);
	if (!cp || !cp->ext2 || (BOTLIB_CloneBits() & (256 | 8192)) != (256 | 8192) || c < 0.f)
		return 1.f;
	return Q_clipf(c * cp->hop / 0.95f, 1.f, 3.f);
}

// bit 16384: a short pause at a path corner, out of contact on a plain link (the caller checks the link and the state);
// true = stand this frame
qboolean BOTLIB_ClonePause(edict_t *self)
{
	const clone_persona_t *c = BOTLIB_CloneOf(self);
	const int cn = BOTLIB_CloneSlot(self);
	if (!c || !c->ext5 || !(BOTLIB_CloneBits() & 16384) || !cn || game.framediv != 1)
		return false;
	bot_t *b = &self->bot;
	if (cl_s[cn].pause_until > level.framenum + 2 * HZ || cl_s[cn].pause_next > level.framenum + 10 * HZ)
		cl_s[cn].pause_until = cl_s[cn].pause_next = 0;	// a new map or round
	if (level.framenum < cl_s[cn].pause_until)
		return true;
	if (level.framenum < cl_s[cn].pause_next || b->see_enemies || b->aim.engaged || !self->groundentity)
		return false;
	const int cur = b->current_node, nx = b->next_node, li = b->node_list_current + 1;
	const int after = li > 0 && li < b->node_list_count ? b->node_list[li] : INVALID;
	if (cur == INVALID || nx == INVALID || after == INVALID || cur >= numnodes || nx >= numnodes || after >= numnodes || after == nx)
		return false;
	if (VectorDistance(self->s.origin, nodes[nx].origin) > 80.f)
		return false;
	vec3_t a1, a2;
	VectorSubtract(nodes[nx].origin, nodes[cur].origin, a1);
	VectorSubtract(nodes[after].origin, nodes[nx].origin, a2);
	a1[2] = a2[2] = 0.f;
	if (VectorNormalize(a1) < 16.f || VectorNormalize(a2) < 16.f || DotProduct(a1, a2) > 0.5f)
		return false;
	cl_s[cn].pause_next = level.framenum + 3 * HZ;	// one draw a corner, at most one pause every 3 s
	if (random() >= Q_clipf(bot_clone_pause->value, 0.f, 1.f) * c->stop_r)
		return false;
	const float t = Q_clipf(c->stop_d * (0.5f + random()), 0.2f, 1.f);
	cl_s[cn].pause_until = level.framenum + (int)(t * HZ + 0.5f);
	return true;
}

// bit 2048: the factor on the aim's own spread while the catch-up jumps run (1 when off)
float BOTLIB_CloneJumpErr(edict_t *self)
{
	const clone_persona_t *c = BOTLIB_CloneOf(self);
	return c && c->ext4 && (BOTLIB_CloneBits() & 2048) ? Q_clipf(bot_clone_jerr->value, 0.3f, 1.5f) : 1.f;
}

// bit 65536 (with 128): a turn sample's direction becomes the last sign the hand steps after it keep at the player's share.
// Alone, people's 1-3 deg steps reverse the step before 0.14 of the time and 0.19-0.22 right after a 6 deg+ turn sample;
// bots (q6-like view on V51, 54 matches) 0.28-0.30 and 0.44-0.55: the hand drew its sign from the last hand step, not the turn
void BOTLIB_CloneSignNote(edict_t *self, float step)
{
	const clone_persona_t *c = BOTLIB_CloneExt(self, 128);
	if (!c || !(BOTLIB_CloneBits() & 65536) || fabsf(step) < 0.05f)
		return;
	cl_s[BOTLIB_CloneSlot(self)].last_sign = step < 0.f ? -1.f : 1.f;
}

// bit 2048: how many samples earlier the reaction gate opens while the catch-up jumps run (bot_clone_jreact, 0-3; 0 when off).
// The reaction draw was set to people's whole time to the first shot; the rests before the first jump then came on top:
// first shot 4 -> 5 samples (median), sightings with no shot 12.4% -> 15.4%, kills per alive minute 2.32 -> 2.21 (18 matches)
int BOTLIB_CloneJumpReact(edict_t *self)
{
	const clone_persona_t *c = BOTLIB_CloneOf(self);
	return c && c->ext4 && (BOTLIB_CloneBits() & 2048) ? (int)Q_clipf(bot_clone_jreact->value, 0.f, 3.f) : 0;
}

// ---------------------------------------------------------------------------------------------------------------------------
// bot_clone_x (bits, default 0 = off; v5 clone track round 6, v5clone6): habits the identifier names people by
// that the clone view left at the bots' common level. Bot_clone_xfile holds "<persona id> <key> <numbers>" rows (build_x.py,
// ids only); every hook checks its bit before any draw, so 0 plays as the build without it. People (350
// players with 8+ in-view minutes, split by game) against line J (V51 + bot_clone 499 + the pooled lanes, 101 matches):
//  1 = glances in view: people turn (6 deg+ a sample, the scorer's turn_pm) 22.3 times a minute in view with the trigger up
//      0.3 s+ and the enemy 1000 u+ away or 30 deg+ off (players' SD 6.1, split-half rho 0.82), J's bots 16.6. Where no shot is
//      due (the trigger up 0.5 s+, the fire decision not ok for 0.3 s, past the reaction, and the engaged enemy 1000 u+ away
//      or the gun reloading), a glance leaves the aim's point by a size from the player's trigger-up bursts, holds 0.2-0.5 s
//      and returns through the aim's own pursuit. Its rate is half the player's gap to their own bot (a glance is two bursts),
//      over bot_clone_xelig (the share of in-view time it may act in). It never acts while the trigger is down
//  2 = glances out of view: people turn 79.6 times a minute out of view (players' SD 8.2, split-half rho 0.96); J's bots 76.8 with
//      an SD of 3.0 between personas, following their players at rho 0.32. A glance at half the player's gap a minute: toward
//      the heading when the view runs 30 deg+ off it (it lands near the heading), else to a random side; it holds 0.2-0.5 s
//  4 = fire on after a loss: people fire 0.19 of their shots within 0.5 s of losing sight and 0.10 at 0.5-2 s (J 0.13, 0.05);
//      a loss with no shot in the 0.5 s before is fired at within 0.5 s in 27% (J 18%); a firing loss is followed by 3.5
//      no-sight shots within 2 s (J 1.9). The corner burst (bot_view 8) runs the player's factor longer, and a loss without a
//      shot before starts one at the player's added chance
//  8 = M4 reloads by context: people reload with an enemy in view in 29% of their reloads (46% of them dry, 2.3 rounds left on
//      average), in the second after losing sight in 53% (29% dry, 3.3 left); J's bots run dry (90%, 57%). Per magazine a
//      limit is drawn for each context from the player's own rounds left there; in view the reload starts at or under it once
//      the trigger has been up 0.5 s, in the 2 s after a loss at once (the cover hold still applies). Quiet top-ups stay V51's
// 16 = looking ahead: moving 100+ u/s out of view people look within 30 deg of their heading in 0.39 of the frames (players'
//      SD 0.05, split-half rho 0.85; runs of 5.8 samples), J's bots 0.27 (runs of 4.2), following at rho 0.09. A travel look
//      decision with no corner on the path within 400 u is, at the player's chance, a look along the heading held for a run
//      drawn from the player's; a corner coming within 400 u ends it, and the next decision takes the corner's pre-aim.
//      bot_clone_xah scales the chance, bot_clone_xahl the drawn stay, bot_clone_xahc the corner distance (u, default 400)
// 32 = fast running: people run 330+ u/s in 0.19 of their frames (J 0.087; follows at rho 0.79). The hop chain's planning waits
//      are divided by the player's 330+ share over their bot's (1.7-2.5); the chain's own checks stay
#define CX_GLIN 1
#define CX_GLOUT 2
#define CX_TRAIL 4
#define CX_RELOAD 8
#define CX_AHEAD 16
#define CX_FAST 32
#define CX_NSZ 8
#define CX_NRL 10
#define CX_NRUN 8

typedef struct
{
	float g_in, g_out, sz[CX_NSZ];
	float q, m;
	float rl[2][CX_NRL];
	float pa, run[CX_NRUN];
	float fast;
	qboolean set;
} clonex_persona_t;

static cvar_t *bot_clone_x, *bot_clone_xfile, *bot_clone_xelig, *bot_clone_xgl, *bot_clone_xah, *bot_clone_xahl, *bot_clone_xahc, *bot_clone_xrlx;
static double cx_fr[8];	// bit 128 counters: moving out of view, of them ahead, off-heading sum, out-of-view frames, turn bursts there, alive, 330+
static float cx_lastdy[MAX_CLIENTS + 1], cx_prevyaw[MAX_CLIENTS + 1];
SEAT_STATE(cx_lastdy, 0)
SEAT_STATE(cx_prevyaw, 0)
static clonex_persona_t cx_p[CL_MAXP + 1];
static char cx_path[MAX_OSPATH];
static qboolean cx_read;
static struct
{
	int gl_until, gl_frame, gl_ret;	// a glance: held through gl_until; gl_frame its last frame
	float gl_off;
	int fireok_frame;
	int rl_last, rl_thr[2];		// bit 8: the rounds last seen, the drawn limits (in view, lull)
	int ah_until, ah_check;		// bit 16: an ahead look's end; the frame its corner check last ran
	qboolean ah_corner;
} cx_s[MAX_CLIENTS + 1];
SEAT_STATE(cx_s, 0)
static int cx_stat[10], cx_next;	// glances in/out, trail starts, trail scaled, reloads view/lull, ahead looks, ahead cut, fast

int BOTLIB_CloneXBits(void)
{
	if (!bot_clone_x)
	{
		bot_clone_x = gi.cvar("bot_clone_x", "0", 0);
		bot_clone_xfile = gi.cvar("bot_clone_xfile", "", 0);
		bot_clone_xelig = gi.cvar("bot_clone_xelig", "0.3", 0);
		bot_clone_xgl = gi.cvar("bot_clone_xgl", "1", 0);
		bot_clone_xah = gi.cvar("bot_clone_xah", "1", 0);
		bot_clone_xahl = gi.cvar("bot_clone_xahl", "1", 0);
		bot_clone_xahc = gi.cvar("bot_clone_xahc", "400", 0);
		// round 10: a factor on bit 8's lull limit. The limit is drawn from the rounds left at people's reloads, so most lulls pass
		// above it and the next fight runs the magazine dry (V56 dry 54%, 1.9 left; people 29%, 3.3). 1 = V56
		bot_clone_xrlx = gi.cvar("bot_clone_xrlx", "1", 0);
	}
	return (int)bot_clone_x->value;
}

static void BOTLIB_CloneXLoad(void)
{
	if (cx_read && !strcmp(cx_path, bot_clone_xfile->string))
		return;
	cx_read = true;
	Q_strlcpy(cx_path, bot_clone_xfile->string, sizeof(cx_path));
	memset(cx_p, 0, sizeof(cx_p));
	if (!cx_path[0])
		return;
	FILE *f = fopen(cx_path, "r");
	if (!f)
	{
		gi.dprintf("BOTCLONEX: can't open %s\n", cx_path);
		return;
	}
	char line[2048];
	int n = 0;
	while (fgets(line, sizeof(line), f))
	{
		char id[64], key[32];
		int used = 0;
		if (line[0] == '#' || sscanf(line, "%63s %31s%n", id, key, &used) != 2)
			continue;
		float v[2 * CX_NRL + 2];
		const char *s = line + used;
		int k = 0;
		for (; k < (int)(sizeof(v) / sizeof(v[0])); k++)
		{
			int u = 0;
			if (sscanf(s, "%f%n", &v[k], &u) != 1)
				break;
			s += u;
		}
		const int p = BOTLIB_PERSONA_Find(id);
		if (p <= 0 || p > CL_MAXP)
			continue;
		clonex_persona_t *c = &cx_p[p];
		if (!strcmp(key, "glance") && k == 2 + CX_NSZ)
		{
			c->g_in = Q_clipf(v[0], 0.f, 30.f);
			c->g_out = Q_clipf(v[1], 0.f, 30.f);
			for (int i = 0; i < CX_NSZ; i++)
				c->sz[i] = Q_clipf(v[2 + i], 0.f, 1.f);
			if (!c->set)
				n++;
			c->set = true;
		}
		else if (!strcmp(key, "trail") && k == 2)
		{
			c->q = Q_clipf(v[0], 0.f, 0.6f);
			c->m = Q_clipf(v[1], 0.5f, 3.f);
		}
		else if (!strcmp(key, "reload") && k == 2 * CX_NRL)
		{
			for (int i = 0; i < 2 * CX_NRL; i++)
				c->rl[i / CX_NRL][i % CX_NRL] = Q_clipf(v[i], 0.f, 1.f);
		}
		else if (!strcmp(key, "ahead") && k == 1 + CX_NRUN)
		{
			c->pa = Q_clipf(v[0], 0.f, 0.95f);
			for (int i = 0; i < CX_NRUN; i++)
				c->run[i] = Q_clipf(v[1 + i], 0.f, 1.f);
		}
		else if (!strcmp(key, "fast") && k == 1)
			c->fast = Q_clipf(v[0], 0.5f, 3.f);
	}
	fclose(f);
	gi.dprintf("BOTCLONEX: habits of %d personas from %s\n", n, cx_path);
}

static const clonex_persona_t *BOTLIB_CloneXOf(const edict_t *self, int bit)
{
	if (!(BOTLIB_CloneXBits() & bit) || !self->is_bot || !self->client || !BOTLIB_CloneSlot(self))
		return NULL;
	BOTLIB_CloneXLoad();
	const int p = self->bot.skill.persona;
	return p > 0 && p <= CL_MAXP && cx_p[p].set ? &cx_p[p] : NULL;
}

static void BOTLIB_CloneXStat(void)
{
	if (level.framenum < cx_next)
		return;
	if (cx_next)
		gi.dprintf("BOTCLONEX glances in %d out %d | trail started %d scaled %d | reloads view %d lull %d | ahead %d cut %d | fast %d\n",
			cx_stat[0], cx_stat[1], cx_stat[2], cx_stat[3], cx_stat[4], cx_stat[5], cx_stat[6], cx_stat[7], cx_stat[8]);
	if (cx_next && cx_fr[5] > 0.)
		gi.dprintf("BOTCLONEX frames: moving out of view %.0f, within 30 deg of the heading %.3f, off the heading %.1f deg | turn bursts out of view %.1f a minute | 330+ u/s %.3f of alive\n",
			cx_fr[0], cx_fr[0] > 0. ? cx_fr[1] / cx_fr[0] : 0., cx_fr[0] > 0. ? cx_fr[2] / cx_fr[0] : 0., cx_fr[3] > 0. ? cx_fr[4] / cx_fr[3] * 60. * HZ : 0., cx_fr[6] / cx_fr[5]);
	cx_next = level.framenum + 60 * HZ;
}

// bit 128: counters only (no draws), per bot sample: what the scorer reads for bits 2, 16 and 32
void BOTLIB_CloneXFrame(edict_t *self)
{
	const int cn = BOTLIB_CloneSlot(self);
	if (!cn || !(BOTLIB_CloneXBits() & 128) || !IS_ALIVE(self) || game.framediv != 1 || (teamplay->value && (!team_round_going || lights_camera_action > 0)))
		return;
	BOTLIB_CloneXStat();
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	const float dy = fabsf(anglemod(self->s.angles[YAW] - cx_prevyaw[cn] + 180.f) - 180.f);
	cx_fr[5] += 1.;
	cx_fr[6] += sp >= 330.f;
	if (!self->bot.see_enemies)
	{
		cx_fr[3] += 1.;
		cx_fr[4] += dy > 6.f && cx_lastdy[cn] <= 6.f;
		if (sp >= 100.f)
		{
			const float off = fabsf(anglemod(self->s.angles[YAW] - RAD2DEG(atan2f(self->velocity[1], self->velocity[0])) + 180.f) - 180.f);
			cx_fr[0] += 1.;
			cx_fr[1] += off < 30.f;
			cx_fr[2] += off;
		}
	}
	cx_lastdy[cn] = dy;
	cx_prevyaw[cn] = self->s.angles[YAW];
}

// a draw from shares over bins (returns the bin)
static int BOTLIB_CloneXBin(const float *sh, int n)
{
	float sum = 0.f;
	for (int i = 0; i < n; i++)
		sum += sh[i];
	float u = random() * (sum > 0.f ? sum : 1.f), acc = 0.f;
	for (int i = 0; i < n; i++)
	{
		acc += sum > 0.f ? sh[i] : 1.f / n;
		if (u < acc)
			return i;
	}
	return n - 1;
}

// a glance's size (deg) from the player's trigger-up burst sizes (bins 6-10, 10-15, 15-20, 20-30, 30-45, 45-60, 60-90, 90+;
// the last is drawn up to 120)
static float BOTLIB_CloneXSize(const clonex_persona_t *c)
{
	static const float e[CX_NSZ + 1] = { 6.f, 10.f, 15.f, 20.f, 30.f, 45.f, 60.f, 90.f, 120.f };
	const int b = BOTLIB_CloneXBin(c->sz, CX_NSZ);
	return e[b] + (e[b + 1] - e[b]) * random();
}

// the fire decision's verdict this frame (bit 1 reads how long ago a shot was last due)
void BOTLIB_CloneXFireNote(edict_t *self, qboolean ok)
{
	const int cn = BOTLIB_CloneSlot(self);
	if (cn && ok && BOTLIB_CloneXBits())
		cx_s[cn].fireok_frame = level.framenum;
}

// bit 1: in a fight, the yaw offset of a glance from the aim's point this sample (0 = none). The caller adds it to the aim's
// view and lets its own filter move there; when the glance ends the aim's pursuit brings the view back
float BOTLIB_CloneXGlanceFight(edict_t *self)
{
	BOTLIB_CloneXStat();
	const clonex_persona_t *c = BOTLIB_CloneXOf(self, CX_GLIN);
	if (!c || game.framediv != 1 || !self->bot.see_enemies)
		return 0.f;
	const int cn = BOTLIB_CloneSlot(self), now = level.framenum;
	bot_aim_state_t *a = &self->bot.aim;
	edict_t *e = a->percept_enemy;
	const qboolean firing = (self->client->buttons & BUTTON_ATTACK) || self->client->weaponstate == WEAPON_FIRING;
	const qboolean reloading = self->client->weaponstate == WEAPON_RELOADING;
	const float dist = e && e->inuse ? VectorDistance(self->s.origin, e->s.origin) : 0.f;
	// no shot due: the trigger up 0.5 s+, the fire decision not ok for 0.3 s, past the reaction and the onset, and the enemy far
	// or the gun reloading
	const qboolean elig = a->engaged && e && e->inuse && !firing && (a->last_fire_frame <= 0 || now - a->last_fire_frame > HZ / 2) &&
		now - cx_s[cn].fireok_frame > (3 * HZ) / 10 && now >= a->react_done_frame && now >= a->aim_onset_frame + 3 &&
		(dist >= 1000.f || reloading);
	if (cx_s[cn].gl_frame == now - 1 && now <= cx_s[cn].gl_until)
	{
		cx_s[cn].gl_frame = now;
		if (!elig)
		{
			cx_s[cn].gl_until = 0;	// a shot became due: back at once
			return 0.f;
		}
		return cx_s[cn].gl_off;
	}
	if (!elig || cx_s[cn].gl_ret > now)
		return 0.f;
	const float p = c->g_in * Q_clipf(bot_clone_xgl->value, 0.f, 5.f) / (60.f * HZ) / Q_clipf(bot_clone_xelig->value, 0.05f, 1.f);
	if (random() >= p)
		return 0.f;
	cx_s[cn].gl_off = (random() < 0.5f ? -1.f : 1.f) * BOTLIB_CloneXSize(c);
	cx_s[cn].gl_until = now + 2 + (int)(random() * 4.f);	// held 0.2-0.5 s
	cx_s[cn].gl_frame = now;
	cx_s[cn].gl_ret = cx_s[cn].gl_until + HZ / 2;	// the next one not before the way back
	cx_stat[0]++;
	return cx_s[cn].gl_off;
}

// bit 2: out of view, the yaw offset of a glance on the look's target this sample (0 = none)
float BOTLIB_CloneXGlance(edict_t *self, float target_yaw)
{
	BOTLIB_CloneXStat();
	const clonex_persona_t *c = BOTLIB_CloneXOf(self, CX_GLOUT);
	if (!c || game.framediv != 1 || self->bot.see_enemies || !IS_ALIVE(self))
		return 0.f;
	const int cn = BOTLIB_CloneSlot(self), now = level.framenum;
	if (cx_s[cn].gl_frame == now - 1 && now <= cx_s[cn].gl_until)
	{
		cx_s[cn].gl_frame = now;
		return cx_s[cn].gl_off;
	}
	if (cx_s[cn].gl_ret > now || cx_s[cn].gl_ret > now + 5 * HZ)
	{
		if (cx_s[cn].gl_ret > now + 5 * HZ)
			cx_s[cn].gl_ret = 0;	// a new map
		return 0.f;
	}
	if (teamplay->value && !team_round_going)
		return 0.f;
	const float p = c->g_out * Q_clipf(bot_clone_xgl->value, 0.f, 5.f) / (60.f * HZ);
	if (random() >= p)
		return 0.f;
	float off = BOTLIB_CloneXSize(c);
	const float sp2 = self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1];
	float sg = random() < 0.5f ? -1.f : 1.f;
	if (sp2 >= 100.f * 100.f)
	{
		// running with the view off the heading: the glance goes to the heading
		const float h = RAD2DEG(atan2f(self->velocity[1], self->velocity[0]));
		const float d = anglemod(h - target_yaw + 180.f) - 180.f;
		if (fabsf(d) >= 30.f)
		{
			sg = d < 0.f ? -1.f : 1.f;
			off = fminf(off, fabsf(d) - 10.f * random());
		}
	}
	cx_s[cn].gl_off = sg * off;
	cx_s[cn].gl_until = now + 2 + (int)(random() * 4.f);
	cx_s[cn].gl_frame = now;
	cx_s[cn].gl_ret = cx_s[cn].gl_until + HZ / 2;
	cx_stat[1]++;
	return cx_s[cn].gl_off;
}

// bit 4: a loss of sight; fired_before: a shot within 0.5 s before it. Returns the factor on the corner burst's time, 0 = no
// burst (with no shot before, the player's added chance draws one)
float BOTLIB_CloneXTrail(edict_t *self, qboolean fired_before)
{
	const clonex_persona_t *c = BOTLIB_CloneXOf(self, CX_TRAIL);
	if (!c)
		return fired_before ? 1.f : 0.f;
	if (fired_before)
	{
		cx_stat[3]++;
		return c->m;
	}
	if (random() >= c->q)
		return 0.f;
	cx_stat[2]++;
	return c->m;
}

// bit 8: should an M4 with this many rounds start a reload now? -1 = no opinion (V51's rules), 0 = no, 1 = yes
int BOTLIB_CloneXReload(edict_t *self, int rounds, int max)
{
	const clonex_persona_t *c = BOTLIB_CloneXOf(self, CX_RELOAD);
	if (!c || self->client->weapon != FindItemByNum(M4_NUM))
		return -1;
	static const int lo[CX_NRL] = { 0, 1, 2, 3, 4, 5, 6, 8, 11, 16 }, hi[CX_NRL] = { 0, 1, 2, 3, 4, 5, 7, 10, 15, 20 };
	const int cn = BOTLIB_CloneSlot(self), now = level.framenum;
	bot_aim_state_t *a = &self->bot.aim;
	if (rounds > cx_s[cn].rl_last)
	{
		// a new magazine: a limit for each context from the player's rounds left there
		for (int k = 0; k < 2; k++)
		{
			const int b = BOTLIB_CloneXBin(c->rl[k], CX_NRL);
			cx_s[cn].rl_thr[k] = lo[b] + (int)(random() * (hi[b] - lo[b] + 1) * 0.999f);
		}
	}
	cx_s[cn].rl_last = rounds;
	if (rounds <= 0 || rounds >= max || self->client->weaponstate != WEAPON_READY || self->client->bandaging)
		return -1;
	const float unseen = a->last_seen_frame ? (now - a->last_seen_frame) * FRAMETIME : 99.f;
	if (self->bot.see_enemies)
	{
		if (rounds > cx_s[cn].rl_thr[0] || (self->client->buttons & BUTTON_ATTACK) || (a->last_fire_frame > 0 && now - a->last_fire_frame <= HZ / 2))
			return -1;
		cx_stat[4]++;
		return 1;
	}
	if (unseen < 2.f && a->engaged)
	{
		const float rlx = Q_clipf(bot_clone_xrlx->value, 0.5f, 6.f);
		if (rounds > (rlx == 1.f ? cx_s[cn].rl_thr[1] : (int)(cx_s[cn].rl_thr[1] * rlx + rlx - 1.f + 0.5f)) || (self->client->buttons & BUTTON_ATTACK) || now < a->sup_until)
			return -1;
		cx_stat[5]++;
		return 1;
	}
	return -1;
}

// bit 16: a travel look decision (moving, out of view, not holding): true = look along the heading for *dwell s
static qboolean BOTLIB_CloneXCorner(edict_t *self, float within)
{
	const bot_t *b = &self->bot;
	vec3_t prev, dir0 = { 0.f, 0.f, 0.f };
	qboolean have = false;
	VectorCopy(self->s.origin, prev);
	float left = within;
	for (int i = b->node_list_current; i >= 0 && i < b->node_list_count && i < b->node_list_current + 16; i++)
	{
		const int nd = b->node_list[i];
		if (nd < 0 || nd >= numnodes)
			return true;
		vec3_t d;
		VectorSubtract(nodes[nd].origin, prev, d);
		d[2] = 0.f;
		const float len = VectorNormalize(d);
		if (len < 32.f)
			continue;	// a node close by: the leg runs on from the last one far enough
		if (!have)
		{
			VectorCopy(d, dir0);	// the run's direction: the path's first leg (strafing turns the velocity off it)
			have = true;
		}
		else if (DotProduct(d, dir0) < 0.707f)
			return true;	// the path turns 45 deg+ off the run within reach
		left -= len;
		if (left <= 0.f)
			return false;
		VectorCopy(nodes[nd].origin, prev);
	}
	return true;	// the path ends within reach
}

// bot_vhead: the path turns 45 deg+ (or ends) within `within` u
qboolean BOTLIB_CloneXCornerNear(edict_t *self, float within)
{
	return BOTLIB_CloneXCorner(self, within);
}

qboolean BOTLIB_CloneXAhead(edict_t *self, float *dwell)
{
	const clonex_persona_t *c = BOTLIB_CloneXOf(self, CX_AHEAD);
	if (!c || self->bot.see_enemies || !self->groundentity)
		return false;
	const float sp2 = self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1];
	if (sp2 < 150.f * 150.f || random() >= Q_clipf(c->pa * bot_clone_xah->value, 0.f, 0.95f) || BOTLIB_CloneXCorner(self, Q_clipf(bot_clone_xahc->value, 100.f, 800.f)))
		return false;
	static const float lo[CX_NRUN] = { 1, 2, 3, 5, 8, 13, 22, 34 }, hi[CX_NRUN] = { 1, 2, 4, 7, 12, 21, 33, 50 };
	const int b = BOTLIB_CloneXBin(c->run, CX_NRUN);
	*dwell = Q_clipf((lo[b] + (hi[b] - lo[b]) * random()) * FRAMETIME * Q_clipf(bot_clone_xahl->value, 0.2f, 5.f), 0.2f, 6.f);
	const int cn = BOTLIB_CloneSlot(self);
	cx_s[cn].ah_until = level.framenum + (int)(*dwell * HZ + 0.5f);
	cx_s[cn].ah_check = 0;
	cx_stat[6]++;
	return true;
}

// bit 16: true while an ahead look runs
qboolean BOTLIB_CloneXAheadOn(edict_t *self)
{
	const int cn = BOTLIB_CloneSlot(self);
	return cn && (BOTLIB_CloneXBits() & CX_AHEAD) && level.framenum <= cx_s[cn].ah_until && cx_s[cn].ah_until <= level.framenum + 6 * HZ;
}

// bit 16: while an ahead look runs, true once a corner comes within 400 u (the look ends for the corner's pre-aim)
qboolean BOTLIB_CloneXAheadCut(edict_t *self)
{
	if (!(BOTLIB_CloneXBits() & CX_AHEAD))
		return false;
	const int cn = BOTLIB_CloneSlot(self);
	if (!cn || level.framenum > cx_s[cn].ah_until || cx_s[cn].ah_until > level.framenum + 6 * HZ)
		return false;
	if (level.framenum - cx_s[cn].ah_check < 2)
		return false;
	cx_s[cn].ah_check = level.framenum;
	if (!BOTLIB_CloneXCorner(self, Q_clipf(bot_clone_xahc->value, 100.f, 800.f)))
		return false;
	cx_s[cn].ah_until = 0;
	cx_stat[7]++;
	return true;
}

// bit 32: the factor the hop chain's planning waits are divided by (1 when off)
float BOTLIB_CloneXFast(edict_t *self)
{
	const clonex_persona_t *c = BOTLIB_CloneXOf(self, CX_FAST);
	if (!c || c->fast <= 0.f)
		return 1.f;
	cx_stat[8]++;
	return BOTLIB_SjxSpread(c->fast, 1);	// bot_sjx 4: spread
}
