#ifndef video_h
#define video_h

#include "basetypes.h"
#include "mpe.h"
#include "gl_headers.h"

#define NUON_VIDEO_SYSTEM 1 // 0 PAL, 1 NTSC

struct vidTexInfo
{
  GLuint displayListName[4];
  GLuint mainTexName;
  GLuint mainTexPBO;
  GLuint osdTexName;
  GLuint osdTexPBO;
  GLuint borderTexName;
  GLuint LUTTexName;
  GLuint transparencyTexName;
  GLfloat borderColor[4];
  GLfloat transColor[4];
  GLfloat mainTexCoords[8];  // main video buffer
  GLfloat osdTexCoords[8];   // overlay video buffer
  GLfloat windowTexCoords[8];// simply 0..1 to get window coords in shader
  bool bUpdateDisplayList;
  bool bUpdateTextureStates;
};

struct VidDisplay
{
  int32 dispwidth;       /* width of display (-1 for default) */
  int32 dispheight;      /* height of display (-1 for default) */
  int32 bordcolor;       /* border color (24bpp) */
  int32 progressive;     /* flag for interlace (0) or progressive (1) */
  int32 fps;             /* fields per second (16.16 fixed point) */
  int16 pixel_aspect_x;  /* pixel aspect ratio (read only) */
  int16 pixel_aspect_y;
  int16 screen_aspect_x; /* screen aspect ratio (read only) */
  int16 screen_aspect_y;
  int32 reserved[3];     /* reserved for future expansion; set to 0 */
  /* WARNING: reserved[3] may have to remain reserved forever:
     the Extiva2 BIOS does not set it (it sets only the first 36 bytes
     of the structure */
};

/* structure for configuring a specific channel */
struct VidChannel
{
  int32 dmaflags;       /* DMA flags for writing to or reading from a channel */
  int32 base;           /* base address for the channel */
  int32 dest_xoff;      /* x offset for screen image (integer; -1 == center automatically) */
  int32 dest_yoff;      /* y offset for screen image (integer; -1 == center automatically) */
  int32 dest_width;     /* width of the output on screen  (integer) */
  int32 dest_height;    /* height of the output on screen (integer) */
  int32 src_xoff;       /* x offset within source data (16.16 fixed point) */
  int32 src_yoff;       /* y offset within source data (16.16 fixed point) */
  int32 src_width;      /* width of source material (16.16 fixed point) */
  int32 src_height;     /* height of source material (16.16 fixed point */
  uint8 clut_select;    /* (for 4bpp only): which 16 CLUT entries to use */
  uint8 alpha;          /* (for 16bpp only): default ALPHA to use on channel */
  uint8 vfilter;        /* vertical filter to apply */
  uint8 hfilter;        /* horizontal filter to apply */
  int32 reserved[5];    /* reserved for future expansion */
};

#define VID_HFILTER_NONE 0
#define VID_HFILTER_4TAP 4

#define VID_VFILTER_NONE 0
#define VID_VFILTER_2TAP 2
#define VID_VFILTER_4TAP 4

#define VID_CHANNEL_MAIN 0
#define VID_CHANNEL_OSD  1

/* Video mode defines */

#define VIDEO_WIDTH	(720)
#define VIDEO_HEIGHT_NTSC (480)
#define VIDEO_HEIGHT_PAL (576)

#define VIDEO_MODE_NTSC	(1)
#define VIDEO_MODE_PAL (2)

// A PAL disc in the Samsung player switches the machine to PAL at run time.
extern bool n501PalRaster; // pe_loader.cpp: the raster the DVD player firmware programs
#define VIDEO_MODE ((n501PalRaster || NUON_VIDEO_SYSTEM == 0) ? VIDEO_MODE_PAL : VIDEO_MODE_NTSC)
#define VIDEO_HZ (VIDEO_MODE == VIDEO_MODE_PAL ? 50u : 60u)
#define VIDEO_HEIGHT (VIDEO_MODE == VIDEO_MODE_PAL ? VIDEO_HEIGHT_PAL : VIDEO_HEIGHT_NTSC)

#define ALLOCATED_TEXTURE_WIDTH VIDEO_WIDTH
#define ALLOCATED_TEXTURE_HEIGHT VIDEO_HEIGHT_PAL

void VidConfig(MPE &mpe);
void VidQueryConfig(MPE &mpe);
void VidSync(MPE& mpe);
struct LibretroVideoState {
  VidDisplay display;
  VidChannel main, overlay;
  uint32 clut[256];
  uint8 border[16];
  uint32 channelMask;
  bool mainActive, overlayActive, canDisplay, interlaced;
  uint32 mainLower, mainUpper, overlayLower, overlayUpper;
  uint64 displayCycle;
  uint32 limitFps;
  double limitDue;
};

