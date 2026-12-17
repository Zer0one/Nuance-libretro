#pragma once

#include <string>

bool PrepareMacDataDirectory();
std::string MacResourceFile(const char* name);
void InstallMacOpenMenu();
void OpenMacGame();
// The keys held in the window, as Windows virtual-key codes (letters and digits as their characters).
unsigned MacHeldKeys(int *keys, unsigned size);
