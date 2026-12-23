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
uint32 nuonControllerProperties = KEYBOARD_JOYSTICK_PROPERTIES;
bool nuonControllerSpinner = false;
// The controller is announced at start-up as newly plugged in, and a game that
// looks (Tempest 3000) then stops at "your controller configuration has
// changed, press start". With this false it is presented as having been
// there all along.
bool nuonControllerAnnounceAtBoot = true;

// Which slots have a controller plugged in (see ControllerSetConnected).
// Slot 1 has one unless the frontend takes player 1's away (SetGamepadPort).
static std::atomic<bool> slotConnected[NUM_CONTROLLER_SLOTS] = { false, true };
// The players whose controller the frontend has plugged in, and how many of them are connected
// (SetGamepadPort, SetConnectedControllers)
static bool pluggedGamepads[MAX_PLAYERS] = {true, true, true, true};
static unsigned connectedControllers = 1;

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

// What the controller in a slot says it has: every one has the profile's (nuonControllerProperties),
// and [Spinner] adds the spinner to controller 1
static uint32 SlotProperties(const uint32 slot)
{
  return nuonEnv.bSpinner && slot == PlayerSlot(0) ? (nuonControllerProperties | CTRLR_QUADSPINNER1) : nuonControllerProperties;
}

static void ClearSlot(const uint32 slot)
{
  controller[slot].buttons = 0;
  controller[slot].d1.xAxis = 0;
  controller[slot].d2.yAxis = 0;
  controller[slot].d3.xAxis2 = 0;
  controller[slot].d4.yAxis2 = 0;
  controller[slot].d5.quadjoyX = 0;
  controller[slot].d6.quadjoyY = 0;
}

bool ControllerIsConnected(const uint32 slot)
{
  return (slot < NUM_CONTROLLER_SLOTS) && slotConnected[slot].load(std::memory_order_relaxed);
}

// The Nuance BIOS tells a running game about a controller that was plugged in or taken away. The Samsung
// player's firmware finds it out itself, on the controller bus.
static void AnnounceSlot(const uint32 slot)
{
  if (!controller)
    return; // ControllerInitialize announces it
  ControllerData &pad = controller[slot];
  pad = {};
  // The changed bit makes the game call _DeviceDetect. Status is set for a connected controller,
  // for the same reason as in ControllerInitialize
  pad.config = SwapBytes((uint32)CONTROLLER_CHANGED_BIT |
    (ControllerIsConnected(slot) ? ((uint32)CONTROLLER_STATUS_BIT | SlotProperties(slot)) : 0u));
}

// Whether it changed
static bool SetSlotConnected(const uint32 slot, const bool connected)
{
  if ((slot == 0) || (slot >= NUM_CONTROLLER_SLOTS))
    return false; // slot 0 is the remote
  if (slotConnected[slot].exchange(connected, std::memory_order_relaxed) == connected)
    return false;
  AnnounceSlot(slot);
  return true;
}

void ControllerSetConnected(const uint32 slot, const bool connected)
{
  // Slot 1 is player 1's: the frontend takes it away with SetGamepadPort
  if (slot >= 2)
    SetSlotConnected(slot, connected);
}

bool PlayerConnected(const unsigned player)
{
  return (player < MAX_PLAYERS) && ControllerIsConnected(PlayerSlot(player));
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
  controller[PlayerSlot(0)].d5.spinner1 = (int8)spinnerPosition;
}

static unsigned ConnectGamepads()
{
  unsigned changed = 0;
  for (unsigned player = 0; player < MAX_PLAYERS; ++player)
    if (SetSlotConnected(PlayerSlot(player), pluggedGamepads[player] && player < connectedControllers))
      changed |= 1u << player;
  return changed;
}

unsigned SetGamepadPort(unsigned player, bool plugged)
{
  if (player >= MAX_PLAYERS) return 0;
  pluggedGamepads[player] = plugged;
  return ConnectGamepads();
}

unsigned SetConnectedControllers(unsigned count)
{
  connectedControllers = count;
  return ConnectGamepads();
}

void SetGamepadButtons(unsigned player, uint16 buttons)
{
  if (player >= MAX_PLAYERS) return;
  if (nuonEnv.executePlayerFlash)
  {
    if (player >= NUON_GAMEPAD_PORTS) return; // one pad on each port of the controller bus
    AriesControllerBus::Input &input = AriesControllerInput(player);
    const uint8 spinner = input.spinner;
    input = {};
    input.spinner = spinner;
    if (PlayerConnected(player)) input.buttons = buttons;
  }
  else if (controller && PlayerConnected(player))
    controller[PlayerSlot(player)].buttons = SwapBytes(buttons);
}

unsigned ReconcileLoadedGamepads(const bool (&savedConnected)[MAX_PLAYERS])
{
  unsigned changed = 0;
  for (unsigned player = 0; controller && player < MAX_PLAYERS; ++player)
  {
    // the players of the save, not the program's memory, which a program may rewrite
    if (savedConnected[player] == PlayerConnected(player)) continue;
    AnnounceSlot(PlayerSlot(player));
    changed |= 1u << player;
  }
  return changed;
}

void ControllerInitialize(MPE &mpe)
{
  //return the last 144 bytes of the BIOS region
  mpe.regs[0] = CONTROLLER_ADDRESS;
  controller = (ControllerData *)(nuonEnv.GetPointerToMemory(mpe.mpeIndex, CONTROLLER_ADDRESS));
  for(uint32 i = 0; i < NUM_CONTROLLER_SLOTS; i++)
  {
    controller[i].config = 0;
    controller[i].remote_buttons = 0;
    ClearSlot(i);
  }

  spinnerCounts.store(0, std::memory_order_relaxed);
  spinnerRemainder = 0.0f;
  spinnerPosition = 0;

  //a connected controller has status set either way: a program that clears changed itself and then
  //reads status would otherwise see no controller
  for (uint32 slot = 1; slot < NUM_CONTROLLER_SLOTS; slot++)
  {
    if (ControllerIsConnected(slot))
      controller[slot].config = SwapBytes((uint32)(nuonControllerAnnounceAtBoot ? CONTROLLER_CHANGED_BIT : 0) | (uint32)CONTROLLER_STATUS_BIT | SlotProperties(slot));
  }
}

void DeviceDetect(MPE &mpe)
{
  const uint32 slot = mpe.regs[0];

  // no such slot (programs also pass -1), or no Controller array yet: nothing changed
  if(!controller || (slot >= NUM_CONTROLLER_SLOTS))
  {
    mpe.regs[0] = 0xFFFFFFFFU;
    return;
  }
  if (!(SwapBytes(controller[slot].config) & CONTROLLER_CHANGED_BIT))
  {
    mpe.regs[0] = 0xFFFFFFFFU; // unchanged
    return;
  }
  if (!ControllerIsConnected(slot))
  {
    controller[slot] = {};
    mpe.regs[0] = 0; // acknowledge removal
    return;
  }
  controller[slot].config = SwapBytes((uint32)CONTROLLER_STATUS_BIT | SlotProperties(slot));
  mpe.regs[0] = 1;
}
