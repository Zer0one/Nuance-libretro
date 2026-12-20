#pragma once
#include "NuonEnvironment.h"
#include "LibretroStateIO.h"
#include "MachineEvent.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>

// Samsung player firmware drives the main audio DMA directly. The supported
// layouts are packed stereo PCM16 and eight 32-bit samples per frame.
class AriesAudioDma {
public:
    static constexpr uint64 Never = std::numeric_limits<uint64>::max();
    static constexpr uint32 Rate = 48000;
    uint32 sampleRate = Rate;
    uint64 next = Never;
    uint32 pointer = 0;
    bool baseWritten = false;
    // Logical digital output. A disconnected optical jack still clocks at
    // the same rate. RetroArch consumes the independent front L/R pair.
    using DigitalSink = void (*)(unsigned blockFrame, uint32 left, uint32 right);
    DigitalSink digitalSink = nullptr;

    bool Configure(NuonEnvironment &env, uint32 reg, uint32 data, uint64 cycle) {
        auto &bus = env.busConfig;
        const bool active = bus.audioDmaControl & 1;
        if (IsSampleRegister(reg)) {
            // The serial output latches can also be loaded over the comm bus, with the DMA off too
            // (games clear them before they start their own sound).
            // A subsequent DMA frame replaces all eight words together.
            const uint32 offset = reg < 0x28 ? reg - 0x18 : reg - 0x20;
            frame[offset] = uint8(data >> 24);
            frame[offset + 1] = uint8(data >> 16);
            frame[offset + 2] = uint8(data >> 8);
            frame[offset + 3] = uint8(data);
            if (reg == 0x3c) ApplyBlockReset(bus, cycle);
            return true;
        }
        if (reg == 0x28) {
            const uint32 size = AriesBusConfig::AudioDmaAlignment(bus.audioDmaControl);
            if ((data & (size - 1)) || (active && !InMainBus(data, size))) return false;
            bus.audioDmaBase = data;
            pointer = 0;
            // The extra wrap interrupt of a new base: at once if the DMA runs, else when it starts (OEM Rev. 26, p. 228)
            baseWritten = !active;
            if (active && (bus.audioDmaControl & ENABLE_WRAP_INT)) env.ScheduleInterrupt(INT_AUDIO);
            return true;
        }
        if (reg == 0) {
            // NIC11 uses a 64-bit frame, ACLK / 2 IEC clock, SBCLK / 2. A game can start its DMA with
            // other dividers (Freefall 3050 A.D. has none set until the firmware writes its own).
            if (!AriesBusConfig::AudioClockDivider(data)) return false;
            const bool wasHeld = bus.serialAudio & (1u << 7);
            if ((bus.serialAudio ^ data) & (1u << 5)) blockStart = cycle + FrameCycles();
            bus.serialAudio = data & AriesBusConfig::SerialAudioMask;
            divider = AriesBusConfig::AudioClockDivider(data);
            if (bus.serialAudio & (1u << 7)) next = Never;
            else if (active && wasHeld) MachineEventAt(next = cycle + FrameCycles());
            return true;
        }
        if (reg != 0x2c) return false;
        if (AriesBusConfig::PassiveAudioDma(data)) {
            bus.audioDmaControl = data;
            next = Never;
            return true;
        }
        // Bits 13 and 4:3 select the main-buffer layout. Both supported modes
        // use the same circular buffer and half/wrap interrupt semantics.
        const uint32 layout = data & ~0x3e6u;
        if ((layout != ENABLE_AUDIO_DMA && layout != (ENABLE_AUDIO_DMA | STREAM_EIGHT_32_BIT)) ||
            !(data & 0xe0u) || !AriesBusConfig::AudioClockDivider(bus.serialAudio)) return false;
        divider = AriesBusConfig::AudioClockDivider(bus.serialAudio);
        const uint32 size = AriesBusConfig::AudioDmaAlignment(data);
        if (!InMainBus(bus.audioDmaBase, size) || (bus.audioDmaBase & (size - 1)) || !(bus.mainDma.memory & MainDmaConfig::EnableMemory)) return false;
        if (active && ((data ^ bus.audioDmaControl) & ~0x300u)) return false;
        bus.audioDmaControl = data;
        if (!active) {
            if (baseWritten && (data & ENABLE_WRAP_INT)) env.ScheduleInterrupt(INT_AUDIO);
            baseWritten = false;
            pointer &= size - 1;
            Fetch(env, cycle);
            next = bus.serialAudio & (1u << 7) ? Never : cycle + FrameCycles();
            MachineEventAt(next);
        }
        return true;
    }

    void Advance(NuonEnvironment &env, uint64 cycle) {
        while (next != Never && cycle >= next) {
            // The host is given frames at the standard dividers' rate, whatever the DMA's is
            for (outputPhase += divider; outputPhase >= StandardDivider; outputPhase -= StandardDivider) {
                if (queued >= Capacity) continue;
                const unsigned index = (head + queued) % Capacity;
                const bool muted = env.busConfig.serialAudio & (1u << 23);
                // In 32-bit DMA mode dataAlign selects which 24 bits feed the DAC.
                const bool rightAligned = (env.busConfig.audioDmaControl & STREAM_EIGHT_32_BIT) &&
                                          !(env.busConfig.serialAudio & (1u << 28));
                const auto* sample = frame.data() + (rightAligned ? 1 : 0);
                output[index*2] = muted ? 0 : int16_t((uint16(sample[0]) << 8) | sample[1]);
                output[index*2+1] = muted ? 0 : int16_t((uint16(sample[4]) << 8) | sample[5]);
                ++queued;
            }
            if (digitalSink && divider == StandardDivider && (env.busConfig.iecControl & AriesBusConfig::IecEnable) &&
                !(env.busConfig.serialAudio & (1u << 5))) {
                const unsigned index = next <= blockStart ? 0 : unsigned(((next - blockStart) / FrameCycles()) % 192);
                digitalSink(index, DigitalSubframe(env.busConfig, 0, index),
                            DigitalSubframe(env.busConfig, 1, index));
            }
            Fetch(env, next);
            next += FrameCycles();
            const uint64 aclk = uint64(sampleRate) * StandardDivider;
            sampleFraction += 54000000ull * divider % aclk;
            if (sampleFraction >= aclk) { ++next; sampleFraction -= aclk; }
        }
    }

