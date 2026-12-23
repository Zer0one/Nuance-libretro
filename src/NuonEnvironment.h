#ifndef NuonEnvironmentH
#define NuonEnvironmentH

#include "basetypes.h"
#include <climits>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string>
#include <cstdio>
#include <atomic>
#include <algorithm>
#include <vector>
#include "audio.h"
#include "mpe.h"
#include "InputManager.h"
#include "joystick.h"
#include "NuonMemoryManager.h"
#include "SuperBlock.h"
#include "FlashEEPROM.h"

struct ma_device; // to avoid including miniaudio.h

enum class ConfigTokenType
{
  CONFIG_EOF,
  CONFIG_UNKNOWN,
  CONFIG_RESERVED,
  CONFIG_COMMENT,
  CONFIG_VARIABLE_START,
  CONFIG_VARIABLE_FINISH,
  CONFIG_STRING
};

void PE_Pump();

class ControllerButtonMapping final
{
public:
  ControllerButtonMapping(InputManager::InputType t = InputManager::JOYBUT, int i = 0, int si = 0) :
    type(t), idx(i), subIdx(si) {}

  InputManager::InputType type;
  int idx;
  int subIdx;

  bool operator==(const ControllerButtonMapping& o) const { return (type == o.type) && (idx == o.idx) && (subIdx == o.subIdx); }

  // Longest type name is "JOYAXIS" = 7 chars + 2 underscores + 2 ints + terminator
  static const size_t MAPPING_STRING_SIZE = 7 + 2 + (2 * 10) + 1;
  void toString(char* strOut, size_t len) const
  {
    sprintf_s(strOut, len, "%s_%d_%d", InputManager::InputTypeToStr(type), idx, subIdx);
  }

  static bool fromString(char* strIn, ControllerButtonMapping* mapping);
};

// Main-bus SDRAM configuration. Games launched by the Nuance BIOS start
// after memory setup; a player reset starts with the SDRAM disabled.
struct MainDmaConfig
{
  // NIC11 reads the control word, sets 0x7f0080 in its saved copy and writes it back. The bits are
  // kept for the next read: bus arbitration timing is not modeled.
  static constexpr uint32 ControlBits = 0xffffffu;
  uint32 control = 0;
  static constexpr uint32 EnableMemory = 1u << 18;
  uint32 memory = EnableMemory;
  uint32 refresh = 0;
  uint32 mode[2] = {};
};

// Software-visible configuration of the Aries 2 system bus and pin interfaces.
struct AriesBusConfig
{
  // Aries system-bus host receive port (OEM Rev. 26, pp. 173-174).
  // Only the external host can drain this latch. The player path currently
  // has no emulated external host reading the four host_crd registers.
  struct {
    uint32 data[4] = {};
    uint32 source = 0;
    bool full = false;
    bool interruptPending = false;
  } hostReceive;
  static constexpr uint32 SystemMask = 0x1ff4ffd7u;
  static constexpr uint32 MemoryMask = 0x7ff3u;
  static constexpr uint32 GpioMask = 0xfff001ffu;
  static constexpr uint32 SerialAudioMask = 0xf8ffffe0u;
  static bool N501AudioClockSupported(uint32 ctrl)
  {
    // At 12.288 MHz the boot clock configuration supplies 48 kHz frames.
    return (ctrl & 0xc01fd300u) == 0x100u;
  }
  // ACLK cycles for each sample frame: prescaler, bit clock divider and bits of a frame
  // (OEM Rev. 26, pp. 224-226). 0 for the encodings the manual leaves unused.
  static uint32 AudioClockDivider(uint32 ctrl)
  {
    static constexpr uint32 bits[4] = { 64, 48, 32, 0 };
    const uint32 bitScale = (ctrl >> 8) & 3;
    if (bitScale == 3) return 0;
    const uint32 prescale = (ctrl & (1u << 12)) ? 1 : 2 * (((ctrl >> 14) & 0x7fu) + 1);
    return (prescale << bitScale) * bits[ctrl >> 30];
  }
  // Precharge, mode-register set and manual refresh finish synchronously.
  static constexpr uint32 SdramLatchedMask = ~(7u << 15);

