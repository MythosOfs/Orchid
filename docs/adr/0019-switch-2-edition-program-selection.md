# 0019. Program selection for Switch 2 Editions

Status: proposed in GitLab MR !162.

The same game can ship two executables. A fresh launch selects the preferred edition. An explicit switch to index 0 selects the Switch 1 executable. The frontend carries an optional requested index through the platform probe and process creation so that both read metadata from the same program. A restart of the current application preserves the index encoded in its running program ID.

In a consolidated loose dump, a `program1/romfs` beside an updated Switch 1 executable can be a complete volume. Super Mario Bros. Wonder checks for Switch 1 data before mounting its upgrade content. When the two programs coexist, the edition mounts its own volume and can open the Switch 1 data through index 0. With no Switch 1 executable beside it, the loose loader retains the layered view.

NUP archives containing a base and consolidated update keep the legacy ExeFS in the update tree. An explicit switch checks the executable's NPDM program ID. For older archives whose NPDM cannot be read, the package ID or the consolidated layout supplies the index. A numbered base boots with its own RomFS. Index 0 uses the adjacent legacy executable, a separate enabled Switch 1 update, or the base executable with base data. A missing index fails the launch.

The writer preserves the selected `upgrade/<version>/program1` package, including the `program/program1` layout. The optional zero-length metadata TLV `0xF001` records that the package came from `upgrade/`. It preserves loose boot priority and lets extraction recreate both directories when `upgrade/` and `updates/` contain the same version. Readers that ignore unknown TLVs can still read the standard package and its files.

Without an adjacent legacy ExeFS, packed edition data overlays the available update and base RomFS. Each program keeps its own control metadata, including its save and DLC ownership. A switch to an adjacent legacy executable reads its control sidecar. Standalone updates with a complete legacy ExeFS retain their legacy package identity. The loader verifies the embedded program's platform and title family before using its edition overlay.

Switch 2 Edition and ordinary updates have independent version choices. The package origin or executable metadata identifies the edition. A fresh launch prefers an available native executable. An explicit launch matches the requested program index across enabled packages, and an edition with only data cannot supply an executable. The newest eligible data of each kind can therefore accompany an older executable. Flat, numbered and wrapped edition directories carry the same program identity. A complete numbered game image remains a set of base programs.

An edition overlay reads the base and ordinary update beneath it. A complete paired volume beside the legacy executable reads its own tree. An indexed open for program 0 in either layout uses the underlying legacy data. An edition without its own NACP inherits the real base control when available. UI metadata can supply a display name when the archive has no authentic control.

The add-on settings keys are `Edition@<version>` and `Update@<version>`. Older settings that disabled an edition through `Update@<version>` still apply when the archive has no ordinary update at that version. When both packages share the number, that old key identifies the ordinary update. A standalone update with no usable base remains required for boot.
