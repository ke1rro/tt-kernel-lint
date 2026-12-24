# Delegated tasks

At most three agents run at once. Each works in its own Git worktree on a local branch. The coordinator reviews and merges.

| Task | Track                         | Worktree, branch                               | Files owned                                                                                                                   | Accept when                                                                                                                                | State                    |
| ---- | ----------------------------- | ---------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------ | ------------------------ |
| A1   | reference interpreter, fuzzer | `/home/user/ttkl-env/wt/a`, `agent/soundness`  | `tests/cpp/contract/reference_*`, `soundness_*`; since f5256a8 also `solver.*`, `property_state.*`, `rules.hpp` for the fixes | finds U1 to U4 when they are put back; S1 to S4 decided by a test; finds no wrong verdict in the final solver, or reports a minimal kernel | active                   |
| B1   | instruction effect table      | `/home/user/ttkl-env/wt/b`, `agent/effects`    | `hardware_effect.*`, `tests/cpp/contract/hardware_effect_test.cpp`, `HARDWARE_EFFECTS.md`                                     | every opcode of both architectures classified with a source; unit tests; no silent default                                                 | reviewed, merged fa825f6 |
| B2   | PACK reduce mask, more hooks  | same as B1                                     | `specs/contracts/llk_contracts.yaml`, `device/sanitizer_api.h`, `tests/contract/kernels/`                                     | contract with evidence from both simulators; matched right and wrong kernels; every corpus difference explained                            | reviewed, merged ffdcc3b |
| C1   | environment, corpus, tests    | `/home/user/ttkl-env/wt/c`, `agent/validation` | `tests/CMakeLists.txt`, `tests/corpus/`, `tests/contract/`, `scripts/environment/`, `.github/workflows/`                      | fresh clone plus one script builds and runs host tests; portable corpus gives the same verdicts as the original; baseline stored as JSON   | reviewed, merged 55eb77a |
| C2   | kernel fuzzing F4, mutation   | same as C1                                     | `tests/contract/fuzz/`, `FUZZING_AND_ADVERSARIAL_VALIDATION.md`                                                               | oracle independent of the contracts; every difference classified and minimized; budgets written down before the run                        | active                   |
| P1   | engine                        | main checkout, `feat/unified-verification`     | all other files in `ttkl/contract/`, `tools/`                                                                                 | milestones M1 and M3                                                                                                                       | active                   |

## Planned

| Task | Content                                  | Candidate                        | Waits for   |
| ---- | ---------------------------------------- | -------------------------------- | ----------- |
| A2   | fuzzing steps F2 and F3, on top of A1    | agent of A1                      | merge of A1 |
| R1   | adversarial review of the merged engine  | agent of B1                      | B2, A1      |
| R2   | review of fixes that come out of fuzzing | an agent that did not write them | F6          |
