//
// G-buffer recording, see dg_gbuffer.h
//
#include <string.h>

#include "dg_gbuffer.h"
#include "i_video.h"
#include "r_local.h"
#include "r_state.h"

uint16_t DG_SurfaceBuffer[DG_GBUFFER_RESX * DG_GBUFFER_RESY];
uint8_t  DG_LightBuffer[DG_GBUFFER_RESX * DG_GBUFFER_RESY];

uint16_t dg_current_surface;

// Framebuffer address tables of the drawers; r_draw.c defines them without a header declaration.
extern byte* ylookup[];
extern int   columnofs[];

// Palette index the 3D renderer wrote; a different final pixel means 2D code drew over it.
static byte dg_drawn_color[DG_GBUFFER_RESX * DG_GBUFFER_RESY];

// The colormap pointer encodes the light level: `colormaps` + level * 256.
static uint8_t DG_LightLevelOf(const lighttable_t* colormap)
{
    ptrdiff_t level;

    if (colormap == NULL)
    {
        return DG_LIGHT_LEVELS / 2;     // fuzz (spectre) columns darken whatever is behind them
    }
    level = (colormap - colormaps) / 256;
    if (level < 0)   { return 0; }
    if (level > 255) { return 255; }
    return (uint8_t)level;
}

static void DG_RecordPixel(const byte* pixel, uint8_t light)
{
    const ptrdiff_t index = pixel - I_VideoBuffer;

    if (index < 0 || index >= DG_GBUFFER_RESX * DG_GBUFFER_RESY)
    {
        return;
    }
    DG_SurfaceBuffer[index] = dg_current_surface;
    DG_LightBuffer[index] = light;
    dg_drawn_color[index] = *pixel;
}

// Columns cover dc_x (scaled by the detail level) from dc_yl to dc_yh.
static void DG_RecordColumn(void)
{
    const uint8_t light = DG_LightLevelOf(dc_colormap);
    const int x_begin = dc_x << detailshift;
    const int x_end = (dc_x + 1) << detailshift;
    int x, y;

    for (x = x_begin; x < x_end; ++x)
    {
        for (y = dc_yl; y <= dc_yh; ++y)
        {
            DG_RecordPixel(ylookup[y] + columnofs[x], light);
        }
    }
}

// R_DrawSpanLow has already doubled ds_x1/ds_x2 in place, and each of its samples is 2 px wide.
static void DG_RecordSpan(void)
{
    const uint8_t light = DG_LightLevelOf(ds_colormap);
    const int x_end = ds_x2 + (1 << detailshift) - 1;
    int x;

    for (x = ds_x1; x <= x_end; ++x)
    {
        DG_RecordPixel(ylookup[ds_y] + columnofs[x], light);
    }
}

void R_DrawColumn_GB(void)              { R_DrawColumn();              DG_RecordColumn(); }
void R_DrawColumnLow_GB(void)           { R_DrawColumnLow();           DG_RecordColumn(); }
void R_DrawFuzzColumn_GB(void)          { R_DrawFuzzColumn();          DG_RecordColumn(); }
void R_DrawFuzzColumnLow_GB(void)       { R_DrawFuzzColumnLow();       DG_RecordColumn(); }
void R_DrawTranslatedColumn_GB(void)    { R_DrawTranslatedColumn();    DG_RecordColumn(); }
void R_DrawTranslatedColumnLow_GB(void) { R_DrawTranslatedColumnLow(); DG_RecordColumn(); }
void R_DrawSpan_GB(void)                { R_DrawSpan();                DG_RecordSpan(); }
void R_DrawSpanLow_GB(void)             { R_DrawSpanLow();             DG_RecordSpan(); }

void DG_GBufferResolve(void)
{
    int i;

    for (i = 0; i < DG_GBUFFER_RESX * DG_GBUFFER_RESY; ++i)
    {
        if (DG_SurfaceBuffer[i] != DG_SURFACE_NONE && I_VideoBuffer[i] != dg_drawn_color[i])
        {
            DG_SurfaceBuffer[i] = DG_SURFACE_NONE;
        }
    }
}

void DG_GBufferClear(void)
{
    memset(DG_SurfaceBuffer, 0, sizeof(DG_SurfaceBuffer));
    memset(DG_LightBuffer, 0, sizeof(DG_LightBuffer));
}
