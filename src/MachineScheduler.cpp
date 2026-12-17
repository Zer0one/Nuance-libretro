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
#include "mpe.h"
#include "player_rom.h"
#include "timer.h"
#include "video.h"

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
void SetMachineCycle(uint64 cycle) { scheduler.schedulerCycle = cycle; }

// The player's pace. While the PE, a disc drive or the Samsung player runs, all
// devices follow the machine clock, and the machine does not run ahead of host
// time. A host that cannot execute 54 million packets a second slows the whole
// machine down: the player's decoders need them (docs/dvd-player.md, "Speed").
namespace {
constexpr uint64 PLAYER_POLL_CYCLES = CyclesFromUs(16); // timers, video field and audio are checked this often
constexpr int64_t LATE_US = 1000;
constexpr uint64 PLAYER_LOOK_US = 250;              // host time between two looks at the pace

struct Pace {
    bool active = false;          // the last field ran at the player's pace
    uint64 guestBase = 0;         // guest time (usec) at cycle 0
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

bool PlayerBehindHostTime() { return pace.active && pace.late; }

void StartNewClockEpoch()
{
    ++emuClockEpoch;
    scheduler.schedulerCycle = 0; // devices set up before the next field read it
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
    const auto clock = CaptureGuestClock(useconds_since_start());
    EnsureSchedulerStarted(clock.elapsedUs);
    return {clock, scheduler, {nuonEnv.timer_rate[0], nuonEnv.timer_rate[1], nuonEnv.timer_rate[2]}};
}

void RestoreEmulationTiming(const EmulationTimingState &state)
{
    RestoreGuestClock(state.clock, useconds_since_start());
    scheduler = state.scheduler;
    pace = {};
    std::copy(state.timerRates.begin(), state.timerRates.end(), nuonEnv.timer_rate);
    schedulerEpoch = ++emuClockEpoch;
    lastHostTimingCheck = 0;
}

// Run the four MPEs, communication bus and devices up to the next video
// field. The frontend and the dedicated worker use the same field boundary.
// Two builds of one loop: player is true at the player's pace (see Pace above)
// and false for everything else, which then compiles without any of it.
template <bool player> static MachineFieldEnd RunField(const MachineFieldOptions &options)
{
    const bool bThreaded = options.threaded;
    const bool fastForward = options.fastForward;
    const double fastClockRate = options.fastClockRate;
    nuonEnv.trigger_render_video = false;
    uint32 cycles = 0;
    const uint64 frame_budget_start = useconds_since_start();
    const uint64 guestStart = GuestTimeUs(frame_budget_start);
    EnsureSchedulerStarted(guestStart);
    auto &[last_time0, last_time1, last_time2, last_time3, mpeCredit, schedulerCycle,
           nextMpeCycle, mpeCreditTime, cycleFraction, init_frames] = scheduler;
    // Give the BIOS more execution time during the first 100 frames.
    const uint64 frame_budget_us = (init_frames < 100) ? 50000 : (n501PalRaster ? VideoFieldPeriodUs() : 16000u);
    if (init_frames < 100)
        ++init_frames;
    // No MPE runs faster than the real one: an Aries MPE executes at most one
    // packet per cycle of its 54 MHz clock. Games that do not wait for the
    // display, Tempest 3000 among them, otherwise play too fast once the host
    // can outrun the hardware. Elapsed host time supplies a common cycle budget
    // for the four processors. NUANCE_MPE_HZ=<packets per second>
    // changes the rate; 0 removes the limit.
    static const int64_t mpeHz = getenv("NUANCE_MPE_HZ") ? atoll(getenv("NUANCE_MPE_HZ")) : 54000000;
    const bool unlimited = fastForward && fastClockRate == 0.0;
    const uint64 clockHz = mpeHz > 0 ? uint64(mpeHz) : 54000000;
    uint64 clockCycle = schedulerCycle;
    if (!unlimited)
        cycleFraction = 0;
    const double playerSpeed = fastForward ? fastClockRate : 1.0;
    const auto look = [&](uint64 hostNow) {
        pace.Look(hostNow, CyclesFromUs(last_time2 + VideoFieldPeriodUs() - pace.guestBase), playerSpeed);
    };
    // Guest time is then the machine clock, not host time.
    const auto followMachineClock = [&] {
        const uint64 due = pace.guestBase + MachineTimeUs();
        AdvanceFrameClock(due - GuestTimeUs(frame_budget_start));
        return due;
    };
    const bool frameClockBefore = player && SetFrameClock(true);
    uint64 nextPoll = 0;
    if (player) {
        if (!pace.active) {
            pace = {};
            pace.guestBase = guestStart - schedulerCycle / MACHINE_CYCLES_PER_USEC;
        }
        followMachineClock();
        pace.Enter(frame_budget_start, int64_t(VideoFieldPeriodUs() / playerSpeed));
        look(frame_budget_start);
        pace.active = true;
    }
    const auto leavePlayer = [&] {
        if (!player) return;
        // Guest time goes on from here, on host time if the player stops.
        mpeCreditTime = followMachineClock();
        mpeCredit = 1;
        if (nuonEnv.trigger_render_video)
            pace.FieldEnded(useconds_since_start(), int64_t(VideoFieldPeriodUs() / playerSpeed));
        SetFrameClock(frameClockBefore);
    };
    while (bRun && !nuonEnv.trigger_render_video)
    {
        cycles++;

        // A native block can contain many packets. Schedule the MPE's next
        // turn at the end of that block so peers can run in the meantime.
        uint32 packetsThisRound = 0;
        const bool ahead = player && schedulerCycle >= pace.limit;
        if (player ? !ahead : unlimited || !mpeHz || mpeCredit > 0) {
            uint64 nextCycle = UINT64_MAX;
            for (int i = 3; i >= 0; --i) {
                MPE &mpe = nuonEnv.mpe[i];
                if (!(mpe.mpectl & MPECTRL_MPEGO) || (i == 3 && nuonEnv.MPE3wait_fieldCounter))
                    continue;
                if (nextMpeCycle[i] <= schedulerCycle) {
                    mpe.FetchDecodeExecute();
                    const uint32 packets = mpe.cycleCounter;
                    perf_packets[i] += packets;
                    packetsThisRound += packets;
                    nextMpeCycle[i] = schedulerCycle + std::max(1u, packets);
                }
                nextCycle = std::min(nextCycle, nextMpeCycle[i]);
            }
            if (nextCycle != UINT64_MAX) {
                if (!player && !unlimited && mpeHz)
                    mpeCredit -= static_cast<int64_t>(nextCycle - schedulerCycle);
                schedulerCycle = nextCycle;
            } else if (player) {
                // No runnable MPE: on to the next device.
                const uint64 next = std::min({nextPoll, hardwareTimer0.nextInterrupt, playerAudio.next, playerControllers.next, playerRaster.next, discDrive.nextPacket});
                schedulerCycle += std::clamp<uint64>(next > schedulerCycle ? next - schedulerCycle : 1, 1, PLAYER_POLL_CYCLES);
            } else if (unlimited) {
                // No runnable MPE. Let the devices reach their next interrupt.
                schedulerCycle += std::max<uint64>(1, clockHz * 16 / 1000000);
            }
        }
        const bool bIdleRound = (unlimited || mpeHz) && packetsThisRound == 0;

        if (schedulerCycle >= hardwareTimer0.nextInterrupt)
            AdvanceAriesTimer0(schedulerCycle);

        // Only the Samsung firmware programs these devices; idle, they are never due
        if (schedulerCycle >= playerRaster.next)
            AdvancePlayerRaster(schedulerCycle);
        if (schedulerCycle >= playerControllers.next)
            playerControllers.Advance(nuonEnv, schedulerCycle);
        if (schedulerCycle >= playerAudio.next)
            playerAudio.Advance(nuonEnv, schedulerCycle);
        if (nuonEnv.pendingCommRequests)
            DoCommBusController();

        // comm.cpp accepts the request from the Samsung firmware only
        if (nuonEnv.debugCtrl & NuonEnvironment::SystemReset) {
            EngineLogf("libretro: N501 Aries system reset requested by firmware\n");
            leavePlayer();
            return MachineFieldEnd::SystemReset; // The next field starts a fresh scheduler epoch.
        }

        // The cheap test first: DiscDriveCdiModelled() is calls into other units
        if (nuonEnv.busConfig.pendingCdiReceiver != AriesBusConfig::NoCdiReceiver && DiscDriveCdiModelled())
            DeliverCdiMasterResult();
        if (schedulerCycle >= discDrive.nextPacket && DiscDriveCdiModelled())
            AdvanceDiscInput(schedulerCycle);

        if (player ? ahead || schedulerCycle >= nextPoll || (cycles % 5000) == 0 :
            (cycles % 5000) == 0 || bIdleRound ||
            (nuonEnv.IsAudioSampleInterruptEnabled() && (cycles & 127u) == 0))
        {
            if (bIdleRound && bThreaded && !player)
                std::this_thread::sleep_for(std::chrono::microseconds(50));
            const uint64 hostNow = useconds_since_start();
            if (player) {
                nextPoll = schedulerCycle + PLAYER_POLL_CYCLES;
                if (ahead || hostNow - pace.lookedUs >= PLAYER_LOOK_US)
                    look(hostNow);
                // Wait only if the machine is still ahead by the host time of now.
                if (bThreaded && schedulerCycle >= pace.limit) {
                    std::this_thread::sleep_for(std::chrono::microseconds(50));
                    look(useconds_since_start());
                }
                followMachineClock();
            } else if (unlimited) {
                // A zero frontend rate means run freely. Retired scheduler
                // cycles advance every peripheral on the same virtual clock.
                // Keep sub-microsecond precision across checks and fields.
                cycleFraction += (schedulerCycle - clockCycle) * 1000000;
                AdvanceFrameClock(cycleFraction / clockHz);
                cycleFraction %= clockHz;
                clockCycle = schedulerCycle;
            } else if (fastForward) {
                // Timers still run while a busy MPE executes. Compress idle
                // waits, and use the frontend's target rate for busy periods.
                // Keep fractions by measuring from the start of this call.
                const uint64 due = guestStart + uint64((hostNow - frame_budget_start) * fastClockRate);
                const uint64 current = GuestTimeUs(hostNow);
                if (due > current)
                    AdvanceFrameClock(due - current);
                else if (bIdleRound || !mpeHz)
                    AdvanceFrameClock(16);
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
            if (unlimited || player) {
                // Resume paced execution without accumulating catch-up credit.
                mpeCreditTime = new_time;
                mpeCredit = 1;
            } else if (mpeHz) {
                // At most 4 ms of credit, so a stall is not followed by a burst.
                const int64_t earned = (int64_t)((new_time - mpeCreditTime) * (uint64)mpeHz / 1000000);
                const int64_t most = (int64_t)mpeHz / 250;
                mpeCredit = std::min(most, mpeCredit + earned);
                mpeCreditTime = new_time;
            }
            // Keep shutdown and input responsive if a field takes unusually long.
            if (bThreaded && options.stopRequested && options.stopRequested())
                break;
            if (player && options.playerBudgetUs) {
                if (hostNow - frame_budget_start >= options.playerBudgetUs)
                    break;
            } else if ((hostNow - frame_budget_start) >= ((unlimited || bThreaded) ? 300000 : frame_budget_us)) {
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

        nuonEnv.TriggerScheduledInterrupts();
    }
    leavePlayer();
    return MachineFieldEnd::Field;
}

MachineFieldEnd RunMachineField(const MachineFieldOptions &options)
{
    MpegFfmpeg::Enable(nuonEnv.ffmpegVideo && PlayerFirmwareRunning());
    // NUANCE_MPE_HZ does not change the player's pace, and an unlimited fast
    // forward has none. The player's firmware, a presentation engine and a
    // program's CD in the drive keep the clock going while the MPEs wait.
    const bool unlimited = options.fastForward && options.fastClockRate == 0.0;
    if (!unlimited && (nuonEnv.bPEPump || DiscDriveCdiModelled()))
        return RunField<true>(options);
    pace.active = false;
    return RunField<false>(options);
}
