# 2. Audit of the LLK Sanitizer

Question: **what exactly does the sanitizer check, how reliable is each check, and what must a replacement keep or change?** This chapter is the summary. The full audit with a source line for every statement is [working/A-sanitizer-audit.md](working/A-sanitizer-audit.md). The complete hook inventory is `results/A-hook-inventory.json`.

## 2.1 How it works

```mermaid
flowchart LR
    ENV["TT_METAL_LLK_SANITIZER<br/>and a report carrier"] --> JIT["JIT adds LLK_SAN_ENABLE"]
    JIT --> HOOK["SAN_HOOK in an LLK API function"]
    HOOK --> STATE["State in L1, at most 1024 bytes<br/>Unpack | Fpu | Sfpu | Pack"]
    STATE --> CMP{"fields equal?"}
    CMP -- no --> OUT["device print, or ebreak"]
```

- It runs on the device inside the kernel. The host only sets compile flags.
- Each thread writes only the record of its own units. **No cross-thread property can be expressed.**
- `thread_init` rebuilds the record before every kernel, although the registers keep their values.
- Disabled, `SAN_HOOK(x)` is `((void)0)`. All 612 tested contexts are byte-identical to a build without any hook text [E-host].

| Hook                       | Effect                                                        | Checks                                                                   |
| -------------------------- | ------------------------------------------------------------- | ------------------------------------------------------------------------ |
| `configure`, `reconfigure` | record the stated operand fields                              | none                                                                     |
| `init<Op>`                 | seat the operation, record its fields and an operand snapshot | none                                                                     |
| `execute<Op>`              | mark as executed                                              | operation seated, fields equal, operand equal, snapshot equal to operand |
| `uninit<Op>`               | mark as uninitialized, **the operation stays seated**         | as `execute`                                                             |
| `unsupported()`            | build error                                                   |                                                                          |

## 2.2 Classification of its checks

| Check                                  | Protects                                                    | Class                                                                          |
| -------------------------------------- | ----------------------------------------------------------- | ------------------------------------------------------------------------------ |
| Seated operation equals executed one   | MOP, address modifiers and strides belong to this operation | physical invariant, approximated by API order                                  |
| Operation fields equal                 | the same instruction stream                                 | physical if the init programs the field, sanitizer policy otherwise            |
| Operand fields equal the configured    | formats and geometry registers describe the buffer          | numerical correctness                                                          |
| Snapshot equals the configured operand | nothing changed between init and execute                    | numerical if the init derived its program from the field, otherwise API policy |

It has **no** synchronization or progress check, and none for DST, buffers, SFPU state, relu, L1 accumulation or the reduce mask.

## 2.3 What it gets wrong

Each row was reproduced against the unmodified headers.

| Finding                                                                                                                      | Kind              | Evidence |
| ---------------------------------------------------------------------------------------------------------------------------- | ----------------- | -------- |
| `execute` after `uninit`, double `uninit`, missing `uninit` are accepted. `status` and `hoistable` are stored and never used | false negative    | [E-host] |
| A value that was never recorded is reported as a **violation**, a value the hook leaves out is treated as **ok**             | unknown misjudged | [E-host] |
| `reconfig_full_operand` to another geometry is reported. In all 56 cases every register equals a fresh configuration         | false positive    | [E-host] |
| `unary_bcast` through unpacker B is checked against operand A                                                                | false positive    | [E-host] |
| `transpose_init` with `transpose_tile` is reported for 16-bit formats, although documented as a valid pair                   | false positive    | [E-host] |
| On BH, `pack_reconfig_data_format<true>` to another face height is reported                                                  | false positive    | [E-host] |
| MATH records the SrcB format under the SFPU operand, where nothing reads it                                                  | incomplete        | [S]      |
| Binary and reduce state no MATH format at all                                                                                | incomplete        | [S]      |
| 17 (WH) and 20 (BH) LLK API functions change state and have no hook                                                          | incomplete        | [S]      |
| One reachable unsupported call makes the whole kernel unbuildable, without naming the call                                   | coverage          | [E-host] |

