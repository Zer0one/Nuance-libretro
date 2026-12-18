// External memory costs (see MemoryWaits.h).

#include "MemoryWaits.h"
#include "byteswap.h"
#include "mpe.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"

#include <algorithm>
#include <cstring>

extern NuonEnvironment nuonEnv;

namespace {
// Cycles to fill a block of 16, 32, 64 and 128 bytes. On the Main Bus 32 (data) and 64 (instructions)
// are measured by nuon-probe on a DVD-N501. The System Bus figures come from SpeedTest's loops on the
// same player; nuon-probe has 72 for 32 bytes there, and until another measurement settles it the lower
// one counts. 16 and 128 only continue the line through the other two: no program seen uses them.
constexpr uint32 FILL_CYCLES[4][2] = { { 38, 41 }, { 46, 50 }, { 63, 68 }, { 97, 104 } };
constexpr uint32 TAG_VALID = 1; // the tag RAM's format: the address, dirty (2), valid (1)
}

bool MpeCache::SetShape(const uint32 control, const uint32 numTags)
{
  const uint32 size = control & 3;
  const uint32 newBlockShift = 4 + size;
  uint32 newSetShift = 10 + ((control >> 4) & 3) - newBlockShift;
  uint32 newWays = ((control >> 8) & 7) + 1;
  // More than the tag RAM holds: no program does that, but the tags must stay within the array
  while((1u << newSetShift) > numTags)
    newSetShift--;
  newWays = std::min(newWays, numTags >> newSetShift);

  if(ways == newWays && blockShift == newBlockShift && setShift == newSetShift)
    return false;
  ways = newWays;
  blockShift = newBlockShift;
  setShift = newSetShift;
  fillCycles[0] = FILL_CYCLES[size][0];
  fillCycles[1] = FILL_CYCLES[size][1];
  Empty();
  return true;
}

void MpeCache::Empty()
{
  memset(tags, 0, sizeof(tags));
  SetLastWay(0);
}

uint32 MpeCache::Search(const uint32 address, const uint32 block, const uint32 set)
{
  uint32 way = lastWay;
  for(uint32 searched = 0; searched < ways; searched++)
  {
    if(tags[(way << setShift) + set] == block)
    {
      SetLastWay(way);
      return searched;
    }
    if(++way == ways)
      way = 0;
  }
  // All ways searched; 'way' is the last used one again, and the next one is replaced
  if(++way >= ways)
    way = 0;
  SetLastWay(way);
  lastTags[set] = block;
  return ways - 1 + fillCycles[address >> 31];
}

bool MPE::HasCaches() const
{
  return mpeIndex == 0 || mpeIndex == 3;
}

// Data tags that a program can see: only the player's own firmware reads them, to write its caches
// back and to drop blocks. For other programs the tag RAM is the plain memory that it was before.
bool MPE::HasVisibleDataTags() const
{
  return HasCaches() && nuonEnv.executePlayerFlash;
}

void MPE::CachesFromRegisters()
{
  if(!HasCaches())
    return;
  const uint32 numTags = (mpeIndex == 0) ? 256 : 128;
  const bool bData = dataCache.SetShape(dcachectl, numTags), bCode = codeCache.SetShape(icachectl, numTags);
  if(bData || bCode)
    bCacheShapeChanged = true;
}

// ~0: that cache keeps its shape. Both are empty afterwards (vmlabs_bios2.dis, $8078C200)
void MPE::ConfigureCaches(const uint32 dcache, const uint32 icache)
{
  if(dcache != ~0u)
    dcachectl = dcache;
  if(icache != ~0u)
    icachectl = icache;
  CachesFromRegisters();
  dataCache.Empty();
  codeCache.Empty();
}

void MPE::WaitedAccess(const uint32 address, const MemoryAccess access)
{
  if(address >= MAIN_BUS_BASE)
    waitCycles += (access == MemoryAccess::Code) ? codeCache.Access(address) : dataCache.Access(address);
  else if(address - MPE_DTAGS_BASE < MPE_ITAGS_BASE - MPE_DTAGS_BASE && nuonEnv.executePlayerFlash)
  {
    const uint32 tag = (address - MPE_DTAGS_BASE) >> 2;
    if(tag >= dataCache.ways << dataCache.setShift)
      return;
    // A store marks the block as not there: programs write nothing but zero. A load reads the tag
    // RAM after this, where the entry has to be. It is never dirty: the block is in memory already.
    if(access == MemoryAccess::Store)
      dataCache.tags[tag] = 0;
    else if(dataCache.tags[tag])
      *(uint32 *)&dtrom[address & MPE_VALID_MEMORY_MASK & ~3u] = SwapBytes((dataCache.tags[tag] << dataCache.blockShift) | TAG_VALID);
  }
}

void MPE::InstructionTagWritten(const uint32 address)
{
  const uint32 tag = (address - MPE_ITAGS_BASE) >> 2;
  if(HasCaches() && tag < codeCache.ways << codeCache.setShift)
    codeCache.tags[tag] = 0;
}

void MPE::InvalidateDataCache(const uint32 start, const uint32 end)
{
  if(!HasCaches())
    return;
  for(uint32 &tag : dataCache.tags)
  {
    const uint32 address = tag << dataCache.blockShift;
    if(address >= start && address < end)
      tag = 0;
  }
}
