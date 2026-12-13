#include "DiscSource.h"

#include <dvdread/dvd_reader.h>
#include <dvdread/dvd_udf.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

// The Samsung still navigates the disc. Use the same VOB reader as a DVD
// player only for protected packs, with the original ISO/CHD as its stream.
class DiscSource::DvdVideoReader {
public:
    explicit DvdVideoReader(DiscSource& source) : source(source) {
        static dvd_reader_stream_cb callbacks{seek, read, nullptr};
        dvd = DVDOpenStream(this, &callbacks);
        if (!dvd) return;
        addFile("/VIDEO_TS/VIDEO_TS.VOB", 0, true, 0);
        for (int title = 1; title <= 99; ++title) {
            uint32_t offset = 0;
            for (int part = 0; part <= 9; ++part) {
                char path[40];
                std::snprintf(path, sizeof(path), "/VIDEO_TS/VTS_%02d_%d.VOB", title, part);
                const uint32_t length = addFile(path, title, part == 0, offset);
                if (part != 0) {
                    if (!length) break;
                    offset += length;
                }
            }
        }
    }

    ~DvdVideoReader() {
        if (vob) DVDCloseFile(vob);
        if (dvd) DVDClose(dvd);
    }

    bool readPack(uint32_t lba, uint8_t* sector) {
        for (const auto& range : ranges) {
            if (lba < range.first || lba - range.first >= range.blocks) continue;
            if (titleSet != range.title || menu != range.menu) {
                if (vob) DVDCloseFile(vob);
                titleSet = range.title;
                menu = range.menu;
                vob = DVDOpenFile(dvd, titleSet, menu ? DVD_READ_MENU_VOBS : DVD_READ_TITLE_VOBS);
            }
            std::array<uint8_t, 2048> decoded;
            if (!vob || DVDReadBlocks(vob, range.offset + (lba - range.first), 1, decoded.data()) != 1)
                return false;
            if ((decoded[20] & 0x30) || std::memcmp(sector, decoded.data(), 20)) return false;
            std::memcpy(sector, decoded.data(), decoded.size());
            return true;
        }
        return false;
    }

    bool warned = false;

private:
    struct Range { uint32_t first, blocks, offset; int title; bool menu; };

    uint32_t addFile(const char* path, int title, bool isMenu, uint32_t offset) {
        uint32_t bytes = 0;
        const uint32_t first = UDFFindFile(dvd, path, &bytes);
        if (!first || !bytes || bytes % 2048) return 0;
        const uint32_t blocks = bytes / 2048;
        ranges.push_back({first, blocks, offset, title, isMenu});
        return blocks;
    }

    static int seek(void* context, uint64_t position) {
        auto& self = *static_cast<DvdVideoReader*>(context);
        if (position > self.source.byteSize()) return -1;
        self.position = position;
        return 0;
    }
    static int read(void* context, void* buffer, int bytes) {
        auto& self = *static_cast<DvdVideoReader*>(context);
        if (bytes < 0) return -1;
        bool eof = false;
        const size_t count = self.source.readAt(self.position, buffer, bytes, eof);
        self.position += count;
        return count == size_t(bytes) || eof ? int(count) : -1;
    }

    DiscSource& source;
    uint64_t position = 0;
    dvd_reader_t* dvd = nullptr;
    dvd_file_t* vob = nullptr;
    int titleSet = -1;
    bool menu = false;
    std::vector<Range> ranges;
};

void DiscSource::readProtectedPack(uint32_t lba, uint8_t* sector) {
    if (!dvdVideo) dvdVideo = std::make_shared<DvdVideoReader>(*this);
    if (!dvdVideo->readPack(lba, sector) && !dvdVideo->warned) {
        std::fprintf(stderr, "Nuance: DVD-Video reader could not decode the protected pack at LBA %u.\n", lba);
        dvdVideo->warned = true;
    }
}
