#include "basetypes.h"
#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <cstdarg>
#include <cctype>
#include <cstring>
#include <string>
#include <vector>
#include "pe_loader.h"
#include "archive.h"
#include "AriesBoard.h"
#include "DiscDrive.h"
#include "DiscSpeed.h"
#include "DvdPhysicalFrame.h"
#include "AriesDisplayDma.h"
#include "Bios.h"
#include "byteswap.h"
#include "comm.h"
#include "EngineLog.h"
#include "MachineScheduler.h"
#include "mpe.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"
#include "player_rom.h"
#include "hal_n501.h"
#include "iso9660.h"
#include "LibretroStateIO.h"

// Disc images can be larger than 2 GB
#if defined(_MSC_VER)
#define DISC_FOPEN fopen
#define DISC_FSEEK(f, off, w) _fseeki64(f, (__int64)(off), w)
#elif defined(__i386__) || defined(_M_IX86)
#define DISC_FOPEN fopen64
#define DISC_FSEEK(f, off, w) fseeko64(f, (off64_t)(off), w)
#else
#define DISC_FOPEN fopen
#define DISC_FSEEK(f, off, w) fseeko(f, (off_t)(off), w)
#endif
#include "PresentationEngine.h"
#include "audio.h"
#include "timer.h"
#include "video.h"

extern uint32 vdgCLUT[];

extern NuonEnvironment nuonEnv;

// The player's raster has 625 lines: the PAL output of its settings at the start, then the raster
// the firmware programs
bool n501PalRaster;
extern std::string g_ISOPath; // disc image (2048 byte sectors) the program was loaded from
extern std::string g_ISOPrefix; // its NUON folder

