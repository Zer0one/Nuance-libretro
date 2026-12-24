#pragma once

// Wait loops: an MPE that polls for a packet, an interrupt, a flag in memory or
// the MPEG hardware runs the same few packets over and over, up to 54 million a
// second. When one iteration brings the MPE back to exactly the state it
// started from and nothing it reads can change by itself, every further
// iteration is the same one. The scheduler (MachineScheduler.cpp) then parks
// the MPE: its turns are counted, not executed, until something it depends on
// changes. It then goes on from the packet, the registers and the machine cycle
// at which the loop would have been. Nothing depends on a program or an
// address; the interpreter and the JIT are parked alike.
//
// A sender whose comm packet is refused, because the target's receive buffer
// is full, and that sends it again, waits too: the bus fails each packet in
// the same way until the target takes one (WaitLoop.cpp, CommSendFails).
//
// What may end a wait:
// - a change of a value that the loop reads, in RAM or in a register that the
//   hardware writes, or of the MPE's interrupt sources: compared after every
//   turn of another MPE and after the devices of every round;
// - code that reads or writes the MPE from outside (DMA into its memory, a BIOS
//   call, the MPEG hardware): it calls WaitLoopSync() first;
// - the MPEG hardware's own countdown and a MediaRead that is due.

#include "mpe.h"

struct MpeSchedulerState;

// Bit n: MPE n is parked, or an iteration of its loop is being recorded. Bit 4:
// an MPE was woken in this round after its place in it. Bit 8 + n: the turns of
// MPE n are looked at, for a loop or to record one.
extern uint32 waitLoopActive;
constexpr uint32 WAIT_LOOP_WATCHED = 0xFF;
// Packets counted without executing them, per MPE (part of perf_packets).
extern uint64 perf_skippedPackets[4];

void WaitLoopWake(uint32 mpeIndex);

// Before code outside the MPE's own turn reads or changes its registers or its
// local memory.
inline void WaitLoopSync(const uint32 mpeIndex)
{
    if (((waitLoopActive & 15) >> mpeIndex) & 1) WaitLoopWake(mpeIndex);
}
// The same before its local memory is only read: it has to be brought up to
// date only if the loop writes there.
void WaitLoopWakeWriter(uint32 mpeIndex);
inline void WaitLoopSyncToRead(const uint32 mpeIndex)
{
    if (((waitLoopActive & 15) >> mpeIndex) & 1) WaitLoopWakeWriter(mpeIndex);
}
inline void WaitLoopSyncAll()
{
    if (waitLoopActive & WAIT_LOOP_WATCHED)
        for (uint32 i = 0; i < 4; ++i) WaitLoopSync(i);
}

// For the scheduler. Between WaitLoopEnter and WaitLoopLeave only; outside, no
// MPE is parked and the machine's state is complete.
void WaitLoopEnter(MpeSchedulerState &scheduler);
void WaitLoopLeave();

extern uint32 waitLoopRunning;   // whose turn it is; 4: the devices
extern uint64 waitLoopTurnCycle; // where that turn began: its steps move the scheduler's cycle on
extern uint64 waitLoopLimit;     // the first cycle at which a parked MPE's turn must be executed
extern uint64 waitLoopDevicesDue; // the first one at which a round does more than turns
void WaitLoopCheckLimits();
void WaitLoopLook(MPE &mpe, uint32 packets, uint32 cycles);
uint64 WaitLoopNextTurn(uint64 nextCycle, uint64 dueCycle);
void WaitLoopCompare();

// A round of turns begins: an MPE whose next turn must be executed is woken.
// The next cycle of a parked MPE is UINT64_MAX: the round passes it over.
inline void WaitLoopRound(const uint64 schedulerCycle)
{
    if (schedulerCycle >= waitLoopLimit) WaitLoopCheckLimits();
}
// Before the turn of this MPE.
inline void WaitLoopTurnStarts(const uint32 mpeIndex) { waitLoopRunning = mpeIndex; }
// After it, with its packets counted and its next turn set: the turn's packets and cycles.
inline void WaitLoopTurnEnded(MPE &mpe, const uint32 packets, const uint32 cycles)
{
    if (waitLoopActive) WaitLoopLook(mpe, packets, cycles);
}
// The turns of a round are over. nextCycle is the next turn of the MPEs that
// run; returns the cycle of the next round. A parked MPE's turns make a round
// only where the round has something to do: from dueCycle() on.
template<class DueCycle> inline uint64 WaitLoopNextRound(uint64 nextCycle, DueCycle dueCycle)
{
    return waitLoopActive & WAIT_LOOP_WATCHED ? WaitLoopNextTurn(nextCycle, dueCycle()) : nextCycle;
}
// The devices have acted.
inline void WaitLoopDevicesDone(const uint64 schedulerCycle)
{
    if ((waitLoopActive & WAIT_LOOP_WATCHED) && schedulerCycle >= waitLoopDevicesDue) WaitLoopCompare();
}
// The same in a round that brought the clock up to date: a MediaRead may be due.
void WaitLoopClockAdvanced();
// The clock has jumped ahead without the MPEs (a game that keeps up with host time).
void WaitLoopClockJumped(uint64 from, uint64 to);
