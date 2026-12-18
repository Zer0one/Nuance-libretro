#pragma once

// What external memory costs an MPE. Only MPE0 and MPE3 reach it directly, each
// through a data cache and an instruction cache that live in its own memory. An
// access that its cache holds costs nothing more than its packet; one that it
// does not hold stops the MPE until the bus has brought the block. Without that
// every MPE ran at one packet a cycle, whatever it read.
//
// Documented (VM Labs, NUON Multi-Media Architecture, rev. 26, p. 14-16 and
// 57-58): the shape of the caches, set by dcachectl and icachectl; the ways of a
// cache are searched one a cycle, from the one of the last hit on; the tag RAM
// and its format.
// Measured on a Samsung DVD-N501: one "last way" serves a whole cache, a miss
// fills the way after it and a store that misses allocates its block (nuon-probe
// by Jim Edwards); the cycles of a fill, below.
// Not modelled, for want of a measurement: writing a dirty block back, the bus
// shared with DMA, the extra cycles of a taken branch.
//
// Only the tags are simulated: data is always read from and written to memory.
// The interpreter and compiled code count alike. Compiled code looks at the way
// last used by itself and calls MPE::WaitedAccess for everything else.

#include "basetypes.h"

enum class MemoryAccess : uint32 { Load, Store, Code };

struct MpeCache
{
  static constexpr uint32 MAX_TAGS = 256;

  uint32 ways;        // 0: the MPE has no such cache
  uint32 blockShift;  // log2 of the bytes of a block
  uint32 setShift;    // log2 of the blocks of a way
  uint32 fillCycles[2]; // of a block, on the Main Bus and on the System Bus
  uint32 lastWay;
  uint32 *lastTags;   // the tags of that way
  uint32 tags[MAX_TAGS]; // way after way: the number of the block (its address >> blockShift); 0: none

  uint32 Sets() const { return 1u << setShift; }

  // The shape that a cache control register asks for, within the tags that the MPE has. Returns
  // whether it is another one than before; the cache is empty then.
  bool SetShape(uint32 control, uint32 numTags);
  void Empty();
  void SetLastWay(uint32 way) { lastWay = way; lastTags = &tags[way << setShift]; }

  // One access to external memory; returns the cycles that it costs beyond its packet.
  uint32 Access(uint32 address)
  {
    const uint32 block = address >> blockShift, set = block & (Sets() - 1);
    if(lastTags[set] == block)
      return 0;
    return Search(address, block, set);
  }
  uint32 Search(uint32 address, uint32 block, uint32 set);
};

// The caches as the BIOS leaves them to a program: 4 KB for instructions, 3 KB for data ("BIOS
// manual", 1.1.5), and the same values that the firmware of the DVD-N501 writes before the player's.
constexpr uint32 BIOS_DCACHECTL = 0x201, BIOS_ICACHECTL = 0x22;
