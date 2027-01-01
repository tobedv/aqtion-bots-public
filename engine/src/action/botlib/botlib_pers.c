// botlib_pers.c -- bot_pers (bits, default 0 = off, plays as v5.1): the v5.1 layers draw from the bot's own player instead of
// people's population (v5.2; v52pers). V5.1's fire, cover and push layers draw every bot's timing from one table
// of people, so its clone score sits at chance in those groups. Here each draw comes from the persona's player: their own
// counts plus 10-20 counts of their rating band's (the file's builder), so the band's level, and strength by rating, stay
// people's, and a player with few samples plays as the band.
//
//  1 = visible bursts (M4, MP5): a burst's length in rounds is drawn from the player's by range (under 500 u, 500-1000, beyond)
//      and the trigger stays down until it is spent while the enemy is near the line (sticky cone + 10 deg; timed by the clock the
//      bursts came out 6 fired frames against people's 10), then stays up for a gap drawn from
//      theirs. A burst ends early on a covered target, a lost sight, a reload or a mate in the line
//  2 = the first shot after a sighting (spray guns): the reaction gate moves by the player's mean time to the first shot (of the
//      sightings they fired on within 2 s) less their band's, by range, at most 0.3 s either way. A drawn absolute time stacked
//      on the bot's own perception lag: first shots within 0.5 s fell 0.40 -> 0.15 (people 0.48) in 18 matches
//  4 = blind fire: the corner burst after a loss runs the player's own time past it; belief bursts start at the player's rate
//      (their share of belief and pre-fire shots against the band's) and last the player's blind-burst length
//  8 = cover habits: the leave time (bot_cover 128: of contacts of 1 s+), the dwell out of the line, the same-edge share of
//      re-peeks and the side step's size are drawn from the player's
//  16 = reloads: a spray gun's quiet top-up (v5.1: under 30% of the magazine) waits for the player's own share of it: the
//       player's mean rounds left at a top-up against their band's (rlm). A drawn limit instead (top-up only with no more left
//       than a draw from the player's, out of sight 0.5 s) took bots' rounds left at a reload 1.4 -> 0.6 (people 3.2) and dry
//       reloads 0.64 -> 0.82 in 36 matches. A reload held for cover is let go at the player's own in-line share
//  32 = bandages: the wait from the last hit is drawn from the player's (each hit draws afresh), the omniscient 1024 u rule
//       becomes 1.5 s without an enemy seen; a bandage held for cover is let go at the player's in-line share
//  64 = pushes out of holds (bot_react 4): the player's own rate by the alive difference (behind, even, ahead) and after a mate's
//       death, in place of bot_react 8's one multiplier
//  128 = with 1: a burst whose drawn length is spent ends without the gap, so it is only ever held longer than v5.1 holds it.
//        The gap cut bursts short (6.1 fired frames against v5.1's 7.6, people 10.3), M4 hits per shot rose 0.147 -> 0.153 and
//        the K-D slope by rating fell +0.047 -> +0.009 in 18 matches
//  256 = with 1, in place of 128 (v64fit): the drawn length is what comes out. The trigger stays down through the gate's soft
//        let-gos (off-cone within bot_pers_bindcone deg past its cone, recoil, unsettled, the long-range burst hold) until the
//        drawn length (x bot_pers_burstk) is spent, then stays up for the player's pause (their gap draw, 2 frames at 10 Hz at
//        least, so the burst reads as ended); the gate may fire again after it. A lost sight, a new enemy, cover, a reload or
//        dry gun end the burst and clear the pause, so the first shot at a sighting is the gate's alone. With 128 a spent draw
//        handed the trigger back to the gate, whose own run then set the length (realized ai_burst rho 0.14 against the
//        table's 0.78)
//  512 = with 1, in place of 128 and 256 (v72lt): the player's draw owns the run and the pause, per weapon class (M4: burst0..2 and
//        gap; MP5: mburst0..2 and mgap, the M4 rows where the file has none). As 256, the gate's first ok starts a burst (the first
//        shot at a sighting stays the gate's), the trigger stays down through its soft let-gos until the drawn length (x
//        bot_pers_burstk) is spent, then up for the player's pause (x bot_pers_gapk). Unlike 256 a new enemy does not end the
//        burst (the spray swings on, as a person's does), and a sighting after 2+ frames without one starts afresh. With 256 a
//        lost sight or a new enemy ended 72% of bursts before the draw was spent: realized bursts 5.7 fired frames against
//        people's 8.9, because the table holds people's whole runs (the part past a loss included) and the game cut them again.
//        The gate's hard let-gos stay hard: no enemy, the reaction, no aim command, a covered target, off-cone past the bind
//        cone; a reload, a dry gun, a weapon change, a bandage or water end the burst
//  bot_pers_pvk (512): each draw is scaled by (the player's mean / the file's mean)^(pvk-1), length and pause apart: the game
//        truncates bursts (a bot loses sight after about 4 rounds), which shrinks the players' differences; 1 = off
//  2048 = with 512: the player's pause is still the fight to the move layers (bot_fightmove's in-view rule hands the move back to
//        the model whenever the trigger is up, so each pause ran the bot in the open: exposed 2 s+ +0.9..+1.6 points on 512 lines)
//  1024 = with 512: a burst going at the loss runs on for the rest of its drawn length (in place of the trail draw) through
//        the corner burst's own checks (the rounds floor, a mate in the line, a wall in the face, the cone); a spent burst or
//        a pause at the loss has no run past it. Most bursts end at a kill, not a loss: the dead enemy skips the run, so kills
//        still cut the draw short
//  bot_pers_lanek: bot_route 1's shrink of a persona's lane rates to the lane share, in rounds (v5.1: 8); the joint draw
//        (bot_route 256) reads the same K and U (line J: lanek 2)
//  bot_pers_laneu: the weight of a persona's lane habit in the team's bot-to-lane matching, u a unit of the log rate (v5.1: 200).
//        The team's drawn lanes go to the bots by the least way to their first waypoints, so a habit-drawn lane mostly went to
//        a mate: with lanek 2 the opening still named its player at chance (top-1 0.024, chance 0.016; people 0.48)
//
// <bot_pers_file>: "<persona id> <key> <numbers>" (pers_build.py, ids only); CDFs over each key's bins:
//  burst0..2  M4 visible bursts at under 500 / 500-1000 / 1000+ u, fired frames (10 Hz) 1,2,3,4,5-6,7-9,10-14,15-20,21+
//  burstb     M4 bursts with no enemy in view, same bins
//  gap        frames between two bursts with the enemy in view throughout, 0..19
//  sight0..2  first shot after a sighting, frames 0..19, by range as burst (kept for the record, not read)
//  sightd     the player's mean first-shot frame (sightings fired on within 2 s) less the band's, s, by range as burst
//  blindm     belief and pre-fire shots' share of shots against the band's (a multiplier)
//  trail      frames a burst going at the loss runs on past it, 1..20
//  leave      contact frames before a fired-in contact ends out of the line, alive, 1..40; leavel the same for 10..40
//  dwell      frames out of the line before the next one, 1..29
//  repeek     same-edge share (next line within 64 u of the leave), then the CDF of 64..544 u in 32 u bins
//  rlline     the player's in-line share of reload starts, the band's; bdline the same for bandages
//  rlleft0..2 rounds left at a reload start, 0..30: M4, MP5, sniper (kept for the record, not read)
//  rlm        mean rounds left at a top-up, the player's against the band's: M4, MP5
//  bddelay    bandage start after the last hit of 3+ hp, 0.5 s bins 0..40
//  push       push rate multipliers: behind/even/ahead x (other, a mate died in the last 3 s)
#include "../g_local.h"
#include "botlib.h"

#define PS_MAX 256
#define PS_BURST	1
#define PS_FIRST	2
#define PS_BLIND	4
#define PS_COVER	8
#define PS_RELOAD	16
#define PS_BANDAGE	32
#define PS_PUSH		64
#define PS_NOCUT	128
#define PS_BIND		256
#define PS_OWN		512
#define PS_OWNRUN	1024
#define PS_PAUSEFIGHT	2048

