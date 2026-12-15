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
- macOS standalone app (SDL, macOS OpenGL context, app bundle with BIOS files
  and default settings, persistent flash in `~/Library/Application Support/Nuance`),
  merged from the former `macos-standalone` branch.

### Changed
- Merged the official project (andkrau/NuanceResurrection) at `95e0e6c`,
  including the Samsung application/PE fast-start path and MPE0 ROM tables.
- The standalone app now shares the libretro core's engine updates.

### Fixed
- Arm64 difftest messages go to stderr outside the libretro core; the
  standalone app failed to link without it.
- `ReplaceNewline` stopped only at a newline and ran past the end of a trimmed
  configuration line, which aborted the standalone app at startup.
