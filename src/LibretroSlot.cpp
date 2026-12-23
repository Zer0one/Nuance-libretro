#include "NuonEnvironment.h"
#include "LibretroSlot.h"
#include "file.h"
#include "LibretroStateIO.h"
#include "LibretroMachineState.h"
#include "LibretroAudioState.h"
#include "LibretroMediaState.h"
#include "LibretroTiming.h"
#include "MpeClock.h"
#include "video.h"
#include "Crc32.h"
#include "mpeg_hw.h"
#include "media.h"
#include <cmath>
#include "pe_loader.h"
#include "DiscDrive.h"
#include "AriesBoard.h"
#include "AriesAudioDma.h"
#include "comm.h"
#include "hal_n501.h"
#include <vector>
#ifdef NUANCE_DVD_PLAYBACK
#include "DvdPresentation.h"
#endif

extern NuonEnvironment nuonEnv;
extern std::string g_ISOPrefix;

namespace {
constexpr uint8 magic[8] = {'N','U','O','N','S','L','O','T'};
// Raised when the fields change. Slots of another revision are refused.
constexpr uint32 slotRevision = 22; // 10: one format for the three BIOS values, with the Samsung player's board; 11: NUON Disc Region; 12: its three levels; 13: sample interrupt audio; 14: the disc in the header; 15: Firmware Fixes; 16: the spinner on the controller bus; 17: the film's line list; 18: memory by pages, a page of one value as one byte; 19: the connected controllers; 20: the turns of the MPEs by slices of the clock; 21: the Nuance BIOS time of day; 22: four players
constexpr size_t headerSize = sizeof(magic) + 8 * sizeof(uint32);
// Fixed for the session (RetroArch's Rewind asks once and goes through every byte each frame):
// the 16 MB of main and system bus RAM, and room for the MPEs' local memory and the devices,
// outstanding sector deliveries included. Slots seen: 7 to 16 MB. A machine that does not fit is
// not saved (SlotWrite::NoRoom).
constexpr size_t slotSize = 24u << 20;
struct Devices {
    EmulationTimingState timing{};
    LibretroVideoState video{};
    LibretroAudioState audio{};
    LibretroMediaState media{};
    FlashEEPROM::Protocol flash{};
    NuonMemoryManager allocator;
    SlotInput input{};
};

// The shared drive under a program on the Nuance BIOS: the HAL's CDI mode and the program's CD
struct DriveRecord {
    uint32 halCdiMode = 0;
    bool mounted = false;
    ProgramCdState cd{};
};
void driveRecord(StateIO &io, DriveRecord &drive)
{
    io.fields(drive.halCdiMode, drive.mounted);
    if (!drive.mounted) return;
    io.fields(drive.cd.playing, drive.cd.cursor.position, drive.cd.cursor.offset, drive.cd.cursor.remainder);
    if (drive.cd.playing) io.scalar(drive.cd.nextPacket);
}
void busFields(StateIO &io, AriesBusConfig &bus)
{
    auto &host = bus.hostReceive;
    auto &dma = bus.mainDma;
    io.values(host.data);
    io.fields(host.source, host.full, host.interruptPending);
    io.fields(bus.system, bus.memory, bus.sdram, bus.gpio, dma.memory, dma.refresh, dma.mode[0], dma.mode[1], dma.control,
              bus.spbMasterControl, bus.controllerClock, bus.controller2Tx, bus.controller2Command, bus.timerPrescale,
              bus.cdiCssControl, bus.cdiCommand, bus.cdiReadGeneration, bus.pendingCdiReceiver, bus.cdiSectorId,
              bus.cdiPostFilter, bus.cdiConfig, bus.audioInput2Format, bus.audioInput2Route, bus.iecControl,
              bus.audioDmaControl, bus.audioDmaBase, bus.serialAudio);
    io.values(bus.iecChannelStatus);
    io.values(bus.gpioOutputs);
    if (bus.pendingCdiReceiver > AriesBusConfig::NoCdiReceiver) io.reject();
}

// What a program on the Nuance BIOS can have set: the rest of the board is the player's
bool gameBus(const AriesBusConfig &bus)
{
    const auto &dma = bus.mainDma;
    const bool reading = bus.cdiCommand == AriesBusConfig::CdiReadSector;
    return (reading || bus.cdiCommand == AriesBusConfig::CdiHalt) &&
        !(reading && ((bus.cdiCssControl | bus.cdiConfig) & 1u)) &&
        bus.cdiSectorId <= 0xffffffu && bus.cdiPostFilter <= 7u &&
        !(bus.iecControl & ~AriesBusConfig::IecControlMask) &&
        !(dma.control & ~MainDmaConfig::ControlBits) &&
        AriesBusConfig::PassiveAudioDma(bus.audioDmaControl) && !(bus.audioDmaBase & 1023u) &&
        !((bus.gpioOutputs[0] | bus.gpioOutputs[1]) & ~0x33333333u) &&
        AriesBusConfig::SupportedCdiConfig(bus.cdiConfig) &&
        !(bus.audioInput2Format & ~AriesBusConfig::ExternalInputFormatMask) && !(bus.audioInput2Route & ~0xffu) &&
        AriesBusConfig::SupportedCssControl(bus.cdiCssControl) && !((bus.cdiCssControl & 1u) && bus.cdiPostFilter) &&
        !(bus.controllerClock & ~AriesBusConfig::ControllerClockMask) &&
        (bus.timerPrescale == 0 || bus.timerPrescale == 53) &&
        !(bus.spbMasterControl & ~AriesBusConfig::SpbControlMask) &&
        !((dma.memory | dma.refresh) & 0xff000000u) && !((dma.mode[0] | dma.mode[1]) & ~0x3fffu) &&
        !(bus.system & ~AriesBusConfig::SystemMask) && !(bus.memory & ~AriesBusConfig::MemoryMask) &&
        !(bus.sdram & ~AriesBusConfig::SdramLatchedMask) && !(bus.gpio & ~AriesBusConfig::GpioMask) &&
        !(bus.serialAudio & ~AriesBusConfig::SerialAudioMask) &&
        (!(bus.iecControl & AriesBusConfig::IecEnable) ||
         (bus.serialAudio & AriesBusConfig::FramingReset) == AriesBusConfig::FramingReset);
}

// The Samsung player's board, HAL model, presentation engine and display, in place
void playerFields(StateIO &io)
{
    HAL_TransferState(io);
    TransferSamsungBoard(io);
    TransferAriesScanout(io);
    PE_TransferState(io);
    TransferPresentation(io);
}

// Puts the player's part of the slot in place, or leaves the machine as it was
bool installPlayer(StateIO &io, const AriesBusConfig &bus)
{
    std::vector<uint8> before(16u << 20);
    StateIO undo{std::span<uint8>(before)};
    playerFields(undo);
    if (!undo.good()) return false;
    playerFields(io);
    if (io.good() && !io.remaining() && PlayerAudioConsistent(bus)) return true;
    StateIO restore{std::span<const uint8>(before.data(), undo.position())};
    playerFields(restore);
    return false;
}

void transfer(StateIO &io, Devices &d)
{
    auto &t=d.timing;
    auto &s=t.scheduler;
    io.fields(t.clock.elapsedUs,t.clock.timer2DeadlineUs,t.clock.timer2PeriodUs,
              t.clock.timeOfDayStart,t.clock.timeOfDayUtcOffset,t.clock.timeOfDayZoneWest,t.clock.timeOfDayDst,
              s.lastTimer0Us,s.lastTimer1Us,s.lastVideoUs,s.lastAudioUs,s.mpeCredit,s.schedulerCycle);
    io.values(s.nextMpeCycle);
    io.values(s.mpeFraction);
    io.fields(s.mpeCreditTime,s.cycleFraction,s.startupFrames);
    for (auto &buses:s.dma.channels)
        for (auto &c:buses)
            io.fields(c.previousEnd,c.start,c.end,c.ready,c.done[0],c.done[1]);
    io.values(s.dma.busFree);
    io.scalar(s.dma.nextInterrupt);
    io.values(t.timerRates);
    if (s.mpeCreditTime > t.clock.elapsedUs || s.startupFrames > 100) io.reject();
    if (t.clock.timeOfDayUtcOffset < -86400 || t.clock.timeOfDayUtcOffset > 86400 ||
        t.clock.timeOfDayZoneWest < -86400 || t.clock.timeOfDayZoneWest > 86400 ||
        t.clock.timeOfDayDst < -1 || t.clock.timeOfDayDst > 1) io.reject();
    for (const uint32 fraction:s.mpeFraction)
        if (fraction >= MPE_TIME_PARTS) io.reject();

    auto &v=d.video;
    auto &display=v.display;
    io.fields(display.dispwidth,display.dispheight,display.bordcolor,display.progressive,display.fps,
              display.pixel_aspect_x,display.pixel_aspect_y,display.screen_aspect_x,display.screen_aspect_y);
    io.values(display.reserved);
    TransferVidChannel(io,v.main); TransferVidChannel(io,v.overlay);
    io.values(v.clut); io.values(v.border);
    io.fields(v.channelMask,v.mainActive,v.overlayActive,v.canDisplay,v.interlaced,v.mainLower,v.mainUpper,
              v.overlayLower,v.overlayUpper,v.displayCycle,v.limitFps,v.limitDue);
    if (!std::isfinite(v.limitDue)) io.reject();

    auto &a=d.audio;
    io.fields(a.channelMode,a.previousMode,a.bufferBytes,a.sampleRate,a.cyclesPerInterrupt,
              a.interruptCycleCount,a.whichInterrupt,a.muted,a.dmaBank,a.dmaOffset,a.periodBytes,a.readPosition,
              a.sampleOffset,a.sampleStart,a.sampleFetches,a.sampleRunTime,a.sampleLastCall);
    io.blob(a.queued, 4 * (65536 / 2));
    auto &m=d.media;
    for (auto &h:m.handles) {
        io.fields(h.open,h.mode);
        io.blob(h.relativeName,4096);
    }
    for (auto &queue:m.requests) {
        if (!io.length(queue,slotSize / BLOCK_SIZE_DVD,28)) return;
        for (auto &r:queue) {
            io.fields(r.callback,r.cbR0,r.cbR1,r.fireAtCycle,r.destAddr);
            io.blob(r.data,BLOCK_SIZE_DVD);
        }
    }
    io.values(m.interruptedRegs);
    io.fields(m.interruptedPc,m.interruptedSp,m.savedRz,m.returnR0,m.returnR1,m.processor,
              m.allocated,m.calling,m.returnPending,m.asyncActive,m.shimInstalled);
    auto &f=d.flash;
    io.fields(f.state,f.errorState,f.mode,f.errorMode);
    io.values(f.locks);
    if (f.mode > uint32(eFlashMode::FlashMode_Error) || f.errorMode > uint32(eFlashMode::FlashMode_Error) ||
        f.state < EEPROM_STATE_READ || f.state > EEPROM_STATE_BUS_CYCLE_6 ||
        f.errorState < EEPROM_STATE_READ || f.errorState > EEPROM_STATE_BUS_CYCLE_6) io.reject();
    d.allocator.TransferState(io);
    for (auto &p:d.input.spinner) {
        io.fields(p.speed,p.mouse,p.turn,p.count,p.framesSinceTurn,p.idle);
        if (!std::isfinite(p.speed) || !std::isfinite(p.mouse) || !std::isfinite(p.turn) || !std::isfinite(p.count)) io.reject();
    }
    io.fields(d.input.controllerReady,d.input.scoresReady);
    io.values(d.input.gamepadConnected);
}
}

