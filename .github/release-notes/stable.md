> [!IMPORTANT]
> ## Please read first
> - **Kirby Air Riders:** races can still hang the GPU. Please don't play it on Orchid yet.
> - **Yoshi and the Mysterious Book:** the 4K checkbox in the game's System tab is gone. The patch is now the add-on "Fixed resolution (built-in, by Walnutoast830)" in the game's **Add-Ons** tab, with 1080p, 1440p or 4K and a choice of no anti-aliasing, FXAA or DLAA. Your on/off setting carries over.
> - Found a problem? Use **Help > Report an Issue on GitHub** inside Orchid. It fills in your build, system, GPU, driver and recent game log for you.

# Orchid 0.13.0

Switch 2 games start from the Home Menu, more Yoshi resolution options, a large batch of GPU memory and DMA fixes, steadier audio when your sound device changes, and a fresh PGO profile.

## New

- **Home Menu:** start Switch 2 games from the Switch 2 Home Menu. Run `orchid --home-menu` or choose **Tools > Launch Applet > Home Menu**. This needs Switch 2 Home Menu firmware, and your Switch 2 game folder must be in the game list. In-game restart and program switching are not available for games started this way yet.
- **Yoshi and the Mysterious Book:** all nine fixed-resolution variants of Walnutoast830's patch are built in (1080p, 1440p or 4K, each with no AA, FXAA or DLAA). Open the add-on with a double-click or Enter to pick resolution and anti-aliasing ([#144](https://github.com/MythosOfs/Orchid/issues/144)).

## What's better in your games

