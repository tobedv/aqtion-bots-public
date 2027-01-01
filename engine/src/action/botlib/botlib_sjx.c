// botlib_sjx.c -- bot_sjx (bits, default 0 = off; v71mv): per-player handles on the movement owners the learned model does not take,
// drawn from the persona's player's own numbers (v71mv/an/sjxtab.py; people's 10 Hz frames). The decisions stay the
// bot's: when a chain starts, when it jumps, when it fights; only the shape of what it then does is the player's.
//
//  1 = chain peak: each strafe-jump chain draws a top speed from the player's chain peaks (chains of 2+ hops); in the air above it
//      the executor turns without gaining speed (the wish about 92 deg off the velocity toward the path, straight on when the path
//      is ahead), so the chain cruises at the drawn speed instead of building to what the corridor allows
//  2 = chain length: the chain's hop count is drawn from the player's chains of 2+ hops (the bot's own draw is 5-10); the
//      executor's vetoes still end it sooner
//  4 = hop style scale: the persona's hop factor (bot_clone 256) and fast factor (bot_clone_x 32) moved away from the roster's
//      geometric mean (bot_sjx_hopgm, bot_sjx_fastgm) by bot_sjx_spread: the bots' speed and hop features sit at rho 0.7-0.9 with
//      their players but spread 0.25-0.5 as far apart (featgap.py), as the learned view model's personas did before bot_lp_escale
//  8 = fight crouch: with an enemy in view, on the ground and out of a chain, a crouch process with the player's own in-view
//      crouch share (under 100 u/s and at 100 or more) and mean crouch run (people's 10 Hz frames; 49-74% / 12-26% by player, the bots' duck_vis / duck_still sit
//      1.1 / 2.7 within-player SDs under their players'); the bot's own crouch still stands. bot_sjx_fduck scales the share
// 16 = air strafe outside chains: on an airborne frame out of a strafe-jump chain with a horizontal wish in the bot's command,
//      the wish turns to the gain angle toward the command's direction until the speed has risen by the player's median gain
//      over a single jump (people: 32-47 u/s by player), then holds the speed (as bit 1's hold); people strafe their single jumps,
//      the bot's non-chain jumps flew on its run wish
// 32 = soft takeoff vetoes (v74ex, botlib_predict.c sj_soft): a corner, slope or wall in the predicted hop makes the chain run on and
//      try again instead of ending it (bot_model_hopexec's takeoff rules without the rest of that mode); the safety vetoes stand
// 64 = run on past the stretch's end (v74ex, sj_runon): airborne past the plan's end the bot coasts and the landing decides; a repath
//      in the air does not end the chain; the route goal is unchanged
// 256 = joint chain draw (v74ex): at a chain's start one of the player's own chains of 2+ hops is drawn ("j" lines: hops and peak
//      together, people's 10 Hz frames); its hops are the chain's hop count and its peak the chain's top speed: under it the executor
//      gains (past the executor's 480 u/s rule when the draw is higher), above it it holds (bit 1's hold). Overrides bits 1 and 2.
// 1024 = with bit 32: a hop vetoed for its arc leaving the corridor, a landing up to 128 u higher or lower, or a landing at half its
//      speed or more takes off at once when the landing is safe (a wait ends the chain in people's terms)
// 2048 = per-player soft chains (v74ex): bits 32, 64 and 1024 apply to a chain only with the player's chance, drawn at the chain's
//      start: 0.5 + (fast factor - bot_sjx_softc) / bot_sjx_softw, clipped to 0.05..0.95, where the fast factor is the persona's
//      bot_clone_x 32 factor (the player's 330+ u/s share over their bot's; 1.67..2.5 over the roster, median 2.16). Round 1 showed the
//      soft rules for every chain move the hop features' bias to people's but flatten the per-player order (speed rho 0.72 -> 0.35)
// 4096 = with 2048: the chance is the table's own "s <row> <chance>" line for the player (people's chain continuation, ranked over
//      the players into 0.1..0.9) instead of the fast factor; personas without one keep the fast-factor chance
// 8192 = with 256: the drawn chain's peak only lifts the executor's 480 u/s rule (long chains of fast players go past it); the chain
//      is not held under a lower draw (round 1: the hold took the bots' time at 400+ u/s from 0.091 to 0.064)
// 16384 = the soft rules (32, 64, 1024) only out of contact: no enemy seen or shot at in the last 2 s (round 2: the soft lines cost
//      M4 hits, 0.004-0.012, and chains reached contact more often)
// 512 = fight crouch after the first-sight turn (v74ex): bit 8's crouch process starts only bot_sjx_fdelay s (default 1) after the bot's
//      sight of enemies began (after 1 s with none in view), so the first-sight turn runs standing as without bit 8
// 128 = an SJC console line at every chain's end (with bits 1 and 2 off it logs the bot's own chains); v74ex: "SJC frame client row hops
//      drawn start_speed peak drawn_top end_speed mean_speed x0 y0 z0 x y z vel_yaw since_sight see_enemies engaged plan_stop plan_len
//      ldz lsp maxdev | why" (ldz / lsp / maxdev: the last takeoff prediction's landing height, landing speed and track deviation)
// bot_sjx_file: the table (text): "SJX1 rows", then per row "r <row> <32 peak quantiles> <9 shares of 2..10 hops>" and
//   "j <row> <n> <hops peak> x n" (bit 256), "a <row> <single-jump gain u/s>", "f <row> <in-view crouch share under 100 u/s> <at 100 u/s or more> <mean crouch run, samples>", then
//   "p <persona id> <row>" lines (ids only)

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../g_local.h"
#include "botlib.h"

