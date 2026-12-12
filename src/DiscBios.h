#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <memory>
class StateIO;
class MPE;

namespace DiscBios {
struct Program {
    std::vector<uint8_t> image;
    std::string path;
    uint32_t offset = 0;
#ifdef NUANCE_DVD_PLAYBACK
    bool fromDvdMenu = false;
#endif
};
class PreparedCdDrive;
using CdDrive = std::shared_ptr<PreparedCdDrive>;
bool HasCdDriveState();
void WriteCdDrive(StateIO &io);
CdDrive PrepareCdDrive(StateIO &io);
void InstallCdDrive(CdDrive state);
extern bool cdStreaming;
void AdvanceCd(uint64_t cycle);
void InstallDriveHandlers();
bool HandleDrive(MPE &mpe, uint32_t address);
Program TakeProgram();
void LoadGame(MPE &mpe);
#ifdef NUANCE_DVD_PLAYBACK
class PreparedNavigation;
using Navigation = std::shared_ptr<PreparedNavigation>;
uint32_t DvdSlotIdentity();
bool CanTransferDvdState();
bool WriteNavigation(StateIO &io);
Navigation PrepareNavigation(StateIO &io, const std::string &bootPrefix);
bool WriteLaunchedProgram(StateIO &io);
bool PrepareLaunchedProgram(StateIO &io, Navigation &state);
void InstallNavigation(Navigation state);
void DvdGameStarted(const Program &program);
void ExitDvdGame(const MPE &mpe);
bool TakeDvdReturn();
void OpenDvdMenu(uint16_t buttons, bool haveCookie);
#endif
void SetButtons(uint16_t buttons, bool dvdDisplay = false, bool dvdSetup = false);
void FindName(MPE &mpe);
bool ShowDecodedVideo();
bool CanSaveGameplay();
bool UsesPlayerOSD();
bool HandlePresentation(MPE &mpe, uint32_t address);
void Reset();
}
