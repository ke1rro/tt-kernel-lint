# Architecture of tt-contract-check

`tt-contract-check` proves or refutes properties of one TT-Metal compute thread for one JIT compilation. It is a static tool: it compiles the captured context to LLVM IR and follows an abstract hardware state along every path. This page describes the stages, their contracts, and the places to extend. [CONTRACT_DEVELOPER_GUIDE.md](CONTRACT_DEVELOPER_GUIDE.md) shows the daily work with contracts.

## Overview

```text
JIT log ──► context ──► LLVM IR with markers ──► hooks and hardware effects ──► abstract states ──► report
             │              ▲                          ▲                           ▲
             │              │                          │                           │
        sfpi command   contracts in           instruction table             rules.hpp
        translation    llk_contracts.yaml     (Tensix words)
```

| Stage | Source (`tt_kernel_lint/src/ttkl/contract/`)                        | Input                       | Result                                                |
| ----- | ------------------------------------------------------------------- | --------------------------- | ----------------------------------------------------- |
| 1     | `../capture.cpp`, `../translator.cpp` (shared with `tt-init-check`) | JIT log                     | one context per kernel, variant and thread            |
| 2     | `contract_library.cpp`, `hook_attachment.cpp`, `register_map.cpp`   | contracts, TT-Metal headers | headers with hooks, in memory only                    |
| 3     | `kernel_lowering.cpp`                                               | context, headers            | inlined and optimized IR of one thread                |
| 4     | `hook.cpp`, `state_access.cpp`, `hardware_effect.cpp`               | IR                          | hooks, and what each instruction does to state        |
| 5     | `register_scope.cpp`, `unreported_write.cpp`, `dest_reach.cpp`      | hooks, accesses             | effects that no hook states, attributed to operations |
| 6     | `solver.cpp`, `property_state.cpp`, `rules.hpp`                     | function with hooks         | verdict of each hook, gaps                            |
| 7     | `report_builder.cpp`, `report.cpp`                                  | solver result               | findings, verdicts, text or JSON                      |

`checker.cpp` runs the stages for one context. It caches the attached headers, because all contexts of a log usually share a TT-Metal tree.

## Two sources of truth

A **contract** says what an LLK function means: which configuration it needs, which it leaves behind, which tiles it uses. The **instruction table** says what a Tensix instruction does. The analyzer uses both and compares them:

- An instruction inside a function whose hooks describe the state it writes is trusted to be described.
- An instruction that writes a register of a field which no enclosing hook mentions makes that field unknown.
- An instruction that no contract covers at all is a gap, or it makes unknown exactly what it can overwrite.

This rule makes missing contracts visible. A function without a contract can never be reason for `satisfied`.

## The state

The state of a thread assigns an abstract value to every slot:

| Slot                | Example                                       | Set by                                   |
| ------------------- | --------------------------------------------- | ---------------------------------------- |
| operand field       | output format of the packer                   | `configure`, `reconfigure`, raw writes   |
| seat and status     | which operation is initialized on the FPU     | `init`, `uninit`                         |
| record and snapshot | parameters of the operation, operands at init | `init`                                   |
| window              | tiles that the thread waited for              | `window_open` and the other window hooks |
| shared register     | owner of replay slot 16                       | instructions inside operation scopes     |

A value is unset, a constant, the current value of an SSA variable, a lower bound (windows only), or unknown. All rules are in `rules.hpp`. They work on any value domain that implements three-valued comparison, so no rule is written twice.

## Solver

The solver is a worklist algorithm over basic blocks. A block keeps several abstract states apart if they differ in the property state, up to `--partition-limit` (64). Each state also has facts about the branches it took, so that two tests of the same condition agree. Beyond the limit the states are joined, and lower bounds of windows are widened to unknown in loops. Joins lose precision, never violations: a joined value that differs is unknown, and an unknown value cannot satisfy a requirement.

When two states of a block merge, a branch condition survives if both sides imply it: one may have recorded it, and the other may know the numbers that decide it. A value that is a merge or a choice of constants can hold only those numbers. A comparison is decided if all of them give the same answer. Both rules matter for kernels that swap buffers or treat the last block of a loop differently.

Requirements are only recorded after the fixed point is reached, in one last pass.

## Hardware effects

`hardware_effect.cpp` has a row for every opcode of both architectures. A test compares the table with `ckernel_ops.h`. `state_access.cpp` finds the instructions: `.ttinsn` assembly, words written to the instruction buffer, SFPI builtins, and stores to memory-mapped configuration. A word that is only partly known gives every effect that the unknown bits allow.

`register_scope.cpp` decides which operation an instruction acts for. The scope of an operation is the outermost inlined function of its contract. `unreported_write.cpp` turns the remaining writes into changes of exactly those slots whose own code programs the same bits. `dest_reach.cpp` turns SFPU addresses beyond the first tile into uses of the tiles behind it.

## Tiles in the destination register

The packer needs edge masks for the result of a reduction and none for an ordinary tile. The math thread writes the tiles, and the pack thread programs the masks. The pack thread therefore follows the tiles itself: contracts describe what the compute API writes, and every other `MATH(...)` in a section makes the content of the section unknown. The preprocessor also reports code of the math thread that the kernel removes with `#ifdef TRISC_MATH` or a similar condition. It counts in the same way, at each call of the function that contains it. Unknown content under a mask is undecided, not satisfied.

## Reports

A finding has a stable ID, a property, a verdict, the expected and the actual value, the call stack in the kernel, the places that set the actual value, and the branches that lead there. Gaps list code that the verdict does not cover. The verdict of a thread is the worst verdict of its properties:

`satisfied` < `conditional` < `incomplete` < `undecided` < `possible-violation` < `violation`

## Where to extend

| Change                             | File                                                       | Solver change |
| ---------------------------------- | ---------------------------------------------------------- | ------------- |
| new LLK function or changed header | `specs/contracts/llk_contracts.yaml`                       | no            |
| new opcode or encoding             | `hardware_effect.cpp`, one row                             | no            |
| new kind of hook                   | `sanitizer_api.h`, `hook.cpp`, `rules.hpp`                 | rule only     |
| new property                       | `report_builder.cpp`, `rules.hpp`                          | rule only     |
| new architecture                   | register layout and opcode rows, profile of the translator | no            |

## Relation to the other tools

- `tt-init-check` is the older static checker on the Clang AST. It stays, and both share the first stage. The labelled kernels run against both.
- The LLK Sanitizer of TT-Metal checks the same kind of rules on the device, for the paths that a run takes. The hooks of the published headers come from it. `tt-contract-check` uses these hooks where they are right, repairs them in memory where they are not, and needs no device.
