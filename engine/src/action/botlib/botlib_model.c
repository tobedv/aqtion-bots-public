// botlib_model.c -- the learned director's maths, see botlib_model.h. All of this has a twin in tools/humanmodel/director.py and must
// stay the same to the last rounding that matters: tools/humanmodel/test_modelfile.py and `director.py parity` check it.

#include "botlib_model.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DT 0.1
#define CELL 32.0
#define OFFSET 2048
#define CELL_DIV 3
#define ZSCALE 2.0
#define STILL 40.0
#define MOVE_MAX 128.0
#define FLICKER_FRAMES 2
#define SPAWN_T -3.9
#define SPAWN_R 200.0
#define CONTACT_D 1000.0
#define CONTACT_OFF 45.0
#define EYE 22.0
#define CHEST 11.0
#define RAY_STEPS 15
#define RAY_STEP 32.0
#define BAND_LO -15.0
#define BAND_HI -3.0
#define ARC_MIN_DD 2
#define ARC_RMS 4.0
#define LAUNCH_LO 200.0
#define LAUNCH_HI 450.0
#define IMPULSE_MIN 15.0
#define G_FRAME 8.0
#define TELEPORT_Z 150.0
#define NN_RADIUS 12		// cells: no human position is further than this from a listed cell

const char *const bm_feature_names[BM_NF] = {
	"kin:speed2", "kin:speed1", "kin:speed5", "kin:speed10", "kin:v5x", "kin:v5y", "kin:v10x", "kin:v10y", "kin:vz", "kin:air", "kin:dz1s",
	"view:rel_sin", "view:rel_cos", "view:turn", "view:turn_abs", "view:pitch", "view:head_sin", "view:head_cos",
	"rhythm:s_arc", "rhythm:arcs2", "rhythm:still_dur", "rhythm:s_still",
	"time:pre", "time:t", "time:ramp",
	"gun:g0", "gun:g1", "gun:g2", "gun:g3", "gun:g4", "gun:zoom",
	"health:hp", "health:hfall",
	"alive:mates", "alive:enemies", "alive:diff", "alive:s_mate", "alive:s_enemy", "alive:s_kill",
	"mates:m1x", "mates:m1y", "mates:m1d", "mates:m2x", "mates:m2y", "mates:m2d", "mates:cx", "mates:cy", "mates:near500", "mates:has",
	"vis:n", "vis:has", "vis:ex", "vis:ey", "vis:ed", "vis:off", "vis:since", "vis:never", "vis:close", "vis:s_close",
	"zone:age", "zone:spawnx", "zone:spawny", "zone:spawnd", "zone:spawn_known",
	"rays:r0", "rays:r45", "rays:r90", "rays:r135", "rays:r180", "rays:r225", "rays:r270", "rays:r315",
	"cell:logn", "cell:dist", "cell:hop", "cell:hold", "cell:stop", "cell:flowx", "cell:flowy", "cell:coh",
	"exit:lp0", "exit:lp1", "exit:lp2", "exit:lp3", "exit:lp4", "exit:lp5", "exit:lp6",
	"exit:e0c", "exit:e0s", "exit:e0d", "exit:e1c", "exit:e1s", "exit:e1d", "exit:e2c", "exit:e2s", "exit:e2d",
	"abs:x", "abs:y", "abs:z",
	"combat:has_ws", "combat:reload", "combat:firing", "combat:dropping", "combat:activating", "combat:ducked",
	"role:mate_sniper",
	"belief:x", "belief:y", "belief:d", "belief:age", "belief:w", "belief:has",
	"heard:x", "heard:y", "heard:d", "heard:age", "heard:w", "heard:has", "heard:avail",
	"team:occ0", "team:occ1", "team:occ2", "team:occ3", "team:occ4", "team:occ5", "team:here",
	"pdiff:p1", "pdiff:p2", "pdiff:p3", "pdiff:p4",
	"style:s0", "style:s1", "style:s2", "style:s3", "style:s4", "style:s5", "style:s6", "style:s7",
	"goalp:lp0", "goalp:lp1", "goalp:lp2", "goalp:lp3", "goalp:lp4", "goalp:lp5", "goalp:lp6", "goalp:lp7", "goalp:lp8", "goalp:lp9", "goalp:lp10", "goalp:lp11", "goalp:lp12", "goalp:lp13", "goalp:lp14", "goalp:lp15", "goalp:lp16",
	"contactp:lp0", "contactp:lp1", "contactp:lp2", "contactp:lp3", "contactp:lp4", "contactp:lp5", "contactp:lp6", "contactp:lp7", "contactp:lp8", "contactp:lp9", "contactp:lp10", "contactp:lp11", "contactp:lp12", "contactp:lp13", "contactp:lp14", "contactp:lp15", "contactp:lp16",
	"goalgeo:d0c", "goalgeo:d0s", "goalgeo:d0d", "goalgeo:d1c", "goalgeo:d1s", "goalgeo:d1d", "goalgeo:d2c", "goalgeo:d2s", "goalgeo:d2d", "goalgeo:d3c", "goalgeo:d3s", "goalgeo:d3d", "goalgeo:d4c", "goalgeo:d4s", "goalgeo:d4d", "goalgeo:d5c", "goalgeo:d5s", "goalgeo:d5d", "goalgeo:d6c", "goalgeo:d6s", "goalgeo:d6d", "goalgeo:d7c", "goalgeo:d7s", "goalgeo:d7d",
	"contactgeo:d0c", "contactgeo:d0s", "contactgeo:d0d", "contactgeo:d1c", "contactgeo:d1s", "contactgeo:d1d", "contactgeo:d2c", "contactgeo:d2s", "contactgeo:d2d", "contactgeo:d3c", "contactgeo:d3s", "contactgeo:d3d", "contactgeo:d4c", "contactgeo:d4s", "contactgeo:d4d", "contactgeo:d5c", "contactgeo:d5s", "contactgeo:d5d",
};

// ---- the file

typedef struct bm_header_s
{
	char magic[4];
	uint32_t version, file_size, crc32;		// crc32 of everything after this field
	char map[32], id[32];
	int32_t n_in, n_layers, sizes[BM_MAX_LAYERS + 1];
	int32_t k_disp, k_next, k_mode, n_out;
	int32_t S, Z, n_runs, lo[3], shape[3], cell_shape[3];
} bm_header_t;

static uint32_t crc32_of(const unsigned char *p, size_t n)
{
	static uint32_t table[256];
	if (!table[1])
		for (uint32_t i = 0; i < 256; i++)
		{
			uint32_t c = i;
			for (int k = 0; k < 8; k++)
				c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			table[i] = c;
		}
	uint32_t c = 0xFFFFFFFFu;
	for (size_t i = 0; i < n; i++)
		c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
	return c ^ 0xFFFFFFFFu;
}

static int all_finite(const float *p, size_t n)
{
	for (size_t i = 0; i < n; i++)
		if (!isfinite(p[i]))
			return 0;
	return 1;
}

static int all_finite_d(const double *p, size_t n)
{
	for (size_t i = 0; i < n; i++)
		if (!isfinite(p[i]))
			return 0;
	return 1;
}

static size_t grid_index(const int shape[3], int i, int j, int k)
{
	return ((size_t)i * shape[1] + j) * shape[2] + k;
}

#define FAIL(...) do { snprintf(err, errlen, __VA_ARGS__); goto fail; } while (0)

