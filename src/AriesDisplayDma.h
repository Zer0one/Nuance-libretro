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
    Pixmap,
    MpegPlanes   // 4:2:0, a luma plane and a plane of Cr,Cb pairs
  };
  Kind kind;
  uint32_t pixelType;    // NUON pixel type of the pixmap's colour map: 1, 2, 3 or 4
  uint32_t base, chroma; // of the picture's first pixel shown
  uint32_t left;         // first column of the rows, already in base and chroma
  uint32_t pitch;        // pixels from one row of the picture to the next
  uint32_t width;        // pixels shown of each row
  uint32_t height;       // rows the two fields show
  uint32_t fieldLines;   // lines fetched for a field
  uint32_t field;        // of a woven picture, the field fetched
  uint32_t rowSkip;      // rows for each step of 1: 1 progressive source, 2 woven fields
  uint32_t filterTaps;   // rows filtered for each line: 1, 2 or 4
  uint32_t phase, step;  // vertical position of the first line and step, in 1/ARIES_STEP_ONE
  bool woven() const { return rowSkip > 1; }
};

constexpr uint32_t ARIES_STEP_ONE = 0x4000;

// The VDG's display modes, the same for the main and the OSD channel
constexpr uint32_t ARIES_MODE_CLUT4 = 0;
constexpr uint32_t ARIES_MODE_16BIT = 1;
constexpr uint32_t ARIES_MODE_32BIT = 2;
constexpr uint32_t ARIES_MODE_CLUT8 = 9;
constexpr uint32_t ARIES_MODE_MPEG = 16;  // to 19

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

  uint32_t pitchUnit;  // pixels in 16 bytes
  uint32_t columnUnit; // pixels per unit of register $B
  uint32_t shownMode;
  if(stream == 5)
  {
    if(mode < ARIES_MODE_MPEG || mode > ARIES_MODE_MPEG + 3)
      return s;
    pitchUnit = 16;
    columnUnit = 2;
    shownMode = mode;
  }
  else if(stream == 7)
  {
    // Types 5 and 6 are 2 and 4 with a Z map, which the display does not fetch
    switch(type)
    {
      case 1: s.pixelType = 1; pitchUnit = 32; columnUnit = 4; shownMode = ARIES_MODE_CLUT4; break;
      case 3: s.pixelType = 3; pitchUnit = 16; columnUnit = 2; shownMode = ARIES_MODE_CLUT8; break;
      case 2:
      case 5: s.pixelType = 2; pitchUnit = 8; columnUnit = 1; shownMode = expanded ? ARIES_MODE_32BIT : ARIES_MODE_16BIT; break;
      case 4:
      case 6: s.pixelType = 4; pitchUnit = 4; columnUnit = 1; shownMode = ARIES_MODE_32BIT; break;
      default: return s;
    }
  }
  else
    return s;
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
  s.phase = dma.phase;
  s.step = dma.step & ~1U; // bit 0 is a flag of MPEG fetches
  if(!s.step)
    return s;
  // The second field of a woven picture starts half a skip further on
  const uint32_t first = dma.lines >> 12;
  s.field = (first % s.rowSkip) ? 1 : 0;
  const uint32_t top = first - first % s.rowSkip;
  s.height = s.rowSkip * (uint32_t)(((uint64_t)s.step * s.fieldLines + ARIES_STEP_ONE - 1) / ARIES_STEP_ONE);

  if(stream == 5)
  {
    s.kind = AriesDisplaySource::Kind::MpegPlanes;
    s.base = dma.base + top * s.pitch + s.left;
    s.chroma = dma.chroma + (top / 2) * s.pitch + s.left;
  }
  else
  {
    s.kind = AriesDisplaySource::Kind::Pixmap;
    s.base = dma.base + (top * s.pitch + s.left) * 16 / pitchUnit;
  }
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
inline AriesDisplayArea AriesWindowArea(const AriesDisplayWindow& w, const uint32_t fieldLines, const uint32_t originX, const uint32_t originY,
                                        const uint32_t displayWidth, const uint32_t displayHeight)
{
  AriesDisplayArea area = { 0, 0, displayWidth, displayHeight };
  if(w.right <= w.left || w.bottom <= w.top || w.bottom - w.top != fieldLines || !originX || !originY)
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
