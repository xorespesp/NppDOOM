//
// Per-pixel G-buffer recorded by the 3D renderer: which surface drew each pixel, at which light level.
// Pixels the 3D view didn't draw, or that 2D code drew over afterwards (HUD, menus, wipes), are `DG_SURFACE_NONE`.
//
#ifndef DG_GBUFFER_H
#define DG_GBUFFER_H

#include <stdint.h>

#define DG_GBUFFER_RESX 320
#define DG_GBUFFER_RESY 200

// surface id = kind << DG_SURFACE_KIND_SHIFT | index
#define DG_SURFACE_KIND_SHIFT 13
#define DG_SURFACE_INDEX_MASK 0x1FFF

enum
{
    DG_SURFACE_NONE    = 0,  // 2D: status bar, menus, HUD text, wipes, automap
    DG_SURFACE_WALL    = 1,  // index: linedef
    DG_SURFACE_FLOOR   = 2,  // index: plane height (so only height steps make an outline)
    DG_SURFACE_CEILING = 3,  // index: plane height
    DG_SURFACE_SKY     = 4,
    DG_SURFACE_THING   = 5,  // index: vissprite of this frame
    DG_SURFACE_WEAPON  = 6,
};

#define DG_SURFACE_ID(kind, index) \
    ((uint16_t)(((unsigned)(kind) << DG_SURFACE_KIND_SHIFT) | ((unsigned)(index) & DG_SURFACE_INDEX_MASK)))
#define DG_SURFACE_KIND(id) ((unsigned)(id) >> DG_SURFACE_KIND_SHIFT)

// Light level = index of the colormap the pixel was shaded with: 0 brightest .. 31 darkest, 32 invulnerability.
#define DG_LIGHT_LEVELS 32

#ifdef __cplusplus
extern "C" {
#endif

extern uint16_t DG_SurfaceBuffer[DG_GBUFFER_RESX * DG_GBUFFER_RESY];
extern uint8_t  DG_LightBuffer[DG_GBUFFER_RESX * DG_GBUFFER_RESY];

//
// Engine internals
//

// Surface the next column/span call draws. Set by the renderer right before drawing.
extern uint16_t dg_current_surface;

// Drop-in replacements for the column/span drawers: draw, then record the drawn pixels.
void R_DrawColumn_GB(void);
void R_DrawColumnLow_GB(void);
void R_DrawFuzzColumn_GB(void);
void R_DrawFuzzColumnLow_GB(void);
void R_DrawTranslatedColumn_GB(void);
void R_DrawTranslatedColumnLow_GB(void);
void R_DrawSpan_GB(void);
void R_DrawSpanLow_GB(void);

// Marks pixels that 2D code painted over after the 3D view as `DG_SURFACE_NONE`.
void DG_GBufferResolve(void);
// Clears both buffers for the next frame.
void DG_GBufferClear(void);

#ifdef __cplusplus
}
#endif

#endif // DG_GBUFFER_H
