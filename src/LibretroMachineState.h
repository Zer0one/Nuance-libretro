#pragma once

#include <cstddef>

class NuonEnvironment;

// CPU and RAM section. The caller must hold the emulation worker throughout
// the capture or restore of this and the companion device and timing sections.
// Memory is stored by pages, a page of one value as that value: the size depends on the contents.
// ProcessorMemoryStateSize is the bound, with every page; SaveProcessorMemory returns the bytes
// written (0: no room), and ProcessorMemoryFits says whether a section of that size can be loaded.
size_t ProcessorMemoryStateSize(NuonEnvironment &machine);
size_t SaveProcessorMemory(NuonEnvironment &machine, void *data, size_t capacity);
bool ProcessorMemoryFits(NuonEnvironment &machine, const void *data, size_t size);
bool LoadProcessorMemory(NuonEnvironment &machine, const void *data, size_t size);
