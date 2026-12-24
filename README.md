# Nuance 0.6.8

A NUON (VM Labs) emulator for Windows and Linux, and for macOS as a standalone app and a libretro core.

Copyright 2002 - 2007 Mike Perry and 2020 - 2026 all the open source contributors (see separate license.txt)

Continued using the released source/docs in honour of the original author by Carsten Waechter (toxie at ainc.de) in 2020.
Linux/libretro port by WizzardSK in 2026.

NUON is/was a trademark of Genesis Microchip, Inc.

## Disclaimer

This emulator was developed in a clean room setting, using only the Nuon SDK
architecture documentation, the llama assembler, vmdisasm disassembler, and
lots of hand crafted automation tools to help generate assembly files and
parse the output.  We cannot guarantee that this program will not blow up your
computer.  It is certainly capable of causing memory access violations.  If
you lose unsaved data while playing with it, don't say that we didn't warn you.

## Requirements

This emulator requires SSE2 instruction support, at least 200 Megabytes
of free RAM, and an OpenGL 1.5 implementation with support for GLSL,
so basically any halfway recent machine can run it.

The emulator is completely and utterly CPU bound.  Some machines
may even suffer reduced performance when
running the less demanding SDK demos, or may hang on certain game situations
(in the latter case try disabling AudioInterrupts in the `nuance.cfg`, at
the cost of missing or screwed up sound).

## Installation (Windows)

Extract the distribution files into a new directory, click on Nuance.exe and you're
good to go.  The bios.cof, minibios.cof and minibiosX.cof files contain Aries assembly
implementations of some BIOS routines and a complete miniBIOS.  These files must be
kept in the same directory as the main executable, plus all the GLSL shader files (.vs, .fs).

## Installation (Linux)

### 32-bit build

The original x86 JIT dynamic recompiler requires a 32-bit build.

```bash
sudo apt install gcc-multilib g++-multilib libgl1-mesa-dev:i386 libx11-dev:i386 libpulse0:i386
mkdir build32 && cd build32
cmake .. -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS="-m32" -DCMAKE_CXX_FLAGS="-m32" -DCMAKE_EXE_LINKER_FLAGS="-m32"
make -j$(nproc)
```

### 64-bit build

This one uses asmjit.

```bash
sudo apt install build-essential cmake libgl1-mesa-dev libx11-dev libsdl2-dev
mkdir build64 && cd build64
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j$(nproc)
```

The bios.cof, minibios.cof, minibiosX.cof, nuance.cfg and GLSL shader files are
automatically copied to the build directory by CMake.

## Installation (macOS)

