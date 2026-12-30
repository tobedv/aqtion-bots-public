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
#include "common/cmd.h"
#include "common/common.h"
#include "common/cvar.h"
#include "common/files.h"
#include "system/system.h"
#include "system/web.h"

#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <emscripten.h>

cvar_t  *sys_basedir;
cvar_t  *sys_libdir;
cvar_t  *sys_homedir;

#ifdef __EMSCRIPTEN_PTHREADS__
static void js_print(const char *text, size_t len)
{
    char line[MAXPRINTMSG];

    Q_strlcpy(line, text, min(len + 1, sizeof(line)));
    Web_Post("onText", 0, 0, line);
}
#else
static bool draw_now;

EM_JS(void, js_print, (const char *text, size_t len), {
    Module.onText(UTF8ToString(text, len));
});

EM_JS(void, js_stopped, (const char *text), {
    Module.onStopped(text ? UTF8ToString(text) : null);
});
#endif

void Sys_DebugBreak(void)
{
    emscripten_debugger();
}

// same clock as the time stamps of the browser's input events
#ifdef __EMSCRIPTEN_PTHREADS__
unsigned Sys_Milliseconds(void)
{
    return Web_Now();
}

uint64_t Sys_Microseconds(void)
{
    return Web_Now() * 1000;
}

void Sys_Sleep(int msec)
{
    if (msec)
        Web_Sleep(Q_clip(msec, 1, 100) * 1000);
}
#else
unsigned Sys_Milliseconds(void)
{
    return emscripten_get_now();
}

uint64_t Sys_Microseconds(void)
{
    return emscripten_get_now() * 1000;
}

void Sys_Sleep(int msec)
{
}
#endif

const char *Sys_ErrorString(int err)
{
    return strerror(err);
}

bool Sys_SetNonBlock(int fd, bool nb)
{
    return true;
}

void Sys_AddDefaultConfig(void)
{
}

void Sys_Init(void)
{
    sys_basedir = Cvar_Get("basedir", DATADIR, CVAR_NOSET);
    sys_homedir = Cvar_Get("homedir", HOMEDIR, CVAR_NOSET);
    sys_libdir = Cvar_Get("libdir", LIBDIR, CVAR_NOSET);
}

void Sys_Quit(void)
{
#ifdef __EMSCRIPTEN_PTHREADS__
    Web_StopEngine(NULL);
#else
    js_stopped(NULL);
    exit(EXIT_SUCCESS);
#endif
}

void Sys_Error(const char *error, ...)
{
    va_list     argptr;
    char        text[MAXERRORMSG];

    va_start(argptr, error);
    Q_vsnprintf(text, sizeof(text), error, argptr);
    va_end(argptr);

#ifdef __EMSCRIPTEN_PTHREADS__
    Web_StopEngine(text);
#else
    js_stopped(text);
    exit(EXIT_FAILURE);
#endif
}

void Sys_RunConsole(void)
{
}

void Sys_ConsoleOutput(const char *text, size_t len)
{
    js_print(text, len);
}

void Sys_SetConsoleTitle(const char *title)
{
}

void Sys_SetConsoleColor(color_index_t color)
{
}

void Sys_LoadHistory(void)
{
}

void Sys_SaveHistory(void)
{
}

void *Sys_LoadLibrary(const char *path, const char *sym, void **handle)
{
    *handle = NULL;
    Com_SetLastError("There are no libraries in the browser");
    return NULL;
}

void Sys_FreeLibrary(void *handle)
{
}

void *Sys_GetProcAddress(void *handle, const char *sym)
{
    return NULL;
}

void Sys_ListFiles_r(listfiles_t *list, const char *path, int depth)
{
    struct dirent *ent;
    struct stat st;
    char fullpath[MAX_OSPATH];
    char *name;
    DIR *dir;

    if (list->count >= MAX_LISTED_FILES || !(dir = opendir(path)))
        return;

    while (list->count < MAX_LISTED_FILES && (ent = readdir(dir))) {
        if (ent->d_name[0] == '.')
            continue;
        if (Q_concat(fullpath, sizeof(fullpath), path, "/", ent->d_name) >= sizeof(fullpath))
            continue;
        if (stat(fullpath, &st) == -1)
            continue;

        // pattern search implies recursive search
        if ((list->flags & (FS_SEARCH_BYFILTER | FS_SEARCH_RECURSIVE))
            && S_ISDIR(st.st_mode) && depth < MAX_LISTED_DEPTH) {
            Sys_ListFiles_r(list, fullpath, depth + 1);
            if (list->count >= MAX_LISTED_FILES)
                break;
        }

        if (list->flags & FS_SEARCH_DIRSONLY ? !S_ISDIR(st.st_mode) : !S_ISREG(st.st_mode))
            continue;

        if (list->filter) {
            if (list->flags & FS_SEARCH_BYFILTER) {
                if (!FS_WildCmp(list->filter, fullpath + list->baselen))
                    continue;
            } else if (!FS_ExtCmp(list->filter, ent->d_name)) {
                continue;
            }
        }

        name = fullpath + list->baselen;
        if (list->flags & FS_SEARCH_STRIPEXT) {
            *COM_FileExtension(name) = 0;
            if (!*name)
                continue;
        }

        list->files = FS_ReallocList(list->files, list->count + 1);
        if (list->flags & FS_SEARCH_EXTRAINFO)
            list->files[list->count++] = FS_CopyInfo(name, st.st_size, st.st_ctime, st.st_mtime);
        else
            list->files[list->count++] = FS_CopyString(name);
    }

    closedir(dir);
}

#ifndef __EMSCRIPTEN_PTHREADS__
bool Web_DrawNow(void)
{
    return draw_now;
}

// One pass of the main loop. The page decides when, and whether this
// pass may draw.
EMSCRIPTEN_KEEPALIVE void Web_Frame(int draw)
{
    draw_now = draw;
    Qcommon_Frame();
    draw_now = false;
    Web_ReportState();
}
#endif

PAGE_CALL void Web_Command(const char *text)
{
    Cbuf_AddText(&cmd_buffer, text);
}

EMSCRIPTEN_KEEPALIVE const char *Web_Cvar(const char *name)
{
    return Cvar_VariableString(name);
}

// The site knows its players by name, so neither a config nor a key changes it here.
PAGE_CALL void Web_SetName(const char *name)
{
    cvar_t *var = Cvar_Get("name", "unnamed", CVAR_USERINFO);

    Cvar_SetByVar(var, name, FROM_CODE);
    var->flags |= CVAR_ROM;
}

int main(int argc, char **argv)
{
#ifdef __EMSCRIPTEN_PTHREADS__
    return Web_StartThreads(argc, argv);
#else
    Qcommon_Init(argc, argv);
    Web_InitCommands();
    return 0;
#endif
}
