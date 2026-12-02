//
// MJDOOM IWAD: Tells the game of the loaded IWAD, and reads an in-memory IWAD through Doom's WAD file layer.
//
#include <stdio.h>
#include <string.h>

#include "d_mode.h"
#include "doomtype.h"
#include "i_system.h"
#include "mj_internal.h"
#include "w_file.h"
#include "w_wad.h"
#include "z_zone.h"

//
// Game
//

// Mission of each `MJ_GAME_*`, `none` leaving it to the IWAD.
static const GameMission_t host_missions[] =
{
    [MJ_GAME_AUTO]     = none,
    [MJ_GAME_DOOM]     = doom,
    [MJ_GAME_DOOM2]    = doom2,
    [MJ_GAME_TNT]      = pack_tnt,
    [MJ_GAME_PLUTONIA] = pack_plut,
    [MJ_GAME_CHEX]     = pack_chex,
    [MJ_GAME_HACX]     = pack_hacx,
};

// Doom or Doom II, whichever maps `mission` plays. (Chex Quest on Doom's, Final Doom and HACX on Doom II's)
static GameMission_t MapsOf(GameMission_t mission)
{
    return (mission == doom || mission == pack_chex) ? doom : doom2;
}

GameMission_t MJ_IdentifyMission(GameMission_t named)
{
    const boolean doom_maps = W_CheckNumForName("E1M1") >= 0;
    const boolean doom2_maps = W_CheckNumForName("MAP01") >= 0;
    const GameMission_t chosen = host_missions[MJ_Options.iwad_game];
    // The maps decide only when the IWAD holds one game's. (neither or both leave it to the host or the name)
    const GameMission_t maps = doom_maps == doom2_maps ? none : doom_maps ? doom : doom2;

    if (chosen != none)
    {
        if (maps != none && MapsOf(chosen) != maps)
        {
            I_Error("The host set the game to %s, but the IWAD has %s maps.",
                    D_GameMissionString(chosen), D_GameMissionString(maps));
        }
        return chosen;
    }
    if (named != none && (maps == none || MapsOf(named) == maps))
    {
        return named;
    }
    if (maps == none)
    {
        if (doom_maps)
        {
            I_Error("The IWAD has both Doom and Doom II maps, so the host has to set the game.");
        }
        I_Error("Unknown or invalid IWAD file.");
    }

    if (named != none)
    {
        fprintf(stderr, "Warning: The IWAD is named for %s but has %s maps, so it plays as %s.\n",
                D_GameMissionString(named), D_GameMissionString(maps), D_GameMissionString(maps));
    }
    else if (W_CheckNumForName("FREEDOOM") < 0)
    {
        // FIXME: Final Doom and HACX share Doom II's map names, and Chex Quest Doom's, so only a file name or the host tells them apart.
        //        Lumps unique to each could, once checked against those IWADs.
        fprintf(stderr, "Warning: Only its maps identify the IWAD, so it plays as %s. (a host can set iwad_game)\n",
                D_GameMissionString(maps));
    }
    return maps;
}

//
// In-memory IWAD
//

typedef struct mj_memory_iwad
{
    wad_file_t wad;
    const byte *data;
} mj_memory_iwad_t;

static void CloseMemoryIwad(wad_file_t *wad)
{
    Z_Free(wad);
}

static size_t ReadMemoryIwad(wad_file_t *wad, unsigned int offset, void *buffer, size_t buffer_len)
{
    size_t count;

    if (offset >= wad->length)
    {
        return 0;
    }
    count = wad->length - offset;
    if (count > buffer_len)
    {
        count = buffer_len;
    }
    memcpy(buffer, ((const mj_memory_iwad_t *)wad)->data + offset, count);
    return count;
}

static wad_file_class_t memory_iwad_file =
{
    MJ_OpenMemoryIwad,
    CloseMemoryIwad,
    ReadMemoryIwad,
};

wad_file_t *MJ_OpenMemoryIwad(const char *path)
{
    mj_memory_iwad_t *result;

    if (MJ_Options.iwad_data == NULL || strcmp(path, MJ_MEMORY_IWAD_NAME) != 0)
    {
        return NULL;
    }

    result = Z_Malloc(sizeof(mj_memory_iwad_t), PU_STATIC, NULL);
    result->wad.file_class = &memory_iwad_file;
    // Lumps are copied into the zone instead of used in place. (upstream's `-mmap` maps WAD files copy-on-write, and host memory may be read-only)
    result->wad.mapped = NULL;
    result->wad.length = (unsigned int)MJ_Options.iwad_size;  // `MJ_Create` refuses a negative size
    result->wad.path = MJ_MEMORY_IWAD_NAME;
    result->data = MJ_Options.iwad_data;
    return &result->wad;
}
