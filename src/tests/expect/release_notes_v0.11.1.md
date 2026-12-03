> [!IMPORTANT]
> ## Please read first
> - **Kirby Air Riders:** races can still hang the GPU. Please don't play it on Orchid yet.
> - **Mario Tennis Fever:** the experimental frame rate patch is gone. CPU opponents kept missing the ball with it, so the game now always runs at its own 60 FPS. An old setting for it is simply ignored.
> - Found a problem? Use **Help > Report an Issue on GitHub** inside Orchid. It fills in your build, system, GPU, driver and recent game log for you.

# Orchid 0.11.1

A small update with fixes for Pokémon Pokopia and Star Fox, and fewer crashes from damaged files.

## What's better in your games

- **Pokémon Pokopia:** the game no longer gets stuck on a black screen after its first frame. This happened on a first start, or the first start after an update, with the Standard preset ([#113](https://github.com/MythosOfs/Orchid/issues/113)).
- **Pokémon Pokopia:** saved photos no longer have black bands or pieces of older photos in them ([#58](https://github.com/MythosOfs/Orchid/issues/58)).
- **Star Fox:** a controller whose type the game doesn't support (for example a GameCube pad) no longer keeps disconnecting and reconnecting ([#55](https://github.com/MythosOfs/Orchid/issues/55)).

## Fewer crashes from damaged files

A damaged shader cache, a broken game dump, a malformed `.pchtxt` mod or an add-on folder with an odd version name could crash Orchid or hang the boot. Orchid now skips such data instead.

## Downloads

The release files are also on GitLab: https://gitlab.com/MythosOfs/Orchid/-/releases

## Thanks

Thanks to everyone who sent logs and tested builds.

---

## Changes since v0.11.0

- Prepare 0.11.1 release: user-facing release notes (f0e88f1)
- video_core: GatherHostRuns compiles on macOS (size_t is not u64 there) (09d4fbc)
- common: without a memfd, HostMemory uses its plain-buffer fallback (0f1900b)
- loader: a loose add-on version name too long for a number is skipped, not fatal (7d9cd65)
- file_sys: the .pchtxt parser stays inside each line and never throws on a short one (42a8629)
- common: FlatAllocator::Allocate never overlaps a fixed allocation (2411093)
- shader: a damaged pipeline cache record is rejected instead of crashing the boot (f8c8319)
- file_sys: RomFS extraction always terminates and rejects tables past the image (aa565f8)
- file_sys: bound PFS string table offsets and header sizes (b66dcbe)
- host1x: check syncpoint ids in every action and wait, clamp guest fence counts (67916bb)
- tests: build the FMZ tests and the debug stream contract, fail on unlisted test files (7a9a281)
- plans: add improve plans 006-014 from the 2026-11-19 audit (8396304)
- tests: prune tests that guard no behavior (31a1727)
- CI builds only for releases; release freeze; mutation runner defaults in AGENTS.md (c9b995a)
- AGENTS.md: every emulator run goes to the Sol test subagent (07d884a)
- nx2: copy command lists after the map of their memory (#113) (b73662d)
- video_core: land DMA image-to-buffer copies before their syncpoint (#58) (44128b2)
- AGENTS.md: gameplay gate only before releases, fixed game still tested (22bf3fb)
- Merge pull request #172 from MythosOfs/t3/fix-issue-55 (8557df0)
- hid: do not reconnect a fallback controller when its style set is set again (a1e0dd8)

## Install

Windows: extract the zip and run orchid.exe, or eden-cli.exe from a terminal.
Linux (AppImage): make it executable (chmod +x) and run it; it bundles its libraries and needs glibc 2.39 or newer (Ubuntu 24.04, Fedora 40, Debian 13, Arch).
Linux (tar.gz): extract it and run ./orchid or ./eden-cli; it uses your system libraries, so Qt 6 and the usual libraries must be installed.
macOS: Apple Silicon and macOS 15 or newer. Extract the zip and move orchid.app to Applications. The CLI is inside orchid.app/Contents/MacOS/eden-cli. The app bundles Qt and MoltenVK and is ad-hoc signed, not notarized; macOS may require approval in Privacy & Security. macOS support remains experimental and uses the JIT, not NCE.
The -pgo builds are the same programs compiled with profile-guided optimization (clang plus the repo's orchid.profdata) and run on the same CPUs; if one is slower than the normal build for you, please report it. The Windows PGO build is a MinGW build, so it carries its own DLLs and needs no Visual C++ redistributable.

Orchid looks for newer builds of its channel at startup and from Help > Check for Updates.
