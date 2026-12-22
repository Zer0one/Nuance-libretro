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

// The turns of the MPEs follow slices of the machine clock: a turn that begins in a slice goes on to the
// first jump at or past the slice's end, whichever engine runs it (MachineScheduler.cpp), so that what
// the MPEs do does not depend on which of their code is compiled.
constexpr uint32 MPE_SLICE_CYCLES = 64;

// Samsung DVD-N501: MPE Clock Scope, the core option, [MpeClockScope] in nuance.cfg for the app. With
// the Samsung DVD-N501 firmware (LLE), Game Code Only (the default) keeps the firmware's resident code at
// the real clock, as the player's hardware: the kernel, BIOS and HAL in the top megabyte of system RAM.
// All Code runs it at the MPE Clock too. A game that streams its data through the firmware loses step
// with the hardware when the firmware outruns it (Space Invaders XL, Ballistic, Merlin Racing).
// Without a NUON program on the disc (DVD-Video, Video CD, audio CD) all MPE code keeps the real clock:
// the player's own programs lie below that megabyte, and race with the video hardware too.
extern std::atomic<bool> mpeClockAllCode;
// "AllCode" or "all_code" is All Code; anything else is Game Code Only
bool MpeClockAllCodeFromName(const char *name);
constexpr uint32 SAMSUNG_FIRMWARE_RESIDENT_BASE = 0x80700000;
constexpr uint32 SAMSUNG_FIRMWARE_RESIDENT_SIZE = 0x100000;
// The parts of a machine cycle that an MPE cycle takes for code at pc
uint32 MpeCyclePartsAt(uint32 pc);
