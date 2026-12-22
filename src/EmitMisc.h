#ifndef EMITMISC_H
#define EMITMISC_H

#include "basetypes.h"
#include "X86EmitTypes.h"
#include "InstructionDependencies.h"

class MPE;
struct InstructionEntry;
struct Nuance;
class NativeCodeCache;

#ifdef USE_A64_JIT
#define A64_LINK_NONE (1U)    // no branch: instruction addresses are even
#define A64_LINK_DYNAMIC (3U) // a branch to an address that only pcfetchnext has
#endif

struct EmitterVariables
{
  MPE *mpe;

  InstructionEntry *pInstructionEntry;
  uint32 scalarRegDep;
  uint32 miscRegDep;
  uint32 scalarRegOutDep;
  uint32 miscRegOutDep;

  // Set by SuperBlock::EmitCodeBlock for each packet: how many of the block's packets have not run
  // if the block leaves this one to the interpreter, itself and those after it.
  // Emit_LeavePacketToInterpreter takes them off the MPE's packet count, which was made for the whole
  // block when it began. 0 for the code of a packet on its own: its caller sees to the count.
  uint32 packetsLeft = 0;

  // Currently forced to false (set in SuperBlock::EmitCodeBlock, but never updated).
  // The 'if(vars->bCheckECUSkipCounter)' guards in EmitECU.cpp would emit a runtime-
  // "skip this ECU op if a prior branch is still in its delay window"-check,
  // mirroring the IL path's per-op 'if(!ecuSkipCounter)' guards. They are unused
  // because FetchSuperBlock bails native compilation when delay-slot packets
  // contain ECU ops, eliminating the case those guards would handle. See
  // comment block at the top of SuperBlock::EmitCodeBlock for a full explanation
#ifdef USE_A64_JIT
  // Set by SuperBlock::EmitCodeBlock for a branch that sits in the second
  // delay slot of a conditional branch (see FetchSuperBlock).
  bool bCheckECUSkipCounter = false;
  // Set by SuperBlock::EmitCodeBlock while it emits a packet whose branch may leave the
  // block early: how many of the block's packets have not run by then. Emit_ExitBlock
  // takes them off the MPE's packet count, which was made for the whole block when it began.
  uint32 a64ExitNotRun = 0;
  // Set by SuperBlock::EmitCodeBlock for each packet: how many of the block's packets come after it.
  // The MPE's packet count has them already, so what tells the time in the block takes them off.
  uint32 a64PacketsAfter = 0;
  // Set while it emits a delay-slot packet of a branch that may already have been taken
  // (ecuSkipCounter 1, the native convention: one step for the dispatcher to resolve it):
  // 2 for the first slot, 1 for the second. A block that leaves from inside such a packet
  // (the bail to the interpreter, which runs that packet and then the other slot) leaves
  // the branch as the interpreter would have it, as it is to be found at the next turn:
  // pending for as many packets as are still to run, plus the one the dispatcher takes off
  // at the end of this turn. Emit_ExitBlock does the multiplication: 1 becomes 3 or 2.
  uint32 a64ExitSlotBump = 0;
  // Set where a block leaves at the end of a branch's delay slots: the address after the last packet
  // run (past a no-op slot that the block leaves out). 0: after the packet that leaves.
  uint32 a64ExitInLine = 0;
  // Set by SuperBlock::EmitCodeBlock where a block that leaves may go straight on to the next one:
  // for a block that can do so (a64Linkable), the target of the instruction's branch, if it has one.
  bool a64Linkable = false;
  uint32 a64LinkTarget = A64_LINK_NONE;
#else
  static constexpr bool bCheckECUSkipCounter = false;
#endif
};

inline x86BaseReg GetScalarRegReadBaseReg(const EmitterVariables* const vars, const uint32 regIndex)
{
  return (vars->scalarRegDep & SCALAR_REG_DEPENDENCY_MASK(regIndex)) ? x86BaseReg::x86BaseReg_edi : x86BaseReg::x86BaseReg_esi;
}

inline x86BaseReg GetScalarRegWriteBaseReg(const EmitterVariables* const vars, const uint32 regIndex)
{
  return x86BaseReg::x86BaseReg_esi;
}

inline x86BaseReg GetMiscRegReadBaseReg(const EmitterVariables * const vars, const uint32 regIndex)
{
  const uint32 mask = !regIndex ? DEPENDENCY_FLAG_ALLFLAGS : MISC_REG_DEPENDENCY_MASK(regIndex - 1);

  return (vars->miscRegDep & mask) ? x86BaseReg::x86BaseReg_edi : x86BaseReg::x86BaseReg_esi;
}

inline x86BaseReg GetMiscRegWriteBaseReg(const EmitterVariables * const vars, const uint32 regIndex)
{
  return x86BaseReg::x86BaseReg_esi;
}

inline int32 GetMiscRegEmitDisp(const EmitterVariables * const vars, const uint32 regIndex)
{
  return regIndex*sizeof(uint32);
}

inline int32 GetScalarRegEmitDisp(const EmitterVariables * const vars, const uint32 regIndex)
{
  return -((32 - (int32)regIndex) * ((int32)sizeof(uint32)));
}

// Stands in an ALU handler where the flags of the result begin. On Arm64 they go to cc
// in one read and one write, and the handler is done; elsewhere the code that follows
// does it. 'flags' are those that the instruction has, the rest is as for A64_StoreFlags.
#ifdef USE_A64_JIT
#define A64_ALU_FLAGS(flags, ...) do { vars->mpe->nativeCodeCache.A64_StoreFlags(vars->miscRegOutDep & (flags), __VA_ARGS__); return; } while(0)
#else
#define A64_ALU_FLAGS(flags, ...)
#endif

void Emit_ExitBlock(const EmitterVariables * const vars);
void Emit_LeavePacketToInterpreter(const EmitterVariables * const vars);
void Emit_NOP(EmitterVariables * const vars, const Nuance &nuance);
void Emit_SaveRegs(EmitterVariables * const vars, const Nuance &nuance);
void Emit_StoreMiscRegisterConstant(EmitterVariables * const vars, const Nuance &nuance);
void Emit_StoreScalarRegisterConstant(EmitterVariables * const vars, const Nuance &nuance);

#endif
