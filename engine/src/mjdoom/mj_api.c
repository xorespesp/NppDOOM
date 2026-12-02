//
// MJDOOM entry points (mjdoom.h): engine lifetime, host callbacks, key queue.
//
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>

#include "doomtype.h"
#include "m_argv.h"
#include "m_misc.h"
#include "mj_internal.h"

void D_DoomMain(void);
void D_RunFrame(void);

mj_host_t MJ_Host;
mj_options_t MJ_Options;

typedef enum { MJ_STATE_IDLE, MJ_STATE_RUNNING, MJ_STATE_STOPPED } mj_state_t;
static mj_state_t state = MJ_STATE_IDLE;

// Target of `MJ_Exit`; armed on every entry from the host.
static jmp_buf exit_jump;

#define KEY_QUEUE_SIZE 64
static struct { int pressed, key, ch; } key_queue[KEY_QUEUE_SIZE];
static unsigned int key_read, key_write;

int MJ_GetApiVersion(void)
{
    return MJ_API_VERSION;
}

// UTF-8 path of the module MJDOOM is built into, as Doom's file functions expect. (a DLL, or the host executable when linked in)
// As `argv[0]` it anchors Doom's exe-relative lookups. (IWADs, autoload)
static char *ModulePath(void)
{
    HMODULE module = NULL;
    wchar_t path[MAX_PATH] = L"mjdoom";
    char *result;

    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)&ModulePath, &module))
    {
        GetModuleFileNameW(module, path, MAX_PATH);
    }
    result = M_ConvertWideToUtf8(path);
    return result != NULL ? result : M_StringDuplicate("mjdoom");
}

// Exactly one IWAD source, a known `MJ_GAME_*`, and in-memory data that WAD offsets (i32) can reach.
static boolean IsValidIwad(const mj_options_t *opts)
{
    if ((opts->iwad_path == NULL) == (opts->iwad_data == NULL))
    {
        return false;
    }
    return opts->iwad_game >= MJ_GAME_AUTO && opts->iwad_game <= MJ_GAME_HACX
        && (opts->iwad_data == NULL || opts->iwad_size >= 0);
}

int MJ_Create(const mj_host_t *host, const mj_options_t *opts)
{
    if (state != MJ_STATE_IDLE || host == NULL || host->present == NULL || opts == NULL || !IsValidIwad(opts))
    {
        return 0;
    }

    MJ_Host = *host;
    state = MJ_STATE_RUNNING;
    if (setjmp(exit_jump) != 0)
    {
        return 0;
    }

    MJ_Options = *opts;
    MJ_Options.iwad_path = NULL;
    MJ_Options.config_dir = opts->config_dir ? M_StringDuplicate(opts->config_dir) : NULL;
    MJ_Options.argc = 0;
    MJ_Options.argv = NULL;

    // Doom reads `myargv` for the whole session (`M_CheckParm`), so it owns copies of every string.
    // An IWAD file goes in as `-iwad`, while the in-memory one is picked up by `D_FindIWAD` without it.
    const int extra = (opts->argv != NULL && opts->argc > 0) ? opts->argc : 0;
    myargc = 0;
    myargv = malloc((3 + extra) * sizeof(char *));
    myargv[myargc++] = ModulePath();
    if (opts->iwad_path != NULL)
    {
        myargv[myargc++] = M_StringDuplicate("-iwad");
        myargv[myargc++] = M_StringDuplicate(opts->iwad_path);
    }
    for (int i = 0; i < extra; ++i)
    {
        myargv[myargc++] = M_StringDuplicate(opts->argv[i]);
    }

    M_FindResponseFile();
    M_SetExeDir();
    D_DoomMain();   // returns before the frame loop, see `D_DoomLoop`
    return 1;
}

int MJ_Tick(void)
{
    if (state != MJ_STATE_RUNNING)
    {
        return 0;
    }
    if (setjmp(exit_jump) != 0)
    {
        return 0;
    }

    D_RunFrame();
    return 1;
}

void MJ_PostKey(int pressed, int key, int ch)
{
    const unsigned int next = (key_write + 1) % KEY_QUEUE_SIZE;
    if (next == key_read)
    {
        return;     // full: drop rather than overwrite unread events
    }
    key_queue[key_write].pressed = pressed;
    key_queue[key_write].key = key;
    key_queue[key_write].ch = ch;
    key_write = next;
}

boolean MJ_PopKey(int *pressed, int *key, int *ch)
{
    if (key_read == key_write)
    {
        return false;
    }
    *pressed = key_queue[key_read].pressed;
    *key = key_queue[key_read].key;
    *ch = key_queue[key_read].ch;
    key_read = (key_read + 1) % KEY_QUEUE_SIZE;
    return true;
}

const char *MJ_ValidUtf8(const char *text, char **copy)
{
    wchar_t *wide;
    int length;

    *copy = NULL;
    if (text == NULL || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0) != 0)
    {
        return text;
    }
    // Without `MB_ERR_INVALID_CHARS` the bad bytes become U+FFFD, so the round trip yields valid UTF-8.
    length = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    wide = malloc((size_t)length * sizeof(wchar_t));
    if (wide != NULL && MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, length) != 0)
    {
        length = WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
        *copy = malloc((size_t)length);
        if (*copy != NULL)
        {
            WideCharToMultiByte(CP_UTF8, 0, wide, -1, *copy, length, NULL, NULL);
        }
    }
    free(wide);
    return *copy != NULL ? *copy : "?";
}

void MJ_Exit(int code, const char *message)
{
    char *copy;

    state = MJ_STATE_STOPPED;
    MJ_LogFlush();
    if (MJ_Host.on_exit)
    {
        MJ_Host.on_exit(MJ_Host.user, code, MJ_ValidUtf8(message, &copy));
        free(copy);
    }
    longjmp(exit_jump, 1);
}

void MJ_CrtExit(int code)
{
    char message[64];

    if (code == 0)
    {
        MJ_Exit(0, NULL);
    }
    M_snprintf(message, sizeof(message), "Doom called exit(%d).", code);
    MJ_Exit(-1, message);
}

uint32_t MJ_HostTicksMs(void)
{
    return MJ_Host.ticks_ms ? MJ_Host.ticks_ms(MJ_Host.user) : (uint32_t)GetTickCount64();
}

void MJ_HostSleepMs(uint32_t ms)
{
    if (MJ_Host.sleep_ms)
    {
        MJ_Host.sleep_ms(MJ_Host.user, ms);
    }
    else
    {
        Sleep(ms);
    }
}

char *MJ_GetPrefPath(void)
{
    char *dir;

    if (MJ_Options.config_dir != NULL && MJ_Options.config_dir[0] != '\0')
    {
        dir = M_StringDuplicate(MJ_Options.config_dir);
    }
    else
    {
        const char *appdata = M_getenv("APPDATA");  // UTF-8, unlike `getenv`
        dir = M_StringJoin(appdata ? appdata : ".", DIR_SEPARATOR_S, "mjdoom", NULL);
    }

    if (!M_StringEndsWith(dir, DIR_SEPARATOR_S))
    {
        char *with_separator = M_StringJoin(dir, DIR_SEPARATOR_S, NULL);
        free(dir);
        dir = with_separator;
    }
    M_MakeDirectory(dir);
    return dir;
}