static cvar_t *bot_pers, *bot_pers_file, *bot_pers_lanek, *bot_pers_laneu, *bot_pers_burstk, *bot_pers_bindcone, *bot_pers_gapk, *bot_pers_pvk;

int BOTLIB_PersBits(void)
{
	if (!bot_pers)
	{
		bot_pers = gi.cvar("bot_pers", "0", 0);
		bot_pers_file = gi.cvar("bot_pers_file", "", 0);
		bot_pers_lanek = gi.cvar("bot_pers_lanek", "8", 0);
		bot_pers_laneu = gi.cvar("bot_pers_laneu", "200", 0);
		bot_pers_burstk = gi.cvar("bot_pers_burstk", "1", 0);	// bit 256: the scale on the drawn burst length
		bot_pers_bindcone = gi.cvar("bot_pers_bindcone", "10", 0);	// bit 256: deg past the gate's cone the burst holds through
		bot_pers_gapk = gi.cvar("bot_pers_gapk", "1", 0);	// bit 512: the scale on the drawn pause
		bot_pers_pvk = gi.cvar("bot_pers_pvk", "1", 0);	// bit 512: the gain on each player's mean length and pause against the file's mean
	}
	return (int)bot_pers->value;
}

float BOTLIB_PersLaneU(void)
{
	BOTLIB_PersBits();
	return bot_pers_laneu->value > 0.f ? bot_pers_laneu->value : 200.f;
}

float BOTLIB_PersLaneK(void)
{
	BOTLIB_PersBits();
	return bot_pers_lanek->value > 0.f ? bot_pers_lanek->value : 8.f;
}

typedef struct
{
	qboolean have;
	float burst[4][9], gap[20], sight[3][20], sightd[3], blindm, trail[20], leave[40], leavel[31], dwell[29], repeek_same, repeek[15];
	float rlline[2], bdline[2], rlleft[3][31], rlm[2], bddelay[41], push[3][2];
	float mburst[3][9], mgap[20];	// bit 512: MP5 bursts by range and pause (0 = not in the file: the M4 rows)
	float own_mean[2][3], own_gmean[2];	// bit 512: the draws' means (rounds, frames at 10 Hz) by weapon class and range
} pers_t;
static float ps_own_pop[2][3], ps_own_gpop[2];	// bit 512: their means over the file's personas
static pers_t ps[PS_MAX + 1];
static qboolean ps_read;
static char ps_path[MAX_OSPATH];

static const struct { const char* key; size_t off; int n; } ps_keys[] = {
	{ "burst0", offsetof(pers_t, burst[0]), 9 }, { "burst1", offsetof(pers_t, burst[1]), 9 }, { "burst2", offsetof(pers_t, burst[2]), 9 },
	{ "burstb", offsetof(pers_t, burst[3]), 9 }, { "gap", offsetof(pers_t, gap), 20 },
	{ "sight0", offsetof(pers_t, sight[0]), 20 }, { "sight1", offsetof(pers_t, sight[1]), 20 }, { "sight2", offsetof(pers_t, sight[2]), 20 },
	{ "sightd", offsetof(pers_t, sightd), 3 }, { "blindm", offsetof(pers_t, blindm), 1 }, { "trail", offsetof(pers_t, trail), 20 }, { "leave", offsetof(pers_t, leave), 40 },
	{ "leavel", offsetof(pers_t, leavel), 31 }, { "dwell", offsetof(pers_t, dwell), 29 }, { "repeek", offsetof(pers_t, repeek_same), 16 },
	{ "rlline", offsetof(pers_t, rlline), 2 }, { "bdline", offsetof(pers_t, bdline), 2 },
	{ "rlleft0", offsetof(pers_t, rlleft[0]), 31 }, { "rlleft1", offsetof(pers_t, rlleft[1]), 31 }, { "rlleft2", offsetof(pers_t, rlleft[2]), 31 },
	{ "rlm", offsetof(pers_t, rlm), 2 }, { "bddelay", offsetof(pers_t, bddelay), 41 }, { "push", offsetof(pers_t, push), 6 },
	{ "mburst0", offsetof(pers_t, mburst[0]), 9 }, { "mburst1", offsetof(pers_t, mburst[1]), 9 }, { "mburst2", offsetof(pers_t, mburst[2]), 9 },
	{ "mgap", offsetof(pers_t, mgap), 20 },
};

static const float burst_lo[9] = { 1, 2, 3, 4, 5, 7, 10, 15, 21 }, burst_w[9] = { 1, 1, 1, 1, 2, 3, 5, 6, 10 };

static float ps_cdf_mean(const float* c, int n, const float* lo, const float* w)
{
	float m = 0.f, prev = 0.f;
	for (int i = 0; i < n; i++)
	{
		m += (c[i] - prev) * (lo ? lo[i] + 0.5f * w[i] : (i < 2 ? 2.f : (float)i));
		prev = c[i];
	}
	return m;
}

// bit 512: each persona's mean drawn length and pause, and the file's means, for bot_pers_pvk
static void ps_own_means(void)
{
	int n = 0;
	memset(ps_own_pop, 0, sizeof(ps_own_pop));
	memset(ps_own_gpop, 0, sizeof(ps_own_gpop));
	for (int p = 1; p <= PS_MAX; p++)
	{
		pers_t* q = &ps[p];
		if (!q->have || q->burst[0][8] < 0.5f)
			continue;
		for (int wc = 0; wc < 2; wc++)
		{
			for (int b = 0; b < 3; b++)
			{
				const float* c = wc == 1 && q->mburst[b][8] > 0.5f ? q->mburst[b] : q->burst[b];
				q->own_mean[wc][b] = ps_cdf_mean(c, 9, burst_lo, burst_w);
				ps_own_pop[wc][b] += q->own_mean[wc][b];
			}
			q->own_gmean[wc] = ps_cdf_mean(wc == 1 && q->mgap[19] > 0.5f ? q->mgap : q->gap, 20, NULL, NULL);
			ps_own_gpop[wc] += q->own_gmean[wc];
		}
		n++;
	}
	for (int wc = 0; wc < 2 && n; wc++)
	{
		for (int b = 0; b < 3; b++)
			ps_own_pop[wc][b] /= n;
		ps_own_gpop[wc] /= n;
	}
	gi.dprintf("BOTPERS own means over %d personas: M4 %.1f %.1f %.1f rounds, pause %.1f frames | MP5 %.1f %.1f %.1f, pause %.1f\n", n,
		ps_own_pop[0][0], ps_own_pop[0][1], ps_own_pop[0][2], ps_own_gpop[0], ps_own_pop[1][0], ps_own_pop[1][1], ps_own_pop[1][2], ps_own_gpop[1]);
}

static void ps_load(void)
{
	ps_read = true;
	memset(ps, 0, sizeof(ps));
	Q_strlcpy(ps_path, bot_pers_file->string, sizeof(ps_path));
	if (!ps_path[0])
		return;
	FILE* f = fopen(ps_path, "r");
	if (!f)
	{
		gi.dprintf("BOTPERS: can't open %s\n", ps_path);
		return;
	}
	char line[1024], id[64], key[32];
	int rows = 0, bad = 0;
	while (fgets(line, sizeof(line), f))
	{
		int used = 0;
		if (line[0] == '#' || sscanf(line, "%63s %31s%n", id, key, &used) != 2)
			continue;
		const int p = BOTLIB_PERSONA_Find(id);
		int k = -1;
		for (int i = 0; i < (int)(sizeof(ps_keys) / sizeof(ps_keys[0])); i++)
			if (!strcmp(ps_keys[i].key, key))
				k = i;
		if (p <= 0 || p > PS_MAX || k < 0)
		{
			bad++;
			continue;
		}
		float v[64];
		int n = 0, u;
		const char* s = line + used;
		while (n < ps_keys[k].n && sscanf(s, "%f%n", &v[n], &u) == 1)
		{
			s += u;
			n++;
		}
		if (n != ps_keys[k].n)
		{
			bad++;
			continue;
		}
		memcpy((char*)&ps[p] + ps_keys[k].off, v, sizeof(float) * n);
		ps[p].have = true;
		rows++;
	}
	fclose(f);
	gi.dprintf("BOTPERS: %d rows from %s (%d skipped)\n", rows, ps_path, bad);
	ps_own_means();
}

