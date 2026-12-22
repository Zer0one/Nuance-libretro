#include "DvdPresentation.h"
#include "EngineLog.h"
#include "LibretroStateIO.h"

#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"
#include "Bios.h"
#include "byteswap.h"
#include "iso9660.h"
#include "video.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/mem.h>
#include <libswresample/swresample.h>
}

extern NuonEnvironment nuonEnv;
extern std::string g_ISOPath;

namespace DvdPresentation {
namespace {

constexpr int SectorSize = 2048;
constexpr int AudioRate = 32000;
constexpr int Channels = 2;
// A valid first sector is nonnegative. Older slots start directly with it.
constexpr int64_t PausedClockHeader = -1;
constexpr int64_t EndOfCell = 0x3fffffff;

uint32_t BigEndian32(const uint8_t* bytes)
{
    return (uint32_t(bytes[0]) << 24) | (uint32_t(bytes[1]) << 16) |
           (uint32_t(bytes[2]) << 8) | bytes[3];
}

uint32_t FieldCounter()
{
    uint32_t value;
    memcpy(&value, &nuonEnv.systemBusDRAM[VIDEO_FIELD_COUNTER_ADDRESS & SYSTEM_BUS_VALID_MEMORY_MASK], sizeof(value));
    return SwapBytes(value);
}

struct NavigationUnit {
    int64_t startTicks;
    uint32_t prohibited;
    bool hasVideo;
};

// This path handles contiguous DVD cells. Follow navigation packs rather than
// feeding the decoder bytes from the next movie or unrelated data in the file.
int64_t FindCellEnd(DiscSource& file, int64_t firstSector, int64_t limit,
                    std::deque<NavigationUnit>& navigation)
{
    int64_t ticks = 0;
    std::array<uint8_t, SectorSize> pack;
    for (int64_t sector = firstSector; sector < limit;) {
        bool eof;
        if (file.readAt(uint64_t(sector) * SectorSize, pack.data(), pack.size(), eof) != pack.size())
            return -1;
        if (BigEndian32(pack.data()) != 0x000001ba ||
            BigEndian32(pack.data() + 0x26) != 0x000001bf || pack[0x2c] != 0 ||
            BigEndian32(pack.data() + 0x400) != 0x000001bf || pack[0x406] != 1)
            return -1;
        const uint8_t* dsi = pack.data() + 0x407;
        const int64_t length = int64_t(BigEndian32(dsi + 8)) + 1;
        const int64_t next = BigEndian32(dsi + 314) & EndOfCell;
        if (length > limit - sector)
            return -1;
        // PCI times use a 90 kHz clock. Keep the flags in presentation
        // order so FFmpeg reading ahead cannot change the guest's controls.
        const uint8_t* pci = pack.data() + 0x2d;
        navigation.push_back({ticks, BigEndian32(pci + 8), BigEndian32(dsi + 12) != 0});
        ticks += uint32_t(BigEndian32(pci + 16) - BigEndian32(pci + 12));
        if (next == EndOfCell)
            return sector + length;
        if (next != length)
            return -1;
        sector += next;
    }
    return -1;
}

struct VideoFrame {
    int64_t timeUs;
    std::vector<uint8_t> pixels;
};

struct DisplayWindow {
    int x = 0, y = 0, width = VIDEO_WIDTH, height = VIDEO_HEIGHT;
};
DisplayWindow window;

class Playback {
public:
    ~Playback()
    {
        av_packet_free(&packet);
        av_frame_free(&frame);
        avcodec_free_context(&videoCodec);
        avcodec_free_context(&audioCodec);
        swr_free(&resampler);
        avformat_close_input(&format);
        if (io) {
            av_freep(&io->buffer);
            avio_context_free(&io);
        }
    }

