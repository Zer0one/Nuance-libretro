#pragma once
#include "NuonEnvironment.h"
#include "comm.h"
#include "joystick.h"
#include "MachineEvent.h"
#include "LibretroStateIO.h"
#include <limits>

// Both controller ports share the clock. Port 2's output is latched before
// port 1 initiates the paired transfer (VM Labs OEM manual, pp. 264-267).
struct AriesControllerBus {
    static constexpr uint64 Never = std::numeric_limits<uint64>::max();
    uint64 next = Never; // the end of the transfer, with its answer
    uint64 sent = 0; // the end of the command: the transmit buffer is free again
    struct Port {
        bool alive = false;
        unsigned id = 0;
        unsigned discoveryId = 0;
        uint8 channel = 0;
        unsigned requestBit = 0;
        bool reply = false;
        uint32 data = 0;
        uint16 state = 0;
        bool spinner = false; // the kind of pad that the firmware found
    } ports[2];
    struct Input {
        uint16 buttons = 0;
        uint8 x = 0x80, y = 0x80;
        uint8 spinner = 0; // a running count, clockwise up
    };
    std::array<Input, NUON_GAMEPAD_PORTS> inputs{};

    // Polyface sends the payload MSB first, followed by CRC-16/0x8005.
    static uint32 DataPacket(uint16 value, unsigned bytes) {
        uint16 crc = 0;
        for (unsigned i = bytes; i; --i) {
            crc ^= uint16(uint8(value >> ((i - 1) * 8))) << 8;
            for (unsigned bit = 0; bit < 8; ++bit)
                crc = uint16((crc << 1) ^ ((crc & 0x8000) ? 0x8005 : 0));
        }
        return bytes == 2 ? (uint32(value) << 16) | crc
                          : (uint32(uint8(value)) << 24) | (uint32(crc) << 8);
    }

    static bool Decode(Port &p, bool connected, uint32 word, const Input &input) {
        p.reply = false;
        if (!connected) { p = {}; return true; }
        // The firmware asks for the kind of pad only when it finds one: another kind is another pad
        if (p.id && p.spinner != nuonControllerSpinner) p = {};
        // The inactive port receives this word during NIC11 discovery.
        // The reference Polyface pad produces no reply for it.
        if (word == 0x01400000) return true;
        const unsigned op = (word >> 17) & 255;
        const unsigned sub = (word >> 9) & 127;
        const unsigned arg = (word >> 1) & 127;
        const bool read = (word & (1u << 25)) != 0;
        const unsigned address = word >> 27;
        if (address && address != p.id) return true;
        switch (op) {
          case 0x20:
          case 0x24:
            // Port setup writes made by NIC11. The HPI-compatible pad
            // leaves the return line idle for these optional functions.
            return !read && ((op == 0x20 && sub == 3) || (op == 0x24 && sub == 1));
          case 0xb2:
            return !read && !sub && !arg; // End this discovery exchange.
          case 0x27:
            if (sub != 1) return false;
            if (!read) return true;
            p.data = DataPacket(p.channel == 1 ? 0xf4 : 0xf6, 1);
            break;
          case 0x34:
            if (read || sub != 1) return false;
            p.channel = arg;
            return true;
          case 0x35: {
            if (!read || sub != 1 || arg) return false;
            // Channel 0 and the operations 0x25 and 0x31 give the kind of pad, which the firmware looks up
            // in its table: 0xb9, 0x80 and 0x80 for "Game Pad - Extended" (the properties of the Nuance
            // BIOS's pad), 0xb9, 0x80 and 0x40 for "Analog Game Pad w/Quad Spinner Paddle".
            const uint8 sample = p.channel == 0 ? 0xb9 : p.channel == 2 ? input.x :
                                 p.channel == 3 ? input.y : 0x80;
            p.data = DataPacket(sample, 1);
            break;
          }
          case 0x32:
            if (!read || sub != 2 || arg) return false;
            p.data = DataPacket(uint16(input.spinner << 8), 2); // the two quadrature counters
            break;
          case 0x99:
            if (!p.id || sub != 1) return false;
            if (!(word & (1u << 25))) {
                p.state = uint16((p.state << 8) | arg);
                return true;
            }
            p.data = DataPacket(p.state == 0x4151 ? 0xd1 : 0xc0, 1);
            break;
          case 0x30:
            if (!p.id || sub != 2 || arg) return false;
            p.data = DataPacket(input.buttons | 0x0080, 2);
            break;
          case 0x25:
          case 0x31:
            if (!p.id || sub != 1 || arg) return false;
            p.data = DataPacket(op == 0x31 && p.spinner ? 0x40 : 0x80, 1);
            break;
          case 0xb0:
            // NIC11 broadcasts this write before PROBE. The reference pad
            // leaves the return line idle; BRAND assigns the address later.
            if (read || sub || !arg || arg > 31) return false;
            p.discoveryId = arg;
            return true;
          case 0x94: {
            if (!address && p.id && p.id != p.discoveryId) return true;
            uint32 descriptor = 0x8b030000u;
            if (p.id) descriptor |= 0x40u | (p.id << 1);
            uint32 parity = descriptor;
            while (parity) {
                descriptor ^= 1u;
                parity &= parity - 1;
            }
            p.data = descriptor;
            break;
          }
          case 0xb4:
            if (sub || !arg || arg > 31) return false;
            p.id = arg;
            p.spinner = nuonControllerSpinner;
            return true;
          case 0xb1:
            if (sub || arg) return false;
            p = {};
            return true;
          case 0x80:
            p.data = p.alive ? p.id << 1 : 1;
            p.alive = true;
            break;
          case 0x88:
          case 0x84:
            if (sub != 4 || arg != 0x40) return false;
            p.data = 0;
            if (op == 0x84) {
                p.data = ((0xa4cu >> p.requestBit) & 1u) << 1;
                if (++p.requestBit == 12) p.requestBit = 7;
            }
            break;
          case 0x90:
            if (p.id && !address) return true;
            p.data = 0x4a554445;
            break;
          default: return false;
        }
        p.reply = true;
        return true;
    }

