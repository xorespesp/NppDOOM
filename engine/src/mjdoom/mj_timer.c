//
// MJDOOM timer: i_timer.h on top of the host clock.
//
#include "doomtype.h"
#include "i_timer.h"
#include "mj_internal.h"

static uint32_t basetime;
static boolean basetime_set;

int I_GetTimeMS(void)
{
    const uint32_t now = MJ_HostTicksMs();
    if (!basetime_set)
    {
        basetime = now;
        basetime_set = true;
    }
    return (int)(now - basetime);
}

int I_GetTime(void)
{
    return (int)(((int64_t)I_GetTimeMS() * TICRATE) / 1000);
}

void I_Sleep(int ms)
{
    MJ_HostSleepMs((uint32_t)ms);
}

void I_WaitVBL(int count)
{
    (void)count;
    // Doom waits here for the quit sound to play out. MJDOOM has no sound for now, so skip this
    //I_Sleep((count * 1000) / 70);
}

void I_InitTimer(void)
{
}
