# DVD player mode (NUON DVD player firmware)

Nuance can play DVD-Video disc images with the firmware of a real NUON DVD player, the Samsung
DVD-N501: the player's own application draws its menus, its presentation engine (PE) decodes the
disc, and Nuance models the hardware below them. This document describes how to use it and what
was learned about the firmware and the hardware it drives.

In the libretro core and the macOS app the **BIOS** option (`[System]` in the app) chooses how the
player runs. **Samsung DVD-N501 (Full Player Experience)** (`N501`), the default, called **LLE** in this
document (earlier Full), boots the whole firmware from reset on the board model. **Nuance BIOS (Game
Only)** (`NUON`) plays NUON games only, without a dump. **Nuance BIOS + Samsung Player**
(`NUON_PLAYER`), called **HLE** (earlier Fast), runs the player's presentation engine and application on
the emulator's BIOS and HAL. None falls back to another: what the selected one
lacks is refused with a notice. Only without the firmware's dump does `NUON` run in place of the other two, with a
notice.

## Using it

1. Get the N501 flash image: the 2 MB AT49BV1614 flash (board location NIC11) as the NUON reads it
   at `$F0000000`. It can be taken from Samsung's firmware update disc (see *The firmware ROM*).
2. Name it in `nuance.cfg`:

   ```
   [PlayerROM]
   c:/nuon/dvd-n501.nic11
   ```

3. Load a DVD-Video disc image (`.iso`, or anything Nuance unpacks to one). A disc with a
   `VIDEO_TS` directory starts the player instead of a game, unless its `NUON` directory holds a
   game: a NUON enhanced movie starts the player too, and the player starts the movie's NUON
   program (see *NUON enhanced movies*). Loading the ROM file itself starts the player without a
   disc.

The player keeps its settings (menu language, parental level and password, TV type and so on) in the
board's 256 byte EEPROM. The official project keeps them in a file next to the ROM, `<rom>.nv`, and
starts with the HAL's factory defaults without one. The libretro core and the macOS app keep one
writable player settings file too, the image of the board's EEPROM: in the core
`nuance/dvd-n501_xaa_ver1.2.nic11.nv` in RetroArch's save directory (beside the firmware when there
is none), in the app `<[PlayerROM] file name>.nv` in its data folder. On the first start it is made
from a dump of the board's EEPROM (`.nic5`; in the core `nuance/dvd-n501_xaa_ver1.2.nic5`, in the
app `[PlayerEEPROM]`), which is never written. LLE (the I2C EEPROM model, at the end of each page
write) and HLE (the HAL model's `NVWRITE` and `SISTORESETTINGS`) then read and write only that file.
A file that is not a valid 256-byte image is left alone, and the player's changes stay in memory,
with a notice. The player stores its settings when it is switched off: on the remote's POWER key
as key number 12 the player application calls `SISTORESETTINGS`, which writes them with their CRC,
and the picture goes dark; leaving the Setup, RETURN, OPEN or key number 11 store nothing. A Setup
change not followed by POWER is lost at the next start, as on the player. HLE writes the CRC the
firmware's store routine computes (`$8077047E`), so each mode reads what the other stored.

POWER is O on the keyboard and R3 on the RetroPad (`src/AriesBoard.cpp`, the core and the app).
The firmware starts storing within a tenth of a second of POWER (0.01 to 0.07 s of machine time in
the menus and during CD and DVD playback, LLE and HLE); in LLE the EEPROM's page writes go on for
about 0.2 s. The player is off once the writes stop for half a second of machine time (ten seconds
at most), or half a second after POWER without a store: a program that does not answer POWER, such
as a NUON game the player started, stores nothing, and a notice says so. Off is the standby the
front panel's power cut leaves: a black picture, no sound (the board's and the Nuance BIOS's), the
front display dark, and no key but POWER. POWER again switches the player on: it starts as at power
on (LLE: the board boots from reset; HLE: the content loads again) and reads the file. Before their
content closes (closing it, quitting, opening other content) or restarts (the core's Restart: POWER
off and on) the core and the app press POWER and run the player until it is off, as fast as the host
allows and for at most ten seconds of machine time and of host time: about half a second with the
player's menus or playback, 0.9 s with a NUON game that does not answer. At POWER the LLE firmware
sends the front panel state 10, then 11, then 0, and clears the numbers and the brightness; the
panel's own picture for states 10 and 11 is not known (no dump of its microcontroller), and the
model shows them dark. The owner's manual names only the STANDBY/ON indicator, lit in standby: the view
of the panel's state has it (`SamsungFrontPanelView::standby`), from the player's power state.
Without a valid dump the file begins from the HAL's factory settings (menu language English,
country US, parental password 9999) with the CRC the firmware checks and the settings version a
used XAA v1.2 player stores, `$8C` at byte `$15` (with the HAL's `$88` the firmware replaces the
settings with its own, NTSC whatever is selected), and the core shows a notice
(the app writes it to its log). The selected DVD region and TV system apply either way, and the
TV system is not written to the file. Game saves
in `FlashEEPROM.bin` are not touched: while the player runs, the flash shows the ROM and the save
contents stay aside.

The standard build accepts unencrypted discs. The Libretro build can also read protected DVD-Video packs with `NUANCE_DVD_CSS`, libdvdread and libdvdcss. The player software still handles disc navigation and video presentation.

### DVD region and TV system