namespace {

bool bLoaded = false;

// NUANCE_DRIVELOG=1 logs the HAL calls made without the PE and the CD drive activity to drivelog.txt
bool DriveLogOn()
{
  static const bool bOn = (getenv("NUANCE_DRIVELOG") != nullptr);
  return bOn;
}
void DriveLog(const char* const fmt, ...)
{
  if(!DriveLogOn())
    return;
  if(FILE* const f = fopen("drivelog.txt", "a"))
  {
    va_list args;
    va_start(args, fmt);
    vfprintf(f, fmt, args);
    va_end(args);
    fclose(f);
  }
}

// System RAM the PE image writes outside of its own memory (0x804E0000 up): the PE API jump table
// and the HAL jump table
constexpr uint32 PE_TABLE_START = DVD_JUMPTABLE_START;
constexpr uint32 PE_TABLE_SIZE = 0x2400U;
constexpr uint32 HAL_TABLE_SIZE = HAL_ENTRIES << 3;
uint8 savedPETable[PE_TABLE_SIZE];
uint8 savedHALTable[HAL_TABLE_SIZE];

// MPE3 local memory the PE start-up code replaces (its data, interrupt code and stack)
constexpr uint32 MPE3_IRAM_START = MPE_IRAM_BASE;
constexpr uint32 MPE3_IRAM_SIZE = 0x1000U;
constexpr uint32 MPE3_DTRAM_START = MPE_DTRAM_BASE + 0x800U;
constexpr uint32 MPE3_DTRAM_SIZE = 0x800U;
uint8 savedIRAM[MPE3_IRAM_SIZE];
uint8 savedDTRAM[MPE3_DTRAM_SIZE];

// MPE3 interrupt setup the PE start-up code replaces
struct SavedMPE3
{
  uint32 intvec1, intvec2, intctl, inten1, inten2sel, sp;
} savedMPE3;

// PE time (usec): the machine clock (MachineScheduler.h), behind the PE's timers, its video line
// counter, the audio output and the drive.
uint64 PETime()
{
  return MachineTimeUs();
}

// What is due by PE time is counted again when PE time has moved on by this much: about the time
// between two packets of disc data
constexpr uint64 PE_TIME_STEP = 5;
uint64 peTimeCounted;

// System timers as programmed by the PE over the miscellaneous IO interface. The timers count
// the 54 MHz system clock divided by (timerPre + 1).
constexpr uint64 SYSTEM_CLOCKS_PER_USEC = MACHINE_CYCLES_PER_USEC;
uint32 timerPre;
int32 savedTimerRate[2];
struct SystemTimer
{
  bool bRunning;
  uint64 clocks;  // system clocks per interrupt
  uint64 start;   // PE time at which the timer was started
  uint64 due;     // interrupts due by the last PE time update
  uint64 raised;  // interrupts raised since the timer was started
} timer[2];
constexpr uint32 timerInterrupt[2] = { INT_SYSTIMER0, INT_SYSTIMER1 };

// HAL table the PE hands over with HAL $6148; its third word points to the PE's clock
uint32 halTable;

// Audio output interface ($43), driven by the PE's audio code: a circular DMA buffer in
// main bus DRAM, with interrupts when the fetch pointer passes the middle and wraps. The
// buffer is played at 48 kHz (the PE's rate); the main left and right channels go to the
// host as 16-bit stereo.
constexpr uint32 AUDIO_SS_CTRL = 0x00;
constexpr uint32 AUDIO_SS_LEFT_ALIGN = 1U << 28;
constexpr uint32 AUDIO_DMA_BASE = 0x28;
constexpr uint32 AUDIO_DMA_CTRL = 0x2C;
constexpr uint32 AUDIO_DMA_POINTER = 0x30;
uint32 PEAudioRate() {
  if (SamsungDriveCd()) return 44100; // CD-DA and White Book MPEG audio
  return 48000;
}
uint32 audioDMABase;
uint32 audioDMACtrl;
bool bAudio;            // DMA enabled with the half and wrap interrupts
uint32 audioFrameBytes; // bytes per sample in the DMA buffer
uint32 audioRightOffset;
uint32 audioSSCtrl;      // synchronous serial control: data alignment of 32-bit samples
uint32 audioHalfFrames; // samples per half buffer
uint64 audioStart;      // PE time at which DMA was enabled
uint64 audioDue;        // half buffers played by the last PE time update
uint64 audioRaised;     // half buffer interrupts raised since DMA was enabled
uint8* audioPeriod;     // one half buffer as 16-bit stereo

// Video display generator ($41) vertical interrupt line (vidVint). The PE moves it on in each
// video interrupt to get several interrupts per field. The line counter runs from PE time
// at the line rate of the raster the firmware programs, 1 to 525 or 625.
constexpr uint32 VDG_VID_VINT = 0x12C;
#define VIDEO_LINES (n501PalRaster ? 625u : 525u)
#define VIDEO_LINES_PER_SECOND_X1000 (n501PalRaster ? 625ull * 25000ull : 525ull * 29970ull)
uint32 vidVint;
bool videoPalRaster;   // the raster of videoStart's line rate
uint64 videoStart;     // PE time of line count 0
uint64 videoLine;      // lines counted by the last PE time update
uint64 videoLastLine;  // last line checked against vidVint
constexpr uint64 VIDEO_LATE_LINES = 64;
bool bVidVintNew;      // vidVint written since the last video interrupt

// Main video channel. The PE sets up the VDG with mode 2 register writes (long word 0 bit 30 set,
// register in bits 24-29, data in bits 0-23 of each long word): vidCtrl1 (main display enable,
// display mode), pixPlen (4 x pixels per line), pixVstart/pixVend (lines per field). It gives
// the frame buffer address to the DMA controller in a way the hardware documentation does not
// describe, so the frame shown is read from the PE's display state instead: the address of the
// luma map at PE_DISPLAY_FRAME, in the PE image whose code reads it from there (checked at
// PE_DISPLAY_FRAME_CODE). The chroma map follows the luma map.
// With another PE image (the DVD-N501's PE 1.3.51), the frame is the one the DMA controller
// fetches: its register 0 for the main channel (DMAC_BASE below).
constexpr uint32 VDG_MODE2 = 0x40000000;
constexpr uint32 VDG2_CTRL0 = 0x00;
constexpr uint32 VDG_CTRL0_VIDEO_ENABLE = 0x10;
constexpr uint32 VDG2_CTRL1 = 0x01;
constexpr uint32 VDG_CTRL = 0x000;
constexpr uint32 VDG2_PIX_VSTART = 0x13;
constexpr uint32 VDG2_PIX_VEND = 0x14;
constexpr uint32 VDG2_PIX_PLEN = 0x1A;
constexpr uint32 VDG_PIX_VSTART = 0x0AC;
constexpr uint32 VDG_PIX_VEND = 0x0B0;
constexpr uint32 VDG_PIX_PLEN = 0x104;
constexpr uint32 VDG_CTRL1_MAIN_ENABLE = 0x80;
constexpr uint32 VDG_MODE_MPEG_PROGRESSIVE = 16; // modes 16, 17: progressive source
constexpr uint32 VDG_MODE_MPEG_INTERLACED = 18;  // modes 18, 19: interlaced source
constexpr uint32 PE_DISPLAY_FRAME = 0x8060B244;
constexpr uint32 PE_DISPLAY_FRAME_CODE = 0x805AB2EA;
constexpr uint8 PE_DISPLAY_FRAME_CODE_BYTES[8] = { 0x8C, 0x03, 0x05, 0x92, 0xDD, 0x64, 0x9B, 0xAA }; // mv_s #PE_DISPLAY_FRAME,r11
uint32 vdgCtrl1;
uint32 vdgPixVstart;
uint32 vdgPixVend;
uint32 vdgPixPlen;

// On-screen display (OSD) channel, which a DVD player's menus use. vidCtrl1 bit 15 enables it,
// bits 8-12 hold its display mode (0: 4-bit CLUT, 9: 8-bit CLUT, 1 and 2: 16-bit), as the BIOS's
// VidConfig sets them. Its horizontal start and end (in quarter pixels) and vertical start and
// end (lines per field) are VDG registers too.
constexpr uint32 VDG2_OSD_HSTART = 0x0F;
constexpr uint32 VDG2_OSD_HEND = 0x10;
constexpr uint32 VDG2_OSD_VSTART = 0x15;
constexpr uint32 VDG2_OSD_VEND = 0x16;
// In the 16-bit modes, bits 0-7 of $2B are one alpha for the whole channel, 0 opaque to $FF
// transparent, as a channel's alpha is (OEM Rev. 26, pp. 197-198). Bit 8 (pixel doubling) is
// not modelled.
constexpr uint32 VDG2_OSD_ALPHA = 0x2B;
constexpr uint32 VDG_CTRL1_OSD_ENABLE = 0x8000;
constexpr uint32 VDG_OSD_MODE_4BIT = 0;
constexpr uint32 VDG_OSD_MODE_8BIT = 9;
uint32 vdgOsdHstart;
uint32 vdgOsdHend;
uint32 vdgOsdVstart;
uint32 vdgOsdVend;

// The DMA controller ($47) fetches the display channels' pixels. Long words with bits 30 and 31
// clear write its registers: bits 28-29 select the channel (0 main, 1 OSD, 2 the DVD
// subpicture, 3 its highlight), bits 24-27 the register, bits 0-23 the data. Register 0 is the
// channel's base address in units of 128 bytes; register 2 is the main channel's second base
// (the chroma map of an MPEG frame).
constexpr uint32 DMAC_MAIN = 0;
constexpr uint32 DMAC_OSD = 1;
constexpr uint32 DMAC_SP = 2;
constexpr uint32 DMAC_HIGHLIGHT = 3;
constexpr uint32 DMAC_BASE = 0;
constexpr uint32 DMAC_BASE2 = 2;
constexpr uint32 DMAC_OFFSET = 0xB;
// Main channel register $D: lines of the frame fetched for each line shown, in units of 1/$4000
// (bit 0 is a flag). A 16:9 picture letterboxed on a 4:3 display shows a 480 line frame in 360
// lines ($5555), which the PE gets by moving the fetch on line by line (registers 8, 9, $A, $C)
// in a window of 180 lines a field (VDG $13-$14).
constexpr uint32 DMAC_STEP = 0xD;
constexpr uint32 DMAC_STEP_ONE = 0x4000;
// Main channel register 8 bits 0-9: the frame's line length in units of 16 bytes (45, 720 pixels).
// Register $B: bits 0-13 the pixels fetched from each line in pairs, bits 14-17 the column the
// fetch starts at in units of 8 (pan-scan and zoom show part of the frame's width; the VDG's
// $02 scales it across the display: frame columns for each column shown, in 1/$800).
constexpr uint32 DMAC_LINE = 8;
constexpr uint32 DMAC_FETCH = 0xB;
// The main channel's other fetch registers; AriesDisplayDma.h decodes all of them
constexpr uint32 DMAC_FORMAT = 9;
constexpr uint32 DMAC_ROWS = 0xA;
constexpr uint32 DMAC_PHASE = 0xC;
constexpr uint32 VDG2_MAIN_HSTEP = 0x02;
// First line of a field the full display shows
constexpr uint32 VDG_FIRST_LINE = 0x17;
// The full display's first column, in quarter pixels, as the main channel's (VDG $0D), OSD's and
// subpicture's are given
constexpr uint32 VDG_FIRST_COLUMN = 0x21F;
// It moves with the length of the raster's line, in 1/54 us: $21F with the 3432 of NTSC, $237 with
// the 3456 of PAL. The 720 pixels take 2880 of them.
constexpr uint32 VDG2_LINES = 0x0C;       // of the raster
constexpr uint32 VDG2_LINE_LENGTH = 0x0A;
constexpr uint32 VDG_LINE_LENGTH = 0x088;
constexpr uint32 VDG_LINE_LENGTH_NTSC = 3432;
uint32 dmacMainBase;
uint32 dmacMainBase2;
uint32 dmacMainStep;
uint32 dmacMainLine;
uint32 dmacMainFetch;
uint32 dmacMainFormat;
uint32 dmacMainRows;
uint32 dmacMainPhase;
uint32 dmacOsdBase;
uint32 dmacSpBase;
uint32 dmacHighlightBase;

// DVD subpicture (SP). The VDG decodes a subpicture's run-length coded pixels itself (DVD
// subpicture format, 2 bits a pixel), fetched by DMA channel 2 from the PE's SP track buffer.
// In each field the PE sets the field's first line of data and the display area; the address is
// split over DMA channel 2's base (bits 8-31), its register $B bits 14-17 (address bits 4-7) and
// VDG register $2E bits 4-7 (address bits 0-3). The SP's colours and contrasts select from the 16
// CLUT entries of the bank in VDG $2E bits 0-3 ($F, the program chain's palette) and their opacity. A menu button's highlight is
// a band of lines (VDG $34-$35) in which a highlight entry from DMA channel 3 (address bits 4-7 in
// its register $B, bits 0-3 in VDG $2E bits 9-12) gives other colours and contrasts from an x
// on: first x, colours, contrasts, 16 bits each. VDG $33 counts the entries: a button has two,
// its own and one that returns to the subpicture's colours after its last x. The PE writes the
// band's registers at the band's first line, so each field's bands are kept as they arrive, and a
// field is shown once the PE starts the next field of its parity. VDG $01 bit 23 shows the
// subpicture.
// Vertical ends are the line after the last; the horizontal end is 1 quarter pixel after the
// last pixel's start.
constexpr uint32 VDG_CTRL1_SP_ENABLE = 0x800000;
constexpr uint32 VDG2_MAIN_HSTART = 0x0D;
constexpr uint32 VDG2_MAIN_HEND = 0x0E;
constexpr uint32 VDG2_SP_ADDRESS = 0x2E;
constexpr uint32 VDG2_SP_HSTART = 0x2F;     // quarter pixels, as the main channel's
constexpr uint32 VDG2_SP_HEND = 0x30;
constexpr uint32 VDG2_SP_VSTART = 0x31;     // lines of a field
constexpr uint32 VDG2_SP_VEND = 0x32;      // line after the last
constexpr uint32 VDG2_HL_ENTRIES = 0x33;
constexpr uint32 VDG2_HL_VSTART = 0x34;
constexpr uint32 VDG2_HL_VEND = 0x35;      // line after the last
constexpr uint32 VDG2_SP_COLOR = 0x36;      // colour of pixel values 3, 2, 1, 0 (4 bits each)
constexpr uint32 VDG2_SP_CONTRAST = 0x37;   // their contrast, 0 transparent to 15 opaque
constexpr uint32 SP_BUFFER_SIZE = 0xD000;   // the PE's SP track buffers (the largest SP unit fits)
constexpr uint32 SP_WIDTH = 720;
// The player can program a 480-line field list while presenting a PAL disc.
// The list and its subpictures share an aperture; RetroArch scales that
// complete picture to the selected output standard.
uint32 peApertureHeight = VIDEO_HEIGHT_NTSC;
#define SP_HEIGHT peApertureHeight
uint32 vdgRegs2[64];   // mode 2 registers as written
uint32 dmacRegs[4][16]; // DMA controller registers as written, by channel
struct SpHighlight
{
  uint32 vstart, vend;
  uint32 entries;
  uint16 entry[8][3]; // first x, colours, contrasts (as VDG $36 and $37)
};
constexpr uint32 HL_FIRST_X = 0;
constexpr uint32 HL_COLOR = 1;
constexpr uint32 HL_CONTRAST = 2;
struct SpField
{
  bool bValid;
  uint32 address;      // first line's data
  uint32 hstart, hend, vstart, vend;
  uint32 color, contrast;
  uint32 clutFirst;    // CLUT entry of colour 0
  std::vector<SpHighlight> highlights;
} spField[2],          // top and bottom field as the PE sets them up
  spShown[2];          // the last complete ones
// The PE sets up the SP DMA for every field it shows a subpicture in: a field it has stopped
// setting up (a menu's buttons once the film plays) shows none. Counted in PE fields, as display
// refreshes on host time can come more often than the PE's fields.
constexpr uint32 SP_STALE_FIELDS = 4;
uint32 spFieldsSinceSetup[2];
uint32 spCurrentField;   // the field the PE set up last: 0 top, 1 bottom
bool bOsdFetchSetUp;     // the PE has set up an OSD fetch since then
std::vector<uint32> spPixels[2]; // composed OSD and SP, shown alternately
uint32 spPixelsShown;
//The film's frame as the display reads it. The PE asks the DMA controller for one line of the film on
//each line of the raster ($52), and decodes the next frame into the buffer right behind it. So the
//frame's rows are copied as their lines are fetched: read at the end of the field, the top of the
//buffer can already hold the next frame.
struct FilmFrame
{
  uint32 base, chroma, pitch;
  uint32 rows;               // copied so far, from the top
  uint32 first, last, lines; // the frame's row of the first and the last line fetched, and their number
  uint32 skip = 2;           // rows for each step of 1 from one line of the field to the next
  std::vector<uint8> pixels; // luma rows, and the chroma rows from PRESENTATION_CHROMA on
} filmFrame[2];
uint32 filmFetched;      // the one being fetched; the other is the last complete one
bool bDisplayFrameKnown; // the PE image is the one PE_DISPLAY_FRAME belongs to
bool bDisplayTaken;      // the PE has enabled the main display: it drives the display from then on
uint64 displayField;     // field of the last display update

// Nuance audio state while the PE is loaded
struct SavedAudio
{
  uint32 rate, bufferSize, channelMode, oldChannelMode;
  uint8* buffer;
} savedAudio;

// The last DRIVESEEKPHYSICAL arguments, r0-r3
uint32 lastSeek[4];

// Started from a folder, the disc is that folder (the one above it, if the program is in NUON):
// an image of it is made the first time the drive plays
std::shared_ptr<DiscSource> OpenFolderImage()
{
  static std::string imageFolder, image;
  std::string folder = nuonEnv.GetDVDBase();
  while(folder.size() > 1 && (folder.back() == '/' || folder.back() == '\\'))
    folder.pop_back();
  const size_t sep = folder.find_last_of("/\\");
  std::string last = (sep == std::string::npos) ? folder : folder.substr(sep + 1);
  for(char& c : last)
    c = (char)toupper((unsigned char)c);
  if(last == "NUON" && sep != std::string::npos && sep > 0)
    folder.resize(sep);
  if(folder != imageFolder)
  {
    imageFolder = folder;
    image = BuildIsoFromFolder(folder);
    DriveLog("CD image of the folder %s: %s\n", folder.c_str(), image.empty() ? "failed" : image.c_str());
  }
  return image.empty() ? nullptr : DiscSource::open(image.c_str());
}

// A clip's file as a disc without a disc image: the file's sectors from disc sector
// PE_DISC_FILE_SECTOR on, empty sectors before them
class FileDisc : public DiscSource
{
public:
  explicit FileDisc(std::shared_ptr<DiscSource> file) : file(std::move(file)) {}
  uint64_t byteSize() const override
  {
    return (uint64_t(PE_DISC_FILE_SECTOR - DvdPhysicalFrame::DataStart) + (file->byteSize() + 2047) / 2048) * 2048;
  }
  size_t readAt(uint64_t offset, void* dest, size_t count, bool& eof) override
  {
    constexpr uint64_t start = uint64_t(PE_DISC_FILE_SECTOR - DvdPhysicalFrame::DataStart) * 2048;
    const uint64_t size = byteSize();
    const size_t n = (offset < size) ? size_t(std::min<uint64_t>(count, size - offset)) : 0;
    uint8* const out = static_cast<uint8*>(dest);
    memset(out, 0, n);
    if(offset + n > start)
    {
      const uint64_t from = std::max(offset, start);
      bool fileEof = false;
      file->readAt(from - start, out + (from - offset), size_t(offset + n - from), fileEof);
    }
    eof = (offset + n >= size);
    return n;
  }
private:
  std::shared_ptr<DiscSource> file;
};
std::string driveDiscFile; // the disc image or the clip's file the drive's disc comes from
uint32 discFileSector = PE_DISC_FILE_SECTOR; // the clip file's first sector on that disc

uint8* SystemRAM(const uint32 address)
{
  return &nuonEnv.systemBusDRAM[address & SYSTEM_BUS_VALID_MEMORY_MASK];
}

uint8* MPE3Local(const uint32 address)
{
  return (uint8*)nuonEnv.GetPointerToMemory(3, address, false);
}

// size bytes of main bus memory at address, or nullptr outside it
const uint8* MainBus(const uint32 address, const uint32 size)
{
  if(address < MAIN_BUS_BASE || address - MAIN_BUS_BASE > MAIN_BUS_SIZE - size)
    return nullptr;
  return &nuonEnv.mainBusDRAM[address - MAIN_BUS_BASE];
}

uint32 Read32(const uint32 address)
{
  //system bus, other bus or MPE3 local memory
  return SwapBytes(*(const uint32*)nuonEnv.GetPointerToMemory(3, address & ~3U, false));
}

void SetAudioDMA(const uint32 ctrl)
{
  audioDMACtrl = ctrl;
  const uint32 bufferBytes = nuonEnv.GetBufferSize(ctrl);
  const uint32 ints = ENABLE_WRAP_INT | ENABLE_HALF_INT;
  if(!(ctrl & ENABLE_AUDIO_DMA) || !bufferBytes || ((ctrl & ints) != ints))
  {
    bAudio = false;
    return;
  }
  if(bAudio)
    return;

  //bytes per sample and offset of the right channel by mode (bits 13 and 4-3)
  switch(((ctrl >> 11) & 4U) | ((ctrl >> 3) & 3U))
  {
    case 0: audioFrameBytes = 4; audioRightOffset = 2; break;  //two 16 bit
    case 1: audioFrameBytes = 8; audioRightOffset = 2; break;  //four 16 bit
    case 2: audioFrameBytes = 8; audioRightOffset = 4; break;  //two 32 bit
    case 3: audioFrameBytes = 16; audioRightOffset = 2; break; //eight 16 bit
    case 7: audioFrameBytes = 16; audioRightOffset = 4; break; //four 32 bit
    default: audioFrameBytes = 32; audioRightOffset = 4; break; //eight 32 bit
  }
  audioHalfFrames = (bufferBytes / audioFrameBytes) >> 1;

  //host output: 16-bit stereo periods of one half buffer each
  delete[] audioPeriod;
  audioPeriod = new uint8[audioHalfFrames * 4];
  nuonEnv.nuonAudioPlaybackRate = PEAudioRate();
  nuonEnv.nuonAudioBufferSize = audioHalfFrames * 8;
  nuonEnv.RestartAudio();
  nuonEnv.MuteAudio(false);

  audioStart = PETime();
  audioDue = 0;
  audioRaised = 0;
  bAudio = true;
}

void PumpAudio(const bool bRefresh)
{
  if(bRefresh)
    audioDue = ((PETime() - audioStart) * PEAudioRate()) / ((uint64)audioHalfFrames * 1000000);

  if(audioRaised >= audioDue)
    return;

  //more than a second behind: drop the backlog
  if((audioDue - audioRaised) * audioHalfFrames > PEAudioRate())
    audioRaised = audioDue - 1;

  //the previous interrupt has not been taken yet by an MPE that enables it
  for(uint32 i = 0; i < 4; i++)
    if(nuonEnv.mpe[i].intsrc & nuonEnv.mpe[i].inten1 & INT_AUDIO)
      return;

  //the half just played goes to the host
  const uint8* src = (const uint8*)nuonEnv.GetPointerToMemory(0, audioDMABase, false) + ((audioRaised & 1) ? audioHalfFrames * audioFrameBytes : 0);
  uint8* dst = audioPeriod;
  //32-bit samples that the serial interface sends right aligned carry 24 bits in bits 23-0
  const uint32 msb = ((audioRightOffset == 4) && !(audioSSCtrl & AUDIO_SS_LEFT_ALIGN)) ? 1 : 0;
  for(uint32 i = 0; i < audioHalfFrames; i++, src += audioFrameBytes, dst += 4)
  {
    dst[0] = src[msb];
    dst[1] = src[msb + 1];
    dst[2] = src[audioRightOffset + msb];
    dst[3] = src[audioRightOffset + msb + 1];
  }
  //no room in the host ring yet: the same half goes out at the next pump (the PE waits for its
  //interrupt meanwhile) instead of being dropped
  if(!nuonEnv.PushAudioPeriod(audioPeriod))
    return;

  audioRaised++;
  for(uint32 i = 0; i < 4; i++)
    nuonEnv.mpe[i].TriggerInterrupt(INT_AUDIO);
}

void SetVideoInterruptLine(const uint32 line)
{
  vidVint = line;
  bVidVintNew = true;
  if(!nuonEnv.bPEVideoInterrupt)
  {
    videoStart = PETime();
    videoPalRaster = n501PalRaster;
    videoLine = 0;
    videoLastLine = 0;
    nuonEnv.bPEVideoInterrupt = true;
  }
}

// The mode 2 register that a mode 1 register address also writes, 0 if none of the display's is known
uint32 VDGRegister2(const uint32 reg)
{
  if(reg >= 0x094 && reg <= 0x0A0)
    return VDG2_MAIN_HSTART + ((reg - 0x094) >> 2);
  if(reg >= 0x0AC && reg <= 0x0B8)
    return VDG2_PIX_VSTART + ((reg - 0x0AC) >> 2);
  if(reg >= 0x300 && reg <= 0x314)
    return VDG2_SP_ADDRESS + ((reg - 0x300) >> 2);
  if(reg >= 0x328 && reg <= 0x334)
    return VDG2_HL_VSTART + ((reg - 0x328) >> 2);
  switch(reg)
  {
    case VDG_LINE_LENGTH: return VDG2_LINE_LENGTH;
    case 0x104: return VDG2_PIX_PLEN;
    default: return 0;
  }
}

void SetVDGRegister(const uint32 reg, const uint32 data, const bool bMode2)
{
  if(bMode2)
    vdgRegs2[reg & 0x3FU] = data;
  else if(reg == VDG_CTRL)
  {
    //the display's switches, which mode 2 has in two registers
    vdgRegs2[VDG2_CTRL0] = (data & 0x100U) ? VDG_CTRL0_VIDEO_ENABLE : 0;
    vdgRegs2[VDG2_CTRL1] = vdgCtrl1 = (data & 0x809FU) | ((data >> 8) & 0x1F00U) | ((data >> 1) & 0x800000U);
  }
  else if(const uint32 reg2 = VDGRegister2(reg))
  {
    //mode 1 has a byte for each of the four colours and contrasts, mode 2 four bits
    if(reg2 == VDG2_SP_COLOR || reg2 == VDG2_SP_CONTRAST)
      vdgRegs2[reg2] = (data & 0xFU) | ((data >> 4) & 0xF0U) | ((data >> 8) & 0xF00U) | ((data >> 12) & 0xF000U);
    else
      vdgRegs2[reg2] = data;
  }
  if(bMode2 && (reg == VDG2_CTRL1))
    vdgCtrl1 = data;
  else if(bMode2 && (reg == VDG2_OSD_HSTART))
    vdgOsdHstart = data;
  else if(bMode2 && (reg == VDG2_OSD_HEND))
    vdgOsdHend = data;
  else if(bMode2 && (reg == VDG2_OSD_VSTART))
    vdgOsdVstart = data;
  else if(bMode2 && (reg == VDG2_OSD_VEND))
    vdgOsdVend = data;
  else if(bMode2 ? (reg == VDG2_PIX_VSTART) : (reg == VDG_PIX_VSTART))
    vdgPixVstart = data;
  else if(bMode2 ? (reg == VDG2_PIX_VEND) : (reg == VDG_PIX_VEND))
    vdgPixVend = data;
  else if(bMode2 ? (reg == VDG2_PIX_PLEN) : (reg == VDG_PIX_PLEN))
    vdgPixPlen = data;
}

void SetDMACRegister(const uint32 command)
{
  const uint32 channel = (command >> 28) & 3U;
  const uint32 reg = (command >> 24) & 0xFU;
  const uint32 data = command & 0xFFFFFFU;
  dmacRegs[channel][reg] = data;
  if(channel == DMAC_MAIN && reg == DMAC_BASE)
    dmacMainBase = data;
  else if(channel == DMAC_MAIN && reg == DMAC_BASE2)
    dmacMainBase2 = data;
  else if(channel == DMAC_MAIN && reg == DMAC_STEP)
    dmacMainStep = data;
  else if(channel == DMAC_MAIN && reg == DMAC_LINE)
    dmacMainLine = data;
  else if(channel == DMAC_MAIN && reg == DMAC_FETCH)
    dmacMainFetch = data;
  else if(channel == DMAC_MAIN && reg == DMAC_FORMAT)
    dmacMainFormat = data;
  else if(channel == DMAC_MAIN && reg == DMAC_ROWS)
    dmacMainRows = data;
  else if(channel == DMAC_MAIN && reg == DMAC_PHASE)
    dmacMainPhase = data;
  else if(channel == DMAC_OSD && reg == DMAC_BASE)
    dmacOsdBase = data;
  else if(channel == DMAC_OSD && reg == DMAC_ROWS)
    bOsdFetchSetUp = true;
  else if(channel == DMAC_SP && reg == DMAC_BASE)
    dmacSpBase = data;
  else if(channel == DMAC_HIGHLIGHT && reg == DMAC_BASE)
    dmacHighlightBase = data;
  else if((channel == DMAC_SP || channel == DMAC_HIGHLIGHT) && reg == DMAC_OFFSET)
  {
    //the last of the PE's writes for the field's SP, or for a highlight band
    if(channel == DMAC_SP)
    {
      //which field it is: the first row of the OSD fetch, which the PE sets up just before. With no
      //OSD fetch in this field (the player opens its panel), the other one than the last
      spCurrentField = bOsdFetchSetUp ? ((dmacRegs[DMAC_OSD][DMAC_ROWS] >> 12) & 1U) : (spCurrentField ^ 1U);
      bOsdFetchSetUp = false;
    }
    SpField& field = spField[spCurrentField];
    if(channel == DMAC_SP)
    {
      spShown[&field - spField] = field;
      spFieldsSinceSetup[&field - spField] = 0;
      field.bValid = true;
      field.address = ((dmacSpBase << 7) & ~0xFFU) | (((data >> 14) & 0xFU) << 4) | ((vdgRegs2[VDG2_SP_ADDRESS] >> 4) & 0xFU);
      field.hstart = vdgRegs2[VDG2_SP_HSTART];
      field.hend = vdgRegs2[VDG2_SP_HEND];
      field.vstart = vdgRegs2[VDG2_SP_VSTART];
      field.vend = vdgRegs2[VDG2_SP_VEND];
      field.color = vdgRegs2[VDG2_SP_COLOR];
      field.contrast = vdgRegs2[VDG2_SP_CONTRAST];
      field.clutFirst = (vdgRegs2[VDG2_SP_ADDRESS] & 0xFU) << 4;
      field.highlights.clear();
    }
    else
    {
      const uint32 address = ((dmacHighlightBase << 7) & ~0xFFU) | (((data >> 14) & 0xFU) << 4) | ((vdgRegs2[VDG2_SP_ADDRESS] >> 9) & 0xFU);
      SpHighlight hl{}; // the entries after hl.entries are saved too (PE_TransferState)
      hl.vstart = vdgRegs2[VDG2_HL_VSTART];
      hl.vend = vdgRegs2[VDG2_HL_VEND];
      hl.entries = (std::min)(vdgRegs2[VDG2_HL_ENTRIES] & 0xFU, 8U);
      const uint8* const p = MainBus(address, hl.entries * 6);
      if(!p)
        hl.entries = 0;
      for(uint32 i = 0; i < hl.entries; i++)
        for(uint32 j = 0; j < 3; j++)
          hl.entry[i][j] = (uint16)((p[i * 6 + j * 2] << 8) | p[i * 6 + j * 2 + 1]);
      if(hl.entries && (hl.vend > hl.vstart) && (field.highlights.size() < 16))
        field.highlights.push_back(hl);
    }
  }
}

// The full display's first column with the raster the PE has set up
uint32 FirstColumn()
{
  const uint32 length = vdgRegs2[VDG2_LINE_LENGTH];
  return length ? (VDG_FIRST_COLUMN + length - VDG_LINE_LENGTH_NTSC) : VDG_FIRST_COLUMN;
}

// Draws a field's subpicture into pixels (SP_WIDTH x SP_HEIGHT NUON 32-bit pixels), below what is
// there already.
void DrawSpField(const SpField& field, const uint32 bottom, uint32* const pixels)
{
  const uint32 mainHstart = FirstColumn();
  if(!field.bValid || (field.hstart < mainHstart) || (field.hend <= field.hstart) || (field.vstart < VDG_FIRST_LINE) || (field.vend < field.vstart))
    return;
  const uint8* const data = MainBus(field.address, 4);
  if(!data)
    return;
  const uint32 maxNibbles = (std::min)(SP_BUFFER_SIZE, MAIN_BUS_BASE + MAIN_BUS_SIZE - field.address) << 1;

  const uint32 x0 = (field.hstart - mainHstart) >> 2;
  const uint32 width = ((field.hend - field.hstart - 1) >> 2) + 1;
  uint32 nibble = 0;
  for(uint32 line = field.vstart; line < field.vend; line++)
  {
    const uint32 y = ((line - VDG_FIRST_LINE) << 1) + bottom;
    if(y >= SP_HEIGHT || nibble >= maxNibbles)
      return;

    //colours and contrasts at each x on this line
    const SpHighlight* hl = nullptr;
    for(const SpHighlight& h : field.highlights)
      if(line >= h.vstart && line < h.vend)
        hl = &h;

    uint32* const row = pixels + y * SP_WIDTH;
    uint32 x = 0;
    while(x < width)
    {
      //run lengths: 1 to 3 (1 nibble), 4 to 15 (2), 16 to 63 (3), 64 to 255 (4); 0 to the
      //end of the line
      uint32 code = 0;
      uint32 digits = 0;
      do
      {
        if(nibble >= maxNibbles)
          return;
        code = (code << 4) | ((data[nibble >> 1] >> ((nibble & 1) ? 0 : 4)) & 0xFU);
        nibble++;
        digits++;
      } while(digits < 4 && code < (1U << (2 * digits)));
      uint32 run = code >> 2;
      if(run == 0)
        run = width - x;
      run = (std::min)(run, width - x);
      const uint32 value = code & 3;
      for(uint32 i = 0; i < run; i++, x++)
      {
        const uint32 sx = x0 + x;
        if(sx >= SP_WIDTH)
          continue;
        uint32 color = field.color;
        uint32 contrast = field.contrast;
        if(hl)
          for(uint32 e = 0; e < hl->entries; e++)
            if(sx >= hl->entry[e][HL_FIRST_X])
            {
              contrast = hl->entry[e][HL_CONTRAST];
              color = hl->entry[e][HL_COLOR];
            }
        const uint32 k = (contrast >> (value << 2)) & 0xFU;
        if(k == 0)
          continue;
        //CLUT entries hold Y, Cr, Cb, A in memory order, as a 32-bit pixel; A is transparency
        uint8* const pixel = (uint8*)&row[sx];
        const uint8* const sp = (const uint8*)&vdgCLUT[field.clutFirst + ((color >> (value << 2)) & 0xFU)];
        const uint32 transparency = 255 - (((k + 1) * 255) >> 4);
        if(row[sx] == 0)
        {
          memcpy(pixel, sp, 3);
          pixel[3] = (uint8)transparency;
        }
        else if(pixel[3])
        {
          //seen through a translucent OSD pixel, as the film is: one pixel that mixes as the two do
          const uint32 osdPart = (255U - pixel[3]) * 255U;
          const uint32 spPart = pixel[3] * (255U - transparency);
          const uint32 sum = osdPart + spPart;
          if(sum == 0)
            continue;
          for(uint32 c = 0; c < 3; c++)
            pixel[c] = (uint8)((pixel[c] * osdPart + sp[c] * spPart + (sum >> 1)) / sum);
          pixel[3] = (uint8)((pixel[3] * transparency + 127U) / 255U);
        }
      }
    }
    //lines start on a byte
    nibble = (nibble + 1) & ~1U;
  }
}

// Composes the OSD (4-bit or 8-bit CLUT pixels) and the subpicture below it; false if the OSD
// cannot be drawn this way.
bool ComposeSp(const uint32 osdBase, const uint32 osdPitch, const uint32 osdWidth, const uint32 osdHeight, const uint32 osdPixType,
               const uint32 shownWidth, const uint32 shownHeight, uint32* const pixels)
{
  memset(pixels, 0, SP_WIDTH * SP_HEIGHT * sizeof(uint32));
  if(osdBase)
  {
    if(osdPixType != 1 && osdPixType != 3)
      return false;
    const uint32 bytes = (osdPixType == 1) ? ((osdPitch + 1) >> 1) : osdPitch;
    const uint8* const osd = MainBus(osdBase, bytes * osdHeight);
    if(!osd)
      return false;
    const uint32 x0 = (vdgOsdHstart > FirstColumn()) ? ((vdgOsdHstart - FirstColumn()) >> 2) : 0;
    const uint32 y0 = (vdgOsdVstart > VDG_FIRST_LINE) ? ((vdgOsdVstart - VDG_FIRST_LINE) << 1) : 0;
    for(uint32 y = 0; y < shownHeight && y0 + y < SP_HEIGHT; y++)
      for(uint32 x = 0; x < shownWidth && x0 + x < SP_WIDTH; x++)
      {
        const uint32 column = x * osdWidth / shownWidth;
        const uint8 b = osd[(y * osdHeight / shownHeight) * bytes + ((osdPixType == 1) ? (column >> 1) : column)];
        const uint32 index = (osdPixType == 1) ? ((column & 1) ? (b & 0xFU) : (b >> 4)) : b;
        //Y, Cr, Cb of 0 is transparent
        const uint32 c = vdgCLUT[index];
        uint8 ycrcb[4];
        memcpy(ycrcb, &c, 4);
        if(ycrcb[0] | ycrcb[1] | ycrcb[2])
          pixels[(y0 + y) * SP_WIDTH + x0 + x] = c;
      }
  }
  DrawSpField(spShown[0], 0, pixels);
  DrawSpField(spShown[1], 1, pixels);
  return true;
}

//drops the fields of a subpicture that is switched off or no longer set up; true if one is left
bool UpdateSpFields()
{
  for(uint32 i = 0; i < 2; i++)
    if(!(vdgCtrl1 & VDG_CTRL1_SP_ENABLE) || (spFieldsSinceSetup[i] > SP_STALE_FIELDS))
      spField[i].bValid = spShown[i].bValid = false;
  return spShown[0].bValid || spShown[1].bValid;
}

//the OSD channel the PE has set up, or none
void UpdateOsd()
{
  uint32 pixType = 0;
  switch((vdgCtrl1 >> 8) & 0x1FU)
  {
    case VDG_OSD_MODE_4BIT:
      pixType = 1;
      break;
    case VDG_OSD_MODE_8BIT:
      pixType = 3;
      break;
    default:
      pixType = 2;
      break;
  }
  const uint32 width = (vdgOsdHend > vdgOsdHstart) ? ((vdgOsdHend - vdgOsdHstart) >> 2) : 0;
  const uint32 height = (vdgOsdVend > vdgOsdVstart) ? ((vdgOsdVend - vdgOsdVstart) << 1) : 0;
  //the pixmap the DMA controller fetches, which the window can show scaled; one as large as the window
  //while the channel's registers give none
  uint32 base = dmacOsdBase << 7, pitch = width, srcWidth = width, srcHeight = height;
  const AriesDisplaySource source = DecodeAriesDisplay((vdgCtrl1 >> 8) & 0x1FU, PE_DisplayChannelDMA(DMAC_OSD));
  if(source.kind == AriesDisplaySource::Kind::Pixmap && source.pixelType == pixType &&
     (source.fieldLines == (height >> 1) || source.fieldLines + 1 == (height >> 1)) &&
     !(source.pitch & 7U) && source.pitch <= 0x7F8U && (pixType == 2 || source.pitch == source.width))
  {
    base = source.base;
    pitch = source.pitch;
    srcWidth = source.width;
    srcHeight = source.height;
  }
  const bool bOsd = (vdgCtrl1 & VDG_CTRL1_OSD_ENABLE) && base && width && height &&
    (srcWidth <= ALLOCATED_TEXTURE_WIDTH) && (srcHeight <= ALLOCATED_TEXTURE_HEIGHT) &&
    MainBus(base, ((pitch * srcHeight) << 2) >> ((pixType == 1) ? 3 : (pixType == 3) ? 2 : 1));
  if(UpdateSpFields())
  {
    std::vector<uint32>& pixels = spPixels[spPixelsShown ^ 1];
    pixels.resize(SP_WIDTH * SP_HEIGHT);
    if(ComposeSp(bOsd ? base : 0, pitch, srcWidth, srcHeight, pixType, width, height, pixels.data()))
    {
      spPixelsShown ^= 1;
      VidShowPresentationOverlay(0, SP_WIDTH, SP_HEIGHT, 4, { 0, 0, SP_WIDTH, SP_HEIGHT }, SP_HEIGHT, pixels.data());
      return;
    }
  }
  //its window in the raster: the player's panel has 480 lines of a PAL film's 576
  const AriesDisplayArea area = AriesWindowArea({ vdgOsdHstart, vdgOsdHend, vdgOsdVstart, vdgOsdVend }, height >> 1, FirstColumn(), VDG_FIRST_LINE, SP_WIDTH, SP_HEIGHT);
  VidShowPresentationOverlay(bOsd ? base : 0, srcWidth, srcHeight, pixType, area, SP_HEIGHT, nullptr,
    (pixType == 2) ? (uint8)(vdgRegs2[VDG2_OSD_ALPHA] & 0xFFU) : 0, pitch);
}

//Copies the rows up to last that the frame being fetched does not have yet
void CopyFilmRows(FilmFrame& film, uint32 last)
{
  last = (std::min)(last, uint32(VIDEO_HEIGHT_PAL));
  if(last <= film.rows)
    return;
  const auto copy = [&film](const uint32 plane, const uint32 to, const uint32 first, const uint32 end) {
    const uint32 address = plane + first * film.pitch, bytes = (end - first) * film.pitch;
    if(address >= MAIN_BUS_BASE && address - MAIN_BUS_BASE <= MAIN_BUS_SIZE - bytes)
      memcpy(&film.pixels[to + first * film.pitch], nuonEnv.GetPointerToSystemMemory(address), bytes);
  };
  copy(film.base, 0, film.rows, last);
  copy(film.chroma, PRESENTATION_CHROMA, film.rows >> 1, (last + 1) >> 1);
  film.rows = last;
}

//A DMA controller command, the long words with bit 30 set: $52 fetches a line, $58 ends the field's
//list of the channels in its bits 0-3.
void SetDMACCommand(const uint32 word)
{
  constexpr uint32 FILTER_ROWS = 4; //the most rows filtered for a line
  FilmFrame& film = filmFrame[filmFetched];
  if((word >> 24) == 0x58 && (word & 1))
  {
    //The rows from one line to the next, as the PE's list has them, are the step times a whole number: 2
    //for a full screen (step 1) and a letterbox (4/3), 5 for a window of 90 lines a field (16/15).
    const uint64 step = uint64(dmacMainStep & ~1U) * (film.lines - 1);
    film.skip = (film.rows && film.lines > 1 && film.last > film.first && step) ?
      (std::max)(1U, uint32((uint64(film.last - film.first) * DMAC_STEP_ONE + step / 2) / step)) : 2;
    //the last line can end short of the frame's last rows, by the rows from one line to the next
    if(film.rows)
      CopyFilmRows(film, film.rows + FILTER_ROWS + film.skip * dmacMainStep / DMAC_STEP_ONE);
    filmFetched ^= 1;
    filmFrame[filmFetched].rows = 0;
    return;
  }
  const uint32 pitch = (dmacMainLine & 0x3FFU) << 4;
  if((word >> 24) != 0x52 || (vdgCtrl1 & 0x1FU) < VDG_MODE_MPEG_PROGRESSIVE || !pitch || pitch > ALLOCATED_TEXTURE_WIDTH)
    return;
  if(!film.rows)
  {
    film.base = dmacMainBase << 7;
    film.chroma = dmacMainBase2 << 7;
    film.pitch = pitch;
    film.first = dmacMainRows >> 12;
    film.lines = 0;
    film.pixels.resize(PRESENTATION_CHROMA * 3 / 2);
  }
  else if(film.base != dmacMainBase << 7 || film.chroma != dmacMainBase2 << 7 || film.pitch != pitch)
    return;
  film.last = dmacMainRows >> 12;
  film.lines++;
  CopyFilmRows(film, film.last + FILTER_ROWS);
}

//The film: the MPEG frame the DMA controller fetches, in the VDG's window. The DMA controller gets a
//list with the frame's row for each line of the field, and the row's fraction of a step changes from
//line to line, but the planes and the step are those of the whole field. False if there is none.
bool ShowMpegFrame()
{
  const uint32 mode = vdgCtrl1 & 0x1FU;
  const uint32 width = vdgPixPlen >> 2;
  const uint32 height = (vdgPixVend > vdgPixVstart) ? ((vdgPixVend - vdgPixVstart) << 1) : 0;
  const bool mpeg = (vdgCtrl1 & VDG_CTRL1_MAIN_ENABLE) && mode >= VDG_MODE_MPEG_PROGRESSIVE && mode <= VDG_MODE_MPEG_INTERLACED + 1 &&
                    width && width <= ALLOCATED_TEXTURE_WIDTH && height && height <= ALLOCATED_TEXTURE_HEIGHT;
  // Even an engine with a known front-buffer pointer can place chroma elsewhere
  // and display a scaled window. The programmed DMA layout describes both planes.
  if(mpeg && dmacMainBase && (!bDisplayFrameKnown || dmacMainBase2))
  {
    //the frame the DMA controller fetches, scaled into the main channel's lines (letterbox)
    const uint32 step = dmacMainStep & ~1U;
    const FilmFrame& film = filmFrame[filmFetched ^ 1];
    uint32 frameHeight = step ? (uint32((uint64(height >> 1) * film.skip * step + (DMAC_STEP_ONE >> 1)) / DMAC_STEP_ONE) & ~1U) : height;
    if(frameHeight == 0 || frameHeight > VIDEO_HEIGHT_PAL)
      frameHeight = height;
    const uint32 top = (vdgPixVstart > VDG_FIRST_LINE) ? ((vdgPixVstart - VDG_FIRST_LINE) << 1) : 0;
    if (!top && (height == VIDEO_HEIGHT_NTSC || height == VIDEO_HEIGHT_PAL))
      peApertureHeight = height;
    const bool bLetterbox = (frameHeight != height) || top;
    const uint32 displayHeight = bLetterbox ? (std::max)(SP_HEIGHT, top + height) : height;
    //part of the frame's width scaled across the display (pan-scan, zoom)
    const uint32 stride = (dmacMainLine & 0x3FFU) << 4;
    const uint32 hstep = vdgRegs2[VDG2_MAIN_HSTEP];
    const uint32 hstart = vdgRegs2[VDG2_MAIN_HSTART];
    PresentationColumns columns = {};
    uint32 frameWidth = width;
    if(stride && (stride <= ALLOCATED_TEXTURE_WIDTH) && hstep && (stride != width || hstep != PRESENTATION_STEP_ONE || (hstart && hstart != FirstColumn())))
    {
      columns.stride = stride;
      columns.left = ((dmacMainFetch >> 14) & 0xFU) << 3;
      columns.shownWidth = (std::min)(width, stride - (std::min)(stride, columns.left));
      columns.step = hstep;
      columns.x = ((int32)hstart - (int32)FirstColumn()) / 4;
      frameWidth = VIDEO_WIDTH; //x and step are in pixels of the display, whatever the frame's width
    }
    const uint32 frame = dmacMainBase << 7;
    const uint32 chroma = dmacMainBase2 << 7;
    static const bool traceGeometry = getenv("NUANCE_TRACE_TIMING") != nullptr;
    static uint32 previousStep = ~0u, previousStart = ~0u, previousHeight = 0;
    if (traceGeometry && (step != previousStep || top != previousStart || height != previousHeight)) {
      fprintf(stderr, "PE display: width %u, source rows %u, output rows %u, window %u+%u, vstart %u, step %x, pitch %u\n",
              frameWidth, frameHeight, displayHeight, top, height, vdgPixVstart, step, stride);
      previousStep = step; previousStart = top; previousHeight = height;
    }
    if (auto cd = SamsungDriveCd(); cd && cd->codedWidth && stride==cd->codedWidth)
      frameHeight=cd->codedHeight;
    const uint32 pixels = (columns.stride ? columns.stride : frameWidth) * frameHeight;
    const auto planeFits = [](uint32 address, uint32 bytes) {
      return address >= MAIN_BUS_BASE && address - MAIN_BUS_BASE <= MAIN_BUS_SIZE - bytes;
    };
    const bool bChroma = planeFits(chroma, pixels / 2);
    if(displayHeight <= ALLOCATED_TEXTURE_HEIGHT && planeFits(frame, bChroma ? pixels : pixels + pixels / 2))
    {
      VidShowPresentationFrame(frame, frameWidth, displayHeight, mode >= VDG_MODE_MPEG_INTERLACED, bChroma ? chroma : 0, frameHeight,
        bLetterbox ? top : 0, bLetterbox ? height : 0, columns,
        (film.rows >= frameHeight && film.base == frame && film.chroma == chroma && film.pitch == stride) ? film.pixels.data() : nullptr);
      return true;
    }
  }
  return false;
}

//once per field: the main channel shows the frame the PE displays, the OSD channel the PE's OSD
void UpdateDisplay()
{
  const uint32 mode = vdgCtrl1 & 0x1FU;
  const bool bEnabled = (vdgCtrl1 & VDG_CTRL1_MAIN_ENABLE) != 0;
  if(!bEnabled && !(vdgCtrl1 & VDG_CTRL1_OSD_ENABLE) && !bDisplayTaken)
    return;
  bDisplayTaken = true;

  if(bEnabled && mode < VDG_MODE_MPEG_PROGRESSIVE)
  {
    //a pixmap the player draws itself (its screens, VLM-2), not a decoded frame
    const AriesDisplayDma dma = { dmacMainBase << 7, dmacMainBase2 << 7, dmacMainLine, dmacMainFormat, dmacMainRows, dmacMainFetch, dmacMainPhase, dmacMainStep };
    const AriesDisplayWindow window = { vdgRegs2[VDG2_MAIN_HSTART], vdgRegs2[VDG2_MAIN_HEND], vdgPixVstart, vdgPixVend };
    if(VidShowDisplayChannel(mode, dma, window, FirstColumn(), VDG_FIRST_LINE))
    {
      UpdateOsd();
      return;
    }
  }

  if(ShowMpegFrame())
  {
    UpdateOsd();
    return;
  }
  const uint32 width = vdgPixPlen >> 2;
  const uint32 height = (vdgPixVend > vdgPixVstart) ? ((vdgPixVend - vdgPixVstart) << 1) : 0;
  const bool mpeg = bEnabled && mode >= VDG_MODE_MPEG_PROGRESSIVE && mode <= VDG_MODE_MPEG_INTERLACED + 1 &&
                    width && width <= ALLOCATED_TEXTURE_WIDTH && height && height <= ALLOCATED_TEXTURE_HEIGHT;
  uint32 frame = mpeg && bDisplayFrameKnown ? Read32(PE_DISPLAY_FRAME) : 0;
  if(frame < MAIN_BUS_BASE || frame - MAIN_BUS_BASE > MAIN_BUS_SIZE - (width * height * 3 / 2))
    frame = 0;
  VidShowPresentationFrame(frame, width, height, mode >= VDG_MODE_MPEG_INTERLACED);
  UpdateOsd();
}

void PumpVideo(const bool bRefresh)
{
  //the firmware changed the raster: the count goes on from the same line at the new line rate
  if(videoPalRaster != n501PalRaster)
  {
    videoPalRaster = n501PalRaster;
    videoStart = PETime() - (videoLine * 1000000000ull) / VIDEO_LINES_PER_SECOND_X1000;
  }
  if(bRefresh)
    videoLine = ((PETime() - videoStart) * VIDEO_LINES_PER_SECOND_X1000) / 1000000000ull;

  if(videoLine <= videoLastLine)
    return;

  //more than a second behind: drop the backlog
  if(videoLine - videoLastLine > VIDEO_LINES * 60)
    videoLastLine = videoLine - 1;

  //first line after the last one checked whose counter (line % 525 + 1) is vidVint. The
  //handler programs the next line while the counter runs on from PE time; a line it
  //programs late (already passed by up to VIDEO_LATE_LINES) is taken as reached now
  //rather than in the next frame, as the emulated MPE cannot always answer within a line.
  const uint64 first = videoLastLine + 1;
  const uint64 target = (vidVint >= 1 && vidVint <= VIDEO_LINES) ? (vidVint - 1) : 0;
  const uint64 wait = (target + VIDEO_LINES - (first % VIDEO_LINES)) % VIDEO_LINES;
  uint64 hit = first + wait;
  if(bVidVintNew && (wait >= VIDEO_LINES - VIDEO_LATE_LINES))
    hit = videoLastLine;
  else if(hit > videoLine)
  {
    videoLastLine = videoLine;
    return;
  }

  //the interrupt is taken as raised on that line: a new line programmed in the
  //interrupt handler is compared from there on
  videoLastLine = hit;
  bVidVintNew = false;
  for(uint32 i = 0; i < 4; i++)
    nuonEnv.mpe[i].TriggerInterrupt(INT_VIDTIMER);
}

void SetTimer(const uint32 which, const uint32 count)
{
  SystemTimer& t = timer[which];
  if(count & 0xFFFFFU)
  {
    t.clocks = (uint64)(timerPre + 1) * (uint64)((count & 0xFFFFFU) + 1);
    t.start = PETime();
    t.due = 0;
    t.raised = 0;
    t.bRunning = true;
  }
  else
    t.bRunning = false;
  //the scheduler's timer is off while the PE runs it
  nuonEnv.timer_rate[which] = 0;
}

void PumpTimer(const uint32 which, const bool bRefresh)
{
  SystemTimer& t = timer[which];
  if(bRefresh)
    t.due = ((PETime() - t.start) * SYSTEM_CLOCKS_PER_USEC) / t.clocks;

  if(t.raised >= t.due)
    return;

  //more than a second behind: drop the backlog
  if((t.due - t.raised) * t.clocks > SYSTEM_CLOCKS_PER_USEC * 1000000)
    t.raised = t.due - 1;

  //the previous interrupt has not been taken yet (timer 0: by MPE3, which runs the PE's
  //clock; timer 1: by an MPE that enables it)
  const uint32 bit = timerInterrupt[which];
  if(which == 0)
  {
    if(nuonEnv.mpe[3].intsrc & bit)
      return;
  }
  else
  {
    for(uint32 i = 0; i < 4; i++)
      if(nuonEnv.mpe[i].intsrc & nuonEnv.mpe[i].inten1 & bit)
        return;
  }

  t.raised++;
  for(uint32 i = 0; i < 4; i++)
    nuonEnv.mpe[i].TriggerInterrupt(bit);
}

uint8 semaphores[256]; // of the DMA controller
uint8 semaphoreRegister;

void InvalidateCode()
{
  for(uint32 i = 0; i < 4; i++)
    nuonEnv.mpe[i].bInvalidateInstructionCaches = true;
}

void Reply(const uint32 target, const uint32 source, const uint32 w0, const uint32 w1, const uint32 info = 0)
{
  if(target > 3)
    return;
  MPE& mpe = nuonEnv.mpe[target];
  if(mpe.commctl & COMM_RECV_BUFFER_FULL_BIT)
    return;
  mpe.commrecv[0] = w0;
  mpe.commrecv[1] = w1;
  mpe.commrecv[2] = 0;
  mpe.commrecv[3] = 0;
  mpe.comminfo = (mpe.comminfo & 0xFFU) | (info << 16);
  mpe.commctl &= ~(COMM_SOURCE_ID_BITS);
  mpe.commctl |= (COMM_RECV_BUFFER_FULL_BIT | (source << 16));
  mpe.TriggerInterrupt(INT_COMMRECV);
}

} // namespace

