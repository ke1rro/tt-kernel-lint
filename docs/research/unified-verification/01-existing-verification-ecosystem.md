# 1. The existing verification ecosystem

Question of this chapter: **which properties of a kernel are checked today, by what, and where are the gaps and contradictions?** Sources, line references and counts are in [working/A-ecosystem-matrix.md](working/A-ecosystem-matrix.md). Revisions are in [working/00-shared-baseline.md](working/00-shared-baseline.md).

## 1.1 Mechanisms

```mermaid
flowchart LR
    subgraph Source["Before the kernel runs"]
        AUDIT["llk-audit<br/>LLK headers, race candidates"]
        LINT["tt-kernel-lint<br/>Compute API typestate"]
        BUILD["static_assert and<br/>unsupported() build errors"]
    end
    subgraph Run["While the kernel runs, on the device"]
        SAN["LLK Sanitizer<br/>shadow state"]
        ASSERT["LLK_ASSERT<br/>arguments and register read-back"]
        SENT["ComputeKernelSentinel<br/>last buffer index"]
        WATCH["Watcher<br/>NoC sanitizer, waypoints"]
    end
    subgraph After["After the kernel ran"]
        TESTS["Golden tests<br/>numerical result"]
    end
    Source --> Run --> After
```

| Mechanism             | Reads real hardware state      | What it compares                                                   | Main limit                                                                 |
| --------------------- | ------------------------------ | ------------------------------------------------------------------ | -------------------------------------------------------------------------- |
| LLK Sanitizer         | no                             | operation and operand fields stated by hooks against earlier hooks | no SFPU, no buffers, no DST ownership; build error for unsupported calls   |
| `LLK_ASSERT`          | yes, 23 (WH) and 25 (BH) sites | arguments against limits; formats and geometry against registers   | most of the 201 (WH) and 295 (BH) assertions look at one call in isolation |
| ComputeKernelSentinel | no                             | buffer **index** of the last configuration                         | two buffers with equal formats give a report                               |
| llk-audit             | no                             | register writes, semaphores, stalls inside one LLK function        | candidates for a reader, never a verdict; skips SFPU files                 |
| Watcher               | NoC command parameters         | address, alignment, length                                         | not on compute threads, no rule about order                                |
| Golden tests          | the result                     | tile values                                                        | finds only what a test exercises                                           |
| tt-kernel-lint        | no                             | order of Compute API calls per thread                              | does not see direct LLK calls, arguments and most branch conditions        |

## 1.2 Coverage

**C** checked, **P** partly, **R** recalled as a candidate, **T** seen only if a test happens to exercise it. The last two columns are the prototype of this study.

| Property                                           | Class            | Sanitizer       | LLK_ASSERT | Sentinel | llk-audit | Watcher | Tests | tt-kernel-lint | Static contracts | Contract monitor |
| -------------------------------------------------- | ---------------- | --------------- | ---------- | -------- | --------- | ------- | ----- | -------------- | ---------------- | ---------------- |
| execute follows the init of the same operation     | physical         | C, not SFPU     |            |          |           |         | T     | C, by API mode | C                | C                |
| init used the same parameters                      | physical         | P               |            | P        |           |         | T     |                | C, stated fields | C, stated fields |
| unpacker, packer formats and geometry match        | numerical        | P               | P          | P        |           |         | T     |                | C                | C                |
| SFPU constants and replay slots belong to the user | physical         | does not build  |            |          |           |         | T     | P, by API mode | C                | C, coarser       |
| teardown before the next init                      | physical, policy | not implemented |            |          |           |         | T     | P              | C                | C                |
| buffer tiles used without wait or reserve          | protocol         |                 | P          |          | R         |         | T     | P              | C                | C                |
| push and pop balance                               | protocol         |                 | P          |          | R         |         | T     | P              | C, per thread    | C, per thread    |
| DST acquire and release, index inside section      | protocol         |                 | C, index   |          | P         |         | T     | C, per thread  | C                | C                |
| semaphore and mailbox pairing                      | protocol         |                 | P          |          | R         |         | T     |                |                  |                  |
| shared configuration word written with a mask      | physical         |                 |            |          | R         |         |       |                |                  |                  |
| store ordered with Tensix instructions, stalls     | physical         |                 |            |          | R         |         | T     |                |                  |                  |
| NoC address and length                             | physical         |                 |            |          |           | C       | T     |                |                  |                  |
| NoC order: flush, barrier                          | physical         |                 |            |          | R         |         | T     |                | model only       |                  |
| progress                                           | liveness         |                 |            |          |           | P       | C     |                | theorems only    | timeout          |
| numerical result                                   | numerical        |                 |            |          |           |         | **C** |                |                  |                  |

Three gaps stand out. Nothing checked SFPU state, nothing checked buffer credits on the compute threads, and no mechanism relates two threads.

## 1.3 Contradictions between mechanisms

These are facts about today's tools. They matter because a replacement has to decide who is right.

| Situation                                                                  | Sanitizer                | LLK_ASSERT     | Who is right                                                                                                    |
| -------------------------------------------------------------------------- | ------------------------ | -------------- | --------------------------------------------------------------------------------------------------------------- |
| `unary_bcast` reading through unpacker B with different SrcA, SrcB formats | reports                  | silent         | LLK_ASSERT. The hook records the wrong unpacker [E-host]                                                        |
| `copy_init` for a buffer whose format is restored later, before use        | silent                   | stops the core | both, with different contracts: the sanitizer judges at execute, the assert at init. No output is wrong [E-sim] |
| `pack` init for an old format after reconfiguration for a new one          | silent                   | reports        | LLK_ASSERT, strides are really wrong [E-host]                                                                   |
| Sentinel injects `reconfig_full_operand` for another geometry              | reports a correct kernel |                | the kernel is correct, all registers equal a fresh configuration [E-host]                                       |

## 1.4 What should stay independent

[R]

- **Golden tests** remain the only evidence of numerical correctness, and the only oracle that does not depend on a contract.
- **Register read-back** remains the only test that shadow state equals the hardware. It should become the conformance test of the contracts ([13](13-validation-and-benchmarking.md)).
- **The NoC sanitizer** checks run-time addresses that no kernel contract knows.
- **llk-audit's race checkers** look inside LLK functions. Contracts at the level of LLK calls assume that these functions are correct.
- **ComputeKernelSentinel** can be replaced. A comparison of formats and geometry answers its question more precisely.

Not verified: llk-audit, sentinel, watcher and checkpoint were read, not executed.
