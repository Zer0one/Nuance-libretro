#pragma once

#include "DvdPhysicalFrame.h"
#include "CdMedium.h"
#include "DiscSpeed.h"
#include "MachineEvent.h"
#include <limits>
#include <array>
#include <optional>

// The disc drive: the medium, the tray, the pickup's position and the stream of sectors it passes
// to the CDI or to audio input 2 at 1x on the machine clock, or at the Disc Drive Speed
// (DiscSpeed.h). The drive does not know who commands it: the Samsung DVD-N501's MIC2 drive
// controller in LLE firmware emulation, the HAL model in HLE, or the HAL model under a program on
// the Nuance BIOS (Doom's CD, a presentation engine's clips).
struct DiscDrive
{
  // The HAL model commands the drive and the CDI: HLE firmware emulation with a disc image, or a
  // program on the Nuance BIOS
  bool halModel = false;
  // The medium is a program's (the Nuance BIOS, no player): its CD, or the clips its presentation
  // engine plays
  bool programDisc = false;
  // The HAL's DRIVECONFIGURECDI mode: 1 audio CD, 2 data CD, anything else DVD
  uint32_t halCdiMode = 0;
  std::shared_ptr<DiscSource> disc;
  std::shared_ptr<CdMedium> cd;
  bool trayOpen = false;
  uint64_t mediaSince = 0;
  unsigned sectorsRead = 0;
  bool readFailed = false;
  std::optional<uint32_t> requestedSector;

  static constexpr uint64_t Never = std::numeric_limits<uint64_t>::max();
  // DVD at 1x; reading the medium's lead-in is not data and stays at 1x
  static constexpr uint64_t CyclesPerSector = DvdCyclesPerSector;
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
    nextPacket = DvdPhysicalFrame::Layout(mediumSize).Contains(sector) ? cycle + DiscDataCycles(CyclesPerSector) : Never;
    MachineEventAt(nextPacket);
  }
  void Advance()
  {
    lastPosition = sector;
    sector = DvdPhysicalFrame::Layout(mediumSize).Next(sector);
  }
  std::optional<uint32_t> lastPosition;

  // All but the medium and the frame on its way, which the caller gives back
  void TransferState(StateIO &io)
  {
    io.fields(halModel, programDisc, halCdiMode, trayOpen, mediaSince, sectorsRead, readFailed);
    io.optional(requestedSector);
    io.fields(nextPacket, mediumSize, sector, offset, continuing, readGeneration);
    io.optional(lastPosition);
    if (offset >= frame.bytes.size() || offset % 16) io.reject();
  }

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
    if (!mediumSize) mediumSize = disc->byteSize();
    const DvdPhysicalFrame::Layout layout(mediumSize);
    const uint32_t psn = (uint32_t(args[1]) << 16) | (uint32_t(args[2]) << 8) | args[3];
    // MIC2 sends the layer separately from the CDI's 24-bit sector number.
    // Accept the layer-one form only for an address on that layer.
    const bool layerOne = args[0] == 1 && layout.layer1Count &&
                          psn >= layout.Layer1Start() && psn < layout.End();
    requestedSector = layerOne ? psn : (uint32_t(args[0]) << 24) | psn;
    sector = *requestedSector;
    offset = 0;
    continuing = false;
    nextPacket = cycle + DiscDataCycles(CyclesPerSector);
    MachineEventAt(nextPacket);
  }

  // CD: play from an absolute sector address (MSF, sector number + 150); the first data comes
  // 1/30 s later (at once with Immediate). Stop or pause ends the stream.
  void PlayCd(uint32_t address, uint64_t cycle)
  {
    if (trayOpen || !cd) return;
    // On a data track the pickup lands before the target and the sector ahead of it comes first:
    // the player's sector reader finds a sector's sync only in a stream it already reads
    const auto* track = cd->At(address);
    sector = (track && !track->audio && address > track->first) ? address - 1 : address;
    cd->Seek(sector);
    offset = 0;
    nextPacket = cycle + DiscSeekCycles(CdSeekCycles);
    MachineEventAt(nextPacket);
  }
  void StopCd()
  {
    if (cd && !trayOpen) nextPacket = Never;
  }

  // The Nuance BIOS's MediaRead with Disc Access Mode Emulated Drive: the cycle at which the first
  // of a run of sectors has passed the pickup, and the cycles for each one after it. The waits are
  // RequestSector's (a DVD: one sector time, then the sector) and PlayCd's (a CD: the seek, then
  // the sector). That BIOS has no CDI driver on an MPE: it takes whole sectors, not packets.
  struct SectorRun { uint64_t first, period; };
  static SectorRun ReadSectors(bool cdMedium, uint64_t cycle)
  {
    const uint64_t period = DiscDataCycles(cdMedium ? CdDataCyclesPerSector : CyclesPerSector);
    return {cycle + (cdMedium ? DiscSeekCycles(CdSeekCycles) : period) + period, period};
  }

  // Layer zero in the DVD data zone starts at physical sector 0x030000.
  // Samples are available at nominal DVD 1x speed on the 54 MHz Aries clock.
  // The host reads only the samples due when MIC2 status is requested.
  std::array<uint8_t, 5> Status(uint64_t cycle)
  {
    // Port 0x01 bit 1 is active low at the open limit. The MIC2 status
    // formatter reports it in bit 6 and clears the disc-ready and class bits.
    if (trayOpen) return {0x40, 0, 0, 0, 0};
    if (cd) {
      // NIC11 HAL 0x8076d66c tests the CD bit, then the data-disc bit.
      return {0x04, uint8_t(cd->IsVideo() ? 0xc3 : 0x83), 0, 0, 0};
    }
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
    // No disc: the recognition is over and found no type. The NIC11 HAL reads the packet at
    // $8076D5E0 (byte 1 bit 7, then byte 0 bit 3 and byte 1 bit 1) and reports disc type -2, "No
    // Disc". Byte 0 bit 3 is a recognition still under way: the HAL waits 19 s and asks again.
    // How long the drive looks for a disc is not known, so it answers at once.
    if (!disc || readFailed) return {0x00, 0x80, 0, 0, 0};
    uint32_t position = lastPosition.value_or(sectorsRead == required ? 0x030000 + sectorsRead - 1 : 0);
    return {0x04, 0x82, uint8_t(position >> 16), uint8_t(position >> 8), uint8_t(position)};
  }
};

