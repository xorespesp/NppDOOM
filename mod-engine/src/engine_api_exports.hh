#pragma once
#include <stdint.h>
#include <stddef.h>
#include "doom/doomkeys.h"
#include "doom/dg_gbuffer.h"

using bool_t = int;

// One rendered frame, as the engine hands it to the host.
struct DoomFrame final
{
    const uint32_t* screen;         // BGRA, `screen_width` x `screen_height` (the 320x200 image scaled up)
    size_t screen_width;
    size_t screen_height;
    const uint16_t* surface;        // `DG_GBUFFER_RESX` x `DG_GBUFFER_RESY` surface ids, see dg_gbuffer.h
    const uint8_t* light;           // same grid, light level 0 (bright) .. 31 (dark)
};

class __declspec(dllexport) IDoomEngine {
public:
    IDoomEngine() = default;
    virtual ~IDoomEngine() = default;

    virtual void OnInit() = 0;
    virtual void OnDrawFrame(const DoomFrame& frame) = 0;
    virtual int  OnGetKey(int*, uint8_t*) = 0;
    virtual void OnSetWinTitle(const char*) = 0;
    virtual void OnQuit(int exitCode) = 0;

    virtual void SleepMs(uint32_t ms) = 0;
    virtual uint32_t GetTickCountMs() = 0;

}; // class

using pfnCreateDoomEngine = bool_t(*)(IDoomEngine* ifcae, int argc, char** argv);
using pfnTickDoomEngine = bool_t(*)();
