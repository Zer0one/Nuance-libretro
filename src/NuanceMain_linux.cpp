// Standalone entry point for Linux and macOS
#ifndef _WIN32

#include "basetypes.h"
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include "gl_headers.h"
#include <mutex>
#include <unistd.h>
#include <sys/stat.h>

#include "byteswap.h"
#include "Utility.h"
#include "comm.h"
#include "GLWindow.h"
#include "audio.h"
#include "mpe.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"
#include "NuanceRes.h"
#include "joystick.h"
#include "video.h"
#include "ExecuteMEM.h"
#include "timer.h"
#include "Bios.h"
#include "NuanceUI.h"
#include "archive.h"
#include "liveaudio.h"
#include "MachineScheduler.h"

#ifdef NUANCE_MAC_STANDALONE
#include <filesystem>
#include "a64_emit.h"
#include "AriesBoard.h"
#include "CdMedium.h"
#include "file.h"
#include "hal_n501.h"
#include "media.h"
#include "NuanceMac.h"
#include "player_rom.h"
#include "PlayerDisc.h"
#endif

NuonEnvironment nuonEnv;

extern ControllerData *controller;
extern std::mutex gfx_lock;
extern VidChannel structMainChannel, structOverlayChannel;
extern bool bOverlayChannelActive, bMainChannelActive;
extern vidTexInfo videoTexInfo;

extern void SDL2_SwapWindow();

bool bQuit = false;
bool bRun = false;
std::string g_ISOPath;          // path to mounted ISO (for reading data files)
std::string g_ISOPrefix;        // NUON directory name inside ISO (e.g. "NUON")
std::string g_LastLoadedPath;   // original argv path (for Reset → re-Load same game)
static bool load4firsttime = true;

GLWindow display;

static bool GetMPERunStatus(const uint32 which)
{
  return (nuonEnv.mpe[which & 0x03].mpectl & MPECTRL_MPEGO) != 0;
}

static void SetMPERunStatus(const uint32 which, const bool run)
{
  if(run)
    nuonEnv.mpe[which & 0x03].mpectl |= MPECTRL_MPEGO;
  else
    nuonEnv.mpe[which & 0x03].mpectl &= ~MPECTRL_MPEGO;
}

static void ExecuteSingleStep()
{
  nuonEnv.mpe[3].ExecuteSingleStep();
  nuonEnv.mpe[2].ExecuteSingleStep();
  nuonEnv.mpe[1].ExecuteSingleStep();
  nuonEnv.mpe[0].ExecuteSingleStep();
  if(nuonEnv.pendingCommRequests)
    DoCommBusController();
}

void StopEmulation(int mpeIndex)
{
  bRun = false;
}

bool OnDisplayPaint(WPARAM, LPARAM)
{
  if(bRun)
    RenderVideo(display.clientWidth, display.clientHeight);
  else
    glClear(GL_COLOR_BUFFER_BIT);

#ifndef NUANCE_MAC_STANDALONE
  NuanceUI_Render();
#endif

  SDL2_SwapWindow();
  return true;
}

// NuanceUI_TogglePause defined in NuanceUI.cpp

bool OnDisplayResize(uint16 width, uint16 height)
{
  glViewport(0, 0, width, height);
  glMatrixMode(GL_PROJECTION);
  glLoadIdentity();
  glOrtho(0.0, 1.0, 0.0, 1.0, -1.0, 1.0);
  glMatrixMode(GL_MODELVIEW);
  glLoadIdentity();
  glDisable(GL_BLEND);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_ALPHA_TEST);
  glDisable(GL_LIGHTING);
  glDisable(GL_FOG);
  glClear(GL_COLOR_BUFFER_BIT);
  OnDisplayPaint(0, 0);
  return false;
}

