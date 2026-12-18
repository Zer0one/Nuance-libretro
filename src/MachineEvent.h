#pragma once

#include <cstdint>

// The machine clock's next device event: the earliest machine cycle at which a
// board device (timer 0, raster compare, controller bus, audio DMA, disc
// drive) or the scheduler's own clock check is due. The scheduler tests only
// this one deadline after each turn of the MPEs (see MachineScheduler.cpp).
// A device that sets a deadline of its own lowers it here; the scheduler sets
// it again from all of them whenever it is reached.
extern uint64_t machineNextEvent;

inline void MachineEventAt(uint64_t cycle)
{
    if (cycle < machineNextEvent) machineNextEvent = cycle;
}