namespace
{
// The main and OSD channels' windows
constexpr uint32 WINDOW_REGISTERS[] = { VDG2_MAIN_HSTEP, VDG2_MAIN_HSTART, VDG2_MAIN_HEND, VDG2_OSD_HSTART, VDG2_OSD_HEND,
  VDG2_PIX_VSTART, VDG2_PIX_VEND, VDG2_OSD_VSTART, VDG2_OSD_VEND, VDG2_PIX_PLEN };
uint32 keptWindows[std::size(WINDOW_REGISTERS)];
bool bWindowsKept = false;
uint64 windowsSet = 0; // cycle of the last change

void SwapKeptWindows()
{
  for(uint32 i = 0; i < std::size(WINDOW_REGISTERS); i++)
  {
    const uint32 now = vdgRegs2[WINDOW_REGISTERS[i]];
    SetVDGRegister(WINDOW_REGISTERS[i], keptWindows[i], true);
    keptWindows[i] = now;
  }
}
} // namespace

void PE_ResetDisplay()
{
  vdgCtrl1 = 0;
  vdgPixVstart = 0;
  vdgPixVend = 0;
  vdgPixPlen = 0;
  vdgOsdHstart = 0;
  vdgOsdHend = 0;
  vdgOsdVstart = 0;
  vdgOsdVend = 0;
  peApertureHeight = VIDEO_HEIGHT;
  dmacMainBase = 0;
  dmacMainBase2 = 0;
  dmacMainStep = 0;
  dmacMainLine = 0;
  dmacMainFetch = 0;
  dmacMainFormat = 0;
  dmacMainRows = 0;
  dmacMainPhase = 0;
  dmacOsdBase = 0;
  dmacSpBase = 0;
  dmacHighlightBase = 0;
  memset(vdgRegs2, 0, sizeof(vdgRegs2));
  memset(dmacRegs, 0, sizeof(dmacRegs));
  //the player starts in the TV system of its settings
  n501PalRaster = n501Settings.pal;
  for(uint32 i = 0; i < 2; i++)
  {
    spField[i].bValid = spShown[i].bValid = false;
    spField[i].highlights.clear();
    spShown[i].highlights.clear();
    spFieldsSinceSetup[i] = 0;
  }
  spCurrentField = 0;
  bOsdFetchSetUp = false;
  filmFrame[0].rows = filmFrame[1].rows = 0;
  filmFrame[0].skip = filmFrame[1].skip = 2;
  bWindowsKept = false;
  windowsSet = 0;
}

