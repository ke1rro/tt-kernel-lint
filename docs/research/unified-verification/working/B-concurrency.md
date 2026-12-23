# B. Concurrency

Labels, path abbreviations and notation follow `B-formal-foundations.md`. Check: `results/B-checks/b6_concurrency.py`, raw output `b6_concurrency.json`.

**Two different questions.** *Safety*: no thread uses a resource it does not own, in any interleaving. *Progress*: the threads finish. A safety proof says nothing about progress, since a kernel that hangs at once is safe. The results below are stated separately for each.

**Summary**

| Question                                      | Method                                                  | Holds for                               | Cost                             |
| --------------------------------------------- | ------------------------------------------------------- | --------------------------------------- | -------------------------------- |
| One thread uses pages or DST it does not hold | Credits per thread (foundations 6.6)                    | All interleavings, all iteration counts | As the static analysis           |
| Early publish, early reuse, bank conflict     | Event graph of one trace (Theorem 1)                    | All interleavings of that trace         | Linear in events per thread pair |
| Deadlock                                      | One run of that trace (Theorem 1)                       | All interleavings of that trace         | Linear in events                 |
| Deadlock for any number of iterations         | One iteration that returns the counters (Theorem 3)     | All interleavings, all counts           | One iteration                    |
| Deadlock between kernels                      | Acyclic channel graph plus a capacity bound (Theorem 4) | All interleavings, any local order      | Linear in channels               |

Polling, equality waits, several consumers of one counter, and control flow that depends on timing are **outside** all of these except the credits.

## 1. The model

Hardware synchronization in this stack is counters with threshold waits.

| Mechanism                         | Counter owned by the producer                             | Counter owned by the consumer                                        | Source                                                                                            |
| --------------------------------- | --------------------------------------------------------- | -------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------- |
| Circular buffer                   | free pages: `cb_reserve_back` waits, `cb_push_back` takes | available pages: `cb_wait_front` waits, `cb_pop_front` takes         | [S] `API/dataflow/dataflow_api.h`, `llk_io/llk_io_unpack.h`, `llk_io_pack.h`                      |
| DST halves, semaphore `MATH_PACK` | `Max - Value`: `SEMWAIT` on max waits, `SEMPOST` takes    | `Value`: `SEMWAIT` on zero waits, `SEMGET` takes                     | [S] `WHL/common/inc/cmath_common.h:234`, `WHL/llk_lib/llk_pack_common.h:26`, [I] `ISA/SEMWAIT.md` |
| NoC reads and writes              |                                                           | completed transactions: barrier waits until all issued ones are done | [S] `noc_nonblocking_api.h:461`                                                                   |
| Instruction queue of one TRISC    | free entries: the RISC core stalls when full              | queued instructions: the coprocessor thread                          | [I]                                                                                               |
| SrcA and SrcB banks               | free banks: unpacker                                      | valid banks: FPU                                                     | [I]                                                                                               |

Every NoC transaction is an extra thread: it waits for *issued*, accesses L1, then gives *done*. It models hardware, so progress needs the assumption that every issued transaction completes.

Actions of a thread: $`\mathrm{wait}(c,n)`$ blocks until $`c\ge n`$. $`\mathrm{take}(c,n)`$ does the same and subtracts $`n`$. $`\mathrm{give}(c,n)`$ adds $`n`$. $`\mathrm{read}(x)`$ and $`\mathrm{write}(x)`$ access a memory page or DST bank.

**Hypotheses.**

- **(H1)** Each thread executes a fixed finite sequence. Branches and loop counts do not depend on timing.
- **(H2)** Only one thread waits on or takes from a counter, its *owner*. Only one thread gives to it.
- **(H3)** Waits are thresholds $`c\ge n`$.

(H2) holds for circular buffers used by one producer and one consumer, and for `MATH_PACK`. It fails when both data-movement cores issue on the same NoC with shared counters, and for a NoC semaphore that several cores increment (one owner, many givers).

