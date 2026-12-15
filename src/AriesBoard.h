#pragma once

// Aries system devices and the Samsung DVD-N501 board around them: timer 0,
// raster compare, main audio DMA, controller bus, the Sally dual SIO with the
// front panel and the MIC2 DVD/CD drive, the SPB and the CDI master result.
// The host supplies files, user notices and input as plain values.

#include "basetypes.h"
#include "AriesAudioDma.h"
#include "AriesControllerBus.h"
#include "AriesRasterTimer.h"
#include "AriesTimer0.h"
#include "SamsungDvdDrive.h"
#include "SamsungFrontPanel.h"
#include "SamsungSpb.h"

#include <cstdint>
#include <string>
#include <vector>

// Devices the machine scheduler advances.
extern AriesAudioDma playerAudio;
extern AriesControllerBus playerControllers;
extern AriesRasterTimer playerRaster;
extern AriesTimer0 hardwareTimer0;
extern SamsungDvdDrive playerDrive;
extern SamsungSpb samsungSpb;

void AdvanceAriesTimer0(uint64 cycle);
void AdvancePlayerRaster(uint64 cycle);
void DeliverCdiMasterResult();
void AdvanceDvdInput(uint64 cycle);

// Supplied by the host: its log (printf format, the line carries its own
// newline) and, through SetSamsungBoardNotice, a notice shown to the user.
void log_printf(const char *fmt, ...);
void SetSamsungBoardNotice(void (*notice)(const char *text));

// Reads nuance/dvd-n501_xaa_ver1.2.nic5 from the system directory, if any.
void LoadSamsungSettings(const char *systemDir);

// A board reset is three steps: BeginSamsungBoardReset, the host recreating
// the guest (NuonEnvironment::Init without the mini BIOS, keeping external
// RAM for a chip reset), then FinishSamsungBoardReset. A chip reset keeps the
// drive, its medium and the front panel. Returns the debug configuration
// FinishSamsungBoardReset restores after a chip reset.
uint32 BeginSamsungBoardReset(bool chipReset, const std::string &contentPath, const std::vector<uint8> &flash);
void FinishSamsungBoardReset(bool chipReset, uint32 debugConfig);
void ClearSamsungMedia();

// Disc tray and medium, for the host's disc control.
bool SamsungPlayerHasMedia();
bool SamsungTraySetEjectState(bool open);
bool SamsungTrayReportedOpen();
unsigned SamsungDiskIndex();
bool SamsungSetDiskIndex(unsigned index);

// Once per frame while the player firmware runs: tray command and remote
// number keys (bit n = digit n held).
void PollPlayerRemote(unsigned pressedDigits);
AriesControllerBus::Input &AriesControllerInput(unsigned port);

unsigned AriesAudioRate();
unsigned DrainAriesAudio(int16_t *dst, unsigned maximum);
// The front panel once the firmware has initialized it.
const SamsungFrontPanel *SamsungFrontPanelState();