#define SJX_NQ 32
#define SJX_NH 9
#define SJX_MAXR 256
#define SJX_MAXP 256

static cvar_t *bot_sjx, *bot_sjx_file, *bot_sjx_spread, *bot_sjx_hopgm, *bot_sjx_fastgm, *bot_sjx_fduck, *bot_sjx_fdelay, *bot_sjx_softc, *bot_sjx_softw, *bot_sjx_fmove;
static char sjx_path[MAX_OSPATH];
static qboolean sjx_read;
static float sjx_peak[SJX_MAXR][SJX_NQ], sjx_hops[SJX_MAXR][SJX_NH];
static qboolean sjx_have[SJX_MAXR];
static float sjx_gain[SJX_MAXR];
#define SJX_NJ 64
static float sjx_jh[SJX_MAXR][SJX_NJ], sjx_jp[SJX_MAXR][SJX_NJ];	// bit 256: the player's chains (hops, peak)
static int sjx_nj[SJX_MAXR];
static float sjx_sc[SJX_MAXR];	// bit 4096: the player's soft-chain chance (< 0 = none)	// bit 16: the player's single-jump gain (u/s; 0 = none)
static struct { float start; int air; } sjx_as[MAX_CLIENTS + 1];
SEAT_STATE(sjx_as, 0)
static float sjx_fd[SJX_MAXR][3];	// bit 8: in-view crouch share slow / moving, mean run (samples); share < 0 = none
static struct { int crouch; int frame; int seen; int onset; } sjx_cs[MAX_CLIENTS + 1];
SEAT_STATE(sjx_cs, 0)
static int sjx_pers[SJX_MAXP + 1];
static int sjx_c[8];	// chains drawn, peak holds (frames), hop counts drawn, no row, crouch frames added, in-view frames, air strafe / hold frames

