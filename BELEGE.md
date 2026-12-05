# Belege

Befehlsprotokoll und Rot/Grün-Belege zu MISTAKES.md und REPORT.md. Alle Befehle im
Arbeits-Worktree, Branch `MythosOfs/fehler-unmoeglich`.

## Hypothesenliste (vor der ersten Änderung, Status am Ende)

1. **Klassen aus dem Log sind prüfbar und ≥2-fach belegt** — *gemessen* (K1–K5, siehe MISTAKES.md).
2. **Eine statische Lint-Regel pro Klasse, rot auf dem alten Code, grün auf HEAD** — *gemessen*
   (`tools/lint_repo.py`, `tools/lint_repo_test.py`).
3. **Property-Test für die Parse-Klasse (K4), rot auf `stoull`, grün auf `from_chars`** —
   *gemessen* (`[loose_addon_names]`).
4. **Leerer-Pfad-Klasse (K2) als Property-Test über cwd-Inhalte** — *verworfen zugunsten des
   bestehenden Regressionstests*; der vorhandene Test „NUP ignores helper folders whatever
   control.nacp the working directory holds“ (`src/tests/core/nup_writer.cpp:6277`) deckt genau
   diesen Fall und wurde nicht dupliziert. Die Klasse ist über die Lint-Regel `empty_path_join`
   (rot auf dem Pre-Fix-Blob) abgedeckt.
5. **Genereller Wiederhol-Kommentar-Detektor über alle Upstream-Kommentare** — *verworfen*:
   ein reiner Wort-/Identifier-Abgleich traf 172 Upstream-Stellen (Labels, Doctest-Marker), also
   keine belastbare Grenze. Umgesetzt ist die enge, eindeutige Variante (kurzer Kommentar ==
   Identifier/String der Zeile) und nur auf neu/geändert hinzugefügten Zeilen.
6. **Ratchet für Kommentare auf allen src-Dateien (Massenlöschung)** — *verworfen*: AGENTS.md/ADR
   0001 verbieten das Aufräumen der Upstream-Masse (Fork-Ports). Umgesetzt ist eine
   Zeilen-Ratchet nur auf neu hinzugefügten Zeilen.
7. **K5 (Test-Target) als neuer Check** — *offen/nicht ausreichend getestet*: der bestehende
   CMake-`FATAL_ERROR`-Check und `-k 0` sind vorhanden; ich habe sie gelesen, aber keinen neuen
   Rot-Beleg erzeugt, weil ein absichtlich verwaister Test einen Configure-Fehler im echten Build
   provozieren würde. Als bestehender Check zitiert, nicht neu gebaut.

## K1–K3: Rot auf dem Pre-Fix-Blob, Grün auf HEAD

Pre-Fix-Blobs aus git extrahiert:
```
git show a2377c53c7^:src/core/hle/service/set/system_settings_server.cpp > .artifacts/redgreen/readall_old.cpp
git show 298413c009^:src/core/file_sys/nup_writer.cpp               > .artifacts/redgreen/emptyjoin_old.cpp
git show 93c57a1770^:src/common/fs/path_util.cpp                    > .artifacts/redgreen/envpath_old.cpp
```
`python3 tools/lint_repo.py list .artifacts/redgreen/readall_old.cpp`:
```
.artifacts/redgreen/readall_old.cpp:79: [read_all_bytes_size] ReadAllBytes() allocates before you compare .size(); a damaged advertised size throws std::length_error first. Read into a fixed buffer with ReadObject and check the returned byte count.
```
`python3 tools/lint_repo.py list .artifacts/redgreen/emptyjoin_old.cpp`:
```
.artifacts/redgreen/emptyjoin_old.cpp:213: [empty_path_join] 'control' may be an empty FindDirectory() result; joining a path onto it reads relative to the working directory. Guard with '!control.empty() &&' before the join.
```
`python3 tools/lint_repo.py list .artifacts/redgreen/envpath_old.cpp`:
```
.artifacts/redgreen/envpath_old.cpp:412: [env_path_without_absolute] 'home_env_var' from getenv() becomes a filesystem path with no absolute/empty guard; an empty or relative value resolves against the working directory. Require is_absolute() (XDG_*_HOME) or a nonempty value (HOME) first.
.artifacts/redgreen/envpath_old.cpp:433: [env_path_without_absolute] 'data_env_var' from getenv() becomes a filesystem path with no absolute/empty guard; an empty or relative value resolves against the working directory. Require is_absolute() (XDG_*_HOME) or a nonempty value (HOME) first.
```
Grün auf HEAD: `python3 tools/lint_repo.py check` → Ausgabe leer, `exit=0`.
Selbsttest: `python3 tools/lint_repo_test.py`:
```
read_all_bytes_size: red on a2377c53c7^, green on HEAD (src/core/hle/service/set/system_settings_server.cpp)
empty_path_join: red on 298413c009^, green on HEAD (src/core/file_sys/nup_writer.cpp)
env_path_without_absolute: red on 93c57a1770^, green on HEAD (src/common/fs/path_util.cpp)
lint_repo_test ok
```
Der Selbsttest zieht die Blobs direkt aus git, damit die Fixture nicht vom zitierten Commit
wegdriftet.