size_t GameplaySlotSize() { return slotSize; }

std::optional<uint32_t> GameplaySlotSystem(const void *data, size_t size)
{
    if (!data || size < headerSize || memcmp(data,magic,sizeof(magic))) return {};
    StateIO header(std::span(static_cast<const uint8 *>(data),size).subspan(sizeof(magic),headerSize-sizeof(magic)));
    uint32 revision=0,system=0;
    header.fields(revision,system);
    if (revision != slotRevision || system > SlotContent::SamsungLle) return {};
    return system;
}

std::optional<SlotDisc> GameplaySlotDisc(const void *data, size_t size)
{
    if (!GameplaySlotSystem(data,size)) return {};
    StateIO header(std::span(static_cast<const uint8 *>(data),size).subspan(sizeof(magic),headerSize-sizeof(magic)));
    uint32 revision=0,system=0,id=0,used=0,checksum=0,disc=0,volume=0;
    header.fields(revision,system,id,used,checksum,disc,volume);
    return SlotDisc{disc != 0, volume};
}

SlotWrite WriteGameplaySlot(void *data, size_t size, SlotInput &input, const SlotContent &content)
{
    if (!data || size < slotSize) return SlotWrite::Failed;
    auto buf = std::span(static_cast<uint8 *>(data),slotSize);
    // The processors and memory first: their size depends on what the memory holds
    const size_t cpuSize=SaveProcessorMemory(nuonEnv,buf.data()+headerSize,slotSize-headerSize-DEFAULT_EEPROM_SIZE);
    if (!cpuSize) return SlotWrite::NoRoom;
    const size_t metadata=headerSize+cpuSize+DEFAULT_EEPROM_SIZE;
    Devices d;
    d.timing=CaptureEmulationTiming();
    CaptureVideoState(d.video);
    if (!nuonEnv.CaptureAudioState(d.audio) || !CaptureMediaState(d.media)) return SlotWrite::Failed;
    d.flash=nuonEnv.flashEEPROM.CaptureProtocol();
    d.allocator=nuonEnv.nuonMemoryManager;
    d.input=input;
    StateIO fields(buf.subspan(metadata));
    transfer(fields,d);
    MpegHW_TransferState(fields,false);
    auto identity = content;
    fields.blob(g_ISOPrefix, 4096);
    DriveRecord drive{discDrive.halCdiMode, ProgramCdMounted(), CaptureProgramCd()};
    busFields(fields, nuonEnv.busConfig);
    fields.fields(nuonEnv.debugCtrl, nuonEnv.romCtrl);
    bool hasFiles = HasOpenGuestFiles();
    fields.scalar(hasFiles);
    if (hasFiles && !WriteGuestFiles(fields)) return fields.full() ? SlotWrite::NoRoom : SlotWrite::Failed;
    if (content.system == SlotContent::Nuance) driveRecord(fields, drive);
    else playerFields(fields);
#ifdef NUANCE_DVD_PLAYBACK
    if (content.system == SlotContent::Nuance && DvdPresentation::HasState() && !DvdPresentation::WriteState(fields)) return fields.full() ? SlotWrite::NoRoom : SlotWrite::Failed;
#endif
    if (!fields.good()) return fields.full() ? SlotWrite::NoRoom : SlotWrite::Failed;
    memcpy(buf.data()+headerSize+cpuSize,nuonEnv.flashEEPROM.GetBasePointer(),DEFAULT_EEPROM_SIZE);
    uint32 used=uint32(metadata+fields.position());
    uint32 checksum=Crc32(0,buf.data()+headerSize,used-headerSize);
    uint32 id=content.boot;
    memcpy(buf.data(),magic,sizeof(magic));
    StateIO header(buf.subspan(sizeof(magic),headerSize-sizeof(magic)));
    uint32 revision=slotRevision;
    uint32 disc=identity.disc;
    uint32 cpu=uint32(cpuSize);
    header.fields(revision,identity.system,id,used,checksum,disc,identity.volume,cpu);
    std::fill(buf.begin()+used,buf.end(),0);
    return SlotWrite::Written;
}

