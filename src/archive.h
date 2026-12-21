#ifndef ARCHIVE_H
#define ARCHIVE_H

#include <string>

// Resolve a user-supplied input path to a loadable game file
//
// If the input is a plain .run / .cd / .cof / .nuon, returns the input unchanged.
// If the input is an ISO/IMG, ZIP (on Linux also 7z,RAR,etc.) or CHD, the
// archive is opened/mounted/extracted and the NUON boot file
// (nuon.run / NUON.CD / cd_app.cof) is extracted to a temp location whose
// path is returned. Supported CHD layouts are read on demand with libchdr.
//
// For mounted discs (including CHD and ZIPs containing an ISO), this function also sets the
// g_ISOPath / g_ISOPrefix globals so that media.cpp's MediaRead() can read
// runtime data files directly from the ISO at their original LBAs without
// having to extract the entire disc
//
// Returns an empty string if extraction failed or no boot file could be found
std::string ResolveGameFile(const char* inputPath);

// Tear down any temp dirs / mounts created by ResolveGameFile()
// Call once at shutdown, but safe to call multiple times
void CleanupArchives();

// A temp ISO image (2048 byte sectors) of a folder and everything in it, as the root of a disc;
// removed by CleanupArchives(). Returns an empty string if the folder can't be read or holds
// more than a CD
std::string BuildIsoFromFolder(const std::string& folder);

// The DVD at path holds a NUON program (NUON/nuon.run or another boot file); true too for a disc
// whose files cannot be read
bool DvdHasNuonProgram(const char* path);

#endif
