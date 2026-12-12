#pragma once

#include "DvdPhysicalFrame.h"
#include <limits>
#include <array>
#include <optional>

struct SamsungDvdDrive
{
  std::shared_ptr<DiscSource> disc;
  bool trayOpen = false;
  uint64_t mediaSince = 0;
  unsigned sectorsRead = 0;
  bool readFailed = false;
  std::optional<uint32_t> requestedSector;

  static constexpr uint64_t Never = std::numeric_limits<uint64_t>::max();
  static constexpr uint64_t CyclesPerSector = 79861;
  uint64_t nextPacket = Never;
  uint64_t mediumSize = 0;
  DvdPhysicalFrame frame;
  uint32_t sector = 0;
  unsigned offset = 0;
  bool continuing = false;
  uint32_t readGeneration = 0;

  // Without a matching filter the sector still passes the optical pickup.
  void SkipSector(uint64_t cycle)
  {
    Advance();
    continuing = false;
    offset = 0;
    nextPacket = DvdPhysicalFrame::Layout(mediumSize).Contains(sector) ? cycle + CyclesPerSector : Never;
  }
  void Advance()
  {
    lastPosition = sector;
    sector = DvdPhysicalFrame::Layout(mediumSize).Next(sector);
  }
  std::optional<uint32_t> lastPosition;

  void SetTray(bool open, uint64_t cycle)
  {
    if (trayOpen == open) return;
    trayOpen = open;
    mediaSince = cycle;
    sectorsRead = 0;
    readFailed = false;
    requestedSector.reset();
    lastPosition.reset();
    nextPacket = Never;
    sector = offset = 0;
    continuing = false;
    mediumSize = 0;
  }

  // MIC2 command 05 accepts a big-endian physical address. It only queues
  // the operation. Current position changes on optical feedback.
  void RequestSector(const uint8_t *args, uint64_t cycle)
  {
    if (trayOpen || !disc || readFailed) return;
    requestedSector = (uint32_t(args[0]) << 24) | (uint32_t(args[1]) << 16) |
                      (uint32_t(args[2]) << 8) | args[3];
    sector = *requestedSector;
    offset = 0;
    continuing = false;
    if (!mediumSize) mediumSize = disc->byteSize();
    nextPacket = cycle + CyclesPerSector;
  }

  // Layer zero in the DVD data zone starts at physical sector 0x030000.
  // Samples are available at nominal DVD 1x speed on the 54 MHz Aries clock.
  // The host reads only the samples due when MIC2 status is requested.
  std::array<uint8_t, 5> Status(uint64_t cycle)
  {
    // Port 0x01 bit 1 is active low at the open limit. The MIC2 status
    // formatter reports it in bit 6 and clears the disc-ready and class bits.
    if (trayOpen) return {0x40, 0, 0, 0, 0};
    constexpr unsigned required = 3;
    while (disc && !readFailed && sectorsRead < required &&
           cycle >= mediaSince && cycle - mediaSince >= (sectorsRead + 1) * CyclesPerSector) {
      std::array<uint8_t, 2048> sector;
      bool eof = false;
      if (disc->readAt(uint64_t(sectorsRead) * sector.size(), sector.data(), sector.size(), eof) != sector.size())
        readFailed = true;
      else
        ++sectorsRead;
    }

    // MIC2 FD0496 publishes the newest of three consecutive samples.
    // These are the FD20A5/FD2160 status bits for the closed tray and the
    // ordinary layer-zero DVD profile. Later seeks are separate commands.
    if (!disc || readFailed) return {0x08, 0x80, 0, 0, 0};
    uint32_t position = lastPosition.value_or(sectorsRead == required ? 0x030000 + sectorsRead - 1 : 0);
    return {0x04, 0x82, uint8_t(position >> 16), uint8_t(position >> 8), uint8_t(position)};
  }
};
