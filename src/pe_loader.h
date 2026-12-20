#ifndef PE_LOADER_H
#define PE_LOADER_H

#include "basetypes.h"
#include "AriesDisplayDma.h"
#include <memory>
#include <string>

class MPE;
class StateIO;
class CdMedium;
class DiscSource;

// Presentation engine (PE) from a player firmware image.
//
// Programs that play DVD video clips (libmovie _PlayClip) call LoadPE and SecureForPE, then the
// PE API at $80008000 (EnterPE, PresentVOB, IsPresenting, ...), and BiosResume when they are done.
// If [PresentationEngine] in nuance.cfg names an unpacked PE COFF image, LoadPE loads it and the
// API calls go to the PE itself; otherwise LoadPE does nothing and the built-in PE stubs answer.
// The PE reaches the player hardware through the HAL jump table at $80006000, which is routed to
// handlers here, and the disc through the shared drive (DiscDrive.h).

// BIOS LoadPE
void PE_Load(MPE &mpe);
// Called by BiosResume: restore the state saved by PE_Load
void PE_Unload();
// Emulator reset or reload: drop the PE without returning to the program (the tables it
// replaced are restored, its timers, interrupts and display stop)
void PE_Reset();
bool PE_IsLoaded();

// Save states (LLE and HLE): the presentation engine and the display registers, written or put in
// place. After a rejected read the caller puts the state from before back.
void PE_TransferState(StateIO& io);
// The host pictures that the PE gives the display (video.cpp), as a number in a saved state: 0 none
uint32 PE_HostPicture(const uint8* pixels);
const uint8* PE_HostPicturePixels(uint32 picture);

// HAL jump table entries jump to ROM_HAL_BASE + 8 * index
#define ROM_HAL_BASE (0xF0010000U)
#define HAL_ENTRIES (256U)
inline bool PE_IsHalAddress(const uint32 address) { return (address >= ROM_HAL_BASE) && (address < ROM_HAL_BASE + (HAL_ENTRIES << 3)); }
void PE_CallHal(MPE &mpe, const uint32 address);
// HAL jump table entries to the HAL support (the drive), at boot
void PE_InitHALJumpTable();

// Communication bus packet from an MPE to the miscellaneous IO interface ($45), the DMA
// controller ($47) or the CDI ($4A) while the PE is loaded. Returns false if the packet is not handled here.
bool PE_CommDevice(const uint32 source, const uint32 target, const uint32 packet[4]);

// The display registers that the player software sets, however it was started: with PE_Load, or by
// its own boot code (the Samsung firmware in LLE, which hands its packets over from comm.cpp).
// The registers in a packet to the VDG ($41) or the DMA controller ($47)
void PE_SetDisplayRegisters(const uint32 target, const uint32 packet[4]);
void PE_ResetDisplay();
// A VDG register by its mode 2 number, and the fetch registers of a display channel of the DMA
// controller (0 main, 1 OSD, 2 subpicture, 3 highlight)
uint32 PE_VDGRegister(const uint32 reg);
AriesDisplayDma PE_DisplayChannelDMA(const uint32 channel);
// The first column and line of the full display. Line 0, the whole display whatever the window, while
// the raster is not the selected television system's (the player starts with 525 lines).
void PE_DisplayOrigin(uint32& column, uint32& line);
// Before a packet to the VDG changes the display's windows, in LLE. The firmware closes them below the
// picture and only then ends the field: the field keeps the windows the beam went through.
void PE_KeepWindows(const uint32 packet[4]);
bool PE_WindowsKept();
// At the end of each field in LLE: the main channel shows the film's MPEG frame (false, with
// nothing changed, if there is none), and the overlay channel the OSD, over the subpicture if any.
bool PE_ShowFilm();
void PE_ShowOverlay();

// Called by TriggerScheduledInterrupts while the PE is loaded.
// System timer 0: the PE programs it for a 90 kHz clock (its system time clock). This raises one
// timer 0 interrupt per elapsed timer period (machine clock) instead of the main loop's timer 0, each
// as soon as the previous one has been taken.
void PE_Pump();
// The machine cycle from which PE_Pump does something, if no MPE changes anything before; 0: at once.
uint64 PE_NextPumpCycle();
// The CD of a program on the Nuance BIOS, which plays it with HAL $6320 (Doom): the disc image it was
// loaded from, or an image of its folder, as a data CD. Null if there is none.
std::shared_ptr<CdMedium> PE_ProgramCd();
// Before a frame is drawn (the MPEs stopped): the main channel shows the frame the PE displays now.
// Once per field is not enough: MPE2 decodes into the frame displayed before, so a frame drawn
// after the PE moved on but before the next field's update would show a picture being decoded.
void PE_RefreshDisplay();

// MediaIoctl(GET_PHYSICAL), with a presentation engine ([PresentationEngine]): the shared drive takes
// the disc the PE reads this clip from. The program's disc image, where the file is where its file
// system puts it, or without one the file itself, from PE_DISC_FILE_SECTOR on.
void PE_SetDiscFile(const std::string& file);
// The disc sector (DVD physical sector number) of the first block of that file; PE_DISC_FILE_SECTOR
// for the built-in PE stubs and while the player runs
uint32 PE_DiscFileSector();
// A file without a disc image (a game's folder) as a disc: its sectors from PE_DISC_FILE_SECTOR on.
// nullptr if it can't be opened.
std::shared_ptr<DiscSource> PE_OpenFileDisc(const std::string& file);
// A clip's file without a disc image. DVD data starts at $30000. The PE works in these numbers, and
// at the end of a clip it may seek to $30000 plus a sector number of the next clip's own navigation
// data (relative to that clip): on a disc that lands before the file, where there is no video, and
// the presentation ends. With the file at sector 0 it would land in another clip.
constexpr uint32 PE_DISC_FILE_SECTOR = 0x30400;
// A whole DVD image: its sector 0 is disc sector $30000, the start of the data area, and the
// drive reads the control data zone of the lead-in as a pressed DVD-ROM has it
void PE_SetDiscImage(const std::string& file);

#endif
