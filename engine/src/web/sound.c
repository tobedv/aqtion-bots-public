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
#include "common/zone.h"
#include "client/sound/dma.h"
#include "system/web.h"

#include <emscripten.h>

#ifdef __EMSCRIPTEN_PTHREADS__

// The audio thread plays the ring from where the mixer writes it.
static int js_sound_open(int rate)
{
    atomic_store(&web.sound_rate, 0);
    Web_Post("onSoundOpen", rate, 0, NULL);
    for (int i = 0; i < 200 && !atomic_load(&web.sound_rate); i++)
        Web_Sleep(10000);
    return max(web.sound_rate, 0);
}

#define js_sound_close()        Web_Post("onSoundClose", 0, 0, NULL)
#define js_sound_pause(paused)  Web_Post("onSoundPause", paused, 0, NULL)
#define js_sound_played()       atomic_load(&web.sound_played)

#else

EM_JS(int, js_sound_open, (int rate), {
    return Module.sound.open(rate);
});

EM_JS(void, js_sound_close, (void), {
    Module.sound.close();
});

// frames played since js_sound_open
EM_JS(double, js_sound_played, (void), {
    return Module.sound.played();
});

EM_JS(void, js_sound_write, (int start, const short *data, int frames), {
    Module.sound.write(start, HEAP16.slice(data >> 1, (data >> 1) + frames * 2));
});

EM_JS(void, js_sound_pause, (int paused), {
    Module.sound.pause(!!paused);
});

#endif

static int written;

static sndinitstat_t Init(void)
{
    int rate = js_sound_open(s_khz->integer == 48 ? 48000 : 44100);

    if (!rate)
        return SIS_FAILURE;

    dma.speed = rate;
    dma.channels = 2;
    dma.samples = 0x8000 * 2;
    dma.submission_chunk = 1;
    dma.samplebits = 16;
    dma.buffer = Z_Mallocz(dma.samples * 2);
    dma.samplepos = 0;
    written = 0;
#ifdef __EMSCRIPTEN_PTHREADS__
    Web_Post("onSoundRing", (int)dma.buffer, dma.samples / 2, NULL);
#endif
    return SIS_SUCCESS;
}

static void Shutdown(void)
{
    js_sound_close();
    Z_Freep(&dma.buffer);
}

static void BeginPainting(void)
{
    dma.samplepos = (uint64_t)js_sound_played() * 2 & (dma.samples - 1);
}

// hand the newly painted part of the ring to the audio thread
static void Submit(void)
{
#ifndef __EMSCRIPTEN_PTHREADS__
    int mask = dma.samples / 2 - 1;

    if (s_paintedtime < written || s_paintedtime - written > mask)
        written = max(0, s_paintedtime - mask);

    while (written < s_paintedtime) {
        int pos = written & mask;
        int count = min(s_paintedtime - written, mask + 1 - pos);

        js_sound_write(written, (const short *)dma.buffer + pos * 2, count);
        written += count;
    }
#endif
}

static void Activate(bool active)
{
    js_sound_pause(!active);
}

const snddma_driver_t snddma_web = {
    .name = "web",
    .init = Init,
    .shutdown = Shutdown,
    .begin_painting = BeginPainting,
    .submit = Submit,
    .activate = Activate,
};