// The registers of the display that a packet to the VDG ($41) or the DMA controller ($47) writes.
// The packets are the same whether the player's own boot code (LLE) or PE_Load started the PE.
void PE_SetDisplayRegisters(const uint32 target, const uint32 packet[4])
{
  if(target == COMM_ID_MAIN_DMA)
  {
    //the main channel's fetch is set up for the next field: the last one's windows are no longer needed
    if(std::any_of(packet, packet + 4, [](const uint32 word) { return (word >> 24) == DMAC_FORMAT; }))
      bWindowsKept = false;
    for(uint32 i = 0; i < 4; i++)
      if(!(packet[i] >> 30))
        SetDMACRegister(packet[i]);
      else
        SetDMACCommand(packet[i]);
    return;
  }

  //Mode 1: register writes (bit 31) in long words 0/1 and 2/3. Mode 2: four register writes.
  if((packet[0] >> 30) == 1)
  {
    //long words with bit 31 set are not register writes
    for(uint32 i = 0; i < 4; i++)
      if(!(packet[i] >> 31))
        SetVDGRegister((packet[i] >> 24) & 0x3FU, packet[i] & 0xFFFFFFU, true);
    return;
  }
  //an unused second pair holds what the registers of the sender had: not a register's address
  for(uint32 i = 0; i < 4; i += 2)
    if(packet[i] >> 31)
      SetVDGRegister(packet[i] & 0x3FFFFFFFU, packet[i + 1], false);
}