  uint32 system = 0x0004ffc0u; // External mode, maximum chip-select lengths.
  uint32 memory = 0;
  uint32 sdram = 1u << 30; // Automatic refresh enabled at reset.
  uint32 gpio = 0;
  MainDmaConfig mainDma;
  // spbMasterStatus: abort, fast mode and arbitration disable.
  static constexpr uint32 SpbControlMask = 7u << 29;
  uint32 spbMasterControl = 0;
  static constexpr uint32 ControllerClockMask = 0x017f0fffu;
  uint32 controllerClock = 0;
  // The secondary serial port stages a word until a primary-port write clocks both.
  uint32 controller2Tx = 0;
  bool controller2Command = false;
  uint32 timerPrescale = 0;
  // CDI I/O CtrlReg, packed reset value from the OEM register table.
  uint32 cdiCssControl = 0x19;
  static constexpr uint32 CdiHalt = 1;
  static constexpr uint32 CdiReadSector = 2;
  static constexpr uint32 CdiGetIntermediateMaster = 6;
  uint32 cdiCommand = CdiHalt;
  uint32 cdiReadGeneration = 0;
  // Only used by the original player firmware.
  static constexpr unsigned NoCdiReceiver = 4;
  unsigned pendingCdiReceiver = NoCdiReceiver;
  uint32 cdiSectorId = 0;
  uint32 cdiPostFilter = 0;
  static bool SupportedCssReset(uint32 value)
  {
    // The CSS unit is held idle in reset. VMMode (bit 6) is write-once
    // and requires its own state; unimplemented active modes stay pending.
    return (value & 1u) && !(value & ~0xbfu);
  }
  static bool SupportedCssControl(uint32 value)
  {
    // HALT remains in effect until a separate command starts sector capture.
    constexpr uint32 continuous = 1u << 2;
    constexpr uint32 masterA = 1u << 4; // Selects a key bank for a later command.
    // With DescrOff the CDI forwards the sector payload as received.
    constexpr uint32 descrOff = 1u << 5;
    return SupportedCssReset(value) || (value & ~(continuous | masterA | descrOff)) == 0;
  }
  // Configuration writes arm the receiver. Only external input can deliver data.
  uint32 cdiConfig = 0;
  static bool CdiDisabled(uint32 value)
  {
    return (value & 0x80000002u) == 0;
  }
  static bool SupportedCdiConfig(uint32 value)
  {
    // Accept program-stream input from the DVD interface or CD I2S input.
    // Soft reset with reception enabled is unmodeled.
    constexpr uint32 modeMask = (7u << 29) | 0x1fu;
    constexpr uint32 enabledProgramStream = (1u << 2) | (1u << 1);
    return CdiDisabled(value) || (value & modeMask) == enabledProgramStream ||
           (value & modeMask) == ((1u << 29) | enabledProgramStream);
  }
  static constexpr uint32 ExternalInputFormatMask = 0x7fffff80u;
  uint32 audioInput2Format = 63u << 24; // No external samples captured.
  uint32 audioInput2Route = 0;
  // IEC 958 normal mode supplies the first 32 channel-status bits per subframe.
  uint32 iecChannelStatus[2] = {};
  static constexpr uint32 IecEnable = 1u << 30;
  static constexpr uint32 IecBlockReset = 1u << 31;
  static constexpr uint32 IecControlMask = 0xfe000007u; // Aries 2 fields.
  static constexpr uint32 FramingReset = (1u << 7) | (1u << 5);
  uint32 iecControl = 1u << 27; // Invalid sample flag at reset.
  uint32 gpioOutputs[2] = {}; // Per pin: bit 0 enables output, bit 1 holds the level.
  uint32 audioDmaControl = 0;
  uint32 audioDmaBase = 0;
  static bool PassiveAudioDma(uint32 value)
  {
    const uint32 mode = ((value >> 11) & 4u) | ((value >> 3) & 3u);
    return !(value & ~0x20feu) && mode != 4 && mode != 5;
  }
  static uint32 AudioDmaAlignment(uint32 control)
  {
    const uint32 size = (control >> 5) & 7;
    return size ? (512u << size) : 1024u;
  }
  uint32 serialAudio = 7u << 21; // Three muted channel pairs.
};