    void TransferState(StateIO &io) {
        io.fields(next, sent);
        for (auto &p : ports)
            io.fields(p.alive, p.id, p.discoveryId, p.channel, p.requestBit, p.reply, p.data, p.state, p.spinner);
        for (auto &i : inputs) io.fields(i.buttons, i.x, i.y, i.spinner);
    }

    bool Start(const AriesBusConfig &bus, uint32 first, uint64 cycle) {
        // Discovery uses automatic delivery to an MPE, not polled receive.
        if (!(bus.controllerClock & (1u << 24)) || ((bus.controllerClock >> 16) & 127) >= 4 ||
            !bus.controller2Command || !(bus.controllerClock & 0xfff) || next != Never)
            return false;
        Port a = ports[0], b = ports[1];
        if (!Decode(a, nuonGamepadConnected[0], first, inputs[0]) ||
            !Decode(b, nuonGamepadConnected[1], bus.controller2Tx, inputs[1])) return false;
        ports[0] = a;
        ports[1] = b;
        // The master shifts a start, command/data flag and 32 payload bits, and then as many for the
        // answer. preScale is half a period of the clock (OEM manual, pp. 264-266).
        const uint64 burst = 34ull * 2 * (bus.controllerClock & 0xfff);
        sent = cycle + burst;
        next = sent + (ports[0].reply || ports[1].reply ? burst : 0);
        MachineEventAt(next);
        return true;
    }

    void Advance(NuonEnvironment &env, uint64 cycle) {
        if (cycle < next || next == Never) return;
        const unsigned target = (env.busConfig.controllerClock >> 16) & 127;
        if (target >= 4) return;
        auto &m = env.mpe[target];
        for (unsigned i=0;i<2;++i) {
            auto &p = ports[i];
            if (!p.reply) continue;
            if (m.commctl & COMM_DISABLED_BITS) return;
            m.commrecv[0] = i+1;
            m.commrecv[1] = p.data;
            m.commrecv[2] = m.commrecv[3] = 0;
            m.comminfo &= 0xffu;
            m.commctl = (m.commctl & ~COMM_SOURCE_ID_BITS) | (COMM_ID_MISC_IO << 16) | COMM_RECV_BUFFER_FULL_BIT;
            m.TriggerInterrupt(INT_COMMRECV);
            p.reply = false;
        }
        next = Never;
    }
};