void PE_KeepWindows(const uint32 packet[4])
{
  const auto window = [](const uint32 reg) { return std::find(std::begin(WINDOW_REGISTERS), std::end(WINDOW_REGISTERS), reg) != std::end(WINDOW_REGISTERS); };
  bool bWindow = false;
  if((packet[0] >> 30) == 1)
    bWindow = std::any_of(packet, packet + 4, [&](const uint32 word) { return !(word >> 31) && window((word >> 24) & 0x3FU); });
  else
    for(uint32 i = 0; i < 4; i += 2)
      bWindow |= (packet[i] >> 31) && window(VDGRegister2(packet[i] & 0x3FFFFFFFU));
  if(!bWindow)
    return;
  const uint64 now = MachineCycle();
  const auto shown = [now](const uint32 first, const uint32 end) {
    return vdgRegs2[first] && vdgRegs2[end] > vdgRegs2[first] && playerRaster.Passed(vdgRegs2[first], windowsSet, now);
  };
  if(shown(VDG2_PIX_VSTART, VDG2_PIX_VEND) || shown(VDG2_OSD_VSTART, VDG2_OSD_VEND))
  {
    for(uint32 i = 0; i < std::size(WINDOW_REGISTERS); i++)
      keptWindows[i] = vdgRegs2[WINDOW_REGISTERS[i]];
    bWindowsKept = true;
  }
  windowsSet = now;
}

