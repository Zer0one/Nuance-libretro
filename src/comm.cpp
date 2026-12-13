#include "basetypes.h"
#include <cstdio>
#include "byteswap.h"
#include "mpe.h"
#include "comm.h"
#include "mpeg_hw.h"
#include "player_rom.h"
#ifdef LIBRETRO
#include "AriesAudioDma.h"
#include "AriesSubPicture.h"
#endif
#include "BduBitstream.h"
#ifdef LIBRETRO
#include "SamsungSpb.h"
extern SamsungSpb samsungSpb;
#endif
#ifdef LIBRETRO
#include "video.h"
#endif
#include "NuonEnvironment.h"
#include "pe_loader.h"

extern NuonEnvironment nuonEnv;
extern uint32 vdgCLUT[];

#ifdef LOG_COMM
FILE *commLogFile;
#endif

static uint32 currentTransmitID = 0;
#ifdef LIBRETRO
void (*onMissingCommDevice)(uint32, uint32) = nullptr;
uint32 GetCommTransmitter() { return currentTransmitID; }
void RestoreCommTransmitter(uint32 id) { currentTransmitID = id & 3; }
#endif

struct BusRegister
{
  uint32 *value;
  uint32 latchedBits;
};

// Return only configuration registers whose access is modeled. Writes that
// request additional hardware actions must reach the unsupported-device path.
static BusRegister FindBusRegister(uint32 target, uint32 address, bool write, uint32 data)
{
  AriesBusConfig &bus = nuonEnv.busConfig;
  if(target == COMM_ID_MISC_IO)
  {
    switch(address)
    {
      case 0x00: // Accepted hardware timer prescale for the microsecond scheduler.
        if(write && data == 53) return {&bus.timerPrescale, 0xffu};
        break;
      case 0x202: case 0x212: // ctrlStat1/2 share clock and delivery configuration.
        if(!write || !(data & 0x18000000u))
          return {&bus.controllerClock, AriesBusConfig::ControllerClockMask};
        break;
      case 0x10: return {&nuonEnv.romCtrl, NuonEnvironment::RomCtrlMask};
      case 0x23: return {&bus.gpio, AriesBusConfig::GpioMask};
      case 0x30:
        if(write && (data & (1u << 5))) break; // External host interrupt pulse.
        return {&bus.system, AriesBusConfig::SystemMask};
      case 0x31: return {&bus.memory, AriesBusConfig::MemoryMask};
      case 0x32: return {&bus.sdram, AriesBusConfig::SdramLatchedMask};
    }
  }
  if(target == COMM_ID_SPB && address == 1)
    return {&bus.spbMasterControl, AriesBusConfig::SpbControlMask};
  if(target == COMM_ID_DEBUG && address == 0)
  {
    const uint32 actions = data & (0xffu & ~NuonEnvironment::DebugCtrlConfigMask);
    if (nuonEnv.executePlayerFlash && write && actions == NuonEnvironment::SystemReset)
      return {&nuonEnv.debugCtrl, NuonEnvironment::DebugCtrlConfigMask | NuonEnvironment::SystemReset};
    if(!write || actions == 0)
      return {&nuonEnv.debugCtrl, NuonEnvironment::DebugCtrlConfigMask};
  }
  if(target == COMM_ID_AUDIO && address == 0)
  {
    if(write && (bus.iecControl & AriesBusConfig::IecEnable) &&
       (data & AriesBusConfig::FramingReset) != AriesBusConfig::FramingReset)
      return {nullptr, 0}; // Releasing the framing counters starts the transmitter.
    return {&bus.serialAudio, AriesBusConfig::SerialAudioMask};
  }
  if(target == COMM_ID_AUDIO && address == 0x2c && !write && nuonEnv.executePlayerFlash)
    return {&bus.audioDmaControl, 0};
  if(target == COMM_ID_AUDIO && write)
  {
    if(address == 0x0c || address == 0x10)
      return {&bus.iecChannelStatus[(address - 0x0c) / 4], 0xffffffffu};
    // In slave mode capture advances only on external bit/word clocks.
    if(address == 0x204 && !(data & 0x80000000u))
      return {&bus.audioInput2Format, AriesBusConfig::ExternalInputFormatMask};
    // With CDI disabled it can be selected as the destination without
    // delivering bytes. Active streams and the power-on-only lock need a device.
    if(address == 0x208 && !(data & ~0xffu) &&
       (!(data & 4u) || AriesBusConfig::CdiDisabled(bus.cdiConfig)))
      return {&bus.audioInput2Route, 0xffu};
  }
  return {nullptr, 0};
}

#ifdef LIBRETRO
// The VDG sets the window and display mode. Field DMA supplies the source.
struct AriesScanout
{
  uint32 base, chromaBase, width, fieldLines, sourceY, firstLine, lineStep, layout, fetch;
  struct Window {
    uint32 left, right, top, bottom;
  } mainWindow, overlayWindow, subWindow;
  struct Stream {
    uint32 base, x, y, layout, phase, step;
  } subData, subCommands;
  uint32 subControl, subCount, subFirst, subEnd, subColor, subContrast;
  bool subEnabled;
  struct Overlay {
    uint32 base, layout, fetch, pairs, lines, sourceY, firstLine, lineStep;
    uint32 mode, control, length;
    bool enabled;
  } overlay;
  uint32 originX, originY; // Active picture origin from the last full-size VDG window.
  uint32 mode;
  bool videoEnabled, mainEnabled, fieldComplete;
};
static AriesScanout scanout = {};
using SubField = AriesSubField<VIDEO_WIDTH, VIDEO_HEIGHT_PAL / 2>;
static SubField subStorage[3]{};
static SubField *subFields[] = {&subStorage[0], &subStorage[1]};
static SubField *subStaging = &subStorage[2];
void ResetAriesScanout()
{
  scanout = {};
  for (auto *field : subFields) field->height = 0;
}

bool AriesSubPictureVisible()
{
  return nuonEnv.executePlayerFlash && scanout.videoEnabled && scanout.subEnabled &&
         (subFields[0]->height || subFields[1]->height);
}

void PaintAriesSubPicture(uint32 *frame)
{
  for (unsigned parity = 0; parity < 2; ++parity)
    subFields[parity]->Paint(frame, parity, vdgCLUT, VIDEO_HEIGHT);
}

