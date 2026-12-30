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

#include "shared/shared.h"
#include "common/common.h"
#include "common/cvar.h"
#include "common/zone.h"
#include "client/client.h"
#include "client/keys.h"
#include "client/ui.h"
#include "client/video.h"
#include "refresh/refresh.h"
#include "system/web.h"

#include <emscripten.h>
#include <emscripten/html5_webgl.h>

typedef enum {
    EV_KEY,         // key, down
    EV_MOUSE,       // x, y in canvas pixels, for the menus
    EV_SIZE,        // width, height
    EV_ACTIVE,      // active_t
} event_type_t;

typedef struct {
    event_type_t    type;
    int             a, b;
    double          time;
} event_t;

#define MAX_EVENTS  1024

static event_t  events[MAX_EVENTS];
static _Atomic unsigned events_head, events_tail;
static int      width, height;
static active_t active;
static bool     reopened;

#ifdef __EMSCRIPTEN_PTHREADS__

// these two on the render thread, which was given the canvas (threads.c)
EM_JS(int, js_open, (int samples), {
    const picture = Module.picture;
    const context = GL.createContext(picture.canvas, {
        majorVersion: 2,
        minorVersion: 0,
        alpha: false,
        depth: true,
        stencil: true,
        antialias: samples > 1,
        preserveDrawingBuffer: false,
        powerPreference: 'high-performance',
        desynchronized: true,
        enableExtensionsByDefault: true,
    });
    const gl = picture.gl = GL.getContext(context)?.GLctx;
    if (!gl) return 0;
    const info = gl.getExtension('WEBGL_debug_renderer_info');
    postMessage({ aq: 'onCard', text: String(gl.getParameter(info ? info.UNMASKED_RENDERER_WEBGL : gl.RENDERER)) });
    picture.context = context;
    return context;
});

EM_JS(void, js_close, (void), {
    const picture = Module.picture;
    if (picture.context) GL.deleteContext(picture.context);
    picture.context = 0;
    picture.closed();
});

EM_JS(void, js_swap, (void), {
    Module.picture.swap();
});

#define js_width()          atomic_load(&web.width)
#define js_height()         atomic_load(&web.height)
#define js_grab(grab)       Web_Post("onGrab", grab, 0, NULL)
#define js_copy(text)       Web_Post("onCopy", 0, 0, text)
#define js_fullscreen(on)   (void)0

static _Atomic int      motion_x, motion_y;
static _Atomic double   motion_time;

// Page: whole counts as they come, and when the last of them happened.
EMSCRIPTEN_KEEPALIVE void Web_Motion(int dx, int dy, double time)
{
    atomic_fetch_add(&motion_x, dx);
    atomic_fetch_add(&motion_y, dy);
    atomic_store(&motion_time, time);
}

static bool js_motion(int *dx, int *dy)
{
    *dx = atomic_exchange(&motion_x, 0);
    *dy = atomic_exchange(&motion_y, 0);
    if (!*dx && !*dy)
        return false;
    web_input_taken = max(web_input_taken, atomic_load(&motion_time));
    return true;
}

#else

EM_JS(int, js_open, (int samples), {
    return Module.video.open(GL, samples);
});

EM_JS(void, js_close, (void), {
    Module.video.close(GL);
});

EM_JS(int, js_width, (void), { return Module.canvas.width; });
EM_JS(int, js_height, (void), { return Module.canvas.height; });

EM_JS(void, js_swap, (void), {
    Module.video.swap();
});

EM_JS(void, js_grab, (int grab), {
    Module.input.grab(!!grab);
});

// whole counts since the last call; fractions stay with the page
EM_JS(int, js_motion, (int *dx, int *dy), {
    const m = Module.input.motion();
    HEAP32[dx >> 2] = m[0];
    HEAP32[dy >> 2] = m[1];
    return m[0] || m[1] ? 1 : 0;
});

EM_JS(void, js_copy, (const char *text), {
    Module.input.copy(UTF8ToString(text));
});

