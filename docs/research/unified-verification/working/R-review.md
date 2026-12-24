# R. Adversarial review of the contract prototype

Reviewed: branch `feat/unified-verification`, `ded684d`. Status: **complete**.

Line numbers refer to the frozen copy `/home/user/ttkl-env/frozen/b66d586`, whose prototype equals `ded684d`.

How to run: `python3 results/R-checks/r_build.py results/R-checks/r_windows.cpp --prototype DIR [--check]`. `--prototype` defaults to the working tree, and `--check` returns 1 if a line is unsound. Register contracts: `r_registers.py --prototype DIR`. Real compute API through `uvc`: `r_kernels.py` and `r_asserts.py`. Raw output is next to each script as `.json`.

The runs of `r_kernels.py` and `r_asserts.py` used the `uvc` binary of 2026-12-24 00:27 and the lowering headers of the working tree, so they may already contain fixes for U1 to U4. All other runs used the frozen copy.

`r_build.py` builds each kernel once for the unmodified solver and once for the unmodified monitor (host, no simulator) and compares them by source line. "Cleared" means: satisfied on every abstract state, nothing undecided, nothing violated.

## 1. Unsound findings

| Finding | Cleared by the solver, but wrong according to | Monitor also silent | Shown on                |
| ------- | --------------------------------------------- | ------------------- | ----------------------- |
| U1-U4   | monitor                                       | no                  | synthetic kernels, host |
| U5, U6  | monitor and register model                    | no                  | synthetic kernels, host |
| U7-U9   | register model                                | yes                 | synthetic kernels, host |
| U10     | LLK source                                    | yes, by reading     | compute API, `uvc`      |
| U11     | LLK source                                    | yes, by reading     | compute API, `uvc`      |
| U12     | the assertion in the kernel                   | not applicable      | compute API, `uvc`      |

U10 to U12 matter most in practice, because ordinary compute API calls trigger them.

### U1. A fact about the result of an opaque call survives the next call

- **Code:** `static/solver.cpp:911-916` (`BuildSteps`). An instruction that is a hook gets a hook step *instead of* a redefinition step. An opaque call is a hook and also defines a value.
- **Counterexample:** `k_opaque_result`. A loop calls `next_value()`, leaves when the result is not zero, and uses DST tile 4 on the way out. The first iterations establish `value == 0`, and that fact prunes the exit in all later iterations.
- **Observed:** use site cleared (2 states). The monitor reports it on 3 of 64 inputs.
- **Severity:** unsound. **Confidence:** certain.
- **Fix:** push both steps, the hook first and then the redefinition of the call.

### U2. `IsFeasible` discards reachable states

- **Code:** `static/solver.cpp:551` with `Evaluate`. A condition is killed when its own operand is redefined, but `Evaluate` recomputes that operand from *its* operands, which may already belong to the next iteration.
- **Counterexample:** `k_stale_condition`. `t = 5 * buffer + 2; if (t >= limit) return;` leaves `t < 3` behind. In the next iteration `buffer` is new and `t` is not yet recomputed. The split `buffer == 1` gives `t = 7`, contradicts the old condition, and is dropped.
- **Observed:** use site cleared (3 states). The monitor reports it 39 times in 256 runs.
- **Severity:** unsound. **Confidence:** certain.
- **Fix:** evaluate a condition only at points that both operands dominate, or kill a condition when anything it depends on is redefined.

### U3. Counts are truncated to the type of the other operand

- **Code:** `static/solver.cpp:151`, `evolution_.getConstant(type, value.bits)`. `Evaluate` strips `zext`, so the symbol may be an `i8`, and the constant 300 becomes 44.
- **Counterexample:** `k_narrow_count`. `wait(uint8_t count)` with `count >= 128`, then use of tile 300.
- **Observed:** `window_use(0, 300)` and `window_cover(0, 300)` cleared. The monitor reports both on every input.
- **Severity:** unsound. **Confidence:** certain.
- **Fix:** return `kUnknown` if the constant does not fit the type, or compare in 32 bits after `getZeroExtendExpr`.

### U4. 64-bit switch and equality facts are truncated to 32 bits

- **Code:** `static/solver.cpp:824` and `:833` (`Leave`), `Assume` through `Evaluate(ConstantInt)`.
- **Counterexample:** `k_wide_switch`. After `case 0x100000000`, the value is recorded as 0. A second switch on the same value then takes `case 0`, and the default is considered unreachable.
- **Observed:** the use in the default branch is never visited by the solver. The monitor reports it on 21 of 64 inputs.
- **Severity:** unsound. **Confidence:** certain. Rare: it needs a 64-bit switch or comparison.
- **Fix:** do not bind values wider than 32 bits.

