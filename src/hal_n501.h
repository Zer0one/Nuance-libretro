#ifndef HAL_N501_H
#define HAL_N501_H

#include "basetypes.h"
#include <string>

class MPE;

// Model of a NUON DVD player's hardware abstraction layer (HAL), for the player firmware of
// player_rom.h. The firmware's HAL is the layer that drives the board's chips (DAC, video
// encoder, flash, I2C, NVRAM, front panel, IR remote, tray, drive, UART). The presentation
// engine and the BIOS reach it through its jump table at $80006000, 8 bytes per entry; the
// emulator answers those entries here instead of running the HAL's code.
//
// Entry names are VM Labs' (HAL API), offsets count from $80006000.

constexpr uint32 HAL_TABLE_START = 0x80006000;
constexpr uint32 HAL_NAMED_ENTRIES = 184;

// Name of the HAL entry at this offset, or nullptr
const char* HAL_EntryName(const uint32 offset);
// Answers the HAL entry at this offset. Returns false if the model doesn't cover it (each such
// entry is reported once).
bool HAL_Call(MPE& mpe, const uint32 offset);
// Emulator reset: settings back to the NVRAM contents
void HAL_Reset();
// The player's settings that the options change. The firmware's HAL fixes the DVD regions and the
// TV systems the player supports (region 1, NTSC: a US player); the TV system it outputs is kept in
// the player's EEPROM. regionMask 0 keeps the firmware's region; pal adds PAL to the supported
// systems and selects PAL output. discAccept (NUON Disc Region): 0 keeps the firmware's signature
// check, 1 (Auto) accepts NUON programs signed with a key it lacks, as Korean discs are, 2 (Allow
// Foreign Region) accepts any signature the firmware does not recognise. The program's content is
// always checked afterwards, so a modified program is still refused. fixes (Firmware Fixes) corrects
// faults of the firmware's own code in memory: 0 none, 1 those seen to do harm, 2 (Aggressive) also
// the same fault where it has not been seen to.
struct N501PlayerSettings
{
  uint16 regionMask = 0;
  bool pal = false;
  uint8 discAccept = 1;
  uint8 fixes = 1;
  bool remote = true; // the infrared remote in slot 0 of the firmware's Controller array
  bool operator==(const N501PlayerSettings& o) const
  {
    return regionMask == o.regionMask && pal == o.pal && discAccept == o.discAccept && fixes == o.fixes && remote == o.remote;
  }
  bool operator!=(const N501PlayerSettings& o) const { return !(*this == o); }
};
extern N501PlayerSettings n501Settings;
constexpr uint32 N501_EEPROM_SIZE = 256;
// The settings in an image of the player's EEPROM, as it is read at the player's start
// (crcChecked: the reader checks the settings' CRC, as the firmware's HAL does)
void N501ApplyEepromSettings(uint8* eeprom, bool crcChecked = true);
// The player's EEPROM at its start in the core and the macOS app: the 256-byte image at path, read
// only, or without a valid one the HAL's factory settings with their CRC, as a new player has them.
// True if the file was read.
bool N501ReadEeprom(const char* path, uint8* eeprom);
// Set by the core and the macOS app: the player's settings are the board's EEPROM, kept in one
// writable file, n501SettingsFile (N501PrepareSettingsFile). The HAL model reads it and writes the
// player's changes back to it, as the board's EEPROM does in LLE; without one they stay in memory.
// Otherwise (the official project) the HAL model reads and writes <rom>.nv.
extern bool n501BoardSettings;
extern std::string n501SettingsFile;
// What N501PrepareSettingsFile found or made
enum class N501SettingsFile { Kept, FromImage, Factory, Unusable };
// Prepares the player's settings file: kept if it holds a 256-byte EEPROM image; if there is none,
// created from the EEPROM image at image (read only, never written) or, without a valid one, from
// the HAL's factory settings (N501ReadEeprom). Sets n501SettingsFile to file, or clears it when the
// file can't be used (Unusable: a file that isn't an EEPROM image is left as it is).
N501SettingsFile N501PrepareSettingsFile(const std::string& file, const std::string& image);
// The player's settings at their start: n501SettingsFile, or without one the image at image or the
// factory settings (N501ReadEeprom). True if a file was read.
bool N501ReadSettings(const std::string& image, uint8* eeprom);
// Writes the board's EEPROM to n501SettingsFile, if there is one. False if the write failed.
bool N501WriteSettingsFile(const uint8* eeprom);
// N501WriteSettingsFile calls, with or without a file: the player storing its settings (AriesBoard.h, POWER)
extern uint32 n501SettingsWrites;
// The settings in the HAL of a copy of the XAA v1.2 flash (2 MB, at $F0000000), as a region free
// firmware has them, and with foreignDiscs its signature check for NUON discs (NUON Disc Region).
// False, and that part of the copy unchanged, if the code isn't the one the patch is for.
bool N501PatchFirmware(uint8* flash, uint32 size);
// The presentation engine's section text, loaded at N501_PLAYER_TEXT: an audio CD resumed in the pause
// before a track plays, and a disc command starts with its own arguments. N501PatchFirmware does the
// same in the flash. Nothing changes without Firmware Fixes (n501Settings.fixes).
constexpr uint32 N501_PLAYER_TEXT = 0x805A0000;
void N501CorrectPlayerText(uint8* text);
// Loads the HAL of the player firmware ROM and points the entries the model leaves to it at its
// code: IRGETEXTCONTROLEVENT and IRGENERATEEXTCONTROLEVENT, which turn the remote's keys into the
// control events of VM Labs' DVD navigator (the program of a NUON enhanced movie). They call the
// other entries, the model's, through the jump table.
void HAL_InstallROMEntries(MPE& mpe);
// The player's IR remote: a keyboard key (Windows virtual key code) pressed or released. Numpad
// 0-9 are the digits, Enter ENTER, Backspace RETURN, Space PLAY, Home TITLE MENU, M DISC MENU,
// End STOP, Page Up/Down previous/next chapter, [ and ] fast reverse/forward, U SUBTITLE, L AUDIO,
// G ANGLE, I DISPLAY, Z ZOOM, P SETUP, C CLEAR, O POWER (key number 12), J OPEN/CLOSE, N NUON, the
// arrows, . STEP, B BOOKMARK, V V.L.M., F10 3D SOUND, - S.FIT, = DIGEST, / REPEAT, \ REPEAT A-B,
// ; STROBE. Returns true if the key is one of them and a
// player firmware is running; the HAL's IR entries hand the remote's key codes to the player.
bool RemoteKey(int vkey, bool bDown);
// The remote's key number (0-79) for one of those keyboard keys, -1 for another key
int RemoteKeyForVKey(int vkey);
// One press of the remote's key with this key number (0-79); false if no player firmware is running
bool RemotePress(uint8 key);
// The remote's keys by name, as scripts give them: 0-9, POWER, OPEN, STOP, PLAY, PREV, NEXT, FF, FR,
// SLOW_FWD, SLOW_REV, RESUME, DISPLAY, UP, DOWN, LEFT, RIGHT, ENTER, CLEAR, RETURN, SETUP, TITLE, MENU,
// ANGLE, SUBTITLE, AUDIO, ZOOM, NUON, VOLUME. RemoteKeyNumber gives -1 for an unknown name,
// RemoteKeyName nullptr for a key number without a name.
int RemoteKeyNumber(const char* name);
const char* RemoteKeyName(uint8 key);
// While set, RemoteKey hands each key number pressed to this instead of pressing it: a frontend that
// changes its input only between frames presses it at the next frame (FrameLoop.h)
extern void (*remoteKeyHook)(uint8 key);
// Save states: the HAL model, with the player's settings and the DVD region and TV system it runs with
class StateIO;
void HAL_TransferState(StateIO& io);
// Disc type the drive reports (DRIVEGETDETECTEDDISKTYPE): 0 for the DVD image in the player, -2
// for no disc. The N501 PE takes 1 as a dual layer DVD, 2 as a CD and 3 as a video CD.
int32 HAL_DetectedDiscType();

// System information (SI): the player's settings, 32 of them ("sis" numbers), each with a fixed
// length and place in a 156 byte settings image. Bytes 4-143 of the image are kept in the board's
// 256 byte serial EEPROM (24C02) at 16-155; the EEPROM is a file next to the player ROM.
// Results are 0 or an errno value; settings calls complete at once.
int32 HAL_SIGetSettingLength(const uint32 sis, uint32& length);
int32 HAL_SIGetSetting(const uint32 sis, uint8* const dst, const uint32 length);
int32 HAL_SISetSetting(const uint32 sis, const uint8* const src, const uint32 length);
int32 HAL_SILoadSettings();
int32 HAL_SIStoreSettings();
int32 HAL_SILoadDefaultSettings();

// The BIOS settings calls, which the firmware's BIOS passes to the HAL
void GetSystemSettingsB(MPE& mpe);
void GetSystemSetting(MPE& mpe);
void SetSystemSetting(MPE& mpe);
void GetSystemSettingLength(MPE& mpe);
void LoadSystemSettings(MPE& mpe);
void StoreSystemSettings(MPE& mpe);
void LoadDefaultSystemSettings(MPE& mpe);

#endif
