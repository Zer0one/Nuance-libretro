#pragma once

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>
#include "libchdr/chd.h"
#include "CdSector.h"
#include "DiscSource.h"
#include "DiscSpeed.h"
#include "LibretroStateIO.h"

// Absolute MSF 00:02:00 corresponds to logical sector zero. Track alignment in a
// CHD is storage padding and must never enter the TOC or the PCM stream.
class CdMedium {
public:
    using Frame = CdSector::Frame;
    struct Track {
        uint32_t first, index1, end, stored, dataStart, dataEnd;
        bool audio;
    };

    static std::shared_ptr<CdMedium> Open(const char* path) {
        chd_file* chd = nullptr;
        if (chd_open(path, CHD_OPEN_READ, nullptr, &chd) != CHDERR_NONE) return {};
        auto medium = std::shared_ptr<CdMedium>(new CdMedium(chd));
        if (!medium->Load()) return {};
        return medium;
    }
    // A data CD from an image of 2048 byte sectors (a CHD, an ISO, a folder's image): one Mode 1
    // track from absolute address 150, each sector built around its 2048 bytes as on the disc.
    static std::shared_ptr<CdMedium> FromDataImage(std::shared_ptr<DiscSource> image) {
        const uint64_t sectors = image ? image->byteSize() / 2048 : 0;
        if (!sectors || sectors > UINT32_MAX - 150) return {};
        auto medium = std::shared_ptr<CdMedium>(new CdMedium(nullptr));
        medium->cooked = std::move(image);
        const uint32_t end = uint32_t(150 + sectors);
        medium->tracks.push_back({150, 150, end, 0, 150, end, false});
        return medium;
    }
    // A data CD's image file: an ISO 9660 volume that fits a CD (99 minutes)
    static std::shared_ptr<CdMedium> OpenData(const char* path) {
        auto image = DiscSource::open(path);
        char volume[6];
        bool eof = false;
        if (!image || image->byteSize() > 99ull * 60 * 75 * 2048 ||
            image->readAt(16 * 2048, volume, sizeof(volume), eof) != sizeof(volume) ||
            memcmp(volume, "\1CD001", sizeof(volume))) return {};
        return FromDataImage(std::move(image));
    }

