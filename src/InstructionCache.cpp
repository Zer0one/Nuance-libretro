#include "basetypes.h"
#include "InstructionCache.h"

InstructionCache::InstructionCache(const uint32 desiredEntries) : numEntries(!desiredEntries ? DEFAULT_NUM_CACHE_ENTRIES : desiredEntries)
{
  validBitmap = new uint32[(numEntries/32) + 1];
  // init_array((uint8*)validBitmap, ((numEntries / 32) + 1)*sizeof(uint32)); // not needed as Invalidate is called below
  cacheEntries = new InstructionCacheEntry[numEntries];
  //!! init_array((uint8*)cacheEntries, numEntries*sizeof(InstructionCacheEntry));

  Invalidate();
}

InstructionCache::~InstructionCache()
{
  if(cacheEntries)
  {
    delete [] cacheEntries;
  }

  if(validBitmap)
  {
    delete [] validBitmap;
  }
}

void InstructionCache::Invalidate()
{
  memset(validBitmap, 0, (numEntries/32 + 1)*sizeof(uint32));
}

void InstructionCache::InvalidateRegion(const uint32 start, const uint32 end)
{
  if (end < start)
    return;

  // Mirror the direct-mapped lookup. Small writes can only hit these
  // slots, even if another address has the same index.
  const uint32 first = start >> 1;
  const uint32 count = (end >> 1) - first + 1;
  if (count < numEntries)
  {
    for (uint32 offset = 0; offset < count; ++offset)
    {
      const uint32 index = (first + offset) & (numEntries - 1);
      const uint32 tag = cacheEntries[index].pcexec;
      if (tag >= start && tag <= end)
        validBitmap[index >> 5] &= ~(0x80000000U >> (index & 31));
    }
    return;
  }

  // A large range can reach every slot. Skip empty groups, and retain
  // entries whose address tag lies outside the write.
  for (uint32 firstIndex = 0; firstIndex < numEntries; firstIndex += 32)
  {
    uint32 bits = validBitmap[firstIndex >> 5];
    if (!bits)
      continue;
    for (uint32 bit = 0; bit < 32 && firstIndex + bit < numEntries; ++bit)
    {
      const uint32 mask = 0x80000000U >> bit;
      if (bits & mask)
      {
        const uint32 tag = cacheEntries[firstIndex + bit].pcexec;
        if (tag >= start && tag <= end)
          bits &= ~mask;
      }
    }
    validBitmap[firstIndex >> 5] = bits;
  }
}

void InstructionCacheEntry::CopyInstructionData(const uint32 toSlot, const InstructionCacheEntry &src, const uint32 fromSlot)
{
  nuances[FIXED_FIELD(toSlot,0)] = src.nuances[FIXED_FIELD(fromSlot,0)];
  nuances[FIXED_FIELD(toSlot,1)] = src.nuances[FIXED_FIELD(fromSlot,1)];
  nuances[FIXED_FIELD(toSlot,2)] = src.nuances[FIXED_FIELD(fromSlot,2)];
  nuances[FIXED_FIELD(toSlot,3)] = src.nuances[FIXED_FIELD(fromSlot,3)];
  nuances[FIXED_FIELD(toSlot,4)] = src.nuances[FIXED_FIELD(fromSlot,4)];
  scalarInputDependencies[toSlot] = src.scalarInputDependencies[fromSlot];
  miscInputDependencies[toSlot] = src.miscInputDependencies[fromSlot];
  scalarOutputDependencies[toSlot] = src.scalarOutputDependencies[fromSlot];
  miscOutputDependencies[toSlot] = src.miscOutputDependencies[fromSlot];
}