EM_JS(void, js_fullscreen, (int on), {
    Module.video.fullscreen(!!on);
});

#endif

// DOM events arrive between frames, where nothing may raise an engine error.
// They wait here until pump_events.
EMSCRIPTEN_KEEPALIVE void Web_Event(int type, int a, int b, double time)
{
    unsigned head = events_head;

    if (head - events_tail < MAX_EVENTS) {
        events[head % MAX_EVENTS] = (event_t){ type, a, b, time };
        events_head = head + 1;
    }
#ifdef __EMSCRIPTEN_PTHREADS__
    Web_Wake();
#endif
}

static void resize(int w, int h)
{
    width = w;
    height = h;
    R_ModeChanged(width, height, 0);
    SCR_ModeChanged();
}

static void pump_events(void)
{
    // the client counts as minimized after its video was shut down, and the
    // page only tells of changes
    if (reopened) {
        reopened = false;
        CL_Activate(active);
    }
    while (events_tail != events_head) {
        // the place is the page's again after the count
        const event_t copy = events[events_tail % MAX_EVENTS], *ev = &copy;

        events_tail++;
        switch (ev->type) {
        case EV_KEY:
#ifdef __EMSCRIPTEN_PTHREADS__
            web_input_taken = max(web_input_taken, ev->time);
#endif
            Key_Event2(ev->a, ev->b, ev->time);
            break;
        case EV_MOUSE:
            UI_MouseEvent(ev->a, ev->b);
            break;
        case EV_SIZE:
            if (ev->a != width || ev->b != height)
                resize(ev->a, ev->b);
            break;
        case EV_ACTIVE:
            active = ev->a;
            CL_Activate(active);
            break;
        }
    }
}

static bool probe(void)
{
    return true;
}

static bool init(void)
{
    r_opengl_config_t cfg = R_GetGLConfig();
    int ctx = js_open(cfg.multisamples);

    if (!ctx || emscripten_webgl_make_context_current(ctx)) {
        Com_SetLastError("This browser gives no WebGL 2 context");
        return false;
    }

    reopened = true;
    return true;
}

static void shutdown(void)
{
    js_close();
    width = height = 0;
}

static char *get_mode_list(void)
{
    return Z_CopyString("desktop");
}

static int get_dpi_scale(void)
{
#ifdef __EMSCRIPTEN_PTHREADS__
    return max(web.dpi_scale, 1);
#else
    return Q_clip(emscripten_get_device_pixel_ratio() + 0.5, 1, 10);
#endif
}

static void set_mode(void)
{
    js_fullscreen(vid_fullscreen->integer);
    resize(js_width(), js_height());
}

static void *get_proc_addr(const char *sym)
{
    return emscripten_webgl_get_proc_address(sym);
}

static void swap_buffers(void)
{
    js_swap();
}

static void swap_interval(int val)
{
}

static void set_clipboard_data(const char *data)
{
    js_copy(data);
}

static bool init_mouse(void)
{
    return true;
}

static void shutdown_mouse(void)
{
    js_grab(false);
}

static void grab_mouse(bool grab)
{
    js_grab(grab);
}

static bool get_mouse_motion(int *dx, int *dy)
{
    return js_motion(dx, dy);
}

const vid_driver_t vid_web = {
    .name = "web",

    .probe = probe,
    .init = init,
    .shutdown = shutdown,
    .pump_events = pump_events,

    .get_mode_list = get_mode_list,
    .get_dpi_scale = get_dpi_scale,
    .set_mode = set_mode,

    .get_proc_addr = get_proc_addr,
    .swap_buffers = swap_buffers,
    .swap_interval = swap_interval,

    .set_clipboard_data = set_clipboard_data,

    .init_mouse = init_mouse,
    .shutdown_mouse = shutdown_mouse,
    .grab_mouse = grab_mouse,
    .get_mouse_motion = get_mouse_motion,
};
