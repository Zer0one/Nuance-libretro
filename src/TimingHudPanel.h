#pragma once

namespace TimingHud {
struct Metrics {
    unsigned font_pixels = 0;
    bool valid = false;
    double target = 0, actual_fps = 0, engine_cap_fps = 0, callback_cap_fps = 0;
    double machine_ms = 0, video_ms = 0, audio_ms = 0, audio_submit_ms = 0;
    double run_ms = 0, worst_ms = 0;
    double output = 0, repeats = 0, game_fps = -1;
};
const Metrics& CurrentMetrics();
}
