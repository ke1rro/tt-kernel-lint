# Known limitations

`satisfied` means: every rule in [SUPPORTED_PROPERTIES.md](SUPPORTED_PROPERTIES.md) holds on every path, **if the contracts and the instruction table are right**. This page lists what that does not include, and where the tool is less precise than the truth. IDs refer to [ISSUES.md](ISSUES.md).

## What `satisfied` relies on

| Assumption                                                                                                                                                                                       | Consequence if it is wrong                                                                                                         |
| ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ | ---------------------------------------------------------------------------------------------------------------------------------- |
| The hooks of a function mention every field that it programs, or the tool can compare the register addresses                                                                                     | a write to an address that is computed at run time inside a described function is trusted                                          |
| `keeps` and `restored_at_startup` are true. Both have a written reason, and `restored_at_startup` was tested on simulators                                                                       | a missing cleanup is not reported                                                                                                  |
| `init_dependencies` is true: an init takes nothing else from the listed formats. Every entry was compared with the device code of 15 formats                                                     | a format change that needs another init is not reported                                                                            |
| `independent` registers are never taken over by another operation. For two groups this holds only for writes of the library, and other writes are reported                                       | a stale register is not reported                                                                                                   |
| `dest_effects` describes the tiles that a function writes. The lists were written by hand from the headers                                                                                       | a reduced tile that is packed as an ordinary one, or the reverse, is missed                                                        |
| Names such as `*init*` and `*reconfig*` of the compute API write no tile, and neither does a single `llk_math_*_init` call in `MATH(...)`                                                        | the same                                                                                                                           |
| Code that only the math thread compiles stands in `MATH(...)` or in an `#if` that names `TRISC_*` or `UCK_CHLKC_*`. A macro of the kernel that expands to nothing in the pack thread is not seen | the pack thread does not know that a tile was overwritten, so wrong edge masks are missed                                          |
| Words of a macro template that no sequence selects have no effect                                                                                                                                | a wrong template that is selected indirectly is missed                                                                             |
| The SFPU constant LReg[11] holds -1 when a kernel starts. No operation of the library changes it                                                                                                 | a kernel is missed if an earlier program changed the constant with a raw instruction                                               |
| Clang and the SFPI compiler agree about types, overloads and constants of the kernel                                                                                                             | the tool analyzes another program. Compatibility patches are limited to two SFPI headers, `tensix_builtins.h` and `sfpi_classes.h` |

## Not checked

- **Other threads.** The tool checks one thread at a time. The number of sections that math and pack end is compared, but only for kernels that use the compute API. Deadlocks, races and the order of threads are out of scope.
- **Effects of address and data counters.** Raw writes to ADC and general purpose registers are not tracked.
- **Reach of an SFPU function beyond the address in its instructions.** The tool uses the address of each load and store. It does not follow the address counter, so code that walks into the next tile only by counting is missed. Instructions that are only recorded are not checked.
- **Tiles that a direct `llk_unpack_tilize` reads after the first page.**
- **The remap of the destination register on Blackhole** (`llk_math_reconfig_remap`).
- **The zero flag of `unary_bcast`** (K31). A row broadcast keeps the sign of -0.0 after `copy_init` and drops it after a reconfiguration. The library does not say which one is meant.
- **The format of a direct `llk_math_matmul`.** The function does not name its buffers. Only the functions of the compute API state what the math thread needs.
- **Datums outside the result of a reduction.** The tool knows that a reduction left datums of an older complete tile. It does not know this for the result of an older reduction with other edge masks. It does not follow what an SFPU operation such as `exp_tile` makes of the zeros around the result if the tile is packed without the edge masks. `sfpu_reduce` leaves intermediate values outside its result, and the tool does not report a pack of them.
- **Formats of SrcA on Wormhole.** What the FPU does to a datum because of the configured format, and that a copy into a 32-bit destination register needs its own instruction, comes from the ISA pages and the device code. No Wormhole card confirmed it. TT-Metal refuses to build a kernel whose buffers mix the usual formats with 5-bit and 8-bit exponents, so this mostly concerns kernels with integer or Float32 buffers.
- **The format of SrcB in the math thread.** Only the unpack thread compares it. The flag for integers is checked for both sources.
- **Datums that `acc_to_dest` adds.** After a reduction into an older tile, a binary operation with `acc_to_dest` keeps the older datums. The tool takes its result for a complete tile.
- **8-bit integers with a 16-bit destination register.** On a Blackhole card, a copy of uint8 then gives zeros, and int8 loses its lowest three bits, although the kernel initializes everything ([evidence/integers-in-narrow-destination.json](evidence/integers-in-narrow-destination.json)). The host selects the width with `fp32_dest_acc_en`. The tool accepts such a kernel.
- **The sign of -0.0 with a 32-bit destination register.** `copy_init` selects an addition of zero there, which loses the sign. This is what the library does, so the tool accepts it.
- **Numbers.** A satisfied kernel can still compute the wrong result with a correctly programmed unit.

