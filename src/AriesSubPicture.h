#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

// A DVD can program a PAL subpicture while the player outputs NTSC. The VDG
// stops fetching rows at the end of the active output field.
inline unsigned AriesSubPictureEndLine(unsigned programmedEnd, unsigned origin, unsigned outputHeight)
{
  return (std::min)(programmedEnd, origin + outputHeight / 2);
}

// Aries VDG sub-picture. Each field has an independent byte-aligned DVD
// bitmap and may change its four-colour mapping on individual scan lines.
template<int Width, int Rows>
struct AriesSubField
{
  struct Mapping { uint16_t colors, contrast; };
  struct Change { uint16_t x; Mapping map; };
  struct Line { std::array<Change,8> change; unsigned count; };
  std::array<uint8_t, Width * Rows> pixels;
  std::array<Line, Rows> lines;
  int left, top, width, height;
  unsigned bank;
  bool useAlpha;
  Mapping normal;

  bool Decode(const uint8_t *src, size_t size, int w, int h)
  {
    height = 0;
    if (w <= 0 || w > Width || h <= 0 || h > Rows) return false;
    size_t nibble = 0;
    auto read = [&](unsigned &code) {
      if (nibble / 2 >= size) return false;
      unsigned byte = src[nibble / 2];
      code = (code << 4) | ((nibble++ & 1 ? byte : byte >> 4) & 15);
      return true;
    };
    for (int y=0; y<h; ++y) {
      lines[y].count = 0;
      for (int x=0; x<w;) {
        unsigned code = 0;
        if (!read(code)) return false;
        if (code < 4) {
          if (!read(code)) return false;
          if (code < 16) {
            if (!read(code)) return false;
            if (code < 64 && !read(code)) return false;
          }
        }
        int count = code >> 2;
        if (!count) count = w - x;
        if (count > w - x) return false;
        std::fill_n(pixels.data() + y * Width + x, count, uint8_t(code & 3));
        x += count;
      }
      nibble = (nibble + 1) & ~size_t(1);
    }
    width = w;
    height = h;
    return true;
  }

  bool SetChanges(const uint8_t *src, size_t size, unsigned count, int first, int end)
  {
    if (count > 8 || size < count * 6) return false;
    Line line{};
    line.count = count;
    auto word = [](const uint8_t *p) { return uint16_t(p[0] << 8 | p[1]); };
    for (unsigned i=0; i<count; ++i, src+=6)
      line.change[i] = {uint16_t(word(src) & 0x3ff), {word(src+2), word(src+4)}};
    for (int y=std::max(0, first); y<std::min(height, end); ++y) lines[y] = line;
    return true;
  }

  void Paint(uint32_t *frame, unsigned parity, const uint32_t *palette, int frameHeight = 2 * Rows) const
  {
    for (int y=0; y<height; ++y) {
      int screenY = (top + y) * 2 + int(parity);
      if (screenY < 0 || screenY >= frameHeight) continue;
      const auto &line = lines[y];
      Mapping map = normal;
      unsigned next = 0;
      for (int x=0; x<width; ++x) {
        int screenX = left + x;
        while (next < line.count && screenX >= line.change[next].x)
          map = line.change[next++].map;
        if (screenX < 0 || screenX >= Width) continue;
        unsigned shift = 4 * pixels[y * Width + x];
        uint32_t color = palette[bank | ((map.colors >> shift) & 15)];
        unsigned opacity = useAlpha ? 255 - (color >> 24) : 17 * ((map.contrast >> shift) & 15);
        if (!opacity) continue;
        auto &out = frame[screenY * Width + screenX];
        if (opacity == 255) { out = color; continue; }
        uint32_t result = 0;
        for (unsigned bit=0; bit<24; bit+=8)
          result |= (((((out >> bit) & 255) * (255-opacity) + ((color >> bit) & 255) * opacity + 127) / 255) << bit);
        out = result;
      }
    }
  }
};
