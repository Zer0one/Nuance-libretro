#include "NuonEnvironment.h"
#include "LibretroSlot.h"
#include "file.h"
#include "LibretroStateIO.h"
#include "LibretroMachineState.h"
#include "LibretroAudioState.h"
#include "LibretroMediaState.h"
#include "LibretroTiming.h"
#include "video.h"
#include "miniz.h"
#include "media.h"
#include <cmath>
#include "DiscBios.h"
#ifdef NUANCE_DVD_PLAYBACK
#include "DvdPresentation.h"
#endif

extern NuonEnvironment nuonEnv;
extern std::string g_ISOPrefix;
void TransferBduState(StateIO &io, bool apply);

namespace {
constexpr uint8 legacyMagic[8] = {'N','U','O','N','S','T','0','1'};
constexpr uint8 legacyDvdMagic[8] = {'N','U','O','N','D','V','0','1'};
constexpr uint8 magic[8] = {'N','U','O','N','S','T','0','2'};
constexpr uint8 cdMagic[8] = {'N','U','O','N','S','T','0','3'};
constexpr uint8 fileMagic[8] = {'N','U','O','N','S','T','0','4'};
constexpr uint8 romCtrlMagic[8] = {'N','U','O','N','S','T','0','5'};
constexpr uint8 debugCtrlMagic[8] = {'N','U','O','N','S','T','0','6'};
constexpr uint8 busConfigMagic[8] = {'N','U','O','N','S','T','0','7'};
constexpr uint8 mainDmaMagic[8] = {'N','U','O','N','S','T','0','8'};
constexpr uint8 spbMagic[8] = {'N','U','O','N','S','T','0','9'};
constexpr uint8 controllerTimingMagic[8] = {'N','U','O','N','S','T','1','0'};
// Only HALT and rdSector are modeled. The active marker implies rdSector.
constexpr uint8 cdiReadMagic[8] = {'N','U','O','N','S','T','1','7'};
constexpr uint8 cdiSectorMagic[8] = {'N','U','O','N','S','T','1','6'};
constexpr uint8 iecControlMagic[8] = {'N','U','O','N','S','T','1','5'};
constexpr uint8 boardOutputMagic[8] = {'N','U','O','N','S','T','1','4'};
constexpr uint8 iecStatusMagic[8] = {'N','U','O','N','S','T','1','3'};
constexpr uint8 cdiInputMagic[8] = {'N','U','O','N','S','T','1','2'};
constexpr uint8 cdiControlMagic[8] = {'N','U','O','N','S','T','1','1'};
constexpr size_t headerSize = sizeof(magic) + 3 * sizeof(uint32);
// Fixed for the loaded title, including room for outstanding sector deliveries.
constexpr size_t slotSize = 64u << 20;
struct Devices {
    EmulationTimingState timing{};
    LibretroVideoState video{};
    LibretroAudioState audio{};
    LibretroMediaState media{};
    FlashEEPROM::Protocol flash{};
    NuonMemoryManager allocator;
    SlotInput input{};
};

void channel(StateIO &io, VidChannel &c)
{
    io.fields(c.dmaflags,c.base,c.dest_xoff,c.dest_yoff,c.dest_width,c.dest_height,
              c.src_xoff,c.src_yoff,c.src_width,c.src_height,c.clut_select,c.alpha,c.vfilter,c.hfilter);
    io.values(c.reserved);
}

void transfer(StateIO &io, Devices &d)
{
    auto &t=d.timing;
    auto &s=t.scheduler;
    io.fields(t.clock.elapsedUs,t.clock.timer2DeadlineUs,t.clock.timer2PeriodUs,
              s.lastTimer0Us,s.lastTimer1Us,s.lastVideoUs,s.lastAudioUs,s.mpeCredit,s.schedulerCycle);
    io.values(s.nextMpeCycle);
    io.fields(s.mpeCreditTime,s.cycleFraction,s.startupFrames);
    io.values(t.timerRates);
    if (s.mpeCreditTime > t.clock.elapsedUs || s.startupFrames > 100) io.reject();

    auto &v=d.video;
    auto &display=v.display;
    io.fields(display.dispwidth,display.dispheight,display.bordcolor,display.progressive,display.fps,
              display.pixel_aspect_x,display.pixel_aspect_y,display.screen_aspect_x,display.screen_aspect_y);
    io.values(display.reserved);
    channel(io,v.main); channel(io,v.overlay);
    io.values(v.clut); io.values(v.border);
    io.fields(v.channelMask,v.mainActive,v.overlayActive,v.canDisplay,v.interlaced,v.mainLower,v.mainUpper,
              v.overlayLower,v.overlayUpper,v.displayCycle,v.limitFps,v.limitDue);
    if (!std::isfinite(v.limitDue)) io.reject();

    auto &a=d.audio;
    io.fields(a.channelMode,a.previousMode,a.bufferBytes,a.sampleRate,a.cyclesPerInterrupt,
              a.interruptCycleCount,a.whichInterrupt,a.muted,a.dmaBank,a.dmaOffset,a.periodBytes,a.readPosition);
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
    io.values(m.ticks); io.values(m.interruptedRegs);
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
}
}