The fork integrates the [official Libretro master](https://git.libretro.com/libretro/NuanceResurrection) at `2382c4f`.

On macOS, Nuance runs as a libretro core inside RetroArch or as a standalone app
(see [Standalone app](#standalone-app-macos) below). The core was tested on Apple
Silicon (macOS 27, RetroArch 1.22.2).

```bash
git submodule update --init --recursive
cmake -DCMAKE_BUILD_TYPE=Release -DBUILD_LIBRETRO=ON -B build-libretro
cmake --build build-libretro --parallel

RA=~/Library/Application\ Support/RetroArch
cp build-libretro/nuance_libretro.dylib "$RA/cores/"
cp dist/nuance_libretro.info "$RA/info/"
mkdir -p ~/Documents/RetroArch/system/nuance
cp bios.cof minibios.cof minibiosX.cof nuance.cfg ~/Documents/RetroArch/system/nuance/

# The core needs RetroArch's compatibility-profile "gl" driver. With the default
# driver RetroArch picks a core-profile context and the core fails to start.
mkdir -p "$RA/config/Nuance"
echo 'video_driver = "gl"' > "$RA/config/Nuance/Nuance.cfg"
```

Use a universal RetroArch build (Homebrew: `brew install --cask retroarch-metal`);
the plain `retroarch` cask is Intel-only. Then Load Core -> "VM Labs - NUON (Nuance)"
and Load Content.

On Apple silicon the core has its own Arm64 dynamic compiler (see
[docs/arm64-jit-plan.md](docs/arm64-jit-plan.md)), and it is on by default:
`[Arm64NativeCode]` in `nuance.cfg` is `Auto`. With it Tempest 3000 runs at the
speed of the original hardware on an M4 Pro; interpreted, it manages about
5 fps. The core checks at start-up that it is allowed to run generated code
(RetroArch is) and falls back to the interpreter if not. With the compiler on,
the emulation runs on its own thread, and each processor is held to the speed
of the real one. Timers, video fields, audio and disc reads follow the same
machine clock; when the host cannot keep up, a game keeps real time and its
processors run slower, while the DVD player slows down as a whole.

The four processors (MPEs) take turns by slices of 64 cycles of the machine
clock: a turn that begins in a slice goes on to the first jump at or past its
end, and one that sends a message on the comm bus, raises an interrupt or
answers the disc drive ends at once. Arm64 compiled code stops at the same jump
as the interpreter, so both CPU engines give the same machine, whatever has been
compiled: the same pictures, sound and save state, field by field and after a
state is loaded, in the 18 cases tested (games, a NUON film, a DVD, a Video CD
and an audio CD, with the three BIOS values). A state saved with one engine goes
on the same with the other. One thing still follows the host: the speed of the
processors when the host cannot keep up (above). The time of day that the
Nuance BIOS gives a game (`_TimeOfDay`, with Nuance BIOS (Game Only) and Nuance
BIOS + Samsung Player) is the host's local time when the machine starts, which
then goes on with the machine clock; the start and the local time offset are in
the save state, so a load, Run-Ahead, Rewind and netplay see the same time. This
is a deviation from the official core, which reads the host's clock at every
call. The offset stays the one at the start, also across a change of daylight
saving time. The x86 compiler of the Windows and Linux builds ends its turns
the same way; it builds, but has not been run with this change. On MPE2 Arm64
compiled code also runs while the MPEG hardware works, up to the block that
could reach the hardware's next interrupt.

Options that matter here:

- `[Arm64NativeCode]`: `Enabled`, `Disabled` or `Auto`. `NUANCE_ARM64_JIT=0`
  in the environment switches the compiler off for one run.
- `[MaxFrameRate]`: a cap on how fast a game draws, for example `30`.
  `Disabled` by default. In the libretro core the same setting is the
  **Maximum game frame rate** option.
- `NUANCE_PERF=1` logs emulation speed, stalls and what the compiler could
  not compile; `NUANCE_LOG_FILE=<path>` writes the core's log to a file. A
  build with `-DNUANCE_PERF_COUNTERS=ON` also logs each MPE's busiest
  addresses and which of them are wait loops (a branch back within 24
  packets, with no store and no call in the loop).
- An MPE that waits in a loop is parked: its turns are counted, not executed,
  until something the loop reads changes, and it goes on from the packet and
  the machine cycle it would have reached. The loop may store to `intctl` if
  the store leaves it as it was. A sender whose comm bus packet is refused,
  because the target's receive buffer is full, and that sends it again waits
  in the same way, until the target can take it. In the libretro core
  `NUANCE_PERF=1` logs how many packets were counted this way.
  `NUANCE_WAIT_LOOPS=0` in the environment executes every turn; the machine's
  state is the same either way.

On other Arm64 hosts the compiler is built in but untested and off unless
asked for.

### Libretro Core Options and Save Files

**Quick Menu → Core Options → System → BIOS (Restart)** has three values. **Samsung DVD-N501 (Full Player Experience)** (LLE), the default, boots the original firmware from reset: it is the complete DVD player and takes every disc, NUON games too. It needs the XAA v1.2 NIC11 dump in the RetroArch system directory as `nuance/dvd-n501_xaa_ver1.2.nic11`; without it Nuance BIOS (Game Only) runs instead, with a notice, and the log names the file; the option keeps its value. **Nuance BIOS (Game Only)** runs NUON games only and needs no dump: DVD-Video discs, Video CDs, audio CDs and NUON enhanced DVDs are refused with a short notice such as "Video-CD Playback not supported with BIOS: Nuance BIOS (Game Only)". The Next Tetris and Interactive Sampler are signed like those films, because their `nuon.run` is the program of the disc's DVD menu, which only the player can run; the game on the disc starts in its place: the program (`.cof`) with a data file of its own name, The Next Tetris, or else the first one of the folder, the Merlin Racing demo on the Sampler. The refusals and this direct start are the differences from the official project, which shows a black screen for such a disc without a player's firmware. Select this value for a loose program file, too. Samsung DVD-N501 (Full Player Experience) refuses a loose program file with a notice. Its firmware checks the signature of a disc's NUON program, and knows only the key of the US and European discs: **Samsung DVD-N501: NUON Disc Region (Restart)**, **Auto** by default, also starts the discs signed for another region, such as Jjangguneun Monmallyeo 3 (Korea), and still checks the others. **USA and Europe (Default)** keeps the firmware's check alone, which refuses them as a US player does. **Allow Foreign Region** lets the player load discs from regions other than its own; the program's content is still checked, so a modified program is still refused. The option changes the core's copy of the firmware; the file is never written. **Samsung DVD-N501: Firmware Fixes (Restart)**, **Enabled (Default)**, corrects in the same way faults of the player's own firmware, with both Samsung values: about 2 power ons in 100 stopped on the logo or on a black screen, some starts of a game (about 1 in 70 for Doom) brought the player back to its menu, and an audio CD resumed in the pause before a track stayed silent. **Aggressive (All Disc Commands)** also corrects nine more disc commands with the fault behind Doom's, where it has not been seen to do harm. **Disabled (Original Firmware)** runs the original code with these faults. [docs/dvd-player.md](docs/dvd-player.md) lists them. It shows VM Labs' notice before Doom; press A to start it. **Nuance BIOS + Samsung Player** (HLE) runs the player's presentation engine and application on the emulator's BIOS and HAL and needs the same dump, with the same fallback; it reaches the disc sooner, without the firmware's start, and starts Doom the same way: the player asks whether to play the enhanced mode, then VM Labs' notice comes; press A at each. A value saved in RetroArch's options stays as it is. The options named **Samsung DVD-N501: …** apply to the two values with the player and are always shown. Both draw the film, subtitles and the player's menus with the same code and either renderer. Apart from the missing dump, no option switches to another mode by itself: what a mode lacks is refused with a notice. **Samsung DVD-N501: DVD Video System (Restart)** defaults to **Firmware Default**. Select **PAL (50 Hz)** to play PAL discs, with 576-line output at 50 Hz; NTSC discs keep their 480 lines at 60 Hz. DVD Region defaults to the firmware setting (region 1 on XAA v1.2). Choose a DVD region or **Region Free**, then restart the content. Both settings change the core's copies of the firmware and of the player's EEPROM, as a region free firmware does ([details](docs/dvd-player.md#dvd-region-and-tv-system)); the files are never written. **Samsung DVD-N501: DVD Video Decoder** defaults to **MPEG Hardware**, the emulated decoder. **FFmpeg (Faster)** decodes the film's pictures outside the emulated machine, at once and without a restart; menus, sound and subtitles stay the firmware's ([details](docs/dvd-player.md#video-decoder)). Place the player's EEPROM dump next to the flash as `nuance/dvd-n501_xaa_ver1.2.nic5`. It is optional. On the first start the core copies its settings into one writable player settings file, `nuance/dvd-n501_xaa_ver1.2.nic11.nv` in RetroArch's save directory (beside the firmware without one), or starts that file from the HAL's factory settings, with a notice, when there is no valid dump. LLE and HLE then read and write only that file; the `.nic5` is never written. The player stores its settings there when it is switched off with the remote's POWER (R3 or O, see below). The core switches the player off before the content closes or restarts, so Setup changes are kept: Restart is POWER off and on. Restart to apply.

**CPU Engine (Reload Content)** is under **System** on builds with a JIT. **Automatic** uses the configured engine. Select **Interpreter** or **JIT**, then close and reopen the game to apply the choice. The selection also applies to the Samsung firmware in LLE. The ARM64 JIT runs its startup check: if it fails, **JIT** refuses the content with a notice, and **Automatic** uses the interpreter and says so. Outside Apple silicon, **Automatic** runs the Samsung firmware with the interpreter, the only engine validated for it there.

**MPE Clock (Overclock)** is under **System** and applies at once. It sets how fast the four MPEs run: **100% (Native)**, the default and the real hardware, **125%**, **150%** or **200%**. See [MPE clock](#mpe-clock). The macOS app reads the same setting from `[MpeClock]` in `nuance.cfg`. **Samsung DVD-N501: MPE Clock Scope**, under **System**, applies at once to Samsung DVD-N501 (Full Player Experience): **Game Code Only**, the default, keeps the player's resident firmware at its real speed while a NUON game runs at the MPE Clock, and plays DVD-Video, Video CDs and audio CDs at the real speed; **All Code** speeds up everything. The macOS app reads it from `[MpeClockScope]` (`GameCodeOnly` or `AllCode`).

**Disc Drive Speed** is under **System** and applies at once, to every disc reader: the disc drive, which serves the Samsung player and the programs that read their disc through the HAL without it (Doom's CD, the clips of a presentation engine), and the Nuance BIOS `MediaRead`. **Native**, the default, is each medium's own speed: DVD 1x and CD data 2x. **2x**, **4x** and **8x** multiply it. **Immediate** delivers data as soon as the program takes it, without seek time. CD audio always plays at 1x. Not every game takes data faster than its drive gave it, as with the faster CD loading of other cores: Doom (shareware) stays at "loading doom..." at every speed but Native, and Iron Soldier 3 stays black after the NUON logo with Immediate (8x plays). With Samsung DVD-N501 (Full Player Experience) DVD films play as at Native up to 4x, and Bedazzled's 2X search comes closer to its nominal speed; at 8x and Immediate they stutter, because the player's own firmware, made for its 1x drive, loses the sectors that follow one another without a pause. The speeds stay exact for every disc: select Native for these games, and at most 4x for films with Samsung DVD-N501. The macOS app reads the same setting from `[DiscDriveSpeed]` in `nuance.cfg`.

**Nuance BIOS: Disc Access Mode** is under **System** and applies to the next read. It selects how the Nuance BIOS's `MediaRead` gets a game's files. **Direct (Nuance)**, the default, takes the blocks from the host's file or the disc image, each request on its own. **Emulated Drive** finds the file's sectors in the disc's file system and reads them as the emulated disc drive does: one request after another, with the drive's wait before the first sector (a DVD: one sector time; a CD: the seek), then at the medium's speed. **Disc Drive Speed** applies to both. A game started from a folder has no disc image: with Emulated Drive each file is then a disc of its own, read in place, and no image is written. Distances between sectors cost no time, as for the other readers of the drive. The option applies to **Nuance BIOS (Game Only)** and **Nuance BIOS + Samsung Player**. **Samsung DVD-N501 (Full Player Experience)** always reads through the drive with its own BIOS. Programs that read their disc through the HAL (Doom) always use the drive. The macOS app reads the same setting from `[DiscAccessMode]` in `nuance.cfg`: `Direct` (the default) or `EmulatedDrive`.

**Renderer (Reload Content)** is under **Video**. **Automatic** (the default)
on macOS tries `gl` first only when that driver is configured in RetroArch.
If RetroArch rejects it and allows driver switching, the core tries `glcore`.
With any other configured driver, the first choice is `glcore`. If a switch
would be needed, RetroArch must allow it. If OpenGL is unavailable, **Automatic**
uses **Software** with the current driver and shows a notification; **OpenGL** refuses the content with a notice. Software
composes the NUON main and overlay channels on the CPU and uses nearest-neighbor
scaling. Close and reopen content after changing the renderer.

**CRT Filter** selects the built-in shader for the OpenGL renderer and can be
changed while content is running. **Configuration File** uses the value loaded
at game startup. For the RetroArch display effect, copy the [Nuance shader folder](dist/shaders/Nuance) into the frontend shader directory. With the `gl` video driver, set **CRT Filter** to **Disabled**, then select **Quick Menu → Shaders → Load Preset → Nuance → Nuance CRT.glslp**.

**Maximum game frame rate** caps how fast every game draws (**Unlimited**, 30,
24, 20 or 15 FPS); **Configuration File**, the default, uses `[MaxFrameRate]`
from `nuance.cfg` (`Disabled` unless changed). It does nothing with
Samsung DVD-N501 (Full Player Experience), whose own firmware answers the game.

**Quick Menu → Core Options → Video → Timing / FPS Overlay** uses the Model2EmuEx timing panel. Off is the default. Auto uses 13 px. Sizes from 11 to 14 px apply on resume. Each sample covers 61 frontend callbacks. **Actual** measures their wall-clock cadence. **Machine**, **Video**, **Audio** and **Audio Submit** show where callback time goes. **Worst** is the longest callback in the window. **Engine cap** estimates capacity from machine plus video time, and **Callback cap** uses total callback time. Both include any waits inside the measured code.

The title shows the nominal NUON field rate. **Output** counts completed fields per wall-clock second. **Speed** expresses output as a percentage of the nominal rate. **Repeats** counts submissions that reuse a field or omit a picture. **Game** counts observed full-screen game buffer switches per second. A dash means the core could not identify frame boundaries, including during interlaced output, in-place drawing or DVD playback.

The Input options select a D-pad, a native NUON analog stick, or a spinner driven by the left stick or mouse. In spinner mode with Nuance BIOS (Game Only) and Nuance BIOS + Samsung Player, movement temporarily advertises a quadrature spinner to the game, and D-pad input takes priority immediately. With Samsung DVD-N501 (Full Player Experience) the controller has the spinner all the time, as on a real player, whose firmware asks what a controller is only when it is plugged in: Tempest 3000 is played with the spinner and the D-pad, but the starting level and the initials for the high scores are chosen with the stick or the mouse only. For the D-pad there, select the D-Pad profile. Of the ten games at hand only Tempest 3000 reads a spinner. Sensitivity, inertia and direction apply to spinner mode. Changing the profile updates the emulated controller, which a game may report as a controller change.

**Quick Menu → Core Options → Input → Number of controllers connected** sets how many controllers are plugged into the player: **1**, the default, to **4**, the official core's option with its name and values. Select 2 for games with two players, such as Battle Mode in Space Invaders XL. Players 2 to 4 use RetroArch's ports 2 to 4: player 2 is on the player's second port, players 3 and 4 on a multi-controller adapter in the first (see Multiple controllers). It applies at once. RetroArch puts a controller in every port whether you have one gamepad or more. Quick Menu → Controls → Port N Controls → Device Type → None still unplugs that controller, player 1's too; in the official core player 1 is always connected. Samsung DVD-N501 (Full Player Experience) takes 2 at most, one on each port of the player, as its firmware talks to the controllers itself and an adapter is not modelled: 3 or 4 is refused there with a notice, such as "Number of controllers connected: 4 not supported with BIOS: Samsung DVD-N501 (Full Player Experience)", and players 1 and 2 play. A second controller slows games down with that value. Every controller has the Controller Profile Type, the spinner too; in the official core players 2 to 4 have a plain pad, with the stick only in NUON Analog Stick. A save state keeps the controllers that were connected when it was saved.

**Quick Menu → Core Options → Input → Samsung DVD-N501: Infrared Remote (Restart)** applies to the two values of **BIOS** with the Samsung player. The Samsung firmware lists the player's infrared remote as a controller, in the first slot of the controller array that games read, from power on and at every controller scan. A game that counts controllers counts it too: Merlin Racing (Arcade) offers a second player with one gamepad. **Connected (Default)** keeps the firmware as it is; **Not Connected** leaves that slot empty, as with the Nuance BIOS, by skipping the firmware's two stores in the copy of its flash (`src/hal_n501.cpp`). The remote's keys (L3, R3, the keyboard) still work the player either way. With Nuance BIOS + Samsung Player games run on the Nuance BIOS and never see the remote. A save state keeps the firmware it was saved with until Restart.

Use **Quick Menu → Save State / Load State** to save and resume the machine, with every **BIOS** value. With the two that have the Samsung player a slot holds the player too: its board, flash and EEPROM, the drive and its tray, the front panel, the remote, the MPEG hardware and the picture on screen, in a game, a film, a menu, a Video CD or an audio CD. A slot belongs to its BIOS value and its disc: with another BIOS value it is refused with a notice such as "Save State from Nuance BIOS (Game Only) not supported with BIOS: Samsung DVD-N501 (Full Player Experience)", and with another program RetroArch reports that it could not load it. With several discs (an `.m3u`, or discs added with Load New Disc) the slot's disc goes back into the drive; a disc that is not in the list is refused. Renaming a file does not change its identity. The player goes on with the DVD region and the TV system the slot was saved with, until Restart. The player's settings come back with the slot and go to the settings file when the player next stores them. With **DVD Video Decoder** set to **FFmpeg (Faster)** the film's picture stays still after loading until the next picture that FFmpeg can decode on its own, about a quarter of a second on the test disc. Slots of earlier builds (before slot revision 21, 22 December 2026) are refused. Saving takes 3 to 5 ms and loading 4 to 6 ms on Apple M4. With the Nuance BIOS, while a game plays a film cell (The Next Tetris's backgrounds), a load decodes the cell again from its start (355 ms after 25 s of film), except with Run-Ahead, where it takes 3 ms. The core reports slots of 24 MB, the same for the whole session; the machine fills 7 to 16 MB of them with the discs tested. A machine that does not fit is not saved, with the notice "Save State: the machine does not fit in the 24 MB of a slot, nothing saved". For **Rewind**, raise **Settings → Frame Throttle → Rewind → Rewind Buffer Size** above 24 MB (RetroArch's 20 MB does not hold one slot; each second of Rewind needs about 60 slots of changes). With Rewind on, Tempest 3000 (Samsung DVD-N501) and Space Invaders XL (Nuance BIOS) run at 65 to 86% of full speed on Apple M4. On Tempest 3000, a slot saved with the CHD has been reopened from its equivalent ISO in a fresh RetroArch session. The first frame after loading shows the captured picture; with Run-Ahead and netplay the next field runs at once, and the machine runs at the pace that RetroArch gives it. Run-Ahead runs two fields a frame or more: on Apple M4 a field of Tempest 3000 (Samsung DVD-N501) or Space Invaders XL (Nuance BIOS) takes 14 to 15 ms, so with Run-Ahead 1 these games run at about 55% of full speed with one instance and 55 to 80% with the second instance.

A program's CD in the disc drive (Doom reads it through the HAL) resumes at the saved packet and machine cycle. Open BIOS files keep their NUON descriptor, access mode and byte position. Loading reopens regular files relative to the mounted program and checks their contents. Missing, changed or unreadable files prevent restoration. Loading a slot never recreates or truncates a backing file. When restoring MPEG playback, the decoder replays the saved cell up to the captured position. Later positions in long cells can take longer to load.

The core keeps the emulated flash in a `.nuonsave` file per game in the frontend’s save directory. It reads a legacy `FlashEEPROM.bin` from the BIOS directory when starting a game without its own save and keeps that file as the migration source. The core writes changes when content closes. With no save directory, it uses `FlashEEPROM.bin` in the BIOS directory.

**Tempest 3000: High Score Save Hack** is always available under **System**
and defaults to **Disabled**. When enabled, it preserves the game's high
scores between sessions. The setting takes effect when content is loaded.
The hack stores the table in a `.hiscores` file in RetroArch's save directory
and accepts existing files in Jake Smith's `T3KSCR01` format. The core leaves
rejected files intact.

### DVD presentation in Libretro

Enable `NUANCE_DVD_PLAYBACK` at configure time to build the experimental DVD
path with FFmpeg. CMake finds `libavformat`, `libavcodec`, `libavutil` and
`libswresample` through pkg-config. A reduced FFmpeg build needs the MPEG-PS
and MPEG-video demuxers, MPEG-2 and AC-3 decoders, and their parsers.
Both DVD flags apply to the core and the standalone app and are off by default.
`NUANCE_DVD_PLAYBACK` also adds the **DVD Video Decoder** option of the Samsung player.
With the Nuance BIOS it also stands in for the missing presentation engine: the movies a game hands to it (`API_PresentVOB`, `src/PresentationEngine.cpp`), such as Ballistic's and Freefall 3050 A.D.'s, play through FFmpeg, and builds without `NUANCE_DVD_PLAYBACK` do not show them. Games that decode MPEG themselves, such as Iron Soldier 3, use the model of the MPEG hardware (`src/mpeg_hw.cpp`) in every build.
The optional build flag `-DNUANCE_DVD_CSS=ON` adds libdvdread (6.1 or later). Protected Samsung playback also needs its libdvdcss backend. DVD-Video packs are read from the mounted ISO or CHD. The Samsung firmware navigates the disc.

This path plays contiguous DVD cells from the mounted disc. The Libretro core reads DVD CHDs and single-track cooked MODE1 CD CHDs on demand with libchdr. Only the boot executable is extracted. Other CHD layouts retain the existing ISO extraction path.

With Nuance BIOS (Game Only), bootable content needs a program in the root or NUON directory. Select Nuance BIOS + Samsung Player or Samsung DVD-N501 (Full Player Experience) for ordinary DVD-Video navigation.

With the Samsung DVD-N501 firmware, the keyboard works the player's remote in
LLE and HLE, with the standalone app's keys: the number row or numeric
keypad for the digits (enter a title in Movie information and press A to
confirm), Enter ENTER, Backspace RETURN, Space PLAY, Home TITLE MENU, M DISC
MENU, End STOP, Page Up/Down previous/next chapter, [ and ] fast reverse/forward,
U SUBTITLE, L AUDIO, G ANGLE, I DISPLAY, Z ZOOM, P SETUP, C CLEAR, O POWER, J
OPEN/CLOSE, N NUON, the arrows, `.` STEP, B BOOKMARK, V V.L.M. (audio CDs), F10 3D
SOUND, `-` S.FIT (zoom out), `=` DIGEST (zoom in), `/` REPEAT, `\` REPEAT A-B and `;` STROBE (see
[docs/dvd-player.md](docs/dvd-player.md)). The punctuation goes by its place on a US
keyboard: on an Italian one `-` is ', `=` is ì, `/` is -, `\` is ù, `;` is ò, `[` is è
and `]` is +. The remote's TV keys (TV Power, TV/Video, Volume, Channel) have none. On the RetroPad R3 is POWER and L3 is DISC MENU; Quick Menu → Controls names what each button does in the player.
POWER works as on the player: the firmware stores its settings and the player
goes to standby, with a black picture, no sound and the front display dark;
pressed again it switches the player on, which starts it as at power on. A NUON
game the player started does not answer POWER: the player goes off half a second
later without storing. With the Samsung firmware the core
asks RetroArch for the keyboard, so with **Settings → Input → Auto Enable 'Game
Focus' Mode** set to **Detect**, Game Focus is on while the player runs and
stays off with games on the Nuance BIOS. Game Focus gives every key to the
core: RetroArch's hotkeys and keyboard RetroPad binds wait until the **Game
Focus (Toggle)** hotkey turns it off (Scroll Lock by default; on a Mac keyboard
without one, bind another key in **Settings → Input → Hotkeys**). Without Game
Focus, RetroArch's default binds also use Enter (Start), Z (B), Space and L
(fast-forward), P (pause), M and N (next and previous shader) and U (cheats); the arrows are its D-pad,
and then work the player as the D-pad only.
**Samsung DVD-N501: Front Display** shows the player's front panel in LLE and
HLE, with the red STANDBY lamp while the player is off. During DVD or CD playback, in LLE and HLE,
press NUON + L + R to open the tray. Press Start to close it and reload the disc. You can
also use **Quick Menu → Disc Control → Eject Disc / Insert Disc** to operate
the same tray: the core presses the player's OPEN/CLOSE key.

To change disc with either Samsung value, open the tray, choose the disc and
close the tray. For a set of discs load an `.m3u` file, a text file with one
disc a line, by its full path or its path from the `.m3u`'s folder; lines that
start with `#` are skipped. **Current Disc Index** then lists the discs, and
**Load New Disc** adds one that is not in the list. The last index is the empty
tray: the player shows "No Disc". A DVD, a Video CD, an audio CD and a NUON game
can follow one another, and Restart keeps the disc that is in the drive. While a
NUON game runs, only Samsung DVD-N501 (LLE) can open the tray; it leaves the
game and returns to the player. Nuance BIOS (Game Only) has no tray: it plays
the first disc of an `.m3u`.

### Standalone app (macOS)

The Apple Silicon standalone build requires CMake, the Xcode Command Line Tools,
and SDL 2.24 or later (the SDL2 framework or SDL2 compatibility library):

```sh
git submodule update --init
cmake -S . -B build-macos -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DBUILD_LIBRETRO=OFF
cmake --build build-macos --parallel
codesign --force --sign - build-macos/Nuance.app
```

The DVD options of the core apply to the app as well: add
`-DNUANCE_DVD_CSS=ON` (libdvdread and its libdvdcss backend) for protected
DVD-Video discs, which otherwise play with broken blocks, and
`-DNUANCE_DVD_PLAYBACK=ON` (FFmpeg) for `[DVDVideoDecoder]`, with the same
`PKG_CONFIG_PATH` as the core's build.

Open `build-macos/Nuance.app` and choose **File → Open Game** (⌘O), or pass a
game path to `build-macos/Nuance.app/Contents/MacOS/Nuance`. The default
keyboard bindings use **A** for Start, **D** for the NUON A button, and the
arrow keys for movement. **F1** toggles fullscreen.

The app bundles the BIOS files and default settings. The flash EEPROM and
optional `nuance.cfg` override live in `~/Library/Application Support/Nuance`.
Set `NUANCE_DATA_DIR` when launching from a shell to use a separate data directory.

The shared Arm64 JIT was backported from [jake74's macos-arm64 branch](https://github.com/jake74/NuanceResurrection/tree/796f1b5b26145613ae645b6e45805757eee6e142).
It is enabled by default; if its startup self-test fails the interpreter runs
and the log says so. The macOS standalone app uses SDL and a macOS OpenGL context.

The standalone app runs the same engine as the libretro core, on the same
54 MHz machine scheduler: disc BIOS, direct CHD reading, guest file rules and
timers behave as in the core with the Nuance BIOS. It reads the keyboard only, for
the controller in the first port; the functions that connect gamepads to both
ports are shared with the core (`src/joystick.h`).

`[System]` in `nuance.cfg` has the three values of the core's BIOS option:
`N501`, the default (Samsung DVD-N501 (Full Player Experience): the board boots
from reset with the same board, drive, audio and video code as the core) and
`NUON_PLAYER` (Nuance BIOS + Samsung Player) send every disc, games too, to the
Samsung DVD-N501 firmware named by `[PlayerROM]` ([DVD player
mode](#dvd-player-mode)), which must be the XAA v1.2 NIC11 image: without a
file there `NUON` runs instead, and the log says so. `NUON` (Nuance BIOS (Game Only)) runs NUON
games without a dump and refuses the DVD player's discs, with the core's message
in the log. The former
`[FirmwareEmulation]` is still read: `HLE` with `N501` means `NUON_PLAYER`. `[PlayerEEPROM]`, `[DVDRegion]`, `[NUONDiscRegion]` (`Auto` or `Firmware`),
`[FirmwareFixes]` (`Enabled`, `Aggressive` or `Disabled`), `[N501Remote]` (`Connected` or `NotConnected`),
`[DVDVideoSystem]` and `[DVDVideoDecoder]` apply as in the core; the player
settings file is `<[PlayerROM] file name>.nv` in the app's data folder. The keyboard
works the player's remote with the core's keys, O for POWER. Quitting the app or
opening other content switches the player off first, so its settings are stored. The app keeps the front
display's state but does not show it yet. J opens and closes the player's tray,
and the **Disc** menu changes discs as RetroArch's Disc Control does in the core:
**Eject Disc** / **Insert Disc**, **Current Disc** (the discs of the content and
**No Disc**, chosen with the tray open) and **Load New Disc…**, which adds a disc
and puts it on the tray, opening and closing it if it was closed. **Open Game**
and a path on the command line take an `.m3u`, read as by the core: the first
disc starts, the others are in Current Disc; with Nuance BIOS (Game Only) the
first disc plays and the menu is off. A dropped file opens new content. POWER
off and on starts again with the disc on the tray.

## Roadmap

The roadmap is in [ROADMAP.md](ROADMAP.md). Changes are listed in [CHANGELOG.md](CHANGELOG.md), and the upstream and comparison sources in [UPSTREAM.md](UPSTREAM.md).

## Project structure

```
NuanceResurrection/
  src/           - All C/C++ source and header files
  external/      - Bundled libraries (GLEW, miniaudio, MurmurHash3)
  compat/        - Windows API compatibility headers for Linux builds
..thirdparty/    - Everything needed for .CHD support
  CMakeLists.txt - Build system
  *.cof, *.cfg   - BIOS and configuration files
  *.vs, *.fs     - GLSL shader files
```

## Building the BIOS

bios.cof, minibios.cof and minibiosX.cof are assembled from bios.s, minibios.s and
minibiosX.s with the VM Labs SDK's llama assembler, and are kept in the repository so
the emulator builds don't need the SDK. After changing one of the .s files, rebuild
them with the SDK's make, for example with https://github.com/cubanismo/nuon-sdk on Linux:

```bash
. ~/nuon-sdk/env.sh
make bios
```

src/Bios.h has the addresses of some bios.cof routines (vmnm bios.cof lists them); update
them if a change moves those routines.

## Usage (Linux)

The Linux version can load games directly from ISO, CHD or ZIP/RAR/7z files (plus executables and .CD packages):

```bash
./nuance /path/to/game.zip
./nuance /path/to/game.iso
./nuance /path/to/NUON/nuon.run
```

Audio output uses miniaudio (bundled) which auto-detects PulseAudio or ALSA.
Video uses X11/GLX with GLEW (bundled source).  ZIP/RAR/7z/ISO/CHD files are mounted
via FUSE (mount-zip/archivemount) for instant loading without extraction.

### Linux keyboard shortcuts

| Key | Function |
|-----|----------|
| F1 | Toggle fullscreen |
| F2 | Load game (native file dialog via kdialog/zenity) |
| F3 | Show status (MPE, comm bus, compiler stats) |
| F4 | Show MPE3 registers |
| F5 | Show kprintf log |
| F6 | Dump MPE memory to .bin files |
| F7 | Configure input (interactive key assignment) |
| F8 | Reset all MPEs |
| F9 | Pause / Resume emulation |
| F10 | Single step (execute one cycle on all MPEs) |
| F11 | Show disassembly of current packet |

The window title bar shows Kc/s (emulated kilocycles per second) and FPS in real time.

## Usage (Windows)

The Windows build can also load games directly from ISO, CHD and ZIP files
(no need to unpack these first):

```
Nuance.exe C:\path\to\game.zip
Nuance.exe C:\path\to\game.iso
Nuance.exe C:\path\to\NUON\nuon.run
```

You can also drag-and-drop a `.run` / `.cd` / `.cof` / `.nuon` / `.iso` / `.chd` / `.img` / `.zip`
onto either the control panel window, or the game window - it will go through the
same loader as the Load File button. The file dialog now filters by NUON-related
extensions by default.

ZIPs and ISOs/CHDs are handled by bundled libraries (miniz + libchdr + a built-in ISO9660 parser),
so there are no external runtime dependencies. ZIPs containing an inner ISO have
just the ISO extracted and read on the fly; ZIPs containing an extracted NUON
folder have all entries unpacked to a temp directory. RAR and 7z are not
supported on Windows - please extract those manually first.

Audio output uses miniaudio (bundled) which routes through WASAPI / DirectSound /
WinMM automatically.

## Configuration

The emulator uses configuration files for initializing options.  The configuration
file to use can be specified by passing in the file name as a parameter to the
emulator executable.  If no parameter is specified, the default filename `nuance.cfg`
is used.

Each configuration file must be updated to select an appropriate base path to be
used for loading files from DVD.  The entry should point to the directory
containing the nuon.run and nuon.dat files.  The DVDBase config entry is prepended
on to the file name parameters passed to MediaOpen and FileOpen.  The path names
should have a trailing backslash.  If you wish to run of the commercial games off
of an original DVD, set the DVDReadBase entry to `<DriveLetter>:\Nuon\` where
`<DriveLetter>` is the drive letter of the DVD drive.  Dynamic
recompilation may be configured similarly using an entry labeled "DynamicCompiler."
Additional settings for the dynamic compiler are discussed
in the Dynamic Compiler section of this document.

## Instructions

The emulator will display a control panel window where you can load a file, start
and stop individual processors and start and stop the emulation loop.

The LED indicators at the top left of the control panel show which processors are
currently running.  You can double click the LEDs to toggle the running state
of each processor.  This should only be done while the main emulator loop is
stopped.

Use the Load File button to load a COFF executable or NUONROM-DISK file (or
respective containers) into
memory.  If the load is successful, the emulation loop will automatically be
started as if the "Run" button were pressed.  Prior to starting the emulation
loop, the pcexec register of MPE3 will be set to the entry point of the
executable and the mpeGo bit of the mpectl register will be set.

Use either the "Run" or "Single Step" buttons to execute a sequence of code.
If the Single Step button is used, the emulator will attempt to execute a
single instruction on each of the four MPEs.  If an MPE does not have its mpeGo
bit set, no instruction will be executed on that MPE.  If the Run button is
used, the emulator will execute instructions on all of the MPEs until it
detects that all MPEs are halted.  Use the stop button to stop the emulator loop.
When the "Stop" button is used, the running state of each processor is not
modified, only the flag that enables the emulation loop to execute another
iteration.  Note that when the dynamic recompiler is enabled, the processors
may execute blocks of code consisting of multiple packets.  This will behave
as if each processor has a code-dependent system clock.  If synchronous operation
is required during debugging, use the single step mode.

Use the "Single Step" button to execute a single instruction on each processor
that is currently running.  The single step mode will work even if the dynamic
recompiler is enabled.  Prior to executing each instruction, the code cache of
compiled blocks is invalidated so that only a single packet will be interpreted.
This may cause a brief reduction in performance when the "Run" mode is re-entered
due to the fact that some blocks will need to be recompiled.

When using single step mode and when the emulator loop is stopped, the display
window in the center of the screen will be updated with a disassembly of the
next packet to be executed.  To change the MPE that is used for disassembly,
single click one of the MPE labels next to the MPE LED indicators.  Note that
the disassembly may not represent the original ordering of instructions within
the packet and that the disassembly shows the instructions in their canonical form.

One user breakpoint address may be specified using a text file named
`breakpoint.txt` located in the Nuance working directory.  If this text file
is present, the emulator will halt any MPE that attempts to execute an
instruction at that address.  This can be used to emulate a 'run to
breakpoint' mode.  To run a program without the breakpoint, simply set the
breakpoint address to 0.  The text file may contain multiple lines, but only
the first line is parsed.  The first line should contain a 32-bit hexidecimal
address, e.g. `20301ABC` followed by a carriage return.

There are two interlaced fields per frame.  A real NTSC Nuon-based player displays
at 60 fields per second.

Joystick emulation via keyboard is active only in the video display window.
The video display window may be resized to any desired size and the video
output will be stretched to fit.  To quit the application, stop the processor
emulation and then click the close button of the Control Panel window.

## Loading games

1. If you want to run one of the supported games from a DVD player,
   simply skip to step (3).  The emulator automatically sets the DVDBase variable to the
   directory containing the selected program.

2. If you want to run a supported game from some other media
   type, copy all files from the Nuon directory on the DVD to a directory on the
   media from which you wish to load the files.  Most games will only require the
   nuon.run and nuon.dat files found in the Nuon directory of the DVD.  Some games
   may have additional data files that are required, but if the nuon.run and nuon.dat
   files are not copied, you are doomed to certain failure.

   Easiest is to just use a container (.ISO,.CHD or .ZIP).

   An image file mounted in a virtual
   DVD device will also work but the image must be a complete DVD image.

3. Click the "Load File" button.

## Dynamic Compilation Options

Nuance is capable of re-compiling basic blocks of code (HLE), performing optimizations
on the code block and interpreting the optimized instruction sequence.  This allows
enhanced performance due to code optimization and reduction of dispatch loop overhead,
particularly where multiprocessor synchronization and interrupt processing is involved.

This section describes the configuration file entries that apply to the dynamic compiler.
For more information on the implementation details of the compiler, please read the
`DynamicCompiler.txt` file included in the distribution package.

The configuration entries applicable to dynamic compilation are:

- **`[DynamicCompiler]`** `Enabled`/`Disabled`: forces (slower) interpretation when disabled, recommended: `Enabled`

- **`[CompilerConstantPropagation]`** `Enabled`/`Disabled`: toggles constant propagation phase that is performed after fetching
  the block instructions. NOTE: Might still be a bit buggy in corner cases, but recommended: `Enabled`

- **`[CompilerDeadCodeElimination]`** `Enabled`/`Disabled`: toggles a dead code elimination phase that is performed after constant
  propagation. NOTE: Repaired for the Arm64 JIT, not tested with the x86 one; no speed gain measured, recommended: `Disabled`

- **`[DumpCompiledBlocks]`** `Enabled`/`Disabled`: NOTE: This option is only available in custom builds, not released versions!
  Enabled/Disabled: toggles file dump of blocks that are compiled during execution.  When
  enabled, the emulator will print the resulting optimized blocks in a readable format to
  the files SuperBlocks0.txt through SuperBlocks3.txt corresponding to MPE0 through MPE3.
  Note that these files can grow in size very quickly.  It is not uncommon for the files to
  grow beyond 500 megabytes or even wrap around the maximum file size of 4 GB, recommended: `Disabled`

- **`[MPE3PacketHack]`**: removed in this fork. It compiled MPE3's system-bus code one packet at a time, which avoided a hang in
  T3K's level select in older builds. The MPEs now take turns by slices of the machine clock that no compiled block
  changes, and with it on, off or `T3K` Tempest 3000 runs the same; it only cost speed. The setting is skipped in `nuance.cfg`.

- **`[Arm64NativeCode]`** `Enabled`/`Disabled`/`Auto`: Arm64 builds only. Compiles blocks to native Arm64 code; without it,
  Arm64 builds interpret every packet, whatever `[DynamicCompiler]` says. `Auto` enables it on Apple silicon Macs and
  Android, where it has been tested. `NUANCE_ARM64_JIT=1` or `=0` in the environment overrides it, recommended: `Auto`
  (see Installation (macOS) and [docs/arm64-jit-plan.md](docs/arm64-jit-plan.md))

## Flash ROM Support

Nuance provides emulation support for the Atmel AT49BV162A/163A flash EEPROM chips.  These
chips provide 2MB of ROM space starting at address `$F0000000`.  The flash interface is compatible
with the VMLabs libflash library.  When the emulator is started, the virtual flash ROM will be
populated with data from the file `flashEEPROM.bin` if it exists.  When the emulator is exited,
the virtual flash ROM contents will be dumped back out to the `flashEEPROM.bin` file.

The virtual flash EEPROM memory range can be accessed via standard MEM unit load instructions.
The emulator cannot currently execute instructions out of ROM.  Please note that the ROM emulation
is not perfect and can cause corrupted bytes to be output in a repetitive fashion when running the
Samsung BIOS update program.

## Headless runner (nuance-cli)

`nuance-cli` runs a program without any window, sound device or input, for automated testing. It is
built with `-DNUANCE_BUILD_CLI=ON` (Linux, needs EGL for screenshots):

```bash
cmake .. -DCMAKE_BUILD_TYPE=Release -DNUANCE_BUILD_CLI=ON
make -j$(nproc) nuance-cli
./nuance-cli --frames 1800 --shot-every 600 --out shots instructiontest.cof
```

It runs with deterministic timing: emulated time advances with executed emulation loop cycles
(`--cycles-per-us`, default 20) instead of the host clock, so a run with the same program, options
and script repeats exactly, screenshots included. A *frame* is 1/60 s of emulated time.

Screenshots are drawn with the same shaders as the frontends, into an offscreen EGL context, so they
work without a display (`DISPLAY` unset, CI). `--no-video` skips GL entirely. At the end a JSON report
goes to stdout: the result, frame and cycle counts, the screenshots, and each MPE's `pcexec`, `mpectl`
and `cc` (`--regs` adds the registers). kprintf output goes to stderr, or to `--kprintf FILE`.

A NUON fetches code in external memory through its instruction cache, and a packet that crosses one
of the cache's 32-byte lines runs wrongly there, though it runs in the emulator. Code assembled with
`llama -c` (as `mgcc` does) is padded so this does not happen; code assembled without it is fine only
where it does not run in place. nuance-cli warns on stderr when the program ran such packets, and lists
the first 64 in the report's `cache_line_crossings`.

Exit codes: 0 ran all frames, 2 load failed, 3 all MPEs halted, 4 breakpoint (`--break ADDR`),
5 timeout (`--timeout SECONDS`), 6 bad script. `nuance-cli --help` lists all options.

### Scripts

`--script FILE` replays controller input and takes screenshots at given frames. One command per line,
`#` starts a comment:

```
# Tempest 3000: past the controller notice to the title menu
600  shot  boot              # save <out>/boot.png
660  press START             # hold START for 2 frames (press <button> <n> for n frames)
900  hold  RIGHT A           # hold until released
960  release all
1000 shot  title
1500 end                     # stop here
```

Buttons: `UP DOWN LEFT RIGHT A B START NUON L R C_UP C_DOWN C_LEFT C_RIGHT`. They are player 1's unless
the first word after the command is `p2`, `p3` or `p4` (`700 press p2 START`). Every player
the script uses is connected from the start; `--players N` connects N controllers whether or not the
script uses them (see Multiple controllers).

## printf Debugging (kprintf) Support

The Nuon rombios library implements a function `kprintf` which isn't included
in any of the SDK headers, but is defined as follows:

```c
extern void kprintf(const char *fmt, ...);
```

It behaves like one would expect printf to. Nuance implements this BIOS
function by storing the generated text in a ring buffer that can be viewed in
the status dialog by clicking the "kprintf Log" button. Additionally, Nuance
can log the kprintf output to a file. To enable logging, include the
`[DebugLogFile]` section in your nuance.cfg file, and include the filename (or
full path) of the desired log file on the next line, e.g.:

```
[DebugLogFile]
nuance_debug.log
```

Here's a small sample code listing demonstrating how to use the functionality
in a Nuon program:

```c
#include <nuon/bios.h>
extern void kprintf(const char *fmt, ...);

int main(void) {
    kprintf("Hello, world! %d %d %d\n", 1, 2, 3);
    return 0;
}
```

Compiling and running this program in Nuance will output:

```
Hello, world! 1 2 3
```

in the kprintf Log status and the debug log file, if configured.

## Live Audio Input

Nuance can stream the PC's audio into a ring buffer in NUON RAM, for programs that want a live
audio source, such as a music visualiser. It was added for the VLM-2 runner
([github.com/MoparStephen/VLM2-Nuon](https://github.com/MoparStephen/VLM2-Nuon)), which runs the
Virtual Light Machine from a NUON DVD player's firmware and reacts to whatever the PC plays.

It does nothing unless a program asks for it: no audio device is opened and no RAM is written until
a program writes the magic value to the mailbox described below. No commercial title does this.

Choose the source with the `[LiveAudio]` section in nuance.cfg:

```
[LiveAudio]
Loopback
```

- `Loopback` (the default): what the PC is playing. This uses WASAPI, so it is Windows only.
- `Capture`: the default recording device. On Linux and macOS, `Loopback` uses it too. With
  PulseAudio or PipeWire, setting a monitor source as the default recording device gives the same
  result as loopback.
- `Disabled`: never open a device.

The libretro core does not support live audio (the frontend provides its audio).

### Programming interface

The mailbox is at `$80700000`. All fields are big-endian 32-bit longs:

| Offset | Field | Written by |
|---|---|---|
| `+$00` | magic `'VLMA'` (`$564C4D41`) | program |
| `+$04` | version, 1 | program |
| `+$08` | ring size in frames, a power of 2 from 256 to 65536 | program |
| `+$0C` | total frames written so far (wraps at 2^32) | Nuance |
| `+$10` | sample rate of the frames in the ring (the device's own rate) | Nuance |
| `+$14` | state: 0 idle, 1 running, 2 failed to open (or bad ring size), 3 disabled in nuance.cfg | Nuance |
| `+$18` | source: 1 loopback, 2 capture | Nuance |
| `+$1C` | host features: bit 0 = video channels honour the DMA-flags row stride | Nuance |
| `+$40` | the ring: frames of big-endian int16 left, right | Nuance |

Nuance checks the mailbox once per video field. While the magic is present it keeps the capture
running and writes each new frame at `ring[count % size]`, then advances the count. To stop,
the program clears the magic. Capture also stops, and the mailbox is cleared, when a new program
is loaded and when Nuance exits. If a `[DebugLogFile]` is set, Nuance logs whether the device
started.

The address is fixed, so the program must leave that RAM free: `$80700000` up to `$80700040` plus
4 bytes per ring frame. Read the mailbox and the ring through `volatile` pointers, because Nuance
writes them while the program runs. For example:

```c
#include <nuon/bios.h>

#define LIVE_MAILBOX 0x80700000
#define LIVE_FRAMES  16384                 /* 64 KB ring */
#define LIVE(i)      (((volatile unsigned long *)LIVE_MAILBOX)[i])
#define LIVE_RING    ((volatile short *)(LIVE_MAILBOX + 0x40))

static unsigned long liveRead;

/* ask for live audio; returns its sample rate, or 0 if it is not available */
long live_start(void)
{
    int i;
    LIVE(1) = 1;                           /* version */
    LIVE(2) = LIVE_FRAMES;
    LIVE(5) = 0;
    LIVE(0) = 0x564C4D41;                  /* 'VLMA': ask Nuance to start */
    for (i = 0; i < 12 && LIVE(5) == 0; i++)
        _VidSync(1);                       /* Nuance answers within a field or two */
    if (LIVE(5) != 1) {
        LIVE(0) = 0;                       /* withdraw the request */
        return 0;
    }
    liveRead = LIVE(3);
    return LIVE(4);
}

/* copy up to max frames that arrived since the last call; returns how many */
long live_read(short *left, short *right, long max)
{
    unsigned long n = LIVE(3) - liveRead;  /* unsigned, so the wrap at 2^32 is harmless */
    long i;
    if (n > LIVE_FRAMES / 2) {             /* fell behind: skip ahead, clear of the write position */
        liveRead += n - LIVE_FRAMES / 4;
        n = LIVE_FRAMES / 4;
    }
    if (n > (unsigned long)max)
        n = max;
    for (i = 0; i < (long)n; i++, liveRead++) {
        long k = (liveRead & (LIVE_FRAMES - 1)) * 2;
        left[i] = LIVE_RING[k];
        right[i] = LIVE_RING[k + 1];
    }
    return n;
}
```

## DVD player mode

With the firmware ROM of a NUON DVD player, the Samsung DVD-N501 (a 2 MB flash image you have to
supply yourself), Nuance plays DVD-Video disc images: the player's own application draws its menus,
its presentation engine decodes the MPEG-2 video, AC-3 audio and subpictures, and Nuance models the
drive, the video hardware and the HAL below them. Name the ROM in nuance.cfg:

```
[PlayerROM]
c:/nuon/dvd-n501.nic11
```

A disc image with a `VIDEO_TS` directory then starts the player instead of a game. The NUON enhanced
movies (Buckaroo Banzai, Dr. Dolittle 2 and the other two) start the player too, and the player starts
the movie's own NUON program with its menus, Viddies, Gamma Zooms and Scene Selection. Encrypted DVD images require a Libretro build with the optional VideoLAN reader. The controller drives the player's menus, and the keyboard works its IR
remote. The macOS app follows the core instead: `[System] NUON_PLAYER` (on the Nuance BIOS) and `[System] N501`
(the firmware from reset) send every disc to the player, Video CDs and audio CDs too. `nuance-cli --player-rom FILE` does the same without a window. In RetroArch, select Nuance BIOS + Samsung Player or Samsung DVD-N501 (Full Player Experience) in the BIOS core option.

[docs/dvd-player.md](docs/dvd-player.md) has the keys, the movies' NUON features, and what was learned
about the firmware and the hardware it drives.

## Known Issues

### Compiler issues

The constant propagation optimizations are still being debugged.  Most programs can
be safely run with constant propagation turned on while others may not.  Dead code
elimination is extremely buggy.  Some programs will appear to be working smoothly only
to freeze unexpectedly later on.  Play around with compiler options to determine the best
setting for a particular program.  The MPE3PacketHack option resolved a T3K hang during level
selection in older builds; this fork has removed it (see Dynamic Compilation Options).

### Pixel shader issues

The current pixel shader only fully supports pixel mode 2 (16-bit, no Z-buffer) & 4 (32-bit, no Z-buffer).
Others partially fall back to the CPU.

### Speed issues

This is a CPU intensive emulator and there is no way around that.

### NISE support

The emulator does not use a native implementation of the NISE mixer.  This means that
if your system cannot run Nuance reasonably fast, you can expect audio to sound
distorted and slow.  When running with
dynamic recompilation enabled, sound output is reasonably good and so audio interrupts
are enabled by default.  Audio interrupts can be disabled via the configuration file
but some programs may not work correctly if audio interrupts are not enabled.  In
particular, some games will wait for a particular sound to complete where the completion
is determined by NISE having had played all samples.  If audio interrupts are disabled,
NISE will never update the sample pointer and hence will never update the sound channel as
being available.  This is observable in Chomp, where running into a ghost will lock up the
game as the "player died" sound never "finishes" causing a wait loop to execute indefinitely.

### SYNTH support

libSYNTH is supported.  Unlike libNISE, which asks for an interrupt at each half of the audio
buffer, the synth code uses the sample interrupt.  It comes each time the audio DMA fetches
32 bytes (8 stereo samples), so 4000 times a second at 32 kHz, and the synth counts these
interrupts to know which part of the buffer is being played.  The synth has 4 ms to render each
block: if the emulation is too slow for that, it misses blocks and the sound is distorted.

### Sound support

Audio is implemented using the miniaudio library (bundled) which auto-detects
PulseAudio, ALSA, WASAPI or other available backends.
The emulator supports all DAC configurations made possible through the Nuon BIOS audio routines.

### External memory waits

Only MPE0 and MPE3 reach external memory (the Main Bus at $40000000, the System
Bus at $80000000 and the ROM) directly, each through a data cache and an
instruction cache. The emulator simulates the tags of these caches, with the
shape that `dcachectl` and `icachectl` ask for, and an access that its cache
does not hold stops the MPE for the cycles that the bus takes to bring the
block: 46 on the Main Bus and 50 on the System Bus for 32 bytes, 63 and 68 for
64. The Nuance BIOS starts programs with the caches of the BIOS manual, 4 KB
for instructions and 3 KB for data; the Samsung firmware sets its own.

The shape of the caches is documented by VM Labs; the cycles were measured on a
Samsung DVD-N501 by others (see [UPSTREAM.md](UPSTREAM.md)). Not modelled, for
want of a measurement or left for later: writing changed blocks back and the
bus shared with DMA. There is no setting: the interpreter and both JITs count
alike, in the libretro core and in the standalone app (`src/MemoryWaits.h`).

A branch in the `,nop` form has no delay slots. When it is taken, any of the
four MPEs is idle for the two cycles that the slots would take, and the
emulator counts them (`MPE::BranchWithoutDelaySlots`).

### DMA transfer time

A DMA transfer takes time too (`src/DmaTiming.h`). The four MPEs share the Main
Bus and the Other Bus, and each bus carries one command at a time: a command is
pending until its turn comes, then active until its data is over. Programs see
this in `mdmactl` and `odmactl`, in the done and ready interrupts and in the
BIOS calls that wait for a transfer. The data itself still moves at once, when
the command is given. A linear transfer of *n* longs takes, in cycles:

| | read | write | the bus is busy afterwards, read / write |
| --- | --- | --- | --- |
| Main Bus | 26 + 1.41*n* | 14 + 1.02*n* | 13 + 0.50*n* / 13 + 1.03*n* |
| Other Bus | 47 + 1.73*n* | 43 + 1.71*n* | 13 + 0.32*n* / 13 + 0.48*n* |

These figures were measured on a Samsung DVD-N501 by others (see
[UPSTREAM.md](UPSTREAM.md)). **Nobody has measured pixel (bilinear) transfers.**
They count as a share of a linear transfer of as many longs, a figure calibrated,
not measured: with it the invaders of Space Invaders XL march at the pace of
[a recording of a DVD-N501](https://www.youtube.com/watch?v=yNyr4m1rtK8). The
share is 50% with Samsung DVD-N501 (LLE), where the player's own BIOS and its
interrupts take their real time. It is 78% with the two values on Nuance's BIOS,
whose calls take no time: the larger share stands in for them. Seconds for a step
of the full fleet:

| Table | DVD-N501 (±0.011) | without DMA time | Nuance BIOS, 78% | LLE, 50% |
| --- | --- | --- | --- | --- |
| Classic | 0.928 | 0.760 | 0.917 | 0.928 |
| Color | 0.933 | 0.780 | 0.937 | 0.947 |
| Reflector | 1.089 | 0.920 | 1.100 | 1.092 |
| Overlay | 1.15 | 0.947 | 1.160 | 1.115 |

The LLE column is with one controller connected, as in the recording. The
player's firmware exchanges about 23 messages a field with each controller, on the
MPE that runs the game: with two (**Number of controllers connected**), a step takes 11 to
14% longer in LLE.

Not modelled, for want of a measurement: the
motion commands of the MPEG hardware, which still end at once, the priorities of
the bus, and the bus shared with the caches and the video output.

### MPE clock

The **MPE Clock (Overclock)** option (`[MpeClock]` in `nuance.cfg`) runs the four
MPEs at 125%, 150% or 200% of their real speed (`src/MpeClock.h`). It scales all
that an MPE spends in its own cycles: packets, dead cycles and the waits for
external memory. Everything else keeps its time on the 54 MHz machine clock: DMA
transfers, the MPEG unit, video, audio, the timers and the disc drive. Films and
music therefore play at their own speed at every setting.

Programs that do not wait for the display gain the most, and they also play
faster, not only smoother (figures with Nuance BIOS, whose calls take no time; with
Samsung DVD-N501 (LLE), at 100% and with one controller, Doom draws 6.8 and a piece
takes 9.7 s; with two, 5.9 and 11.1 s):

| | 100% | 125% | 150% | 200% |
| --- | --- | --- | --- | --- |
| Doom's demo, pictures a second (first 4.7 s) | 8.7 | 11.0 | 12.7 | 16.1 |
| The Next Tetris, a piece down the playfield (s) | 9.1-9.4 | 7.9-8.1 | 7.0-7.2 | 6.0-6.3 |
| Space Invaders XL, a step of the full fleet, Classic (s) | 0.917 | 0.800 | 0.727 | 0.640 |

The option does not make the machine an Aries 3: Doom's build for that chip
looks at the chip's identifier. Some programs may not start or misbehave above
100%. With the Samsung DVD-N501 firmware, **Samsung DVD-N501: MPE Clock Scope**
(`[MpeClockScope]`) decides what the option speeds up. **Game Code Only**, the
default, keeps the firmware's resident code (kernel, BIOS and HAL, the top
megabyte of system RAM) at its real speed, as the player's hardware: games that
stream their data through the firmware keep step with the audio and video
hardware. A disc without a NUON program (DVD-Video, Video CD, audio CD) plays at
the real speed: at 200% the player's own programs could keep a PAL Video CD in
its NTSC raster, with the picture cropped. A NUON enhanced DVD has a program and
follows the MPE Clock. **All Code (Game + BIOS)**
speeds up everything; then Space Invaders XL does not
get past its title, and at 200% Ballistic, Merlin Racing and Jjangguneun
Monmallyeo 3 stop too, but programs that call the firmware often gain more (in
LLE, Doom's demo draws 58 pictures in 300 fields at 200%, against 45 with Game
Code Only and 27 at 100%). The host
has more to run, up to about twice as much at 200%; if it cannot keep up, a game
gains less, while with the Samsung firmware the whole player slows down. Save
states load at any setting: the option in force applies, not the one they were
saved with.

### Multi-cycle instructions

The dot product, multiplication and load instructions take two cycles to
execute on the real Aries processor.  As with most emulators, this behavior
will not be emulated.  The implementations of these instructions will be such
there is an imaginary pipeline stall after a packet containing one of these
instructions.  Since code must be written to assume that there is no stall,
this implementation choice is not a problem since code should not be accessing
the destination register until two cycles after a dot product, multiply or
load is issued.
This can lead to problems though if code is optimized using the emulator,
and then tested on real Nuon HW.

### BIOS calls

The emulator supports BIOS calls but not all BIOS functions are implemented
at this time.  It is safe to call unimplemented BIOS functions but they will
not perform any useful actions.  Please read bios_support.txt for a list of
implemented BIOS calls.  Pointer parameters may point to SDRAM, system RAM, the
local memory of the calling MPE ($20000000 and up) or that of another MPE ($20800000 and up
for MPE1, $21000000 for MPE2, $21800000 for MPE3).  MPE0 has no address of its own here, as
$20000000 always means the calling MPE.

### MINIbios

Two minibios implementations allow MediaInitMPE to install the minibios on
any of the four MPEs.  The use of the minibios on MPEs other than MPE0 has
not been tested but should work.  The only difference between the two
implementations minibios and minibiosX is that minibiosX addresses are shifted
down by 4KB as required by the NISE library.

### DMA support

**DMALinear:**
All transfer modes have been implemented but only contiguous scalar mode has
been tested.  Byte mode transfers and contiguous word transfers are supported
but may not behave true to life since no example of non-scalar transfers is
known.  Skah_T has attempted to perform byte transfers on a real Nuon player
using what looked like reasonable DMA flags but the result was a locked up
player.  Without knowing how byte transfers are really supposed to work, I have
implemented byte mode in the same fashion as scalar mode except that the
destination stride is one word and the LENGTH/XSIZE field is interpreted as
the number of words to be transfered rather than the number of scalars to be
transfered.  In this mode, the source address and destination address are both
incremented by one word for each word or partial word transfered.  This routine
will work with both Other Bus and System Bus addresses.

**DMABiLinear:**
Bilinear DMA is supported but only standard left-to-right, top-to-bottom DMA
direction flags have been tested beyond what is used by demos and commercial
games.  Almost all pixel modes are supported with the exception of Z-value
only reads and writes.

DMA transfer is implemented as a loop of simple memory copies.  Transfers to
and from control register memory areas will not trigger the standard register
behavior that is obtained via load and store commands.

Single and batch mode transfers are allowed, but chained DMA transfers are not
yet implemented.

### Interrupts

Interrupts are fully supported, but hardware specific interrupts such as
VDP interrupts are not emulated.  Comm, timer, VDG and software interrupts
should behave as expected. Note though that timer, video and audio interrupts
(and also VSyncs) are triggered (mostly) at an 'ideal'/PC-based-timing, so that the
emulator will behave as an "over- or under-clocked" Nuon to Nuon-apps, which so far
all tested apps seem to be able to cope with though, as they feature some variant
of a syncing mechanism to not run too slow or fast. The benefit of doing emulation
like this is, that sound and gameplay will (mostly) run at the intended speed even
when running the emulator on a PC that will not be able to match 50/60 fps (full
cycle emulation speed).
In theory, this also matches the intended SDK philosophy that apps/games should
be forwards compatible for newer/faster processors.

As with the VM Labs BIOS, the BIOS's level 1 interrupt handler (bios.s) runs the
program's interrupt handlers, comm receive handlers and async media callbacks on its
own stack, `$807AB4D0`-`$807ABCD0`, so that they don't write over data the interrupted
code keeps below its stack pointer. Media callbacks wait while an interrupt handler
is running, as they would on hardware, where a level 1 interrupt handler calls them.

### Comm Bus support

The communications bus is fully supported for communications between MPEs.
Similar to DMA implementation, the real world latency of the Comm Bus is not
emulated and it is possible for a target MPE to receive a sent packet in the
same cycle in which it was sent. One exception: a receive buffer emptied by
reading `commrecv3` accepts the next packet only 4 cycles later
(`COMM_PACKET_TRANSFER_CYCLES`, an estimate). Without it, a packet waiting for
that buffer arrived before the receiver read the `comminfo` of the packet it
had taken. The Samsung DVD-N501 firmware reads `comminfo` after `commrecv`.
The 4 cycles count from the read itself, which comes after the memory waits of
the receiver's turn; until then the buffer is full. This holds for every sender:
MPEs, devices and the disc drive.

A read of a device completes for the sender at once; the device holds its answer,
and takes no other packet, until the receive buffer is free. Packets to an ID
without a device or an MPE fail as they do for a full receive buffer.

On MPE3 the BIOS's level 2 comm interrupt handler only queues each received packet
(up to 63) and raises level 1 interrupt 3. The level 1 handler for interrupt 3 then
passes the packets to the commrecv handlers, three per interrupt, as the VM Labs BIOS
does. If no commrecv handler takes a packet, it goes into a second queue (up to 127
packets) for `CommRecvInfo`, `CommRecvInfoQuery`, `_comm_recv` and `_comm_query`.
Packets that arrive while a queue is full are dropped.

Most hardware comm bus targets are unimplemented.  Only the VDP clut and audio
configuration register read and write commands are supported.

### Memory management support

A simple memory manager is implemented that supports the necessary functionality
for the MemAlloc and MemFree BIOS calls.  Alignment requests may be any power
of two including one.  MemAlloc requests for kernel memory are not currently
allowed.  This should not be an issue because user applications are not
supposed to request kernel memory.  As with the VM Labs BIOS, MemAlloc hands out
main bus DRAM only: system RAM belongs to the program (its code and data, the C
library's heap up to `$80750000`, the stack) and joins the pool only through
MemAdd. A request that allows both tries system RAM first.

The current implementation of MemLocalScratch always returns `$20100D00` and a
size of 512 bytes.  This is due to a flaw in some commercially compiled versions
of MML2D where an environment variable field will overflow for values greater
than 3968 bytes.

### Framebuffer support

The 8-bit, 16 bit, and 32 bit pixel formats are supported, with or without Z.
A real Nuon system requires that the frame buffer resides in Main Bus SDRAM.
The emulator can also handle frame buffers in System Bus DRAM.  You can also
write directly to frame buffer memory when running emulated code but on a real
Nuon system, the frame buffer should only be accessed via DMA.  The emulator
stores the frame buffer in a standard linear fashion but the Nuon video
processor stores frame buffer data in an interleaved, cache optimized fashion
in order to speed up retrieval, particularly when filtering is used.

The emulator performs YCrCb to RGB color conversion using pixel shaders.
This allows complete hardware acceleration of
the color conversion process, saving several hundred million CPU cycles per
second that are now available for use by the processor emulation thread.

## Joystick support

By default, the keyboard may be used to control Controller slots 0 and 1 using
the following keys:

| Key | Function |
|-----|----------|
| A | Button Start |
| S | Button Nuon/Z |
| D | Button A |
| F | Button B |
| Q | Button LShoulder |
| T | Button RShoulder |
| W | Button C_Left |
| E | Button C_Down |
| R | Button C_Right |
| 3 | Button C_Up |
| Up | DPad Up |
| Down | DPad Down |
| Left | Dpad Left |
| Right | DPad Right |
| Z | switch between controller 0 and controller 1 |

The default controller bindings can be modified by including a
`[Controller1Mappings]` section in the configuration file, followed by a list of
`<Nuon Controller button> = <joystick or keyboard binding>` pairs. The available
controller button names are:

```
CPAD_UP
CPAD_RIGHT
CPAD_DOWN
CPAD_LEFT
A
B
L
R
DPAD_UP
DPAD_RIGHT
DPAD_DOWN
DPAD_LEFT
NUON
START
```

The format for joystick/keyboard bindings is:

```
<type>_<index>_<subindex>
```

Where `<type>` can be:

- **KEY** - A keyboard key
- **JOYBUT** - Joystick button
- **JOYAXIS** - Joystick axis, usually an analog stick axis.
- **JOYPOV** - Joystick point of view direction, e.g., a D-pad button.

`<index>` can take on the following values, depending on `<type>`:

- **KEY** - A win32 Virtual Keycode. See
  https://learn.microsoft.com/en-us/windows/win32/inputdev/virtual-key-codes
  for a list of valid values. Note the value must be in decimal, not hex.
- **JOYBUT** - A Joystick button number.
- **JOYAXIS** - A Joystick axis index.
- **JOYPOV** - A Joystick POV control index. Usually 0.

`<subindex>` can take on the following values, depending on `<type>`:

- **KEY** - Must be `0`
- **JOYBUT** - Must be `0`
- **JOYAXIS** - `0` = axis min direction, `1` = axis max direction (except for analog axes: up to 128)
- **JOYPOV** - `0` = up, `1` = right, `2` = down, `3` = left.

To figure which buttons/controls are which, you can use the "Properties"
button on the "Set up USB game controllers" control panel widget. Note the
buttons in the config file are indexed from zero, while the numbering in the
control panel widget starts at 1.

### Multiple controllers

Up to four controllers are supported. A NUON console has two controller ports, and
a multi-controller adapter adds more pads to a port. Games see each controller as a
slot in the BIOS's controller array (`_Controller[]`; slot 0 is the IR remote):

| Player | Slot | On real hardware |
|--------|------|------------------|
| 1 | 1 | first port |
| 2 | 5 | second port |
| 3 | 2 | second pad of an adapter in the first port |
| 4 | 3 | third pad of an adapter in the first port |

Player 1 is always connected. Connecting or disconnecting another controller sets its
slot's `changed` bit, and the game then calls `_DeviceDetect` to read the new state.

- **Windows**: in Configure Input, choose a player, then that player's joystick and
  buttons. Players 2 to 4 count as connected only if they have a joystick or a key
  set. Several players can share the keyboard, each with their own keys, and one
  key can be set for several buttons. The default buttons for players 2 to 4 suit an
  Xbox-style pad:

  | NUON | Pad |
  |------|-----|
  | D-pad | D-pad |
  | A, B | B, A |
  | C-Up, C-Left | Y, X |
  | C-Right, C-Down | right stick right, down |
  | L, R | shoulder buttons |
  | Start, NUON | Start, Back |

- **Linux**: keyboard only. In the Input Mapping panel, choose a player and bind their
  keys. Players 2 to 4 count as connected only if they have a key set; "Reset to
  defaults" clears their keys.
- **libretro**: the `Number of controllers connected` core option (1 to 4, default 1).
  Players 2 to 4 use the frontend's ports 2 to 4, with the same button layout as port 1.
  A port set to no device is not connected.
  In this fork Device Type None also unplugs player 1, every controller has the
  Controller Profile Type, and Samsung DVD-N501 (Full Player Experience) takes
  players 1 and 2 only (see Input options).
- **macOS app**: as Linux, without the panel: players 2 to 4 count as connected only
  if their `[Controller<n>Mappings]` in nuance.cfg have a key. With Samsung DVD-N501
  (`[System]` N501) players 1 and 2 go to the player's two ports, and Z changes
  nothing, as the keyboard is already the remote.
- **nuance-cli**: `--players N`, or `p2` to `p4` in a script.

nuance.cfg holds a `[Controller<n>Mappings]` and a `[Controller<n>GUID]` section
for each player `<n>` from 1 to 4, in the format above. A zero GUID is no
joystick (player 1 then takes the first one found).

### Spinner

Controller 1 can also report a spinner (a quadrature dial, as on an arcade cabinet), driven
by the mouse's left and right movement, for games that support one such as Tempest 3000.
A USB spinner that shows up as a mouse works the same way. This is Windows only for now;
the libretro core has its own spinner core options.

The spinner is off by default. Turn it on in nuance.cfg:

```
[Spinner]
Enabled

[SpinnerScale]
1

[SpinnerInvert]
Disabled
```

- `Spinner`: `Enabled` adds the spinner to controller 1. The mouse pointer is hidden over
  the display window, and the mouse moves the spinner while the window has the focus.
- `SpinnerScale`: spinner steps per mouse count, above 0 and up to 64 (default 1). Raise it
  if the spinner turns too slowly. It moves at most 8 steps per video frame.
- `SpinnerInvert`: `Enabled` swaps the direction. By default, moving the mouse right turns
  the spinner clockwise.

### Aries version

At the moment the emulator is hardwired to assume an Aries 2 generation chip.

## History

**version 0.6.8:**
- Add up to four controllers: player 2 on the second port, players 3 and 4 on an adapter on the first (see Multiple controllers). Windows: a joystick and bindings per player in Configure Input; Linux: per-player keys in the Input Mapping panel; libretro: a core option for the number of controllers, and ports 2 to 4; nuance-cli: `--players N` and `p2`-`p4` in scripts
- Various libretro related enhancements/fixes (audio buffering, black screen fix, arm build support (which results in Android, macOS, tvOS builds))
- Add macOS (Apple silicon) support as a libretro core, see Installation (macOS)
- Add an Arm64 dynamic compiler, used by Arm64 builds when `[Arm64NativeCode]` in nuance.cfg allows it (`Auto`: on for Apple silicon and Android); Tempest 3000 now runs at the original hardware's speed on an M4 Pro
- libretro: with the Arm64 compiler, run the emulation on its own thread and hold each MPE to the speed of the real one
- libretro: add core options for scanlines, a frame rate cap, the controller (d-pad, analog stick, spinner sensitivity, weight and direction), Tempest 3000's high scores and skipping its 'controller configuration has changed' screen
- libretro: keep the flash memory (game saves) per game in the frontend's save directory, as `<game>.nuonsave`
- libretro: a second game loaded in the same process now starts cleanly, and the display starts clean for each game
- libretro: export the game's frame count for frontends that show a frame rate
- The Windows, Linux and libretro frontends share one step of the emulation loop (`NuonEnvironment::ExecuteCycle`, `OnVideoField` and `AudioPeriodRequested`); no change in behaviour
- libretro: unpack disc images into TMPDIR when it is set (Android has no /tmp)
- Add `MaxFrameRate` option to nuance.cfg: a cap on how fast a game draws (use 30 for Tempest 3000, which plays faster when it draws faster)
- Read ahead on disc reads, so a game no longer stalls while it streams music
- CHD images made with chdman createcd load too
- Fix scanlines on OpenGL ES, and a black picture after switching scanlines during a game
- Fix 4-bit and 8-bit CLUT overlays drawn with their transparency inverted when the video shaders are in use (libretro, OpenGL ES, and desktop OpenGL with shader support)
- Main-bus RAM now starts as black pixels instead of magenta (Tempest 3000 showed magenta frames when a game started)
- Fix a breakpoint address of 0 stopping the emulator whenever an MPE reached address 0
- Fix Nuance.sln not finding the embedded shader files (C1083 on video_generic.vs)
- Optimize BDMA8 16<->32bit conversions
- Fix bug in JIT version of BUTT instruction
- Fix bug in JIT versions of MUL_SV... with >>svshift
- Fix `and`, `or`, `eor` and `ftst #n, <>#m` with n from 16 to 31: llama writes an immediate extension before them, which makes n unsigned (instructiontest test 205)
- Fix x86-64 JIT blocks without instructions returning with the host's r15 register changed (the calling code lost whatever it kept there)
- Fix regression in Y color saturation (negative Y now 0 again, as intended)
- Fix video channels stepping of framebuffer rows (now uses the (clamped) DMA-flags width)
- Fix IL blocks to keep NOP delay slots, so the branch is taken after the second delay slot
- kprintf prints `%c` (it printed the letter c and skipped the argument)
- Properly report the analog stick axes: now reports -128..127 instead of -1/0/+1
- Add `StartFullscreen`, `LockAspect4x3`, `WindowSize`, `WindowPosition` and `RememberWindow` options to nuance.cfg
- Add `ANALOG_X` and `ANALOG_Y` to the `Controller1Mappings` in nuance.cfg, also configurable in the UI
- Add `AlwaysOnTop` option to nuance.cfg (`Disabled` lets other windows, e.g. a debugger, cover the display window)
- Add a spinner on controller 1, driven by the mouse's left and right movement (`Spinner`, `SpinnerScale` and `SpinnerInvert` in nuance.cfg, see Spinner); Tempest 3000 can be played with a mouse or a USB spinner
- Emulate the MPEG decode hardware (MPE2's bitstream decoder, MPE1's VLD DMA, motion compensation and the MPEG frame display), so Iron Soldier 3 plays its movies
- Add `PresentationEngine` option to nuance.cfg: a presentation engine image, supplied by the user, that runs when a program calls `LoadPE`; Freefall 3050 plays its intro and story clips with it
- Add DVD player mode: with a NUON DVD player's firmware ROM (`[PlayerROM]` in nuance.cfg, supplied by the user), DVD-Video disc images play in the player's own application, with subpictures, menu highlights, letterbox and pan-scan, and the keyboard as its IR remote (see DVD player mode)
- DVD player mode: the NUON enhanced movies start their own NUON program (`LoadGame`), so Buckaroo Banzai's and Dr. Dolittle 2's NUON features work
- nuance-cli: add `--player-rom FILE`
- Implement system timer 2 (`TimerInit(2, rate)` and its interrupt); Iron Soldier 3's levels hung on a black screen without it
- Recompile a packet whose compiled code was dropped from the native code cache, instead of interpreting it until the next full flush
- Pixel type 6 (32-bit pixels with 32-bit Z): `st_pz` stores the Z value, and the pixel's low byte goes to and from bits 7-0 of the third element, as on a Samsung DVD-N501
- Writing `cc` no longer changes the coprocessor flags `cf0` and `cf1` (bits 9 and 10), as on a Samsung DVD-N501; the interpreter and both dynamic compilers agree
- Fix a crash on pixel DMA transfers that step backwards (the A and B mode bits): the copy loops' indexes were unsigned
- Pixel DMA transfers that step backwards (the A and B mode bits) start at the given x and y and count down from there, as on a Samsung DVD-N501; they started at the far end of the block
- Fix The Next Tetris' audio skipping and crashes: the memory manager now records a block allocated above all existing ones (MemFree could not find it), and the program's interrupt handlers, comm receive handlers and async media callbacks now run on their own stack, so they no longer overwrite registers that compiled code keeps below r31
- Implement the BIOS call `_MemLoadCoffX` (load a COFF image from memory); Iron Soldier 3 boot-looped without it
- MemAlloc no longer hands out system RAM (it gave a program's own code and data away, starting at `$80010000`): as in the VM Labs BIOS, system RAM joins the pool only through `_MemAdd`, which is now implemented
- `_MemLoadCoffX` reads the flags of each section from the right field, so sections without data (bss) are no longer filled from the start of the image, and an image whose bss is larger than the file loads
- Async media reads now progress while the program waits in `VidSync` (loading screens that poll this way no longer crawl)
- DMA started through `odmacptr`/`mdmacptr` now raises the DMA done and ready interrupts
- Fix the bilinear pixel width table (type 11 was missing, so types 12 and 13 used the wrong stride)
- `_AudioReset` disarms the audio interrupts, so a program that arms the same interrupt again afterwards gets its audio periods again (Iron Soldier 3's sound could stop between movies)
- Bilinear DMA: implement pixel types 6 and 7 (32 bit pixels with 32 bit Z, and their Z field alone), and 16+16Z writes in every direction
- `BiosResume` restores the boot-time MPE allocation and clears the comm receive handlers (Freefall 3050 halted after its clips)
- Linear DMA: an other-bus external address in another MPE's memory is now accepted, and main bus DMA to an unmapped address completes without a transfer
- Linear DMA reads from the flash at $F0000000 copy the whole transfer, not only its first word
- Keep the data stored to the MPE instruction tag RAM, so loads from it return it
- Windows x64: the Visual Studio project now builds the asmjit dynamic compiler (x64 builds interpreted every packet)
- Generate the AC-3 tables of the MPE 0 data ROM, which AC-3 decoders read
- Clang/GCC builds now enforce SSSE3
- Add optional deterministic timing (`SetDeterministicTiming`): emulated time follows the executed emulation loop cycles instead of the host clock, so a run can be repeated exactly
- nuance-cli: warn about packets in external memory that cross a 32-byte cache line, which a NUON runs wrongly (`cache_line_crossings` in the report)
- Add `nuance-cli` (`-DNUANCE_BUILD_CLI=ON`, Linux): runs a program without a window, with deterministic timing, scripted controller input and screenshots, for automated tests (see Headless runner (nuance-cli))
- Add `make bios` to rebuild bios.cof, minibios.cof and minibiosX.cof from their sources with the VM Labs SDK (see Building the BIOS)
- BIOS: the comm receive handler queues packets for `CommRecvInfo`, `CommRecvInfoQuery`, `_comm_recv` and `_comm_query` instead of keeping only the latest one (Iron Soldier 3 no longer hangs at the end of a movie)
- BIOS: the comm receive interrupt handler saves and restores `commctl` and `comminfo`, as the level 1 handler does (fixes a hang in Iron Soldier 3's levels)
- BIOS: as the VM Labs BIOS does, the level 2 comm interrupt handler only queues packets, and a level 1 interrupt calls the comm receive handlers (the level 1 handler saves `commctl` and `comminfo` around them); the interrupt stack moves to the VM Labs BIOS's address, the program's interrupt handlers run with `acshift` 0, and async media callbacks wait while an interrupt handler runs
- Add live audio input: a program can ask for the PC's audio in a ring buffer in NUON RAM (`[LiveAudio]` in nuance.cfg, see Live Audio Input)

**05/30/2026 version 0.6.7:**
- FINALLY, T3K can be played with no hangs on music transitions, and with proper music looping!
  Also the level select hang (with DynamicCompiler enabled) is resolved (see GameCompatibility.txt/MPE3PacketHack-option though for the caveats)!
- Merlin Racing's AI drivers now follow the course as intended (with DynamicCompiler enabled).
- Add Linux port with CMake build system, X11/GLX backend and miniaudio audio output.
- Add libretro port.
- 32-bit build supports the x86 JIT dynamic recompiler on Linux via `__attribute__((fastcall))`.
- 64-bit builds employ asmjit instead.
- Static linking of glew (no more `glew32.dll` needed).
- Replace FMOD 3.75 with miniaudio. No more outdated FMOD SDK / `fmod.dll` dependency.
- Due to this, decouple host audio from Nuon DMA via a ring buffer (which was implicitly done by FMOD under the hood).
- Audio interrupts are kept intact while muted (matches previous behavior, needs to be verified on real HW).
- Drag and drop support for the UI.
- Can load games directly from ZIP/ISO files on Windows.
- On Linux additionally supports RAR/7z via FUSE tools.
- All "with carry" opcodes (=addwc/subwc/cmpwc variants) should now behave as written in the ISA spec.
- MSB JIT bug fixed.
- Fix bug in JIT versions of MULScalarShiftAcshift, MULImmediateShiftAcshift, MULScalarShiftScalar and MULImmediateShiftScalar (shift broken if left shift >= 32 used).
- Fix bug in JIT version of MULImmediateShiftLeftImmediate (wrong dependency used).
- Fix bug in ANDImmediateShiftScalar, ANDScalarShiftScalar, FTSTImmediateShiftScalar, FTSTScalarShiftScalar, ORImmediateShiftScalar, ORScalarShiftScalar, EORImmediateShiftScalar, EORScalarShiftScalar (shift broken if left shift == 32 used).
- Fix wrong flag setting for large numbers (highest bit set) in JIT versions of DECRc0 and DECRc1.
- Fix missing JIT implementations for loading odmactl,odmacptr,mdmactl,mdmacptr,comminfo,commctl,commxmit0/1/2/3,commrecv0/1/2/3 and configa/configb/dcachectl/icachectl.
- BTST is still not same as ISA spec (as apparently a real HW bug, at least on Aries 2 (=tested there)).
- Multiple bugs in the "CompilerConstantPropagation"-enabled path fixed, so enabled by default now, leading to more performance.
- Fix "_MPEAlloc()" logic to match original BIOS.
- Correct Audio Buffer sizes used for all configurations (via GetBufferSize()).
- Unfortunately, Tetris now sounds even worse than before.
- Fix (re)loading of 2ndary games: reset audio + MPE states.
- To make (at least) T3K work better, the whole MediaRead (and partially MediaWrite) implementation has been redone
  to better match the spec (incl. proper return values, proper callback mode handling, and not filling up buffers too early),
  at the tradeoff that now the loads actually need some time to arrive (incl. potential stutter).
- Fix "_MediaGetInfo()" byte-swapped fields.
- Fix uninitialized framebuffer (e.g. when starting fullscreen from command line).
- Optimize most JIT code that needs to do bswap/endian change.
- Enforce rz/rzi1/rzi2 (matching the Nuon hardware) to have bit 0 as 0 (due to 16-bit alignment).
- Some JIT instructions now are implemented correctly on non-SSE4.1 capable hardware (MUL_SVScalarShiftSvshift, MUL_SVRuShiftSvshift and MUL_SVRvShiftSvshift had vector-lane swaps for 2 components).
- Fix JIT for PVectorShiftSvshift (had wrong z component).
- Handle ITAGS and CTRL tags correctly in the JIT versions of StoreScalarLinear & StoreVectorLinear.
- Handle vdma* loads in JIT.
- Fix a potential correctness issue in the JIT MULScalarShiftLeftImmediate and MULImmediateShiftLeftImmediate with shifts > 32.
- Fix JIT RangeOnly and ModuloOnly register indices.
- instructiontest.cof has been updated with more tests (verified to match real HW / Samsung DVD-N501).

**03/21/2025 version 0.6.6:**
- Implement (bi)linear address mirroring properly and enable it.
- Optimize (bi)linear memory reads, and some memory stores.
- Optimize DMA transfers (especially all that are triggered by T3K).
- Fix linear DMA if Write & Dup & Direct mode.
- Fix linear DMA when writing to local control register.
- Fix missing 0x7F mask for shifts in certain mul/shift ops when using the dynamic recompiler.
- Implement BDMA_Type8_Read_0 (e.g. fixes Space Invaders 'Overlay' play mode).
- Add zero 'area' return to GetPointerToMemory(), as some games read 'invalid' mem regions (like $0 which returns 0 on Nuon HW).

**01/04/2024 version 0.6.5:**
- Fix loading of nuance.cfg when drag and drop is used.
- Hide mouse cursor when in fullscreen mode.
- Make rendering window behave like the others when trying to close it (e.g. clicking 'X' and Alt-F4 work now).
- Fix user breakpoints.
- Fix 16/16z pixel format bilinear DMA.
- Enable kprintf outputs (also new documentation about it within this readme file).
- Fix regression in code interpreter (shift+XXX opcodes).
- Slightly optimize code interpreter (ALU add+/sub+XXX opcodes).

**01/10/2023 version 0.6.4:**
- Fix command line file parsing, also drag and drop will now work properly.
- Fix wrong handling of global overlay alpha values > 0.
- Optimize OpenGL output shaders.
- Fix CRT-like shader for very high resolutions (e.g. 4K).
- Retweak CRT-like shader to be a bit more realistic compared to common CRT TVs back in the days.

**01/04/2023 version 0.6.3:**
- Add new (optional) postprocessing CRT-like shader (`[UseCRTshader]` in the .cfg), enabled by default, looks best in fullscreen.
- Its now possible to specify a file that should be loaded directly from the command line, e.g. `nuance.exe C:\NuonGame\nuon.run` — this will also automatically launch in fullscreen mode, too.
- Add new `[Controller1Mappings]` section in the .cfg along with DirectInput support for joypads/sticks and an additional UI dialog to configure keys/buttons.
- Fix a lot of problems with the MPE IRAM overlay areas and the code caching of these.
- Make MPE IRAM overlay caching more efficient.
- Merlin Racing now is playable (although the AI carts are still driving around randomly).
- Update status window on single stepping, too.
- Add missing registers to status window.
- Add debug output for BIOS calls.
- Add new `[AutomaticLoadPopup]` section to configure if the automatic file selection pops up on startup or not.

**11/27/2022 version 0.6.2:**
- Tweak audio interrupts some more.
- Correctly set DST.
- Some internal buffer overflow protection.
- Improve debugging output a bit.

**09/19/2021 version 0.6.1:**
- Optimizations.
- Fix some more opcode implementations.
- Improve Video- and SysTimer precision.

**5/28/2020, version 0.6.0:**
- Fix corrupted gfx in (at least) T3K.
- Fix wrong DMAs in Ballistic and Merlin Racing (so that these display mostly (always?) correct now).
- (Mostly) fix distorted sound.
- Optimizations all over the place (memory usage and performance).
- Always enable Pixel Shaders and fully support pixel mode 2 for more performance.
- Remove fields-per-second and always-update-video settings in the 'nuance.cfg'.
- Support Nuons VSyncing mechanism if a PC is emulating 'too fast'.
- Resolve a lot of hangs during gameplay, although this can still happen in some demanding situations (especially on low end PCs).
- Fix fullscreen toggle (via F1/ESC).
- Rudimentary support for x64/64bit compiles, needs to force-disable dynamic compiler though.
- Enable Reshade support by using double buffering.

**5/30/2007, version 0.5.0:**
- Fixed tons of compiler bugs.
- Fixed TimeToSleep routine, allowing Snake to work again.
- Added compiler support for all remaining instructions including delayed branches.
- Implemented syscall interface.
- Added SetISRExitHook BIOS call.
- Fixed problem with minibios MPE hanging when audio library initialized prior to sprite library.
- Added functionality required to support bootloader.

**2/05/2006, version 0.4.0:**
- Fixed most BIOS related bugs to the point where the only demos that do not run correctly are those that use libSYNTH or fancy z-buffer modes.
- Added support for FileOpen, FileClose, FileRead, FileWrite, FileLSeek, and FileStat.
- Added support for 4-bit DMA and 4-bit/8-bit framebuffer modes, fixing corrupted textures in Tetris.
- Implemented ability to recompile to native x86 machine code.

**10/16/2004, version 0.3.2:**
- Fixed critical IntSetVector errors which were breaking user ISRs, particularly comm handlers.
- Added support for VDG interrupts.
- Fixed code in video_m32_o32 fragment shader and made it the default fragment shader instead of video_m32.fs.
- Added Atmel AT49BV162A/163A flash emulation to duplicate the flash functionality of the Samsung N501.

**7/03/2004, version 0.3.1:**
- Fixed thread synchronization oversight that caused abnormally slow execution of all programs using multiple framebuffers, namely commercial games.
- Tweaked internal cache routines to significantly reduce cache invalidation overhead and greatly improve performance of programs with large working sets, e.g. most stuff running out of external memory on mpe3.

**6/30/2004, version 0.3.0:**
- Added dynamic recompiler with support for block coalescing, constant propagation and dead code elimination.
- Added support for standard non-rectangle textures.
- Added pixel shader support for pixel mode 4 (GLSL required, no overlay support).
- Added optional command line parameter for specifying configuration file.
- Added compiler options and video options to configuration file.

**4/03/2004, Version 0.2.2:**
- Fixed BIOS interrupt level1 comm handler bug introduced in the previous bug fix release.
- Switched from Extgl to Glew for OpenGL extensions management.

**3/24/2004, Version 0.2.1:**
- Repaired bug in BIOS implementation that caused getenv to always return NULL.

**3/22/2004, Version 0.2.0:**
- Fixed flag bug in MSB instruction handler.
- This fixes Decaying Orbit and the NISE audio library.
- Added audio playback support via the FMOD library.
- Updated the minibios bios implementation to fix potential issues with the NISE audio library.
- Added a second minibios implementation as required by the NISE audio library.
- Disabled stdout and stderr edit boxes due to memory sharing problems with FMOD.
- Added BIOS support for CommmSendRecvInfo, CommSendRecv, CommSendRecvInfo, TimerInit and SpinWait.
- Rewrote TimeToSleep in Nuon assembly to support a non-blocking version of the function that blocks only the MPE that called the function.

**11/25/2003, Version 0.1.0:**
- Major update from 0.0.1B.
- Honestly there are too many to list and I stopped keeping track somewhere in the middle.
- Dozens of critical bugs were squashed and the process, most of the remaining SDK demos began to work including MML2D, MML3D, M3DL and MGL demos.
- Most importantly, commercial games are now playable! In chronological order, the games that are playable are: Space Invaders XL, The Next Tetris, Merlin Racing and Tempest 3000. The Next Tetris suffers from texture corruption but the other three games are perfectly emulated.
- This release is a major milestone in the history of the emulator.

**11/01/2003, Version 0.0.1B:**
- Bugfix release of 0.0.1A.
- Added a memory display to the register window which allows MPE local memory, main bus RAM and system BUS ram to be examined in single step mode.
- The display will not update during normal emulation.
- Decoding and output dependency bugs were fixed for ST_S #nnnn,\<label D\>,LD_P \<label\>,Vk, LD_PZ \<label\>,Vk, and LD_SV \<label\>,Vk.
- Critical instruction handler bugs were fixed in the DOTP Vi,Vj,>>svshift,Sk and DOTP Vi,Vj,#m,Sk handlers.
- The behavior of the MPERun and MPERunThread BIOS routines were modified to behave more like the official implementation. This fixes graphics banding issues in the raytrace demo.
- MPEAlloc was rewritten, eliminating faulty logic that did not seem to be frequently encountered.
- Support for the mpectl register cycle type bits was added.
- A potential mpeWasReset bit bug was fixed.

**10/19/2003, Version 0.0.1A:**
- Bugfix release of 0.0.1.
- A scheduling bug caused the instruction scheduler to choose a non-optimal instruction order for packets containing three or more instructions. Fixing this bug drastically improves emulation performance for affected packets.
- A cut and paste error in the CMPWC immediate instruction handler triggered an attempt to write back the result of the comparison to an indeterminate register. This caused a program crash or register file corruption in some cases.
- The DecodeALU32 routine incorrectly decoded the operands for the SUBWC immediate reverse instruction causing corrupted program execution.
- The control panel window will now display a disassembly of the next instruction packet to be executed by the currently selected MPE.
- The disassembly output is updated whenever a new MPE is selected, an MPE is started or stopped, and when the single step button is used. The disassembly is not updated during normal emulation execution using the run button.

**10/12/2003, Version 0.0.1:**
- The first release of Nuance. Think of it as NuonEm out for vengeance.
- The emulator is now compiled under VC7 rather than BCB.
- The user interface now uses the Qt library in place of Win32.
- Additional optimizations make Nuance considerably faster than NuonEm 0.1.6F.