### U5. Refinement erases the declared uses when an access cannot be decoded

- **Code:** `static/footprint.cpp:351`. `SharedRegisters` returns `0U`, not `nullopt`, for an instruction word that is not a constant. `is_decoded` (`:375-383`) stays true, and `Replace` overwrites the declared mask. This contradicts the documented contract ("A function with an access that cannot be decoded keeps its declared contract").
- **Counterexample:** `k_undecodable_word` in `r_registers.cpp`. The function declares a use of LREG12 and reads it with an instruction word computed at run time.
- **Observed:** solver 0 reports and no gap. The monitor reports 2, and the model of the register contents shows the wrong constant in 2 of 2 runs.
- **Severity:** unsound against the monitor. **Confidence:** certain.
- **Fix:** return `nullopt` for a word that is not a constant.

### U6. Refinement ignores a callee that was not inlined

- **Code:** `static/footprint.cpp`, `RefineContracts`. Only accesses inside the inlined frame are collected. A call that remains is not treated as an undecoded access.
- **Counterexample:** `k_outlined_reader`. The contract declares the use, and the read is in a `noinline` callee.
- **Observed:** the use site is satisfied. The only solver report is an unrelated exit obligation. The monitor reports 2, and the constant is wrong in 2 runs.
- **Severity:** unsound against the monitor. **Confidence:** certain.
- **Fix:** an opaque call inside the frame makes the contract undecoded.

### U7. A load on one path counts as a load on all paths

- **Code:** `static/footprint.cpp`, `Refine` (`loaded` is a union over all writes), and `Claim` in `include/ttc/rules.hpp`, which replaces the owner. The union is a may-write set. Replacing the owner needs a must-write set.
- **Counterexample:** `k_conditional_load`. The init function loads the constant only if a run-time flag is set.
- **Observed:** solver 0 reports, no gap, monitor 0 reports. The constant is wrong in 1 of 2 runs.
- **Severity:** unsound against the hardware, in **both** backends. **Confidence:** certain for the model. A search of the `ckernel_sfpu_*.h` files in the metal `llk_sfpu` folders found no constant load under a run-time `if`, so no real instance is known.
- **Fix:** claim only registers written on every path to the exit. For the others, set the owner to unknown.

### U8. Recording part of a replay cell counts as loading the whole cell

- **Code:** `static/footprint.cpp` and `include/ttc/windows.hpp`: one owner per 8 replay slots.
- **Counterexample:** `k_partial_replay_cell`. The function records slots 0 to 3 and replays slots 0 to 7.
- **Observed:** solver 0 reports and no gap (not even `unordered`), monitor 0 reports, wrong instructions replayed in 2 of 2 runs.
- **Severity:** unsound against the hardware, in both backends. **Confidence:** certain for the model. In the derived footprints of both architectures, no operation with a contract replays slots that neither it nor its init records, so the corpus has no real instance.
- **Fix:** a write covers a cell only if it covers all 8 slots. Otherwise keep the use and set the owner to unknown.

### U9. Constants read by recorded instructions are charged to the recorder

- **Code:** `static/footprint.cpp`. A read of LREG12 to LREG14 is attributed to the frame that issues the word. Between `record` and its end the word is stored, and it reads the register when it is replayed.
- **Counterexample:** `k_constant_read_by_replay`. Init records an instruction that reads LREG12, another function overwrites LREG12, and execute replays.
- **Observed:** solver 0 reports, no gap, monitor 0 reports. The constant is wrong in 2 of 2 runs.
- **Severity:** unsound against the hardware, in both backends. **Confidence:** certain for the model.
- **Fix:** attribute the reads of recorded words to the functions that replay those slots.

### U10. An init with other template arguments counts as the right owner (real API)

- **Code:** the owner is the API name (`derive.py`, `LLK_CONTRACT(23, ...)` in both `exp_tile_init` and `exp_tile`). It does not say which constants were loaded.
- **Counterexample:** `r_kernels.py`, `exp_exact_after_fast_init`: `exp_tile_init<true, 0x3F800000, InputClamping::None>()` followed by `exp_tile(0)`. The fast init loads LREG12 with 256/ln 2 (`ckernel_sfpu_exp.h:901-909`), and the exact path reads LREG12 as 1/ln 2 (`:292`, `:345`).
- **Observed:** `uvc` (the binary of 2026-12-24 00:27) reports nothing and leaves nothing undecided. A kernel without any init is found (`exp_without_init`).
- **Severity:** unsound against the hardware. **Confidence:** certain for the verdict. The wrong constant is established by reading the source, and I did not run the kernel on a simulator. The monitor uses the same owner, so by reading it is silent too.
- **Fix:** make the owner depend on what was loaded, for example the immediates that the footprint already decodes, or the template arguments that select the init.

