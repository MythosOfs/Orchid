# REPORT

Wiederkehrende Fehler in Orchid unmöglich gemacht, Bugs als Property-Tests, Invarianten geprüft,
Kommentare als Checks. Branch `MythosOfs/fehler-unmoeglich`, Commits `9b6421af8e`,
`e63784ec47`, `f21b59b50e`. Belege und Befehlsprotokoll: `BELEGE.md`. Fehlerklassen:
`MISTAKES.md`.

## Fehlerklassen und der Check, der sie jetzt verhindert

Eine Klasse zählt ab zwei Vorkommen. Jeder neue Check wurde rot gesehen, als der alte Fehler
zurückkam, und ist auf HEAD grün (`tools/lint_repo_test.py` zieht dafür die echten Pre-Fix-Blobs
aus git).

| Klasse | Vorkommen | Check | Rot-Beleg | Grün |
|---|---|---|---|---|
| K1 `ReadAllBytes().size()` als Größenprüfung (allokiert vor dem Vergleich, wirft `length_error`) | 2 (`fdb0a5e715`, `a2377c53c7`) | `read_all_bytes_size` in `tools/lint_repo.py` | `system_settings_server.cpp:79` auf `a2377c53c7^` | HEAD |
| K2 Pfad auf leeren `FindDirectory()`-Treffer (relativ zum cwd) | 2 (`ee64f74728`/`298413c009`) | `empty_path_join` | `nup_writer.cpp:213` auf `298413c009^` | HEAD |
| K3 Env-Basisverzeichnis ohne Absolut-/Leer-Prüfung | 2 (`93c57a1770`, HOME + XDG) | `env_path_without_absolute` | `path_util.cpp:412/433` auf `93c57a1770^` | HEAD |
| K4 Zahl aus Namen mit werfender Umwandlung (`std::stoull` wirft bei 20+ Ziffern) | 2 (`97a8afbd3f`, `67d2154fce`) | Property-Test `[loose_addon_names]` | Test rot auf altem `stoull` (`out_of_range`) | HEAD |
| K5 Test-Quelle in keinem Target / CI stoppt nach erster TU | 2 (`d22e6c21e6`, `64a85a9338`/`015a4deaae`) | bestehend: CMake-`FATAL_ERROR` + `-k 0` | gelesen, nicht neu rot gebaut | configure/CI vorhanden |
| K6 Kommentar wiederholt den Code | mehrere | `comments.py repetition` (nur neue Zeilen) | rot auf neuer `// count` über `int count` | HEAD |

Commit `9b6421af8e` bringt K1–K3 (Lint + Selbsttest, Hook + CI-Job). `e63784ec47` bringt K4
(Property-Test). `f21b59b50e` bringt K6 (Ratchet + Aufräumen von 6 Orchid-eigenen Kommentaren).

## Property-Tests und Modelle

- **`[loose_addon_names]`** (`src/tests/core/loose_directory.cpp`): Eingaben sind Ordnernamen
  für Loose-Add-on-Versionen — leer, u64-Maximum und +1, 20+ Ziffern Überlauf, Vorzeichen,
  Leerzeichen, Hex, gepunktet, Nicht-ASCII — plus „neueste gültige gewinnt“ mit ungültigem
  Namen daneben. Bereich: `Loader::FindLooseAOC`. Grenze: deckt nur diesen Parser; der
  NUP-Ordnername-Parser wird vom bestehenden `[nup]`-Test abgedeckt. Rot auf dem Pre-Fix-Code
  (3 Assertions), grün auf HEAD (37 Assertions).
- **Ein Modell im Sinne von TLA+/Modellcheck war nicht nötig:** die betroffenen Fehler sind
  reine Namens-/Pfad-Verarbeitung ohne Nebenläufigkeit, Retries oder Zustandsautomat. Die
  Eigenschaften sind mit dem Property-Test und den statischen Regeln vollständig abgedeckt.
- **Gegenbeispiele im aktuellen Code:** keine gefunden; alle Checks laufen auf HEAD grün
  (`lint_repo check`, `comments repetition`, volle Suite).
- Die Property-Tests für K1–K3 sind die Lint-Regeln selbst; sie prüfen die Struktur der
  Fehlerform (rot auf echtem alten Code). K5 bleibt bestehender Check ohne neuen Rot-Beleg
  (siehe „Nicht geprüft“).

## Kommentar-Bilanz

- Gelöscht: 6 (Wiederhol-Kommentare `// Hero`, `// Shelf header`, `// Shelf`, `// Header`,
  `// Library`, `// Folders` in `src/yuzu/modern/modern_library.cpp` und `sidebar.cpp`).
- Umgewandelt zu Typ/Assert/Test: 0; kein Kommentar hielt eine echte Einschränkung, die eine
  Umwandlung verlangt hätte.
- Behalten mit Grund: alle übrigen Upstream-Kommentare. AGENTS.md/ADR 0001 verbieten die
  Massenlöschung (Fork-Ports); die neue Ratchet beurteilt nur neu/geändert hinzugefügte Zeilen.

## Volle Suite grün

`ninja -C build-local tests` → `exit=0`. `./build-local/bin/tests` (`.artifacts/full-suite.log`):
```
test cases:     1135 |     1131 passed | 4 skipped
assertions: 53038434 | 53038434 passed
```
Die 4 Skips sind schlüsselabhängige `nca_header_key`-Fälle, nicht durch diese Änderung bedingt.

Mutation-Check (Pflicht): `--line .../deconstructed_rom_directory.cpp:698` → 100 % (4/4);
`--line :697 --line :698` → 80 % (4 killed, 1 survived). Der Überlebende ist der belegte
äquivalente `data()-size()`-Mutant (from_chars stoppt am ersten Nicht-Ziffer-Zeichen,
unabhängig vom Endzeiger; 12 Namensformen identisch). Ausführliche Zahlen in `BELEGE.md`.

## Nicht geprüft

- **K5 nicht neu rot gebaut:** ein absichtlich verwaister Test würde den echten Configure
  brechen; nur als bestehender Check gelesen und zitiert, kein neuer Rot-Beleg.
- **Lint-Regeln decken nur ihre Muster:** `read_all_bytes_size` erkennt den direkten
  `ReadAllBytes().size()`-Vergleich, nicht jede Umbenennung des Zwischenwerts in eine Variable;
  `empty_path_join`/`env_path_without_absolute` sind Heuristiken über nahe Zeilen und können an
  exotischer Formatierung (Makro-Wrapping, mehrzeilige Ausdrücke) vorbeisehen.
- **Wiederhol-Ratchet** urteilt nur über neu hinzugefügte Zeilen und nur über kurze (≤3 Wörter)
  Kommentare, die exakt einem Identifier/String entsprechen; längere Prosa-Wiederholungen
  erkennt sie nicht (bewusst, um die Upstream-Masse nicht zu treffen).
- **Kein Emulator-, GPU- oder Spieltest** (auftragsgemäß verboten); die Änderungen sind
  statische Checks und Unit-/Property-Tests, die volle Suite lief CPU-seitig grün.
- **Mutation-Check nur auf den neu getesteten Parser-Zeilen**, nicht flächig über das Repo.
- Die volle Suite lief neben dem regulären Build und einem fremden Mutationslauf (geteilter
  Host); Timing-/Lastzahlen sind deshalb nicht als Performance-Aussage zu lesen.
