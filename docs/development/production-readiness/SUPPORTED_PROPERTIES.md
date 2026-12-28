# Supported properties

`tt-kernel-lint` checks four properties of each compute thread (unpack, math, pack) on Wormhole and Blackhole. Every rule needs a contract or a decoded instruction as its reason. The IDs are stable and are part of the JSON output.

Examples with a family, such as `kernels/startup_missing`, are labelled kernels in `tests/contract/`. The others are in `tests/contract/fuzz/regressions/`.

## configuration

An operation runs only on a unit that is programmed for it.

| ID                            | Rule                                                                                                                                                | Example kernel                                               |
| ----------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------ |
| `missing-startup`             | an operation runs before `compute_kernel_hw_startup`                                                                                                | `reduce_without_startup`                                     |
| `operation-not-initialized`   | the unit is initialized for another operation, or for none                                                                                          | `lifecycle/omit`, `kernels/tilize_reduce_without_init`       |
| `operation-uninitialized`     | the operation runs after its `uninit`                                                                                                               | none, checked by the solver campaign                         |
| `operation-parameter`         | init and execution disagree about a parameter, for example the block size                                                                           | `kernels/tilize_reduce_width`                                |
| `operand-configuration`       | a unit is set to another data format, face geometry, mask or mode than needed, or no setting lets the operation compute with the format of the tile | `pack_under_later_mask`, `zero_flag_*`, `sum_of_two_buffers` |
| `stale-operand-configuration` | an operand changed after the init that depends on its value                                                                                         | `format_after_tilize_init`                                   |
| `missing-uninit`              | an operation that changes a mode of the unit is not undone in time                                                                                  | `kernels/tilize_reduce_left`                                 |

## windows

A thread uses only what it holds.

| ID                | Rule                                                                                                                     | Example kernel                                     |
| ----------------- | ------------------------------------------------------------------------------------------------------------------------ | -------------------------------------------------- |
| `window-exceeded` | a tile of a circular buffer is used without wait or reserve, or a tile of Dst lies outside the acquired section          | `pack_beyond_reserved`, `mask_tile_beyond_section` |
| `window-balance`  | more tiles are given back than held, a section stays open at the end, or math and pack end different numbers of sections | `missing_commit`, `missing_release`                |

## shared-registers

An SFPU operation finds the constants, replay slots, macro templates, data registers and address modes that its init loaded. A constant may also come from another operation if it holds the only value that the operation itself loads into it anywhere in the thread.

| ID                      | Rule                                                                                          | Example kernel                                  |
| ----------------------- | --------------------------------------------------------------------------------------------- | ----------------------------------------------- |
| `shared-register-owner` | another operation loaded the register in between                                              | `lifecycle/ema_tile`, `kernels/running_average` |
| `address-mode`          | an address mode has other content than the operation needs, or the kernel does not program it | `address_mode_of_topk`, `fill_without_init`     |

## assertions

| ID                  | Rule                                                     | Example kernel                    |
| ------------------- | -------------------------------------------------------- | --------------------------------- |
| `library-assertion` | the condition of an `LLK_ASSERT` of the library is false | `kernels/library_assertion_fails` |

## Verdicts

| Verdict of a place           | Meaning                                                                      |
| ---------------------------- | ---------------------------------------------------------------------------- |
| `violated-on-all-states`     | the requirement fails whenever the place is reached                          |
| `violated-on-some-states`    | it fails on some path. The report shows the branches                         |
| `violated-in-last-iteration` | it fails in the last iteration if the loop runs to its end                   |
| `undecided`                  | everything is described, but the analysis cannot decide                      |
| `depends-on-input`           | it depends on runtime arguments, circular buffers or registers that are read |

| Verdict of a thread                      | Exit status                                                               |
| ---------------------------------------- | ------------------------------------------------------------------------- |
| `satisfied`                              | 0                                                                         |
| `violation`, `possible-violation`        | 1, or 3 if all of them are warnings, see [DIAGNOSTICS.md](DIAGNOSTICS.md) |
| the context cannot be analyzed           | 2                                                                         |
| `conditional`, `incomplete`, `undecided` | 3                                                                         |

"On every path" means every path of the control flow graph that the tracked branch facts allow. The tool does not prove that a path is taken by real data.

## Scope

| Supported                                                                | Not supported                                 |
| ------------------------------------------------------------------------ | --------------------------------------------- |
| compute kernels of Wormhole and Blackhole, all three threads             | data movement kernels, Ethernet cores, Quasar |
| the compute API and direct LLK calls, including parts of `experimental/` | results of the computation, performance       |
| compile-time configuration of each captured variant                      | configurations that were not compiled         |
| runtime arguments, as unknown values                                     | order of threads, deadlocks, data races       |

[KNOWN_LIMITATIONS.md](KNOWN_LIMITATIONS.md) lists the exceptions inside the supported scope.
