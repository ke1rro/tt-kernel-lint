# Track A: audit of the LLK Sanitizer

Revisions, evidence labels, finding classes and notation are those of `00-shared-baseline.md`. Paths without a prefix are relative to `tt-metal/tt_metal/`. These abbreviations are used:

- `san/` is `tt-llk/tools/include/sanitizer/`.
- `wh-api/` is `hw/ckernels/wormhole_b0/metal/llk_api/`, `bh-api/` is `hw/ckernels/blackhole/metal/llk_api/`.
- `wh-lib/` is `tt-llk/tt_llk_wormhole_b0/llk_lib/`, `bh-lib/` is `tt-llk/tt_llk_blackhole/llk_lib/`.
- `wh-inc/` is `tt-llk/tt_llk_wormhole_b0/common/inc/`, `bh-inc/` is `tt-llk/tt_llk_blackhole/common/inc/`.
- `isa/` is `tt-isa-documentation/TensixTile/TensixCoprocessor/` in the repository root.

Artifacts are in `../results/`, their producers in `../results/A-tools/`. The `run_*.py` programs take `--metal`, `--sfpi`, `--work` and `--out`.

| Artifact                                                     | Producer                                                                         | Used in                                |
| ------------------------------------------------------------ | -------------------------------------------------------------------------------- | -------------------------------------- |
| `A-sanitizer-semantics.json`                                 | `run_san_semantics.py`, `san_semantics.cpp`                                      | sections 1, 2                          |
| `A-hook-inventory.json`                                      | `hook_inventory.py`                                                              | section 4                              |
| `A-unsupported.json`                                         | `run_unsupported.py`                                                             | section 5                              |
| `A-hook-experiments.json`, `A-hook-experiments-summary.json` | `run_hook_experiments.py` with `read_guards.py`, `summarize_hook_experiments.py` | sections 6.1, 6.2, 6.4 to 6.8          |
| `A-api-kernels.json`                                         | `run_api_kernels.py`                                                             | section 6.3                            |
| `A-exponent-section.json`                                    | `run_exponent_section.py`                                                        | sections 6.3, 6.9                      |
| `A-shared-config.json`                                       | `run_shared_config.py`                                                           | section 6.9, `A-hardware-semantics.md` |

## 1. How it runs

| Aspect        | What the source does                                                                                                                                                                                  | Evidence                                                                                                                                                                                |
| ------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Activation    | `TT_METAL_LLK_SANITIZER` makes the JIT add `-DLLK_SAN_ENABLE`. It also needs a report carrier, `ENABLE_LLK_ASSERT` or `DEBUG_PRINT_ENABLED`, otherwise compilation stops with `#error`                | [S] `llrt/rtoptions.cpp:1845`, `jit_build/build.cpp:496-510`, `san/settings.h:68-71`                                                                                                    |
| Where it runs | Entirely on the device, inside the kernel's own TRISC code. The host only chooses compile flags. There is no host-side analysis                                                                       | [S] `jit_build/build.cpp:491-510`, `san/api.h:63-91`                                                                                                                                    |
| Expansion     | `SAN_HOOK(x)` is a block containing `x`. When disabled it is `((void)0)`, so its arguments are not even type-checked                                                                                  | [S] `san/api.h:165-181`                                                                                                                                                                 |
| State storage | One `State` object in L1 at `MEM_LLK_DEBUG_BASE`, at most 1024 bytes. It holds one record for each execution unit: Unpack, Fpu, Sfpu, Pack                                                            | [S] `hw/firmware/src/tt-1xx/trisck.cc:34-44`, `san/operation.h:646-652`, `hw/inc/internal/tt-1xx/wormhole/dev_mem_map.h:82,96`, `hw/inc/internal/tt-1xx/blackhole/dev_mem_map.h:90,117` |
| Sharing       | TRISC0 writes only Unpack, TRISC1 only Fpu and Sfpu, TRISC2 only Pack. No thread reads another thread's record, so no cross-thread property can be expressed                                          | [S] `san/types.h:637-655`                                                                                                                                                               |
| Lifetime      | `thread_init()` runs after the go message, before each kernel. It rebuilds the records of the thread's units. Hardware configuration survives between kernels, the monitor's knowledge of it does not | [S] `hw/firmware/src/tt-1xx/trisck.cc:88-89`, `san/impl.h:505-511`                                                                                                                      |
| Exclusivity   | It cannot be combined with the checkpoint tool, because both use the same L1 region                                                                                                                   | [S] `jit_build/build.cpp:493-494`, `hw/inc/api/debug/checkpoint.h:17-19`                                                                                                                |

### 1.1 State and transitions

For each unit the record holds: the configured operand `operand`, one seated operation with a `status`, a `hoistable` flag, a `snapshot` of operand fields, the operation's own fields `specific`, and source locations ([S] `san/types.h:755-775`). Every field has a `known` bit ([S] `san/types.h:516-517`), which corresponds to $V_f = T_f \\uplus {?}$ in the baseline notation.

| Hook                       | Effect on the record                                                                                                                                                | Checks                                                                                                                                                            | Evidence                                           |
| -------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------- |
| `configure`, `reconfigure` | Write the stated operand fields. The two are identical except for a type tag                                                                                        | none                                                                                                                                                              | [S] `san/impl.h:422-435, 514-545`                  |
| `init<Op>`                 | Replace the seated operation, clear all its fields and the snapshot, set `Initialized`, store operation fields in the record and operand fields **in the snapshot** | none, in particular no comparison with `operand`                                                                                                                  | [S] `san/impl.h:194-203, 437-455, 564-568`         |
| `execute<Op>`              | Set `Executed`                                                                                                                                                      | `Op` is the seated operation; stated operation fields equal the record; stated operand fields equal `operand`; every field known in the snapshot equals `operand` | [S] `san/impl.h:587-603`                           |
| `uninit<Op>`               | Set `Uninitialized`. **The operation stays seated**                                                                                                                 | same three as `execute`                                                                                                                                           | [S] `san/impl.h:622-638`                           |
| `StateDiscard`             | nothing                                                                                                                                                             | none                                                                                                                                                              | [S] `san/impl.h:417-419, 468-470`                  |
| silent zone                | Suppresses reports. State updates still happen                                                                                                                      |                                                                                                                                                                   | [S] `san/impl.h:484, 493, 598`, `san/output.h:237` |

Operation identity is the C++ type alone: `std::get_if` on the variant ([S] `san/impl.h:213-217`). There is one slot per unit.

