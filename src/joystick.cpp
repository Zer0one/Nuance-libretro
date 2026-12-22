#include "basetypes.h"
#include <atomic>
#include "Bios.h"
#include "byteswap.h"
#include "mpe.h"
#include "joystick.h"
#include "NuonEnvironment.h"
#include "AriesBoard.h"

extern NuonEnvironment nuonEnv;
ControllerData *controller;
bool nuonGamepadConnected[NUON_GAMEPAD_PORTS] = {true, false};
static bool pluggedGamepads[NUON_GAMEPAD_PORTS] = {true, true};
static unsigned connectedControllers = 1;
uint32 nuonControllerProperties = KEYBOARD_JOYSTICK_PROPERTIES;
bool nuonControllerSpinner = false;
// The controller is announced at start-up as newly plugged in, and a game that
// looks (Tempest 3000) then stops at "your controller configuration has
// changed, press start". With this false it is presented as having been
// there all along.
bool nuonControllerAnnounceAtBoot = true;

#define NUM_CONTROLLER_ENTRIES (9)

static bool GamepadConnected(uint32 slot)
{
  for (unsigned port = 0; port < NUON_GAMEPAD_PORTS; ++port)
    if (slot == NuonGamepadSlot(port))
      return nuonGamepadConnected[port];
  return false;
}

// The Nuance BIOS tells a running game about a controller that was plugged in or taken away. The Samsung
// player's firmware finds it out itself, on the controller bus.
static void AnnounceGamepad(unsigned port)
{
  if (!controller) return;
  ControllerData &pad = controller[NuonGamepadSlot(port)];
  pad = {};
  pad.config = SwapBytes((uint32)CONTROLLER_CHANGED_BIT |
    (nuonGamepadConnected[port] ? (uint32)CONTROLLER_STATUS_BIT | nuonControllerProperties : 0u)); // status as at boot
}

static unsigned ConnectGamepads()
{
  unsigned changed = 0;
  for (unsigned port = 0; port < NUON_GAMEPAD_PORTS; ++port)
  {
    const bool connected = pluggedGamepads[port] && port < connectedControllers;
    if (nuonGamepadConnected[port] == connected) continue;
    nuonGamepadConnected[port] = connected;
    AnnounceGamepad(port);
    changed |= 1u << port;
  }
  return changed;
}

unsigned SetGamepadPort(unsigned port, bool plugged)
{
  if (port >= NUON_GAMEPAD_PORTS) return 0;
  pluggedGamepads[port] = plugged;
  return ConnectGamepads();
}

unsigned SetConnectedControllers(unsigned count)
{
  connectedControllers = count;
  return ConnectGamepads();
}

void SetGamepadButtons(unsigned port, uint16 buttons)
{
  if (port >= NUON_GAMEPAD_PORTS) return;
  if (nuonEnv.executePlayerFlash)
  {
    AriesControllerBus::Input &input = AriesControllerInput(port);
    const uint8 spinner = input.spinner;
    input = {};
    input.spinner = spinner;
    if (nuonGamepadConnected[port]) input.buttons = buttons;
  }
  else if (controller && nuonGamepadConnected[port])
    controller[NuonGamepadSlot(port)].buttons = SwapBytes(buttons);
}

unsigned ReconcileLoadedGamepads(const bool (&savedConnected)[NUON_GAMEPAD_PORTS])
{
  unsigned changed = 0;
  for (unsigned port = 0; controller && port < NUON_GAMEPAD_PORTS; ++port)
  {
    // the ports of the save, not the program's memory, which a program may rewrite
    if (savedConnected[port] == nuonGamepadConnected[port]) continue;
    AnnounceGamepad(port);
    changed |= 1u << port;
  }
  return changed;
}

void ControllerInitialize(MPE &mpe)
{
  //return the last 144 bytes of the BIOS region
  mpe.regs[0] = CONTROLLER_ADDRESS;
  controller = (ControllerData *)(nuonEnv.GetPointerToMemory(mpe.mpeIndex, CONTROLLER_ADDRESS));
  for(uint32 i = 0; i < NUM_CONTROLLER_ENTRIES; i++)
  {
    controller[i] = {};
    //a connected controller has status set either way: a program that clears changed itself and
    //then reads status would otherwise see no controller
    if (GamepadConnected(i))
      controller[i].config = SwapBytes((uint32)(nuonControllerAnnounceAtBoot ? CONTROLLER_CHANGED_BIT : 0) | (uint32)CONTROLLER_STATUS_BIT | nuonControllerProperties);
  }
}

void DeviceDetect(MPE &mpe)
{
  const uint32 slot = mpe.regs[0];

  // no such slot (programs also pass -1), or no Controller array yet: nothing changed
  if((slot >= NUM_CONTROLLER_ENTRIES) || !controller)
  {
    mpe.regs[0] = 0xFFFFFFFFU;
    return;
  }
  if (!(SwapBytes(controller[slot].config) & CONTROLLER_CHANGED_BIT))
  {
    mpe.regs[0] = 0xFFFFFFFFU; // unchanged
    return;
  }
  if (!GamepadConnected(slot))
  {
    controller[slot] = {};
    mpe.regs[0] = 0; // acknowledge removal
    return;
  }
  controller[slot].config = SwapBytes((uint32)CONTROLLER_STATUS_BIT | nuonControllerProperties);
  mpe.regs[0] = 1;
}
