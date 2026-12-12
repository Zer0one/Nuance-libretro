#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

// Offsets refer to the 2048-byte user-data stream, independent of its container.
// Each consumer owns its logical position. A short read sets eof only at lead-out.
class DiscSource {
public:
    virtual ~DiscSource() = default;
    virtual uint64_t byteSize() const { return 0; }
    virtual size_t readAt(uint64_t offset, void* dest, size_t count, bool& eof) = 0;
    static std::shared_ptr<DiscSource> open(const char* path);
#ifdef LIBRETRO
    // Open the player medium without extracting or launching a NUON program.
    static std::shared_ptr<DiscSource> openDvd(const char* path);
#endif
};
