#pragma warning(suppress: 4996)
#include <Windows.h>
#include <stdio.h>
#include "engine_api_exports.hh"
#include "doom/doomkeys.h"
#include "doom/doomgeneric.h"

namespace {
    static IDoomEngine* s_interface;
}

void DG_Init() {
    s_interface->OnInit();
}

void DG_DrawFrame() {
    const DoomFrame frame{
        DG_ScreenBuffer,
        static_cast<size_t>(DOOMGENERIC_RESX),
        static_cast<size_t>(DOOMGENERIC_RESY),
        DG_SurfaceBuffer,
        DG_LightBuffer,
    };
    s_interface->OnDrawFrame(frame);
}

int DG_GetKey(int* pressed, uint8_t* key) {
    return s_interface->OnGetKey(pressed, key);
}

void DG_SetWindowTitle(const char* title) {
    s_interface->OnSetWinTitle(title);
}

void DG_Quit(int exitCode) {
    s_interface->OnQuit(exitCode);
}

void DG_SleepMs(uint32_t ms) {
    s_interface->SleepMs(ms);
}

uint32_t DG_GetTicksMs() {
    return s_interface->GetTickCountMs();
}

extern "C"
{
    __declspec(dllexport) BOOL CreateDoomEngine(
        IDoomEngine* iface, 
        int argc, 
        char** argv)
    {
        if (s_interface) { return FALSE; }
        s_interface = iface;
        doomgeneric_Create(argc, argv);
        return TRUE;
    }

    __declspec(dllexport) BOOL TickDoomEngine()
    {
        if (!s_interface) { return FALSE; }
        doomgeneric_Tick();
        return TRUE;
    }
}

BOOL APIENTRY DllMain(
    HMODULE hModule,
    DWORD   ul_reason_for_call,
    LPVOID  lpReserved)
{
    static_cast<void>(hModule);
    static_cast<void>(lpReserved);

    switch (ul_reason_for_call) {
    case DLL_PROCESS_ATTACH:
        printf("DOOMCORE Attach! (s_interface 0x%p)\n", s_interface);
        break;
    case DLL_THREAD_ATTACH:
        break;
    case DLL_THREAD_DETACH:
        break;
    case DLL_PROCESS_DETACH:
        printf("DOOMCORE Detach!\n");
        break;
    }

    return TRUE;
}