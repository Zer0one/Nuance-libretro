#pragma once

#include <cstdint>
#include <limits>
#include "MachineEvent.h"
#include "LibretroStateIO.h"

// The VDG compares one horizontal 54 MHz tick and one line in the raster.
// Both compare coordinates are one-based (VM Labs OEM manual, pp. 192, 196).
struct AriesRasterTimer {
    static constexpr uint64_t Never = std::numeric_limits<uint64_t>::max();
    uint32_t lineTicks = 0, lines = 0, horizontal = 0, vertical = 0;
    uint64_t origin = 0, next = Never;
    bool configured = false;

    void TransferState(StateIO &io) {
        io.fields(lineTicks, lines, horizontal, vertical, origin, next, configured);
        if (next != Never && !Period()) io.reject();
    }

    uint64_t Period() const { return uint64_t(lineTicks) * lines; }

    // True if the beam has been on this line of a field (one-based) between two moments
    bool Passed(uint32_t line, uint64_t from, uint64_t to) const {
        if (!lineTicks || !lines || from < origin) return false;
        const uint64_t field = Period() / 2;
        const uint64_t phase = (from - origin) % field, start = uint64_t(line - 1) * lineTicks;
        return phase <= start && to - from > start - phase;
    }

    bool Advance(uint64_t cycle) {
        if (next == Never || cycle < next) return false;
        const uint64_t period = Period();
        next += (1 + (cycle - next) / period) * period;
        return true;
    }

    void Write(unsigned reg, uint32_t data, uint64_t cycle) {
        const uint64_t previousPeriod = Period();
        // Keep the beam at its current position when a timing length changes.
        const uint64_t phase = previousPeriod ? (cycle - origin) % previousPeriod : 0;
        const uint32_t row = lineTicks ? uint32_t(phase / lineTicks) : 0;
        const uint32_t tick = lineTicks ? uint32_t(phase % lineTicks) : 0;
        switch (reg) {
          case 0x0a: lineTicks = data; break;
          case 0x0c: lines = data; break;
          case 0x23: horizontal = data; break;
          case 0x24: vertical = data; break;
          default: return;
        }
        next = Never;
        if (!lineTicks || !lines) return;
        if (reg == 0x0a || reg == 0x0c)
            origin = cycle - (uint64_t(row % lines) * lineTicks + tick % lineTicks);
        if (!horizontal || horizontal > lineTicks || !vertical || vertical > lines) return;
        configured = true;
        const uint64_t period = Period();
        const uint64_t target = uint64_t(vertical - 1) * lineTicks + horizontal - 1;
        const uint64_t current = (cycle - origin) % period;
        next = cycle + (target > current ? target - current : period - (current - target));
        MachineEventAt(next);
    }
};