static const pers_t* ps_of(const edict_t* self, int bit)
{
	if (!(BOTLIB_PersBits() & bit) || !self->client || !self->is_bot)
		return NULL;
	if (!ps_read || strcmp(ps_path, bot_pers_file->string))
		ps_load();
	const int p = self->bot.skill.persona;
	return p > 0 && p <= PS_MAX && ps[p].have ? &ps[p] : NULL;
}

// a bin drawn from a CDF of n bins, with the place inside it (0..1) in *frac
static int ps_bin(const float* c, int n, float* frac)
{
	const float u = random();
	int i = 0;
	while (i < n - 1 && u > c[i])
		i++;
	const float lo = i ? c[i - 1] : 0.f, w = c[i] - lo;
	if (frac)
		*frac = w > 1e-6f ? (u - lo) / w : 0.5f;
	return i;
}

static float ps_burst_len(const pers_t* p, int band)
{
	float fr;
	const int i = ps_bin(p->burst[band], 9, &fr);
	return (burst_lo[i] + fr * burst_w[i]) * 0.1f;	// s
}

static int ps_band(float dist)
{
	return dist < 500.f ? 0 : dist < 1000.f ? 1 : 2;
}

// per-bot state
static struct
{
	int burst_start, burst_rds, burst_len, gap_until;	// burst_start 0 = no burst of this bit's; rounds at its start, its length
	const edict_t* burst_enemy;				// bit 256: the enemy of the burst and pause
	int own_w, own_call;					// bit 512: the burst's weapon class (0 M4, 1 MP5), the last frame the trigger was asked in sight
	int bd_hp;								// bit 32: health at the last hit seen
	int let_until[2], let_on[2];			// bits 16/32: one in-line draw per hold, kept 3 s
	// counters, per match
} pb[MAX_CLIENTS + 1];
SEAT_STATE(pb, 0)
static struct { unsigned long bind_full, bind_cut, bind_rds, bind_len, bind_held; } pbs;	// bit 256 counters
static struct { unsigned long n[2], full, cut_rl, cut_hard, cut_wpn, held, swing, rds, len, gaps, gapfr, runs, runrds, runspent, fresh; } pos;	// bit 512
static struct { unsigned long bursts, extended, cut, gaps, firsts, trails, beliefs, leaves, dwells, rl_draws, rl_topups, rl_let, bd_draws, bd_let; } pst;
static int pst_next;

static int pb_idx(const edict_t* self)
{
	const int i = (int)(self - g_edicts);
	return i > 0 && i <= MAX_CLIENTS ? i : 0;
}

static void ps_stats(void)
{
	if (!BOTLIB_PersBits() || level.framenum < pst_next)
		return;
	pst_next = level.framenum + 60 * HZ;
	gi.dprintf("BOTPERS cum bits %d: bursts %lu extended %lu cut %lu gaps %lu | first-shot shifts %lu | trail draws %lu belief draws %lu | "
		"leave draws %lu dwell draws %lu | reload draws %lu top-ups %lu let %lu | bandage draws %lu let %lu\n", BOTLIB_PersBits(), pst.bursts, pst.extended,
		pst.cut, pst.gaps, pst.firsts, pst.trails, pst.beliefs, pst.leaves, pst.dwells, pst.rl_draws, pst.rl_topups, pst.rl_let, pst.bd_draws, pst.bd_let);
	if (BOTLIB_PersBits() & PS_BIND)
		gi.dprintf("BOTPERS bind cum: bursts spent %lu cut %lu | rounds %lu drawn %lu | held frames %lu\n", pbs.bind_full, pbs.bind_cut, pbs.bind_rds,
			pbs.bind_len, pbs.bind_held);
	if (BOTLIB_PersBits() & PS_OWN)
		gi.dprintf("BOTPERS own cum: bursts m4 %lu mp5 %lu | spent %lu cut reload/dry %lu hard %lu weapon %lu | held frames %lu swings %lu | "
			"rounds %lu drawn %lu | pauses %lu frames %lu | runs past a loss %lu rounds %lu none (spent) %lu | fresh sightings %lu\n",
			pos.n[0], pos.n[1], pos.full, pos.cut_rl, pos.cut_hard, pos.cut_wpn, pos.held, pos.swing, pos.rds, pos.len, pos.gaps, pos.gapfr,
			pos.runs, pos.runrds, pos.runspent, pos.fresh);
}

// bit 256: a burst ends at its drawn length and the player's pause follows; cut only by what ends a person's burst too
static void ps_bind_end(int i, qboolean full)
{
	if (!pb[i].burst_start)
		return;
	if (full)
		pbs.bind_full++;
	else
		pbs.bind_cut++;
	pb[i].burst_start = 0;
}

static qboolean ps_bind(edict_t* self, const pers_t* p, int i, qboolean gun, qboolean r, const char** why, float off, float half_width)
{
	const int now = level.framenum;
	if (!gun || !self->bot.see_enemies || !self->enemy || self->client->bandaging || self->waterlevel > 1 || self->enemy != pb[i].burst_enemy)
	{
		// no burst of this enemy's under way: the pause goes with it, a first shot is the gate's alone
		ps_bind_end(i, false);
		pb[i].gap_until = 0;
		pb[i].burst_enemy = gun && self->bot.see_enemies ? self->enemy : NULL;
		if (!gun || !self->bot.see_enemies || !self->enemy || self->client->bandaging || self->waterlevel > 1)
			return r;
	}
	if (now < pb[i].gap_until)
	{
		*why = "pers-gap";
		return false;
	}
	gitem_t* w = self->client->weapon;
	const int rds = w == FindItemByNum(M4_NUM) ? self->client->m4_rds : self->client->mp5_rds;
	if (!pb[i].burst_start)
	{
		if (!r)
			return r;
		pb[i].burst_start = now;
		pb[i].burst_rds = rds;
		const float k = bot_pers_burstk->value > 0.f ? bot_pers_burstk->value : 1.f;
		pb[i].burst_len = (int)(ps_burst_len(p, ps_band(self->bot.enemy_dist)) * 10.f * k + 0.5f);
		if (pb[i].burst_len < 1)
			pb[i].burst_len = 1;
		pst.bursts++;
		pbs.bind_len += pb[i].burst_len;
		return r;
	}
	if (rds > pb[i].burst_rds || rds <= 0)
	{
		pbs.bind_rds += pb[i].burst_rds - (rds > pb[i].burst_rds ? 0 : rds);
		ps_bind_end(i, false);
		return r;
	}
	if (pb[i].burst_rds - rds >= pb[i].burst_len)
	{
		pbs.bind_rds += pb[i].burst_rds - rds;
		ps_bind_end(i, true);
		float fr;
		const int g = ps_bin(p->gap, 20, &fr);
		pb[i].gap_until = now + (int)(((g < 2 ? 2 : g) + fr - 0.5f) * 0.1f * HZ + 0.5f);
		pst.gaps++;
		*why = "pers-gap";
		return false;
	}
	if (r)
		return r;
	if (*why && (!strcmp(*why, "recoil") || !strcmp(*why, "unsettled") || !strcmp(*why, "burst") ||
		(!strcmp(*why, "off-cone") && half_width > 0.f && off >= 0.f && off <= half_width + bot_pers_bindcone->value)))
	{
		pst.extended++;
		pbs.bind_held++;
		*why = "pers-burst";
		return true;
	}
	pbs.bind_rds += pb[i].burst_rds - rds;
	ps_bind_end(i, false);
	pst.cut++;
	return r;
}

// bit 512: the drawn burst and pause of the player, per weapon class
static int ps_wclass(const edict_t* self)
{
	const gitem_t* w = self->client->weapon;
	return w == FindItemByNum(M4_NUM) ? 0 : w == FindItemByNum(MP5_NUM) ? 1 : -1;
}

static int ps_rds(const edict_t* self, int wc)
{
	return wc ? self->client->mp5_rds : self->client->m4_rds;
}