class NuonEnvironment final
{
public:
  NuonEnvironment() : dvdBase(nullptr), audioDevice(nullptr), audioDeviceRate(0), audioMuted(false), audioVolume(1.0f),
    audioRing(nullptr), audioRingSize(0), audioRingPeriodBytes(0), audioRingWritePos(0), audioRingReadPos(0), audioPrimeBytes(0), audioPrimed(false),
    debugLogFile(0), debugLogFileName(0),
    controllerDefaultMapping{ // Note that the default mapping should always map to keyboard as it will also be used if no other joypad/stick is connected!
        // Original key mappings included with Nuance
        ControllerButtonMapping(InputManager::KEY, 'R', 0), // CTRLR_BITNUM_BUTTON_C_RIGHT
        ControllerButtonMapping(InputManager::KEY, '3', 0), // CTRLR_BITNUM_BUTTON_C_UP
        ControllerButtonMapping(InputManager::KEY, 'W', 0), // CTRLR_BITNUM_BUTTON_C_LEFT
        ControllerButtonMapping(InputManager::KEY, 'F', 0), // CTRLR_BITNUM_BUTTON_B
        ControllerButtonMapping(InputManager::KEY, 'T', 0), // CTRLR_BITNUM_BUTTON_R
        ControllerButtonMapping(InputManager::KEY, 'Q', 0), // CTRLR_BITNUM_BUTTON_L
        ControllerButtonMapping(InputManager::JOYBUT, INT_MAX, INT_MAX), // CTRLR_BITNUM_UNUSED_1
        ControllerButtonMapping(InputManager::JOYBUT, INT_MAX, INT_MAX), // CTRLR_BITNUM_UNUSED_2
        ControllerButtonMapping(InputManager::KEY, VK_RIGHT, 0), // CTRLR_BITNUM_DPAD_RIGHT 8
        ControllerButtonMapping(InputManager::KEY, VK_UP, 0), // CTRLR_BITNUM_DPAD_UP
        ControllerButtonMapping(InputManager::KEY, VK_LEFT, 0), // CTRLR_BITNUM_DPAD_LEFT
        ControllerButtonMapping(InputManager::KEY, VK_DOWN, 0), // CTRLR_BITNUM_DPAD_DOWN
        ControllerButtonMapping(InputManager::KEY, 'S', 0), // CTRLR_BITNUM_BUTTON_NUON
        ControllerButtonMapping(InputManager::KEY, 'A', 0), // CTRLR_BITNUM_BUTTON_START
        ControllerButtonMapping(InputManager::KEY, 'D', 0), // CTRLR_BITNUM_BUTTON_A
        ControllerButtonMapping(InputManager::KEY, 'E', 0), // CTRLR_BITNUM_BUTTON_C_DOWN

        // Mapping to a Jag-Dapter with non-pro-controller.
        // Uses Keypad 2/6/8/4 for C-Pad U/R/D/L and l/3 for L/R.
        /*ControllerButtonMapping(InputManager::JOYBUT, 13, 0), // CTRLR_BITNUM_BUTTON_C_RIGHT
        ControllerButtonMapping(InputManager::JOYBUT,  9, 0), // CTRLR_BITNUM_BUTTON_C_UP
        ControllerButtonMapping(InputManager::JOYBUT, 11, 0), // CTRLR_BITNUM_BUTTON_C_LEFT
        ControllerButtonMapping(InputManager::JOYBUT,  1, 0), // CTRLR_BITNUM_BUTTON_B
        ControllerButtonMapping(InputManager::JOYBUT, 10, 0), // CTRLR_BITNUM_BUTTON_R
        ControllerButtonMapping(InputManager::JOYBUT,  8, 0), // CTRLR_BITNUM_BUTTON_L
        ControllerButtonMapping(InputManager::JOYBUT, INT_MAX, INT_MAX), // CTRLR_BITNUM_UNUSED_1
        ControllerButtonMapping(InputManager::JOYBUT, INT_MAX, INT_MAX), // CTRLR_BITNUM_UNUSED_2
        ControllerButtonMapping(InputManager::JOYAXIS, 0, 1), // CTRLR_BITNUM_DPAD_RIGHT
        ControllerButtonMapping(InputManager::JOYAXIS, 1, 0), // CTRLR_BITNUM_DPAD_UP
        ControllerButtonMapping(InputManager::JOYAXIS, 0, 0), // CTRLR_BITNUM_DPAD_LEFT
        ControllerButtonMapping(InputManager::JOYAXIS, 1, 1), // CTRLR_BITNUM_DPAD_DOWN
        ControllerButtonMapping(InputManager::JOYBUT,  4, 0), // CTRLR_BITNUM_BUTTON_NUON
        ControllerButtonMapping(InputManager::JOYBUT,  3, 0), // CTRLR_BITNUM_BUTTON_START
        ControllerButtonMapping(InputManager::JOYBUT,  2, 0), // CTRLR_BITNUM_BUTTON_A
        ControllerButtonMapping(InputManager::JOYBUT, 15, 0), // CTRLR_BITNUM_BUTTON_C_DOWN*/
    },
    controllerPadDefaultMapping{ // Players 2-4: a gamepad as DirectInput shows an XInput one, laid out as the libretro core's
        ControllerButtonMapping(InputManager::JOYAXIS, 3, 1), // CTRLR_BITNUM_BUTTON_C_RIGHT: right stick right
        ControllerButtonMapping(InputManager::JOYBUT,  3, 0), // CTRLR_BITNUM_BUTTON_C_UP: Y (top)
        ControllerButtonMapping(InputManager::JOYBUT,  2, 0), // CTRLR_BITNUM_BUTTON_C_LEFT: X (left)
        ControllerButtonMapping(InputManager::JOYBUT,  0, 0), // CTRLR_BITNUM_BUTTON_B: A (bottom)
        ControllerButtonMapping(InputManager::JOYBUT,  5, 0), // CTRLR_BITNUM_BUTTON_R: right shoulder
        ControllerButtonMapping(InputManager::JOYBUT,  4, 0), // CTRLR_BITNUM_BUTTON_L: left shoulder
        ControllerButtonMapping(InputManager::JOYBUT, INT_MAX, INT_MAX), // CTRLR_BITNUM_UNUSED_1
        ControllerButtonMapping(InputManager::JOYBUT, INT_MAX, INT_MAX), // CTRLR_BITNUM_UNUSED_2
        ControllerButtonMapping(InputManager::JOYPOV, 0, 1), // CTRLR_BITNUM_DPAD_RIGHT
        ControllerButtonMapping(InputManager::JOYPOV, 0, 0), // CTRLR_BITNUM_DPAD_UP
        ControllerButtonMapping(InputManager::JOYPOV, 0, 3), // CTRLR_BITNUM_DPAD_LEFT
        ControllerButtonMapping(InputManager::JOYPOV, 0, 2), // CTRLR_BITNUM_DPAD_DOWN
        ControllerButtonMapping(InputManager::JOYBUT,  6, 0), // CTRLR_BITNUM_BUTTON_NUON: back
        ControllerButtonMapping(InputManager::JOYBUT,  7, 0), // CTRLR_BITNUM_BUTTON_START: start
        ControllerButtonMapping(InputManager::JOYBUT,  1, 0), // CTRLR_BITNUM_BUTTON_A: B (right)
        ControllerButtonMapping(InputManager::JOYAXIS, 4, 1), // CTRLR_BITNUM_BUTTON_C_DOWN: right stick down
    }
  {
    for (unsigned int p = 0; p < MAX_PLAYERS; p++)
    {
      for (unsigned int i = 0; i < 16; i++)
        controllerMapping[p][i] = GetDefaultMappingForCTRLRBitnum(i, p);
      controllerAnalogMapping[p][0] = ControllerButtonMapping(InputManager::JOYAXIS, 0, 1); // X: the first axis, right = positive
      controllerAnalogMapping[p][1] = ControllerButtonMapping(InputManager::JOYAXIS, 1, 0); // Y: the second axis, up (its minimum) = positive
      controllerDi8Dev[p] = GUID{}; // no joystick
    }
  }

