/*
This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
*/

//
// replay.c -- a finished game's recording, steered by a page
//
// This is in no client that people play with. tools/aqweb/build.sh links the engine a second time with this file, for
// the page of a finished game only, and the linker puts the functions here in front of the engine's own (--wrap).
// This engine has no line to any server. It sends nothing, it hears nothing, and there is nothing in it to play but a
// recording.
//
// Its commands are replay_play, replay_seek and replay_pause, which are mvdplay, mvdseek and mvdpause.
//

#include "../client/client.h"
#include "../server/server.h"
#include "../server/mvd/client.h"
#include "system/web.h"

#include <emscripten.h>

void __real_MVD_UpdateClients(mvd_t *mvd);
void __wrap_MVD_UpdateClients(mvd_t *mvd);
void __real_CL_AddEntities(void);
void __wrap_CL_AddEntities(void);
void __real_R_RenderFrame(const refdef_t *fd);
void __wrap_R_RenderFrame(const refdef_t *fd);
void __real_Web_InitCommands(void);
void __wrap_Web_InitCommands(void);
void __wrap_Web_SendPacket(const void *data, size_t len);
size_t __wrap_Web_RecvPacket(void *data, size_t size);
bool __wrap_Web_PacketWaiting(void);

// called by the page
void        Web_ReplayFollow(int slot);
void        Web_ReplayFly(int on, float x, float y, float z, float pitch, float yaw);
void        Web_ReplayThrough(unsigned red, unsigned blue);
void        *Web_ReplaySeat(int slot, int frames);
const float *Web_ReplaySeen(void);

#define DUCKED_MAXZ     4
#define VIEW_HEIGHT     22
#define VIEW_DUCKED     (-2)

// What the page knows of a player whose own view isn't in the recording, frame by frame.
typedef struct {
    int16_t     health, gun, gunframe, fov;
} seat_t;

static int      follow = -1;
static bool     flying;
static vec3_t   fly_origin, fly_angles;
static unsigned through[2];     // players by team, a bit each
static struct {
    seat_t      *frames;
    int         count;
} seats[MAX_CLIENTS];

static const char *const guns[] = {
    "", "v_blast", "v_dual", "v_machn", "v_m4", "v_shotg", "v_cannon", "v_sniper", "v_knife", "v_handgr"
};

void __wrap_Web_SendPacket(const void *data, size_t len)
{
}

size_t __wrap_Web_RecvPacket(void *data, size_t size)
{
    return 0;
}

bool __wrap_Web_PacketWaiting(void)
{
    return false;
}

void __wrap_Web_InitCommands(void)
{
    // before the engine makes them say that there is no server here
    Cmd_AddCommand("replay_play", Cmd_FindFunction("mvdplay"));
    Cmd_AddCommand("replay_seek", Cmd_FindFunction("mvdseek"));
    Cmd_AddCommand("replay_pause", Cmd_FindFunction("mvdpause"));
    __real_Web_InitCommands();
    Cmd_RemoveCommand("connect");
}

EMSCRIPTEN_KEEPALIVE void Web_ReplayFly(int on, float x, float y, float z, float pitch, float yaw)
{
    flying = on;
    VectorSet(fly_origin, x, y, z);
    VectorSet(fly_angles, pitch, yaw, 0);
}

EMSCRIPTEN_KEEPALIVE void Web_ReplayThrough(unsigned red, unsigned blue)
{
    through[0] = red;
    through[1] = blue;
}

// Room for so many frames of a player; the page writes them itself.
EMSCRIPTEN_KEEPALIVE void *Web_ReplaySeat(int slot, int frames)
{
    if (slot < 0 || slot >= MAX_CLIENTS || frames < 1)
        return NULL;
    free(seats[slot].frames);
    seats[slot].frames = calloc(frames, sizeof(seat_t));
    seats[slot].count = seats[slot].frames ? frames : 0;
    return seats[slot].frames;
}

static int find_string(const mvd_t *mvd, int first, int count, const char *what)
{
    for (int i = 1; i < count; i++)
        if (!strcmp(mvd->configstrings[first + i], what))
            return i;
    return 0;
}