## K4: Property-Test rot auf dem alten `stoull`, grün auf HEAD

Grün: `./build-local/bin/tests "[loose_addon_names]"`:
```
All tests passed (37 assertions in 1 test case)
```
Rot (Fix in `src/core/loader/deconstructed_rom_directory.cpp` lokal rückwärts angewandt, dann
zurückgespielt; Wiederherstellung mit `git status --short` leer bestätigt):
```
version folder name = '18446744073709551616'
  stoull
src/tests/core/loose_directory.cpp:391: FAILED:
  CHECK_NOTHROW( entries = Loader::FindLooseAOC(...) )
due to unexpected exception with message:
  stoull
version folder name = '99999999999999999999999999'
src/tests/core/loose_directory.cpp:400: FAILED:
due to unexpected exception with message:
  stoull
test cases:  1 |  0 passed | 1 failed
assertions: 35 | 32 passed | 3 failed
```
Der Test deckt ab: leere, u64-Maximum und +1, 20+ Ziffern Überlauf, Vorzeichen, Leerzeichen,
Hex, gepunktet, Nicht-ASCII sowie „neueste gültige gewinnt“. Grenze: deckt nur
`FindLooseAOC`-Ordnernamen; die NUP-Ordnernamen (anderer Parser) deckt der bestehende
`NUP reads dotted update folder names at their limits`-Test ab.

## K6: Wiederhol-Kommentar-Ratchet

Rot auf einer neu hinzugefügten Wiederholung (neue Datei `src/zzz_repetition_probe.cpp` mit
`// count` über `int count = 0;`, `git add -N`, dann entfernt):
```
src/zzz_repetition_probe.cpp:2: comment repeats its code; delete it (docs/adr/0001-no-code-comments.md)
exit=1
```
Grün auf HEAD: `python3 tools/comments.py repetition` → leer, `exit=0`.
Selbsttest: `python3 tools/comments_test.py` → `comments_test ok`.
Gelöschte Orchid-eigene Wiederholungen: `src/yuzu/modern/modern_library.cpp`,
`src/yuzu/modern/sidebar.cpp` (6 Zeilen; `git diff --stat` → 6 deletions).

## K5: Bestehender Check (gelesen, nicht neu gebaut)

`src/tests/CMakeLists.txt:332-345` baut `file(GLOB_RECURSE ... "*.cpp")` und wirft
`FATAL_ERROR`, wenn eine Test-Quelle in keinem Target steht.
`.github/workflows/tests.yml` baut mit `cmake --build build/tests --target tests dynarmic_tests --parallel -- -k 0`.

## Volle Suite

`ninja -C build-local tests` → `exit=0` (Build grün). Dann `./build-local/bin/tests`
(siehe `.artifacts/full-suite.log`):
```
test cases:     1135 |     1131 passed | 4 skipped
assertions: 53038434 | 53038434 passed
```
Die 4 Skips sind Schlüssel-abhängige `nca_header_key`-Fälle („A key file is installed“), nicht
durch diese Änderung verursacht.

## Mutation-Check (AGENTS.md, Pflicht)

