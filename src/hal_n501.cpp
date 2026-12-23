#include "basetypes.h"
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>
#include "miniz.h"
#include "hal_n501.h"
#include "byteswap.h"
#include "mpe.h"
#include "NuonEnvironment.h"
#include "player_rom.h"
#include "AriesBoard.h"
#include "SamsungFrontDisplay.h"
#include "EngineLog.h"
#include "LibretroStateIO.h"

extern NuonEnvironment nuonEnv;

namespace
{
const char* const entryNames[HAL_NAMED_ENTRIES] = {
  "DACGETSUPPORTEDSAMPLERATES", // $000
  "DACINSTALL", // $008
  "DACMUTE", // $010
  "DACRESET", // $018
  "DACSETDEEMPHASIS", // $020
  "DACSETSAMPLERATE", // $028
  "DACSETSAMPLEWIDTH", // $030
  "DENCBLACKLEVEL", // $038
  "DENCCANCELAPS", // $040
  "DENCCOLORBARS", // $048
  "DENCINSTALL", // $050
  "DENCSETAPS", // $058
  "DENCWIDESCREEN", // $060
  "DENC_CC_EVENFIELD", // $068
  "DENC_CC_ODDFIELD", // $070
  "DENC_CC_ON", // $078
  "DENC_CC_ENABLE", // $080
  "DENC_CC_NTSC", // $088
  "DENC_CC_PAL", // $090
  "FLASHERASE", // $098
  "FLASHGETINFO", // $0A0
  "FLASHGETSTATUS", // $0A8
  "FLASHINSTALL", // $0B0
  "FLASHREAD", // $0B8
  "FLASHRESET", // $0C0
  "FLASHTIMECLIENT", // $0C8
  "FLASHWRITE", // $0D0
  "HALCOLDBOOT", // $0D8
  "HALCOMMSEND", // $0E0
  "HALDMABILINEAR", // $0E8
  "HALDMALINEAR", // $0F0
  "HALDISABLETIMECLIENT", // $0F8
  "HALENABLETIMECLIENT", // $100
  "HALEXAMINEPACKET", // $108
  "HALGETSCRATCHBUFFER", // $110
  "HALGETTIMER", // $118
  "HALREADINDMA", // $120
  "HALREADSCALARDMA", // $128
  "HALREGISTERCOMMANDHANDLER", // $130
  "HALREGISTERTIMECLIENT", // $138
  "HALRUNCOMPONENTS", // $140
  "HALSETUP", // $148
  "HALWRITEOUTDMA", // $150
  "HALWRITESCALARDMA", // $158
  "HALBYTECOPY", // $160
  "I2CCANCELREQUEST", // $168
  "I2CCANCELREQUESTINT", // $170
  "I2CGETSTATUS", // $178
  "I2CGETSTATUSINT", // $180
  "I2CINSTALL", // $188
  "I2CMASTERREAD", // $190
  "I2CMASTERINT", // $198
  "I2CMASTERWRITE", // $1A0
  "I2CMASTERWRITEINT", // $1A8
  "LOADCOMPONENT", // $1B0
  "NVGETSIZE", // $1B8
  "NVGETSTATUS", // $1C0
  "NVINSTALL", // $1C8
  "NVREAD", // $1D0
  "NVRESET", // $1D8
  "NVTIMECLIENT", // $1E0
  "NVWRITE", // $1E8
  "RUNCOMPONENTS", // $1F0
  "SIINSTALL", // $1F8
  "SIGETSTATUS", // $200
  "SIRESET", // $208
  "SILOADSETTINGS", // $210
  "SISTORESETTINGS", // $218
  "SIGETSETTINGLENGTH", // $220
  "SIGETSETTING", // $228
  "SISETSETTING", // $230
  "NPINSTALL", // $238
  "NPDELAY", // $240
  "NPREAD", // $248
  "NPWRITE", // $250
  "NPWRITEDIRECT", // $258
  "NPWRITECMD", // $260
  "NPNEWDRIVER", // $268
  "TRAYINSTALL", // $270
  "TRAYNUMOFDISC", // $278
  "TRAYGETSTATUS", // $280
  "TRAYOPEN", // $288
  "TRAYCLOSE", // $290
  "TRAYSELECT", // $298
  "IRINSTALL", // $2A0
  "IRRESET", // $2A8
  "IRFLUSH", // $2B0
  "IRSETPOLLRATE", // $2B8
  "IRSETMODE", // $2C0
  "IRGETMODE", // $2C8
  "IRGETSTATUS", // $2D0
  "IRGETKEY", // $2D8
  "FLINSTALL", // $2E0
  "FLRESET", // $2E8
  "FLSETMODE", // $2F0
  "FLGETMODE", // $2F8
  "FLSENDRAW", // $300
  "FLUPDATE", // $308
  "DRIVEINSTALL", // $310
  "DRIVESEEKPHYSICAL", // $318
  "DRIVESEEKABSOLUTE", // $320
  "DRIVESTAYATLOCATION", // $328
  "DRIVESTOP", // $330
  "DRIVEDETECTDISKTYPE", // $338
  "DRIVECONFIGURECDI", // $340
  "DRIVEREADSTATUS", // $348
  "DRIVEGETSTATUS", // $350
  "DRIVECONTROL", // $358
  "I2CRESET", // $360
  "I2CMASTERWRITETHENREAD", // $368
  "HALTIMECLIENTSLEEP", // $370
  "DRIVEGETDETECTEDDISKTYPE", // $378
  "DRIVESETLAYERENDSECTOR", // $380
  "DRIVEFREEZECDI", // $388
  "NPCONFIGURING", // $390
  "DACSETI2SMODE", // $398
  "HALRUNSINGLECOMPONENT", // $3A0
  "HALGETVERSION", // $3A8
  "NPGREEDY", // $3B0
  "POWERINSTALL", // $3B8
  "POWERGETCAPS", // $3C0
  "POWEROFF", // $3C8
  "POWERSLEEP", // $3D0
  "POWERRESET", // $3D8
  "FLASHERASEMULTIPLE", // $3E0
  "HALIOCTL", // $3E8
  "FLDISPLAYMESSAGE", // $3F0
  "CLOCKINSTALL", // $3F8
  "CLOCKRESET", // $400
  "CLOCKSETTIME", // $408
  "CLOCKGETTIME", // $410
  "TRAYSETMODE", // $418
  "DENCENABLEAPS", // $420
  "HALSYNCCACHE", // $428
  "UARTCANCELREQUEST", // $430
  "UARTCANCELREQUESTINT", // $438
  "UARTGETSTATUS", // $440
  "UARTGETSTATUSINT", // $448
  "UARTINSTALL", // $450
  "UARTMASTERREAD", // $458
  "UARTMASTERREADINT", // $460
  "UARTMASTERWRITE", // $468
  "UARTMASTERWRITEINT", // $470
  "DEBUGINSTALL", // $478
  "DEBUGPUTSTRING", // $480
  "DEBUGGETSTRING", // $488
  "DEBUGSETUPPACKETLOG", // $490
  "DEBUGADDPACKET", // $498
  "DEBUGGETPACKET", // $4A0
  "DEBUGPRINTPACKETLOG", // $4A8
  "SYSTEMSETREGISTER", // $4B0
  "SYSTEMGETREGISTER", // $4B8
  "SYSTEMINITREGISTER", // $4C0
  "DRIVESETDISKMODE", // $4C8
  "DEBUGPUTCHAR", // $4D0
  "HALCOMMSENDASYNC", // $4D8
  "DENCGETVIDEOSYSTEM", // $4E0
  "DENCSETVIDEOSYSTEM", // $4E8
  "DENCGETATTRIBUTE", // $4F0
  "DENCSETATTRIBUTE", // $4F8
  "DRIVETRAYNOTIFICATION", // $500
  "UARTMASTERWRITETHEN", // $508
  "IRGETEXTCONTROLEVENT", // $510
  "SILOADDEFAULTSETTINGS", // $518
  "IRGENERATEEXTCONTROLEVENT", // $520
  "IRKBDFLUSH", // $528
  "IRKBDGETSTATE", // $530
  "IRKBDSETSTATE", // $538
  "IRKBDGETSTATUS", // $540
  "IRKBDSETMODE", // $548
  "IRKBDGETMODE", // $550
  "IRKBDGETKEY", // $558
  "IRKBDGETTRANSLATION", // $560
  "IRKBDSETTRANSLATION", // $568
  "DRIVERUNCDI", // $570
  "DRIVEPREPARECSS", // $578
  "DRIVERRUNCSS", // $580
  "DRIVEREADCSSKEY", // $588
  "DRIVESETCSSKEY", // $590
  "DRIVEWRITECSSKEY", // $598
  "HALLOCKALLTIMECLIENTS", // $5A0
  "HALUNLOCKALLTIMECLIENTS", // $5A8
  "HALSHUTDOWN", // $5B0
  "HALREGISTERSHUTDOWN", // $5B8
};

bool bReported[HAL_NAMED_ENTRIES];

// Settings image layout of the Samsung DVD-N501 HAL 1.3.52 (sysinfo): length and offset of each setting
struct Setting
{
  uint8 length;
  uint8 offset;
};
constexpr Setting settingLayout[32] = {
  {4, 0x00}, {4, 0x0C}, {1, 0x10}, {1, 0x11}, {1, 0x12}, {1, 0x13}, {1, 0x14}, {1, 0x15},
  {6, 0x18}, {6, 0x1E}, {2, 0x24}, {2, 0x26}, {2, 0x28}, {2, 0x2A}, {1, 0x2C}, {1, 0x2D},
  {2, 0x2E}, {2, 0x30}, {2, 0x32}, {2, 0x34}, {2, 0x36}, {4, 0x38}, {2, 0x3C}, {80, 0x40},
  {2, 0x90}, {2, 0x92}, {1, 0x16}, {1, 0x17}, {1, 0x3E}, {4, 0x94}, {2, 0x98}, {2, 0x9A}
};
constexpr uint32 SETTINGS_SIZE = 156;
constexpr uint32 SETTINGS_NV_START = 4;     // image bytes 4-143 are kept in the EEPROM
constexpr uint32 SETTINGS_NV_LENGTH = 140;
constexpr uint32 NV_SETTINGS_OFFSET = 16;   // at EEPROM bytes 16-155
constexpr uint32 NV_SIZE = 256;

uint8 settings[SETTINGS_SIZE];
uint8 nv[NV_SIZE];
bool bNVLoaded;
bool bNVReadOnly; // read from the player's EEPROM image, which the emulator never writes
} // namespace
bool n501BoardSettings;
std::string n501SettingsFile;
namespace
{
static_assert(NV_SIZE == N501_EEPROM_SIZE);

std::string NVFileName()
{
  return nuonEnv.playerROMFile.empty() ? std::string() : nuonEnv.playerROMFile + ".nv";
}

void PutDefaultSettings();

// The player's EEPROM image (256 bytes), read only, as the board's own start reads it
bool ReadPlayerEEPROM()
{
  FILE* const f = nuonEnv.playerEEPROMFile.empty() ? nullptr : fopen(nuonEnv.playerEEPROMFile.c_str(), "rb");
  if(!f)
    return false;
  uint8 image[NV_SIZE];
  const bool valid = fread(image, 1, sizeof(image), f) == sizeof(image) && fgetc(f) == EOF && !ferror(f);
  fclose(f);
  if(valid)
    memcpy(nv, image, sizeof(nv));
  return valid;
}

// The EEPROM file. Without one the chip holds the HAL's default settings, as a player has them
// from the factory (a blank chip makes the player ask for the parental password).
void LoadNV()
{
  if(bNVLoaded)
    return;
  bNVLoaded = true;
  if(n501BoardSettings)
  {
    N501ReadSettings(nuonEnv.playerEEPROMFile, nv);
    bNVReadOnly = false; // N501WriteSettingsFile: the settings file, if there is one
    // The model's HAL reads the settings without checking their CRC
    N501ApplyEepromSettings(nv, false);
    return;
  }
  memset(nv, 0xFF, sizeof(nv));
  bNVReadOnly = ReadPlayerEEPROM();
  if(!bNVReadOnly)
  {
    const std::string name = NVFileName();
    FILE* const f = name.empty() ? nullptr : fopen(name.c_str(), "rb");
    if(f)
    {
      fread(nv, 1, sizeof(nv), f);
      fclose(f);
    }
    else
    {
      PutDefaultSettings();
      memcpy(&nv[NV_SETTINGS_OFFSET], &settings[SETTINGS_NV_START], SETTINGS_NV_LENGTH);
    }
  }
  // The model's HAL reads the settings without checking their CRC
  N501ApplyEepromSettings(nv, false);
}

void StoreNV()
{
  if(n501BoardSettings)
  {
    if(!N501WriteSettingsFile(nv))
      EngineNotice("Samsung DVD-N501: the player settings file could not be written");
    return;
  }
  if(bNVReadOnly)
    return;
  const std::string name = NVFileName();
  if(!name.empty())
    if(FILE* const f = fopen(name.c_str(), "wb"))
    {
      fwrite(nv, 1, sizeof(nv), f);
      fclose(f);
    }
}

void Put8(const uint32 offset, const uint8 value)
{
  settings[offset] = value;
}

void Put16(const uint32 offset, const uint16 value)
{
  settings[offset] = (uint8)(value >> 8);
  settings[offset + 1] = (uint8)value;
}

// The fields the HAL sets in every settings image it builds: the DVD regions (144) and the TV
// systems (152, 154) are the player's, as N501PatchFirmware gives them to the firmware's HAL
void PutFixedFields()
{
  Put16(0, 0x0000);
  Put16(2, 0x0100);
  Put16(144, n501Settings.regionMask ? n501Settings.regionMask : 1);
  Put16(146, 1);
  Put16(148, 0);
  Put16(150, 0x0FA0);
  Put16(152, n501Settings.pal ? 3 : 1);
  Put16(154, n501Settings.pal ? 3 : 1);
}

uint8* Guest(const MPE& mpe, const uint32 address)
{
  return (uint8*)nuonEnv.GetPointerToMemory(mpe.mpeIndex, address, false);
}

void PutGuest32(const MPE& mpe, const uint32 address, const uint32 value)
{
  uint8* const p = Guest(mpe, address);
  p[0] = (uint8)(value >> 24);
  p[1] = (uint8)(value >> 16);
  p[2] = (uint8)(value >> 8);
  p[3] = (uint8)value;
}

// HAL entry offsets
constexpr uint32 HAL_BYTECOPY = 0x160;
constexpr uint32 HAL_NVGETSIZE = 0x1B8;
constexpr uint32 HAL_NVGETSTATUS = 0x1C0;
constexpr uint32 HAL_NVINSTALL = 0x1C8;
constexpr uint32 HAL_NVREAD = 0x1D0;
constexpr uint32 HAL_NVRESET = 0x1D8;
constexpr uint32 HAL_NVWRITE = 0x1E8;
constexpr uint32 HAL_SIINSTALL = 0x1F8;
constexpr uint32 HAL_SIGETSTATUS = 0x200;
constexpr uint32 HAL_SIRESET = 0x208;
constexpr uint32 HAL_SILOADSETTINGS = 0x210;
constexpr uint32 HAL_SISTORESETTINGS = 0x218;
constexpr uint32 HAL_SIGETSETTINGLENGTH = 0x220;
constexpr uint32 HAL_SIGETSETTING = 0x228;
constexpr uint32 HAL_SISETSETTING = 0x230;
constexpr uint32 HAL_SILOADDEFAULTSETTINGS = 0x518;
constexpr uint32 HAL_IRINSTALL = 0x2A0;
constexpr uint32 HAL_IRRESET = 0x2A8;
constexpr uint32 HAL_IRFLUSH = 0x2B0;
constexpr uint32 HAL_IRSETPOLLRATE = 0x2B8;
constexpr uint32 HAL_IRSETMODE = 0x2C0;
constexpr uint32 HAL_IRGETMODE = 0x2C8;
constexpr uint32 HAL_IRGETSTATUS = 0x2D0;
constexpr uint32 HAL_IRGETKEY = 0x2D8;
constexpr uint32 HAL_IRGETEXTCONTROLEVENT = 0x510;
constexpr uint32 HAL_IRGENERATEEXTCONTROLEVENT = 0x520;
constexpr uint32 HAL_FLINSTALL = 0x2E0;
constexpr uint32 HAL_FLRESET = 0x2E8;
constexpr uint32 HAL_FLSETMODE = 0x2F0;
constexpr uint32 HAL_FLGETMODE = 0x2F8;
constexpr uint32 HAL_FLSENDRAW = 0x300;
constexpr uint32 HAL_FLUPDATE = 0x308;
constexpr uint32 HAL_TRAYNUMOFDISC = 0x278;
constexpr uint32 HAL_TRAYGETSTATUS = 0x280;
constexpr uint32 HAL_TRAYOPEN = 0x288;
constexpr uint32 HAL_TRAYCLOSE = 0x290;
constexpr uint32 HAL_DRIVEDETECTDISKTYPE = 0x338;
constexpr uint32 HAL_DRIVEGETSTATUS = 0x350;
constexpr uint32 HAL_DRIVECONTROL = 0x358;

// DRIVECONTROL commands with a reply: 4 reads 5 bytes of CD subcode Q into r1 ($FF: none, as on a DVD)
constexpr uint32 DRIVE_CONTROL_SUBCODE = 4;
constexpr uint32 DRIVE_SUBCODE_SIZE = 5;

// IR remote. The HAL decodes the remote's signal into a key number (0-79, the same in every mode
// the PE and the BIOS use): IRGETSTATUS says whether one is waiting, IRGETKEY stores it in 2 bytes
// (flags, key number) and returns 0, or -1 without one. The BIOS takes flag bit 7 as a release.
// Key numbers of the remote's keys:
constexpr uint8 IR_KEY_DIGIT_0 = 0;  // to 9
constexpr uint8 IR_KEY_STOP = 15;
constexpr uint8 IR_KEY_PLAY = 16;
constexpr uint8 IR_KEY_SKIP_PREV = 17;
constexpr uint8 IR_KEY_SKIP_NEXT = 18;
constexpr uint8 IR_KEY_FF = 19;
constexpr uint8 IR_KEY_FR = 20;
constexpr uint8 IR_KEY_DISPLAY = 24;
constexpr uint8 IR_KEY_UP = 25;
constexpr uint8 IR_KEY_DOWN = 26;
constexpr uint8 IR_KEY_LEFT = 27;
constexpr uint8 IR_KEY_RIGHT = 28;
constexpr uint8 IR_KEY_ENTER = 29;
constexpr uint8 IR_KEY_CLEAR = 30;
constexpr uint8 IR_KEY_RETURN = 31;
constexpr uint8 IR_KEY_SETUP = 32;
constexpr uint8 IR_KEY_TITLE_MENU = 33;
constexpr uint8 IR_KEY_DISC_MENU = 34;
constexpr uint8 IR_KEY_ANGLE = 35;
constexpr uint8 IR_KEY_SUBTITLE = 36;
constexpr uint8 IR_KEY_AUDIO = 37;
constexpr uint8 IR_KEY_ZOOM = 45;
const struct { const char* name; uint8 key; } remoteKeyNames[] =
{
  { "0", 0 }, { "1", 1 }, { "2", 2 }, { "3", 3 }, { "4", 4 }, { "5", 5 }, { "6", 6 }, { "7", 7 }, { "8", 8 }, { "9", 9 },
  { "POWER", 11 }, { "OPEN", 13 }, { "STOP", IR_KEY_STOP }, { "PLAY", IR_KEY_PLAY }, { "PREV", IR_KEY_SKIP_PREV },
  { "NEXT", IR_KEY_SKIP_NEXT }, { "FF", IR_KEY_FF }, { "FR", IR_KEY_FR }, { "SLOW_FWD", 21 }, { "SLOW_REV", 22 },
  { "RESUME", 23 }, { "DISPLAY", IR_KEY_DISPLAY }, { "UP", IR_KEY_UP }, { "DOWN", IR_KEY_DOWN }, { "LEFT", IR_KEY_LEFT }, { "RIGHT", IR_KEY_RIGHT },
  { "ENTER", IR_KEY_ENTER }, { "CLEAR", IR_KEY_CLEAR }, { "RETURN", IR_KEY_RETURN }, { "SETUP", IR_KEY_SETUP },
  { "TITLE", IR_KEY_TITLE_MENU }, { "MENU", IR_KEY_DISC_MENU }, { "ANGLE", IR_KEY_ANGLE }, { "SUBTITLE", IR_KEY_SUBTITLE },
  { "AUDIO", IR_KEY_AUDIO }, { "STEP", 38 }, { "STROBE", 40 }, { "REPEAT", 41 }, { "REPEAT_AB", 42 },
  { "BOOKMARK", 44 }, { "ZOOM", IR_KEY_ZOOM }, { "3D_SOUND", 46 }, { "NUON", 47 }, { "VOLUME", 49 },
  { "S_FIT", 54 }, { "VLM", 70 }, { "DIGEST", 71 },
};
constexpr uint32 IR_QUEUE_SIZE = 16;
constexpr int VK_NUMPAD_0 = 0x60;
const struct { int vkey; uint8 key; } remoteKeys[] =
{
  { 0x0D, IR_KEY_ENTER },       // Enter
  { 0x08, IR_KEY_RETURN },      // Backspace
  { 0x20, IR_KEY_PLAY },        // Space
  { 0x24, IR_KEY_TITLE_MENU },  // Home
  { 'M', IR_KEY_DISC_MENU },
  { 0x23, IR_KEY_STOP },        // End
  { 0x21, IR_KEY_SKIP_PREV },   // Page Up
  { 0x22, IR_KEY_SKIP_NEXT },   // Page Down
  { 0xDB, IR_KEY_FR },          // [
  { 0xDD, IR_KEY_FF },          // ]
  { 'U', IR_KEY_SUBTITLE },
  { 'L', IR_KEY_AUDIO },
  { 'G', IR_KEY_ANGLE },
  { 'I', IR_KEY_DISPLAY },
  { 'Z', IR_KEY_ZOOM },
  { 'P', IR_KEY_SETUP },
  { 'C', IR_KEY_CLEAR },
  { 'O', 12 },                  // POWER: key number 12 switches the player off (11 does not)
  { 'J', PLAYER_TRAY_KEY },     // OPEN/CLOSE
  { 'N', 47 },                  // NUON
  { 0x26, IR_KEY_UP },
  { 0x28, IR_KEY_DOWN },
  { 0x25, IR_KEY_LEFT },
  { 0x27, IR_KEY_RIGHT },
  // Not the hidden 52, which resets the player to its factory settings
  { 0xBE, 38 },                 // . STEP
  { 'B', 44 },                  // BOOKMARK
  { 'V', 70 },                  // V.L.M.
  { 0x79, 46 },                 // F10 3D SOUND
  { 0xBD, 54 },                 // - S.FIT, zoom out
  { 0xBB, 71 },                 // = DIGEST, zoom in
  { 0xBF, 41 },                 // / REPEAT
  { 0xDC, 42 },                 // \ REPEAT A-B
  { 0xBA, 40 },                 // ; STROBE
};
std::mutex irLock;            // keys come from the frontend's thread
uint8 irQueue[IR_QUEUE_SIZE];
uint32 irHead, irCount;
uint32 irMode;

// Front display: the player hands FLUPDATE its display structure once per field
SamsungFrontDisplay frontDisplay;
uint32 frontDisplayTimer;
constexpr uint32 FIELD_TIMER_TICKS = 16667; // the HAL timer taken as microseconds

// TRAYGETSTATUS: 1 open, 2 closed, 3 opening, 4 closing
constexpr int32 TRAY_OPEN = 1;
constexpr int32 TRAY_CLOSED = 2;
constexpr int32 DISC_NONE = -2;
constexpr int32 DISC_DVD = 0;
constexpr int32 DISC_DVD_DUAL_LAYER = 1;
} // namespace

