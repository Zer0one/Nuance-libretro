// Host check of the display DMA register decode (src/AriesDisplayDma.h) against register sets the
// DVD-N501 firmware programs. Build and run from the repository's root:
//   c++ -std=c++17 -Isrc tools/test_aries_display_dma.cpp -o /tmp/test_aries_display_dma && /tmp/test_aries_display_dma
#include "AriesDisplayDma.h"
#include <cstdio>

using Kind = AriesDisplaySource::Kind;

struct Case
{
  const char* name;
  uint32_t mode;
  AriesDisplayDma dma; // base, chroma, layout, fetch, lines, columns, phase, step
  Kind kind;
  uint32_t pixelType, base, pitch, width, height, rowSkip, filterTaps;
};

static const Case cases[] = {
  { "player screen, woven, pitch in 32 bytes", 2, { 0x401BA800, 0, 0x0F005A, 0x22DA07, 0x10F0, 720, 0x2000, 0x4000 }, Kind::Pixmap, 4, 0x401BA800, 720, 720, 480, 2, 1 },
  { "player screen, woven, two-tap filter", 2, { 0x401BA800, 0, 0x0F405A, 0x20EA07, 0x00F0, 720, 0, 0x4000 }, Kind::Pixmap, 4, 0x401BA800, 720, 720, 480, 2, 2 },
  { "progressive pixmap, scaled", 2, { 0x40100000, 0, 0x0F0058, 0x129A07, 0x00F0, 352, 0, 0x2000 }, Kind::Pixmap, 4, 0x40100000, 352, 352, 120, 1, 1 },
  { "VLM-2, 180 x 120 of a 360 pixel pitch", 2, { 0x4069DA00, 0, 0x0F405A, 0x10AA07, 0x00F0, 180, 0x1000, 0x2000 }, Kind::Pixmap, 4, 0x4069DA00, 360, 180, 120, 1, 2 },
  { "VLM-2, from column 16 and row 8", 2, { 0x4069DA00, 0, 0x0F405A, 0x10AA07, 0x80F0, 0x100B4, 0x1000, 0x2000 }, Kind::Pixmap, 4, 0x4069DA00 + 8 * 1440 + 64, 360, 180, 120, 1, 2 },
  { "menu overlay, 8-bit CLUT, woven", 9, { 0x40200000, 0, 0x0F002D, 0x209987, 0x10F0, 360, 0x2000, 0x4000 }, Kind::Pixmap, 3, 0x40200000, 720, 720, 480, 2, 1 },
  { "second of three 16-bit maps, woven", 1, { 0x40200000, 0, 0x0F002D, 0x209D07, 0x10F0, 360, 0, 0x4000 }, Kind::Pixmap, 2, 0x40200000 + 480 * 360 * 2, 360, 360, 480, 2, 1 },
  { "MPEG planes, shown by the presentation code", 16, { 0x40300000, 0x40354600, 0x0F002D, 0x22196D, 1, 360, 0, 0x4001 }, Kind::Unsupported, 0, 0, 0, 0, 0, 0, 0 },
  { "subpicture byte stream", 2, { 0x40300000, 0, 0x0F0040, 0x1801, 0x00F0, 64, 0, 0x4000 }, Kind::Unsupported, 0, 0, 0, 0, 0, 0, 0 },
  { "32-bit pixels in the 16-bit mode", 1, { 0x401BA800, 0, 0x0F005A, 0x22DA07, 0x00F0, 720, 0, 0x4000 }, Kind::Unsupported, 4, 0, 0, 0, 0, 0, 0 },
  { "nothing programmed", 2, {}, Kind::None, 0, 0, 0, 0, 0, 0, 0 },
};

int main()
{
  int failed = 0;
  for(const Case& c : cases)
  {
    const AriesDisplaySource s = DecodeAriesDisplay(c.mode, c.dma);
    const bool shown = c.kind == Kind::Pixmap;
    const bool ok = s.kind == c.kind && (!shown || (s.pixelType == c.pixelType && s.base == c.base && s.pitch == c.pitch &&
      s.width == c.width && s.height == c.height && s.rowSkip == c.rowSkip && s.filterTaps == c.filterTaps));
    printf("%s: %s\n", ok ? "ok" : "FAILED", c.name);
    if(!ok)
    {
      printf("  kind %u type %u base %08x pitch %u width %u height %u skip %u taps %u\n", unsigned(s.kind), s.pixelType, s.base, s.pitch, s.width, s.height, s.rowSkip, s.filterTaps);
      failed++;
    }
  }
  const auto area = [&](const char* name, AriesDisplayWindow w, uint32_t lines, int32_t left, int32_t top, uint32_t width, uint32_t height) {
    const AriesDisplayArea a = AriesWindowArea(w, lines, 0x21F, 0x17, 720, 480);
    const bool ok = a.left == left && a.top == top && a.width == width && a.height == height;
    printf("%s: window, %s\n", ok ? "ok" : "FAILED", name);
    failed += !ok;
  };
  area("whole display", { 0x21F, 0x21F + 2880, 0x17, 0x17 + 240 }, 240, 0, 0, 720, 480);
  area("479 lines of 640 columns (Iron Soldier 3)", { 703, 703 + 2560, 0x17, 0x17 + 240 }, 239, 40, 0, 640, 480);
  area("whole width of a PAL display", { 0x237, 0x237 + 2880, 0x17, 0x17 + 240 }, 240, 0, 0, 720, 480);
  area("360 x 240 at 180, 120", { 0x21F + 720, 0x21F + 2160, 0x17 + 60, 0x17 + 180 }, 120, 180, 120, 360, 240);
  area("closed", { 0, 0, 0, 0 }, 240, 0, 0, 720, 480);
  return failed != 0;
}
