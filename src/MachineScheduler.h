#pragma once

// The machine scheduler: the four MPEs at most one packet per cycle of the
// 54 MHz Aries clock (faster with the MPE Clock option, MpeClock.h), the communication bus, the board devices on the same
// cycle count, the system timers, the video field and the audio periods.

#include "basetypes.h"
#include "LibretroTiming.h"

class MPE;

// The machine clock: scheduler cycles, 54 million a second. The board devices,
// the PE, the disc drives, the system timers, video fields, audio periods and
// the BIOS's MediaRead all follow it (see "The pace" in MachineScheduler.cpp).
constexpr uint64 MACHINE_CLOCK_HZ = 54000000;
constexpr uint64 MACHINE_CYCLES_PER_USEC = MACHINE_CLOCK_HZ / 1000000;
uint64 MachineCycle();
inline uint64 MachineTimeUs() { return MachineCycle() / MACHINE_CYCLES_PER_USEC; }
// For the turn of an MPE. The machine time of the packet that it is at, in parts of a cycle
// (MpeClock.h), and the machine cycles that the turn has taken so far.
uint64 MpeTime(const MPE &mpe);
uint32 MpeTurnCycles(const MPE &mpe);
constexpr uint64 CyclesFromUs(uint64 us) { return us * MACHINE_CYCLES_PER_USEC; }
DmaTimingState &MachineDma(); // the transfers on the way, on the same clock
// For a frontend with a loop of its own (nuance-cli), which does not call
// RunMachineField.
void SetMachineCycle(uint64 cycle);

struct MachineFieldOptions {
    bool threaded = false;          // on a worker: sleep when idle, longer budget
    bool fastForward = false;
    double fastClockRate = 1.0;     // host fast-forward rate; 0 runs freely
    bool (*stopRequested)() = nullptr; // polled with the clock
    uint64 playerBudgetUs = 0;      // host time to run for at the player's pace; 0: the default
};

enum class MachineFieldEnd { Field, SystemReset };

// Runs up to the next video field (or the host budget). SystemReset: the
// firmware strobed the Aries system reset; the host resets the board (chip
// reset) before running again.
// nuonEnv.trigger_render_video tells whether the field ended.
MachineFieldEnd RunMachineField(const MachineFieldOptions &options);
// The player's last field ended late: the host cannot run the machine in real
// time. Always false for a game, whose clock keeps up with host time.
bool PlayerBehindHostTime();

// Video field period in microseconds (the BIOS's or the nominal one).
unsigned VideoFieldPeriodUs();

// The guest clock epoch: a new one restarts the scheduler at the next field.
void StartNewClockEpoch();
unsigned ClockEpoch();
// Incremented only at the emulated video interrupt.
uint64 CompletedVideoFields();
// Packets executed per MPE, for the host's performance report.
extern uint64 perf_packets[4];
