// Differential test for the Arm64 JIT backend.
//
// Writes short runs of random NUON packets into main-bus RAM and executes each
// run twice from the same random machine state: once through the interpreter
// and once as a natively compiled block, both by way of the real dispatcher
// (MPE::FetchDecodeExecute). Any difference afterwards - in the 48 registers,
// in where execution ended up, or in the memory the run touched - is a bug in
// the backend, or now and then a place where the emitters and the interpreter
// disagree by design, which shows up on x86 too and is for a person to judge.
// The cycles spent waiting for external memory and the caches that decide them
// (MemoryWaits.h) are compared too: code and data are both in main-bus RAM.
//
// Covered: ALU, MUL and RCU instructions, memory instructions on main-bus RAM
// (loads, stores, pixel and bilinear addressing, push and pop), branches with
// their delay slots, and loads and stores of the control registers that are
// plain state. A second test (TestPackets) does the same for the code of one
// packet on its own (SuperBlock::CompilePacket): packets that blocks leave
// out, with most control registers, and packets in the delay slots of a
// branch taken before them. A third (TestTurns) runs whole turns of blocks and
// such packets mixed. Not covered: the control registers that start DMA, call
// the BIOS, reset the MPE or belong to the MPEG hardware.
//
// Runs that cannot be compiled natively are counted, with the reason, so the
// output also says what the backend lacks.
//
// Started by NUANCE_A64_DIFFTEST=<trials>[,<seed>] in the environment, from
// retro_load_game. tools/a64_difftest_host.c loads the core without a
// frontend so this can run from a shell.
#ifdef USE_A64_JIT

#include "basetypes.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <map>
#include <vector>
#include "DmaTiming.h"
#include "EmitMEM.h"
#include "ExecuteMEM.h"
#include "Handlers.h"
#include "InstructionCache.h"
#include "MachineScheduler.h"
#include "mpe.h"
#include "NativeCodeCache.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"
#include "SuperBlock.h"

extern NuonEnvironment nuonEnv;
extern NuancePrintHandler printHandlers[];
extern NativeEmitHandler emitHandlers[];
extern void (*a64MemoryTraceHook)(uint32 address, void *pointer);
#include "EngineLog.h"

namespace {

// Test code lives at kCodeBase. Data the code may touch lives in a window
// well away from it; a run that reaches anywhere else is not used.
constexpr uint32 kCodeBase = MAIN_BUS_BASE + 0x00400000U;
constexpr uint32 kCodeBytes = 512;
constexpr uint32 kDataBase = MAIN_BUS_BASE + 0x00500000U;
constexpr uint32 kDataBytes = 0x00020000U;
constexpr uint32 kDataMargin = 0x1000U;       // accesses near an address spill this far at most
constexpr uint32 kMaxPacketsPerRun = 4;
constexpr uint32 kTraceBytes = 256;           // saved around each traced pointer
constexpr uint32 kTraceBefore = 64;

// Packets left out: anything the decoders mark as never compilable. Control
// register access is let through only for registers that are plain state
// (see IsSafeControlRegisterAccess).
constexpr uint32 kRejectMask =
  PACKETINFO_NEVERCOMPILE | PACKETINFO_EXCEPTION | PACKETINFO_BREAKPOINT;

// NUANCE_A64_DIFFTEST_TAGS=1: the data tags can be read and written, as the player's own firmware does
bool g_tags = false;

constexpr uint32 kBranchMask = PACKETINFO_BRANCH_ALWAYS | PACKETINFO_BRANCH_CONDITIONAL | PACKETINFO_BRANCH_NOP;

struct Rng
{
  uint64 s;
  uint32 Next()
  {
    // xorshift64*
    s ^= s >> 12; s ^= s << 25; s ^= s >> 27;
    return (uint32)((s * 0x2545F4914F6CDD1DULL) >> 32);
  }
  uint32 Below(const uint32 n) { return Next() % n; }
  // Somewhere in the data window, word-aligned more often than not.
  uint32 DataAddress()
  {
    const uint32 offset = kDataMargin + Below(kDataBytes - 2 * kDataMargin);
    return kDataBase + (Below(4) ? (offset & ~3U) : offset);
  }
  // Register values: random, with edge cases and usable addresses over-represented.
  uint32 Value()
  {
    static const uint32 edges[] = { 0, 1, 2, 0xFFFFFFFFU, 0x80000000U, 0x7FFFFFFFU, 0x0000FFFFU, 0xFFFF0000U, 0x00008000U, 0x00010000U, 31, 32, 33 };
    if(g_tags && Below(10) == 0) return MPE_DTAGS_BASE + 4 * Below(MpeCache::MAX_TAGS);
    const uint32 pick = Below(10);
    if(pick == 0) return edges[Below(sizeof(edges)/sizeof(edges[0]))];
    if(pick == 1) return Below(64);
    if(pick == 2) return (uint32)(-(int32)Below(64));
    if(pick < 6)  return DataAddress();
    // Not the control registers: a load or store through a register that
    // happens to point there would reconfigure the machine under the test.
    const uint32 value = Next();
    return (value >= MPE_DTAGS_BASE && value < MAIN_BUS_BASE) ? DataAddress() : value;
  }
};

void Log(const char * const fmt, ...)
{
  char line[4096];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof(line), fmt, ap);
  va_end(ap);
  EngineLog(line);
}

// Everything about the MPE a run can change and the test compares or restores.
struct MachineState
{
  uint32 regs[48];
  uint32 pcexec;
  uint32 sp;
  uint32 xybase, uvbase, linpixctl, clutbase;
  uint32 dcachectl, icachectl, waits;
  MpeCache data, code;
};

void CopyCache(MpeCache &to, const MpeCache &from)
{
  to = from;
  to.SetLastWay(from.lastWay);
}

// What differs between two caches
std::string CacheDifference(const char * const name, const MpeCache &native, const MpeCache &interpreted)
{
  std::string diff;
  char buf[128];
  if(native.lastWay != interpreted.lastWay)
  {
    snprintf(buf, sizeof(buf), " %s last way native %u interp %u;", name, native.lastWay, interpreted.lastWay);
    diff += buf;
  }
  for(uint32 i = 0; i < MpeCache::MAX_TAGS; i++)
    if(native.tags[i] != interpreted.tags[i])
    {
      snprintf(buf, sizeof(buf), " %s tag %u native %X interp %X (%u ways, %u sets);", name, i, native.tags[i], interpreted.tags[i], native.ways, native.Sets());
      diff += buf;
      break;
    }
  return diff;
}

std::string WaitDifference(const MachineState &native, const MachineState &interpreted)
{
  std::string diff = CacheDifference("data cache", native.data, interpreted.data) + CacheDifference("code cache", native.code, interpreted.code);
  if(native.waits != interpreted.waits)
    diff += " waits native " + std::to_string(native.waits) + " interp " + std::to_string(interpreted.waits) + ";";
  return diff;
}

void RandomState(Rng &rng, MachineState &state)
{
  for(int i = 0; i < 32; i++)
  {
    state.regs[i] = rng.Value();
    // Any register can be a multiply's shift count, and a count field of 0x40
    // is the undefined left-shift-by-64 (see IsOutOfSpec).
    if((state.regs[i] & 0x7FU) == 0x40U)
      state.regs[i] ^= 1;
  }
  state.regs[32] = rng.Next() & CC_ALLFLAGS;     // cc
  state.regs[33] = rng.Value() & 0xFFFFU;        // rc0
  state.regs[34] = rng.Value() & 0xFFFFU;        // rc1
  // rx ry ru rv: 16.16 pixel coordinates, small so bilinear addresses stay in the window
  for(int i = 35; i < 39; i++)
    state.regs[i] = (rng.Below(32) << 16) | (rng.Next() & 0xFFFFU);
  state.regs[39] = rng.Value();                  // rz
  state.regs[40] = rng.Value();                  // rzi1
  state.regs[41] = rng.Value();                  // rzi2
  state.regs[42] = rng.Next();                   // xyctl
  state.regs[43] = rng.Next();                   // uvctl
  state.regs[44] = rng.Value();                  // xyrange
  state.regs[45] = rng.Value();                  // uvrange
  state.regs[46] = rng.Next() & 0x7FU;           // acshift
  if(state.regs[46] == 0x40U)
    state.regs[46] = 0x41U;
  state.regs[47] = rng.Next() & 0x3U;            // svshift

  state.pcexec = kCodeBase;
  // The stack is always in the MPE's own data RAM, whatever sp's upper bits say.
  state.sp = MPE_DTRAM_BASE + 0x00010000U + ((rng.Next() & 0xFFFFU) & ~15U);
  state.xybase = rng.DataAddress() & ~3U;
  state.uvbase = rng.DataAddress() & ~3U;
  state.clutbase = rng.DataAddress() & ~0x3FFU;
  state.linpixctl = rng.Next();

  // Caches of any shape that hold some of what the run will reach
  const bool bBios = rng.Below(3) == 0;
  state.dcachectl = bBios ? BIOS_DCACHECTL : rng.Next();
  state.icachectl = bBios ? BIOS_ICACHECTL : rng.Next();
  state.waits = 0;
  state.data = state.code = {};
  state.data.SetShape(state.dcachectl, MpeCache::MAX_TAGS);
  state.code.SetShape(state.icachectl, MpeCache::MAX_TAGS);
  for(int i = 0; i < 32; i++)
    if(state.regs[i] >= MAIN_BUS_BASE && rng.Below(3))
      state.data.Access(state.regs[i]);
  for(int i = rng.Below(8); i > 0; i--)
    state.code.Access(kCodeBase + rng.Below(kCodeBytes));
}

void ApplyState(MPE &mpe, const MachineState &state)
{
  memcpy(mpe.reg_union, state.regs, sizeof(state.regs));
  memcpy(mpe.tempreg_union, state.regs, sizeof(state.regs));
  mpe.pcexec = state.pcexec;
  mpe.sp = state.sp;
  mpe.xybase = state.xybase;
  mpe.uvbase = state.uvbase;
  mpe.clutbase = state.clutbase;
  mpe.linpixctl = state.linpixctl;
  mpe.dcachectl = state.dcachectl;
  mpe.icachectl = state.icachectl;
  CopyCache(mpe.dataCache, state.data);
  CopyCache(mpe.codeCache, state.code);
  mpe.waitCycles = 0;
  mpe.bCacheShapeChanged = false; // the caller has no compiled code from before
  // Left behind by the last bilinear address calculation and read by the
  // pixel loads and stores; an absolute-address pixel access sees whatever
  // was there, so make that the same thing for both executions.
  mpe.ba_reg_offset = 0;
  mpe.ba_control = state.linpixctl;
  mpe.ba_mipped_xoffset = 0;
  mpe.mpectl |= MPECTRL_MPEGO;
  mpe.intsrc = 0;
  mpe.excepsrc = 0;
  mpe.ecuSkipCounter = 0;
  mpe.interpretNextPacket = 0;
  mpe.pcfetchnext = 0;
  mpe.bInvalidateInstructionCaches = false;
  mpe.bInvalidateInterpreterCache = false;
  mpe.invalidateRegionStart = 0xFFFFFFFFU;
  mpe.invalidateRegionEnd = 0;
  mpe.interpreterInvalidateRegionStart = 0xFFFFFFFFU;
  mpe.interpreterInvalidateRegionEnd = 0;
}

void CaptureState(const MPE &mpe, MachineState &state)
{
  memcpy(state.regs, mpe.reg_union, sizeof(state.regs));
  state.pcexec = mpe.pcexec;
  state.sp = mpe.sp;
  state.xybase = mpe.xybase;
  state.uvbase = mpe.uvbase;
  state.clutbase = mpe.clutbase;
  state.linpixctl = mpe.linpixctl;
  state.dcachectl = mpe.dcachectl;
  state.icachectl = mpe.icachectl;
  state.waits = mpe.waitCycles;
  CopyCache(state.data, mpe.dataCache);
  CopyCache(state.code, mpe.codeCache);
}

// Memory the interpreter reached, recorded as it goes: where, and what was
// there before. Lets the test put memory back between the two executions and
// compare what each left behind.
struct TraceEntry
{
  uint8 *start;
  uint8 before[kTraceBytes];
  uint8 afterInterpreter[kTraceBytes];
};

std::vector<TraceEntry> g_trace;
bool g_traceOutsideWindow = false;

// Remembers what is around 'pointer' before the run changes it. Overlapping
// entries are fine: they are restored in reverse order, so the oldest image
// of any byte is the one that ends up back in memory.
void TracePointer(uint8 * const pointer)
{
  uint8 * const start = pointer - kTraceBefore;
  for(const TraceEntry &entry : g_trace)
  {
    if(entry.start == start)
      return;
  }
  g_trace.emplace_back();
  g_trace.back().start = start;
  memcpy(g_trace.back().before, start, kTraceBytes);
}

// Memory a run may touch: the data window, and the MPE's own data and
// instruction RAM, which is where the short absolute addressing forms point.
bool IsTestMemory(const uint32 address)
{
  if(address >= kDataBase + kDataMargin && address < kDataBase + kDataBytes - kDataMargin)
    return true;
  if(g_tags && address >= MPE_DTAGS_BASE && address < MPE_DTAGS_BASE + 4 * MpeCache::MAX_TAGS)
    return true;
  return address >= MPE_DTRAM_BASE + kDataMargin && address < MPE_DTAGS_BASE - kDataMargin;
}

void TraceHook(const uint32 address, void * const pointer)
{
  if(!pointer || !IsTestMemory(address))
  {
    g_traceOutsideWindow = true;
    return;
  }
  TracePointer((uint8 *)pointer);
}