**Measured against the hardware effect.** One parameter is changed between init and execute, or between configuration and init, and the issued instructions and registers are compared.

| Injected fault, WH / BH           | Detected | Missed    | Reported without an effect |
| --------------------------------- | -------- | --------- | -------------------------- |
| stale init, sanitizer             | 94 / 93  | 22 / 24   | 60 / 60                    |
| stale configuration, sanitizer    | 50 / 47  | 15 / 9    | 28 / 31                    |
| stale init, `LLK_ASSERT`          | 13 / 16  | 103 / 101 | 17 / 15                    |
| stale configuration, `LLK_ASSERT` | 30 / 30  | 35 / 26   | 3 / 4                      |

The third column is not a list of errors. Many of these rows are API-policy violations whose tested values happen to have no effect.

## 2.4 Coverage and cost

- SFPU is the largest group of unsupported hooks: 56 on WH, 111 on BH. Any kernel with an SFPU operation cannot be built.
- It cannot be built for 201 of 357 WH programs (56%) and 287 of 453 BH programs (63%) of the corpus [E-host].
- Enabled, it multiplies the median `.text` size by 3.1 to 6.6 and simulated kernel time by 3.6 to 5.0, and compile time by 4.4 ([12](12-experimental-results.md)). Part of this is the device print that it needs as a carrier.

## 2.5 Parity requirements

These decide whether a replacement may supersede the sanitizer. The numbering is that of the audit.

**Must be preserved.**

| #   | Requirement                                                 | Status in the prototype                                                                                                         |
| --- | ----------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------- |
| P1  | report a wrong or missing seated operation                  | met, 384,000 random steps with equal verdicts [E-host]                                                                          |
| P2  | report a different operation parameter                      | met, same test                                                                                                                  |
| P3  | report an operand field that differs from the configuration | met, same test and all 19 fields reported on the corpus                                                                         |
| P4  | report a reconfiguration between init and execute           | met, same test                                                                                                                  |
| P5  | accept a change that is undone before execute               | met, labelled case                                                                                                              |
| P6  | judge at `execute`, not at `init`                           | met, by construction of the rule                                                                                                |
| P7  | one record per unit                                         | met                                                                                                                             |
| P8  | accept the correct kernels of `A-api-kernels.json`          | met statically on WH: 126 threads, 0 reports. With the unrepaired hooks it reports the same 8 threads as the sanitizer [E-host] |
| P9  | silence hides reports, not effects                          | met, same random test                                                                                                           |
| P10 | name field, expected and actual value, source locations     | static: met. Monitor: codes in L1, a host decoder prints them; locations need debug info                                        |
| P11 | cover every supported hook                                  | met, hooks are lowered instead of re-described                                                                                  |
| P12 | no cost when disabled                                       | met, 612 of 612 contexts byte-identical [E-host]                                                                                |

**Must change.** N1 to N4 (false positives and unknown), N6 (execute after uninit) and N7 (missing teardown) are implemented. N5 is met by the static backend, which reports an unmodeled call as undecided and continues. N8 to N11 (reduce geometry, matmul page size, MATH formats by class, pack init order) need new hook fields in the library and are **not** done. N12 is partly done: state at kernel entry is unset, not unknown, which copies the sanitizer. N13 is available as an option that treats unreported writes as unknown, at a high cost in precision ([12](12-experimental-results.md)).

## 2.6 Suspected library defects

Two register-level inconsistencies came up. Their effect on data was not tested, so both are hypotheses [H].

- On short BFP8 tiles the exponent section is programmed with the size of one face, and on BH the configuration and reconfiguration paths program different sizes for the same buffer.
- On BH no code writes the SrcB format field that `SFPLOAD` uses to decode 16-bit data with `MOD0_FMT_SRCB`.

Neither the sanitizer nor `LLK_ASSERT` could report them, because both compare the library with itself.
