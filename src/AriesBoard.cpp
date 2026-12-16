// Aries system devices and the Samsung DVD-N501 board (see AriesBoard.h).
// Moved from libretro.cpp without changes in behaviour.

#include "AriesBoard.h"
#include "EngineLog.h"
#include "MachineScheduler.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"
#include "SamsungSally.h"
#include "video.h"
#include "comm.h"
#include "dma.h"
#include "hal_n501.h"
#include "mpe.h"
#include "player_rom.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>

extern NuonEnvironment nuonEnv;
extern bool bRun;

AriesAudioDma playerAudio;
AriesControllerBus playerControllers;
static unsigned previousRemoteKeys;
AriesRasterTimer playerRaster;
SamsungDvdDrive playerDrive;
CdMedium* SamsungDriveCd() { return playerDrive.trayOpen ? nullptr : playerDrive.cd.get(); }
// RetroArch can request open, select and close while emulation is paused.
// Keep the first transition until MIC2 acknowledges it, then apply the last.
static struct {
    std::shared_ptr<DiscSource> image;
    std::shared_ptr<CdMedium> cd;
    bool HasMedia() const { return image || cd; }
    unsigned index = 0;
    std::optional<bool> action;
    bool requestedOpen = false;
    bool keySent = false;
    unsigned waitFields = 0;
} playerDisk;
SamsungSpb samsungSpb;
AriesTimer0 hardwareTimer0;

static void (*boardNotice)(const char *text);

void SetSamsungBoardNotice(void (*notice)(const char *text))
{
    boardNotice = notice;
}

static void FirmwareNotice(const char *text)
{
    if (boardNotice) boardNotice(text);
}

static void PauseAtMissingDevice(uint32 sender, uint32 target)
{
    const MPE &mpe = nuonEnv.mpe[sender];
    EngineLogf("libretro: N501 MPE%u PC=%08x, unimplemented bus target %02x, packet %08x %08x %08x %08x, romCtrl=%08x, debugCtrl=%08x\n",
               sender, mpe.pcexec, target, mpe.commxmit[0], mpe.commxmit[1], mpe.commxmit[2], mpe.commxmit[3], nuonEnv.romCtrl, nuonEnv.debugCtrl);
    bRun = false;
    if (target == COMM_ID_SPB && !(mpe.comminfo & 0xffu) && (mpe.commxmit[0] >> 16) == 0x03a0 && !samsungSpb.eeprom.present)
        FirmwareNotice("Samsung DVD-N501 needs the 256-byte nuance/dvd-n501_xaa_ver1.2.nic5 EEPROM image for this transfer.");
    else
        FirmwareNotice("Samsung DVD-N501: firmware paused at an unemulated board device.");
}

static unsigned samsungCs0TraceCount;
static SamsungSally samsungSally;
static SamsungFrontPanel samsungFrontPanel;

void SamsungFrontPanel::Receive(unsigned command, const uint8_t* bytes, unsigned length)
{
    if (length == 4 && command >= 0x0c && command <= 0x0e) {
        std::copy_n(bytes, numbers.size(), numbers.begin());
    } else if (length == 1) {
        switch (command) {
        case 0x00: state = bytes[0]; initialized = true; break;
        case 0x02: medium = bytes[0]; break;
        case 0x03: indicators = bytes[0]; break;
        case 0x04: repeat = bytes[0]; break;
        case 0x06: special = bytes[0]; break;
        case 0x07: speed = bytes[0]; break;
        case 0x08: intensity = bytes[0]; break;
        }
    }
}

static bool PlayerReportedOpen()
{
    return playerDisk.action ? playerDisk.requestedOpen : playerDrive.trayOpen;
}

bool SamsungPlayerHasMedia()
{
    return playerDisk.HasMedia();
}

bool SamsungTraySetEjectState(bool open)
{
    if (!playerDisk.HasMedia()) return false;
    playerDisk.requestedOpen = open;
    if (!playerDisk.action && open != playerDrive.trayOpen) playerDisk.action = open;
    return true;
}