static bool FetchSubPicture(const AriesScanout &v, bool commands)
{
  const auto &stream = commands ? v.subCommands : v.subData;
  const auto &w = v.subWindow;
  if (stream.layout != 0xf0040 || v.overlay.sourceY > 1) return false;
  // The preceding indexed-overlay fetch in the NIC11 list identifies the
  // physical field even when both sub-picture windows have the same coordinates.
  auto &current = subFields[v.overlay.sourceY];
  if (w.right <= w.left || w.bottom <= w.top) return true;
  const uint32 skip = (v.subControl >> (commands ? 9 : 4)) & 31;
  const uint32 rows = commands ? 1 : stream.y & 0xfff;
  if (!commands && (stream.phase || stream.step != 0x4000 || stream.y >> 12)) return false;
  const uint64 offset = uint64(stream.base) + (stream.x >> 12) * 4u;
  if (offset < MAIN_BUS_BASE || offset >= uint64(MAIN_BUS_BASE) + MAIN_BUS_SIZE) return false;
  uint64 length = uint64(stream.x & 0xfff) * 4 * rows;
  length = std::min(length, uint64(MAIN_BUS_BASE) + MAIN_BUS_SIZE - offset);
  if (skip > length) return false;
  const uint8 *src = nuonEnv.mainBusDRAM + (offset - MAIN_BUS_BASE) + skip;
  if (commands)
    return current->SetChanges(src, size_t(length - skip), v.subCount,
                            int(v.subFirst) - int(w.top), int(v.subEnd) - int(w.top));
  const int width = int(w.right - w.left + 3) / 4;
  // A truncated fetch must leave the last completely decoded field intact.
  auto &field = *subStaging;
  const unsigned end = AriesSubPictureEndLine(w.bottom, v.originY, VIDEO_HEIGHT);
  if (end <= w.top) {
    current->height = 0;
    return true;
  }
  if (!field.Decode(src, size_t(length - skip), width, int(end - w.top))) return false;
  field.left = (int(w.left) - int(v.originX)) / 4;
  field.top = int(w.top) - int(v.originY);
  field.bank = (v.subControl & 15) << 4;
  field.useAlpha = (v.subControl & 0x4000) != 0;
  field.normal = {uint16_t(v.subColor), uint16_t(v.subContrast)};
  std::swap(subStaging, current);
  return true;
}

static void UpdateAriesScanout()
{
  const auto &v = scanout;
  // Once the field list ends, leave its picture on screen as the next
  // field's registers arrive. An explicit VDG disable still blanks video.
  if((v.fieldComplete || v.mode == 16) && v.videoEnabled && v.mainEnabled) return;
  const uint32 stride = (v.layout & 0xfffu) * 8;
  // Linear, full-width packed Y/Cr/Cb/control, two interlaced fields.
  // NIC11 encodes each field's size separately; consecutive rows in RAM
  // belong to alternate fields. Present the two fields as one woven frame.
  // The player field-list generator selects two fetch configurations for
  // the same linear packed picture. Both use a physical stride in 8-pixel units.
  const bool packedField = ((v.layout & 0xfff000u) == 0x0f0000u && v.fetch == 0x22da07u) ||
                           ((v.layout & 0xfff000u) == 0x0f4000u && v.fetch == 0x20ea07u);
  const bool woven = packedField && stride == v.width && v.sourceY <= 1 &&
                     v.lineStep == 0x4000 && (v.firstLine == 0 || v.firstLine == 0x2000);
  // In the scaled packed-pixel field list the pitch is in four-pixel units.
  // The field phase is zero or half a step. Both fields sample the same
  // progressive pixmap, advancing by a 14-fractional-bit step per field line.
  const bool scaled = (v.layout & 0xfff000u) == 0x0f0000u && v.fetch == 0x129a07u &&
                      (v.layout & 0xfffu) * 4 == v.width && !v.sourceY && v.lineStep &&
                      (v.firstLine == 0 || v.firstLine == v.lineStep / 2);
  const uint32 height = scaled ? uint32((uint64(v.lineStep) * v.fieldLines + 0x3fffu) >> 14)
                               : v.fieldLines * 2;
  if(!v.videoEnabled || !v.mainEnabled || v.mode != 2 || !v.width || v.width > VIDEO_WIDTH ||
     (!woven && !scaled) || !v.fieldLines || v.fieldLines > VIDEO_HEIGHT / 2 ||
     !height || height > VIDEO_HEIGHT || v.base < MAIN_BUS_BASE ||
     v.base - MAIN_BUS_BASE > MAIN_BUS_SIZE - v.width * height * 4)
  {
    ShowPresentationMain(false);
    return;
  }
  SetPresentationPixmap(false, (v.width / 8 << 16) | (4u << 4), v.base, v.width, height);
}