`orchid-agent-test --file src/tests/core/loose_directory.cpp -- "[loose_addon_names]"` → Exit 2,
„no mutable production lines found“ (die Test-Datei ist kein Produktions-Code; erwartet).
`orchid-agent-test --file src/core/loader/deconstructed_rom_directory.cpp -- "[loose_addon_names]"` →
Exit 1, 0.0 % (7 überlebten): der Runner wählte Zeilen 49/50/54, die dieser Test nicht lädt.
`orchid-agent-test --line .../deconstructed_rom_directory.cpp:698 -- "[loose_addon_names]"` →
**100.0 %**, `{'killed': 4, 'survived': 0, ...}`.
`--line ...:697` → 0.0 % (1 überlebt): der Mutant `name.data() - name.size()` ist auf
libstdc++ verhaltensgleich, weil `from_chars` bei jedem Nicht-Ziffer-Zeichen stoppt, unabhängig
vom übergebenen Ende. Ein 12-Name-Probe-Programm (`/tmp/fc2.cpp`) zeigt für alle Formen
(`0`, `65536`, u64-Max, +1-Überlauf, 26-stellig, `12a`, `-1`, ` 1`, `0x10`, leer …) identische
`ec/ptr/value` für `data()+size` und `data()-size`. Der Mutant ist also äquivalent, nicht
ungedeckt.
`--line ...:698 --line ...:697` zusammen → **80.0 %**, `{'killed': 4, 'survived': 1, ...}`,
über der 80-%-Schwelle; der eine Überlebende ist der belegte äquivalente `data()-size()`-Mutant.
Zeile 695/701 sind keine vom Runner unterstützten Mutationskandidaten (`--line` lehnt sie ab),
daher nicht separat bewertbar; die ausführbare Logik (697/698) ist abgedeckt.

## Kommentar-Bilanz

- Gelöscht: 6 Wiederhol-Kommentare in `modern_library.cpp` (Hero, Shelf header, Shelf) und
  `sidebar.cpp` (Header, Library, Folders).
- Umgewandelt: 0 (kein Kommentar hielt eine echte Einschränkung, die zu Typ/Assert/Test wurde).
- Behalten mit Grund: die gesamte Upstream-Masse in anderen Dateien bleibt (AGENTS.md/ADR 0001:
  Massenlöschung würde Fork-Ports brechen); die Ratchet beurteilt nur neu hinzugefügte Zeilen.

## Befehlsprotokoll (Reihenfolge)

1. `git log --stat`, `git log --grep=Revert`, `git branch -a`, `ls docs/adr`, `ls tools`, `cat hooks/pre-commit`, `cat tools/comments.py`.
2. `ls ~/Orchid/orchid-issues/*/REVIEW*.md`, `grep` nach Fehlerklassen in den Review-Dateien.
3. `cat src/tests/core/nca_header_key.cpp`, `git show a2377c53c7`, `fdb0a5e715`, `298413c009`, `93c57a1770`, `97a8afbd3f`, `641da92bba`, `41725e6554`, `67d2154fce`, `d22e6c21e6`, `64a85a9338`, `015a4deaae`.
4. `./tools/build-local.sh --configure-only -DYUZU_TESTS=ON -DBUILD_TESTING=ON -DCPM_SOURCE_CACHE=<cpm-cache>` → `exit=0`.
5. `ninja -C build-local tests stall_diagnostics_session debug_stream_contract` → `exit=0`.
6. `./build-local/bin/tests "[core][memory_span]"`, `python3 tools/comments.py check`, `tools/comments_test.py`, `tools/check_test_shortcut_test.py` → grün.
7. `tools/lint_repo.py`/`lint_repo_test.py` geschrieben, iteriert gegen Pre-Fix-Blobs und HEAD.
8. Property-Test in `src/tests/core/loose_directory.cpp` ergänzt; `ninja -C build-local tests`; `tests "[loose_addon_names]"` grün; Fix rückwärts angewandt → rot → Fix zurück; `git status --short` leer.
9. `comments.py repetition` + `comments_test.py` ergänzt; Rot/Grün wie oben; 6 Kommentare gelöscht.
10. Drei Commits (`9b6421af8e`, `e63784ec47`, `f21b59b50e`).
11. `ninja -C build-local tests` (final, grün); `./build-local/bin/tests` volle Suite (1135 Fälle grün).
12. `orchid-agent-test` Läufe (siehe Mutation-Check), Bereichsdateien unter `.artifacts/`.