bm_model_t *BM_Load(const char *path, const char *map, char *err, int errlen)
{
	unsigned char *buf = NULL;
	bm_model_t *m = NULL;
	short *grid = NULL;
	FILE *f = fopen(path, "rb");
	if (!f)
		FAIL("can't open %s", path);
	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (size < (long)sizeof(bm_header_t) || size > BM_MAX_FILE)
		FAIL("%s: size %ld", path, size);
	buf = malloc(size);
	if (!buf)
		FAIL("%s: out of memory", path);
	if (fread(buf, 1, size, f) != (size_t)size)
		FAIL("%s: short read", path);
	fclose(f);
	f = NULL;

	bm_header_t h;
	memcpy(&h, buf, sizeof(h));
	if (memcmp(h.magic, BM_MAGIC, 4))
		FAIL("%s: not a model file", path);
	if (h.version != 1 && h.version != BM_VERSION)
		FAIL("%s: version %u, want 1 or %d", path, h.version, BM_VERSION);
	if ((long)h.file_size != size)
		FAIL("%s: truncated (%ld of %u bytes)", path, size, h.file_size);
	if (crc32_of(buf + 16, size - 16) != h.crc32)
		FAIL("%s: checksum", path);
	h.map[31] = h.id[31] = 0;
	if (map && strcmp(h.map, map))
		FAIL("%s: is for map %s", path, h.map);
	if (h.n_in < 1 || h.n_in > BM_MAX_IN || h.n_layers < 1 || h.n_layers > BM_MAX_LAYERS || h.sizes[0] != h.n_in || h.sizes[h.n_layers] != h.n_out ||
		h.k_disp != BM_K_DISP || h.k_next != BM_K_NEXT || h.k_mode != BM_K_MODE || (h.version == 1 ? h.n_out != BM_N_OUT : h.n_out < BM_N_OUT || h.n_out > BM_MAX_OUT))
		FAIL("%s: unexpected network shape", path);
	for (int i = 1; i < h.n_layers; i++)
		if (h.sizes[i] < 1 || h.sizes[i] > BM_MAX_WIDTH)
			FAIL("%s: unexpected layer size %d", path, h.sizes[i]);
	if (h.S < 0 || h.S > 64 || h.Z < 1 || h.Z > 256 || h.n_runs < 1 || h.n_runs > 4000000)
		FAIL("%s: unexpected map tables", path);
	for (int i = 0; i < 3; i++)
		if (h.shape[i] < 1 || h.shape[i] > 2048 || h.lo[i] < 0 || h.lo[i] > 8192 || h.cell_shape[i] < 1 || h.cell_shape[i] > 2048)
			FAIL("%s: unexpected grid", path);

	m = calloc(1, sizeof(*m));
	if (!m)
		FAIL("%s: out of memory", path);
	m->mem_file = buf;
	memcpy(m->map, h.map, sizeof(m->map));
	memcpy(m->id, h.id, sizeof(m->id));
	m->version = h.version;
	m->n_out = h.n_out;
	m->n_in = h.n_in;
	m->n_layers = h.n_layers;
	memcpy(m->sizes, h.sizes, sizeof(m->sizes));
	m->S = h.S;
	m->Z = h.Z;
	memcpy(m->lo, h.lo, sizeof(m->lo));
	memcpy(m->shape, h.shape, sizeof(m->shape));
	memcpy(m->cell_shape, h.cell_shape, sizeof(m->cell_shape));

	// every section stays in place in the file buffer: the writer aligns them for this
	size_t at = sizeof(bm_header_t);
#define SECTION(ptr, type, count, align) do { \
		at = (at + (align) - 1) & ~((size_t)(align) - 1); \
		size_t bytes_ = sizeof(type) * (size_t)(count); \
		if (at + bytes_ > (size_t)size) FAIL("%s: truncated section", path); \
		(ptr) = (const type *)(buf + at); at += bytes_; \
	} while (0)
	const short *runs;
	for (int q = 0; q < BM_H_EXTRA; q++)
		m->head_off[q] = -1;
	if (h.version >= 2)
	{
		// the extra heads' sizes, then how many destinations the goal heads rank
		const int *extra;
		SECTION(extra, int, BM_H_EXTRA + 1, 4);
		int off = BM_N_OUT;
		m->k_goal = extra[BM_H_EXTRA];
		if (m->k_goal != 0 && m->k_goal != BM_K_GOAL)
			FAIL("%s: unexpected goal ranks %d", path, m->k_goal);
		for (int q = 0; q < BM_H_EXTRA; q++)
		{
			const int k = extra[q];
			const int want = q == BM_H_HOLDLEN ? 3 : m->k_goal + 1;
			if (k && (k != want || m->k_goal < 1))
				FAIL("%s: unexpected head %d size %d", path, q, k);
			m->head_k[q] = k;
			m->head_off[q] = k ? off : -1;
			off += k;
		}
		if (off != h.n_out)
			FAIL("%s: heads add up to %d, not %d", path, off, h.n_out);
	}
	SECTION(m->feature, int, h.n_in, 4);
	SECTION(m->mean, float, h.n_in, 4);
	SECTION(m->std, float, h.n_in, 4);
	if (!all_finite(m->mean, h.n_in) || !all_finite(m->std, h.n_in))
		FAIL("%s: scaler not finite", path);
	for (int i = 0; i < h.n_in; i++)
		if (m->feature[i] < 0 || m->feature[i] >= BM_NF || (m->feature[i] >= BM_F_USABLE && m->feature[i] < BM_F_V2) || m->std[i] <= 0.f)
			FAIL("%s: bad input %d", path, i);
	for (int l = 0; l < h.n_layers; l++)
	{
		size_t nw = (size_t)h.sizes[l] * h.sizes[l + 1];
		SECTION(m->W[l], float, nw, 4);
		SECTION(m->b[l], float, h.sizes[l + 1], 4);
		if (!all_finite(m->W[l], nw) || !all_finite(m->b[l], h.sizes[l + 1]))
			FAIL("%s: weights not finite (layer %d)", path, l);
	}
	SECTION(m->centres, float, BM_K_DISP * 2, 4);
	SECTION(m->hold_given_joint, float, BM_K_JOINT, 4);
	SECTION(m->mode_given_joint, float, BM_K_JOINT * BM_K_MODE, 4);
	if (!all_finite(m->centres, BM_K_DISP * 2) || !all_finite(m->hold_given_joint, BM_K_JOINT) || !all_finite(m->mode_given_joint, BM_K_JOINT * BM_K_MODE))
		FAIL("%s: tables not finite", path);
	SECTION(m->spawn, double, h.S * 3, 8);
	SECTION(m->zone_centre, double, h.Z * 3, 8);
	if (!all_finite_d(m->spawn, (size_t)h.S * 3) || !all_finite_d(m->zone_centre, (size_t)h.Z * 3))
		FAIL("%s: map points not finite", path);
	SECTION(runs, short, h.n_runs * 5, 2);
	SECTION(m->exit_rank, short, h.Z * 6, 2);
	size_t n_exit = (size_t)(h.S + 1) * 5 * (h.Z + 1) * h.Z * BM_K_NEXT;
	size_t n_cell = 2 * (size_t)h.cell_shape[0] * h.cell_shape[1] * h.cell_shape[2] * 8;
	SECTION(m->exit_p, float, n_exit, 4);
	SECTION(m->cell, float, n_cell, 4);
	SECTION(m->cell_def, float, 2 * 8, 4);
	if (!all_finite(m->exit_p, n_exit) || !all_finite(m->cell, n_cell) || !all_finite(m->cell_def, 16))
		FAIL("%s: map tables not finite", path);
	for (int q = 0; q < 2; q++)
	{
		if (!m->head_k[q == 0 ? BM_H_GOAL5 : BM_H_CONTACT])
			continue;
		SECTION(m->goal_rank[q], short, (size_t)h.Z * m->k_goal, 2);
		for (int i = 0; i < h.Z * m->k_goal; i++)
			if (m->goal_rank[q][i] < -1 || m->goal_rank[q][i] >= h.Z)
				FAIL("%s: bad goal rank", path);
		const size_t n_goal = (size_t)(h.S + 1) * 5 * (h.Z + 1) * h.Z * (m->k_goal + 1);
		SECTION(m->goal_p[q], float, n_goal, 4);
		if (!all_finite(m->goal_p[q], n_goal))
			FAIL("%s: goal tables not finite", path);
	}
	if (at != (size_t)size)
		FAIL("%s: %zu bytes left over", path, (size_t)size - at);
	for (int i = 0; i < h.Z * 6; i++)
		if (m->exit_rank[i] < -1 || m->exit_rank[i] >= h.Z)
			FAIL("%s: bad exit rank", path);

	// the dense grids, built here once
	size_t cells = (size_t)h.shape[0] * h.shape[1] * h.shape[2];
	if (cells > 64u * 1024 * 1024)
		FAIL("%s: grid too big", path);
	grid = malloc(cells * sizeof(short) + cells);
	if (!grid)
		FAIL("%s: out of memory", path);
	m->mem_derived = grid;
	unsigned char *wide = (unsigned char *)(grid + cells);
	for (size_t i = 0; i < cells; i++)
		grid[i] = -1;
	for (int r = 0; r < h.n_runs; r++)
	{
		const short *q = runs + 5 * r;		// iz iy ix0 ix1 zone
		int k = q[0] - h.lo[2], j = q[1] - h.lo[1], i0 = q[2] - h.lo[0], i1 = q[3] - h.lo[0], zn = q[4];
		if (k < 0 || k >= h.shape[2] || j < 0 || j >= h.shape[1] || i0 < 0 || i1 < i0 || i1 >= h.shape[0] || zn < 0 || zn >= h.Z)
			FAIL("%s: bad grid run %d", path, r);
		for (int i = i0; i <= i1; i++)
			grid[grid_index(h.shape, i, j, k)] = (short)zn;
	}
	memset(wide, 0, cells);
	for (int i = 0; i < h.shape[0]; i++)
		for (int j = 0; j < h.shape[1]; j++)
			for (int k = 0; k < h.shape[2]; k++)
			{
				if (grid[grid_index(h.shape, i, j, k)] < 0)
					continue;
				for (int dz = -2; dz <= 2; dz++)
					if (k + dz >= 0 && k + dz < h.shape[2])
						wide[grid_index(h.shape, i, j, k + dz)] = 1;
			}
	m->grid = grid;
	m->wide = wide;
	return m;