### 1.2 Unknown values

- A stated field that was never recorded compares as **not equal** ([S] `san/types.h:564-573`) and is reported at ERROR as `UNKNOWN (value never recorded?)`. The sanitizer therefore reports *unknown* as *violated*.
- A field that the `execute` hook does not state is not compared at all. The sanitizer therefore treats a missing statement as *ok*.
- A snapshot field that `init` did not state is skipped ([S] `san/types.h:603-606`).

The baseline requires three verdicts. The sanitizer has two, and it maps unknown to each of them depending on which hook left the gap.

### 1.3 Report levels

`PEDANTIC`, `WARN`, `ERROR`, `INFO`, `FAULT` and `INTERNAL` exist as settings ([S] `san/settings.h:73-99`). Every kernel-facing check passes `Trigger::ERROR` ([S] `san/impl.h:486, 495, 591, 600, 626, 635`). `fault_assert` covers internal invariants and is off by default ([S] `san/output.h:328`, `san/settings.h:89-91`). No check is attached to `PEDANTIC`, `WARN`, `INFO` or `INTERNAL`, so setting those environment variables changes nothing.

With the assert carrier the first report stops the core. With only the print carrier the kernel continues ([S] `san/settings.h:7-10`).

## 2. Host tests of the monitor's semantics

`run_san_semantics.py` compiles `san_semantics.cpp` against the unmodified vendored headers with Clang 20, once with the print carrier and once with the assert carrier. Each case ran in both builds and the two agreed on every case [E-host]. "Contract reading" is what the documented lifecycle would give. It is my reading, not a statement by the sanitizer.

| Case                                                                                                          | Contract reading | Sanitizer             | Assessment                                                                                                |
| ------------------------------------------------------------------------------------------------------------- | ---------------- | --------------------- | --------------------------------------------------------------------------------------------------------- |
| `control_execute_without_init`, `control_operation_mismatch`, `control_field_mismatch`                        | violated         | report                | works                                                                                                     |
| `valid_lifecycle`                                                                                             | ok               | silent                | works                                                                                                     |
| `execute_after_uninit`, `execute_after_execute_and_uninit`                                                    | violated         | **silent**            | false negative, suspicion (a) confirmed                                                                   |
| `double_uninit`                                                                                               | violated         | **silent**            | false negative                                                                                            |
| `missing_uninit_of_nonhoistable_before_other_init`, `..._at_kernel_end`                                       | violated         | **silent**            | false negative, suspicion (b) confirmed                                                                   |
| `init_operand_differs_from_configured_no_execute`                                                             | ok               | silent                | the mismatch is only seen at the next `execute` or `uninit`                                               |
| `init_operand_differs_from_configured_then_execute`, `reconfigure_after_init_before_execute`                  | violated         | report                | works                                                                                                     |
| `reconfigure_away_and_back`                                                                                   | ok               | silent                | works, only the value at `execute` matters                                                                |
| `execute_with_field_never_given_to_init`, `execute_operand_never_configured`, `init_operand_never_configured` | unknown          | **report at ERROR**   | unknown reported as violated                                                                              |
| `init_field_not_restated_by_execute`                                                                          | unknown          | **silent**            | unknown treated as ok                                                                                     |
| `silent_init_still_replaces_seated_operation`, `silent_reconfigure_still_updates_operand`                     | violated         | report after the zone | silence hides reports, not effects                                                                        |
| `thread_init_forgets_configured_state`, `thread_init_forgets_seated_operation`                                | unknown          | **report at ERROR**   | a kernel that relies on state left by an earlier kernel is rejected, although the hardware still holds it |
| `fpu_drift_from_srcb_format_invisible`                                                                        | unknown          | **silent**            | see section 3.1                                                                                           |

Suspicion (c) is confirmed for both fields:

- `hoistable` is written once at `san/impl.h:199` and never read. `previous` is declared at `san/types.h:771` and never written or read. These are the only occurrences in the directory [S].
- `status` is read only to fill in a report's text, `san/output.h:254` [S]. No verdict depends on it.

Consequence for parity: the lifecycle rules "no execute after uninit" and "a non-hoistable operation must be uninitialized before the next init" are **declared by the sanitizer's data model but not implemented**. A replacement that implements them is stricter than the sanitizer, so agreement with the sanitizer cannot be used as the test oracle for them.

## 3. What the implemented checks protect

The sanitizer implements four kinds of comparison. The class of property is a property of the field, not of the comparison.

| Check                                             | Underlying property                                                                            | Class                                                                                                    | Evidence and limits                                                                                                                                                                                                                                                                            |
| ------------------------------------------------- | ---------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| C1 seated operation equals `Op`                   | The unit's MOP, address modifiers and strides were programmed for `Op` by the most recent init | physical invariant, approximated by API order                                                            | The MOP configuration is one set of registers per thread, overwritten by every init ([S] `tt-llk/tt_llk_wormhole_b0/common/inc/ckernel_template.h:327, 362`). The type match is coarser than the property: two inits of the same `Op` with different unstated parameters are indistinguishable |
| C2 operation fields equal                         | The call's parameters select the same instruction stream that init programmed                  | physical invariant for fields that init programs, sanitizer policy for fields it does not                | decided field by field in section 6                                                                                                                                                                                                                                                            |
| C3 operand fields equal the configured operand    | THCON and packer format and geometry registers describe the buffer being read or written       | numerical correctness                                                                                    | The same property is checked against the real registers by `are_unpackers_AB_configured_correctly` and `are_packers_configured_correctly` inside `LLK_ASSERT_BLOCK` ([S] `bh-api/llk_unpack_AB_api.h:55-63`, `bh-api/llk_pack_tile_api.h:89`)                                                  |
| C4 snapshot is a subset of the configured operand | Nothing changed the operand between init and execute that init's programming depends on        | numerical correctness when init derives strides or MOP length from the field, sanitizer policy otherwise | The BH pack init states this reasoning explicitly and discards the format for that reason ([S] `bh-api/llk_pack_tile_api.h:46-50`)                                                                                                                                                             |

There is no check for: destination register ownership and capacity, semaphores, circular buffer state, any SFPU state, relu, L1 accumulation, the reduce mask, or stochastic rounding. No synchronisation or progress property is covered.

### 3.1 MATH records the SrcB format under the SFPU operand and never checks it

Confirmed, on both architectures. Class: *incomplete*.

