# Delegated tasks

At most three agents run at once. Each works in its own Git worktree on a local branch. The coordinator reviews and merges.

| Task | Track                         | Worktree, branch                               | Files owned                                                                                                                          | Accept when                                                                                                                                | State  |
| ---- | ----------------------------- | ---------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------ | ------------------------------------------------------------------------------------------------------------------------------------------ | ------ |
| A1   | reference interpreter, fuzzer | `/home/user/ttkl-env/wt/a`, `agent/soundness`  | `tests/cpp/contract/reference_*`, `tests/cpp/contract/soundness_*`                                                                   | finds U1 to U4 when they are put back; S1 to S4 decided by a test; finds no wrong verdict in the final solver, or reports a minimal kernel | active |
| B1   | instruction effect table      | `/home/user/ttkl-env/wt/b`, `agent/effects`    | `hardware_effect.hpp`, `src/ttkl/contract/hardware_effect.cpp`, `tests/cpp/contract/hardware_effect_test.cpp`, `HARDWARE_EFFECTS.md` | every opcode of both architectures classified with a source; unit tests; no silent default                                                 | active |
| C1   | environment, corpus, tests    | `/home/user/ttkl-env/wt/c`, `agent/validation` | `tests/CMakeLists.txt`, `tests/corpus/`, `tests/contract/`, `scripts/environment/`, `.github/workflows/`                             | fresh clone plus one script builds and runs host tests; portable corpus gives the same verdicts as the original; baseline stored as JSON   | active |
| P1   | port of the engine            | main checkout, `feat/unified-verification`     | `CMakeLists.txt`, all other files in `ttkl/contract/`, `tools/`                                                                      | milestone M1                                                                                                                               | active |

## Planned

| Task | Content                                                 | Candidate                        | Waits for                      |
| ---- | ------------------------------------------------------- | -------------------------------- | ------------------------------ |
| A2   | fuzzing steps F2 and F3, on top of A1                   | agent of A1                      | merge of the production solver |
| C2   | fuzzing step F4 on the harness of C1, mutation campaign | agent of C1                      | M4                             |
| R1   | adversarial review of the merged engine                 | agent of B1                      | M3                             |
| R2   | review of fixes that come out of fuzzing                | an agent that did not write them | F6                             |