// bot_pers_pvk: the player's mean against the file's, raised to pvk - 1 (1 = the draw as it is), at most 3x either way
static float ps_pvk(float own, float pop)
{
	const float g = bot_pers_pvk->value;
	if (g == 1.f || own <= 0.f || pop <= 0.f)
		return 1.f;
	const float s = powf(own / pop, g - 1.f);
	return s < 0.333f ? 0.333f : s > 3.f ? 3.f : s;
}

static int ps_own_len(const pers_t* p, int wc, int band)
{
	const float* c = wc == 1 && p->mburst[band][8] > 0.5f ? p->mburst[band] : p->burst[band];
	float fr;
	const int i = ps_bin(c, 9, &fr);
	const float k = (bot_pers_burstk->value > 0.f ? bot_pers_burstk->value : 1.f) * ps_pvk(p->own_mean[wc][band], ps_own_pop[wc][band]);
	const int n = (int)((burst_lo[i] + fr * burst_w[i]) * k + 0.5f);	// rounds: one a fired frame at 10 Hz
	return n < 1 ? 1 : n;
}

static int ps_own_gap(const pers_t* p, int wc)
{
	const float* c = wc == 1 && p->mgap[19] > 0.5f ? p->mgap : p->gap;
	float fr;
	const int g = ps_bin(c, 20, &fr);
	const float k = (bot_pers_gapk->value > 0.f ? bot_pers_gapk->value : 1.f) * ps_pvk(p->own_gmean[wc], ps_own_gpop[wc]);
	int n = (int)(((g < 2 ? 2 : g) + fr - 0.5f) * k * 0.1f * HZ + 0.5f);
	if (n < (int)(0.2f * HZ + 0.5f))
		n = (int)(0.2f * HZ + 0.5f);	// 2 frames at 10 Hz at least, so the run reads as ended
	return n;
}

static void ps_own_end(edict_t* self, int i, unsigned long* why)
{
	if (!pb[i].burst_start)
		return;
	const int rds = ps_rds(self, pb[i].own_w);
	if (rds <= pb[i].burst_rds)
		pos.rds += pb[i].burst_rds - rds;
	if (why)
		(*why)++;
	pb[i].burst_start = 0;
}

static qboolean ps_own(edict_t* self, const pers_t* p, int i, qboolean r, const char** why, float off, float half_width)
{
	const int now = level.framenum, wc = ps_wclass(self);
	if (pb[i].own_call && now - pb[i].own_call > (int)(0.2f * HZ + 0.5f))
	{
		// a fresh sighting (2+ frames at 10 Hz without one): the old burst and pause are over, the first shot is the gate's
		if (pb[i].burst_start || now < pb[i].gap_until)
			pos.fresh++;
		ps_own_end(self, i, NULL);
		pb[i].gap_until = 0;
	}
	pb[i].own_call = now;
	if (wc < 0 || (pb[i].burst_start && wc != pb[i].own_w))
	{
		ps_own_end(self, i, &pos.cut_wpn);
		pb[i].gap_until = 0;
		return r;
	}
	if (!self->bot.see_enemies || !self->enemy || self->client->bandaging || self->waterlevel > 1)
	{
		ps_own_end(self, i, &pos.cut_hard);
		pb[i].gap_until = 0;
		return r;
	}
	if (now < pb[i].gap_until)
	{
		*why = "pers-gap";
		return false;
	}
	const int rds = ps_rds(self, wc);
	if (!pb[i].burst_start)
	{
		if (!r)
			return r;
		pb[i].burst_start = now;
		pb[i].burst_rds = rds;
		pb[i].own_w = wc;
		pb[i].burst_enemy = self->enemy;
		pb[i].burst_len = ps_own_len(p, wc, ps_band(self->bot.enemy_dist));
		pos.n[wc]++;
		pos.len += pb[i].burst_len;
		return r;
	}
	if (rds > pb[i].burst_rds || rds <= 0)
	{
		ps_own_end(self, i, &pos.cut_rl);	// reloaded or dry
		return r;
	}
	if (self->enemy != pb[i].burst_enemy)
	{
		pb[i].burst_enemy = self->enemy;	// the spray swings on to the next enemy
		pos.swing++;
	}
	if (pb[i].burst_rds - rds >= pb[i].burst_len)
	{
		ps_own_end(self, i, &pos.full);
		const int g = ps_own_gap(p, wc);
		pb[i].gap_until = now + g;
		pos.gaps++;
		pos.gapfr += g;
		*why = "pers-gap";
		return false;
	}
	if (r)
		return r;
	if (*why && (!strcmp(*why, "recoil") || !strcmp(*why, "unsettled") || !strcmp(*why, "burst") ||
		(!strcmp(*why, "off-cone") && half_width > 0.f && off >= 0.f && off <= half_width + bot_pers_bindcone->value)))
	{
		pos.held++;
		*why = "pers-burst";
		return true;
	}
	ps_own_end(self, i, &pos.cut_hard);
	return r;
}

// bit 512 + 2048: true while the bot holds the trigger up for its player's pause between bursts
qboolean BOTLIB_PersPausing(edict_t* self)
{
	if ((BOTLIB_PersBits() & (PS_OWN | PS_PAUSEFIGHT)) != (PS_OWN | PS_PAUSEFIGHT))
		return false;
	const int i = pb_idx(self);
	return i && level.framenum < pb[i].gap_until && self->bot.see_enemies;
}

// bit 512 + 1024, at the loss of a bot that was firing: true when this layer sets the run past the loss, *t its time (s)
qboolean BOTLIB_PersOwnTrail(edict_t* self, float* t)
{
	if ((BOTLIB_PersBits() & (PS_OWN | PS_OWNRUN)) != (PS_OWN | PS_OWNRUN) || !ps_of(self, PS_BURST))
		return false;
	const int i = pb_idx(self), wc = ps_wclass(self);
	if (!i || wc < 0)
		return false;
	*t = 0.f;
	if (level.framenum - self->bot.aim.last_seen_frame > (int)(0.2f * HZ + 0.5f))
	{
		// a stale loss (the enemy died, or the round ended, before this ran): no run past it
		ps_own_end(self, i, &pos.cut_hard);
		pb[i].gap_until = 0;
		pos.runspent++;
		return true;
	}
	if (!pb[i].burst_start || wc != pb[i].own_w)
	{
		pos.runspent++;	// spent at the loss, or in its pause: the run is over
		return true;
	}
	const int rds = ps_rds(self, wc), left = pb[i].burst_len - (pb[i].burst_rds - rds);
	ps_own_end(self, i, &pos.full);
	pb[i].gap_until = 0;
	if (left <= 0)
	{
		pos.runspent++;
		return true;
	}
	pos.runs++;
	pos.runrds += left;
	*t = left * 0.1f;
	return true;
}

// ---- 1: visible bursts. r is the fire gate's verdict this frame, why its reason, off the view's angle off the enemy and
// half_width the cone it was judged against (both -1 when the gate stopped before the cone)
qboolean BOTLIB_PersTrigger(edict_t* self, qboolean r, const char** why, float off, float half_width)
{
	ps_stats();
	const pers_t* p = ps_of(self, PS_BURST);
	const int i = pb_idx(self);
	if (!p || !i)
		return r;
	gitem_t* w = self->client->weapon;
	const qboolean gun = w == FindItemByNum(M4_NUM) || w == FindItemByNum(MP5_NUM);
	const int now = level.framenum;
	if (BOTLIB_PersBits() & PS_OWN)
		return ps_own(self, p, i, r, why, off, half_width);
	if (BOTLIB_PersBits() & PS_BIND)
		return ps_bind(self, p, i, gun, r, why, off, half_width);
	if (!gun || !self->bot.see_enemies || !self->enemy || self->client->bandaging || self->waterlevel > 1)
	{
		pb[i].burst_start = 0;
		return r;
	}
	if (now < pb[i].gap_until)
	{
		*why = "pers-gap";
		return false;
	}
	const int rds = w == FindItemByNum(M4_NUM) ? self->client->m4_rds : self->client->mp5_rds;
	if (!pb[i].burst_start)
	{
		if (!r)
			return r;
		pb[i].burst_start = now;
		pb[i].burst_rds = rds;
		pb[i].burst_len = (int)(ps_burst_len(p, ps_band(self->bot.enemy_dist)) * 10.f + 0.5f);	// rounds: one a fired frame at 10 Hz
		pst.bursts++;
		return r;
	}
	if (rds > pb[i].burst_rds || rds <= 0)
	{
		pb[i].burst_start = 0;	// reloaded or dry: the burst is over
		return r;
	}
	if (pb[i].burst_rds - rds >= pb[i].burst_len && (BOTLIB_PersBits() & PS_NOCUT))
	{
		pb[i].burst_start = 0;
		return r;
	}
	if (pb[i].burst_rds - rds >= pb[i].burst_len)
	{
		// the drawn length is spent: up for the player's gap (frames between bursts at 10 Hz)
		pb[i].burst_start = 0;
		float fr;
		const int g = ps_bin(p->gap, 20, &fr);
		pb[i].gap_until = now + (int)(((g < 2 ? 2 : g) + fr - 0.5f) * 0.1f * HZ + 0.5f);
		pst.gaps++;
		*why = "pers-gap";
		return false;
	}
	if (r)
		return r;
	// the gate let go before the drawn length: keep the trigger down through a loose aim or the kick, not through cover
	if (half_width > 0.f && off >= 0.f && off <= half_width + 10.f && *why && (!strcmp(*why, "off-cone") || !strcmp(*why, "recoil") ||
		!strcmp(*why, "unsettled")))
	{
		pst.extended++;
		*why = "pers-burst";
		return true;
	}
	pb[i].burst_start = 0;
	pst.cut++;
	return r;
}

