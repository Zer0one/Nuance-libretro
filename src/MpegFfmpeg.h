#pragma once

#include "basetypes.h"
#include "LibretroStateIO.h"
#include <vector>

// Optional high-level replacement for the macroblock work of the MPEG hardware: FFmpeg
// decodes whole pictures from the bits that the bit shifter receives. The MPEG driver on
// MPE2 still runs: it reads the headers and decodes the first coded macroblock of each
// picture, which tells where the picture goes. The bit shifter then continues at the start
// code that follows the picture's slices. No address of any firmware is used.
// Built with NUANCE_DVD_PLAYBACK, and used only for the Samsung player.

namespace MpegFfmpeg {

#ifdef NUANCE_DVD_PLAYBACK
bool Available();
// Pictures are taken over from the next picture on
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
  // Save states. Read with apply, the state is put in place. The pictures that the next ones refer
  // to are not in it: the frames stay as they are until the next picture that needs none.
  void TransferState(StateIO& io, const bool apply)
  {
    Stream s = stream;
    s.Transfer(io);
    if(apply && io.good())
    {
      Reset();
      stream = std::move(s);
      waitForKey = true;
    }
  }
  static void SkipState(StateIO& io)
  {
    Stream s;
    s.Transfer(io);
  }

protected:
  struct Plane { uint32 base, stride; };
  struct Stream
  {
    std::vector<uint8> data;             // received and not yet given to the decoder
    uint32 scanned = 0;
    uint64 dataStart = 0;                // their position in the stream
    bool slices = false;                 // the data hold slices of the current picture
    bool fieldPicture = false;           // a picture is one field
    uint64 pictureEnd = 0;               // of the last complete picture
    bool endedFieldPicture = false;
    bool taken = false;
    uint64 takenAt = 0;
    Plane planes[2] = {};
    void Transfer(StateIO& io)
    {
      io.blob(data, 4U << 20);
      io.fields(scanned, dataStart, slices, fieldPicture, pictureEnd, endedFieldPicture, taken, takenAt,
                planes[0].base, planes[0].stride, planes[1].base, planes[1].stride);
      if(scanned > data.size())
        io.reject();
    }
  };
  Stream stream;
  bool waitForKey = false; // no picture to refer to since a saved state
};

// Null: the MPEG hardware model decodes every macroblock
extern MpegPictureDecoder* mpegPictureDecoder;
