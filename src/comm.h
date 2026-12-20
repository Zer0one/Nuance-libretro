#ifndef commH
#define commH
#include "basetypes.h"

#define COMM_RECV_BUFFER_FULL_BIT (1U << 31)
#define COMM_RECV_DISABLE_BIT (1U << 30)
#define COMM_DISABLED_BITS (3U << 30)
#define COMM_SOURCE_ID_BITS (0xFFU << 16)
#define COMM_XMIT_BUFFER_FULL_BIT (1U << 15)
#define COMM_XMIT_FAILED_BIT (1U << 14)
#define COMM_XMIT_RETRY_BIT (1U << 13)
#define COMM_LOCKED_BIT (1U << 12)
#define COMM_TARGET_ID_BITS (0xFFU)

#define COMM_ID_VDG (0x41)
#define COMM_ID_AUDIO (0x43)
#define COMM_ID_DEBUG (0x44)
#define COMM_ID_MISC_IO (0x45)
#define COMM_ID_MAIN_DMA (0x47)
#define COMM_ID_EXTERNAL_HOST (0x48)
#define COMM_ID_BDU (0x49)
#define COMM_ID_CDI (0x4a)
#define COMM_ID_SPB (0x4b)

extern void (*onMissingCommDevice)(uint32 sender, uint32 target);
bool DiscDriveHasModeledLeadIn();
bool DiscDriveCdiModelled();
void ResetAriesScanout();
class StateIO;
void TransferAriesScanout(StateIO &io); // save states
void WriteAriesRasterTiming(uint32 reg, uint32 data);
bool StartAriesControllers(uint32 word);
uint32 AriesControllerStatus();
bool WriteAriesAudioDma(uint32 reg, uint32 data);
uint32 ReadAriesAudioPointer();
bool AccessAriesTimer0(uint32 reg, bool write, uint32 &value);
uint32 GetCommTransmitter();
void RestoreCommTransmitter(uint32 id);
void DoCommBusController(void);
// A receive buffer emptied by reading commrecv3 takes the next packet only once that packet has
// crossed the comm bus. These give the first cycle at which MPE mpe can receive again.
void CommRecvBufferEmptied(uint32 mpe);
uint64 CommRecvReadyCycle(uint32 mpe, uint64 cycle);
// When each MPE last emptied its buffer: the machine cycle of the read, after the waits of its turn.
// Part of the state; zero in a new scheduler epoch.
uint64 (&CommRecvReadCycles())[4];

#endif