int32 HAL_DetectedDiscType()
{
  if(PlayerROM_Disc().empty()) return DISC_NONE;
  //the shared drive's tray, open or closed on no disc
  if(discDrive.halModel && (discDrive.trayOpen || (!discDrive.disc && !discDrive.cd))) return DISC_NONE;
  if (auto cd = PlayerROM_Cd()) return cd->IsVideo() ? 3 : 2;
  return PlayerROM_DualLayer() ? DISC_DVD_DUAL_LAYER : DISC_DVD;
}

const char* HAL_EntryName(const uint32 offset)
{
  return ((offset & 7) == 0 && (offset >> 3) < HAL_NAMED_ENTRIES) ? entryNames[offset >> 3] : nullptr;
}

int RemoteKeyForVKey(const int vkey)
{
  if(vkey >= VK_NUMPAD_0 && vkey <= VK_NUMPAD_0 + 9)
    return IR_KEY_DIGIT_0 + (vkey - VK_NUMPAD_0);
  for(const auto& k : remoteKeys)
    if(k.vkey == vkey)
      return k.key;
  return -1;
}

bool RemoteKey(const int vkey, const bool bDown)
{
  if(!PlayerROM_IsPlayerRunning())
    return false;
  const int key = RemoteKeyForVKey(vkey);
  if(key < 0)
    return false;
  //a key press sends its code once
  if(bDown)
  {
    if(remoteKeyHook)
      remoteKeyHook((uint8)key);
    else
      RemotePress((uint8)key);
  }
  return true;
}