The XAA v1.2 firmware is a US player: its HAL fixes the DVD regions to region 1 and the supported
material and TV systems to NTSC in every settings image it builds (`SILOADSETTINGS` and
`SILOADDEFAULTSETTINGS` OR the constant 1 into halfwords `$90`, `$92`, `$98` and `$9A`). Only the
TV system it outputs is a stored setting, at byte `$4A` of the EEPROM (0 NTSC, 1 PAL). The HAL
checks the stored settings with a CRC at bytes `$10`-`$11` (CCITT table from `$FFFF`, low byte
first, over bytes `$14`-`$9B`); with a wrong CRC the player puts back some defaults, NTSC among
them. With PAL stored and the HAL unchanged, the player refuses a PAL disc ("This disc cannot be
played").

With Nuance BIOS + Samsung Player or Samsung DVD-N501 (Full Player Experience) selected in RetroArch, **System → DVD Region (Restart)** and **DVD Video
System (Restart)** change the player as a region free firmware does. At the start the emulator
patches its copy of the flash: the HAL loads the chosen region mask (one region, or all eight for
**Region Free**) and, with **PAL (50 Hz)**, ORs NTSC and PAL into the supported material and
systems. With PAL the copy of the EEPROM the board reads also selects PAL output, with its CRC
updated (an EEPROM whose CRC already fails is left as it is). The patch table
in `src/hal_n501.cpp` lists each change with the HAL's bytes; if they differ the patch is not
applied and the log says so. **Firmware Default** leaves the firmware and the EEPROM as they are.
In HLE the HAL model builds its settings image with the same values. The files in the
system directory are never written. The same copy gets the corrections of the firmware's own faults
("Races in the firmware" below). The standalone app has the same settings as `[DVDRegion]`
and `[DVDVideoSystem]` in `nuance.cfg`.

The output follows the raster the firmware programs: the player starts in the TV system of its
settings, and a disc of the other system switches it (an NTSC disc with PAL selected plays at 480
lines and 60 fields/s). On the Italian Riddick release, select Region 2 or Region Free and PAL.
The film contains 25 frames/s and uses a 16:9 picture letterboxed within the player’s 4:3 output.

The libretro core takes `[PlayerROM]` from the `nuance.cfg` in the system folder's `nuance/`
subfolder, next to the BIOS files. The controller drives the player there, and the movies' NUON
programs too; the keyboard works the remote, with the keys below, in LLE and HLE.

### Races in the firmware

The XAA v1.2 firmware leaves some moments unprotected from its own interrupts. **Samsung DVD-N501:
Firmware Fixes (Restart)** (`[FirmwareFixes]` in the app) corrects them in memory: in the copy of the
flash with LLE (`N501PatchFirmware` in `src/hal_n501.cpp`), in the loaded presentation engine with HLE
(`N501CorrectPlayerText`; the power on faults do not concern it). The file is never written.
**Disabled (Original Firmware)** corrects nothing.

| Where | Fault | Seen to do harm | Corrected by |
| --- | --- | --- | --- |
| `$8076A6DC`, settings EEPROM | The handler is enabled before its state is written | Power on stopped on the logo | Enabled |
| `$80790980`-`$80790C78`, start, stop, read and write an MPE | The word `$20100C80`, which carries each value, is in reach of the interrupted program's stack | Power on: an MPE started at a wrong address | Enabled |
| `$20300268`, MPE1 | The notice that starts the picture is sent once, even if MPE3's buffer is full | Power on with a black screen | Enabled |
| `$805E63FC`, audio CD (not a race) | Waits for a track number that the disc does not give in the pause before a track | A CD resumed there stayed silent | Enabled |
| `$805E1166`, disc command 29, 6 arguments | The number, which starts the command, is written before the arguments | A game's start went back to the player's menu (Doom) | Enabled |
| `$805E0B00`, command 11, 1 argument | The same | No | Aggressive |
| `$805E0ECA`, command 22, 1 argument | The same | No | Aggressive |
| `$805E0FA8`, command 23, 2 arguments | The same | No | Aggressive |
| `$805E105A`, command 26, 2 arguments | The same | No | Aggressive |
| `$805E1106`, command 28, 3 arguments | The same | No | Aggressive |
| `$805E11E0`, command 30, 4 arguments | The same | No | Aggressive |
| `$805E1294`, command 32, 1 argument | The same | No | Aggressive |
| `$805E12E8`, command 33, 2 arguments | The same | No | Aggressive |
| `$805E1344`, command 34 (read), 3 arguments | The same | No | Aggressive |
| `$8076EB92`, list of free serial messages | A timer interrupt at `$8076EBBE` can take the same message | Doom stopped at the logo; the front panel model now ignores the second, malformed message | No |
| `$80790C7C`, wait for an MPE | Reads its answer from `$20100C80` too | No | No |
| `$8065D23E`, VLM-2's effect bank, code run by MPE2 at `$2030066E` (not a race) | An object smaller than a pixel is drawn in tiles of 0 pixels, and the loop over them never ends | VLM-2 stood still for 5 s on effect 139 of a test audio CD, then the player's watchdog restarted its renderer with another effect | No: the code has no room for the test next to its cap of 32 pixels |

The other 24 disc commands write the number last, or have no arguments.

### Controls

The player takes the NUON controller, so Nuance's controller mapping drives it:

| Button | Player |
|---|---|
| D-pad | move in menus |
| A | ENTER |
| B | RETURN (the manual says EXIT) |
| START | play / pause |
| C-up (RetroPad X) / C-down (L2) | next / previous chapter or track |
| C-left (Y) / C-right (R2) | search back / forward |
| NUON (Select) | the player's NUON menu (enhanced disc, applications) |
| NUON + L | DISPLAY |
| NUON + R | the Setup menu |
| NUON + L + R | OPEN/CLOSE |
| L3 | DISC MENU, in the libretro core |
| R3 | POWER (off and on), in the libretro core |

The firmware gives the NUON controller's buttons these functions, the combinations too; L3 and R3 are
not on that controller, and the core sends the remote's keys for them. With a BIOS value that has the
player, Quick Menu → Controls names each button with its function.

The keyboard also works the player's IR remote, while the player runs (both window frontends and
the libretro core, where the number row gives the digits too):

| Key | Remote |
|---|---|
| Numpad 0-9 | digits |
| Enter | ENTER |
| Backspace | RETURN |
| Space | PLAY |
| Home | TITLE MENU |
| M | DISC MENU |
| End | STOP |
| Page Up / Page Down | previous / next chapter |
| [ / ] | fast reverse / fast forward |
| U | SUBTITLE |
| L | AUDIO |
| G | ANGLE |
| I | DISPLAY |
| Z | ZOOM |
| P | SETUP |
| C | CLEAR |
| O | POWER (off and on) |

The remote's arrow keys are the controller's D-pad.

### NUON enhanced movies

Four DVDs came out with NUON features: The Adventures of Buckaroo Banzai Across the 8th Dimension,
Bedazzled, Dr. Dolittle 2 and Planet of the Apes. Each holds `NUON/nuon.run` next to `VIDEO_TS`: VM
Labs' own DVD navigator (the same player code as the N501's application, with the NUON features
added), signed with a "Bles" header like a game's. Byte 6 of that header is 1 for an enhanced movie
and 0 for a game; the player reads it after mounting the disc, shows "NUON Enhanced Movie" and
calls the BIOS's `LoadGame("/udf/NUON/nuon.run")`. Nuance's `LoadGame` (`PlayerROM_LoadGame`) reads
the file from the disc image, stops the PE and the other MPEs, resets the BIOS as at boot and starts
the program, keeping the player's firmware: the program's `LoadPE` gets the ROM's PE, which mounts
the disc again. The program reads `/udf/NUON/nuon.dat` (its menus, in the format of the player's
`ui.dat`) with `FileOpen`, which Nuance serves from the disc image.

