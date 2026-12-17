#include "MpegFfmpeg.h"

#include "EngineLog.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"

#include <algorithm>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
}

extern NuonEnvironment nuonEnv;

namespace {

constexpr uint8 PICTURE_START_CODE = 0x00;
constexpr uint8 LAST_SLICE_START_CODE = 0xAF;
constexpr uint8 EXTENSION_START_CODE = 0xB5;
constexpr uint32 PICTURE_CODING_EXTENSION = 8;

class FfmpegPictureDecoder final : public MpegPictureDecoder
{
public:
  ~FfmpegPictureDecoder() override { Close(); }

  bool Open()
  {
    const AVCodec* const codec = avcodec_find_decoder(AV_CODEC_ID_MPEG2VIDEO); // MPEG-1 too
    context = codec ? avcodec_alloc_context3(codec) : nullptr;
    packet = av_packet_alloc();
    frame = av_frame_alloc();
    if(context)
    {
      // each picture as soon as it is decoded, in the order of the stream
      context->flags |= AV_CODEC_FLAG_LOW_DELAY;
      context->thread_count = 1;
    }
    if(context && packet && frame && avcodec_open2(context, codec, nullptr) >= 0)
      return true;
    Close();
    return false;
  }

  void Reset() override
  {
    data.clear();
    scanned = 0;
    slices = false;
    fieldPicture = false;
    pictureEnd = 0;
    taken = haveFrame = false;
    if(context)
      avcodec_flush_buffers(context);
  }

  void Receive(const uint64 position, const uint8 a, const uint8 b) override
  {
    if(data.empty())
      dataStart = position;
    data.push_back(a);
    data.push_back(b);
    Scan();
  }

  bool TakePicture(const uint64 position) override
  {
    // The end may have been read ahead, and the picture decoded already
    const bool ended = pictureEnd >= position;
    // FFmpeg takes every picture: the MPEG hardware model never decodes one in its place. A picture
    // FFmpeg cannot decode (before a sequence header, or without the reference pictures it needs, as
    // after a jump) leaves the frame as it was. Fields of a frame coded one by one are not handled
    // yet (no test disc has them): the user is told once.
    if((ended ? endedFieldPicture : fieldPicture) && !fieldNoticeShown)
    {
      fieldNoticeShown = true;
      EngineNotice("Field-coded MPEG-2 pictures not supported with DVD Video Decoder: FFmpeg");
    }
    if(!ended)
      haveFrame = false;
    taken = true;
    planes[0] = planes[1] = {};
    takenAt = position;
    return true;
  }

  bool PictureEnd(uint64& position) override
  {
    if(pictureEnd < takenAt)
      return false;
    position = pictureEnd;
    return true;
  }

  void Destination(const bool chroma, const uint32 base, const uint32 stride) override
  {
    if(!taken)
      return;
    planes[chroma] = { base, stride };
    Store();
  }

private:
  struct Plane { uint32 base, stride; };

  void Close()
  {
    avcodec_free_context(&context);
    av_packet_free(&packet);
    av_frame_free(&frame);
  }

  // Look for start codes. The first one after the slices ends the picture
  void Scan()
  {
    while(scanned + 4 <= data.size())
    {
      if(data[scanned] || data[scanned + 1] || data[scanned + 2] != 1)
      {
        scanned++;
        continue;
      }
      const uint8 code = data[scanned + 3];
      const bool extension = code == EXTENSION_START_CODE;
      if(extension && scanned + 7 > data.size())
        return; // the fields read below have not arrived
      if(code != PICTURE_START_CODE && code <= LAST_SLICE_START_CODE)
        slices = true;
      else
      {
        if(slices)
          EndPicture();
        if(code == PICTURE_START_CODE)
          fieldPicture = false;
        else if(extension && (data[scanned + 4] >> 4) == PICTURE_CODING_EXTENSION)
          fieldPicture = (data[scanned + 6] & 3) != 3; // picture_structure
      }
      scanned += 4;
    }
  }

  void EndPicture()
  {
    pictureEnd = dataStart + scanned;
    endedFieldPicture = fieldPicture;
    Decode((int)scanned);
    data.erase(data.begin(), data.begin() + scanned);
    dataStart += scanned;
    scanned = 0;
    slices = false;
    Store();
  }

  void Decode(const int size)
  {
    haveFrame = false;
    if(!context || av_new_packet(packet, size) < 0)
      return;
    std::copy_n(data.begin(), size, packet->data);
    const int sent = avcodec_send_packet(context, packet);
    av_packet_unref(packet);
    if(sent < 0)
      return;
    // None for the first field of a frame
    haveFrame = avcodec_receive_frame(context, frame) >= 0 && frame->format == AV_PIX_FMT_YUV420P;
  }

  // The frame is in SDRAM as a raster of luminance and a raster of Cr, Cb pairs
  void Store()
  {
    if(!taken || !haveFrame || !planes[0].stride || !planes[1].stride || pictureEnd < takenAt)
      return;
    const uint32 width = (uint32)frame->width, height = (uint32)frame->height;
    for(const Plane& plane : planes)
      if(width > plane.stride || (plane.base & (MAIN_BUS_SIZE - 1)) + plane.stride * height > MAIN_BUS_SIZE)
        return;
    uint8* const memory = nuonEnv.mainBusDRAM;
    for(uint32 y = 0; y < height; y++)
      std::copy_n(frame->data[0] + y * frame->linesize[0], width, memory + (planes[0].base & (MAIN_BUS_SIZE - 1)) + y * planes[0].stride);
    for(uint32 y = 0; y < height / 2; y++)
    {
      const uint8* const cb = frame->data[1] + y * frame->linesize[1];
      const uint8* const cr = frame->data[2] + y * frame->linesize[2];
      uint8* const to = memory + (planes[1].base & (MAIN_BUS_SIZE - 1)) + y * planes[1].stride;
      for(uint32 x = 0; x < width / 2; x++)
      {
        to[x * 2] = cr[x];
        to[x * 2 + 1] = cb[x];
      }
    }
    taken = haveFrame = false;
  }

  AVCodecContext* context = nullptr;
  AVPacket* packet = nullptr;
  AVFrame* frame = nullptr;
  std::vector<uint8> data;             // received and not yet given to FFmpeg
  size_t scanned = 0;
  uint64 dataStart = 0;                // their position in the stream
  bool slices = false;                 // the data hold slices of the current picture
  bool fieldPicture = false;           // a picture is one field
  uint64 pictureEnd = 0;               // of the last complete picture
  bool endedFieldPicture = false;
  bool taken = false, haveFrame = false;
  uint64 takenAt = 0;
  bool fieldNoticeShown = false;
  Plane planes[2] = {};
};

}

bool MpegFfmpeg::Available() { return avcodec_find_decoder(AV_CODEC_ID_MPEG2VIDEO) != nullptr; }

void MpegFfmpeg::Enable(const bool enable)
{
  if(enable == (mpegPictureDecoder != nullptr))
    return;
  if(!enable)
  {
    delete mpegPictureDecoder;
    mpegPictureDecoder = nullptr;
    return;
  }
  // Without FFmpeg's decoder the pictures are still taken from the MPEG hardware model, and none is
  // decoded: the selected decoder is used, and the user is told
  auto* const decoder = new FfmpegPictureDecoder;
  if(!decoder->Open())
    EngineNotice("DVD Video Decoder FFmpeg not supported by this build (no MPEG-2 decoder)");
  mpegPictureDecoder = decoder;
}