void (*remoteKeyHook)(uint8 key) = nullptr;

bool RemotePress(const uint8 key)
{
  if(!PlayerROM_IsPlayerRunning())
    return false;
  std::lock_guard<std::mutex> lock(irLock);
  if(irCount < IR_QUEUE_SIZE)
    irQueue[(irHead + irCount++) % IR_QUEUE_SIZE] = key;
  return true;
}

int RemoteKeyNumber(const char* const name)
{
  for(const auto& k : remoteKeyNames)
    if(_stricmp(k.name, name) == 0)
      return k.key;
  return -1;
}

const char* RemoteKeyName(const uint8 key)
{
  for(const auto& k : remoteKeyNames)
    if(k.key == key)
      return k.name;
  return nullptr;
}

void HAL_Reset()
{
  {
    std::lock_guard<std::mutex> lock(irLock);
    irCount = 0;
  }
  irMode = 0;
  frontDisplay.Install();
  frontDisplayTimer = 0;
  SamsungFrontPanelClear();
  bNVLoaded = false;
  HAL_SILoadSettings();
}

int32 HAL_SIGetSettingLength(const uint32 sis, uint32& length)
{
  if(sis >= 32)
    return EINVAL;
  length = settingLayout[sis].length;
  return 0;
}

int32 HAL_SIGetSetting(const uint32 sis, uint8* const dst, const uint32 length)
{
  if(sis >= 32)
    return EINVAL;
  const Setting& s = settingLayout[sis];
  if(length < s.length)
    return 91; // the buffer is too small
  memcpy(dst, &settings[s.offset], s.length);
  return 0;
}

