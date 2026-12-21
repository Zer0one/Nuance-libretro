#pragma once

#include <cstdint>

// What a display channel of the Aries DMA controller ($47) fetches, decoded from the channel's
// registers. The video display generator ($41) says where the picture goes (AriesDisplayWindow).
// The register fields are those the DVD-N501 BIOS's VidConfig and its presentation engine write;
// docs/dvd-player.md has the table and what is not known. Nothing here depends on the emulator's
// state: both firmware paths and the host test use the same functions.

struct AriesDisplayDma
{
  uint32_t base;    // register 0, as a byte address (register value << 7)
  uint32_t chroma;  // register 2, likewise: the chroma plane of an MPEG picture
  uint32_t layout;  // register 8
  uint32_t fetch;   // register 9
  uint32_t lines;   // register $A
  uint32_t columns; // register $B
  uint32_t phase;   // register $C
  uint32_t step;    // register $D
};

struct AriesDisplaySource
{
  enum class Kind : uint8_t
  {
    None,        // the channel has no fetch programmed yet
    Unsupported, // a stream kind, pixel type or display mode combination that is not known
    Pixmap
  };
  Kind kind;
  uint32_t pixelType;    // NUON pixel type of the pixmap's colour map: 1, 2, 3 or 4
  uint32_t base;         // of the picture's first pixel shown
  uint32_t left;         // first column of the rows, already in base
  uint32_t pitch;        // pixels from one row of the picture to the next
  uint32_t width;        // pixels shown of each row
  uint32_t height;       // rows the two fields show
  uint32_t fieldLines;   // lines fetched for a field
  uint32_t rowSkip;      // rows for each step of 1: 1 progressive source, 2 woven fields
  uint32_t filterTaps;   // rows filtered for each line: 1, 2 or 4
  uint32_t step;         // rows for each line, in 1/ARIES_STEP_ONE
};

constexpr uint32_t ARIES_STEP_ONE = 0x4000;

// The VDG's display modes, the same for the main and the OSD channel
constexpr uint32_t ARIES_MODE_CLUT4 = 0;
constexpr uint32_t ARIES_MODE_16BIT = 1;
constexpr uint32_t ARIES_MODE_32BIT = 2;
constexpr uint32_t ARIES_MODE_CLUT8 = 9;

inline AriesDisplaySource DecodeAriesDisplay(const uint32_t mode, const AriesDisplayDma& dma)
{
  AriesDisplaySource s = {};
  if(!dma.fetch || !(dma.lines & 0xFFFU) || !(dma.columns & 0xFFFU) || !dma.step)
    return s;
  s.kind = AriesDisplaySource::Kind::Unsupported;

  const uint32_t stream = dma.fetch & 7U;
  const uint32_t type = (dma.fetch >> 7) & 0xFU;
  const bool doublePitch = (dma.fetch & 0x4000U) != 0;
  const bool expanded = (dma.fetch & 0x40000U) != 0; // 16-bit pixels fetched as 32-bit ones

  // Stream 7 is a pixmap. The film's MPEG planes (stream 5) are shown by the presentation code
  // (pe_loader.cpp), which reads them as each line is fetched.
  if(stream != 7)
    return s;
  uint32_t pitchUnit;  // pixels in 16 bytes
  uint32_t columnUnit; // pixels per unit of register $B
  uint32_t shownMode;
  // Types 5 and 6 are 2 and 4 with a Z map, which the display does not fetch; types 9, 10 and 11
  // are 2 with two more buffers and one Z map
  switch(type)
  {
    case 1: s.pixelType = 1; pitchUnit = 32; columnUnit = 4; shownMode = ARIES_MODE_CLUT4; break;
    case 3: s.pixelType = 3; pitchUnit = 16; columnUnit = 2; shownMode = ARIES_MODE_CLUT8; break;
    case 2:
    case 5:
    case 9:
    case 10:
    case 11: s.pixelType = 2; pitchUnit = 8; columnUnit = 1; shownMode = expanded ? ARIES_MODE_32BIT : ARIES_MODE_16BIT; break;
    case 4:
    case 6: s.pixelType = 4; pitchUnit = 4; columnUnit = 1; shownMode = ARIES_MODE_32BIT; break;
    default: return s;
  }
  if(shownMode != mode)
    return s;

  switch((dma.fetch >> 11) & 7U)
  {
    case 3: s.filterTaps = 1; break;
    case 1:
    case 5: s.filterTaps = 2; break;
    case 0:
    case 4: s.filterTaps = 4; break;
    default: return s;
  }

  s.rowSkip = (dma.fetch >> 20) & 7U;
  if(!s.rowSkip)
    return s;
  s.pitch = (dma.layout & 0xFFFU) * pitchUnit * (doublePitch ? 2U : 1U);
  s.width = (dma.columns & 0xFFFU) * columnUnit;
  s.left = (dma.columns >> 12) * columnUnit;
  if(s.left + s.width > s.pitch)
    return s;

  s.fieldLines = dma.lines & 0xFFFU;
  s.step = dma.step & ~1U; // bit 0 is a flag of MPEG fetches
  if(!s.step)
    return s;
  // The second field of a woven picture starts half a skip further on
  const uint32_t first = dma.lines >> 12;
  const uint32_t top = first - first % s.rowSkip;
  s.height = s.rowSkip * (uint32_t)(((uint64_t)s.step * s.fieldLines + ARIES_STEP_ONE - 1) / ARIES_STEP_ONE);
  s.kind = AriesDisplaySource::Kind::Pixmap;
  // Types 9, 10 and 11 are the first, second and third map of the buffer, as the MPEs' DMA writes them
  const uint32_t map = (type >= 9) ? type - 9 : 0;
  s.base = dma.base + ((map * s.height + top) * s.pitch + s.left) * 16 / pitchUnit;
  return s;
}

// A channel's window as the VDG has it: columns in quarter pixels, lines of a field, each end the
// one after the last. While the VDG has no window (its vertical blanking) it is empty.
struct AriesDisplayWindow
{
  uint32_t left, right, top, bottom;
};

struct AriesDisplayArea
{
  int32_t left, top;
  uint32_t width, height;
};

// The window in pixels of a displayWidth x displayHeight display whose first column and line are
// originX and originY. A window as large as the display is the whole of it: the origin of its
// columns depends on the television standard. No window, or one of other lines than the DMA
// controller fetches for it (registers on their way to another picture), gives the whole display.
// A picture of an odd number of lines has one line more in its window than the fetch has.
inline AriesDisplayArea AriesWindowArea(const AriesDisplayWindow& w, const uint32_t fieldLines, const uint32_t originX, const uint32_t originY,
                                        const uint32_t displayWidth, const uint32_t displayHeight)
{
  AriesDisplayArea area = { 0, 0, displayWidth, displayHeight };
  if(w.right <= w.left || w.bottom <= w.top || (w.bottom - w.top != fieldLines && w.bottom - w.top != fieldLines + 1) || !originX || !originY)
    return area;
  const uint32_t width = (w.right - w.left) / 4;
  const uint32_t height = (w.bottom - w.top) * 2;
  if(!width || width > displayWidth || height > displayHeight)
    return area;
  if(width != displayWidth)
  {
    area.left = ((int32_t)w.left - (int32_t)originX) / 4;
    area.width = width;
  }
  if(height != displayHeight)
  {
    area.top = ((int32_t)w.top - (int32_t)originY) * 2;
    area.height = height;
  }
  return area;
}
