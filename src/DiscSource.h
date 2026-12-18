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
    // The container says the medium is a CD (a CHD); a flat image or a folder does not tell
    virtual bool isCd() const { return false; }
    virtual size_t readAt(uint64_t offset, void* dest, size_t count, bool& eof) = 0;
    bool readPlaybackSector(uint32_t lba, uint8_t* sector) {
        bool eof = false;
        if (readAt(uint64_t(lba) * 2048, sector, 2048, eof) != 2048) return false;
#ifdef NUANCE_DVD_CSS
        // DVD-Video encrypted packs have an MPEG-2 pack and PES header.
        if (sector[0] == 0 && sector[1] == 0 && sector[2] == 1 && sector[3] == 0xba &&
            sector[14] == 0 && sector[15] == 0 && sector[16] == 1 &&
            (sector[17] == 0xbd || (sector[17] >= 0xc0 && sector[17] <= 0xef)) &&
            (sector[20] & 0xc0) == 0x80 && (sector[20] & 0x30))
            readProtectedPack(lba, sector);
#endif
        return true;
    }
    static std::shared_ptr<DiscSource> open(const char* path);
    // Open the player medium without extracting or launching a NUON program.
    static std::shared_ptr<DiscSource> openDvd(const char* path);
#ifdef NUANCE_DVD_CSS
private:
    class DvdVideoReader;
    std::shared_ptr<DvdVideoReader> dvdVideo;
    void readProtectedPack(uint32_t lba, uint8_t* sector);
#endif
};