int32 HAL_SISetSetting(const uint32 sis, const uint8* const src, const uint32 length)
{
  if(sis >= 32)
    return EINVAL;
  const Setting& s = settingLayout[sis];
  if(length < s.length)
    return 91;
  memcpy(&settings[s.offset], src, s.length);
  return 0;
}

int32 HAL_SILoadSettings()
{
  LoadNV();
  memset(settings, 0xFF, sizeof(settings));
  PutFixedFields();
  memcpy(&settings[SETTINGS_NV_START], &nv[NV_SETTINGS_OFFSET], SETTINGS_NV_LENGTH);
  return 0;
}

namespace
{
uint32 SettingsCrc(const uint8* data, uint32 length);
}

// As the XAA v1.2 HAL's store (routine $8077047E): the CRC of image bytes 8-$8F first, at byte 4
int32 HAL_SIStoreSettings()
{
  const uint32 crc = SettingsCrc(&settings[8], 0x88);
  Put8(4, uint8(crc >> 8));
  Put8(5, uint8(crc));
  LoadNV();
  memcpy(&nv[NV_SETTINGS_OFFSET], &settings[SETTINGS_NV_START], SETTINGS_NV_LENGTH);
  StoreNV();
  return 0;
}

// The N501 HAL's defaults: menu language English, country US, parental password 9999; the
// fields it doesn't set stay $FF
int32 HAL_SILoadDefaultSettings()
{
  PutDefaultSettings();
  return 0;
}

namespace
{
void PutDefaultSettings()
{
  memset(settings, 0xFF, sizeof(settings));
  PutFixedFields();
  Put8(0x08, 0x0C);
  Put8(0x09, 0x88);
  memset(&settings[0x0C], 0, 4);
  Put8(0x10, 0x00);
  Put8(0x11, 0x0F);
  Put8(0x12, 0x30);
  Put8(0x13, 0x00);
  Put8(0x14, 0x01);
  Put8(0x15, 0x00);
  Put8(0x16, 0x00);
  Put8(0x17, 0x00);
  Put16(0x24, ('e' << 8) | 'n');
  Put16(0x26, 0x0000);
  Put16(0x28, ('U' << 8) | 'S');
  Put16(0x2A, 0x000F);
  Put8(0x2C, 0x00);
  Put8(0x2D, 0x02);
  Put16(0x2E, 0x4800);
  Put16(0x30, 0xFFFF);
  Put16(0x32, 0x0000);
  Put16(0x34, 0xFFFF);
  Put16(0x36, 0x0000);
  memcpy(&settings[0x38], "9999", 4);
  Put16(0x3C, 0xFFFF);
  Put8(0x3E, 0x00);
}

uint32 ReadBE16(const uint8* const p)
{
  return ((uint32)p[0] << 8) | p[1];
}

uint32 ReadBE32(const uint8* const p)
{
  return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) | ((uint32)p[2] << 8) | p[3];
}
} // namespace

N501PlayerSettings n501Settings;

namespace
{
// The XAA v1.2 HAL's check of the settings it keeps (SISTORESETTINGS): a CRC of image bytes
// 8-$8F (EEPROM $14-$9B) stored big-endian at image byte 4 (EEPROM $10). It runs the CCITT
// table (polynomial $1021) from $FFFF, low byte first: crc = crc >> 8 ^ table[(crc ^ byte) & $FF].
// With a wrong CRC the player replaces some settings, the TV system among them, with defaults.
uint32 SettingsCrc(const uint8* const data, const uint32 length)
{
  uint32 crc = 0xFFFF;
  for(uint32 i = 0; i < length; i++)
  {
    uint32 entry = ((crc ^ data[i]) & 0xFF) << 8;
    for(uint32 bit = 0; bit < 8; bit++)
      entry = (entry & 0x8000) ? ((entry << 1) ^ 0x1021) : (entry << 1);
    crc = (crc >> 8) ^ (entry & 0xFFFF);
  }
  return crc;
}
} // namespace

// The TV system (setting 28, image byte $3E) is kept at EEPROM byte $4A: 0 NTSC, 1 PAL
constexpr uint32 NV_TV_SYSTEM = NV_SETTINGS_OFFSET + 0x3E - SETTINGS_NV_START;
constexpr uint32 NV_CRC = NV_SETTINGS_OFFSET, NV_CRC_START = NV_SETTINGS_OFFSET + 4, NV_CRC_LENGTH = 0x88;
static_assert(NV_TV_SYSTEM == 0x4A);
// The stored TV system the PAL option replaced at the start, put back in the settings file
static int fileTvSystem = -1;

static void SetTvSystem(uint8* const eeprom, const uint8 system)
{
  eeprom[NV_TV_SYSTEM] = system;
  const uint32 crc = SettingsCrc(eeprom + NV_CRC_START, NV_CRC_LENGTH);
  eeprom[NV_CRC] = uint8(crc >> 8);
  eeprom[NV_CRC + 1] = uint8(crc);
}

void N501ApplyEepromSettings(uint8* const eeprom, const bool crcChecked)
{
  if(!n501Settings.pal || eeprom[NV_TV_SYSTEM] == 1)
    return;
  // Settings the player would not accept stay as they are: it replaces them with its defaults
  if(crcChecked && SettingsCrc(eeprom + NV_CRC_START, NV_CRC_LENGTH) != ReadBE16(eeprom + NV_CRC))
  {
    EngineNotice("PAL Video System not supported with this EEPROM image: its settings checksum fails");
    return;
  }
  fileTvSystem = eeprom[NV_TV_SYSTEM];
  SetTvSystem(eeprom, 1);
}

