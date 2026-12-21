# Working on Nuance-libretro

Andrea (GitHub `Zer0one`) is the maintainer referred to in ROADMAP.md. Changes to
this file need his approval. Apply his latest explicit decisions and
the project's compatibility contract. Use [the shared Framework](../libretro-core-framework/FRAMEWORK.md)
for UI, testing, local delivery and roadmap conventions. Framework examples from
arcade systems are references, not NUON hardware specifications.

## What this repository is

`~/dev/Nuance-libretro` is the clone of [Zer0one/Nuance-libretro](https://github.com/Zer0one/Nuance-libretro),
a GitHub fork of the official [andkrau/NuanceResurrection](https://github.com/andkrau/NuanceResurrection).
One source tree builds two targets: the libretro core (`BUILD_LIBRETRO=ON`) and
the macOS standalone app (`NUANCE_MAC_STANDALONE`, `BUILD_LIBRETRO=OFF`). Engine
changes apply to both; the libretro adapter stays in `src/libretro*`, the
standalone in its own files. Keep the Windows and Linux builds of the official
project working.

## Remotes, branches and history

- Work on `master` (same name as the official branch). No feature branches.
  Release = tag on `master`.
- `origin` is the only push target. `upstream` (andkrau), `libretro`
  (git.libretro.com mirror) and the comparison remotes `jake74`, `wizzardsk`,
  `om3gazx`, `silvergun08` are read-only (`pushurl = no_push`).
- From `upstream`: full merges only. From comparison remotes: port single
  changes and credit the source commit. Record each integration in UPSTREAM.md
  in the same commit.
- Before starting each ROADMAP item, fetch `upstream` and report any new
  official commits.
- Contributions to the official project go as pull requests from this fork,
  only with Andrea's explicit ok.
- Never force-push, rebase or amend published commits.
- Official files use CRLF line endings. Never rewrite line endings (no
  text-mode rewrites, no formatters); check `git diff --stat` for whole-file
  changes before committing.

Re-evaluation of comparison branches is driven by an open feature or defect,
not by the branch list. To see what a remote has beyond the official project:

```sh
git fetch --all
git for-each-ref --no-merged=upstream/master --format='%(refname:short)' refs/remotes/<remote>
```

## Authorization

- Build, install and test this core and its info file in Andrea's RetroArch:
  standing authorization. Keep diagnostic variants isolated and identify the
  binary actually tested (SHA-256).
- Commit, push, tag, release, upstream PR, GitHub settings and any GitHub
  Actions run (manual dispatch included): explicit ok for that action each time.
  A roadmap entry or approval to implement is not enough.
- Alert Andrea **before** introducing per-game behavior. The named Tempest 3000
  hacks are explicit exceptions: labelled, optional, off by default. A hack that
  a game needs to be playable, when the shared model cannot be fixed, is on by
  default for that game only (Auto), with the cause recorded in ROADMAP.md.
- The BIOS option has three values, in this order: Samsung DVD-N501 (Full
  Player Experience) (LLE, the original firmware from reset), the default;
  Nuance BIOS (Game Only); Nuance BIOS + Samsung Player (HLE). None falls
  back to another: what a value lacks is refused with a notice. One exception:
  when the two Samsung values miss the firmware dump, Nuance BIOS (Game Only)
  runs, with a notice; the saved value stays. Retiring Nuance
  BIOS + Samsung Player requires evidence that Samsung DVD-N501 (Full
  Player Experience) covers its use cases.
- Nuance BIOS (Game Only) keeps the behaviour of the official core as far as the
  architecture allows; deviations need Andrea's ok and are listed in README.
- Prefer shared machine behavior and one save-state contract. The interpreter is
  the reference for JIT correctness.

## Documentation

- English for repository files, Italian with Andrea.
- ROADMAP.md is the only roadmap: 🟢 done and verified by the agent, 🟡 in
  progress, 🔵 pending, ⚪ optional. Required human checks go in one blue
  **Final checks** entry. "Recommended AI" names the model and effort suggested
  for the item.
- Update README, ROADMAP and CHANGELOG in the same commit as the change.
- Private notes, evidence and diagnostic builds go in `.local/` (ignored).
- When new tasks emerge during work, do now only what the current goal needs
  and record the rest in ROADMAP.md as items to evaluate later.

## Build

Apple Silicon Mac: Apple Clang, CMake, Ninja, pkg-config, the pinned asmjit
submodule. GLEW, ImGui and libchdr are in the tree. DVD options need the static
FFmpeg prefix in `build-integration/dvd-ffmpeg` (keep it) and Homebrew
libdvdread and libdvdcss.

```sh
git submodule update --init --recursive
export PKG_CONFIG_PATH="$PWD/build-integration/dvd-ffmpeg/lib/pkgconfig:$(brew --prefix libdvdread)/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
cmake -S . -B build-libretro-arm64 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DBUILD_LIBRETRO=ON -DNUANCE_ARM64_JIT=ON \
  -DNUANCE_DVD_PLAYBACK=ON -DNUANCE_DVD_CSS=ON
cmake --build build-libretro-arm64 --target nuance_libretro --parallel
```

The standalone app: see README "Standalone app (macOS)".

## Local installation

With RetroArch content closed:

```sh
ra="$HOME/Library/Application Support/RetroArch"
built="$PWD/build-libretro-arm64/nuance_libretro.dylib"
codesign -f -s - "$built"
install -m 755 "$built" "$ra/cores/nuance_libretro.dylib"
install -m 644 dist/nuance_libretro.info "$ra/info/nuance_libretro.info"
shasum -a 256 "$built" "$ra/cores/nuance_libretro.dylib"
```

Test executable: `~/Retro/Apps/RetroArch/Nightly/RetroArch (ARM).app`. System
directory: `~/Retro/_Media/_Multi (RetroArch)/system`. Preserve BIOS files,
overrides, options, remaps and saves.

## Test media and acceptance

Read media from `/Volumes/MacBook External Drive/Retro/_Media` without copying.
The ten-disc acceptance set is `VM Labs - NUON/Games.CHD/` (Ballistic, Doom
shareware, Freefall 3050 A.D., Interactive Sampler, Iron Soldier 3, Jjangguneun
Monmallyeo 3, Merlin Racing, The Next Tetris, Space Invaders XL, Tempest 3000).
Other fixtures: Bedazzled (NUON movie), The Chronicles of Riddick (Italy, DVD),
Pulp Fiction (Italy, Video CD), Compilation GameStop Vol. 1 (Italy, CD-Audio).
Samsung firmware: `system/nuance/dvd-n501_xaa_ver1.2.nic11`.

- Runners and comparison scripts from earlier work (`ra-pal.py`, `ra-record.py`,
  `compare.py`) are in `.local/chatgpt-evidence` (a link to
  `~/Documents/ChatGPT/Nuance-libretro` on iCloud; keep the original). They drive the
  installed core with virtual RetroPad input in an isolated RetroArch setup.
  Virtual input never proves physical controller behavior.
- `nuance-cli` (README "Headless runner") gives preliminary evidence; delivery is
  checked in the installed RetroArch core.
- Samsung DVD-N501 (LLE) is the reference path: every change is tested there
  first, with a reduced set (at least one game, one DVD, one Video CD and one
  audio CD); at each milestone, check that every BIOS value behaves as expected.
  Report only unexpected differences: they are bugs, fixed or put in ROADMAP.md.
- A shared machine change gets a control run: Space Invaders XL with Nuance BIOS.
  A save-state change gets a real save/load round trip.
- Say what was verified: built, started, in RetroArch, in game. Name disc, BIOS,
  CPU engine and renderer.

## File ownership

Many root disassemblies, listings, COFFs, binaries and logs come from the
official project. Check `git log -1 upstream/master -- <path>` before touching
them; a historical filename does not authorize cleanup. BIOS COFFs are used at
runtime. Keep user flash/EEPROM separate from reference images.