void PE_TransferState(StateIO& io)
{
  io.fields(bLoaded, nuonEnv.bPEPump, nuonEnv.bPEVideoInterrupt, n501PalRaster);
  io.values(savedPETable);
  io.values(savedHALTable);
  io.values(savedIRAM);
  io.values(savedDTRAM);
  io.fields(savedMPE3.intvec1, savedMPE3.intvec2, savedMPE3.intctl, savedMPE3.inten1, savedMPE3.inten2sel, savedMPE3.sp);
  io.fields(peTimeCounted, timerPre, halTable);
  io.values(savedTimerRate);
  for(SystemTimer& t : timer)
  {
    io.fields(t.bRunning, t.clocks, t.start, t.due, t.raised);
    if(t.bRunning && !t.clocks)
      io.reject();
  }
  io.values(semaphores);
  io.scalar(semaphoreRegister);
  io.values(lastSeek);
  io.scalar(discFileSector);

  io.fields(audioDMABase, audioDMACtrl, bAudio, audioFrameBytes, audioRightOffset, audioSSCtrl, audioHalfFrames, audioStart, audioDue, audioRaised);
  if(io.reading())
  {
    delete[] audioPeriod;
    audioPeriod = nullptr;
    if(bAudio && (!audioHalfFrames || audioHalfFrames > 65536))
    {
      bAudio = false;
      io.reject();
    }
    if(bAudio)
      audioPeriod = new uint8[audioHalfFrames * 4];
  }
  //the program's buffer, as the memory it is in and the place there
  uint32 bank = nuonEnv.AudioMemoryBank(savedAudio.buffer), offset = savedAudio.buffer ? uint32(savedAudio.buffer - nuonEnv.AudioMemory(bank)) : 0;
  io.fields(savedAudio.rate, savedAudio.bufferSize, savedAudio.channelMode, savedAudio.oldChannelMode, bank, offset);
  if(io.reading())
  {
    uint8* const memory = nuonEnv.AudioMemory(bank, offset);
    savedAudio.buffer = memory ? memory + offset : nullptr;
  }

  io.fields(vidVint, videoPalRaster, videoStart, videoLine, videoLastLine, bVidVintNew);
  io.fields(vdgCtrl1, vdgPixVstart, vdgPixVend, vdgPixPlen, vdgOsdHstart, vdgOsdHend, vdgOsdVstart, vdgOsdVend);
  io.fields(dmacMainBase, dmacMainBase2, dmacMainStep, dmacMainLine, dmacMainFetch, dmacMainFormat, dmacMainRows, dmacMainPhase,
            dmacOsdBase, dmacSpBase, dmacHighlightBase);
  io.scalar(peApertureHeight);
  if(peApertureHeight != VIDEO_HEIGHT_NTSC && peApertureHeight != VIDEO_HEIGHT_PAL)
    io.reject();
  io.values(vdgRegs2);
  for(auto& channel : dmacRegs)
    io.values(channel);
  io.values(keptWindows);
  io.fields(bWindowsKept, windowsSet, bDisplayFrameKnown, bDisplayTaken, displayField);

  //the subpicture's fields, and the overlay composed last
  for(SpField* const fields : { spField, spShown })
    for(uint32 i = 0; i < 2; i++)
    {
      SpField& f = fields[i];
      io.fields(f.bValid, f.address, f.hstart, f.hend, f.vstart, f.vend, f.color, f.contrast, f.clutFirst);
      if(f.bValid && (f.address < MAIN_BUS_BASE || f.address - MAIN_BUS_BASE >= MAIN_BUS_SIZE || f.clutFirst > 0xF0))
        io.reject();
      if(!io.length(f.highlights, 16, 60))
        return;
      for(SpHighlight& h : f.highlights)
      {
        io.fields(h.vstart, h.vend, h.entries);
        for(auto& entry : h.entry)
          io.values(entry);
        if(h.entries > std::size(h.entry))
          io.reject();
      }
    }
  io.values(spFieldsSinceSetup);
  io.fields(spCurrentField, bOsdFetchSetUp, spPixelsShown);
  if(spCurrentField > 1 || spPixelsShown > 1)
  {
    io.reject();
    spCurrentField = spPixelsShown = 0;
  }
  std::vector<uint32>& overlay = spPixels[spPixelsShown];
  if(!io.length(overlay, SP_WIDTH * VIDEO_HEIGHT_PAL, 4))
    return;
  io.bytes(overlay.data(), overlay.size() * 4);

  //the film's frames
  for(FilmFrame& film : filmFrame)
  {
    io.fields(film.base, film.chroma, film.pitch, film.rows, film.first, film.last, film.lines, film.skip);
    io.blob(film.pixels, PRESENTATION_CHROMA * 3 / 2);
    if(film.pitch > ALLOCATED_TEXTURE_WIDTH || film.rows > VIDEO_HEIGHT_PAL || (film.rows && film.pixels.size() != PRESENTATION_CHROMA * 3 / 2))
    {
      film.rows = 0;
      io.reject();
    }
  }
  io.scalar(filmFetched);
  if(filmFetched > 1)
  {
    filmFetched = 0;
    io.reject();
  }
}

