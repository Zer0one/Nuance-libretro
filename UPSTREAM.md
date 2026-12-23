# Upstream and comparison sources

This fork, [Zer0one/Nuance-libretro](https://github.com/Zer0one/Nuance-libretro),
is a GitHub fork of the official NuanceResurrection project. The libretro core
(`BUILD_LIBRETRO`) and the macOS standalone app (`NUANCE_MAC_STANDALONE`) are
built from the same source tree. Development happens on `master`, the same
branch name as the official project. Changes meant for the official project go
there as pull requests from this fork.

All remotes except `origin` are read-only (`pushurl = no_push`). Integrations
are full merges for `upstream`; from comparison remotes, single changes are
ported and credited in the commit message. Record every integration here.

## upstream: official project

| | |
| --- | --- |
| Repository | [andkrau/NuanceResurrection](https://github.com/andkrau/NuanceResurrection) |
| Branch | `master` |
| Integrated revision | `26e2a46` (2026-12-23, "Merge pull request #166 from Insomniac8/multi-controller") |
| How | Full merges: `1947764` up to `95e0e6c` (33 conflicts resolved), then the merge of `2382c4f` (18 commits; conflicts in `src/dma.cpp`, `src/video.cpp`, `src/joystick.cpp`, resolved as below), then the merge of `9defa27` (2 commits, no conflicts), then the merge of `26e2a46` (2 commits; conflicts in `src/joystick.cpp`, `src/libretro.cpp`, `src/NuanceMain_linux.cpp`, resolved as below) |
| Not yet integrated | Nothing, checked 2026-12-23 |
| License | `License.txt` (non-commercial redistribution) |
| Push | Disabled |

Merge of `2382c4f`: `src/dma.cpp` and `src/video.cpp` take the official
version (the same fixes were already here; the official comments are kept).
In `src/joystick.cpp`, `ControllerInitialize` keeps this fork's per-slot
initialization, where a slot has a controller only when one is connected (a
DVD player needs no controller), and takes the official status rule: a
connected controller has `status` set as well as `changed` when it is
announced (`a0cc854`). The official "controller 1 is always connected" is not
adopted. `DeviceDetect` takes the official -1 (unchanged) for slots outside
the Controller array or before it exists (`5ecbbf3`).

Merge of `9defa27`: official version of `src/dma.cpp` (`DMABiLinear`) and
`src/bdma_type6.cpp` (`BilinearWalkOrder`) taken as it is. A backward pixel
transfer starts at the given x and y and counts down (`6547ef9`, measured with
nuon-probe on a DVD-N501). This fork's DMA times (`src/DmaTiming.cpp`) count
the pixels, not the direction, so they do not change.

Merge of `26e2a46` (up to four controllers, `5204bb7`): the official slot
model is taken as it is: players 1 to 4 in slots 1, 5, 2 and 3 (`PlayerSlot`),
`slotConnected`, `ControllerSetConnected`, `ControllerIsConnected`, and
`ControllerInitialize` announcing every connected slot. This fork's players
sit on top of it in `src/joystick.cpp` (`SetGamepadPort`,
`SetConnectedControllers`, `SetGamepadButtons`, `ReconcileLoadedGamepads`, now
for four players): the frontend's Device Type None takes any player away,
player 1's too, and `DeviceDetect` keeps this fork's order (unchanged, then
removed, then connected). Every slot has the profile's properties
(`nuonControllerProperties`); `[Spinner]` adds the spinner to slot 1, as
before. The libretro core keeps its own input code (option categories, the
spinner, the Samsung firmware's controller bus) with the official option's key,
name and values (`nuance_players`, "Number of controllers connected", 1 to 4),
which replaces Connected Controllers, and four ports; Samsung DVD-N501 (Full
Player Experience) takes players 1 and 2 (the bus has one pad on each port) and
refuses 3 or 4 with a notice. The save state keeps four players (slot
revision 22). `src/NuanceMain_linux.cpp` takes the official callback with the
stick, and in the macOS app with Samsung DVD-N501 sends players 1 and 2 to the
bus, Z's slot 0 to player 1's port. The apps' line that unplugged the second
port is dropped: the official input managers connect players 2 to 4 by their
bindings. Windows, Linux and nuance-cli take the official code; they were not
built here.

Deliberate differences from the official behaviour, in this fork's frontends
(the official files keep theirs):

- **Video discs with the Nuance BIOS.** The official project starts the DVD
  player for a video disc when `[PlayerROM]` is set, and without it starts a
  NUON enhanced DVD's own program (`NUON/nuon.run`) on the Nuance BIOS
  (`ResolveGameFile`, `src/archive.cpp`). Here Nuance BIOS (Game Only) plays
  NUON games only: DVD-Video discs, Video CDs, audio CDs and NUON enhanced DVDs
  are refused with a notice ("... Playback not supported with BIOS: Nuance
  BIOS (Game Only)"), and the other two BIOS values play them. Andrea's decision,
  2026-12-17. The core and the macOS app recognise the disc themselves
  (`src/PlayerDisc.h`).
- **The player's settings file.** The official HAL model keeps the player's
  settings in `<rom>.nv` beside the ROM. The core keeps them in
  `nuance/<firmware>.nv` in the frontend's save directory (beside the firmware
  without one), the macOS app in `<rom>.nv` in its data folder. The file is
  made on the first start from the `.nic5` EEPROM dump, or from the HAL's
  factory settings with their CRC, and both start modes read and write it
  (`n501BoardSettings`, `src/hal_n501.cpp`); the dump is never written.
- **Disc reading speed.** The official `MediaRead` delivers a block every
  1000 turns of the calling MPE; here it delivers one every 79861 cycles of
  54 MHz (1.48 ms of emulated time, DVD 1x), and the **Disc Drive Speed** option
  (`[DiscDriveSpeed]`) sets the pace of every disc reader (`src/DiscSpeed.h`).
- **Disc access.** The official `MediaRead` stays the default, **Direct
  (Nuance)**; **Nuance BIOS: Disc Access Mode** Emulated Drive adds a second path
  in `src/media.cpp` that reads by sector with the shared disc drive's timing.

## libretro: libretro mirror

| | |
| --- | --- |
| Repository | [libretro/NuanceResurrection](https://git.libretro.com/libretro/NuanceResurrection) (GitLab) |
| Branch | `master` |
| State | Identical to `upstream` at `2382c4f` when last fetched (2026-12-15) |
| Why tracked | It could diverge from andkrau in the future |
| Push | Disabled |

## Comparison remotes

| Remote | Repository | What was integrated | Push |
| --- | --- | --- | --- |
| `jake74` | [jake74/NuanceResurrection](https://github.com/jake74/NuanceResurrection) | macOS OpenGL and Arm64 JIT (merge `5dd7709`); selected reload, disc, flash, video, spinner, scheduling and JIT delay-slot backports from `macos-arm64` up to `796f1b5` (`fa99457`). The full `macos-arm64` tip is not merged. | Disabled |
| `wizzardsk` | [WizzardSK/nuance-libretro](https://github.com/WizzardSK/nuance-libretro) | Original Linux/libretro port (shared ancestry); interpreter cache and empty media callback fast path, ported from `46a55f3` and `cd2d753` in `fa99457`. | Disabled |
| `om3gazx` | [OM3GAZX/nuance-libretro](https://github.com/OM3GAZX/nuance-libretro) | Software renderer: XRGB8888 CPU path (`93639d2`, `fdbf346`) and studio-range color conversion (`347ba47`), shared with `silvergun08`. | Disabled |
| `silvergun08` | [Silvergun08/nuance-libretro](https://github.com/Silvergun08/nuance-libretro) | Same software renderer work as `om3gazx`. | Disabled |

The listed comparison commits were ported, not merged, so they are not
ancestors of `master`. To see what a comparison remote still has that the
official project lacks:

```sh
git fetch --all
git log --oneline upstream/master..jake74/macos-arm64
```

## To propose to the official project

- **`MediaRead` paced by emulated time** (`src/media.cpp`). Blocks are due by
  the guest clock of the timers and video fields rather than by turns of the
  calling MPE, so the pace no longer depends on the host or the CPU engine and
  the drive keeps reading while the program waits, in `VidSync` or elsewhere;
  `MediaAdvanceFields` is no longer needed. Tempest 3000's music, which stalled
  at about 20000 turns a block, plays throughout at DVD 1x. The official
  project's `useconds_since_start()` can serve as that clock; this fork's
  guest clock (`GuestTimeUs`) also stops with the emulation and is saved in
  save states.

- **`PageMap::InvalidateRegion` page by page** (`src/PageMap.h`). The same
  result as invalidating every address, with pages and 8 MB ranges that hold
  no compiled code skipped: a firmware that invalidates the instruction cache
  often (the Samsung DVD-N501's BIOS) no longer walks 16 MB each time.

- **Samsung DVD-N501 front display in the standalone app.** The panel's state
  comes from shared code in both start modes and is read with
  `SamsungFrontPanel::View()` (`src/SamsungFrontPanel.h`); the libretro core
  draws it over the picture. How the standalone app shows a second display is
  andkrau's choice.

- **Gamepads and a second controller in the standalone app.** The macOS app, like
  the official Linux port, reads the keyboard only. The machine side is shared
  with the libretro core (`src/joystick.h`), for every BIOS value:
  `SetGamepadPort` when a gamepad is plugged in or taken away,
  `SetConnectedControllers` for the setting (1 or 2) and `SetGamepadButtons`
  once a frame for each port. Reading the gamepads, their buttons and the
  setting's place are andkrau's choice.

- **Packets interpreted on their own after an overlay** (`FetchDecodeExecute`,
  `src/mpe.cpp`). The cache of decoded packets is flushed after an overlay is
  loaded only before a packet that looks for compiled code; one interpreted on
  its own (official: in a delay slot, or after `interpretNextPacket`) runs from
  the cache, so it can run the code that was there before. Fixed here on
  22 December by flushing before any interpreted packet: since this fork's
  turns by slices it stopped The Chronicles of Riddick, Pulp Fiction and Iron
  Soldier 3. Pull request only with the maintainer's ok.

- **BIOS and Presentation Engine handlers in the cache of decoded packets**
  (`FetchDecodeExecute`, `src/mpe.cpp`). A handler at $F0000000 and above runs
  as C++ but took the cache entry at its own address, which is also the entry
  of the Presentation Engine's stub in main memory that calls it ($80008CA0
  for $F0008CA0), so every call decoded the stub again and it never got
  compiled. Fixed here on 22 December: a handler takes no entry. With Nuance
  BIOS, The Next Tetris interpreted 7.7% of its packets and now takes 34% less
  time, Ballistic 24%, Freefall 3050 A.D. 6%; the same machine as before. Pull
  request only with the maintainer's ok.

- **`MPE3PacketHack`.** Removed in this fork on 22 December (official: an
  option, Enabled in its `nuance.cfg`): with the MPEs' turns by slices of the
  machine clock, Tempest 3000 runs the same with it on, off or `T3K`. The
  official scheduler does not have the slices, so a removal upstream only goes
  with them (ROADMAP).

## Measurements and documents used

No code was taken from these. They give the figures of `src/MemoryWaits.cpp`, `src/DmaTiming.cpp` and `MPE::DEAD_CYCLES`.

| Source | Used for |
| --- | --- |
| VM Labs, *NUON Multi-Media Architecture*, rev. 26, in [cubanismo/nuon-sdk](https://github.com/cubanismo/nuon-sdk/blob/main/vmlabs/doc/NUON-Architecture-26-OEM.pdf) | Shape, search order and tag RAM of the MPE caches (p. 14-16, 57-58); dead cycles of a taken `,nop` branch (p. 24); DMA commands pending and active, the buses that the MPEs share (p. 147-148, 157-158); MPEG pixels and the motion predictor command's pixel mode (p. 34, 153-154) |
| [jim-edwards/nuon-probe](https://github.com/jim-edwards/nuon-probe/tree/disc-v1.4/docs/results), run on a Samsung DVD-N501 | Cycles of a miss on the Main Bus, the way that a miss replaces, stores allocate; cycles of a taken `,nop` branch; cycles of linear DMA transfers |
| jim-edwards' MAME fork (`ariesdma.cpp`) | The fit of nuon-probe's DMA runs: cycles of a command, for each long, and how long the bus stays busy |
| [Recording of Space Invaders XL on a Samsung DVD-N501](https://www.youtube.com/watch?v=yNyr4m1rtK8) | Time of a pixel DMA transfer, calibrated on the pace of the invaders |
| [MoparStephen/SpeedTest](https://github.com/MoparStephen/SpeedTest), run on a Samsung DVD-N501 | Cycles of a miss on the System Bus (nuon-probe has 72 for 32 bytes where this gives about 50) |

## Merged local history

| Source | Revision | How |
| --- | --- | --- |
| macOS standalone app (former `macos-standalone` branch of this fork) | `d9cd196` | Merge `b215169`, 2026-12-15 |

## Vendored code

| Path | Source | Revision |
| --- | --- | --- |
| `external/asmjit` | asmjit (git submodule) | `0bd5787` |