int BOTLIB_SjxBits(void)
{
	if (!bot_sjx)
	{
		bot_sjx = gi.cvar("bot_sjx", "0", 0);
		bot_sjx_file = gi.cvar("bot_sjx_file", "", 0);
		bot_sjx_spread = gi.cvar("bot_sjx_spread", "1", 0);
		bot_sjx_hopgm = gi.cvar("bot_sjx_hopgm", "1.88", 0);
		bot_sjx_fastgm = gi.cvar("bot_sjx_fastgm", "2.16", 0);
		bot_sjx_fduck = gi.cvar("bot_sjx_fduck", "1", 0);
		bot_sjx_fdelay = gi.cvar("bot_sjx_fdelay", "1", 0);
		bot_sjx_softc = gi.cvar("bot_sjx_softc", "2.16", 0);
		bot_sjx_softw = gi.cvar("bot_sjx_softw", "0.8", 0);
		bot_sjx_fmove = gi.cvar("bot_sjx_fmove", "1", 0);	// v74ex: scales bit 8's crouch share at 100+ u/s (0 = crouch only when near still)
	}
	return (int)bot_sjx->value;
}

static void sjx_load(void)
{
	if (sjx_read && !strcmp(sjx_path, bot_sjx_file->string))
		return;
	sjx_read = true;
	Q_strlcpy(sjx_path, bot_sjx_file->string, sizeof(sjx_path));
	memset(sjx_have, 0, sizeof(sjx_have));
	memset(sjx_nj, 0, sizeof(sjx_nj));
	for (int i = 0; i < SJX_MAXR; i++)
		sjx_sc[i] = -1.f;
	for (int i = 0; i < SJX_MAXR; i++)
	{
		sjx_fd[i][0] = -1.f;
		sjx_gain[i] = 0.f;
	}
	for (int i = 0; i <= SJX_MAXP; i++)
		sjx_pers[i] = -1;
	if (!sjx_path[0])
		return;
	FILE *f = fopen(sjx_path, "r");
	if (!f)
	{
		gi.dprintf("SJX: can't open %s\n", sjx_path);
		return;
	}
	char tag[32], id[64];
	int rows, nr = 0, np = 0;
	if (fscanf(f, "%31s %d", tag, &rows) != 2 || strcmp(tag, "SJX1"))
	{
		gi.dprintf("SJX: %s: wrong layout\n", sjx_path);
		fclose(f);
		return;
	}
	while (fscanf(f, "%31s", tag) == 1)
	{
		if (!strcmp(tag, "r"))
		{
			int r, ok = fscanf(f, "%d", &r) == 1 && r >= 0 && r < SJX_MAXR;
			float q[SJX_NQ], h[SJX_NH];
			for (int k = 0; k < SJX_NQ && ok; k++)
				ok = fscanf(f, "%f", &q[k]) == 1;
			for (int k = 0; k < SJX_NH && ok; k++)
				ok = fscanf(f, "%f", &h[k]) == 1;
			if (!ok)
				break;
			memcpy(sjx_peak[r], q, sizeof(q));
			memcpy(sjx_hops[r], h, sizeof(h));
			sjx_have[r] = true;
			nr++;
		}
		else if (!strcmp(tag, "j"))
		{
			int r, n;
			if (fscanf(f, "%d %d", &r, &n) != 2 || n < 0 || n > SJX_NJ)
				break;
			int ok = 1;
			float hh[SJX_NJ], pp[SJX_NJ];
			for (int k = 0; k < n && ok; k++)
				ok = fscanf(f, "%f %f", &hh[k], &pp[k]) == 2;
			if (!ok)
				break;
			if (r >= 0 && r < SJX_MAXR)
			{
				memcpy(sjx_jh[r], hh, sizeof(float) * n);
				memcpy(sjx_jp[r], pp, sizeof(float) * n);
				sjx_nj[r] = n;
			}
		}
		else if (!strcmp(tag, "s"))
		{
			int r;
			float c;
			if (fscanf(f, "%d %f", &r, &c) != 2)
				break;
			if (r >= 0 && r < SJX_MAXR)
				sjx_sc[r] = Q_clipf(c, 0.f, 1.f);
		}
		else if (!strcmp(tag, "a"))
		{
			int r;
			float g;
			if (fscanf(f, "%d %f", &r, &g) != 2)
				break;
			if (r >= 0 && r < SJX_MAXR)
				sjx_gain[r] = g;
		}
		else if (!strcmp(tag, "f"))
		{
			int r;
			float a, b, c;
			if (fscanf(f, "%d %f %f %f", &r, &a, &b, &c) != 4)
				break;
			if (r >= 0 && r < SJX_MAXR)
			{
				sjx_fd[r][0] = a;
				sjx_fd[r][1] = b;
				sjx_fd[r][2] = c;
			}
		}
		else if (!strcmp(tag, "p"))
		{
			int r;
			if (fscanf(f, "%63s %d", id, &r) != 2)
				break;
			const int p = BOTLIB_PERSONA_Find(id);
			if (p > 0 && p <= SJX_MAXP && r >= 0 && r < SJX_MAXR)
			{
				sjx_pers[p] = r;
				np++;
			}
		}
		else
			break;
	}
	fclose(f);
	gi.dprintf("SJX: %s: %d rows, %d personas with their player\n", sjx_path, nr, np);
}

