#pragma once

#include <cstdint>
#include <limits>
#include "MachineEvent.h"
#include "LibretroStateIO.h"

// Aries system timer 0 and its shared 8-bit prescaler. Time is expressed
// in 54 MHz system-clock cycles. Writes replace holding registers. Each
// counter finishes its current countdown before loading the new value.
struct AriesTimer0 {
    static constexpr uint64_t Never = std::numeric_limits<uint64_t>::max();
    uint64_t nextTick = 1;
    uint64_t nextInterrupt = Never;
    uint32_t prescale = 0;
    uint32_t reload = 0;
    uint32_t count = 0;

    void TransferState(StateIO &io) { io.fields(nextTick, nextInterrupt, prescale, reload, count); }

    void UpdateDeadline() {
        // An interrupt is raised on reaching one, not on reloading zero.
        if (count < 2 && !reload) {
            nextInterrupt = Never;
            return;
        }
        const uint32_t ticks = count >= 2 ? count - 1 : count + reload;
        nextInterrupt = nextTick + uint64_t(ticks - 1) * (prescale + 1);
        MachineEventAt(nextInterrupt);
    }

    bool Advance(uint64_t cycle) {
        if (cycle < nextTick) return false;
        const bool interrupt = cycle >= nextInterrupt;
        const uint32_t divider = prescale + 1;
        const uint64_t ticks = 1 + (cycle - nextTick) / divider;
        nextTick += ticks * divider;
        if (ticks <= count) {
            count -= static_cast<uint32_t>(ticks);
        } else {
            // The first tick after zero loads the holding register. Skip
            // complete periods without losing the sub-period remainder.
            const uint64_t afterLoad = ticks - count - 1;
            count = reload - static_cast<uint32_t>(afterLoad % (reload + 1));
        }
        UpdateDeadline();
        return interrupt;
    }

    void Write(unsigned reg, uint32_t value) {
        if (reg == 0) prescale = value;
        else reload = value;
        UpdateDeadline();
    }

    uint32_t Read(unsigned reg, uint64_t cycle) const {
        return reg == 0 ? static_cast<uint32_t>(nextTick - cycle - 1) : count;
    }
};
