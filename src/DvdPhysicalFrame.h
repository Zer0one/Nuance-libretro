#pragma once

#include "DiscSource.h"
#include <array>

// ECMA-267 sections 16 and 26.5. Model a 120 mm single-layer or opposite-track-path DVD-ROM.
// Disk-specific manufacturing and optional provider fields are blank.
struct DvdPhysicalFrame {
  static constexpr uint32_t ControlStart = 0x02f200;
  static constexpr uint32_t DataStart = 0x030000;
  static constexpr uint64_t SingleLayerSectors = 2295104;
  // Logical images carry user sectors only. For DVD-9, place the layer
  // break near the midpoint on an ECC block boundary.
  struct Layout {
    uint32_t layer0Count = 0;
    uint32_t layer1Count = 0;

    explicit Layout(uint64_t size)
    {
      const uint64_t count = size / 2048;
      if (!count || size % 2048 || count > 4171712) return;
      layer0Count = count <= SingleLayerSectors ? uint32_t(count) : uint32_t((count + 31) / 32 * 16);
      layer1Count = uint32_t(count) - layer0Count;
    }

    uint32_t Layer1Start() const { return (DataStart + layer0Count - 1) ^ 0xffffffu; }
    uint32_t End() const { return layer1Count ? Layer1Start() + layer1Count : DataStart + layer0Count; }

    bool Contains(uint32_t psn) const
    {
      return layer0Count && ((psn >= ControlStart && psn < DataStart + layer0Count) ||
             (layer1Count && psn >= Layer1Start() && psn < End()));
    }

    uint32_t Next(uint32_t psn) const
    {
      if (layer1Count && psn == DataStart + layer0Count - 1) return Layer1Start();
      return psn + 1;
    }
  };

  std::array<uint8_t, 2064> bytes{};

  bool Load(DiscSource &disc, uint32_t sector, uint64_t size)
  {
    const Layout layout(size);
    if (!layout.Contains(sector)) return false;
    const bool layer1 = layout.layer1Count && sector >= layout.Layer1Start();
    bytes.fill(0);
    bytes[0] = (layout.layer1Count ? 0x20 : 0) | (sector < DataStart ? 4 : 0) | (layer1 ? 1 : 0);
    Write24(1, sector);
    // Two Reed-Solomon ID check bytes, generators 1 and alpha in GF(256).
    for (unsigned i = 0; i < 4; ++i) {
      const uint8_t feedback = bytes[i] ^ bytes[4];
      const uint8_t doubled = uint8_t((feedback << 1) ^ ((feedback & 0x80) ? 0x1d : 0));
      bytes[4] = bytes[5] ^ doubled ^ feedback;
      bytes[5] = doubled;
    }
    if (sector >= DataStart) {
      bool eof = false;
      const uint32_t lba = layer1 ? layout.layer0Count + (sector - layout.Layer1Start()) : sector - DataStart;
      if (disc.readAt(uint64_t(lba) * 2048, bytes.data() + 12, 2048, eof) != 2048) return false;
    } else if (sector < 0x02fe00 && (sector % 16) == 0) {
      // The first sector of each control-data block repeats the same PFI.
      bytes[12] = 1; // DVD-ROM version 1
      bytes[13] = 2; // 120 mm, 10.08 Mbit/s
      bytes[14] = layout.layer1Count ? 0x31 : 1; // Embossed layers, OTP for DVD-9
      bytes[15] = layout.layer1Count ? 0x10 : 0; // Recording density
      Write24(12 + 5, DataStart);
      Write24(12 + 9, layout.End() - 1);
      if (layout.layer1Count) Write24(12 + 13, DataStart + layout.layer0Count - 1);
    }
    uint32_t edc = 0;
    for (unsigned i = 0; i < 2060; ++i) {
      edc ^= uint32_t(bytes[i]) << 24;
      for (unsigned bit = 0; bit < 8; ++bit)
        edc = (edc << 1) ^ ((edc >> 31) ? 0x80000011u : 0u);
    }
    bytes[2060] = uint8_t(edc >> 24);
    Write24(2061, edc);
    return true;
  }

private:
  void Write24(unsigned offset, uint32_t value)
  {
    bytes[offset] = uint8_t(value >> 16);
    bytes[offset + 1] = uint8_t(value >> 8);
    bytes[offset + 2] = uint8_t(value);
  }
};
