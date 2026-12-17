#pragma once

#include <cstdio>
#include <cstring>
#include <string>
#include "CdMedium.h"
#include "DiscSource.h"

// What System NUON (the Nuance BIOS, games only) tells about a disc it does not play. The core and the
// macOS app show "<kind> Playback not supported with System: NUON (Nuance BIOS)".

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
