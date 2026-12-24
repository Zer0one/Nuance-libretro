# Changelog

All notable changes to this fork are recorded here. The detailed status of each
integration, with the checks that verified it, is in [ROADMAP.md](ROADMAP.md).
Sources of merged and ported code are in [UPSTREAM.md](UPSTREAM.md).

## Unreleased

### Added
- Samsung DVD-N501: Infrared Remote (Restart), in Input, `[N501Remote]` in the
  macOS app: Connected, the default, keeps the firmware as it is, which lists the
  player's infrared remote as a controller in the first slot of the controller
  array that games read; Not Connected leaves that slot empty, as with the Nuance
  BIOS. Merlin Racing (Arcade) offers a second player with one gamepad only when
  the remote is connected. The firmware's two stores that add the remote are
  skipped in the copy of the flash, as Firmware Fixes does; the remote's keys still
  reach the player.
- macOS app: the Disc menu for the Samsung DVD-N501's tray, after File, with the
  names of RetroArch's Disc Control: Eject Disc and Insert Disc, Current Disc
  (the content's discs and No Disc, with the tray open) and Load New Disc, which
  opens and closes the tray again if it was closed. Open Game takes an `.m3u`, as
  the core does, and POWER off and on starts again with the disc on the tray. The
  disc list and the `.m3u` reading are shared with the core (`SamsungDiscList`,
  `src/AriesBoard.h`).
- Samsung DVD-N501 (Full Player Experience): the spinner of Controller Profile
  Type, with the left stick or the mouse. The controller has it all the time, as
  on a real player, so Tempest 3000 takes the starting level and the initials from
  the spinner only. The save state format changes: older slots are refused.
- Number of controllers connected, in Input (from the official project's merge
  of 26e2a46, which replaces this fork's Connected Controllers): 1, the default,
  to 4, applied at once. Players 2 to 4 are on RetroArch's ports 2 to 4, in the
  player's second port and on an adapter in the first. Samsung DVD-N501 (Full
  Player Experience) takes 2 at most and refuses 3 or 4 with a notice; there the
  second one slows games by 11 to 14%. **Games with two players need 2; an
  options file with the former Connected Controllers starts with 1.** Device Type
  None still unplugs a controller, player 1's too, and every controller has the
  Controller Profile Type. The save state format changes: older slots are refused.
- macOS app (merge of 26e2a46): keys per player, `[Controller<n>Mappings]` in
  nuance.cfg; players 2 to 4 are connected when they have a key. With Samsung
  DVD-N501 players 1 and 2 go to the player's ports, and Z changes nothing.
- Samsung DVD-N501: Firmware Fixes (Restart), `[FirmwareFixes]` in the macOS
  app: Enabled, the default, corrects in memory the faults of the player's own
  firmware that were seen to do harm, Aggressive also those of the same kind in
  nine more disc commands, Disabled runs the original code. The save state
  format changes: older slots are refused.
- Samsung DVD-N501: the keyboard has all the keys of the player's remote, in the
  core and in the macOS app: J OPEN/CLOSE, N NUON, the arrows, `.` STEP, B
  BOOKMARK, V V.L.M., F10 3D SOUND, `-` S.FIT, `=` DIGEST, `/` REPEAT, `\`
  REPEAT A-B and `;` STROBE. In the app the punctuation goes by its place on a
  US keyboard, as in RetroArch.
- Samsung DVD-N501: the Front Display overlay shows the STANDBY lamp while the
  player is off, with both Samsung values.
- Disc change with both Samsung values: `.m3u` files with several discs,
  RetroArch's Current Disc Index with the discs' names, and Load New Disc. A
  saved state puts its own disc back into the drive. The core refused any disc
  but the first one. The save state format changes: older slots are refused.
- `NUANCE_PERF` in a `NUANCE_PERF_COUNTERS` build: each MPE's eight busiest
  addresses, with the packets run there and whether each is in a wait loop.
- macOS app: the Samsung DVD-N501 firmware. With `[PlayerROM]`, DVD-Video
  discs, Video CDs and audio CDs go to the player, and `[PlayerStartMode] Full`
  boots its board from reset as the core's Full start mode does (default
  Fast). The board's audio, the keyboard remote and the region and PAL
  settings work as in the core.
- Samsung DVD-N501 firmware path (XAA v1.2 dump in `system/nuance/`):
  Fast and Full start modes, Aries bus devices, audio and video DMA, CDI and
  drive commands, front panel, RetroPad discovery, ordinary DVD Setup, search,
  chapter and title commands, tray and RetroArch Disc Control.
- Protected DVD-Video sector reads through libdvdcss (`NUANCE_DVD_CSS`).
- DVD region selector for the Samsung firmware (Firmware Default, Region Free).
- CD-Audio and Video CD playback with the Samsung firmware, read directly from
  CD CHDs.
- Samsung front-panel display overlay (Video options), in both start modes: in
  Fast the HAL model answers the player's front display calls as the firmware's
  HAL does (`src/SamsungFrontDisplay.cpp`).
- Samsung DVD-N501: the keyboard works the player's remote in both start modes,
  with the standalone app's keys (Enter, Backspace, Space, Home, M, End, Page
  Up/Down, [ ], U, L, G, I, Z, P, C and the digits). With the Samsung firmware
  the core registers a keyboard callback, so RetroArch's Auto Game Focus set to
  Detect turns Game Focus on for the player and leaves it off for games on the
  Nuance BIOS.
- Samsung DVD-N501: the tray works in Fast as in Full. The HAL model answers
  TRAYOPEN, TRAYCLOSE and TRAYGETSTATUS with the shared drive's tray, so
  NUON + L + R and RetroArch's Disc Control open and close it in both start
  modes, and the front panel shows OPEN.
- VLM-2 on screen during CD-Audio playback with the Samsung firmware, in both
  start modes. The fetch registers of the Aries display DMA controller are
  decoded field by field in one place (`src/AriesDisplayDma.h`) for both paths,
  in place of a list of known register values in Full and of MPEG frames only in
  Fast. An unsupported combination is logged with its registers.
- The HAL's `HALBYTECOPY` in Fast start mode, which VLM-2 uses to collect its
  audio samples.
- macOS standalone app (SDL, macOS OpenGL context, app bundle with BIOS files
  and default settings, persistent flash in `~/Library/Application Support/Nuance`),
  merged from the former `macos-standalone` branch.

- Samsung DVD-N501: **DVD Video Decoder** option (`[DVDVideoDecoder]` in
  `nuance.cfg`), off by default. FFmpeg decodes the film's pictures in place of
  the emulated MPEG hardware, in both start modes and for Video CDs; the
  firmware keeps navigation, menus, sound and subtitles. On an Apple M4 the
  Riddick film goes from 56% to 70% of real time in Fast and from 59% to 72% in
  Full. Only in builds with `NUANCE_DVD_PLAYBACK`.
- Save states with Samsung DVD-N501 (Full Player Experience) and Nuance BIOS +
  Samsung Player, in games, films, menus, Video CDs and audio CDs: the slot holds
  the player's board, flash, EEPROM, drive, front panel, HAL model and
  presentation engine with the machine. One slot format for the three BIOS values
  (slot revision 11): earlier slots are refused, and so is a slot of another BIOS
  value, with a notice, or of another disc.
- **Samsung DVD-N501: NUON Disc Region (Restart)** (System; `[NUONDiscRegion]`
  in the macOS app). NUON programs are signed, and the XAA v1.2 firmware knows
  only the key of the US and European discs. **Auto**, the default, lets it start
  the discs signed with a key it lacks, such as Jjangguneun Monmallyeo 3 (Korea),
  which it refused; the others still pass its check. **USA and Europe (Default)**
  keeps the firmware's check alone. **Allow Foreign Region** lets the player load
  discs from regions other than its own; the program's content is still checked,
  so a modified program is still refused. The core's copy of the flash is changed,
  the file never. Slot revision 12.
- **Nuance BIOS: Disc Access Mode** (System; `[DiscAccessMode]` in the macOS
  app): **Direct (Nuance)**, the default, as before, or **Emulated Drive**.
  With Emulated Drive the Nuance BIOS's `MediaRead` reads a file by sector from
  the disc with the shared disc drive's waits and one request at a time, as the
  original BIOS queues them; blocks of a request without a callback arrive in
  the drive's time too. It works for disc images and for games in a folder,
  without an image of the folder. Save states are unchanged.
- **MPE Clock (Overclock)** (System; `[MpeClock]` in the macOS app): 100%
  (Native), the default, 125%, 150% or 200%. It scales the packets, the dead
  cycles and the memory waits of the four MPEs; DMA transfers, the MPEG unit,
  video, audio, the timers and the disc drive keep their real time
  (`src/MpeClock.h`, README "MPE clock"). It applies at once. At 100% the
  machine is the same as before, field by field. Save states hold the fraction
  of a cycle of each MPE and the answers that comm bus devices hold (slot
  revision 8): earlier slots are refused. The option warns that some content
  may not start above 100%.
- **Samsung DVD-N501: MPE Clock Scope** (System; `[MpeClockScope]` in the
  macOS app), for Samsung DVD-N501 (Full Player Experience): **Game Code Only**,
  the default, keeps the player's resident firmware (kernel, BIOS and HAL, the
  top megabyte of system RAM) at its real speed while a NUON game is
  overclocked, and plays discs without a NUON program (DVD-Video, Video CD,
  audio CD) at the real speed; **All Code (Game + BIOS)**, the former
  behaviour, overclocks everything. With Game Code Only, Space Invaders XL
  plays at 125, 150 and 200%, and Ballistic, Merlin Racing and Jjangguneun
  Monmallyeo 3 at 200%, where they stopped; a PAL Video CD (Pulp Fiction) always reaches its 576
  lines; Doom gains less (its demo 45 pictures in 300 fields at 200% against 58
  with All Code (Game + BIOS), 27 at 100%).

### Changed
- Arm64 compiler: the loads of the VDMA control registers (`vdmactla`,
  `vdmactlb`) are compiled into blocks, as those of `mdmactl` and `odmactl`:
  only MPE2's MPEG hardware changes them, between turns, and a load has no
  other effect. A wait that polls them runs as one block in place of a
  scheduler step for each load. The same pictures, sound and save states as
  before, with the JIT and the interpreter. On Apple M4 in an unlimited fast
  forward Iron Soldier 3 is x1.21 with Nuance BIOS and x1.09 with Samsung
  DVD-N501; Space Invaders XL and the Riddick DVD are unchanged.
- Arm64 compiler: less work between two compiled blocks. The loop that runs
  them (`MPE::RunCompiledCode`) is built once for MPE2 and once for the other
  MPEs, which have no MPEG hardware; a block goes on to a block in the IRAM
  while a written part of the IRAM waits to be looked at again, unless the next
  block begins in it; and MPE2's blocks go on while the MPEG hardware works, as
  long as the next block cannot reach its next interrupt. The same turns and
  packets in the same order: the same pictures, sound and save states as
  before, field by field, with the JIT and the interpreter. On Apple M4
  in an unlimited fast forward, x1.04 to x1.09 (Riddick, Iron Soldier 3,
  Interactive Sampler, Jjangguneun Monmallyeo 3), Space Invaders XL within its
  noise. The x86-64 compiler is not changed.
- Wait loops: an MPE that sends a comm bus packet that the target refuses,
  because its receive buffer is full, and sends it again (the Nuance BIOS's
  `_CommSend`: Jjangguneun Monmallyeo 3's MPE3 tries about 1,900 times for each
  packet that MPE2 takes) is parked like a wait, and woken by any other request,
  a change of the target's buffer or of its own comm registers. The loop is
  recognized by what it does, not by its address. The same pictures, sound and
  save states as before, field by field. With the previous change, host CPU
  time on Apple M4 in an unlimited fast forward: Jjangguneun Monmallyeo 3 x1.29
  with Nuance BIOS and x1.31 with Samsung DVD-N501, Interactive Sampler x1.25
  with Nuance BIOS, the Riddick DVD x1.08, Iron Soldier 3 x1.07.
- The Visual Studio project builds the fork's sources: `Nuance.vcxproj` and its
  filters list the scheduler, wait loop, engine log and save state files and the
  shared headers, and every configuration uses C++20, as CMake does. A workflow
  that builds `Nuance.sln`, by manual dispatch only.
- Nuance BIOS: the time of day that a game reads (`_TimeOfDay`) is the host's
  local time when the machine starts, then follows the machine clock, in the
  core and in the macOS app; the save state holds it, so a load, Run-Ahead,
  Rewind and netplay give the same time. A deviation from the official core,
  which reads the host's clock at every call. The save state format changes:
  older slots are refused.
- Arm64 compiler: MPE2 runs compiled code while the MPEG hardware works, up to
  the block that could reach its next interrupt, in place of being interpreted
  a packet at a time for 367 cycles before each interrupt: the opening film of
  Freefall 3050 A.D. takes 6.7 ms a field on Apple M4 in place of 9.8. The same
  machine as the interpreter in the 18 cases.
- The four MPEs take turns by slices of 64 cycles of the machine clock, with
  every CPU engine: a turn goes on to the first jump at or past the end of its
  slice. The Arm64 compiler now gives the same machine as the interpreter,
  whatever it has compiled, field by field and after a state is loaded, so
  Run-Ahead, Rewind and netplay go on as the run they come from (in Tempest 3000
  the sound differed in 21 to 29 fields of 60 after a load). Checked on 18 cases
  with the three BIOS values: the same pictures, sound and state for 1,800 to
  4,000 fields. Timing against the DVD-N501 recordings is unchanged (Space
  Invaders XL, Doom, Tempest 3000). Speed on Apple M4 against the build before
  the slices, Arm64 compiler, over the first 3,000 fields: within 6% in seven
  cases of ten, the Riddick DVD 9% slower, the opening film of Freefall 3050
  A.D. 12% slower, Iron Soldier 3 with Nuance BIOS 21% slower. The x86 compiler
  follows the same turns; it builds, and has not been run. The save state format
  changes (slot revision 20): older slots are refused.
- Save states take 3 to 5 ms to save and 4 to 6 ms to load on Apple M4, in
  place of 107 and 110 ms (Tempest 3000 with Samsung DVD-N501), and hold 15 MB
  in place of 50. The checksum uses the CRC instructions of Arm64, with the same
  value; elsewhere it reads eight bytes a step. Memory goes by pages of 4 KB,
  and a page of one value (memory that nothing wrote holds $CD) is one byte.
  The machine runs the same, field by field. The save state format changes
  (slot revision 18): older slots are refused.
- Save states: the core reports slots of 24 MB in place of 64, so Rewind works
  with a buffer above 24 MB and goes through less memory every frame (Tempest
  3000 with Samsung DVD-N501 and Rewind: 80 to 86% of full speed in place of
  67%). The machine fills 7 to 16 MB of a slot with the discs tested. One that
  does not fit is not saved, with a notice.
- Run-Ahead and netplay: a state that they load goes on at once, the next frame
  runs the next field (`RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT`). A state that
  the player loads still shows its saved picture first.
- BIOS option: **Samsung DVD-N501 (Full Player Experience)**, the original
  firmware from reset, is now the first value and the default, before **Nuance
  BIOS (Game Only)** and **Nuance BIOS + Samsung Player**. It needs the NIC11
  dump. Without it, this value and Nuance BIOS + Samsung Player give way to
  Nuance BIOS (Game Only), with the notice "Samsung DVD-N501 requires a BIOS
  dump. Using BIOS: Nuance BIOS (Game Only)"; nothing else falls back. Saved
  values stay as they are. The macOS app's `[System]` defaults to `N501` too.
- Controls: with a BIOS value that has the Samsung player, Quick Menu → Controls
  names each button of port 1 with its function in the player, the combinations
  with Select too, for example "C-Down (Prev Chapter)" and "L (Select+L:
  Display)". With Nuance BIOS (Game Only) it shows the NUON pad's names only. L3
  is the remote's DISC MENU.
- The comm bus and the controller ports follow the NUON manual more closely
  (`src/comm.cpp`, `src/AriesControllerBus.h`). A read of a device completes for
  the sender at once, and the device holds its answer while the receive buffer
  is full; before, the read itself waited. A controller's answer takes its own
  34 bits after the command. A packet to an ID above `$4B`, where no device is,
  fails instead of pausing the player. Samsung DVD-N501 (Full Player
  Experience) no longer stops at the logo when a controller answers just after
  its new boot stage has emptied the buffer, as it did with MPE Clock at 200%.
- JIT: the packets of a block that are left to the interpreter are no longer
  counted twice. An MPE that reached a control register through a register lost
  up to a block's length of machine time each time. The interpreter was right.
- A receive buffer of the comm bus is free 4 cycles after the read that empties
  it, for packets from MPEs and the disc drive too. They counted from the start
  of the reader's turn, a few cycles early. The pace of Space Invaders XL and
  The Next Tetris stays the same. Save states: slot revision 9, earlier slots
  are refused.
- Samsung DVD-N501 (Full Player Experience): the audio DMA accepts a new buffer
  address while it runs, and raises the wrap interrupt for it at once, as the
  NUON manual describes (`src/AriesAudioDma.h`). Before, the player paused if
  the firmware's two processors wrote in that order.
- DMA transfers take time (`src/DmaTiming.cpp`, README "DMA transfer time").
  The four MPEs share each bus, which carries one command at a time; the pending
  and active bits, the done and ready interrupts and the BIOS calls that wait
  follow it. Linear transfers take the cycles measured on a DVD-N501; pixel
  transfers, which nobody has measured, 78% of them, calibrated on a recording
  of Space Invaders XL on a DVD-N501. Before, every transfer ended at once. No
  rule is specific to a game, and the interpreter and the JITs count alike.
  - Space Invaders XL marches at the pace of the recording, within 2% (before,
    16 to 18% too fast). Doom's demo draws about 8.7 pictures a second instead
    of 9.7 (6.3 in a recording of a DVD-N501); a piece in The Next Tetris
    crosses the playfield in 9.1 to 9.4 s instead of 7.4 to 7.9 s (14 to 15 s in
    a recording of a Toshiba player). In the same 20 s Tempest 3000 draws 12%
    fewer pictures, Merlin Racing and Jjangguneun 8%. Films keep their 25
    pictures a second.
  - The Samsung logo (LLE) comes half a second later.
  - Save states hold the transfers on the way (slot revision 6): earlier slots
    are refused.
- A taken branch, jump, call or return in the `,nop` form costs its MPE the two
  dead cycles that the hardware has there, in the interpreter and both JITs.
  Doom's demo draws about 9.7 pictures a second instead of 10.1, Tempest 3000 9%
  fewer in the same stretch; films and the other discs keep their pace.
- External memory costs an MPE time (`src/MemoryWaits.cpp`). The instruction
  and data caches of MPE0 and MPE3 are simulated with the shape that the
  program or the firmware sets, and an access they do not hold stops the MPE
  for the cycles measured on a real DVD-N501. Before, every packet took one
  cycle wherever its code and data were. No rule is specific to a game. The
  interpreter and the JITs count alike, and wait loops are still parked with
  the same machine state.
  - Programs that do not wait for the display run slower, closer to the
    hardware and still faster than it. A piece in The Next Tetris (Classic,
    level 1) crosses the playfield in 7.6 s instead of 3.1 s (14 to 15 s in a
    recording of a Toshiba player); Doom's demo draws about 10 pictures a second
    instead of 23 (6 in a recording of a DVD-N501). Merlin Racing and Tempest
    3000 draw up to about a sixth fewer.
  - The Samsung firmware (LLE) takes longer from power on to the film: 19.5 s
    instead of 8.9 s with Riddick; HLE 9.3 s instead of 6.8 s.
  - The host has less to run, on an Apple M4, in host seconds per second of the
    machine (test harness, software renderer): the first 15 s of the Riddick
    film from 0.82 to 0.68 in LLE and from 0.86 to 0.72 in HLE. Over 20 s of
    the ten games with the same keys: Doom 37% less, The Next Tetris 27%,
    Freefall 26%, Interactive Sampler 17%, Space Invaders XL 14%, Merlin Racing
    12%, Iron Soldier 3 9%, Tempest 3000 6%, Ballistic and Jjangguneun the same.
  - Save states hold the caches (slot revision 5): earlier slots are refused.
- An MPE that waits in a loop is also parked when the loop stores to `intctl`
  without changing it, and when an iteration has up to 2048 packets, 1024
  before. The machine's state is the same, field by field. Iron Soldier 3 with
  Samsung DVD-N501 from 198% to 231% of real time, Merlin Racing with Nuance
  BIOS from 137% to 149%.
- Arm64 JIT: a conditional branch with a branch that is always taken (`rts`,
  `bra`) in a delay slot is compiled into the block: the pixel loops of
  Jjangguneun Monmallyeo 3 and the Interactive Sampler no longer go through the
  C++ loop at every packet. The machine's state is the same, field by field.
  Slowest stretch: Jjanggu from 91% to 134% of real time with Nuance BIOS and
  from 85% to 125% with Samsung DVD-N501, the Sampler from 94% to 100%, Space
  Invaders XL with Samsung DVD-N501 from 148% to 175%. `NUANCE_A64_SLOT_ALWAYS=0`
  turns it off.
- Arm64 JIT: a block goes straight on to the next one instead of returning to
  the C++ loop in between, with every check that ends a turn kept. The machine's
  state is the same, field by field. On top of the shorter code below, over the
  same stretches: Space Invaders XL from 179% to 203% of real time, Tempest
  3000 from 232% to 270%, the Iron Soldier 3 mission from 281% to 328%.
- Arm64 JIT: shorter code for addresses and flags. A block keeps the base
  addresses of the machine in host registers, writes the condition codes from
  the host's own flags, and leaves out the flags that a later packet of the
  block overwrites before anything reads them; scalar multiplications, `range`
  and the counter decrements have Arm64 code of their own. The machine's state
  is the same, field by field, as with the previous core. On an Apple M4 in
  RetroArch, in an unlimited fast forward over the same stretch of machine
  time, Tempest 3000 goes from 160% to 232% of real time, an Iron Soldier 3
  mission from 197% to 281% and Space Invaders XL from 152% to 179%; the
  slowest part of the Riddick film in LLE goes from 90-94% to 99-100%.
- Arm64 JIT: the packets that no block takes in (control registers with side
  effects, the slots of some delayed branches) get native code of their own,
  and a turn of an MPE goes on through them, up to 32 packets, instead of
  ending at each. It still ends before an interrupt, and a packet that starts
  a DMA or sends on the comm bus has a turn to itself, at its own cycle. The
  machine's state is therefore no longer the same bit by bit as with earlier
  cores; save states keep their format and load in both directions. On an
  Apple M4 in RetroArch the Riddick film, at the same scene, goes from 79% to
  92% of real time in LLE and from 75% to 90% in HLE; in an unlimited fast
  forward, Space Invaders XL from 135% to 145%, Tempest 3000 from 151% to 159%
  and an Iron Soldier 3 mission from 184% to 201%. Ballistic's intro is slower
  to run (7.4 s in the core for 15 s of machine time, 6.2 before).
- Core options: one **BIOS (Restart)** option replaces **System** and
  **Samsung DVD-N501: Firmware Emulation**: **Nuance BIOS (Game Only)**,
  **Nuance BIOS + Samsung Player** (the former HLE) and **Samsung
  DVD-N501 (Full Player Experience)** (the former LLE, the original firmware from reset). Saved values
  of the two options are converted when content loads. Notices name the option:
  "... not supported with BIOS: Nuance BIOS (Game Only)".
- macOS app: `[System]` takes `NUON`, `NUON_PLAYER` or `N501`. The former
  `[FirmwareEmulation]` is still read: `HLE` with `N501` is `NUON_PLAYER`.
- An MPE that waits in a loop is parked (`src/WaitLoop.cpp`): its turns are
  counted without being executed until something the loop reads changes, and it
  goes on from the packet and the machine cycle it would have reached. The
  machine's state stays the same field by field, with the JIT and with the
  interpreter, and save states keep their format. On an Apple M4 in RetroArch,
  in an unlimited fast forward: an Iron Soldier 3 mission from 103% to 182% of
  real time, Tempest 3000 from 124% to 150%. The Riddick film, at the same
  scene: from 74% to 78% of real time in LLE and from 72% to 74% in HLE. Space
  Invaders XL and the Iron Soldier 3 intro, which hardly wait, run 1-2% slower.
  `NUANCE_WAIT_LOOPS=0` in the environment executes every turn, for
  comparison, and the core's `NUANCE_PERF=1` logs the packets counted.
- Games on the Nuance BIOS run on the machine clock too: their timers, video
  fields, audio, the BIOS's time calls and `MediaRead` follow the scheduler's
  54 MHz cycles, as the DVD player, the PE and the disc drives already did.
  When the host cannot keep the MPEs at full speed, a game's clock keeps up
  with host time and its MPEs run fewer packets, as before; the player still
  slows down as a whole. The scheduler loop tests one deadline after each round
  of MPE turns and takes the scheduled interrupts only when one is set: 2.2-2.6%
  more packets a second on an Apple M4 in an unlimited fast forward, 0.8-0.9%
  for the Riddick film. `NUANCE_MPE_HZ` is gone with the host-time credit it
  set; an unlimited fast forward measures how fast the host runs a game.
- The MPEs run 22-43% more packets a second on an Apple M4 (saturated, JIT):
  the `MediaRead` delivery check that every turn of every MPE makes reads the
  host clock only when that MPE has a block queued, and the scheduler asks
  whether the disc drive's CDI is modelled only when a CDI result or a disc
  packet is due. Since the `MediaRead` pace by emulated time, the clock read
  had taken 20-31% of the emulation thread. The Riddick film (System N501,
  PAL) runs at 76% of real time in LLE and 72% in HLE, from 62% and 58%.
- One disc drive for every program that reads its disc through the HAL:
  andkrau's CD drive (Doom) and his DVD reader for a presentation engine's
  clips now run on the machine's shared disc drive and CDI model
  (`src/DiscDrive.cpp`), the ones the Samsung player uses, with the HAL's
  `DRIVECONFIGURECDI` and `DRIVESEEKABSOLUTE` and one model of audio input 2.
  A program's CD comes from its disc image (CHD or ISO) or an image of its
  folder. Save states keep one drive record (slot revision 4); older slots are
  refused.
- Disc Drive Speed (System; `[DiscDriveSpeed]` in the macOS app): one setting
  for every disc reader, the shared disc drive (the Samsung player, Doom's CD,
  a presentation engine's clips) and the Nuance BIOS `MediaRead`. Native
  (default) is the medium's own speed, DVD 1x and CD data 2x; 2x, 4x and 8x
  multiply it; Immediate delivers data as soon as the program takes it,
  without seek time. CD audio always plays at 1x. With Samsung DVD-N501 (Full
  Player Experience) DVD films play at full speed up to 4x; at 8x and Immediate
  they stutter, because the player's own firmware loses sectors that come
  without a pause (ROADMAP).
- `MediaRead` delivers its blocks by emulated time, one every 79861 cycles of
  54 MHz (1.48 ms) at DVD 1x, in place of 1000 turns of the calling MPE: the
  pace no longer depends on the host or the CPU engine, and the drive keeps
  reading while the program waits.
- Doom's CD reads with the Nuance BIOS go to the official CD drive model
  (`StartReadingCD` in `src/pe_loader.cpp`), at 2x; its state is in save
  states. Slots saved before this change are refused.
- Samsung DVD-N501: one writable player settings file,
  `nuance/dvd-n501_xaa_ver1.2.nic11.nv` in the save directory (beside the
  firmware without one; `<[PlayerROM]>.nv` in the macOS app's data folder),
  made on the first start from the `.nic5` dump or the HAL's factory settings.
  LLE and HLE read and write only that file; the `.nic5` is never written.
  HLE's settings store (`SISTORESETTINGS`) writes the CRC the firmware's store
  routine computes, so LLE keeps settings HLE stored instead of replacing them
  with its defaults. The player stores its settings when switched off (POWER).
- Samsung DVD-N501: the remote's POWER, O on the keyboard and R3 on the
  RetroPad. Off stores the player's settings and leaves it in standby (black
  picture, no sound, front display dark); pressed again, the player starts as
  at power on. The core and the macOS app switch the player off before its
  content closes, so Setup changes are kept (about half a second; a NUON game
  the player started does not answer POWER and closes in under a second). The
  core's Restart switches the player off and on too, storing its settings.
- No implicit fallbacks: a selected mode is used as selected, and what it
  lacks gives a short notice. DVD Video Decoder FFmpeg takes every picture (the
  MPEG hardware model no longer decodes the ones FFmpeg could not: pictures
  without their references after a search, field pictures, a build without
  FFmpeg's MPEG-2 decoder); field-coded pictures are not handled yet and say
  so. CPU Engine JIT runs the JIT or, if its self-test fails, refuses the
  content; Automatic tells when it takes the interpreter, and outside Apple
  silicon CPU Engine JIT also runs the Samsung firmware with the JIT. Renderer
  OpenGL without an OpenGL context says why the content does not start. PAL
  with an EEPROM whose settings fail their checksum and a Samsung-only option
  changed while a NUON game runs give a notice instead of being ignored.
- The scheduler runs the Samsung board's raster timer, controller bus and audio
  DMA by their own state (idle, they are never due; they are cleared when the
  content is unloaded), and the reset request and the external host by the
  bus state, no longer by asking for the mode.
- Samsung DVD-N501 HLE: the presentation engine's VDG and DMA controller
  packets go to the Aries raster compare and scanout, as in LLE. The video
  interrupt comes from the raster the PE programs, not from a line counter of
  its own, the player's pixmaps show as their registers arrive, and the
  letterboxed film no longer takes the coded height of the disc's sequence
  header with PAL (one rule less, the same picture on Riddick). A program the
  player starts on the Nuance BIOS gets the BIOS's field interrupt back when
  the PE unloads. `NUANCE_PERF_EVENTS` traces the bus in both modes. HLE
  now has LLE's firmware race on the switch to 625 lines with PAL selected;
  in HLE it switches later, and until then the picture runs ahead of the
  sound (ROADMAP, **NTSC raster kept with PAL selected**).
- Samsung DVD-N501 HLE: the presentation engine's audio packets go to the
  board's audio DMA (`AriesAudioDma`), as in LLE, in place of a model of
  their own that pushed half buffers to the games' audio ring. Games on the
  Nuance BIOS keep the BIOS's audio calls; a program the player starts gets
  them back when the PE unloads.
- Samsung DVD-N501: one model for the rest of the board's devices in LLE and
  HLE. System timer 0, the controller bus, the SPB and the external host
  answer the player's firmware in both, in place of the HLE presentation
  engine's own timer model; the CDI and the CS0 window are on whenever the
  player's firmware runs, with or without a disc. A packet to an unassigned
  MPE target fails or waits for a retry, for games too (it was dropped on the
  Nuance BIOS; Ballistic sends one on its title).
- Core options: **System (Restart)** replaces BIOS and Start Mode. **NUON
  (Nuance BIOS)**, the default, runs NUON games only; DVD-Video discs, Video
  CDs, audio CDs and NUON enhanced DVDs are refused with a short notice (for
  example "Video-CD Playback not supported with System: NUON (Nuance BIOS)").
  **Samsung DVD-N501** is the complete player for every disc, games too.
  **Samsung DVD-N501: Firmware Emulation (Restart)** chooses **LLE** (default,
  the former Full start mode) or **HLE** (the former Fast). The options that
  apply only to the player are named "Samsung DVD-N501: ..." and are always
  shown. No selector falls back to another mode by itself. The old keys
  `nuance_bios` and `nuance_start_mode` are ignored: select Samsung DVD-N501
  again in BIOS, or Nuance BIOS + Samsung Player if Fast was wanted. HLE checks the NIC11 image by
  its CRC, as LLE does. Notices use RetroArch's extended message interface.
- macOS app: `[System]` (`NUON` or `N501`) and `[FirmwareEmulation]` (`LLE` or
  `HLE`) replace `[PlayerStartMode]`. With `N501` every disc, games too, goes
  to the player, in LLE and HLE; with `NUON` the player's discs are refused
  with the core's message in the log.
- Samsung DVD-N501, LLE: the start no longer slows down each time the firmware
  invalidates the instruction cache; the compiled-code map is cleared page by
  page and skips pages that hold no code (`src/PageMap.h`).
- Samsung DVD-N501: the `.nic5` EEPROM dump is optional in LLE and HLE.
  Without it the player starts from the HAL's factory settings, with the CRC
  the firmware checks and the settings version of a used player ($8C; with the
  HAL's $88 the LLE firmware replaces them with its NTSC defaults), kept in
  memory only; a notice says so. Full no longer
  stops at the first EEPROM transfer, and PAL applies without a dump. The core
  and the macOS app no longer read or write `<firmware>.nv`.
- Samsung DVD-N501: the audio rate and the Video CD frame height follow the
  disc in the shared drive in both start modes, no longer the Fast model's own.
- The NIC11 image check, the player EEPROM, the remote's keyboard keys and the
  Samsung front display's contents (`SamsungFrontPanel::View()`) are shared by
  the core and the macOS app.
- Samsung DVD-N501: Fast and Full read discs with one drive and one CDI model.
  The drive passes sectors at 1x on the machine clock in both start modes (Fast
  delivered DVD data at twice the rate and sent about two thirds of it again);
  in Fast the HAL model makes the HAL's own CDI writes for `DRIVESEEKPHYSICAL`
  and the PE's CDI packets reach the same model. CDs in Fast play through the
  same drive. The drive moved from `src/AriesBoard.cpp` to `src/DiscDrive.cpp`.
- Samsung DVD-N501: without an EEPROM, Fast did not apply PAL (the factory
  settings failed the firmware's CRC check, which the HAL model does not make).
  Starting Fast from the factory settings instead of the `.nic5`, tried to make
  the firmware's switch to PAL more frequent, was removed: Riddick switched in
  11 of 20 starts, against about 1 in 2 with a used player's EEPROM.
- Samsung DVD-N501: the DVD region and the TV system are set as a region free
  firmware sets them. At the start the core patches its copy of the XAA v1.2
  flash, whose HAL fixes region 1 and NTSC, and with PAL selects PAL output in
  its copy of the EEPROM; the files are never written. This replaces the check
  of the firmware's `SIGETSETTING` address at every MPE instruction and the
  writes into its settings images. Fast start reads the same `.nic5` EEPROM,
  read only, and builds its settings image with the same values. The output
  follows the raster the firmware programs: an NTSC disc with PAL selected
  plays at 480 lines and 60 fields/s instead of 480 lines at 50. The standalone
  app has the settings as `[PlayerEEPROM]`, `[DVDRegion]` and `[DVDVideoSystem]`.
- Samsung DVD-N501: Fast and Full start keep the display registers in one place
  and draw DVD subpictures and menu highlights with the same code, based on the
  official project's (`src/pe_loader.cpp`). The second subpicture decoder
  (`src/AriesSubPicture.h`) is gone. A highlight is a list of colour changes,
  the subpicture switch is VDG register 1 bit 23, and the first column follows
  the PAL or NTSC raster. Subtitles no longer shift by a line while the player's
  information panel opens.
- Samsung DVD-N501: Full start shows films with the official project's MPEG frame
  code, as Fast start does, instead of composing the picture itself. The software
  renderer uses it too, so films in Fast are no longer solid green there. While a
  PAL disc starts in the 525-line raster, its picture fills the display. Frames
  with rows narrower than the display keep their full width on DVDs as well as
  on Video CDs.
- Samsung DVD-N501: each line of a film is read when the player fetches it, in
  Fast and Full start. Read at the end of the field, a picture could show the next
  frame at the top, with a straight seam.
- Samsung DVD-N501: Full start draws the player's menus and information panel
  with the official project's OSD code, as Fast start does, and both place them
  by their window. Over a PAL film Full did not show the information panel, and
  Fast stretched it to the whole height.
- Samsung DVD-N501: removed what the shared video output left unused: the MPEG
  plane decode of `src/AriesDisplayDma.h` and the copies of the OSD registers
  that only Full's own overlay code read.
- Merged the official project (andkrau/NuanceResurrection) at `95e0e6c`,
  including the Samsung application/PE fast-start path and MPE0 ROM tables.
- Merged the official project at `2382c4f`: BIOS calls accept pointers into
  another MPE's memory; `DeviceDetect` returns -1 for slots outside the
  Controller array; a connected controller is announced with `status` set;
  `MediaInitMPE` starts the media MPE without a pending branch; writing `cc`
  leaves `cf0`/`cf1` alone (interpreter and both compilers); pixel type 6
  stores Z with `st_pz`; pixel DMA indexes are signed for backward transfers;
  no texture fill from the frame on a pixel type change; kprintf `%c`;
  nuance-cli warns about packets that cross a cache line.
- The standalone app now shares the libretro core's engine updates.
- The Aries board model (Samsung DVD-N501 Sally, front panel, drive, SPB,
  CDI, raster, audio DMA, controller bus, timer 0) and the machine scheduler
  moved from the libretro adapter into engine files, `src/AriesBoard.cpp` and
  `src/MachineScheduler.cpp`, without changes in behaviour. The adapter hands
  them plain values.
- Engine code is no longer compiled only for libretro. Of the 142 `LIBRETRO`
  conditionals in engine files, those that model the machine are now common
  to the core and the standalone app; only frontend glue stays behind
  `LIBRETRO` (audio output device, flash persistence, shader error dialog,
  live audio, timing HUD, Windows buffer swap). The board model, the
  scheduler, the disc BIOS and the save-state code are part of every build.
  Engine diagnostics go through `src/EngineLog.h` (stderr by default, the
  frontend's log in the core). The optional DVD playback (FFmpeg) and CSS
  (libdvdread) options apply to every target and stay off by default.
- The standalone app (macOS, Linux and Windows) runs the machine on the
  core's 54 MHz scheduler instead of its own host-time loop. With the Nuance
  BIOS it now also behaves as the core does: CHD discs are read in place
  instead of being extracted to a temporary ISO; guest files are confined to
  the program's folder and use guest descriptors; disc menus, CD-Audio,
  Video CD and DVD presentation calls go through the disc BIOS; MPE registers are
  cleared on a cold boot; system timer 2 keeps its phase. It still feeds only the
  first controller port and does not boot the Samsung firmware.
- DVD and CD playback, the NUON presentation engine and the Samsung firmware
  run on one clock, the scheduler's 54 MHz cycles: system timers, video fields,
  audio and the disc drives follow it in both start modes. The presentation
  engine no longer estimates its time from host time. A host that is too slow
  plays the disc slowly but complete. Games with the Nuance BIOS keep their
  timing.
- The libretro core returns to the frontend on time while a disc plays below
  real time, and repeats the last picture. On an Apple M4 the CD-Audio test
  disc in Full start mode went from 54% to 64-68% of real time, and the Riddick
  DVD intro in Fast from 22% to 25-26%.
- Maximum game frame rate: the core option `nuance_max_fps` is again the
  official one (Configuration File, Unlimited, 30, 24, 20, 15) and applies to
  every game, as `[MaxFrameRate]` does in the standalone app.

- The MPEs run faster with the Arm64 JIT. A request to flush the code caches,
  which the program loader leaves pending on an MPE that only runs code in its
  own instruction RAM, no longer ends every chain of compiled blocks there. On
  an Apple M4 the Riddick film goes from 26% to 37% of real time in Fast.
- `[MPE3PacketHack]` is now `Disabled` by default: the scheduler counts packets,
  so the Tempest 3000 level select no longer needs it. The option stays. With
  the change above, on an Apple M4 the Riddick film goes from 26% to 56% of real
  time in Fast and from 36% to 59% in Full, and the CD-Audio test disc from 35%
  to 80-99% and from 64% to 94-100%.
- One MPEG decoder, the official project's `src/mpeg_hw.cpp`, for the Samsung
  DVD-N501 in Fast and Full and for games on the Nuance BIOS. This fork's own
  bitstream and macroblock model (`src/BduBitstream.cpp`, `src/BduMacroblock.h`,
  `src/BduVlcTables.h`), which ran in Full and with the Nuance BIOS, is gone.
  The Pulp Fiction Video CD no longer shows grey bands and mosaic pictures in
  Full; a few broken blocks remain in both start modes where a CD packet is lost.
- Save states hold the state of that decoder. Slots saved by earlier builds are
  refused.

### Removed
- `[MPE3PacketHack]`, the official option that compiled MPE3's system-bus code
  one packet at a time for Tempest 3000's level select, with its
  `NUANCE_MPE3_HACK` override and its checkbox in the macOS app. With the turns
  by slices it changed nothing: Tempest 3000 gave the same pictures, sound and
  state for 3,400 fields with it off, on or `T3K`, in LLE and with Nuance BIOS,
  and on it cost 7 to 78% of the speed. `nuance.cfg` files that have it still
  load: the setting is skipped.
- `src/DiscBios.cpp`, this fork's disc layer for the Nuance BIOS (HAL CD reads,
  DVD-Video navigation, disc launcher and return to the DVD menu). With System
  NUON refusing video discs and NUON enhanced DVDs, only Doom's CD reads still
  reached it. The RetroPad's L3/R3 DVD Display/Setup entries and the shoulder
  labels for them go with it.
- A second copy of the `NUANCE_ARM64_JIT`, `NUANCE_MPE3_HACK` and
  `NUANCE_MAX_FPS` overrides in `NuonEnvironment::Init()`, left by a merge. No
  change in behaviour.
- The "Tempest 3000: Frame Rate Hack" core option. With the 54 MHz scheduler
  Tempest 3000 never reaches its 30 FPS cap (about 14 frames a second in
  attract mode, 26 to 28 in level 1), so the hack no longer changed anything.

### Fixed
- Windows app: it links again. `SpinnerAddCounts` and `SpinnerUpdate`, the
  official project's spinner on the mouse X axis (`[Spinner]`), are back in
  `joystick.cpp`, and `bRun` is no longer local to `NuanceMain.cpp`.
- Wait loops: an MPE that stopped in its turn (a halt, another MPE's stop,
  MPE3 waiting for the field) still set the cycle of the next round, a round
  with no turn in it that existed only where no turn of another MPE came first.
  A parked MPE has no rounds, so the devices and the clock were looked at a few
  cycles apart with and without parking, and the system timers drifted apart:
  with Nuance BIOS the saved state of Tempest 3000 differed from a run that
  executes every turn from field 1430. Pictures and sound were the same.
- Nuance BIOS: loading a state while a game plays a film cell (The Next
  Tetris's backgrounds) decoded the cell again from its start, 355 ms after
  25 s of film on Apple M4. With Run-Ahead the film that the load replaces
  goes on from where it is: 3 ms, as in the other games.
- Nuance BIOS (Game Only) and Nuance BIOS + Samsung Player: a call of a BIOS
  or Presentation Engine handler took the decoded-packet cache entry of the
  stub in main memory that makes it ($80008CA0 for $F0008CA0), so each call
  decoded the stub again and interpreted it (a defect of the official core).
  Handlers now take no entry, with both CPU engines. Over the first 3,000
  fields on Apple M4 with the Arm64 compiler, The Next Tetris takes 34% less
  time, Ballistic 24% and Freefall 3050 A.D. 6%; the same pictures, sound and
  state as before.
- Interpreter: a packet interpreted on its own (in a delay slot, near an
  interrupt of the MPEG hardware, for a MediaRead, or after compiled code left
  it to the interpreter) ran the code that had been in local memory before an
  overlay was loaded over it, as the cache of decoded packets was flushed only
  before other packets. Since the turns by slices, with the Arm64 compiler and
  the interpreter alike, The Chronicles of Riddick (DVD) and Pulp Fiction
  (Video CD) stayed black and silent after the Samsung logo with Samsung
  DVD-N501, and Iron Soldier 3 with Nuance BIOS stopped showing pictures at
  field 300; they play as before again. The official core has the same fault,
  where fewer packets are interpreted on their own.
- Arm64 compiler: on MPE2, compiled code that came after a packet writing the
  whole of `cc` (`pop` of `cc`, as at the end of an interrupt handler) tested the
  coprocessor flags that the packet wrote, not the signals of the MPEG hardware
  that the interpreter puts back after each packet (Ballistic). Such packets are
  no longer compiled into blocks on MPE2.
- Save states with the Samsung player: the slot held uninitialised bytes after
  the entries of a subpicture highlight, so the same machine could give
  different slots (The Chronicles of Riddick, from its menu).
- Wait loops: a parked MPE that something woke during a turn of another MPE
  went on one turn late, since the turns by slices, when the change came from a
  step of that turn after its start: the saved state then differed from a run
  that executes every turn (Iron Soldier 3 with Nuance BIOS from field 286; one
  field in Doom, Tempest 3000, Riddick, Freefall 3050 A.D. and the GameStop CD).
  Pictures and sound were the same.
- Interpreter: a 4-bit pixel at x = 0 of a bilinear address took the nibble of
  the pixel addressed before it (Space Invaders XL with Nuance BIOS). The
  official core has the same fault.
- Arm64 compiler: a MediaRead was delivered, and the MPEG hardware's interrupt
  raised, at the end of a compiled block, later than with the interpreter
  (Merlin Racing and Iron Soldier 3 with Nuance BIOS); and after a block that
  ended at a jump with its delay slots, the saved state held the wrong address
  for the next packet in memory.
- Save states with Nuance BIOS: loading a slot rewrote the game's controller
  slot when the game had changed it, so the machine after a load differed from
  the one saved (Freefall 3050 A.D. during its opening film). A slot now holds
  the ports that had a controller (slot revision 19, older slots are refused),
  and only a change of those since the save is announced to the game.
- Run-Ahead: with Samsung DVD-N501 the screen stayed black. The machine follows
  host time, and Run-Ahead loads a state and runs two fields every frame, so the
  player never caught up. For eight frames after a load by Run-Ahead or netplay
  the machine now runs at the pace that RetroArch gives it, as in fast forward.
- Bedazzled with Samsung DVD-N501 and Nuance BIOS + Samsung Player: the chapter
  previews of Scene Selection showed the upper part of the film's picture only,
  enlarged. A small film window now shows the whole frame. The save state format
  changes: older slots are refused.
- Samsung DVD-N501 (LLE): the controller was always one with a spinner to the
  firmware, so that the D-pad did not choose the starting level in Tempest 3000.
  It is now the firmware's "Game Pad - Extended", with the same properties as
  the Nuance BIOS's controller.
- Samsung DVD-N501 (LLE): the Input options are applied from the start, not only
  when an option changes.
- Nuance BIOS and Nuance BIOS + Samsung Player: a state saved with two
  controllers and loaded with one no longer leaves the game a second controller.
- Core options changed just before a state is loaded are applied.
- With both Samsung values, the start of a game could bring the player back to
  its menu (about 1 start of Doom in 70). The firmware can start a disc command
  before it has written its arguments; the core corrects its copy of the
  firmware, never the file.
- Samsung DVD-N501 (LLE): games ran too slowly where they draw much. Pixel
  transfers now take 50% of the time of linear ones there, and Space Invaders XL
  keeps the pace of a real DVD-N501 with one controller connected (in Classic it
  was 12% slower; with two controllers it was 23% slower and is now 14%). The
  other two BIOS values keep 78% and their pace.
- Samsung DVD-N501 (LLE): Doom could stop at the player's logo with the notice
  "firmware paused at an unemulated CS0 board operation".
- Samsung DVD-N501: the small pictures of STROBE and DIGEST were almost black.
  The MPEs can now read part of an MPEG frame (motion predictor DMA in pixel
  mode) and load its pixels (type 0).
- JIT: two optimisations of `nuance.cfg` gave wrong results. With
  `[CompilerConstantPropagation]`, which the macOS app's file turns on and the
  core leaves off, a constant stored to `cc` cleared `cf0` and `cf1`; with
  `[CompilerDeadCodeElimination]`, off in both, no disc started when it was
  on alone.
- Samsung DVD-N501 (LLE): the player stayed on "Loading" with the empty tray
  closed, and on the logo when started without a disc. It now shows "No Disc",
  as with Nuance BIOS + Samsung Player.
- Samsung DVD-N501 (LLE): the tray opened during a game and closed at once
  stayed open. The player restarts then and lost the key.
- Samsung DVD-N501 (Full Player Experience): a power on no longer stops on the
  logo or on a black screen. The firmware leaves short moments unprotected from
  its own line interrupt, and one message is lost if its receiver is busy; the
  core corrects them in its copy of the firmware, never in the file (0 of 1,488
  starts fail, against 22 of 1,200).
- Nuance BIOS (Game Only): The Next Tetris and Interactive Sampler start. The
  `nuon.run` of these discs is the program of their DVD menu and is signed as a
  film's, so they were refused; the game beside it starts in its place. NUON
  enhanced films are refused as before.
- Iron Soldier 3 no longer stops on a black screen now and then on its way from
  one part to the next, such as from the menu to a mission: `MPEStop` of an MPE
  that runs the mini BIOS sends it back to its wait loop, as the VM Labs BIOS
  does, instead of halting it inside its audio interrupt handler.
- Samsung DVD-N501: Iron Soldier 3 showed the upper half of its mission screens
  only, and wider than they are. An OSD shown larger than its pixmap is now
  scaled, and a picture of an odd number of lines keeps its own window.
- With both Samsung values, an audio CD resumed in the pause before a track
  stayed silent. The firmware waits there for a track number that the disc does
  not give; the core's copy of the firmware is corrected, the file is never
  written.
- Save states: a program that uses the audio sample interrupt, such as the
  Merlin Racing demo of Interactive Sampler, had no sound after a state was
  loaded in the same session. Slot revision 13: earlier slots are refused.
- A program that has run wild no longer closes the core. A store to the space
  between the instruction tags and the control registers (`$20490000` to
  `$204FFFFF`) and an access past the last control register wrote outside the
  emulated machine; a load or store encoding without a meaning, or two memory
  instructions in one packet, used a null pointer; a DMA transfer could name an
  MPE that does not exist. The messages about illegal addresses stop after 100
  of a kind: they could fill the log with hundreds of megabytes in a second.
- The jump to an interrupt handler takes 3 cycles, as documented by VM Labs; it
  took 1. With Samsung DVD-N501 (Full Player Experience) a power on fails less
  often (1 of 288 starts against 18).
- Samsung DVD-N501 (Full Player Experience): a Restart or a power on during
  fast-forward boots as fast as the first start; it took about a third longer.
- Standalone app: the Kc/s in the window title count every packet; most were
  lost when a video field took more than one pass of the main loop.
- Nuance BIOS + Samsung Player: The Next Tetris plays its own logo and
  introduction instead of clips of the disc's menu. A program that the player
  starts finds its files in its own folder of the disc.
- A run with the Nuance BIOS no longer depends on how long the host took to load
  the program: guest time starts with the first video field. Two runs of Iron
  Soldier 3 with the same input are now the same.
- Pixel DMA transfers that step backwards (the A and B mode bits) start at the
  given x and y and count down from there, as on a Samsung DVD-N501; they
  started at the far end of the block (official `6547ef9`, merged with
  `9defa27`). The bar beside the heart in Freefall
  3050 A.D. is whole again.
- Samsung DVD-N501: the alpha of a 16-bit OSD (VDG `$2B` bits 0-7, 0 opaque
  to `$FF` transparent). Iron Soldier 3 fades its copyright text with it and
  leaves the OSD transparent over its intro films, which the software renderer
  hid behind black.
- Doom with Nuance BIOS + Samsung Player: the player took its data CD for a
  DVD and could not read it. It now gets the CD as with Samsung DVD-N501, a
  data-track seek lands one sector before the target (the player's sector
  reader needs the stream to be running when the target's sync comes), the
  emulated HAL writes the firmware's CDI configuration, and the Nuance BIOS
  mounts the disc's ROM disk on `/rom/` (`FileIoctl` `$30003`), starts its
  loader from there and empties the instruction cache in `CacheConfigX`.
- Video CD with Samsung DVD-N501 (Full Player Experience): Pulp Fiction stopped
  after 6 seconds. While the input of the coded data interface is off or in
  reset, the bytes from the disc are lost, as in the chip; before, they reached
  an MPE and filled the firmware's message queue. The memory waits of 18
  December had exposed it.
- Games that did not play with Samsung DVD-N501 (Full Player Experience) now do,
  without a rule for any of them:
  - Freefall 3050 A.D.: the audio DMA runs with every valid divider of the serial
    clock, and the display shows the pixel types 9, 10 and 11 (three pictures
    with one Z map).
  - Iron Soldier 3: the picture and the OSD are drawn with the windows that the
    beam went through. The BIOS closes them just before the field ends, and only
    the last line was left. A colour table packet writes both of its entries.
  - Doom: a data CD is in the player's drive. The firmware shows VM Labs' notice
    for uncertified programs; A starts the game. Audio input 2 can be routed to
    the coded data interface while its input is on.
- Freefall 3050 A.D. with Nuance BIOS + Samsung Player: its clips played from the
  wrong sector of the disc, over and over, and the game never began (since 17
  December). The BIOS now tells the game where its file is on the player's disc.
- An interrupt that a program unmasks is taken after the packet that follows the
  write to `intctl`, as the pipeline does (OEM Rev. 26, p. 27), in the
  interpreter and both JITs. Doom's return from a routine on its stack was lost.
- Samsung DVD-N501 (Full Player Experience): a program file without a disc is
  refused with a notice. The player stayed at its logo.
- Samsung DVD-N501 (Full Player Experience): a program may load the audio output
  words over the comm bus with the audio DMA off and the digital output on.
- Samsung DVD-N501 with **PAL (50 Hz)**: the player could stay in its 525-line
  raster, with the picture cropped and up to 1.5 s ahead of the sound. The race
  in the firmware was decided by the missing memory waits. Riddick now switches
  to 625 lines in 16 of 16 starts (8 LLE, 8 HLE), and the sound is within 10 to
  50 ms of the picture in both.
- Wait loops: an MPE in an idle loop was parked although an interrupt was
  about to be taken, so the handler's work was skipped with the loop. Not seen
  in a game with the turns of that version; with longer turns Tempest 3000
  crashed while it started.
- Standalone app (macOS): the JIT did not compile packets again for another
  program in an MPE's local memory, as the core does, and interpreted them.
  The Riddick film (LLE) ran at about 40% of real time on an Apple M4, now at
  92 to 100%.
- JIT: `add_sv` and `sub_sv` could read two of their four lanes after another
  instruction of the packet had replaced them.
- JIT: a block that cleared interrupts through `intclr` did not raise the DMA
  ready interrupts again, as the interpreter does.
- JIT: reading `mdmactl` hid the two DMA error bits that the interpreter
  returns.
- Nuance BIOS: a presentation engine (`[PresentationEngine]`) plays a
  program's clips from its disc image. Freefall 3050 A.D.'s intro clips play
  from the CHD; they stayed black with andkrau's reader, which opened the clip
  as a file on the host, where a disc image has none.
- The comm bus now takes 4 cycles to carry a packet. Before, a packet waiting for
  a full receive buffer arrived in the same cycle the receiver read `commrecv`,
  before it read `comminfo`. The Samsung firmware then dropped a Video CD packet
  now and then, which broke a few picture blocks of Pulp Fiction in Fast and Full.
- MPEG field predictions took the vertical half-pel from the wrong bit of the
  motion command and never interpolated, so interlaced DVDs (Riddick) drifted
  from the source within a group of pictures.
- `Nuance.vcxproj`: list `src/AriesBoard.cpp`, `src/DiscDrive.cpp` and
  `src/SamsungFrontDisplay.cpp`, which the HAL model and the PE loader now
  call (not built with Visual Studio here).
- Samsung DVD-N501: Full start ignored the **CRT Filter** option, and the same
  setting in `nuance.cfg`, until an option was changed during play.
- The software renderer read pixmaps whose rows are longer than the part shown
  at the wrong row distance.
- Full start mode could stop the Samsung firmware when it turned the display off
  in the middle of an MPEG line list.
- Arm64 difftest messages go to stderr outside the libretro core; the
  standalone app failed to link without it.
- `ReplaceNewline` stopped only at a newline and ran past the end of a trimmed
  configuration line, which aborted the standalone app at startup.
