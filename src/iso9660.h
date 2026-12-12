// Minimal ISO9660 reader - reads files from ISO image without mounting
// Supports reading from a file within a FUSE-mounted ZIP
#ifndef ISO9660_H
#define ISO9660_H

#include <algorithm>
#include <cstdio>
#include <cerrno>

#ifdef _MSC_VER
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define strncasecmp _strnicmp
#define strcasecmp _stricmp
#define logout(x) MessageBox(NULL,x,ERROR,MB_ICONWARNING)
#else
#define logout(x) fprintf(stderr,x)
#endif

#if defined(_MSC_VER)
#define ISO_FOPEN fopen
#define ISO_FSEEK(f, off, w) _fseeki64(f, (__int64)(off), w)
#elif defined(__i386__) || defined(_M_IX86)
#define ISO_FOPEN fopen64
#define ISO_FSEEK(f, off, w) fseeko64(f, (off64_t)(off), w)
#else
#define ISO_FOPEN fopen
#define ISO_FSEEK(f, off, w) fseeko(f, (off_t)(off), w)
#endif
#include <cstring>
#include <cstdint>
#include <string>
#include <vector>

#include <cstddef>
#include "DiscSource.h"

using ssize_type = std::make_signed_t<size_t>;

struct ISO9660Entry {
    std::string name;
    uint32_t lba;      // logical block address
    uint32_t size;
    bool isDir;
};

class ISO9660Reader final {
    std::shared_ptr<DiscSource> source;
    bool eof = false;
    uint32_t rootLBA;
    uint32_t rootSize;

    static uint32_t read32le(const uint8_t* p) { return p[0]|(p[1]<<8)|(p[2]<<16)|(p[3]<<24); }

    std::vector<ISO9660Entry> readDir(uint32_t lba, uint32_t size) {
        std::vector<ISO9660Entry> entries;
        uint64_t offset = uint64_t(lba) * 2048;
        uint8_t buf[2048];
        size_t remaining = size;
        while (remaining) {
            size_t used = std::min(remaining, sizeof(buf));
            if (source->readAt(offset, buf, used, eof) != used) return {};
            offset += used;
            remaining -= used;

            size_t pos = 0;
            while (pos < used) {
                uint8_t recLen = buf[pos];
                if (recLen == 0) break;
                if (recLen < 34 || recLen > used - pos) return {};

                uint8_t nameLen = buf[pos + 32];
                if (nameLen > recLen - 33) return {};
                uint32_t eLBA = read32le(&buf[pos + 2]);
                uint32_t eSize = read32le(&buf[pos + 10]);
                bool isDir = (buf[pos + 25] & 0x02) != 0;

                char name[256] = {};
                memcpy(name, &buf[pos + 33], nameLen);

                // Skip . and ..
                if (nameLen == 1 && (name[0] == 0 || name[0] == 1)) { pos += recLen; continue; }

                // Remove ;1 version suffix
                char* semi = strchr(name, ';');
                if (semi) *semi = '\0';
                // Remove trailing dot only if no extension (e.g. "DIRNAME.")
                size_t nlen = strlen(name);
                if (nlen > 0 && name[nlen-1] == '.') name[nlen-1] = '\0';

                entries.push_back({name, eLBA, eSize, isDir});
                pos += recLen;
            }
        }
        return entries;
    }

public:
    ISO9660Reader() : rootLBA(0), rootSize(0) {}
    ~ISO9660Reader() { close(); }

    bool open(const char* isoPath) {
        source = DiscSource::open(isoPath);
        if (!source) { char o[1024]; sprintf(o, "ISO9660: cannot open %s (errno=%d)\n", isoPath, errno); logout(o); return false; }

        // Read primary volume descriptor at sector 16
        uint8_t pvd[2048];
        if (source->readAt(16 * 2048, pvd, 2048, eof) != 2048) { char o[1024]; sprintf(o, "ISO9660: cannot read PVD\n"); logout(o); close(); return false; }
        if (pvd[0] != 1 || memcmp(&pvd[1], "CD001", 5) != 0) { char o[1024]; sprintf(o, "ISO9660: invalid PVD signature\n"); logout(o); close(); return false; }

        // Root directory record at offset 156
        rootLBA = read32le(&pvd[156 + 2]);
        rootSize = read32le(&pvd[156 + 10]);
        //char o[1024];
        //sprintf(o, "ISO9660: opened, root LBA=%u size=%u\n", rootLBA, rootSize);
        //logout(o);
        return true;
    }

    void swap(ISO9660Reader &other) noexcept {
        source.swap(other.source);
        std::swap(eof, other.eof);
        std::swap(rootLBA, other.rootLBA);
        std::swap(rootSize, other.rootSize);
    }

