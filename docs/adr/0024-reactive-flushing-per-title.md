# 0024. Reactive flushing per title

With reactive flushing off, a Switch 2 title's CPU reads of GPU-written memory are caught by read
traps (`memory.cpp`): only pages the GPU wrote are protected, once each. With it on, every
GPU-cached page loses read permission and each read flushes.

Read traps miss GPU writes some titles read back. Those titles keep reactive flushing on in
`LoadEarlyOverrides` and in their graphics preset:

- Yoshi and the Mysterious Book: loading a save stalls with 2162-0001 (issue 181): 7 of 7 runs
  with two saves, 0 of 8 with reactive flushing on (RX 9070 XT).
- Kirby and the Forgotten Land Switch 2 Edition: aborts with 2162-0001 after a hint clip (item 150).
- Pokémon Pokopia: the sky draws black on a Radeon 8060S (RADV, issue 78) with reactive flushing
  off. The same reporter saw the sky in Pikantine, which forces reactive flushing on for every
  Switch 2 program (Pikantine f1ce1a15e3) and attributes the symptom to readback:
  `Switch 2 program: reactive flushing on (read traps miss GPU writes)`. This is a candidate fix,
  not a confirmed cause: an RX 9070 XT (RADV) did not reproduce the black sky with either setting,
  and the 8060S result is pending. Like Pikantine, Pokopia forces it on even over an explicit
  per-game off, so a reporter's retest cannot run without it.

Orchid does not copy Pikantine's Switch 2-wide scope: Super Mario Bros. Wonder, Orbitals, Mario
Tennis Fever and Donkey Kong Bananza run with read traps on purpose for measured frame rates
(Wonder 140 to 182 presents a second on the first world map; Mario Tennis Fever about 12% of the
main core in reads). Outside Pokopia, `LoadEarlyOverrides` only replaces an inherited global value;
a graphics preset picked at launch sets its own session value for that launch.