// Mode 16 repeats chroma across both rows of each progressive 4:2:0
// sample. NIC11 requests one row at a time; the renderer samples the two
// live RAM planes at frame presentation instead of copying each DMA row.
static bool PresentAriesMpegLine(const AriesScanout &v)
{
  const auto &w = v.mainWindow;
  const uint32 pitch = (v.layout & 0xfffu) * 16;
  // Register B packs a count of pixel pairs and a crop origin in 8-pixel units.
  const uint32 width = (v.width & 0x3fffu) * 2;
  const uint32 sourceX = ((v.width >> 14) & 15u) * 8;
  const uint32 fieldFetch = v.fetch & ~0x400u;
  const bool fullRate = v.lineStep == 0x4001 &&
                        (fieldFetch == 0x22196du || (fieldFetch & ~0x40u) == 0x129905u);
  // The scaled field list varies the fetch phase by source row and field.
  // Source format, pitch and window are common across those line requests.
  const uint32 fetchFormat = v.fetch & 0xfffb0fu;
  // For the linear MPEG layout the display presenter samples the programmed
  // planes directly, as the PE does in Fast. Field and filter phases affect
  // individual fetches, not the plane addresses, pitch or output window.
  // The field list changes bits 19 and 14 while displaying the same
  // progressive picture. The linear pitch remains the low ten bits.
  const bool planar = (v.layout & 0xf7bc00u) == 0x070000u;
  const bool scaled = v.lineStep && (planar || fetchFormat == 0x22090du || fetchFormat == 0x128905u);
  if (v.mode != 16 || !v.videoEnabled || !v.mainEnabled || !width || width > VIDEO_WIDTH ||
      (v.width >> 18) || pitch > VIDEO_WIDTH || sourceX + width > pitch || v.fieldLines != 1 || (!fullRate && !scaled)) return false;
  if (w.bottom <= w.top || w.right <= w.left) return true;
  const uint32 destWidth = (w.right - w.left) / 4;
  const uint32 destHeight = (w.bottom - w.top) * 2;
  if (!destWidth || destWidth > VIDEO_WIDTH * 2 || destHeight > VIDEO_HEIGHT) return false;
  // The field scaler uses a 14-bit fractional step. Both fields sample
  // the same progressive source, including when the window is reduced.
  uint32 height = uint32((uint64(destHeight) * v.lineStep + 0x2000u) >> 14);
  if (auto* cd=SamsungDriveCd(); cd && cd->codedWidth && pitch==cd->codedWidth)
    height=cd->codedHeight;
  if (!height || height > VIDEO_HEIGHT_PAL || v.base < MAIN_BUS_BASE || v.chromaBase < MAIN_BUS_BASE ||
      v.base - MAIN_BUS_BASE > MAIN_BUS_SIZE - pitch * height ||
      v.chromaBase - MAIN_BUS_BASE > MAIN_BUS_SIZE - pitch * ((height + 1) / 2)) return false;
  const int left = (int(w.left) - int(v.originX)) / 4;
  const int top = (int(w.top) - int(v.originY)) * 2;
  SetPresentationPixmap(false, (pitch / 8) << 16, v.base + sourceX, width, height, v.chromaBase + sourceX,
                        left, top, destWidth, destHeight);
  return true;
}

static void UpdateAriesOverlay()
{
  const auto &v = scanout;
  const auto &o = v.overlay;
  const auto &w = v.overlayWindow;
  const auto &main = v.mainWindow;
  // Mode 9, with pixel doubling off: DMA transfers two indices per unit.
  const uint32 width = o.pairs * 2;
  const uint32 height = o.lines * 2;
  // The overlay begins one VDG tick later than main for pixel alignment.
  const bool aligned = w.left == main.left + 1 && w.right == main.right + 1 &&
                       w.top == main.top && w.bottom == main.bottom;
  if (v.videoEnabled && o.enabled && o.mode == 9 && v.fieldComplete &&
      (w.bottom <= w.top || w.right <= w.left || main.bottom <= main.top || main.right <= main.left))
    return; // Hold the last completed field through vertical blanking.
  // A full-screen indexed menu can frame a smaller MPEG picture. Its
  // window and source dimensions are independent of the movie window.
  const bool fullOverlay = w.left == v.originX + 1 && width == VIDEO_WIDTH &&
                           w.right == w.left + width * 4 && height == VIDEO_HEIGHT;
  const bool coversMain = aligned && (v.mode == 16 ? width == v.width * 2
                                                    : width == v.width && o.lines == v.fieldLines);
  const bool positioned = coversMain || (v.mode == 16 && fullOverlay);
  if (!v.videoEnabled || !o.enabled || o.mode != 9 || (o.control & 0x100u) ||
      !width || width > VIDEO_WIDTH || !height || height > VIDEO_HEIGHT ||
      !positioned || o.length != width * 4 || w.right - w.left != width * 4 ||
      w.bottom - w.top != o.lines || (o.layout & 0xfff000u) != 0x0f0000u ||
      (o.layout & 0xfffu) * 16 != width || o.fetch != 0x209987u ||
      o.sourceY > 1 || (o.firstLine != 0 && o.firstLine != 0x2000) || o.lineStep != 0x4000 ||
      o.base < MAIN_BUS_BASE || o.base - MAIN_BUS_BASE > MAIN_BUS_SIZE - width * height)
  {
    ShowPresentationOverlay(false);
    return;
  }
  SetPresentationPixmap(true, ((width / 8) << 16) | (3u << 4), o.base, width, height);
}

static bool ApplyDisplayDmaPacket(const uint32 (&words)[4])
{
  AriesScanout next = scanout;
  bool mpegLine = false;
  bool overlayFetch = false;
  bool subDataFetch = false, subControlFetch = false;
  for(uint32 word : words)
  {
    const uint32 data = word & 0x00ffffffu;
    switch(word >> 24)
    {
      case 0x00: next.base = data << 7; break;
      case 0x02: next.chromaBase = data << 7; break;
      case 0x52:
        if(data != 0x100u) return false;
        mpegLine = true;
        break;
      case 0x08: next.layout = data; break;
      case 0x09:
        next.fetch = data;
        next.fieldComplete = false;
        break;
      case 0x0a:
        // The firmware packs the source row above the 12-bit line count.
        // For interlaced scanout rows 0 and 1 address the two fields of
        // the same woven framebuffer.
        next.fieldLines = data & 0xfffu;
        next.sourceY = data >> 12;
        break;
      case 0x0b: next.width = data; break;
      case 0x0c: next.firstLine = data; break;
      case 0x0d: next.lineStep = data; break;
      case 0x10: next.overlay.base = data << 7; break;
      case 0x18: next.overlay.layout = data; break;
      case 0x19: next.overlay.fetch = data; overlayFetch = true; break;
      case 0x1a: next.overlay.lines = data & 0xfff; next.overlay.sourceY = data >> 12; break;
      case 0x1b: next.overlay.pairs = data; break;
      case 0x1c: next.overlay.firstLine = data; break;
      case 0x1d: next.overlay.lineStep = data; break;
      case 0x20: next.subData.base = data << 7; break;
      case 0x28: next.subData.layout = data; break;
      case 0x29: if (data != 0x1801) return false; subDataFetch = true; break;
      case 0x2a: next.subData.y = data; break;
      case 0x2b: next.subData.x = data; break;
      case 0x2c: next.subData.phase = data; break;
      case 0x2d: next.subData.step = data; break;
      case 0x30: next.subCommands.base = data << 7; break;
      case 0x38: next.subCommands.layout = data; break;
      case 0x39: if (data != 0x1801) return false; subControlFetch = true; break;
      case 0x3a: if (data) return false; break;
      case 0x3b: next.subCommands.x = data; break;
      case 0x50: if(data) return false; break;
      case 0x58:
        // The control FIFO finishes independently of the complete field.
        if (data == 8) break;
        if(data != 0x0fu) return false;
        next.fieldComplete = true;
        break;
      default: return false;
    }
  }
  if (mpegLine && !PresentAriesMpegLine(next))
  {
    extern void libretro_log_info(const char *);
    char text[320];
    snprintf(text, sizeof(text),
             "Aries main DMA: mode=%u video=%u main=%u planes=%08x,%08x pairs=%u row=%u lines=%u phase=%x step=%x layout=%06x fetch=%06x window=%u,%u,%u,%u",
             next.mode, unsigned(next.videoEnabled), unsigned(next.mainEnabled), next.base, next.chromaBase,
             next.width, next.sourceY, next.fieldLines, next.firstLine, next.lineStep, next.layout, next.fetch,
             next.mainWindow.left, next.mainWindow.right, next.mainWindow.top, next.mainWindow.bottom);
    libretro_log_info(text);
    return false;
  }
  if (subDataFetch && subControlFetch) return false;
  if (subDataFetch && !FetchSubPicture(next, false)) return false;
  if (subControlFetch && !FetchSubPicture(next, true)) return false;
  scanout = next;
  UpdateAriesScanout();
  if (overlayFetch) UpdateAriesOverlay();
  return true;
}