// ---- 2: the reaction gate's shift in frames for the current enemy's range (0 = not this bit's)
int BOTLIB_PersFirstShift(edict_t* self)
{
	const pers_t* p = ps_of(self, PS_FIRST);
	if (!p)
		return 0;
	float d = p->sightd[ps_band(self->bot.enemy_dist)];
	d = d < -0.3f ? -0.3f : d > 0.3f ? 0.3f : d;
	pst.firsts++;
	return (int)(d * HZ + (d < 0.f ? -0.5f : 0.5f));
}

// ---- 4: blind fire
float BOTLIB_PersTrailTime(edict_t* self, float t)
{
	const pers_t* p = ps_of(self, PS_BLIND);
	if (!p)
		return t;
	float fr;
	const int b = ps_bin(p->trail, 20, &fr);
	pst.trails++;
	return (b + 1 + fr - 0.5f) * 0.1f;
}

float BOTLIB_PersBlindRate(edict_t* self)
{
	const pers_t* p = ps_of(self, PS_BLIND);
	if (!p)
		return 1.f;
	return p->blindm < 0.4f ? 0.4f : p->blindm > 2.5f ? 2.5f : p->blindm;
}

float BOTLIB_PersBlindBurst(edict_t* self, float t)
{
	const pers_t* p = ps_of(self, PS_BLIND);
	if (!p)
		return t;
	pst.beliefs++;
	float fr;
	const int i = ps_bin(p->burst[3], 9, &fr);
	return (burst_lo[i] + fr * burst_w[i]) * 0.1f;
}

// ---- 8: cover habits. -1 = not this bit's
float BOTLIB_PersLeave(edict_t* self, qboolean late)
{
	const pers_t* p = ps_of(self, PS_COVER);
	if (!p)
		return -1.f;
	float fr;
	pst.leaves++;
	if (late)
	{
		const int b = ps_bin(p->leavel, 31, &fr);
		return (10 + b + fr) * 0.1f;
	}
	const int b = ps_bin(p->leave, 40, &fr);
	const float t = (1 + b + fr) * 0.1f;
	return t < 0.35f ? 0.35f : t;
}

float BOTLIB_PersDwell(edict_t* self)
{
	const pers_t* p = ps_of(self, PS_COVER);
	if (!p)
		return -1.f;
	float fr;
	const int b = ps_bin(p->dwell, 29, &fr);
	pst.dwells++;
	const float t = (1 + b + fr) * 0.1f;
	return t < 0.2f ? 0.2f : t;
}

// the same-edge share of the player's re-peeks; -1 = not this bit's
float BOTLIB_PersSameEdge(edict_t* self)
{
	const pers_t* p = ps_of(self, PS_COVER);
	return p ? p->repeek_same : -1.f;
}

float BOTLIB_PersSideStep(edict_t* self)
{
	const pers_t* p = ps_of(self, PS_COVER);
	if (!p)
		return -1.f;
	float fr;
	const int b = ps_bin(p->repeek, 15, &fr);
	const float d = 64.f + (b + fr) * 32.f;
	return d > 300.f ? 300.f : d;
}

// ---- 16: reloads. The quiet top-up's limit, as a share of the magazine; -1 = not this bit's
float BOTLIB_PersTopUpShare(edict_t* self, int gun, float share)
{
	const pers_t* p = ps_of(self, PS_RELOAD);
	if (!p || gun < 0 || gun > 1)
		return -1.f;
	float m = p->rlm[gun];
	m = m < 0.5f ? 0.5f : m > 1.6f ? 1.6f : m;
	pst.rl_draws++;
	return share * m;
}

// a reload or bandage the cover rule would hold: let it start in the line at the player's own in-line share. kind 0 reload,
// 1 bandage; called once per hold
qboolean BOTLIB_PersLetInLine(edict_t* self, int kind)
{
	const pers_t* p = ps_of(self, kind ? PS_BANDAGE : PS_RELOAD);
	const int i = pb_idx(self);
	if (!p || !i)
		return false;
	if (level.framenum < pb[i].let_until[kind])
		return pb[i].let_on[kind];
	pb[i].let_until[kind] = level.framenum + 3 * HZ;
	pb[i].let_on[kind] = false;
	const float* s = kind ? p->bdline : p->rlline;
	// the rule already reloads in the line at about the band's share (v5.1 bots 0.29, people 0.26): only the player's excess
	// over the band lets a hold go
	const float x = s[1] < 0.99f ? (s[0] - s[1]) / (1.f - s[1]) : 0.f;
	if (x > 0.f && random() < x)
	{
		pb[i].let_on[kind] = true;
		if (kind)
			pst.bd_let++;
		else
			pst.rl_let++;
		return true;
	}
	return false;
}

// the hold's time limit multiplier: a player who seldom starts in the line holds longer (to 2x)
float BOTLIB_PersHoldScale(edict_t* self, int kind)
{
	const pers_t* p = ps_of(self, kind ? PS_BANDAGE : PS_RELOAD);
	if (!p)
		return 1.f;
	const float* s = kind ? p->bdline : p->rlline;
	if (s[0] >= s[1] || s[0] <= 0.f)
		return 1.f;
	const float m = s[1] / s[0];
	return m > 2.f ? 2.f : m;
}

// ---- 32: bandages. The frame the bandage may start, from the last hit; 0 = not this bit's. Called each frame while hurt
int BOTLIB_PersBandageAt(edict_t* self, int cur)
{
	const pers_t* p = ps_of(self, PS_BANDAGE);
	const int i = pb_idx(self);
	if (!p || !i)
		return 0;
	if (!cur || self->health <= pb[i].bd_hp - 3)
	{
		float fr;
		const int b = ps_bin(p->bddelay, 41, &fr);
		cur = level.framenum + (int)((b + fr) * 0.5f * HZ + 0.5f);
		if (cur <= level.framenum)
			cur = level.framenum + 1;
		pst.bd_draws++;
	}
	pb[i].bd_hp = self->health;
	return cur;
}

// ---- 64: pushes. dg -1/0/+1 behind/even/ahead; -1 = not this bit's
float BOTLIB_PersPush(edict_t* self, int dg, qboolean mate_died)
{
	const pers_t* p = ps_of(self, PS_PUSH);
	if (!p)
		return -1.f;
	const int d = dg < 0 ? 0 : dg > 0 ? 2 : 1;
	const float m = p->push[d][mate_died ? 1 : 0];
	return m < 0.3f ? 0.3f : m > 3.f ? 3.f : m;
}

