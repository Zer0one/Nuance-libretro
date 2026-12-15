#include "basetypes.h"
#include <atomic>
#include "Bios.h"
#include "byteswap.h"
#include "mpe.h"
#include "joystick.h"
#include "NuonEnvironment.h"

extern NuonEnvironment nuonEnv;
ControllerData *controller;
#ifdef LIBRETRO
bool nuonGamepadConnected[NUON_GAMEPAD_PORTS] = {true, true};
#endif
uint32 nuonControllerProperties = KEYBOARD_JOYSTICK_PROPERTIES;
// The controller is announced at start-up as newly plugged in, and a game that
// looks (Tempest 3000) then stops at "your controller configuration has
// changed, press start". With this false it is presented as having been
// there all along.
bool nuonControllerAnnounceAtBoot = true;

#define NUM_CONTROLLER_ENTRIES (9)

static bool GamepadConnected(uint32 slot)
{
#ifdef LIBRETRO
  for (unsigned port = 0; port < NUON_GAMEPAD_PORTS; ++port)
    if (slot == NuonGamepadSlot(port))
      return nuonGamepadConnected[port];
  return false;
#else
  return slot == 1;
#endif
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
#ifndef LIBRETRO
  if (slot != 1)
  {
    controller[slot] = {};
    mpe.regs[0] = 0;
    return;
  }
#endif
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
