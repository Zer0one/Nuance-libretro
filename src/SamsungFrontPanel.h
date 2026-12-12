#pragma once

#include <array>
#include <cstdint>

struct SamsungFrontPanel {
    void Receive(unsigned command, const uint8_t* bytes, unsigned length);
    void Draw(unsigned width, unsigned height) const;

    bool initialized = false;
    uint8_t state = 0, medium = 0, indicators = 0, repeat = 0;
    uint8_t special = 0, speed = 0, intensity = 0;
    std::array<uint8_t, 4> numbers{}; // Seconds, minutes, chapter/track, title.
};

struct SamsungPanelOptions {
    void Configure(const char* mode, const char* position, const char* opacity);
    unsigned size = 0, background = 80;
    bool right = true, bottom = false;
};

extern SamsungPanelOptions samsungPanelOptions;
