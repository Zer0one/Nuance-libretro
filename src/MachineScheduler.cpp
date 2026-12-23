// The machine scheduler (see MachineScheduler.h).
// Moved from libretro.cpp without changes in behaviour.

#include "MachineScheduler.h"
#include "AriesBoard.h"
#include "Bios.h"
#include "EngineLog.h"
#include "MpegFfmpeg.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"
#include "byteswap.h"
#include "comm.h"
#include "hal_n501.h"
#include "media.h"
#include "MpeClock.h"
#include "pe_loader.h"
#include "mpe.h"
#include "player_rom.h"
#include "timer.h"
#include "video.h"
#include "WaitLoop.h"

#include <algorithm>
#include <cstdio>
#include <chrono>
#include <cstdlib>
#include <thread>

extern NuonEnvironment nuonEnv;
extern bool bRun;

uint64 perf_packets[4] = {}; // packets executed per MPE since the last NUANCE_PERF report
// Only changed while the emulation thread is stopped.
static unsigned emuClockEpoch = 0;
// Incremented only at the emulated video interrupt. The worker is parked before sampling.
static uint64 completedVideoFields = 0;
static MpeSchedulerState scheduler;

uint64 MachineCycle() { return scheduler.schedulerCycle; }
void SetMachineCycle(uint64 cycle)
{
    scheduler.schedulerCycle = cycle;
    if (cycle >= scheduler.dma.nextInterrupt) DmaInterrupts(scheduler.dma, cycle);
}
DmaTimingState &MachineDma() { return scheduler.dma; }

std::atomic<unsigned> mpeClock{MpeClockNative};
uint32 mpeCycleParts = MPE_TIME_PARTS;
std::atomic<bool> mpeClockAllCode{false};
bool MpeClockAllCodeFromName(const char *name)
{
    return !_stricmp(name, "AllCode") || !_stricmp(name, "all_code");
}
uint32 MpeCyclePartsAt(const uint32 pc)
{
    return (nuonEnv.executePlayerFlash && !mpeClockAllCode.load(std::memory_order_relaxed) &&
            pc - SAMSUNG_FIRMWARE_RESIDENT_BASE < SAMSUNG_FIRMWARE_RESIDENT_SIZE) ? MPE_TIME_PARTS : mpeCycleParts;
}
unsigned MpeClockFromName(const char *name)
{
    const int percent = std::atoi(name);
    return percent == 125 || percent == 150 || percent == 200 ? unsigned(percent) : MpeClockNative;
}
static uint64 PartsInTurn(const MPE &mpe)
{
    return scheduler.mpeFraction[mpe.mpeIndex] + (mpe.cycleCounter + mpe.waitCycles) * MpeCyclePartsAt(mpe.pcexec);
}
uint64 MpeTime(const MPE &mpe) { return scheduler.schedulerCycle * MPE_TIME_PARTS + PartsInTurn(mpe); }
uint32 MpeTurnCycles(const MPE &mpe) { return uint32(PartsInTurn(mpe) / MPE_TIME_PARTS); }

// The pace. Timers, video fields, audio, the board's devices and the drives
// all follow the machine clock, and the machine does not run ahead of host time
// (or of the frontend's fast-forward rate). What happens when the host cannot
// execute the packets that the clock asks for depends on what runs:
// - the PE, a disc drive or the Samsung player: the whole machine slows down,
//   since the player's decoders need those packets (docs/dvd-player.md, "Speed");
// - a game on the Nuance BIOS: the clock keeps up with host time and the MPEs
//   execute fewer packets in that time, as when the game's timers read host time.
namespace {
constexpr uint64 POLL_CYCLES = CyclesFromUs(16);   // timers, video field, audio and host time are checked this often
constexpr int64_t LATE_US = 1000;
constexpr uint64 LOOK_US = 250;              // host time between two looks at the pace
constexpr uint64 KEEP_UP_CYCLES = CyclesFromUs(4000); // how far a game's clock may fall behind host time

struct Pace {
    bool active = false;          // the last field ran at this pace
    bool keepUp = false;          // the clock keeps up with host time (a game), else the machine slows down
    uint64 guestBase = 0;         // guest time (usec) at cycle 0
    bool restored = false;        // guestBase comes from a saved state
    uint64 lookedUs = 0;          // host time of the last look
    int64_t dueUs = 0;            // host time at which the field is due
    bool fieldOpen = false;       // the field has not ended yet
    bool late = false;            // the last field ended more than LATE_US after it was due
    uint64 limit = 0;             // cycle that host time has reached: the machine waits there