// The absolute-address forms carry a host pointer worked out by the decoder,
// so the interpreter never asks where their memory is and the trace would
// miss them. These are the handlers that use that pointer.
bool UsesDecodedPointer(const uint32 handler)
{
  switch(handler)
  {
    case Handler_LoadByteAbsolute: case Handler_LoadWordAbsolute: case Handler_LoadScalarAbsolute:
    case Handler_LoadShortVectorAbsolute: case Handler_LoadVectorAbsolute:
    case Handler_LoadPixelAbsolute: case Handler_LoadPixelZAbsolute:
    case Handler_StoreScalarAbsolute: case Handler_StoreShortVectorAbsolute: case Handler_StoreVectorAbsolute:
    case Handler_StorePixelAbsolute: case Handler_StorePixelZAbsolute:
      return true;
    default:
      return false;
  }
}

// Pointers decoded into the packets of the run being built.
std::vector<uint8 *> g_runPointers;

void RestoreTracedMemory()
{
  for(size_t i = g_trace.size(); i > 0; i--)
    memcpy(g_trace[i-1].start, g_trace[i-1].before, kTraceBytes);
}

// One random packet: up to three instructions that do not end the packet,
// then one that does. Lengths and the end-of-packet bit follow the encoding
// (see MPE::GetPacketDelta): a first byte up to 0x3F is a 16-bit ALU
// instruction and always ends the packet; 0x88-0x8F is a 32-bit extension to
// the instruction after it; 0x90-0x9F starts a 32-bit instruction, which ends
// the packet if bit 4 of its third byte is set; anything else is 16 bits and
// ends the packet if its top bit is set. 0x80-0x83 are PAD, NOP and BREAKPOINT.
uint32 RandomPacketBytes(Rng &rng, uint8 * const packet, uint32 &numInstructions)
{
  const uint32 numLeading = (rng.Below(3) == 0) ? rng.Below(4) : 0;
  uint32 length = 0;
  numInstructions = numLeading + 1;

  for(uint32 n = 0; n <= numLeading; n++)
  {
    const bool bLast = (n == numLeading);
    uint8 * const p = packet + length;
    for(int i = 0; i < 8; i++)
      p[i] = (uint8)rng.Next();

    const uint32 kind = rng.Below(10);
    if(kind < 4)
    {
      // 16 bits
      if(bLast && rng.Below(2))
        p[0] &= 0x3F;                               // ALU
      else
      {
        p[0] = 0x40 | (p[0] & 0x3F);                // another unit
        if(bLast)
          p[0] |= 0x80;
        if(p[0] >= 0x80 && p[0] <= 0x9F)
          p[0] |= 0x20;                             // clear of the control codes and longer forms
      }
      length += 2;
    }
    else if(kind < 8)
    {
      p[0] = 0x90 | (p[0] & 0x0F);                  // 32 bits
      p[2] = bLast ? (p[2] | 0x10) : (p[2] & ~0x10);
      length += 4;
    }
    else if(kind < 9)
    {
      p[0] = 0x88 | (p[0] & 0x07);                  // 32-bit extension, then a 32-bit instruction
      p[4] = 0x90 | (p[4] & 0x0F);
      p[6] = bLast ? (p[6] | 0x10) : (p[6] & ~0x10);
      length += 8;
    }
    else
    {
      p[0] = 0x88 | (p[0] & 0x07);                  // 32-bit extension, then a 16-bit instruction
      if(bLast && rng.Below(2))
        p[4] &= 0x3F;
      else
      {
        p[4] = 0x40 | (p[4] & 0x3F);
        if(bLast)
          p[4] |= 0x80;
        if(p[4] >= 0x80 && p[4] <= 0x9F)
          p[4] |= 0x20;
      }
      length += 6;
    }
  }
  return length;
}

// Encodings the hardware documentation does not define, where the emitters
// and the interpreter each do something different and neither is wrong:
//  - a multiply whose shift field asks for a left shift by 64, which C++
//    leaves undefined in the interpreter and the emitters compute as zero;
//  - butt (butterfly) with r31 as destination, whose second result would land
//    in "r32", the condition codes.
bool IsOutOfSpec(const InstructionCacheEntry &entry, const uint32 slot)
{
  char text[512];
  (printHandlers[entry.handlers[slot]])(text, sizeof(text), (Nuance &)(entry.nuances[FIXED_FIELD(slot,0)]), false);
  if(strstr(text, ">>#-64"))
    return true;
  if(!strncmp(text, "butt ", 5))
  {
    const char * const lastComma = strrchr(text, ',');
    if(lastComma && !strncmp(lastComma, ", r31", 5))
      return true;
  }
  return false;
}

// The byte, word, scalar and vector forms of (xy)/(uv) addressing are only
// defined for an address aligned to what they access, under a pixel type with
// a whole number of bytes per pixel. Outside that the interpreter and the
// emitters each do something of their own (the interpreter shifts by a
// negative count, which C++ leaves undefined). Returns whether instruction
// 'slot' of the packet is such a case in the machine's current state.
bool IsUndefinedBilinearAccess(MPE &mpe, const InstructionCacheEntry &entry, const uint32 slot)
{
  uint32 size;
  bool bUV;
  switch(entry.handlers[slot])
  {
    case Handler_LoadByteBilinearUV:         size = 1;  bUV = true;  break;
    case Handler_LoadByteBilinearXY:         size = 1;  bUV = false; break;
    case Handler_LoadWordBilinearUV:         size = 2;  bUV = true;  break;
    case Handler_LoadWordBilinearXY:         size = 2;  bUV = false; break;
    case Handler_LoadScalarBilinearUV:
    case Handler_StoreScalarBilinearUV:      size = 4;  bUV = true;  break;
    case Handler_LoadScalarBilinearXY:
    case Handler_StoreScalarBilinearXY:      size = 4;  bUV = false; break;
    case Handler_LoadShortVectorBilinearUV:
    case Handler_StoreShortVectorBilinearUV: size = 8;  bUV = true;  break;
    case Handler_LoadShortVectorBilinearXY:
    case Handler_StoreShortVectorBilinearXY: size = 8;  bUV = false; break;
    case Handler_LoadVectorBilinearUV:
    case Handler_StoreVectorBilinearUV:      size = 16; bUV = true;  break;
    case Handler_LoadVectorBilinearXY:
    case Handler_StoreVectorBilinearXY:      size = 16; bUV = false; break;
    default: return false;
  }

  const uint32 control = bUV ? mpe.uvctl : mpe.xyctl;
  if(BilinearInfo_XYType(control) == 1)
    return true; // 4-bit pixels: less than a byte each
  const uint32 x = bUV ? mpe.ru : mpe.rx, y = bUV ? mpe.rv : mpe.ry;
  const uint32 address = ((bUV ? mpe.uvbase : mpe.xybase) & 0xFFFFFFFCU) + GetBilinearAddress((x & 0xFFFF0000U) | (y >> 16), control);
  return (address & (size - 1)) != 0;
}

// Control registers that are nothing but state the test already sets up and
// compares: the index, counter and shift registers of the register file, and
// the texture and palette base addresses. The rest start DMA, talk to the
// other processors, or change how the machine runs.
bool IsSafeControlRegister(const uint32 address)
{
  switch((address & 0x1FF0) >> 4)
  {
    case 0x04: // cc
    case 0x08: case 0x09: case 0x0A: // rz rzi1 rzi2
    case 0x1E: case 0x1F: // rc0 rc1
    case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: // rx ry xyrange xybase xyctl
    case 0x25: case 0x26: case 0x27: case 0x28: case 0x29: // ru rv uvrange uvbase uvctl
    case 0x2B: case 0x2C: case 0x2D: // clutbase svshift acshift
      return (address & 0xFFFFE000U) == MPE_CTRL_BASE;
    default:
      return false;
  }
}

// Whether every control-register access in the packet is to such a register.
bool IsSafeControlRegisterAccess(const InstructionCacheEntry &entry)
{
  if(!(entry.packetInfo & PACKETINFO_MEMORY_IO))
    return true;
  bool bFound = false;
  for(uint32 i = 0; i < entry.nuanceCount; i++)
  {
    const size_t * const fields = &entry.nuances[FIXED_FIELD(i,0)];
    switch(entry.handlers[i])
    {
      case Handler_LoadScalarControlRegisterAbsolute:
        if(!IsSafeControlRegister((uint32)fields[FIELD_MEM_FROM])) return false;
        bFound = true;
        break;
      case Handler_StoreScalarControlRegisterImmediate:
        // A constant written to cc with either coprocessor flag set: the
        // write leaves those two bits as they were, and constant propagation
        // no longer knows them. Not something a program does.
        if(((((uint32)fields[FIELD_MEM_TO]) & 0x1FF0) >> 4) == 0x04 && (fields[FIELD_MEM_FROM] & (CC_COPROCESSOR0 | CC_COPROCESSOR1)))
          return false;
        // fall through
      case Handler_StoreScalarControlRegisterAbsolute:
        if(!IsSafeControlRegister((uint32)fields[FIELD_MEM_TO])) return false;
        bFound = true;
        break;
      case Handler_LoadVectorControlRegisterAbsolute:
      case Handler_StoreVectorControlRegisterAbsolute:
        return false;
      default:
        break;
    }
  }
  // Flagged as control-register access but by none of the handlers above:
  // something this function does not know about, so leave it out.
  return bFound;
}

bool DecodeAt(MPE &mpe, uint8 * const mem, const uint32 address, InstructionCacheEntry &entry, const uint32 options)
{
  entry.pcexec = address;
  mpe.DecompressPacket(mem + (address - kCodeBase), entry, options);
  return entry.pcroute > address;
}

std::string Disassemble(MPE &mpe, uint8 * const mem, const uint32 start, const uint32 end)
{
  std::string text;
  uint32 pc = start;
  while(pc < end)
  {
    InstructionCacheEntry entry;
    if(!DecodeAt(mpe, mem, pc, entry, DECOMPRESS_OPTIONS_SCHEDULE_ECU_LAST))
      break;
    text += "{";
    for(uint32 i = 0; i < entry.nuanceCount; i++)
    {
      char buf[512];
      (printHandlers[entry.handlers[i]])(buf, sizeof(buf), (Nuance &)(entry.nuances[FIXED_FIELD(i,0)]), false);
      for(char *c = buf; *c; c++) if(*c == '\n' || *c == '\r' || *c == '\t') *c = ' ';
      if(i) text += " ; ";
      text += buf;
    }
    text += "} ";
    pc = entry.pcroute;
  }
  return text;
}

const char * const kRegNames[48] = {
  "r0","r1","r2","r3","r4","r5","r6","r7","r8","r9","r10","r11","r12","r13","r14","r15",
  "r16","r17","r18","r19","r20","r21","r22","r23","r24","r25","r26","r27","r28","r29","r30","r31",
  "cc","rc0","rc1","rx","ry","ru","rv","rz","rzi1","rzi2","xyctl","uvctl","xyrange","uvrange","acshift","svshift" };

// For TestPackets: whether the packet's accesses to control registers, if any, are to ones whose
// whole effect is in the state it compares. Unlike IsSafeControlRegisterAccess, most of them are.
bool IsTestableControlRegisterAccess(const InstructionCacheEntry &entry)
{
  bool bFound = false;
  for(uint32 i = 0; i < entry.nuanceCount; i++)
  {
    const size_t * const fields = &entry.nuances[FIXED_FIELD(i,0)];
    bool bLoad = false;
    switch(entry.handlers[i])
    {
      case Handler_LoadScalarControlRegisterAbsolute:
      case Handler_LoadVectorControlRegisterAbsolute:
        bLoad = true;
        break;
      case Handler_StoreScalarControlRegisterAbsolute:
      case Handler_StoreScalarControlRegisterImmediate:
      case Handler_StoreVectorControlRegisterAbsolute:
        break;
      default:
        continue;
    }
    bFound = true;
    const uint32 offset = (uint32)fields[bLoad ? FIELD_MEM_FROM : FIELD_MEM_TO] - MPE_CTRL_BASE;
    const uint32 reg = offset >> 4;
    if(reg == 0x00 || reg == 0x51 || reg == 0x61 || reg == 0xFF) // mpectl odmacptr mdmacptr configa
    {
      if(!bLoad)
        return false;
    }
    else if(!((reg >= 0x01 && reg <= 0x13) || (reg >= 0x1E && reg <= 0x50) || reg == 0x60 || (reg >= 0x7E && reg <= 0x81) || (reg >= 0x110 && reg <= 0x113)))
      return false;
  }
  return bFound || !(entry.packetInfo & PACKETINFO_MEMORY_IO);
}

// A packet that does nothing, found by A64_DiffTest. Blocks leave these out of their code, but
// fetching them may take time. One packet in ten is one, from a generator of its own.
uint8 g_nop[2];
Rng g_nopRng;

