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
// threads.c -- the engine in a thread that never goes back to its event loop,
// and what it needs of the others: sleeping, waking, words to the page
//

#include "shared/shared.h"
#include "common/common.h"
#include "common/cmd.h"
#include "common/cvar.h"
#include "common/files.h"
#include "client/client.h"
#include "system/system.h"
#include "system/web.h"

#include <emscripten.h>
#include <pthread.h>

#define THREAD_STACK    0x400000

web_shared_t    web;
double          web_input_taken;

static double   epoch;
static double   drawn[WEB_PICTURES][2];
static double   input_shown;
static double   next_picture;

/*
===============================================================================

SLEEPING AND WAKING

===============================================================================
*/

double Web_Now(void)
{
    return emscripten_get_now() - epoch;
}

EMSCRIPTEN_KEEPALIVE void Web_Wake(void)
{
    atomic_fetch_add(&web.wake, 1);
    __builtin_wasm_memory_atomic_notify((int *)&web.wake, 1);
}

// Engine thread. A call that came since the last sleep ends this one at once.
void Web_Sleep(int usec)
{
    static int seen;
    static double woke;

    atomic_fetch_add_explicit(&web.busy, (Web_Now() - woke) * 1000, memory_order_relaxed);
    __builtin_wasm_memory_atomic_wait32((int *)&web.wake, seen, usec * 1000LL);
    seen = atomic_load(&web.wake);
    woke = Web_Now();
}

EM_JS(void, js_post, (const char *name, int a, int b, const char *text), {
    postMessage({ aq: UTF8ToString(name), a, b, text: text ? UTF8ToString(text) : null });
});

// The page calls its hook of that name, when it gets to it. Nothing waits.
void Web_Post(const char *name, int a, int b, const char *text)
{
    js_post(name, a, b, text);
}

/*
===============================================================================

THE PAGE'S CALLS

===============================================================================
*/

typedef enum {
    CALL_COMMAND,
    CALL_SAVE,
    CALL_PACK,
    CALL_NAME,
    CALL_LEAVE,
} call_type_t;

#define MAX_CALLS   64

static struct {
    call_type_t type;
    char        *text;
} calls[MAX_CALLS];
static _Atomic unsigned calls_head, calls_tail;

// Page. The engine frees the text. False if it is stuck and the queue full.
EMSCRIPTEN_KEEPALIVE bool Web_Call(int type, char *text)
{
    unsigned head = atomic_load_explicit(&calls_head, memory_order_relaxed);

    if (head - atomic_load(&calls_tail) >= MAX_CALLS) {
        free(text);
        return false;
    }
    calls[head % MAX_CALLS].type = type;
    calls[head % MAX_CALLS].text = text;
    atomic_store(&calls_head, head + 1);
    Web_Wake();
    return true;
}

// for the page when it goes away and cannot wait for a message
static void keep_config(void)
{
    static char text[0x40000];
    FILE *fp;
    size_t len;

    Web_SaveConfig();
    if (!(fp = fopen(va("%s/configs/config.cfg", fs_gamedir), "r")))
        return;
    len = fread(text, 1, sizeof(text) - 1, fp);
    text[len] = 0;
    fclose(fp);
    web.saved_text = (int)text;
    atomic_fetch_add(&web.saved, 1);
    Web_Post("onSaved", 0, 0, NULL);
}

static void run_calls(void)
{
    unsigned tail;

    while ((tail = atomic_load_explicit(&calls_tail, memory_order_relaxed)) != atomic_load(&calls_head)) {
        call_type_t type = calls[tail % MAX_CALLS].type;
        char *text = calls[tail % MAX_CALLS].text;

        atomic_store(&calls_tail, tail + 1);
        switch (type) {
        case CALL_COMMAND:
            Web_Command(text);
            break;
        case CALL_SAVE:
            keep_config();
            break;
        case CALL_PACK:
            Web_AddPack(text);
            break;
        case CALL_NAME:
            Web_SetName(text);
            break;
        case CALL_LEAVE:
            Web_Leave();
            break;
        }
        free(text);
    }
}

/*
===============================================================================

PICTURES

===============================================================================
*/

void Web_WakeRender(void)
{
    atomic_fetch_add(&web.render, 1);
    __builtin_wasm_memory_atomic_notify((int *)&web.render, -1);
}

// Engine: may the next picture be made? With the screen, when it asks, and
// with at most one unfinished before it; else when the last one is done.
bool Web_PictureWanted(void)
{
    if (atomic_load(&web.with_screen))
        return atomic_load(&web.wanted) && atomic_load(&web.drawing) < 2;
    return !atomic_load(&web.drawing) && Web_Now() >= next_picture;
}

void Web_PictureTaken(void)
{
    double now = Web_Now();

    atomic_store(&web.wanted, 0);
    // keeps the pace over many pictures, but never runs to catch up
    next_picture = max(next_picture + web.pause * 0.001, now);
    input_shown = web_input_taken;
}

// Render thread, after each picture.
EMSCRIPTEN_KEEPALIVE void Web_PictureDrawn(void)
{
    double *d = drawn[(unsigned)web.pictures % WEB_PICTURES];

    d[0] = Web_Now();
    d[1] = input_shown;
    atomic_fetch_add(&web.pictures, 1);
}