`SEMWAIT` does not consume, so repeating `tile_regs_wait` is harmless. The wait and the take are separate events. A `SEMGET` at zero is non-contractual on Wormhole and Blackhole ([I] `ISA/SEMGET.md`), it does **not** wait there. The model's blocking take hides this, so "every take is covered by an earlier wait of the same thread" must be checked separately. That is exactly the credit analysis.

## 2. One run decides all interleavings of a trace

**Event graph $`G`$.** Vertices are all actions. Edges: program order, and for each wait or take of $`n`$ after $`T`$ units were already taken, an edge from the **first** give after which the giver has supplied at least $`T+n-\mathit{initial}`$ units. If no such give exists, the event is *blocked*.

**Theorem 1.** [P]

1. Under (H1), (H3) and a single owner per counter, all maximal runs execute the same set of events and end in the same state of counters and positions. Hence either every maximal run completes or none does.
2. Under (H1)–(H3), the finite runs are exactly the linear extensions of the down-closed sets of $`G`$ that contain no blocked event. The trace set deadlocks iff $`G`$ has a blocked event or a cycle.
3. Under (H1)–(H3), two conflicting accesses of different threads can be executed back to back in some run iff both are executable and neither reaches the other in $`G`$.

*Proof.* (1) Let $`r`$ be maximal and $`r'`$ any run. Suppose some event of $`r'`$ is not in $`r`$, and take the first, $`e`$ of thread $`p`$. The earlier events of $`p`$ are in $`r`$, because they precede $`e`$ in $`r'`$. So $`p`$ stands before $`e`$ at the end of $`r`$. If $`e`$ waits on $`c`$, then $`p`$ owns $`c`$, so the amount taken from $`c`$ is the same at both points, and $`r`$ contains every give that preceded $`e`$ in $`r'`$. Hence $`c`$ is at least as large as when $`e`$ fired, so $`e`$ is enabled after $`r`$, contradicting maximality. Thus $`r'\subseteq r`$, and two maximal runs are equal as sets. The state is a function of the set.
(2) An event is enabled iff its predecessor in the thread has run and the total given is at least $`T+n-\mathit{initial}`$. With one giver this holds iff the give named by the edge has run. So a sequence is a run iff every event comes after its predecessors in $`G`$.
(3) Accesses have program-order edges only, so a path from $`a`$ to an access $`b`$ of another thread contains a further event. That event runs between them, so they are never adjacent. Conversely, if they are incomparable, the predecessors of $`a`$ and $`b`$ without $`a`$ and $`b`$ form a down-closed set. Run it, then $`a`$, then $`b`$. $`\square`$

*Checked:* 20,000 random systems of 2 to 4 threads, explored completely. Final state, deadlock verdict and the full set of races agree with one run and one graph in every case (9,807 deadlocks, 7,901 with races).

**Consequences.** Exploring interleavings is unnecessary in this class. The four variants of `docs/pipeline.py` need one graph of 25 to 27 events each, while the explorer visits 29 to 581 states of my encoding. The verdicts agree: correct, early publish without the read barrier, early reuse without the write barrier, stuck with a missing push.

**Why this is cheap here.** With general semaphores the question whether two events of a trace can be reordered is NP-complete, already for two semaphores ([L-full], Klein, Lu, Netzer, `B-related-work.md` [15]). There any process may give or take, so a wait can be served by different gives. (H2) fixes which give serves which take, and that is what makes one linear pass sufficient. A checker must therefore verify (H2) on the trace and refuse to answer otherwise.

**What it does not say.** It covers *one* trace: fixed counts, fixed branches, fixed arguments. "No deadlock in the traces we ran" is testing. Theorems 3 and 4 are the unbounded statements.

**Each hypothesis is needed.** In 20,000 random systems per row, the number where the deadlock verdict depends on the schedule, so that one run is misleading:

