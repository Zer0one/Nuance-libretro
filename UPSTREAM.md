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
| Integrated revision | `95e0e6c` (2026-12-12, "Merge pull request #157 from MoparStephen/mpe0-rom-tables") |
| How | Full merge, commit `1947764` (33 conflicts resolved) |
| Not yet integrated | 18 commits up to `2382c4f` (2026-12-15), checked 2026-12-15 |
| License | `License.txt` (non-commercial redistribution) |
| Push | Disabled |

## libretro: libretro mirror

| | |
| --- | --- |
| Repository | [libretro/NuanceResurrection](https://git.libretro.com/libretro/NuanceResurrection) (GitLab) |
| Branch | `master` |
| State | Identical to `upstream` at `95e0e6c` when last fetched (2026-12-15) |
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

## Merged local history

| Source | Revision | How |
| --- | --- | --- |
| macOS standalone app (former `macos-standalone` branch of this fork) | `d9cd196` | Merge `b215169`, 2026-12-15 |

## Vendored code

| Path | Source | Revision |
| --- | --- | --- |
| `external/asmjit` | asmjit (git submodule) | `0bd5787` |