    unsigned Drain(int16_t *dst, unsigned maximum) {
        unsigned count = std::min(maximum, queued);
        const unsigned first = std::min(count, Capacity - head);
        std::memcpy(dst, &output[head*2], first*2*sizeof(*dst));
        std::memcpy(dst + first*2, output.data(), (count-first)*2*sizeof(*dst));
        head = (head + count) % Capacity;
        queued -= count;
        return count;
    }

    void TransferState(StateIO &io) {
        io.fields(sampleRate, next, pointer, baseWritten, divider, outputPhase, sampleFraction, head, queued, blockStart);
        io.values(output);
        io.values(frame);
        if ((sampleRate != Rate && sampleRate != 44100) || !divider || outputPhase >= StandardDivider ||
            head >= Capacity || queued > Capacity) io.reject();
    }
    // The DMA as a saved state gives it reads within the main bus memory
    bool Consistent(const AriesBusConfig &bus) const {
        const uint32 size = AriesBusConfig::AudioDmaAlignment(bus.audioDmaControl);
        return next == Never || (InMainBus(bus.audioDmaBase, size) && pointer < size && !(pointer & 3));
    }

    static bool IsSampleRegister(uint32 reg) {
        return !(reg & 3) && ((reg >= 0x18 && reg <= 0x24) || (reg >= 0x30 && reg <= 0x3c));
    }

private:
    static bool InMainBus(uint32 base, uint32 size) {
        return base >= MAIN_BUS_BASE && base - MAIN_BUS_BASE <= MAIN_BUS_SIZE - size;
    }
    // Scheduler cycles are Aries system clocks at 54 MHz.
    // ACLK is 256 times the disc's rate, so its frames take 256 ACLK cycles at the standard dividers.
    static constexpr uint32 StandardDivider = 256;
    uint64 FrameCycles() const { return 54000000ull * divider / (uint64(sampleRate) * StandardDivider); }
    uint32 divider = StandardDivider;
    uint32 outputPhase = 0;
    uint64 sampleFraction = 0;
    static constexpr unsigned Capacity = 4096;
    unsigned head = 0, queued = 0;
    std::array<int16_t,Capacity*2> output{};
    std::array<uint8,32> frame{};
    uint64 blockStart = 0;
    void ApplyBlockReset(AriesBusConfig &bus, uint64 cycle) {
        if (bus.iecControl & AriesBusConfig::IecBlockReset) {
            blockStart = cycle + FrameCycles();
            bus.iecControl &= ~AriesBusConfig::IecBlockReset;
        }
    }

    // Payload bits 4..30 of the IEC subframe. The line encoder supplies
    // the preamble and parity. DMA mode 6 supplies MSB-aligned sample words.
    uint32 DigitalSubframe(const AriesBusConfig &bus, unsigned channel, unsigned index) const {
        const auto *p = frame.data() + 24 + 4 * channel;
        const uint32 word = (uint32(p[0]) << 24) | (uint32(p[1]) << 16) | (uint32(p[2]) << 8) | p[3];
        if (bus.iecControl & (1u << 28)) return word & 0x7ffffff0u;
        uint32 payload = (word >> 4) & 0x0ffff000u;
        if (bus.iecControl & (1u << 27)) payload |= 1u << 28;
        if (index < 32) payload |= ((bus.iecChannelStatus[channel] >> index) & 1u) << 30;
        return payload;
    }
    void Fetch(NuonEnvironment &env, uint64 cycle) {
        auto &bus = env.busConfig;
        const uint32 bytes = AriesBusConfig::AudioDmaAlignment(bus.audioDmaControl);
        const uint32 addr = bus.audioDmaBase - MAIN_BUS_BASE + pointer;
        const uint8 *source = env.mainBusDRAM + addr;
        unsigned stride = frame.size();
        if (bus.audioDmaControl & STREAM_EIGHT_32_BIT) {
            std::memcpy(frame.data(), source, stride);
        } else {
            // OEM Rev. 26, p. 219: the same big-endian L/R pair also feeds
            // the IEC 958 outputs. The serial latches are MSB-aligned.
            stride = 4;
            for (unsigned channel = 0; channel < 2; ++channel) {
                uint8 *sample = frame.data() + channel * 4;
                sample[0] = source[channel * 2];
                sample[1] = source[channel * 2 + 1];
                sample[2] = sample[3] = 0;
                std::memcpy(sample + 24, sample, 4);
            }
        }
        pointer = (pointer + stride) & (bytes - 1);
        ApplyBlockReset(bus, cycle);
        if ((!pointer && (bus.audioDmaControl & ENABLE_WRAP_INT)) ||
            (pointer == bytes/2 && (bus.audioDmaControl & ENABLE_HALF_INT)))
            env.ScheduleInterrupt(INT_AUDIO);
    }
};