  void Init(bool bootMiniBios = true, bool preserveExternalRam = false);
  void ResetForReload();
  ~NuonEnvironment();

  // The steps of the emulation loop that every frontend shares. Pacing (when the timers fire) stays
  // with the frontend, so a loop iteration is: ExecuteCycle(), the frontend's timer checks (calling
  // OnVideoField() and TryPushAudioPeriod() as due), then TriggerScheduledInterrupts()

  // One packet (or compiled block) on every running MPE - MPE3 not while VidSync holds it - then the comm bus
  void ExecuteCycle();
  // The vidTimer fired: count the field, raise the video interrupt, ask for a redraw,
  // and let MPE3 continue if VidSync was waiting for this field
  void OnVideoField();
  // The game re-armed its HALF/WRAP audio interrupt and no INT_AUDIO is pending, so it wants the next period
  bool AudioPeriodRequested() const;

  void WriteFile(MPE &mpe, uint32 fd, uint32 buf, uint32 len);
  void *GetPointerToMemory(const uint32 mpe_idx, const uint32 address, const bool bCheckAddress = true);
#ifdef USE_A64_JIT
  void *GetPointerToMemoryUntraced(const uint32 mpe_idx, const uint32 address, const bool bCheckAddress);
#endif
  void *GetPointerToSystemMemory(const uint32 address, const bool bCheckAddress = true);
  // A pointer that a program passed to a BIOS call. As GetPointerToMemory, but an address in the memory of
  // another MPE ($20800000 + for MPE1, $21000000 + for MPE2, $21800000 + for MPE3) leads to that MPE.
  // $20000000 + is the calling MPE. writeLength: number of bytes the call writes there, 0 if it only reads
  void *GetPointerToBiosParam(const MPE &caller, const uint32 address, const uint32 writeLength = 0);
  void InitBios();
  void InitAudio();
  void CloseAudio();
  void MuteAudio(const bool mute);
  void StopAudio();
  void RestartAudio();
  void SetAudioVolume(uint32 volume);
  void SetAudioPlaybackRate();