static int sjx_prow(edict_t *self)
{
	sjx_load();
	const int p = self->bot.skill.persona;
	return p > 0 && p <= SJX_MAXP ? sjx_pers[p] : -1;
}

static int sjx_row(edict_t *self)
{
	const int r = sjx_prow(self);
	return r >= 0 && sjx_have[r] ? r : -1;
}

// bit 2048: the chance that a chain takes the soft rules, from the persona's fast factor (0.5 when it has none)
float BOTLIB_SjxSoftChance(edict_t *self)
{
	if (BOTLIB_SjxBits() & 4096)
	{
		const int r = sjx_prow(self);
		if (r >= 0 && r < SJX_MAXR && sjx_sc[r] >= 0.f)
			return BOTLIB_AirfbSoft(self, sjx_sc[r]);
	}
	const float f = (BOTLIB_CloneXBits() & 32) ? BOTLIB_CloneXFast(self) : -1.f;
	if (f <= 0.f || f == 1.f || bot_sjx_softw->value <= 0.f)
		return BOTLIB_AirfbSoft(self, 0.5f);
	return BOTLIB_AirfbSoft(self, Q_clipf(0.5f + (f - bot_sjx_softc->value) / bot_sjx_softw->value, 0.05f, 0.95f));
}

// bit 4: a persona factor moved away from the roster's geometric mean (which = 0 hop, 1 fast)
float BOTLIB_SjxSpread(float x, int which)
{
	if (!(BOTLIB_SjxBits() & 4) || x <= 0.f)
		return x;
	const float gm = which ? bot_sjx_fastgm->value : bot_sjx_hopgm->value;
	if (gm <= 0.f)
		return x;
	const float y = gm * powf(x / gm, bot_sjx_spread->value);
	return which ? Q_clipf(y, 0.5f, 3.f) : Q_clipf(y, 0.2f, 4.f);
}

// bit 8: with an enemy in view, on the ground, out of a chain: the player's crouch process (adds to the bot's own crouch)
void BOTLIB_SjxCrouch(edict_t *self, usercmd_t *ucmd)
{
	if (!(BOTLIB_SjxBits() & 8))
		return;
	const int cl = (int)(self - g_edicts);
	if (cl <= 0 || cl > MAX_CLIENTS)
		return;
	if (self->bot.see_enemies && sjx_cs[cl].seen != level.framenum)
	{
		if (level.framenum - sjx_cs[cl].seen > HZ || level.framenum < sjx_cs[cl].seen)
			sjx_cs[cl].onset = level.framenum;
		sjx_cs[cl].seen = level.framenum;
	}
	const qboolean turning = (BOTLIB_SjxBits() & 512) && level.framenum - sjx_cs[cl].onset < (int)(bot_sjx_fdelay->value * HZ);
	const int r = sjx_prow(self);
	if (r < 0 || r >= SJX_MAXR || sjx_fd[r][0] < 0.f || !IS_ALIVE(self) || !self->bot.see_enemies || !self->groundentity ||
		self->bot.touching_ladder || self->waterlevel > 1 || BOTLIB_StrafeJumpActive(self) || ucmd->upmove > 0 || turning)
	{
		sjx_cs[cl].crouch = 0;
		return;
	}
	sjx_c[5]++;
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	const float share = Q_clipf(sjx_fd[r][sp < 100.f ? 0 : 1] * bot_sjx_fduck->value * (sp < 100.f ? 1.f : bot_sjx_fmove->value), 0.f, 0.9f),
		run = fmaxf(sjx_fd[r][2], 1.f);
	if (sjx_cs[cl].frame != level.framenum)
	{
		sjx_cs[cl].frame = level.framenum;
		if (sjx_cs[cl].crouch)
			sjx_cs[cl].crouch = random() >= 1.f / run;
		else
			sjx_cs[cl].crouch = random() < share / (1.f - share) / run;
	}
	if (sjx_cs[cl].crouch && ucmd->upmove >= 0)
	{
		ucmd->upmove = -SPEED_RUN;
		sjx_c[4]++;
	}
}

