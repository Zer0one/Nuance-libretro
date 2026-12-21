#pragma once

// How long DMA transfers take. The data still moves at once, when the command is
// given; what a program sees of the transfer's end comes at the cycle at which
// the bus would have carried it: the pending and active bits of mdmactl and
// odmactl, the done and ready interrupts, and the return of the BIOS calls that
// wait for the transfer.
//
// Documented (VM Labs, NUON Multi-Media Architecture, rev. 26, p. 147-148 and
// 157-158): the four MPEs share the Main Bus and the Other Bus, each of which
// carries one command at a time; a command is pending until its turn comes, then
// active until its data is over.
// Measured on a Samsung DVD-N501 (nuon-probe by Jim Edwards, with the fit of his
// MAME fork): the cycles of linear transfers, below.
// Calibrated, not measured by themselves: pixel transfers (PIXEL_PERCENT*), from
// the pace of Space Invaders XL on a DVD-N501 (README, "DMA transfer time").
// Not modelled, for want of a measurement: the MPEG hardware's motion commands,
// the bus priorities, the bus shared with the caches.

#include "basetypes.h"
#include <array>

class MPE;

enum class DmaBus : uint32 { Main, Other };

struct DmaTimingState
{
  // The commands of an MPE on a bus, in machine cycles. 0: none
  struct Channel
  {
    uint64 previousEnd, start, end; // of the last two commands
    uint64 ready;                   // the ready interrupt to come
    uint64 done[2];                 // the done interrupts to come, in order
  };
  std::array<std::array<Channel, 2>, 4> channels{};
  std::array<uint64, 2> busFree{};  // when each bus can take the next command
  uint64 nextInterrupt = UINT64_MAX;
};

// A command that the MPE gives now, of so many longs. bSignals: the done and ready interrupts follow it (not in the
// middle of a batch).
void DmaStart(MPE &mpe, DmaBus bus, uint32 longs, bool bRead, bool bPixels, bool bSignals);
// The longs that a pixel transfer fills or reads in the MPE's memory.
uint32 DmaPixelLongs(uint32 flags, uint32 xinfo, uint32 yinfo);
// What mdmactl or odmactl shows now: pending (bit 4) and the active level (bits 0-3).
uint32 DmaStatus(const MPE &mpe, DmaBus bus);
// Nothing of the MPE is on its way on that bus since before its present turn: only a command of its own changes that.
bool DmaIdle(const MPE &mpe, DmaBus bus);
// A BIOS call that returns when the MPE's transfers on that bus are over.
void DmaWait(MPE &mpe, DmaBus bus);

// The interrupts whose time has come; returns the cycle of the next one.
uint64 DmaInterrupts(DmaTimingState &state, uint64 cycle);