The placement has a physical reason: with `MOD0_FMT_SRCB`, `SFPLOAD` interprets 16-bit `Dst` data by the SrcB format ([I] `isa/SFPLOAD.md:92-106`; [S] `wh-lib/llk_math_common.h:29-30`). The defect is that nothing checks it, and that the FPU, which also reads the field on WH, has no slot for it.

- `Operand<Exu::Fpu>` has one field, `Format` ([S] `san/operation.h:79-92`). There is no slot for a second source.
- The three MATH hooks store the SrcB format under `Operand<Exu::Sfpu>::Format`: WH `wh-api/llk_math_common_api.h:32, 81, 93` and BH `bh-api/llk_math_common_api.h:32, 82, 94` [S].
- These six lines are the **only** uses of `Operand<Exu::Sfpu>` in any production header of the repository [S]. All six are `configure` or `reconfigure`, which perform no check (section 1.1). No `init`, `execute` or `uninit` hook states the field, so it never enters a snapshot either. The inventory lists every hook field, so this is exhaustive rather than sampled.
- It could not be otherwise today: an operand field may only be stated by an operation of the same unit ([S] `san/impl.h:122, 558, 583`, defect `NotOwnOperandParams`), and `SfpuOperations` is an empty list ([S] `san/operation.h:618`).
- The host case `fpu_drift_from_srcb_format_invisible` changes the field between init and execute and gets no report [E-host].

The effect is larger than one field. `OperationFpuEltwiseBinary` and `OperationFpuReduce` state **no** format at all, for either source, on either architecture ([S] `bh-api/llk_math_binary_api.h:30-38, 111-117, 148-157`, `bh-api/llk_math_reduce_api.h:25-33, 49-57, 68-74`; WH hooks in the inventory have the same fields). Only matmul init and datacopy state the SrcA format. So for eltwise binary and reduce, a missing or wrong MATH-side reconfiguration of SrcA or SrcB is invisible to the MATH hooks. The UNPACK thread checks its own copy of the formats, so the case that escapes both threads is one in which UNPACK is reconfigured correctly and MATH is not. Section 6.2 shows when this matters: on WH if the two formats belong to different classes of the matrix unit, on BH only if one of them is an 8-bit or 32-bit integer.

## 4. Hook inventory

`hook_inventory.py` parses every header that contains `SAN_HOOK` and lists every hook with its fields and discarded parameters. The complete list is `../results/A-hook-inventory.json` [S].

| Scope                                                                | Total | unsupported | init | execute | uninit | configure | reconfigure | fields stated | parameters discarded |
| -------------------------------------------------------------------- | ----- | ----------- | ---- | ------- | ------ | --------- | ----------- | ------------- | -------------------- |
| Wormhole LLK API                                                     | 169   | 116         | 17   | 19      | 8      | 3         | 6           | 259           | 68                   |
| Blackhole LLK API                                                    | 321   | 280         | 11   | 16      | 5      | 3         | 6           | 214           | 63                   |
| Compute API, both architectures (`hw/inc/api/compute/experimental/`) | 23    | 22          | 0    | 0       | 0      | 1         | 0           | 7             | 1                    |
| Firmware `thread_init` (`hw/firmware/src/tt-1xx/trisck.cc:89`)       | 1     |             |      |         |        |           |             |               |                      |

This agrees with the earlier counts of 169/116 and 321/280 in `claude-research/05` and `/09`. Those counts leave out the last two rows, 24 hooks. One of them is a real check input: `configure` in `hw/inc/api/compute/experimental/custom_pack_untilize.h:28`.

Supported and unsupported hooks by family:

| Family                    | WH init/exec/uninit | WH config | WH unsupported | BH init/exec/uninit | BH config | BH unsupported |
| ------------------------- | ------------------- | --------- | -------------- | ------------------- | --------- | -------------- |
| Common configuration      |                     | 1 + 3     | 6              |                     | 1 + 3     | 7              |
| Unary unpack and datacopy | 3/5/2               |           | 2              | 3/5/2               |           | 22             |
| Eltwise binary            | 1/2/0               |           | 2              | 1/2/0               |           | 13             |
| Matmul                    | 2/3/0               |           | 3              | 2/3/0               |           | 29             |
| Reduce                    | 2/3/1               |           | 23             | 2/3/1               |           | 31             |
| Tilize and untilize       | 7/5/5               |           | 11             | 2/2/2               |           | 45             |
| Pack                      | 2/1/0               | 2 + 3     | 11             | 1/1/0               | 2 + 3     | 20             |
| Transpose of DST          |                     |           | 2              |                     |           | 2              |
| SFPU                      |                     |           | 56             |                     |           | 111            |

"Config" is configure + reconfigure. WH supports three operations that BH does not: fast tilize on UNPACK, MATH and PACK. `OperationPack` has four init hooks on WH because the init and the fast-tilize teardown each state different fields in different branches.

### 4.1 Functions that touch hardware and have no hook at all

These calls neither check, nor update the record, nor stop the build. 17 on Wormhole, 20 on Blackhole [S].

| Function                                                                                                                     | State it changes                                                  | WH                                                                                                                          | BH                                                                                                                          |
| ---------------------------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------- |
| `llk_math_wait_for_dest_available`, `llk_math_dest_section_done`, `llk_math_pack_sync_init`                                  | MATH_PACK semaphore, DST section offset                           | `wh-api/llk_math_common_api.h:54, 60, 65`                                                                                   | `bh-api/llk_math_common_api.h:55, 61, 66`                                                                                   |
| `llk_packer_wait_for_math_done`, `llk_pack_dest_section_done`, `llk_init_packer_dest_offset_registers`, `llk_pack_dest_init` | the same semaphore from the PACK side, DST offset GPRs, DST clear | `wh-api/llk_pack_common_api.h:129, 137, 151, 169`                                                                           | `bh-api/llk_pack_common_api.h:113, 121, 133, 149`                                                                           |
| `llk_pack_reconfig_l1_acc`                                                                                                   | packer L1 accumulation mode                                       | `wh-api/llk_pack_common_api.h:251`                                                                                          | `bh-api/llk_pack_common_api.h:226`                                                                                          |
| `llk_pack_reduce_mask_config`, `_clear` (BH also `_config_impl`)                                                             | packer edge masks                                                 | `wh-api/llk_pack_reduce_api.h:16, 22`                                                                                       | `bh-api/llk_pack_reduce_api.h:15, 22, 28`                                                                                   |
| `llk_unpack_AB_matmul_set_in1_column_stride`                                                                                 | the `TILE_SIZE_A` GPR, used as the matmul address step            | `wh-api/llk_unpack_AB_matmul_api.h:15`                                                                                      | `bh-api/llk_unpack_AB_matmul_api.h:72`                                                                                      |
| `llk_math_sub_bcast_cols_compensated[_init]`                                                                                 | full MATH operation                                               | `wh-api/experimental/llk_math_eltwise_binary_custom_api.h:46, 60`                                                           | same file on BH, `:62, 71`                                                                                                  |
| `llk_unpack_AB_sdpa_custom_mm_reuse_dest_srcb_init`, `llk_unpack_triangle_solve_wait_l_released`                             | full UNPACK init; a semaphore                                     |                                                                                                                             | `bh-api/experimental/llk_unpack_AB_sdpa_custom_mm_reuse_dest_srcb_api.h:23`, `bh-api/llk_sfpu/llk_triangle_solve_sync.h:44` |
| `llk_push_to_brisc`, `llk_push_tiles`, `llk_push_blocks`, `llk_pop_tiles`                                                    | circular buffer counters                                          | `hw/ckernels/wormhole_b0/metal/llk_io/llk_io_pack.h:47, 74, 102`, `hw/ckernels/wormhole_b0/metal/llk_io/llk_io_unpack.h:89` | same files on BH, `:48, 75, 103` and `:38`                                                                                  |