It takes the remote through the HAL entry `IRGETEXTCONTROLEVENT`, which polls `IRGETKEY` and turns
the key into one of the navigator's control events with `IRGENERATEEXTCONTROLEVENT`. Nuance runs the
ROM HAL's own code for those two (`HAL_InstallROMEntries`: the HAL's sections from `$80760940` up,
and the two entries of its jump table); what they call goes to the HAL model.

Buckaroo Banzai's NUON features, all of which work: the menus show a centred 4:3 part of the 16:9
menus (pan-scan, the player's default TV setting), the remote and the controller work them, and from
SPECIAL FEATURES, *Enhanced NUON Features* opens the program's own menu with a video window:

- **Viddies**: three short programmes cut from the film (Jet Car 5:10, Gadgets & Gizmos 2:40,
  Commentary Digest 18:00), played in the window with captions.
- **Gamma Zooms**: three sets of production drawings (Jet Car Designs, Tour Bus Schematics, Complex
  88 Schematics); each drawing is shown, then zoomed into.
- **Scene Selection**: the chapters, each previewed in the window as it is selected.
- DISPLAY shows the program's own information panel (title, chapter, time, angle, audio, subtitle).
- During the film, ZOOM shows the program's zoom control and the NUON key its NUON menu (Exit
  Enhanced Mode, Available Applications).

Dr. Dolittle 2 runs the same program with its own `nuon.dat`: MENU skips the trailers to the
menu, and SPECIAL FEATURES, *NUON Enhanced Features* has Scene Selection, Viddies (seven), Gamma
Zooms and Hyper Slides (captioned stills); all of them work.

The PE decodes these in emulated time only with the NUON's own clock: run with `--cycles-per-us 54`
(nuance-cli), or the sound has gaps.

Bedazzled's program plays the film from its menus, with the chapters previewed in the window of Scene
Selection. In the film it searches forward at 2X, 4X, 8X, 16X, 32X and 64X and in reverse from 1X.
Measured in LLE at the drive's native speed, against the same frames in normal play: 4X is 4 times
normal speed, 2X is about 1.3, held back by the DVD's 1x data rate (1.8 with a drive at 2x), and 1X in
reverse is 0.7, every frame for 3 or 4 fields, whatever the speed of the drive and of the MPEs.

Rips made by copying the files and writing a new image (genisoimage) play, but the image must hold
the `NUON` directory: a copy of `VIDEO_TS` alone plays as a plain DVD.

### Test discs

The Blender Foundation's Sintel DVD (Creative Commons Attribution; `Sintel_NTSC.iso` of the
`sintel-dvd` item on archive.org) is a commercially mastered disc to test with: it boots to the
licence screen and the motion menu, plays the film letterboxed, and takes the remote's keys.

Two scripts in `tools/dvd` author small NTSC test discs with ffmpeg, ImageMagick, dvdauthor,
spumux and genisoimage (`make-test-dvd.sh`, `make-menu-dvd.sh`):
a 30 s title (test pattern with a timecode, 1 kHz AC-3 tone, chapters at 0:10 and 0:20), and a
disc with a two-button menu (framed by its subpicture highlight) leading to two titles with
subtitles. They play from boot to end, with picture, sound and subpictures; the menu is driven
with DOWN and A or the remote's ENTER, and TITLE MENU returns to it.

## The firmware ROM

Samsung's update disc (`NUON.CD`, a NUONROM-DISK with `nuon.n16` and a signed `nuon.run`) carries
the whole flash. The updater's data section holds, at offset `$B04`, a 2 MB image that it erases
and writes to `$F0000000` in one segment (its segment table is at the end of the data section,
`$80012024-$80212024`), followed by its own 32-bit YCrCb status screens. After an update the chip
holds exactly that image. It is a different release from the `dvd-n501_xaa_ver1.2.nic11` dump
MAME lists.

Layout:

| Flash | Contents |
|---|---|
| `$F0000000` | MPE boot stub, then DRAM and clock setup at `$F0000800` |
| `$F0000CC0` | BIOS data (copied to `$80780000`), names `hal`, `pe`, `target` |
| `$F0004200` | boot: copies the BIOS jump table (`$F00045C0` → `$80000000`) and the BIOS (`$F0006060`, `$1D414` bytes → `$80785000`), BIOS ROM version 1.3.52.00 |
| `$F0030000` | NUONROM-DISK directory; entries' offsets count from the directory |
| `$F0040000` | `hal`: Samsung HAL 1.3.52.00 (COFF, plain, keeps its source file names) |
| `$F0060000` | `pe`: VM Labs Presentation Engine 1.3.51.00 (COFF) |
| `$F00B0000` | `target`: Samsung's player application (COFF, about 820 KB of code) |
| `$F0120000` | `ui.dat`: the player's menus (149 files) |

COFF sections with flag `$00010000` hold raw deflate streams; their header size is the stored size
(the real BIOS loader at `$8079D85C` inflates them). `ui.dat` starts with `[4][0][end of names]`,
then 12-byte entries (name offset, data offset, size) up to the first name; bit 31 of the size marks
a zlib stream stored as `[length][stream]`. Its files: `.npx` images (720x480, 8-bit, palette named
in the header), `.nct` palettes (one byte, then 256 x Y, Cr, Cb, A), `.npg` pages, `.bbo` UI
scripts (`BOBO` bytecode), `.stg` strings (English, French, Spanish), `.ufn` fonts.

Real boot: the BIOS loads `hal` from the ROM and calls its init, then `$80006018` and
`$80006088`/`$80006090`, loads `target` and jumps to it. `target` calls `LoadPE`, and the BIOS
routine at `$F00044F0` loads `pe` from the ROM.

## How Nuance runs it

Nuance keeps its own BIOS. `ResolveGameFile` returns the ROM for a video disc, `LoadNuonRomFile`
boots `target` from it (`player_rom.cpp`), and `LoadPE` loads the ROM's `pe`. The HAL is not run:
its jump table at `$80006000` goes to the emulator's HAL model (`hal_n501.cpp`), which stands for
the chips it drives. What the player needed besides:

- the flash at `$F0000000` showing the ROM: the player asks `FileIoctl(fd, $30000, &address)` for
  the flash address of `/rom/ui.dat` (default `$F0120000`) and reads its menus from there with
  linear DMA;
- `/rom/<name>` files from the ROM directory;
- the default display the BIOS sets up before a program starts (`VidConfig(NULL, NULL, NULL)`);
- `FindName` (the player looks for `app` entries in `/`: none);
- the BIOS settings calls, which the real BIOS passes to the HAL;
- the PE's video and drive hardware below (see *Presentation engine*).

### Speed

