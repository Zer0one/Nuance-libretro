#pragma once

// CRC-32 of zlib (polynomial $EDB88320, reflected), the same value as mz_crc32, at memory speed:
// the CRC instructions of Arm64 where the compiler has them, eight bytes a step through tables
// elsewhere. A save state's checksum covers 16 to 50 MB; miniz's byte table took 105 ms on Apple M4.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#if defined(__ARM_FEATURE_CRC32)
#include <arm_acle.h>
#endif

namespace crc32_detail {
using Tables = std::array<std::array<uint32_t, 256>, 8>;
constexpr Tables MakeTables()
{
    Tables t{};
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
        t[0][i] = c;
    }
    for (uint32_t i = 0; i < 256; ++i)
        for (size_t s = 1; s < 8; ++s) t[s][i] = (t[s - 1][i] >> 8) ^ t[0][t[s - 1][i] & 0xffu];
    return t;
}
inline constexpr Tables tables = MakeTables();
} // namespace crc32_detail

// crc: the value so far, 0 to begin (as MZ_CRC32_INIT)
inline uint32_t Crc32(uint32_t crc, const void *data, size_t size)
{
    const auto *p = static_cast<const uint8_t *>(data);
    uint32_t c = ~crc;
#if defined(__ARM_FEATURE_CRC32)
    for (; size && (reinterpret_cast<uintptr_t>(p) & 7u); --size) c = __crc32b(c, *p++);
    for (; size >= 8; size -= 8, p += 8) {
        uint64_t v;
        std::memcpy(&v, p, 8);
        c = __crc32d(c, v);
    }
    for (; size; --size) c = __crc32b(c, *p++);
#else
    const auto &t = crc32_detail::tables;
    for (; size >= 8; size -= 8, p += 8) {
        // little endian: the first byte is the low one
        const uint32_t lo = c ^ (uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24);
        const uint32_t hi = uint32_t(p[4]) | uint32_t(p[5]) << 8 | uint32_t(p[6]) << 16 | uint32_t(p[7]) << 24;
        c = t[7][lo & 0xff] ^ t[6][(lo >> 8) & 0xff] ^ t[5][(lo >> 16) & 0xff] ^ t[4][lo >> 24] ^
            t[3][hi & 0xff] ^ t[2][(hi >> 8) & 0xff] ^ t[1][(hi >> 16) & 0xff] ^ t[0][hi >> 24];
    }
    for (; size; --size) c = (c >> 8) ^ t[0][(c ^ *p++) & 0xffu];
#endif
    return ~c;
}