  // Push the current Nuon DMA half into the host audio ring (byte-swapped), advance the
  // half pointer, ack the channel-mode toggle, fire INT_AUDIO. Returns true if a period
  // was pushed. Returns false if the ring isn't ready or has no free slot - caller should
  // try again on the next loop iteration
  bool TryPushAudioPeriod();

  // Push one period (audioRingPeriodBytes of big-endian 16-bit stereo) into the host audio
  // ring, without an audio interrupt. Returns false if the ring isn't ready or has no free slot.
  bool PushAudioPeriod(const uint8* pPeriod);

  // Audio that does not come from the Nuon audio DMA (the Samsung DVD-N501's Aries audio DMA): the
  // host output opens at rate, and native 16-bit stereo frames go to its ring. Returns false if the
  // ring has no room for them.
  void OpenHostAudio(uint32 rate);
  bool WriteHostAudio(const int16_t* frames, uint32 count);

  // Audio DMA with the sample interrupt (ENABLE_SAMP_INT, used by libSYNTH). The interrupt comes each time
  // the DMA fetches AUDIO_DMA_FETCH_BYTES (8 stereo samples), so 4000 times a second at 32 kHz. Programs
  // count these interrupts to follow the DMA pointer: none may be lost, and the fetches must keep pace
  // with playback. Call with the current time at each timer check; plays and signals at most one fetch
  void PumpSampleAudio(const uint64 now);

  // Drain up to maxFrames stereo frames from the host audio ring into dst
  // (already little-endian int16 interleaved L/R). Returns the number of frames
  // written. Used by the libretro core's audio_batch_cb path; the standalone
  // build consumes the same ring from its miniaudio callback.
  uint32 DrainAudioRing(int16_t* dst, uint32 maxFrames);

  // The memory that a program's audio buffer is in: the MPEs' local memory (0-3), the main bus (4) or
  // the system bus (5); 6 for none. AudioMemory is nullptr for none and for an offset outside it.
  uint32 AudioMemoryBank(const uint8* buffer);
  uint8* AudioMemory(uint32 bank, uint32 offset = 0);
  bool CaptureAudioState(struct LibretroAudioState &state);
  bool RestoreAudioState(const struct LibretroAudioState &state);

  bool IsAudioHalfInterruptEnabled() const
  {
    return (nuonAudioChannelMode & ENABLE_HALF_INT);
  }
  bool IsAudioWrapInterruptEnabled() const
  {
    return (nuonAudioChannelMode & ENABLE_WRAP_INT);
  }
  bool IsAudioSampleInterruptEnabled() const
  {
    return (nuonAudioChannelMode & ENABLE_SAMP_INT);
  }

  // Is the audio DMA running with the sample interrupt? (PumpSampleAudio() then plays the buffer)
  bool IsSampleAudioActive() const
  {
    return pNuonAudioBuffer && nuonAudioBufferSize && nuonAudioPlaybackRate &&
      ((nuonAudioChannelMode & (ENABLE_AUDIO_DMA | ENABLE_SAMP_INT)) == (ENABLE_AUDIO_DMA | ENABLE_SAMP_INT));
  }

  // Wall-clock duration, in microseconds, that one pushed audio period
  // (audioRingPeriodBytes = half the Nuon DMA buffer) represents when played
  // back at the real Nuon rate. The host must pace pushes at this interval, NOT
  // at the video-field rate: a period is half the DMA buffer, whose size the
  // game picks freely (1K..64K), so "one period per 60Hz field" only happens to
  // approximate 32kHz for ~4K buffers. Larger buffers overproduce (RetroArch's
  // audio_sync then throttles the whole frontend); smaller ones underrun.
  uint32 AudioTransferBytes() const
  {
    // libSYNTH advances the stereo DMA pointer by 32 bytes per sample IRQ.
    if (audioRingPeriodBytes && IsAudioSampleInterruptEnabled())
      return 32;
    return audioRingPeriodBytes;
  }