// bit 32: in place of the omniscient 1024 u rule, no enemy seen for 1.5 s (BOTLIB_Healing runs only out of sight)
qboolean BOTLIB_PersBandageClear(edict_t* self)
{
	if (!ps_of(self, PS_BANDAGE))
		return false;
	const bot_aim_state_t* a = &self->bot.aim;
	return !a->last_seen_frame || (level.framenum - a->last_seen_frame) * FRAMETIME >= 1.5f;
}

// ---- bot_ktail (v75aim, default 0 = off): the spray past a kill. People's M4 and MP5 runs seldom end at the kill: 83% of the
// runs with a kill go on 2+ fired frames past it, 3.6 frames on average (persona players); V73-k2's bots stop at the
// kill in 93% of them (the gate lets go of a dead enemy at once), which is half of their shorter runs (7.2 fired frames against
// people's 8.8). Bot_ktail_file holds per persona id the player's share of kill runs that go on and the mean fired frames past
// the kill when they do. A bot that kills while its spray gun fires keeps the trigger down for a tail drawn from those (2 +
// exponential, at most 15 frames); a new enemy in sight, an empty or changed gun, a reload, a bandage or the round's end stop it.
#define KT_MAXP 256
static cvar_t *bot_ktail, *bot_ktail_file;
static struct { float go, mean; qboolean set; } kt_p[KT_MAXP + 1];
static char kt_path[MAX_OSPATH];
static qboolean kt_read;
static int kt_until[MAX_CLIENTS + 1];
SEAT_STATE(kt_until, 0)
static unsigned kt_stat[3];	// kills while firing, tails drawn, tail frames fired

static int BOTLIB_KTailOn(void)
{
	if (!bot_ktail)
	{
		bot_ktail = gi.cvar("bot_ktail", "0", 0);
		bot_ktail_file = gi.cvar("bot_ktail_file", "", 0);
	}
	return (int)bot_ktail->value;
}

static void BOTLIB_KTailLoad(void)
{
	if (kt_read && !strcmp(kt_path, bot_ktail_file->string))
		return;
	kt_read = true;
	Q_strlcpy(kt_path, bot_ktail_file->string, sizeof(kt_path));
	memset(kt_p, 0, sizeof(kt_p));
	if (!kt_path[0])
		return;
	FILE *f = fopen(kt_path, "r");
	if (!f)
	{
		gi.dprintf("BOTKTAIL: can't open %s\n", kt_path);
		return;
	}
	char line[512], id[64];
	float go, mean;
	int n = 0;
	while (fgets(line, sizeof(line), f))
	{
		if (line[0] == '#' || sscanf(line, "%63s %f %f", id, &go, &mean) != 3)
			continue;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p <= 0 || p > KT_MAXP)
			continue;
		kt_p[p].go = Q_clipf(go, 0.f, 1.f);
		kt_p[p].mean = Q_clipf(mean, 2.f, 12.f);
		kt_p[p].set = true;
		n++;
	}
	fclose(f);
	gi.dprintf("BOTKTAIL: kill tails of %d personas from %s\n", n, kt_path);
}

static qboolean kt_spray(const edict_t *e)
{
	const gitem_t *w = e->client->weapon;
	return w == FindItemByNum(M4_NUM) || w == FindItemByNum(MP5_NUM);
}

void BOTLIB_PersKillNote(edict_t *victim, edict_t *attacker)
{
	BOTLIB_TelePairDeath(victim, attacker);
	if (!BOTLIB_KTailOn() || !attacker || attacker == victim || !attacker->is_bot || !attacker->client || !IS_ALIVE(attacker) || !kt_spray(attacker))
		return;
	const int cn = (int)(attacker - g_edicts);
	if (cn <= 0 || cn > MAX_CLIENTS)
		return;
	if (attacker->client->weaponstate != WEAPON_FIRING && !(attacker->client->buttons & BUTTON_ATTACK))
		return;
	BOTLIB_KTailLoad();
	const int p = attacker->bot.skill.persona;
	if (p <= 0 || p > KT_MAXP || !kt_p[p].set)
		return;
	kt_stat[0]++;
	if (random() >= kt_p[p].go)
		return;
	const float u = random();
	int len = 2 + (int)(-logf(fmaxf(1.f - u, 1e-4f)) * fmaxf(kt_p[p].mean - 2.f, 0.1f) + 0.5f);
	len = len > 15 ? 15 : len;
	kt_until[cn] = level.framenum + len;
	kt_stat[1]++;
}

// bot_ktail 2 (v77fire): the view lets go of the dead enemy while the trigger stays down. With 1 alone the whole bot went on as if
// firing through the tail (the client's trigger and the weapon's firing state are what the view writers, the fire gate's sticky
// cone and the mover read), so the view stayed in the fight on the corpse and a new enemy came into sight further off (first
// sight +1.4 deg, v75aim). Here, from the start of the bot's think to the command, a tail's trigger and firing state are hidden:
// only the command keeps the trigger down.
static struct { qboolean on; int buttons, ws; } kt_mask[MAX_CLIENTS + 1];
SEAT_STATE(kt_mask, 0)
// bot_ktail 16 (v83off): the same for a loss tail (bit 4). The tails cost V81 about 2% of kills while the kill tail with this mask
// did not, so the run past a loss is hidden from the think too: the view and mover go on out of the fight.
static int lt_until[MAX_CLIENTS + 1];
SEAT_STATE(lt_until, 0)

void BOTLIB_PersKillTailMask(edict_t *self, qboolean on)
{
	const int cn = (int)(self - g_edicts);
	if (cn <= 0 || cn > MAX_CLIENTS || !self->client)
		return;
	gclient_t *cl = self->client;
	if (!on)
	{
		if (kt_mask[cn].on)
		{
			cl->buttons |= kt_mask[cn].buttons & BUTTON_ATTACK;
			if (cl->weaponstate == WEAPON_READY && kt_mask[cn].ws == WEAPON_FIRING)
				cl->weaponstate = WEAPON_FIRING;
			kt_mask[cn].on = false;
		}
		return;
	}
	kt_mask[cn].on = false;
	const int kb = bot_ktail ? (int)bot_ktail->value : 0;
	const qboolean kill_on = (kb & 2) && level.framenum < kt_until[cn], loss_on = (kb & 16) && level.framenum < lt_until[cn];
	if (!(kill_on || loss_on) || !IS_ALIVE(self))
		return;
	kt_mask[cn].on = true;
	kt_mask[cn].buttons = cl->buttons;
	kt_mask[cn].ws = cl->weaponstate;
	cl->buttons &= ~BUTTON_ATTACK;
	if (cl->weaponstate == WEAPON_FIRING)
		cl->weaponstate = WEAPON_READY;
}

// bot_tele_pair (v84pair, telemetry only: counters, no behaviour, no random draws). Where the fire tails' kill cost goes: every
// loss of sight while firing (kind 0; group 1 = a loss tail was drawn, 0 = none, so with bot_ktail 4 the draw splits the losses at
// random) and every end of a still spell out of view (kind 1; group 1 = the spell crouched, so with bot_mvh 4 its crouch is
// carried) opens a 3 s window per bot: first enemy in sight within 1 s / 3 s, the M4's ride-up (machinegun_shots) and the trigger
// on that frame, M4 hits / shots in the second after it, a kill, the bot's death, a reload started, and the speed in the first
// second. Console line BOTPAIR every 60 s (cumulative).
static cvar_t *bot_tele_pair;
static struct { int frame, grp, seen, h0, s0; qboolean kill, die, rl, open; float spd; } tp_ev[2][MAX_CLIENTS + 1];
SEAT_STATE(tp_ev[0], 0)
SEAT_STATE(tp_ev[1], 0)
static unsigned long tp_n[2][2][12];	// events, sight 1 s, sight 3 s, ride-up sum, trigger down, hits, shots, kill, death, reload, speed sum, speed frames
static int tail_held[MAX_CLIENTS + 1];	// last frame a kill or loss tail held the trigger (bot_ktail 32)
SEAT_STATE(tail_held, 0)
static int tail_rds[MAX_CLIENTS + 1], tail_gun[MAX_CLIENTS + 1];	// bot_ktail 64: rounds and gun on that frame
SEAT_STATE(tail_rds, 0)
SEAT_STATE(tail_gun, 0)
static unsigned long tail_refund;

