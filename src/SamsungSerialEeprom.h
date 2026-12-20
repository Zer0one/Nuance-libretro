#pragma once
#include "basetypes.h"
#include "LibretroStateIO.h"
#include <algorithm>
#include <array>
#include <optional>

// Samsung KS24C021 on the player SPB at address 0x50.
struct SamsungSerialEeprom {
    std::array<uint8, 256> bytes{};
    std::array<uint32, 4> command{};
    uint8 pointer = 0;
    bool present = false;

    // NIC11 programs eight bytes per aligned page, using two SPB packets.
    // As in MAME's 24C02, data stays in the page buffer until the I2C STOP.
    static constexpr unsigned PageSize = 8;
    struct Page {
        uint8 base;
        std::array<uint8, PageSize> data;
    };
    std::optional<Page> pending;
    // Set when a page reaches the cells; the board stores the bytes and clears it.
    bool written = false;

    void TransferState(StateIO &io) {
        io.values(bytes);
        io.values(command);
        io.fields(pointer, present);
        bool page = pending.has_value();
        io.scalar(page);
        if (io.reading()) {
            if (page) pending.emplace();
            else pending.reset();
        }
        if (page) {
            io.scalar(pending->base);
            io.values(pending->data);
            if (pending->base % PageSize) io.reject();
        }
        io.scalar(written);
    }

    bool Transfer(const uint32 (&words)[4]) {
        if (!present) return false;
        const unsigned start = words[0] >> 16;
        const bool reading = start == 0x03a1;
        const bool addressing = start == 0x03a0;
        if (!reading && !addressing && !pending) return false;

        // Validate the entire packet before changing the bus or EEPROM.
        auto page = pending;
        uint8 cursor = pointer;
        std::array<uint32, 4> result;
        std::copy_n(words, 4, result.begin());
        bool stopped = false;
        if (reading || addressing) page.reset();
        for (unsigned i = (reading || addressing) ? 1 : 0; i < 8; ++i) {
            const unsigned shift = (i % 2) ? 0 : 16;
            const uint32 field = result[i / 2] >> shift;
            const unsigned op = (field >> 8) & 7;
            if (stopped) {
                if (op) return false;
            } else if (reading) {
                if (op != 2 && op != 5) return false;
                result[i / 2] = (result[i / 2] & ~(255u << shift)) | (uint32(bytes[cursor++]) << shift);
                stopped = op == 5;
            } else {
                if (op != 1 && op != 4) return false;
                if (addressing && i == 1) {
                    cursor = uint8(field);
                } else {
                    if (!page) {
                        page = Page{uint8(cursor & ~(PageSize - 1)), {}};
                        std::copy_n(bytes.begin() + page->base, PageSize, page->data.begin());
                    }
                    page->data[cursor % PageSize] = uint8(field);
                    cursor = uint8(page->base + ((cursor + 1) % PageSize));
                }
                stopped = op == 4;
            }
        }
        if (!stopped && !page) return false;
        if (stopped && page) {
            std::copy(page->data.begin(), page->data.end(), bytes.begin() + page->base);
            page.reset();
            written = true;
        }
        pending = page;
        pointer = cursor;
        command = result;
        return true;
    }
};
