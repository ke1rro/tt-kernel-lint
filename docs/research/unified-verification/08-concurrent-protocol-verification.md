# 8. Concurrent protocol verification

Question: **what can be proved about threads and kernels that wait for each other, and which part of that is within reach of a kernel tool?**

The proofs and the random checks are in [working/B-concurrency.md](working/B-concurrency.md). This document states the results, their hypotheses and the design that follows. **Nothing here except section 8.2 is implemented in the prototype backends.** The rest was checked on random abstract systems with `results/B-checks/b6_concurrency.py`.

## 8.1 Two questions

- **Safety.** No thread uses a resource that it does not own, in any interleaving.
- **Progress.** The threads finish.

Neither implies the other. A kernel that hangs at once is safe. A tool must say which of the two it checked.

| Question                                           | Method                                             | Holds for                               | Cost               | Status                       |
| -------------------------------------------------- | -------------------------------------------------- | --------------------------------------- | ------------------ | ---------------------------- |
| One thread uses pages or DST that it does not hold | windows of that thread                             | all interleavings, all iteration counts | static analysis    | implemented in both backends |
| Early publish, early reuse, bank conflict          | event graph of one trace (Theorem C1)              | all interleavings of that trace         | linear per pair    | abstract check only          |
| Deadlock of a trace                                | one run (Theorem C1)                               | all interleavings of that trace         | linear             | abstract check only          |
| Deadlock for any number of iterations              | one balanced iteration (Theorem C3)                | all interleavings, all counts           | one iteration      | abstract check only          |
| Deadlock between kernels                           | acyclic channels and a capacity bound (Theorem C4) | all interleavings, any local order      | linear in channels | abstract check only          |

## 8.2 What the prototype checks: windows of one thread

A thread that waited for $`n`$ tiles holds them until it pops them, whatever the other threads do, because only the owner takes from a counter. So a per-thread analysis is sound for all interleavings. This covers a missing wait, a use beyond the waited count, a pop of more tiles than were waited for, and packing without a reservation.

Both new backends find all 14 seeded window violations. The LLK Sanitizer finds none of them. The current static checker finds 4 and reports 2 correct threads. See [12](12-experimental-results.md).

It does not cover the balance between threads. A kernel that waits, uses and pops correctly can still hang because its producer pushes too little.

## 8.3 Model

Synchronization on Tensix consists of counters with threshold waits.

| Mechanism                         | Taken by the producer           | Taken by the consumer  | Source                                 |
| --------------------------------- | ------------------------------- | ---------------------- | -------------------------------------- |
| Circular buffer                   | free pages                      | available pages        | [S] `dataflow_api.h`, `llk_io_*.h`     |
| DST sections, semaphore MATH_PACK | $`\mathit{Max}-\mathit{Value}`$ | $`\mathit{Value}`$     | [S] `cmath_common.h`, [I] `SEMWAIT.md` |
| NoC transactions                  |                                 | completed transactions | [S] `noc_nonblocking_api.h`            |
| Instruction queue                 | free entries                    | queued instructions    | [I]                                    |
| SrcA and SrcB banks               | free banks                      | valid banks            | [I]                                    |

Hypotheses:

- **(H1)** Every thread executes a fixed finite sequence. Its branches do not depend on timing.
- **(H2)** One thread waits on or takes from a counter, and one thread gives to it.
- **(H3)** Waits are thresholds $`c\ge n`$.

## 8.4 Results

**Theorem C1 (one run decides).** [P] Under (H1) to (H3), all maximal runs of a trace set execute the same events and end in the same state. The runs are the linear extensions of one event graph. The set deadlocks iff the graph has a cycle or a wait without a sufficient give. Two conflicting accesses can be adjacent iff neither reaches the other in the graph.

*Idea of the proof.* Take the first event of any run that a maximal run lacks. Its thread stands right before it. Nobody else takes from the counter it waits for, so the counter is at least as large as when the event fired. So the event is enabled, which contradicts maximality.

This makes exploration of interleavings unnecessary in this class. For general semaphores the ordering question is NP-complete. The single owner removes that difficulty, and **a checker must verify (H2) on the trace and refuse otherwise**.

**Theorem C2 (source order).** [P] If executing all actions of the three compute threads in source order never blocks, every maximal run completes. The converse is false, so a blocked source order is no alarm. Instruction queues can be ignored for progress, but not for safety.

**Theorem C3 (unbounded iterations).** [P] If one iteration returns every counter to at least its start value, then any number of iterations completes in every interleaving. If each iteration gives exactly what it takes, $`N`$ iterations complete iff one does.

A body that leaks one credit per iteration completes for the first few iterations and hangs later. **Tests with few tiles miss such leaks, and one symbolic iteration finds them.**

