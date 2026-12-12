#pragma once

#include <cstdint>
#include <memory>
class StateIO;

namespace DvdPresentation {

class PreparedPresentation;
using Prepared = std::shared_ptr<PreparedPresentation>;
bool WriteState(StateIO &io);
Prepared PrepareState(StateIO &io);
void InstallState(Prepared state);
bool StartDiscCell(uint64_t base, uint32_t first, uint32_t last);
uint32_t ProhibitedOperations();
bool UnitHasVideo();
bool IsPlaying();
bool IsPaused();
void SetPaused(bool paused);
bool HasState();
void Advance();
void SetDisplayWindow(int x, int y, int width, int height);
void ResetDisplayWindow();
const uint8_t* Video();
uint32_t ReadAudio(int16_t* output, uint32_t maxFrames);
void Stop();

}
