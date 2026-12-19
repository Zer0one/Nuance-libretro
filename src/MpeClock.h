#pragma once

#include <atomic>
#include "basetypes.h"

// MPE Clock: the core option, [MpeClock] in nuance.cfg for the app. How fast the four MPEs run,
// in percent of the real ones: 100, 125, 150 or 200. It scales all that an MPE spends in its own
// cycles: packets, dead cycles and the waits for external memory (MemoryWaits.h). Everything else
// keeps its time on the 54 MHz machine clock: DMA transfers, the MPEG unit, video, audio, the
// timers and the disc drives.
constexpr unsigned MpeClockNative = 100;
extern std::atomic<unsigned> mpeClock;

// "100%", "125%", "150%" or "200%", with or without the sign; anything else is 100
unsigned MpeClockFromName(const char *name);

// The time of the MPEs is counted in parts of a machine cycle, of which an MPE cycle takes a whole
// number at each of these clocks: 120, 96, 80 and 60. What a turn leaves over of a machine cycle
// stays with the MPE (MpeSchedulerState::mpeFraction), so that no clock drifts.
constexpr uint32 MPE_TIME_PARTS = 120;
constexpr uint32 MpeCycleParts(const unsigned clock) { return MPE_TIME_PARTS * 100 / clock; }
static_assert(MpeCycleParts(100) == 120 && MpeCycleParts(125) == 96 && MpeCycleParts(150) == 80 && MpeCycleParts(200) == 60);
// Of the field that runs: the scheduler takes the option at the start of each.
extern uint32 mpeCycleParts;