    bool Open(int64_t first, int64_t limit)
    {
        if (g_ISOPath.empty() || limit <= first)
            return false;
        firstSector = first;
        sectorLimit = limit;
        path = g_ISOPath;
        file = DiscSource::open(g_ISOPath.c_str());
        if (!file)
            return false;
        const int64_t end = FindCellEnd(*file, first, limit, navigation);
        if (end <= first)
            return false;
        startByte = first * SectorSize;
        byteCount = (end - first) * SectorSize;

        constexpr int ReadBufferSize = 32 * 1024;
        uint8_t* readBuffer = static_cast<uint8_t*>(av_malloc(ReadBufferSize));
        if (!readBuffer)
            return false;
        io = avio_alloc_context(readBuffer, ReadBufferSize, 0, this, Read, nullptr, Seek);
        if (!io) {
            av_free(readBuffer);
            return false;
        }
        format = avformat_alloc_context();
        if (!format)
            return false;
        format->pb = io;
        format->flags |= AVFMT_FLAG_CUSTOM_IO;
        const AVInputFormat* programStream = av_find_input_format("mpeg");
        if (!programStream || avformat_open_input(&format, nullptr, programStream, nullptr) < 0 ||
            avformat_find_stream_info(format, nullptr) < 0)
            return false;
        videoIndex = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        audioIndex = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
        videoCodec = OpenCodec(videoIndex);
        audioCodec = OpenCodec(audioIndex);
        timeOrigin = format->start_time;
        if (videoIndex >= 0) {
            const AVRational rate = av_guess_frame_rate(format, format->streams[videoIndex], nullptr);
            if (rate.num > 0 && rate.den > 0)
                frameInterval = av_rescale_q(1, av_inv_q(rate), AV_TIME_BASE_Q);
        }
        packet = av_packet_alloc();
        frame = av_frame_alloc();
        startField = FieldCounter();
        return videoCodec && (audioIndex < 0 || audioCodec) && packet && frame;
    }

    const NavigationUnit& CurrentUnit() const { return navigation.front(); }

    // A replay of the field and PCM-consumption boundaries reconstructs the
    // demuxer, queued pictures and resampler without persisting FFmpeg objects.
    struct Step { uint32_t field, audioFrames; };
    static constexpr uint32_t maxSteps = 1u << 20;
    std::vector<Step> steps;
    uint32_t startField = 0;
    uint32_t pausedFields = 0, pauseStarted = 0;
    bool paused = false;
    int64_t firstSector = 0, sectorLimit = 0;
    std::string path;
    uint64_t picturesShown = 0, picturesDecoded = 0, firstNeededPicture = 0;

    bool Advance(uint32_t field)
    {
        elapsedUs = (int64_t(field - startField) * AV_TIME_BASE) / VIDEO_HZ;
        const int64_t ticks = av_rescale(elapsedUs, 90000, AV_TIME_BASE);
        while (navigation.size() > 1 && navigation[1].startTicks <= ticks)
            navigation.pop_front();
        ShowDueFrames();
        // Bound work and memory if the disc has a long gap between pictures.
        for (unsigned n = 0; n < 96 && !eof && future.size() < 2; ++n) {
            if (av_read_frame(format, packet) < 0) {
                eof = true;
                Decode(videoCodec, videoIndex, nullptr);
                Decode(audioCodec, audioIndex, nullptr);
            } else {
                if (packet->stream_index == videoIndex)
                    Decode(videoCodec, videoIndex, packet);
                else if (packet->stream_index == audioIndex)
                    Decode(audioCodec, audioIndex, packet);
                av_packet_unref(packet);
            }
            ShowDueFrames();
        }
        return !eof || !future.empty() || !audio.empty() || elapsedUs < finalVideoUs;
    }

    uint32_t ReadAudio(int16_t* output, uint32_t maxFrames)
    {
        const int64_t target = (elapsedUs * AudioRate) / AV_TIME_BASE;
        const auto count = uint32_t(std::clamp<int64_t>(target - audioPosition, 0, maxFrames));
        for (uint32_t i = 0; i < count * Channels; ++i) {
            if (output) output[i] = audio.empty() ? 0 : audio.front();
            if (!audio.empty())
                audio.pop_front();
        }
        audioPosition += count;
        return count;
    }

    void InvalidateWindow() { windowDirty = true; }