    void Enter(uint64 hostNow, int64_t fieldUs)
    {
        // The frontend's time between two calls belongs to the field, unless
        // it was a pause.
        const int64_t gap = int64_t(hostNow - lookedUs);
        if (gap >= fieldUs) dueUs = fieldOpen ? dueUs + gap : int64_t(hostNow);
        if (!fieldOpen) dueUs += fieldUs;
        fieldOpen = true;
    }

    void FieldEnded(uint64 hostNow, int64_t fieldUs)
    {
        late = int64_t(hostNow) - dueUs > LATE_US;
        // A field or more late: not caught up.
        if (int64_t(hostNow) - dueUs >= fieldUs) dueUs = int64_t(hostNow);
        fieldOpen = false;
        lookedUs = hostNow;
    }

    void Look(uint64 hostNow, uint64 fieldEnd, double speed)
    {
        lookedUs = hostNow;
        const double leftUs = double(dueUs - int64_t(hostNow));
        limit = uint64(std::max<int64_t>(0, int64_t(fieldEnd) - int64_t(leftUs * MACHINE_CYCLES_PER_USEC * speed)));
    }
};
Pace pace;
}

bool PlayerBehindHostTime() { return pace.active && pace.late && !pace.keepUp; }

void StartNewClockEpoch()
{
    ++emuClockEpoch;
    scheduler.schedulerCycle = 0; // devices set up before the next field read it
    std::fill_n(CommRecvReadCycles(), 4, 0);
    pace = {};
}
unsigned ClockEpoch() { return emuClockEpoch; }
uint64 CompletedVideoFields() { return completedVideoFields; }

unsigned VideoFieldPeriodUs()
{
    const int period = nuonEnv.timer_rate[2];
    return period > 0 ? unsigned(period) : 1000000u / VIDEO_HZ;
}

static unsigned schedulerEpoch = ~0u;
static uint64 lastHostTimingCheck;

static void EnsureSchedulerStarted(uint64 guestNow)
{
    if (schedulerEpoch == emuClockEpoch)
        return;
    scheduler = {};
    std::fill_n(CommRecvReadCycles(), 4, 0);
    hardwareTimer0 = {};
    scheduler.lastTimer0Us = scheduler.lastTimer1Us = scheduler.lastVideoUs = scheduler.lastAudioUs = guestNow;
    scheduler.mpeCreditTime = guestNow;
    scheduler.mpeCredit = 1;
    schedulerEpoch = emuClockEpoch;
    lastHostTimingCheck = 0;
}

// timerPre=53 divides the Aries 54 MHz clock to one tick per microsecond.
bool WriteAriesTimer0(uint32 reload)
{
    if (reload > 0xfffffu) return false;
    const int period = reload ? int(reload + 1) : -1;
    if (nuonEnv.timer_rate[0] == period) return true;
    // A changed reload for a running hardware counter takes effect only at
    // rollover. Leave that operation pending until this path models it.
    if (nuonEnv.timer_rate[0] > 0) return false;
    const uint64 now = GuestTimeUs(useconds_since_start());
    EnsureSchedulerStarted(now);
    scheduler.lastTimer0Us = now;
    nuonEnv.timer_rate[0] = period;
    return true;
}

EmulationTimingState CaptureEmulationTiming()
{
    auto clock = CaptureGuestClock(useconds_since_start());
    EnsureSchedulerStarted(clock.elapsedUs);
    // Between two fields guest time can follow host time, also while the frontend is paused: the
    // machine is where its own clock is.
    if (pace.active || pace.restored) clock.elapsedUs = pace.guestBase + MachineTimeUs();
    return {clock, scheduler, {nuonEnv.timer_rate[0], nuonEnv.timer_rate[1], nuonEnv.timer_rate[2]}};
}

