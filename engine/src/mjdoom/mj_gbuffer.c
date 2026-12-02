//
// MJDOOM G-buffer: Records which surface drew each pixel of the 3D view, its light level and the facing of walls.
// The things and linedefs behind those surfaces go into tables the host looks up by surface index.
//
#include <string.h>

#include "i_video.h"
#include "r_local.h"
#include "r_state.h"
#include "mj_internal.h"

_Static_assert(MJ_LIGHT_LEVELS == NUMCOLORMAPS, "light levels");

uint16_t MJ_SurfaceBuffer[MJ_FRAME_WIDTH * MJ_FRAME_HEIGHT];
uint8_t  MJ_LightBuffer[MJ_FRAME_WIDTH * MJ_FRAME_HEIGHT];
uint8_t  MJ_FacingBuffer[MJ_FRAME_WIDTH * MJ_FRAME_HEIGHT];
mj_thing_t MJ_ThingTable[MAXVISSPRITES];
int        MJ_ThingCount;
mj_line_t  MJ_LineTable[MJ_SURFACE_INDEX_MASK + 1];     // surface ids can't tell apart more linedefs

uint16_t MJ_CurrentSurface;
static uint8_t current_facing;

// Palette index the 3D renderer wrote; a different final pixel means 2D code drew over it.
static pixel_t drawn_color[MJ_FRAME_WIDTH * MJ_FRAME_HEIGHT];

// Framebuffer address tables of the drawers; r_draw.c defines them without a header declaration.
extern pixel_t *ylookup[];
extern int      columnofs[];

// The colormap pointer encodes the light level: `colormaps` + level * 256.
static uint8_t LightLevelOf(const lighttable_t *colormap)
{
    ptrdiff_t level;

    if (colormap == NULL)
    {
        return MJ_LIGHT_LEVELS / 2;     // fuzz (spectre) columns darken whatever is behind them
    }
    level = (colormap - colormaps) / 256;
    if (level < 0)   { return 0; }
    if (level > 255) { return 255; }
    return (uint8_t)level;
}

static void RecordPixel(const pixel_t *pixel, uint8_t light, uint8_t facing)
{
    const ptrdiff_t index = pixel - I_VideoBuffer;

    if (index < 0 || index >= MJ_FRAME_WIDTH * MJ_FRAME_HEIGHT)
    {
        return;
    }
    MJ_SurfaceBuffer[index] = MJ_CurrentSurface;
    MJ_LightBuffer[index] = light;
    MJ_FacingBuffer[index] = facing;
    drawn_color[index] = *pixel;
}

// Columns cover `dc_x` (scaled by the detail level) from `dc_yl` to `dc_yh`.
static void RecordColumn(void)
{
    const uint8_t light = LightLevelOf(dc_colormap);
    const uint8_t facing = (MJ_SURFACE_KIND(MJ_CurrentSurface) == MJ_SURFACE_WALL) ? current_facing : 0;
    const int x_begin = dc_x << detailshift;
    const int x_end = (dc_x + 1) << detailshift;

    for (int x = x_begin; x < x_end; ++x)
    {
        for (int y = dc_yl; y <= dc_yh; ++y)
        {
            RecordPixel(ylookup[y] + columnofs[x], light, facing);
        }
    }
}

static void RecordSpan(void)
{
    const uint8_t light = LightLevelOf(ds_colormap);
    // `R_DrawSpanLow` has already doubled `ds_x1`/`ds_x2` in place, and each of its samples is 2 px wide.
    const int x_end = ds_x2 + (1 << detailshift) - 1;

    for (int x = ds_x1; x <= x_end; ++x)
    {
        RecordPixel(ylookup[ds_y] + columnofs[x], light, 0);
    }
}

void MJ_SetWallSurface(int line, angle_t seg_angle)
{
    MJ_CurrentSurface = MJ_SURFACE_ID(MJ_SURFACE_WALL, line);
    // Seg angle + 90 deg (`rw_normalangle`) points into the wall, so a wall seen head-on gives 0.
    current_facing = (uint8_t)((seg_angle + ANG90 - viewangle) >> 24);
}

void MJ_RecordThing(int index, const mobj_t *thing)
{
    if (index < 0 || index >= MAXVISSPRITES)
    {
        return;
    }
    MJ_ThingTable[index].type = (uint16_t)thing->type;
    MJ_ThingTable[index].sprite = (uint16_t)thing->sprite;
    MJ_ThingTable[index].flags = (uint32_t)thing->flags;
    if (index >= MJ_ThingCount)
    {
        MJ_ThingCount = index + 1;
    }
}

int MJ_UpdateLineTable(void)
{
    const int count = (numlines < MJ_SURFACE_INDEX_MASK + 1) ? numlines : MJ_SURFACE_INDEX_MASK + 1;

    for (int i = 0; i < count; ++i)
    {
        MJ_LineTable[i].special = (uint16_t)lines[i].special;
        MJ_LineTable[i].flags = (uint16_t)lines[i].flags;
    }
    return count;
}

void MJ_DrawColumn(void)              { R_DrawColumn();              RecordColumn(); }
void MJ_DrawColumnLow(void)           { R_DrawColumnLow();           RecordColumn(); }
void MJ_DrawFuzzColumn(void)          { R_DrawFuzzColumn();          RecordColumn(); }
void MJ_DrawFuzzColumnLow(void)       { R_DrawFuzzColumnLow();       RecordColumn(); }
void MJ_DrawTranslatedColumn(void)    { R_DrawTranslatedColumn();    RecordColumn(); }
void MJ_DrawTranslatedColumnLow(void) { R_DrawTranslatedColumnLow(); RecordColumn(); }
void MJ_DrawSpan(void)                { R_DrawSpan();                RecordSpan(); }
void MJ_DrawSpanLow(void)             { R_DrawSpanLow();             RecordSpan(); }

void MJ_GBufferResolve(const pixel_t *video)
{
    for (int i = 0; i < MJ_FRAME_WIDTH * MJ_FRAME_HEIGHT; ++i)
    {
        if (MJ_SurfaceBuffer[i] != MJ_SURFACE_NONE && video[i] != drawn_color[i])
        {
            MJ_SurfaceBuffer[i] = MJ_SURFACE_NONE;
        }
    }
}

void MJ_GBufferClear(void)
{
    memset(MJ_SurfaceBuffer, 0, sizeof(MJ_SurfaceBuffer));
    memset(MJ_LightBuffer, 0, sizeof(MJ_LightBuffer));
    memset(MJ_FacingBuffer, 0, sizeof(MJ_FacingBuffer));
    MJ_ThingCount = 0;
}
