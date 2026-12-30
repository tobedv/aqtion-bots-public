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
// commands.c -- console commands that mean something else on a page, or nothing
//

#include "../client/client.h"
#include "system/web.h"

#include <emscripten.h>

#ifdef __EMSCRIPTEN_PTHREADS__
#define js_leave()              Web_Post("onLeave", 0, 0, NULL)
#define js_state(state, text)   Web_Post("onState", state, 0, text)
#else
EM_JS(void, js_leave, (void), {
    Module.onLeave();
});

EM_JS(void, js_state, (int state, const char *text), {
    Module.onState(state, UTF8ToString(text));
});
#endif

// commands that cannot work on a page, and what they say instead
static const struct {
    const char  *text, *names;
} idle[] = {
    { "Games are chosen on the start page. Type quit to go there.\n",
      " followip passive " },
    { "A browser has no line of its own to other servers.\n",
      " pingservers serverstatus rcon remotemode net_restart showip dns " },
    { "Files made here would be gone when you leave, so this does nothing.\n",
      " screenshot screenshottga screenshotjpg screenshotpng aashot aadump"
      " condump record dumpclients dumpstatusbar dumplayout " },
    { "Your settings are saved without this.\n",
      " writeconfig " },
    { "There is no server in the browser, only the player's side.\n",
      " map demomap gamemap killserver heartbeat autosave save load status"
      " serverinfo setmaster listmasters kick kickban dumpuser dumpents stuff"
      " stuffall stuffcvar printall pickclient sv listsounds addban delban"
      " listbans addblackhole delblackhole listblackholes addstuffcmd"
      " delstuffcmd liststuffcmds addlrconcmd dellrconcmd listlrconcmds"
      " addfiltercmd delfiltercmd listfiltercmds checkcvarbans addcvarban"
      " delcvarban listcvarbans adduserinfoban deluserinfoban"
      " listuserinfobans mvdrecord mvdstop mvdstuff addgtvhost delgtvhost"
      " listgtvhosts addgtvban delgtvban listgtvbans mvdplay mvdconnect"
      " mvdisconnect mvdkill mvdspawn mvdchannels mvdservers mvdcontrol"
      " mvdpause mvdskip mvdseek " },
    { "This does nothing in the browser.\n",
      " recycle setenv " },
};

static xcommand_t   connect_f, link_f, softlink_f, writeconfig_f;
static int          last_state;

static void idle_f(void)
{
    char name[MAX_QPATH];

    Q_snprintf(name, sizeof(name), " %s ", Cmd_Argv(0));
    for (int i = 0; i < q_countof(idle); i++)
        if (strstr(idle[i].names, name))
            Com_Printf("%s", idle[i].text);
}

// quit, disconnect, the menu and any bind on them. The page saves, says
// goodbye to the server and shows the start page, after this frame.
static void leave_f(void)
{
    js_leave();
}

static void connect_here_f(void)
{
    if (strcmp(Cmd_Argv(1), WEB_PEER))
        Com_Printf("%s", idle[0].text);
    else
        connect_f();
}

// Links swap pictures and models. Only the AQ2PRO add-on's own parts may take
// a place, and only the places its menu changes.
static bool own_link(void)
{
    static const char *const places[] = {
        "env", "pics", "sprites", "models/weapons", "models/objects/gibs", "aq2pro.menu"
    };
    char name[MAX_QPATH], target[MAX_QPATH];

    if (Cmd_Argc() != 3 ||
        FS_NormalizePathBuffer(name, Cmd_Argv(1), sizeof(name)) >= sizeof(name) ||
        FS_NormalizePathBuffer(target, Cmd_Argv(2), sizeof(target)) >= sizeof(target))
        return false;
    if (strncmp(target, "aq2pro/", 7) && strcmp(target, "aq2pro_enabled.menu"))
        return false;
    if (!strncmp(name, "pics/", 5))
        return true;
    for (int i = 0; i < q_countof(places); i++)
        if (!strcmp(name, places[i]))
            return true;
    return false;
}

static void link_here_f(void)
{
    if (!own_link())
        Com_Printf("In the browser only the parts of AQ2PRO can be linked.\n");
    else if (Cmd_Argv(0)[0] == 's')
        softlink_f();
    else
        link_f();
}

static xcommand_t replace(const char *name, xcommand_t f)
{
    xcommand_t was = Cmd_FindFunction(name);

    if (Cmd_Exists(name))
        Cmd_RemoveCommand(name);
    Cmd_AddCommand(name, f);
    return was;
}

static void replace_idle(void)
{
    const char *p;
    char *name;

    for (int i = 0; i < q_countof(idle); i++)
        for (p = idle[i].names; *(name = COM_Parse(&p)); )
            if (Cmd_FindFunction(name) != idle_f)
                replace(Z_CopyString(name), idle_f);    // only the pointer is kept
}

void Web_InitCommands(void)
{
    writeconfig_f = Cmd_FindFunction("writeconfig");
    replace_idle();
    connect_f = replace("connect", connect_here_f);
    link_f = replace("link", link_here_f);
    softlink_f = replace("softlink", link_here_f);
    replace("disconnect", leave_f);
    replace("quit", leave_f);
    last_state = cls.state;
}

static char said[MAXPRINTMSG];

static void keep_said(int target, const char *text, size_t len)
{
    Q_strlcpy(said, text, min(len + 1, sizeof(said)));
}

// Bindings, aliases and settings, without a word in the console unless it
// goes wrong: the page calls this every so often.
PAGE_CALL void Web_SaveConfig(void)
{
    static char buffer[MAXPRINTMSG];

    said[0] = 0;
    Com_BeginRedirect(1, buffer, sizeof(buffer) - 1, keep_said);
    Cmd_TokenizeString("writeconfig -a -b -c config", false);
    writeconfig_f();
    Com_EndRedirect();
    if (said[0] && strncmp(said, "Wrote ", 6))
        Com_Printf("%s", said);
}

// Takes in a pack that came while the game runs, without loading the map again.
PAGE_CALL bool Web_AddPack(const char *path)
{
    if (!FS_AddPack(path))
        return false;
    S_RetryMissing();
    R_WaitIdle();
    R_RetryMissing();
    return true;
}

// The last call into the engine. The server hears of it at once and has the
// place free.
PAGE_CALL void Web_Leave(void)
{
    last_state = ca_uninitialized;
    CL_Disconnect(ERR_RECONNECT);
    Com_Quit(NULL, ERR_DISCONNECT);
}

void Web_ReportState(void)
{
    // the renderer brings its own back each time it starts
    if (Cmd_FindFunction("screenshot") != idle_f)
        replace_idle();

    if (cls.state == last_state)
        return;
    last_state = cls.state;
    js_state(last_state, last_state == ca_disconnected ? Com_GetLastError() : "");
}
