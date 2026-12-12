#pragma once

#include <cstddef>

class NuonEnvironment;

// CPU and RAM section. The caller must hold the emulation worker throughout
// the capture or restore of this and the companion device and timing sections.
size_t ProcessorMemoryStateSize(NuonEnvironment &machine);
bool SaveProcessorMemory(NuonEnvironment &machine, void *data, size_t size);
bool LoadProcessorMemory(NuonEnvironment &machine, const void *data, size_t size);