An unhooked init is worse than an unsupported one. `llk_math_sub_bcast_cols_compensated_init` reprograms MATH while the sanitizer still believes that the previous operation is seated.

Limit of the list: it covers functions named `llk_*` in the LLK API directories. Compute API code that calls the library layer (`_llk_*_`) or writes registers directly is not in it.

## 5. Unsupported hooks

`unsupported()` calls a function declared with `[[gnu::error]]` ([S] `san/api.h:99-106`). GCC reports an error when a call to it survives optimisation. `run_unsupported.py` builds 22 small Compute API kernels three ways (plain, with the sanitizer and LTO, with the sanitizer and no LTO) for each thread and architecture, using the unmodified `trisck.cc` and SFPI 7.90.0. Results: `../results/A-unsupported.json` [E-host].

**When it fires.** The JIT compiles with `-flto=1` ([S] `jit_build/build.cpp:301-306`), so the error appears at **link** time, from the LTO wrapper. Without LTO it appears at compile time. It depends only on whether the call can be reached after optimisation:

| Kernel content                                                                     | Result with the sanitizer              |
| ---------------------------------------------------------------------------------- | -------------------------------------- |
| Unsupported call in the kernel                                                     | does not build                         |
| Unsupported call behind a run-time branch that is never taken                      | does not build                         |
| Unsupported call in `if constexpr (false)` or in a branch folded away by constants | builds                                 |
| `transpose_init` and `transpose_tile` with a constant 16-bit circular buffer       | builds, the 32-bit path is folded away |
| the same calls with a circular buffer index known only at run time                 | does not build (UNPACK and MATH)       |

The last two rows mean that whether a kernel can be built depends on what the optimiser can prove about an argument, not on what the kernel does.

**What it means for a kernel.** One reachable unsupported call makes the whole kernel unbuildable. There is no partial checking.

| Operation                                                    | WH                                               | BH                             |
| ------------------------------------------------------------ | ------------------------------------------------ | ------------------------------ |
| copy, eltwise binary, broadcast rows, matmul, reduce, tilize | builds                                           | builds                         |
| fast tilize                                                  | builds                                           | fails on UNPACK, MATH and PACK |
| `pack_untilize_init` with default arguments                  | builds                                           | **fails on MATH**              |
| `untilize`                                                   | fails on UNPACK                                  | fails on UNPACK                |
| `exp`, `relu`, SFPU binary add, typecast                     | fails on MATH                                    | fails on MATH                  |
| `llk_pack_relu_config`                                       | fails on PACK                                    | fails on PACK                  |
| L1 accumulation, DST section calls, format reconfiguration   | builds; the first two have no hook (section 4.1) | same                           |

- **Any kernel with an SFPU operation cannot be built with the sanitizer.** SFPU is the largest group of unsupported hooks, 56 on WH and 111 on BH (section 4).
- The BH `pack_untilize_init` failure is a gap in the hooks. `OperationPackUntilize` is modelled on BH, but the default template argument `configure_remap = true` calls `llk_math_reconfig_remap`, whose hook is `unsupported()` ([S] `hw/inc/api/compute/pack_untilize.h:34-39, 133`, `bh-api/llk_math_common_api.h:50-53`). The PACK model can only be used through `pack_untilize_init_skip_remap` or `configure_remap = false`.
- **The message does not name the operation.** GCC prints `In function 'void llk::san::unsupported()'` and the text `this LLK operation is not modelled by the sanitizer`, with no kernel line and no LLK function name.

Consequence for a replacement: "not modelled" has to be a reported verdict with a location, not a build failure. In the baseline vocabulary it is `unsupported`, and it must not hide verdicts for the rest of the kernel.

## 6. Do the hooks state what the hardware needs?

### 6.1 Method

`run_hook_experiments.py` answers this field by field. It compiles the unmodified LLK API and library headers with SFPI 7.90.0 and the real sanitizer, interprets the RISC-V code on the host, expands MOP and replay, and records the configuration and the Tensix instructions that each phase issues. Results: `../results/A-hook-experiments.json`, condensed in `A-hook-experiments-summary.json` [E-host].

For one parameter with old value *b* and new value *a*, and phases configure, init, execute:

| Kernel              | Phases         | Meaning                                                 |
| ------------------- | -------------- | ------------------------------------------------------- |
| consistent          | C(a) I(a) X(a) | reference                                               |
| stale init          | C(a) I(b) X(a) | the init belongs to the old value                       |
| stale configuration | C(b) I(a) X(a) | the reconfiguration is missing. Operand parameters only |

A difference from the reference counts only if the instructions issued by execute can **observe** it. `read_guards.py` contains the rules and the ISA page for each. A register field that no rule covers counts as observable.

| Verdict  | Observable difference | Report |
| -------- | --------------------- | ------ |
| detected | yes                   | yes    |
| missed   | yes                   | no     |
| spurious | no                    | yes    |
| ok       | no                    | no     |

23 operation variants, 222 parameter changes per architecture. No consistent base kernel gave a report, and no instruction was outside the interpreter's model.

