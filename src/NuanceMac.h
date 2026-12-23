#pragma once

#include <string>

bool PrepareMacDataDirectory();
std::string MacResourceFile(const char* name);
void InstallMacOpenMenu();
// The Disc menu, as the core's Disc Control: the Samsung DVD-N501's tray and the content's discs (an .m3u
// gives several). Index Count() is the empty tray.
bool MacTrayAvailable();
bool MacTrayOpen();
bool MacSetTrayOpen(bool open);
unsigned MacDiscCount();
unsigned MacDiscIndex();
std::string MacDiscLabel(unsigned index);
bool MacSelectDisc(unsigned index);
// Adds a disc and puts it on the tray, which opens and closes again if it was closed
bool MacLoadNewDisc(const char* path);
void OpenMacGame();
// The keys held in the window, as Windows virtual-key codes (letters and digits as their characters).
unsigned MacHeldKeys(int *keys, unsigned size);
