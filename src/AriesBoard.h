#pragma once

// Aries system devices and the Samsung DVD-N501 board around them: timer 0,
// raster compare, main audio DMA, controller bus, the Sally dual SIO with the
// front panel and the MIC2 drive controller, which commands the disc drive
// (DiscDrive.h), and the SPB.
// The host supplies files, user notices and input as plain values.

#include "basetypes.h"
#include "AriesAudioDma.h"
#include "AriesControllerBus.h"
#include "AriesRasterTimer.h"
#include "AriesTimer0.h"
#include "DiscDrive.h"
#include "SamsungFrontPanel.h"
#include "SamsungSpb.h"

#include <bitset>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// Devices the machine scheduler advances.
extern AriesAudioDma playerAudio;
extern AriesControllerBus playerControllers;
extern AriesRasterTimer playerRaster;
extern AriesTimer0 hardwareTimer0;
extern SamsungSpb samsungSpb;

void AdvanceAriesTimer0(uint64 cycle);
void AdvancePlayerRaster(uint64 cycle);
// The emulator's BIOS takes the video interrupt back when the player's PE goes (HLE)
void StopPlayerRaster();
// and the audio output from the board's audio DMA, and system timer 0
void StopPlayerAudio();
void StopPlayerTimer();

// Supplied by the host: a notice shown to the user. Diagnostic lines go to
// the engine log (EngineLog.h).
void SetSamsungBoardNotice(void (*notice)(const char *text));

// LoadSamsungEeprom with nuance/dvd-n501_xaa_ver1.2.nic5 in the system directory.
bool LoadSamsungSettings(const char *systemDir);
// The board's EEPROM: the player's settings file (N501PrepareSettingsFile), or without one the player
// EEPROM image (.nic5) at path, or without a valid one the HAL's factory settings (N501ReadSettings).
// True if a file was read. The image is never written.
bool LoadSamsungEeprom(const std::string &path);
// After an SPB transfer: the EEPROM pages the firmware wrote go to the player's settings file.
void StoreSamsungEeprom();

// Reads the 2 MB NIC11 flash image the board boots, which must be XAA v1.2.
enum class SamsungFlashRead { Ok, Missing, Invalid };
SamsungFlashRead ReadSamsungFlash(const std::string &path, std::vector<uint8> &image);

// A board reset is three steps: BeginSamsungBoardReset, the host recreating
// the guest (NuonEnvironment::Init without the mini BIOS, keeping external
// RAM for a chip reset), then FinishSamsungBoardReset. A chip reset keeps the
// drive, its medium and the front panel. Returns the debug configuration
// FinishSamsungBoardReset restores after a chip reset.
uint32 BeginSamsungBoardReset(bool chipReset, const std::string &contentPath, const std::vector<uint8> &flash);
void FinishSamsungBoardReset(bool chipReset, uint32 debugConfig);
void ClearSamsungMedia();
// The Samsung player's firmware runs: from reset on the board model (LLE) or on the Nuance BIOS (HLE)
bool PlayerFirmwareRunning();
// The player's firmware programs the Aries devices: from reset (LLE), or through its presentation
// engine on the Nuance BIOS (HLE). A program the player starts on the Nuance BIOS uses the BIOS's
// video and audio.
bool PlayerDrivesAriesDevices();

// Save states (LLE and HLE): the board with the drive, the tray and the remote, written or put in
// place. The media are the mounted ones: the slot's disc must be the same (SamsungMediumIdentity).
// After a rejected read the caller puts the state from before back.
class StateIO;
void TransferSamsungBoard(StateIO &io);
// The audio DMA of a slot just read stays within the main bus memory, with the registers in bus
bool PlayerAudioConsistent(const struct AriesBusConfig &bus);
// False without a disc; id tells the player's disc from another
bool SamsungMediumIdentity(uint32 &id);