    const uint8_t* Video()
    {
        if (shown.empty()) return nullptr;
        if (!window.x && !window.y && window.width == VIDEO_WIDTH && window.height == VIDEO_HEIGHT)
            return shown.data();
        if (!windowDirty) return windowPixels.data();
        windowPixels.resize(shown.size());
        constexpr uint8_t black[] = {16, 128, 128, 0};
        for (size_t i = 0; i < windowPixels.size(); i += 4)
            memcpy(windowPixels.data() + i, black, 4);
        const int left = std::max(window.x, 0), top = std::max(window.y, 0);
        const int right = int(std::min<int64_t>(int64_t(window.x) + window.width, VIDEO_WIDTH));
        const int bottom = int(std::min<int64_t>(int64_t(window.y) + window.height, VIDEO_HEIGHT));
        if (left < right && top < bottom) {
            std::array<int, VIDEO_WIDTH> columns;
            for (int x = left; x < right; ++x)
                columns[x] = int((int64_t(x) - window.x) * VIDEO_WIDTH / window.width);
            for (int y = top; y < bottom; ++y) {
                const int row = int((int64_t(y) - window.y) * VIDEO_HEIGHT / window.height);
                const auto* src = shown.data() + row * VIDEO_WIDTH * 4;
                auto* dst = windowPixels.data() + y * VIDEO_WIDTH * 4;
                for (int x = left; x < right; ++x)
                    memcpy(dst + 4 * x, src + 4 * columns[x], 4);
            }
        }
        windowDirty = false;
        return windowPixels.data();
    }


private:
    std::vector<uint8_t> shown, windowPixels;
    bool windowDirty = true;

    static int Read(void* opaque, uint8_t* dst, int size)
    {
        auto& p = *static_cast<Playback*>(opaque);
        const auto requested = size_t(std::min<int64_t>(size, p.byteCount - p.position));
        if (!requested) return AVERROR_EOF;
        bool eof;
        const auto count = p.file->readAt(p.startByte + p.position, dst, requested, eof);
        p.position += count;
        return count ? int(count) : (eof ? AVERROR_EOF : AVERROR(EIO));
    }

    static int64_t Seek(void* opaque, int64_t offset, int whence)
    {
        auto& p = *static_cast<Playback*>(opaque);
        switch (whence & ~AVSEEK_FORCE) {
        case AVSEEK_SIZE: return p.byteCount;
        case SEEK_CUR: if (offset < -p.position || offset > p.byteCount - p.position) return AVERROR(EINVAL); offset += p.position; break;
        case SEEK_END: if (offset < -p.byteCount || offset > 0) return AVERROR(EINVAL); offset += p.byteCount; break;
        case SEEK_SET: break;
        default: return AVERROR(EINVAL);
        }
        if (offset < 0 || offset > p.byteCount)
            return AVERROR(EINVAL);
        p.position = offset;
        return offset;
    }

    AVCodecContext* OpenCodec(int index)
    {
        if (index < 0)
            return nullptr;
        const AVCodecParameters* info = format->streams[index]->codecpar;
        const AVCodec* decoder = avcodec_find_decoder(info->codec_id);
        AVCodecContext* context = decoder ? avcodec_alloc_context3(decoder) : nullptr;
        if (!context || avcodec_parameters_to_context(context, info) < 0 || avcodec_open2(context, decoder, nullptr) < 0)
            avcodec_free_context(&context);
        return context;
    }

    void Decode(AVCodecContext* context, int index, AVPacket* input)
    {
        if (!context || avcodec_send_packet(context, input) < 0)
            return;
        while (avcodec_receive_frame(context, frame) == 0) {
            if (index == videoIndex)
                QueueVideo();
            else
                QueueAudio();
            av_frame_unref(frame);
        }
    }

    void QueueVideo()
    {
        if (frame->format != AV_PIX_FMT_YUV420P || frame->width <= 0 || frame->height <= 0)
            return;
        int64_t due = finalVideoUs;
        if (frame->best_effort_timestamp != AV_NOPTS_VALUE)
            due = Timestamp(videoIndex);
        finalVideoUs = due + frameInterval;
        auto& next = future.emplace_back(VideoFrame{due, {}});
        if (++picturesDecoded < firstNeededPicture) return;
        next.pixels.resize(VIDEO_WIDTH * VIDEO_HEIGHT * 4);
        for (int y = 0; y < VIDEO_HEIGHT; ++y) {
            const int row = y * frame->height / VIDEO_HEIGHT;
            const auto* yRow = frame->data[0] + row * frame->linesize[0];
            const auto* cbRow = frame->data[1] + (row / 2) * frame->linesize[1];
            const auto* crRow = frame->data[2] + (row / 2) * frame->linesize[2];
            for (int x = 0; x < VIDEO_WIDTH; ++x) {
                const int col = x * frame->width / VIDEO_WIDTH;
                auto* dst = next.pixels.data() + (y * VIDEO_WIDTH + x) * 4;
                dst[0] = yRow[col];
                dst[1] = crRow[col / 2];
                dst[2] = cbRow[col / 2];
            }
        }
    }

