#ifndef coffH
#define coffH

#include "basetypes.h"
class MPE;
uint32 LoadCoffImage(uint32 target, const uint8 *image, uint32 available, bool boot, bool validateOnly);
void MemLoadCoffX(MPE &mpe);

#endif
