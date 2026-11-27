# 0019. Program selection for Switch 2 Editions

Status: proposed in GitLab MR !162.

The same game can ship two executables. A fresh launch selects the preferred edition. An explicit switch to index 0 selects the Switch 1 executable. The frontend carries an optional requested index through the platform probe and process creation so that both read metadata from the same program. A restart of the current application preserves the index encoded in its running program ID.

In a consolidated loose dump, a `program1/romfs` beside an updated Switch 1 executable can be a complete volume. Super Mario Bros. Wonder checks for Switch 1 data before mounting its upgrade content. When the two programs coexist, the edition mounts its own volume and can open the Switch 1 data through index 0. With no Switch 1 executable beside it, the loose loader retains the layered view.

NUP archives containing a base and consolidated update keep the legacy ExeFS in the update tree. An explicit switch checks the executable's NPDM program ID. For older archives whose NPDM cannot be read, the package ID or the consolidated layout supplies the index. A numbered base boots with its own RomFS. Index 0 uses the adjacent legacy executable, a separate enabled Switch 1 update, or the base executable with base data. A missing index fails the launch.

The writer preserves the selected `upgrade/<version>/program1` package, including the `program/program1` layout. The optional zero-length metadata TLV `0xF001` records that the package came from `upgrade/`. It preserves loose boot priority and lets extraction recreate both directories when `upgrade/` and `updates/` contain the same version. Readers that ignore unknown TLVs can still read the standard package and its files.

Without an adjacent legacy ExeFS, packed edition data overlays the available update and base RomFS. Each program keeps its own control metadata, including its save and DLC ownership. A switch to an adjacent legacy executable reads its control sidecar. Standalone updates with a complete legacy ExeFS retain their legacy package identity. The loader verifies the embedded program's platform and title family before using its edition overlay.