Timers, video fields, audio and the drive follow one clock, the scheduler's 54 MHz cycles
(`src/MachineScheduler.cpp`). While the PE, a disc drive or the Samsung firmware runs, a host that
cannot execute 54 million packets a second on each MPE slows the whole machine down: the disc plays
slowly but complete. A game on the Nuance BIOS keeps real time instead: its clock keeps up with host
time, at most 4 ms behind, and its MPEs run fewer packets.

Slowing only the MPEs down, while the rest of the machine stays closer to real time, was tried and
removed: the player's decoders do not keep up. With MPEs at 18 MHz the Riddick DVD lost about 12%
of its intro, and with the modelled HAL the intro also started again. At 27 MHz, tried with the
modelled HAL only, nothing was lost.

A player below real time has video fields longer than the frontend's frames. The libretro core then
returns to the frontend on time in the middle of a field, repeats the last picture, and gives what a
finished field leaves of the frame to the next one.

### Video decoder

**System → Samsung DVD-N501: DVD Video Decoder** (`[DVDVideoDecoder]` in `nuance.cfg`) chooses who decodes the film's
pictures. **MPEG Hardware**, the default, is the model of the chip in `src/mpeg_hw.cpp`, with the
firmware's MPEG driver on MPE2. **FFmpeg (Faster)** (`src/MpegFfmpeg.cpp`, in builds with
`NUANCE_DVD_PLAYBACK`) takes the macroblocks over, in HLE and LLE and for Video CDs too:

- FFmpeg reads the bits that the bit shifter receives. The driver still runs, reads the headers and
  decodes the first coded macroblock of each picture, which tells where the picture goes in SDRAM.
  The bit shifter then goes on at the start code behind the picture's slices, and the driver reports
  the picture as usual. FFmpeg's picture is in SDRAM by then.
- No firmware address is used. Navigation, menus, sound, subpictures, the information panel and the
  timing of the pictures stay the firmware's.
- FFmpeg takes every picture; the chip model never decodes one in its place. A picture FFmpeg cannot
  decode, before a sequence header or without the reference pictures it needs (after a search),
  leaves the frame as it was, as FFmpeg handles such a stream. Frames coded as two field pictures,
  which no test disc has, are not handled yet: a notice says so once ("Field-coded MPEG-2 pictures
  not supported with DVD Video Decoder: FFmpeg"). A build whose FFmpeg has no MPEG-2 decoder decodes
  no pictures with this setting and says so.
- The setting can change while a film plays.

On an Apple M4 the Riddick film plays at 70% of real time in HLE and 72% in LLE, against 56% and
59%. In 1989 pictures of Riddick, Bedazzled and the Pulp Fiction Video CD the two decoders differ by
at most 3 levels out of 255. In the Riddick intro sound and picture have the same offset with both.

## HAL

Entry names are VM Labs' (`hal.dis` in the repository root lists them; the PE build differs but
the table layout is the HAL API). The N501 HAL's own table is in `romtext` at `$80760100` and is
copied to `$80006000` at init.

Modelled:

| Entries | Model |
|---|---|
| `SIGETSETTING`, `SISETSETTING`, `SIGETSETTINGLENGTH`, `SILOADSETTINGS`, `SISTORESETTINGS`, `SILOADDEFAULTSETTINGS`, `SIGETSTATUS` | settings image and EEPROM (below) |
| `NVREAD`, `NVWRITE`, `NVGETSIZE`, `NVGETSTATUS` | 256 byte EEPROM in `<rom>.nv` |
| `TRAYGETSTATUS` | 1 open or 2 closed, the shared drive's tray (3 opening and 4 closing are not used) |
| `TRAYOPEN`, `TRAYCLOSE` | open and close the shared drive's tray, as MIC2 commands 07 and 08 do in LLE; closing loads the disc selected in Disc Control |
| `TRAYNUMOFDISC` | 1 |
| `DRIVEGETDETECTEDDISKTYPE` | 0 for DVD, 1 for dual-layer DVD, 2 for CD-DA, 3 for Video CD, -2 for an open or empty tray |
| `DRIVEDETECTDISKTYPE`, `DRIVEGETSTATUS` | done, ready (0; >0 is busy) |
| `DRIVECONTROL` | CD commands 3–5 rewind the TOC, read its next entry and report the current Q position. DVDs return `$FF` for command 4 |
| `DRIVESEEKPHYSICAL` | the HAL's own CDI writes, then the shared drive seeks (below) |
| `DRIVECONFIGURECDI` (`$6340`) | the mode (1 audio CD, 2 data CD, else DVD) and the HAL's audio input 2 writes for it |
| `DRIVESEEKABSOLUTE` (`$6320`) | -3 without a CD mode; else the HAL's CDI reset, the shared drive plays a CD from an absolute address, and flags bit 0 sends the data through the CDI to MPE r3 |
| `$6328`/`$6330` (stop, pause), `$6388` (the HAL's CDI soft reset) | the shared drive stops |
| `IRGETEXTCONTROLEVENT`, `IRGENERATEEXTCONTROLEVENT` | the ROM HAL's own code (*NUON enhanced movies*) |
| `HALGETTIMER`, `HALSETUP` | the PE's clock (from #124) |

Every other entry answers 0 and is reported once on stderr.

### Compact Discs in RetroArch

Select **Nuance BIOS + Samsung Player** (HLE) or **Samsung DVD-N501 (Full Player Experience)** (LLE) and open the CHD directly. Both accept
Red Book CD audio and White Book Video CD images with raw Mode 2 tracks.
The drive exposes the track table, pregaps, lead-out and Q-channel position.
It sends CD audio as stereo PCM through Aries AIN2. For Video CD it feeds the
XA sectors through the CDI and the Samsung firmware decodes the MPEG-1 stream.
Both use 44.1 kHz output. The MPEG sequence supplies the source picture size.

### Settings

32 settings (`sis` 0-31) live in a 156 byte image; the N501 HAL's layout (length, offset):

```
 0: 4 $00   1: 4 $0C   2: 1 $10   3: 1 $11   4: 1 $12   5: 1 $13   6: 1 $14   7: 1 $15
 8: 6 $18   9: 6 $1E  10: 2 $24  11: 2 $26  12: 2 $28  13: 2 $2A  14: 1 $2C  15: 1 $2D
16: 2 $2E  17: 2 $30  18: 2 $32  19: 2 $34  20: 2 $36  21: 4 $38  22: 2 $3C  23: 80 $40
24: 2 $90  25: 2 $92  26: 1 $16  27: 1 $17  28: 1 $3E  29: 4 $94  30: 2 $98  31: 2 $9A
```

Image bytes 4-143 are EEPROM bytes 16-155 (`NVREAD(buf + 4, 16, 140)`); the HAL sets bytes 0-3
(`$00000100`) and 144-155 itself. Defaults (`$807704F8`): `$08`=12, `$09`=`$88`, `$0C`-`$0F`=0,
`$10`=0, `$11`=15, `$12`=`$30`, `$13`=0, `$14`=1, `$15`-`$17`=0, `$24`='en', `$26`=0, `$28`='US',
`$2A`=15, `$2C`=0, `$2D`=2, `$2E`=`$4800`, `$30`=`$FFFF`, `$32`=0, `$34`=`$FFFF`, `$36`=0,
`$38`='9999' (the parental password, EEPROM `$44`), `$3C`=`$FFFF`, `$3E`=0; the rest `$FF`. A
blank EEPROM makes the player ask for the parental password at every disc.

The BIOS settings calls (137-142, 148) pass through to these; setting numbers with `$71` in the
top byte are the BIOS's own.

### Controllers

The firmware finds a controller on the serial bus (Polyface), reads what kind it is and then, every
field, its buttons (operation 0x30), the analog channels of its kind (0x34 and 0x35) and its two
quadrature counters (0x32, two bytes, running counts that go to `spinner1` and `spinner2` as they
are). The kind is three bytes: analog channel 0 and the operations 0x25 and 0x31. A table at
$807812CC in RAM (XAA v1.2), with rows of 20 bytes, turns them into the controller's properties and a
name, about 60 kinds from "Game Pad - Original Prototype" to "Pachinko Controller". The core presents
two (`src/AriesControllerBus.h`):

| Bytes | Name in the firmware | Properties |
|---|---|---|
| B9 80 80 | Game Pad - Extended | $1F: buttons, D-pad, L/R, C buttons, one stick |
| B9 80 40 | Analog Game Pad w/Quad Spinner Paddle | $101F: the same with a spinner |

The bytes 9D C0 C0, which the core gave before, are "Dual Analog Game Pad w/Quad Spinner Paddle"
($103F). The bytes of several kinds are in the source of the
[joypad-os](https://github.com/joypad-ai/joypad-os) adapter; the names and properties were read in the
firmware. The kind is read only when a controller is found. One that changes has to be found again:
the core lets it forget its address on the bus, the firmware sets the changed bit and Tempest 3000 asks for
START. So the spinner cannot come and go while it turns, as it does with the Nuance BIOS.

Tempest 3000 accepts a controller that has a D-pad, a stick or a spinner (mask $1012). If there is a
spinner it takes the starting level and the initials from it and not from the D-pad; both move the
claw. Of the ten games at hand it is the only one that reads the spinner, and none reads the mouse,
the trackball or the second stick (reads of the controller's data traced in menus and play).

The firmware's Controller array is at $807B844C (XAA v1.2), nine slots of 16 bytes as in the Nuance
BIOS (where it is at $807FFF70); the port 1 pad is slot 1 and the port 2 pad slot 5. Its controller
scan ($8078AA20, flash $BAC0) runs at power on and again later (three more times in the first 20 s of Merlin Racing);
after the slots it marks slot 0 present and gives it the infrared remote's properties, $100003
(remote, buttons, D-pad), whether or not a key came from the remote. The remote's keys do not go
through that slot: they reach the firmware through the front panel. Merlin Racing counts the present
slots, so in Arcade it offers a second player ("Press Start") with one pad; with the Nuance BIOS
slot 0 is empty and the box needs a second pad. **Samsung DVD-N501: Infrared Remote (Restart)** →
**Not Connected** (`[N501Remote] NotConnected` in the app) turns the scan's two stores to slot 0
(flash $BAF6 and $BB08) into nops in the copy of the flash, so the slot stays empty.

### IR remote

The HAL decodes the remote's signal into a key number from 0 to 79. `IRSETMODE`/`IRGETMODE` keep
a mode (the PE uses 1, the BIOS 3; both get the same key numbers), `IRGETSTATUS` returns 1 when a
key is waiting, `IRGETKEY(buf)` stores 2 bytes (flags, key number) and returns 0, or -1. The PE
polls it, logs `IR_Mgr: IR Key = %02x %02x` and hands the player application a control event; the
application does not read the remote or the controller array itself (the PE reads controller 1
for the NUON controller). The BIOS polls the remote too, for programs: it turns flag bit 7 into a
release and the key number into `remote_buttons` (`IR_*` bits of the SDK's `joystick.h`) and
controller buttons of controller 0, from two tables in the boot block.

Key numbers: 0-9 digits, 11-12 POWER (12 switches the player off), 13-14 OPEN/CLOSE, 15 STOP, 16 PLAY (START), 17/18
previous/next chapter, 19/20 fast forward/reverse, 21/22 slow forward/reverse, 23 RESUME, 24
DISPLAY, 25-28 up, down, left, right, 29 ENTER (A), 30 CLEAR, 31 RETURN (B), 32 SETUP, 33 TITLE
MENU, 34 DISC MENU, 35 ANGLE, 36 SUBTITLE, 37 AUDIO, 38 STEP, 40 STROBE, 41 REPEAT, 42 REPEAT A-B,
44 BOOKMARK, 45 ZOOM (zoom in and out with 71 and 54), 46 3D SOUND, 47 NUON, 49 VOLUME, 54 S.FIT,
70 V.L.M. (audio CDs only), 71 DIGEST. The ones from 38 to 46, 54, 70 and 71 were found by sending
each number to the player in LLE and reading its screen. 52 is no key of the owner's manual: it shows
"All Setup values will be reset to factory settings. Your player will be shut off." and does so. 53
is refused during a CD and does nothing visible during a film.

Nuance's model queues one key number for each key press (`RemoteKey`, called by the window
frontends, and the libretro core) and returns flags 0. In LLE the firmware's own HAL
reads the remote: the front panel's microcontroller sends it a code for each key through the board's
serial bus, and the HAL turns it into the key number with a table at `$80777C5C`. The core sends
the code for each key number, from the inverse of that table (`src/AriesBoard.cpp`).

### Front display

The player hands `FLUPDATE` its display state, a 68-byte structure, once per field; the HAL sends
the front panel a command for each part that changed since the last call, and keeps a copy.
`FLINSTALL` clears the copy, `FLSETMODE(1)` turns the updates on and `FLRESET` off. Nuance's model
(`src/SamsungFrontDisplay.cpp`, from the XAA v1.2 HAL's `FLUPDATE` at `$8076D05C`) sends the same
commands to the panel model LLE feeds from the serial bus, so the display is the
same in both modes. Offsets in the structure (big endian):

| Offset | Content | Panel command |
|---|---|---|
| 0 | structure size in bits 16-31 (above `$43`) | |
| 6 | disc type, shown as the panel's medium (1 DVD, 2 and 3 VCD, 4 CD, 5 SVCD): types 1, 8 and 9 as 1, 2 and 4 as 2, 3 as 3, 5 as 5, 6, 7 and 10 as 4 (10 lights MP3; 9 shows only stop, then play) | 2 (medium) |
| 7 | state: 1 close, 2 open, 3 stop, 4 play, 5 pause, 6 menu, 7 load, 8 setup | 0 |
| 8 | speed: byte 8 bit 0 reverse, bit 1 slow; byte 11 the rate | 7 |
| 13, 15, 16 | the disc's titles, chapters and length | `$0D` when the disc changes |
| 21, 23, 24 | title, chapter or track, time (in 1/75 s) | `$0C`-`$0E` by byte 28 |
| 29 | angle | 3 (indicators) |
| 30 | repeat (2 on a DVD shows as 3) | 4 |
| 33 | brightness: `$80` dims during playback, 0-7 dim | 8 |
| 52 | bit 14 3D sound, bit 16 HDCD (shown for 10 s), byte 55 the audio coding (5 MPEG, 6 LPCM, 7 Dolby Digital, 8 DTS) | 3, 6 |
| 60 | byte 60 = 1: send command byte 61 as it is, with the bytes from offset 64 (count in bytes 62-63, at most 4, last byte first) | |

## Presentation engine

### PE API

The PE's API is a jump table at `$80008000` in groups (SVC `$0000`, AUDIO `$0400`, CDA `$0800`, DVD
`$0C00`, DVDA `$1000`, NTC `$1200`, SVR `$1400`, VCD `$1800`, VIDEO `$1C00`). Some of the names in
`PresentationEngine.cpp` are guesses that don't fit the N501 player: `$0148` (`_API_FindDiskType`)
returns the PE's media mode (4 DVD, 5 dual layer DVD, 1 CD, 2 video CD; from the HAL disc type
through tables at `$8066DF74` and `$8066DF48`), and the player then calls `$0010`, `$0068` and
`$0288` (`_API_DVD_Mount`). The API functions post a function to the PE's worker
(`$80609C28`) and yield (`$20300ABA`, a software interrupt) until it is done.

### Drive and CDI

The PE reads the disc through the Coded Data Interface (comm bus `$4A`), which sends each sector
as 2064 bytes (ID, IED, CPR_MAI, 2048 data bytes, EDC) to the MPE the CDI configuration names
(bits 5-11; MPE 1 for the N501 PE). The first packet of a sector has `$20` in bits 16-23 of
`comminfo`.

- LLE and HLE use one drive and one CDI model (`src/DiscDrive.cpp`, `src/comm.cpp`). The
  drive passes the sectors at 1x on the machine clock (676 DVD sectors a second) from the sector it
  was asked for; the CDI hands a sector to its receiver only with READ SECTOR, post filter 4 and a
  matching sector number, or continuously with CSS control bit 2. In LLE the firmware's HAL
  programs the CDI and commands the drive through the MIC2 controller. In HLE the HAL model
  performs `DRIVESEEKPHYSICAL` (`$6318`, the HAL's `$8076D7A0`) with the HAL's own writes: r0 is
  the layer, r1 the sector, r3 the receiving MPE; flags bit 0 passes the sectors to it (CSS unit
  reset, configuration `$03BBC024` with the receiver, CSS control `$04` with flags bit 1 or `$24`
  DescrOff, register 0 = sector, post filter 4, register 3 = 2), `$1000` moves the drive and leaves
  the CDI as it is. The PE's own CDI packets reach the same model.
  While it waits for the first sector, the PE may give the same command again; while the drive
  is still on its way to that sector the HAL model leaves it going.
- With the Nuance BIOS the same drive and HAL model serve the programs that read their disc
  without the player. Doom plays its CD with `DRIVECONFIGURECDI` and `DRIVESEEKABSOLUTE`: the drive
  takes the disc image the program was loaded from (or an image of its folder) as a Mode 1 CD,
  each sector built around its 2048 bytes. A presentation engine loaded with `[PresentationEngine]`
  presents a program's clips from the disc image, at the sectors its file system gives
  (`MEDIA_IOCTL_GET_PHYSICAL`); without an image, the clip's file is the disc from sector
  `$30400` on. These replace andkrau's CD and DVD readers of `src/pe_loader.cpp`, whose HAL-facing
  names stay.
- The demultiplexer on MPE 1 (overlay `iram1dB`/`over1dB`, receive handler at `$20300412`)
  compares each sector's number (ID bits 0-23) with the one it expects (MPE 3 sends command
  `$E6`), and finishes a read when the sector after the last one arrives: a counted read gets
  that sector too. A packet with `$10` in bits 16-23 of `comminfo` aborts the sector in progress.
- `DVDDevice::Mount()` (`$805B25B6`) reads the physical format information from the control data
  zone (`$2F200`, retries at `$2F600` and `$2FA00`), then the copyright information at `$2F202`,
  and asks the CDI for the CPR_MAI of the last sector: CDI register 3 = 6, answered by a packet
  whose words 2-3 hold it (zero without CSS). Then it mounts UDF (anchor at disc sector `$30100`,
  LBA 256), looks for `/udf/NUON/nuon.run` (a NUON enhanced disc) and the `VIDEO_TS` files.
- Disc sectors: the data area starts at `$30000` (LBA 0). Nuance builds the lead-in's physical
  format information from the image size (DVD-ROM, 120 mm, one layer, data area `$30000` to the
  end of the image).

### Video

The PE programs the video display generator (`$41`) with mode 2 packets (long word 0 bit 30 set;
register in bits 24-29, data in bits 0-23; long words with bit 31 set are not register writes)
and the DMA controller (`$47`).

- VDG `vidCtrl1` (register 1): bits 0-4 main channel mode (16-19 MPEG), bit 7 main channel on, bits
  8-12 OSD mode (0 4-bit CLUT, 9 8-bit CLUT, 1 and 2 16-bit), bit 15 OSD on. Registers `$0F`/`$10`
  hold the OSD's horizontal start and end in quarter pixels, `$15`/`$16` its first and last line of
  a field; `$13`/`$14`/`$1A` the main channel's (from #124).
- VDG CLUT: mode 1 writes to registers `$200-$2FF` (Y, Cr, Cb, A); a CLUT pixel of 0, 0, 0 is
  transparent. The player's menus are an 8-bit CLUT OSD at `$4079AC00`.
- DMA controller register writes are long words with bits 30 and 31 clear: bits 28-29 the channel
  (0 main, 1 OSD, 2 subpicture, 3 subpicture highlight), bits 24-27 the register, bits 0-23 the
  data. Register 0 is the channel's base in units of 128 bytes, register 2
  the main channel's chroma map. MPEG frames rotate through five buffers (`$40521000`-`$4071C000`,
  chroma at luma + `$54600`, given in register 2). Register `$D` is the vertical step: lines of the
  frame fetched for each line shown, in units of 1/`$4000` (bit 0 a flag; `$4001` for a 4:3
  picture). A 16:9 picture on a 4:3 display is letterboxed: VDG `$13`/`$14` give a window of 180
  lines a field from line `$35`, register `$D` is `$5555`, and the PE moves the fetch on line by
  line (registers 8, 9, `$A` source line, `$C` interpolation phase). Register `$D` alone does not
  give the rows fetched: from one line of the field to the next they are the step times a whole
  number, 2 for a full screen and a letterbox (2.67 rows, step 4/3) and 5 for the chapter previews
  of Bedazzled (90 lines a field, 5.33 rows, step `$4444`). Nuance takes that number from the line
  list and scales the frame into the window as a whole, with black above and below.
- Pan-scan (a 16:9 picture filling a 4:3 display) and zoom show part of the frame's width: main
  channel register 8 bits 0-9 give the frame's line length in 16 byte units (45: 720 pixels), register
  `$B` bits 0-13 the pixels fetched from each line in pairs and bits 14-17 the column the fetch
  starts at in units of 8, and VDG `$02` scales them across the display (frame columns for each
  column shown, in 1/`$800`; `$600` for pan-scan) from the column VDG `$0D` gives (`$21F`, quarter
  pixels, is the display's first column). A centred pan-scan of a 720 pixel frame fetches 560 pixels
  from column 80.
- The BIOS's `VidConfig` (`$8078EDB8`) builds the same register lists from `VidChannel`s, which is
  where the meanings above come from.
- The player's screens and VLM-2 are pixmaps, not MPEG frames: main channel mode 2 (32 bits a
  pixel). The channel's fetch registers describe them completely, see below.
- The PE keeps a list of register writes sorted by video line and sends each at its line, moving
  the vertical interrupt line (`$12C`) on in every interrupt.

The PE builds several of these register writes with `or #n,<>#m,Sk` after an immediate extension
of 0, which llama writes for `n` from 16 to 31 (`or #25,<>#7,r3` is `8800 0000 9b23 b547`, giving
`$32000000`). Nuance took `n` as signed there, so those writes came out as `$F3FFFFFF`-style long
words with bit 31 set; it now takes the extension, as for the other immediate forms.

### Display channel fetch registers

`src/AriesDisplayDma.h` decodes these for the player's own pixmaps (its screens, VLM-2) in both
firmware paths; a film's MPEG planes are read by `ShowMpegFrame` (below). They come from the code that builds
them: the BIOS's register builder (`$8078E8E0`, called by `VidConfig`, with its filter table at
`$8066E0B4`) and the PE's line lists (`$805F6614`-`$805F6CCE`, `$805F7D82`-`$805F96C6`). "Seen"
means observed in the register writes but not explained by that code.

