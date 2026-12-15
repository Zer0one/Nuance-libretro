# Changelog

All notable changes to this fork are recorded here. The detailed status of each
integration, with the checks that verified it, is in [ROADMAP.md](ROADMAP.md).
Sources of merged and ported code are in [UPSTREAM.md](UPSTREAM.md).

## Unreleased

### Added
- Samsung DVD-N501 firmware path (XAA v1.2 dump in `system/nuance/`):
  Fast and Full start modes, Aries bus devices, audio and video DMA, CDI and
  drive commands, front panel, RetroPad discovery, ordinary DVD Setup, search,
  chapter and title commands, tray and RetroArch Disc Control.
- Protected DVD-Video sector reads through libdvdcss (`NUANCE_DVD_CSS`).
- DVD region selector for the Samsung firmware (Firmware Default, Region Free).
- CD-Audio and Video CD playback with the Samsung firmware, read directly from
  CD CHDs.
- Samsung front-panel display overlay (Video options).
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

### Changed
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
  them plain values. They are built with the core only for now: the engine
  code they use is still compiled only for libretro.

### Fixed
- The software renderer read pixmaps whose rows are longer than the part shown
  at the wrong row distance.
- Full start mode could stop the Samsung firmware when it turned the display off
  in the middle of an MPEG line list.
- Arm64 difftest messages go to stderr outside the libretro core; the
  standalone app failed to link without it.
- `ReplaceNewline` stopped only at a newline and ran past the end of a trimmed
  configuration line, which aborted the standalone app at startup.