uint32 PE_HostPicture(const uint8* const pixels)
{
  for(uint32 i = 0; pixels && i < 2; i++)
  {
    if(pixels == filmFrame[i].pixels.data())
      return 1 + i;
    if(pixels == (const uint8*)spPixels[i].data())
      return 3 + i;
  }
  return 0;
}

const uint8* PE_HostPicturePixels(const uint32 picture)
{
  if(picture == 1 || picture == 2)
    return filmFrame[picture - 1].pixels.empty() ? nullptr : filmFrame[picture - 1].pixels.data();
  if(picture == 3 || picture == 4)
    return spPixels[picture - 3].empty() ? nullptr : (const uint8*)spPixels[picture - 3].data();
  return nullptr;
}

bool PE_WindowsKept()
{
  return bWindowsKept;
}

uint32 PE_VDGRegister(const uint32 reg)
{
  return vdgRegs2[reg & 0x3FU];
}

AriesDisplayDma PE_DisplayChannelDMA(const uint32 channel)
{
  const uint32* const regs = dmacRegs[channel & 3U];
  return { regs[DMAC_BASE] << 7, regs[DMAC_BASE2] << 7, regs[DMAC_LINE], regs[DMAC_FORMAT], regs[DMAC_ROWS], regs[DMAC_FETCH], regs[DMAC_PHASE], regs[DMAC_STEP] };
}

void PE_DisplayOrigin(uint32& column, uint32& line)
{
  column = FirstColumn();
  line = (vdgRegs2[VDG2_LINES] == VIDEO_LINES) ? VDG_FIRST_LINE : 0;
}

// The lines of the picture, by the raster: 525-line starts of a PAL disc fill the display too
static void SetApertureByRaster()
{
  const uint32 lines = vdgRegs2[VDG2_LINES];
  peApertureHeight = (lines == 525) ? VIDEO_HEIGHT_NTSC : (lines == 625) ? VIDEO_HEIGHT_PAL : VIDEO_HEIGHT;
}

bool PE_ShowFilm()
{
  SetApertureByRaster();
  if(!bWindowsKept)
    return ShowMpegFrame();
  SwapKeptWindows();
  const bool bShown = ShowMpegFrame();
  SwapKeptWindows();
  return bShown;
}

void PE_ShowOverlay()
{
  SetApertureByRaster();
  for(uint32 i = 0; i < 2; i++)
    spFieldsSinceSetup[i]++;
  if(bWindowsKept)
    SwapKeptWindows();
  UpdateOsd();
  if(bWindowsKept)
    SwapKeptWindows();
  bWindowsKept = false;
}

void PE_RefreshDisplay()
{
  if(bLoaded && nuonEnv.bPEVideoInterrupt)
    UpdateDisplay();
}

bool PE_IsLoaded()
{
  return bLoaded;
}

void PE_InitHALJumpTable()
{
  for(uint32 i = 0; i < HAL_ENTRIES; i++)
    PatchJumptable(HAL_JUMPTABLE_START + (i << 3), ROM_HAL_BASE + (i << 3));
}

void PE_Load(MPE &mpe)
{
  (void)mpe;
  //the player application runs the PE of its own firmware ROM
  const std::string& file = (nuonEnv.presentationEngineFile.empty() && PlayerROM_IsPlayerRunning()) ? nuonEnv.playerROMFile : nuonEnv.presentationEngineFile;
  if(bLoaded || file.empty())
    return;

  MPE& mpe3 = nuonEnv.mpe[3];

  memcpy(savedPETable, SystemRAM(PE_TABLE_START), PE_TABLE_SIZE);
  memcpy(savedHALTable, SystemRAM(HAL_JUMPTABLE_START), HAL_TABLE_SIZE);
  memcpy(savedIRAM, MPE3Local(MPE3_IRAM_START), MPE3_IRAM_SIZE);
  memcpy(savedDTRAM, MPE3Local(MPE3_DTRAM_START), MPE3_DTRAM_SIZE);
  savedMPE3 = { mpe3.intvec1, mpe3.intvec2, mpe3.intctl, mpe3.inten1, mpe3.inten2sel, mpe3.sp };
  savedTimerRate[0] = nuonEnv.timer_rate[0];
  savedTimerRate[1] = nuonEnv.timer_rate[1];
  timerPre = 0;
  timer[0].bRunning = false;
  timer[1].bRunning = false;
  halTable = 0;
  audioDMABase = 0;
  audioDMACtrl = 0;
  audioSSCtrl = 0;
  bAudio = false;
  vidVint = 0;
  PE_ResetDisplay();
  bDisplayTaken = false;
  displayField = ~0ull;

  //The image's placeholder sections for the firmware's own tables (BIOS, HAL) are not loaded;
  //its PE API jump table replaces the stub table. The image is an unpacked COFF file or the pe
  //file of a player firmware ROM.
  bool bImage;
  if(PlayerROM_IsImage(file.c_str()))
  {
    uint32 size;
    const uint8* const pe = PlayerROM_Load(file) ? PlayerROM_File("pe", size) : nullptr;
    bImage = pe && (mpe3.LoadCoffBuffer(pe, size) != 0);
    if(bImage)
      N501CorrectPlayerText(SystemRAM(N501_PLAYER_TEXT));
  }
  else
    bImage = mpe3.LoadCoffFile(file.c_str(), false);
  if(!bImage)
  {
    memcpy(SystemRAM(PE_TABLE_START), savedPETable, PE_TABLE_SIZE);
    return;
  }

  for(uint32 i = 0; i < HAL_ENTRIES; i++)
    PatchJumptable(HAL_JUMPTABLE_START + (i << 3), ROM_HAL_BASE + (i << 3));
  if(PlayerROM_IsImage(file.c_str()))
    HAL_InstallROMEntries(mpe3);

  //the program's audio buffer is not played while the PE is loaded
  savedAudio = { nuonEnv.nuonAudioPlaybackRate, nuonEnv.nuonAudioBufferSize, nuonEnv.nuonAudioChannelMode,
                 nuonEnv.oldNuonAudioChannelMode, nuonEnv.pNuonAudioBuffer };
  nuonEnv.pNuonAudioBuffer = nullptr;

  bDisplayFrameKnown = (memcmp(SystemRAM(PE_DISPLAY_FRAME_CODE), PE_DISPLAY_FRAME_CODE_BYTES, sizeof(PE_DISPLAY_FRAME_CODE_BYTES)) == 0);

  InvalidateCode();
  bLoaded = true;
  nuonEnv.bPEPump = true;
}

void PE_Unload()
{
  if(!bLoaded)
    return;

  //The PE runs its own code on MPE0-2: stop it. The program restarts the media MPE
  //(MediaInitMPE) and its own MPEs afterwards.
  for(uint32 i = 0; i < 3; i++)
    nuonEnv.mpe[i].Halt();

  //Leave their comm interfaces as a reset would. A packet that the drive, the BDU or another MPE
  //delivered just before the unload would otherwise be taken as the first command by the program
  //that the game starts on that MPE next (Freefall: drive data in MPE1's receive buffer, read as a
  //DMA request by the game's MPE1 DMA server)
  for(uint32 i = 0; i < 3; i++)
  {
    MPE& m = nuonEnv.mpe[i];
    if((m.commctl & COMM_XMIT_BUFFER_FULL_BIT) && nuonEnv.pendingCommRequests)
      nuonEnv.pendingCommRequests--;
    m.commctl &= ~(COMM_RECV_BUFFER_FULL_BIT | COMM_SOURCE_ID_BITS | COMM_XMIT_BUFFER_FULL_BIT | COMM_XMIT_FAILED_BIT);
    m.intsrc &= ~(INT_COMMRECV | INT_COMMXMIT);
  }

  memcpy(SystemRAM(PE_TABLE_START), savedPETable, PE_TABLE_SIZE);
  memcpy(SystemRAM(HAL_JUMPTABLE_START), savedHALTable, HAL_TABLE_SIZE);
  memcpy(MPE3Local(MPE3_IRAM_START), savedIRAM, MPE3_IRAM_SIZE);
  memcpy(MPE3Local(MPE3_DTRAM_START), savedDTRAM, MPE3_DTRAM_SIZE);

  MPE& mpe3 = nuonEnv.mpe[3];
  mpe3.intvec1 = savedMPE3.intvec1;
  mpe3.intvec2 = savedMPE3.intvec2;
  mpe3.intctl = savedMPE3.intctl;
  mpe3.inten1 = savedMPE3.inten1;
  mpe3.inten2sel = savedMPE3.inten2sel;
  mpe3.sp = savedMPE3.sp;

  timer[0].bRunning = false;
  timer[1].bRunning = false;
  nuonEnv.bPEPump = false;
  //the clips' disc leaves the drive with the PE
  if(discDrive.programDisc && discDrive.disc)
  {
    const uint32 mode = discDrive.halCdiMode;
    discDrive = DiscDrive{};
    discDrive.halCdiMode = mode;
    driveDiscFile.clear();
  }
  nuonEnv.timer_rate[0] = savedTimerRate[0];
  nuonEnv.timer_rate[1] = savedTimerRate[1];

  bAudio = false;
  nuonEnv.bPEVideoInterrupt = false;
  //the emulator's BIOS takes the video interrupt, the audio output and timer 0 back from the raster
  //compare, the audio DMA and the timer the player's PE set up
  StopPlayerRaster();
  StopPlayerAudio();
  StopPlayerTimer();
  VidEndPresentation();
  const bool bRestartAudio = (nuonEnv.nuonAudioPlaybackRate != savedAudio.rate) || (nuonEnv.nuonAudioBufferSize != savedAudio.bufferSize);
  nuonEnv.nuonAudioPlaybackRate = savedAudio.rate;
  nuonEnv.nuonAudioBufferSize = savedAudio.bufferSize;
  nuonEnv.nuonAudioChannelMode = savedAudio.channelMode;
  nuonEnv.oldNuonAudioChannelMode = savedAudio.oldChannelMode;
  nuonEnv.pNuonAudioBuffer = savedAudio.buffer;
  if(bRestartAudio)
    nuonEnv.RestartAudio();

  InvalidateCode();
  bLoaded = false;
}

void PE_Reset()
{
  //a program's disc leaves the drive (the player's keeps its own)
  EjectProgramDisc();
  driveDiscFile.clear();

  if(!bLoaded)
    return;

  memcpy(SystemRAM(PE_TABLE_START), savedPETable, PE_TABLE_SIZE);
  memcpy(SystemRAM(HAL_JUMPTABLE_START), savedHALTable, HAL_TABLE_SIZE);
  timer[0].bRunning = false;
  timer[1].bRunning = false;
  nuonEnv.timer_rate[0] = savedTimerRate[0];
  nuonEnv.timer_rate[1] = savedTimerRate[1];
  nuonEnv.bPEPump = false;
  nuonEnv.bPEVideoInterrupt = false;
  StopPlayerRaster();
  StopPlayerAudio();
  StopPlayerTimer();
  bAudio = false;
  VidEndPresentation();
  InvalidateCode();
  bLoaded = false;
}

// The CD of a program on the Nuance BIOS (Doom), for the shared drive: the disc image the program was
// loaded from, or an image of its folder
std::shared_ptr<CdMedium> PE_ProgramCd()
{
  return CdMedium::FromDataImage(g_ISOPath.empty() ? OpenFolderImage() : DiscSource::open(g_ISOPath.c_str()));
}

