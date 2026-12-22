#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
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
    bool gamepadConnected[NUON_GAMEPAD_PORTS]; // the ports with a NUON controller when saved
};

// What a slot belongs to: another one refuses it. The boot file of the two BIOS values with the
// Samsung player is the player's firmware.
struct SlotContent {
    enum System : uint32_t { Nuance, SamsungHle, SamsungLle };
    uint32_t system, boot, volume;
    bool disc;
};
struct SlotDisc {
    bool disc;
    uint32_t volume;
};

size_t GameplaySlotSize();
// The BIOS value (SlotContent::System) of a slot of this build's format
std::optional<uint32_t> GameplaySlotSystem(const void *data, size_t size);
// The disc a slot of this build's format was saved with
std::optional<SlotDisc> GameplaySlotDisc(const void *data, size_t size);
// NoRoom: the machine does not fit in GameplaySlotSize(); nothing is saved
enum class SlotWrite { Written, NoRoom, Failed };
SlotWrite WriteGameplaySlot(void *data, size_t size, SlotInput &input, const SlotContent &content);
bool ReadGameplaySlot(const void *data, size_t size, SlotInput &input, const SlotContent &content, const std::string &bootPrefix);