fail:
	if (f)
		fclose(f);
	free(grid);
	free(m);
	free(buf);
	return NULL;
}

void BM_Free(bm_model_t *m)
{
	if (!m)
		return;
	free(m->mem_derived);
	free(m->mem_file);
	free(m);
}

// ---- grid lookups

static inline int cell_index(const bm_model_t *m, double x, double y, double z, int *i, int *j, int *k)
{
	*i = (int)floor(x / CELL) + OFFSET - m->lo[0];
	*j = (int)floor(y / CELL) + OFFSET - m->lo[1];
	*k = (int)floor(z / CELL) + OFFSET - m->lo[2];
	return *i >= 0 && *i < m->shape[0] && *j >= 0 && *j < m->shape[1] && *k >= 0 && *k < m->shape[2];
}

static inline double cell_centre(int index, int lo)
{
	return (index + lo - OFFSET + 0.5) * CELL;
}

// The zone of a position; the nearest listed cell when this one isn't, as director.zone_at
static int zone_at(const bm_model_t *m, double x, double y, double z, int keep)
{
	int i, j, k;
	int in = cell_index(m, x, y, z, &i, &j, &k);
	if (in && m->grid[grid_index(m->shape, i, j, k)] >= 0)
		return m->grid[grid_index(m->shape, i, j, k)];
	double best = 1e30;
	int zone = keep;
	for (int r = 0; r <= NN_RADIUS; r++)
	{
		// anything not yet looked at is more than r - 1 cells away on some axis, and z counts double
		const double lower = (r - 1) * CELL;
		if (lower > 0.0 && lower * lower >= best)
			break;
		const int rz = r / 2 + 1, seen_rz = r > 0 ? (r - 1) / 2 + 1 : -1;
		for (int a = i - r; a <= i + r; a++)
		{
			if (a < 0 || a >= m->shape[0])
				continue;
			for (int b = j - r; b <= j + r; b++)
			{
				if (b < 0 || b >= m->shape[1])
					continue;
				for (int c = k - rz; c <= k + rz; c++)
				{
					if (c < 0 || c >= m->shape[2])
						continue;
					if (r > 0 && abs(a - i) < r && abs(b - j) < r && abs(c - k) <= seen_rz)
						continue;
					int zn = m->grid[grid_index(m->shape, a, b, c)];
					if (zn < 0)
						continue;
					double dx = cell_centre(a, m->lo[0]) - x, dy = cell_centre(b, m->lo[1]) - y, dz = (cell_centre(c, m->lo[2]) - z) * ZSCALE;
					double d = dx * dx + dy * dy + dz * dz;
					if (d < best)
					{
						best = d;
						zone = zn;
					}
				}
			}
		}
	}
	return zone;
}

// ---- state

void BM_Reset(bm_bot_t *b)
{
	memset(b, 0, sizeof(*b));
	b->frame = -1;
	b->round = -1;
	b->side = -1;
	b->last_vis_frame = -1;
	b->prev = -1;
	b->s_arc = b->s_still = b->still_dur = b->s_mate = b->s_enemy = b->s_kill = b->s_close = b->age = -1;
	b->seen_n = b->heard_n = -1;
}

static inline double wrap180(double d)
{
	d = fmod(d + 180.0, 360.0);
	if (d < 0)
		d += 360.0;
	return d - 180.0;
}

static inline int ago(const bm_bot_t *b, int lag)
{
	return (b->total - 1 - lag) & (BM_RING - 1);
}

// Position L samples back, clipped to the segment start; returns the actual age
static inline int past(const bm_bot_t *b, int lag, double *x, double *y, double *z)
{
	int a = lag < b->n - 1 ? lag : b->n - 1;
	int r = ago(b, a);
	*x = b->x[r];
	*y = b->y[r];
	*z = b->z[r];
	return a;
}

static inline void since_step(int *v, int event)
{
	if (event)
		*v = 0;
	else if (*v >= 0)
		*v += 1;
}

static void fit_gravity(const double *z, int n, double *b_out, double *rms)
{
	// z = a + b t - G/2 t^2, t in frames, b by least squares, as locomotion.fit_gravity
	double tm = (n - 1) / 2.0, ym = 0.0;
	for (int t = 0; t < n; t++)
		ym += z[t] + 0.5 * G_FRAME * t * t;
	ym /= n;
	double den = 0.0, num = 0.0;
	for (int t = 0; t < n; t++)
	{
		double y = z[t] + 0.5 * G_FRAME * t * t;
		den += (t - tm) * (t - tm);
		num += (t - tm) * (y - ym);
	}
	double b = den > 0.0 ? num / den : 0.0, a = ym - b * tm, sum = 0.0;
	for (int t = 0; t < n; t++)
	{
		double y = z[t] + 0.5 * G_FRAME * t * t, res = y - (a + b * t);
		sum += res * res;
	}
	*b_out = b;
	*rms = sqrt(sum / n);
}

// z of segment sample number i, while it is still in the ring
static inline double z_at(const bm_bot_t *b, int i)
{
	return b->z[ago(b, b->n - 1 - i)];
}

static inline double ddz_at(const bm_bot_t *b, int i)
{
	return z_at(b, i + 1) - 2.0 * z_at(b, i) + z_at(b, i - 1);
}

static int arc_landed_now(bm_bot_t *b, int i0, int i1)
{
	double buf[BM_RING];
	int s = i0 - 1, e = i1 + 1;
	if (b->raw_valid && b->raw_e >= s - 1 && e < BM_ARC_SPAN + b->raw_s && e - b->raw_s + 1 <= BM_RING)
	{
		int n = e - b->raw_s + 1;
		for (int t = 0; t < n; t++)
			buf[t] = z_at(b, b->raw_s + t);
		double vb, rms;
		fit_gravity(buf, n, &vb, &rms);
		if (rms < ARC_RMS)
			s = b->raw_s;
	}
	b->raw_valid = 1;
	b->raw_s = s;
	b->raw_e = e;
	if (e - s < ARC_MIN_DD + 1 || e - s >= BM_ARC_SPAN)
		return 0;
	int n = e - s + 1;
	for (int t = s + 1; t <= e; t++)
		if (fabs(z_at(b, t) - z_at(b, t - 1)) > TELEPORT_Z)
			return 0;
	for (int t = 0; t < n; t++)
		buf[t] = z_at(b, s + t);
	double vb, rms;
	fit_gravity(buf, n, &vb, &rms);
	if (rms > ARC_RMS)
		return 0;
	double vs = vb * 10.0;
	double h = s > 0 && z_at(b, s) - z_at(b, s - 1) > 0.0 ? z_at(b, s) - z_at(b, s - 1) : 0.0;
	double launch = (vs <= 0.0 && h == 0.0) ? -fabs(vs) : sqrt(vs * vs + 2.0 * 800.0 * h);
	double imp = 0.0;
	for (int k = s; k >= s - 2; k--)
	{
		// ok[k]: k - 1, k and k + 1 are all in this segment
		if (k > 0)
		{
			double dd = ddz_at(b, k);
			if (dd > 0.0)
				imp += dd;
		}
	}
	return launch >= LAUNCH_LO && launch <= LAUNCH_HI && imp >= IMPULSE_MIN;
}