bool SamsungTrayReportedOpen()
{
    return PlayerReportedOpen();
}

unsigned SamsungDiskIndex()
{
    return playerDisk.index;
}

bool SamsungSetDiskIndex(unsigned index)
{
    if (!playerDisk.HasMedia() || !PlayerReportedOpen()) return false;
    playerDisk.index = std::min(index, 1u);
    return true;
}

void PollPlayerRemote(unsigned pressed)
{
    if (playerDisk.action) {
        if (++playerDisk.waitFields > 10 * VIDEO_HZ) {
            FirmwareNotice("Samsung DVD-N501: the player did not respond to the tray command.");
            if (!playerDrive.trayOpen)
                playerDisk.index = playerDrive.disc || playerDrive.cd ? 0u : 1u;
            playerDisk.action.reset();
            playerDisk.keySent = false;
            playerDisk.waitFields = 0;
        } else if (!playerDisk.keySent && !(samsungSally.status & 8)) {
            // NIC11 maps panel code 0x0c to its state-dependent tray event.
            playerDisk.keySent = samsungSally.ReceivePanel(0, 0x0c);
        }
    }
    // A held number sends one key. Keep a held new press eligible until
    // the front panel can deliver it through Sally's receive latch.
    previousRemoteKeys &= pressed;
    for (unsigned digit = 0; digit < 10; ++digit) {
        unsigned bit = 1u << digit;
        if ((pressed & ~previousRemoteKeys & bit) && !(samsungSally.status & 8) && samsungSally.ReceivePanel(0, uint8(digit))) {
            previousRemoteKeys |= bit;
            break;
        }
    }
}

AriesControllerBus::Input &AriesControllerInput(unsigned port)
{
    return playerControllers.inputs[port];
}

static void SetPlayerTray(bool open)
{
    if (playerDisk.action == open) {
        playerDisk.action.reset();
        if (playerDisk.requestedOpen != open) playerDisk.action = playerDisk.requestedOpen;
        playerDisk.keySent = false;
        playerDisk.waitFields = 0;
    }
    if (playerDrive.trayOpen == open) return;
    if (!open) {
        playerDrive.disc = playerDisk.index == 0 ? playerDisk.image : nullptr;
        playerDrive.cd = playerDisk.index == 0 ? playerDisk.cd : nullptr;
    }
    playerDrive.SetTray(open, MachineCycle());
    EngineLogf("libretro: N501 MIC2 command %02x, DVD tray %s\n", open ? 7 : 8, open ? "open" : "closed");
}