// Tries to place one acceptable packet at 'cursor'. Returns its length, or 0.
// For TestPackets: bPacketTest, and a 32-bit instruction that is to be in it.
uint32 PlacePacket(Rng &rng, MPE &mpe, uint8 * const mem, const uint32 cursor, const bool bAllowBranch, uint32 &packetInfo, const bool bPacketTest = false, const uint8 * const wanted = nullptr)
{
  if(!wanted && g_nop[0] && g_nopRng.Below(10) == 0)
  {
    memcpy(mem + (cursor - kCodeBase), g_nop, sizeof(g_nop));
    packetInfo = PACKETINFO_NOP;
    return sizeof(g_nop);
  }
  for(int attempt = 0; attempt < 2000; attempt++)
  {
    uint32 numInstructions = 0, length = 0;
    uint8 * const packet = mem + (cursor - kCodeBase);
    if(wanted)
    {
      memcpy(packet, wanted, 4);
      length = 4;
      packet[2] |= 0x10; // the whole packet, or the first of several
      if(rng.Below(4))
        packet[2] &= ~0x10;
    }
    if(!wanted || !(packet[2] & 0x10))
      length += RandomPacketBytes(rng, packet + length, numInstructions);
    numInstructions += (wanted != nullptr);
    InstructionCacheEntry entry;
    // Absolute addresses are resolved to host pointers while decoding, so the
    // trace sees them here: a packet naming memory outside the test's is out.
    g_traceOutsideWindow = false;
    a64MemoryTraceHook = TraceHook;
    const bool bDecoded = DecodeAt(mpe, mem, cursor, entry, DECOMPRESS_OPTIONS_SCHEDULE_ECU_LAST | DECOMPRESS_OPTIONS_SCHEDULE_MEM_FIRST);
    a64MemoryTraceHook = nullptr;
    if(!bDecoded || g_traceOutsideWindow)
      continue;

    // One instruction per execution unit: a packet with two for the same unit
    // is not a packet the hardware accepts, and the decoder keeps the flags of
    // both but the operation of only one. Such packets decode to fewer
    // operations than they have instructions, as do ones with a no-op in them.
    bool bAccept = !(entry.packetInfo & (bPacketTest ? (kRejectMask & ~PACKETINFO_NEVERCOMPILE) : kRejectMask)) && entry.pcroute == cursor + length
      && entry.nuanceCount == numInstructions && (bPacketTest ? IsTestableControlRegisterAccess(entry) : IsSafeControlRegisterAccess(entry));
    // And no two instructions writing the same register or flag: which of the
    // two results survives is not defined.
    for(uint32 i = 0; i < entry.nuanceCount && bAccept; i++)
    {
      for(uint32 j = i + 1; j < entry.nuanceCount && bAccept; j++)
      {
        if((entry.scalarOutputDependencies[i] & entry.scalarOutputDependencies[j]) ||
           (entry.miscOutputDependencies[i] & entry.miscOutputDependencies[j]))
          bAccept = false;
      }
    }
    // Vector operands name a register that is a multiple of four. The decoder
    // works out dependencies as if the low two bits were not there, while the
    // interpreter and the emitters both use them, so a misaligned one makes
    // the two disagree about which registers an instruction touches. A field
    // counts as such an operand when it is not a multiple of four and the
    // instruction declares at least three registers of the group it falls in.
    // (A scalar that happens to sit inside another operand's vector is turned
    // down with it; there are plenty of others.)
    for(uint32 i = 0; i < entry.nuanceCount && bAccept; i++)
    {
      const uint32 declared = entry.scalarInputDependencies[i] | entry.scalarOutputDependencies[i];
      for(uint32 field = 1; field < FIELDS_PER_NUANCE && bAccept; field++)
      {
        const size_t value = entry.nuances[FIXED_FIELD(i,field)];
        if(value < 32 && (value & 3) && ((declared >> (value & 0x1C)) & 0x7) == 0x7)
          bAccept = false;
      }
    }
    if(bAccept && (entry.packetInfo & (kBranchMask | PACKETINFO_ECU)) && !bAllowBranch)
      bAccept = false;
    // A slot the decoder claimed but did not fill reads as an ECU NOP: not a
    // real instruction, so not worth a trial.
    for(uint32 i = 0; i < entry.nuanceCount && bAccept; i++)
      bAccept = (entry.handlers[i] != Handler_ECU_NOP) && !IsOutOfSpec(entry, i);

    // An absolute form must point into the MPE's data or instruction RAM. An
    // encoding the decoder gave no pointer at all would crash the interpreter.
    uint8 *pointers[MAX_INSTRUCTIONS_PER_PACKET];
    uint32 numPointers = 0;
    for(uint32 i = 0; i < entry.nuanceCount && bAccept; i++)
    {
      if(!UsesDecodedPointer(entry.handlers[i]))
        continue;
      uint8 * const pointer = (uint8 *)entry.nuances[FIXED_FIELD(i,FIELD_MEM_POINTER)];
      // (From the very start of data RAM: the short forms reach only its first 2K.)
      const uint8 * const lo = &mpe.dtrom[MPE_DTRAM_BASE & MPE_VALID_MEMORY_MASK];
      const uint8 * const hi = &mpe.dtrom[(MPE_DTAGS_BASE - kDataMargin) & MPE_VALID_MEMORY_MASK];
      if(pointer < lo || pointer >= hi)
        bAccept = false;
      else
        pointers[numPointers++] = pointer;
    }

    if(bAccept)
    {
      for(uint32 i = 0; i < numPointers; i++)
        g_runPointers.push_back(pointers[i]);
      packetInfo = entry.packetInfo;
      return length;
    }
  }
  return 0;
}

const char * const kControlNames[] = { "mpectl","excepsrc","excepclr","excephalten","pcfetch","pcroute","pcexec","intvec1","intvec2","intsrc","intclr",
  "intctl","inten1","inten1set","inten1clr","inten2sel","xybase","uvbase","linpixctl","clutbase","sp","dabreak","odmactl","odmacptr","mdmactl","mdmacptr",
  "comminfo","commctl","commxmit0","commxmit1","commxmit2","commxmit3","commrecv0","commrecv1","commrecv2","commrecv3","configa","configb","dcachectl",
  "icachectl","vdmactla","vdmactlb","vdmaptra","vdmaptrb" };
constexpr uint32 kNumControl = sizeof(kControlNames) / sizeof(kControlNames[0]);

// The whole MPE, control registers and pending branch included, and what it asks of the scheduler
struct FullState
{
  MachineState machine;
  uint32 control[kNumControl];
  uint32 ecuSkipCounter, pcfetchnext, commRequests, cycles;
  bool pcfetchWritten;
};

void ApplyFullState(MPE &mpe, const FullState &s)
{
  ApplyState(mpe, s.machine);
  memcpy(&mpe.mpectl, s.control, sizeof(s.control));
  mpe.ecuSkipCounter = s.ecuSkipCounter;
  mpe.pcfetchnext = s.pcfetchnext;
  mpe.pcfetchWritten = s.pcfetchWritten;
  nuonEnv.pendingCommRequests = 0;
}

void CaptureFullState(const MPE &mpe, FullState &s)
{
  CaptureState(mpe, s.machine);
  memcpy(s.control, &mpe.mpectl, sizeof(s.control));
  s.ecuSkipCounter = mpe.ecuSkipCounter;
  s.pcfetchnext = mpe.pcfetchnext;
  s.pcfetchWritten = mpe.pcfetchWritten;
  s.commRequests = nuonEnv.pendingCommRequests;
  s.cycles = (uint32)mpe.cycleCounter;
}

// A random state, left in the MPE. 'control': the registers that are not made random (configa and the like).
void RandomFullState(Rng &rng, MPE &mpe, const uint32 * const control)
{
  FullState s;
  RandomState(rng, s.machine);
  memcpy(s.control, control, sizeof(s.control));
  s.ecuSkipCounter = s.pcfetchnext = 0;
  s.pcfetchWritten = false;
  ApplyFullState(mpe, s); // the fields by name
  mpe.mpectl |= MPECTRL_MPEGO;
  mpe.excepsrc = rng.Next() & rng.Next() & 0x1FFFU;
  mpe.excephalten = rng.Below(6) ? 0 : (rng.Next() & 0x1FFFU & ~mpe.excepsrc);
  mpe.intvec1 = rng.Value() & ~1U;
  mpe.intvec2 = rng.Value() & ~1U;
  mpe.intsrc = rng.Next() & rng.Next();
  mpe.intctl = rng.Next() & 0xAAU;
  mpe.inten1 = rng.Next() & ~((1U << 2) | (3U << 10) | (3U << 14));
  mpe.inten2sel = rng.Below(32);
  mpe.xybase = s.machine.xybase;
  mpe.uvbase = s.machine.uvbase;
  mpe.clutbase = s.machine.clutbase;
  mpe.linpixctl = s.machine.linpixctl & ((1U << 28) | (0xFU << 20));
  mpe.sp = s.machine.sp;
  mpe.pcexec = kCodeBase;
  mpe.pcfetch = rng.Value() & ~1U;
  mpe.dabreak = rng.Next();
  mpe.odmactl = rng.Next() & 0x60U;
  mpe.mdmactl = rng.Next();
  mpe.comminfo = rng.Next();
  mpe.commctl = rng.Next();
  for(int i = 0; i < 4; i++)
  {
    mpe.commxmit[i] = rng.Value();
    mpe.commrecv[i] = rng.Value();
  }
  mpe.dcachectl = s.machine.dcachectl; // not those of 'control'
  mpe.icachectl = s.machine.icachectl;
}

// What differs between two states, and between the memory the interpreter left and what is there now
std::string FullDifference(const FullState &initial, const FullState &native, const FullState &interpreted)
{
  std::string diff;
  char buf[160];
  const auto compare = [&](const char * const what, const uint32 was, const uint32 n, const uint32 i, const uint32 mask = 0xFFFFFFFFU)
  {
    if((n ^ i) & mask)
    {
      snprintf(buf, sizeof(buf), " %s native %08X interp %08X (was %08X);", what, n, i, was);
      diff += buf;
    }
  };
  for(int i = 0; i < 48; i++)
    compare(kRegNames[i], initial.machine.regs[i], native.machine.regs[i], interpreted.machine.regs[i], (i == 32) ? 0x7FFU : 0xFFFFFFFFU);
  for(uint32 i = 0; i < kNumControl; i++)
    compare(kControlNames[i], initial.control[i], native.control[i], interpreted.control[i]);
  compare("ecuSkipCounter", initial.ecuSkipCounter, native.ecuSkipCounter, interpreted.ecuSkipCounter);
  if(interpreted.ecuSkipCounter) // without a branch pending nothing reads it
    compare("pcfetchnext", initial.pcfetchnext, native.pcfetchnext, interpreted.pcfetchnext);
  compare("pcfetchWritten", initial.pcfetchWritten, native.pcfetchWritten, interpreted.pcfetchWritten);
  compare("comm requests", 0, native.commRequests, interpreted.commRequests);
  diff += WaitDifference(native.machine, interpreted.machine);
  for(const TraceEntry &traced : g_trace)
    if(memcmp(traced.start, traced.afterInterpreter, kTraceBytes))
    {
      uint32 first = 0;
      while(traced.start[first] == traced.afterInterpreter[first]) first++;
      snprintf(buf, sizeof(buf), " memory %+d bytes from a traced address: native %02X interp %02X (was %02X);", (int)first - (int)kTraceBefore,
        traced.start[first], traced.afterInterpreter[first], traced.before[first]);
      diff += buf;
      break;
    }
  return diff;
}

// Whether the packet, in the MPE's present state, does something that the instruction set leaves undefined
bool IsUndefinedNow(MPE &mpe, const InstructionCacheEntry &entry)
{
  for(uint32 i = 0; i < entry.nuanceCount; i++)
  {
    const Nuance &nuance = (Nuance &)(entry.nuances[FIXED_FIELD(i,0)]);
    const uint32 handler = entry.handlers[i];
    if(IsUndefinedBilinearAccess(mpe, entry, i))
      return true;
    if((handler == Handler_MULScalarShiftScalar || handler == Handler_MULImmediateShiftScalar) && (mpe.reg_union[nuance.fields[FIELD_MUL_INFO]] & 0x7FU) == 0x40U)
      return true;
    if((handler == Handler_MULScalarShiftAcshift || handler == Handler_MULImmediateShiftAcshift) && (mpe.acshift & 0x7FU) == 0x40U)
      return true;
    if(handler == Handler_StoreScalarControlRegisterAbsolute && ((((uint32)nuance.fields[FIELD_MEM_TO]) & 0x1FF0) >> 4) == 0x04 &&
       (mpe.reg_union[nuance.fields[FIELD_MEM_FROM]] & (CC_COPROCESSOR0 | CC_COPROCESSOR1)))
      return true; // see the first test: constant propagation
  }
  return false;
}

// The vector forms of control-register access, which programs use for the communication bus, are rare among random
// words: find some, as many of commxmit and commrecv ([1]) as of all others ([0])
struct Word { uint8 bytes[4]; };
void FindVectorWords(Rng &rng, MPE &mpe, uint8 * const mem, std::vector<Word> (&vectors)[2])
{
  nuonEnv.compilerOptions.bArm64NativeCode = true;
  for(unsigned n = 0; n < 4000000 && (vectors[0].size() < 64 || vectors[1].size() < 64); n++)
  {
    const uint32 random = rng.Next();
    const Word word = { { (uint8)(0x90 | (random & 0x0F)), (uint8)(random >> 8), (uint8)((random >> 16) | 0x10), (uint8)(random >> 24) } };
    memcpy(mem, word.bytes, 4);
    InstructionCacheEntry entry;
    if(!DecodeAt(mpe, mem, kCodeBase, entry, DECOMPRESS_OPTIONS_SCHEDULE_ECU_LAST) || entry.nuanceCount != 1 || !IsTestableControlRegisterAccess(entry))
      continue;
    const bool bLoad = entry.handlers[0] == Handler_LoadVectorControlRegisterAbsolute;
    if(!bLoad && entry.handlers[0] != Handler_StoreVectorControlRegisterAbsolute)
      continue;
    const uint32 offset = (uint32)entry.nuances[FIXED_FIELD(0,bLoad ? FIELD_MEM_FROM : FIELD_MEM_TO)] - MPE_CTRL_BASE;
    std::vector<Word> &found = vectors[offset == 0x800 || offset == 0x810];
    if(found.size() < 64)
      found.push_back(word);
  }
}