static void ApplyVideoControlPacket(const uint32 (&words)[4])
{
  // The packed form can update four VDG registers in a single packet.
  if ((words[0] >> 30) == 1) {
    for (uint32 word : words) {
      const uint32 reg = (word >> 24) & 63;
      if (reg == 0x0a || reg == 0x0c || reg == 0x23 || reg == 0x24)
        WriteAriesRasterTiming(reg, word & 0x00ffffffu);
    }
  } else {
    switch (words[0]) {
      case 0x80000088u: WriteAriesRasterTiming(0x0a, words[1]); break;
      case 0x80000090u: WriteAriesRasterTiming(0x0c, words[1]); break;
      case 0x80000128u: WriteAriesRasterTiming(0x23, words[1]); break;
      case 0x8000012cu: WriteAriesRasterTiming(0x24, words[1]); break;
    }
  }
  auto &o = scanout.overlay;
  auto &main = scanout.mainWindow;
  auto &over = scanout.overlayWindow;
  auto geometry = [&](uint32 reg, uint32 value) {
    switch (reg) {
      case 0x0d: main.left = value; break;
      case 0x0e: main.right = value; break;
      case 0x0f: over.left = value; break;
      case 0x10: over.right = value; break;
      case 0x13: main.top = value; break;
      case 0x14: main.bottom = value; break;
      case 0x15: over.top = value; break;
      case 0x16: over.bottom = value; break;
      case 0x2e: scanout.subControl = value; break;
      case 0x2f: scanout.subWindow.left = value; break;
      case 0x30: scanout.subWindow.right = value; break;
      case 0x31: scanout.subWindow.top = value; break;
      case 0x32: scanout.subWindow.bottom = value; break;
      case 0x33: scanout.subCount = value & 15; break;
      case 0x34: scanout.subFirst = value; break;
      case 0x35: scanout.subEnd = value; break;
      case 0x36: scanout.subColor = value; break;
      case 0x37: scanout.subContrast = value; break;
      case 0x2b: o.control = value; break;
      case 0x2c: o.length = value; break;
      default: return false;
    }
    return true;
  };
  if (words[0] == 0x80000000u) {
    scanout.mode = words[1] & 31;
    scanout.videoEnabled = (words[1] & 0x100u) != 0;
    scanout.mainEnabled = (words[1] & 0x80u) != 0;
    scanout.subEnabled = (words[1] & (1u << 24)) != 0;
    o.enabled = (words[1] & 0x8000u) != 0;
    o.mode = (words[1] >> 16) & 31;
  } else if ((words[0] >> 30) == 1) {
    bool changed = false;
    for (uint32 word : words) {
      const uint32 reg = (word >> 24) & 63;
      if (reg == 0) {
        scanout.videoEnabled = (word & 16) != 0;
      } else if (reg == 1) {
        scanout.mode = word & 31;
        scanout.mainEnabled = (word & 0x80u) != 0;
        scanout.subEnabled = (word & (1u << 23)) != 0;
        o.enabled = (word & 0x8000u) != 0;
        o.mode = (word >> 8) & 31;
      } else if (!geometry(reg, word & 0xffffffu)) continue;
      changed = true;
    }
    if (!changed) return;
  } else if (words[0] >> 31) {
    const uint32 addr = words[0] & 0x7fffffffu;
    uint32 reg;
    if (addr >= 0x94 && addr <= 0xa0 && !(addr & 3)) reg = 0x0d + (addr - 0x94) / 4;
    else if (addr >= 0xac && addr <= 0xb8 && !(addr & 3)) reg = 0x13 + (addr - 0xac) / 4;
    else if (addr >= 0x300 && addr <= 0x314 && !(addr & 3)) reg = 0x2e + (addr - 0x300) / 4;
    else if (addr >= 0x328 && addr <= 0x334 && !(addr & 3)) reg = 0x34 + (addr - 0x328) / 4;
    else if (addr == 0x150) reg = 0x2b;
    else if (addr == 0x160) reg = 0x2c;
    else return;
    uint32 value = words[1];
    if (reg == 0x36 || reg == 0x37) {
      // Mode 1 supplies four byte lanes. Mode 2 compresses them to nibbles.
      value = (value & 15) | ((value >> 4) & 0xf0) |
              ((value >> 8) & 0xf00) | ((value >> 12) & 0xf000);
    }
    geometry(reg, value);
  } else return;
  // The generator temporarily closes its windows during vertical blanking.
  // Present the last completed field until the next overlay fetch or disable.
  // Only a complete full-size axis defines an origin. Closed windows
  // during blanking and the smaller preview leave that reference intact.
  if (main.right == main.left + VIDEO_WIDTH * 4) scanout.originX = main.left;
  if (main.bottom == main.top + VIDEO_HEIGHT / 2) scanout.originY = main.top;
  if (o.fetch) UpdateAriesOverlay();
  UpdateAriesScanout();
}
#endif