static void ApplyControllerState(const unsigned int slot, const uint16 buttons, const int8 analogX, const int8 analogY)
{
#ifdef NUANCE_MAC_STANDALONE
  // The board's controller bus takes the pad of each port, not the BIOS's controller slots: players 1
  // and 2. Z's remote slot (0) is player 1's pad there, as the remote is the keyboard.
  if (nuonEnv.executePlayerFlash) {
    for (unsigned port = 0; port < NUON_GAMEPAD_PORTS; ++port)
      if (slot == PlayerSlot(port) || (port == 0 && slot == 0)) {
        AriesControllerBus::Input &input = AriesControllerInput(port);
        input.buttons = buttons;
        input.x = uint8(0x80 + analogX); // the bus counts down from the top
        input.y = uint8(0x80 - analogY);
      }
    return;
  }
#endif
  if (controller && (slot < NUM_CONTROLLER_SLOTS))
  {
    controller[slot].buttons = SwapBytes(buttons);
    controller[slot].d1.xAxis = analogX;
    controller[slot].d2.yAxis = analogY;
  }
}

static void Run()
{
  uint32 bpAddr = 0;
  FILE* inFile;
  if (fopen_s(&inFile, "breakpoint.txt", "r") == 0) {
    fscanf(inFile, "%x", &bpAddr);
    fclose(inFile);
  }
  for (int i = 0; i < 4; i++)
    nuonEnv.mpe[i].breakpointAddress = bpAddr;
  bRun = true;
}

#ifdef NUANCE_MAC_STANDALONE
// [System] N501 (LLE): the Samsung DVD-N501 board boots the NIC11 flash itself, as the libretro
// core's BIOS Samsung DVD-N501 does (AriesBoard.h).
static std::vector<uint8> playerFlash;

static void ResetGuest(const bool bootMiniBios, const bool preserveExternalRam)
{
  InstallGuestFiles({});
  MediaResetForReload();
  nuonEnv.CloseAudio();
  VideoReset();
  controller = nullptr;
  StartNewClockEpoch();
  nuonEnv.MPE3wait_fieldCounter = 0;
  nuonEnv.Init(bootMiniBios, preserveExternalRam);
}

// A chip reset comes from the firmware and keeps the drive, its disc and the front panel.
static void ResetPlayerBoard(const bool chipReset)
{
  const uint32 debugConfig = BeginSamsungBoardReset(chipReset, g_LastLoadedPath, playerFlash);
  ResetGuest(false, chipReset);
  FinishSamsungBoardReset(chipReset, debugConfig);
}

// The NIC11 image of [PlayerROM], with the core's checks and messages (in the log)
static bool ReadPlayerFlash(std::vector<uint8> &flash)
{
  if (ReadSamsungFlash(nuonEnv.playerROMFile, flash) == SamsungFlashRead::Ok)
    return true;
  fprintf(stderr, "Samsung DVD-N501: incorrect NIC11 flash image (expected XAA v1.2): %s\n", nuonEnv.playerROMFile.c_str());
  return false;
}

// As in the core: the player's settings file, in the data directory with the firmware's name and .nv,
// made on the first start from [PlayerEEPROM], which is never written, or from the factory settings
static void PreparePlayerSettings()
{
  std::error_code error;
  const std::filesystem::path folder = std::filesystem::current_path(error);
  const std::string file = error ? std::string()
    : (folder / std::filesystem::path(nuonEnv.playerROMFile).filename()).string() + ".nv";
  switch (N501PrepareSettingsFile(file, nuonEnv.playerEEPROMFile)) {
    case N501SettingsFile::Kept: break;
    case N501SettingsFile::FromImage:
      fprintf(stderr, "Samsung DVD-N501: player settings made from [PlayerEEPROM] in %s\n", file.c_str());
      break;
    case N501SettingsFile::Factory:
      fprintf(stderr, "Samsung DVD-N501: no valid [PlayerEEPROM] image, factory settings in use, made in %s\n", file.c_str());
      break;
    case N501SettingsFile::Unusable:
      fprintf(stderr, "Samsung DVD-N501: player settings file %s not usable, settings not saved.\n", file.c_str());
      break;
  }
}

static void StartPlayerFull(std::vector<uint8> &flash)
{
  // The board's flash holds the firmware now: the games' flash is kept in its file.
  nuonEnv.flashEEPROM.SuspendMacPersistence();
  playerFlash.swap(flash);
  n501PalRaster = n501Settings.pal;
  LoadSamsungEeprom(nuonEnv.playerEEPROMFile);
  ResetPlayerBoard(false);
}

// The Samsung DVD-N501 board's audio goes to the host output.
static void PlayPlayerAudio()
{
  nuonEnv.OpenHostAudio(AriesAudioRate());
  int16_t frames[2048];
  while (const unsigned count = DrainAriesAudio(frames, 1024))
    if (!nuonEnv.WriteHostAudio(frames, count))
      break;
}

