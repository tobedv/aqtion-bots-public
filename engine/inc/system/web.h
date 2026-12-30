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

#pragma once

// What the page may call by itself only while the engine runs on the page's
// own thread; else it asks with Web_Call.
#ifdef __EMSCRIPTEN_PTHREADS__
#define PAGE_CALL
#else
#define PAGE_CALL   EMSCRIPTEN_KEEPALIVE
#endif

#ifdef __EMSCRIPTEN_PTHREADS__
#include <stdatomic.h>

// The engine and the renderer run in threads of their own. What they, the
// page, the network worker and the audio thread tell each other lies here,
// where all of them can read it. Words by number in src/web/page/shared.js.
typedef struct {
    _Atomic int     wake;           // the engine sleeps on it
    _Atomic int     render;         // the render thread sleeps on it
    _Atomic int     packets_in, packets_read;       // counters of the two queues
    _Atomic int     packets_out, packets_sent;
    int             in, out;        // where the queues are
    int             packets, stride;                // how many, and bytes for each
    _Atomic int     width, height;  // of the picture, in the screen's own pixels
    _Atomic int     dpi_scale;
    _Atomic int     with_screen;    // a picture for each refresh, else as many as `pause` allows
    _Atomic int     pause;          // us between two pictures
    _Atomic int     wanted;         // the screen has refreshed and wants a picture
    _Atomic int     drawing;        // pictures the graphics chip has not finished
    _Atomic int     sound_rate;     // 0: not known yet, below: no sound
    _Atomic int     sound_played;   // frames
    _Atomic int     saved;          // counts what Web_SaveConfig has written
    int             saved_text;
    _Atomic int     stopped;
    _Atomic int     pictures;       // counter of `drawn`
    int             drawn;          // where: PICTURES pairs of time and newest input in it
    _Atomic int     busy;           // us the engine has worked, from time to time over the top
    _Atomic int     net_left;       // the network worker has said goodbye
} web_shared_t;

extern web_shared_t web;

#define WEB_PACKETS     256
#define WEB_PICTURES    1024

typedef struct {
    int         len;
    int         pad;
    double      time, input;        // out: when it was made, newest input in it
    byte        data[4096];
} web_packet_t;

void    Web_Wake(void);
void    Web_Sleep(int usec);
double  Web_Now(void);              // ms on the page's clock
void    Web_Post(const char *name, int a, int b, const char *text);
int     Web_StartThreads(int argc, char **argv);
void    Web_StopEngine(const char *error) q_noreturn;
void    Web_WakeRender(void);
bool    Web_PictureWanted(void);
void    Web_PictureTaken(void);
void    Web_CanvasSize(int width, int height);
extern double   web_input_taken;

// refresh/thread.c
void    RT_WebStart(void);
int     Web_RenderStep(void);
#else
// true while the page is inside a call that may draw a frame
bool    Web_DrawNow(void);
#endif

// packets of the one game connection, carried by the page
size_t  Web_RecvPacket(void *data, size_t size);
void    Web_SendPacket(const void *data, size_t len);
bool    Web_PacketWaiting(void);
void    Web_NetReset(void);

// the one address the engine may connect to; PEER in src/web/page/client.js
#define WEB_PEER    "192.0.2.1:27910"

void    Web_InitCommands(void);
void    Web_ReportState(void);

// called by the page
void        Web_Frame(int draw);
void        Web_Event(int type, int a, int b, double time);
void        Web_Command(const char *text);
void        Web_SaveConfig(void);
void        Web_Leave(void);
bool        Web_AddPack(const char *path);
const char  *Web_Cvar(const char *name);
void        *Web_PacketBuffer(void);
void        Web_PacketCommit(size_t len);
void        Web_MapFetched(int result);
void        Web_MapProgress(int percent, int bytes);
void        Web_SetName(const char *name);