EM_JS(void, js_canvas_size, (int width, int height), {
    Module.picture.canvas.width = width;
    Module.picture.canvas.height = height;
});

void Web_CanvasSize(int width, int height)
{
    js_canvas_size(width, height);
}

// The render thread. A browser shows what was drawn when the thread goes back
// to its event loop, and there is no other way to say "show it": so this one
// lives in its event loop, and is called for each picture. `at` is `web`.
EM_JS(void, js_render_thread, (web_shared_t *at), {
    const word = at >> 2;
    const [WAKE, RENDER, WITH_SCREEN, WANTED, DRAWING] = [word, word + 1, word + 13, word + 15, word + 16];
    const NOTHING = 0;
    const PICTURE = 1;
    // of a refresh, at most this long for the engine to make the picture in
    const MOST_MS = 5;
    const wakeEngine = () => {
        Atomics.add(HEAP32, WAKE, 1);
        Atomics.notify(HEAP32, WAKE, 1);
    };

    // the chip's work is known to be done only from one task to the next
    const fences = [];
    const again = new MessageChannel();
    let asking = false;
    const ask = () => {
        asking = false;
        const gl = Module.picture.gl;
        let done = 0;
        while (gl && fences.length && gl.getSyncParameter(fences[0], gl.SYNC_STATUS) === gl.SIGNALED) {
            gl.deleteSync(fences.shift());
            done++;
        }
        if (done) {
            Atomics.sub(HEAP32, DRAWING, done);
            wakeEngine();
        }
        if (!fences.length) return;
        if (!done) Atomics.wait(HEAP32, RENDER, Atomics.load(HEAP32, RENDER), 0.2);
        asking = true;
        again.port2.postMessage(0);
    };
    again.port1.onmessage = ask;

    Module.picture = {
        swap() {
            const gl = this.gl;
            fences.push(gl.fenceSync(gl.SYNC_GPU_COMMANDS_COMPLETE, 0));
            Atomics.add(HEAP32, DRAWING, 1);
            gl.flush();
            _Web_PictureDrawn();
            if (!asking) {
                asking = true;
                again.port2.postMessage(0);
            }
        },
        closed() {
            Atomics.sub(HEAP32, DRAWING, fences.length);
            fences.length = 0;
            this.gl = undefined;
        },
    };

    async function listen() {
        for (;;) {
            const seen = Atomics.load(HEAP32, RENDER);
            if (_Web_RenderStep() !== NOTHING) continue;
            const w = Atomics.waitAsync(HEAP32, RENDER, seen);
            if (w.async) await w.value;
        }
    }

    // the picture is made inside the refresh, with the newest input, and leaves with it
    function onRefresh() {
        requestAnimationFrame(onRefresh);
        if (!Atomics.load(HEAP32, WITH_SCREEN) || !Module.picture.gl || Atomics.load(HEAP32, DRAWING) > 1) return;
        Atomics.store(HEAP32, WANTED, 1);
        wakeEngine();
        const until = performance.now() + MOST_MS;
        for (;;) {
            const seen = Atomics.load(HEAP32, RENDER);
            const did = _Web_RenderStep();
            if (did === PICTURE) return;
            const left = until - performance.now();
            if (left <= 0) return;
            if (did === NOTHING) Atomics.wait(HEAP32, RENDER, seen, left);
        }
    }

    addEventListener('message', ({ data }) => {
        if (!data.aqCanvas) return;
        const canvas = Module.picture.canvas = data.aqCanvas;
        canvas.addEventListener('webglcontextlost', () => postMessage({ aq: 'onPictureLost' }));
        listen();
        requestAnimationFrame(onRefresh);
    });
    postMessage({ aq: 'onCanvasWanted' });
});

static void *render_main(void *arg)
{
    js_render_thread(&web);
    emscripten_exit_with_live_runtime();
}

/*
===============================================================================

START AND END

===============================================================================
*/

static int      start_argc;
static char     **start_argv;

static void *engine_main(void *arg)
{
    Qcommon_Init(start_argc, start_argv);
    Web_InitCommands();
    keep_config();
    Web_Post("onStarted", 0, 0, NULL);

    while (1) {
        run_calls();
        Qcommon_Frame();
        Web_ReportState();
    }
}

EM_JS(double, js_epoch, (void), {
    return performance.timeOrigin;
});

EMSCRIPTEN_KEEPALIVE web_shared_t *Web_Shared(void)
{
    return &web;
}

// Page. `argv` lies on its stack, so it is copied.
int Web_StartThreads(int argc, char **argv)
{
    pthread_attr_t attr;
    pthread_t render, engine;

    epoch = js_epoch();
    web.drawn = (int)drawn;
    start_argc = argc;
    start_argv = malloc(argc * sizeof(*argv));
    for (int i = 0; i < argc; i++)
        start_argv[i] = strdup(argv[i]);

    RT_WebStart();
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, THREAD_STACK);
    if (pthread_create(&render, &attr, render_main, NULL) || pthread_create(&engine, &attr, engine_main, NULL))
        Web_Post("onStopped", 0, 0, "This browser starts no threads");
    pthread_attr_destroy(&attr);
    // a return would end the program and the threads with it
    emscripten_exit_with_live_runtime();
}

void Web_StopEngine(const char *error)
{
    Web_Post("onStopped", 0, 0, error);
    atomic_store(&web.stopped, 1);
    pthread_exit(NULL);
}
