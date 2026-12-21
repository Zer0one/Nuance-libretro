#pragma once

#include <cstdio>
#include <cstring>
#include <string>
#include "archive.h"
#include "CdMedium.h"
#include "DiscSource.h"

// The disc in the drive of the Samsung DVD-N501 (LLE): a DVD, or else a CD, one of data (Doom) too.
// Neither for anything that is not a disc, such as a program on its own.
struct PlayerDisc {
    std::shared_ptr<DiscSource> dvd;
    std::shared_ptr<CdMedium> cd;
    explicit operator bool() const { return dvd || cd; }
};

inline PlayerDisc OpenPlayerDisc(const std::string& path)
{
    PlayerDisc disc;
    if (path.empty())
        return disc;
    disc.dvd = DiscSource::openDvd(path.c_str());
    if (!disc.dvd)
        disc.cd = CdMedium::Open(path.c_str());
    if (!disc)
        disc.cd = CdMedium::OpenData(path.c_str());
    return disc;
}

// The disc has a NUON program: a DVD with its boot file, or a data CD (Doom). A NUON enhanced film
// counts too: The Next Tetris, a game, is signed as one.
inline bool HasNuonProgram(const PlayerDisc& disc, const std::string& path)
{
    if (disc.dvd)
        return DvdHasNuonProgram(path.c_str());
    return disc.cd && !disc.cd->IsVideo() && !disc.cd->Tracks().front().audio;
}

// What Nuance BIOS (Game Only) tells about a disc it does not play. The core and the
// macOS app show "<kind> Playback not supported with BIOS: Nuance BIOS (Game Only)".

// A disc without a NUON program that only the DVD player plays: "Audio-CD", "Video-CD", "DVD-Video";
// nullptr for anything else.
inline const char* PlayerOnlyDiscKind(const char* path)
{
    if (const auto cd = CdMedium::Open(path))
        return cd->IsVideo() ? "Video-CD" : "Audio-CD";
    return DiscSource::openDvd(path) ? "DVD-Video" : nullptr;
}

// The NUON program of a NUON enhanced movie: its Bles header is signed as one (byte 6 is 1, 0 for a game),
// as src/archive.cpp reads it. The DVD player starts it once it has mounted the disc.
// A game beside it on the disc is started in its place (GameBesideMenu in src/archive.cpp).
inline bool IsEnhancedMovieProgram(const std::string& program)
{
    unsigned char bles[8] = {};
    FILE* const f = fopen(program.c_str(), "rb");
    if (!f)
        return false;
    const bool read = fread(bles, 1, sizeof(bles), f) == sizeof(bles);
    fclose(f);
    return read && !memcmp(bles, "Bles", 4) && bles[6] == 1;
}