  uint64 AudioPeriodIntervalUs() const
  {
    if(nuonAudioPlaybackRate == 0 || audioRingPeriodBytes == 0)
      return 0;
    const uint32 framesPerPeriod = AudioTransferBytes() >> 2; // 4 bytes/frame (s16 stereo)
    return ((uint64)framesPerPeriod * 1000000ull) / nuonAudioPlaybackRate;
  }

  char *GetDVDBase() const
  {
    return dvdBase;
  }

  void TriggerAudioInterrupt()
  {
    if(bAudioInterruptsEnabled) {
      ScheduleInterrupt(INT_AUDIO);
    }
  }

  void TriggerVideoInterrupt()
  {
    if(!bPEVideoInterrupt)
      ScheduleInterrupt(INT_VIDTIMER);
  }

  LONG schedule_intsrc;

  inline void ScheduleInterrupt(const uint32 which)
  {
    _InterlockedOr(&schedule_intsrc,(LONG)which);
  }

  bool bPEPump; // presentation engine loaded: PE_Pump runs its system timer 0 and disc data
  bool bPEVideoInterrupt; // the video interrupt comes from the PE's vertical interrupt line (PE_Pump), not once per field

  inline void TriggerScheduledInterrupts()
  {
    if(bPEPump)
      PE_Pump();
    // Called after every turn: read first, and take the bits (an atomic exchange) only when one is set
    if(*(volatile LONG*)&schedule_intsrc == 0)
      return;
    const uint32 which = _InterlockedExchange(&schedule_intsrc,(LONG)0);
    if(which)
    {
      for(int i = 0; i < 4; ++i)
        mpe[i].TriggerInterrupt(which);
    }
  }

  void SetDVDBaseFromFileName(const char* const filename);

  // Controller mappings and joysticks, per player (0 = player 1, up to MAX_PLAYERS - 1).
  // A zero GUID is no joystick (player 1 then takes the first one found).
  void SetControllerJoystick(unsigned int player, const GUID& guid);
  const GUID& GetControllerJoystick(unsigned int player) const;
  void SetControllerButtonMapping(unsigned int ctrlrBitnum, const ControllerButtonMapping& mapping, unsigned int player = 0);
  // The CTRLR_* bits of every button that mapping is assigned to (one key can press several), or 0
  uint16 GetCTRLRButtonsFromMapping(const ControllerButtonMapping& mapping, unsigned int player = 0) const;
  const ControllerButtonMapping& GetMappingForCTRLRBitnum(unsigned int bitnum, unsigned int player = 0) const;
  // Player 1's defaults are keys; the others' a gamepad
  const ControllerButtonMapping& GetDefaultMappingForCTRLRBitnum(unsigned int bitnum, unsigned int player = 0) const
  { return (player == 0) ? controllerDefaultMapping[bitnum & 0xF] : controllerPadDefaultMapping[bitnum & 0xF]; }
  // Whether any of a player's buttons is on the keyboard
  bool PlayerHasKeyMapping(unsigned int player) const;
  // Analog stick axes (0 = X, 1 = Y). A JOYAXIS_<axis>_<end> mapping: <end> is the end of the
  // joystick axis that gives positive values (1 = its maximum, 0 = its minimum); right and up are positive
  void SetAnalogMapping(unsigned int analogAxis, const ControllerButtonMapping& mapping, unsigned int player = 0);
  const ControllerButtonMapping& GetAnalogMapping(unsigned int analogAxis, unsigned int player = 0) const
  { return controllerAnalogMapping[player < MAX_PLAYERS ? player : 0][analogAxis & 1]; }

  bool SaveConfigFile(const char* const filename);

  // Accessors for the otherwise-private AudioInterrupts flag so the in-game
  // settings UI can read / write it.
  bool GetAudioInterruptsEnabled() const { return bAudioInterruptsEnabled; }
  void SetAudioInterruptsEnabled(bool v) { bAudioInterruptsEnabled = v; }

  MPE mpe[4];
  NuonMemoryManager nuonMemoryManager;