### U11. Window hooks check the first tile only (real API)

- **Code:** `attach.py`, `HOOKS`. `llk_unpack_AB_matmul` and `llk_math_matmul` state `window_use(index)` and ignore `ct_dim`, `rt_dim` and `kt_dim`. `_llk_math_eltwise_sfpu_start_` states `dst_index`, but the binary SFPU wrapper always passes 0 (`llk_math_eltwise_binary_sfpu_params.h:21`; the ternary wrapper does the same). `tilize_block` has no window hook on UNPACK.
- **Counterexamples** in `r_kernels.py`, all without a report or an undecided site for the clause:

| Kernel                             | Error                                                                                                        |
| ---------------------------------- | ------------------------------------------------------------------------------------------------------------ |
| `matmul_block_waits_for_one_tile`  | 2x2x2 block after `cb_wait_front(1)` on both inputs. `_llk_unpack_AB_matmul_` advances by `t * kt_dim` tiles |
| `matmul_block_past_section`        | output tiles 6 to 9 of a section of 8                                                                        |
| `binary_sfpu_operand_past_section` | `add_binary_tile(0, 9, 0)`                                                                                   |
| `binary_sfpu_output_past_section`  | `add_binary_tile(0, 1, 9)`                                                                                   |
| `tilize_waits_for_one_tile`        | `tilize_block` of 4 tiles after a wait for 1                                                                 |

- Controls: the correct versions are clean, and `exp_tile(9)` is reported.
- **Severity:** unsound against the hardware protocol. The hooks are shared, so by reading the monitor is silent too. **Confidence:** certain for the verdicts. The protocol violation is established from the LLK source, not on a simulator. The limitation is not declared in documents 04 to 07.
- **Fix:** `window_cover` with the last tile that the operation touches, and hooks in the params wrappers that receive the real operand indices. Until then, list the operations whose range is not checked.

### U12. Most `LLK_ASSERT` checks on UNPACK and MATH are silently dropped

- **Code:** `lowering/llk_assert.h` is found through `-I`, but `tt-llk/common/tensor_shape.h:9` includes `"llk_assert.h"` from its own directory. That is the vendor file, and without `ENABLE_LLK_ASSERT` it redefines `LLK_ASSERT` to `((void)sizeof((condition)))`. Every assertion after that include disappears.
- **Counterexample:** `r_asserts.py`, a kernel with three `LLK_ASSERT(false, ...)` in `kernel_main`.
- **Observed:** PACK reports 3 violations. UNPACK and MATH report 0 and leave nothing undecided for them. In `P-corpus/wh-ttnn` and `bh-ttnn`, all reported assertion sites on MATH come from `ckernel.h`, and those on UNPACK from `ckernel.h` and `cunpack_common.h`. None comes from an `llk_lib` or `llk_api` header.
- **Consequence:** the vendor's own range assertion in `llk_math_matmul` catches `matmul_block_past_section` once the header is fixed (tested). Counts of assertion sites in the corpus results describe PACK and very little else.
- **Severity:** unsound against the stated assertion. **Confidence:** certain.
- **Fix (tested with a scratch overlay):** map `tt-llk/common/llk_assert.h` in the overlay to a file that only does `#pragma once` and `#include` of the lowering header by absolute path. All three threads then report the three false assertions, and `matmul_block_right` stays free of violations. Mapping it to the lowering header itself fails: the compiler sees two files and `llk_assert_fp32_dest_acc_en` is defined twice. More assertions become undecided (UNPACK 7 in `matmul_block_right`). Keep `r_asserts.py` as a test. The corpus results for assertions need a new run.

## 2. Is `IsFeasible` sound? Extension to `SplitOnIndex`

`IsFeasible` is unsound (U2). I found no counterexample for `SplitOnIndex` or `SmallMask` on a symbol taken from facts, and there is an argument that none exists at `ded684d`:

