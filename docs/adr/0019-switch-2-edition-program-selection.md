# 0019. Program selection for Switch 2 Editions

Status: proposed in GitLab MR !162.

The same game can ship two executables. A fresh launch selects the preferred edition. An explicit switch to index 0 selects the Switch 1 executable. The frontend carries an optional requested index through the platform probe and process creation so that both read metadata from the same program. A restart of the current application preserves the index encoded in its running program ID.

In a consolidated loose dump, a `program1/romfs` beside an updated Switch 1 executable can be a complete volume. Super Mario Bros. Wonder checks for Switch 1 data before mounting its upgrade content. When the two programs coexist, the edition mounts its own volume and can open the Switch 1 data through index 0. With no Switch 1 executable beside it, the loose loader retains the layered view.

NUP archives containing a base and consolidated update keep the legacy ExeFS in the update tree when selecting the edition ExeFS for boot. An explicit switch to the base executable uses base data if the matching legacy update executable is absent. Standalone updates with a complete legacy ExeFS retain their legacy package identity. The loader verifies the embedded program's platform and title family before using its edition overlay.