bool ReadGameplaySlot(const void *data, size_t size, SlotInput &input, const SlotContent &content, const std::string &bootPrefix)
{
    if (GameplaySlotSystem(data,size) != content.system) return false;
    auto buf=std::span(static_cast<const uint8 *>(data),size);
    StateIO header(buf.subspan(sizeof(magic),headerSize-sizeof(magic)));
    uint32 revision=0,system=0,id=0,used=0,checksum=0,disc=0,volume=0,cpu=0;
    header.fields(revision,system,id,used,checksum,disc,volume,cpu);
    const size_t cpuSize=cpu;
    const size_t metadata=headerSize+cpuSize+DEFAULT_EEPROM_SIZE;
    if (id!=content.boot || used<=metadata || used>size || used>slotSize ||
        Crc32(0,buf.data()+headerSize,used-headerSize)!=checksum ||
        !ProcessorMemoryFits(nuonEnv,buf.data()+headerSize,cpuSize)) return false;
    Devices d;
    StateIO fields(buf.subspan(metadata,used-metadata));
    transfer(fields,d);
    const size_t mpeg=metadata+fields.position();
    MpegHW_TransferState(fields,false);
    std::string prefix = bootPrefix;
    const auto saved = GameplaySlotDisc(data,size);
    fields.blob(prefix, 4096);
    if (!fields.good() || saved->disc != content.disc || saved->volume != content.volume ||
        prefix.find('\0') != std::string::npos ||
        (!content.disc && content.system == SlotContent::Nuance && prefix != bootPrefix)) return false;
    AriesBusConfig bus{};
    busFields(fields, bus);
    uint32 debugCtrl = NuonEnvironment::DebugCtrlReset, romCtrl = NuonEnvironment::RomCtrlReset;
    bool hasFiles = false;
    fields.fields(debugCtrl, romCtrl, hasFiles);
    const bool game = content.system == SlotContent::Nuance;
    if (!fields.good() || (debugCtrl & ~NuonEnvironment::DebugCtrlConfigMask) ||
        (romCtrl & ~NuonEnvironment::RomCtrlMask) || (game && !gameBus(bus))) return false;
    GuestFiles files;
    if (hasFiles) {
        files = PrepareGuestFiles(fields);
        if (!files) return false;
    }
    DriveRecord drive{};
    if (game) driveRecord(fields, drive);
    if (!fields.good()) return false;
    std::shared_ptr<CdMedium> programCd;
    if (drive.mounted) {
        programCd = PE_ProgramCd();
        if (!programCd || !programCd->Resume(drive.cd.cursor)) return false;
    }
#ifdef NUANCE_DVD_PLAYBACK
    DvdPresentation::Prepared presentation;
    if (game && fields.remaining()) {
        presentation = DvdPresentation::PrepareState(fields);
        if (!presentation) return false;
    }
#endif
    if (!fields.good() || (game && fields.remaining())) return false;
    LibretroAudioState audioBefore{};
    if (!PrepareMediaState(d.media) || !nuonEnv.CaptureAudioState(audioBefore) || !nuonEnv.RestoreAudioState(d.audio)) return false;
    if (!game && !installPlayer(fields, bus)) {
        nuonEnv.RestoreAudioState(audioBefore);
        return false;
    }

    nuonEnv.busConfig = bus;
    nuonEnv.debugCtrl = debugCtrl;
    nuonEnv.romCtrl = romCtrl;
    InstallGuestFiles(std::move(files));
    if (game) RestoreProgramCd(std::move(programCd), drive.cd, drive.halCdiMode);
    g_ISOPrefix.swap(prefix);
    InstallPreparedMediaState(std::move(d.media));
    LoadProcessorMemory(nuonEnv,buf.data()+headerSize,cpuSize);
    nuonEnv.flashEEPROM.RestoreState(d.flash,buf.data()+headerSize+cpuSize);
    nuonEnv.nuonMemoryManager.SwapState(d.allocator);
    StateIO bitstream(buf.subspan(mpeg,used-mpeg));
    MpegHW_TransferState(bitstream,true);
#ifdef NUANCE_DVD_PLAYBACK
    if (presentation) {
        DvdPresentation::InstallState(std::move(presentation));
    } else if (game) {
        DvdPresentation::Stop();
        DvdPresentation::ResetDisplayWindow();
    }
#endif
    RestoreVideoState(d.video);
    RestoreEmulationTiming(d.timing);
    input=d.input;
    return true;
}