| Arch | Scenario            | Monitor    | detected | missed | spurious | ok  |
| ---- | ------------------- | ---------- | -------- | ------ | -------- | --- |
| WH   | stale init          | sanitizer  | 94       | 22     | 60       | 46  |
| WH   | stale init          | LLK_ASSERT | 13       | 103    | 17       | 89  |
| WH   | stale configuration | sanitizer  | 50       | 15     | 28       | 62  |
| WH   | stale configuration | LLK_ASSERT | 30       | 35     | 3        | 87  |
| BH   | stale init          | sanitizer  | 93       | 24     | 60       | 45  |
| BH   | stale init          | LLK_ASSERT | 16       | 101    | 15       | 90  |
| BH   | stale configuration | sanitizer  | 47       | 9      | 31       | 68  |
| BH   | stale configuration | LLK_ASSERT | 30       | 26     | 4        | 95  |

These are counts over chosen test values, not rates over real kernels. "Spurious" and "ok" hold for the tested pair of values only.

### 6.2 Missed

**Group A: the execute call names the operand, and the monitor could compare it.** These are defects of the hooks.

| Operation                                                                                                   | Stale state that execute reads                                            | Cause in the hooks                                                                                                                                                                 | Arch |
| ----------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ---- |
| MATH eltwise binary and reduce, configuration of SrcA or SrcB from another format class (BF16 against FP16) | `ALU_FORMAT_SPEC_REG0_SrcA`, `REG1_SrcB`                                  | no format stated by the operation (section 3.1)                                                                                                                                    | WH   |
| MATH matmul, the same for SrcB                                                                              | `REG1_SrcB`                                                               | no slot for a second source. The execute call does not name the operands either, so the hook would have to rely on the record                                                      | WH   |
| MATH eltwise binary, configuration without the 8-bit integer mode                                           | `ALU_ACC_CTRL_INT8_math_enabled`                                          | the same                                                                                                                                                                           | both |
| UNPACK reduce, configuration for another face height                                                        | `Tile_x_dim` (SrcA), `XDim` (SrcB)                                        | execute states formats only. Face height and count are compared with the **init record**, never with the configured operand ([S] `wh-api/llk_unpack_AB_reduce_api.h:20-24, 53-63`) | both |
| UNPACK reduce with BFP8 input, configuration for another face count                                         | tile descriptor `ZDim`                                                    | the same                                                                                                                                                                           | both |
| UNPACK matmul, configuration for another page size                                                          | GPR `TILE_SIZE_A`                                                         | `tile_size` is discarded by the configure and reconfigure hooks, although matmul uses it as its address step                                                                       | both |
| PACK, init made for the old format **after** the configuration for the new one                              | BH: `Ystride`, `Zstride`, `Wstride`. WH: `L1_Dest_addr` of packers 1 to 3 | the format is discarded on purpose, see below                                                                                                                                      | both |

The pack case contradicts a comment in the hook. It says that a format change between init and execute is legal because the reconfiguration derives these registers again ([S] `wh-api/llk_pack_tile_api.h:44-46`, `bh-api/llk_pack_tile_api.h:46-50`). That is right for the order init, reconfigure, execute, and the experiment confirms it. In the order reconfigure, init with the old buffer, execute, the init overwrites the new strides ([S] `bh-lib/llk_pack.h:405-408`) and nothing is reported. `LLK_ASSERT` does report this case, because `are_packers_configured_correctly` compares the registers with the operand of the init.

**Group B: the execute call does not say what it expects.** The init parameter changes the program, and the execute function has no argument for it. No monitor can decide from the call alone whether the seated value is intended.

| Init parameter                                             | What differs                                | Recorded?                                                                                                      | Arch |
| ---------------------------------------------------------- | ------------------------------------------- | -------------------------------------------------------------------------------------------------------------- | ---- |
| UNPACK unary: transpose of faces, transpose within a face  | issued instructions, `Haloize_mode`         | discarded ([S] `wh-api/llk_unpack_A_api.h:55-56`, `bh-api/llk_unpack_A_api.h:51-52`)                           | both |
| UNPACK binary and matmul: `transpose`                      | the same                                    | recorded by init, never restated ([S] `wh-api/llk_unpack_AB_api.h:33`, `wh-api/llk_unpack_AB_matmul_api.h:54`) | both |
| MATH matmul: tile dimensions of both operands, `transpose` | issued instructions, five address modifiers | discarded ([S] `wh-api/llk_math_matmul_api.h:38-43`, `bh-api/llk_math_matmul_api.h:57-62`)                     | both |
| MATH binary: `acc_to_dest`                                 | issued instructions                         | recorded, never restated ([S] `wh-api/llk_math_binary_api.h:46`, `bh-api/llk_math_binary_api.h:33`)            | both |
| MATH binary, overload without operands: face geometry      | issued instructions                         | recorded, not restated by this overload                                                                        | both |
| MATH datacopy: `is_int_fpu_en`                             | issued instructions                         | not mentioned by the hook ([S] `wh-api/llk_math_unary_datacopy_api.h:65`)                                      | both |
| PACK: `zero_output`                                        | issued instructions                         | not mentioned ([S] `wh-api/llk_pack_tile_api.h:27, 64`)                                                        | both |
| PACK: `num_tiles`                                          | issued instructions, `OUTPUT_ADDR_OFFSET`   | recorded, never restated                                                                                       | both |
| UNPACK tilize: `BlockCtDim`                                | `Shift_amount`                              | recorded, never restated ([S] `bh-api/llk_unpack_tilize_api.h:27`)                                             | BH   |

Two remarks on group B:

- A forgotten `matmul_init` for new tile dimensions is still caught at the Compute API level, because the UNPACK hooks of the same call report the geometry on their thread. The MATH gap matters if only MATH is wrong.
- The remedy is not a stricter comparison. A contract can record the init with its parameters and offer the value to the reader of a diagnostic, or the Compute API call can state its expectation. A checker that reports every such case would reject correct code.

### 6.3 Correct kernels that are reported

`run_api_kernels.py` runs 15 kernel shapes written with the documented Compute API, on all threads (126 thread-kernels per architecture). Results: `../results/A-api-kernels.json` [E-host]. Patterns 1 to 3 give an ERROR report on both architectures. Pattern 4 is BH only and comes from a separate run. Class: *monitor mismatch*. With the assert carrier each of them stops the core.

Eight thread-kernels per architecture are reported. One of them, `unary_bcast_col_other_srcb` with a one-face operand, uses a shape that the library does not support ([S] `wh-lib/llk_unpack_A.h:287`, `bh-lib/llk_unpack_A.h:310`) and is not counted as a false positive.

