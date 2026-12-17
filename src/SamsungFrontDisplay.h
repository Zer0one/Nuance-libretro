#pragma once

// The Samsung DVD-N501 HAL's front display entries (FLINSTALL, FLRESET,
// FLSETMODE, FLGETMODE, FLUPDATE) for HLE firmware emulation: they turn the
// player's display structure into the front panel's commands, as the
// firmware's HAL does in Full.

#include <array>
#include <cstdint>
#include <functional>

struct SamsungFrontDisplay {
    // Command and data bytes for the front panel, as the HAL sends them.
    using Send = std::function<void(uint8_t command, const uint8_t* bytes, unsigned length)>;

    void Install();
    void Reset() { mode = 0; }
    int32_t SetMode(uint32_t value);
    uint32_t Mode() const { return mode; }
    // display: the player's 68-byte structure; timer: the HAL timer.
    int32_t Update(const uint8_t* display, const Send& send, bool trayClosed, uint32_t timer);

    uint32_t mode = 0, noDiscTimer = 0;
    std::array<uint8_t, 0x44> cache{};
};
