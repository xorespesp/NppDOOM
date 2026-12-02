//
// MJDOOM public API
// a headless Doom engine that hands every rendered frame to a host. Hosts link it in, or load MJDOOM.dll and resolve the `MJ_*` exports below.
//
// NOTE: One engine per process, started again only from a fresh module. (Doom keeps its state in globals; reload the DLL, or start a new process when linked in)
//       Call every `MJ_*` function from the same thread. (thread-unsafe)
//
#ifndef MJDOOM_H
#define MJDOOM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MJ_API_VERSION 7

// UTF-8 text, as is every string across this API.
#if defined(__cplusplus) && defined(__cpp_char8_t)
typedef char8_t mj_u8char_t;
#else
typedef char mj_u8char_t;
#endif

#define MJ_FRAME_WIDTH  320
#define MJ_FRAME_HEIGHT 200

// G-buffer surface id = `kind << MJ_SURFACE_KIND_SHIFT | index`.
#define MJ_SURFACE_KIND_SHIFT 13
#define MJ_SURFACE_INDEX_MASK 0x1FFF
#define MJ_SURFACE_KIND(id)   ((unsigned)(id) >> MJ_SURFACE_KIND_SHIFT)

enum
{
    MJ_SURFACE_NONE    = 0,     // not drawn by the 3D view, or drawn over by 2D code (HUD, menus, wipes)
    MJ_SURFACE_WALL    = 1,     // index: linedef, see `mj_frame_t::lines`
    MJ_SURFACE_FLOOR   = 2,     // index: plane height (so only height steps separate floors)
    MJ_SURFACE_CEILING = 3,     // index: plane height
    MJ_SURFACE_SKY     = 4,
    MJ_SURFACE_THING   = 5,     // index: vissprite of this frame (not stable across frames), see `mj_frame_t::things`
    MJ_SURFACE_WEAPON  = 6,     // the weapon in hand; index: `weapontype_t` (`wp_*`)
};

// Wall facing = direction of a wall's normal relative to the view, in 1/256 turns.
// 0 points at the viewer, 64 to the right of the screen, 192 to the left. Other surfaces hold 0.

// Light level = index of the colormap a pixel was shaded with: 0 brightest .. 31 darkest, 32 invulnerability. Shadow (fuzz) pixels get 16.
#define MJ_LIGHT_LEVELS 32

// The thing behind a sprite, in Doom's own numbering; the host decides what it means.
typedef struct mj_thing
{
    uint16_t type;          // `mobjtype_t` (`MT_*`)
    uint16_t sprite;        // `spritenum_t` (`SPR_*`)
    uint32_t flags;         // `MF_*` flags as they are now (so a dead monster reads as a corpse)
} mj_thing_t;

// A linedef, in Doom's own numbering.
typedef struct mj_line
{
    uint16_t special;       // line action, 0 for none (one-shot switches drop it once used)
    uint16_t flags;         // `ML_*` flags
} mj_line_t;

// Levels of `mj_host_t::log`.
enum
{
    MJ_LOG_INFO  = 0,           // engine `stdout`
    MJ_LOG_ERROR = 1,           // engine `stderr`: warnings, errors
};

typedef struct mj_frame
{
    int width, height;              // `MJ_FRAME_WIDTH` x `MJ_FRAME_HEIGHT`
    const uint8_t*  indices;        // the 8-bit frame: palette index per pixel
    const uint32_t* palette;        // 256 colours, 0x00RRGGBB, gamma and damage/pickup tint applied
    const uint32_t* rgb;            // the frame with the palette applied, 0x00RRGGBB per pixel
    const uint16_t* surface;        // G-buffer surface id per pixel, `NULL` unless enabled
    const uint8_t*  light;          // G-buffer light level per pixel, `NULL` unless enabled
    const uint8_t*  facing;         // G-buffer wall facing per pixel, `NULL` unless enabled
    const mj_thing_t* things;       // G-buffer thing per vissprite index, `NULL` unless enabled
    const mj_line_t*  lines;        // G-buffer line per linedef index, `NULL` unless enabled
    int thing_count, line_count;    // 0 when the G-buffer is off
} mj_frame_t;

typedef struct mj_host
{
    void* user;

    // Required. Called once per rendered frame; the buffers are only valid during the call.
    void (*present)(void* user, const mj_frame_t* frame);

    // Optional. The engine stopped for good, `code` 0 for a quit from the menu or -1 for a fatal error.
    // `message` is the error text, valid during the call, and `NULL` for a quit.
    // `MJ_Tick` returns 0 from then on; starting again needs a fresh module.
    void (*on_exit)(void* user, int code, const mj_u8char_t* message);

    // Optional, `NULL` uses the system clock / `Sleep`.
    uint32_t (*ticks_ms)(void* user);
    void (*sleep_ms)(void* user, uint32_t ms);

    // Optional. `title` is never `NULL`, valid during the call.
    void (*set_title)(void* user, const mj_u8char_t* title);

    // Optional, `NULL` keeps `stdout` / `stderr`. One console line without the newline, never `NULL`, valid during the call.
    void (*log)(void* user, int level, const mj_u8char_t* line);
} mj_host_t;