// bot_ktail 64 (v84pair, a diagnostic first): the rounds a tail fires come back to the magazine on the next frame, so a tail spends
// no ammo. With tails, V82's rounds run 3% longer (rounds a match 9.47 -> 9.16) while the duel after a tailed loss ends as after an
// untailed one (BOTPAIR): this asks whether the spent rounds are the cost
static void tail_mark(edict_t *self, int cn)
{
	gclient_t *cl = self->client;
	tail_held[cn] = level.framenum;
	tail_gun[cn] = cl->curr_weap;
	tail_rds[cn] = cl->curr_weap == M4_NUM ? cl->m4_rds : cl->curr_weap == MP5_NUM ? cl->mp5_rds : -1;
}

static void tail_refund_check(edict_t *self, int cn, int bits)
{
	if (!(bits & 64) || tail_held[cn] != level.framenum - 1 || tail_rds[cn] < 0 || !self->client || self->client->curr_weap != tail_gun[cn])
		return;
	gclient_t *cl = self->client;
	int *r = cl->curr_weap == M4_NUM ? &cl->m4_rds : &cl->mp5_rds;
	if (*r < tail_rds[cn] && cl->weaponstate != WEAPON_RELOADING)
	{
		tail_refund += tail_rds[cn] - *r;
		*r = tail_rds[cn];
	}
	tail_rds[cn] = -1;
}

int BOTLIB_TelePairOn(void)
{
	if (!bot_tele_pair)
		bot_tele_pair = gi.cvar("bot_tele_pair", "0", 0);
	return (int)bot_tele_pair->value;
}

static void tp_close(int kind, int cn)
{
	if (!tp_ev[kind][cn].open)
		return;
	unsigned long *n = tp_n[kind][tp_ev[kind][cn].grp];
	n[0]++;
	n[7] += tp_ev[kind][cn].kill;
	n[8] += tp_ev[kind][cn].die;
	n[9] += tp_ev[kind][cn].rl;
	tp_ev[kind][cn].open = false;
}

void BOTLIB_TelePairOpen(edict_t *self, int kind, int grp, edict_t *ce)
{
	const int cn = (int)(self - g_edicts);
	(void)ce;
	if (!BOTLIB_TelePairOn() || cn <= 0 || cn > MAX_CLIENTS || !self->client)
		return;
	tp_close(kind, cn);
	memset(&tp_ev[kind][cn], 0, sizeof(tp_ev[kind][cn]));
	tp_ev[kind][cn].open = true;
	tp_ev[kind][cn].frame = level.framenum;
	tp_ev[kind][cn].grp = grp ? 1 : 0;
}

static void tp_frame(edict_t *self, const usercmd_t *ucmd)
{
	const int cn = (int)(self - g_edicts);
	const int now = level.framenum;
	gclient_t *cl = self->client;
	for (int kind = 0; kind < 2; kind++)
	{
		if (!tp_ev[kind][cn].open)
			continue;
		const int age = now - tp_ev[kind][cn].frame;
		if (age >= 3 * HZ || !IS_ALIVE(self))
		{
			tp_close(kind, cn);
			continue;
		}
		if (age < 1)
			continue;
		unsigned long *n = tp_n[kind][tp_ev[kind][cn].grp];
		if (age <= HZ)
		{
			n[10] += (unsigned long)sqrtf(self->velocity[0] * self->velocity[0] + self->velocity[1] * self->velocity[1]);
			n[11]++;
		}
		if (cl->weaponstate == WEAPON_RELOADING)
			tp_ev[kind][cn].rl = true;
		const qboolean see = self->bot.see_enemies && self->enemy && IS_ALIVE(self->enemy);
		if (see && !tp_ev[kind][cn].seen)
		{
			tp_ev[kind][cn].seen = now;
			n[1] += age <= HZ;
			n[2]++;
			n[3] += cl->machinegun_shots;
			n[4] += (ucmd->buttons & BUTTON_ATTACK) != 0;
			tp_ev[kind][cn].h0 = cl->resp.gunstats[MOD_M4].hits;
			tp_ev[kind][cn].s0 = cl->resp.gunstats[MOD_M4].shots;
		}
		else if (tp_ev[kind][cn].seen && now - tp_ev[kind][cn].seen == HZ)
		{
			n[5] += cl->resp.gunstats[MOD_M4].hits - tp_ev[kind][cn].h0;
			n[6] += cl->resp.gunstats[MOD_M4].shots - tp_ev[kind][cn].s0;
		}
	}
	static int next;
	if (now >= next || next > now + 120 * HZ)
	{
		next = now + 60 * HZ;
		for (int kind = 0; kind < 2; kind++)
			for (int g = 0; g < 2; g++)
			{
				const unsigned long *n = tp_n[kind][g];
				if (n[0])
					gi.dprintf("BOTPAIR k%d g%d n %lu see1 %lu see3 %lu ride %lu trig %lu hits %lu shots %lu kill %lu die %lu reload %lu spd %lu frames %lu\n",
						kind, g, n[0], n[1], n[2], n[3], n[4], n[5], n[6], n[7], n[8], n[9], n[10], n[11]);
			}
	}
}

void BOTLIB_TelePairDeath(edict_t *victim, edict_t *attacker)
{
	if (!bot_tele_pair || !bot_tele_pair->value)
		return;
	const int vn = (int)(victim - g_edicts), an = attacker ? (int)(attacker - g_edicts) : 0;
	for (int kind = 0; kind < 2; kind++)
	{
		if (vn > 0 && vn <= MAX_CLIENTS && tp_ev[kind][vn].open)
		{
			tp_ev[kind][vn].die = true;
			tp_close(kind, vn);
		}
		if (an > 0 && an <= MAX_CLIENTS && an != vn && tp_ev[kind][an].open)
			tp_ev[kind][an].kill = true;
	}
}

// bot_ktail 4 (v77fire): the run past a loss of sight. Half of V75's M4 runs end on the frame the enemy leaves the bot's sight
// (fstop 'lost', 6.2 fired frames); people fire on 3.5 frames past the last frame with an enemy in view (0: 15%, 1: 13%, 2-4: 39%,
// 5+: 33%), the bots 2.0 (5+: 9%): the corner burst (bot_view 8) did not fire in 45% of those losses (cone, wall, pacing) and ran
// short in the rest. A bot whose trigger was down on the frame before it lost sight of a live enemy draws the frames it fires on
// from its player's (bot_ktail_lfile: per persona id the share of such runs that stop at once and the mean frames past the loss
// when they go on; 1 + exponential, at most 20) and keeps the trigger down for them through the corner burst's cone and wall checks.
// A mate in the line, bot_ktail_lfloor rounds left, a reload, a bandage, a weapon change, an enemy in sight again (the gate has
// the trigger) or the round's end stop it. 8: a target that went behind cover (the gate's target-covered) counts as a loss too.
static cvar_t *bot_ktail_lfile, *bot_ktail_lfloor;
static struct { float p0, mean; qboolean set; } lt_p[KT_MAXP + 1];
static char lt_path[MAX_OSPATH];
static qboolean lt_read;
static int lt_fire[MAX_CLIENTS + 1], lt_see[MAX_CLIENTS + 1];
SEAT_STATE(lt_fire, 0)
SEAT_STATE(lt_see, 0)
static unsigned lt_stat[8];	// losses while firing, tails drawn, tail frames held, stopped early: rounds, weapon state, mate in line; seen again; bit 32 releases

static void BOTLIB_LTailLoad(void)
{
	if (!bot_ktail_lfile)
	{
		bot_ktail_lfile = gi.cvar("bot_ktail_lfile", "", 0);
		bot_ktail_lfloor = gi.cvar("bot_ktail_lfloor", "4", 0);
	}
	if (lt_read && !strcmp(lt_path, bot_ktail_lfile->string))
		return;
	lt_read = true;
	Q_strlcpy(lt_path, bot_ktail_lfile->string, sizeof(lt_path));
	memset(lt_p, 0, sizeof(lt_p));
	FILE *f = lt_path[0] ? fopen(lt_path, "r") : NULL;
	if (!f)
	{
		if (lt_path[0])
			gi.dprintf("BOTKTAIL: can't open %s\n", lt_path);
		return;
	}
	char line[512], id[64];
	float p0, mean;
	int n = 0;
	while (fgets(line, sizeof(line), f))
	{
		if (line[0] == '#' || sscanf(line, "%63s %f %f", id, &p0, &mean) != 3)
			continue;
		const int p = BOTLIB_PERSONA_Find(id);
		if (p <= 0 || p > KT_MAXP)
			continue;
		lt_p[p].p0 = Q_clipf(p0, 0.f, 1.f);
		lt_p[p].mean = Q_clipf(mean, 1.f, 12.f);
		lt_p[p].set = true;
		n++;
	}
	fclose(f);
	gi.dprintf("BOTKTAIL: loss tails of %d personas from %s\n", n, lt_path);
}