// One communication packet carries four independent DMA register operations.
// Decode all four before committing, so an unsupported packet remains pending
// without partially applying the words preceding the unsupported operation.
static bool DecodeMainDmaPacket(const uint32 (&words)[4], MainDmaConfig &next, bool &readControl, uint32 &reply)
{
  for(uint32 word : words)
  {
    const uint32 data = word & 0x00ffffffu;
    switch(word >> 24)
    {
      case 0x50: // DREG_NOP
        if(data != 0) return false;
        break;
      case 0x60: // DREG_DMA0
        if(data & ~MainDmaConfig::BootControlBits) return false;
        next.control = data;
        break;
      case 0xe0: // DREG_DMA0 read: one response scalar per packet.
        if(data || readControl) return false;
        reply = next.control;
        readControl = true;
        break;
      case 0x61: // DREG_MEM0: chip configuration and memory timings
        next.memory = data;
        break;
      case 0x68: // DREG_REFRESH: automatic refresh configuration
        next.refresh = data;
        break;
      case 0x69: // DREG_DIRECT: drive or release the SDRAM command lines
      {
        if(data == 0) break;
        // The firmware drives the command, leaves two NOPs for timing, then
        // releases the lines. Precharge and refresh preserve RAM contents.
        if(!(data & 0x800000u) || (data & ~0x83ffffu)) return false;
        const uint32 operation = data & 0x38000u;
        if(operation == 0x28000u) // MODE REGISTER SET
          next.mode[(data >> 14) & 1u] = data & 0x3fffu;
        else if(operation != 0x30000u && operation != 0x38000u)
          return false;
        break;
      }
      case 0x6a: // DREG_INIT
        // NIC11 ends its SDRAM setup with a zero write. The preceding direct
        // commands have completed synchronously, so the bus can accept it.
        if(data != 0) return false;
        break;
      default:
        return false;
    }
  }
  return true;
}