bool N501ReadEeprom(const char* const path, uint8* const eeprom)
{
  if(FILE* const f = path && *path ? fopen(path, "rb") : nullptr)
  {
    const bool valid = fread(eeprom, 1, N501_EEPROM_SIZE, f) == N501_EEPROM_SIZE && fgetc(f) == EOF && !ferror(f);
    fclose(f);
    if(valid)
      return true;
  }
  // A new player's EEPROM: blank but for the HAL's default settings (image bytes 4-143 at 16-155),
  // with the CRC SISTORESETTINGS gives them at bytes $10-$11 and 0 at $12-$13, as in a used player's
  PutDefaultSettings();
  memset(eeprom, 0xFF, N501_EEPROM_SIZE);
  memcpy(&eeprom[NV_SETTINGS_OFFSET], &settings[SETTINGS_NV_START], SETTINGS_NV_LENGTH);
  // The settings version a used XAA v1.2 player stores ($8C). With the HAL's $88 the firmware (LLE)
  // replaces the settings with its own, NTSC whatever the video system selected
  eeprom[NV_SETTINGS_OFFSET + 5] = 0x8C;
  const uint32 crc = SettingsCrc(eeprom + NV_CRC_START, NV_CRC_LENGTH);
  eeprom[NV_CRC] = uint8(crc >> 8);
  eeprom[NV_CRC + 1] = uint8(crc);
  eeprom[NV_CRC + 2] = eeprom[NV_CRC + 3] = 0;
  return false;
}

N501SettingsFile N501PrepareSettingsFile(const std::string& file, const std::string& image)
{
  n501SettingsFile.clear();
  fileTvSystem = -1;
  if(file.empty())
    return N501SettingsFile::Unusable;
  uint8 eeprom[N501_EEPROM_SIZE];
  std::error_code error;
  if(std::filesystem::exists(file, error))
  {
    FILE* const f = fopen(file.c_str(), "rb");
    if(!f)
      return N501SettingsFile::Unusable;
    const bool valid = fread(eeprom, 1, sizeof(eeprom), f) == sizeof(eeprom) && fgetc(f) == EOF && !ferror(f);
    fclose(f);
    if(!valid)
      return N501SettingsFile::Unusable; // not an EEPROM image: left as it is
    n501SettingsFile = file;
    return N501SettingsFile::Kept;
  }
  if(error)
    return N501SettingsFile::Unusable;
  const bool fromImage = N501ReadEeprom(image.c_str(), eeprom);
  const std::filesystem::path folder = std::filesystem::path(file).parent_path();
  if(!folder.empty())
    std::filesystem::create_directories(folder, error);
  n501SettingsFile = file;
  if(error || !N501WriteSettingsFile(eeprom))
  {
    n501SettingsFile.clear();
    return N501SettingsFile::Unusable;
  }
  return fromImage ? N501SettingsFile::FromImage : N501SettingsFile::Factory;
}

bool N501ReadSettings(const std::string& image, uint8* const eeprom)
{
  fileTvSystem = -1;
  return N501ReadEeprom((n501SettingsFile.empty() ? image : n501SettingsFile).c_str(), eeprom);
}

uint32 n501SettingsWrites;

bool N501WriteSettingsFile(const uint8* const eeprom)
{
  ++n501SettingsWrites;
  if(n501SettingsFile.empty())
    return true;
  // The PAL option applies at every start: the file keeps the TV system it had, unless the player's
  // own settings changed it
  uint8 bytes[N501_EEPROM_SIZE];
  memcpy(bytes, eeprom, sizeof(bytes));
  if(fileTvSystem >= 0 && bytes[NV_TV_SYSTEM] == 1 &&
     SettingsCrc(bytes + NV_CRC_START, NV_CRC_LENGTH) == ReadBE16(bytes + NV_CRC))
    SetTvSystem(bytes, uint8(fileTvSystem));
  // Written whole beside it, then put in its place: an interrupted write leaves the old file
  const std::string temp = n501SettingsFile + ".tmp";
  FILE* const f = fopen(temp.c_str(), "wb");
  if(!f)
    return false;
  const bool written = fwrite(bytes, 1, sizeof(bytes), f) == sizeof(bytes);
  std::error_code error;
  if(fclose(f) != 0 || !written)
  {
    std::filesystem::remove(temp, error);
    return false;
  }
  std::filesystem::rename(temp, n501SettingsFile, error);
  if(!error)
    return true;
  std::error_code ignored;
  std::filesystem::remove(temp, ignored);
  return false;
}