bool SamsungCs0Access(uint32 mpe, uint32 pc, uint32 flags, uint32 address, uint32 &value, bool scalar)
{
    static const bool trace = getenv("NUANCE_PERF_EVENTS") != nullptr;
    const bool read = (flags & (1u << 13)) != 0;
    const bool handled = scalar && samsungSally.Access(read, address - 0x90000000u, value);
    if (handled && !read && address == 0x90000010 && (samsungSally.count & 8))
        samsungFrontPanel.Receive(samsungSally.frontPanelMode, samsungSally.tx, samsungSally.txSize);
    if (handled && !read && address == 0x90000010 && !(samsungSally.count & 8) &&
        playerDrive.cd && !playerDrive.trayOpen && samsungSally.txSize == 4 &&
        samsungSally.tx[0] == 0x0b) {
        const auto* msf = samsungSally.tx+1;
        playerDrive.sector = msf[0]*4500u + msf[1]*75u + msf[2];
        playerDrive.cd->Seek(playerDrive.sector);
        playerDrive.offset = 0;
        playerDrive.nextPacket = MachineCycle() + 54000000/30;
    }
    if (handled && !read && address == 0x90000010 && samsungSally.count == 1 && playerDrive.cd && !playerDrive.trayOpen) {
        if (samsungSally.tx[0] == 0x01 || samsungSally.tx[0] == 0x06)
            playerDrive.nextPacket = SamsungDvdDrive::Never;
        if (samsungSally.tx[0] == 0x43) samsungSally.ReceivePosition(playerDrive.cd->PositionQ());
        if (samsungSally.tx[0] == 0x41) playerDrive.cd->RewindToc();
        if (samsungSally.tx[0] == 0x42 && !samsungSally.receiveCount && !(samsungSally.status & 1))
            samsungSally.ReceiveDriveStatus(playerDrive.cd->ReadToc());
    }
    if (handled && !read && address == 0x90000010 && samsungSally.count == 1 &&
        samsungSally.tx[0] == 0x40 && !samsungSally.receiveCount && !(samsungSally.status & 1) &&
        playerDisk.HasMedia()) {
        const auto reply = playerDrive.Status(MachineCycle());
        samsungSally.ReceiveDriveStatus(reply);
        if (trace)
            EngineLogf("libretro: N501 drive status RX %02x %02x %02x %02x %02x, DVD sectors read=%u\n",
                       reply[0], reply[1], reply[2], reply[3], reply[4], playerDrive.sectorsRead);
    }
    if (handled && !read && address == 0x90000010 && samsungSally.count == 1) {
        if (samsungSally.tx[0] == 7) SetPlayerTray(true);
        if (samsungSally.tx[0] == 8) SetPlayerTray(false);
    }
    if (handled && !read && address == 0x90000010 && samsungSally.count == 5 && samsungSally.tx[0] == 5) {
        playerDrive.RequestSector(samsungSally.tx + 1, MachineCycle());
        static const bool traceSeeks = getenv("NUANCE_TRACE_DVD_SEEKS") != nullptr;
        if ((trace || traceSeeks) && playerDrive.requestedSector)
            EngineLogf("libretro: N501 drive command 05 queued physical sector %08x, CDI command=%u, filter=%06x\n",
                       *playerDrive.requestedSector, nuonEnv.busConfig.cdiCommand, nuonEnv.busConfig.cdiSectorId);
    }
    if (trace && handled && !read && address == 0x90000010) {
        EngineLogf("libretro: N501 Sally TX %s mode=%u bytes=%u buffer=%02x %02x %02x %02x %02x\n",
                   (samsungSally.count & 8) ? "panel" : "drive", samsungSally.frontPanelMode,
                   samsungSally.txSize, samsungSally.tx[0], samsungSally.tx[1], samsungSally.tx[2],
                   samsungSally.tx[3], samsungSally.tx[4]);
    }
    if (!handled || (trace && samsungCs0TraceCount < 24)) {
        ++samsungCs0TraceCount;
        EngineLogf("libretro: N501 CS0 MPE%u PC=%08x flags=%08x address=%08x data=%08x %s\n",
                   mpe, pc, flags, address, value, handled ? "completed" : "pending");
    }
    if (!handled) {
        bRun = false;
        FirmwareNotice("Samsung DVD-N501: firmware paused at an unemulated CS0 board operation.");
    }
    return handled;
}