1. **`reconfig_full_operand` to another tile geometry, then the correct init.** UNPACK reports `NumFacesA`, `NumFacesB` and the snapshot.
   - The single-operand reconfigure hooks discard the geometry ([S] `wh-api/llk_unpack_common_api.h:142-147, 172-177`, the same lines on BH), but with `FACE_ROW_MAJOR` the library programs it ([S] `wh-lib/llk_unpack_common.h:132-153`). The recorded operand keeps the old geometry.
   - In all 56 such cases per architecture (section 6.4) **every register is identical** to that of a freshly configured kernel. No read-guard is involved in this conclusion.
   - This is the documented call for this purpose ([S] `hw/inc/api/compute/reconfig_data_format.h`, "Use when the new operand's tile or face shape differs"). 35 files under `ttnn/`, `models/` and `tests/` use it.
   - The two-operand overload selects the same path by itself when the geometry of the two buffers differs ([S] `wh-api/llk_unpack_common_api.h:195-211`).
2. **`unary_bcast` with the operand on unpacker B.** If SrcA and SrcB have different formats, UNPACK reports `InputFormatA`, `OutputFormatA` and the snapshot, MATH reports `Format` and the snapshot.
   - A broadcast without `acc_to_dest` reads the operand through unpacker B ([S] `wh-lib/llk_unpack_A.h:40-43`). The hooks always record it as A.
   - `LLK_ASSERT` has the rule right. Its helper `_llk_unpack_A_asserts_check_unpacker_B_` selects the unpacker ([S] `wh-lib/llk_unpack_A.h:46-66`), and it is silent. Two mechanisms of the vendor disagree here, and the sanitizer is the wrong one.
   - A production kernel relies on the pattern and says so in a comment ([S] `ttnn/cpp/ttnn/operations/experimental/minimal_matmul/device/kernels/compute.cpp:222-229`). That kernel also uses an SFPU operation, so today it does not even build with the sanitizer.
3. **`transpose_init` and `transpose_tile` with a 16-bit format.** UNPACK reports `AccumulateToDest`: init passes `true`, execute passes `false` ([S] `hw/inc/api/compute/transpose.h:63-70, 122`).
   - The library documents this pairing as intended ([S] `wh-lib/llk_unpack_A.h:48-52`: "its paired per-tile unpack uses acc_to_dest = false").
   - 55 kernel files call `transpose_tile` [S].
4. **BH only: `pack_reconfig_data_format<true>` to an output with another face height.** PACK reports `FaceHeight` and the snapshot ([E-host] `../results/A-exponent-section.json`).
   - The BH hook does not state the face height ([S] `bh-api/llk_pack_common_api.h:172-179`), while the WH hook does ([S] `wh-api/llk_pack_common_api.h:195-203`). The record keeps the old value.
   - The `true` argument adds the pack init ([S] `hw/inc/api/compute/reconfig_data_format.h:472-484`), so this is the documented way to change the tile shape. With 16-bit output nothing the packer reads differs from a fresh kernel.

Consequence: agreement with the sanitizer on these patterns must be a **failure** in the test suite of a replacement.

### 6.4 Reconfiguration

452 rows per architecture: configure and init for the old operand, reconfigure to the new one, then execute, with and without a new init. With a new init the kernel is correct as far as the reconfiguration covers what changed:

| Reconfiguration, then a new init                      | Reports    | Registers equal to a fresh kernel | Difference not read | Difference read (true) | Missed |
| ----------------------------------------------------- | ---------- | --------------------------------- | ------------------- | ---------------------- | ------ |
| UNPACK, `FACE_ROW_MAJOR`                              | 22         | **22**                            |                     |                        |        |
| UNPACK, two operands, SrcA                            | 22         | **22**                            |                     |                        | 1      |
| UNPACK, two operands, SrcB                            | 12         | **12**                            |                     |                        |        |
| UNPACK, format only (`IGNORE`) with a geometry change | 22         |                                   | 13                  | 9                      | 3      |
| MATH, SrcA or SrcB                                    | 0          |                                   |                     |                        |        |
| PACK, one operand                                     | WH 0, BH 3 |                                   | BH 2                | BH 1                   | BH 1   |
| PACK, two operands                                    | 12         |                                   | WH 7, BH 8          | WH 5, BH 4             | 0      |

- **Format-only reconfiguration with a geometry change is misuse** of an API that documents "tile/face geometry unchanged". The 13 cases without effect have 16-bit input, where the stale `ZDim` is not read. The 9 true ones have a stale `Tile_x_dim`, or a stale `ZDim` with BFP8 input. The 3 missed ones are reduce, as in section 6.2.
- **The two-operand pack overload compares output formats only** ([S] `wh-api/llk_pack_common_api.h:225-234`). It skips the reconfiguration if only the geometry or the register-side format changes. The true reports are a stale `Exp_section_size` with BFP8 output, a stale `In_data_format` with equal output format, and on WH stale packer addresses in untilize. The rest is 16-bit output.
- **BH, one operand, BFP8 output:** the library itself is inconsistent here, see section 6.9. After the reconfiguration `Exp_section_size` differs from a fresh kernel for both short tiles tested. The sanitizer reports one of them, for an unrelated reason (the face height it was not told about), and misses the other.
- **The missed two-operand case** is a buffer with equal format and geometry and another page size. The overload then skips the reconfiguration and matmul steps by the old page size.

### 6.5 Reported although nothing the operation reads differs

These reports are not wrong as policy: the kernel skipped a call that the API asks for. They have no effect on the hardware for the tested values. Class: *API policy*.

| Report                                                                  | Where                                               | Why there is no effect                                                                                     |
| ----------------------------------------------------------------------- | --------------------------------------------------- | ---------------------------------------------------------------------------------------------------------- |
| snapshot, after a **format** change                                     | UNPACK unary, binary, matmul; MATH matmul, datacopy | no init of these operations uses the format. The registers were already reconfigured                       |
| snapshot, operand B geometry                                            | UNPACK binary                                       | the program is built from operand A                                                                        |
| `Format` within one class, for example BF16 against BFP8                | MATH datacopy, matmul                               | the matrix unit treats them alike                                                                          |
| `Format` across classes                                                 | the same on BH                                      | BH infers the format from the source bank and does not program it ([S] `bh-lib/llk_math_common.h:173-181`) |
| `NumFaces` with 16-bit data                                             | UNPACK and PACK, stale configuration                | programs only `ZDim` and `Exp_section_size`, which are read for BFP and 8-bit data                         |
| `CtDim`, `RtDim`, `KtDim`                                               | matmul, for example `ct` 2 to 4                     | execute takes them as arguments. Other values do change the program                                        |
| `PoolType`, `NumFacesRDim`, `NumFacesCDim`, `ReduceDim`, `MathFidelity` | reduce, for some values                             | execute takes them as arguments. With high fidelity and another dimension they do matter                   |
| `BinaryReuseDest`, `UnpackToDest`                                       | UNPACK unary, without broadcast and accumulation    | both values give the same program                                                                          |

