#pragma once

#include <array>
#include <deque>
#include <string>
#include <vector>
#include "basetypes.h"

struct PendingMediaCB {
    uint32 callback = 0, cbR0 = 0, cbR1 = 0;
    uint64 fireAtCycle = 0;
    uint32 destAddr = 0;
    std::vector<uint8> data;
};

#ifdef LIBRETRO
struct LibretroMediaState {
    struct Handle {
        std::string relativeName;
        uint32 mode;
        bool open;
    };
    std::array<Handle, 17> handles;
    std::array<std::deque<PendingMediaCB>, 4> requests;
    std::array<uint64, 4> ticks;
    std::array<uint32, 48> interruptedRegs;
    uint32 interruptedPc, interruptedSp, savedRz, returnR0, returnR1, processor;
    bool allocated, calling, returnPending, asyncActive, shimInstalled;
};

bool CaptureMediaState(LibretroMediaState &state);
bool PrepareMediaState(LibretroMediaState &state);
void InstallPreparedMediaState(LibretroMediaState &&state);
bool RestoreMediaState(LibretroMediaState state);
#endif