| Register | Bits | Meaning |
| --- | --- | --- |
| 0, 2 | 0-23 | base address / 128; register 2 the MPEG chroma plane |
| 8 | 0-11 | row distance in units of 16 bytes: 32, 8, 16, 4 pixels of types 1, 2 (and 5), 3, 4 (and 6); 16 of an MPEG plane. Bits 10-11 never seen set |
| 8 | 12-13 | 2 with the four-tap filter, otherwise 0 (probably the tap on the line itself) |
| 8 | 14-15 | rows filtered for a line, less 1: 0 none, 1 two-tap, 3 four-tap |
| 8 | 16-19 | `$F` from the BIOS. Bit 19 is clear in some MPEG line lists. Unknown |
| 9 | 0-2 | stream: 7 pixmap, 5 MPEG 4:2:0 planes, 1 bytes (a subpicture's, `$1801`) |
| 9 | 3-6 | MPEG: chroma phase of the line or field; 0 for a pixmap |
| 9 | 7-10 | pixmap: NUON pixel type; 9, 10 and 11 are the first, second and third 16-bit map of a buffer with one Z map, each a whole picture after the one before (Freefall 3050 A.D.). MPEG: 2, and bit 10 in some lists of enlarged pictures (probably chroma interpolation) |
| 9 | 11-13 | vertical filter: 3 none, 1 or 5 two-tap, 0 or 4 four-tap |
| 9 | 14 | row distance counts 32 bytes instead of 16 (cluster pixmaps, and row skips over 7) |
| 9 | 15 | 1 for pixmaps and progressive MPEG, 0 for interlaced MPEG (seen) |
| 9 | 16 | 1 with the four-tap filter |
| 9 | 17 | set by the BIOS always, by the PE for MPEG only. Unknown |
| 9 | 18 | 16-bit pixels expanded to 32 bits (with a vertical filter): the VDG is in mode 2 |
| 9 | 20-22 | rows of the picture for a step of 1: 1 progressive, 2 the two fields woven |
| `$A` | 0-11 | lines fetched for the field (1 in a line list) |
| `$A` | 12-23 | first row; the second field of a woven picture starts at row 1 |
| `$B` | 0-11, 12-23 | pixels fetched of each row, first column; in units of 4 pixels (type 1), 2 (type 3, MPEG) or 1 |
| `$C` | 0-23 | vertical position of the first line, in 1/`$4000` |
| `$D` | 1-23 | vertical step for each line of a field, in 1/`$4000`; bit 0 a flag seen with MPEG |

Line `i` of a field shows row `first + skip * floor((C + i * D) / $4000)`. The BIOS gives a
progressive picture phases of 0 and half a step for the two fields; a step of 2 or more is halved
and the row skip doubled.

| Picture | Register 8 | Register 9 | `$A`-`$D` |
| --- | --- | --- | --- |
| player screen, 720 x 480 woven | `$0F005A` | `$22DA07` | 240 lines, 720 pixels, step `$4000` |
| the same, two-tap filter | `$0F405A` | `$20EA07` | the same |
| player screen, progressive | `$0F00xx` | `$129A07` | phase 0 or half the step |
| VLM-2, 180 x 120 of rows 360 pixels apart, full screen | `$0F405A` | `$10AA07` | 240 lines, 180 pixels, step `$2000`, phase 0 or `$1000` |
| player menu (OSD, mode 9) | `$0F002D` | `$209987` | 240 lines, 360 pairs, step `$4000` |

The small pictures of STROBE and DIGEST go into a pixmap of 16-bit pixels. MPE3 shrinks the film's
frame itself (`$80066020`): for every line of a window it reads the frame's line, 64 pixels at a
time, with two motion predictor commands in pixel mode (`$2DAA00` luma, `$2DAA10` chroma: bit 11
pixel mode, bit 9 the lengths count, bits 4-3 the component) and loads them as type 0 pixels: 8 Y, 4 Cr and 4 Cb bytes for eight
pixels. x, y and the lengths are in luma pixels in both commands, x and y in halves.

Not modelled: the vertical filters themselves (the renderer scales the picture) and main channel
CLUT pixmaps. A film fetched as a whole field rather than as a line list (not seen on the test
discs) is read at the end of the field. The core logs a combination it cannot show once, with its
registers.

### Subpictures

The VDG decodes DVD subpictures (subtitles, menu buttons) itself, from the run-length coded pixel
data (2 bits a pixel, as in a DVD subpicture unit) in the PE's SP track buffers (`$D000` each,
from `$4018C200`). In every field the PE writes, at the subpicture's first line:

