#pragma once
#include "SamsungSerialEeprom.h"

// The Aries SPB master exposes the last completed transaction on readback.
struct SamsungSpb {
    SamsungSerialEeprom eeprom;
    std::array<uint32,4> command{};
    bool completed = false;
    // SAA7128H I2C subaddresses, independent of the digital Aries scanout.
    std::array<uint8, 128> encoderRegisters{};
    std::optional<unsigned> encoderNext;

    void TransferState(StateIO &io) {
        eeprom.TransferState(io);
        io.values(command);
        io.scalar(completed);
        io.values(encoderRegisters);
        io.optional(encoderNext);
    }

    bool WriteEncoder(const uint32 (&words)[4]) {
        const bool start = (words[0] >> 16) == 0x0388;
        if (start && ((words[0] >> 8) & 7) != 1) return false;
        if (!start && !encoderNext) return false;
        unsigned address = start ? uint8(words[0]) : *encoderNext;
        auto registers = encoderRegisters;
        bool stopped = false;
        for (unsigned i = start ? 2 : 0; i < 8; ++i) {
            const unsigned field = words[i / 2] >> ((i % 2) ? 0 : 16);
            const unsigned op = (field >> 8) & 7;
            if (stopped) {
                if (op) return false;
                continue;
            }
            if ((op != 1 && op != 4) || address >= registers.size()) return false;
            const uint8 value = uint8(field);
            if (address == 0x6f && (value & 0x20)) return false; // Teletext input.
            // Subaddress 00 is read-only. Null/reserved subaddresses accept
            // the zero padding used by the firmware's full initialization burst.
            const bool unused = address <= 0x25 || (address >= 0x2e && address <= 0x37) ||
                                (address >= 0x3b && address <= 0x41) || address == 0x60 || address == 0x7d;
            if (!unused) registers[address] = value;
            ++address;
            stopped = op == 4;
        }
        encoderRegisters = registers;
        if (stopped) encoderNext.reset();
        else encoderNext = address;
        return true;
    }

    bool Transfer(const uint32 (&words)[4]) {
        if (eeprom.Transfer(words)) {
            encoderNext.reset();
            command = eeprom.command;
        } else {
            if (!WriteEncoder(words)) return false;
            eeprom.pending.reset(); // START addressed another peripheral.
            std::copy_n(words,4,command.begin());
        }
        completed = true;
        return true;
    }
};
