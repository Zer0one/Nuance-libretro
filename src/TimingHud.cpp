#include "TimingHud.h"
#include "TimingHudPanel.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace TimingHud {
namespace {
constexpr unsigned sampleFrames = 61;
Metrics display;

struct Window {
    bool active = false;
    unsigned epoch = 0;
    bool fast = false;
    double target = 0;
    uint64_t start = 0, firstField = 0, lastPictureField = 0;
    unsigned repeats = 0, frames = 0;
    bool hadPicture = false;
    FrameTimes sum{};
    uint64_t worst = 0;
};
Window sample;

struct GameFrames {
    BufferedPicture previous{};
    std::vector<uint8_t> snapshot;
    uint64_t field = 0;
    unsigned flips = 0;
    bool valid = false;

    void Observe(BufferedPicture image, uint64_t current, bool reset)
    {
        if (!reset && current == field) return;
        const bool compatible = image.pixels && previous.pixels && image.width == previous.width &&
                                image.height == previous.height && image.bytes == previous.bytes;
        if (reset) {
            flips = 0;
            valid = image.pixels != nullptr;
        } else if (current - field != 1 || !compatible) {
            valid = false;
        } else if (image.pixels != previous.pixels) {
            ++flips;
        } else if (std::memcmp(image.pixels, snapshot.data(), image.bytes) != 0) {
            // A write to the displayed buffer has no observable frame boundary.
            valid = false;
        } else {
            field = current;
            return;
        }
        if (image.pixels)
            snapshot.assign(image.pixels, image.pixels + image.bytes);
        previous = image;
        field = current;
    }
};
GameFrames game;

}

const Metrics& CurrentMetrics() { return display; }

void Configure(const char *value)
{
    unsigned pixels = 0;
    if (!std::strcmp(value, "auto"))
        pixels = 13;
    else if (!std::strcmp(value, "11") || !std::strcmp(value, "12") ||
             !std::strcmp(value, "13") || !std::strcmp(value, "14"))
        pixels = std::atoi(value);
    if ((pixels != 0) != Enabled()) {
        display = {};
        sample = {};
    }
    display.font_pixels = pixels;
}

bool Enabled() { return display.font_pixels != 0; }

void Sample(uint64_t now, uint64_t fields, unsigned epoch, double target, bool fast,
            bool picture, BufferedPicture image, const FrameTimes& times)
{
    if (!sample.active || sample.epoch != epoch || sample.fast != fast ||
        sample.target != target || now <= sample.start || fields < sample.firstField) {
        sample = {true, epoch, fast, target, now, fields, fields};
        sample.hadPicture = picture;
        display.valid = false;
        game.Observe(image, fields, true);
        return;
    }
    game.Observe(image, fields, false);
    if (!picture || (sample.hadPicture && fields == sample.lastPictureField)) ++sample.repeats;
    if (picture) {
        sample.lastPictureField = fields;
        sample.hadPicture = true;
    }
    sample.sum.machine += times.machine;
    sample.sum.video += times.video;
    sample.sum.audio += times.audio;
    sample.sum.audioSubmit += times.audioSubmit;
    sample.sum.run += times.run;
    sample.worst = std::max(sample.worst, times.run);
    if (++sample.frames < sampleFrames) return;

    const double seconds = (now - sample.start) / 1000000.0;
    constexpr double usPerAverageMs = sampleFrames * 1000.0;
    display.machine_ms = sample.sum.machine / usPerAverageMs;
    display.video_ms = sample.sum.video / usPerAverageMs;
    display.audio_ms = sample.sum.audio / usPerAverageMs;
    display.audio_submit_ms = sample.sum.audioSubmit / usPerAverageMs;
    display.run_ms = sample.sum.run / usPerAverageMs;
    display.worst_ms = sample.worst / 1000.0;
    const double engineMs = display.machine_ms + display.video_ms;
    display.engine_cap_fps = engineMs > 0 ? 1000.0 / engineMs : 0;
    display.callback_cap_fps = display.run_ms > 0 ? 1000.0 / display.run_ms : 0;
    display.actual_fps = sampleFrames / seconds;
    display.target = target;
    display.output = (fields - sample.firstField) / seconds;
    display.repeats = sample.repeats / seconds;
    display.game_fps = game.valid && game.flips ? game.flips / seconds : -1;
    display.valid = true;

    game.flips = 0;
    game.valid = image.pixels != nullptr;
    sample.start = now;
    sample.firstField = fields;
    sample.repeats = sample.frames = 0;
    sample.sum = {};
    sample.worst = 0;
}
}
