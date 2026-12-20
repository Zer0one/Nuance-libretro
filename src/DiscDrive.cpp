// The disc drive and its delivery of sectors to the CDI and audio input 2 (see DiscDrive.h), for
// both firmware emulations of the Samsung DVD-N501 and for programs on the Nuance BIOS.

#include "DiscDrive.h"
#include "AriesBoard.h"
#include "EngineLog.h"
#include "MachineScheduler.h"
#include "NuonEnvironment.h"
#include "comm.h"
#include "mpe.h"
#include "pe_loader.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>

extern NuonEnvironment nuonEnv;

DiscDrive discDrive;
std::atomic<unsigned> discSpeed{DiscSpeedNative};
std::atomic<bool> discAccessEmulatedDrive{false};

unsigned DiscSpeedFromName(const char *name)
{
    static const char immediate[] = "immediate";
    size_t i = 0;
    while (immediate[i] && tolower((unsigned char)name[i]) == immediate[i]) ++i;
    if (!immediate[i] && !name[i]) return DiscSpeedImmediate;
    const int multiple = atoi(name);
    return multiple == 2 || multiple == 4 || multiple == 8 ? unsigned(multiple) : DiscSpeedNative;
}

const char *DiscSpeedName(unsigned speed)
{
    switch (speed) {
    case DiscSpeedImmediate: return "Immediate";
    case 2: return "2x";
    case 4: return "4x";
    case 8: return "8x";
    default: return "Native";
    }
}
CdMedium* SamsungDriveCd() { return discDrive.trayOpen ? nullptr : discDrive.cd.get(); }

bool DiscDriveHasModeledLeadIn()
{
    return discDrive.disc && discDrive.lastPosition.has_value();
}

bool DiscDriveCdiModelled()
{
    // The CDI is the board's: on whenever the player's firmware runs, LLE or HLE, with or without a
    // disc; on the Nuance BIOS, when a program's CD is in the drive or a presentation engine reads
    // its clips
    return PlayerFirmwareRunning() || (discDrive.programDisc && (discDrive.cd || PE_IsLoaded()));
}

// The effects of the CDI writes as comm.cpp applies them to the guest's packets.
static void WriteCdiConfig(uint32_t value)
{
    auto &bus = nuonEnv.busConfig;
    bus.cdiConfig = value & 0x7fffffffu;
    if (value & 1u) {
        bus.cdiCommand = AriesBusConfig::CdiHalt;
        bus.pendingCdiReceiver = AriesBusConfig::NoCdiReceiver;
    }
}

static void WriteCssControl(uint32_t value)
{
    auto &bus = nuonEnv.busConfig;
    bus.cdiCssControl = value & 0xffu;
    if (value & 1u) {
        bus.cdiPostFilter = 0;
        bus.cdiCommand = AriesBusConfig::CdiHalt;
        bus.pendingCdiReceiver = AriesBusConfig::NoCdiReceiver;
    }
}

// Audio input 2's format ($204) and route ($208) as comm.cpp applies the audio unit's writes
static void WriteAudioInput2(uint32_t format, uint32_t route)
{
    auto &bus = nuonEnv.busConfig;
    bus.audioInput2Format = format & AriesBusConfig::ExternalInputFormatMask;
    bus.audioInput2Route = route & 0xffu;
}

void HalDriveConfigureCdi(uint32_t mode)
{
    discDrive.halCdiMode = mode;
    if (mode == 1)
        WriteAudioInput2(0x00010000u, 0);
    else if (mode == 2)
        WriteAudioInput2(0x00010000u, 0x7cu);
    else
        WriteAudioInput2(0x3f000000u, 0);
}

// The CDI configuration and CSS control DRIVECONFIGURECDI sets for the mode. The HAL ORs its word at
// $80772280 (bit 17, never changed) into every CDI configuration it writes ($807708AE, $8077095C)
static bool HalCdMode() { return discDrive.halCdiMode == 1 || discDrive.halCdiMode == 2; }
static uint32_t HalCdiConfig() { return (HalCdMode() ? 0x23bdf004u : 0x03bbc004u) | 0x00020000u; }

void HalDriveResetCdi()
{
    // $807708AE: CSS control, then the configuration with the soft reset
    WriteCssControl(HalCdMode() ? 3u : 1u);
    WriteCdiConfig(HalCdiConfig() | 0x61u);
}

int32_t HalDriveSeekAbsolute(uint32_t address, uint32_t flags, uint32_t receiver)
{
    if (!HalCdMode()) return -3;
    HalDriveResetCdi();
    discDrive.PlayCd(address, MachineCycle());
    if (flags & 1u) {
        // $8077095C: the receiver, then the sector input enabled
        WriteCdiConfig(HalCdiConfig() | ((receiver & 0x7fu) << 5));
        WriteCdiConfig(nuonEnv.busConfig.cdiConfig | 2u);
    }
    static const bool traceSeeks = getenv("NUANCE_TRACE_DVD_SEEKS") != nullptr;
    if (traceSeeks)
        EngineLogf("libretro: HAL model DRIVESEEKABSOLUTE address %u flags %x receiver %u\n", address, flags, receiver);
    return 0;
}