static void arc_step(bm_bot_t *b)
{
	// the second difference of the sample before this one is known now
	int i = b->n - 1;
	int landed = 0;
	if (i >= 2)
	{
		double dd = ddz_at(b, i - 1);
		int band = dd >= BAND_LO && dd <= BAND_HI;
		if (band && !b->run_open)
		{
			b->run_open = 1;
			b->run_i0 = i - 1;
		}
		else if (!band && b->run_open)
		{
			b->run_open = 0;
			landed = arc_landed_now(b, b->run_i0, i - 2);
		}
	}
	b->landed = (b->landed << 1) | (landed ? 1u : 0u);
	since_step(&b->s_arc, landed);
}

static void zone_step(const bm_model_t *m, bm_bot_t *b, double x, double y, double z, int fresh)
{
	int zn = zone_at(m, x, y, z, b->zone_valid ? b->zone : 0);
	int change = fresh || zn != b->zone;
	since_step(&b->age, change);
	if (fresh)
	{
		b->n_visits = 1;
		b->visits[0].zone = (short)zn;
		b->visits[0].len = 1;
		b->prev = -1;
	}
	else if (change)
	{
		// A B A with a short B folds back into A
		int nv = b->n_visits;
		if (nv >= 2 && b->visits[nv - 2].zone == zn && b->visits[nv - 1].len <= FLICKER_FRAMES)
		{
			nv--;
			if (b->visits[nv - 1].len < 30000)
				b->visits[nv - 1].len += b->visits[nv].len + 1;
			b->n_visits = nv;
			b->prev = nv >= 2 ? b->visits[nv - 2].zone : -1;
		}
		else
		{
			if (nv == BM_VISITS)
			{
				memmove(b->visits, b->visits + 1, sizeof(b->visits[0]) * (BM_VISITS - 1));
				nv--;
			}
			b->visits[nv].zone = (short)zn;
			b->visits[nv].len = 1;
			b->n_visits = nv + 1;
			b->prev = b->visits[nv - 1].zone;
		}
	}
	else if (b->visits[b->n_visits - 1].len < 30000)
		b->visits[b->n_visits - 1].len += 1;
	b->zone = zn;
	b->zone_valid = 1;
}

void BM_Observe(const bm_model_t *m, bm_bot_t *b, const bm_row_t *r)
{
	const int new_round = r->round != b->round;
	const int joined = !new_round && r->frame == b->frame + 1;
	const double x = r->x, y = r->y, z = r->z;

	// across a hole in one round the turn rate survives, the segment doesn't: frames.turn_rate allows gaps of 3
	if (!new_round && b->frame >= 0 && r->frame - b->frame <= 3)
		b->dyaw = wrap180((double)r->yaw - b->yaw_last) / ((r->frame - b->frame) / 10.0);
	else
		b->dyaw = 0.0;
	b->yaw_last = r->yaw;

	if (new_round)
	{
		b->side = m->S;
		b->has_spawn = 0;
		b->last_vis_frame = -1;
		if (r->t <= SPAWN_T && m->S > 0)
		{
			b->has_spawn = 1;
			b->spawn[0] = x;
			b->spawn[1] = y;
			b->spawn[2] = z;
			double best = 1e30;
			int near = -1;
			for (int s = 0; s < m->S; s++)
			{
				double dx = x - m->spawn[3 * s], dy = y - m->spawn[3 * s + 1], dz = z - m->spawn[3 * s + 2];
				double d = sqrt(dx * dx + dy * dy + dz * dz);
				if (d < best)
				{
					best = d;
					near = s;
				}
			}
			if (near >= 0 && best <= SPAWN_R)
				b->side = near;
		}
	}
	if (!joined)
	{
		b->n = 0;
		b->landed = 0;
		b->run_open = 0;
		b->raw_valid = 0;
		b->s_arc = b->s_still = b->still_dur = b->s_mate = b->s_enemy = b->s_kill = b->s_close = b->age = -1;
		b->seen_n = b->heard_n = -1;
	}

	// a step over MOVE_MAX is a teleport: no speed, so not still either
	int still = 0;
	if (joined)
	{
		const int l = ago(b, 0);
		double step = hypot(x - b->x[l], y - b->y[l]);
		still = step <= MOVE_MAX && step / DT < STILL;
	}

	int w = b->total & (BM_RING - 1);
	b->x[w] = x;
	b->y[w] = y;
	b->z[w] = z;
	b->total++;
	b->n++;

	for (int i = 10; i > 0; i--)
		b->health[i] = b->health[i - 1];
	b->health[0] = r->health < 0.f ? 100.f : r->health;

	arc_step(b);
	since_step(&b->still_dur, !still);
	since_step(&b->s_still, still);
	since_step(&b->s_mate, joined && r->mates_alive < b->mates_last);
	since_step(&b->s_enemy, joined && r->enemies_alive < b->enemies_last);
	since_step(&b->s_kill, r->kills > 0);
	b->mates_last = r->mates_alive;
	b->enemies_last = r->enemies_alive;
	if (r->vis_n > 0)
	{
		b->last_vis_frame = r->frame;
		b->seen_n = b->n - 1;
		memcpy(b->seen, r->ve, sizeof(b->seen));
	}
	if (r->heard)
	{
		b->heard_n = b->n - 1;
		memcpy(b->heard, r->he, sizeof(b->heard));
	}
	b->close_now = r->vis_n > 0 && r->vis_d <= CONTACT_D && r->vis_off <= CONTACT_OFF;
	since_step(&b->s_close, b->close_now);
	zone_step(m, b, x, y, z, !joined);

	b->round = r->round;
	b->frame = r->frame;
}

float BM_ViewOff(float yaw, float pitch, const float pos[3], const float enemy[3])
{
	const double deg = 3.14159265358979323846 / 180.0;
	double vy = yaw * deg, vp = -wrap180(pitch) * deg;
	double tx = (double)enemy[0] - pos[0], ty = (double)enemy[1] - pos[1], tdz = ((double)enemy[2] + CHEST) - ((double)pos[2] + EYE);
	double ty_ = atan2(ty, tx), tp = atan2(tdz, hypot(tx, ty));
	double c = cos(vp) * cos(tp) * cos(vy - ty_) + sin(vp) * sin(tp);
	c = c < -1.0 ? -1.0 : c > 1.0 ? 1.0 : c;
	return (float)(acos(c) / deg);
}

double BM_Heading(const bm_bot_t *b, const bm_row_t *r)
{
	double px, py, pz;
	int a = past(b, 2, &px, &py, &pz);
	int age = a > 1 ? a : 1;
	double vx = ((double)r->x - px) / age / DT, vy = ((double)r->y - py) / age / DT;
	return hypot(vx, vy) >= STILL ? atan2(vy, vx) : (double)r->yaw * (3.14159265358979323846 / 180.0);
}

// ---- features

