//
// MJDOOM internals shared by the MJ platform layer and the MJDOOM patches in the Doom sources.
//
#ifndef MJ_INTERNAL_H
#define MJ_INTERNAL_H

#include <stdint.h>

#include "d_mode.h"
#include "doomtype.h"
#include "tables.h"
#include "mjdoom.h"

// Host callbacks and options of the running engine; `config_dir` is an owned copy.
extern mj_host_t MJ_Host;
extern mj_options_t MJ_Options;

// Stops the engine for good: reports to the host, then unwinds to `MJ_Create` / `MJ_Tick`.
#if defined(_MSC_VER)
__declspec(noreturn)
#endif
void MJ_Exit(int code, const char *message);

// Valid UTF-8 for the host, `text` itself or a copy with U+FFFD for bad bytes that the caller frees through `*copy`.
// `I_Error` can cut a message mid-character, and WAD and DEH text comes as raw bytes.
const char *MJ_ValidUtf8(const char *text, char **copy);

uint32_t MJ_HostTicksMs(void);
void MJ_HostSleepMs(uint32_t ms);

// Next queued key event from `MJ_PostKey`; false when the queue is empty.
boolean MJ_PopKey(int *pressed, int *key, int *ch);

// Folder for config and savegames, with a trailing separator, created if missing. Caller frees.
char *MJ_GetPrefPath(void);

// Sends the log line still waiting for its newline. (mj_log.c)
void MJ_LogFlush(void);

//
// IWAD (mj_iwad.c)
//

// Name of the in-memory IWAD, a WAD name no Windows file can have.
#define MJ_MEMORY_IWAD_NAME "<memory>.wad"

struct _wad_file_s;

// Opens the in-memory IWAD when `path` is `MJ_MEMORY_IWAD_NAME`, else returns `NULL`.
struct _wad_file_s *MJ_OpenMemoryIwad(const char *path);

// Game of the loaded IWAD from its maps, the host's `iwad_game` and `named`, the game its file name points to.
GameMission_t MJ_IdentifyMission(GameMission_t named);

//
// G-buffer (mj_gbuffer.c)
//

extern uint16_t MJ_SurfaceBuffer[MJ_FRAME_WIDTH * MJ_FRAME_HEIGHT];
extern uint8_t  MJ_LightBuffer[MJ_FRAME_WIDTH * MJ_FRAME_HEIGHT];
extern uint8_t  MJ_FacingBuffer[MJ_FRAME_WIDTH * MJ_FRAME_HEIGHT];
extern mj_thing_t MJ_ThingTable[];
extern int        MJ_ThingCount;
extern mj_line_t  MJ_LineTable[];

// Surface the next column/span call draws; the renderer sets it right before drawing.
extern uint16_t MJ_CurrentSurface;

// Sets `MJ_CurrentSurface` to the wall of linedef `line` and the facing its columns record.
void MJ_SetWallSurface(int line, angle_t seg_angle);

struct mobj_s;

// Keeps the thing behind vissprite `index` for `MJ_ThingTable`.
void MJ_RecordThing(int index, const struct mobj_s *thing);

// Copies the level's linedefs into `MJ_LineTable` and returns how many fit.
int MJ_UpdateLineTable(void);

#define MJ_SURFACE_ID(kind, index) \
    ((uint16_t)(((unsigned)(kind) << MJ_SURFACE_KIND_SHIFT) | ((unsigned)(index) & MJ_SURFACE_INDEX_MASK)))

// Drop-in replacements for the column/span drawers: draw, then record the drawn pixels.
void MJ_DrawColumn(void);
void MJ_DrawColumnLow(void);
void MJ_DrawFuzzColumn(void);
void MJ_DrawFuzzColumnLow(void);
void MJ_DrawTranslatedColumn(void);
void MJ_DrawTranslatedColumnLow(void);
void MJ_DrawSpan(void);
void MJ_DrawSpanLow(void);

// Marks pixels that 2D code drew over after the 3D view as `MJ_SURFACE_NONE`.
void MJ_GBufferResolve(const pixel_t *video);
void MJ_GBufferClear(void);

#endif // MJ_INTERNAL_H
