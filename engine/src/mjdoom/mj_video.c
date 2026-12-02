//
// MJDOOM video and keyboard: i_video.h on top of the host's `present` and `MJ_PostKey`.
//
#include <stdlib.h>
#include <string.h>

#include "doomtype.h"
#include "d_event.h"
#include "deh_str.h"
#include "doomkeys.h"
#include "i_video.h"
#include "tables.h"
#include "w_wad.h"
#include "z_zone.h"
#include "mj_internal.h"

char *video_driver = "";
boolean screenvisible = true;
int vanilla_keyboard_mapping = 0;      // hosts pass characters, so savegame names read them instead of the bound key
boolean screensaver_mode = false;
int usegamma = 0;
pixel_t *I_VideoBuffer = NULL;
int screen_width = SCREENWIDTH;
int screen_height = SCREENHEIGHT;
int fullscreen = 0;
int aspect_ratio_correct = 1;
int integer_scaling = 0;
int smooth_pixel_scaling = 0;
int vga_porch_flash = 0;
int force_software_renderer = 0;
int png_screenshots = 0;
char *window_position = "";
unsigned int joywait = 0;
int usemouse = 0;

_Static_assert(MJ_FRAME_WIDTH == SCREENWIDTH && MJ_FRAME_HEIGHT == SCREENHEIGHT, "frame size");
_Static_assert(MJ_KEY_RIGHTARROW == KEY_RIGHTARROW && MJ_KEY_LEFTARROW == KEY_LEFTARROW
               && MJ_KEY_UPARROW == KEY_UPARROW && MJ_KEY_DOWNARROW == KEY_DOWNARROW
               && MJ_KEY_ESCAPE == KEY_ESCAPE && MJ_KEY_ENTER == KEY_ENTER && MJ_KEY_TAB == KEY_TAB
               && MJ_KEY_BACKSPACE == KEY_BACKSPACE && MJ_KEY_PAUSE == KEY_PAUSE
               && MJ_KEY_RSHIFT == KEY_RSHIFT && MJ_KEY_RCTRL == KEY_RCTRL && MJ_KEY_RALT == KEY_RALT
               && MJ_KEY_F1 == KEY_F1 && MJ_KEY_F11 == KEY_F11 && MJ_KEY_F12 == KEY_F12, "key codes");

static pixel_t video_buffer[SCREENWIDTH * SCREENHEIGHT];
static uint32_t palette_rgb[256];
static uint32_t frame_rgb[SCREENWIDTH * SCREENHEIGHT];

void I_InitGraphics(void)
{
    I_VideoBuffer = video_buffer;
    memset(video_buffer, 0, sizeof(video_buffer));
    I_SetPalette(W_CacheLumpName(DEH_String("PLAYPAL"), PU_CACHE));
}

void I_ShutdownGraphics(void)
{
}

// Same conversion as vanilla's VGA DAC: gamma table, then 6 bits per channel.
void I_SetPalette(byte *palette)
{
    for (int i = 0; i < 256; ++i)
    {
        const uint32_t r = gammatable[usegamma][*palette++] & ~3;
        const uint32_t g = gammatable[usegamma][*palette++] & ~3;
        const uint32_t b = gammatable[usegamma][*palette++] & ~3;
        palette_rgb[i] = (r << 16) | (g << 8) | b;
    }
}

int I_GetPaletteIndex(int r, int g, int b)
{
    int best = 0, best_diff = INT_MAX;
    for (int i = 0; i < 256; ++i)
    {
        const int dr = r - (int)((palette_rgb[i] >> 16) & 0xff);
        const int dg = g - (int)((palette_rgb[i] >> 8) & 0xff);
        const int db = b - (int)(palette_rgb[i] & 0xff);
        const int diff = dr * dr + dg * dg + db * db;
        if (diff < best_diff)
        {
            best = i;
            best_diff = diff;
        }
    }
    return best;
}

void I_FinishUpdate(void)
{
    const int gbuffer = MJ_Options.enable_gbuffer;
    mj_frame_t frame;

    if (I_VideoBuffer == NULL)
    {
        return;
    }

    for (int i = 0; i < SCREENWIDTH * SCREENHEIGHT; ++i)
    {
        frame_rgb[i] = palette_rgb[I_VideoBuffer[i]];
    }
    if (gbuffer)
    {
        MJ_GBufferResolve(I_VideoBuffer);
    }

    frame.width = SCREENWIDTH;
    frame.height = SCREENHEIGHT;
    frame.indices = I_VideoBuffer;
    frame.palette = palette_rgb;
    frame.rgb = frame_rgb;
    frame.surface = gbuffer ? MJ_SurfaceBuffer : NULL;
    frame.light = gbuffer ? MJ_LightBuffer : NULL;
    frame.facing = gbuffer ? MJ_FacingBuffer : NULL;
    frame.things = gbuffer ? MJ_ThingTable : NULL;
    frame.thing_count = gbuffer ? MJ_ThingCount : 0;
    frame.lines = gbuffer ? MJ_LineTable : NULL;
    frame.line_count = gbuffer ? MJ_UpdateLineTable() : 0;
    MJ_Host.present(MJ_Host.user, &frame);

    if (gbuffer)
    {
        MJ_GBufferClear();
    }
}

void I_ReadScreen(pixel_t *scr)
{
    memcpy(scr, I_VideoBuffer, SCREENWIDTH * SCREENHEIGHT * sizeof(*scr));
}

void I_SetWindowTitle(const char *title)
{
    if (MJ_Host.set_title)
    {
        char *copy;

        MJ_Host.set_title(MJ_Host.user, MJ_ValidUtf8(title, &copy));
        free(copy);
    }
}

// Keys queued by the host become Doom key events here, once per tic.
void I_StartTic(void)
{
    int pressed, key, ch;
    while (MJ_PopKey(&pressed, &key, &ch))
    {
        event_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = pressed ? ev_keydown : ev_keyup;
        ev.data1 = key;
        if (pressed)
        {
            ev.data2 = ch;                                    // cheats and menu shortcuts
            ev.data3 = (ch >= ' ' && ch < 127) ? ch : 0;      // typed text, for savegame names
        }
        D_PostEvent(&ev);
    }
}

// Window, mouse grab, disk icon, FPS dots and video settings are the host's business.
void I_GraphicsCheckCommandLine(void) {}
void I_UpdateNoBlit(void) {}
void I_BeginRead(void) {}
void I_CheckIsScreensaver(void) {}
void I_SetGrabMouseCallback(grabmouse_callback_t func) { (void)func; }
void I_DisplayFPSDots(boolean dots_on) { (void)dots_on; }
void I_BindVideoVariables(void) {}
void I_InitWindowTitle(void) {}
void I_RegisterWindowIcon(const unsigned int *icon, int width, int height) { (void)icon; (void)width; (void)height; }
void I_InitWindowIcon(void) {}
void I_StartFrame(void) {}
void I_EnableLoadingDisk(int xoffs, int yoffs) { (void)xoffs; (void)yoffs; }
void I_GetWindowPosition(int *x, int *y, int w, int h) { (void)w; (void)h; *x = 0; *y = 0; }
