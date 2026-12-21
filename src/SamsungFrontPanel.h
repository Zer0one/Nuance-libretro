#pragma once

#include <array>
#include <cstdint>
#include "LibretroStateIO.h"

// What the front display shows, for any frontend to present (SamsungFrontPanel::View).
struct SamsungFrontPanelView {
    enum class Symbol { None, Play, Reverse, Pause };
    bool standby = false;            // the panel's STANDBY/ON lamp, beside the display
    bool shown = false;              // the display is on; nothing else on it is lit without it
    bool dim = false;                // the firmware's lower intensity
    const char* disc = "";           // DVD, VCD, CD or SVCD
    const char* repeat = "";         // REPEAT or A-B
    bool angle = false, threeD = false;
    bool lpcm = false, dolby = false, dts = false, mp3 = false, mpeg = false;
    bool title = false, chapter = false, track = false; // labels over the digits
    char text[10]{};                 // the seven/fourteen-segment cells, left to right
    bool clock = false;              // the colons of h:mm:ss
    Symbol symbol = Symbol::None;
};

// The front panel microcontroller's state, from the firmware's commands in Full (Sally) and
// from the HAL model's FLUPDATE in Fast (AriesBoard.cpp).
struct SamsungFrontPanel {
    void Receive(unsigned command, const uint8_t* bytes, unsigned length);
    SamsungFrontPanelView View() const;
    // The libretro core's overlay (SamsungFrontPanel.cpp).
    void Draw(unsigned width, unsigned height) const;

    void TransferState(StateIO &io) {
        io.fields(initialized, state, medium, indicators, repeat, special, speed, intensity);
        io.values(numbers);
    }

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