namespace
{
// The XAA v1.2 HAL builds its settings image in two routines, SILOADSETTINGS and
// SILOADDEFAULTSETTINGS. Both OR a register holding 1 into the image's halfwords $90 (the DVD
// regions), $92, $98 (the supported material) and $9A (the supported TV systems). The patch
// loads the region mask into a register of its own and ORs the TV systems in as immediates, as
// a region free firmware does. Offsets are in the 2 MB flash; the HAL runs from $80760000 up.
struct FirmwarePatch
{
  uint32 offset;       // in the flash
  const char* before;  // the HAL's bytes, hex
  enum Kind : uint8 { Region14, Region6, Systems, One, Same } kind;
  const char* text;
};
// SILOADSETTINGS, at $807700E4 = flash $502A8. r12 holds 1 and is also the routine's result, so
// the region goes to r14, which the routine saves and no longer reads after its first test (the
// argument registers are not free: the EEPROM read the routine calls next passes r3 on). Two of
// the three nops before mv_s #$100,r10 make room.
// SILOADDEFAULTSETTINGS, at $80770260 = flash $50424. The nop that shares a packet with
// st_s r10,(r28) goes, the next 22 bytes move up two, and mv_s #1,r6 becomes the 32-bit
// mv_s #region,r6. r6 is not used after the routine's ORs.
constexpr FirmwarePatch firmwarePatches[] = {
  { 0x502BA, "80008000", FirmwarePatch::Region14, "SILOADSETTINGS: mv_s #region,r14 in place of nop nop" },
  { 0x502EE, "9989b5aa", FirmwarePatch::Same, "SILOADSETTINGS $90: or r14,>>r9,r10 in place of or r12,>>r9,r10" },
  { 0x5034C, "9989b5aa", FirmwarePatch::Systems, "SILOADSETTINGS $98: or #systems,>>r9,r10" },
  { 0x5036C, "9989b5aa", FirmwarePatch::Systems, "SILOADSETTINGS $9A: or #systems,>>r9,r10" },
  { 0x50440, "8000cf8a9babb741cbaa317c880000049a5cb028994bb7aadcc1", FirmwarePatch::Region6,
    "SILOADDEFAULTSETTINGS: st_s r10,(r28) without its nop, then mv_s #region,r6 in place of mv_s #1,r6" },
  { 0x50494, "98c9b5aa", FirmwarePatch::One, "SILOADDEFAULTSETTINGS $92: or #1,>>r9,r10" },
  { 0x504C8, "98c9b5aa", FirmwarePatch::Systems, "SILOADDEFAULTSETTINGS $98: or #systems,>>r9,r10" },
  { 0x504E8, "98c9b5aa", FirmwarePatch::Systems, "SILOADDEFAULTSETTINGS $9A: or #systems,>>r9,r10" },
};

void PutBE16(uint8* const p, const uint32 value)
{
  p[0] = uint8(value >> 8);
  p[1] = uint8(value);
}

// mv_s #imm,rd, 32-bit form (imm up to 13 bits)
void PutMoveImmediate(uint8* const p, const uint32 rd, const uint32 imm)
{
  PutBE16(p, 0x9400 | (rd << 5) | (imm & 0x1F));
  PutBE16(p + 2, 0xB600 | (imm >> 5));
}

// or #imm,>>r9,r10 (imm up to 31)
void PutOrImmediate(uint8* const p, const uint32 imm)
{
  PutBE16(p, 0x9949);
  PutBE16(p + 2, 0xB560 | imm);
}

uint32 HexBytes(const char* hex, uint8* const out)
{
  uint32 n = 0;
  for(; hex[0] && hex[1]; hex += 2)
    out[n++] = uint8(std::stoul(std::string(hex, 2), nullptr, 16));
  return n;
}

// Three moments of a power on or restart in which the player's firmware does not protect itself from
// its own raster line interrupt or from a full receive buffer. Each is a few cycles long, so some
// starts did not finish. The copy of the firmware is corrected; the file is never written.
struct FirmwareFix
{
  uint32 offset;       // in the flash, or in the inflated section
  const char* before;
  const char* after;   // same length
};
constexpr FirmwareFix firmwareFixes[] = {
  // $8076A6DC. The routine enabled the settings EEPROM's handler ($80006100) before it wrote the
  // handler's state to (r15). A line interrupt in between ran the handler, which found no work and
  // disabled itself: the player stayed on the logo. The state is written first.
  { 0x4A8A0, "9226b700cfac8b73b101dc00dd42cdea", "dd42cdea9226b700cfac8b73b101dc00" },
  // $80790980-$80790C78, the routines that read and write an MPE's registers, stop it and start it.
  // They pass each value by DMA through the word $20100C80, in reach of the stack of the program they
  // interrupt: a line interrupt between the write and the DMA saved the CPU's registers over it, and
  // an MPE started at an address with no program, or went on running while its program was replaced.
  // Interrupts are masked as in the firmware's DMA routine ($8078E6E0, st_s #$88,intctl) before the
  // word is used and allowed after the DMA (st_s #$44,intctl); all their callers run with interrupts
  // allowed. Register moves in place of long constants make room.
  { 0x119F2, "8c00000cdd48922ab7008000000188000900dc0089008064dd408100c9408100", // read
    "95e8be048c00000cdd48922ab700000188000900dc00c84095e4be0281008100" },
  { 0x11A68, "89008064dd008100cd0b9801b7298000800089008064dc408c00000cdd089228b70088000800dc0003a1", // write
    "95e8be0489008064dc40cc4b9801b7298c00000cdd0881009228b70088000800dc0003a195e4be028100" },
  { 0x11ABA, "800080008100", "800095e8be04" }, // stop
  { 0x11AE2, "8100cd1d9801b72989008064dc408c00000cdd089228b70088000800dc00890280000401",
    "cd1d9801b72909028c00000cdd089228b70088000800dc0089028000040195e4be028100" },
  { 0x11BB8, "800089008064dfa09508b6048100cfa89b9eb7298c00000cdd88890280079a1eb0218000922cb70088000800dc0089008064dc40", // start
    "95e8be049508b60489008064dfa0cfa8800080009b9eb7298c00000cdd888000890280079a1eb021922cb70088000800dc000ba2" },
  { 0x11CB6, "8000800088000800dc0089008064dc40", "800088000800dc000ba295e4be028100" },
};
// $20300398 in section iram1as of the presentation engine, MPE1's routine that sends a packet. The
// notice that starts the picture (from $20300264) went to MPE3 once, without a look at the failed
// bit: with MPE3's receive buffer full it was lost and the screen stayed black. The packet is sent
// until MPE3 takes it (or #$2000,r4, the retry bit of commctl).
constexpr FirmwareFix sendFix = { 0x398, "9705ba8f9784ba8f81009401bb84e15c8100f23081008100",
  "9705ba8f9824b5539784ba8f81009401bb84e15c8100f231" };

// $805E63FC in section text of the presentation engine, which waits for an audio CD to reach the
// position it plays from. It took the position when the disc's Q channel gave the track that the
// player had worked out from the table of contents, in a window of 75 frames after the target. In the
// pause before a track the two never agree: Q already gives the track that follows, with index 0, as
// the Red Book has it. A CD resumed there stayed silent, sought again every 10 s. The branch on another
// track (bra ne) goes; the window alone decides.
constexpr FirmwareFix resumeFix = { 0x463F6, "9800b8271f40e82481008c03", "9800b8271f40810081008c03" };

// $805E0B00-$805E1374 in the same section: routines that leave a disc command to the timer interrupt,
// in a list at $80634624, and wait for it. Ten of the 34 wrote the command's number, which starts it,
// before its arguments: an interrupt in between ran it with those of the command before. With command
// 29, which comes before a program is read, Doom's first read then brought 1 sector in place of 64,
// and the player's watchdog sent it back to its menu. The number is written last. No
// instruction may cross a line of 32 bytes, hence the order of the others.
constexpr FirmwareFix commandFix = { 0x4117C, // command 29
  "955db600cd8a9a1cb02b999cb02acd419b1cb03dcd629a9cb02acd439b9cb02b8000cfa488000001981cb028cd65cd06",
  "9a1cb02b999cb02acd419b1cb03dcd629a9cb02acd439b9cb02bcfa488000001981cb028cd65cd06955db600cd8a8000" };
// The other nine have not been seen to fail: Firmware Fixes: Aggressive only
constexpr FirmwareFix commandFixes[] = {
  { 0x40B16, "dd4bcf8a998cb02acd41", "998cb02acd41dd4bcf8a" }, // command 11
  { 0x40EE0, "9556b600cf8a998cb02acd41", "998cb02acd419556b600cf8a" }, // 22
  { 0x40FC0, "9557b600cf8a9a0cb02b998cb02acd41cd62", "9a0cb02b998cb02acd41cd629557b600cf8a" }, // 23
  { 0x41072, "955ab600cf8a9a0cb02b998cb02acd41cd62", "998cb02acd41955ab6009a0cb02bcd62cf8a" }, // 26
  { 0x4111C, "955cb600cd8a9a1cb02b999cb02acd419a9cb02acd62cd43", "9a1cb02b999cb02acd419a9cb02acd62cd43955cb600cd8a" }, // 28
  { 0x411F6, "955eb600cd8a9a1cb02b999cb02acd419b1cb03dcd629a9cb02acd43cfa4", // 30
    "9a1cb02b999cb02acd419b1cb03dcd629a9cb02acd43cfa4955eb600cd8a" },
  { 0x412AA, "9540b601cf8a998cb02acd41", "998cb02acd419540b601cf8a" }, // 32
  { 0x41300, "9541b601cf8a9a0cb02b998cb02acd41cd62", "9a0cb02b998cb02acd41cd629541b601cf8a" }, // 33
  { 0x4135A, "9542b601cd8a9a1cb02b999cb02acd419a9cb02acd62cd43", "9a1cb02bcd62999cb02acd419a9cb02acd439542b601cd8a" }, // 34, a read
};

// The sections of the presentation engine are deflate streams in the flash. probes: the effort with
// which the corrected one fits in the space of the original.
struct PackedSection { uint32 offset, deflated, size; int probes; };
constexpr PackedSection PE_IRAM1AS = { 0x94C20, 824, 1096, 4 };
constexpr PackedSection PE_TEXT = { 0x60780, 163300, 431736, 256 };

bool ApplyFix(uint8* const data, const uint32 size, const FirmwareFix& fix)
{
  uint8 before[64], after[64];
  const uint32 length = HexBytes(fix.before, before);
  if(HexBytes(fix.after, after) != length || fix.offset + length > size || memcmp(data + fix.offset, before, length))
    return false;
  memcpy(data + fix.offset, after, length);
  return true;
}

bool ApplySendFix(uint8* const section, const uint32 size) { return ApplyFix(section, size, sendFix); }

// Each by itself: the others hold if one doesn't
bool ApplyTextFixes(uint8* const text, const uint32 size)
{
  const bool resume = ApplyFix(text, size, resumeFix), command = ApplyFix(text, size, commandFix);
  if(!resume)
    fprintf(stderr, "N501: the firmware differs; an audio CD resumed in a pause stays silent\n");
  if(!command)
    fprintf(stderr, "N501: the firmware differs; a game's start can go back to the menu\n");
  if(n501Settings.fixes >= 2)
    for(const FirmwareFix& fix : commandFixes)
      if(!ApplyFix(text, size, fix))
        fprintf(stderr, "N501: the firmware differs at $%X; its disc command is not corrected\n", N501_PLAYER_TEXT + fix.offset);
  return resume || command;
}

// The section's stream with its fixes; empty if the section differs
std::vector<uint8> CorrectedSection(const uint8* const flash, const uint32 size, const PackedSection& packed, bool (*apply)(uint8*, uint32))
{
  std::vector<uint8> section(packed.size + 1), deflated(packed.deflated);
  if(packed.offset + packed.deflated > size ||
     tinfl_decompress_mem_to_mem(section.data(), section.size(), flash + packed.offset, packed.deflated, 0) != packed.size ||
     !apply(section.data(), packed.size))
    return {};
  deflated.resize(tdefl_compress_mem_to_mem(deflated.data(), deflated.size(), section.data(), packed.size, packed.probes));
  return deflated;
}
} // namespace

// All of them or none
static bool N501PatchStart(uint8* const flash, const uint32 size)
{
  const std::vector<uint8> notice = CorrectedSection(flash, size, PE_IRAM1AS, ApplySendFix);
  bool ok = !notice.empty();
  uint32 done = 0;
  while(ok && done < std::size(firmwareFixes))
    if((ok = ApplyFix(flash, size, firmwareFixes[done])))
      done++;
  if(!ok)
  {
    while(done)
    {
      const FirmwareFix& fix = firmwareFixes[--done];
      HexBytes(fix.before, flash + fix.offset);
    }
    fprintf(stderr, "N501: the firmware differs; its start is not corrected\n");
    return false;
  }
  memcpy(flash + PE_IRAM1AS.offset, notice.data(), notice.size());
  return true;
}