    void QueueAudio()
    {
        if (!resampler) {
            AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
            if (swr_alloc_set_opts2(&resampler, &stereo, AV_SAMPLE_FMT_S16, AudioRate, &frame->ch_layout,
                                    static_cast<AVSampleFormat>(frame->format), frame->sample_rate, 0, nullptr) < 0 ||
                swr_init(resampler) < 0) {
                swr_free(&resampler);
                return;
            }
            if (frame->best_effort_timestamp != AV_NOPTS_VALUE) {
                const int64_t start = (Timestamp(audioIndex) * AudioRate) / AV_TIME_BASE;
                const auto silence = size_t(std::clamp<int64_t>(start - audioPosition, 0, AudioRate));
                audio.insert(audio.end(), silence * Channels, 0);
            }
        }
        const int capacity = swr_get_out_samples(resampler, frame->nb_samples);
        if (capacity <= 0 || capacity > AudioRate || audio.size() > 2 * AudioRate * Channels)
            return;
        converted.resize(capacity * Channels);
        uint8_t* dst = reinterpret_cast<uint8_t*>(converted.data());
        const int count = swr_convert(resampler, &dst, capacity, const_cast<const uint8_t**>(frame->extended_data), frame->nb_samples);
        if (count > 0)
            audio.insert(audio.end(), converted.begin(), converted.begin() + count * Channels);
    }

    int64_t Timestamp(int index)
    {
        const int64_t pts = av_rescale_q(frame->best_effort_timestamp, format->streams[index]->time_base, AV_TIME_BASE_Q);
        if (timeOrigin == AV_NOPTS_VALUE)
            timeOrigin = pts;
        return std::max<int64_t>(0, pts - timeOrigin);
    }

    void ShowDueFrames()
    {
        while (!future.empty() && future.front().timeUs <= elapsedUs) {
            windowDirty = true;
            ++picturesShown;
            shown = std::move(future.front().pixels);
            future.pop_front();
        }
    }