`CtDim` and the reduce fields show why a per-field answer "programmed or not" does not exist. The effect depends on the values of other parameters. A contract needs either the conservative rule or a condition.

### 6.6 State left for the next operation

84 pairs per architecture run one operation after another without a new hardware configuration, with and without `uninit`, and compare with a kernel that runs only the second one.

- **Only tilize leaves configuration that a following unpack reads:** `Tileize_mode`, `Shift_amount` and `Tile_x_dim`, on BH also the descriptor's `XDim`. Its uninit clears all of them on both architectures. `Hoistable::No` for `OperationUnpackTilize` ([S] `san/operation.h`) is right, and no check uses it (section 2).
- Everything else is state that each execute or init sets again: base addresses, unpacker context parity, ADC counters, the output address and the MATH section offset.
- `_llk_math_reduce_uninit_` is empty on both architectures ([S] `wh-lib/llk_math_reduce.h:499`, `bh-lib/llk_math_reduce.h:508`), and `_llk_unpack_A_uninit_` on BH ([S] `bh-lib/llk_unpack_A.h:364`). A lifecycle rule for these operations would be pure API policy.
- Limits: fast tilize, SFPU operations and the reduce mask are not in the experiment.

### 6.7 Differences between the architectures

| Subject                                                 | WH                                                   | BH                                                        |
| ------------------------------------------------------- | ---------------------------------------------------- | --------------------------------------------------------- |
| PACK geometry fields                                    | `PartialFace`, `NarrowTile`                          | `TileWidth` instead                                       |
| PACK init states the output format                      | only for `num_tiles > 1` or a partial face           | never                                                     |
| `llk_pack_reconfig_data_format` states the face height  | yes                                                  | no                                                        |
| `OperationUnpackTilize::BlockCtDim` restated by execute | yes                                                  | no, and it is a real miss                                 |
| `OperationPackUntilize::Diagonal`                       | stated                                               | not present                                               |
| Fast tilize (three operations)                          | modelled                                             | unsupported                                               |
| MATH `Format`                                           | programmed, so a mismatch across classes is physical | not programmed. Only the 8-bit integer mode depends on it |

The MATH row is the important one. The same hook, with the same field and value, states a hardware fact on WH and an API convention on BH. A shared contract needs the field per architecture, not only its value.

### 6.8 LLK_ASSERT on the same kernels

- Over both scenarios, on WH the asserts detect 43 observable faults, 42 of which the sanitizer also reports. On BH it is 46 and 44. The extra ones are the pack init cases of group A.
- The sanitizer detects 102 (WH) and 96 (BH) faults that no assert sees, most of them stale programs.
- The asserts also compare exact format codes, and `XDim` where the instruction stream does not use it. This gives 20 (WH) and 19 (BH) spurious reports.

### 6.9 Two suspected library defects outside the sanitizer

Both came up during this audit. The register facts are established, the effect on data is not. Neither was run on a device.

**Exponent section of short BFP tiles.**

- `Tile` marks every tile shorter than 32 rows as a partial-face tile, also 16x32 with full faces ([S] `tt_metal/impl/data_format/tile.cpp:59`).

- On BH the hardware configuration programs `Exp_section_size` as `partial_face ? 1 : num_faces` ([S] `bh-inc/cpack_common.h:402-405`). The reconfiguration uses the same expression, but its caller passes `partial_face = false` ([S] `bh-inc/cpack_common.h:542-545`, `bh-api/llk_pack_common_api.h:181-187`). So the two paths program different sizes for the same buffer. Measured through the Compute API ([E-host], `../results/A-exponent-section.json`):

  | BFP8 tile | Exponents | WH configure | WH reconfigure | BH configure | BH reconfigure |
  | --------- | --------- | ------------ | -------------- | ------------ | -------------- |
  | 32x32     | 64 bytes  | 64           | 64             | 64           | 64             |
  | 16x32     | 32 bytes  | **16**       | **16**         | **16**       | 32             |
  | 8x32      | 16 bytes  | 16           | 16             | 16           | **32**         |

- The packer writes one exponent per 16 datums and starts the data `Exp_section_size * 16` bytes after the exponents. If more exponents follow, "every byte of L1 that both streams write contains an `UnpredictableValue`" ([I] `isa/Packers/OutputAddressGenerator.md:138`). The host reserves one byte per face row ([S] `tt_metal/impl/data_format/tile.cpp:131-145`).

- [H] At 8x32 on BH the reconfiguration makes the packer write the data 16 bytes too late. At 16x32 the two streams overlap on WH always, and on BH unless the output was reconfigured. A pack and read-back of one tile on each architecture decides it. Until then it is possible that the ISA page or my reading of it is incomplete.

- The sanitizer is silent on all 16x32 rows, and so is `LLK_ASSERT`. Both compare against what the library programs.

**SrcB format on BH.**

- The comment on `_llk_math_hw_configure_` for BH says that the SFPU reads `ALU_FORMAT_SPEC_REG1_SrcB` and that this field is "programmed unpack-side on Blackhole, not here" ([S] `bh-lib/llk_math_common.h:26-28`).
- At this revision **no BH code writes the field.** The UNPACK configuration writes only the two unsigned bits and the rounding bits of that word ([S] `tt-llk/tt_llk_blackhole/common/inc/cunpack_common.h:819-847`), the MATH configuration writes only the fp32 and INT8 bits, and a few operations write the SrcA field. The host runs show no write to these bits by any thread ([E-host], `../results/A-shared-config.json`). The alternative source `SFPU_DEST_FMT` is not used outside `cfg_defines.h` [S].
- By the ISA page, `SFPLOAD` with `MOD0_FMT_SRCB` then decodes 16-bit `Dst` data by whatever value the field happens to hold ([I] `isa/SFPLOAD.md:92-106`).
- Two vendor tests avoid the case. The unary SFPU test skips BH with 16-bit `Dst` except for Float32 ([S] `tt-llk/tests/python_tests/test_eltwise_unary_sfpu.py:282-290`). The binary one silently uses 32-bit `Dst` on BH for Float16 and Float32 inputs ([S] `tt-llk/tests/python_tests/test_eltwise_binary_sfpu.py:647-660`).
- [H] SFPU operations on Float16 (not Float16_b) data in 16-bit `Dst` may give wrong numbers on BH. This needs a device run. Neither the sanitizer nor any assert would report it.