bool SamsungDvdHasModeledLeadIn()
{
    return playerDrive.disc && playerDrive.lastPosition.has_value();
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
void AdvanceDvdInput(uint64 cycle)
{
    auto &drive = playerDrive;
    const auto &bus = nuonEnv.busConfig;
    const unsigned dest = (bus.cdiConfig >> 5) & 0x7f;
    if (drive.cd) {
        const bool throughCdi=(bus.audioInput2Route & 4) != 0;
        const unsigned target=throughCdi ? dest : (bus.audioInput2Format>>16)&127;
        drive.nextPacket=cycle+128;
        if (drive.trayOpen || target>=4 || ((bus.audioInput2Format >> 24) & 63) == 63 ||
            (bus.audioInput2Format & 0x8000u) || (throughCdi && (bus.cdiConfig & (1u<<26)))) return;
        auto& receiver=nuonEnv.mpe[target];
        if (receiver.commctl & (COMM_DISABLED_BITS | COMM_RECV_BUFFER_FULL_BIT)) return;
        unsigned tag,period;
        if (!drive.cd->NextPacket(throughCdi,receiver.commrecv,tag,period)) {
            drive.nextPacket=SamsungDvdDrive::Never;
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
    if (!drive.offset && !drive.frame.Load(*drive.disc, drive.sector, drive.mediumSize)) {
        drive.nextPacket = SamsungDvdDrive::Never;
        return;
    }
    for (unsigned i = 0; i < 4; ++i) {
        const auto *p = drive.frame.bytes.data() + drive.offset + i * 4;
        receiver.commrecv[i] = (uint32(p[0]) << 24) | (uint32(p[1]) << 16) | (uint32(p[2]) << 8) | p[3];
    }
    const unsigned tag = drive.offset ? 0 : 0x20; // First byte of a new pack
    SignalCdiReceive(receiver, tag);
    drive.offset += 16;
    drive.nextPacket = cycle + SamsungDvdDrive::CyclesPerSector / (drive.frame.bytes.size() / 16);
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

void LoadSamsungSettings(const char *system)
{
    samsungSpb = {};
    if (system && *system) {
        const auto path = std::string(system) + "/nuance/dvd-n501_xaa_ver1.2.nic5";
        if (FILE *file = fopen(path.c_str(), "rb")) {
            samsungSpb.eeprom.present = fread(samsungSpb.eeprom.bytes.data(), 1, samsungSpb.eeprom.bytes.size(), file) == samsungSpb.eeprom.bytes.size() &&
                                    fgetc(file) == EOF && !ferror(file);
            fclose(file);
        }
        // The chip's copy; the file is never written
        if (samsungSpb.eeprom.present) N501ApplyEepromSettings(samsungSpb.eeprom.bytes.data());
    }
}

uint32 BeginSamsungBoardReset(bool chipReset, const std::string &frontendContentPath, const std::vector<uint8> &n501Flash)
{
    samsungCs0TraceCount = 0;
    const uint32 debugConfig = nuonEnv.debugCtrl & NuonEnvironment::DebugCtrlConfigMask;
    if (chipReset) {
        // The drive is outside Aries. Drop the chip-side stream and keep
        // the mounted medium and the last position reported by the pickup.
        playerDrive.nextPacket = SamsungDvdDrive::Never;
        playerDrive.offset = 0;
        playerDrive.continuing = false;
        playerDrive.readGeneration = 0;
        playerDrive.mediaSince = 0;
    } else {
        samsungSally = {};
        samsungFrontPanel = {};
        playerDrive = {};
        playerDisk = {};
        playerDrive.disc = DiscSource::openDvd(frontendContentPath.c_str());
        if (!playerDrive.disc && !frontendContentPath.empty())
            playerDrive.cd = CdMedium::Open(frontendContentPath.c_str());
        playerDisk.image = playerDrive.disc;
        playerDisk.cd = playerDrive.cd;
    }
    playerAudio = {};
    if (playerDrive.cd) playerAudio.sampleRate=44100;
    if (getenv("NUANCE_TRACE_IEC958")) {
        playerAudio.digitalSink = [](unsigned index, uint32 left, uint32 right) {
            if (index == 0)
                EngineLogf("libretro: N501 IEC 958 block start: control=%08x left=%08x right=%08x\n",
                           nuonEnv.busConfig.iecControl, left, right);
        };
    }
    playerControllers = {};
    previousRemoteKeys = 0;
    playerRaster = {};
    samsungSpb.command = {};
    samsungSpb.completed = false;
    if (!chipReset) samsungSpb.encoderRegisters = {};
    samsungSpb.encoderNext.reset();
    samsungSpb.eeprom.command = {};
    if (!chipReset) samsungSpb.eeprom.pointer = 0;
    samsungSpb.eeprom.pending.reset();
    ResetAriesScanout();
    if (!chipReset) {
        nuonEnv.flashEEPROM.DiscardSaveFile();
        nuonEnv.flashEEPROM.Reset();
        memcpy(nuonEnv.flashEEPROM.GetBasePointer(), n501Flash.data(), n501Flash.size());
        // The flash copy gets the DVD region and the TV systems; the file is never written
        N501PatchFirmware(nuonEnv.flashEEPROM.GetBasePointer(), uint32(n501Flash.size()));
    }
    return debugConfig;
}

void FinishSamsungBoardReset(bool chipReset, uint32 debugConfig)
{
    if (chipReset) nuonEnv.debugCtrl = debugConfig;
    nuonEnv.busConfig.mainDma.memory = 0;
    nuonEnv.executePlayerFlash = true;
    RestoreCommTransmitter(0);
    onMissingCommDevice = PauseAtMissingDevice;
    // Model the internal loader handoff. NIC11 supplies the subsequent ODMA
    // commands and branch addresses. No stage-two data is preloaded.
    MPE &cpu = nuonEnv.mpe[0];
    DMALinear(cpu, (32u << 16) | (1u << 13), ROM_BIOS_BASE, MPE_IRAM_BASE);
    cpu.Go();
    bRun = true;
    EngineLogf("libretro: N501 reset: MPE0 PC=%08x, 128-byte NIC11 bootstrap\n", cpu.pcexec);
}

void ClearSamsungMedia()
{
    playerDrive = {};
    playerDisk = {};
}

void AdvancePlayerRaster(uint64 cycle)
{
    const uint64 deadline = playerRaster.next;
    if (!playerRaster.Advance(cycle)) return;
    nuonEnv.TriggerVideoInterrupt();
    static const bool trace = getenv("NUANCE_TRACE_RASTER") != nullptr;
    if (trace)
        EngineLogf("libretro: VDG compare line %u tick %u due %llu delivered %llu\n",
                   playerRaster.vertical, playerRaster.horizontal,
                   (unsigned long long)deadline, (unsigned long long)cycle);
}

void WriteAriesRasterTiming(uint32 reg, uint32 data)
{
    const uint64 cycle = MachineCycle();
    AdvancePlayerRaster(cycle);
    playerRaster.Write(reg, data, cycle);
    // The output follows the raster the firmware programs, in either register form
    if (reg == 0x0c && (data == 525 || data == 625)) n501PalRaster = data == 625;
}


bool WriteAriesAudioDma(uint32 reg, uint32 data)
{
    return playerAudio.Configure(nuonEnv, reg, data, MachineCycle());
}

bool StartAriesControllers(uint32 word)
{
    return playerControllers.Start(nuonEnv.busConfig, word, MachineCycle());
}

uint32 AriesControllerStatus()
{
    return MachineCycle() < playerControllers.next && playerControllers.next != AriesControllerBus::Never ? 1u << 31 : 0;
}

uint32 ReadAriesAudioPointer() { return playerAudio.pointer; }

void AdvanceAriesTimer0(uint64 cycle)
{
    if (hardwareTimer0.Advance(cycle))
        nuonEnv.ScheduleInterrupt(INT_SYSTIMER0);
}

bool AccessAriesTimer0(uint32 reg, bool write, uint32 &value)
{
    if (reg > 1 || (write && value > (reg ? 0xfffffu : 0xffu))) return false;
    const uint64 cycle = MachineCycle();
    AdvanceAriesTimer0(cycle);
    if (write) {
        hardwareTimer0.Write(reg, value);
        if (!reg) nuonEnv.busConfig.timerPrescale = value;
    } else {
        value = hardwareTimer0.Read(reg, cycle);
    }
    return true;
}

unsigned AriesAudioRate()
{
    return playerAudio.sampleRate;
}

unsigned DrainAriesAudio(int16_t *dst, unsigned maximum)
{
    return playerAudio.Drain(dst, maximum);
}

const SamsungFrontPanel *SamsungFrontPanelState()
{
    return samsungFrontPanel.initialized ? &samsungFrontPanel : nullptr;
}
