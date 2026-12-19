#pragma once

#include <array>
#include <cstdint>
#include "basetypes.h"
#include "DmaTiming.h"
#include "timer.h"

struct MpeSchedulerState {
    uint64 lastTimer0Us, lastTimer1Us, lastVideoUs, lastAudioUs;
    int64_t mpeCredit;
    uint64 schedulerCycle;
    std::array<uint64, 4> nextMpeCycle;
    std::array<uint32, 4> mpeFraction; // of a machine cycle, beyond the turn's own: parts of MPE_TIME_PARTS (MpeClock.h)
    uint64 mpeCreditTime, cycleFraction;
    unsigned startupFrames;
    DmaTimingState dma;
};

struct EmulationTimingState {
    GuestClockState clock;
    MpeSchedulerState scheduler;
    std::array<int32, 3> timerRates;
};

// Call at a scheduler boundary with the emulation worker parked or stopped.
// This is the timing component of a state, independent of its on-disk encoding.
EmulationTimingState CaptureEmulationTiming();
void RestoreEmulationTiming(const EmulationTimingState &state);