  alignas(16) uint8 mainBusDRAM[MAIN_BUS_SIZE];
  alignas(16) uint8 systemBusDRAM[SYSTEM_BUS_SIZE];
  FlashEEPROM flashEEPROM;
  bool executePlayerFlash = false;
  bool ffmpegVideo = false; // the Samsung player decodes video with FFmpeg (MpegFfmpeg.h)
  // Aries mode 0 powers up at the slowest ROM cycle, with tester mode on.
  static constexpr uint32 RomCtrlReset = 0x8000000fu;
  static constexpr uint32 RomCtrlOneByte = 1u << 4;
  static constexpr uint32 RomCtrlMask = 0xf000001fu;
  uint32 romCtrl = RomCtrlReset;
  // MPE-only access and DMA-exception stop enable are set on power-up.
  static constexpr uint32 SystemReset = 1u; // Self-clearing debugCtrl strobe.
  static constexpr uint32 DebugCtrlReset = 0x30u;
  static constexpr uint32 McuReset = 1u << 7; // Hold the MPEG motion compensation unit in reset.
  static constexpr uint32 DebugCtrlConfigMask = 0x36u | McuReset;
  uint32 debugCtrl = DebugCtrlReset;
  AriesBusConfig busConfig;

  uint32 cycleCounter;
  uint64 loopCycles; // ExecuteCycle() calls since Init(), the clock of deterministic timing (see timer.h)
  uint32 pendingCommRequests;
  // The answer of a comm bus device to a read, held by the device until the reader's receive buffer
  // is free (comm.cpp). Indexed by the device's ID - 0x40; each one held counts in pendingCommRequests.
  struct CommReply
  {
    uint32 data[4];
    uint32 comminfo;
    uint32 receiver;
    uint32 held;
  } commReplies[16] = {};
  uint32 mainChannelUpperLimit, mainChannelLowerLimit;
  uint32 overlayChannelUpperLimit, overlayChannelLowerLimit;

  //Last accepted value stored using _AudioSetChannelMode
  uint32 nuonAudioChannelMode;
  uint32 oldNuonAudioChannelMode;
  //Nuon audio buffer size in bytes
  //Supported values are 1K/2K/4K/8K/16K/32K/64K
  uint32 nuonAudioBufferSize;
  //PC pointer to Nuon audio buffer in main bus or system bus DRAM
  uint8 * volatile pNuonAudioBuffer;
  //Bitflag value passed back as return value in _AudioQuerySampleRates
  //The constructor initializes this variable.  Supported rates are
  //16000/22050/24000/32000/44100/48000/64000/88200/96000
  uint32 nuonSupportedPlaybackRates;
  //Selected playback rate stored as (channel) samples per second
  uint32 nuonAudioPlaybackRate;
  //Sample interrupt mode (see PumpSampleAudio): offset of the next DMA fetch in the Nuon audio buffer
  uint32 sampleAudioOffset;
  uint32 cyclesPerAudioInterrupt = 0;
  uint32 audioInterruptCycleCount = 0;

  bool bInterlaced;
  bool bProcessorStartStopChange;
  bool whichAudioInterrupt;

  volatile bool trigger_render_video;

  uint64 videoDisplayCycleCount;
  uint32 GetBufferSize(uint32 channelMode);
  CompilerOptions compilerOptions;

  uint32 maxGameFps = 0; // [MaxFrameRate]: the most frames a second a game may draw, 0 = no limit (see VidSync)

  uint32 MPE3wait_fieldCounter; // tells how many vsyncs the MPE3 emulation is stalled due to a VidSync call
  int32 timer_rate[4]; // sysTimer0, sysTimer1, vidTimer and sysTimer2

  bool bAutomaticLoadPopup;

  bool bLockAspect4x3; // keep the display window (and the picture in fullscreen) at 4:3

  // Display window: client area size (0 = default) and the client area's top left corner on screen
  int windowWidth, windowHeight;
  int windowX, windowY;
  bool bWindowPosValid;  // windowX/windowY were given
  bool bRememberWindow;  // write the size and position back to the cfg file on exit
  bool SaveWindowGeometry(int width, int height, int x, int y);

  bool bUseCRTshader;

  bool bStartFullscreen; // go fullscreen when a program is loaded from the command line
  std::string presentationEngineFile; // unpacked presentation engine COFF image from a player firmware, loaded by LoadPE ([PresentationEngine])
  std::string playerROMFile; // DVD player firmware ROM: video discs start its player application ([PlayerROM])
  std::string playerEEPROMFile; // the player's EEPROM image, read only: its settings ([PlayerEEPROM])
  bool samsungSystem = true; // macOS app: every disc goes to the Samsung player ([System] N501, the default, or NUON_PLAYER)
  bool samsungHle = false; // macOS app: the player runs on the emulator's BIOS and HAL ([System] NUON_PLAYER)

  bool bAlwaysOnTop; // keep the display window above all other windows once a program is loaded

  // Quadrature spinner (CTRLR_QUADSPINNER1) on controller 1, driven by the host mouse X axis
  bool bSpinner;
  float spinnerScale;  // spinner steps per mouse count
  bool bSpinnerInvert; // swap clockwise and counter-clockwise