// A cache entry as after a decode by FetchDecodeExecute, interpreted often enough for code of its own
InstructionCacheEntry &PutInCache(MPE &mpe, const uint32 address)
{
  bool bValid;
  InstructionCacheEntry &cached = *mpe.instructionCache->FindInstructionCacheEntry(address, bValid);
  cached.pcexec = address;
  mpe.DecodeMappedPacket(cached, DECOMPRESS_OPTIONS_SCHEDULE_ECU_LAST);
  cached.frequencyCount = 1;
  cached.a64Packet = nullptr;
  cached.a64PacketRuns = COMPILE_THRESHOLD;
  mpe.instructionCache->SetEntryValid(address);
  return cached;
}

// One packet from a random state of the whole MPE: interpreted, run by its own code from FetchDecodeExecute, and
// again from RunCompiledTurn.
void TestPackets(MPE &mpe, uint8 * const mem, const unsigned trials, const unsigned seed)
{
  uint32 savedControl[kNumControl];
  memcpy(savedControl, &mpe.mpectl, sizeof(savedControl));
  Rng rng = { 0x3C6EF372FE94F82BULL ^ ((uint64)seed << 3) ^ 1 };
  enum { Control, Vector, Branch, Other, NumKinds };
  static const char * const kKindNames[NumKinds] = { "control register", "control vector", "branch", "other" };
  std::vector<Word> vectors[2];
  FindVectorWords(rng, mpe, mem, vectors);
  unsigned numCompared[NumKinds][2] = {}, numMismatched[NumKinds] = {}, numNotCompiled[NumKinds] = {}, numOutside = 0, numUndefined = 0, numRefused = 0, numLogged = 0;
  std::map<std::string, unsigned> notCompiled, mismatched;
  std::map<uint32, unsigned> registers;
  for(unsigned trial = 0; trial < trials; trial++)
  {
    nuonEnv.compilerOptions.bArm64NativeCode = true;
    g_runPointers.clear();
    const uint32 pick = rng.Below(8);
    uint32 kind = pick < 3 ? Control : pick < 5 ? Vector : pick < 6 ? Branch : Other;
    const std::vector<Word> &words = vectors[rng.Below(2)];
    if(kind == Vector && words.empty())
      kind = Control;
    uint32 info = 0, length = 0;
    for(int attempt = 0; attempt < 400 && !length; attempt++)
    {
      g_runPointers.clear();
      length = PlacePacket(rng, mpe, mem, kCodeBase, true, info, true, kind == Vector ? words[rng.Below((uint32)words.size())].bytes : nullptr);
      if(length && kind != Vector && kind != ((info & PACKETINFO_MEMORY_IO) ? Control : (info & kBranchMask) ? Branch : Other))
        length = 0;
    }
    if(!length)
      continue;

    RandomFullState(rng, mpe, savedControl);
    // Blocks take in what can be compiled, so such a packet has code of its own for the delay slots only
    mpe.ecuSkipCounter = (info & PACKETINFO_NEVERCOMPILE) ? rng.Below(3) : 1 + rng.Below(2);
    mpe.pcfetchnext = kCodeBase + 0x100U + 2*rng.Below(64);
    // No interrupt to begin with: the packet would not run
    if(!mpe.ecuSkipCounter)
      mpe.intctl |= 1U << 5;

    const std::string code = Disassemble(mpe, mem, kCodeBase, kCodeBase + length);
    const std::string name = code.substr(1, code.find_first_of(" }", 1) - 1);
    // One access through a register in three goes to a control register, which its code leaves to the interpreter
    const size_t open = code.find("(r");
    if((info & PACKETINFO_MEMORY_INDIRECT) && open != std::string::npos && (code.find("ld_s ") != std::string::npos || code.find("st_s ") != std::string::npos) && rng.Below(3) == 0)
    {
      static const uint32 targets[] = { 0x08, 0x09, 0x0B, 0x0D, 0x0F, 0x10, 0x1E, 0x20, 0x23, 0x2A, 0x2B, 0x2E, 0x50, 0x60, 0x7E, 0x7F, 0x80, 0x81 };
      mpe.reg_union[atoi(code.c_str() + open + 2)] = MPE_CTRL_BASE + (targets[rng.Below(sizeof(targets) / sizeof(targets[0]))] << 4);
    }
    FullState initial;
    CaptureFullState(mpe, initial);

    // --- Interpreter
    nuonEnv.compilerOptions.bArm64NativeCode = false;
    mpe.nativeCodeCache.Flush();
    mpe.instructionCache->Invalidate();
    ApplyFullState(mpe, initial);
    InstructionCacheEntry entry;
    DecodeAt(mpe, mem, kCodeBase, entry, DECOMPRESS_OPTIONS_SCHEDULE_ECU_LAST);
    const bool bUndefined = IsUndefinedNow(mpe, entry);
    g_trace.clear();
    g_traceOutsideWindow = false;
    for(uint8 * const pointer : g_runPointers)
      TracePointer(pointer);
    TracePointer(&mpe.dtrom[(initial.machine.sp - 128) & MPE_VALID_MEMORY_MASK]);
    TracePointer(&mpe.dtrom[(initial.machine.sp + 64) & MPE_VALID_MEMORY_MASK]);
    a64MemoryTraceHook = TraceHook;
    mpe.FetchDecodeExecute();
    a64MemoryTraceHook = nullptr;
    FullState interpreted;
    CaptureFullState(mpe, interpreted);
    for(TraceEntry &traced : g_trace)
      memcpy(traced.afterInterpreter, traced.start, kTraceBytes);
    RestoreTracedMemory();
    if(g_traceOutsideWindow)
    {
      numOutside++;
      continue;
    }

    // --- Its own code, compiled at once: a cache entry that has been interpreted often enough
    nuonEnv.compilerOptions.bArm64NativeCode = true;
    mpe.nativeCodeCache.Flush();
    mpe.instructionCache->Invalidate();
    InstructionCacheEntry &cached = PutInCache(mpe, kCodeBase);

    for(int pass = 0; pass < 2; pass++)
    {
      ApplyFullState(mpe, initial);
      if(pass == 0)
      {
        static const bool bTrace = getenv("NUANCE_A64_DIFFTEST_TRACE") != nullptr;
        if(bTrace)
          fprintf(stderr, "packet %u: %s\n", trial, code.c_str());
        mpe.FetchDecodeExecute();
        if(!cached.a64Packet)
        {
          numNotCompiled[kind]++;
          notCompiled[name]++;
          RestoreTracedMemory();
          break;
        }
        if(kind == Control || kind == Vector)
          for(uint32 i = 0; i < entry.nuanceCount; i++)
            switch(entry.handlers[i])
            {
              case Handler_LoadScalarControlRegisterAbsolute: case Handler_LoadVectorControlRegisterAbsolute:
                registers[(uint32)entry.nuances[FIXED_FIELD(i,FIELD_MEM_FROM)] - MPE_CTRL_BASE]++;
                break;
              case Handler_StoreScalarControlRegisterAbsolute: case Handler_StoreScalarControlRegisterImmediate: case Handler_StoreVectorControlRegisterAbsolute:
                registers[((uint32)entry.nuances[FIXED_FIELD(i,FIELD_MEM_TO)] - MPE_CTRL_BASE) | 0x10000U]++;
                break;
            }
      }
      else if(mpe.RunCompiledTurn() == MPE::CompiledTurn::None)
      {
        numRefused++;
        break;
      }
      FullState native;
      CaptureFullState(mpe, native);
      std::string diff = FullDifference(initial, native, interpreted);
      if(native.cycles != interpreted.cycles)
        diff += " packets native " + std::to_string(native.cycles) + " interp " + std::to_string(interpreted.cycles) + ";";
      RestoreTracedMemory();
      if(bUndefined && !diff.empty())
      {
        numUndefined++;
        break;
      }
      numCompared[kind][pass]++;
      if(diff.empty())
        continue;
      numMismatched[kind]++;
      if(numLogged < 60 && ++mismatched[name] <= 3)
      {
        numLogged++;
        Log("Arm64 JIT difftest: MISMATCH packet %u (%s, branch pending %u): %s->%s", trial, pass ? "RunCompiledTurn" : "FetchDecodeExecute", initial.ecuSkipCounter, code.c_str(), diff.c_str());
      }
    }
  }

  std::string tally;
  for(const auto &packet : notCompiled)
    tally += " " + packet.first + " (" + std::to_string(packet.second) + ")";
  for(int k = 0; k < NumKinds; k++)
    Log("Arm64 JIT difftest: single packets, %-16s: %u compared from FetchDecodeExecute, %u from RunCompiledTurn, %u mismatched, %u without code of their own",
      kKindNames[k], numCompared[k][0], numCompared[k][1], numMismatched[k], numNotCompiled[k]);
  Log("Arm64 JIT difftest: single packets: %u trials, %u reached outside the test's memory, %u differed only where the result is undefined, %u refused by RunCompiledTurn%s%s",
    trials, numOutside, numUndefined, numRefused, tally.empty() ? "" : "; without code, by first instruction:", tally.c_str());
  tally.clear();
  for(const auto &access : registers)
  {
    char buf[48];
    snprintf(buf, sizeof(buf), " %s%X:%u", (access.first & 0x10000U) ? "w" : "r", access.first & 0xFFFFU, access.second);
    tally += buf;
  }
  Log("Arm64 JIT difftest: single packets, control registers read (r) and written (w):%s", tally.c_str());
  memcpy(&mpe.mpectl, savedControl, sizeof(savedControl));
}

// Whether the packet reaches a control register through a register. Blocks leave such a packet to the interpreter, and
// what a program does with a random one (start a DMA from anywhere) is not for a test. TestPackets has them one by one.
// Not so a read of the status of a DMA, which blocks do themselves.
bool IsDmaControl(const uint32 address) { return address == MPE_CTRL_BASE + 0x500 || address == MPE_CTRL_BASE + 0x600; }

bool ReachesControlRegisters(const MPE &mpe, const InstructionCacheEntry &entry)
{
  for(uint32 i = 0; i < entry.nuanceCount; i++)
  {
    bool bLoad = false;
    switch(entry.handlers[i])
    {
      case Handler_LoadScalarLinear: case Handler_LoadByteLinear: case Handler_LoadWordLinear:
      case Handler_LoadShortVectorLinear: case Handler_LoadVectorLinear: case Handler_LoadPixelLinear: case Handler_LoadPixelZLinear:
        bLoad = true;
        break;
      case Handler_StoreScalarLinear: case Handler_StoreShortVectorLinear: case Handler_StoreVectorLinear:
      case Handler_StorePixelLinear: case Handler_StorePixelZLinear:
        break;
      default:
        continue;
    }
    const uint32 address = mpe.reg_union[entry.nuances[FIXED_FIELD(i,bLoad ? FIELD_MEM_FROM : FIELD_MEM_TO)]];
    if(entry.handlers[i] == Handler_LoadScalarLinear && IsDmaControl(address))
      continue;
    if(address >= MPE_ITAGS_BASE && address < MPE_RESV_BASE) // as the stores see it
      return true;
  }
  return false;
}

// Whether the packet reads the status of a DMA that is on its way
bool ReadsDmaInProgress(const MPE &mpe, const InstructionCacheEntry &entry)
{
  for(uint32 i = 0; i < entry.nuanceCount; i++)
  {
    const size_t from = entry.nuances[FIXED_FIELD(i,FIELD_MEM_FROM)];
    const uint32 address = entry.handlers[i] == Handler_LoadScalarControlRegisterAbsolute ? (uint32)from :
                           entry.handlers[i] == Handler_LoadScalarLinear ? mpe.reg_union[from] : 0;
    if(IsDmaControl(address) && DmaStatus(mpe, address == MPE_CTRL_BASE + 0x600 ? DmaBus::Main : DmaBus::Other))
      return true;
  }
  return false;
}