| Dropped       | Systems | Smallest                                   | Where it occurs                                                                                   |
| ------------- | ------- | ------------------------------------------ | ------------------------------------------------------------------------------------------------- |
| Single owner  | 706     | A takes 2, B waits for 1, C gives 2        | Two readers of one CB                                                                             |
| Thresholds    | 1,715   | A waits for $`c=2`$, B increments past it  | `noc_semaphore_wait` compares with `!=`, `noc_semaphore_wait_min` with `<` ([S] `dataflow_api.h`) |
| Fixed control | 174     | Poll, then wait only if the page was there | `cb_pages_available_at_front`, `cb_pages_reservable_at_back`                                      |

**Equality waits can be repaired.** [P] If the counter never exceeds the target while its owner waits for equality, equality and threshold agree. The usual handshake, wait for $`N`$ receivers, reset to 0, signal, has this property when each receiver increments once per round and only after the previous signal. That is an invariant to **prove**, not to assume. The NoC read barrier compares completed with issued by `==` and is safe for the same reason, as long as only this core issues on that counter.

## 3. Compute threads: projections of one source

UNPACK, MATH and PACK are compiled from one source, each keeping its own actions. The dataflow kernels are separate programs.

**Theorem 2 (source order).** [P] If executing all actions in source order never blocks, given a schedule of the other kernels, then every maximal run completes. *Proof.* That execution is a complete run. Apply Theorem 1(1). $`\square`$

The converse is false: in 2,958 of 20,000 random projected systems source order blocks although all runs complete. So if source order blocks, fall back to a run in dependency order, not to an alarm.

The theorem needs the three threads to take the **same** branches. That is a separate obligation: conditions must be build constants, runtime arguments, or loop counters, not data that one thread read from L1 or a mailbox, and not `#ifdef TRISC_PACK`-style code. If MATH commits $`m`$ sections and PACK releases $`p\neq m`$, see section 5.

**Theorem 2' (instruction queues may be ignored for progress).** [P] Split each TRISC thread into the RISC program and its coprocessor instructions, joined by a queue of depth at least 1. If the **unsplit** model completes, the split one does. *Proof.* Executing the split program in the unsplit order, issue directly followed by execute, keeps at most one entry in the queue, so it never blocks. It is a complete run, apply Theorem 1(1). Every counter must still have one owner after the split. $`\square`$

The unsplit model is **not** valid for safety, and its deadlocks may be spurious. In 20,000 random systems: 0 completions refuted by the split model, 9 spurious deadlocks, 34 systems whose races appear only after the split. So use the simple model to prove progress, and the split model for ordering between RISC register writes and queued instructions.

## 4. Unbounded iteration counts

**Theorem 3.** [P] Let the threads execute $`b_p^N`$ for a common $`N\ge1`$, single owner per counter.

1. If one iteration started with counters $`x`$ completes with counters $`x'\ge x`$, then all $`N`$ iterations complete, for every $`N`$ and every interleaving, including those that overlap iterations.
2. Let in addition each counter have one giver, and let each iteration give exactly what it takes. Then $`N`$ iterations complete **iff** one does.

*Proof.* (1) A run stays a run if counters are larger. So iterations can be executed one after the other, which is a complete run. Apply Theorem 1(1). (2) Suppose one iteration does not complete. By Theorem 1(2) its graph has a cycle or a blocked event. *Cycle:* the first iteration inside the $`N`$-fold trace has the same events and the same edges, since the edge goes to the first sufficient give, so the cycle remains. *Blocked:* some event needs more units than $`\mathit{initial}`$ plus one iteration's gives $`D`$. In the last iteration the same event needs $`(N-1)D`$ more, while all gives together supply $`ND`$. It is blocked there. $`\square`$

*Checked:* 20,000 random balanced bodies, $`N=1,\dots,5`$, no disagreement (4,636 deadlock). An unbalanced body that leaks one credit per iteration completes for $`N\le3`$ and hangs from $`N=4`$. This is why testing with few tiles misses leaks.

