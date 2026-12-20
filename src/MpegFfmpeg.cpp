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
    stream.data.clear();
    stream.scanned = 0;
    stream.slices = false;
    stream.fieldPicture = false;
    stream.pictureEnd = 0;
    stream.taken = haveFrame = false;
    waitForKey = false;
    if(context)
      avcodec_flush_buffers(context);
  }

  void Receive(const uint64 position, const uint8 a, const uint8 b) override
  {
    if(stream.data.empty())
      stream.dataStart = position;
    stream.data.push_back(a);
    stream.data.push_back(b);
    Scan();
  }

  bool TakePicture(const uint64 position) override
  {
    // The end may have been read ahead, and the picture decoded already
    const bool ended = stream.pictureEnd >= position;
    // FFmpeg takes every picture: the MPEG hardware model never decodes one in its place. A picture
    // FFmpeg cannot decode (before a sequence header, or without the reference pictures it needs, as
    // after a jump) leaves the frame as it was. Fields of a frame coded one by one are not handled
    // yet (no test disc has them): the user is told once.
    if((ended ? stream.endedFieldPicture : stream.fieldPicture) && !fieldNoticeShown)
    {
      fieldNoticeShown = true;
      EngineNotice("Field-coded MPEG-2 pictures not supported with DVD Video Decoder: FFmpeg");
    }
    if(!ended)
      haveFrame = false;
    stream.taken = true;
    stream.planes[0] = stream.planes[1] = {};
    stream.takenAt = position;
    return true;
  }

  bool PictureEnd(uint64& position) override
  {
    if(stream.pictureEnd < stream.takenAt)
      return false;
    position = stream.pictureEnd;
    return true;
  }

  void Destination(const bool chroma, const uint32 base, const uint32 stride) override
  {
    if(!stream.taken)
      return;
    stream.planes[chroma] = { base, stride };
    Store();
  }

private:
  void Close()
  {
    avcodec_free_context(&context);
    av_packet_free(&packet);
    av_frame_free(&frame);
  }

  // Look for start codes. The first one after the slices ends the picture
  void Scan()
  {
    while(stream.scanned + 4 <= stream.data.size())
    {
      if(stream.data[stream.scanned] || stream.data[stream.scanned + 1] || stream.data[stream.scanned + 2] != 1)
      {
        stream.scanned++;
        continue;
      }
      const uint8 code = stream.data[stream.scanned + 3];
      const bool extension = code == EXTENSION_START_CODE;
      if(extension && stream.scanned + 7 > stream.data.size())
        return; // the fields read below have not arrived
      if(code != PICTURE_START_CODE && code <= LAST_SLICE_START_CODE)
        stream.slices = true;
      else
      {
        if(stream.slices)
          EndPicture();
        if(code == PICTURE_START_CODE)
          stream.fieldPicture = false;
        else if(extension && (stream.data[stream.scanned + 4] >> 4) == PICTURE_CODING_EXTENSION)
          stream.fieldPicture = (stream.data[stream.scanned + 6] & 3) != 3; // picture_structure
      }
      stream.scanned += 4;
    }
  }

  void EndPicture()
  {
    stream.pictureEnd = stream.dataStart + stream.scanned;
    stream.endedFieldPicture = stream.fieldPicture;
    Decode((int)stream.scanned);
    stream.data.erase(stream.data.begin(), stream.data.begin() + stream.scanned);
    stream.dataStart += stream.scanned;
    stream.scanned = 0;
    stream.slices = false;
    Store();
  }

  void Decode(const int size)
  {
    haveFrame = false;
    if(!context || av_new_packet(packet, size) < 0)
      return;
    std::copy_n(stream.data.begin(), size, packet->data);
    const int sent = avcodec_send_packet(context, packet);
    av_packet_unref(packet);
    if(sent < 0)
      return;
    // None for the first field of a frame
    haveFrame = avcodec_receive_frame(context, frame) >= 0 && frame->format == AV_PIX_FMT_YUV420P;
    if(haveFrame && frame->pict_type == AV_PICTURE_TYPE_I)
      waitForKey = false;
    haveFrame &= !waitForKey;
  }

  // The frame is in SDRAM as a raster of luminance and a raster of Cr, Cb pairs
  void Store()
  {
    if(!stream.taken || !haveFrame || !stream.planes[0].stride || !stream.planes[1].stride || stream.pictureEnd < stream.takenAt)
      return;
    const uint32 width = (uint32)frame->width, height = (uint32)frame->height;
    for(const Plane& plane : stream.planes)
      if(width > plane.stride || (plane.base & (MAIN_BUS_SIZE - 1)) + plane.stride * height > MAIN_BUS_SIZE)
        return;
    uint8* const memory = nuonEnv.mainBusDRAM;
    for(uint32 y = 0; y < height; y++)
      std::copy_n(frame->data[0] + y * frame->linesize[0], width, memory + (stream.planes[0].base & (MAIN_BUS_SIZE - 1)) + y * stream.planes[0].stride);
    for(uint32 y = 0; y < height / 2; y++)
    {
      const uint8* const cb = frame->data[1] + y * frame->linesize[1];
      const uint8* const cr = frame->data[2] + y * frame->linesize[2];
      uint8* const to = memory + (stream.planes[1].base & (MAIN_BUS_SIZE - 1)) + y * stream.planes[1].stride;
      for(uint32 x = 0; x < width / 2; x++)
      {
        to[x * 2] = cr[x];
        to[x * 2 + 1] = cb[x];
      }
    }
    stream.taken = haveFrame = false;
  }

  AVCodecContext* context = nullptr;
  AVPacket* packet = nullptr;
  AVFrame* frame = nullptr;
  bool haveFrame = false;
  bool fieldNoticeShown = false;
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