**Theorem C4 (networks).** [P] Let the undirected channel graph be a forest, and let the producer of each channel move $`n`$ and the consumer $`k`$ pages at a time. If every capacity satisfies

```math
C \ge n + k - \gcd(n,k),
```

no run deadlocks, whatever the order in which threads serve their channels. For one channel the bound is exact.

Most compute kernels are not forests, since a reader usually feeds two inputs. Theorem C3 on one period of the composed system covers those.

**Proposition C5 (DST sections).** [P] MATH and PACK never access the same DST bank at once. If MATH runs $`m`$ and PACK $`p`$ sections, both complete iff $`p\le m\le p+B`$ for $`B`$ banks, and the next initialization returns iff $`p=m`$. One section that is committed and never packed therefore hangs in a **later** call.

## 8.5 Evidence

| Check                                        | Systems                    | Result                                                  |
| -------------------------------------------- | -------------------------- | ------------------------------------------------------- |
| Theorem C1 against complete exploration      | 20,000                     | no disagreement (9,807 deadlocks, 7,901 with races)     |
| Theorem C2, converse                         | 20,000                     | 2,958 systems block in source order and complete anyway |
| Theorem C3 for 1 to 5 iterations             | 20,000                     | no disagreement (4,636 deadlocks)                       |
| Theorem C4 on random forests                 | 20,000                     | 0 deadlocks                                             |
| Theorem C4 with one page less than the bound | 20,000                     | 9,780 deadlocks                                         |
| Capacity bound for one channel               | 268 sizes, all $`n,k\le8`$ | exact                                                   |

These are abstract systems. They test the theorems and not the claim that the hardware behaves like the model.

Each hypothesis is needed. In 20,000 random systems per row, the verdict depended on the schedule in:

| Dropped hypothesis | Systems | Where it occurs in TT-Metal [S]            |
| ------------------ | ------- | ------------------------------------------ |
| one owner          | 706     | two readers of one circular buffer         |
| threshold waits    | 1,715   | `noc_semaphore_wait` compares with `!=`    |
| fixed control flow | 174     | polling with `cb_pages_available_at_front` |

## 8.6 When may one thread be analyzed alone?

The static backend analyzes one thread. This is assumption (I) of [04](04-formal-foundations.md).

**Proposition C6.** [P] If every field is written by one thread only, and the thread's rules read only its own fields, then its state and verdicts are the same in every interleaving.

A field written by another thread needs one of three arguments: the write is ordered with all uses, every write preserves what the reader assumes, or the field is unknown. A mutex alone is not enough. `REG_RMW` protects neighbouring bits of a word, and does not order the write against the other thread's use of its own bits. **So ownership must be declared per bit field.**

## 8.7 Design

```mermaid
flowchart TD
    A["Per thread<br/>windows, exit obligations"] --> B["Per compute kernel<br/>same branches, one balanced iteration"]
    B --> C["Per program<br/>repetition counts, capacities"]
    M["Monitor<br/>records gives and waits"] --> G["Offline event graph<br/>of one trace"]
    HOST["Host program<br/>arguments, buffer sizes"] --> C
    A -. "safety, all interleavings" .-> R["Verdict with its scope"]
    B -. "progress, all counts" .-> R
    C -. "progress of the program" .-> R
    G -. "races and hangs of this trace" .-> R
```

1. **Per thread.** Exists.
2. **Per compute kernel [R, next step].** Prove that the three threads take the same branches, then compare the counters after one iteration of each loop. It needs no host information. Its result is a statement about any number of tiles.
3. **Per program [H].** Needs buffer capacities and runtime arguments from the host. A kernel tool can state the relation, for example that a reader must run eight times as often as the compute loop. It cannot prove it.
4. **Monitor [H].** Recording the gives and waits of one run gives a graph that also decides the other interleavings of that trace. A plain assertion cannot do that.

The contracts need no new language element for steps 2 and 4. `Open`, `Close` and `Drop` already name the counter and the amount. Missing is the **give** of the other side (push, commit), which would be one more hook in four functions.

## 8.8 Not covered

- Polling, equality waits without a proved invariant, counters with several takers, data-dependent branches. **A tool must name these and refuse, and must not count them as passed.**
- SrcA and SrcB balance. The theorem applies, but the number of banks that each operation sets and clears was not derived. **Open.**
- Fairness, livelock and timing.
- Memory order in L1 and the NoC, for example a posted write that a semaphore increment overtakes. No source used here defines it.

A bounded exploration of a few tiles is testing. It is not a proof that a kernel cannot deadlock, and the results above do not turn it into one unless their hypotheses are checked.