static void PollPlayerRemote()
{
  int keys[32];
  const uint16 pad = nuonEnv.executePlayerFlash ? AriesControllerInput(0).buttons
    : controller ? SwapBytes(controller[PlayerSlot(0)].buttons) : 0;
  PollPlayerRemoteKeys(keys, MacHeldKeys(keys, 32), pad);
}

// As in the core: the player stores its settings only when switched off, so before its content closes
// the app presses POWER and runs the player until it is off (AriesBoard.h), at most 10 s of machine time.
static void SwitchPlayerOff()
{
  if (!bRun || !PlayerFirmwareRunning() || PlayerSwitchedOff())
    return;
  if (!SwitchPlayerOffBeforeClose([] {
        MachineFieldOptions options;
        options.fastForward = true; // as fast as the host runs it
        options.fastClockRate = 1000.0;
        return RunMachineField(options) == MachineFieldEnd::Field;
      }, 10.0))
    fprintf(stderr, "Samsung DVD-N501: the player did not store its settings before closing.\n");
}
#endif

#ifdef NUANCE_MAC_STANDALONE
// The content's discs for the Disc menu (AriesBoard.h), as in the core
static SamsungDiscList contentDiscs;

static bool StartDisc(const char* file);

bool Load(const char* file)
{
  if (!file) return false;
  SamsungDiscList discs;
  if (!discs.Open(file)) {
    fprintf(stderr, "No disc in %s\n", file);
    return false;
  }
  if (!StartDisc(discs.Path(0).c_str()))
    return false;
  contentDiscs = std::move(discs);
  const std::string path = contentDiscs.Path(0);
  SamsungSetDiscNumber(path, path.empty() ? ~0u : 0);
  return true;
}

// POWER in standby or a restart: the disc on the tray goes in, as in the core
static void RestartPlayer()
{
  const unsigned disc = contentDiscs.Index();
  const std::string path = contentDiscs.Path(disc);
  if (StartDisc(path.c_str()))
    SamsungSetDiscNumber(path, path.empty() ? ~0u : disc);
}

bool MacTrayAvailable() { return bRun && PlayerFirmwareRunning() && !PlayerSwitchedOff(); }
bool MacTrayOpen() { return MacTrayAvailable() && SamsungTrayReportedOpen(); }
bool MacSetTrayOpen(bool open) { return MacTrayAvailable() && SamsungTraySetEjectState(open); }
unsigned MacDiscCount() { return contentDiscs.Count(); }
unsigned MacDiscIndex() { return contentDiscs.Index(); }
std::string MacDiscLabel(unsigned index) { return contentDiscs.Label(index); }
bool MacSelectDisc(unsigned index) { return MacTrayOpen() && contentDiscs.Select(index); }

bool MacLoadNewDisc(const char* path)
{
  const bool wasOpen = MacTrayOpen();
  if (!wasOpen && !MacSetTrayOpen(true))
    return false;
  const bool added = contentDiscs.Add(path) && contentDiscs.Select(contentDiscs.Count() - 1);
  if (!wasOpen)
    MacSetTrayOpen(false);
  return added;
}

