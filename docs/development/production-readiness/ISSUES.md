# Issues

States: **confirmed** (reproduced by a test or by reading the code), **suspected** (not yet reproduced), **fixed** (with a regression test).

## Soundness

| ID  | Issue                                                                                                                                                                    | State     | Test                                                                |
| --- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------ | --------- | ------------------------------------------------------------------- |
| S1  | `PropertyState::Join` keeps `silent` and `covered` of one side only. If they differ, effects or reports can be lost                                                      | suspected |                                                                     |
| S2  | `kSilentPop` and `kContractPop` below zero wrap around and silence everything after                                                                                      | suspected |                                                                     |
| S3  | Writes to SFPU constants or replay slots outside every contract leave the owner unchanged, also with `--distrust-unreported`                                             | fixed     | unreported writes are steps of the solver; test follows from A1     |
| S4  | A contract with `kForgetUnits` forgets the units when it is entered. An `init` of a callee can then seat an operation that later code of it changes                      | suspected |                                                                     |
| S5  | Inline assembly other than `.ttinsn` and `sw` is ignored                                                                                                                 | fixed     | unknown assembly is a coverage gap                                  |
| S6  | Tensix opcodes without a case in the decoder count as harmless                                                                                                           | fixed     | `HardwareEffectTest`, every opcode                                  |
| S7  | Volatile stores to an address that cannot be resolved are ignored                                                                                                        | fixed     | untraced stores are a coverage gap                                  |
| S8  | Owners are 16-bit hashes of template arguments. A collision hides a violation                                                                                            | fixed     | owners are names                                                    |
| S9  | A silenced site counts as satisfied. A hook that no state reaches is not reported at all                                                                                 | suspected |                                                                     |
| S10 | Operations that share SFPLOADMACRO templates, sequences or options were reported as satisfied. The corpus hid it because it was captured with SFPLOADMACRO disabled      | fixed     | `registers/add_max_exp_fast_once`, confirmed on a Blackhole card    |
| S11 | The blocking store `sw $0, ($1)` was decoded with address and value swapped                                                                                              | fixed     | corpus only                                                         |
| S12 | The optimizer merged the hooks of two branches, and the merged call lost its place                                                                                       | fixed     | corpus only                                                         |
| S13 | Operations that keep a value in `LReg[0]` to `LReg[7]` were satisfied although another operation ran in between. 4 of 4 wrong kernels were affected on each architecture | fixed     | `kernels/running_total`, `kernels/running_average`, both simulators |
| S14 | Loads of shared registers were collected at the end of an operation. A load on one path only counted for all paths or for none                                           | fixed     | registers are checked at each instruction                           |
| S15 | SFPMOV with modifier 8 copies a sequence. It was treated as running it, which gave a false violation                                                                     | fixed     | found by the fuzzer, seed 500199; test follows from A1              |
| S16 | The SFPI compiler records SFPU loops in replay slots by itself. The analysis did not know, so a kernel with a wrong product was satisfied                                | fixed     | `kernels/compiler_recording`, both simulators                       |

## Coverage

| ID  | Issue                                                                                                                                                             | State |
| --- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------- | ----- |
| V1  | `reduce_init` and `reduce_uninit` change the PACK edge masks without a hook. A pack after a reduction without cleanup is not found                                | fixed |
| V2  | `polygamma_tile` on Blackhole: Clang rejects `ckernel_sfpu_polygamma.h:74`, the SFPI compiler accepts it. The tool ended with an error. Test: `kernels/polygamma` | fixed |

## Reproducibility

| ID  | Issue                                                                                                                                                     | State     |
| --- | --------------------------------------------------------------------------------------------------------------------------------------------------------- | --------- |
| E1  | Prototype scripts contain `/home/user/ttkl-env` and need overlays written by a Python script                                                              | fixed     |
| E2  | `evaluate.py`, `api_kernels.py` and `r_kernels.py` import `docs/probe.py`, which is not in git                                                            | confirmed |
| E3  | The corpus of captured JIT contexts exists only on one server                                                                                             | fixed     |
| E4  | `build_*` in `.gitignore` hides source files with such names                                                                                              | confirmed |
| E5  | Tools linked the static `LLVMSupport` next to the shared LLVM library. Floating-point constants in the IR then changed their type. Now one copy is linked | fixed     |
