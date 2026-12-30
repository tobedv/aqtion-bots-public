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
// The browser's side of http.c: a missing map is one pack file the page
// fetches; nothing else is downloaded while connected.
//

#include "../client/client.h"
#include "system/web.h"

#include <emscripten.h>

#ifdef __EMSCRIPTEN_PTHREADS__
#define js_fetch_map(name)  Web_Post("fetchMap", 0, 0, name)
#else
EM_JS(void, js_fetch_map, (const char *name), {
    Module.fetchMap(UTF8ToString(name));
});
#endif

static dlqueue_t *map_entry;
static _Atomic int map_result;

// called by the page when the pack is in place (1) or could not be had (-1)
EMSCRIPTEN_KEEPALIVE void Web_MapFetched(int result)
{
    map_result = result;
}

EMSCRIPTEN_KEEPALIVE void Web_MapProgress(int percent, int bytes)
{
    cls.download.percent = percent;
    cls.download.position = bytes;
}

void HTTP_Init(void)
{
}

void HTTP_Shutdown(void)
{
}

void HTTP_SetServer(const char *url)
{
}

void HTTP_CleanupDownloads(void)
{
    map_entry = NULL;
    map_result = 0;
}

int HTTP_QueueDownload(const char *path, dltype_t type)
{
    char name[MAX_QPATH];
    int ret;

    // not ENOSYS: that would start a download from the game server
    if (type != DL_MAP)
        return Q_ERR(ENOENT);

    ret = CL_QueueDownload(path, type);
    if (ret)
        return ret;

    map_entry = LIST_LAST(dlqueue_t, &cls.download.queue, entry);
    map_entry->state = DL_RUNNING;
    map_result = 0;
    cls.download.current = map_entry;
    COM_StripExtension(name, COM_SkipPath(path), sizeof(name));
    js_fetch_map(name);
    return Q_ERR_SUCCESS;
}

void HTTP_RunDownloads(void)
{
    if (!map_entry || !map_result)
        return;

    if (map_result < 0)
        Com_EPrintf("Couldn't fetch %s\n", map_entry->path);
    else
        CL_RestartFilesystem(false);

    CL_FinishDownload(map_entry);
    map_entry = NULL;
    map_result = 0;
    cls.download.current = NULL;
    cls.download.percent = 0;
    cls.download.position = 0;

    CL_RequestNextDownload();
}
