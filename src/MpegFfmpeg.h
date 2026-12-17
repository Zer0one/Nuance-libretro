#pragma once

#include "basetypes.h"

// Optional high-level replacement for the macroblock work of the MPEG hardware: FFmpeg
// decodes whole pictures from the bits that the bit shifter receives. The MPEG driver on
// MPE2 still runs: it reads the headers and decodes the first coded macroblock of each
// picture, which tells where the picture goes. The bit shifter then continues at the start
// code that follows the picture's slices. No address of any firmware is used.
// Built with NUANCE_DVD_PLAYBACK, and used only for the Samsung player.

namespace MpegFfmpeg {

#ifdef NUANCE_DVD_PLAYBACK
bool Available();
// Pictures are taken over from the next I picture on
void Enable(bool enable);
#else
inline bool Available() { return false; }
inline void Enable(bool) {}
#endif

}

// What src/mpeg_hw.cpp tells a picture decoder. Positions count the bytes that the bit
// shifter has received.
class MpegPictureDecoder
{
public:
  virtual ~MpegPictureDecoder() = default;
  virtual void Reset() = 0;                    // the bit shifter was cleared
  virtual void Receive(uint64 position, uint8 a, uint8 b) = 0;
  // A macroblock was decoded and the bit shifter is at this position. True: the decoder
  // takes the picture, and the bit shifter continues where PictureEnd tells.
  virtual bool TakePicture(uint64 position) = 0;
  virtual bool PictureEnd(uint64& position) = 0; // false until its data have arrived
  // The driver writes a macroblock to a plane of the frame at base
  virtual void Destination(bool chroma, uint32 base, uint32 stride) = 0;
};

// Null: the MPEG hardware model decodes every macroblock
extern MpegPictureDecoder* mpegPictureDecoder;