static inline double clip(double v, double lo, double hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

static inline double min_d(double a, double b)
{
	return a < b ? a : b;
}

static inline double sec(int frames, double cap)
{
	if (frames < 0)
		return 1.0;
	return min_d(frames * DT, cap) / cap;
}

static inline int popcount20(unsigned v)
{
	int n = 0;
	v &= 0xFFFFFu;
	while (v)
	{
		v &= v - 1;
		n++;
	}
	return n;
}

void BM_Features(const bm_model_t *m, const bm_bot_t *b, const bm_row_t *r, float F[BM_NF])
{
	const double PI = 3.14159265358979323846, D2R = PI / 180.0;
	const double x = r->x, y = r->y, z = r->z, t = r->t;
	const double h = BM_Heading(b, r);
	const double c = cos(h), sn = sin(h);
#define EGOX(vx, vy) (c * (vx) + sn * (vy))
#define EGOY(vx, vy) (-sn * (vx) + c * (vy))

	memset(F, 0, sizeof(float) * BM_NF);

	double qx, qy, qz;
	int a;
	a = past(b, 1, &qx, &qy, &qz);
	a = a > 1 ? a : 1;
	double v1x = (x - qx) / a / DT, v1y = (y - qy) / a / DT, z1 = qz;
	a = past(b, 2, &qx, &qy, &qz);
	a = a > 1 ? a : 1;
	double v2x = (x - qx) / a / DT, v2y = (y - qy) / a / DT, z2 = qz;
	a = past(b, 5, &qx, &qy, &qz);
	a = a > 1 ? a : 1;
	double v5x = (x - qx) / a / DT, v5y = (y - qy) / a / DT;
	a = past(b, 10, &qx, &qy, &qz);
	a = a > 1 ? a : 1;
	double v10x = (x - qx) / a / DT, v10y = (y - qy) / a / DT, z10 = qz;

	F[BM_F_SPEED2] = (float)(hypot(v2x, v2y) / 500);
	F[BM_F_SPEED1] = (float)(hypot(v1x, v1y) / 500);
	F[BM_F_SPEED5] = (float)(hypot(v5x, v5y) / 500);
	F[BM_F_SPEED10] = (float)(hypot(v10x, v10y) / 500);
	F[BM_F_V5X] = (float)(EGOX(v5x, v5y) / 500);
	F[BM_F_V5Y] = (float)(EGOY(v5x, v5y) / 500);
	F[BM_F_V10X] = (float)(EGOX(v10x, v10y) / 500);
	F[BM_F_V10Y] = (float)(EGOY(v10x, v10y) / 500);
	F[BM_F_VZ] = (float)((z - z2) / 0.2 / 300);
	const double ddz = z - 2 * z1 + z2;
	F[BM_F_AIR] = ddz >= BAND_LO && ddz <= BAND_HI;
	F[BM_F_DZ1S] = (float)((z - z10) / 100);

	const double yaw = r->yaw * D2R;
	F[BM_F_REL_SIN] = (float)sin(yaw - h);
	F[BM_F_REL_COS] = (float)cos(yaw - h);
	F[BM_F_TURN] = (float)clip(b->dyaw / 360, -2, 2);
	F[BM_F_TURN_ABS] = (float)clip(fabs(b->dyaw) / 360, 0, 2);
	F[BM_F_PITCH] = (float)((double)r->pitch / 45);
	F[BM_F_HEAD_SIN] = (float)sn;
	F[BM_F_HEAD_COS] = (float)c;

	F[BM_F_S_ARC] = (float)sec(b->s_arc, 3.0);
	F[BM_F_ARCS2] = (float)(popcount20(b->landed) / 3.0);
	F[BM_F_STILL_DUR] = (float)(min_d((b->still_dur < 0 ? 0 : b->still_dur) * DT, 3.0) / 3);
	F[BM_F_S_STILL] = (float)sec(b->s_still, 5.0);

	F[BM_F_PRE] = t < 0;
	F[BM_F_T] = (float)clip(t / 30, -0.2, 2);
	F[BM_F_RAMP] = (float)(clip(t, -5, 5) / 5);

	if (r->gun >= 0 && r->gun < 5)
		F[BM_F_G0 + r->gun] = 1.f;
	F[BM_F_ZOOM] = r->fov < 90;
	const double hp = r->health < 0.f ? 100.0 : r->health;
	F[BM_F_HP] = (float)(hp / 100);
	const int back = b->n - 1 < 10 ? b->n - 1 : 10;
	F[BM_F_HFALL] = (float)(min_d(fmax((double)b->health[back] - hp, 0.0), 100) / 50);

	const double mates = r->mates_alive, enemies = r->enemies_alive;
	F[BM_F_MATES] = (float)(mates / 4);
	F[BM_F_ENEMIES] = (float)(enemies / 5);
	F[BM_F_DIFF] = (float)((mates + 1 - enemies) / 3);
	F[BM_F_S_MATE] = (float)sec(b->s_mate, 5.0);
	F[BM_F_S_ENEMY] = (float)sec(b->s_enemy, 5.0);
	F[BM_F_S_KILL] = (float)sec(b->s_kill, 5.0);

	// nearest two mates, their centroid
	int n1 = -1, n2 = -1;
	double d1 = 1e30, d2 = 1e30, sx = 0, sy = 0;
	int near500 = 0;
	for (int i = 0; i < r->n_mates && i < BM_MAX_PEERS; i++)
	{
		const float ddx = r->x - r->mate[i][0], ddy = r->y - r->mate[i][1];
		const double d = sqrtf(ddx * ddx + ddy * ddy);
		sx += r->mate[i][0];
		sy += r->mate[i][1];
		near500 += d < 500.0;
		if (d < d1)
		{
			d2 = d1;
			n2 = n1;
			d1 = d;
			n1 = i;
		}
		else if (d < d2)
		{
			d2 = d;
			n2 = i;
		}
	}
	if (n1 >= 0)
	{
		double rx = (double)r->mate[n1][0] - x, ry = (double)r->mate[n1][1] - y, ax = EGOX(rx, ry), ay = EGOY(rx, ry);
		F[BM_F_M1X] = (float)clip(ax / 1000, -3, 3);
		F[BM_F_M1Y] = (float)clip(ay / 1000, -3, 3);
		F[BM_F_M1D] = (float)(min_d(hypot(ax, ay), 4000) / 2000);
		F[BM_F_MATES_HAS] = 1.f;
		rx = sx / r->n_mates - x;
		ry = sy / r->n_mates - y;
		F[BM_F_CX] = (float)clip(EGOX(rx, ry) / 1000, -3, 3);
		F[BM_F_CY] = (float)clip(EGOY(rx, ry) / 1000, -3, 3);
	}
	if (n2 >= 0)
	{
		double rx = (double)r->mate[n2][0] - x, ry = (double)r->mate[n2][1] - y, ax = EGOX(rx, ry), ay = EGOY(rx, ry);
		F[BM_F_M2X] = (float)clip(ax / 1000, -3, 3);
		F[BM_F_M2Y] = (float)clip(ay / 1000, -3, 3);
		F[BM_F_M2D] = (float)(min_d(hypot(ax, ay), 4000) / 2000);
	}
	F[BM_F_NEAR500] = (float)(near500 / 4.0);

	F[BM_F_VIS_N] = (float)(r->vis_n / 3.0);
	F[BM_F_VIS_HAS] = r->vis_n > 0;
	if (r->vis_n > 0)
	{
		const double rx = (double)r->ve[0] - x, ry = (double)r->ve[1] - y, ax = EGOX(rx, ry), ay = EGOY(rx, ry), d3 = hypot(ax, ay);
		F[BM_F_VIS_EX] = (float)clip(ax / 1000, -3, 3);
		F[BM_F_VIS_EY] = (float)clip(ay / 1000, -3, 3);
		F[BM_F_VIS_ED] = (float)(min_d(d3, 4000) / 2000);
		double ang = fmod(atan2(ry, rx) - yaw + PI, 2 * PI);
		if (ang < 0)
			ang += 2 * PI;
		const double off = fabs(ang - PI) / D2R;
		F[BM_F_VIS_OFF] = (float)(off / 90);
		F[BM_F_VIS_CLOSE] = d3 <= CONTACT_D && off <= CONTACT_OFF;
	}
	if (b->last_vis_frame >= 0)
		F[BM_F_VIS_SINCE] = (float)(min_d((float)((r->frame - b->last_vis_frame) / 10.0f), 5.0) / 5);
	else
	{
		F[BM_F_VIS_SINCE] = 1.f;
		F[BM_F_VIS_NEVER] = 1.f;
	}
	F[BM_F_VIS_S_CLOSE] = (float)sec(b->s_close, 5.0);

	F[BM_F_ZONE_AGE] = (float)sec(b->age, 5.0);
	if (b->has_spawn)
	{
		const double rx = b->spawn[0] - x, ry = b->spawn[1] - y, ax = EGOX(rx, ry), ay = EGOY(rx, ry);
		F[BM_F_SPAWNX] = (float)clip(ax / 2000, -3, 3);
		F[BM_F_SPAWNY] = (float)clip(ay / 2000, -3, 3);
		F[BM_F_SPAWND] = (float)(min_d(hypot(ax, ay), 6000) / 3000);
		F[BM_F_SPAWN_KNOWN] = 1.f;
	}

	for (int ray = 0; ray < 8; ray++)
	{
		const double ang = h + ray * (45.0 * D2R), cr = cos(ang), sr = sin(ang);
		int count = 0;
		for (int k = 1; k <= RAY_STEPS; k++)
		{
			int i, j, kk;
			const double q = k * RAY_STEP;
			if (!cell_index(m, x + q * cr, y + q * sr, z, &i, &j, &kk) || !m->wide[grid_index(m->shape, i, j, kk)])
				break;
			count++;
		}
		F[BM_F_R0 + ray] = (float)count / RAY_STEPS;
	}

	// what humans do in this cell
	int i, j, k;
	const int pre = t < 0;
	const float *cell = m->cell_def + 8 * pre;
	if (cell_index(m, x, y, z, &i, &j, &k) && i / CELL_DIV < m->cell_shape[0] && j / CELL_DIV < m->cell_shape[1] && k / CELL_DIV < m->cell_shape[2])
		cell = m->cell + 8 * (((size_t)pre * m->cell_shape[0] + i / CELL_DIV) * m->cell_shape[1] * m->cell_shape[2] + (size_t)(j / CELL_DIV) * m->cell_shape[2] + k / CELL_DIV);
	F[BM_F_CELL_LOGN] = cell[0];
	F[BM_F_CELL_DIST] = cell[1];
	F[BM_F_CELL_HOP] = cell[2];
	F[BM_F_CELL_HOLD] = cell[3];
	F[BM_F_CELL_STOP] = cell[4];
	F[BM_F_CELL_FLOWX] = (float)EGOX((double)cell[5], (double)cell[6]);
	F[BM_F_CELL_FLOWY] = (float)EGOY((double)cell[5], (double)cell[6]);
	F[BM_F_CELL_COH] = cell[7];

	// the zone's exits: how likely in this context, and which way they lie
	const int phase = t < 0.0 ? 0 : t < 5.0 ? 1 : t < 15.0 ? 2 : t < 30.0 ? 3 : 4;
	const float *ep = m->exit_p + BM_K_NEXT * (((((size_t)b->side * 5 + phase) * (m->Z + 1)) + (b->prev + 1)) * m->Z + b->zone);
	for (int q = 0; q < BM_K_NEXT; q++)
		F[BM_F_LP0 + q] = logf(ep[q] + 0.01f);
	const short *er = m->exit_rank + 6 * b->zone;
	for (int q = 0; q < 3; q++)
	{
		if (er[q] < 0)
			continue;
		const double *cz = m->zone_centre + 3 * er[q];
		const double rx = cz[0] - x, ry = cz[1] - y, ax = EGOX(rx, ry), ay = EGOY(rx, ry);
		double d = hypot(ax, ay);
		d = d > 1.0 ? d : 1.0;
		F[BM_F_E0C + 3 * q] = (float)(ax / d);
		F[BM_F_E0S + 3 * q] = (float)(ay / d);
		F[BM_F_E0D + 3 * q] = (float)(min_d(d, 3000) / 1000);
	}

	// version 2 inputs, director2.new_features
	for (int q = 0; q < r->n_mates && q < BM_MAX_PEERS; q++)
		if (r->mate_gun[q] == 1)
			F[BM_F_MATE_SNIPER] = 1.f;
	for (int g = 0; g < 2; g++)
	{
		const int at_n = g ? b->heard_n : b->seen_n;
		const float *pos = g ? b->heard : b->seen;
		float *o = F + (g ? BM_F_HEARD_X : BM_F_BEL_X);
		if (at_n < 0)
		{
			o[3] = 1.f;		// age
			continue;
		}
		const double rx = (double)pos[0] - x, ry = (double)pos[1] - y, ax = EGOX(rx, ry), ay = EGOY(rx, ry);
		const double age = (b->n - 1 - at_n) * DT;
		o[0] = (float)clip(ax / 1000, -3, 3);
		o[1] = (float)clip(ay / 1000, -3, 3);
		o[2] = (float)(min_d(hypot(ax, ay), 4000) / 2000);
		o[3] = (float)(min_d(age, 10.0) / 10);
		o[4] = (float)exp(-age / 3.0);
		o[5] = 1.f;
	}
	F[BM_F_HEARD_AVAIL] = !(r->flags & BM_ROW_NOFIRE);
	int here = 0, occ[6] = { 0 };
	for (int q = 0; q < r->n_mates && q < BM_MAX_PEERS; q++)
	{
		const int mz = zone_at(m, r->mate[q][0], r->mate[q][1], r->mate[q][2], -1);
		here += mz == b->zone;
		for (int e = 0; e < 6; e++)
			occ[e] += er[e] >= 0 && mz == er[e];
	}
	for (int e = 0; e < 6; e++)
		F[BM_F_OCC0 + e] = (float)(occ[e] / 3.0);
	F[BM_F_OCC_HERE] = (float)(here / 3.0);
	if (phase > 0)
		F[BM_F_PDIFF1 + phase - 1] = (float)((mates + 1 - enemies) / 3);
	for (int k = 0; k < 8; k++)
		F[BM_F_STYLE0 + k] = b->style[k];
	for (int g = 0; g < 2; g++)
	{
		float *lp = F + (g ? BM_F_CONTACTP0 : BM_F_GOALP0);
		float *geo = F + (g ? BM_F_CONTACTGEO0 : BM_F_GOALGEO0);
		const int n_geo = g ? BM_GEO_CONTACT : BM_GEO_GOAL;
		if (!m->goal_p[g])
		{
			for (int q = 0; q <= BM_K_GOAL; q++)
				lp[q] = logf(1.f / (BM_K_GOAL + 1) + 0.01f);
			continue;
		}
		const float *gp = m->goal_p[g] + (BM_K_GOAL + 1) * (((((size_t)b->side * 5 + phase) * (m->Z + 1)) + (b->prev + 1)) * m->Z + b->zone);
		for (int q = 0; q <= BM_K_GOAL; q++)
			lp[q] = logf(gp[q] + 0.01f);
		const short *rk = m->goal_rank[g] + BM_K_GOAL * b->zone;
		for (int q = 0; q < n_geo; q++)
		{
			if (rk[q] < 0)
				continue;
			const double *cz = m->zone_centre + 3 * rk[q];
			const double rx = cz[0] - x, ry = cz[1] - y, ax = EGOX(rx, ry), ay = EGOY(rx, ry);
			double d = hypot(ax, ay);
			d = d > 1.0 ? d : 1.0;
			geo[3 * q] = (float)(ax / d);
			geo[3 * q + 1] = (float)(ay / d);
			geo[3 * q + 2] = (float)(min_d(d, 3000) / 1000);
		}
	}
#undef EGOX
#undef EGOY
}

// ---- the network

void BM_Forward(const bm_model_t *m, const float features[BM_NF], float logits[BM_MAX_OUT])
{
	float a[BM_MAX_WIDTH], o[BM_MAX_WIDTH];
	for (int i = 0; i < m->n_in; i++)
	{
		float v = (features[m->feature[i]] - m->mean[i]) / m->std[i];
		a[i] = v < -10.f ? -10.f : v > 10.f ? 10.f : v;
	}
	for (int l = 0; l < m->n_layers; l++)
	{
		const int ni = m->sizes[l], no = m->sizes[l + 1];
		const float *restrict w = m->W[l];
		float *restrict out = l == m->n_layers - 1 ? logits : o;
		for (int j = 0; j < no; j++)
			out[j] = m->b[l][j];
		for (int i = 0; i < ni; i++)
		{
			const float ai = a[i];
			const float *restrict row = w + (size_t)i * no;
			for (int j = 0; j < no; j++)
				out[j] += ai * row[j];
		}
		if (l < m->n_layers - 1)
			for (int j = 0; j < no; j++)
				a[j] = o[j] > 0.f ? o[j] : 0.f;
	}
}

// ---- deciding

unsigned BM_NavMask(const bm_model_t *m, const bm_row_t *r, double h)
{
	const double c = cos(h), sn = sin(h);
	unsigned mask = 0;
	for (int q = 0; q < BM_K_DISP; q++)
	{
		const double ex = m->centres[2 * q], ey = m->centres[2 * q + 1];
		int i, j, k;
		if (cell_index(m, (double)r->x + c * ex - sn * ey, (double)r->y + sn * ex + c * ey, (double)r->z, &i, &j, &k) && m->wide[grid_index(m->shape, i, j, k)])
			mask |= 1u << q;
	}
	return mask ? mask : (1u << BM_K_DISP) - 1;
}

static int sample(const float *p, int n, float u)
{
	float sum = 0.f;
	for (int i = 0; i < n; i++)
		sum += p[i];
	float v = u * sum, acc = 0.f;
	int last = 0;
	for (int i = 0; i < n; i++)
	{
		if (p[i] <= 0.f)
			continue;
		last = i;
		acc += p[i];
		if (v < acc)
			return i;
	}
	return last;
}

void BM_Decide(const bm_model_t *m, const bm_bot_t *b, const bm_row_t *r, const float *L, const float u[4], bm_decision_t *d, const bm_zone_w_t *zw)
{
	BM_DecideW(m, b, r, L, u, d, zw, NULL);
}

void BM_DispTargets(const bm_model_t *m, const bm_bot_t *b, const bm_row_t *r, double xy[2 * BM_K_DISP])
{
	const double h = BM_Heading(b, r);
	const double c = cos(h), sn = sin(h);
	for (int i = 0; i < BM_K_DISP; i++)
	{
		const double ex = m->centres[2 * i], ey = m->centres[2 * i + 1];
		xy[2 * i] = (double)r->x + c * ex - sn * ey;
		xy[2 * i + 1] = (double)r->y + sn * ex + c * ey;
	}
}

void BM_DecideW(const bm_model_t *m, const bm_bot_t *b, const bm_row_t *r, const float *L, const float u[4], bm_decision_t *d, const bm_zone_w_t *zw,
	const float *dispw)
{
	const double h = BM_Heading(b, r);
	const double c = cos(h), sn = sin(h);
	d->mask = BM_NavMask(m, r, h);

	float p[BM_K_JOINT], top = L[0];
	for (int i = 1; i < BM_K_JOINT; i++)
		top = L[i] > top ? L[i] : top;
	for (int i = 0; i < BM_K_JOINT; i++)
		p[i] = d->mask & (1u << (i % BM_K_DISP)) ? expf(L[i] - top) * (dispw ? dispw[i % BM_K_DISP] : 1.f) : 0.f;
	d->joint = sample(p, BM_K_JOINT, u[0]);
	d->disp = d->joint % BM_K_DISP;
	d->hop = d->joint >= BM_K_DISP;
	d->hold = u[1] < m->hold_given_joint[d->joint];
	d->mode = sample(m->mode_given_joint + BM_K_MODE * d->joint, BM_K_MODE, u[2]);

	const double ex = m->centres[2 * d->disp], ey = m->centres[2 * d->disp + 1];
	d->distance = (float)hypot(ex, ey);
	d->target[0] = (double)r->x + c * ex - sn * ey;
	d->target[1] = (double)r->y + sn * ex + c * ey;
	d->target[2] = r->z;

	d->next_zone = BM_SampleNext(m, b, L, u[3], zw);
}

static inline float zone_mul(const bm_zone_w_t *zw, int zone)
{
	float w = 1.f;
	if (zw)
		for (int i = 0; i < zw->n; i++)
			if (zw->zone[i] == zone)
				w *= zw->mul[i];
	return w;
}

int BM_ZoneAt(const bm_model_t *m, double x, double y, double z, int keep)
{
	return zone_at(m, x, y, z, keep);
}

int BM_SampleNext(const bm_model_t *m, const bm_bot_t *b, const float *L, float u, const bm_zone_w_t *zw)
{
	// a next zone from the exits this zone has
	const short *er = m->exit_rank + 6 * b->zone;
	float q[6];
	float qtop = -1e30f;
	const float *nl = L + BM_K_JOINT;
	for (int i = 0; i < 6; i++)
		if (er[i] >= 0 && nl[i] > qtop)
			qtop = nl[i];
	for (int i = 0; i < 6; i++)
		q[i] = er[i] >= 0 ? expf(nl[i] - qtop) * zone_mul(zw, er[i]) : 0.f;
	return qtop > -1e29f ? er[sample(q, 6, u)] : -1;
}

int BM_SampleGoal(const bm_model_t *m, const bm_bot_t *b, const float *L, int head, float u, const bm_zone_w_t *zw)
{
	const int h = head ? BM_H_CONTACT : BM_H_GOAL5;
	if (!m->goal_rank[head] || m->head_off[h] < 0 || !b->zone_valid || b->zone < 0 || b->zone >= m->Z)
		return -1;
	const short *rk = m->goal_rank[head] + m->k_goal * b->zone;
	const float *g = L + m->head_off[h];
	float p[BM_K_GOAL_MAX], top = -1e30f;
	for (int i = 0; i < m->k_goal; i++)
		if (rk[i] >= 0 && g[i] > top)
			top = g[i];
	if (top < -1e29f)
		return -1;
	for (int i = 0; i < m->k_goal; i++)
		p[i] = rk[i] >= 0 ? expf(g[i] - top) * zone_mul(zw, rk[i]) : 0.f;
	return rk[sample(p, m->k_goal, u)];
}

// The chances the three draws above are made from, for bot_tele_why. The 1 s step: a joint cell and its hop twin summed
void BM_StepWeights(const float *L, unsigned mask, float w[BM_K_DISP])
{
	float top = L[0];
	for (int i = 1; i < BM_K_JOINT; i++)
		top = L[i] > top ? L[i] : top;
	for (int i = 0; i < BM_K_DISP; i++)
		w[i] = mask & (1u << i) ? expf(L[i] - top) + expf(L[i + BM_K_DISP] - top) : 0.f;
}

int BM_NextWeights(const bm_model_t *m, const bm_bot_t *b, const float *L, const bm_zone_w_t *zw, short *zone, float *w)
{
	const short *er = m->exit_rank + 6 * b->zone;
	const float *nl = L + BM_K_JOINT;
	float top = -1e30f;
	int n = 0;
	for (int i = 0; i < 6; i++)
		if (er[i] >= 0 && nl[i] > top)
			top = nl[i];
	for (int i = 0; i < 6; i++)
		if (er[i] >= 0)
		{
			zone[n] = er[i];
			w[n++] = expf(nl[i] - top) * zone_mul(zw, er[i]);
		}
	return n;
}

int BM_GoalWeights(const bm_model_t *m, const bm_bot_t *b, const float *L, int head, const bm_zone_w_t *zw, short *zone, float *w)
{
	const int h = head ? BM_H_CONTACT : BM_H_GOAL5;
	if (!m->goal_rank[head] || m->head_off[h] < 0 || !b->zone_valid || b->zone < 0 || b->zone >= m->Z)
		return 0;
	const short *rk = m->goal_rank[head] + m->k_goal * b->zone;
	const float *g = L + m->head_off[h];
	float top = -1e30f;
	int n = 0;
	for (int i = 0; i < m->k_goal; i++)
		if (rk[i] >= 0 && g[i] > top)
			top = g[i];
	for (int i = 0; i < m->k_goal; i++)
		if (rk[i] >= 0)
		{
			zone[n] = rk[i];
			w[n++] = expf(g[i] - top) * zone_mul(zw, rk[i]);
		}
	return n;
}

// ---- openings (bot_model_open): real human team-rounds per spawn spot, tools/humanmodel/openings.py writes them

int BM_OpenLoad(const char *path, const bm_model_t *m, bm_open_t *o, char *err, int errlen)
{
	char line[256], key[32], val[64];
	int ver = 0, want_spots = -1, spot = -1, left = 0;
	FILE *f = fopen(path, "r");
	memset(o, 0, sizeof(*o));
	if (!f)
	{
		snprintf(err, errlen, "can't open %s", path);
		return 0;
	}
#define OFAIL(...) do { snprintf(err, errlen, __VA_ARGS__); fclose(f); memset(o, 0, sizeof(*o)); return 0; } while (0)
	if (!fgets(line, sizeof(line), f) || sscanf(line, "AQOPEN %d", &ver) != 1 || ver != 1)
		OFAIL("%s: not an openings file", path);
	for (int i = 0; i < 4; i++)
	{
		if (!fgets(line, sizeof(line), f) || sscanf(line, "%31s %63s", key, val) != 2)
			OFAIL("%s: short header", path);
		if (!strcmp(key, "map"))
			snprintf(o->map, sizeof(o->map), "%s", val);
		else if (!strcmp(key, "model"))
			snprintf(o->id, sizeof(o->id), "%s", val);
		else if (!strcmp(key, "t"))
			o->t = (float)atof(val);
		else if (!strcmp(key, "spots"))
			want_spots = atoi(val);
	}
	if (strcmp(o->map, m->map))
		OFAIL("%s: is for map %s", path, o->map);
	if (strcmp(o->id, m->id))
		OFAIL("%s: built for model %s, loaded %s", path, o->id, m->id);
	if (want_spots < 1 || want_spots > BM_OPEN_MAX_SPOTS)
		OFAIL("%s: %d spots", path, want_spots);
	while (fgets(line, sizeof(line), f))
	{
		if (!strncmp(line, "spot ", 5))
		{
			float x, y, z;
			int n;
			if (left || ++spot >= want_spots || sscanf(line + 5, "%f %f %f %d", &x, &y, &z, &n) != 4 || n < 1 || n > BM_OPEN_MAX_ROWS)
				OFAIL("%s: bad spot %d", path, spot);
			o->spot[spot][0] = x;
			o->spot[spot][1] = y;
			o->spot[spot][2] = z;
			left = n;
			continue;
		}
		if (spot < 0 || !left)
			OFAIL("%s: row outside a spot", path);
		int k = 0, at = 0, used, zn;
		const int r = o->n_rows[spot];
		while (sscanf(line + at, "%d%n", &zn, &used) == 1)
		{
			if (k >= BM_OPEN_ROW || zn < 0 || zn >= m->Z)
				OFAIL("%s: bad row %d of spot %d", path, r, spot);
			o->row[spot][r][k++] = (short)zn;
			at += used;
		}
		if (k < 1)
			OFAIL("%s: empty row %d of spot %d", path, r, spot);
		o->row_n[spot][r] = (unsigned char)k;
		o->n_rows[spot]++;
		o->total_rows++;
		left--;
	}
	if (left || spot + 1 != want_spots)
		OFAIL("%s: truncated", path);
#undef OFAIL
	fclose(f);
	o->n_spots = want_spots;
	return 1;
}

int BM_LanesLoad(const char *path, const char *map, bm_lanes_t *o, char *err, int errlen)
{
	char line[2048], key[32], val[64];
	int ver = 0, want_spots = -1, spot = -1, left = 0;
	FILE *f = fopen(path, "r");
	memset(o, 0, sizeof(*o));
	if (!f)
	{
		snprintf(err, errlen, "can't open %s", path);
		return 0;
	}
#define LFAIL(...) do { snprintf(err, errlen, __VA_ARGS__); fclose(f); memset(o, 0, sizeof(*o)); return 0; } while (0)
	if (!fgets(line, sizeof(line), f) || sscanf(line, "AQLANES %d", &ver) != 1 || (ver != 1 && ver != 2))
		LFAIL("%s: not a lanes file", path);
	for (int i = 0; i < 2; i++)
	{
		if (!fgets(line, sizeof(line), f) || sscanf(line, "%31s %63s", key, val) != 2)
			LFAIL("%s: short header", path);
		if (!strcmp(key, "map"))
			snprintf(o->map, sizeof(o->map), "%s", val);
		else if (!strcmp(key, "spots"))
			want_spots = atoi(val);
	}
	if (strcmp(o->map, map))
		LFAIL("%s: is for map %s", path, o->map);
	if (want_spots < 1 || want_spots > BM_LANES_MAX_SPOTS)
		LFAIL("%s: %d spots", path, want_spots);
	while (fgets(line, sizeof(line), f))
	{
		if (!strchr(line, '\n') && !feof(f))
			LFAIL("%s: line too long", path);
		if (!strncmp(line, "spot ", 5))
		{
			float x, y, z;
			int n, rounds;
			if (left || ++spot >= want_spots || sscanf(line + 5, "%f %f %f %d %d", &x, &y, &z, &n, &rounds) != 5 || n < 1 || n > BM_LANES_MAX || rounds < 1)
				LFAIL("%s: bad spot %d", path, spot);
			o->spot[spot][0] = x;
			o->spot[spot][1] = y;
			o->spot[spot][2] = z;
			o->rounds[spot] = rounds;
			left = n;
			continue;
		}
		if (spot < 0 || !left || strncmp(line, "lane ", 5))
			LFAIL("%s: lane outside a spot", path);
		const int l = o->n_lanes[spot];
		float share, sn = 0.f;
		int np, hold = 0, at = 5, used;
		if (sscanf(line + at, "%f%n", &share, &used) != 1 || !(share > 0.f && share <= 1.f))
			LFAIL("%s: bad lane %d of spot %d", path, l, spot);
		at += used;
		if (ver >= 2)
		{
			if (sscanf(line + at, "%f %d%n", &sn, &hold, &used) != 2 || !(sn >= 0.f && sn <= 1.f) || (hold != 0 && hold != 1))
				LFAIL("%s: bad lane %d of spot %d", path, l, spot);
			at += used;
		}
		if (sscanf(line + at, "%d%n", &np, &used) != 1 || np < 2 || np > BM_LANE_PTS)
			LFAIL("%s: bad lane %d of spot %d", path, l, spot);
		at += used;
		for (int p = 0; p < np; p++)
			for (int q = 0; q < 3; q++)
			{
				float v;
				if (sscanf(line + at, "%f%n", &v, &used) != 1 || !(v > -65536.f && v < 65536.f))
					LFAIL("%s: bad point %d of lane %d, spot %d", path, p, l, spot);
				o->pt[spot][l][p][q] = v;
				at += used;
			}
		o->share[spot][l] = share;
		o->sn[spot][l] = sn;
		o->hold[spot][l] = (unsigned char)hold;
		o->n_pts[spot][l] = (unsigned char)np;
		o->n_lanes[spot]++;
		o->total_lanes++;
		left--;
	}
	if (left || spot + 1 != want_spots)
		LFAIL("%s: truncated", path);
#undef LFAIL
	fclose(f);
	o->n_spots = want_spots;
	o->version = ver;
	return 1;
}

int BM_SnzLoad(const char *path, const bm_model_t *m, bm_snz_t *o, char *err, int errlen)
{
	char line[256], key[32], val[64];
	int ver = 0, want = -1;
	FILE *f = fopen(path, "r");
	memset(o, 0, sizeof(*o));
	for (int z = 0; z < BM_SNZ_MAX_ZONES; z++)
		o->lift[z] = 1.f;
	if (!f)
	{
		snprintf(err, errlen, "can't open %s", path);
		return 0;
	}
#define SFAIL(...) do { snprintf(err, errlen, __VA_ARGS__); fclose(f); memset(o, 0, sizeof(*o)); for (int z_ = 0; z_ < BM_SNZ_MAX_ZONES; z_++) o->lift[z_] = 1.f; return 0; } while (0)
	if (!fgets(line, sizeof(line), f) || sscanf(line, "AQSNZ %d", &ver) != 1 || ver != 1)
		SFAIL("%s: not a sniper zones file", path);
	for (int i = 0; i < 3; i++)
	{
		if (!fgets(line, sizeof(line), f) || sscanf(line, "%31s %63s", key, val) != 2)
			SFAIL("%s: short header", path);
		if (!strcmp(key, "map"))
			snprintf(o->map, sizeof(o->map), "%s", val);
		else if (!strcmp(key, "model"))
			snprintf(o->id, sizeof(o->id), "%s", val);
		else if (!strcmp(key, "zones"))
			want = atoi(val);
	}
	if (strcmp(o->map, m->map))
		SFAIL("%s: is for map %s", path, o->map);
	if (strcmp(o->id, m->id))
		SFAIL("%s: built for model %s, loaded %s", path, o->id, m->id);
	if (want < 1 || want > m->Z || want > BM_SNZ_MAX_ZONES)
		SFAIL("%s: %d zones", path, want);
	while (fgets(line, sizeof(line), f))
	{
		int z;
		float lift, share;
		if (sscanf(line, "%d %f %f", &z, &lift, &share) != 3 || z < 0 || z >= m->Z || !(lift >= 0.f && lift < 1000.f) || !(share >= 0.f && share <= 1.f))
			SFAIL("%s: bad zone line %d", path, o->n);
		o->lift[z] = lift;
		o->share[z] = share;
		o->n++;
	}
	if (o->n != want)
		SFAIL("%s: truncated", path);
#undef SFAIL
	fclose(f);
	return 1;
}
