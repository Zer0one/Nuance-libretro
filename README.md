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

The fork integrates the [official Libretro master](https://git.libretro.com/libretro/NuanceResurrection) at `95e0e6c`.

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
of the real one.

Options that matter here:

- `[Arm64NativeCode]`: `Enabled`, `Disabled` or `Auto`. `NUANCE_ARM64_JIT=0`
  in the environment switches the compiler off for one run.
- `[MaxFrameRate]`: a cap on how fast a game draws, for example `30`. Tempest
  3000 does not wait for the display and plays faster when it draws faster,
  so 30 is the setting to use for it. `Disabled` by default.
- `NUANCE_PERF=1` logs emulation speed, stalls and what the compiler could
  not compile; `NUANCE_LOG_FILE=<path>` writes the core's log to a file.

On other Arm64 hosts the compiler is built in but untested and off unless
asked for.

### Libretro Core Options and Save Files

**Quick Menu → Core Options → System → BIOS (Restart)** defaults to **Nuance BIOS**. Selecting **Samsung DVD-N501** displays **Start Mode**, **DVD Region (Restart)** and **DVD Video System (Restart)**. DVD Video System defaults to **Firmware Default**. Select **PAL (50 Hz)** for 576-line output with PAL source material. DVD Region defaults to the firmware setting (region 1 on XAA v1.2). Choose a DVD region or **Region Free**, then restart the content. **Fast** (default) starts the player application from the firmware. **Full** boots the board from reset. Restart to apply. Place the XAA v1.2 NIC11 dump in the RetroArch system directory as `nuance/dvd-n501_xaa_ver1.2.nic11`.

**CPU Engine (Reload Content)** is under **System** on builds with a JIT. **Automatic** uses the configured engine. Select **Interpreter** or **JIT**, then close and reopen the game to apply the choice. On Apple silicon this selection also applies to Samsung Full from board reset. The ARM64 JIT runs its startup check.

**Renderer (Reload Content)** is under **Video**. **Automatic** (the default)
on macOS tries `gl` first only when that driver is configured in RetroArch.
If RetroArch rejects it and allows driver switching, the core tries `glcore`.
With any other configured driver, the first choice is `glcore`. If a switch
would be needed, RetroArch must allow it. If OpenGL is unavailable, **Automatic**
uses **Software** with the current driver and shows a notification. Software
composes the NUON main and overlay channels on the CPU and uses nearest-neighbor
scaling. Close and reopen content after changing the renderer.

**CRT Filter** selects the built-in shader for the OpenGL renderer and can be
changed while content is running. **Configuration File** uses the value loaded
at game startup. For the RetroArch display effect, copy the [Nuance shader folder](dist/shaders/Nuance) into the frontend shader directory. With the `gl` video driver, set **CRT Filter** to **Disabled**, then select **Quick Menu → Shaders → Load Preset → Nuance → Nuance CRT.glslp**.

**Tempest 3000: Frame Rate Hack** is always visible and defaults to **Disabled**.
It can slow gameplay in the retail Tempest 3000 (USA, Europe) release. The core
identifies the game by its boot program, so the hack applies to that release
regardless of the disc image format or filename.

**Quick Menu → Core Options → Video → Timing / FPS Overlay** uses the Model2EmuEx timing panel. Off is the default. Auto uses 13 px. Sizes from 11 to 14 px apply on resume. Each sample covers 61 frontend callbacks. **Actual** measures their wall-clock cadence. **Machine**, **Video**, **Audio** and **Audio Submit** show where callback time goes. **Worst** is the longest callback in the window. **Engine cap** estimates capacity from machine plus video time, and **Callback cap** uses total callback time. Both include any waits inside the measured code.

The title shows the nominal NUON field rate. **Output** counts completed fields per wall-clock second. **Speed** expresses output as a percentage of the nominal rate. **Repeats** counts submissions that reuse a field or omit a picture. **Game** counts observed full-screen game buffer switches per second. A dash means the core could not identify frame boundaries, including during interlaced output, in-place drawing or DVD playback.

The Input options select a D-pad, a native NUON analog stick, or a spinner driven by the left stick or mouse. In spinner mode, movement temporarily advertises a quadrature spinner to the game. D-pad input takes priority immediately. Sensitivity, inertia and direction apply to spinner mode. Changing the profile updates the emulated controller, which a game may report as a controller change.

Use **Quick Menu → Save State / Load State** to save and resume the NUON machine. Slots work by capturing the active devices, including MPEG playback when the core is built with DVD support. The core compares the mounted program and disc with the slot before restoring it. Renaming a file does not change its identity. Older gameplay and Toshiba DVD slots remain readable. On Tempest 3000, a slot saved with the CHD has been reopened from its equivalent ISO in a fresh RetroArch session. The first frame after loading shows the captured picture.

Low-level CD transfers resume at the saved packet and emulated cycle, including during lead-out. Open BIOS files keep their NUON descriptor, access mode and byte position. Loading reopens regular files relative to the mounted program and checks their contents. Missing, changed or unreadable files prevent restoration. Loading a slot never recreates or truncates a backing file. The core can still decline a slot during a disc program switch. When restoring MPEG playback, the decoder replays the saved cell up to the captured position. Later positions in long cells can take longer to load.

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
The optional Libretro build flag `-DNUANCE_DVD_CSS=ON` adds libdvdread (6.1 or later). Protected Samsung playback also needs its libdvdcss backend. DVD-Video packs are read from the mounted ISO or CHD. The Samsung firmware navigates the disc.

This path plays contiguous DVD cells from the mounted disc. The Libretro core reads DVD CHDs and single-track cooked MODE1 CD CHDs on demand with libchdr. Only the boot executable is extracted. Other CHD layouts retain the existing ISO extraction path.

With Nuance BIOS, bootable content needs a program in the root or NUON directory. Select Samsung DVD-N501 for ordinary DVD-Video navigation.

On the US *The Next Tetris* compilation, the Toshiba main menu opens when the
DVD presentation ends. Press Start to open it early. Use the D-pad to highlight *The Next Tetris*
and press A. The menu loads the game from the mounted disc.

On port 1, L3 sends DVD Display and R3 sends DVD Setup. The Samsung controller
chords also work. Hold L and press NUON for Display, or hold R and press NUON
for Setup. On the Interactive Sampler, Display switches a clip to full screen,
and Setup opens the prompt to leave Enhanced Mode.


With the Samsung DVD-N501 firmware, use the number row or numeric keypad to
enter a title in Movie information and press A to confirm. During DVD playback,
press NUON + L + R to open the tray. Press Start to close it and reload the disc. You can
also use **Quick Menu → Disc Control → Eject Disc / Insert Disc** to operate
the same tray during DVD playback.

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

Open `build-macos/Nuance.app` and choose **File → Open Game** (⌘O), or pass a
game path to `build-macos/Nuance.app/Contents/MacOS/Nuance`. The default
keyboard bindings use **A** for Start, **D** for the NUON A button, and the
arrow keys for movement. **F1** toggles fullscreen.

The app bundles the BIOS files and default settings. The flash EEPROM and
optional `nuance.cfg` override live in `~/Library/Application Support/Nuance`.
Set `NUANCE_DATA_DIR` when launching from a shell to use a separate data directory.

The shared Arm64 JIT was backported from [jake74's macos-arm64 branch](https://github.com/jake74/NuanceResurrection/tree/796f1b5b26145613ae645b6e45805757eee6e142).
It is enabled by default and falls back to the interpreter if its startup
self-test fails. The macOS standalone app uses SDL and a macOS OpenGL context.

## Roadmap

🟢 Complete · 🟡 Partial · 🔵 Pending or deferred · ⚪ Optional

Discuss any proposed game-specific behavior with the maintainer before implementing it. Record the affected title, the observed need and why a shared emulation change would be insufficient.

For timing and performance fixes, compare the affected subsystem with a mature core before changing it. The NUON timing references are [Dolphin VI scheduling](https://github.com/libretro/dolphin/blob/ef51acdf9160/Source/Core/Core/HW/SystemTimers.cpp#L124) and [ParaLLEl-PS2 VSync](https://github.com/libretro/parallel-ps2/blob/868307a28ae615b64cf451f9f3550919c88bc235/pcsx2/Counters.c#L730).

**Open work in priority order**

| Status | Integration | Acceptance | Recommended AI |
| --- | --- | --- | --- |
| 🟡 | **Samsung DVD-N501 Fast and Full convergence** | Fast and Full now clip DVD menu subpictures to the same output field. Both reach the Riddick feature with PAL source material enabled. Bring the working parts of Fast into Full and share disc I/O, timing, audio/video presentation, controls and front-panel state wherever they model the same hardware. Both paths must show the same title, chapter, elapsed time and indicators at the same playback position. Keep separate only the operations required by a distinct boot sequence. Verify Full from reset against the working Fast cases for Riddick, Bedazzled and Space Invaders XL, including navigation, picture, audio and playback speed. Compare unrecorded Video CD playback speed in both modes. The PAL Pulp Fiction opening ran below real time in both recorded sessions. If Full covers every supported Fast use case, retire Fast and its Start Mode selector. | Astra / High |
| 🔵 | **14. Forward and reverse search in NUON Enhanced Mode** | Bedazzled (USA, NUON), title 1, chapter 2: the Enhanced player implements both scan directions and the chapter permits them. The Samsung firmware reads the DVD-9 lead-in, receives LBA 256, presents the Enhanced Mode prompt and reads the NUON executable after selection. Movie playback remains unverified. Nuance BIOS produced no main video with JIT or interpreter. Once the scene plays, compare normal, forward and reverse from the same position. The movie contains scrambled video packs. In Samsung Fast mode both retail CHDs (Bedazzled and Buckaroo Banzai) start NUON/nuon.run at 0x80010000, request NUON/nuon.dat and reload the firmware PE. The first logged flagged video packs are in the title-set menus at LBA 474440 and 871826 respectively. The menu pictures are corrupted. VLC 3.0.23 played title 1, chapter 2 of the Bedazzled ISO. With the optional CSS reader, Samsung Fast showed the Fox logo and trailer, with corruption still visible in the menu and during a transition. Verify that same movie chapter in RetroArch before comparing search directions. | Astra / High |
| 🟡 | **PAL DVD-Video on Samsung DVD-N501** | Fast and Full reach title 1, chapter 1 of the Italian Riddick CHD with Region 2 and PAL (50 Hz). Both preserve the full 16:9 picture on the 4:3 output. The installed ARM64 core reports 720 × 576 at 50 Hz and 48 kHz audio. On Apple M4 with JIT, DVD reference frames at 36–44 s give the following playback rates. Fast took 25.3 s (32%, 7.9 film frames/s). Full took 16.7 s (48%, 12.0 film frames/s). The earlier Fast diagnostic with cropped output showed 12.0 s of the scene in 20.2 s. Recover real-time playback while retaining the correct framing and clocks. | Astra / High |

**Completed integrations**

| Status | Integration | Verified outcome |
| --- | --- | --- |
| 🟢 | **1. Emulation timing and RetroArch Fast Forward** | Unlimited advances BIOS time and device timers from scheduled MPE cycles. In Space Invaders XL Classic on Apple M4, the same first-wave formation crossed three rows in 11.0 s at normal speed and 10.0 s on Unlimited (1.10×). The installed core produced 66.7 NUON fields/s on Unlimited and returned to 60 fields/s and about 32,000 stereo PCM frames/s on release. Fixed 2× was previously verified with the match clock in The Next Tetris and with DVD field progression. |
| 🟢 | **2. Second controller and local multiplayer** | RetroArch ports 1 and 2 drive [NUON BIOS slots 1 and 5](https://github.com/cubanismo/nuon-sdk/blob/main/vmlabs/doc/bios.pdf). Verified each player moved only their own cannon in Space Invaders XL Battle Mode using two virtual RetroPads. Also verified independent digital and analog input and disconnecting and reconnecting port 2. The Toshiba edition of [The Next Tetris](https://www.nuon-dome.com/tntinterview.html) supports one player. |
| 🟢 | **3. RetroArch Restart** | Restart reboots the mounted content and preserves its flash. On Apple silicon, Space Invaders XL returned to the title screen and started a new match. Restarting during the Tempest 3000 demo rebooted the Interactive Sampler DVD and the demo reached level 1 again. A direct core check verified that pending flash writes survive Restart, the guest clock resets and system timer 2 re-arms. |
| 🟢 | **4. Core information** | Updated the distributed and installed RetroArch information and verified the rebuilt cache. The extension list matches the core, and the description covers ARM64 JIT and software rendering. Space Invaders XL reached the title menu from ISO and IMG on Apple silicon, using OpenGL and Software respectively. |
| 🟢 | **5. Save States** | One shared machine-state implementation passed the RetroArch save/load checks for all 10 CHDs in the acceptance set. Gameplay resumed in Tempest 3000, Space Invaders XL, Merlin Racing, The Next Tetris, Ballistic, Freefall 3050 A.D., Iron Soldier 3, Crayon Shin-Chan 3 and Doom shareware. The Interactive Sampler disc menu and the Freefall movie also resumed. Regression coverage includes Toshiba disc demos, direct programs, older slots, MPEG playback, CD packet delivery after content reload and BIOS open-file positions. |
| 🟢 | **6. Direct CHD reading — feasibility** | A sector-reader prototype on Apple M4 prepared the same boot file in 23 ms for Freefall DVD and 11 ms for Doom CD. Full extraction took 7.77 s and 77 ms respectively. The Doom WAD, sampled game data and DVD movie sectors matched the extracted ISO. On-demand decompression is viable. The core integration is tracked separately in item 9. |
| 🟢 | **7. DVD playback controls** | Verified the [Samsung DVD-N2000 mapping](https://www.nuon-dome.com/files/n2000manual.pdf#page=27), Display, Setup, Toshiba Start, DVD pause/resume and Save States. Of ten supported CHDs, two have DVD chapter tables. The Toshiba Clips menu played chapters 3 → 5 → 3 in RetroArch. Both chapter buttons skipped its intro and showed the prohibited-operation icon in the full-screen preview. Search inputs reached the player. Forward and reverse scan remain unverified in Enhanced Mode. |
| 🟢 | **8. Timing / FPS Overlay** | Ported the Model2EmuEx timing panel with the same layout, thresholds and 61-frame averages. NUON counters show completed fields/s, speed, repeats and measurable game FPS. Tested normal speed, slow motion and 2× Fast Forward in Tempest 3000 on Apple silicon. Whole-picture comparisons matched main-buffer changes in the normal and Fast Forward trials. Verified software, OpenGL and OpenGL Core presentation. |
| 🟢 | **9. Direct CHD reading** | DVD and single-track cooked MODE1 CD CHDs share a seekable disc source across boot, BIOS media access, CD transfers, DVD playback and Save States. Verified Doom E1M1 and Freefall movies, audio and Mission 1 in the installed ARM64 core. A previous Toshiba DVD slot resumed from CHD, ISO and IMG. A newly saved CHD slot restored the exact 720 × 480 frame. |
| 🟢 | **10. The Next Tetris in-game speech** | Completing the timed Rank 2 round in RetroArch plays “Congratulations”. A recording of the final placement on the installed ARM64 core matched the original 24 kHz voice from the Toshiba disc (full-waveform correlation 0.848 with the game music present). |
| 🟢 | **11. Interactive Sampler demo exit destination** | Both demos on the US disc return to Games with the demo just left selected. The core preserves the DVD player’s warm-restart cookie across program changes. The disc script selects the page and focus. An older slot without a cookie returned to the root menu. |
| 🟢 | **12. Save States during disc program changes** | On the Interactive Sampler, RetroArch restored the Games menu immediately before launching Tempest 3000, the game immediately after launch, and the correct Merlin Racing selection from both sides of the return. Pending changes rejected save and load requests. A rejected save preserved the previous buffer. |
| 🟢 | **13. Merlin Racing race finish and results** | Completed all three laps of Arcade on Sunny Farms in RetroArch with virtual RetroPad input. The player crossed the line and placed seventh in Race Results (10:34.1). No hang or repeatable visual glitch appeared in the inspected frames. |
| 🟢 | **Content switching and CHD support** | RetroArch loaded Tempest 3000 → Merlin Racing → Tempest 3000 in one process. The CHD images made with `createcd` and `createdvd` yielded byte-identical ISO data. |
| 🟢 | **Per-game flash saves** | Verified migration from `FlashEEPROM.bin` and retry after a failed write. |
| 🟢 | **Controls and video options** | Integrated the spinner, D-pad priority, the built-in CRT filter and the optional Tempest 3000 frame rate hack. Verified the spinner-to-D-pad handoff with virtual input in the starting-level selector and high-score initials screen. Verified live CRT filter switching. |
| 🟢 | **Tempest 3000 timing check on Apple silicon** | The JIT and interpreter each produced 402 visual updates over 8.33 seconds of emulated level-one gameplay on the same single-thread scheduler with the frame rate limit disabled. |
| 🟢 | **WizzardSK interpreter optimizations** | Integrated the interpreter cache and the fast path for empty media callback queues. |
| 🟢 | **Tempest 3000 high-score save hack** | Optional and disabled by default. When enabled, the core saves to `.hiscores` and can restore existing upstream files. Verified saving on close and restoring after a fresh RetroArch launch, plus leaving existing files untouched with the hack disabled. |
| 🟢 | **OM3GAZX / Silvergun08 software renderer** | Added Automatic, OpenGL and Software. The CPU path uses the upstream XRGB8888 approach (`93639d2`, `fdbf346`) and studio-range color conversion (`347ba47`), and composes the NUON main and overlay channels. |
| 🟢 | **OpenGL Core renderer** | Verified `glcore` on macOS with Tempest 3000 and the built-in CRT filter, and the Automatic switch from Vulkan to `glcore`. Verified the Software fallback with driver switching disabled. |
| 🟢 | **Freefall 3050 A.D. DVD stream analysis** | Traced the `PresentVOB` sector range to `NUON/nuon.dat` and decoded the complete 16.75-second DVD cell as MPEG-2 video and stereo AC-3. |
| 🟢 | **Freefall 3050 A.D. DVD presentation** | In RetroArch on Apple silicon with glcore, both opening movies ran to completion with the controller idle. The game ignores Start during the first logo and accepts it to skip the second movie. Non-silent PCM was verified through Libretro. |
| 🟢 | **Freefall 3050 A.D. return to the game** | Restored auxiliary MPE availability and cleared stale communication handlers on return from DVD playback. Verified the main menu after natural playback and the mission HUD after synthetic Start input. The in-mission DMA findings are covered by the gameplay entry below. |
| 🟢 | **Iron Soldier 3 startup** | Implemented MPEG macroblock decoding and motion-compensation DMA. The US retail CHD displayed the NUON logo, title, intro and main menu in RetroArch on Apple silicon. A virtual D-pad moved the selection from New Game to Load Game. |
| 🟢 | **Iron Soldier 3 MPEG picture quality** | Fixed green blocks in predicted pictures, VLD DMA channel ordering and quantization matrix ordering. Compared 172 logo frames and 36 intro frames with the disc MPEG stream decoded by FFmpeg. The largest sample difference was 3 levels out of 255. Verified the NUON logo in RetroArch on Apple silicon. |
| 🟢 | **Iron Soldier 3 first mission and selector** | Fixed the black screen after Start Game by implementing programmable system timer 2. Implemented 32-bit color/depth DMA for the 3D scene and clipped the video channels at the selector borders. In RetroArch on Apple silicon, Hit and Run shows terrain and buildings, responds to turning and consumes ammunition when firing. |
| 🟢 | **Iron Soldier 3 in-game compatibility** | Fixed the freeze when moving or firing in Hit and Run. The replacement BIOS now preserves the interrupted sender’s settings when a receive callback transmits another packet. Verified movement and firing in RetroArch on Apple silicon, continued play with JIT and interpreter, and two separate supply-crate pickups through Libretro. |
| 🟢 | **Freefall 3050 A.D. in-game compatibility** | Implemented right-to-left pixel writes to all three color buffers and corrected the MPE bank address passed by linear DMA. Verified Mission 1 in RetroArch on Apple silicon with glcore: left and right movement during descent, target approach and a pickup of eight homing missiles. Neither DMA diagnostic recurred. |
| 🟢 | **Merlin Racing Adventure intro** | Gave receive callbacks a separate C stack on each MPE. The first audio refill had overwritten the castle renderer’s work memory. In RetroArch on Apple silicon with glcore, the castle and subtitles remained visible across audio refills. The intro finished without input and Athena greeted Paulie in the castle. |
| 🟢 | **The Next Tetris audio** | Fixed the BIOS allocator losing track of freed logo buffers. Video DMA had overwritten the sound buffer. Compared 35.84 seconds of music and one original voice sample against the disc assets. The voice was triggered diagnostically through the game mixer. |
| 🟢 | **Tempest 3000 JIT level selection** | Scheduled the four MPEs by executed packet count. With MPE3PacketHack disabled, the ARM64 JIT and interpreter now supply the same graphics address at the selector. Verified entry into level one and scoring in RetroArch on Apple silicon with the workaround disabled. |
| 🟢 | **The Next Tetris compilation disc launcher** | Booted the original US CHD in RetroArch on Apple silicon with OpenGL Core. Opened the Toshiba menu, selected The Next Tetris with the D-pad and A, switched between Classic and Next in the game menu, and reached a timed Next Tetris match with the ARM64 JIT. |
| 🟢 | **Ambient Monsters and Snake startup** | Fixed the extended immediate used in the libSYNTH reply and serviced the DAC sample interrupt. Ambient Monsters advances through the ocean scene and produces PCM. Snake reaches its title, main menu and single-player board. |
| 🟢 | **Doom Original and Yaroze Classics CD reads** | The N50x CD interface delivers Mode 1 sectors to the guest reader on MPE 1. In RetroArch on Apple silicon, Doom loaded its complete shareware WAD and accepted fire in E1M1. Yaroze read bootload.dat and launched BreakDown from its menu into the arena. |
| 🟢 | **Snake single-player gameplay** | The first NUON C-button direction draws the snake and the food. In RetroArch on Apple silicon, used the C buttons to start moving, turn and collect a pellet. The score rose from 0 to 100 and a new pellet appeared. |
| 🟢 | **Iron Soldier 3 intermittent black screen during startup** | Two cold starts from the US CHD in RetroArch on Apple silicon reached the Hit and Run cockpit. The first repeated the original input schedule. The second pressed A from the first logo with the ARM64 JIT worker thread enabled. The earlier black screen did not recur. |
| 🟢 | **The Next Tetris opening video** | Fixed the media BIOS discarding the requested offset within tnt.dat. Both opening movies played to completion from the Toshiba launcher in RetroArch on Apple silicon. Both delivered non-silent stereo PCM through Libretro. |
| 🟢 | **Toshiba DVD intro completion** | Implemented the DVD player BIOS query for the still time following a cell. On the retail US CHD, the intro finished without input, the menu appeared on the Mac display, and selecting The Next Tetris launched the game. |
| 🟢 | **Toshiba compilation menu video** | Verified all eight Clips previews in their menu window on the original US CHD in RetroArch on Apple silicon. About NUON plays full-screen and Start returns to the main menu. |
| 🟢 | **Merlin Racing race graphics and stability check** | Tested lap one of Sunny Farms (Time Trial and Arcade) and Frozen Falls (Arcade) on Apple silicon with the ARM64 JIT and OpenGL Core. The Arcade races reached 2:01 and 3:53. Pause, track changes and race restart worked. The reported glitches, hangs and crashes did not reproduce in these runs. |
| 🟢 | **RetroArch OpenGL video output** | Restored the active texture unit before presenting each frame. With the macOS `gl` driver and the crt-geom-mini preset, the Toshiba disc menu and its selection are visible over the animated background. The NUON and Eclipse logos from Iron Soldier 3 appear in color on the display. |
| 🟢 | **CPU engine selection** | Added Automatic, Interpreter and JIT to the System core options. Verified both explicit settings in RetroArch on Apple silicon. |
| 🟢 | **Interactive Sampler return to DVD menu** | Implemented the DVD-game exit path for `_BiosExit`. The first integration returned Tempest 3000 to the disc root and launched Merlin Racing from there in the same session. Item 11 restores the disc-authored Games selection. |
| 🟢 | **RetroArch CRT shader preset** | Installed and compared the GLSL preset with the built-in filter on the same saved Tempest 3000 scene in the macOS gl driver. |
| 🟢 | **RetroArch Rewind check** | On Tempest 3000, a 0.9-second rewind moved the guest field counter from 397 to 360 with a 256 MiB history and granularity 6. The current uncompressed state is 64 MiB. |
| 🟢 | **Samsung DVD-N501 reset and BIOS selection** | In RetroArch, select **Quick Menu → Core Options → System → BIOS (Restart)**. Nuance BIOS loads games by default. Samsung DVD-N501 reads the 2 MiB XAA v1.2 dump from `system/nuance/dvd-n501_xaa_ver1.2.nic11`. Restart or reopen the content to apply. An emulated internal loader starts MPE0 with the first 128 bytes from flash. Original code loads stage two and reaches the board communication bus. Execution pauses at the first unimplemented device. |
| 🟢 | **Samsung DVD-N501 serial bus and board initialization** | The original XAA v1.2 firmware clears and reads the SPB master status, transmits commands to the front panel and drive through Sally, and reaches the boot image service. |
| 🟢 | **Samsung DVD-N501 programmable video interrupt** | The original firmware programs a 3,432-tick line and a 525-line raster. The installed core delivers adjacent requested interrupts one scanline apart and preserves field presentation. The Samsung splash remains visible after 106 wraps. Space Invaders XL reaches the Classic playfield with Nuance BIOS. |
| 🟢 | **Samsung DVD-N501 indexed video overlay** | Both planes are active in installed RetroArch. The aligned 720×480 overlay uses 8-bit palette indices, two per DMA unit. The original boot displays the Samsung logo with a transparent overlay. OpenGL and software checks verify opaque, transparent and partially transparent pixels. Space Invaders XL reaches the Classic playfield with Nuance BIOS. |
| 🟢 | **Samsung DVD-N501 main audio DMA and direct sample writes** | Verified the 16 KiB ring, initial and boundary interrupts, direct writes to the eight sample words during DMA and replacement by the next frame. The installed core boots NIC11 and runs Space Invaders XL Classic with Nuance BIOS. |
| 🟢 | **Samsung DVD-N501 NIC5 settings reads** | Original firmware advances through 140 settings bytes starting at 0x10 in the optional 256-byte serial EEPROM image. Sequential reads and address rollover are supported. |
| 🟢 | **Samsung DVD-N501 packed video fields and initial controller queries** | Verified the single-source field pair, Samsung splash, paired controller transfers and initial discovery replies. With both controllers disconnected the firmware proceeds to its first overlay field list. |
| 🟢 | **Samsung DVD-N501 digital audio initialization** | The firmware sets both IEC 958 channel status words, prepares the 16 KiB audio buffer at 0x40000000 and arms raw 32-bit output with the framing counters held in reset. In installed RetroArch MPE0 reaches the first active audio DMA request. Space Invaders XL reaches the Classic playfield with Nuance BIOS. |
| 🟢 | **Samsung DVD-N501 board output configuration** | MPE3 programs main DMA control and the GPIO 7 output latch. MPE2 asserts and releases the motion compensation unit reset. The original boot completes both sequences. DMA arbitration timing and external pin wiring remain unverified. |
| 🟢 | **Samsung DVD-N501 CDI configuration** | The firmware selects MPEG Program Stream while the interface is held in reset. MPE3 returns from the configuration write at 0x805E524A. |
| 🟢 | **Samsung DVD-N501 audio input to CDI** | The firmware programs audio input 2 for an external clock, selects delivery to the CDI and returns from both writes. The next request initializes IEC 958 output channel status. |
| 🟢 | **Samsung DVD-N501 CDI reset** | The original firmware writes 1 to CDI CtrlReg 4 with TX status 0xA0, holding the CSS subunit in reset. In installed RetroArch MPE3 returns and issues the separate cdiConfig write. Space Invaders XL reaches the Classic playfield with Nuance BIOS. |
| 🟢 | **Samsung DVD-N501 DMA control read** | The firmware reads the previously programmed zero DMA control value from target 0x47, stores the reply at 0x20100DC8 and reaches the Coded Data Interface in installed RetroArch. Space Invaders XL reaches the Classic playfield with Nuance BIOS. |
| 🟢 | **Samsung DVD-N501 system timer initialization** | The original firmware sets the 54 MHz prescaler to zero and timer 0 to 599, producing a 90 kHz period after rollover. The installed ARM64 core reached the next main DMA request in RetroArch with the logo still visible. Space Invaders XL reached the Classic playfield with Nuance BIOS. |
| 🟢 | **Samsung DVD-N501 post-logo video fields** | RetroArch kept the 720 × 480 Samsung image visible across both 240-line field programs. MPE3 passed the 0x5800000F full-mask writes and ran the next stage in system RAM. Space Invaders XL reached the Classic playfield with Nuance BIOS. |
| 🟢 | **Samsung DVD-N501 boot image** | The installed ARM64 core displays the original Samsung startup image in RetroArch. The firmware returns from DisplayBootImage with R0=1. The main video channel scans the two fields from main RAM at 0x401BA800. Remote Other Bus DMA between MPE memory and system RAM uses the actual system endpoint. Space Invaders XL reaches its Classic playfield with Nuance BIOS. |
| 🟢 | **Samsung DVD-N501 external audio input clock** | The installed core completed the ain1Clock write. MPE3 then wrote 0x0D to GPIO 0x23 and reached the Serial Peripheral Bus at PC 0x807610C4. The pending packet writes zero to spbMasterStatus. Space Invaders XL reached Classic gameplay with Nuance BIOS. |
| 🟢 | **Samsung DVD-N501 audio input disable** | The NIC11 loader disabled capture on audio input 1 (ain1Data 0x104). Installed RetroArch then recorded its write of 0x40000000 to ain1Clock at 0x100. |
| 🟢 | **Samsung DVD-N501 execution from NIC11** | MPE3 executed the loader in the original flash at 0xF0004200. In installed RetroArch it reached its first audio write at PC 0xF0004590 (target 0x43, register 0x104, value 0x3F000000). Space Invaders XL reached table selection with Nuance BIOS. |
| 🟢 | **Samsung DVD-N501 GPIO and flash handoff** | MPE3 completed the write to GPIO 0x23. Two successive RetroArch debugger stops showed the interpreter dispatching the NIC11 loader entry at 0xF0004200 to BIOS service zero and returning to the same jump at 0x2030005A. |
| 🟢 | **Samsung DVD-N501 SDRAM readback** | In installed RetroArch, the original XAA v1.2 firmware completed DREG_INIT=0, wrote its 16-byte pattern to main RAM at 0x4000FFF0 and read the same bytes back into MPE0. MPE3 subsequently issued a GPIO request. |
| 🟢 | **Samsung DVD-N501 main SDRAM configuration** | The installed core decoded the four operations in the first packet to 0x47 and the twelve following direct SDRAM command packets. The firmware reached DREG_INIT. Main SDRAM enable controls DMA access. Refresh and precharge use a synchronous memory model. |
| 🟢 | **Samsung DVD-N501 boot to the first DMA controller request** | In installed RetroArch, the original XAA v1.2 firmware issued 22 packets from reset through memory, GPIO and audio setup. The first request to 0x47 matched the diagnostic trace and remained pending. The core retains bus configuration and completes SDRAM initialization commands synchronously. |
| 🟢 | **Aries debugCtrl configuration during boot** | MPEs can program and read the debug control configuration. The installed ARM64 core accepted the original Samsung firmware write of zero and traced its next write to sysSdramCtrl. System reset, freeze, debug disable and MCU reset requests still require their device effects. |
| 🟢 | **Aries ROM interface control** | Shared bus register romCtrl supports write/readback and single-byte flash transfers. With the installed ARM64 core, the N501 firmware programmed 0x10000009 and issued its next packet to the debug controller at 0x44. ROM bus pin timing is abstracted. |
| 🟢 | **Shared flash DMA reads** | Original N501 code copied all 6,016 bytes and executed stage two after a diagnostic IRAM handoff. The installed ARM64 core passed Tempest 3000, Space Invaders XL and a per-game flash write/reopen check. |
| 🟢 | **Samsung DVD-N501 miniBIOS receive query** | The N501 version 51 update and the Nuance miniBIOS contain the same non-blocking packet receive routine. Both returned identical results for an empty queue, one packet and ring wraparound in the MPE interpreter. |
| 🟢 | **Samsung DVD-N501 first DVD position** | The installed ARM64 core read the first three data sectors of the Space Invaders XL DVD CHD. NIC11 acknowledged position 0x030002 and sent drive command 04 00 in RetroArch. The Samsung logo remained visible. Nuance BIOS reached Classic gameplay. |
| 🟢 | **Samsung DVD-N501 drive command 04 00** | On the modeled DVD profile, original MIC2 consumes the command without a drive reply. NIC11 acknowledged transmission. RetroArch then reached a write of zero to CDI register 1. |
| 🟢 | **Samsung DVD-N501 CDI key input initialization** | The installed ARM64 core completed the reset-state low 24-bit and high 16-bit clears. NIC11 returned to 0x805E4346. RetroArch then reached the disabled CDI reset release, and Nuance BIOS reached Space Invaders XL Classic. |
| 🟢 | **Samsung DVD-N501 CDI reset release** | NIC11 released reset with reception disabled and MPE1 selected. The installed ARM64 core reached the subsequent Program Stream enable request in RetroArch. Reset-held, released and zero configurations passed readback and save/restore checks. |
| 🟢 | **Samsung DVD-N501 first sector request** | In installed RetroArch, NIC11 enabled Program Stream reception, selected continuous mode, sector 0x02F200 and a four-byte postfilter, then issued rdSector. A diagnostic with no input data observed the matching drive command 05 00 02 F2 00. Nuance BIOS reached Space Invaders XL Classic. |
| 🟢 | **Samsung DVD-N501 Toshiba command 05** | Original MIC2 queued the requested physical address when ready. Installed RetroArch armed the CDI and sent 05 00 02 F2 00. Without physical-format data NIC11 retried the same request twice in 2,400 observed callbacks. |
| 🟢 | **Samsung DVD-N501 line-21 configuration** | NIC11 programmed the Philips SAA7128 for both fields and wrote 94 2C to each caption pair. SPB command readback and EEPROM regression passed. Nuance BIOS reached Space Invaders XL Classic. |
| 🟢 | **Samsung DVD-N501 reconstructed DVD lead-in** | The drive generates physical-format data from a single-layer DVD profile and the mounted image length. In RetroArch MPE1 received sector 0x02F200, reported 0x02F211 to MPE3, and NIC11 reached CDI command 6. The same build passed Space Invaders XL Classic with Nuance BIOS. |
| 🟢 | **Samsung DVD-N501 CDI command 6** | NIC11 consumes a five-byte intermediate result for bank A, requests bank B, then reads the DVD data area through physical sector 0x030240 on Space Invaders XL. The installed core models both results as zero for the reconstructed DVD profile. Nuance BIOS reached Classic gameplay. |
| 🟢 | **Samsung DVD-N501 NIC5 page programming** | NIC11 commits 140 settings bytes at 0x10–0x9B in 18 writes. After a RetroArch reset, the firmware reads back all 140 bytes from the in-session EEPROM. The original NIC5 image is preserved. |
| 🟢 | **Samsung DVD-N501 active digital audio** | Original NIC11 enables 16-bit normal IEC 958 output, stops the running DMA and changes the serial mute controls. Device checks verified the independent digital pair, channel status, block rollover and main DMA interrupts. |
| 🟢 | **Samsung DVD-N501 continuous sector read on MPE0** | With CDI descrambling disabled, MPE0 receives sector 0x02F200 and sends completion message 0xD1. The expected physical-format bytes reach MPE3 RAM. |
| 🟢 | **Samsung DVD-N501 encoder and disc completion** | NIC11 initializes the Philips encoder over SPB, reaches Samsung Loading and dispatches the MPE3 completion callback for the lead-in. The optical pickup advances while the CDI filter is closed. A new read starts at a sector boundary. The original firmware reads the Space Invaders XL executable through sector 0x030650. |
| 🟢 | **Samsung DVD-N501 packed stereo and scaled video** | Aries audio DMA mode 0 clocks packed stereo samples to the front and IEC 958 outputs. The original firmware displays the 272 × 260 Space Invaders XL title screen in RetroArch with both controller ports disconnected. The same core reaches Classic gameplay with Nuance BIOS. |
| 🟢 | **Samsung DVD-N501 RetroPad discovery and game input** | NIC11 enumerates the pad, assigns its address and reads its switches over Polyface. In RetroArch, Start opens the Space Invaders XL menu, A selects Classic, and Right and A move and fire in the first wave. Unassigned logical MPE targets honor transmit failure and retry. Classic gameplay also passed with Nuance BIOS. |
| 🟢 | **Samsung DVD-N501 external host receive mailbox** | The Sampler firmware can send its 0x11 packet to the external host. The mailbox preserves the four words, source and interrupt until read. Its busy behavior and reset passed a device check. |
| 🟢 | **Samsung DVD-N501 MPEG field display** | Aries DMA presents separate 4:2:0 luma and chroma buffers in the observed full-width mode 16 configuration. The installed core displayed the Sampler logo and Enhanced Mode prompt. A software-renderer test verified independent plane addresses and chroma sharing. |
| 🟢 | **Samsung DVD-N501 Exit Enhanced Mode** | On Interactive Sampler (USA), NUON + R opened the exit prompt. Confirming Yes triggered the firmware's Aries system reset. After NIC11 restarted, the same chord opened the ordinary Samsung Setup sidebar. The Setup window is covered below. |
| 🟢 | **Samsung DVD-N501 ordinary DVD Setup** | On Interactive Sampler (USA), all six Setup categories appear beside the live 540 × 360 MPEG preview. The RetroPad selects Movie, opens its information panel and returns to full-screen playback. Verified after the firmware's Exit Enhanced Mode reset. |
| 🟢 | **Samsung DVD-N501 ordinary DVD search and chapter commands** | On title 3 of Interactive Sampler (USA), C-Right and C-Left select forward and reverse search. RetroArch showed the speed indicators and the drive sought in each direction. C-Down restarted chapter 1 at LBA 819832. C-Up reached chapter 2 at LBA 872231 and the firmware proceeded to title 4. |
| 🟢 | **Samsung DVD-N501 title transition and DVD menu highlights** | On Interactive Sampler (USA), advancing through the last chapter of title 3 reaches the title 4 menu. The Aries sub-picture plane displays the authored highlight. The RetroPad moves it between Clips and About NUON and opens the Clips submenu. |
| 🟢 | **Samsung DVD-N501 numeric title selection** | In Movie information, entering 04 and pressing A changes title 03 of 11 to 04 of 11 and opens the title 4 menu. The Samsung panel receive latch accepts all ten digits. |
| 🟢 | **Samsung DVD-N501 tray commands** | During Sampler playback, NUON + L + R opens the tray through Toshiba MIC2 command 07. Start closes it through command 08. The firmware rereads the lead-in and returns to Play Enhanced Mode. |
| 🟢 | **Samsung DVD-N501 RetroArch Disc Control** | During Interactive Sampler playback, eject and insert use the Samsung panel command. The firmware opens and closes the tray, reads the lead-in again and returns to Play Enhanced Mode. The mounted image and an empty tray are supported, including changes requested while paused. |
| 🟢 | **Samsung DVD-N501 front-panel protocol** | Traced title, chapter, time, player and tray state with Interactive Sampler in RetroArch. Isolated firmware inputs identify the audio, angle, repeat, speed and intensity commands. |
| 🟢 | **Samsung DVD-N501 front-panel display** | Video offers Off (default), full or half size, four corners and background opacity. Samsung firmware updates the nine-character display and indicators. Verified in RetroArch with Software, OpenGL and OpenGL Core, including Timing / FPS in the same corner. [Samsung panel diagram](https://www.nuon-dome.com/files/n501manual.pdf#page=5) · [Lit front view](https://www.nuon-dome.com/pix/n501front.jpg) |
| 🟢 | **Samsung DVD region selector** | The XAA v1.2 firmware reports its DVD region through VM Labs setting 24. Firmware Default retains region 1. RetroArch Region Free passes the regional check on the region-2 Riddick image in Fast and Full, and the USA Bedazzled CHD reaches the Fox DVD logo in Fast. |
| 🟢 | **Protected DVD-Video sector reads** | For Bedazzled and The Chronicles of Riddick, all 381 protected packs in three 256-sector samples matched independent ISO reads. The other 387 sectors stayed identical to the source. |
| 🟢 | **Samsung DVD-N501 CD-Audio and Video CD** | Read CD CHDs directly in Fast and Full. GameStop Vol. 1 played track 1 at 44.1 kHz. The PAL Pulp Fiction Video CD produced MPEG-1 pictures and audio in RetroArch. |

**Final checks and optional evaluations**

| Status | Integration | Scope |
| --- | --- | --- |
| 🔵 | **Final checks** | **Tempest 3000** — Switch from spinner to D-pad on a physical controller in the starting-level selector and during high-score initials entry.<br>**Space Invaders XL** — Move each cannon in Battle Mode using two physical gamepads.<br>**Samsung DVD-N501** — Review the proposed remote keyboard assignments in the workbook. |
| ⚪ | **ARM64 performance comparison** | The emulation-thread and JIT delay-slot optimizations are integrated. Merlin Racing reached the track. Compare race performance with the standalone port after both ports share the same engine updates. |
| ⚪ | **Samsung DVD-N501 original firmware and ordinary DVD playback** | Keep the current Nuance BIOS and miniBIOS as the default game path with its existing features. Space Invaders XL reaches Classic gameplay with one RetroPad. A physical Polyface capture could further characterize the internal effect of discovery command 0xB0. Share Aries emulation between both paths. Use the original player firmware to handle DVD-Video and NUON Enhanced discs. Ordinary Setup, chapter commands and search are verified on the Interactive Sampler. |
| ⚪ | **Samsung DVD-N501 VLM-2** | The [Samsung manual, p. 33](https://www.videogameconsolelibrary.com/images/Manuals/00_NUON_Samsung_N501_manual.pdf#page=17) specifies automatic V.L.M. display on CD-DA insertion. RetroArch played the audio but the screen stayed black. Automatic startup is verified in Fast and Full with XAA v1.2. A diagnostic core displayed moving effects from the packed mode 2 framebuffers in both paths. Integrate their scanout and restore the missing HALBYTECOPY for VLM audio samples in Fast. Verify the original 176 × 120 renderer on MPE2, a change of effect and a response to alternating music and silence. Compare the sample window, beat messages and 90 kHz clock at the first discrepancy with the [reference runner](https://github.com/MoparStephen/VLM2-Nuon/tree/c44dd5a93f). |
| ⚪ | **Samsung DVD-N501 display protocol details** | The media refresh sends command 05 with a disc-class flag. Command 09 sends F0 during boot and 04 during Sampler recognition. The firmware maps video-field bit 20 (hex) to indicator bit 01 of command 03. Identify the corresponding physical indications. Compare segment shapes and brightness with an original panel if one becomes available. |
| ⚪ | **Samsung DVD-N501 remote control** | The two-column keyboard mapping for all 49 physical controls is ready for maintainer review. Digits already work on the number row and keypad. Implement the reviewed player mappings after the workbook is returned. TV Power, TV/Video, Volume and Channel are proposed as unassigned. |
| ⚪ | **Tempest 3000 comparison with original NUON hardware (optional)** | Compare distinct frame updates and gameplay pacing in the same scenes and settings with the uncapped core. Use an original NUON player or a direct capture that preserves individual video fields. Use the results to assess which settings of the optional frame rate hack, if any, bring gameplay pacing closer to the original. |
| ⚪ | **State transfer cost and Run-Ahead** | Median save and restore times were each 90–99 ms on Apple M4. Reduce state-transfer cost for finer Rewind and one-frame Run-Ahead. For Run-Ahead, also make frame advancement repeatable after restore. Verify matching video, PCM and guest state in Tempest 3000 and Space Invaders XL. |
| ⚪ | **Netplay** | Two fresh instances restored the same state and received the same two-pad inputs. The first different picture occurred at callback index 5 in Tempest 3000 and 13 in Space Invaders XL. Once local replay and rollback cost meet the requirements, verify a two-player session in Space Invaders XL. |
| ⚪ | **Further Samsung DVD-N501 BIOS routines** | Compare additional original flash routines when a specific compatibility discrepancy points to one. The packet receive query has been checked against the Samsung update. |
| ⚪ | **Original DVD lead-in comparison** | If a pressed Space Invaders XL disc or a matching layer-zero PFI capture becomes available, compare physical sector 0x02F200 with the modeled response and document any firmware-visible differences. |
| ⚪ | **Physical CSS interface** | Evaluate the N501 CDI key-bank exchange if a hardware capture or a firmware-visible playback difference warrants it. |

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
  propagation. NOTE: Still buggy, recommended: `Disabled`

- **`[DumpCompiledBlocks]`** `Enabled`/`Disabled`: NOTE: This option is only available in custom builds, not released versions!
  Enabled/Disabled: toggles file dump of blocks that are compiled during execution.  When
  enabled, the emulator will print the resulting optimized blocks in a readable format to
  the files SuperBlocks0.txt through SuperBlocks3.txt corresponding to MPE0 through MPE3.
  Note that these files can grow in size very quickly.  It is not uncommon for the files to
  grow beyond 500 megabytes or even wrap around the maximum file size of 4 GB, recommended: `Disabled`

- **`[MPE3PacketHack]`** `Enabled`/`Disabled`: toggles a dynamic compiler hack that avoids e.g. a hang in T3K, recommended: `Enabled`
  (otherwise (Disabled), for T3K please use the recommendation in GameCompatibility.txt instead)
  (one can also choose `T3K` for the minimal subset needed to make T3Ks level select hang go away)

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

Buttons: `UP DOWN LEFT RIGHT A B START NUON L R C_UP C_DOWN C_LEFT C_RIGHT`.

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
remote. `nuance-cli --player-rom FILE` does the same without a window. In RetroArch, select Samsung DVD-N501 in the System core options.

[docs/dvd-player.md](docs/dvd-player.md) has the keys, the movies' NUON features, and what was learned
about the firmware and the hardware it drives.

## Known Issues

### Compiler issues

The constant propagation optimizations are still being debugged.  Most programs can
be safely run with constant propagation turned on while others may not.  Dead code
elimination is extremely buggy.  Some programs will appear to be working smoothly only
to freeze unexpectedly later on.  Play around with compiler options to determine the best
setting for a particular program.  The MPE3PacketHack is an option to enable in order to
resolve e.g. T3K to hang during level selection. It may also fix (yet unknown) hangs
in other apps/games.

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
implemented BIOS calls.  The current BIOS implementation does not pass
pointer parameters that point to a remote MPE address.  For example, if
MPE3 makes a BIOS call that takes a pointer parameter, the pointer must point
to local memory on MPE3.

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
same cycle in which it was sent.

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
