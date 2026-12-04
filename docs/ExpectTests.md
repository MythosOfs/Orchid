# Captured Maxwell shader tests

The Maxwell machines in `ampere_kirby_fsel.cpp` check NaN payloads, predicates and R/UR aliasing.

`src/tests/video_core/expect_shader_ir.cpp` is the first example: two FSEL instructions captured
from Kirby and the Forgotten Land go through `LowerToMaxwell`, `TranslateProgram` and all
optimization passes, and the resulting IR is compared with `kirby_fsel_pair.ir`.

Use only the short captured sequences already in the tests as input. Whole game shaders are game
code and stay out of the repository.

## Mutation check

`orchid-agent-test` runs expect tests like any other test. Measured 2026-11-18 on the FSEL
lowering (`lower_to_maxwell.h` lines 3166-3168): the single expect test and the three
hand-written machine tests in `ampere_kirby_fsel.cpp` (260 assertions) each killed the same 10 of
12 mutants. Both missed the same two: widening `Bits(87, 3)` reads bits that are zero in the
captured instructions, so the output does not change. An expect test catches what its input
exercises; for wider coverage, add inputs, not assertions.
