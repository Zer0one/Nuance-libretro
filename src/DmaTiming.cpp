// How long DMA transfers take (see DmaTiming.h).

#include "DmaTiming.h"
#include "MachineEvent.h"
#include "MachineScheduler.h"
#include "MpeClock.h"
#include "NuonEnvironment.h"
#include "mpe.h"

#include <algorithm>

extern NuonEnvironment nuonEnv;

namespace {
// In hundredths of a cycle. After the data the bus is busy for a while more: BUSY, and so much for each long.
struct Cost { uint32 command, perLong, busyPerLong; };
constexpr Cost COST[2][2] = { // of a write, of a read
  { { 1400, 102, 103 }, { 2600, 141, 50 } }, // Main Bus
  { { 4300, 171, 48 }, { 4700, 173, 32 } },  // Other Bus
};
constexpr uint32 BUSY = 1300;
// Of a linear transfer of as many longs: with the player's own BIOS (LLE), and with Nuance's (games only and HLE),
// whose calls and interrupts take the MPEs little or no time (README, "DMA transfer time")
constexpr uint32 PIXEL_PERCENT_FIRMWARE = 50, PIXEL_PERCENT = 78;

constexpr uint32 DONE[2] = { INT_MDMADONE, INT_ODMADONE }, READY[2] = { INT_MDMAREADY, INT_ODMAREADY };

// The cycle of the packet that the MPE is at
uint64 Now(const MPE &mpe) { return MpeTime(mpe) / MPE_TIME_PARTS; }

DmaTimingState::Channel &ChannelOf(const MPE &mpe, const DmaBus bus) { return MachineDma().channels[mpe.mpeIndex][(uint32)bus]; }
}

void DmaStart(MPE &mpe, const DmaBus bus, const uint32 longs, const bool bRead, const bool bPixels, const bool bSignals)
{
  DmaTimingState &dma = MachineDma();
  DmaTimingState::Channel &c = ChannelOf(mpe, bus);
  const Cost &cost = COST[(uint32)bus][bRead];
  const uint32 percent = !bPixels ? 100 : nuonEnv.executePlayerFlash ? PIXEL_PERCENT_FIRMWARE : PIXEL_PERCENT;
  const uint64 now = Now(mpe), start = std::max(now, dma.busFree[(uint32)bus]);
  const uint64 end = start + (cost.command + cost.perLong * longs) * percent / 10000;
  dma.busFree[(uint32)bus] = end + (BUSY + cost.busyPerLong * longs) * percent / 10000;

  c.previousEnd = c.end;
  c.start = start;
  c.end = end;
  if(!bSignals)
    return;
  // The controller can take the next command as soon as it has taken this one
  if(start > now)
    c.ready = start;
  else
  {
    c.ready = 0;
    mpe.TriggerInterrupt(READY[(uint32)bus]);
  }
  // A program that does not wait for its turn can have more than two on the way: the same interrupt then stands for both
  c.done[c.done[0] ? 1 : 0] = end;
  dma.nextInterrupt = std::min(dma.nextInterrupt, c.ready ? start : end);
  MachineEventAt(dma.nextInterrupt);
}

void MPE::AssertDMAReady(uint32 ready)
{
  for(uint32 bus = 0; bus < 2; bus++)
    if((ready & READY[bus]) && Now(*this) < ChannelOf(*this, (DmaBus)bus).start)
      ready &= ~READY[bus];
  if(ready)
    TriggerInterrupt(ready);
}

uint32 DmaPixelLongs(const uint32 flags, const uint32 xinfo, const uint32 yinfo)
{
  // 4-bit units of a pixel in the MPE's memory, with its Z, for each pixel type
  static constexpr uint8 UNITS[16] = { 4, 1, 4, 2, 8, 8, 16, 8, 8, 8, 8, 8, 4, 8, 8, 4 };
  const uint32 type = (flags >> 4) & 15;
  // Z compare mode 7: the pixels of a type that has a Z go without it
  const bool bNoZ = ((flags >> 1) & 7) == 7 && (type == 5 || type == 6 || (type >= 9 && type != 12 && type != 15));
  const uint32 pixels = ((xinfo >> 16) & 0x3FFU) * ((yinfo >> 16) & 0x3FFU);
  return std::max(1u, (pixels * (UNITS[type] >> bNoZ) + 7) / 8);
}

uint32 DmaStatus(const MPE &mpe, const DmaBus bus)
{
  const DmaTimingState::Channel &c = ChannelOf(mpe, bus);
  const uint64 now = Now(mpe);
  return ((now < c.start) ? 1U << 4 : 0) | ((now < c.previousEnd) + (now >= c.start && now < c.end));
}

bool DmaIdle(const MPE &mpe, const DmaBus bus) { return ChannelOf(mpe, bus).end <= MachineCycle(); }

void DmaWait(MPE &mpe, const DmaBus bus)
{
  // The MPE's cycles until then: fewer machine cycles each if MPE Clock is above 100%
  const uint64 now = MpeTime(mpe), end = ChannelOf(mpe, bus).end * MPE_TIME_PARTS;
  if(end > now)
    mpe.waitCycles += (uint32)((end - now + MpeCyclePartsAt(mpe.pcexec) - 1) / MpeCyclePartsAt(mpe.pcexec));
}

uint64 DmaInterrupts(DmaTimingState &dma, const uint64 cycle)
{
  uint64 next = UINT64_MAX;
  for(uint32 m = 0; m < 4; m++)
  {
    for(uint32 bus = 0; bus < 2; bus++)
    {
      DmaTimingState::Channel &c = dma.channels[m][bus];
      uint32 interrupts = 0;
      if(c.ready && c.ready <= cycle)
      {
        interrupts = READY[bus];
        c.ready = 0;
      }
      while(c.done[0] && c.done[0] <= cycle)
      {
        interrupts |= DONE[bus];
        c.done[0] = c.done[1];
        c.done[1] = 0;
      }
      if(interrupts)
        nuonEnv.mpe[m].TriggerInterrupt(interrupts);
      next = std::min({ next, c.ready ? c.ready : UINT64_MAX, c.done[0] ? c.done[0] : UINT64_MAX });
    }
  }
  return dma.nextInterrupt = next;
}
