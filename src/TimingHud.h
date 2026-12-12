#pragma once

#include <cstdint>

struct SamsungFrontPanel;

namespace TimingHud {
struct BufferedPicture {
    const uint8_t *pixels = nullptr;
    unsigned bytes = 0;
    int width = 0, height = 0;
};

void Configure(const char *value);
bool Enabled();
struct FrameTimes {
    uint64_t machine = 0, video = 0, audio = 0, audioSubmit = 0, run = 0; // microseconds
};
void Sample(uint64_t nowUs, uint64_t completedFields, unsigned epoch, double targetHz,
            bool fastForward, bool deliversPicture, BufferedPicture picture, const FrameTimes& times);
void DrawSoftware(uint32_t *frame, unsigned width, unsigned height, const SamsungFrontPanel* panel);
void DrawGL(unsigned width, unsigned height, bool coreProfile, const SamsungFrontPanel* panel);
void ResetContext();
void DestroyContext();
void Shutdown();
}
