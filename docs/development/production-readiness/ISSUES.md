# Issues

States: **confirmed** (reproduced by a test or by reading the code), **suspected** (not yet reproduced), **fixed** (with a regression test).

## Soundness

| ID  | Issue                                                                                                                                               | State     | Test |
| --- | --------------------------------------------------------------------------------------------------------------------------------------------------- | --------- | ---- |
| S1  | `PropertyState::Join` keeps `silent` and `covered` of one side only. If they differ, effects or reports can be lost                                 | suspected |      |
| S2  | `kSilentPop` and `kContractPop` below zero wrap around and silence everything after                                                                 | suspected |      |
| S3  | Writes to SFPU constants or replay slots outside every contract leave the owner unchanged, also with `--distrust-unreported`                        | suspected |      |
| S4  | A contract with `kForgetUnits` forgets the units when it is entered. An `init` of a callee can then seat an operation that later code of it changes | suspected |      |
| S5  | Inline assembly other than `.ttinsn` and `sw` is ignored                                                                                            | suspected |      |
| S6  | Tensix opcodes without a case in the decoder count as harmless                                                                                      | suspected |      |
| S7  | Volatile stores to an address that cannot be resolved are ignored                                                                                   | suspected |      |
| S8  | Owners are 16-bit hashes of template arguments. A collision hides a violation                                                                       | suspected |      |
| S9  | A silenced site counts as satisfied. A hook that no state reaches is not reported at all                                                            | suspected |      |

## Coverage

| ID  | Issue                                                                                                                              | State     |
| --- | ---------------------------------------------------------------------------------------------------------------------------------- | --------- |
| V1  | `reduce_init` and `reduce_uninit` change the PACK edge masks without a hook. A pack after a reduction without cleanup is not found | confirmed |

## Reproducibility

| ID  | Issue                                                                                                                                                     | State     |
| --- | --------------------------------------------------------------------------------------------------------------------------------------------------------- | --------- |
| E1  | Prototype scripts contain `/home/user/ttkl-env` and need overlays written by a Python script                                                              | confirmed |
| E2  | `evaluate.py`, `api_kernels.py` and `r_kernels.py` import `docs/probe.py`, which is not in git                                                            | confirmed |
| E3  | The corpus of captured JIT contexts exists only on one server                                                                                             | confirmed |
| E4  | `build_*` in `.gitignore` hides source files with such names                                                                                              | confirmed |
| E5  | Tools linked the static `LLVMSupport` next to the shared LLVM library. Floating-point constants in the IR then changed their type. Now one copy is linked | fixed     |