    void close() { source.reset(); eof = false; }

    // Find a file by path (case-insensitive), return true and fill lba/size
    bool findFile(const char* path, uint32_t& outLBA, uint32_t& outSize) {
        if (!source) return false;

        uint32_t curLBA = rootLBA, curSize = rootSize;
        std::string spath(path);

        // Split path by /
        size_t start = 0;
        while (start < spath.size()) {
            if (spath[start] == '/') { start++; continue; }
            size_t end = spath.find('/', start);
            if (end == std::string::npos) end = spath.size();
            std::string component = spath.substr(start, end - start);

            auto entries = readDir(curLBA, curSize);
            //char o[1024];
            //sprintf(o, "ISO9660: findFile looking for '%s' in dir (LBA=%u, %zu entries)\n",
            //    component.c_str(), curLBA, entries.size());
            //logout(o);
            bool found = false;
            for (auto& e : entries) {
                int cmpResult = strcasecmp(e.name.c_str(), component.c_str());
                //sprintf(o, "ISO9660:   cmp '%s' vs '%s' = %d\n", e.name.c_str(), component.c_str(), cmpResult);
                //logout(o);
                if (cmpResult == 0) {
                    if (end >= spath.size()) {
                        // Last component - this is the file
                        outLBA = e.lba;
                        outSize = e.size;
                        return true;
                    }
                    if (!e.isDir) return false;
                    curLBA = e.lba;
                    curSize = e.size;
                    found = true;
                    break;
                }
            }
            if (!found) return false;
            start = end;
        }
        return false;
    }

    // Extract a file to disk
    bool extractFile(const char* isoPath, const char* destPath) {
        //fprintf(stderr, "ISO9660: extractFile '%s' -> '%s'\n", isoPath, destPath); fflush(stderr);
        uint32_t lba, size;
        if (!findFile(isoPath, lba, size)) { char o[1024]; sprintf(o, "ISO9660: file not found\n"); logout(o); return false; }
        //fprintf(stderr, "ISO9660: found at LBA=%u size=%u, writing...\n", lba, size); fflush(stderr);

        FILE* out = fopen(destPath, "wb");
        if (!out) { char o[1024]; sprintf(o, "ISO9660: cannot create %s\n", destPath); logout(o); return false; }

        uint64_t offset = uint64_t(lba) * 2048;
        uint32_t remaining = size;
        uint8_t buf[65536];
        while (remaining > 0) {
            const size_t chunk = std::min<size_t>(remaining, sizeof(buf));
            if (source->readAt(offset, buf, chunk, eof) != chunk ||
                fwrite(buf, 1, chunk, out) != chunk) break;
            remaining -= uint32_t(chunk);
            offset += chunk;
        }
        return fclose(out) == 0 && remaining == 0;
    }

    bool atEndOfImage() const { return eof; }

    size_t readFileStart(const char* path, uint8_t* buf, size_t count) {
        uint32_t lba, size;
        return findFile(path, lba, size) ? readBytes(uint64_t(lba) * 2048, buf, std::min<size_t>(count, size)) : 0;
    }

    size_t readBytes(uint64_t offset, void* dest, size_t count) {
        eof = false;
        return source && dest ? source->readAt(offset, dest, count, eof) : 0;
    }

    bool readAt(uint64_t sector, void *dest, uint32_t bytes) {
        return sector <= INT64_MAX / 2048 && readBytes(sector * 2048, dest, bytes) == bytes;
    }

    std::vector<ISO9660Entry> listDir(const char* path = nullptr) {
        std::vector<ISO9660Entry> result;
        listDir(path, result);
        return result;
    }

    // List root or given directory
    bool listDir(const char* dirPath, std::vector<ISO9660Entry>& result) {
        if (!source) return false;
        if (!dirPath || !*dirPath || strcmp(dirPath, "/") == 0) {
            result = readDir(rootLBA, rootSize);
            return true;
        }

        // Navigate to directory
        uint32_t curLBA = rootLBA, curSize = rootSize;
        std::string spath(dirPath);
        size_t start = 0;
        while (start < spath.size()) {
            if (spath[start] == '/') { start++; continue; }
            size_t end = spath.find('/', start);
            if (end == std::string::npos) end = spath.size();
            std::string comp = spath.substr(start, end - start);
            auto entries = readDir(curLBA, curSize);
            bool found = false;
            for (auto& e : entries) {
                if (strcasecmp(e.name.c_str(), comp.c_str()) == 0 && e.isDir) {
                    curLBA = e.lba; curSize = e.size; found = true; break;
                }
            }
            if (!found) return false;
            start = end;
        }
        result = readDir(curLBA, curSize);
        return true;
    }
};

#endif
