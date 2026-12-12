#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include "joystick.h"

struct SlotSpinner {
    float speed;
    double mouse, turn, count;
    unsigned framesSinceTurn;
    int idle;
};
struct SlotInput {
    SlotSpinner spinner[NUON_GAMEPAD_PORTS];
    bool controllerReady, scoresReady;
};

struct SlotContent {
    uint32_t boot, volume, dvd;
    bool disc;
};

size_t GameplaySlotSize();
bool WriteGameplaySlot(void *data, size_t size, SlotInput &input, const SlotContent &content);
bool ReadGameplaySlot(const void *data, size_t size, SlotInput &input, const SlotContent &content, const std::string &bootPrefix);