// At a chain's start: the drawn hop count (bit 2, else unchanged) and top speed (bit 1, else 0 = none)
void BOTLIB_SjxChain(edict_t *self, int *max_hops, float *peak)
{
	*peak = 0.f;
	const int bits = BOTLIB_SjxBits();
	if (!(bits & (3 | 256)))
		return;
	if (bits & 256)
	{
		const int r = sjx_prow(self);
		if (r < 0 || r >= SJX_MAXR || sjx_nj[r] <= 0)
		{
			sjx_c[3]++;
			return;
		}
		sjx_c[0]++;
		int u = (int)(random() * sjx_nj[r]);
		if (u >= sjx_nj[r])
			u = sjx_nj[r] - 1;
		*max_hops = (int)Q_clipf(sjx_jh[r][u], 2.f, 10.f);
		*peak = sjx_jp[r][u];
		sjx_c[2]++;
		return;
	}
	const int r = sjx_row(self);
	if (r < 0)
	{
		sjx_c[3]++;
		return;
	}
	sjx_c[0]++;
	if (bits & 1)
	{
		int u = (int)(random() * SJX_NQ);
		if (u >= SJX_NQ)
			u = SJX_NQ - 1;
		*peak = sjx_peak[r][u];
	}
	if (bits & 2)
	{
		float u = random(), s = 0.f;
		int k = 0;
		for (; k < SJX_NH - 1; k++)
			if ((s += sjx_hops[r][k]) >= u)
				break;
		*max_hops = 2 + k;
		sjx_c[2]++;
	}
}

// In the air above the chain's top speed: the wish that turns toward the path without gaining speed. Pmove's air step adds
// 30 u/s along the wish (accelerate 1 x 300 x 0.1 s) while the velocity's part along it stays under 300: at 90 + asin(15 / speed)
// deg off the velocity the speed stays. Straight on (no gain at all past 300 u/s) when the path is within 2 deg.
float BOTLIB_SjxHoldYaw(float vel_yaw, float err, float speed)
{
	sjx_c[1]++;
	if (fabsf(err) < 2.f || speed < 300.f)
		return vel_yaw;
	const float w = 90.f + RAD2DEG(asinf(fminf(15.f / speed, 1.f)));
	return vel_yaw + (err >= 0.f ? w : -w);
}

