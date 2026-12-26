// botlib_los.c -- line-of-sight replay for demo analysis (sv botlos <in> <out>).
//
// <in>: text, one row per alive player per frame: frame client team x y z.
// <out>: csv rows "frame,a,b,bits" written when the visibility of the ordered
// enemy pair (a sees b) changes; bits 1 = eye to eye, 2 = eye to chest.

#include "../g_local.h"
#include "botlib.h"

#define LOS_MAX_CLIENTS 32
#define LOS_EYE 22.f
#define LOS_CHEST 11.f

typedef struct
{
	int client, team;
	vec3_t org;
} los_row_t;

static int BOTLIB_LOS_Bit(const vec3_t from, const vec3_t to)
{
	trace_t tr = gi.trace(from, NULL, NULL, to, NULL, MASK_SHOT);
	return tr.fraction >= 1.0f;
}

void BOTLIB_LOS_Replay(const char* in_path, const char* out_path)
{
	FILE* in = fopen(in_path, "r");
	FILE* out = fopen(out_path, "w");
	if (!in || !out)
	{
		gi.dprintf("botlos: cannot open %s / %s\n", in_path, out_path);
		if (in) fclose(in);
		if (out) fclose(out);
		return;
	}

	static unsigned char state[LOS_MAX_CLIENTS][LOS_MAX_CLIENTS];
	memset(state, 0, sizeof(state));
	fprintf(out, "frame,a,b,bits\n");

	los_row_t rows[LOS_MAX_CLIENTS];
	int nrows = 0, cur = -1, frames = 0, traces = 0;
	char line[256];
	qboolean eof = false;

	while (!eof)
	{
		int frame = 0, client, team;
		float x, y, z;
		qboolean got = false;
		if (fgets(line, sizeof(line), in))
			got = sscanf(line, "%d %d %d %f %f %f", &frame, &client, &team, &x, &y, &z) == 6;
		else
			eof = true;

		if ((eof || (got && frame != cur)) && nrows > 0)
		{
			unsigned char now[LOS_MAX_CLIENTS][LOS_MAX_CLIENTS];
			memset(now, 0, sizeof(now));
			for (int i = 0; i < nrows; i++)
				for (int j = 0; j < nrows; j++)
				{
					if (rows[i].team == rows[j].team || rows[i].client == rows[j].client)
						continue;
					vec3_t eye, tgt;
					VectorCopy(rows[i].org, eye);
					eye[2] += LOS_EYE;
					VectorCopy(rows[j].org, tgt);
					tgt[2] += LOS_EYE;
					int bits = BOTLIB_LOS_Bit(eye, tgt);
					tgt[2] = rows[j].org[2] + LOS_CHEST;
					bits |= BOTLIB_LOS_Bit(eye, tgt) << 1;
					traces += 2;
					now[rows[i].client][rows[j].client] = bits;
				}
			for (int a = 0; a < LOS_MAX_CLIENTS; a++)
				for (int b = 0; b < LOS_MAX_CLIENTS; b++)
					if (now[a][b] != state[a][b])
					{
						fprintf(out, "%d,%d,%d,%d\n", cur, a, b, now[a][b]);
						state[a][b] = now[a][b];
					}
			frames++;
			nrows = 0;
		}
		if (got)
		{
			cur = frame;
			if (nrows < LOS_MAX_CLIENTS && client >= 0 && client < LOS_MAX_CLIENTS)
			{
				rows[nrows].client = client;
				rows[nrows].team = team;
				VectorSet(rows[nrows].org, x, y, z);
				nrows++;
			}
		}
	}
	fclose(in);
	fclose(out);
	gi.dprintf("botlos done %s frames %d traces %d\n", out_path, frames, traces);
}