static bool StartDisc(const char* file)
#else
bool Load(const char* file)
#endif
{
  if (!file) return false;
#ifdef NUANCE_MAC_STANDALONE
  SwitchPlayerOff(); // the content closes
#endif
  g_LastLoadedPath = file;   // remember for Reset → re-Load

#ifdef NUANCE_MAC_STANDALONE
  static bool s_loadedOnce = false;
  const std::string& playerROM = nuonEnv.playerROMFile;
  std::string actualFile;
  // Without the firmware's dump Nuance BIOS (Game Only) runs, as in the core
  FILE* const dump = nuonEnv.samsungSystem ? fopen(playerROM.c_str(), "rb") : nullptr;
  if (dump)
    fclose(dump);
  else if (nuonEnv.samsungSystem)
    fprintf(stderr, "%s requires a BIOS dump. Using BIOS: Nuance BIOS (Game Only)\nNo dump at [PlayerROM]: %s\n",
            nuonEnv.samsungHle ? "Nuance BIOS + Samsung Player" : "Samsung DVD-N501", playerROM.c_str());
  if (dump) {
    // [System] NUON_PLAYER or N501: every disc goes to the player, games too, as in the core
    std::vector<uint8> flash;
    if (!ReadPlayerFlash(flash))
      return false;
    if (!nuonEnv.samsungHle && *file && !OpenPlayerDisc(file)) {
      fprintf(stderr, "Program without a disc not supported with BIOS: Samsung DVD-N501 (Full Player Experience)\n");
      return false;
    }
    PreparePlayerSettings();
    PlayerPowerOn();
    if (!nuonEnv.samsungHle) {
      // LLE: the board reads the disc through its own drive; the HAL model's disc stays empty.
      PlayerROM_SetDisc(std::string());
      g_ISOPath.clear();
      g_ISOPrefix.clear();
      StartPlayerFull(flash);
      s_loadedOnce = true;
      Run();
      return true;
    }
    // HLE: the player on the emulator's BIOS and HAL
    if (auto cd = CdMedium::Open(file)) {
      PlayerROM_SetDisc(file, std::move(cd));
      actualFile = playerROM;
    } else if (!ResolveGameFile(file).empty() && !g_ISOPath.empty()) {
      PlayerROM_SetDisc(g_ISOPath);
      actualFile = playerROM;
    }
  } else {
    // [System] NUON, Nuance BIOS (Game Only), plays NUON games only: the official [PlayerROM] routing is off
    // (a path without a file plays nothing; it stays for the next content)
    if (!nuonEnv.samsungSystem)
      nuonEnv.playerROMFile.clear();
    actualFile = ResolveGameFile(file);
    const char *kind = actualFile.empty() ? PlayerOnlyDiscKind(file)
                     : IsEnhancedMovieProgram(actualFile) ? "NUON Enhanced DVD" : nullptr;
    if (kind) {
      fprintf(stderr, "%s Playback not supported with BIOS: Nuance BIOS (Game Only)\n", kind);
      return false;
    }
  }
#else
  const std::string actualFile = ResolveGameFile(file);
#endif
  if (actualFile.empty()) {
    fprintf(stderr, "Cannot resolve / extract: %s\n", file);
    return false;
  }

#ifdef NUANCE_MAC_STANDALONE
  if (nuonEnv.executePlayerFlash) {
    // Back from the player's board to the Nuance BIOS.
    ClearSamsungMedia();
    playerFlash.clear();
    n501PalRaster = false;
    ResetGuest(true, false);
  } else if (s_loadedOnce)
    nuonEnv.ResetForReload();
  if (!nuonEnv.flashEEPROM.MacPersistenceEnabled())
    nuonEnv.flashEEPROM.EnableMacPersistence();
#else
  static bool s_loadedOnce = false;
  if (s_loadedOnce)
    nuonEnv.ResetForReload();
#endif

  // Try loading as NUONROM-DISK/Bles first, then as raw COFF
  bool bSuccess = nuonEnv.mpe[3].LoadNuonRomFile(actualFile.c_str());
  if (!bSuccess) {
    bSuccess = nuonEnv.mpe[3].LoadCoffFile(actualFile.c_str());
    if (!bSuccess) {
      fprintf(stderr, "Cannot open file or Invalid COFF/NUONROM-DISK/Bles file: %s\n", actualFile.c_str());
      return false;
    }
  }
  fprintf(stderr, "Loaded successfully: %s\n", actualFile.c_str());

  if (bSuccess) {
    nuonEnv.SetDVDBaseFromFileName(actualFile.c_str());
    nuonEnv.mpe[3].Go();
    s_loadedOnce = true;
    Run();
    return true;
  }
  return false;
}