size_t GameplaySlotSize() { return slotSize; }

bool WriteGameplaySlot(void *data, size_t size, SlotInput &input, const SlotContent &content)
{
    if (!data || size < slotSize) return false;
    auto buf = std::span(static_cast<uint8 *>(data),slotSize);
    const auto cpuSize=ProcessorMemoryStateSize(nuonEnv);
    const size_t metadata=headerSize+cpuSize+DEFAULT_EEPROM_SIZE;
    Devices d;
    d.timing=CaptureEmulationTiming();
    CaptureVideoState(d.video);
    if (!nuonEnv.CaptureAudioState(d.audio) || !CaptureMediaState(d.media)) return false;
    d.flash=nuonEnv.flashEEPROM.CaptureProtocol();
    d.allocator=nuonEnv.nuonMemoryManager;
    d.input=input;
    StateIO fields(buf.subspan(metadata));
    transfer(fields,d);
    TransferBduState(fields,false);
    auto identity = content;
    fields.fields(identity.disc, identity.volume, identity.dvd);
    fields.blob(g_ISOPrefix, 4096);
    const bool hasCd = !content.dvd && DiscBios::HasCdDriveState();
    bool hasFiles = HasOpenGuestFiles();
    auto &bus = nuonEnv.busConfig;
    const AriesBusConfig defaults{};
    auto &dma = bus.mainDma;
    const bool readingSector = bus.cdiCommand == AriesBusConfig::CdiReadSector;
    const bool hasCdiSector = readingSector || bus.cdiSectorId || bus.cdiPostFilter;
    if (hasCdiSector) fields.fields(bus.cdiSectorId, bus.cdiPostFilter);
    const bool hasIecControl = hasCdiSector || bus.iecControl != defaults.iecControl;
    if (hasIecControl) fields.scalar(bus.iecControl);
    const bool hasBoardOutput = hasIecControl || dma.control || bus.gpioOutputs[0] || bus.gpioOutputs[1] ||
        bus.audioDmaControl || bus.audioDmaBase || (nuonEnv.debugCtrl & NuonEnvironment::McuReset);
    if (hasBoardOutput) {
        fields.fields(dma.control, bus.audioDmaControl, bus.audioDmaBase);
        fields.values(bus.gpioOutputs);
    }
    const bool hasIecStatus = hasBoardOutput || bus.iecChannelStatus[0] || bus.iecChannelStatus[1];
    if (hasIecStatus) fields.values(bus.iecChannelStatus);
    const bool hasCdiInput = hasIecStatus || bus.cdiConfig || bus.audioInput2Format != defaults.audioInput2Format || bus.audioInput2Route;
    if (hasCdiInput) fields.fields(bus.cdiConfig, bus.audioInput2Format, bus.audioInput2Route);
    const bool hasCdiControl = hasCdiInput || bus.cdiCssControl != defaults.cdiCssControl;
    if (hasCdiControl) fields.scalar(bus.cdiCssControl);
    const bool hasControllerTiming = hasCdiControl || bus.controllerClock || bus.timerPrescale;
    if (hasControllerTiming) fields.fields(bus.controllerClock, bus.timerPrescale);
    const bool hasSpb = hasControllerTiming || bus.spbMasterControl != 0;
    if (hasSpb) fields.scalar(bus.spbMasterControl);
    const bool hasMainDma = hasSpb || dma.memory != defaults.mainDma.memory || dma.refresh || dma.mode[0] || dma.mode[1];
    if (hasMainDma) fields.fields(dma.memory, dma.refresh, dma.mode[0], dma.mode[1]);
    const bool hasBusConfig = hasMainDma || bus.system != defaults.system || bus.memory != defaults.memory ||
        bus.sdram != defaults.sdram || bus.gpio != defaults.gpio || bus.serialAudio != defaults.serialAudio;
    if (hasBusConfig) fields.fields(bus.system, bus.memory, bus.sdram, bus.gpio, bus.serialAudio);
    const bool hasDebugCtrl = hasBusConfig || nuonEnv.debugCtrl != NuonEnvironment::DebugCtrlReset;
    const bool hasRomCtrl = hasDebugCtrl || nuonEnv.romCtrl != NuonEnvironment::RomCtrlReset;
    if (hasDebugCtrl) fields.scalar(nuonEnv.debugCtrl);
    if (hasRomCtrl) fields.fields(nuonEnv.romCtrl, hasFiles);
    if (hasFiles || hasRomCtrl) {
        bool cd = hasCd;
        fields.scalar(cd);
    }
    if (hasFiles && !WriteGuestFiles(fields)) return false;
    if (hasCd) DiscBios::WriteCdDrive(fields);
#ifdef NUANCE_DVD_PLAYBACK
    if (content.dvd && (!DiscBios::WriteNavigation(fields) || !DvdPresentation::WriteState(fields) ||
                  !DiscBios::WriteLaunchedProgram(fields))) return false;
    if (!content.dvd && DvdPresentation::HasState() && !DvdPresentation::WriteState(fields)) return false;
#endif
    if (!fields.good() || !SaveProcessorMemory(nuonEnv,buf.data()+headerSize,cpuSize)) return false;
    memcpy(buf.data()+headerSize+cpuSize,nuonEnv.flashEEPROM.GetBasePointer(),DEFAULT_EEPROM_SIZE);
    uint32 used=uint32(metadata+fields.position());
    uint32 checksum=uint32(mz_crc32(MZ_CRC32_INIT,buf.data()+headerSize,used-headerSize));
    uint32 id=content.boot;
    const uint8 *format = hasFiles ? fileMagic : (hasCd ? cdMagic : magic);
    if (hasRomCtrl) format = hasDebugCtrl ? debugCtrlMagic : romCtrlMagic;
    if (hasBusConfig) format = hasMainDma ? mainDmaMagic : busConfigMagic;
    if (hasSpb) format = spbMagic;
    if (hasControllerTiming) format = controllerTimingMagic;
    if (hasCdiControl) format = hasCdiInput ? cdiInputMagic : cdiControlMagic;
    if (hasIecStatus) format = hasBoardOutput ? boardOutputMagic : iecStatusMagic;
    if (hasIecControl) format = hasCdiSector ? cdiSectorMagic : iecControlMagic;
    if (readingSector) format = cdiReadMagic;
    memcpy(buf.data(),format,sizeof(magic));
    StateIO header(buf.subspan(sizeof(magic),headerSize-sizeof(magic)));
    header.fields(id,used,checksum);
    std::fill(buf.begin()+used,buf.end(),0);
    return true;
}