// Turns of RunCompiledTurn through programs of random packets, blocks and packets with code of their own mixed, with
// branches back into the program: a turn of n packets against n turns of the interpreter. A packet that acts on more
// than its MPE may only be the first of its turn: the others would see it too early.
void TestTurns(MPE &mpe, uint8 * const mem, const uint8 (&halt)[2], const unsigned trials, const unsigned seed)
{
  uint32 savedControl[kNumControl];
  memcpy(savedControl, &mpe.mpectl, sizeof(savedControl));
  const unsigned savedChain = a64ChainPackets;
  const bool bSavedSample = a64PerfSampleInterpreted;
  unsigned numLinked = 0; // turns in which a block went on to another by itself
  uint32 numEffects = 0; // packets that act on more than their MPE: each begins its turn
  Rng rng = { 0x510E527FADE682D1ULL ^ ((uint64)seed << 5) ^ 1 };
  std::vector<Word> vectors[2];
  FindVectorWords(rng, mpe, mem, vectors);
  constexpr uint32 kMaxSteps = 96;
  unsigned numTurns = 0, numMismatched = 0, numOutside = 0, numUndefined = 0, numNone = 0, numLogged = 0, longest = 0, numTaken = 0;
  unsigned byLength[6] = {}, byKinds[3] = {};
  unsigned long long totalWaits = 0;
  // Two DMAs on each bus that end in the course of the turn, for the programs that look (a generator of their own)
  Rng dmaRng = { 0x1F83D9ABFB41BD6BULL ^ ((uint64)seed << 5) ^ 1 };
  unsigned numDmaReads = 0;
  for(unsigned trial = 0; trial < trials; trial++)
  {
    nuonEnv.compilerOptions.bArm64NativeCode = true;
    g_runPointers.clear();
    uint32 pcs[32], infos[32], count = 0, cursor = kCodeBase;
    const uint32 wanted = 3 + rng.Below(10);
    uint32 slots = 0; // packets that must be there for the delayed branch before them
    int branchTries = 0; // one packet in three is to be a branch to another packet, if one turns up soon enough
    for(int attempt = 0; attempt < 6000 && (count < wanted || slots) && count < 30 && cursor < kCodeBase + kCodeBytes - 32; attempt++)
    {
      const size_t pointersBefore = g_runPointers.size();
      const uint32 pick = rng.Below(10);
      const std::vector<Word> &words = vectors[rng.Below(2)];
      uint32 info = 0;
      const bool bVector = pick == 0 && !words.empty();
      const uint32 length = PlacePacket(rng, mpe, mem, cursor, count < wanted, info, true, bVector ? words[rng.Below((uint32)words.size())].bytes : nullptr);
      if(branchTries && --branchTries && !(length && (info & kBranchMask)))
      {
        g_runPointers.resize(pointersBefore);
        continue;
      }
      bool bKeep = length != 0 && ((info & kBranchMask) || pick < 2 || pick > 4 || (info & PACKETINFO_MEMORY_IO)); // three in ten: a control register
      if(bKeep && (info & kBranchMask))
      {
        // Mostly branches to a packet of the program: others end the trial
        InstructionCacheEntry entry;
        DecodeAt(mpe, mem, cursor, entry, DECOMPRESS_OPTIONS_SCHEDULE_ECU_LAST);
        const uint32 target = (uint32)entry.nuances[FIXED_FIELD(entry.nuanceCount - 1,FIELD_ECU_ADDRESS)];
        bool bInside = false;
        for(uint32 i = 0; i < count; i++)
          bInside |= pcs[i] == target;
        // (A little further on there will be a packet, or the trial ends there.)
        bKeep = bInside || (target > cursor && target < cursor + 64 && rng.Below(2)) || rng.Below(12) == 0;
      }
      if(!bKeep)
      {
        g_runPointers.resize(pointersBefore);
        continue;
      }
      pcs[count] = cursor;
      infos[count++] = info;
      cursor += length;
      branchTries = (count < wanted && !rng.Below(3)) ? 400 : 0;
      slots = ((info & kBranchMask) && !(info & PACKETINFO_BRANCH_NOP)) ? 2 : slots ? slots - 1 : 0;
    }
    const uint32 endAddress = cursor;
    memcpy(mem + (endAddress - kCodeBase), halt, sizeof(halt)); // where blocks end

    if(getenv("NUANCE_A64_DIFFTEST_TRACE"))
      fprintf(stderr, "turn %u: %s\n", trial, Disassemble(mpe, mem, kCodeBase, endAddress).c_str());
    RandomFullState(rng, mpe, savedControl);
    if(rng.Below(4))
      mpe.intctl |= 1U << 5; // or nearly every program would begin with an interrupt
    DmaTimingState dma;
    for(DmaTimingState::Channel &c : dma.channels[mpe.mpeIndex])
    {
      c.previousEnd = dmaRng.Below(24);
      c.start = c.previousEnd + dmaRng.Below(16);
      c.end = c.start + dmaRng.Below(48);
    }
    for(uint32 i = 0; i < count; i++)
    {
      InstructionCacheEntry entry;
      DecodeAt(mpe, mem, pcs[i], entry, DECOMPRESS_OPTIONS_SCHEDULE_ECU_LAST);
      for(uint32 n = 0; n < entry.nuanceCount; n++)
        if(entry.handlers[n] == Handler_LoadScalarLinear && !dmaRng.Below(3))
          mpe.reg_union[entry.nuances[FIXED_FIELD(n,FIELD_MEM_FROM)]] = MPE_CTRL_BASE + (dmaRng.Below(2) ? 0x500 : 0x600);
    }
    FullState initial;
    CaptureFullState(mpe, initial);

    // --- Interpreter, as far as a turn could get, for the memory it reaches
    uint32 effectsAt = 0; // the last packet, counted from 0, that does something outside its MPE
    uint32 waits = 0; // of all the packets
    const auto interpret = [&](const uint32 steps, const bool bTrace, bool &bUndefined)
    {
      effectsAt = waits = 0;
      nuonEnv.compilerOptions.bArm64NativeCode = false;
      mpe.nativeCodeCache.Flush();
      mpe.instructionCache->Invalidate();
      ApplyFullState(mpe, initial);
      MachineDma() = dma;
      uint32 done = 0;
      a64MemoryTraceHook = bTrace ? TraceHook : nullptr;
      while(done < steps && (mpe.mpectl & MPECTRL_MPEGO))
      {
        const uint32 pc = mpe.pcexec;
        bool bKnown = false;
        for(uint32 i = 0; i < count; i++)
          bKnown |= pcs[i] == pc;
        if(!bKnown || (!mpe.ecuSkipCounter && mpe.InterruptDue())) // a turn ends before an interrupt
          break;
        InstructionCacheEntry entry;
        DecodeAt(mpe, mem, pc, entry, DECOMPRESS_OPTIONS_SCHEDULE_ECU_LAST);
        if(ReachesControlRegisters(mpe, entry))
        {
          g_traceOutsideWindow = true;
          break;
        }
        bUndefined |= IsUndefinedNow(mpe, entry);
        for(uint32 i = 0; i < entry.nuanceCount; i++)
        {
          if(!A64HasEffectsOutside((Nuance &)(entry.nuances[FIXED_FIELD(i,0)])))
            continue;
          effectsAt = done;
          numEffects += !bTrace;
        }
        SetMachineCycle(done + waits); // a turn of a packet: the next begins when it is over
        numDmaReads += !bTrace && ReadsDmaInProgress(mpe, entry);
        mpe.FetchDecodeExecute();
        waits += mpe.waitCycles;
        done++;
        if(bTrace && g_traceOutsideWindow)
          break;
      }
      a64MemoryTraceHook = nullptr;
      SetMachineCycle(0);
      return done;
    };
    g_trace.clear();
    g_traceOutsideWindow = false;
    for(uint8 * const pointer : g_runPointers)
      TracePointer(pointer);
    for(int32 offset = -1024; offset <= 1024; offset += 128)
      TracePointer(&mpe.dtrom[(initial.machine.sp + offset) & MPE_VALID_MEMORY_MASK]);
    bool bUndefined = false;
    const uint32 reached = interpret(kMaxSteps, true, bUndefined);
    RestoreTracedMemory();
    if(g_traceOutsideWindow || bUndefined)
    {
      (bUndefined ? numUndefined : numOutside)++;
      continue;
    }

    // --- One turn of compiled code. Some packets are left without any, where turns end.
    nuonEnv.compilerOptions.bArm64NativeCode = true;
    mpe.nativeCodeCache.Flush();
    mpe.instructionCache->Invalidate();
    ApplyFullState(mpe, initial);
    for(uint32 i = 0; i < count; i++)
    {
      InstructionCacheEntry &cached = PutInCache(mpe, pcs[i]);
      bool bError = false;
      if(!(infos[i] & PACKETINFO_NEVERCOMPILE) && rng.Below(8))
        mpe.superBlock.CompileBlock(pcs[i], mpe.nativeCodeCache, bError);
      if(rng.Below(16))
        mpe.FindPacketCode(cached, pcs[i]);
    }
    ApplyFullState(mpe, initial);
    MachineDma() = dma;
    a64ChainPackets = rng.Below(3) ? 32 : 1 + rng.Below(12);
    const unsigned long long linkedBefore = a64PerfLinkedPackets[0];
    a64PerfSampleInterpreted = true;
    const MPE::CompiledTurn turn = mpe.RunCompiledTurn();
    a64PerfSampleInterpreted = bSavedSample;
    const bool bLinked = a64PerfLinkedPackets[0] != linkedBefore;
    a64ChainPackets = savedChain;
    if(turn == MPE::CompiledTurn::None)
    {
      numNone++;
      RestoreTracedMemory();
      continue;
    }
    FullState native;
    CaptureFullState(mpe, native);
    for(TraceEntry &traced : g_trace)
      memcpy(traced.afterInterpreter, traced.start, kTraceBytes); // for now: what the turn left
    RestoreTracedMemory();

    const uint32 packets = native.cycles;
    const uint32 steps = interpret(packets, false, bUndefined);
    FullState interpreted;
    CaptureFullState(mpe, interpreted);
    interpreted.machine.waits = waits;
    totalWaits += waits;
    for(TraceEntry &traced : g_trace) // the two sides in their places
    {
      uint8 now[kTraceBytes];
      memcpy(now, traced.start, kTraceBytes);
      memcpy(traced.start, traced.afterInterpreter, kTraceBytes);
      memcpy(traced.afterInterpreter, now, kTraceBytes);
    }
    // (pcroute is only where a packet's decode left the address after it: blocks do not set it.)
    native.control[5] = interpreted.control[5];
    std::string diff = FullDifference(initial, native, interpreted);
    if(steps != packets)
      diff += " the turn counted " + std::to_string(packets) + " packets, the interpreter can run " + std::to_string(steps) + " (" + std::to_string(reached) + ");";
    if(effectsAt)
      diff += " packet " + std::to_string(effectsAt) + " of the turn acts on more than its MPE, too early;";
    RestoreTracedMemory();
    numTurns++;
    numLinked += bLinked;
    longest = std::max(longest, packets);
    byLength[packets < 2 ? 0 : packets < 4 ? 1 : packets < 8 ? 2 : packets < 16 ? 3 : packets < 32 ? 4 : 5]++;
    bool bOwn = false, bBlocks = false;
    for(uint32 i = 0; i < count; i++)
      ((infos[i] & PACKETINFO_NEVERCOMPILE) ? bOwn : bBlocks) = true;
    byKinds[bOwn && bBlocks ? 2 : bOwn ? 1 : 0]++;
    numTaken += packets > count;
    if(diff.empty())
      continue;
    numMismatched++;
    if(numLogged++ < 12)
      Log("Arm64 JIT difftest: MISMATCH turn %u (%u packets): %s->%s", trial, packets, Disassemble(mpe, mem, kCodeBase, endAddress).c_str(), diff.c_str());
  }
  Log("Arm64 JIT difftest: whole turns: %u compared, %u mismatched; %u reached outside the test's memory, %u undefined, %u without a compiled turn; %u packets that act on more than their MPE, %u that read the status of a DMA on its way; blocks went straight on to one another in %u; %llu cycles of waiting", numTurns, numMismatched, numOutside, numUndefined, numNone, numEffects, numDmaReads, numLinked, totalWaits);
  Log("Arm64 JIT difftest: whole turns, packets 1: %u, 2-3: %u, 4-7: %u, 8-15: %u, 16-31: %u, 32 and more: %u, longest %u; %u with more packets than the program has; programs with blocks only %u, packets of their own only %u, both %u",
    byLength[0], byLength[1], byLength[2], byLength[3], byLength[4], byLength[5], longest, numTaken, byKinds[0], byKinds[1], byKinds[2]);
  memcpy(&mpe.mpectl, savedControl, sizeof(savedControl));
  MachineDma() = {};
}

} // namespace