- **Switch 2 Edition games:** the selected edition (Switch 1 or Switch 2 program) is kept across restarts and NUP packing, and games that switch programs at runtime load the right program, data and add-ons. By D-Pyro (GitLab MR !162).
- **Orbitals:** compute shaders that subtract a register operand are translated correctly.
- **Donkey Kong Bananza:** character render targets that the game pads to whole GOBs are no longer copied on every character draw.
- **Pokémon Pokopia:** uses the same selective GPU downloads as the other Switch 2 games instead of its own full-download rule ([#190](https://github.com/MythosOfs/Orchid/issues/190)).
- **Switch 2 games:** several Switch 2 system commands (display layers, timestamps, camera and video shutdown, GPU timeslices) now answer like the console ([#187](https://github.com/MythosOfs/Orchid/issues/187), [#188](https://github.com/MythosOfs/Orchid/issues/188)).
- **Switch 2 games with CPU Boost or Overclock:** game time no longer runs at the wrong speed; the Switch 2 clock stays at its real rate.
- **GPU memory and DMA:** a large set of fixes for DMA copies and clears across mapped memory, page tables, buffer deletion across channels and indirect dispatch, so GPU-written data and textures stay in step with guest memory.
- **Textures:** images are unregistered and written back through their own GPU address space, clears are judged by what they really cover, and small native compressed mips uploaded inline land in the right place.
- **Shaders:** fixes for native mesh shaders, 64-bit texture-handle reads, the output stage buffer readback, slope depth bias on rescaled targets, bitfield folding and some IMAD forms. Bindless handles stored at unaligned storage buffer addresses are read from the right word.
- **Vulkan:** a refused sampler allocation borrows a matching cached sampler instead of failing the draw; a lost device is reported instead of crashing at present; dropped compute pipeline builds no longer stall the shader progress.
- **CPU:** recompiled code no longer keeps running stale instructions after an invalidation on another core.

## Audio

- Sound comes back after your playback device disconnects or changes (SDL and Cubeb).
- A game started while Orchid's volume was at 0 no longer stays silent after you turn it up.

## Controllers

- A lone Joy-Con added later gets the right single assignment.
- Motion controls no longer drift and swing over time.
- **Cancel** in Configure really discards unapplied controller changes.

## Orchid itself

- Switch 1 add-ons show up for Switch 2 Edition titles in the game list.
- Updates (`.nup`) keep the control data they carry, and a legacy update no longer replaces a native Switch 2 base program. A cancelled rescan keeps the registered updates, so Restart boots the updated version.
- Settings are saved safely (written to a temporary file, then renamed), and play time is no longer overwritten by a second instance.
- Borderless fullscreen works from a maximized window. Toggling **Show Game Name** no longer rescans your game folders.
- Windows: page protections survive partial unmaps.
- Fixes for shutdown order and thread clean-up that could crash Orchid when a game stops.
- Damaged KIP files, a missing NPDM and duplicated XTS keys are rejected instead of crashing.
- Less log noise from would-block network reads and unmapped writes.
- **PGO builds:** retrained profile on this version's code. It was trained in gameplay of Mario Tennis Fever, Donkey Kong Bananza, Super Mario Bros. Wonder, Kirby and the Forgotten Land and Xenoblade Chronicles 2 and X; for the other games it covers start-up and menus.

## Downloads

The release files are also on GitLab: https://gitlab.com/MythosOfs/Orchid/-/releases

## Thanks

Most fixes in this release come from other forks. Each ported commit names its source; the README lists them all.

- [zortos293/Eglantine](https://github.com/zortos293/Eglantine): zortos293, danieljesus, Kajcsi, RomainROCH, DuskDarf1, goof787lord, GoatTech-42, Reiixan, atk3001, cerroverb, dzervas, pete842 and co-author
- [Takoroka/Eglantine](https://github.com/Takoroka/Eglantine): Takoroka (`be573e405`, CPU page-entry writes ordered against unmap, ported in `5ad594b051`)
- [Djihads80/Eglantine](https://github.com/Djihads80/Eglantine): zortos293 (pending Vulkan pipelines built on first use)
- [astraea-emu/nx2](https://github.com/astraea-emu/nx2): astraea-emu
- [rikomusicx-lgtm/Ocarina2](https://github.com/rikomusicx-lgtm/Ocarina2): rikomusicx-lgtm
- [javocsoft/Kaichii](https://github.com/javocsoft/Kaichii): zortos293 with godpow and AManWithAPlan
- [Amnesia1000/Fritchii](https://github.com/Amnesia1000/Fritchii) and [Frizti/Fritchii](https://github.com/Frizti/Fritchii): Frizti
- [luizIK/Kizuna](https://github.com/luizIK/Kizuna): Frizti
- Lichii forks: [tomvita](https://github.com/tomvita/Lichii) (tomvita), [atmanli](https://github.com/atmanli/Lichii) (GoatTech-42), [gamehhh7](https://github.com/gamehhh7/Lichii) (SmileyTatsu), [kurebeyashi-noah](https://github.com/kurebeyashi-noah/Lichii) (kurebeyashi-noah), [SokolskyNikita](https://github.com/SokolskyNikita/Lichii) (SokolskyNikita), [mariohbd](https://github.com/mariohbd/Lichii) (mariohbd), [Lancito01](https://github.com/Lancito01/Lichii) (Lancito01), [dzervas](https://github.com/dzervas/Lichii) (dzervas), [inxomnyaa](https://github.com/inxomnyaa/Lichii) (inxomnyaa), [RomainROCH](https://github.com/RomainROCH/Lichii) (RomainROCH), [FrsrG](https://github.com/FrsrG/Lichii) (FrsrG), [myshadowww](https://github.com/myshadowww/Lichii) (zortos293), [zortos293/Lichii](https://github.com/zortos293/Lichii) (zortos293, with ZeroOneTV's variant), [ThatGuyMcd/Lichii-TGM](https://github.com/ThatGuyMcd/Lichii-TGM) (ThatGuyMcd)
- Also behind ported fixes: rdenno (relanded upstream as `8820bb79aa`), Duck912, HeyListen, Hokkaido, joebenberry-afk (`5a374c3a8`, repository deleted)
- D-Pyro for the Switch 2 Edition program selection and program switches (GitLab MR !162)
- Walnutoast830 for the Yoshi patches, GameplaysconElPepe for the Kirby 100 % showcase screenshots, and everyone who sent logs and tested builds.