bool ReadGameplaySlot(const void *data, size_t size, SlotInput &input, const SlotContent &content, const std::string &bootPrefix)
{
    if (!data || size < headerSize) return false;
    const bool readingSector = memcmp(data,cdiReadMagic,sizeof(magic)) == 0;
    const bool hasCdiSector = readingSector || memcmp(data,cdiSectorMagic,sizeof(magic)) == 0;
    const bool hasIecControl = hasCdiSector || memcmp(data,iecControlMagic,sizeof(magic)) == 0;
    const bool hasBoardOutput = hasIecControl || memcmp(data,boardOutputMagic,sizeof(magic)) == 0;
    const bool hasIecStatus = hasBoardOutput || memcmp(data,iecStatusMagic,sizeof(magic)) == 0;
    const bool hasCdiInput = hasIecStatus || memcmp(data,cdiInputMagic,sizeof(magic)) == 0;
    const bool hasCdiControl = hasCdiInput || memcmp(data,cdiControlMagic,sizeof(magic)) == 0;
    const bool hasControllerTiming = hasCdiControl || memcmp(data,controllerTimingMagic,sizeof(magic)) == 0;
    const bool hasSpb = hasControllerTiming || memcmp(data,spbMagic,sizeof(spbMagic)) == 0;
    const bool hasMainDma = hasSpb || memcmp(data,mainDmaMagic,sizeof(mainDmaMagic)) == 0;
    const bool hasBusConfig = hasMainDma || memcmp(data,busConfigMagic,sizeof(busConfigMagic)) == 0;
    const bool hasDebugCtrl = hasBusConfig || memcmp(data,debugCtrlMagic,sizeof(debugCtrlMagic)) == 0;
    const bool hasRomCtrl = hasDebugCtrl || memcmp(data,romCtrlMagic,sizeof(romCtrlMagic)) == 0;
    bool hasFiles = memcmp(data,fileMagic,sizeof(fileMagic)) == 0;
    bool hasCd = memcmp(data,cdMagic,sizeof(cdMagic)) == 0;
    if (hasCd && content.dvd) return false;
    const bool legacy = !hasRomCtrl && !hasFiles && !hasCd && memcmp(data,magic,sizeof(magic)) != 0;
    if (legacy && memcmp(data,content.dvd ? legacyDvdMagic : legacyMagic,sizeof(magic))) return false;
    auto buf=std::span(static_cast<const uint8 *>(data),size);
    StateIO header(buf.subspan(sizeof(magic),headerSize-sizeof(magic)));
    uint32 id=0,used=0,checksum=0;
    header.fields(id,used,checksum);
    const size_t cpuSize=ProcessorMemoryStateSize(nuonEnv);
    const size_t metadata=headerSize+cpuSize+DEFAULT_EEPROM_SIZE;
    if (id!=(legacy && content.dvd ? content.dvd : content.boot) || used<=metadata || used>size || used>slotSize ||
        mz_crc32(MZ_CRC32_INIT,buf.data()+headerSize,used-headerSize)!=checksum) return false;
    Devices d;
    StateIO fields(buf.subspan(metadata,used-metadata));
    transfer(fields,d);
    const size_t bdu=metadata+fields.position();
    TransferBduState(fields,false);
    std::string prefix = bootPrefix;
    if (!legacy) {
        SlotContent saved{};
        fields.fields(saved.disc, saved.volume, saved.dvd);
        fields.blob(prefix, 4096);
        if (!fields.good() || saved.disc != content.disc || saved.volume != content.volume ||
            saved.dvd != content.dvd || prefix.find('\0') != std::string::npos ||
            (!content.disc && prefix != bootPrefix)) return false;
    }
    AriesBusConfig bus{};
    if (hasCdiSector) {
        fields.fields(bus.cdiSectorId, bus.cdiPostFilter);
        if (!fields.good() || bus.cdiSectorId > 0xffffffu || bus.cdiPostFilter > 7u) return false;
    }
    if (hasIecControl) {
        fields.scalar(bus.iecControl);
        if (!fields.good() || (bus.iecControl & ~AriesBusConfig::IecControlMask)) return false;
    }
    if (hasBoardOutput) {
        fields.fields(bus.mainDma.control, bus.audioDmaControl, bus.audioDmaBase);
        fields.values(bus.gpioOutputs);
        if (!fields.good() || (bus.mainDma.control & ~MainDmaConfig::BootControlBits) ||
            !AriesBusConfig::PassiveAudioDma(bus.audioDmaControl) || (bus.audioDmaBase & 1023u) ||
            ((bus.gpioOutputs[0] | bus.gpioOutputs[1]) & ~0x33333333u)) return false;
    }
    if (hasIecStatus) fields.values(bus.iecChannelStatus);
    if (hasCdiInput) {
        fields.fields(bus.cdiConfig, bus.audioInput2Format, bus.audioInput2Route);
        if (!fields.good() || !AriesBusConfig::SupportedCdiConfig(bus.cdiConfig) ||
            (bus.audioInput2Format & ~AriesBusConfig::ExternalInputFormatMask) || (bus.audioInput2Route & ~0xffu)) return false;
    }
    if (hasCdiControl) {
        fields.scalar(bus.cdiCssControl);
        if (!fields.good() || !AriesBusConfig::SupportedCssControl(bus.cdiCssControl) ||
            ((bus.cdiCssControl & 1u) && bus.cdiPostFilter)) return false;
    }
    if (readingSector) {
        if ((bus.cdiCssControl | bus.cdiConfig) & 1u) return false;
        bus.cdiCommand = AriesBusConfig::CdiReadSector;
    }
    if (hasControllerTiming) {
        fields.fields(bus.controllerClock, bus.timerPrescale);
        if (!fields.good() || (bus.controllerClock & ~AriesBusConfig::ControllerClockMask) ||
            (bus.timerPrescale != 0 && bus.timerPrescale != 53)) return false;
    }
    if (hasSpb) {
        fields.scalar(bus.spbMasterControl);
        if (!fields.good() || (bus.spbMasterControl & ~AriesBusConfig::SpbControlMask)) return false;
    }
    if (hasMainDma) {
        auto &dma = bus.mainDma;
        fields.fields(dma.memory, dma.refresh, dma.mode[0], dma.mode[1]);
        if (!fields.good() || ((dma.memory | dma.refresh) & 0xff000000u) ||
            ((dma.mode[0] | dma.mode[1]) & ~0x3fffu)) return false;
    }
    if (hasBusConfig) {
        fields.fields(bus.system, bus.memory, bus.sdram, bus.gpio, bus.serialAudio);
        if (!fields.good() || (bus.system & ~AriesBusConfig::SystemMask) ||
            (bus.memory & ~AriesBusConfig::MemoryMask) || (bus.sdram & ~AriesBusConfig::SdramLatchedMask) ||
            (bus.gpio & ~AriesBusConfig::GpioMask) || (bus.serialAudio & ~AriesBusConfig::SerialAudioMask))
            return false;
    }
    if ((bus.iecControl & AriesBusConfig::IecEnable) &&
        (bus.serialAudio & AriesBusConfig::FramingReset) != AriesBusConfig::FramingReset) return false;
    uint32 debugCtrl = NuonEnvironment::DebugCtrlReset;
    if (hasDebugCtrl) {
        fields.scalar(debugCtrl);
        if (!fields.good() || (debugCtrl & ~NuonEnvironment::DebugCtrlConfigMask)) return false;
    }
    uint32 romCtrl = NuonEnvironment::RomCtrlReset;
    if (hasRomCtrl) {
        fields.fields(romCtrl, hasFiles);
        if (!fields.good() || (romCtrl & ~NuonEnvironment::RomCtrlMask)) return false;
    }
    GuestFiles files;
    if (hasFiles || hasRomCtrl) {
        fields.scalar(hasCd);
        if (!fields.good() || (hasCd && content.dvd)) return false;
    }
    if (hasFiles) {
        files = PrepareGuestFiles(fields);
        if (!files) return false;
    }
    DiscBios::CdDrive cd;
    if (hasCd) {
        cd = DiscBios::PrepareCdDrive(fields);
        if (!cd) return false;
    }
#ifdef NUANCE_DVD_PLAYBACK
    DiscBios::Navigation nav;
    DvdPresentation::Prepared presentation;
    if (content.dvd) {
        nav = DiscBios::PrepareNavigation(fields, prefix);
        if (!nav) return false;
        presentation = DvdPresentation::PrepareState(fields);
        if (!presentation || !DiscBios::PrepareLaunchedProgram(fields, nav)) return false;
    } else if (!legacy && fields.remaining()) {
        presentation = DvdPresentation::PrepareState(fields);
        if (!presentation) return false;
    }
#endif
    if (!fields.good() || fields.remaining()) return false;
    if (!PrepareMediaState(d.media) || !nuonEnv.RestoreAudioState(d.audio)) return false;

    nuonEnv.busConfig = bus;
    nuonEnv.debugCtrl = debugCtrl;
    nuonEnv.romCtrl = romCtrl;
    InstallGuestFiles(std::move(files));
    DiscBios::InstallCdDrive(std::move(cd));
    g_ISOPrefix.swap(prefix);
    InstallPreparedMediaState(std::move(d.media));
    LoadProcessorMemory(nuonEnv,buf.data()+headerSize,cpuSize);
    nuonEnv.flashEEPROM.RestoreState(d.flash,buf.data()+headerSize+cpuSize);
    nuonEnv.nuonMemoryManager.SwapState(d.allocator);
    StateIO bitstream(buf.subspan(bdu,used-bdu));
    TransferBduState(bitstream,true);
#ifdef NUANCE_DVD_PLAYBACK
    if (nav) DiscBios::InstallNavigation(std::move(nav));
    if (presentation) {
        DvdPresentation::InstallState(std::move(presentation));
    } else {
        DvdPresentation::Stop();
        DvdPresentation::ResetDisplayWindow();
    }
#endif
    RestoreVideoState(d.video);
    RestoreEmulationTiming(d.timing);
    input=d.input;
    return true;
}
