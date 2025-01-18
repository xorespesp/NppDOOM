#pragma once
#include <stdint.h>
#include "doom/doomkeys.h"

using bool_t = int;

class __declspec(dllexport) IDoomEngine {
public:
    IDoomEngine() = default;
    virtual ~IDoomEngine() = default;

    virtual void OnInit() = 0;
    virtual void OnDrawFrame(uint32_t* screenBuffer, size_t width, size_t height) = 0;
    virtual int  OnGetKey(int*, uint8_t*) = 0;
    virtual void OnSetWinTitle(const char*) = 0;
    virtual void OnQuit(int exitCode) = 0;

    virtual void SleepMs(uint32_t ms) = 0;
    virtual uint32_t GetTickCountMs() = 0;

}; // class

using pfnCreateDoomEngine = bool_t(*)(IDoomEngine* ifcae, int argc, char** argv);
using pfnTickDoomEngine = bool_t(*)();