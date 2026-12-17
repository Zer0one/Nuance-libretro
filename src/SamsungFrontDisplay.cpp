// The Samsung DVD-N501 HAL's front display entries, for HLE firmware emulation.
// Translated from the XAA v1.2 HAL: FLINSTALL $8076D0F6, FLRESET $8076B93A,
// FLSETMODE $8076B95E, FLGETMODE $8076B98E, FLUPDATE $8076D05C with its
// formatting at $8076BBF4. In Full the firmware runs that code itself and its
// commands reach the panel through Sally.

#include "SamsungFrontDisplay.h"

#include <cstring>

namespace {
uint32_t Word(const uint8_t* display, unsigned offset)
{
    return uint32_t(display[offset]) << 24 | uint32_t(display[offset + 1]) << 16 |
           uint32_t(display[offset + 2]) << 8 | display[offset + 3];
}

// Byte offsets in the player's display structure (68 bytes, big endian).
enum : unsigned {
    DISC_TYPE = 6, STATE = 7, SPEED = 8, SPEED_VALUE = 11, DISC_TIME = 16,
    DISC_TITLES = 13, DISC_CHAPTERS = 15, TITLE = 21, CHAPTER = 23, TIME = 24,
    TIME_MODE = 28, ANGLE = 29, REPEAT = 30, DIMMER = 33, AUDIO = 52, AUDIO_CODING = 55,
    AUDIO_FLAGS = 56, RAW = 60, RAW_DATA = 64,
};
constexpr uint8_t STATE_STOP = 3, STATE_PLAY = 4, DIMMER_AUTO = 0x80;
constexpr uint8_t DISC_TYPE_NONE = 0, DISC_TYPE_DVD = 1, DISC_TYPE_DVD_OTHER = 8;
constexpr uint8_t DISC_TYPE_SPECIAL = 9, DISC_TYPE_MP3 = 10;
// HAL timer ticks before the panel shows that there is no disc
constexpr uint32_t NO_DISC_DELAY = 270000;
}

void SamsungFrontDisplay::Install()
{
    cache.fill(0);
    cache[DISC_TYPE] = 0xff;
    mode = 0;
}

int32_t SamsungFrontDisplay::SetMode(uint32_t value)
{
    if (value > 1) return -1;
    mode = value;
    return 0;
}