1. `facts.values` holds `Symbol(S)` only for a phi bound in `EnterSuccessor`, and only if S is in no cycle (`may_change`).
2. Suppose an operand of S ran again after S. The operand dominates S, so there would be a path from S to the operand and back to S, and S would be in a cycle. This contradicts 1. S and all its transitive operands are therefore current.
3. Hook operands, branch conditions, select conditions and incoming values of a phi dominate the point where they are evaluated. `SmallMask` stops at phis and loads.

So `facts.conditions` in `IsFeasible` is the only place where `Evaluate` recomputes a value that does not dominate the current point. The argument depends on the `may_change` guard. If that guard is relaxed, `SplitOnIndex` becomes unsound in the same way as U2.

## 3. Differences between solver and monitor, and monitor defects

- **M1. 16-bit counters wrap.** `monitor.hpp` keeps counts in `uint16_t`. `k_held_wraps`: after `window_open(0, 70000)` the monitor reports `window_use(0, 5000)`, and the solver correctly clears it. False alarm of the monitor, certain. `r_build.py --check` on `r_windows.cpp` keeps failing on this kernel until the counters are wider.
- **M2. No bounds check on the window index.** `Held` (`monitor.hpp:154-162`) indexes `readable[index]` directly. `k_index_out_of_range`: `window_open<ReadableTiles>(70, 4)` writes `writable[6]`, and the following use of `WritableTiles` 6 without a reservation is **not** reported. The solver reports it. A missed defect and a stray write in the monitor, certain.
- **M3. Nested contracts.** The constructor of `Contract` calls `ForgetUnits` without testing `covered` (`monitor/sanitizer/api.h:222`), while the solver ignores the same event (`domain.cpp:284`). `k_nested_forget`: a `kForgetUnits` callee in a `kPreserveUnits` caller. The solver clears the following execute, and the monitor leaves it undecided. This contradicts "both backends give the same verdict". Certain.
- **M4. The documentation of `CalleeHooks` is wrong.** `windows.hpp:41-48` says that the hooks of callees "are replaced". Both backends still apply `init` and `execute` of a covered callee. `k_preserved_init`: an init in a callee that "leaves the state of the execution units alone" makes the next execute a violation in both. Presentation, or a false alarm if the documentation is the intended meaning.
- **M5. The index of `DestSection` is ignored by the monitor** and used by the solver (`k_second_section`: the solver reports three violations, the monitor none). No attached hook uses an index other than 0. Presentation.
- **M6. Declared masks.** The solver refines a contract for each instantiation, and the monitor uses the declared mask. `exp_tile_init<true, 0x3F800000, InputClamping::None>` records all 32 replay slots, but its declared loads are LREG12 to LREG14 only (the solver prints the gap). A later user of another operation's replay cells is then found by the solver and missed by the monitor.
- **M7. `const volatile` tables.** `DescribeTableLoad` does not test `load.isVolatile()`. `k_volatile_table` is cleared from the initializer. Unsound only if the memory changes behind the program. Low.

## 4. Cost

- **C1. Work grows with the constants in the kernel.** `k_large_count`: `window_open(0, 100000)` and a loop that closes one item per iteration needs 100,006 transfers and about 0.3 s. `AtLeast` goes down by one per round, so the finite-height bound is up to $`2^{32}`$ rounds and gives no useful guarantee. A widening step (to unknown after a few rounds) would make it independent of the constant.

## 5. The repairs in `attach.py`

I found no repair that hides an error in a whole kernel. All conclusions here are from reading the hooks and the library.

- **Datacopy with broadcast.** The repair removes the MATH format check (`StateDiscard`) instead of redirecting it to SrcB, whose format MATH records as `Operand<Exu::Sfpu>::Format` (`llk_math_common_api.h`). A wrong SrcB format on MATH alone is no longer visible. UNPACK still checks its own copy, so an error in a compute API call, which configures both threads, is still reported. Lost coverage, low. Redirecting the check would keep it.
- **`reconfigure_geometry` and the Blackhole pack repair.** Both record a face height that the library programs only partly: `_llk_unpack_reconfig_tile_shape_srca_` asks for a new op init after a change of `face_r_dim`, and the Blackhole pack reconfiguration does not receive the face height at all. A missing init is still reported, because the snapshot taken by the old init differs. The report changes from `field` to `snapshot`. A policy that hides snapshot reports would therefore hide this error.
- **`choose_unpacker`** uses the condition of the library's own assertions. Correct. With `acc_to_dest` and no DEST reuse both unpackers read the operand and only A is checked, as in the published hook.
- **`AccumulateToDest`** is right: with `transpose_of_faces` the MOP ignores `acc_to_dest`. It is narrower than necessary (it also asks for `within_face_16x16_transpose`), which can only cause a false alarm. An execute with `acc_to_dest = true` after a transpose init, which would send the address to the wrong unpacker, is reported only after the repair.