// bot_hand 4096: more than 0.2 s into the spray and a wall within 100 units ahead. No other path of blind fire lacks a wall check
static int nw_from[MAX_CLIENTS + 1], nw_last[MAX_CLIENTS + 1];
SEAT_STATE(nw_from, 0)
SEAT_STATE(nw_last, 0)
static qboolean tail_at_wall(const edict_t *self, int cn)
{
	const int now = level.framenum;
	if (!BOTLIB_HandWallShot(self))
		return false;
	if (now - nw_last[cn] > 1 || now < nw_last[cn])
		nw_from[cn] = now;
	nw_last[cn] = now;
	if (now - nw_from[cn] < 2)
		return false;
	vec3_t eye, fwd, end;
	VectorCopy(self->s.origin, eye);
	eye[2] += self->viewheight;
	AngleVectors(self->client->v_angle, fwd, NULL, NULL);
	VectorMA(eye, 100.f, fwd, end);
	trace_t tr = gi.trace(eye, NULL, NULL, end, (edict_t *)self, MASK_SHOT);
	return tr.fraction < 1.f && !(tr.ent && tr.ent->client);
}

// after the command's buttons are set: arm, hold or end the run past a loss (bot_ktail 4)
void BOTLIB_PersLossTail(edict_t *self, usercmd_t *ucmd)
{
	const int bits = BOTLIB_KTailOn();
	const int cn = (int)(self - g_edicts);
	const int tele = BOTLIB_TelePairOn();
	if (!(bits & (4 | 32 | 64)) && !tele)
		return;
	if (cn <= 0 || cn > MAX_CLIENTS || !self->client)
		return;
	tail_refund_check(self, cn, bits);
	if (tele)
		tp_frame(self, ucmd);
	BOTLIB_LTailLoad();
	gclient_t *cl = self->client;
	const int now = level.framenum, p = self->bot.skill.persona;
	bot_aim_state_t *a = &self->bot.aim;
	edict_t *ce = a->contact_enemy;
	const qboolean see = self->bot.see_enemies && self->enemy && IS_ALIVE(self->enemy) &&
		!((bits & 8) && a->tele_why_frame == now && a->tele_why && !strcmp(a->tele_why, "target-covered"));
	const int rds = !kt_spray(self) ? 0 : cl->weapon == FindItemByNum(M4_NUM) ? cl->m4_rds : cl->mp5_rds;
	const qboolean down = (ucmd->buttons & BUTTON_ATTACK) != 0;
	if (!IS_ALIVE(self) || (teamplay->value && !team_round_going) || !kt_spray(self))
	{
		lt_until[cn] = lt_fire[cn] = lt_see[cn] = 0;
		return;
	}
	if (see)
	{
		// bot_ktail 32 (v84pair): a tail that ran into the enemy coming back into sight lets the trigger up for this frame. The M4's
		// ride-up (machinegun_shots, 0.7 deg of kick a round, up to 23) only resets on a frame with the trigger up; without a tail the
		// bot let go at the loss, with one the new duel started mid-spray
		if ((bits & 32) && down && tail_held[cn] == now - 1)
		{
			ucmd->buttons &= ~BUTTON_ATTACK;
			lt_stat[7]++;
		}
		lt_see[cn] = now;
		if (ucmd->buttons & BUTTON_ATTACK)
			lt_fire[cn] = now;
		lt_stat[6] += lt_until[cn] > now;
		lt_until[cn] = 0;
		return;
	}
	// the loss: in sight and firing on the frame before, the enemy alive
	if (lt_see[cn] == now - 1 && lt_fire[cn] == now - 1 && ce && ce->inuse && ce->client && IS_ALIVE(ce))
	{
		qboolean drawn = false;
		if ((bits & 4) && p > 0 && p <= KT_MAXP && lt_p[p].set)
		{
			lt_stat[0]++;
			lt_until[cn] = 0;
			if (random() >= lt_p[p].p0)
			{
				const float u = random();
				int n = 1 + (int)(-logf(fmaxf(1.f - u, 1e-4f)) * fmaxf(lt_p[p].mean - 1.f, 0.1f) + 0.5f);
				n = n > 20 ? 20 : n;
				lt_until[cn] = now + n;
				lt_stat[1]++;
				drawn = true;
			}
		}
		if (tele)
			BOTLIB_TelePairOpen(self, 0, drawn, ce);
	}
	lt_see[cn] = 0;
	if (now >= lt_until[cn])
		return;
	const qboolean dry = rds <= (int)bot_ktail_lfloor->value;
	qboolean stop = dry || cl->bandaging || cl->newweapon || cl->weaponstate == WEAPON_RELOADING ||
		cl->weaponstate == WEAPON_DROPPING || cl->weaponstate == WEAPON_ACTIVATING;
	if (stop)
		lt_stat[dry ? 3 : 4]++;
	else
	{
		vec3_t eye, fwd, end;
		VectorCopy(self->s.origin, eye);
		eye[2] += self->viewheight;
		AngleVectors(cl->v_angle, fwd, NULL, NULL);
		VectorMA(eye, 8192.f, fwd, end);
		trace_t tr = gi.trace(eye, NULL, NULL, end, self, MASK_SHOT);
		stop = tr.ent && tr.ent->client && tr.ent != self && OnSameTeam(self, tr.ent);
		lt_stat[5] += stop;
	}
	if (stop || tail_at_wall(self, cn))
	{
		lt_until[cn] = 0;
		return;
	}
	ucmd->buttons |= BUTTON_ATTACK;
	tail_mark(self, cn);
	lt_stat[2]++;
	static int next;
	if (now >= next || next > now + 120 * HZ)
	{
		next = now + 60 * HZ;
		gi.dprintf("BOTKTAIL loss cum losses-while-firing %u tails %u held-frames %u | stopped: rounds %u weapon %u mate %u | seen again %u released %u refunded %lu\n", lt_stat[0], lt_stat[1],
			lt_stat[2], lt_stat[3], lt_stat[4], lt_stat[5], lt_stat[6], lt_stat[7], tail_refund);
	}
}

// this frame's trigger is down for a kill's tail
qboolean BOTLIB_PersKillTail(edict_t *self)
{
	if (!bot_ktail || !bot_ktail->value)
		return false;
	const int cn = (int)(self - g_edicts);
	if (cn <= 0 || cn > MAX_CLIENTS || level.framenum >= kt_until[cn])
		return false;
	gclient_t *cl = self->client;
	const int rds = !cl ? 0 : cl->weapon == FindItemByNum(M4_NUM) ? cl->m4_rds : cl->mp5_rds;
	if (!cl || !IS_ALIVE(self) || !kt_spray(self) || rds <= 0 || cl->bandaging || cl->weaponstate == WEAPON_RELOADING ||
		(self->bot.see_enemies && self->enemy && IS_ALIVE(self->enemy)) || (teamplay->value && !team_round_going))
	{
		kt_until[cn] = 0;
		return false;
	}
	if (tail_at_wall(self, cn))
	{
		kt_until[cn] = 0;
		return false;
	}
	kt_stat[2]++;
	tail_mark(self, cn);
	static int next;
	if (level.framenum >= next || next > level.framenum + 120 * HZ)
	{
		next = level.framenum + 60 * HZ;
		gi.dprintf("BOTKTAIL cum kills-while-firing %u tails %u tail-frames %u\n", kt_stat[0], kt_stat[1], kt_stat[2]);
	}
	return true;
}