static bool N501PatchText(uint8* const flash, const uint32 size)
{
  const std::vector<uint8> text = CorrectedSection(flash, size, PE_TEXT, ApplyTextFixes);
  if(text.empty())
  {
    fprintf(stderr, "N501: the firmware differs; its presentation engine is not corrected\n");
    return false;
  }
  memcpy(flash + PE_TEXT.offset, text.data(), text.size());
  return true;
}

void N501CorrectPlayerText(uint8* const text)
{
  if(n501Settings.fixes)
    ApplyTextFixes(text, PE_TEXT.size);
}

// The NUON program on a disc (NUON.RUN) is signed; the firmware's ring at $8079BBFC (flash $1CC5C)
// holds one key for them, VM Labs Application Signing Key 2000-02-18 (key ID F45346AF23C0CC1A),
// which signs the US and European discs. Korean discs are signed with key 06091C3328159818, which
// it lacks. The verifier at $807992D4 (flash $1A334) reports a bad signature by returning a code in
// the delay slot of the branch that leaves: 1 when the signature block fails its first check
// ($80799334, flash $1A394, mv_s #1,r0), 2 when the disc's key is not in the ring ($80799358, flash
// $1A3B8, mv_s #2,r0). Writing 0 over the code makes that path report a valid signature instead.
// Auto clears the key code; Allow Foreign Region clears both. A signature the firmware does accept is
// still verified, and the program's content is always checked afterwards. The same verifier checks
// the player's own signed files, at $80786B80.
struct DiscSignaturePatch { uint32 offset; uint8 code; };
constexpr DiscSignaturePatch discSignaturePatches[] = {
  { 0x1A3B8, 0x02 }, // key not in the ring: Auto and Allow Foreign Region
  { 0x1A394, 0x01 }, // signature not recognised: Allow Foreign Region only
};

static bool N501PatchDiscKeys(uint8* const flash, const uint32 size)
{
  const uint32 count = n501Settings.discAccept >= 2 ? 2 : n501Settings.discAccept;
  for(uint32 i = 0; i < count; i++)
  {
    const DiscSignaturePatch& patch = discSignaturePatches[i];
    if(patch.offset + 2 > size || flash[patch.offset] != 0xDC || flash[patch.offset + 1] != patch.code)
    {
      fprintf(stderr, "N501: the firmware's signature check differs at flash $%X; NUON Disc Region not applied\n", patch.offset);
      return false;
    }
    flash[patch.offset + 1] = 0x00; // mv_s #0,r0
  }
  if(count)
    fprintf(stderr, "N501: NUON disc signatures accepted (%s)\n",
            n501Settings.discAccept >= 2 ? "any unrecognised signature (foreign region)" : "keys the firmware lacks");
  return true;
}

// $8078AA20 (flash $BAC0), the firmware's controller scan: after the eight slots of its Controller
// array ($807B844C) it marks slot 0 present (status bit) and gives it the infrared remote's
// properties, $100003, at power on and at every scan, with or without a key from the remote. Games
// that count controllers count it (Merlin Racing offers a second player with one pad). Infrared
// Remote: Not Connected leaves slot 0 as the scan found it, empty as with the Nuance BIOS: the two
// stores become nops. The remote's keys still reach the player through the front panel.
constexpr FirmwareFix remoteFixes[] = {
  { 0xBAF6, "cceac8ea", "8100c8ea" },         // st_s r10,(r7): the status bit
  { 0xBB08, "ccea97fcb410", "810097fcb410" }, // st_s r10,(r7): the properties
};

static bool N501PatchRemote(uint8* const flash, const uint32 size)
{
  uint32 done = 0;
  while(done < std::size(remoteFixes) && ApplyFix(flash, size, remoteFixes[done]))
    done++;
  if(done == std::size(remoteFixes))
    return true;
  while(done)
  {
    const FirmwareFix& fix = remoteFixes[--done];
    HexBytes(fix.before, flash + fix.offset);
  }
  fprintf(stderr, "N501: the firmware's controller scan differs; the infrared remote stays connected\n");
  return false;
}

bool N501PatchFirmware(uint8* const flash, const uint32 size)
{
  if(!n501Settings.remote)
    N501PatchRemote(flash, size);
  if(n501Settings.fixes)
  {
    N501PatchStart(flash, size);
    N501PatchText(flash, size);
  }
  else
    fprintf(stderr, "N501: Firmware Fixes off: the firmware's own faults stay\n");
  const bool keys = N501PatchDiscKeys(flash, size);
  if(!n501Settings.regionMask && !n501Settings.pal)
    return keys;
  uint8 before[32];
  for(const FirmwarePatch& patch : firmwarePatches)
  {
    const uint32 length = HexBytes(patch.before, before);
    if(patch.offset + length > size || memcmp(flash + patch.offset, before, length))
    {
      fprintf(stderr, "N501: the firmware's HAL differs at flash $%X; DVD region and PAL not applied\n", patch.offset);
      return false;
    }
  }
  const uint32 region = n501Settings.regionMask ? n501Settings.regionMask : 1;
  const uint32 systems = n501Settings.pal ? 3 : 1;
  for(const FirmwarePatch& patch : firmwarePatches)
  {
    uint8* const p = flash + patch.offset;
    switch(patch.kind)
    {
      case FirmwarePatch::Region14: PutMoveImmediate(p, 14, region); break;
      case FirmwarePatch::Same: PutBE16(p, 0x99C9); break; // or r14,>>r9,r10
      case FirmwarePatch::Systems: PutOrImmediate(p, systems); break;
      case FirmwarePatch::One: PutOrImmediate(p, 1); break;
      case FirmwarePatch::Region6:
        memmove(p, p + 2, 22);
        PutMoveImmediate(p + 22, 6, region);
        break;
    }
  }
  fprintf(stderr, "N501: firmware HAL set to DVD region mask $%02X, %s\n", region, n501Settings.pal ? "NTSC and PAL" : "NTSC");
  return keys;
}

void HAL_TransferState(StateIO& io)
{
  io.values(settings);
  io.values(nv);
  io.fields(bNVLoaded, bNVReadOnly, fileTvSystem, n501Settings.regionMask, n501Settings.pal, n501Settings.discAccept, n501Settings.fixes);
  {
    std::lock_guard<std::mutex> lock(irLock);
    io.values(irQueue);
    io.fields(irHead, irCount);
    if(irHead >= IR_QUEUE_SIZE || irCount > IR_QUEUE_SIZE)
    {
      irHead = irCount = 0;
      io.reject();
    }
  }
  io.fields(irMode, frontDisplay.mode, frontDisplay.noDiscTimer, frontDisplayTimer);
  io.values(frontDisplay.cache);
}

void HAL_InstallROMEntries(MPE& mpe)
{
  //the HAL's jump table, as its init copies it to $80006000, is in its section romtext; the HAL
  //goes to $80760000 up, where the emulator's BIOS keeps its own code in place of romtext
  constexpr uint32 ROMTEXT_TABLE = 0x100;
  static const uint32 entries[] = { HAL_IRGETEXTCONTROLEVENT, HAL_IRGENERATEEXTCONTROLEVENT };
  static const char* const skip[] = { "romtext", "HALtab", nullptr };

  uint32 size;
  const uint8* const hal = PlayerROM_File("hal", size);
  if(!hal || size < 20)
    return;
  const uint8* romtext = nullptr;
  uint32 romtextSize = 0;
  const uint32 nscns = ReadBE16(hal + 2);
  for(uint32 i = 0, sh = 20 + ReadBE16(hal + 16); i < nscns && sh + 44 <= size; i++, sh += 44)
  {
    const uint32 sectionSize = ReadBE32(hal + sh + 16);
    const uint32 scnptr = ReadBE32(hal + sh + 20);
    if(strncmp((const char*)hal + sh, "romtext", 8) == 0 && !(ReadBE32(hal + sh + 40) & 0x00010000) &&
       scnptr <= size && sectionSize <= size - scnptr)
    {
      romtext = hal + scnptr;
      romtextSize = sectionSize;
    }
  }
  if(!romtext || romtextSize < ROMTEXT_TABLE + (HAL_NAMED_ENTRIES << 3) || !mpe.LoadCoffBuffer(hal, size, skip))
    return;
  for(const uint32 offset : entries)
    memcpy(nuonEnv.GetPointerToMemory(mpe.mpeIndex, HAL_TABLE_START + offset), romtext + ROMTEXT_TABLE + offset, 8);
}

