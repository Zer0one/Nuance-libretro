// The machine scheduler (see MachineScheduler.h).
// Moved from libretro.cpp without changes in behaviour.

#include "MachineScheduler.h"
#include "AriesBoard.h"
#include "Bios.h"
#include "DiscBios.h"
#include "EngineLog.h"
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
uint64 PlayerSchedulerCycle() { return scheduler.schedulerCycle; }

void StartNewClockEpoch() { ++emuClockEpoch; }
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
    std::copy(state.timerRates.begin(), state.timerRates.end(), nuonEnv.timer_rate);
    schedulerEpoch = ++emuClockEpoch;
    lastHostTimingCheck = 0;
}

// Run the four MPEs, communication bus and devices up to the next video
// field. The frontend and the dedicated worker use the same field boundary.
MachineFieldEnd RunMachineField(const MachineFieldOptions &options)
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
    const uint64 frame_budget_us = (init_frames < 100) ? 50000 : (n501PalProfile ? VideoFieldPeriodUs() : 16000u);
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
    while (bRun && !nuonEnv.trigger_render_video)
    {
        cycles++;

        // A native block can contain many packets. Schedule the MPE's next
        // turn at the end of that block so peers can run in the meantime.
        uint32 packetsThisRound = 0;
        if (unlimited || !mpeHz || mpeCredit > 0) {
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
                if (!unlimited && mpeHz)
                    mpeCredit -= static_cast<int64_t>(nextCycle - schedulerCycle);
                schedulerCycle = nextCycle;
            } else if (unlimited) {
                // No runnable MPE. Let the devices reach their next interrupt.
                schedulerCycle += std::max<uint64>(1, clockHz * 16 / 1000000);
            } else if ((nuonEnv.bPEPump && PlayerROM_IsPlayerRunning()) ||
                       (nuonEnv.executePlayerFlash &&
                        std::min({hardwareTimer0.nextInterrupt, playerAudio.next, playerControllers.next, playerRaster.next, playerDrive.nextPacket}) != AriesTimer0::Never)) {
                // A halted MPE may be waiting for this timer. Let its clock
                // run even when there are no instruction packets to execute.
                const auto nextDevice = std::min({hardwareTimer0.nextInterrupt, playerAudio.next, playerControllers.next, playerRaster.next, playerDrive.nextPacket});
                uint64 idleCycles = std::min<uint64>(864, nextDevice > schedulerCycle ? nextDevice - schedulerCycle : 1);
                if (mpeHz) {
                    idleCycles = std::min<uint64>(idleCycles, mpeCredit);
                    mpeCredit -= static_cast<int64_t>(idleCycles);
                }
                schedulerCycle += idleCycles;
            }
        }
        const bool bIdleRound = (unlimited || mpeHz) && packetsThisRound == 0;

        if (schedulerCycle >= hardwareTimer0.nextInterrupt)
            AdvanceAriesTimer0(schedulerCycle);

        if (nuonEnv.executePlayerFlash && schedulerCycle >= playerRaster.next)
            AdvancePlayerRaster(schedulerCycle);
        if (nuonEnv.executePlayerFlash && schedulerCycle >= playerControllers.next)
            playerControllers.Advance(nuonEnv, schedulerCycle);
        if (nuonEnv.executePlayerFlash && schedulerCycle >= playerAudio.next)
            playerAudio.Advance(nuonEnv, schedulerCycle);
        if (nuonEnv.pendingCommRequests)
            DoCommBusController();

        if (nuonEnv.executePlayerFlash && (nuonEnv.debugCtrl & NuonEnvironment::SystemReset)) {
            EngineLogf("libretro: N501 Aries system reset requested by firmware\n");
            return MachineFieldEnd::SystemReset; // The next field starts a fresh scheduler epoch.
        }

        if (nuonEnv.executePlayerFlash && nuonEnv.busConfig.pendingCdiReceiver != AriesBusConfig::NoCdiReceiver)
            DeliverCdiMasterResult();
        if (nuonEnv.executePlayerFlash && schedulerCycle >= playerDrive.nextPacket)
            AdvanceDvdInput(schedulerCycle);
        if (DiscBios::cdStreaming) DiscBios::AdvanceCd(schedulerCycle);

        if ((cycles % 5000) == 0 || bIdleRound ||
            (nuonEnv.IsAudioSampleInterruptEnabled() && (cycles & 127u) == 0))
        {
            if (bIdleRound && bThreaded)
                std::this_thread::sleep_for(std::chrono::microseconds(50));
            const uint64 hostNow = useconds_since_start();
            if (unlimited) {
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
            if (unlimited) {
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
            if ((hostNow - frame_budget_start) >= ((unlimited || bThreaded) ? 300000 : frame_budget_us)) {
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
                    if (!nuonEnv.executePlayerFlash || !playerRaster.configured)
                        nuonEnv.TriggerVideoInterrupt();
                    nuonEnv.trigger_render_video = true;
                    const uint32 fieldCounter = SwapBytes(*((uint32*)&nuonEnv.systemBusDRAM[VIDEO_FIELD_COUNTER_ADDRESS & SYSTEM_BUS_VALID_MEMORY_MASK]));
                    if (nuonEnv.MPE3wait_fieldCounter)
                        MediaAdvanceVideoWait(vidRate);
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
            if (!nuonEnv.executePlayerFlash) nuonEnv.PumpSampleAudio(new_time);
        }

        nuonEnv.TriggerScheduledInterrupts();
    }
    return MachineFieldEnd::Field;
}