// The recording has these players as others saw them. Their own view is made from that and from what the page knows.
static void make_views(mvd_t *mvd, int frame)
{
    for (int i = 0; i < mvd->maxclients; i++) {
        const seat_t *seat = seats[i].frames;
        const edict_t *ent = &mvd->edicts[i + 1];
        mvd_player_t *player = &mvd->players[i];
        player_state_t *ps = &player->ps;

        if (!seat || player == mvd->dummy)
            continue;
        seat += Q_clip(frame, 0, seats[i].count - 1);
        // also the dead, who lie where they fell until the next round, so that the engine doesn't leave them for another
        player->inuse = true;
        memset(ps, 0, sizeof(*ps));
        VectorScale(ent->s.origin, 8, ps->pmove.origin);
        ps->viewangles[YAW] = ent->s.angles[YAW];
        if (!ent->inuse || !ent->s.modelindex || seat->health <= 0) {
            ps->pmove.pm_type = PM_DEAD;
            ps->fov = 90;
            continue;
        }

        ps->viewoffset[2] = ent->solid == SOLID_BBOX && ent->maxs[2] <= DUCKED_MAXZ ? VIEW_DUCKED : VIEW_HEIGHT;
        ps->viewangles[PITCH] = (ent->s.angles[PITCH] > 180 ? ent->s.angles[PITCH] - 360 : ent->s.angles[PITCH]) * 3;
        ps->fov = seat->fov ? seat->fov : 90;
        ps->stats[STAT_HEALTH] = seat->health;
        if (ps->fov < 90)
            ps->stats[STAT_SNIPER_ICON] = find_string(mvd, mvd->csr->images, mvd->csr->max_images,
                                                 ps->fov > 40 ? "scope2x" : ps->fov > 15 ? "scope4x" : "scope6x");
        else if (seat->gun > 0 && seat->gun < q_countof(guns)) {
            ps->gunindex = find_string(mvd, mvd->csr->models, mvd->csr->max_models,
                                       va("models/weapons/%s/tris.md2", guns[seat->gun]));
            ps->gunframe = seat->gunframe;
        }
    }
}

static void update_clients(mvd_t *mvd, int frame)
{
    mvd_player_t *target = follow >= 0 && follow < mvd->maxclients ? &mvd->players[follow] : NULL;
    mvd_client_t *client;

    make_views(mvd, frame);
    // whom the page says; while they are gone it stays where it was
    if (target && target->inuse)
        FOR_EACH_MVDCL(client, mvd)
            if (client->target != target) {
                client->oldtarget = client->target;
                client->target = target;
            }
    __real_MVD_UpdateClients(mvd);
    FOR_EACH_MVDCL(client, mvd)
        client->layout_type = LAYOUT_NONE;
    // or the engine would take the next frame's place from the view made here
    for (int i = 0; i < mvd->maxclients; i++)
        if (seats[i].frames && &mvd->players[i] != mvd->dummy)
            mvd->players[i].inuse = false;
}

void __wrap_MVD_UpdateClients(mvd_t *mvd)
{
    update_clients(mvd, mvd->framenum);
}

EMSCRIPTEN_KEEPALIVE void Web_ReplayFollow(int slot)
{
    mvd_t *mvd;

    if (follow == slot)
        return;
    follow = slot;
    // the engine does this with the next frame, and there is none while the playback stands
    FOR_EACH_MVD(mvd)
        if (mvd->state && mvd->framenum && !mvd->demoseeking)
            update_clients(mvd, mvd->framenum - 1);
}

// From outside nobody's scope narrows the picture. In the page's own place to look from cl_thirdperson is set too, so
// that nobody's gun is in the picture.
void __wrap_CL_AddEntities(void)
{
    __real_CL_AddEntities();
    if (!flying && !cl_thirdperson->integer)
        return;
    cl.fov_x = 90;
    cl.fov_y = V_CalcFov(cl.fov_x, 4, 3);
    Vector4Clear(cl.refdef.screen_blend);
    Vector4Clear(cl.refdef.damage_blend);
    if (!flying)
        return;
    VectorCopy(fly_origin, cl.refdef.vieworg);
    VectorCopy(fly_origin, listener_origin);
    VectorCopy(fly_angles, cl.refdef.viewangles);
    AngleVectors(cl.refdef.viewangles, cl.v_forward, cl.v_right, cl.v_up);
}

