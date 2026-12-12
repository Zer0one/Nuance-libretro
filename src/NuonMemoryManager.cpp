#include "basetypes.h"
#ifdef ENABLE_EMULATION_MESSAGEBOXES
 #define WIN32_LEAN_AND_MEAN
 #include <windows.h>
#endif
#include "Bios.h"
#include "NuonMemoryMap.h"
#include "NuonMemoryManager.h"
#include "MemoryManager.h"

uint32 NuonMemoryManager::Alloc(const uint32 requestedBytes, const uint32 requestedAlignment, const uint32 flags)
{
  uint32 address = 0;

  if(flags & kMemSDRAM)
  {
    address = mainBusMemoryManager.Allocate(requestedBytes,requestedAlignment);
#ifdef ENABLE_EMULATION_MESSAGEBOXES
    if((address != 0) && ((address < MAIN_BUS_BASE) || (address >= MAIN_BUS_BASE + MAIN_BUS_SIZE)))
    {
      char msg[128];
      sprintf_s(msg,sizeof(msg),"Illegal Main Bus memory address allocation: %8.8lX",address);
      MessageBox(NULL,"MemAlloc Error",msg,MB_OK);
    }
#endif
  }
  
  if((address == 0) && (flags & kMemSysRam))
  {
    address = otherBusMemoryManager.Allocate(requestedBytes,requestedAlignment);
#ifdef ENABLE_EMULATION_MESSAGEBOXES
    if((address != 0) && ((address < SYSTEM_BUS_BASE) || (address >= BIOS_FUNCTIONS_BASE)))
    {
      char msg[128];
      sprintf_s(msg,sizeof(msg),"Illegal Other Bus memory address allocation: %8.8lX",address);
      MessageBox(NULL,"MemAlloc Error",msg,MB_OK);
    }
#endif
  }

  return address;
}

void NuonMemoryManager::Free(uint32 address)
{
  if((address >= MAIN_BUS_BASE) && (address < (MAIN_BUS_BASE + MAIN_BUS_SIZE)))
  {
    mainBusMemoryManager.Free(address);
  }
  else if((address >= SYSTEM_BUS_BASE) && (address < (SYSTEM_BUS_BASE + SYSTEM_BUS_SIZE)))
  {
    otherBusMemoryManager.Free(address);
  }
}

void NuonMemoryManager::Init()
{
  otherBusMemoryManager.Reset();
  mainBusMemoryManager.Reset();

  mainBusMemoryManager.Add(MAIN_BUS_BASE, MAIN_BUS_BASE + MAIN_BUS_SIZE - 1);

  otherBusMemoryManager.Add(SYSTEM_BUS_BASE + BIOS_LOWMEM_SIZE, BIOS_FUNCTIONS_BASE - 1);
  //Insert the 640K block of System Bus kernel memory into the allocated block list
  otherBusMemoryManager.AddAllocatedBlock(BIOS_FUNCTIONS_BASE, BIOS_FUNCTIONS_SIZE);
  //Insert the 64K block of System Bus kernel memory into the allocated block list
  otherBusMemoryManager.AddAllocatedBlock(SYSTEM_BUS_BASE, BIOS_LOWMEM_SIZE);

  if(SYSTEM_BUS_SIZE > (8U*1024U*1024U))
  {
    //Main Bus DRAM is greater than 8 megs
    otherBusMemoryManager.Add(BIOS_FUNCTIONS_BASE + BIOS_FUNCTIONS_SIZE, SYSTEM_BUS_SIZE - (8U*1024U*1024U));
  }
}

#ifdef LIBRETRO
#include "LibretroStateIO.h"

void MemoryManager::TransferState(StateIO &io, uint32 base, uint32 bytes)
{
  const auto fits = [base, bytes](uint32 first, uint32 count) {
    return first >= base && first - base < bytes && count && count <= bytes - (first - base);
  };
  if (!io.length(freeBlockVector, bytes, 12)) return;
  for (auto &block : freeBlockVector) {
    io.fields(block.startAddress, block.endAddress, block.numBytes);
    if (!fits(block.startAddress, block.numBytes) ||
        block.endAddress != block.startAddress + block.numBytes - 1) io.reject();
  }
  if (!io.length(allocatedBlockVector, bytes, 8)) return;
  for (auto &block : allocatedBlockVector) {
    io.fields(block.startAddress, block.numBytes);
    if (!fits(block.startAddress, block.numBytes)) io.reject();
  }
}

void NuonMemoryManager::TransferState(StateIO &io)
{
  mainBusMemoryManager.TransferState(io, MAIN_BUS_BASE, MAIN_BUS_SIZE);
  otherBusMemoryManager.TransferState(io, SYSTEM_BUS_BASE, SYSTEM_BUS_SIZE);
}
#endif
