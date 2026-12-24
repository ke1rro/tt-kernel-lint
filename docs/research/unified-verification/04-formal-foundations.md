# 4. Formal foundations

Question: **what does a verdict mean, and under which assumptions is it true?** This chapter states the definitions and theorems. Complete proofs, mutant experiments and counterexamples are in [working/B-formal-foundations.md](working/B-formal-foundations.md) with raw results in `results/B-checks/`. The [formal report](FORMAL_RESEARCH_REPORT.md) repeats the central proofs.

Two statements are kept apart everywhere.

- **Consistency (Layer 1):** the static analysis and the monitor agree about the *contract*. This can be proved.
- **Hardware meaning (Layer 2):** the contract describes the *chip*. This rests on assumptions that can be tested but not proved.

## 4.1 Contracts

A finite set of fields $`F`$ with carriers $`T_f`$ gives states $`\Sigma=\prod_f T_f`$. A carrier may contain the ghost value $`\mathsf{unset}`$, "no event of this run established $`f`$". An event $`e=op(\vec a)`$ on one thread and architecture has a contract, a finite list of cases $`c=(\mathrm{when}_c,\mathrm{En}_c,\mathrm{Req}_c,\mathrm{upd}_c)`$.

```math
\llbracket e\rrbracket(\sigma)=
\begin{cases}
\{\mathsf{hole}\} & \text{no case applies}\\
\{\mathsf{wait}\} & \text{a case applies and }\sigma\notin\mathrm{En}_c\\
\{\mathsf{ok}\}\times R_c(\sigma) & \sigma\in\mathrm{En}_c\cap\mathrm{Req}_c\\
\{\mathsf{viol}\}\times \Pi(c,\sigma) & \sigma\in\mathrm{En}_c\setminus\mathrm{Req}_c
\end{cases}
```

This separates the three things the assignment asks to distinguish.

| Situation             | Outcome           | Example                                 |
| --------------------- | ----------------- | --------------------------------------- |
| State transition      | $`\mathsf{ok}`$   | `init` seats an operation               |
| Verification failure  | $`\mathsf{viol}`$ | `execute` with another operation seated |
| No enabled transition | $`\mathsf{wait}`$ | `cb_wait_front` on an empty buffer      |
| Specification gap     | $`\mathsf{hole}`$ | no case for these arguments             |

An operation without a contract is **havoc** on its footprint, or on the whole unit if the footprint is unknown. It is never identity. With identity, exhaustive exploration finds wrong verdicts in both directions (212 of 16,000 transitions). With havoc it finds none of 12,800 [E-host].

**Lemma 1.** The set of sites that can be the *first* violation does not depend on what happens after a violation (halt, continue or havoc). [P]

**Lemma 2.** A requirement may read a shared field only through a predicate that other threads cannot invalidate, such as "at least $`n`$ pages are available to the only consumer". Then sampling on arrival and on firing agree. [P]

## 4.2 One rule text, two value domains

Rules are branch-free programs over load, assign, reset, comparison and conjunction. The monitor runs them on $`D_m=T\uplus\{\mathsf{unset},?\}`$, the static analysis on

```math
D_s=\{\mathsf{unset},?\}\uplus\mathrm{Const}(T)\uplus\mathrm{Sym}(\mathit{SSA})\uplus\{\mathrm{AtLeast}(n)\mid n\ge1\}.
```

$`\rho`$ maps each SSA name to its current value and $`\gamma_\rho`$ gives the meaning of a static value. Verdicts are ordered by information, $`\mathsf{unk}\sqsubset\mathsf{ok}`$ and $`\mathsf{unk}\sqsubset\mathsf{viol}`$.

**Theorem 2 (one step).** If every static operator over-approximates the monitor's operator, one rule run in both domains on related states gives related states, and the static verdict is $`\sqsubseteq`$ the monitor's verdict. [P] *Idea:* induction over the rule text. Without branches both runs execute the same instructions.

**Theorem 3 (consistency).** Let $`P(\ell)`$ be the partitions computed for site $`\ell`$ and

```math
V(\ell)=\begin{cases}\mathsf{dead}&P(\ell)=\emptyset\\ \mathsf{ok}&\text{all partitions ok}\\ \mathsf{viol}&\text{all partitions violated}\\ \mathsf{possible}&\text{some but not all violated}\\ \mathsf{unknown}&\text{otherwise.}\end{cases}
```

Under trace inclusion (T), argument parity (A), equal entry (E), rule parity (R) and symbol discipline (K): $`V=\mathsf{ok}`$ implies the monitor accepts every visit, $`V=\mathsf{viol}`$ that it rejects every visit, and $`V=\mathsf{dead}`$ that there is no visit. [P]

Three consequences for a tool:

- Only "ok" and "violated **if reached**" may be reported as facts.
- If the monitor reports where the static analysis said ok, the fault is in a frontend, in coverage or in the implementation. It is **never** the contract, because both share it.
- Agreement is therefore no evidence that the contract is right.

**Theorem 4 (kill discipline).** Comparing symbols is sound if every redefinition of a value first removes it from all fields and facts, $`\phi`$ nodes are one parallel assignment, comparison is by name, and the value is not undefined. [P] Each condition is necessary: dropping one produced wrong verdicts in 11 to 572 of 20,000 random programs [E-host].

**Lemma 3 (freshness).** Reasoning about *how* a value was computed is allowed only at points that its definition dominates. [P]

