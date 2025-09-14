//
// MJDOOM stubs for platform pieces with no host counterpart yet: mouse, joystick, ENDOOM screen, and the UDP network backend.
//
#include "doomtype.h"
#include "i_endoom.h"
#include "i_input.h"
#include "i_joystick.h"
#include "i_system.h"
#include "net_dedicated.h"
#include "net_defs.h"
#include "net_gui.h"
#include "net_sdl.h"

float mouse_acceleration = 2.0f;
int mouse_threshold = 10;

void I_BindInputVariables(void) {}
void I_ReadMouse(void) {}
void I_StartTextInput(int x1, int y1, int x2, int y2) { (void)x1; (void)y1; (void)x2; (void)y2; }
void I_StopTextInput(void) {}

int use_analog = 0;
int joystick_turn_sensitivity = 10;
int joystick_move_sensitivity = 10;
int joystick_look_sensitivity = 10;

void I_InitJoystick(void) {}
void I_ShutdownJoystick(void) {}
void I_UpdateJoystick(void) {}
void I_BindJoystickVariables(void) {}

void I_Endoom(byte *data) { (void)data; }

void NET_WaitForLaunch(void) {}

void NET_DedicatedServer(void)
{
    I_Error("MJDOOM has no network backend.");
}

static boolean NoNet_Init(void) { return false; }
static void NoNet_SendPacket(net_addr_t *addr, net_packet_t *packet) { (void)addr; (void)packet; }
static boolean NoNet_RecvPacket(net_addr_t **addr, net_packet_t **packet) { (void)addr; (void)packet; return false; }
static void NoNet_AddrToString(net_addr_t *addr, char *buffer, int buffer_len) { (void)addr; if (buffer_len > 0) buffer[0] = '\0'; }
static void NoNet_FreeAddress(net_addr_t *addr) { (void)addr; }
static net_addr_t *NoNet_ResolveAddress(const char *address) { (void)address; return NULL; }

net_module_t net_sdl_module =
{
    NoNet_Init,
    NoNet_Init,
    NoNet_SendPacket,
    NoNet_RecvPacket,
    NoNet_AddrToString,
    NoNet_FreeAddress,
    NoNet_ResolveAddress,
};