  FILE *debugLogFile;

  char** kprintRingBuffer;
  size_t kprintCurrentLine;
  size_t kprintCurrentChar;
  bool kprintUpdated;

  static constexpr size_t KPRINT_RING_SIZE = 32;
  static constexpr size_t KPRINT_LINE_LENGTH = 100;

  // Packets in external memory that cross a 32-byte cache line, each noted
  // once (the first 64): a NUON fetches them through its instruction cache
  // and runs them wrongly, though they run here.
  std::vector<uint32> cacheLineCrossings;
  void NoteCacheLineCrossing(uint32 address)
  {
    if (cacheLineCrossings.size() < 64 &&
        std::find(cacheLineCrossings.begin(), cacheLineCrossings.end(), address) == cacheLineCrossings.end())
      cacheLineCrossings.push_back(address);
  }

private:
  bool StrToCtrlrBitnum(const char* str, unsigned int *bitnum);
  bool ParseJoyButtonConf(char buf[1025], unsigned int* bitnum, ControllerButtonMapping* mapping);
  ConfigTokenType ReadConfigLine(FILE *file, char buf[1025]);
  bool LoadConfigFile(const std::string& fileName);

  // miniaudio device callback - static so miniaudio can call it as a C function pointer
  // member so it can see the private ring/mute state via the userdata pointer
  static void MiniAudioDataCallback(struct ma_device* pDevice, void* pOutput, const void* pInput, unsigned int frameCount);

  std::string cfgFileName;
  char *dvdBase;
  char *debugLogFileName;
  char* kprintBuffer;
  bool bAudioInterruptsEnabled;

  ControllerButtonMapping controllerDefaultMapping[16];    // Indexed by CTRLR_BITNUM_* macros from joystick.h
  ControllerButtonMapping controllerPadDefaultMapping[16]; // dto., players 2-4
  ControllerButtonMapping controllerMapping[MAX_PLAYERS][16];      // dto., per player
  ControllerButtonMapping controllerAnalogMapping[MAX_PLAYERS][2]; // analog stick X, Y
  GUID controllerDi8Dev[MAX_PLAYERS];

  // miniaudio backend (opaque pointer; full type lives in miniaudio.h, included only by NuonEnvironment.cpp and the impl TU)
  ma_device* audioDevice;
  uint32 audioDeviceRate;       // sample rate the device was last initialized at (0 if no device)
  std::atomic<bool> audioMuted; // read by audio thread, written by main thread
  float audioVolume;            // 0.0..1.0

  // SPSC ring of pre-byte-swapped audio bytes. Producer = main loop (push one Nuon period at a time)
  // consumer = audio callback (drain whatever miniaudio asks for). Decouples Nuon-side period size
  // from miniaudio's callback chunk size, so neither silence padding nor re-reads happen in the steady state
  static constexpr uint32 AUDIO_RING_SLOTS = 4;
  static constexpr uint32 AUDIO_RING_MIN_MS = 100;
  static constexpr uint32 AUDIO_PRIME_MS = 50;  // after an underrun, output resumes once this much is buffered
  static constexpr uint32 AUDIO_DMA_FETCH_BYTES = 32; // see PumpSampleAudio
  uint64 sampleAudioStart;    // PumpSampleAudio: time its schedule counts from, 0 = not running
  uint64 sampleAudioFetches;  // fetches since sampleAudioStart
  uint64 sampleAudioLastCall; // time of the last call
  uint64 sampleAudioRunTime;  // time the MPEs ran since the last fetch, in us
  bool IsAudioInterruptPending() const;
  bool WriteAudioRing(const uint8* pData, const uint32 numBytes); // false if the ring isn't ready or has no room
  uint8* audioRing;                      // AUDIO_RING_SLOTS * (nuonAudioBufferSize >> 1), at least AUDIO_RING_MIN_MS
  uint32 audioRingSize;                  // total bytes (multiple of period bytes, never zero when ring is alive)
  uint32 audioRingPeriodBytes;           // (nuonAudioBufferSize >> 1) at allocation time
  std::atomic<uint32> audioRingWritePos; // monotonic byte counter, written by main thread, read with acquire by audio thread
  std::atomic<uint32> audioRingReadPos;  // monotonic byte counter, written by audio thread, read with acquire by main thread
  uint32 audioPrimeBytes;                // output waits for this much after an underrun (audio thread state below)
  bool audioPrimed;                      // audio thread only: false until audioPrimeBytes are buffered
};

#endif