| Register | Meaning |
|---|---|
| VDG 1 bit 23 | subpicture on (VDG 4 bit 18 is also set in films without one) |
| VDG `$2F`, `$30` | first x, and the last x's start + 1, in quarter pixels like the main channel's (`$0D`) |
| VDG `$31`, `$32` | first line of the field, line after the last |
| VDG `$36` | colours of pixel values 3, 2, 1, 0 (4 bits each), in the CLUT bank of `$2E` |
| VDG `$2E` bits 0-3 | CLUT bank, 16 entries each: always `$F` |
| VDG `$37` | their contrasts, 0 transparent to 15 opaque |
| DMA channel 2 register 0, register `$B` bits 14-17, VDG `$2E` bits 4-7 | address of the field's first line of data: bits 8-31, 4-7, 0-3 |
| VDG `$34`, `$35`, `$33` | highlight band: first line, line after the last, number of highlight entries; `$107` with no band |
| DMA channel 3 register 0, register `$B` bits 14-17, VDG `$2E` bits 9-12 | address of the highlight entries |

The program chain's 16 colours go to CLUT entries `$F0`-`$FF`. A highlight entry (16 bits each:
first x, colours, contrasts as in VDG `$36` and `$37`) changes the colours from that x on, inside
the band. A selected or activated button has two entries: its own, and one at the x after its last
that returns to the subpicture's colours. The PE keeps them in the last 16 bytes of an SP track
buffer and sends the band's registers at the band's first line. Nuance keeps the registers of each
field as they arrive, and draws a field's subpicture once the PE starts the next field of the same
parity. The first row of the OSD fetch (DMA channel 1 register `$A` bits 12-23), which the PE sets
up just before, tells which field it is. While the player opens its panel it sets up no OSD fetch
for about 10 fields; the fields still alternate.

