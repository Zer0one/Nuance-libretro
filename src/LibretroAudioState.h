#pragma once

#include <cstdint>
#include <vector>

// The producer and consumer must both be stopped at a frontend boundary.
struct LibretroAudioState {
    uint32_t channelMode, previousMode, bufferBytes, sampleRate;
    uint32_t cyclesPerInterrupt, interruptCycleCount;
    bool whichInterrupt, muted;
    // 0..3 select local MPE memory, 4 and 5 the main and system buses.
    static constexpr uint32_t noDmaBank = 6;
    uint32_t dmaBank, dmaOffset;
    uint32_t periodBytes, readPosition;
    // Audio with the sample interrupt: where the next fetch is, and its schedule in emulated time.
    uint32_t sampleOffset;
    uint64_t sampleStart, sampleFetches, sampleRunTime, sampleLastCall;
    // Only the occupied PCM bytes, in playback order, starting at readPosition.
    std::vector<uint8_t> queued;
};