void MountProgramCd(std::shared_ptr<CdMedium> cd)
{
    discDrive.cd = std::move(cd);
    discDrive.disc.reset();
    discDrive.halModel = discDrive.programDisc = discDrive.cd != nullptr;
}

bool ProgramCdMounted()
{
    return discDrive.programDisc && discDrive.cd;
}

void EjectProgramDisc()
{
    if (discDrive.programDisc) discDrive = DiscDrive{};
}

static bool DriveLogOn()
{
    static const bool on = getenv("NUANCE_DRIVELOG") != nullptr;
    return on;
}

ProgramCdState CaptureProgramCd()
{
    ProgramCdState state;
    if (!ProgramCdMounted()) return state;
    state.playing = discDrive.nextPacket != DiscDrive::Never;
    state.cursor = discDrive.cd->Where();
    state.nextPacket = state.playing ? discDrive.nextPacket : 0;
    if (DriveLogOn())
        EngineLogf("libretro: program CD saved at address %u, byte %u%s\n", state.cursor.position, state.cursor.offset,
                   state.playing ? "" : ", stopped");
    return state;
}

void RestoreProgramCd(std::shared_ptr<CdMedium> cd, const ProgramCdState &state, uint32_t halCdiMode)
{
    // Another disc in the drive (a presentation engine's clips) stays
    if (cd || ProgramCdMounted()) {
        discDrive = DiscDrive{};
        MountProgramCd(std::move(cd));
        discDrive.nextPacket = discDrive.cd && state.playing ? state.nextPacket : DiscDrive::Never;
        MachineEventAt(discDrive.nextPacket);
        if (DriveLogOn() && discDrive.cd)
            EngineLogf("libretro: program CD restored at address %u, byte %u%s\n", state.cursor.position,
                       state.cursor.offset, state.playing ? "" : ", stopped");
    }
    discDrive.halCdiMode = halCdiMode;
}

void HalDriveSeekPhysical(uint32_t layer, uint32_t sector, uint32_t flags, uint32_t receiver)
{
    auto &bus = nuonEnv.busConfig;
    if (!(flags & 0x1000u)) {
        // $807708AE: CSS unit in reset, CDI soft reset
        WriteCssControl(1);
        WriteCdiConfig(0x03bbc065u);
        if (flags & 1u) {
            // $8077095C: the receiver, then the sector input enabled
            WriteCdiConfig(0x03bbc024u | ((receiver & 0x7fu) << 5));
            WriteCdiConfig(bus.cdiConfig | 2u);
            // $80770A02: CSS control, the first sector, the post filter
            WriteCssControl(0);
            WriteCssControl((flags & 2u) ? 4u : 0x24u);
            bus.cdiSectorId = sector & 0x00ffffffu;
            bus.cdiPostFilter = 4;
            // $80770AE4: READ SECTOR
            bus.cdiCommand = AriesBusConfig::CdiReadSector;
            ++bus.cdiReadGeneration;
        }
    }
    const uint8_t args[4] = {uint8_t(layer ? 1 : 0), uint8_t(sector >> 16), uint8_t(sector >> 8), uint8_t(sector)};
    discDrive.RequestSector(args, MachineCycle());
    static const bool traceSeeks = getenv("NUANCE_TRACE_DVD_SEEKS") != nullptr;
    if (traceSeeks)
        EngineLogf("libretro: HAL model DRIVESEEKPHYSICAL layer %u sector %06x flags %x receiver %u\n",
                   layer, sector, flags, receiver);
}

static void SignalCdiReceive(MPE &receiver, unsigned tag)
{
    receiver.comminfo = (receiver.comminfo & 0xffu) | (tag << 16);
    receiver.commctl = (receiver.commctl & ~COMM_SOURCE_ID_BITS) | (COMM_ID_CDI << 16) | COMM_RECV_BUFFER_FULL_BIT;
    receiver.TriggerInterrupt(INT_COMMRECV);
}

void DeliverCdiMasterResult()
{
    auto &bus = nuonEnv.busConfig;
    auto &receiver = nuonEnv.mpe[bus.pendingCdiReceiver];
    if ((bus.cdiConfig & (1u << 26)) || (receiver.commctl & COMM_DISABLED_BITS)) return;
    // The synthesized DVD profile has no provisioned master keys. NIC11
    // consumes the result in bits 47:32 and 23:0, including for bank B.
    std::fill_n(receiver.commrecv, 4, 0u);
    SignalCdiReceive(receiver, 0x80);
    static const bool trace = getenv("NUANCE_PERF_EVENTS") != nullptr;
    if (trace) EngineLogf("libretro: N501 CDI command 6 bank %c: neutral result delivered to MPE%u\n",
                          (bus.cdiCssControl & 0x10u) ? 'A' : 'B', bus.pendingCdiReceiver);
    bus.pendingCdiReceiver = AriesBusConfig::NoCdiReceiver;
}