## Reported although the kernel works

| ID  | Case                                                                                                                                                                                                                                                                                                                                                                                                                                                |
| --- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| K5  | A change to or from a 32-bit format after the init of a copy, `transpose`, `tilize`, `untilize` or `pack_untilize`, if both formats use the same math instructions. Definite violation in the math thread                                                                                                                                                                                                                                           |
| K17 | An operation relies on constants that another operation loaded with equal values, but the analysis does not know the values, the reader itself loads different values in the thread, or its own init is not in the thread at all. The tool then compares owners and reports a definite violation. Example: `recip_tile_init()` before `recip_tile` with other template arguments. The library forbids it, but some variants load the same constants |
| K36 | A UInt16 copy after `copy_init<false>` with a 32-bit destination register on Blackhole, if only the packer reads the tile. An SFPU operation would read the wrong half of each datum, and the card confirms both. The rule for the copy does not know what reads the tile later                                                                                                                                                                     |
| -   | A missing cleanup that has no effect for the formats of the kernel, for example `fast_tilize_uninit` with a 16-bit destination register                                                                                                                                                                                                                                                                                                             |
| -   | A pack into a circular buffer that the thread did not reserve because it updates tiles in place, or a pop of more tiles than were waited for. The API does not allow either, but some TTNN kernels seem to do it on purpose                                                                                                                                                                                                                         |
| -   | One root cause can give several findings. A missing startup is also reported for later operations                                                                                                                                                                                                                                                                                                                                                   |

## Undecided although the kernel is right

| ID  | Case                                                                                                                                                                                                                                                                                    |
| --- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| P1  | `matmul_init` and `mac_tile_init` once each, and both operations afterwards                                                                                                                                                                                                             |
| P3  | `matmul` or a row reduction that is initialized once and follows SFPU code, because the compiler may record any replay slot                                                                                                                                                             |
| P4  | A value that depends on the path is tested again after two paths with the same state were merged                                                                                                                                                                                        |
| P7  | Two buffers with different formats take turns as output on Wormhole. The stride of the packer is then undecided                                                                                                                                                                         |
| -   | A reduction in a loop that may run zero times, followed by a pack. Nothing was written in that case (`softmax`)                                                                                                                                                                         |
| K35 | A reduction into a tile that already holds a partial result or zeros, packed without the edge masks. Examples: `reduce_c_row_group` of `sdpa` and the reload of a sum in a large `layernorm`. The kernel is right if the older datums are zero or the reader of the buffer ignores them |
| K40 | Reductions of one tile in two dimensions with `sfpu_reduce`, packed with edge masks. Which masks are right depends on the reader of the buffer                                                                                                                                          |
| -   | A pack under edge masks in a section with math code that no contract describes                                                                                                                                                                                                          |

## Conditional

- Most unpack and pack threads are `conditional`, because assertions of the library compare pointers of circular buffers, which the host sets up.
- The page size of a buffer with row-major data is known only to the host. A tilize is therefore conditional unless it waits for at least one page for each row.

## Incomplete

- `transpose_dest`, `hadamard_h128_tile`, the MoE gate functions, the SDPA block functions and other functions in `experimental/` have no contract (V3).
- Copies of the API in `experimental/2_0/` have contracts only for the functions that the corpora use.
- `pack_rows` has no contract.
- A kernel that never ends has no end at which open sections could be checked (K23).

## Limits of the solver test

The LLVM pass `reassociate` can move the debug location of an instruction into another scope: if `x + 0` in one operation is simplified to `x`, the instruction that computes `x` gets the location of the sum. The tool finds the operation of an instruction by its location, so it then takes the wrong one. Seeds 5072156 and 8373369 of the solver fuzzer give such functions. For seed 8373369, the tool misses that a call of an unknown function reads a constant of another operation. The answer is right if the original location is restored after the pass.

Only instructions with a result can be affected. Those that matter for shared registers are calls and assembly that the tool cannot analyze, and it reports a gap for each of them. Such a gap makes every property of the thread it affects at least `incomplete`, so shared registers are never an unqualified `satisfied`. None of the 5,766 contexts of the corpora has such a call.

## Architectures

Wormhole and Blackhole are supported. `ttsim` does not implement SFPLOADMACRO, so kernels that use it were compared with a Blackhole card. No Wormhole card was used.