int main(int argc, char* argv[])
{
#ifdef NUANCE_MAC_STANDALONE
  // As in the core: the player's settings are the board's EEPROM, in one settings file (PreparePlayerSettings)
  n501BoardSettings = true;
  // Resolve caller-relative paths before entering the per-user data directory.
  std::string gamePath;
  if (argc > 1) {
    std::error_code error;
    gamePath = std::filesystem::absolute(argv[1], error).string();
    if (error) {
      fprintf(stderr, "Could not resolve the game path: %s\n", error.message().c_str());
      return 1;
    }
  }
  if (!PrepareMacDataDirectory())
    return 1;
  nuonEnv.flashEEPROM.EnableMacPersistence();
#endif
#ifdef USE_ASMJIT
  extern bool asmjit_selftest();
  asmjit_selftest();
#endif

  init_supported_CPU_extensions();

  GenerateMirrorLookupTable();
  GenerateSaturateColorTables();

  nuonEnv.Init();

#if defined(NUANCE_MAC_STANDALONE) && defined(USE_A64_JIT)
  if (nuonEnv.compilerOptions.bArm64NativeCode) {
    char result[256];
    const bool passed = A64_JitSelfTest(result, sizeof(result));
    fprintf(stderr, "Arm64 JIT self-test: %s\n", result);
    if (!passed) {
      nuonEnv.compilerOptions.bArm64NativeCode = false;
      fprintf(stderr, "JIT not supported on this machine (self-test failed): the Interpreter runs.\n");
    }
  }
#endif

  display.applyControllerState = ApplyControllerState;
  display.resizeHandler = OnDisplayResize;
  display.paintHandler = OnDisplayPaint;
  bVideoKeep4x3 = nuonEnv.bLockAspect4x3; // picture only; the window itself isn't locked here

  if (!display.Create())
    return 1;

  // Initialize OpenGL viewport
  OnDisplayResize(display.clientWidth, display.clientHeight);

  if (argc > 1) {
#ifdef NUANCE_MAC_STANDALONE
    if (!Load(gamePath.c_str())) {
      display.CleanUp();
      CleanupArchives();
      return 1;
    }
    load4firsttime = false;
#else
    if (Load(argv[1]))
      load4firsttime = false;
#endif
  } else {
    printf("Usage: nuance <rom_file>\n");
    printf("  Supported formats: .run, .cd, .nuon, .cof, .iso, .img, .zip, .7z, .chd\n");
  }

  nuonEnv.videoDisplayCycleCount = 0;
  nuonEnv.MPE3wait_fieldCounter = 0;

  while (!bQuit)
  {
    display.MessagePump();

    if (bRun)
    {
      // One video field of the machine on the 54 MHz scheduler shared with
      // the libretro core: MPEs, communication bus, devices, timers, audio.
      // A system reset comes only from the Samsung firmware, which the
      // standalone does not boot yet.
#ifdef NUANCE_MAC_STANDALONE
      if (RunMachineField({}) == MachineFieldEnd::SystemReset)
        ResetPlayerBoard(true);
      if (PlayerDrivesAriesDevices())
        PlayPlayerAudio();
      if (nuonEnv.trigger_render_video && PlayerFirmwareRunning())
        PollPlayerRemote();
      // POWER in standby: the player starts again, as at power on
      if (TakePlayerPowerOn())
        RestartPlayer();
#else
      if (RunMachineField({}) == MachineFieldEnd::SystemReset)
        bRun = false;
#endif
      if (nuonEnv.trigger_render_video)
        LiveAudio_Poll(); // live audio injection mailbox (liveaudio.h)
    }

    if (nuonEnv.trigger_render_video)
    {
      static uint64 old_time = 0;
      static uint64 old_acc_time = 0;
      static int acc_kcs = 0;
      static uint64 lastPackets = 0;

      const uint64 new_time = useconds_since_start();
      if (new_time - old_acc_time > 2000000) {
        // All packets since the last count: a field can take more than one call of RunMachineField
        const uint64 packets = perf_packets[0] + perf_packets[1] + perf_packets[2] + perf_packets[3];
        acc_kcs = (int)((packets - lastPackets) * 1000 / (double)(new_time - old_acc_time));
        lastPackets = packets;
        old_acc_time = new_time;
      }
      int fps = (old_time != 0) ? (int)(1000000.0 / (double)(new_time - old_time)) : 0;
      old_time = new_time;

      NuanceUI_UpdateTitle(acc_kcs, fps);
      OnDisplayPaint(0, 0);
      nuonEnv.trigger_render_video = false;
    }
    else if (!bRun)
    {
      OnDisplayPaint(0, 0);
      usleep(16000);
    }
  }

#ifdef NUANCE_MAC_STANDALONE
  SwitchPlayerOff(); // the app quits
#endif
  VideoCleanup();
  display.CleanUp();
  CleanupArchives();

  return 0;
}

#endif // !_WIN32
