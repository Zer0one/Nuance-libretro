#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

// ECMA-130 sectors: the scrambling of a data sector as it leaves the disc, and a Mode 1 sector built
// around the 2048 bytes of a cooked image.
namespace CdSector {
using Frame = std::array<uint8_t, 2352>;
constexpr unsigned LeadIn = 150;
constexpr unsigned Payload = 16;

inline uint8_t Bcd(unsigned value) { return (value / 10 << 4) | (value % 10); }

inline void Scramble(Frame& sector)
{
    static const auto scramble = [] {
        std::array<uint8_t, 2340> mask{};
        unsigned state = 1;
        for (auto &byte : mask) {
            byte = uint8_t(state);
            for (unsigned bit = 0; bit < 8; ++bit)
                state = (state >> 1) | (((state ^ (state >> 1)) & 1) << 14);
        }
        return mask;
    }();
    for (unsigned i = 0; i < scramble.size(); ++i) sector[12 + i] ^= scramble[i];
}

// Sync, header, EDC and ECC around the data in bytes 16-2063, at an absolute address (sector number
// + 150), unscrambled
inline void Build(Frame &sector, unsigned absoluteFrame)
{
    sector[0] = sector[11] = 0;
    std::fill_n(sector.begin() + 1, 10, 0xff);
    sector[12] = Bcd(absoluteFrame / (60 * 75));
    sector[13] = Bcd(absoluteFrame / 75 % 60);
    sector[14] = Bcd(absoluteFrame % 75);
    sector[15] = 1;

    uint32_t crc = 0;
    for (unsigned i = 0; i < 2064; ++i) {
        crc ^= sector[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xd8018001u : 0u);
    }
    for (unsigned i = 0; i < 4; ++i) sector[2064+i] = uint8_t(crc >> (8*i));
    std::fill_n(sector.begin() + 2068, 8, 0);

    struct Galois {
        uint8_t twice[256], inverse[256];
        Galois() {
            for (unsigned i = 0; i < 256; ++i) {
                twice[i] = uint8_t((i << 1) ^ ((i & 128) ? 0x11d : 0));
                inverse[i ^ twice[i]] = uint8_t(i);
            }
        }
    };
    static const Galois gf;
    auto parity = [&](unsigned major, unsigned minor, unsigned stride, unsigned step, unsigned output) {
        const unsigned size = major * minor;
        for (unsigned row = 0; row < major; ++row) {
            unsigned index = (row >> 1) * stride + (row & 1);
            uint8_t a = 0, b = 0;
            for (unsigned column = 0; column < minor; ++column) {
                const uint8_t value = sector[12 + index];
                b ^= value;
                a = gf.twice[a ^ value];
                index = (index + step) % size;
            }
            a = gf.inverse[gf.twice[a] ^ b];
            sector[output + row] = a;
            sector[output + major + row] = a ^ b;
        }
    };
    parity(86, 24, 2, 86, 2076);
    parity(52, 43, 86, 88, 2248);
}
}