## 6. Claims that are weaker than they look

1. **"0 missed reports on 912 executed contexts"** (`04-formal-foundations.md:115`, `README.md:20`).
   - The monitor reported only 10 distinct slots on WH and 12 on BH (`P-monitor-join.json`). All other contexts are silent on both sides and would agree with almost any solver. U1 to U6 existed while this number was produced.
   - `monitor_join.py` compares by kernel, thread, clause and slot, and takes the union over all sites and all variants of the kernel in the program. A site that the solver wrongly clears is not a miss if another site or variant reports the same slot. The recorded stacks end inside the monitor library, so the existing traces cannot be joined by source line.
   - The monitor counted 136 undecided events on WH and 700 on BH. The join ignores them, so differences such as M3 cannot show up.
   - 30 of 163 WH programs and 2 of 163 BH programs did not finish and are left out. 23 of the WH programs also fail without the monitor. The other 7 WH and 2 BH programs fail because the instrumented program is too large for the kernel config buffer, so the largest programs are missing.
2. **Agreement with the labels.** `cases/registers.py` says that its labels follow "from the derived contracts", and the solver uses the same contracts. Only the comparison with device output (`registers_join.py`) is independent evidence. The labels in `windows.py` and `lifecycle.py` are small mutations of one fixture by the author of the rules.
3. **`evaluate.py`** compares one word per thread. A thread labelled "violated" agrees if any site is violated for any reason, and "ok" agrees even if sites are undecided. It should compare clause and slot, and count undecided threads separately.
4. **`corpus_compare.py`** compares field names per program and thread, not sites, and leaves out programs with a non-zero exit code.
5. **The domain test** (`static_trace.cpp`) runs straight-line traces with an oracle that always answers unknown. It covers no symbols, loops, path facts, index splits or register contracts. U1 to U9 are all outside it. `solver_regressions.py` covers three kernels.
6. **Contracts are derived and checked by the same decoder.** `derive.py` uses `uvc --footprint`, and `RefineContracts` uses the same decoding. "No contract gaps" is not independent of the derivation.
7. **Shared rules.** U7 to U11 are wrong in both backends. Only device output, a register model or the LLK source can show them.

## 7. Tried and not broken

- **Random differential testing**, `r_fuzz.py`: loops, early exits, switches, masks, shifts, signed shifts, tables, narrow and 64-bit values, opaque calls, 1,500 inputs per kernel.

| Solver                      | Option | Kernels | Lines cleared | Lines reported by the monitor | Unsound |
| --------------------------- | ------ | ------- | ------------- | ----------------------------- | ------- |
| frozen, with U1 to U4 fixed | `-O2`  | 10,000  | 19,185        | 29,761                        | 0       |
| frozen                      | `-O2`  | 10,000  | 19,185        | 29,761                        | 0       |
| frozen                      | `-O1`  | 6,000   | 11,403        | 17,766                        | 0       |

**This is weak evidence.** The generator does not find U1 to U4 in the frozen solver either. It tests ordinary combinations, not the patterns that broke the solver.

- `SplitOnIndex` and `SmallMask` on symbols from facts (section 2), signed shifts and truncating casts between mask and index.
- Table loads: negative and out-of-range indices, element types below 32 bits, non-constant tables. An out-of-range index is undefined behaviour in the source, so I do not count it.
- The last-iteration rule: `k_last_iteration*` in `r_contracts.cpp`. Two claims, both confirmed by the monitor. No claim for loops with an early exit, a descending counter or an unknown bound.
- Joins of property states, parallel binding of phis, windows with an unknown index (all instances become unknown), recursion and indirect calls (treated as opaque), by reading.
- A race on `Region::covered`: contracts are compiled for MATH only (`MATH(LLK_CONTRACT(...))`), so there is none.
- `k_read_before_load` is cleared although the read is wrong, but the solver prints the `unordered` gap. This is the declared limitation. Contracts with `unordered`: `exp_tile`, `rand_tile`, `topk_local_sort` and `where_tile` on both architectures, plus `relu_max_tile` and `sdpa_tail` on BH.
- Not tested: Blackhole kernels through `r_kernels.py`, any simulator or card run, and the monitor on U10 and U11.