void DoCommBusController(void)
{

  bool bLocked = false;
  bool bPending = false;

  if(!(nuonEnv.mpe[currentTransmitID].commctl & COMM_LOCKED_BIT))
  {
    for(uint32 i = 0; i < 4; i++)
    {
      const uint32 idx = (currentTransmitID + i) & 0x03U;
      if(nuonEnv.mpe[idx].commctl & COMM_XMIT_BUFFER_FULL_BIT)
      {
        currentTransmitID = idx;
        bPending = true;
        break;
      }
    }
  }
  else
  {
    bLocked = true;
    bPending = (nuonEnv.mpe[currentTransmitID].commctl & COMM_XMIT_BUFFER_FULL_BIT);
  }

  if(!bPending)
    return;

  const uint32 target = nuonEnv.mpe[currentTransmitID].commctl & COMM_TARGET_ID_BITS;

#ifdef LIBRETRO
  if(onMissingCommDevice)
  {
    static const bool tracePackets = getenv("NUANCE_PERF_EVENTS") != nullptr;
    if(tracePackets)
    {
      extern void libretro_log_info(const char *);
      const MPE &sender = nuonEnv.mpe[currentTransmitID];
      char line[160];
      snprintf(line, sizeof(line), "N501 bus MPE%u PC=%08x target=%02x packet=%08x %08x %08x %08x txStatus=%02x",
               currentTransmitID, sender.pcexec, target, sender.commxmit[0], sender.commxmit[1],
               sender.commxmit[2], sender.commxmit[3], sender.comminfo & 0xffu);
      libretro_log_info(line);
    }
  }
#endif

  // Logical targets 00-3F are MPEs (OEM Rev. 26, pp. 161-163).
  // If the player addresses an unassigned ID there is no receiver. Use
  // the same transmit failure/retry path as a disabled receive buffer.
  if(target < 4 || (nuonEnv.executePlayerFlash && target < 0x40))
  {
    if(target < 4 && !(nuonEnv.mpe[target].commctl & COMM_DISABLED_BITS))
    {
      nuonEnv.mpe[currentTransmitID].commctl &= ~(COMM_XMIT_BUFFER_FULL_BIT);
      nuonEnv.mpe[target].commrecv[0] = nuonEnv.mpe[currentTransmitID].commxmit[0];
      nuonEnv.mpe[target].commrecv[1] = nuonEnv.mpe[currentTransmitID].commxmit[1];
      nuonEnv.mpe[target].commrecv[2] = nuonEnv.mpe[currentTransmitID].commxmit[2];
      nuonEnv.mpe[target].commrecv[3] = nuonEnv.mpe[currentTransmitID].commxmit[3];
      nuonEnv.mpe[target].comminfo &= 0xFFU;
      nuonEnv.mpe[target].comminfo |= (nuonEnv.mpe[currentTransmitID].comminfo << 16);
      nuonEnv.mpe[target].commctl &= ~(COMM_SOURCE_ID_BITS);
      nuonEnv.mpe[target].commctl |= (COMM_RECV_BUFFER_FULL_BIT | (currentTransmitID << 16));

      nuonEnv.mpe[currentTransmitID].TriggerInterrupt(INT_COMMXMIT);
      nuonEnv.mpe[target].TriggerInterrupt(INT_COMMRECV);
      nuonEnv.pendingCommRequests--;

#ifdef LOG_COMM
      fprintf(commLogFile,"Comm packet sent: MPE%ld->MPE%ld, packet contents = {$%lx,$%lx,$%lx,$%lx, comminfo = $%lx\n",
        currentTransmitID,
        target,
        nuonEnv.mpe[currentTransmitID].commxmit[0],
        nuonEnv.mpe[currentTransmitID].commxmit[1],
        nuonEnv.mpe[currentTransmitID].commxmit[2],
        nuonEnv.mpe[currentTransmitID].commxmit[3],
        nuonEnv.mpe[currentTransmitID].comminfo);
      fflush(commLogFile);
#endif
    }
    else
    {
      //xmit failed
      if(nuonEnv.mpe[currentTransmitID].commctl & COMM_XMIT_RETRY_BIT)
      {
#ifdef LOG_COMM
        fprintf(commLogFile,"Comm packet failed: MPE%ld->MPE%ld, will retry\n",currentTransmitID,target);
#endif
      }
      else
      {
        //No Retry

        //Set Transmit Failed bit
        nuonEnv.mpe[currentTransmitID].commctl |= COMM_XMIT_FAILED_BIT;
        //Clear Transmit Buffer full bit
        nuonEnv.mpe[currentTransmitID].commctl &= ~(COMM_XMIT_BUFFER_FULL_BIT);
        nuonEnv.pendingCommRequests--;

#ifdef LOG_COMM
        fprintf(commLogFile,"Comm packet failed: MPE%ld->MPE%ld, no retry\n",currentTransmitID,target);
#endif
      }
    }
  }
  else
  {
    MPE &sender = nuonEnv.mpe[currentTransmitID];
    if (!nuonEnv.executePlayerFlash && PE_CommDevice(currentTransmitID, target, sender.commxmit))
    {
      sender.commctl &= ~COMM_XMIT_BUFFER_FULL_BIT;
      sender.TriggerInterrupt(INT_COMMXMIT);
      --nuonEnv.pendingCommRequests;
      if (!bLocked) currentTransmitID = (currentTransmitID + 1) & 3u;
      return;
    }
    const uint32 command = sender.commxmit[0];
    // CDI configuration and SPB select the operation in the TX status byte.
    const uint32 tag = sender.comminfo & 0xffu;
    const bool cdiConfig = target == COMM_ID_CDI && (tag == 0x80 || tag == 0x90);
    const bool spb = target == COMM_ID_SPB;
    const bool write = cdiConfig ? tag == 0x90 :
                       spb ? !(tag & 0x80) : (command & 0x80000000u) != 0;
    const uint32 address = spb ? sender.comminfo & 0x7fu : command & 0xffffu;
    uint32 data = cdiConfig ? command : sender.commxmit[spb ? 3 : 1];
    BusRegister reg = FindBusRegister(target, address, write, data);
    if(target == COMM_ID_AUDIO && nuonEnv.executePlayerFlash && write && address == 8)
    {
      auto &bus = nuonEnv.busConfig;
      const bool held = (bus.serialAudio & AriesBusConfig::FramingReset) == AriesBusConfig::FramingReset;
      if(!(data & ~AriesBusConfig::IecControlMask) && (!(data & AriesBusConfig::IecEnable) || held ||
          (data == AriesBusConfig::IecEnable && AriesBusConfig::N501AudioClockSupported(bus.serialAudio))))
      {
        // bCntRst is a strobe for the next data pair or DMA transfer. A
        // subsequent zero write cannot cancel it before that transfer.
        data |= bus.iecControl & AriesBusConfig::IecBlockReset;
        reg = {&bus.iecControl, AriesBusConfig::IecControlMask};
      }
    }
    if(target == COMM_ID_MISC_IO && write && (address == 0x28 || address == 0x29))
    {
      // Each nibble holds two clear/set pairs. Set wins on simultaneous strobes.
      uint32 &pins = nuonEnv.busConfig.gpioOutputs[address - 0x28];
      const uint32 clear = (data & 0x11111111u) | ((data >> 1) & 0x22222222u);
      const uint32 set = ((data >> 1) & 0x11111111u) | ((data >> 2) & 0x22222222u);
      data = (pins & ~clear) | set;
      reg = {&pins, 0x33333333u};
    }
    if(cdiConfig && (!write || AriesBusConfig::SupportedCdiConfig(data)))
      reg = {&nuonEnv.busConfig.cdiConfig, 0x7fffffffu};
    // CDI info 0xa0 selects register I/O. CtrlReg bit 0 holds the CSS
    // subunit in reset; it does not reset or enable the stream interface.
    const bool cdiIo = target == COMM_ID_CDI && tag == 0xa0;
    const uint32 cdiAddress = command & 0x7fffffffu;
    const bool cdiControl = cdiIo && cdiAddress == 4;
#ifdef LIBRETRO
    const auto &cdi = nuonEnv.busConfig;
    const unsigned cdiReceiver = (cdi.cdiConfig >> 5) & 0x7fu;
    // A command result is independent of the sector receiver enable (bit 1).
    const bool getIntermediateMaster = cdiIo && write && cdiAddress == 3 &&
        data == AriesBusConfig::CdiGetIntermediateMaster && nuonEnv.executePlayerFlash &&
        (cdi.cdiCssControl & ~0x10u) == 0 && (cdi.cdiConfig & 0x8000001du) == 4 &&
        cdiReceiver < 4 && SamsungDvdHasModeledLeadIn();
    if(getIntermediateMaster && cdi.pendingCdiReceiver != AriesBusConfig::NoCdiReceiver)
    {
      if(!bLocked) currentTransmitID = (currentTransmitID + 1) & 3u;
      return;
    }
#else
    constexpr bool getIntermediateMaster = false;
#endif
    if(cdiIo && cdiAddress == 3)
    {
      auto &bus = nuonEnv.busConfig;
      // rdSector arms the input filter. There is no RX packet until the
      // external drive clocks a matching sector into the CDI.
      if(!write || data == AriesBusConfig::CdiHalt || getIntermediateMaster ||
         (data == AriesBusConfig::CdiReadSector && !(bus.cdiCssControl & 1u) &&
          !AriesBusConfig::CdiDisabled(bus.cdiConfig)))
        reg = {&bus.cdiCommand, 0x0fu};
    }
    if(cdiIo && cdiAddress == 0)
      reg = {&nuonEnv.busConfig.cdiSectorId, 0x00ffffffu};
    if(cdiIo && cdiAddress == 8)
    {
      // CSS soft reset clears PostFilter, including while reset remains asserted.
      if(write && (nuonEnv.busConfig.cdiCssControl & 1u)) data = 0;
      reg = {&nuonEnv.busConfig.cdiPostFilter, 7u};
    }
    if(cdiControl && (!write || AriesBusConfig::SupportedCssControl(data)))
      reg = {&nuonEnv.busConfig.cdiCssControl, 0xffu};
    MainDmaConfig nextDma;
    bool readDmaControl = false;
    uint32 dmaControlReply = 0;
    bool dmaConfigPacket = false;
    if(target == COMM_ID_MAIN_DMA)
    {
      nextDma = nuonEnv.busConfig.mainDma;
      dmaConfigPacket = DecodeMainDmaPacket(sender.commxmit, nextDma, readDmaControl, dmaControlReply);
    }
    const bool dmaReply = dmaConfigPacket && readDmaControl;
    const bool mainDmaAccepted = target == COMM_ID_MAIN_DMA && (dmaConfigPacket
#ifdef LIBRETRO
        || (nuonEnv.executePlayerFlash && ApplyDisplayDmaPacket(sender.commxmit))
#endif
        );
    (void)mainDmaAccepted; // Unsupported-device reporting is provided by the frontend.
#ifdef LIBRETRO
    extern bool WriteAriesTimer0(uint32 reload);
    bool timerWrite = false;
    uint32 timerValue = data;
    if(nuonEnv.executePlayerFlash && target == COMM_ID_MISC_IO && address <= 1)
    {
      reg = {nullptr, 0};
      if(AccessAriesTimer0(address, write, timerValue))
      {
        if(write) timerWrite = true;
        else reg = {&timerValue, 0};
      }
    }
    else if(target == COMM_ID_MISC_IO && write && address == 1 && nuonEnv.busConfig.timerPrescale == 53)
      timerWrite = WriteAriesTimer0(data);
    // vinCtrl uses the high byte of payload word zero to select the register.
    const bool videoInputOff = target == 0x42 && command == 0;
    const bool spbCommand = nuonEnv.executePlayerFlash && spb && address == 0;
    if(nuonEnv.executePlayerFlash && target == COMM_ID_MISC_IO && write &&
       (address == 0x210 || address == 0x211))
    {
      nuonEnv.busConfig.controller2Command = address == 0x210;
      reg = {&nuonEnv.busConfig.controller2Tx, 0xffffffffu};
    }
    const bool controllerStart = nuonEnv.executePlayerFlash && target == COMM_ID_MISC_IO &&
                                 write && address == 0x200 && StartAriesControllers(data);
    uint32 controllerStatus = 0;
    if(nuonEnv.executePlayerFlash && target == COMM_ID_MISC_IO && !write &&
       (address == 0x202 || address == 0x212))
    {
      controllerStatus = nuonEnv.busConfig.controllerClock | AriesControllerStatus();
      reg = {&controllerStatus, 0};
    }
    bool spbWrite = false;
    if(spbCommand && !(nuonEnv.busConfig.spbMasterControl & (1u << 31)))
    {
      if(write) spbWrite = samsungSpb.Transfer(sender.commxmit);
      else if(samsungSpb.completed || samsungSpb.eeprom.present) reg = {&samsungSpb.command[0], 0};
    }
    bool audioWrite = false;
    if(nuonEnv.executePlayerFlash && target == COMM_ID_AUDIO)
    {
      if(write && (address == 0x28 || address == 0x2c || (address == 0 && ((nuonEnv.busConfig.audioDmaControl & 1) ||
             (nuonEnv.busConfig.iecControl == AriesBusConfig::IecEnable && AriesBusConfig::N501AudioClockSupported(data)))) ||
           (AriesAudioDma::IsSampleRegister(address) && (nuonEnv.busConfig.audioDmaControl & 1))))
      {
        reg = {nullptr, 0};
        audioWrite = WriteAriesAudioDma(address, data);
      }
      else if(!write && address == 0x30)
      {
        timerValue = ReadAriesAudioPointer();
        reg = {&timerValue, 0};
      }
    }
    // Soft reset clears both halves of the CDI key input (OEM 26, p. 315).
    // Rewriting zero to the implemented bits completes on TX alone.
    const bool clearCdiKeyInput = target == COMM_ID_CDI && tag == 0xa0 &&
                                  AriesBusConfig::SupportedCssReset(nuonEnv.busConfig.cdiCssControl) &&
                                  ((command == 0x80000001u && !(data & 0x00ffffffu)) ||
                                   (command == 0x80000002u && !(data & 0x0000ffffu)));
    const bool hostPacket = nuonEnv.executePlayerFlash && target == COMM_ID_EXTERNAL_HOST;
    if(onMissingCommDevice && !hostPacket && !clearCdiKeyInput && !controllerStart && !spbWrite && !audioWrite && !timerWrite && !videoInputOff && !mainDmaAccepted && !reg.value && target != COMM_ID_VDG && target != COMM_ID_BDU)
    {
      // With the IEC958 transmitter disabled no digital samples are emitted.
      // Audio DMA mode changes outside the existing IRQ support need a device.
      const bool idleIec = !nuonEnv.executePlayerFlash && address == 8 && !(data & 0xc0000000u);
      // During idle initialization the guest clears the direct sample words.
      // Writing zero leaves each holding register at zero and produces no
      // audible sample. The DMA and empty-buffer IRQ paths remain separate.
      const bool sampleWord = AriesAudioDma::IsSampleRegister(address);
      const bool silentSample = nuonEnv.executePlayerFlash && sampleWord && !data &&
                                !(nuonEnv.busConfig.iecControl & (AriesBusConfig::IecEnable | AriesBusConfig::IecBlockReset));
      const bool channelMode = !nuonEnv.executePlayerFlash && address == 0x2c &&
          !((data ^ nuonEnv.nuonAudioChannelMode) & ~(ENABLE_WRAP_INT | ENABLE_HALF_INT));
      // ain1Data (write only): dataDelay=63 disables capture; ainEna=0
      // leaves the bit/word clocks as inputs. Complete the transmit without
      // issuing a receive packet or changing the independent output channel.
      // Other format bits are dormant and are replaced by the next full write.
      const bool idleInput = address == 0x104 && ((data >> 24) & 0x3fu) == 63 &&
                              !(data & (1u << 31));
      // ain1Clock is write-only. With internClk clear, the clock pins are
      // external inputs regardless of aoutTiming or the divider fields.
      // No internal clock runs and there is no read response.
      const bool externalInputClock = (address == 0x100 || address == 0x200) && !(data & (1u << 31));
      if(target != COMM_ID_AUDIO || !write || !(idleIec || silentSample || channelMode || idleInput || externalInputClock))
      {
        onMissingCommDevice(currentTransmitID, target);
        return;
      }
    }
#endif
    // A read needs a free receive slot. Preserve an unread packet and use
    // the same retry/failure convention as an MPE-to-MPE transfer.
    if(((dmaReply || (reg.value && !write)) && (sender.commctl & COMM_DISABLED_BITS)) ||
       (nuonEnv.executePlayerFlash && target == COMM_ID_EXTERNAL_HOST && nuonEnv.busConfig.hostReceive.full))
    {
      if(!(sender.commctl & COMM_XMIT_RETRY_BIT))
      {
        sender.commctl = (sender.commctl & ~COMM_XMIT_BUFFER_FULL_BIT) | COMM_XMIT_FAILED_BIT;
        --nuonEnv.pendingCommRequests;
      }
      if(!bLocked)
        currentTransmitID = (currentTransmitID + 1) & 3u;
      return;
    }
    // Complete the outgoing packet before delivering any read response.
    nuonEnv.mpe[currentTransmitID].commctl &= (~COMM_XMIT_BUFFER_FULL_BIT);
    nuonEnv.mpe[currentTransmitID].TriggerInterrupt(INT_COMMXMIT);

    if(dmaConfigPacket)
      nuonEnv.busConfig.mainDma = nextDma;
    if(dmaReply || (reg.value && !write))
    {
      if(dmaReply)
      {
        // NIC11 reads the response vector and saves its first scalar.
        sender.commrecv[0] = dmaControlReply;
        sender.commrecv[1] = sender.commrecv[2] = sender.commrecv[3] = 0;
      }
#ifdef LIBRETRO
      else if(spbCommand)
      {
        std::copy_n(samsungSpb.command.begin(), 4, sender.commrecv);
        static const bool traceSpb = getenv("NUANCE_PERF_EVENTS") != nullptr;
        if(traceSpb)
        {
          extern void libretro_log_info(const char *);
          char line[128];
          snprintf(line, sizeof(line), "N501 SPB readback MPE%u: %08x %08x %08x %08x",
                   currentTransmitID, sender.commrecv[0], sender.commrecv[1], sender.commrecv[2], sender.commrecv[3]);
          libretro_log_info(line);
        }
      }
#endif
      else if(cdiIo || cdiConfig)
      {
        sender.commrecv[0] = *reg.value;
        sender.commrecv[1] = sender.commrecv[2] = sender.commrecv[3] = 0;
      }
      else
      {
        sender.commrecv[0] = (spb || target == COMM_ID_DEBUG) ? 0 : address << 16;
        sender.commrecv[1] = spb ? 0 : *reg.value;
        sender.commrecv[2] = 0;
        sender.commrecv[3] = spb ? *reg.value : 0;
      }
      sender.comminfo = (sender.comminfo & 0xffu) | ((cdiIo || cdiConfig) ? 0x80u << 16 : 0);
      sender.commctl = (sender.commctl & ~COMM_SOURCE_ID_BITS) |
                       (target << 16) | COMM_RECV_BUFFER_FULL_BIT;
      sender.TriggerInterrupt(INT_COMMRECV);
    }
    else if(reg.value)
    {
      *reg.value = data & reg.latchedBits;
#ifdef LIBRETRO
      if(spb && address == 1 && (data & (1u << 31)))
      {
        samsungSpb.eeprom.pending.reset();
        samsungSpb.encoderNext.reset();
      }
#endif
      if(cdiControl && (data & 1u)) nuonEnv.busConfig.cdiPostFilter = 0;
      if((cdiControl || cdiConfig) && (data & 1u))
      {
        nuonEnv.busConfig.cdiCommand = AriesBusConfig::CdiHalt;
        nuonEnv.busConfig.pendingCdiReceiver = AriesBusConfig::NoCdiReceiver;
      }
#ifdef LIBRETRO
      if(cdiIo && cdiAddress == 3 && data == AriesBusConfig::CdiReadSector)
        ++nuonEnv.busConfig.cdiReadGeneration;
      if(getIntermediateMaster) nuonEnv.busConfig.pendingCdiReceiver = cdiReceiver;
#endif
    }
    else if (nuonEnv.executePlayerFlash && target == COMM_ID_EXTERNAL_HOST)
    {
      auto &host = nuonEnv.busConfig.hostReceive;
      std::copy_n(sender.commxmit, 4, host.data);
      host.source = currentTransmitID;
      host.full = true;
      host.interruptPending = true;
    }
    else if (target < 64) // target is a MPE? (on future HW)
    {
        // Ballistic triggers this case on the title screen
#ifdef LOG_COMM
        fprintf(commLogFile,"Comm invalid MPE target: MPE%ld->MPE%ld\n",currentTransmitID,target);
#endif
    }
    else if(target == COMM_ID_AUDIO
#ifdef LIBRETRO
            && !audioWrite
#endif
            )
    {
      //audio target
      uint32 cmdValue = nuonEnv.mpe[currentTransmitID].commxmit[0];
      switch(cmdValue >> 31)
      {
        case 0:
          break;
        case 1:
          cmdValue &= 0x7FFFFFFF;
          if(cmdValue == 0x2C)
          {
            //write channel mode register: update NuonEnviroment variable only for now
            //!! TODO modify SetChannelMode to recreate the sound buffer only if the new
            //channel mode buffer size differs from the previous value.
            assert((nuonEnv.mpe[currentTransmitID].commxmit[1] & ~(ENABLE_WRAP_INT | ENABLE_HALF_INT | ENABLE_SAMP_INT)) == (nuonEnv.nuonAudioChannelMode & ~(ENABLE_WRAP_INT | ENABLE_HALF_INT | ENABLE_SAMP_INT))); // for now we only support a change in these three flags
            nuonEnv.nuonAudioChannelMode = nuonEnv.mpe[currentTransmitID].commxmit[1];
          }
          break;
      }
    }
    else if(target == COMM_ID_BDU)
    {
#ifdef LIBRETRO
      if (UseBiosBitstream())
        BduReceivePacket(nuonEnv.mpe[currentTransmitID].commxmit);
      else
#endif
        MpegHW_CommBDU(currentTransmitID, nuonEnv.mpe[currentTransmitID].commxmit);
    }
    else if(target == COMM_ID_VDG)
    {
#ifdef LIBRETRO
      if(nuonEnv.executePlayerFlash) ApplyVideoControlPacket(sender.commxmit);
#endif
      //vdg target
      uint32 cmdValue = nuonEnv.mpe[currentTransmitID].commxmit[0];
      switch(cmdValue >> 31)
      {
        case 0:
          break;
        case 1:
          cmdValue &= 0x7FFFFFFF;
          if((cmdValue >= 0x200) && (cmdValue < 0x300))
          {
            //write VDG clut entry
            vdgCLUT[cmdValue - 0x200] = SwapBytes(nuonEnv.mpe[currentTransmitID].commxmit[1]);
          }
          break;
      }
    }

    nuonEnv.pendingCommRequests--;
  }

  if(!bLocked)
  {
    currentTransmitID = ((currentTransmitID + 1) & 0x03U);
  }
}
