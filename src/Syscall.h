#ifndef MPE_SYSCALL_H
#define MPE_SYSCALL_H

#include "basetypes.h"

uint32 GetInterruptWaitMask(uint32 mpe);
void RestoreInterruptWaitMask(uint32 mpe, uint32 mask);
void ExecuteSyscall(MPE &mpe, const uint32 syscall);
void Syscall_InterruptTriggered(MPE &mpe);

#endif