    std::shared_ptr<DiscSource> file;
    AVIOContext* io = nullptr;
    AVFormatContext* format = nullptr;
    AVCodecContext* videoCodec = nullptr;
    AVCodecContext* audioCodec = nullptr;
    SwrContext* resampler = nullptr;
    AVPacket* packet = nullptr;
    AVFrame* frame = nullptr;
    int videoIndex = -1;
    int audioIndex = -1;
    int64_t startByte = 0, byteCount = 0, position = 0;
    int64_t timeOrigin = AV_NOPTS_VALUE, finalVideoUs = 0;
    int64_t frameInterval = 33367;
    int64_t elapsedUs = 0, audioPosition = 0;
    bool eof = false;
    std::deque<NavigationUnit> navigation;
    std::deque<VideoFrame> future;
    std::deque<int16_t> audio;
    std::vector<int16_t> converted;
};

std::unique_ptr<Playback> playback;
// The playback that the last load replaced. Run-Ahead loads the state of the
// field before the one just run, which is where that playback stands: when its
// steps begin the slot's, it goes on from there instead of a replay from the
// start of the cell, which grows with the time the cell has played.
std::unique_ptr<Playback> replaced;

}

bool StartDiscCell(uint64_t base, uint32_t first, uint32_t last)
{
    if (first > last)
        return false;
    auto candidate = std::make_unique<Playback>();
    if (!candidate->Open(base + first, base + last + 1)) {
        EngineLog("DVD presentation: could not open the requested cell");
        return false;
    }
    playback = std::move(candidate);
    EngineLog("DVD presentation: started MPEG video and audio");
    return true;
}

uint32_t ProhibitedOperations() { return playback ? playback->CurrentUnit().prohibited : 0; }
bool UnitHasVideo() { return playback && playback->CurrentUnit().hasVideo; }
bool IsPlaying() { return bool(playback); }
bool IsPaused() { return playback && playback->paused; }

void SetPaused(bool paused)
{
    if (!playback || playback->paused == paused) return;
    const auto now = FieldCounter();
    if (paused)
        playback->pauseStarted = now;
    else
        playback->pausedFields += now - playback->pauseStarted;
    playback->paused = paused;
}

bool HasState()
{
    return playback || window.x || window.y || window.width != VIDEO_WIDTH || window.height != VIDEO_HEIGHT;
}

void Advance()
{
    if (!playback || playback->paused) return;
    const uint32_t field = FieldCounter() - playback->pausedFields;
    if (playback->steps.size() <= Playback::maxSteps)
        playback->steps.push_back({field, 0});
    if (!playback->Advance(field)) {
        playback.reset();
        EngineLog("DVD presentation: reached the end of the cell");
    }
}

void SetDisplayWindow(int x, int y, int width, int height)
{
    window = {x, y, std::max(0, width), std::max(0, height)};
    if (playback) playback->InvalidateWindow();
}

void ResetDisplayWindow() { SetDisplayWindow(0, 0, VIDEO_WIDTH, VIDEO_HEIGHT); }

const uint8_t* Video() { return playback ? playback->Video() : nullptr; }
uint32_t ReadAudio(int16_t* out, uint32_t frames)
{
    if (!playback || playback->paused) return 0;
    const auto count = playback->ReadAudio(out, frames);
    if (!playback->steps.empty()) playback->steps.back().audioFrames += count;
    return count;
}

class PreparedPresentation {
public:
    DisplayWindow display;
    std::unique_ptr<Playback> player;
};

bool WriteState(StateIO &io)
{
    bool active = bool(playback);
    io.fields(window.x, window.y, window.width, window.height, active);
    if (active) {
        auto &p = *playback;
        if (p.paused || p.pausedFields) {
            int64_t marker = PausedClockHeader;
            io.fields(marker, p.paused, p.pauseStarted, p.pausedFields);
        }
        io.fields(p.firstSector, p.sectorLimit, p.startField, p.picturesShown);
        if (!io.length(p.steps, Playback::maxSteps, 8)) return false;
        for (auto &step : p.steps) io.fields(step.field, step.audioFrames);
    }
    return io.good();
}

Prepared PrepareState(StateIO &io)
{
    auto state = std::make_shared<PreparedPresentation>();
    auto &w = state->display;
    bool active = false;
    io.fields(w.x, w.y, w.width, w.height, active);
    if (!io.good() || w.width < 0 || w.height < 0) return {};
    if (!active) return state;
    auto player = std::make_unique<Playback>();
    int64_t first = 0, limit = 0;
    uint32_t start = 0;
    io.scalar(first);
    if (first == PausedClockHeader)
        io.fields(player->paused, player->pauseStarted, player->pausedFields, first);
    io.fields(limit, start, player->firstNeededPicture);
    if (!io.length(player->steps, Playback::maxSteps, 8)) return {};
    for (auto &step : player->steps) {
        io.fields(step.field, step.audioFrames);
        if (step.audioFrames > 2048) return {};
    }
    if (!io.good() || first < 0 || limit > INT64_MAX / SectorSize) return {};
    size_t done = 0;
    if (auto &r = replaced; r && r->path == g_ISOPath && r->firstSector == first && r->sectorLimit == limit &&
        r->startField == start && r->steps.size() <= player->steps.size() &&
        std::equal(r->steps.begin(), r->steps.end(), player->steps.begin(), [](const auto &a, const auto &b) {
            return a.field == b.field && a.audioFrames == b.audioFrames;
        })) {
        done = r->steps.size();
        r->steps = std::move(player->steps);
        r->paused = player->paused;
        r->pauseStarted = player->pauseStarted;
        r->pausedFields = player->pausedFields;
        r->firstNeededPicture = player->firstNeededPicture;
        player = std::move(r);
    } else if (!player->Open(first, limit)) {
        return {};
    } else {
        player->startField = start;
    }
    for (size_t i = done; i < player->steps.size(); ++i) {
        const auto &step = player->steps[i];
        if (!player->Advance(step.field) ||
            player->ReadAudio(nullptr, step.audioFrames) != step.audioFrames) return {};
    }
    if (player->picturesShown != player->firstNeededPicture) return {};
    state->player = std::move(player);
    return state;
}

void InstallState(Prepared state)
{
    window = state->display;
    replaced.reset();
    if (playback && playback->steps.size() <= Playback::maxSteps)
        replaced = std::move(playback);
    playback = std::move(state->player);
}
void Stop()
{
    playback.reset();
    replaced.reset();
}

}