class StateIO;
void TransferVidChannel(StateIO &io, VidChannel &channel);
// The player's display (VidShowPresentation*), after PE_TransferState: LLE and HLE
void TransferPresentation(StateIO &io);
void CaptureVideoState(LibretroVideoState &state);
void RestoreVideoState(const LibretroVideoState &state);
void SetVideoFrameRateLimit(uint32 fps);
void VidSetup(MPE &mpe);
void VidChangeScroll(MPE &mpe);
void VidChangeBase(MPE &mpe);
void VidSetBorderColor(MPE &mpe);
void VidSetCLUTRange(MPE &mpe);
// Display driven by the presentation engine instead of VidConfig: the main channel shows an
// MPEG (pixel type 0) frame buffer of width x height, or nothing if base is 0. The overlay
// channel shows what VidShowPresentationOverlay sets. VidEndPresentation brings back the
// program's channels, unless the program has called VidConfig in the meantime.
// The frame's chroma map is at chroma (0: right after the luma map). A frame of frameHeight
// lines (0: height) can show scaled into lines top to top + shownHeight - 1 of the display
// (shownHeight 0: all of it), with black above and below (letterbox).
// columns (all 0: the frame's width x height as it is) gives the columns of the frame that show
// across the display width: the frame's lines are stride bytes apart, and its columns left to
// left + shownWidth - 1 show from display column x on (negative: left of the display), step
// frame columns for each column shown in units of 1/PRESENTATION_STEP_ONE (pan-scan, zoom).
constexpr uint32 PRESENTATION_STEP_ONE = 0x800;
// The frame can come in host memory (pixels), its chroma rows from PRESENTATION_CHROMA on. The caller
// keeps it until the next call.
constexpr uint32 PRESENTATION_CHROMA = ALLOCATED_TEXTURE_WIDTH * VIDEO_HEIGHT_PAL;
struct PresentationColumns { uint32 stride, left, shownWidth, step; int32 x; };
void VidShowPresentationFrame(uint32 base, uint32 width, uint32 height, bool bInterlaced,
                              uint32 chroma = 0, uint32 frameHeight = 0, uint32 top = 0, uint32 shownHeight = 0,
                              const PresentationColumns& columns = {}, const uint8* pixels = nullptr);
// The presentation's OSD channel, NUON pixel type pixType (base 0: no OSD). With pixels, the
// channel shows those instead: width x height 32-bit pixels (pixel type 4) in host memory, which
// the caller keeps until the next call. It fills area of a display of displayLines lines. A 16-bit
// channel (pixel type 2) takes alpha for all its pixels: 0 opaque to 255 transparent. pitch is the
// pixels from one row to the next, 0 for width.
struct AriesDisplayArea;
void VidShowPresentationOverlay(uint32 base, uint32 width, uint32 height, uint32 pixType, const AriesDisplayArea& area, uint32 displayLines,
                                const uint32* pixels = nullptr, uint8 alpha = 0, uint32 pitch = 0);
// The main channel as display hardware registers give it: the picture the DMA controller's main
// channel fetches (dma) in the VDG's display mode, in the VDG's window (originX, originY: the
// display's first column and line). Returns false, with nothing changed, if the registers give no
// picture this can show; a combination that is not supported is logged with its registers.
struct AriesDisplayDma;
struct AriesDisplayWindow;
bool VidShowDisplayChannel(uint32 mode, const AriesDisplayDma& dma, const AriesDisplayWindow& window, uint32 originX, uint32 originY);
// Logs a display channel's registers, once for each combination of mode, layout and fetch
void VidLogUnsupportedDisplay(const char* channel, uint32 mode, const AriesDisplayDma& dma);
void VidEndPresentation();
void InitializeColorSpaceTables();
void RenderVideo(int width, int height);
// When set, RenderVideo keeps the picture at 4:3, centred, with black bars in a window or screen of any other shape
extern bool bVideoKeep4x3;
void RenderSoftwareVideo(uint32 *framebuffer);
#ifdef NUANCE_DVD_PLAYBACK
void RenderDvdVideo(int width, int height, const uint8 *pixels);
void RenderSoftwareDvdVideo(uint32 *framebuffer, const uint8 *pixels);
#endif
#if !defined(NUANCE_GLES)
void VideoSetCoreProfile(bool enabled);
#endif
void VideoDebugState(char *out, size_t size);
void VideoReinstallShaders();
void ShowPresentationMain(bool visible);
void ShowPresentationOverlay(bool visible);
void VideoReset();
void VideoCleanup();
void IncrementVideoFieldCounter();

// Invalidate the lazily-created GL resources (textures, shaders, viewport) so
// they get rebuilt on the next RenderVideo. Must be called whenever the GL
// context is (re)created, because all GL object names from the previous context
// are then dead. RetroArch destroys/recreates the context e.g. on a
// windowed->fullscreen switch, which is common when its primary driver is Vulkan.
void VideoInvalidateGLState();

#endif
