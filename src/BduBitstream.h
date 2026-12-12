#ifndef NUANCE_BDU_BITSTREAM_H
#define NUANCE_BDU_BITSTREAM_H

#include "basetypes.h"

// Bit shifter shared by the VLD DMA channels on MPE1 and the BDU on MPE2.
class MPE;
bool UseBiosBitstream();
void BduReset();
void BduRefreshFlags(MPE& consumer);
void BduMotionDma(uint32 flags, uint32 base, uint32 x, uint32 y);
void BduReceivePacket(const uint32 words[4]);
void BduService();
uint32 BduRead(uint32 reg);
void BduWrite(uint32 reg, uint32 value);

#endif