    ~CdMedium() { if (file) chd_close(file); }
    const std::vector<Track>& Tracks() const { return tracks; }
    bool IsVideo() const { return video; }
    unsigned codedWidth = 0, codedHeight = 0;
    void ObserveVideo(const Frame& frame) {
        // MPEG-1 video PES in an XA Mode 2 Form 2 movie sector.
        const auto* pack=frame.data()+24;
        if (!(frame[18]&0x20) || memcmp(pack,"\0\0\1\xba",4)) return;
        // A 12-byte MPEG-1 pack header can be followed by a system header.
        unsigned pes=12;
        if (!memcmp(pack+pes,"\0\0\1\xbb",4))
            pes+=6+(unsigned(pack[pes+4])<<8)+pack[pes+5];
        if (pes+6>=2324 || pack[pes] || pack[pes+1] || pack[pes+2]!=1 || (pack[pes+3]&0xf0)!=0xe0) return;
        for (unsigned i=pes+6;i+8<=2324;++i) {
            if (memcmp(pack+i,"\0\0\1\xb3",4)) continue;
            const unsigned w=(unsigned(pack[i+4])<<4)|(pack[i+5]>>4);
            const unsigned h=((pack[i+5]&15)<<8)|pack[i+6];
            if (w==352 && (h==240 || h==288)) { codedWidth=w; codedHeight=h; }
            return;
        }
    }
    void Seek(uint32_t address) {
        position = address;
        offset = 0;
        cycleRemainder = 0;
    }
    // Raw CD data read off the pickup is scrambled, while Red Book PCM is
    // already a stream of big-endian stereo samples. AIN2 sends one stereo
    // pair in word 1. When routed to the CDI it packs 16 bytes per message.
    bool NextPacket(bool throughCdi, uint32_t (&words)[4], unsigned& tag, unsigned& cycles) {
        const Track* track = At(position);
        if (!track) return false;
        const unsigned pairs = throughCdi ? 4 : 1;
        // Audio plays at 1x, data comes at 2x or the Disc Drive Speed (DiscSpeed.h)
        const unsigned sectorCycles = track->audio ? 720000 : unsigned(DiscDataCycles(CdDataCyclesPerSector));
        tag = 0;
        for (unsigned i = 0; i < pairs; ++i) {
            if (offset == 0) {
                track = At(position);
                if (!track || !Read(position, current)) return false;
                if (!track->audio) {
                    if (!cooked) ObserveVideo(current);
                    CdSector::Scramble(current);
                }
                if (throughCdi) tag = 0x20 | (4 * i);
            }
            const auto* p = current.data() + offset;
            if (throughCdi) {
                words[i] = uint32_t(p[1]) << 24 | uint32_t(p[0]) << 16 |
                           uint32_t(p[3]) << 8 | p[2];
            } else {
                words[0] = 2;  // Aries audio input channel 2
                words[1] = uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 |
                           uint32_t(p[2]) << 8 | p[3];
                words[2] = words[3] = 0;
            }
            offset += 4;
            if (offset == current.size()) {
                offset = 0;
                ++position;
            }
        }
        constexpr unsigned pairsPerSector = 588;
        cycleRemainder += sectorCycles * pairs;
        cycles = cycleRemainder / pairsPerSector;
        cycleRemainder %= pairsPerSector;
        return true;
    }
    std::array<uint8_t,10> PositionQ() const {
        const auto* t = At(position);
        if (!t) return {1,0xaa,1,0,0,0,0,Bcd(tracks.back().end/4500),
                       Bcd(tracks.back().end/75%60),Bcd(tracks.back().end%75)};
        const uint32_t rel = position < t->index1 ? t->index1-position : position-t->index1;
        return {uint8_t(t->audio ? 1 : 0x41), Bcd(unsigned(t-tracks.data()+1)),
          uint8_t(position>=t->index1), Bcd(rel/4500),Bcd(rel/75%60),Bcd(rel%75),0,
          Bcd(position/4500),Bcd(position/75%60),Bcd(position%75)};
    }
    void RewindToc() { tocEntry = 0; }
    // Where the stream is: the sector, the bytes of it already sent, the cycles carried over
    struct Cursor { uint32_t position; unsigned offset, remainder; };
    Cursor Where() const { return {position, offset, cycleRemainder}; }
    bool Resume(const Cursor& cursor) {
        const Track* track = At(cursor.position);
        if (cursor.offset >= current.size() || cursor.offset % 4 || cursor.remainder >= 588) return false;
        if (cursor.offset) {
            if (!track || !Read(cursor.position, current)) return false;
            if (!track->audio) CdSector::Scramble(current);
        }
        position = cursor.position;
        offset = cursor.offset;
        cycleRemainder = cursor.remainder;
        return true;
    }
    void TransferState(StateIO &io) {
        Cursor cursor = Where();
        io.fields(cursor.position, cursor.offset, cursor.remainder, tocEntry, codedWidth, codedHeight);
        if (io.reading() && io.good() && !Resume(cursor)) io.reject();
    }
    // Tells the disc from another: its tracks and the sector with a data disc's volume descriptor
    uint32_t Identity() {
        uint32_t id = uint32_t(tracks.size());
        const auto add = [&id](uint32_t v) { for (unsigned i = 0; i < 32; i += 8) id = (id ^ (v >> i & 255)) * 16777619u; };
        for (const Track& t : tracks) { add(t.first); add(t.index1); add(t.end); add(t.audio); }
        Frame volume;
        if (!tracks.front().audio && Read(tracks.front().index1 + 16, volume))
            for (const uint8_t byte : volume) id = (id ^ byte) * 16777619u;
        return id;
    }
    std::array<uint8_t,5> ReadToc() {
        // MIC2 command 42 returns a five-byte lead-in Q descriptor. Command
        // 41 rewinds to A0. The remaining entries follow in track order.
        const auto control = [](const Track& t) -> uint8_t { return t.audio ? 0x01 : 0x41; };
        if (tocEntry >= tracks.size()+3) return {255,255,255,255,255};
        const unsigned n = tocEntry++;
        if (n == 0) return {control(tracks.front()),0xa0,1,uint8_t(video ? 0x20 : 0),0};
        if (n == 1) return {control(tracks.back()),0xa1,Bcd(tracks.size()),0,0};
        const Track& t = n == 2 ? tracks.back() : tracks[n-3];
        const uint32_t f = n == 2 ? t.end : t.index1;
        return {control(t),uint8_t(n==2 ? 0xa2 : Bcd(n-2)),Bcd(f/4500),Bcd(f/75%60),Bcd(f%75)};
    }
    const Track* At(uint32_t address) const {
        auto t = std::lower_bound(tracks.begin(), tracks.end(), address,
            [](const Track& track, uint32_t sector) { return track.end <= sector; });
        return t != tracks.end() && address >= t->first ? &*t : nullptr;
    }
    bool Read(uint32_t address, Frame& frame) {
        const auto* t = At(address);
        if (!t) return false;
        if (address < t->dataStart || address >= t->dataEnd) {
            frame.fill(0);
            return true;
        }
        if (cooked) {
            bool eof = false;
            frame.fill(0);
            if (cooked->readAt(uint64_t(address - t->dataStart) * 2048, frame.data() + 16, 2048, eof) != 2048)
                return false;
            CdSector::Build(frame, address);
            return true;
        }
        const uint64_t offset = uint64_t(t->stored + address - t->dataStart) * 2448;
        const uint32_t index = uint32_t(offset / hunk.size());
        if (index != cached) {
            cached = UINT32_MAX;
            if (chd_read(file, index, hunk.data()) != CHDERR_NONE) return false;
            cached = index;
        }
        memcpy(frame.data(), hunk.data() + offset % hunk.size(), frame.size());
        return true;
    }
private:
    static uint8_t Bcd(unsigned n) { return uint8_t((n/10<<4) | n%10); }
    explicit CdMedium(chd_file* chd) : file(chd) {}
    chd_file* file;
    std::shared_ptr<DiscSource> cooked;
    std::vector<uint8_t> hunk;
    std::vector<Track> tracks;
    uint32_t cached = UINT32_MAX;
    Frame current{};
    uint32_t position = 150;
    unsigned offset = 0;
    unsigned cycleRemainder = 0;
    bool video = false;
    unsigned tocEntry = 0;
    bool Load() {
        const chd_header* h = chd_get_header(file);
        if (!h || h->unitbytes != 2448 || !h->hunkbytes || h->hunkbytes % 2448 ||
            h->logicalbytes % 2448 || h->logicalbytes / 2448 > UINT32_MAX - 150) return false;
        uint64_t stored = 0, address = 150;
        for (unsigned i = 0; i <= 99; ++i) {
            char m[256]{}, type[24]{}, sub[24]{}, pg[24]{}, pgsub[24]{};
            unsigned track, frames, pregap = 0, postgap = 0, length = 0;
            auto status = chd_get_metadata(file, CDROM_TRACK_METADATA2_TAG, i, m, sizeof(m)-1, &length, nullptr, nullptr);
            if (status == CHDERR_METADATA_NOT_FOUND) {
                status = chd_get_metadata(file, CDROM_TRACK_METADATA_TAG, i, m, sizeof(m)-1, &length, nullptr, nullptr);
                if (status == CHDERR_METADATA_NOT_FOUND) break;
                if (status != CHDERR_NONE || length >= sizeof(m) ||
                    sscanf(m,"TRACK:%u TYPE:%23s SUBTYPE:%23s FRAMES:%u",&track,type,sub,&frames) != 4) return false;
            } else if (status != CHDERR_NONE || length >= sizeof(m) ||
                sscanf(m,"TRACK:%u TYPE:%23s SUBTYPE:%23s FRAMES:%u PREGAP:%u PGTYPE:%23s PGSUB:%23s POSTGAP:%u",
                    &track,type,sub,&frames,&pregap,pg,pgsub,&postgap) != 8) return false;
            const bool audio = !strcmp(type,"AUDIO");
            if (i == 99 || track != i+1 || !frames || pregap > frames ||
                (!audio && strcmp(type,"MODE2_RAW"))) return false;
            const uint64_t data = address + (pg[0] == 'V' ? 0 : pregap);
            const uint64_t end = data + frames + postgap;
            if (end > UINT32_MAX || stored + frames > h->logicalbytes / 2448) return false;
            tracks.push_back({uint32_t(address), uint32_t(address+pregap), uint32_t(end),
                uint32_t(stored), uint32_t(data), uint32_t(data+frames), audio});
            stored += (uint64_t(frames)+3) & ~uint64_t(3);
            address = end;
        }
        if (tracks.empty() || stored != h->logicalbytes / 2448) return false;
        hunk.resize(h->hunkbytes);
        if (std::all_of(tracks.begin(),tracks.end(),[](const Track& t){ return t.audio; })) return true;
        Frame info{};
        // White Book INFO.VCD is at sector 150 of the first data track.
        video = !tracks.front().audio && Read(tracks.front().index1+150,info) &&
            info[15] == 2 && !memcmp(info.data()+24,"VIDEO_CD",8);
        return video;
    }
};