**Different loop counts.** A reader that pushes 1 page per iteration and a compute loop that pops 8 have no common $`N`$. Take as one iteration the smallest numbers of local iterations $`q_p\ge1`$ that balance every channel, and check that every total count is a common multiple. This is the repetition vector of synchronous dataflow [L-abs], and Theorem 3 corresponds to its periodic schedules. If counts are symbolic, the obligation $`N_{reader}=8N_{compute}`$ is a relation between runtime arguments of different kernels. The host program must supply it. A kernel-only tool can **state** it but not prove it.

**Prologue and epilogue.** If the prologues complete, then the body returns the counters, then the epilogues complete, everything does (one more use of Theorem 1). This is sufficient only: a prologue may legitimately wait for a page that the other thread's loop delivers.

**How to use it.** For one loop, substitute the first iteration, run it once, compare the counters. The proof covers all $`N`$. It is an induction over the body, not a bounded exploration.

## 5. DST sections

Bank $`i\bmod B`$ is written by MATH's section $`i`$ and read by PACK's section $`i`$, with $`B=1`$ (`SyncFull`) or $`B=2`$ (`SyncHalf`), and $`\mathit{Max}=B`$ ([S] `WHL/llk_lib/llk_math_common.h:105-124`).

**Proposition 5.** [P] Let MATH run $`m`$ sections (acquire, write, commit) and PACK $`p`$ sections (wait, read, release), in program order and with the bank changed once per section on each side.

1. *Safety.* No bank is accessed by both threads at once.
2. *Progress.* PACK completes iff $`p\le m`$, MATH iff $`m\le p+B`$. If both complete, the semaphore holds $`m-p`$, so the next `_llk_math_pack_sync_init_`, which spins until it is 0, returns iff $`p=m`$.

*Proof.* (1) MATH in section $`i`$ has $`i\le(\text{released})+B-1`$. PACK in section $`j`$ has $`j<(\text{committed})\le i`$ and has released $`j`$ sections, so $`i\le j+B-1`$. Together $`0<i-j\le B-1`$, so $`i\not\equiv j\pmod B`$. (2) The $`j`$-th wait needs $`j`$ commits, the $`i`$-th acquire needs $`i-B`$ releases. MATH commits at least $`\min(m,p+B)\ge\min(m,p)`$ sections, which is all that PACK can wait for. $`\square`$

*Checked* by complete exploration for 6 sections. Leaving out the bank change gives 5 races, releasing before packing 4. One section that is committed and never packed completes and hangs only in the next initialization. That is a **delayed** failure: the defect and the symptom are in different calls. Firmware sets the semaphore only in `device_setup`, not per kernel (`hw/firmware/src/tt-1xx/brisc.cc:206-262` [S]), so the symptom may even move to the next kernel [R, not tested].

What the contract needs: exit obligation "no section held, commits equal releases", checked per thread by the credit analysis and across MATH and PACK by the balance of one iteration.

**SrcA and SrcB.** The same structure: UNPACK sets banks valid, the FPU clears them. An `execute` whose UNPACK part delivers a different number of banks than its MATH part consumes is an unbalanced body and hangs after a few tiles. Applying Theorem 3 needs per-operation counts of banks set and cleared. I did not derive them, so this instance is **open**.

## 6. Kernels connected by circular buffers

Vertices are threads, edges are channels. On each channel the producer always moves $`n`$ pages at a time and the consumer $`k`$, each page group is waited for before it is moved, totals are equal, and a thread may do anything on *other* channels in between, including holding pages.

**Theorem 4.** [P] If the undirected channel graph is a forest (in particular at most one channel between two threads) and every capacity satisfies $`C\ge n+k-\gcd(n,k)`$, no run deadlocks, whatever the order in which each thread serves its channels.