void PE_SetDiscImage(const std::string& file)
{
  memset(lastSeek, 0xFF, sizeof(lastSeek));
  discDrive = DiscDrive{};
  discDrive.cd = PlayerROM_CdMedium();
  if(!discDrive.cd)
    discDrive.disc = DiscSource::open(file.c_str());
  discDrive.halModel = discDrive.disc || discDrive.cd;
  driveDiscFile = file;
  SamsungDriveMediaLoaded();
}

std::shared_ptr<DiscSource> PE_OpenFileDisc(const std::string& file)
{
  auto source = DiscSource::open(file.c_str());
  if(!source)
    return nullptr;
  return std::make_shared<FileDisc>(std::move(source));
}

// The drive takes a disc for a presentation engine's clips: a program's disc image, or a clip's file
static void MountClipDisc(std::shared_ptr<DiscSource> disc, const std::string& file)
{
  const uint32 mode = discDrive.halCdiMode;
  discDrive = DiscDrive{};
  discDrive.halCdiMode = mode;
  discDrive.disc = std::move(disc);
  discDrive.halModel = discDrive.programDisc = (discDrive.disc != nullptr);
  memset(lastSeek, 0xFF, sizeof(lastSeek));
  driveDiscFile = file;
}

void PE_SetDiscFile(const std::string& file)
{
  //the built-in PE stubs present nothing; the player's PE does, from the disc that the player keeps in the drive
  const bool bPlayer = PlayerFirmwareRunning();
  discFileSector = PE_DISC_FILE_SECTOR;
  if(bPlayer ? g_ISOPath.empty() : nuonEnv.presentationEngineFile.empty())
    return;
  if(!g_ISOPath.empty())
  {
    //the disc image: the file where its file system puts it
    const std::string name = file.substr(file.find_last_of("/\\") + 1);
    const std::string path = g_ISOPrefix.empty() ? name : g_ISOPrefix + '/' + name;
    ISO9660Reader reader;
    uint32_t first, bytes;
    if(!bPlayer && (!discDrive.disc || driveDiscFile != g_ISOPath))
      MountClipDisc(DiscSource::open(g_ISOPath.c_str()), g_ISOPath);
    if(discDrive.disc && reader.open(g_ISOPath.c_str()) && reader.findFile(path.c_str(), first, bytes))
      discFileSector = DvdPhysicalFrame::DataStart + first;
    else
      DriveLog("%s is not on the disc\n", path.c_str());
    return;
  }
  if(!discDrive.disc || driveDiscFile != file)
    MountClipDisc(PE_OpenFileDisc(file), file);
}

uint32 PE_DiscFileSector()
{
  return discFileSector;
}

void PE_Pump()
{
  const bool bRefresh = (PETime() - peTimeCounted >= PE_TIME_STEP);
  if(bRefresh)
    peTimeCounted = PETime();

  if(bAudio)
    PumpAudio(bRefresh);

  if(nuonEnv.bPEVideoInterrupt)
  {
    PumpVideo(bRefresh);
    const uint64 field = (videoLine << 1) / VIDEO_LINES;
    if(bRefresh && (field != displayField))
    {
      displayField = field;
      for(uint32 i = 0; i < 2; i++)
        spFieldsSinceSetup[i]++;
      UpdateDisplay();
    }
  }

  for(uint32 i = 0; i < 2; i++)
    if(timer[i].bRunning)
      PumpTimer(i, bRefresh);
}

uint64 PE_NextPumpCycle()
{
  //something is due and waits for an MPE to take an interrupt or for room in the host's ring
  if((bAudio && audioRaised < audioDue) ||
     (nuonEnv.bPEVideoInterrupt && (videoLine > videoLastLine || videoPalRaster != n501PalRaster)))
    return 0;
  for(uint32 i = 0; i < 2; i++)
    if(timer[i].bRunning && timer[i].raised < timer[i].due)
      return 0;
  return CyclesFromUs(peTimeCounted + PE_TIME_STEP);
}

void PE_CallHal(MPE &mpe, const uint32 address)
{
  const uint32 offset = (address - ROM_HAL_BASE);
  if(!bLoaded)
    DriveLog("HAL $%04X from MPE%u return %08X r0 %08X r1 %08X r2 %08X r3 %08X\n", 0x6000 + offset, mpe.mpeIndex, mpe.rz, mpe.regs[0], mpe.regs[1], mpe.regs[2], mpe.regs[3]);
  switch(offset)
  {
    case 0x118:
      //current time: the clock the HAL table points to
      mpe.regs[0] = halTable ? Read32(Read32(halTable + 8)) : 0;
      return;
    case 0x148:
      //HAL table from the PE
      halTable = mpe.regs[0];
      mpe.regs[0] = 0;
      return;
    case 0x318:
      //drive command (DRIVESEEKPHYSICAL): r1 sector, r2 flags, r3 ECC blocks (16 sectors). Bit 0
      //sends the data through the CDI, bit 1 makes the CDI stop after r3 blocks and the first
      //sector of the next one (the demultiplexer knows a block is complete when that sector
      //arrives), $1000 leaves the CDI alone (the drive moves, the CDI keeps what it was told).
      //The command completes at once ($6350 returns 0).
      //While it waits for the first sector, the PE gives the same command again every 100 us or so:
      //the drive is there already and goes on reading (starting over, the sector would never come).
      //The shared drive and CDI model, with the HAL's own reading of the arguments (r0 layer, r1
      //sector, r2 flags, r3 the receiving MPE).
      {
        const bool bRepeat = (mpe.regs[2] == lastSeek[2]) && (mpe.regs[1] == lastSeek[1]) &&
          (mpe.regs[0] == lastSeek[0]) && (mpe.regs[3] == lastSeek[3]) && !(mpe.regs[2] & 0x1000U) &&
          discDrive.requestedSector && (discDrive.sector == *discDrive.requestedSector) &&
          (discDrive.offset == 0) && (discDrive.nextPacket != DiscDrive::Never);
        if(!bRepeat)
          HalDriveSeekPhysical(mpe.regs[0], mpe.regs[1], mpe.regs[2], mpe.regs[3]);
        memcpy(lastSeek, mpe.regs, sizeof(lastSeek));
      }
      mpe.regs[0] = 0;
      return;
    case 0x320:
      //DRIVESEEKABSOLUTE: a CD plays from the absolute address in r1 (sector number + 150), r2 flags
      //(bit 0: to MPE r3 through the CDI). A program on the Nuance BIOS (Doom) plays its own disc:
      //the shared drive takes it the first time, from the disc image or an image of the program's
      //folder.
      if(!PlayerFirmwareRunning() && !ProgramCdMounted())
        MountProgramCd(PE_ProgramCd());
      mpe.regs[0] = (uint32)HalDriveSeekAbsolute(mpe.regs[1], mpe.regs[2], mpe.regs[3]);
      DriveLog("CD play from address %u, flags %X, to MPE%u: %d%s\n", mpe.regs[1], mpe.regs[2], mpe.regs[3], (int32)mpe.regs[0],
               discDrive.cd ? "" : " - no CD");
      return;
    case 0x328:
    case 0x330:
      //drive stop / pause
      discDrive.StopCd();
      mpe.regs[0] = 0;
      return;
    case 0x388:
      //CDI soft reset ($8076E036); the CD's data stops with it, as it did with andkrau's reader
      HalDriveResetCdi();
      discDrive.StopCd();
      mpe.regs[0] = 0;
      return;
    case 0x340:
      //DRIVECONFIGURECDI: r0 the mode
      HalDriveConfigureCdi(mpe.regs[0]);
      mpe.regs[0] = 0;
      return;
    case 0x378:
      //disc type (DRIVEGETDETECTEDDISKTYPE): for a clip, 0 starts the drive as the PE needs it; the
      //player application gets the type of its disc
      mpe.regs[0] = PlayerROM_IsPlayerRunning() ? (uint32)HAL_DetectedDiscType() : 0;
      return;
    default:
      //the HAL model, or report success
      if(!HAL_Call(mpe, offset))
        mpe.regs[0] = 0;
      return;
  }
}

bool PE_CommDevice(const uint32 source, const uint32 target, const uint32 packet[4])
{
  //audio input channel 2 and the CDI, with or without the PE: the bus model of comm.cpp takes them
  if((target == COMM_ID_AUDIO) && (packet[0] >> 31) && ((packet[0] & 0xFFFFU) == 0x204 || (packet[0] & 0xFFFFU) == 0x208))
    DriveLog("audio input 2 $%03X %08X from MPE%u\n", packet[0] & 0xFFFFU, packet[1], source);

  if(!bLoaded)
    return false;

  if(target == 0x45)
  {
    //miscellaneous IO interface: bit 31 clear is a register read, which is answered with
    //the register address in bits 16-31 (read status 0) and the data
    const uint32 reg = packet[0] & 0xFFFFU;
    if(!(packet[0] >> 31))
      Reply(source, 0x45, reg << 16, 0);
    else if(reg == 0)
      timerPre = packet[1] & 0xFFU;
    else if(reg <= 2)
      SetTimer(reg - 1, packet[1]);
    return true;
  }

  if(target == COMM_ID_VDG)
  {
    //video display generator. Mode 1: register writes (bit 31) in long words 0/1 and 2/3.
    //Mode 2: four register writes. The vertical interrupt line and the main channel set-up
    //are taken here, everything goes on to the display emulation.
    PE_SetDisplayRegisters(target, packet);
    if(!(packet[0] & VDG_MODE2))
      for(uint32 i = 0; i < 4; i += 2)
        if((packet[i] >> 31) && ((packet[i] & 0xFFFFU) == VDG_VID_VINT))
          SetVideoInterruptLine(packet[i + 1]);
    return false;
  }

  if(target == COMM_ID_AUDIO)
  {
    //audio output interface: bit 31 clear is a register read, answered like the
    //miscellaneous IO interface; the DMA fetch pointer follows the played half buffers
    const uint32 reg = packet[0] & 0xFFFFU;
    if(!(packet[0] >> 31))
      Reply(source, COMM_ID_AUDIO, reg << 16, (reg == AUDIO_DMA_POINTER && bAudio) ? (uint32)((audioRaised & 1) * audioHalfFrames * audioFrameBytes) : 0);
    else if(reg == AUDIO_SS_CTRL)
      audioSSCtrl = packet[1];
    else if(reg == AUDIO_DMA_BASE)
      audioDMABase = packet[1];
    else if(reg == AUDIO_DMA_CTRL)
      SetAudioDMA(packet[1]);
    return true;
  }

  if(target == 0x47)
  {
    //DMA controller: up to four commands; the MCU semaphore commands and every command with
    //bit 31 set are answered with one packet
    PE_SetDisplayRegisters(target, packet);
    for(uint32 i = 0; i < 4; i++)
    {
      const uint32 command = packet[i];
      const uint32 adx = (command >> 16) & 0xFFU;
      const uint8 mask = (uint8)(command & 0xFFU);
      uint32 result;
      switch(command >> 25)
      {
        case 0x78: //mcuTS
          result = semaphores[adx] & mask;
          semaphores[adx] |= mask;
          break;
        case 0x79: //mcuTC
          result = semaphores[adx] & mask;
          semaphores[adx] &= ~mask;
          break;
        case 0x7A: //mcuTSreg
          result = semaphoreRegister & mask;
          semaphoreRegister |= mask;
          break;
        case 0x7B: //mcuTCreg
          result = semaphoreRegister & mask;
          semaphoreRegister &= ~mask;
          break;
        default:
          if(!(command >> 31))
            continue;
          result = 0;
          break;
      }
      Reply(source, 0x47, result, 0);
      break;
    }
    return true;
  }

  return false;
}