bool HAL_Call(MPE& mpe, const uint32 offset)
{
  int32 result = 0;
  switch(offset)
  {
    case HAL_NVINSTALL:
    case HAL_NVRESET:
    case HAL_NVGETSTATUS:
    case HAL_SIINSTALL:
    case HAL_SIRESET:
    case HAL_SIGETSTATUS:
      break;
    case HAL_BYTECOPY:
    {
      //r0 source, r1 destination, r2 bytes, of any alignment. The HAL's routine stores nothing but
      //the bytes copied, and returns with r0 and r1 after the last ones.
      const uint32 length = mpe.regs[2];
      for(uint32 i = 0; i < length; i++)
        *Guest(mpe, mpe.regs[1] + i) = *Guest(mpe, mpe.regs[0] + i);
      mpe.regs[1] += length;
      mpe.regs[2] = 0;
      result = (int32)(mpe.regs[0] + length);
      break;
    }
    case HAL_NVGETSIZE:
      result = NV_SIZE;
      break;
    case HAL_TRAYNUMOFDISC:
      result = 1;
      break;
    case HAL_TRAYGETSTATUS:
      result = discDrive.trayOpen ? TRAY_OPEN : TRAY_CLOSED;
      break;
    case HAL_TRAYOPEN:
      SetPlayerTray(true);
      break;
    case HAL_TRAYCLOSE:
      SetPlayerTray(false);
      break;
    case HAL_DRIVEDETECTDISKTYPE:
    case HAL_DRIVEGETSTATUS:
      //detection done, drive ready
      break;
    case HAL_DRIVECONTROL:
      if (auto cd = PlayerROM_Cd()) {
        if (mpe.regs[0] == 3) cd->RewindToc();
        if (mpe.regs[0] == 5) {
          const auto q = cd->PositionQ();
          memcpy(Guest(mpe,mpe.regs[1]),q.data(),q.size());
        }
        if (mpe.regs[0] == DRIVE_CONTROL_SUBCODE) {
          const auto reply = cd->ReadToc();
          memcpy(Guest(mpe,mpe.regs[1]),reply.data(),reply.size());
        }
        break;
      }
      if(mpe.regs[0] == DRIVE_CONTROL_SUBCODE)
        memset(Guest(mpe, mpe.regs[1]), 0xFF, DRIVE_SUBCODE_SIZE);
      break;
    case HAL_IRINSTALL:
    case HAL_IRRESET:
    case HAL_IRSETPOLLRATE:
      break;
    case HAL_IRFLUSH:
    {
      std::lock_guard<std::mutex> lock(irLock);
      irCount = 0;
      break;
    }
    case HAL_IRSETMODE:
      if(mpe.regs[0] > 3)
        result = -1;
      else
        irMode = mpe.regs[0];
      break;
    case HAL_IRGETMODE:
      result = (int32)irMode;
      break;
    case HAL_FLINSTALL:
      frontDisplay.Install();
      break;
    case HAL_FLRESET:
      frontDisplay.Reset();
      break;
    case HAL_FLSETMODE:
      result = frontDisplay.SetMode(mpe.regs[0]);
      break;
    case HAL_FLGETMODE:
      result = (int32)frontDisplay.Mode();
      break;
    case HAL_FLSENDRAW:
      break;
    case HAL_FLUPDATE:
      frontDisplayTimer += FIELD_TIMER_TICKS;
      result = frontDisplay.Update(Guest(mpe, mpe.regs[0]), SamsungFrontPanelReceive, true, frontDisplayTimer);
      break;
    case HAL_IRGETSTATUS:
    {
      std::lock_guard<std::mutex> lock(irLock);
      result = (irCount != 0) ? 1 : 0;
      break;
    }
    case HAL_IRGETKEY:
    {
      std::lock_guard<std::mutex> lock(irLock);
      if(irCount == 0)
        result = -1;
      else
      {
        uint8* const p = Guest(mpe, mpe.regs[0]);
        p[0] = 0;
        p[1] = irQueue[irHead];
        irHead = (irHead + 1) % IR_QUEUE_SIZE;
        irCount--;
      }
      break;
    }
    case HAL_NVREAD:
    case HAL_NVWRITE:
    {
      //r0 buffer, r1 EEPROM offset, r2 length
      const uint32 start = mpe.regs[1];
      const uint32 length = mpe.regs[2];
      if(start > NV_SIZE || length > NV_SIZE - start)
      {
        result = -2;
        break;
      }
      LoadNV();
      if(offset == HAL_NVREAD)
        memcpy(Guest(mpe, mpe.regs[0]), &nv[start], length);
      else
      {
        memcpy(&nv[start], Guest(mpe, mpe.regs[0]), length);
        StoreNV();
      }
      break;
    }
    case HAL_SILOADSETTINGS:
      result = HAL_SILoadSettings();
      break;
    case HAL_SISTORESETTINGS:
      result = HAL_SIStoreSettings();
      break;
    case HAL_SILOADDEFAULTSETTINGS:
      result = HAL_SILoadDefaultSettings();
      break;
    case HAL_SIGETSETTINGLENGTH:
    {
      uint32 length = 0;
      result = HAL_SIGetSettingLength(mpe.regs[0], length);
      if(result == 0)
        PutGuest32(mpe, mpe.regs[1], length);
      break;
    }
    case HAL_SIGETSETTING:
      result = HAL_SIGetSetting(mpe.regs[0], Guest(mpe, mpe.regs[1]), mpe.regs[2]);
      break;
    case HAL_SISETSETTING:
      result = HAL_SISetSetting(mpe.regs[0], Guest(mpe, mpe.regs[1]), mpe.regs[2]);
      break;
    default:
      if((offset >> 3) < HAL_NAMED_ENTRIES && !bReported[offset >> 3])
      {
        bReported[offset >> 3] = true;
        const char* const name = HAL_EntryName(offset);
        fprintf(stderr, "HAL: %s ($%03X) not modelled: r0=%08X r1=%08X r2=%08X r3=%08X\n", name ? name : "?", (unsigned)offset,
          (unsigned)mpe.regs[0], (unsigned)mpe.regs[1], (unsigned)mpe.regs[2], (unsigned)mpe.regs[3]);
      }
      return false;
  }
  mpe.regs[0] = (uint32)result;
  return true;
}

// BIOS settings calls. Setting numbers with $71 in the top byte are the BIOS's own (none here).
constexpr uint32 BIOS_SETTING_TAG = 0x71000000;

void GetSystemSettingsB(MPE& mpe)
{
  PutGuest32(mpe, mpe.regs[0], 0);
  PutGuest32(mpe, mpe.regs[1], 0);
  mpe.regs[0] = 0;
}

void GetSystemSetting(MPE& mpe)
{
  const uint32 id = mpe.regs[0];
  mpe.regs[0] = ((id & 0xFF000000U) == BIOS_SETTING_TAG) ? EINVAL : (uint32)HAL_SIGetSetting(id, Guest(mpe, mpe.regs[1]), mpe.regs[2]);
}

void SetSystemSetting(MPE& mpe)
{
  const uint32 id = mpe.regs[0];
  mpe.regs[0] = ((id & 0xFF000000U) == BIOS_SETTING_TAG) ? EINVAL : (uint32)HAL_SISetSetting(id, Guest(mpe, mpe.regs[1]), mpe.regs[2]);
}

void GetSystemSettingLength(MPE& mpe)
{
  const uint32 id = mpe.regs[0];
  uint32 length = 0;
  const int32 result = ((id & 0xFF000000U) == BIOS_SETTING_TAG) ? EINVAL : HAL_SIGetSettingLength(id, length);
  if(result == 0)
    PutGuest32(mpe, mpe.regs[1], length);
  mpe.regs[0] = (uint32)result;
}

void LoadSystemSettings(MPE& mpe)
{
  mpe.regs[0] = (uint32)HAL_SILoadSettings();
}

void StoreSystemSettings(MPE& mpe)
{
  mpe.regs[0] = (uint32)HAL_SIStoreSettings();
}

void LoadDefaultSystemSettings(MPE& mpe)
{
  mpe.regs[0] = (uint32)HAL_SILoadDefaultSettings();
}