*Proof.* Consider a stuck state. Every unfinished thread is blocked on one channel. If the consumer is blocked, fewer pages than the total were pushed, so the producer is unfinished. If the producer is blocked, the buffer holds more than $`C-n\ge0`$ pages, so the consumer is unfinished. So "blocked on" maps every stuck thread to a stuck neighbour. Following it in a finite graph gives a cycle, and in a forest that can only be two threads blocked on the **same** channel. Then its occupancy $`o`$ satisfies $`o<k`$ and $`C-o<n`$. All amounts are multiples of $`g=\gcd(n,k)`$, so $`o\le k-g`$ and $`C<n+k-g`$, a contradiction. $`\square`$

The bound is exact for one channel: for all $`n,k\le8`$ and all capacities, completion coincides with $`C\ge n+k-g`$ (268 cases). The two-actor bound is known in the dataflow literature, see `B-related-work.md`.

*Checked:* 20,000 random forests with random local orders, 0 deadlocks. With capacity one less, 9,780 deadlock. With one extra channel, 11,568 deadlock.

**The restriction is severe.** Most real kernels are not forests:

- *Two inputs from one reader.* Reader pushes twice to A (capacity 1), then to B. Compute waits for B first. Deadlock, with no fault in any single kernel. The example kernel has this shape, and is safe because both sides serve the channels in matching order. Theorem 3 proves that, Theorem 4 cannot.
- *Intermediate buffers.* PACK feeds UNPACK of the same kernel, which closes a cycle with MATH.

So Theorem 4 fits single-input pipelines and coarse checks at program level. Otherwise use Theorem 3 on one period of the composed system.

**Two more conditions, outside the counter model.** A request larger than the capacity never returns. And `cb_push_back` wraps the pointer only on exact equality with the end of the buffer ([S] `dataflow_api.h:216-223`, guarded by an `ASSERT`), so the group size must fit the buffer exactly. Both are checks on constants.

## 7. When is a per-thread configuration analysis valid?

The static analysis of foundations sections 3 to 6 looks at one thread. This is assumption (I).

**Proposition 6.** [P] Suppose thread $`t`$ executes a fixed sequence of events with fixed arguments, every field is written by one thread only, and requirements and updates of $`t`$ read only fields that $`t`$ writes. Then thread $`t`$'s field values and verdicts at its $`i`$-th event are the same in every interleaving, and equal to those of $`t`$ alone. *Proof.* Induction on $`i`$: no other thread changes a field that $`t`$ reads. $`\square`$

If another thread $`u`$ writes a field $`f`$ that $`t`$ reads, three options are sound:

1. *Order.* Show in $`G`$ that $`u`$'s write is ordered with all of $`t`$'s uses, and treat it as an event of $`t`$ at that place.
2. *Stability.* Show that every write by $`u`$ preserves what $`t`$ assumes, for example because both write the same value. This is the interference freedom of Owicki and Gries, or a rely condition [L?].
3. *Havoc.* Treat $`f`$ as unknown in $`t`$.

A mutex does not help by itself. `REG_RMW` makes a read-modify-write of a shared word atomic, so that neighbouring **bits** are not lost. It does not order the update against the other thread's *use* of its own bits. Ownership must therefore be stated per bit field, and the footprints compared at that granularity.

## 8. Recommended split

1. **Per thread, always:** credits for CB pages and DST, exit obligations. Safety for all interleavings and counts.
2. **Per compute kernel:** same branches in the three threads, then balance and one run of each loop body (Theorems 2 and 3).
3. **Per program, if host information is available:** repetition counts, capacities, one period of the composed graph. Theorem 4 where it applies.
4. **Report as out of scope,** by name: polling, equality waits without an invariant, shared NoC counters, multi-core handshakes with several givers (Theorem 1(1) still holds for these if the waits are thresholds), data-dependent branches.
5. **Runtime monitor:** record the give and wait events of a run and build $`G`$ offline. One recorded trace then detects races and hangs of *other* interleavings of the same trace, which a plain assertion cannot.

Not covered: fairness, livelock, timing, and memory ordering inside L1 and the NoC (a posted write overtaking a semaphore increment, or a stale cached L1 read, which `invalidate_l1_cache()` in the wait loops guards against [S]). These need an ordering model of the hardware, which no source here provides.