## 7. Parity requirements

A replacement is compared with the sanitizer by these requirements. "Test" names the evidence that already exists and can be used as the oracle.

### 7.1 Checks to preserve

| #   | Requirement                                                                                                                 | Test                                                                        |
| --- | --------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------- |
| P1  | Report `execute` or `uninit` of an operation other than the one seated on the same unit, and `execute` with none seated     | `control_operation_mismatch`, `control_execute_without_init`                |
| P2  | Report an operation parameter stated by `execute` that differs from the recorded one, if the difference changes the program | rows *detected*, stale init                                                 |
| P3  | Report an operand field that differs from the configured one, if an instruction of the operation reads it                   | rows *detected*, stale configuration                                        |
| P4  | Report a reconfiguration between init and execute, if the init derived its program from the changed field                   | `reconfigure_after_init_before_execute`; rows *without_init*                |
| P5  | Stay silent when a field is changed and restored before execute                                                             | `reconfigure_away_and_back`                                                 |
| P6  | Judge against the value at `execute`, not at init                                                                           | `init_operand_differs_from_configured_no_execute`                           |
| P7  | Keep one record per unit, and let an init on one unit leave the others alone                                                | [S] `san/operation.h:646-652`                                               |
| P8  | Accept every kernel in `A-api-kernels.json` without a report, except the one with an unsupported shape (section 6.3)        | 118 of 126 per architecture already are                                     |
| P9  | Silence suppresses reports and never state updates                                                                          | `silent_*` cases                                                            |
| P10 | Name the field, the expected and the actual value, and the source locations of init and configuration                       | [S] `san/output.h`; the assert carrier loses this, the static form must not |
| P11 | Cover all operations that have a supported hook on the architecture (section 4)                                             | `A-hook-inventory.json`                                                     |
| P12 | No cost when disabled: no code and no data in the kernel                                                                    | [S] `san/api.h:165-181`                                                     |

### 7.2 Behaviour that must change

| #   | Requirement                                                                                                                                                  | Sanitizer today                  | Test                                                                                                                                |
| --- | ------------------------------------------------------------------------------------------------------------------------------------------------------------ | -------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------- |
| N1  | `reconfig_full_operand`, `FACE_ROW_MAJOR` and the two-operand overloads update the recorded geometry. On BH the pack reconfiguration updates the face height | false positive                   | 56 rows with equal registers, `copy_a_reconfigure_copy_b`, `add_reconfigure_add`; on BH the 16-bit row of `A-exponent-section.json` |
| N2  | A unary broadcast is checked against the operand on unpacker B, and MATH against SrcB                                                                        | false positive                   | `unary_bcast_col_other_srcb`                                                                                                        |
| N3  | The pairing of `transpose_init` and `transpose_tile` is accepted                                                                                             | false positive                   | `transpose`                                                                                                                         |
| N4  | Unknown is its own verdict. It is neither a violation nor silence                                                                                            | both, depending on the hook      | section 1.2, five `unknown` cases                                                                                                   |
| N5  | "Not modelled" is a verdict with a location and does not stop the build or the checks of other operations                                                    | build failure without a location | `A-unsupported.json`                                                                                                                |
| N6  | Report `execute` after `uninit`                                                                                                                              | silent                           | `execute_after_uninit`, `execute_after_execute_and_uninit`                                                                          |
| N7  | Report a missing `uninit`, but only for operations that leave readable state: tilize among those tested                                                      | silent                           | section 6.6                                                                                                                         |
| N8  | Check the configured geometry for reduce, and page size for matmul                                                                                           | silent                           | group A                                                                                                                             |
| N9  | Check SrcA and SrcB formats on MATH for binary, matmul and reduce: by class on WH, only the integer mode on BH                                               | silent                           | group A                                                                                                                             |
| N10 | Check that a pack init follows the last format configuration with the same operand                                                                           | silent                           | `pack_tile`, stale init                                                                                                             |
| N11 | Compare what the hardware distinguishes: format classes, read-guards. Report a pure API violation at a lower level                                           | ERROR for all                    | section 6.5                                                                                                                         |
| N12 | State left by an earlier kernel is unknown, not wrong                                                                                                        | ERROR                            | `thread_init_forgets_*`                                                                                                             |
| N13 | An init without a contract makes the unit unknown. It must not leave the previous operation seated                                                           | silent, stale record             | `llk_math_sub_bcast_cols_compensated_init`, section 4.1                                                                             |

N6 to N10 make a replacement stricter than the sanitizer. For them the oracle is the register comparison or the lifecycle rule, not the sanitizer's verdict.

### 7.3 Not required for parity

DST ownership and capacity, semaphores, circular buffers, SFPU operations, relu, L1 accumulation, the reduce mask and numerical results are not checked by the sanitizer today (section 3). A replacement may add them, but they are extensions and should be counted separately.

Group B of section 6.2 cannot be a requirement either. The information is not in the execute call.

## 8. Not verified

- **No device and no simulator run.** All effects are differences in registers and issued instructions, not in tile data. "Observable" means that an instruction reads the field, not that the output of a given tile changes.
- The interpreter runs one thread at a time in program order. It models no stalls, no concurrency and no RISC store that overtakes a Tensix instruction.
- The read-guards come from the ISA functional models. If a model is incomplete, a "spurious" row can be wrong. The 56 rows with equal registers do not depend on them. Pattern 2 of section 6.3 depends on which unpacker the broadcast uses, pattern 4 on the guard for `Exp_section_size`.
- Fast tilize on WH, SFPU operations, 32-bit `Dst` apart from one unpack variant, and experimental operations are not in the experiments.
- The circular buffer descriptors are written by hand after `tt_metal/impl/data_format/tile.cpp`, not taken from a JIT run. The format pair of `l1_format` (BFP8_b in L1, BF16 behind it) is ordinary for UNPACK. As a PACK source and destination pair the JIT does not generate it.
- I did not check whether the false positives of section 6.3 are already known upstream.