void A64_DiffTest(const unsigned trials, const unsigned seed)
{
  MPE &mpe = nuonEnv.mpe[0];
  uint8 * const mem = (uint8 *)nuonEnv.GetPointerToMemory(mpe.mpeIndex, kCodeBase, false);
  uint8 * const data = (uint8 *)nuonEnv.GetPointerToMemory(mpe.mpeIndex, kDataBase, false);
  if(!mem || !data || !nuonEnv.compilerOptions.CanCompile())
  {
    Log("Arm64 JIT difftest: cannot run (no test memory, or the native emitter is off)");
    return;
  }

  // HALT cannot be compiled, so it ends every run: search the 16-bit
  // instructions for its encoding rather than hard-coding it.
  uint8 halt[2] = { 0, 0 };
  bool bHaltFound = false;
  for(uint32 word = 0x8000; word < 0x10000 && !bHaltFound; word++)
  {
    mem[0] = (uint8)(word >> 8);
    mem[1] = (uint8)word;
    if(mem[0] >= 0x88 && mem[0] <= 0x9F)
      continue; // start of a longer instruction
    InstructionCacheEntry entry;
    DecodeAt(mpe, mem, kCodeBase, entry, DECOMPRESS_OPTIONS_SCHEDULE_ECU_LAST);
    if((entry.packetInfo & PACKETINFO_EXCEPTION) && entry.pcroute == kCodeBase + 2)
    {
      halt[0] = mem[0];
      halt[1] = mem[1];
      bHaltFound = true;
    }
  }
  if(!bHaltFound)
  {
    Log("Arm64 JIT difftest: cannot run (no HALT encoding found)");
    return;
  }

  // NUANCE_A64_DIFFTEST_NOPS=0 leaves the NOPs out
  g_nop[0] = 0;
  g_nopRng = { 0xBB67AE8584CAA73BULL ^ ((uint64)seed << 9) ^ 1 };
  for(uint32 word = 0x8000; word < 0x8800 && !g_nop[0] && !(getenv("NUANCE_A64_DIFFTEST_NOPS") && atoi(getenv("NUANCE_A64_DIFFTEST_NOPS")) == 0); word++)
  {
    mem[0] = (uint8)(word >> 8);
    mem[1] = (uint8)word;
    InstructionCacheEntry entry;
    DecodeAt(mpe, mem, kCodeBase, entry, DECOMPRESS_OPTIONS_SCHEDULE_ECU_LAST);
    if((entry.packetInfo & PACKETINFO_NOP) && !(entry.packetInfo & kRejectMask) && entry.nuanceCount == 0 && entry.pcroute == kCodeBase + 2)
      memcpy(g_nop, mem, sizeof(g_nop));
  }

  // Each trial compares one block against the packets it covers. Chaining
  // would let the native side run on into whatever block a taken branch leads
  // to - the run itself, when the branch goes back to its start.
  const unsigned savedChainPackets = a64ChainPackets;
  a64ChainPackets = 0;
  const bool savedFlash = nuonEnv.executePlayerFlash;
  g_tags = getenv("NUANCE_A64_DIFFTEST_TAGS") && atoi(getenv("NUANCE_A64_DIFFTEST_TAGS"));
  if(g_tags)
    nuonEnv.executePlayerFlash = true;
  // NUANCE_A64_DIFFTEST_OPTIMISE: 1 constant propagation, 2 dead-code elimination, 3 both (a game has neither)
  if(const char * const optimise = getenv("NUANCE_A64_DIFFTEST_OPTIMISE"))
  {
    nuonEnv.compilerOptions.bConstantPropagation = (atoi(optimise) & 1) != 0;
    nuonEnv.compilerOptions.bDeadCodeElimination = (atoi(optimise) & 2) != 0;
  }

  Rng rng = { 0x9E3779B97F4A7C15ULL ^ ((uint64)seed << 1) ^ 1 };
  for(uint32 i = 0; i < kDataBytes; i++)
    data[i] = (uint8)rng.Next();
  uint8 * const local = (uint8 *)nuonEnv.GetPointerToMemory(mpe.mpeIndex, MPE_DTRAM_BASE, false);
  for(uint32 i = 0; i < MPE_DTAGS_BASE - MPE_DTRAM_BASE; i++)
    local[i] = (uint8)rng.Next();

  // A word of this memory that a load turns into a register and a store then uses as an
  // address must not be one in the tag and control windows or beyond (MPE_DTAGS_BASE up
  // to MAIN_BUS_BASE), which Value() keeps registers out of for the same reason: a store
  // there starts DMA, changes interrupts or halts the MPE, which this test does not follow. The words
  // are replaced, without drawing from the generator, by an address in the data window.
  auto scrub = [](uint8 * const words, const uint32 bytes)
  {
    for(uint32 i = 0; i + 4 <= bytes; i += 4)
    {
      const uint32 value = ((uint32)words[i] << 24) | ((uint32)words[i+1] << 16) | ((uint32)words[i+2] << 8) | words[i+3];
      if(value >= MPE_DTAGS_BASE && value < MAIN_BUS_BASE)
      {
        const uint32 safe = kDataBase + kDataMargin + ((value & 0xFFFFU) << 1);
        words[i] = (uint8)(safe >> 24); words[i+1] = (uint8)(safe >> 16); words[i+2] = (uint8)(safe >> 8); words[i+3] = (uint8)safe;
      }
    }
  };
  scrub(data, kDataBytes);
  scrub(local, MPE_DTAGS_BASE - MPE_DTRAM_BASE);

  unsigned numCompared = 0, numNotCompiled = 0, numOutside = 0, numMismatched = 0, numUndefined = 0, numLogged = 0;
  unsigned numWithMemory = 0, numWithBranch = 0, numBranchTaken = 0, numWithWaits = 0;
  // Runs whose first delay slot holds a ",nop" branch (the case S1.2 of docs/speed-plan.md
  // compiles), by what the interpreter did with them: [outer branch taken][the
  // inner branch's condition true]. Class 4 is a run the interpreter did not get
  // as far as the inner branch with (it left the test's memory, or never finished).
  // NUANCE_A64_DIFFTEST_SLOT1=0 leaves these runs out, which gives back the runs
  // the generator made before they were added.
  static const bool bGenSlot1 = !(getenv("NUANCE_A64_DIFFTEST_SLOT1") && atoi(getenv("NUANCE_A64_DIFFTEST_SLOT1")) == 0);
  Rng modeRng = { 0xD1B54A32D192ED03ULL ^ ((uint64)seed << 7) ^ 1 };
  unsigned s1Generated = 0;
  // Runs whose delayed conditional branch has a branch in each delay slot of the
  // kinds FetchSuperBlock compiles with run-time checks of ecuSkipCounter (S1.3 of
  // docs/speed-plan.md and "both slots hold branches"): each slot holds a plain
  // packet, a ",nop" branch or a delayed conditional branch (never both plain),
  // and a delayed branch in a slot has its own delay slots in the packets after
  // the outer branch's, which the run lays out as well. NUANCE_A64_DIFFTEST_NESTED=0
  // leaves these runs out, which gives back the runs made before they were added
  // (they draw from a generator of their own, modeRng2).
  static const bool bGenNested = !(getenv("NUANCE_A64_DIFFTEST_NESTED") && atoi(getenv("NUANCE_A64_DIFFTEST_NESTED")) == 0);
  Rng modeRng2 = { 0xA24BAED4963EE407ULL ^ ((uint64)seed << 11) ^ 1 };
  unsigned nGenerated = 0, nAmbiguous = 0;
  // The packets the block counted as run (MPE::cycleCounter, which the speed limit goes by)
  // against the packets the interpreter ran, for the runs whose chain is wholly in the block.
  unsigned numBailed = 0, numBailedDiffer = 0; // runs whose block left a packet to the interpreter
  unsigned nCyclesChecked = 0, nCyclesDiffer = 0, s1CyclesChecked = 0, s1CyclesDiffer = 0;
  // Runs whose delayed branch has a register-indirect scalar load or store in one of its delay
  // slots (S1.1 of docs/speed-plan.md), and for half of those the address register holds the
  // address of a control register that is plain state, so that the access leaves the native
  // block for the interpreter in the middle of the branch's delay slots (a "bail"). Compared
  // with the interpreter running the whole run. NUANCE_A64_DIFFTEST_SLOTMEM=0 leaves these runs
  // out (their choices come from a generator of their own, modeRng3).
  static const bool bGenSlotMem = !(getenv("NUANCE_A64_DIFFTEST_SLOTMEM") && atoi(getenv("NUANCE_A64_DIFFTEST_SLOTMEM")) == 0);
  Rng modeRng3 = { 0x6A09E667F3BCC909ULL ^ ((uint64)seed << 13) ^ 1 };
  // [slot 1 or 2][address register left at random, or set to a control register's address]
  unsigned smGenerated[2][2] = {}, smCompared[2][2] = {}, smBailed[2][2] = {}, smNotCompiled[2][2] = {}, smMismatched[2][2] = {}, smOutside[2][2] = {}, smUndefined[2][2] = {};
  // By which branch the interpreter found taken first: 0 the outer one, 1 and 2 the
  // ones in its delay slots, 3 the packet after them, 4 none.
  unsigned nCompared[5] = {}, nCovered[5] = {}, nNotCompiled[5] = {}, nOutside[5] = {}, nMismatched[5] = {}, nUndefined[5] = {};
  // By what the two slots hold (plain, ",nop" branch, delayed branch): [first][second].
  unsigned cGenerated[3][3] = {}, cCompared[3][3] = {}, cCovered[3][3] = {}, cNotCompiled[3][3] = {}, cMismatched[3][3] = {};
  unsigned s1Compared[5] = {}, s1NotCompiled[5] = {}, s1Outside[5] = {}, s1Mismatched[5] = {}, s1Undefined[5] = {}, s1Covered[5] = {};
  std::map<std::string, unsigned> mismatchByHandler;
  constexpr uint32 kNumHandlers = Handler_PacketStart;
  static unsigned handlerRuns[kNumHandlers];
  memset(handlerRuns, 0, sizeof(handlerRuns));

  for(unsigned trial = 0; trial < trials; trial++)
  {
    // Build a run of acceptable packets followed by HALT. A delayed branch
    // takes the two packets after it along as its delay slots, so it is only
    // placed where two more plain packets can follow, and it ends the run.
    // (With the emitter off the decoder marks every packet as never to be
    // compiled, and the generator would turn them all down.)
    nuonEnv.compilerOptions.bArm64NativeCode = true;
    const uint32 numPackets = 1 + rng.Below(kMaxPacketsPerRun);
    uint32 cursor = kCodeBase;
    g_runPointers.clear();
    bool bHasBranch = false, bHasMemory = false;
    bool bSlot1Branch = false;
    uint32 outerPc = 0, slot1Pc = 0, slot1Next = 0;
    int smSlot = -1;
    uint32 smAddrReg = 0, smSlotPc = 0;
    bool smPoke = false;
    bool bNested = false;
    uint32 nestedKind[2] = {}, nestedPc[5] = {}, nestedCount = 0;
    bool nestedPcIsBranch3 = false;
    for(uint32 n = 0; n < numPackets && !bHasBranch; n++)
    {
      uint32 info = 0;
      const uint32 length = PlacePacket(rng, mpe, mem, cursor, true, info);
      if(!length)
        break;
      cursor += length;
      if(info & PACKETINFO_MEM)
        bHasMemory = true;
      if(info & (kBranchMask | PACKETINFO_ECU))
      {
        bHasBranch = true;
        // One time in three, the second delay slot of a delayed conditional
        // branch gets a branch of its own, of the ",nop" kind: the pattern
        // FetchSuperBlock compiles with a run-time check of ecuSkipCounter.
        const bool bDelayedConditional = (info & kBranchMask) == PACKETINFO_BRANCH_CONDITIONAL;
        // One time in four (drawn from a generator of its own, so that the
        // other choices are the ones made without it), the FIRST delay slot
        // gets a ",nop" branch instead: S1.2. Then the second slot is a plain packet.
        // One time in three (generator modeRng2), the chain above instead.
        const bool bPickNested = bGenNested && bDelayedConditional && modeRng2.Below(3) == 0;
        const bool bPickSlot1 = bGenSlot1 && bDelayedConditional && !bPickNested && modeRng.Below(4) == 0;
        outerPc = cursor - length;
        if(bPickNested)
        {
          uint32 k1 = modeRng2.Below(3), k2 = modeRng2.Below(3);  // 0 plain, 1 ",nop" branch, 2 delayed branch
          if(k1 == 0 && k2 == 0)
            k1 = k2 = 2;
          const bool bPackets34 = (k1 == 2) || (k2 == 2);         // a delayed branch in a slot has slots of its own
          const bool bPacket4 = (k2 == 2);
          const uint32 k3 = modeRng2.Below(2);                    // the packet after the slots: plain or ",nop" branch
          uint32 kinds[5] = { 0, k1, k2, k3, 0 };
          const uint32 total = bPacket4 ? 5 : bPackets34 ? 4 : 3;
          nestedPc[0] = outerPc;
          bool bPlaced = true;
          uint32 where = cursor;
          for(uint32 q = 1; q < total && bPlaced; q++)
          {
            uint32 placedLength = 0;
            if(kinds[q] == 0)
              placedLength = PlacePacket(rng, mpe, mem, where, false, info);
            else
            {
              for(int attempt = 0; attempt < 64 && !placedLength; attempt++)
              {
                const uint32 got = PlacePacket(rng, mpe, mem, where, true, info);
                // A delayed branch in a slot: a conditional one, or one that is always taken (rts, bra),
                // which FetchSuperBlock takes with a64CompileSlotAlways. NUANCE_A64_DIFFTEST_SLOTALWAYS=0
                // keeps to conditional ones, as the runs were made before.
                static const bool bGenAlways = !(getenv("NUANCE_A64_DIFFTEST_SLOTALWAYS") && atoi(getenv("NUANCE_A64_DIFFTEST_SLOTALWAYS")) == 0);
                const uint32 branchKind = info & kBranchMask;
                if(got && ((kinds[q] == 1) ? ((info & PACKETINFO_BRANCH_NOP) != 0) : (branchKind == PACKETINFO_BRANCH_CONDITIONAL || (bGenAlways && branchKind == PACKETINFO_BRANCH_ALWAYS))))
                  placedLength = got;
              }
            }
            if(!placedLength)
            {
              bPlaced = false;
              break;
            }
            nestedPc[q] = where;
            where += placedLength;
            if(info & PACKETINFO_MEM)
              bHasMemory = true;
          }
          if(bPlaced)
          {
            bNested = true;
            nestedKind[0] = k1;
            nestedKind[1] = k2;
            nestedCount = total;
            nestedPcIsBranch3 = bPackets34 && (k3 == 1);
            cursor = where;
            nGenerated++;
            cGenerated[k1][k2]++;
          }
          else
          {
            // Could not find the packets wanted: the two slots as plain packets, as before.
            for(int slot = 0; slot < 2; slot++)
            {
              const uint32 slotLength = PlacePacket(rng, mpe, mem, cursor, false, info);
              cursor += slotLength;
              if(info & PACKETINFO_MEM)
                bHasMemory = true;
            }
          }
        }
        else
        {
        // One time in three (generator modeRng3) one delay slot of a delayed branch is made
        // a scalar load or store through a register (the registers they use are named in
        // the packet's text, "(r4)").
        const bool bDelayedOuter = !(info & PACKETINFO_BRANCH_NOP) && (info & (PACKETINFO_BRANCH_ALWAYS | PACKETINFO_BRANCH_CONDITIONAL));
        const bool bPickSlotMem = bGenSlotMem && bDelayedOuter && !bPickSlot1 && modeRng3.Below(3) == 0;
        const int memSlot = bPickSlotMem ? (int)modeRng3.Below(2) : -1;
        const bool bPoke = bPickSlotMem && modeRng3.Below(2) == 0;
        for(int slot = 0; slot < 2; slot++)
        {
          uint32 slotLength = 0;
          if(slot == memSlot)
          {
            for(int attempt = 0; attempt < 400 && !slotLength; attempt++)
            {
              const uint32 got = PlacePacket(rng, mpe, mem, cursor, false, info);
              if(!got || !(info & PACKETINFO_MEMORY_INDIRECT))
                continue;
              const std::string text = Disassemble(mpe, mem, cursor, cursor + got);
              if(text.compare(0, 6, "{ld_s ") && text.compare(0, 6, "{st_s "))
                continue;
              const size_t open = text.find("(r");
              if(open == std::string::npos || text.find(" ; ") != std::string::npos)
                continue;
              slotLength = got;
              smSlot = slot;
              smSlotPc = cursor;
              smAddrReg = (uint32)atoi(text.c_str() + open + 2);
              smPoke = bPoke;
            }
          }
          if(slot == 0 && bPickSlot1)
          {
            for(int attempt = 0; attempt < 64; attempt++)
            {
              slotLength = PlacePacket(rng, mpe, mem, cursor, true, info);
              if(slotLength && (info & PACKETINFO_BRANCH_NOP))
                break;
              slotLength = 0;
            }
            if(slotLength)
            {
              bSlot1Branch = true;
              slot1Pc = cursor;
            }
          }
          if(slot == 1 && bDelayedConditional && !bSlot1Branch && !slotLength && rng.Below(3) == 0)
          {
            for(int attempt = 0; attempt < 64; attempt++)
            {
              slotLength = PlacePacket(rng, mpe, mem, cursor, true, info);
              if(slotLength && (info & PACKETINFO_BRANCH_NOP))
                break;
              slotLength = 0;
            }
          }
          if(!slotLength)
            slotLength = PlacePacket(rng, mpe, mem, cursor, false, info);
          cursor += slotLength;
          if(slot == 0 && bSlot1Branch)
            slot1Next = cursor;
          if(info & PACKETINFO_MEM)
            bHasMemory = true;
        }
        }
      }
    }
    const uint32 endAddress = cursor;
    if(endAddress == kCodeBase)
      continue;
    mem[endAddress - kCodeBase] = halt[0];
    mem[endAddress - kCodeBase + 1] = halt[1];

    MachineState initial;
    RandomState(rng, initial);
    if(smSlot >= 0)
    {
      // Only if no packet before the access writes the register: the address would
      // then be something else, anywhere in the machine, including the registers that stop it.
      uint32 written = 0;
      for(uint32 pc = kCodeBase; pc < smSlotPc; )
      {
        InstructionCacheEntry before;
        if(!DecodeAt(mpe, mem, pc, before, DECOMPRESS_OPTIONS_SCHEDULE_ECU_LAST))
          break;
        for(uint32 i = 0; i < before.nuanceCount; i++)
          written |= before.scalarOutputDependencies[i];
        pc = before.pcroute;
      }
      if(smPoke && (written & SCALAR_REG_DEPENDENCY_MASK(smAddrReg)))
        smPoke = false;
      smGenerated[smSlot][smPoke]++;
      if(smPoke)
      {
        // The address of a control register that is plain state (not cc: see IsSafeControlRegister).
        static const uint32 registers[] = { 0x08, 0x09, 0x0A, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2B, 0x2C, 0x2D };
        initial.regs[smAddrReg] = MPE_CTRL_BASE + (registers[modeRng3.Below(sizeof(registers) / sizeof(registers[0]))] << 4);
      }
    }

    if(getenv("NUANCE_A64_DIFFTEST_TRACE_SM") && smSlot >= 0)
      fprintf(stderr, "SM trial %u poke %d reg r%u val %08X: %s\n", trial, (int)smPoke, smAddrReg, initial.regs[smAddrReg], Disassemble(mpe, mem, kCodeBase, endAddress).c_str());
    // --- Interpreter, packet by packet, noting the memory it reaches.
    nuonEnv.compilerOptions.bArm64NativeCode = false;
    mpe.nativeCodeCache.Flush();
    mpe.instructionCache->Invalidate();
    ApplyState(mpe, initial);

    g_trace.clear();
    g_traceOutsideWindow = false;
    for(uint8 * const pointer : g_runPointers)
      TracePointer(pointer);
    // Push and pop index the MPE's memory directly, unseen by the trace.
    TracePointer(&mpe.dtrom[(initial.sp - 128) & MPE_VALID_MEMORY_MASK]);
    TracePointer(&mpe.dtrom[(initial.sp + 64) & MPE_VALID_MEMORY_MASK]);
    a64MemoryTraceHook = TraceHook;
    bool bUndefinedInput = false;
    bool bOuterTaken = false, bInnerTrue = false, bInnerReached = false;
    uint32 nestedTaken = 4, nestedTarget = 0, interpreterSteps = 0, interpreterWaits = 0;
    if(bSlot1Branch)
      s1Generated++;
    for(int step = 0; step < 16; step++)
    {
      if(mpe.ecuSkipCounter == 0 && (mpe.pcexec < kCodeBase || mpe.pcexec >= endAddress))
        break;
      uint32 sequentialNext = 0;
      const uint32 pcBeforeStep = mpe.pcexec;
      if(mpe.pcexec >= kCodeBase && mpe.pcexec < endAddress)
      {
        // A multiply whose shift count comes from a register can still meet
        // the undefined left shift by 64 (see IsOutOfSpec) when an earlier
        // packet of the run computed that count.
        InstructionCacheEntry entry;
        DecodeAt(mpe, mem, mpe.pcexec, entry, DECOMPRESS_OPTIONS_SCHEDULE_ECU_LAST);
        for(uint32 i = 0; i < entry.nuanceCount; i++)
        {
          if(IsUndefinedBilinearAccess(mpe, entry, i))
            bUndefinedInput = true;
          const Nuance &nuance = (Nuance &)(entry.nuances[FIXED_FIELD(i,0)]);
          // A register written to cc with a coprocessor flag set: as for the
          // constant form (IsSafeControlRegisterAccess), constant propagation
          // drops those bits when it knows the register's value.
          if(entry.handlers[i] == Handler_StoreScalarControlRegisterAbsolute &&
             ((((uint32)nuance.fields[FIELD_MEM_TO]) & 0x1FF0) >> 4) == 0x04 &&
             (mpe.reg_union[nuance.fields[FIELD_MEM_FROM]] & (CC_COPROCESSOR0 | CC_COPROCESSOR1)))
            bUndefinedInput = true;
          uint32 count = 0;
          if(entry.handlers[i] == Handler_MULScalarShiftScalar || entry.handlers[i] == Handler_MULImmediateShiftScalar)
            count = mpe.reg_union[nuance.fields[FIELD_MUL_INFO]];
          else if(entry.handlers[i] == Handler_MULScalarShiftAcshift || entry.handlers[i] == Handler_MULImmediateShiftAcshift)
            count = mpe.acshift;
          else
            continue;
          if((count & 0x7FU) == 0x40U)
            bUndefinedInput = true;
        }
        sequentialNext = entry.pcroute;
        if(bSlot1Branch && pcBeforeStep == slot1Pc)
        {
          // What the inner branch's condition is, whether or not the outer branch
          // lets it be evaluated. (The condition reads the flags as the packet
          // starts: tempCC, which the interpreter sets from cc before it runs the packet.)
          bInnerReached = true;
          if(entry.packetInfo & PACKETINFO_BRANCH_ALWAYS)
            bInnerTrue = true;
          else
          {
            const Nuance &branch = (Nuance &)(entry.nuances[FIXED_FIELD(entry.nuanceCount - 1,0)]);
            const uint32 savedTempCC = mpe.tempCC;
            mpe.tempCC = mpe.cc;
            bInnerTrue = mpe.TestConditionCode((uint32_t)branch.fields[FIELD_ECU_CONDITION]);
            mpe.tempCC = savedTempCC;
          }
        }
      }
      const uint32 skipBefore = mpe.ecuSkipCounter;
      mpe.FetchDecodeExecute();
      interpreterSteps++;
      interpreterWaits += mpe.waitCycles;
      if(bSlot1Branch && pcBeforeStep == outerPc)
        bOuterTaken = (mpe.ecuSkipCounter != 0);
      if(bNested && nestedTaken == 4 && skipBefore == 0)
      {
        // Which branch of the chain was taken first: a branch is evaluated only when
        // no earlier one is still pending (the counter was zero as the packet began).
        for(uint32 j = 0; j < nestedCount; j++)
        {
          const bool bBranchPacket = (j == 0) || (j == 1 && nestedKind[0] != 0) || (j == 2 && nestedKind[1] != 0) || (j == 3 && nestedPcIsBranch3);
          if(bBranchPacket && pcBeforeStep == nestedPc[j] && (mpe.ecuSkipCounter != 0 || mpe.pcexec != sequentialNext))
          {
            nestedTaken = j;
            nestedTarget = mpe.ecuSkipCounter ? mpe.pcfetchnext : mpe.pcexec;
          }
        }
      }
      // A branch that has been taken ends the run, wherever it went: a target
      // inside the run would be the middle of some instruction.
      if(mpe.ecuSkipCounter == 0 && mpe.pcexec != sequentialNext)
        break;
    }
    a64MemoryTraceHook = nullptr;

    const bool bInterpreterFinished = (mpe.ecuSkipCounter == 0) && (mpe.mpectl & MPECTRL_MPEGO);
    const unsigned s1Class = !bSlot1Branch ? 5 : !bInnerReached ? 4 : (bOuterTaken ? 2 : 0) + (bInnerTrue ? 1 : 0);
    const unsigned nClass = bNested ? nestedTaken : 5;
    const unsigned nK1 = nestedKind[0], nK2 = nestedKind[1];
    MachineState interpreted;
    CaptureState(mpe, interpreted);
    interpreted.waits = interpreterWaits;
    for(TraceEntry &entry : g_trace)
      memcpy(entry.afterInterpreter, entry.start, kTraceBytes);
    RestoreTracedMemory();

    if(g_traceOutsideWindow || !bInterpreterFinished)
    {
      // The run reached memory the test does not control, looped back into
      // itself, or stopped the processor. Nothing to compare.
      numOutside++;
      if(s1Class < 5) s1Outside[s1Class]++;
      if(nClass < 5) nOutside[nClass]++;
      if(smSlot >= 0) smOutside[smSlot][smPoke]++;
      continue;
    }
    // A taken branch whose target is inside the run: the interpreter's run goes on
    // or stops depending on whether that is the next packet, and the native
    // side's on whether it is where the block ends, so the two comparisons are
    // not of the same thing. Left out (these are rare).
    if(bNested && nestedTaken < 4 && nestedTarget >= kCodeBase && nestedTarget <= endAddress)
    {
      nAmbiguous++;
      continue;
    }

    // --- Native: the whole run as one block.
    nuonEnv.compilerOptions.bArm64NativeCode = true;
    mpe.nativeCodeCache.Flush();
    mpe.instructionCache->Invalidate();
    ApplyState(mpe, initial);

    bool bError = false;
    mpe.superBlock.CompileBlock(kCodeBase, mpe.nativeCodeCache, bError);
    const NativeCodeCacheEntry * const cacheEntry = bError ? nullptr : mpe.nativeCodeCache.pageMap.FindEntry(kCodeBase);
    if(bError || !cacheEntry || cacheEntry->virtualAddress != kCodeBase ||
       cacheEntry->compileType != SuperBlockCompileType::SUPERBLOCKCOMPILETYPE_NATIVE_CODE_BLOCK)
    {
      numNotCompiled++;
      if(s1Class < 5) s1NotCompiled[s1Class]++;
      if(nClass < 5) { nNotCompiled[nClass]++; cNotCompiled[nK1][nK2]++; }
      if(smSlot >= 0) smNotCompiled[smSlot][smPoke]++;
      continue;
    }
    const uint32 blockEnd = cacheEntry->nextVirtualAddress;

    // NUANCE_A64_DIFFTEST_TRACE: name each block before running it, for the
    // case where the block itself crashes and takes the report with it.
    static const bool bTrace = getenv("NUANCE_A64_DIFFTEST_TRACE") != nullptr;
    if(bTrace)
      fprintf(stderr, "trial %u: %s\n", trial, Disassemble(mpe, mem, kCodeBase, endAddress).c_str());

    // NUANCE_A64_DIFFTEST_DUMP=<trial>: print that trial's native code as hex
    // words, for a disassembler (llvm-mc --disassemble takes them as is).
    static const int dumpTrial = getenv("NUANCE_A64_DIFFTEST_DUMP") ? atoi(getenv("NUANCE_A64_DIFFTEST_DUMP")) : -1;
    if(dumpTrial == (int)trial)
    {
      const uint8 * const code = (const uint8 *)cacheEntry->entryPoint;
      const uint8 * const codeEnd = mpe.nativeCodeCache.GetEmitPointer();
      fprintf(stderr, "trial %u: %s\ncode:", trial, Disassemble(mpe, mem, kCodeBase, endAddress).c_str());
      for(const uint8 *b = code; b + 4 <= codeEnd; b += 4)
        fprintf(stderr, " 0x%02x 0x%02x 0x%02x 0x%02x", b[0], b[1], b[2], b[3]);
      fprintf(stderr, "\n");
    }

    ApplyState(mpe, initial);
    a64DebugBlockPc = 0;
    mpe.FetchDecodeExecute();
    const bool bRanNatively = (a64DebugBlockPc == kCodeBase);
    const uint64 nativeCycles = mpe.cycleCounter;
    uint32 nativeWaits = mpe.waitCycles;
    uint64 allNativeCycles = nativeCycles; // and those of the turns after it
    const bool bNativeBailed = (mpe.interpretNextPacket != 0);

    // A block may end before the run does (the fetcher stops where it must);
    // the dispatcher interprets the rest, exactly as it would in a game.
    // (A block can also stop early and hand one packet back to the
    // interpreter - an indirect store that turns out to need it does. That
    // is not a branch; the loop below carries on from there.)
    // (A ",nop" branch in the first delay slot can have the next packet, the
    // second delay slot, as its target (when the outer branch was not taken). Taken or not, the interpreter's run then
    // goes on at that packet, and the test treats it so on both sides: the block
    // has left early, with the branch pending or resolved, and the dispatcher
    // carries on from the target as it would after any block. Its pcexec is then
    // not "somewhere else", and must not end the comparison before that packet has run.)
    const bool bTargetIsNextPacket = bSlot1Branch && !bOuterTaken && mpe.pcexec == slot1Next && mpe.pcexec != blockEnd;
    bool bBranched = (mpe.ecuSkipCounter == 0 && mpe.pcexec != blockEnd && !bTargetIsNextPacket && !mpe.interpretNextPacket);
    for(int step = 0; step < 16 && !bBranched; step++)
    {
      if(mpe.ecuSkipCounter == 0 && (mpe.pcexec < kCodeBase || mpe.pcexec >= endAddress))
        break;
      uint32 sequentialNext = 0;
      if(mpe.pcexec >= kCodeBase && mpe.pcexec < endAddress)
      {
        InstructionCacheEntry entry;
        DecodeAt(mpe, mem, mpe.pcexec, entry, DECOMPRESS_OPTIONS_SCHEDULE_ECU_LAST);
        sequentialNext = entry.pcroute;
      }
      mpe.FetchDecodeExecute();
      nativeWaits += mpe.waitCycles;
      allNativeCycles += mpe.cycleCounter;
      bBranched = (mpe.ecuSkipCounter == 0 && mpe.pcexec != sequentialNext);
    }

    MachineState native;
    CaptureState(mpe, native);
    native.waits = nativeWaits;

    numCompared++;
    if(interpreterWaits) numWithWaits++;
    if(bNativeBailed)
    {
      numBailed++;
      if(allNativeCycles != interpreterSteps && numBailedDiffer++ < 3)
        Log("Arm64 JIT difftest: packet count with one left to the interpreter: trial %u native %llu (%llu in the block) interpreter %u: %s", trial, (unsigned long long)allNativeCycles, (unsigned long long)nativeCycles, interpreterSteps, Disassemble(mpe, mem, kCodeBase, endAddress).c_str());
    }
    if(s1Class < 5)
    {
      s1Compared[s1Class]++;
      if(bRanNatively && blockEnd > slot1Pc) s1Covered[s1Class]++;
    }
    if(smSlot >= 0)
    {
      smCompared[smSlot][smPoke]++;
      if(bNativeBailed) smBailed[smSlot][smPoke]++;
    }
    if(bSlot1Branch && bRanNatively && blockEnd == endAddress && !bTargetIsNextPacket)
    {
      s1CyclesChecked++;
      if(nativeCycles != interpreterSteps)
        s1CyclesDiffer++;
    }
    if(nClass < 5)
    {
      nCompared[nClass]++;
      cCompared[nK1][nK2]++;
      if(bRanNatively && blockEnd == endAddress)
      {
        nCovered[nClass]++;
        cCovered[nK1][nK2]++;
        nCyclesChecked++;
        if(nativeCycles != interpreterSteps)
        {
          nCyclesDiffer++;
          if(nCyclesDiffer <= 3)
            Log("Arm64 JIT difftest: packet count: trial %u native %llu interpreter %u (taken: %u): %s", trial, (unsigned long long)nativeCycles, interpreterSteps, nestedTaken, Disassemble(mpe, mem, kCodeBase, endAddress).c_str());
        }
      }
    }
    for(uint32 pc = kCodeBase; pc < endAddress; )
    {
      InstructionCacheEntry entry;
      if(!DecodeAt(mpe, mem, pc, entry, DECOMPRESS_OPTIONS_SCHEDULE_ECU_LAST))
        break;
      for(uint32 i = 0; i < entry.nuanceCount; i++)
      {
        if(entry.handlers[i] < kNumHandlers)
          handlerRuns[entry.handlers[i]]++;
      }
      pc = entry.pcroute;
    }
    if(bHasMemory) numWithMemory++;
    if(bHasBranch) numWithBranch++;
    if(bHasBranch && interpreted.pcexec != endAddress) numBranchTaken++;

    std::string diff;
    if(!bRanNatively)
      diff += " the block was compiled but the dispatcher did not run it;";
    diff += WaitDifference(native, interpreted);
    if(native.pcexec != interpreted.pcexec)
    {
      char buf[96];
      snprintf(buf, sizeof(buf), " pcexec native %08X interp %08X;", native.pcexec, interpreted.pcexec);
      diff += buf;
    }
    for(int i = 0; i < 48; i++)
    {
      // cc has eleven flags. A pop loads the whole stacked word into it, and a
      // constant stored to cc afterwards replaces the word in the interpreter
      // but only the flag bits in generated code (on x86 as well). Nothing
      // reads the bits above the flags, so they are not compared.
      const uint32 mask = (i == 32) ? 0x7FFU : 0xFFFFFFFFU;
      if((native.regs[i] & mask) != (interpreted.regs[i] & mask))
      {
        char buf[128];
        snprintf(buf, sizeof(buf), " %s native %08X interp %08X (was %08X);", kRegNames[i], native.regs[i], interpreted.regs[i], initial.regs[i]);
        diff += buf;
      }
    }
    if(native.sp != interpreted.sp)
    {
      char buf[96];
      snprintf(buf, sizeof(buf), " sp native %08X interp %08X (was %08X);", native.sp, interpreted.sp, initial.sp);
      diff += buf;
    }
    for(const TraceEntry &entry : g_trace)
    {
      if(memcmp(entry.start, entry.afterInterpreter, kTraceBytes))
      {
        uint32 first = 0;
        while(entry.start[first] == entry.afterInterpreter[first]) first++;
        char buf[160];
        snprintf(buf, sizeof(buf), " memory %+d bytes from a traced address: native %02X%02X%02X%02X interp %02X%02X%02X%02X (was %02X%02X%02X%02X);",
          (int)first - (int)kTraceBefore,
          entry.start[first], entry.start[first+1], entry.start[first+2], entry.start[first+3],
          entry.afterInterpreter[first], entry.afterInterpreter[first+1], entry.afterInterpreter[first+2], entry.afterInterpreter[first+3],
          entry.before[first], entry.before[first+1], entry.before[first+2], entry.before[first+3]);
        diff += buf;
        break;
      }
    }
    RestoreTracedMemory();

    if(diff.empty())
      continue;

    if(bUndefinedInput)
    {
      numUndefined++;
      if(s1Class < 5) s1Undefined[s1Class]++;
      if(nClass < 5) nUndefined[nClass]++;
      if(smSlot >= 0) smUndefined[smSlot][smPoke]++;
      continue;
    }

    numMismatched++;
    if(s1Class < 5) s1Mismatched[s1Class]++;
    if(nClass < 5) { nMismatched[nClass]++; cMismatched[nK1][nK2]++; }
    if(smSlot >= 0) smMismatched[smSlot][smPoke]++;
    const std::string code = Disassemble(mpe, mem, kCodeBase, endAddress);
    // Key the tally on the mnemonic of a single-instruction run; longer runs go
    // under one heading, since any of their instructions could be the one.
    const bool bSingle = (code.find("} {") == std::string::npos) && (code.find(" ; ") == std::string::npos);
    const std::string key = bSingle ? code.substr(1, code.find_first_of(" }", 1) - 1) : "(several instructions)";
    mismatchByHandler[key]++;

    if(numLogged < 60 && mismatchByHandler[key] <= 3)
    {
      numLogged++;
      Log("Arm64 JIT difftest: MISMATCH trial %u (block ends %08X of %08X): %s->%s", trial, blockEnd, endAddress, code.c_str(), diff.c_str());
      std::string regs;
      for(int i = 0; i < 48; i++)
      {
        char buf[48];
        snprintf(buf, sizeof(buf), " %s=%08X", kRegNames[i], initial.regs[i]);
        regs += buf;
      }
      Log("Arm64 JIT difftest:   initial:%s sp=%08X xybase=%08X uvbase=%08X clutbase=%08X linpixctl=%08X", regs.c_str(),
        initial.sp, initial.xybase, initial.uvbase, initial.clutbase, initial.linpixctl);
    }
  }

  std::string tally;
  for(const auto &entry : mismatchByHandler)
  {
    char buf[96];
    snprintf(buf, sizeof(buf), " %s (%u)", entry.first.c_str(), entry.second);
    tally += buf;
  }

  char stats[1024];
  A64_FormatStats(stats, sizeof(stats));
  Log("Arm64 JIT difftest: %u trials, seed %u: %u compared (%u with memory access, %u that waited for it, %u with a branch, %u of those taken), %u mismatched%s%s",
    trials, seed, numCompared, numWithMemory, numWithWaits, numWithBranch, numBranchTaken, numMismatched, tally.empty() ? "" : " -", tally.c_str());
  Log("Arm64 JIT difftest: packets counted when a block leaves one to the interpreter: %u runs checked, %u differ", numBailed, numBailedDiffer);
  Log("Arm64 JIT difftest: not compared: %u not compiled natively, %u reached outside the test's memory or did not finish; %u differed only where the instruction set leaves the result undefined",
    numNotCompiled, numOutside, numUndefined);
  Log("Arm64 JIT difftest: %s", stats);
  {
    // The runs with a ",nop" branch in the first delay slot of a conditional branch (S1.2).
    static const char * const kClassNames[5] = { "outer not taken, inner false", "outer not taken, inner true", "outer taken, inner false", "outer taken, inner true", "interpreter did not reach the inner branch" };
    Log("Arm64 JIT difftest: slot-1 ,nop branch runs: %u generated%s", s1Generated, bGenSlot1 ? "" : " (NUANCE_A64_DIFFTEST_SLOT1=0)");
    Log("Arm64 JIT difftest:   slot 1, packets counted as run by the block against the interpreter's: %u runs checked, %u differ", s1CyclesChecked, s1CyclesDiffer);
    for(unsigned c = 0; c < 5; c++)
      Log("Arm64 JIT difftest:   slot 1, %-42s: %u compared (%u of them with the inner branch inside the native block), %u mismatched, %u not compiled natively, %u outside or unfinished, %u undefined-only",
        kClassNames[c], s1Compared[c], s1Covered[c], s1Mismatched[c], s1NotCompiled[c], s1Outside[c], s1Undefined[c]);
  }

  if(bGenNested)
  {
    static const char * const kTakenNames[5] = { "outer branch taken", "branch in slot 1 taken", "branch in slot 2 taken", "branch in the packet after the slots taken", "no branch taken" };
    static const char * const kKindNames[3] = { "plain", ",nop", "delayed" };
    Log("Arm64 JIT difftest: nested-slot branch runs: %u generated, %u left out (a taken branch's target inside the run)", nGenerated, nAmbiguous);
    Log("Arm64 JIT difftest:   nested, packets counted as run by the block against the interpreter's: %u runs checked, %u differ", nCyclesChecked, nCyclesDiffer);
    for(unsigned c = 0; c < 5; c++)
      Log("Arm64 JIT difftest:   nested, %-44s: %u compared (%u with the whole chain inside the native block), %u mismatched, %u not compiled natively, %u outside or unfinished, %u undefined-only",
        kTakenNames[c], nCompared[c], nCovered[c], nMismatched[c], nNotCompiled[c], nOutside[c], nUndefined[c]);
    for(unsigned x = 0; x < 3; x++)
      for(unsigned y = 0; y < 3; y++)
        if(cGenerated[x][y])
          Log("Arm64 JIT difftest:   nested, slot 1 %-7s slot 2 %-7s: %u generated, %u compared (%u with the whole chain inside the native block), %u mismatched, %u not compiled natively",
            kKindNames[x], kKindNames[y], cGenerated[x][y], cCompared[x][y], cCovered[x][y], cMismatched[x][y], cNotCompiled[x][y]);
  }

  if(bGenSlotMem)
  {
    for(unsigned s = 0; s < 2; s++)
      for(unsigned p = 0; p < 2; p++)
        Log("Arm64 JIT difftest: slot-memory runs, access in delay slot %u, address register %-23s: %u generated, %u compared (%u of them left the native block for the interpreter), %u mismatched, %u not compiled natively, %u outside or unfinished, %u undefined-only",
          s + 1, p ? "set to a control register" : "left at random", smGenerated[s][p], smCompared[s][p], smBailed[s][p], smMismatched[s][p], smNotCompiled[s][p], smOutside[s][p], smUndefined[s][p]);
  }

  // Which instruction handlers that have an emitter never came up. The
  // numbers are positions in the Handlers enum (Handlers.h).
  std::string missing;
  unsigned numCovered = 0, numEmittable = 0;
  for(uint32 h = 0; h < kNumHandlers; h++)
  {
    if(!emitHandlers[h])
      continue;
    numEmittable++;
    if(handlerRuns[h])
      numCovered++;
    else
    {
      char buf[16];
      snprintf(buf, sizeof(buf), " %u", h);
      missing += buf;
    }
  }
  Log("Arm64 JIT difftest: %u of %u handlers with an emitter were exercised%s%s", numCovered, numEmittable, missing.empty() ? "" : "; not exercised:", missing.c_str());

  if(&mpe.vdmaptrb != &mpe.mpectl + kNumControl - 1)
    Log("Arm64 JIT difftest: single packets and turns: cannot run (the control registers are not where the test expects them)");
  else
  {
    const uint32 savedCommRequests = nuonEnv.pendingCommRequests;
    TestPackets(mpe, mem, trials, seed);
    TestTurns(mpe, mem, halt, trials, seed);
    nuonEnv.pendingCommRequests = savedCommRequests;
  }

  // The machine is not put back as it was: the test is for a process that
  // exits afterwards (tools/a64_difftest_host.c), not for a game session.
  nuonEnv.compilerOptions.bArm64NativeCode = true;
  a64ChainPackets = savedChainPackets;
  nuonEnv.executePlayerFlash = savedFlash;
  mpe.nativeCodeCache.Flush();
  mpe.instructionCache->Invalidate();
}

#endif // USE_A64_JIT