int32_t SamsungFrontDisplay::Update(const uint8_t* display, const Send& send, bool trayClosed, uint32_t timer)
{
    if (mode == 0) return 0;
    if (mode != 1) return -1;
    if ((Word(display, 0) >> 16) <= 0x43) return 1;

    const uint32_t raw = Word(display, RAW);
    if (raw >> 24) {
        // A command for the panel as it is, with up to 4 data bytes, sent
        // last byte first.
        const unsigned count = raw & 0xffff;
        if ((raw >> 24) == 1 && count <= 4) {
            uint8_t bytes[4];
            for (unsigned i = 0; i < count; ++i) bytes[i] = display[RAW_DATA + count - 1 - i];
            send(display[RAW + 1], bytes, count);
        }
        return 0;
    }
    auto command = [&](uint8_t id, uint8_t value) { send(id, &value, 1); };
    auto time = [&](uint8_t id, uint32_t frames, uint8_t chapter, uint8_t title) {
        // Frames of 1/75 s.
        const uint8_t bytes[4] = { uint8_t(frames / 75 % 60), uint8_t(frames / 4500), chapter, title };
        send(id, bytes, 4);
    };
    auto timeCommand = [&]() -> uint8_t {
        switch (display[TIME_MODE]) {
        case 1: case 3: return 0x0e;
        case 2: return 0x0d;
        default: return 0x0c;
        }
    };
    const uint8_t type = display[DISC_TYPE], state = display[STATE];
    const bool noDiscStopped = type == DISC_TYPE_NONE && state == STATE_STOP;
    bool sent = false;

    if (type != cache[DISC_TYPE]) {
        static constexpr uint8_t media[] = { 0, 1, 2, 3, 2, 5, 4, 4, 1, 1, 4 };
        const uint8_t medium = type < sizeof(media) ? media[type] : 0;
        if (type == DISC_TYPE_NONE || type >= sizeof(media)) noDiscTimer = timer;
        if (noDiscStopped) {
            if (trayClosed && timer - noDiscTimer > NO_DISC_DELAY) command(0x02, medium);
        } else if (type != DISC_TYPE_NONE) {
            command(0x02, medium);
        }
        const uint8_t format[4] = { 0, 0, 0, uint8_t(medium == 4 ? 0x80 : 0x81) };
        send(0x05, format, 4);
        if (type == DISC_TYPE_SPECIAL) {
            command(0x00, STATE_STOP);
            command(0x06, 0x10);
            command(0x00, STATE_PLAY);
        } else {
            command(0x06, 0);
            time(0x0d, Word(display, DISC_TIME), display[DISC_CHAPTERS], display[DISC_TITLES]);
        }
        sent = true;
    }
    if (type == DISC_TYPE_SPECIAL) {
        std::memcpy(cache.data(), display, cache.size());
        return 0;
    }

    if (sent || display[REPEAT] != cache[REPEAT] || state != cache[STATE]) {
        const bool dvd = type == DISC_TYPE_DVD || type == DISC_TYPE_DVD_OTHER;
        command(0x04, dvd && display[REPEAT] == 2 ? 3 : display[REPEAT]);
    }

    const uint32_t audio = Word(display, AUDIO), audioFlags = Word(display, AUDIO_FLAGS);
    if (sent || display[ANGLE] != cache[ANGLE] || (audio & ~0x10000u) != (Word(cache.data(), AUDIO) & ~0x10000u) ||
        audioFlags != Word(cache.data(), AUDIO_FLAGS) || (type == DISC_TYPE_MP3 && state != cache[STATE])) {
        uint8_t indicators = display[ANGLE] ? 0x20 : 0;
        if (audio & 0x4000) indicators |= 0x40;
        switch (display[AUDIO_CODING]) {
        case 7: indicators |= 0x02; break;
        case 6: indicators |= 0x04; break;
        case 8: indicators |= 0x08; break;
        case 5: indicators |= 0x10; break;
        }
        if (audioFlags & 0x20) indicators |= 0x01;
        if (type == DISC_TYPE_MP3) indicators |= 0x80;
        command(0x03, indicators);
    }

    if (state != 1 && state != 2 && state != 12 && state != 7 &&
        (sent || state != cache[STATE] || display[TIME_MODE] != cache[TIME_MODE] ||
         Word(display, TITLE - 1) != Word(cache.data(), TITLE - 1) || Word(display, TIME) != Word(cache.data(), TIME)))
        time(timeCommand(), Word(display, TIME), display[CHAPTER], display[TITLE]);

    if ((sent || state != cache[STATE]) && state <= 11) {
        command(0x00, state);
        if (display[DIMMER] == DIMMER_AUTO) command(0x08, state >= 4 && state <= 6);
        if (state == STATE_PLAY) {
            std::memset(cache.data() + SPEED, 0, 4);
        } else if (noDiscStopped && trayClosed && timer - noDiscTimer > NO_DISC_DELAY) {
            command(0x02, 0);
        }
    }

    if (state == STATE_PLAY && Word(display, SPEED) != Word(cache.data(), SPEED)) {
        const uint32_t speed = Word(display, SPEED);
        const uint8_t value = display[SPEED_VALUE];
        uint8_t code = speed & 0x01000000 ? 0xa0 : 0;
        if (speed & 0x02000000)
            code |= value <= 2 ? 0x32 : value <= 4 ? 0x34 : 0x36;
        else
            code |= value <= 1 ? 0x30 : value == 2 ? 0x12 : value <= 4 ? 0x13 : value <= 8 ? 0x14 : value <= 16 ? 0x15 : 0x16;
        command(0x07, code);
    }

    if (state != cache[STATE] && state == STATE_PLAY)
        time(timeCommand(), Word(display, TIME), display[CHAPTER], display[TITLE]);

    if (display[DIMMER] != cache[DIMMER] && display[DIMMER] != DIMMER_AUTO)
        command(0x08, display[DIMMER] <= 7);

    // HDCD shows for the first 10 seconds.
    const bool hdcd = (audio & 0x10000) && Word(display, TIME) <= 749;
    const bool shown = Word(cache.data(), AUDIO) & 0x10000;
    if (hdcd != shown) command(0x06, hdcd ? 0x20 : 0);

    std::memcpy(cache.data(), display, cache.size());
    if (hdcd) cache[AUDIO + 1] |= 0x01;
    else cache[AUDIO + 1] &= ~0x01;
    return 0;
}
