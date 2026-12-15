#pragma once

// The machine scheduler: the four MPEs at most one packet per cycle of the
// 54 MHz Aries clock, the communication bus, the board devices on the same
// cycle count, the system timers, the video field and the audio periods.

#include "basetypes.h"
#include "LibretroTiming.h"

struct MachineFieldOptions {
    bool threaded = false;          // on a worker: sleep when idle, longer budget
    bool fastForward = false;
    double fastClockRate = 1.0;     // host fast-forward rate; 0 runs freely
    bool (*stopRequested)() = nullptr; // polled with the clock
};

enum class MachineFieldEnd { Field, SystemReset };

// Runs up to the next video field (or the host budget). SystemReset: the
// firmware strobed the Aries system reset; the host resets the board (chip
// reset) before running again.
MachineFieldEnd RunMachineField(const MachineFieldOptions &options);

// Video field period in microseconds (the BIOS's or the nominal one).
unsigned VideoFieldPeriodUs();

// The guest clock epoch: a new one restarts the scheduler at the next field.
void StartNewClockEpoch();
unsigned ClockEpoch();
// Incremented only at the emulated video interrupt.
uint64 CompletedVideoFields();
// Packets executed per MPE, for the host's performance report.
extern uint64 perf_packets[4];

uint64 PlayerSchedulerCycle();