// Without the arrows over the heads, for the page writes names there. And players once more in the colour of their team,
// in front of every wall.
static int change_entities(entity_t *list, int count, int most)
{
    int have = 0;

    for (int i = 0; i < count; i++)
        if ((list[i].flags & RF_INDICATOR) != RF_INDICATOR)
            list[have++] = list[i];
    count = have;
    if (!(through[0] | through[1]))
        return count;
    for (int slot = 0; slot < 32; slot++) {
        const centity_t *ent = &cl_entities[slot + 1];
        const int team = through[1] >> slot & 1;
        vec3_t at;

        if (!((through[0] | through[1]) >> slot & 1) || ent->serverframe != cl.frame.number)
            continue;
        // a whole team has one skin, and a body on the floor keeps it
        LerpVector(ent->prev.origin, ent->current.origin, cl.lerpfrac, at);
        for (int i = 0; i < have && count < most; i++) {
            if (!list[i].skin || list[i].skin != cl.clientinfo[slot].skin || DistanceSquared(list[i].origin, at) > 64)
                continue;
            list[count] = list[i];
            list[count].flags = RF_DEPTHHACK | RF_TRANSLUCENT | (team ? RF_SHELL_BLUE : RF_SHELL_RED);
            list[count++].alpha = 0.45f;
        }
    }
    return count;
}

void __wrap_R_RenderFrame(const refdef_t *fd)
{
    // an invalid frame shows the last list again, which is changed already
    if (fd == &cl.refdef && cl.frame.valid)
        cl.refdef.num_entities = change_entities(cl.refdef.entities, cl.refdef.num_entities, MAX_ENTITIES);
    __real_R_RenderFrame(fd);
}

// frame, paused, eye, angles, fields of view, share of the way to the next frame, who, rounds in the gun and spare ones
// (-1 when the recording has none), then for each player whether
// they are in the picture's frame and where
#define SEEN_HEAD   14
static float seen[SEEN_HEAD + 4 * MAX_CLIENTS];

EMSCRIPTEN_KEEPALIVE const float *Web_ReplaySeen(void)
{
    const char *scope = va("if %d xv 0 yv 0 pic %d endif ", STAT_SNIPER_ICON, STAT_SNIPER_ICON);
    bool paused = false;
    int frame = -1;

    // the page shows the rest of what stands on the screen itself
    if (strcmp(cl.configstrings[CS_STATUSBAR], scope))
        Q_strlcpy(cl.configstrings[CS_STATUSBAR], scope, sizeof(cl.configstrings[0]));

    MVD_GetDemoStatus(NULL, &paused, &frame);
    seen[0] = frame;
    seen[1] = paused;
    VectorCopy(cl.refdef.vieworg, seen + 2);
    VectorCopy(cl.refdef.viewangles, seen + 5);
    seen[8] = cl.refdef.fov_x;
    seen[9] = cl.refdef.fov_y;
    seen[10] = cl.lerpfrac;
    seen[11] = cl.frame.clientNum;
    const bool own = follow >= 0 && follow < MAX_CLIENTS && follow == cl.frame.clientNum && !seats[follow].frames;
    seen[12] = own ? cl.frame.ps.stats[STAT_AMMO] : -1;
    seen[13] = own ? cl.frame.ps.stats[STAT_CLIP] : -1;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        const centity_t *ent = &cl_entities[i + 1];
        float *at = seen + SEEN_HEAD + 4 * i;

        at[0] = ent->serverframe == cl.frame.number && ent->current.modelindex;
        LerpVector(ent->prev.origin, ent->current.origin, cl.lerpfrac, at + 1);
    }
    return seen;
}