// Game of the IWAD, for `mj_options_t::iwad_game`.
// A game set by the host has to match the IWAD's maps (Doom's E1M1 or Doom II's MAP01), or `MJ_Create` fails.
// NOTE: `MJ_GAME_AUTO` takes Doom or Doom II from the maps, and Final Doom, Chex Quest or HACX only from the file name.
//       It logs a warning for a name made for the other maps, and for no known name (as in memory) unless the IWAD is Freedoom.
enum
{
    MJ_GAME_AUTO     = 0,
    MJ_GAME_DOOM     = 1,
    MJ_GAME_DOOM2    = 2,
    MJ_GAME_TNT      = 3,       // Final Doom: TNT: Evilution
    MJ_GAME_PLUTONIA = 4,       // Final Doom: The Plutonia Experiment
    MJ_GAME_CHEX     = 5,       // Chex Quest
    MJ_GAME_HACX     = 6,
};

typedef struct mj_options
{
    // The IWAD is a .wad file at `iwad_path` or `iwad_size` bytes at `iwad_data`, and exactly one of the two is set.
    // NOTE: `iwad_data` is not copied and must outlive the last `MJ_Tick`. (Doom rereads lumps dropped from its cache)
    //       French Doom II and Chex Quest also need their .deh patch as a file. (next to an IWAD file, or on the WAD search path)
    const mj_u8char_t* iwad_path;
    const void* iwad_data;
    int iwad_size;
    int iwad_game;                  // `MJ_GAME_*`
    const mj_u8char_t* config_dir;  // config and savegames; `NULL` uses %APPDATA%\mjdoom
    int enable_gbuffer;             // fill the G-buffer fields of `mj_frame_t`; costs a little per drawn pixel
    // Extra Doom command line, e.g. "-warp" "1" "1". (`-pack` and `-gameversion` there win over `iwad_game`)
    int argc;
    const mj_u8char_t* const* argv;
} mj_options_t;

// Key codes for `MJ_PostKey`. Printable keys use their lowercase ASCII code.
// Default bindings: fire = `MJ_KEY_RCTRL`, use = ' ', strafe = ',' / '.', run = `MJ_KEY_RSHIFT`.
#define MJ_KEY_RIGHTARROW 0xae
#define MJ_KEY_LEFTARROW  0xac
#define MJ_KEY_UPARROW    0xad
#define MJ_KEY_DOWNARROW  0xaf
#define MJ_KEY_ESCAPE     27
#define MJ_KEY_ENTER      13
#define MJ_KEY_TAB        9
#define MJ_KEY_BACKSPACE  0x7f
#define MJ_KEY_PAUSE      0xff
#define MJ_KEY_RSHIFT     (0x80 + 0x36)
#define MJ_KEY_RCTRL      (0x80 + 0x1d)
#define MJ_KEY_RALT       (0x80 + 0x38)
#define MJ_KEY_F1         (0x80 + 0x3b)     // F1..F10 are consecutive
#define MJ_KEY_F11        (0x80 + 0x57)
#define MJ_KEY_F12        (0x80 + 0x58)

// Hosts call this first and stop unless it equals their `MJ_API_VERSION`. (struct layouts differ between versions)
int MJ_GetApiVersion(void);

// Loads the IWAD and sets up the game; frames come from `MJ_Tick`. Returns 0 on failure. (startup errors also go to `on_exit`)
// Only `iwad_data` must outlive this call. (`host` and `opts` are copied with their strings)
int MJ_Create(const mj_host_t* host, const mj_options_t* opts);

// Sleeps (`sleep_ms`) until a game tic is due, runs the due tics and presents a frame. Returns 0 once the engine has stopped.
int MJ_Tick(void);

// Queues a key press or release for the next tic; dropped if the queue is full.
// `key` is what bindings and menus act on, `ch` the character a press types without modifiers, 0 for none.
// NOTE: A host that remaps keys still passes each key's own `ch`, as cheats and savegame names read only that.
void MJ_PostKey(int pressed, int key, int ch);

// For hosts that load the DLL at run time.
typedef int  (*mj_get_api_version_fn)(void);
typedef int  (*mj_create_fn)(const mj_host_t* host, const mj_options_t* opts);
typedef int  (*mj_tick_fn)(void);
typedef void (*mj_post_key_fn)(int pressed, int key, int ch);

#ifdef __cplusplus
}
#endif

#endif // MJDOOM_H