// Disc tray and medium, for the host's disc control.
// The player's tray command: MIC2 command 07 or 08 in Full, TRAYOPEN or TRAYCLOSE in Fast. Closing
// loads the disc on the tray into the drive.
void SetPlayerTray(bool open);
// Fast: the HAL model has loaded the disc into the drive (PE_SetDiscImage).
void SamsungDriveMediaLoaded();
// LLE: the disc in the drive has a NUON program (PlayerDisc.h)
bool SamsungDiscHasProgram();
bool SamsungTraySetEjectState(bool open);
bool SamsungTrayReportedOpen();
// The host numbers its discs, and the empty tray too. The number of the one on the tray or, with the
// tray closed, in the drive.
unsigned SamsungDiscNumber();
// The path and number, in the host's list, of the disc the player started with
void SamsungSetDiscNumber(const std::string &path, unsigned number);
// Puts a disc on the open tray, or none with an empty path. False with the tray closed, or for a file
// that is not a disc.
bool SamsungSelectDisc(const std::string &path, unsigned number);
// Puts it in the drive at once, for a save state that belongs to another disc than the mounted one
bool SamsungMountDisc(const std::string &path, unsigned number);
// Changes with each disc put in the drive
unsigned SamsungMountCount();
// The disc before SamsungMountDisc, for a save state that is refused after it
class SamsungDiscKeeper {
public:
    SamsungDiscKeeper();
    ~SamsungDiscKeeper();
    void Keep();
    void PutBack();
private:
    struct Kept;
    std::unique_ptr<Kept> kept;
};
// SamsungMediumIdentity of a disc that is not mounted
bool SamsungDiscIdentity(const std::string &path, uint32 &id);

// The host's discs for the tray, the same in the core and the app: the content's disc or the discs of an
// .m3u (one per line, absolute or relative to the .m3u's folder, # comments), then those the host adds.
// The index past the last disc is the empty tray.
struct SamsungDiscList {
    std::vector<std::string> discs;
    // False for an .m3u without a disc
    bool Open(const std::string &content);
    unsigned Count() const { return unsigned(discs.size()); }
    // The disc on the tray or, with the tray closed, in the drive
    unsigned Index() const;
    std::string Path(unsigned index) const;
    // The file name without its extension, empty for the empty tray
    std::string Label(unsigned index) const;
    // Puts the disc on the open tray (SamsungSelectDisc); an index past the last one is the empty tray
    bool Select(unsigned index);
    // Appends a disc for the player; false for a file that is not one
    bool Add(const std::string &path);
};
bool IsDiscPlaylist(const std::string &path);

// Once per frame while the player firmware runs, in Fast or Full: the remote's
// keys held (bit n = key number n, as hal_n501.h numbers them) and, in Full,
// the tray command.
constexpr unsigned PLAYER_REMOTE_KEYS = 80;
void PollPlayerRemote(const std::bitset<PLAYER_REMOTE_KEYS> &pressed);
// The same from the host keys held, as Windows virtual-key codes (the standalone app's remote keys,
// hal_n501.cpp). The number row and the keypad give the digits. padButtons: what the first pad
// holds (joystick.h). An arrow key that also works its D-pad goes to the player as the D-pad only.
void PollPlayerRemoteKeys(const int *vkeys, unsigned count, uint16 padButtons);

// The player's POWER, remote key number 12 (the front panel's code 0x0b): 'O' on the keyboard, R3 on
// the RetroPad. Pressed with the player on, the firmware stops, stores its settings and waits for the
// front panel to cut its power. Once the settings are stored (no further write for half a second of
// machine time, ten seconds at most), or half a second after POWER without a store (a program that
// does not answer POWER, such as a NUON game), the player is off, in standby: black picture, silence, the front
// display dark, no other key. POWER in standby switches it on: the host starts the player again,
// as at power on (TakePlayerPowerOn).
constexpr unsigned PLAYER_POWER_KEY = 12;
// OPEN/CLOSE: 13 with the tray open, 14 with it closed
constexpr unsigned PLAYER_TRAY_KEY = 14;
enum class PlayerPower { On, SwitchingOff, Off };
PlayerPower PlayerPowerState();
bool PlayerSwitchedOff();
// At each start of the player (load, restart, power on)
void PlayerPowerOn();
// True once after POWER in standby: the host restarts the player.
bool TakePlayerPowerOn();
// Before the host closes the content while the player's firmware runs: POWER, then the player's fields
// (runField, false to stop) until the player is off, for at most maxSeconds of machine time and of
// host time. True if the firmware stored its settings.
bool SwitchPlayerOffBeforeClose(bool (*runField)(), double maxSeconds);
AriesControllerBus::Input &AriesControllerInput(unsigned port);

unsigned AriesAudioRate();
unsigned DrainAriesAudio(int16_t *dst, unsigned maximum);
// The front panel once the firmware has initialized it, in Full or Fast.
const SamsungFrontPanel *SamsungFrontPanelState();
// A command for the front panel from the HAL model (Fast), and its reset.
void SamsungFrontPanelReceive(uint8_t command, const uint8_t *bytes, unsigned length);
void SamsungFrontPanelClear();