The BIOS's list for a field ends by closing the windows: near line `$108` it sets them to one line,
then sends the command that ends the field, and opens them again at the top of the next. The film
and the OSD are drawn at the field's end, so `PE_KeepWindows` keeps the windows that the beam has
gone through until then. Without it Iron Soldier 3 showed only the last line of its picture.

The first column of the full display depends on the raster: `$21F` with lines of 3432 clocks (NTSC),
`$237` with 3456 (PAL), from VDG `$0A`.

HLE and LLE send the same packets, as the same PE builds them. Both keep the registers in
one place (`PE_SetDisplayRegisters` in `src/pe_loader.cpp`) and draw the film (`ShowMpegFrame`) and
the subpicture with the same code, the subpicture into the overlay channel with the OSD above it. A
film's line list has one entry for each line of the field; its planes and step are the same in the
whole list on the test discs, so Nuance takes them at the field's end. The pixels cannot wait that
long: the PE fetches one line of the film for each line of the raster, and decodes the next frame
into a buffer right behind the last fetches from it. `CopyFilmRows` copies the rows as their lines
are fetched. A translucent OSD pixel, such as those of
the player's information panel, shows the subpicture as it shows the film. That is how Nuance mixes
them: the registers seen so far do not tell how the chip does. The OSD shows in its window
(`UpdateOsd`): the panel over a PAL film has 480 lines of the picture's 576.
Its pixmap comes from the channel's fetch registers, as for the main channel, and the window can
show it scaled: Iron Soldier 3 has an OSD of 240 rows in 480 lines.
In the 625-line raster the PE centres the panel and the Setup screen (first line 47, not 23) but
leaves Setup's preview of the film on the lines that it has in NTSC (67 to 246), so the film does
not fill the frame around it.

In both LLE and HLE the PE's VDG and DMA controller packets go to the Aries raster compare
(`AriesRasterTimer`), which raises the video interrupt, and to the scanout (`UpdateAriesScanout` in
`src/comm.cpp`), which shows the player's own pixmaps as their registers arrive and stretches them
over the display while the raster is not the selected system's. What still differs: HLE runs the PE
through the HAL; LLE refuses a DMA controller command it does not know, so the firmware waits, and
HLE ignores it. When the PE unloads in HLE (a program the player starts), the Nuance BIOS takes the
video interrupt back with its field timer. Both decode with the MPEG hardware of `src/mpeg_hw.cpp`, as games on the Nuance BIOS do. In its motion
commands for field predictions y counts frame lines: bits 2 and up are the field line, bit 0 its
half-pel, and bit 1 was never set on the test discs.

### Audio

The PE's audio MPE sets the audio interface's DMA control (`$43` register `$2C`) to `$23B1`: DMA
on, half and wrap interrupts, 16 KB buffer, 32-bit samples. AC-3 decodes with MPE 0's data ROM
tables (#123). In LLE and HLE the packets go to the board's audio DMA (`src/AriesAudioDma.h`), which
fetches a frame per sample period of the machine clock and raises the half and wrap interrupts.

## Not done yet

- The remote's keys repeat on a real remote while held; Nuance sends one key number for each press.
- Subpicture details not seen on the test discs: wide-screen (letterbox, pan-scan) subpictures,
  more than one highlight band, a highlight starting below the subpicture's first line, scaled
  subpictures (DMA channel 2 registers `$C` and `$D`).
- VDG `$2E` bit 14: always clear on the test discs, and its meaning is unknown. Earlier versions
  took the opacity from the CLUT entries when it was set, with no evidence for it.
- Physical CSS drive authentication and the N501 CDI key-bank exchange.
- MP3 discs, SVCD and direct optical-drive input.
- The NUON features of Planet of the Apes.
- Zooming in during the film: the zoom control shows, but one press of UP does not zoom (a real
  remote repeats a key while it is held; the model sends one key number for each press).
- A libretro core option for `[PlayerROM]` (nuance.cfg only).
- Speed: single threaded, the PE runs slower than real time (see #124).
