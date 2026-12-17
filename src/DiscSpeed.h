#pragma once

#include <atomic>
#include <cstdint>

// Disc Drive Speed: the core option, [DiscDriveSpeed] in nuance.cfg for the app. Every drive
// model reads it: the Samsung player's drive (DiscDrive.h), the BIOS MediaRead (media.cpp) and
// the CD drive used without the presentation engine (pe_loader.cpp). Data comes at this multiple
// of the medium's own speed (DVD 1x, CD data 2x), or with Immediate as soon as its receiver takes
// it, without seek time. CD audio always plays at 1x.
constexpr unsigned DiscSpeedImmediate = 0;
constexpr unsigned DiscSpeedNative = 1;
extern std::atomic<unsigned> discSpeed;

// "Native", "2x", "4x", "8x" or "Immediate"; anything else is Native
unsigned DiscSpeedFromName(const char *name);
const char *DiscSpeedName(unsigned speed);

// Machine clock cycles (54 MHz) for data that takes 'native' cycles at the medium's own speed
inline uint64_t DiscDataCycles(uint64_t native)
{
    const unsigned speed = discSpeed.load(std::memory_order_relaxed);
    return speed ? native / speed : 0;
}
inline bool DiscSpeedImmediateSelected()
{
    return discSpeed.load(std::memory_order_relaxed) == DiscSpeedImmediate;
}
// A seek takes its native time at every speed but Immediate
inline uint64_t DiscSeekCycles(uint64_t native)
{
    return DiscSpeedImmediateSelected() ? 0 : native;
}

// DVD at 1x: 1,385,000 bytes a second, a 2048-byte sector every 79861 machine clock cycles
constexpr uint64_t DvdCyclesPerSector = 79861;
// A CD drive's seek, from the play command to the first data
constexpr uint64_t CdSeekCycles = 54000000 / 30;
