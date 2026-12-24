# 3. Hardware semantic model

Question: **which hardware state does a contract have to describe, at which level, and what can be known at compile time?** The state inventory with ISA references is [working/A-hardware-semantics.md](working/A-hardware-semantics.md).

## 3.1 Two facts that shape every contract

1. **Issue and effect are separate.** A RISC core pushes an instruction and continues. A contract refers to the Tensix order of one thread, not to the order of C++ statements [I].
2. **On WH, a RISC store to configuration is not ordered with pushed instructions.** On BH, automatic synchronization orders them for configuration, registers and TDMA, but not for the MOP configuration, DST or semaphores [I].

Contracts at the level of LLK calls therefore assume that the library orders its own writes. This assumption is named (S) in [04](04-formal-foundations.md).

## 3.2 State, ownership and visibility

| State                                        | Scope                                  | Changed by                         | Known at compile time         | Modeled as                                                 |
| -------------------------------------------- | -------------------------------------- | ---------------------------------- | ----------------------------- | ---------------------------------------------------------- |
| Unpacker, packer, ALU formats and geometry   | shared words, bits owned by one thread | configure, reconfigure             | yes, generated descriptors    | operand fields                                             |
| MOP, replay slots, address modifiers         | per thread                             | init, some executes                | yes                           | seated operation, slot ownership                           |
| SFPU constants `LReg[11..14]`                | one SFPU                               | init of SFPU operations            | yes                           | register ownership                                         |
| SFPU registers `LReg[0..7]`, condition codes | one SFPU                               | every SFPU instruction             | content no, ownership yes     | not modeled                                                |
| DST sections                                 | shared by MATH and PACK                | semaphore protocol                 | protocol only                 | window                                                     |
| Circular buffer pages                        | L1, two cores                          | wait, pop, reserve, push           | counts often, occupancy never | window                                                     |
| Edge masks, relu, L1 accumulation            | packer                                 | config calls, sticky until cleared | yes                           | teardown obligation, not all done                          |
| Address counters, fidelity phase             | per thread                             | almost every instruction           | yes, but changes constantly   | left out                                                   |
| NoC transactions                             | per core and NoC                       | reads, writes, barriers            | order yes, completion no      | event graph ([08](08-concurrent-protocol-verification.md)) |
| State left by an earlier kernel              | everywhere                             | firmware, previous program         | no                            | should be unknown                                          |

Measured for 126 thread kernels per architecture: in every configuration word that several threads write, the written **bits** are disjoint, and every write is masked [E-host]. Ownership therefore has to be stated per bit field. One exception exists: `PCK_DEST_RD_CTRL_Read_32b_data` is written by PACK and, in one function, by MATH.

## 3.3 Which level of abstraction?

| Level       | Example                                       | Strength                                          | Weakness                                                                                        |
| ----------- | --------------------------------------------- | ------------------------------------------------- | ----------------------------------------------------------------------------------------------- |
| Compute API | `add_tiles_init(cb0, cb1)`                    | what kernel authors write                         | hides thread roles. 58% of the linter's TTNN findings come from kernels that bypass it [E-host] |
| LLK API     | `llk_unpack_AB_init<BroadcastType::ROW>(...)` | one thread, typed parameters, hooks already there | does not name registers                                                                         |
| Registers   | `THCON_SEC0_REG2_Out_data_format`             | hardware truth, can be traced                     | raw comparison marks differences that nobody reads                                              |
| ISA         | `UNPACR`, `ELWADD`                            | complete                                          | far larger than any property here needs                                                         |

**Decision: contracts are attached to LLK API functions, talk about named hardware fields, and are validated against register traces.** The reasons are experimental.

- Operation names alone are too coarse. Stale matmul geometry, transpose or reduce dimensions have the same operation name and a different program.
- Raw registers are too fine. Comparison became accurate only after expanding MOP and replay into issued instructions and discarding fields that no instruction reads.
- LLK functions are where the parameters, the thread and the hooks meet.

## 3.4 Lessons that a contract language must respect

| Lesson                                      | Example                                                                               | Consequence                                              |
| ------------------------------------------- | ------------------------------------------------------------------------------------- | -------------------------------------------------------- |
| Fields have **read guards**                 | the exponent section size matters only for BFP output                                 | a requirement needs a condition, else false alarms       |
| Values have **classes**                     | the matrix unit treats BF16 and BFP8 alike, FP16 differently                          | compare the class that the reader distinguishes          |
| The same field differs per architecture     | the MATH format is programmed on WH and inferred from the bank on BH                  | architecture-specific cases, not only values             |
| Effects can be silent                       | an SFPU instruction with a destination of 12 or higher overwrites a constant register | footprints must come from traces or code, not from names |
| Templates change footprints                 | `exp_tile<true, false, None>` loads fewer registers than its default instance         | contracts per instance, or a sound union                 |
| Simulator and silicon differ in the program | simulator builds define `DISABLE_SFPLOADMACRO`                                        | see 3.5                                                  |

## 3.5 A case where only silicon showed the defect

`add_tiles`, `cumsum_tile` and fast `exp_tile` in one kernel give correct results on both simulators and **wrong results on the Blackhole card** [E-bh].

- Fast `exp` records its program with `lltt::record(0, 32)`, which overwrites replay slots 0 to 31. `cumsum` keeps its program in slots 0 to 7.
- The simulator build leaves out the `SFPLOADMACRO` path, so the overwrite never happens there. A test suite on the simulator cannot find this defect.
- The static backend reports it as a violated owner of `Replay[0-7]` when it analyzes the silicon configuration.

This one kernel shows why the build configuration belongs to the identity of an analyzed context, and why traces from a simulator alone do not validate a contract.

## 3.6 Left out on purpose

Instruction data semantics, address counters, stalls, SFPU condition codes and the correctness of `SFPLOADMACRO` schedules. Golden tests and llk-audit cover some of them. None of the demonstrated defects needs them in a contract.