// bit 16: air strafe outside chains, toward the command's own wish, up to the player's single-jump gain
void BOTLIB_SjxAir(edict_t *self, usercmd_t *ucmd)
{
	if (!(BOTLIB_SjxBits() & 16))
		return;
	const int cl = (int)(self - g_edicts);
	if (cl <= 0 || cl > MAX_CLIENTS)
		return;
	if (self->groundentity || !IS_ALIVE(self) || self->waterlevel > 0 || self->bot.touching_ladder)
	{
		sjx_as[cl].air = 0;
		return;
	}
	const float sp = sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
	if (!sjx_as[cl].air)
	{
		sjx_as[cl].air = 1;
		sjx_as[cl].start = sp;
	}
	const int r = sjx_prow(self);
	if (r < 0 || r >= SJX_MAXR || sjx_gain[r] <= 0.f || BOTLIB_StrafeJumpActive(self) || sp < 150.f)
		return;
	const float fm = ucmd->forwardmove, sm = ucmd->sidemove;
	if (fm * fm + sm * sm < 100.f * 100.f)
		return;
	const short *delta = self->client->ps.pmove.delta_angles;
	const float vyaw = SHORT2ANGLE(ucmd->angles[YAW] + delta[YAW]);
	float vpitch = SHORT2ANGLE(ucmd->angles[PITCH] + delta[PITCH]);
	if (vpitch > 180.f)
		vpitch -= 360.f;
	const float cp = cosf(DEG2RAD(vpitch / 3.f));	// pmove flies on pitch / 3
	if (cp < 0.5f)
		return;
	// the command's own wish direction (forward / side against the view), and the velocity's heading
	const float fx = cosf(DEG2RAD(vyaw)), fy = sinf(DEG2RAD(vyaw));
	const float wx = fm * cp * fx + sm * fy, wy = fm * cp * fy - sm * fx;
	const float dyaw = RAD2DEG(atan2f(wy, wx)), h = RAD2DEG(atan2f(self->velocity[1], self->velocity[0]));
	const float err = anglemod(dyaw - h + 180.f) - 180.f;
	float wyaw;
	if (sp >= sjx_as[cl].start + sjx_gain[r])
		wyaw = BOTLIB_SjxHoldYaw(h, err, sp);
	else
	{
		// the gain angle (botlib_predict's sj_wish_yaw): one 30 u/s step of headroom, turned to the side of the wish
		const float step = 300.f / HZ, th = sp > 300.f - step ? RAD2DEG(acosf((300.f - step) / sp)) : 0.f;
		const float w = fmaxf(th, fminf(fabsf(err), 70.f));
		wyaw = h + (err >= 0.f ? w : -w);
	}
	const float ax = cosf(DEG2RAD(wyaw)), ay = sinf(DEG2RAD(wyaw));
	ucmd->forwardmove = (short)(SPEED_RUN * (ax * fx + ay * fy) / cp);
	ucmd->sidemove = (short)(SPEED_RUN * (ax * fy - ay * fx));
	sjx_c[6]++;
}

void BOTLIB_SjxStats(void)
{
	static int next;
	if (!BOTLIB_SjxBits() || level.framenum < next)
		return;
	next = level.framenum + 60 * HZ;
	gi.dprintf("SJX chains %d, held frames %d, hop counts %d, no row %d, crouch added %d of %d in-view frames, air strafe %d\n", sjx_c[0], sjx_c[1], sjx_c[2],
		sjx_c[3], sjx_c[4], sjx_c[5], sjx_c[6]);
	memset(sjx_c, 0, sizeof(sjx_c));
}

// extra: mean speed, x0 y0 z0, since sight (s), plan stop, plan length, ldz, lsp, maxdev
void BOTLIB_SjxEnd(edict_t *self, int hops, int max_hops, float start, float peak, float pcap, const char *why, const float *extra)
{
	if (!(BOTLIB_SjxBits() & 128))
		return;
	const float *v = self->velocity, *o = self->s.origin;
	gi.dprintf("SJC %d %d %d %d %d %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.1f %d %d %.0f %.0f %.0f %.0f %.0f | %s\n", level.framenum,
		(int)(self - g_edicts), sjx_row(self), hops, max_hops, start, peak, pcap, sqrtf(v[0] * v[0] + v[1] * v[1]), extra[0], extra[1], extra[2],
		extra[3], o[0], o[1], o[2], RAD2DEG(atan2f(v[1], v[0])), extra[4], self->bot.see_enemies ? 1 : 0, self->bot.aim.engaged ? 1 : 0,
		extra[5], extra[6], extra[7], extra[8], extra[9], why);
}
