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

// Quadrature spinner (CTRLR_QUADSPINNER1) on controller 1, as in the official project ([Spinner],
// the Windows app's mouse X axis). The host adds raw mouse X counts from its input thread; once per
// video frame SpinnerUpdate() scales them into spinner steps and writes d5.spinner1 as a
// free-running position that wraps at 8 bits (the value a POLYFACE spinner reports for QUADX).
// Tempest 3000 turns the claw counter-clockwise when the position grows, so mouse right (a spinner
// turned clockwise) counts down. It also ignores large jumps (32 per game frame does nothing, 16
// works), so a single update moves at most SPINNER_MAX_STEP; faster movement is dropped.
static constexpr int32 SPINNER_MAX_STEP = 8;
static std::atomic<int32> spinnerCounts{0};
static float spinnerRemainder = 0.0f;
static uint8 spinnerPosition = 0;

// What a slot's controller says it has: [Spinner] adds the spinner to controller 1
static uint32 SlotProperties(uint32 slot)
{
  return nuonEnv.bSpinner && slot == NuonGamepadSlot(0) ? (nuonControllerProperties | CTRLR_QUADSPINNER1) : nuonControllerProperties;
}

void SpinnerAddCounts(const int32 counts)
{
  spinnerCounts.fetch_add(counts, std::memory_order_relaxed);
}

void SpinnerUpdate()
{
  const int32 counts = spinnerCounts.exchange(0, std::memory_order_relaxed);
  if (!controller || !nuonEnv.bSpinner)
    return;

  spinnerRemainder += (float)counts * nuonEnv.spinnerScale;
  int32 steps = (int32)spinnerRemainder; // toward zero, the fraction carries over
  spinnerRemainder -= (float)steps;
  if (steps > SPINNER_MAX_STEP) steps = SPINNER_MAX_STEP;
  if (steps < -SPINNER_MAX_STEP) steps = -SPINNER_MAX_STEP;

  spinnerPosition = (uint8)(spinnerPosition + (nuonEnv.bSpinnerInvert ? steps : -steps));
  controller[NuonGamepadSlot(0)].d5.spinner1 = (int8)spinnerPosition;
}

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
    (nuonGamepadConnected[port] ? (uint32)CONTROLLER_STATUS_BIT | SlotProperties(NuonGamepadSlot(port)) : 0u)); // status as at boot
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
  spinnerCounts.store(0, std::memory_order_relaxed);
  spinnerRemainder = 0.0f;
  spinnerPosition = 0;
  for(uint32 i = 0; i < NUM_CONTROLLER_ENTRIES; i++)
  {
    controller[i] = {};
    //a connected controller has status set either way: a program that clears changed itself and
    //then reads status would otherwise see no controller
    if (GamepadConnected(i))
      controller[i].config = SwapBytes((uint32)(nuonControllerAnnounceAtBoot ? CONTROLLER_CHANGED_BIT : 0) | (uint32)CONTROLLER_STATUS_BIT | SlotProperties(i));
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
  controller[slot].config = SwapBytes((uint32)CONTROLLER_STATUS_BIT | SlotProperties(slot));
  mpe.regs[0] = 1;
}