void RestoreEmulationTiming(const EmulationTimingState &state)
{
    RestoreGuestClock(state.clock, useconds_since_start());
    scheduler = state.scheduler;
    pace = {};
    pace.restored = true;
    pace.guestBase = state.clock.elapsedUs - state.scheduler.schedulerCycle / MACHINE_CYCLES_PER_USEC;
    std::copy(state.timerRates.begin(), state.timerRates.end(), nuonEnv.timer_rate);
    schedulerEpoch = ++emuClockEpoch;
    lastHostTimingCheck = 0;
}

uint64_t machineNextEvent = 0;

// The board devices' deadlines and the next clock check: the one deadline of
// the scheduler loop. A disc packet overdue while the CDI is not modelled (no
// player, no program disc) does not count: nothing would take it.
static uint64 NextMachineEvent(uint64 nextPoll, uint64 cycle)
{
    const uint64 disc = discDrive.nextPacket > cycle || DiscDriveCdiModelled() ? discDrive.nextPacket : UINT64_MAX;
    return std::min({nextPoll, hardwareTimer0.nextInterrupt, playerRaster.next, playerControllers.next, playerAudio.next, scheduler.dma.nextInterrupt, disc});
}

// The first cycle at which a round has something to do besides the turns of the
// MPEs: until then, rounds in which every MPE only waits (WaitLoop.h) are not
// run. 0: something is pending, and each round looks at it.
static uint64 NextRoundDue()
{
    if (nuonEnv.pendingCommRequests || nuonEnv.schedule_intsrc ||
        nuonEnv.busConfig.pendingCdiReceiver != AriesBusConfig::NoCdiReceiver)
        return 0;
    return nuonEnv.bPEPump ? std::min<uint64>(machineNextEvent, PE_NextPumpCycle()) : machineNextEvent;
}

// The turns of an MPE that come one after the other with nothing between them
// are run without a round each: the first cycle at which there may be
// something else, the next turn of another MPE, an event of the devices or
// something that this MPE has left the round to do. The order of the turns and
// the cycle of each are those of the rounds.
static uint64 TurnsAloneUntil(const int running)
{
    const MPE &mpe = nuonEnv.mpe[running];
    if (!(mpe.mpectl & MPECTRL_MPEGO) || (running == 3 && nuonEnv.MPE3wait_fieldCounter) ||
        nuonEnv.trigger_render_video || !bRun || (nuonEnv.debugCtrl & NuonEnvironment::SystemReset))
        return 0;
    uint64 cycle = NextRoundDue();
    for (int i = 0; i < 4; ++i)
        if (i != running && (nuonEnv.mpe[i].mpectl & MPECTRL_MPEGO) && !(i == 3 && nuonEnv.MPE3wait_fieldCounter))
            cycle = std::min(cycle, scheduler.nextMpeCycle[i]);
    return cycle;
}

