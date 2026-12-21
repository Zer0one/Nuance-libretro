#ifndef MPEG_HW_H
#define MPEG_HW_H

#include "basetypes.h"

class MPE;

// MPEG decode hardware of the Aries chip (Aries 3 spec, "Macroblock Decoding Unit" and
// "Motion Compensation Unit"): the BDU (bit shifter, VLC decoder, de-zigzag, inverse
// quantizer, IDCT) driven by MPE2, fed with bitstream data by the VLD DMA of MPE1.
// Nuance is not cycle counted: bit shifter operations complete as soon as their input data
// is available, macroblock decoding completes after an approximate number of MPE2 cycles.

#define COMM_ID_BDU (0x49)

void MpegHW_Reset();

// MPE2 coprocessor registers $20501200 - $205013F0 (address relative to $20500000)
uint32 MpegHW_ReadBDU(const uint32 address);
void MpegHW_WriteBDU(const uint32 address, const uint32 data);

// MPE1 wrote one of its VLD DMA registers (vdmactla/b, vdmaptra/b)
void MpegHW_VldDmaWritten(const uint32 address);

// MPE1 changed its interrupt enables or cleared interrupts: re-assert vdmaready if a channel is idle
void MpegHW_AssertVdmaReady();

// Communication bus packet to the BDU (DZZ and IQ memory access)
void MpegHW_CommBDU(const uint32 source, const uint32 packet[4]);

// Motion predictor DMA command (main bus DMA type 2) in MCU mode: flags, SDRAM base, x, y.
// Returns the interrupts to raise on the requesting MPE when this command ends a batch.
uint32 MpegHW_MotionCommand(const uint32 flags, const uint32 base, const uint32 x, const uint32 y);
// The same command in pixel mode, reading: part of a frame goes to an MPE's memory (local) as type 0 pixels, the
// luma or the chroma. Any MPE can give it. Returns the longs that it takes on the bus.
uint32 MpegHW_PixelRead(const uint32 flags, const uint32 base, const uint32 xinfo, const uint32 yinfo, uint8 *local);

// Advance the BDU/MCU timers by the number of cycles MPE2 just executed
extern bool mpegHwBusy;
void MpegHW_Tick(const uint32 cycles);
// While mpegHwBusy: the tick that this many cycles reach does more than count them
uint32 MpegHW_CyclesToEvent();

// The coprocessor condition flags of MPE2 (cf0, cf1) are live BDU signals. Once the BDU
// is in use, mpegCoprFlags holds their current value; MPE2 re-applies it to cc after it
// executes, so a cc restored by an interrupt handler cannot keep a stale value.
extern bool mpegBduInUse;
extern uint32 mpegCoprFlags;

// Save states: write the decoder's state, or read it and, with apply, put it in place
class StateIO;
void MpegHW_TransferState(StateIO& io, const bool apply);

#endif