// Nuance BIOS: Disc Access Mode, the core option ([DiscAccessMode] in nuance.cfg for the app): how the
// Nuance BIOS's MediaRead gets a file's blocks. Direct (Nuance), the default: from the host's file or
// the disc image, each request on its own. Emulated Drive: by sector from the disc, one request after
// another, with this drive's waits. No effect with the Samsung DVD-N501's own BIOS (LLE).
extern std::atomic<bool> discAccessEmulatedDrive;

// The drive, and its delivery to the CDI, which the machine scheduler advances.
extern DiscDrive discDrive;
// Delivers the CDI's result of a "get intermediate master" command to the MPE that is waiting.
void DeliverCdiMasterResult();
// Passes the drive's next packet to the CDI's receiver when it is due and the CDI takes it.
void AdvanceDiscInput(uint64_t cycle);
// The drive has reported a position on a DVD's lead-in or data zone.
bool DiscDriveHasModeledLeadIn();
// The CDI model takes the guest's packets and the drive delivers: the player firmware runs (LLE or
// HLE), or a program on the Nuance BIOS has put its disc in the drive.
bool DiscDriveCdiModelled();

// For the HAL model of HLE firmware emulation and of the Nuance BIOS: the drive and CDI calls of the
// XAA v1.2 HAL, with the writes the HAL makes. DRIVESEEKPHYSICAL ($6318, at $8076D7A0): unless flags
// bit 12 is set it resets the CDI and, with flags bit 0, sets it to pass the sectors from `sector`
// on to MPE `receiver` (flags bit 1: CSS descrambling, else DescrOff); then it asks the drive for
// the sector on `layer` (MIC2 command 05).
void HalDriveSeekPhysical(uint32_t layer, uint32_t sector, uint32_t flags, uint32_t receiver);
// DRIVECONFIGURECDI ($6340, at $8076DC7E): the mode (1 audio CD, 2 data CD, else DVD) and with it
// audio input 2 ($8076D2C0, $8076D338, $8076D3B4): an audio CD's samples go to MPE1, a data CD's
// sectors through the CDI, a DVD takes no samples.
void HalDriveConfigureCdi(uint32_t mode);
// The CDI soft reset of the HAL ($807708AE), with the configuration of the DRIVECONFIGURECDI mode
// ($6388 at $8076E036 is this alone)
void HalDriveResetCdi();
// DRIVESEEKABSOLUTE ($6320, at $8076D94E): a CD plays from an absolute address (sector number +
// 150). The HAL resets the CDI ($807708AE) and with flags bit 0 sets it to pass the data to MPE
// `receiver` ($8077095C). -3 unless DRIVECONFIGURECDI chose a CD mode.
int32_t HalDriveSeekAbsolute(uint32_t address, uint32_t flags, uint32_t receiver);

// A program's CD in the drive (the Nuance BIOS, no player), as a saved state keeps it
struct ProgramCdState
{
  bool playing = false;
  CdMedium::Cursor cursor{};
  uint64_t nextPacket = 0;
};
// The drive takes a program's CD (an image of 2048 byte sectors)
void MountProgramCd(std::shared_ptr<CdMedium> cd);
bool ProgramCdMounted();
// A program's disc (CD or clips) leaves the drive, with the HAL's CDI mode; the player's stays
void EjectProgramDisc();
ProgramCdState CaptureProgramCd();
// The drive with the program's CD `cd` (already at state.cursor), or without the program's CD if
// `cd` is null; the HAL's DRIVECONFIGURECDI mode with it
void RestoreProgramCd(std::shared_ptr<CdMedium> cd, const ProgramCdState &state, uint32_t halCdiMode);