These two were the most useful results in practice: about half of the unsound cases that the reviews found in the implementation violate one of them ([12](12-experimental-results.md)).

**Theorem 5 (residual monitor).** Checks at sites with $`V=\mathsf{ok}`$ can be removed without changing any report. State updates may be removed only if no later check reads the field. [P]

## 4.3 Termination, cost and the partition cap

**Theorem 6.** "Any cap terminates" is false: a cap that merges non-monotonically cycled in 38 of 20,000 random programs. If a point is joined into one partition after $`k`$ changes and stays joined, it changes at most $`k+h+1`$ times, where $`h`$ is the number of tracked fields and facts. [P]

$`\mathrm{AtLeast}`$ breaks the bound on $`h`$, because $`\mathrm{AtLeast}(n)\sqsubset\mathrm{AtLeast}(n-1)\sqsubset\cdots`$ is as long as the count. The solver therefore **widens** to unknown after 16 weakenings of a joined point. A loop that releases one of 100,000 tiles per iteration needed 100,006 transfers before and needs 87 now [E-host].

**Theorem 7.** A cap can turn a decided site into an undecided one, but never ok into violated or the reverse. [P]

With $`E`$ edges, $`n`$ events, $`F`$ fields, cap $`k`$ and $`C\le k+h+1`$ changes per point:

```math
\text{time } O\big(C\,k\,(nF+E\,k\,h)\big),\qquad \text{memory } O(\text{blocks}\cdot k\cdot h).
```

Inlining is outside this bound and can be exponential in call depth.

## 4.4 What GEN/KEEP can express

Let $`\alpha_I`$ map a set of states to its marginals, and $`A_{a,v}`$ be the pre-states from which field $`a`$ can become $`v`$. A *rectangle* is a product of per-field sets.

**Theorem 9.** An exact transformer on marginals exists iff the complement of every $`A_{a,v}`$ is a rectangle, equivalently iff every $`A_{a,v}`$ is a union of conditions on one field each. [P]

**Theorem 11.** "Some state violates $`\mathrm{Req}`$" can be decided exactly from marginals iff $`\mathrm{Req}`$ is a conjunction of single-field conditions. [P]

Both are confirmed by complete enumeration on four small state spaces. They settle three questions.

| Question                           | Answer                                                                                          |
| ---------------------------------- | ----------------------------------------------------------------------------------------------- |
| What fails for operand snapshots?  | not the copy at `init`, which is exact. The later guard `snapshot = operand` is not a rectangle |
| When is the current engine enough? | operation identity, dirty flags, one-field requirements                                         |
| What needs partitions?             | equality of two fields, correlated branches, anything after a filter such as a branch or a wait |

**Theorem 13 (eligibility).** For a contract with finite carriers it is decidable, by enumerating the fields that an update reads, whether each effect is `gen`, `kill`, `keep`, `matrix` or `correlated`. [P] A tool can thus choose the cheapest sound backend per event. An unknown argument used by *two* events is the exception: each event looks eligible alone, and the pair is not.

**Proposition 12.** GEN/KEEP summaries need at most $`d+2`$ sweeps for loop-connectedness $`d`$. [P, given a cited lemma]

## 4.5 From the contract to the chip

**Theorem 8.** With contract correctness (C), coverage of all writes (V), non-interference of other threads (I), sequential configuration effects (S), a binary that follows the analyzed control flow (B) and a correct entry state (H): $`V(\ell)=\mathsf{ok}`$ implies that every execution of $`\ell`$ starts in a state that satisfies its requirement. [P]

| Assumption | Can a tool discharge it?                       | What this study did                                                                     |
| ---------- | ---------------------------------------------- | --------------------------------------------------------------------------------------- |
| T, B       | refutable by replaying traces                  | no missed slot on 912 executed contexts, but only 22 slots were reported at all [E-sim] |
| A, R       | yes                                            | conversion through the same header, one rule text                                       |
| K          | by review and tests                            | twelve defects found by review and fixed, U1 to U12 in [12](12-experimental-results.md) |
| V          | partly, writes without a contract become havoc | footprint comparison lists them, off by default because of its cost                     |
| C          | no, only its frame can be audited              | register cases on two simulators and a card                                             |
| I          | partly, bit footprints per thread              | disjoint in all shared words of 126 kernels [E-host]                                    |
| S, H       | no                                             | assumed                                                                                 |

The converse, "violated implies a hardware failure", needs in addition that the requirement is *necessary*. Without it a violation is an API-policy finding.

**Theorem 15 (frame audit).** Let $`W^\uparrow(e)`$ over-approximate the bits an operation writes and $`\mathrm{supp}(f)`$ be the bits a field reads. If $`W^\uparrow(e)`$ misses the support of every field outside $`\mathrm{Mod}(e)`$, the frame is right. "Havoc every field that $`W^\uparrow(e)`$ touches" is correct for any operation, even one nobody modeled. A trace that changes an unlisted field proves the contract wrong. [P]

This gives the validation method of [13](13-validation-and-benchmarking.md): static extraction proves frames, traces refute contracts, and neither can prove that an update writes the *right value*.

## 4.6 What internal checks cannot find

Totality, disjointness, invariants and reachability of a contract are decidable here. Run on the linter's YAML, they found one harmless anomaly and **none** of its three known wrong entries, because those are internally consistent. Internal checks measure hygiene, not correctness.