// Both the drive and the CDI must be ready. A full guest receive register
// holds off the next transfer without overwriting an unread packet.
void AdvanceDiscInput(uint64_t cycle)
{
    auto &drive = discDrive;
    const auto &bus = nuonEnv.busConfig;
    const unsigned dest = (bus.cdiConfig >> 5) & 0x7f;
    if (drive.cd) {
        const bool throughCdi=(bus.audioInput2Route & 4) != 0;
        const unsigned target=throughCdi ? dest : (bus.audioInput2Format>>16)&127;
        drive.nextPacket=cycle+128;
        // With its input off or in reset the CDI takes nothing: the disc turns on and those bytes
        // are lost, to every MPE. The player's firmware leaves it so, with MPE3 as the receiver,
        // from the moment it stops a read until it has found the next one.
        if (throughCdi && !drive.trayOpen && (bus.cdiConfig & 3) != 2) {
            uint32_t lost[4];
            unsigned tag,period;
            drive.nextPacket=drive.cd->NextPacket(true,lost,tag,period) ? cycle+period : DiscDrive::Never;
            return;
        }
        if (drive.trayOpen || target>=4 || ((bus.audioInput2Format >> 24) & 63) == 63 ||
            (bus.audioInput2Format & 0x8000u) || (throughCdi && (bus.cdiConfig & (1u<<26)))) return;
        auto& receiver=nuonEnv.mpe[target];
        if (receiver.commctl & (COMM_DISABLED_BITS | COMM_RECV_BUFFER_FULL_BIT)) return;
        if (const uint64_t ready=CommRecvReadyCycle(target,cycle); ready!=cycle) {
            drive.nextPacket=ready;
            return;
        }
        unsigned tag,period;
        if (!drive.cd->NextPacket(throughCdi,receiver.commrecv,tag,period)) {
            drive.nextPacket=DiscDrive::Never;
            return;
        }
        receiver.comminfo=(receiver.comminfo & 255) | (tag<<16);
        receiver.commctl=(receiver.commctl & ~COMM_SOURCE_ID_BITS) | COMM_RECV_BUFFER_FULL_BIT |
                         ((throughCdi ? COMM_ID_CDI : COMM_ID_AUDIO)<<16);
        receiver.TriggerInterrupt(INT_COMMRECV);
        drive.nextPacket=cycle+period;
        return;
    }
    if (drive.readGeneration != bus.cdiReadGeneration) {
        drive.readGeneration = bus.cdiReadGeneration;
        drive.continuing = false;
        if (drive.offset) {
            drive.SkipSector(cycle);
            return;
        }
    }
    if ((bus.cdiConfig & 0x1f) != 6 || (bus.cdiConfig & (1u << 26)) ||
        bus.cdiCommand != AriesBusConfig::CdiReadSector || dest >= 4 ||
        bus.cdiPostFilter != 4 || (bus.cdiCssControl & 0x81)) {
        drive.SkipSector(cycle);
        return;
    }
    if (!drive.offset && !drive.continuing && !(bus.cdiCssControl & 8u) && drive.sector != bus.cdiSectorId) {
        drive.SkipSector(cycle);
        return;
    }
    auto &receiver = nuonEnv.mpe[dest];
    if (receiver.commctl & COMM_DISABLED_BITS) {
        drive.nextPacket = cycle + 16;
        return;
    }
    if (const uint64_t ready = CommRecvReadyCycle(dest, cycle); ready != cycle) {
        drive.nextPacket = ready;
        return;
    }
    if (!drive.offset && !drive.frame.Load(*drive.disc, drive.sector, drive.mediumSize)) {
        drive.nextPacket = DiscDrive::Never;
        return;
    }
    for (unsigned i = 0; i < 4; ++i) {
        const auto *p = drive.frame.bytes.data() + drive.offset + i * 4;
        receiver.commrecv[i] = (uint32(p[0]) << 24) | (uint32(p[1]) << 16) | (uint32(p[2]) << 8) | p[3];
    }
    const unsigned tag = drive.offset ? 0 : 0x20; // First byte of a new pack
    SignalCdiReceive(receiver, tag);
    drive.offset += 16;
    drive.nextPacket = cycle + DiscDataCycles(DiscDrive::CyclesPerSector) / (drive.frame.bytes.size() / 16);
    if (drive.offset == drive.frame.bytes.size()) {
        static const bool trace = getenv("NUANCE_PERF_EVENTS") != nullptr;
        static const bool traceSectors = getenv("NUANCE_TRACE_DVD_SEEKS") != nullptr;
        if (traceSectors || (trace && (drive.sector == *drive.requestedSector || drive.sector == DvdPhysicalFrame::DataStart)))
            EngineLogf("libretro: N501 DVD physical sector %06x delivered to MPE%u (%u bytes)\n", drive.sector, dest, drive.offset);
        drive.Advance();
        drive.offset = 0;
        drive.continuing = (bus.cdiCssControl & 4u) != 0;

    }
}