// Run the four MPEs, communication bus and devices up to the next video
// field. The frontend and the dedicated worker use the same field boundary.
// Two builds of one loop: paced (see Pace above) and an unlimited fast
// forward, which runs freely on the machine clock and compiles without the pace.
template <bool paced> static MachineFieldEnd RunField(const MachineFieldOptions &options, const bool keepUp)
{
    const bool bThreaded = options.threaded;
    const bool fastForward = options.fastForward;
    const double fastClockRate = options.fastClockRate;
    nuonEnv.trigger_render_video = false;
    uint32 cycles = 0;
    const uint64 frame_budget_start = useconds_since_start();
    StartGuestClock(frame_budget_start);
    const uint64 guestStart = GuestTimeUs(frame_budget_start);
    EnsureSchedulerStarted(guestStart);
    auto &[last_time0, last_time1, last_time2, last_time3, mpeCredit, schedulerCycle,
           nextMpeCycle, mpeFraction, mpeCreditTime, cycleFraction, init_frames, dma] = scheduler;
    // Give the BIOS more execution time during the first 100 frames.
    const uint64 frame_budget_us = (init_frames < 100) ? 50000 : (n501PalRaster ? VideoFieldPeriodUs() : 16000u);
    if (init_frames < 100)
        ++init_frames;
    uint64 clockCycle = schedulerCycle;
    if (paced)
        cycleFraction = 0;
    const double speed = fastForward ? fastClockRate : 1.0;
    const auto fieldEnd = [&] { return CyclesFromUs(last_time2 + VideoFieldPeriodUs() - pace.guestBase); };
    const auto look = [&](uint64 hostNow) { pace.Look(hostNow, fieldEnd(), speed); };
    // Guest time is then the machine clock, not host time.
    const auto followMachineClock = [&] {
        const uint64 due = pace.guestBase + MachineTimeUs();
        AdvanceFrameClock(due - GuestTimeUs(frame_budget_start));
        return due;
    };
    const bool frameClockBefore = paced && SetFrameClock(true);
    uint64 nextPoll = 0;
    if (paced) {
        if (!pace.active) {
            const uint64 guestBase = pace.restored ? pace.guestBase : guestStart - schedulerCycle / MACHINE_CYCLES_PER_USEC;
            pace = {};
            pace.guestBase = guestBase;
        }
        pace.keepUp = keepUp;
        followMachineClock();
        pace.Enter(frame_budget_start, int64_t(VideoFieldPeriodUs() / speed));
        look(frame_budget_start);
        pace.active = true;
    }
    machineNextEvent = NextMachineEvent(nextPoll, schedulerCycle);
    // Game Code Only: a film or an audio CD has no NUON program to speed up, only the player's own programs
    const bool playerOnly = nuonEnv.executePlayerFlash && !mpeClockAllCode.load(std::memory_order_relaxed) && !SamsungDiscHasProgram();
    mpeCycleParts = MpeCycleParts(playerOnly ? MpeClockNative : mpeClock.load(std::memory_order_relaxed));
    WaitLoopEnter(scheduler);
    const auto leave = [&] {
        WaitLoopLeave();
        if (!paced) return;
        // Guest time goes on from here, on host time if the machine stops.
        mpeCreditTime = followMachineClock();
        mpeCredit = 1;
        if (nuonEnv.trigger_render_video)
            pace.FieldEnded(useconds_since_start(), int64_t(VideoFieldPeriodUs() / speed));
        SetFrameClock(frameClockBefore);
    };
    while (bRun && !nuonEnv.trigger_render_video)
    {
        cycles++;

        // No MPE runs faster than the real one, or than the MPE Clock option asks
        // for: an Aries MPE executes at most one packet per cycle of its 54 MHz
        // clock, and the clock does not run ahead of host time. Games that do
        // not wait for the display, Tempest 3000 among them, otherwise play too
        // fast once the host can outrun the hardware. A native block can contain many packets: the MPE's next
        // turn is at the end of that block, so peers can run in the meantime.
        const bool ahead = paced && schedulerCycle >= pace.limit;
        if (!ahead) {
            uint64 nextCycle = UINT64_MAX;
            // An MPE that does not run in the next round (stopped by a halt or by another MPE, MPE3 waiting for
            // the field) gives it no cycle: otherwise a round would be at the cycle where its next turn would have
            // been, with no turn in it, only where no turn of another MPE comes before. That depends on the rounds
            // of the MPEs that wait, and a parked one has none (WaitLoop.h): the devices were looked at later
            // without parking, and the turns of the system timers drifted apart (Tempest 3000, Nuance BIOS).
            const auto runsNext = [&](const int i) {
                return (nuonEnv.mpe[i].mpectl & MPECTRL_MPEGO) && !(i == 3 && nuonEnv.MPE3wait_fieldCounter);
            };
            uint32 counted = 0;
            const auto turns = [&]<bool waitLoops>() {
                for (int i = 3; i >= 0; --i) {
                    MPE &mpe = nuonEnv.mpe[i];
                    if (!(mpe.mpectl & MPECTRL_MPEGO) || (i == 3 && nuonEnv.MPE3wait_fieldCounter))
                        continue;
                    if (nextMpeCycle[i] <= schedulerCycle) {
                        if constexpr (waitLoops) WaitLoopTurnStarts(i);
                        for (;;) {
                            const uint64 turnStart = schedulerCycle;
                            if constexpr (waitLoops) waitLoopTurnCycle = turnStart;
                            // A turn goes on to the first jump at or past the end of its slice (MPE_SLICE_CYCLES):
                            // a packet after which the MPE does not go on with the next one in memory (a branch
                            // that is taken, at the end of its delay slots, a call, a return). Compiled code can
                            // stop only there, at the end of a block, so every engine stops there. The turn runs
                            // in steps, a packet for the interpreter, compiled code for the JIT, and each step
                            // begins at its own cycle. A step that gives the round something to do (a message on
                            // the bus, an interrupt for an MPE, the disc drive's answer) ends the turn, so that
                            // it is done at once: the Samsung firmware waits only so long for the board's
                            // answers. The devices' own deadlines do not end a turn, so that its length depends
                            // on the MPE alone and an MPE in a wait loop is parked alike (WaitLoop.h).
                            const uint64 sliceEnd = (schedulerCycle / MPE_SLICE_CYCLES + 1) * MPE_SLICE_CYCLES;
                            uint32 turnPackets = 0, turnCycles = 0;
#ifdef USE_A64_JIT
                            bool compiled = false;
#endif
                            uint64 next;
                            for (;;) {
                                const uint32 turnPc = mpe.pcexec; // the step's time follows its first packet's code
                                const uint32 stepParts = MpeCyclePartsAt(turnPc);
                                const uint64 now = schedulerCycle * MPE_TIME_PARTS + mpeFraction[i], end = sliceEnd * MPE_TIME_PARTS;
                                // Past the end, compiled code runs a block at a time, to the jump that ends the turn
                                mpe.sliceCyclesLeft = now < end ? uint32((end - now + stepParts - 1) / stepParts) : 1;
                                const uint32 commBefore = nuonEnv.pendingCommRequests;
                                const LONG interruptsBefore = nuonEnv.schedule_intsrc;
                                const unsigned cdiBefore = nuonEnv.busConfig.pendingCdiReceiver;
#ifdef USE_A64_JIT
                                const auto step = mpe.RunCompiledTurn();
                                if (step == MPE::CompiledTurn::None) mpe.FetchDecodeExecute();
                                else compiled = true;
#else
                                mpe.FetchDecodeExecute();
#endif
                                const uint32 packets = uint32(mpe.cycleCounter), length = mpe.TurnLength();
                                perf_packets[i] += packets;
                                turnPackets += packets;
                                turnCycles += length;
                                const uint64 parts = mpeFraction[i] + uint64(length) * stepParts;
                                mpeFraction[i] = uint32(parts % MPE_TIME_PARTS);
                                next = nextMpeCycle[i] = schedulerCycle + parts / MPE_TIME_PARTS;
                                if ((next >= sliceEnd && mpe.pcexec != mpe.nextInLine) || nuonEnv.pendingCommRequests != commBefore || nuonEnv.schedule_intsrc != interruptsBefore ||
                                    nuonEnv.busConfig.pendingCdiReceiver != cdiBefore || !(mpe.mpectl & MPECTRL_MPEGO) || (i == 3 && nuonEnv.MPE3wait_fieldCounter) ||
                                    (nuonEnv.debugCtrl & NuonEnvironment::SystemReset))
                                    break;
                                schedulerCycle = next;
                            }
                            mpe.sliceCyclesLeft = 0;
                            // The round goes on at the start of the last turn run, as without the steps: an MPE that
                            // this one has started runs in the round of the turn that started it.
                            schedulerCycle = turnStart;
                            // The turn as a whole, as the state keeps it: the same for every engine
                            mpe.cycleCounter = turnPackets;
                            mpe.waitCycles = 0;
                            if constexpr (waitLoops) WaitLoopTurnEnded(mpe, turnPackets, turnCycles);
#ifdef USE_A64_JIT
                            // The next turns of a compiled MPE that come before anything else (TurnsAloneUntil)
                            // run here, without a round each: the round would give them to this MPE all the same
                            if (!compiled || (nuonEnv.debugCtrl & NuonEnvironment::SystemReset)) break;
                            if (nextMpeCycle[i] != next) break; // parked
                            if (next >= std::min({TurnsAloneUntil(i), nextCycle, waitLoopLimit, paced ? pace.limit : UINT64_MAX})) break;
                            schedulerCycle = next;
#else
                            break;
#endif
                        }
                    }
                    counted |= 1u << i;
                    if (runsNext(i)) nextCycle = std::min(nextCycle, nextMpeCycle[i]);
                }
                // One stopped after its place in the round
                for (int i = 0; i < 4; ++i)
                    if (((counted >> i) & 1) && !runsNext(i) && nextCycle == nextMpeCycle[i]) {
                        nextCycle = UINT64_MAX;
                        for (int j = 0; j < 4; ++j)
                            if (((counted >> j) & 1) && runsNext(j)) nextCycle = std::min(nextCycle, nextMpeCycle[j]);
                        break;
                    }
            };
            // Only a clock check begins a search for wait loops.
            if (waitLoopActive) {
                WaitLoopRound(schedulerCycle);
                turns.template operator()<true>();
                nextCycle = WaitLoopNextRound(nextCycle, NextRoundDue);
            } else
                turns.template operator()<false>();
            // No runnable MPE (all stopped, MPE3 waiting for the field): the
            // clock goes on to the next device event or clock check.
            schedulerCycle = nextCycle != UINT64_MAX ? nextCycle : std::max(schedulerCycle + 1, machineNextEvent);
        }

        // One test for the board's devices and the clock check
        const bool due = schedulerCycle >= machineNextEvent;
        if (due) {
            if (schedulerCycle >= dma.nextInterrupt)
                DmaInterrupts(dma, schedulerCycle);
            // Only the Samsung firmware programs these devices; idle, they are never due
            if (schedulerCycle >= hardwareTimer0.nextInterrupt)
                AdvanceAriesTimer0(schedulerCycle);
            if (schedulerCycle >= playerRaster.next)
                AdvancePlayerRaster(schedulerCycle);
            if (schedulerCycle >= playerControllers.next)
                playerControllers.Advance(nuonEnv, schedulerCycle);
            if (schedulerCycle >= playerAudio.next)
                playerAudio.Advance(nuonEnv, schedulerCycle);
        }
        if (nuonEnv.pendingCommRequests)
            DoCommBusController();

        // comm.cpp accepts the request from the Samsung firmware only
        if (nuonEnv.debugCtrl & NuonEnvironment::SystemReset) {
            EngineLogf("libretro: N501 Aries system reset requested by firmware\n");
            leave();
            return MachineFieldEnd::SystemReset; // The next field starts a fresh scheduler epoch.
        }

        // The cheap test first: DiscDriveCdiModelled() is calls into other units
        if (nuonEnv.busConfig.pendingCdiReceiver != AriesBusConfig::NoCdiReceiver && DiscDriveCdiModelled())
            DeliverCdiMasterResult();
        if (due && schedulerCycle >= discDrive.nextPacket && DiscDriveCdiModelled())
            AdvanceDiscInput(schedulerCycle);

        bool clockAdvanced = false;
        if (due || ahead) {
            if (ahead || schedulerCycle >= nextPoll) {
                clockAdvanced = true;
                nextPoll = schedulerCycle + POLL_CYCLES;
                uint64 hostNow = useconds_since_start();
                if (paced) {
                    if (keepUp || ahead || hostNow - pace.lookedUs >= LOOK_US)
                        look(hostNow);
                    // A game: the clock catches up with host time, at most to the end of the
                    // field. The MPEs make up up to KEEP_UP_CYCLES themselves, as after
                    // a wait that lasted longer than asked, so a stall is not followed
                    // by a burst.
                    if (keepUp && schedulerCycle + KEEP_UP_CYCLES < pace.limit) {
                        const uint64 before = schedulerCycle;
                        schedulerCycle = std::max(schedulerCycle, std::min(pace.limit - KEEP_UP_CYCLES, fieldEnd()));
                        WaitLoopClockJumped(before, schedulerCycle);
                        nextPoll = schedulerCycle + POLL_CYCLES;
                    }
                    // Wait only if the machine is still ahead by the host time of now.
                    if (bThreaded && schedulerCycle >= pace.limit) {
                        std::this_thread::sleep_for(std::chrono::microseconds(50));
                        hostNow = useconds_since_start();
                        look(hostNow);
                    }
                    followMachineClock();
                } else {
                    // An unlimited fast forward: retired scheduler cycles advance
                    // every peripheral on the same virtual clock. Keep
                    // sub-microsecond precision across checks and fields.
                    cycleFraction += (schedulerCycle - clockCycle) * 1000000;
                    AdvanceFrameClock(cycleFraction / MACHINE_CLOCK_HZ);
                    cycleFraction %= MACHINE_CLOCK_HZ;
                    clockCycle = schedulerCycle;
                }
                const uint64 new_time = GuestTimeUs(hostNow);
                {
                    // NUANCE_PERF: report any gap of more than 20 ms between two looks
                    // at the clock - the emulation stood still for that long.
                    static const bool bStalls = getenv("NUANCE_PERF") != nullptr;
                    if (bStalls && lastHostTimingCheck && hostNow - lastHostTimingCheck > 20000)
                        EngineLogf("libretro: perf: emulation stalled for %.0f ms (MPE pcs %08X %08X %08X %08X)\n", (hostNow - lastHostTimingCheck) / 1000.0,
                            nuonEnv.mpe[0].pcexec, nuonEnv.mpe[1].pcexec, nuonEnv.mpe[2].pcexec, nuonEnv.mpe[3].pcexec);
                    lastHostTimingCheck = hostNow;
                }
                mpeCreditTime = new_time;
                mpeCredit = 1;
                // Keep shutdown and input responsive if a field takes unusually long.
                if (bThreaded && options.stopRequested && options.stopRequested())
                    break;
                if (paced && options.playerBudgetUs) {
                    if (hostNow - frame_budget_start >= options.playerBudgetUs)
                        break;
                } else if ((hostNow - frame_budget_start) >= ((!paced || bThreaded) ? 300000 : frame_budget_us)) {
                    static int flog = 0;
                    if (flog < 5) { EngineLogf("FRAME[%u]: %u cycles in %lums budget=%lums", init_frames, cycles, (unsigned long)(hostNow - frame_budget_start)/1000, (unsigned long)frame_budget_us/1000); flog++; }
                    break;
                }
                PollSystemTimer2(new_time);

                if (nuonEnv.timer_rate[0] > 0 && new_time >= last_time0 + (uint64)nuonEnv.timer_rate[0]) {
                    nuonEnv.ScheduleInterrupt(INT_SYSTIMER0); last_time0 = new_time;
                } else if (nuonEnv.timer_rate[0] <= 0) last_time0 = new_time;

                if (nuonEnv.timer_rate[1] > 0 && new_time >= last_time1 + (uint64)nuonEnv.timer_rate[1]) {
                    nuonEnv.ScheduleInterrupt(INT_SYSTIMER1); last_time1 = new_time;
                } else if (nuonEnv.timer_rate[1] <= 0) last_time1 = new_time;

                {
                    const uint64 vidRate = VideoFieldPeriodUs();
                    if (new_time >= last_time2 + vidRate) {
                        IncrementVideoFieldCounter();
                        ++completedVideoFields;
                        // Until the firmware sets up the raster compare (LLE and HLE)
                        if (!playerRaster.configured)
                            nuonEnv.TriggerVideoInterrupt();
                        nuonEnv.trigger_render_video = true;
                        const uint32 fieldCounter = SwapBytes(*((uint32*)&nuonEnv.systemBusDRAM[VIDEO_FIELD_COUNTER_ADDRESS & SYSTEM_BUS_VALID_MEMORY_MASK]));
                        if (fieldCounter >= nuonEnv.MPE3wait_fieldCounter)
                            nuonEnv.MPE3wait_fieldCounter = 0;
                        // Keep the field phase across ordinary polling lateness. A
                        // long stall starts a new interval rather than creating
                        // a burst of guest interrupts for missed fields.
                        last_time2 += vidRate;
                        if (new_time - last_time2 >= vidRate)
                            last_time2 = new_time;
                    }
                }

                // Audio: feed the host audio ring (RetroArch drains it via
                // DrainAudioRing below). Push one Nuon audio period when the game has
                // re-armed its HALF/WRAP interrupt and INT_AUDIO is not already
                // pending. The pacing interval is the period's TRUE playback duration
                // at the Nuon rate (AudioPeriodIntervalUs), not the 60Hz video field:
                // a period is half the game-chosen DMA buffer (1K..64K), so pacing on
                // the field overproduces for >4K buffers (RetroArch audio_sync then
                // throttles the whole frontend -> slowdown) and underruns for <4K.
                const uint64 audioIntervalUs = nuonEnv.AudioPeriodIntervalUs();
                if (audioIntervalUs > 0) {
                    if (!nuonEnv.IsSampleAudioActive() && nuonEnv.pNuonAudioBuffer &&
                        (new_time >= last_time3 + audioIntervalUs) &&
                        ((nuonEnv.nuonAudioChannelMode & ENABLE_AUDIO_DMA && nuonEnv.IsAudioSampleInterruptEnabled()) ||
                         ((nuonEnv.nuonAudioChannelMode ^ nuonEnv.oldNuonAudioChannelMode) & (ENABLE_WRAP_INT | ENABLE_HALF_INT))) &&
                        ((((nuonEnv.mpe[0].intsrc & nuonEnv.mpe[0].inten1) | (nuonEnv.mpe[1].intsrc & nuonEnv.mpe[1].inten1) | (nuonEnv.mpe[2].intsrc & nuonEnv.mpe[2].inten1) | (nuonEnv.mpe[3].intsrc & nuonEnv.mpe[3].inten1)) & INT_AUDIO) == 0)) {
                        if (nuonEnv.TryPushAudioPeriod()) {
                            // Keep to the schedule, not to when this check happened to run:
                            // the check is only made every few thousand emulation steps and
                            // not at all between retro_run calls, so restarting the interval
                            // from "now" made every period a little late and delivered less
                            // audio than playback consumes - audible as gaps. If the game has
                            // fallen a whole period behind there is nothing to catch up to,
                            // so start again from here.
                            last_time3 += audioIntervalUs;
                            if (new_time - last_time3 >= audioIntervalUs)
                                last_time3 = new_time;
                        }
                    }
                } else last_time3 = new_time;
                // Games' sample interrupt audio, when their BIOS calls set it up
                nuonEnv.PumpSampleAudio(new_time);
            }
            machineNextEvent = NextMachineEvent(nextPoll, schedulerCycle);
        }

        nuonEnv.TriggerScheduledInterrupts();
        if (clockAdvanced)
            WaitLoopClockAdvanced();
        else
            WaitLoopDevicesDone(schedulerCycle);
    }
    leave();
    return MachineFieldEnd::Field;
}

MachineFieldEnd RunMachineField(const MachineFieldOptions &options)
{
    MpegFfmpeg::Enable(nuonEnv.ffmpegVideo && PlayerFirmwareRunning());
    // An unlimited fast forward has no pace. The player's firmware, a
    // presentation engine and a program's CD in the drive keep the clock going
    // while the MPEs wait; a game keeps up with host time.
    if (options.fastForward && options.fastClockRate == 0.0) {
        pace.active = pace.restored = false;
        return RunField<false>(options, false);
    }
    return RunField<true>(options, !(nuonEnv.bPEPump || DiscDriveCdiModelled()));
}
