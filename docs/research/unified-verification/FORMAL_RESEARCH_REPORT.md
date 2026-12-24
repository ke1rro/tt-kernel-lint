# Unified hardware protocol verification for Tenstorrent kernels

**Formal research report, 24 December 2026.** Study of TT-Metal `07fac6de536`, SFPI 7.90.0, ttsim `3006b5c`, tt-kernel-lint `4316f5f`.

## 1. Summary

**One set of contracts can drive both a static verifier and a runtime monitor for Tensix compute kernels.** The rule text is identical, 202 lines of C++. A prototype of both backends exists, was reviewed adversarially, and was run on two simulators, a Blackhole card and 5,766 compiled kernel contexts.

**The framework should be built, but it should not replace the LLK Sanitizer yet.** The static side is ready to become a second backend of tt-kernel-lint. The runtime side finds more than the sanitizer, but is larger and slower, and it has not run on Wormhole silicon.

The four results that matter most:

1. **Detection.** On 24 seeded lifecycle violations the shared contracts find 24 statically and 22 at run time. The sanitizer finds 15 on Wormhole and 13 on Blackhole, the current linter 14 with 19 false alarms. On 15 seeded window violations both new backends find 15, the sanitizer 0.
2. **Hardware evidence.** All 69 verdicts about shared SFPU registers agree with the output of the simulators and the card. One kernel computes wrong values **only** on the card, because simulator builds leave out the responsible instructions. The static analysis reports it.
3. **Agreement proves little.** The review found 12 defects that made a wrong kernel look right. In five cases the monitor was silent as well, in two of them because the shared contract itself was wrong. The production corpus revealed none of the twelve.
4. **Most kernels stay partly undecided.** Of 489 TTNN contexts on Wormhole, 115 are proved clean, 26 have a reported violation, and 348 keep at least one open check.

### 1.1 Evidence labels

| Label    | Meaning                                                     |
| -------- | ----------------------------------------------------------- |
| [S]      | read in source code of the pinned revisions                 |
| [I]      | stated in the ISA documentation                             |
| [E-host] | experiment on the host                                      |
| [E-sim]  | experiment on ttsim, Wormhole or Blackhole                  |
| [E-bh]   | experiment on a Blackhole p150b                             |
| [P]      | proved in this report, for the stated model and assumptions |
| [H]      | hypothesis                                                  |
| [R]      | recommendation                                              |

**No Wormhole silicon was available.** Every Wormhole result comes from the host or the simulator.

## 2. Answers to the research questions

| #   | Question                                            | Answer                                                                                                                                                                                                                                                                                 | Basis                                                     |
| --- | --------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------- |
| 1   | Is a unified framework justified?                   | **Yes.** The linter's YAML and the sanitizer's hooks describe the same facts and disagree. One rule text removes this class of error and costs less than keeping two.                                                                                                                  | sections 12, 13.2                                         |
| 2   | Can it supersede the sanitizer?                     | **In function yes, today no.** Size, speed, Wormhole silicon and the consent of its maintainers are missing. [07](07-runtime-verification-backend.md) lists six conditions.                                                                                                            | 13.6                                                      |
| 3   | Which checks are static, which dynamic?             | Static: seat, constant fields, teardown, windows with known counts, register ownership, instructions that a simulator omits. Dynamic: fields from run-time arguments, data-dependent loops, device registers. Both: everything whose values are known on some paths only.              | 13.2 to 13.5                                              |
| 4   | What is the source of truth?                        | Typed hooks and contracts in the LLK functions, with one rule text beside them.                                                                                                                                                                                                        | 12.1                                                      |
| 5   | Written, extracted, generated or hybrid contracts?  | **Hybrid.** Meaning is written by the LLK developer. Register sets are generated from compiled code and compared with it at every analysis.                                                                                                                                            | section 9                                                 |
| 6   | External DSL or embedded?                           | **Embedded C++.** No rule needed more. Reconsider with a third consumer.                                                                                                                                                                                                               | 12.5                                                      |
| 7   | Which mathematical model?                           | Contracts with four outcomes over finite typed fields, windows as counters, partitioned abstract interpretation with symbols, event graphs for threads.                                                                                                                                | sections 4 to 11                                          |
| 8   | What of GEN/KEEP survives?                          | The theory of exactness: it is enough for identity, dirty flags and single-field requirements. Snapshots, counts and correlated branches need partitions. The encoding itself is not needed beside the new solver.                                                                     | section 8                                                 |
| 9   | Which further domains are justified?                | Symbols (equal run-time arguments), lower bounds (waits), last-iteration facts (loops), register owners. Each has a kernel that needs it. Intervals, octagons and SMT have none.                                                                                                       | [06](06-static-verification-backend.md)                   |
| 10  | Can both sides share semantics without duplication? | **Yes.** Rules, windows, field types and hooks are the same files. Only value operators exist twice.                                                                                                                                                                                   | 6.1                                                       |
| 11  | How do LLK developers extend it?                    | State hooks in the new function, add a contract for windows and registers, add conformance kernels. No engine changes for a new operation. A new rule family needs a rule, a hook and a slot in each backend.                                                                          | [11](11-developer-workflow.md)                            |
| 12  | How are drift and missing support detected?         | The generator stops on changed text, footprints are compared at each analysis, functions without contracts are listed, unknown effects become unknown state. Wrong values in hooks are **not** detected.                                                                               | 12.4                                                      |
| 13  | Cost for other architectures?                       | Blackhole needed a target profile, one more repaired hook and its own derived register contracts. Rules and solver did not change. Quasar was not tried. Its semaphores wait where Wormhole's overflow, so its contracts differ and not only its values.                               | 13.8                                                      |
| 14  | What stays outside?                                 | Numerical accuracy, NoC memory order, timing, host configuration, deadlock between kernels, and state left by earlier programs.                                                                                                                                                        | sections 10, 11                                           |
| 15  | Smallest useful production version?                 | The IR backend with published hooks and window rules for Wormhole, behind a flag of tt-kernel-lint. No change in TT-LLK.                                                                                                                                                               | [15](15-migration-roadmap.md)                             |
| 16  | Which experiments must precede a replacement?       | A run on Wormhole silicon, a monitor not larger than the sanitizer, one release of parallel runs, a held-out set of kernels labelled by others, hook read-back.                                                                                                                        | section 16                                                |
| 17  | Which architecture is easiest to maintain?          | Shared contracts in the LLK headers. The overlay is a transition.                                                                                                                                                                                                                      | [10](10-architectural-alternatives.md)                    |
| 18  | Established or new?                                 | Typestate, property simulation, abstract interpretation, residual monitors and dataflow graphs are established. Candidates for a contribution are the shared rule text with refinement from decoded instructions, and the evidence on what agreement hides. **No novelty is claimed.** | [09](09-related-work.md), [16](16-research-directions.md) |

## 3. Notation

Theorems, lemmas and propositions keep the numbers of the working notes in `working/`, also used by [04](04-formal-foundations.md) and [08](08-concurrent-protocol-verification.md). Missing numbers belong to results that this report does not need.

| Symbol                                              | Meaning                                                                              |
| --------------------------------------------------- | ------------------------------------------------------------------------------------ |
| $`F`$, $`T_f`$                                      | finite set of fields, carrier of field $`f`$                                         |
| $`\mathsf{unset}`$, $`?`$                           | "no event of this run established the field" (a known fact), "not known" (ignorance) |
| $`\Sigma=\prod_{f\in F}T_f`$                        | concrete contract states, $`\mathsf{unset}\in T_f`$                                  |
| $`e=op(\vec a)`$                                    | event: an operation with arguments on one thread and architecture                    |
| $`\mathrm{En}`$, $`\mathrm{Req}`$, $`\mathrm{upd}`$ | enabling condition, requirement, simultaneous update of a contract case              |
| $`\mathrm{Mod}(c)`$                                 | fields that case $`c`$ may change; $`F\setminus\mathrm{Mod}(c)`$ is its frame        |
| $`D_m`$, $`D_s`$                                    | value domain of the monitor and of the static analysis                               |
| $`\rho`$                                            | map from each SSA name to its current run-time value                                 |
| $`\gamma_\rho(x)`$                                  | monitor values that the static value $`x`$ represents under $`\rho`$                 |
| $`d=(s,\varphi)`$                                   | partition: one abstract state $`s`$ with path facts $`\varphi`$                      |
| $`P(\ell)`$, $`V(\ell)`$                            | partitions and verdict at site $`\ell`$                                              |
| $`\sqsubseteq`$                                     | order: larger means less information for states, more information for verdicts       |

A *site* is a hook call in the fully inlined program. Two calls of one kernel function are two sites.

## 4. Concrete semantics

### 4.1 Contracts

A contract of an operation on one architecture is a finite list of cases $`c=(\mathrm{when}_c,\mathrm{En}_c,\mathrm{Req}_c,\mathrm{upd}_c)`$. An event has the transition relation

```math
\llbracket e\rrbracket(\sigma)=
\begin{cases}
\{\mathsf{hole}\} & \text{no case applies}\\
\{\mathsf{wait}\} & \text{a case applies and }\sigma\notin\mathrm{En}_c\\
\{\mathsf{ok}\}\times R_c(\sigma) & \sigma\in\mathrm{En}_c\cap\mathrm{Req}_c\\
\{\mathsf{viol}\}\times \Pi(c,\sigma) & \sigma\in\mathrm{En}_c\setminus\mathrm{Req}_c
\end{cases}
```

$`R_c(\sigma)`$ contains the states that agree with $`\mathrm{upd}_c(\sigma,\vec a)`$ on $`\mathrm{Mod}(c)`$ and with $`\sigma`$ on the frame. A field with update $`\mathsf{havoc}`$ may take any value. $`\Pi`$ is the policy after a violation: halt, continue, or havoc.

Four outcomes are needed, not two. A blocked `cb_wait_front` is not a failure. A missing case is an error of the specification. If a missing case were an empty relation, everything after it would look unreachable and therefore correct.

An operation **without a contract** havocs its footprint, or its whole unit if the footprint is unknown. It is never the identity.

**Lemma 1 (policy independence).** The set of sites that can be the first violation of a run does not depend on $`\Pi`$.

*Proof.* $`\Pi`$ is consulted only in states outside $`\mathrm{Req}`$. Up to the first such state, the relations coincide. $`\square`$

**Lemma 2 (stable requirements).** If $`\mathrm{Req}_c`$ reads only fields that no other thread changes while the event waits, evaluating it on arrival and on firing gives the same result.

*Proof.* The fields that it reads are unchanged between the two instants. $`\square`$

Lemma 2 fixes what a contract may say about shared state. "At least $`n`$ pages are available to their only consumer" is stable, because nobody else removes pages. "The semaphore is not at its maximum" is not stable.

### 4.2 The rules of the prototype

The state has one record for each execution unit $`u`$ and one record for windows and registers.

```math
\sigma_u=(\mathit{seat}_u,\ \mathit{live}_u,\ \mathit{duty}_u,\ \mathit{oper}_{u,\cdot},\ \mathit{snap}_{u,\cdot},\ \mathit{spec}_{u,\cdot}),\qquad
\sigma_w=(\mathit{held}_{w,i},\ \mathit{own}_{x})
```

$`\mathit{oper}`$ holds the current operand fields such as data formats, $`\mathit{snap}`$ their values at the last init, and $`\mathit{spec}`$ the parameters of the seated operation. $`\mathit{held}_{w,i}`$ is the number of items that window $`w`$ holds on instance $`i`$, for example the readable tiles of a circular buffer. $`\mathit{own}_x`$ is the owner of register cell $`x`$.

| Event                              | Requirement                                                                                                                                                  | Update                                                                                                                        |
| ---------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------ | ----------------------------------------------------------------------------------------------------------------------------- |
| `reconfigure`$`(u,\vec f=\vec v)`$ | none                                                                                                                                                         | $`\mathit{oper}_{u,f}:=v`$, a discarded value gives $`?`$                                                                     |
| `init`$`(u,op,\vec p,\vec f)`$     | $`\mathit{duty}_u\in\{\mathsf{none},op\}`$                                                                                                                   | $`\mathit{seat}_u:=op`$, live, $`\mathit{spec}_u:=\vec p`$, $`\mathit{snap}_u:=\vec f`$, duty if the operation needs teardown |
| `execute`$`(u,op,\vec p,\vec f)`$  | $`\mathit{seat}_u=op`$, live, $`\mathit{spec}_{u,p}=v_p`$, $`\mathit{oper}_{u,f}=v_f`$, and $`\mathit{snap}_{u,f}\in\{\mathsf{unset},\mathit{oper}_{u,f}\}`$ | none                                                                                                                          |
| `uninit`$`(u,op)`$                 | $`\mathit{seat}_u=op`$, live                                                                                                                                 | not live, duty cleared                                                                                                        |
| `open`$`(w,i,n)`$                  | none                                                                                                                                                         | $`\mathit{held}_{w,i}:=\max(\mathit{held}_{w,i},n)`$                                                                          |
| `use`$`(w,i,k)`$                   | $`k<\mathit{held}_{w,i}`$                                                                                                                                    | none                                                                                                                          |
| `cover`$`(w,i,n)`$                 | $`n\le\mathit{held}_{w,i}`$                                                                                                                                  | none                                                                                                                          |
| `close`$`(w,i,n)`$                 | $`n\le\mathit{held}_{w,i}`$                                                                                                                                  | $`\mathit{held}_{w,i}:=\mathit{held}_{w,i}\ominus n`$                                                                         |
| `registers_use`$`(o,X)`$           | $`\forall x\in X.\ \mathit{own}_x=o`$                                                                                                                        | none                                                                                                                          |
| `registers_load`$`(o,X)`$          | none                                                                                                                                                         | $`\forall x\in X.\ \mathit{own}_x:=o`$                                                                                        |
| exit                               | $`\mathit{duty}_u=\mathsf{none}`$, no DST section held                                                                                                       | none                                                                                                                          |
| `LLK_ASSERT`$`(b)`$                | $`b\ne0`$                                                                                                                                                    | none                                                                                                                          |

A repeated `open` takes the maximum and not the sum, because `cb_wait_front(n)` waits for $`n`$ pages in total. Windows make the framework stronger than the existing tools: a count that decreases in a loop has no finite GEN/KEEP encoding.

### 4.3 The monitor

The monitor evaluates the rules on $`D_m=T\uplus\{\mathsf{unset},?\}`$ and gives a verdict in $`\{\mathsf{ok},\mathsf{viol},\mathsf{unk}\}`$. Let $`\gamma(?)=T_f`$ and $`\gamma(x)=\{x\}`$. The monitor is sound if for all $`\sigma\in\gamma(m)`$

```math
\sigma'\in R_e(\sigma)\Rightarrow\sigma'\in\gamma(\delta_e(m)),\qquad
\chi_e(m)=\mathsf{ok}\Rightarrow\sigma\in\mathrm{Req}_e,\qquad \chi_e(m)=\mathsf{viol}\Rightarrow\sigma\notin\mathrm{Req}_e .
```

**Theorem 1 (tracking).** Let every change of a tracked field come from an observed event with a sound step, and let recorded parameters be exact or $`?`$. Then every $`\mathsf{ok}`$ and $`\mathsf{viol}`$ is right about the concrete state, and $`\mathsf{unk}`$ claims nothing.

*Proof.* Induction over the run with the first condition gives $`\sigma_i\in\gamma(m_i)`$. The other two conditions give the claim. $`\square`$

**Counterexamples without coverage** [E-host]. Let $`h`$ be an unobserved write $`f:=2`$.

- False alarm: `configure f:=1`, `init snap:=2`, $`h`$, `execute f=2`. The state is right, the monitor compares with 1.
- Miss: `configure f:=1`, `init snap:=1`, $`h`$, `execute f=1`.

Treating the unknown write as identity gave 212 wrong transitions of 16,000 in a complete enumeration. Treating it as havoc gave none of 12,800. The LLK Sanitizer keeps the old value for a discarded field. This is identity for an unknown effect, and it caused real false reports ([02](02-llk-sanitizer-audit.md)).

## 5. Static semantics

### 5.1 Abstract domain

```math
D_s=\{\mathsf{unset},?\}\uplus\mathrm{Const}(T)\uplus\mathrm{Sym}(\mathit{SSA})\uplus\{\mathrm{AtLeast}(n)\mid n\ge1\}
```

```math
\gamma_\rho(\mathsf{unset})=\{\mathsf{unset}\},\quad
\gamma_\rho(\mathrm{Const}\,c)=\{c\},\quad
\gamma_\rho(\mathrm{Sym}\,v)=\{\rho(v)\},\quad
\gamma_\rho(\mathrm{AtLeast}\,n)=\{m\in\mathbb N\mid m\ge n\},\quad
\gamma_\rho(?)=D_m
```

$`\gamma_\rho(?)`$ contains the monitor's own $`?`$. So the monitor may know less than the static side only where the static side knows nothing.

A partition is $`d=(s,\varphi)`$, where $`\varphi`$ is a set of facts about SSA values: constants and outcomes of comparisons. It represents the pairs

```math
\gamma(d)=\{(m,\rho)\mid\rho\models\varphi,\ \forall f.\ m_f\in\gamma_\rho(s_f)\}.
```

Partitions are ordered by $`d\sqsubseteq d'`$ iff every field of $`d'`$ is equal to the one of $`d`$ or weaker, and $`\varphi(d')\subseteq\varphi(d)`$.

### 5.2 Transfer functions

| Program element                    | Effect on $`(s,\varphi)`$                                                                                            |
| ---------------------------------- | -------------------------------------------------------------------------------------------------------------------- |
| Hook                               | the shared rule, evaluated on $`D_s`$                                                                                |
| Definition of $`v`$                | every field equal to $`\mathrm{Sym}(v)`$ becomes $`?`$, and every fact that depends on $`v`$ is removed              |
| Edge with branch condition $`b`$   | add $`b`$ or $`\neg b`$ to $`\varphi`$. If $`\varphi`$ decides the opposite, the partition is dropped                |
| $`\phi`$ nodes of a block          | one parallel assignment. A field with an incoming symbol is renamed to the $`\phi`$ that receives it                 |
| Unknown call                       | the hook of the call first, then the definition of its result. Without a hook: havoc of units, windows and registers |
| `select`, table load, masked index | split into one partition for each possible value if there are few                                                    |

Merging at a block keeps partitions with different property state $`s`$ apart and intersects the facts of equal ones. This is property simulation as in ESP. More than $`k=64`$ partitions are joined to one, which then stays joined.

### 5.3 Verdicts

```math
V(\ell)=\begin{cases}\mathsf{dead}&P(\ell)=\emptyset\\ \mathsf{ok}&\text{all partitions ok}\\ \mathsf{viol}&\text{all partitions violated}\\ \mathsf{possible}&\text{some but not all violated}\\ \mathsf{unknown}&\text{otherwise}\end{cases}
```

## 6. Consistency of the two backends

This section relates the static analysis to the monitor. It makes **no** claim about the chip.

### 6.1 One step

A comparison $`\mathrm{eq}_s`$ of the static domain is sound under $`\varphi`$ if $`\mathrm{eq}_s(x,y)\sqsubseteq\mathrm{eq}_m(a,b)`$ for all $`\rho\models\varphi`$, $`a\in\gamma_\rho(x)`$ and $`b\in\gamma_\rho(y)`$, where $`\mathsf{unk}\sqsubset\mathsf{ok}`$ and $`\mathsf{unk}\sqsubset\mathsf{viol}`$. The same condition applies to $`<`$. For $`g\in\{\max,\ominus\}`$ require $`g_m(a,b)\in\gamma_\rho(g_s(x,y))`$.

**Theorem 2 (one step).** Let the static operators be sound, $`\rho\models\varphi`$, $`m_f\in\gamma_\rho(s_f)`$ for all $`f`$, and let every monitor argument be represented by the static argument. If one rule text runs on both sides with results $`(\nu_s,s')`$ and $`(\nu_m,m')`$, then $`m'_f\in\gamma_\rho(s'_f)`$ for all $`f`$ and $`\nu_s\sqsubseteq\nu_m`$.

*Proof.* Induction over the rule text. Load, assign and reset move related values. A constant is related to its abstraction. Each operator is sound by assumption. Kleene conjunction is monotone for $`\sqsubseteq`$. The rule has no branches on values, so both runs execute the same instructions. $`\square`$

The proof is the reason for the restriction to branch-free rules. **A new rule needs no new proof.** Only a new operator does.

### 6.2 All sites

Assumptions, all about the program and the tools:

- **(T)** The monitor's event sequence is the label sequence of a path in the analyzed control flow graph.
- **(A)** Arguments are compared after conversion to the field type, on both sides.
- **(E)** The initial monitor state is in $`\gamma(d_0)`$.
- **(R)** Both sides use the same rule text, with sound operators.
- **(K)** Symbols follow the discipline of Theorem 4.

**Theorem 3 (consistency).** Under (T), (A), (E), (R) and (K), for every run and visit of $`\ell`$ the pair of monitor state and $`\rho`$ lies in $`\gamma(d)`$ for some $`d\in P(\ell)`$. So $`V(\ell)=\mathsf{ok}`$ implies that the monitor accepts every visit, $`V(\ell)=\mathsf{viol}`$ that it rejects every visit, and $`V(\ell)=\mathsf{dead}`$ that there is none.

*Proof.* Induction on the length of the run. The base case is (E). Events follow from Theorem 2, definitions from Theorem 4. A branch adds a fact that $`\rho`$ satisfies, so the partition that represents the run is not dropped. Joining replaces partitions by one with a larger $`\gamma`$. $`\square`$

**Corollary.** If the monitor reports a site with $`V(\ell)=\mathsf{ok}`$, one of the five assumptions is false. The contract is not the cause, because both sides share it. **Conversely, agreement of both sides is no evidence for the contract.** Section 13.5 shows wrong contracts on which both agreed.

**What must not be claimed.** $`V(\ell)=\mathsf{viol}`$ does not say that $`\ell`$ is reached: in 33 cases among 20,000 random programs it never was. One violated partition next to an accepted one says nothing definite, since its path may be infeasible.

### 6.3 Symbols

**Theorem 4 (kill discipline).** The invariant $`s_f=\mathrm{Sym}(v)\Rightarrow m_f=\rho(v)`$ holds along every path if

1. each execution of the definition of $`v`$ first replaces $`\mathrm{Sym}(v)`$ by $`?`$ in all fields and removes the facts about $`v`$,
2. the $`\phi`$ nodes of a block act as one parallel assignment,
3. symbols are compared by name,
4. $`v`$ is neither undefined nor poison, and
5. each name belongs to one activation: everything is inlined, without recursion.

*Proof.* $`\rho`$ changes only at definitions. After a definition of $`v`$ no field mentions the old $`v`$ (1), and other names keep their values. For $`\phi`$ nodes $`\rho'(y_i)=\rho(u_i)`$ for all $`i`$ at once, so a field renamed from $`\mathrm{Sym}(u_i)`$ to $`\mathrm{Sym}(y_i)`$ satisfies $`m_f=\rho(u_i)=\rho'(y_i)`$. A field that holds a redefined name without a receiving $`\phi`$ becomes $`?`$ (2). With (4), two uses of $`v`$ without a definition in between see one value. $`\square`$

Each condition is necessary. Mutants of the analysis on 20,000 random programs each, compared with complete exploration \[E-host\]:

| Condition dropped         | Programs with a wrong verdict | Smallest example                                              |
| ------------------------- | ----------------------------- | ------------------------------------------------------------- |
| none                      | 0                             |                                                               |
| fields not killed         | 101                           | `y=in; init(y); loop { execute(y); y=in }`                    |
| facts not killed          | 231                           | `init(1); loop { x=in }; execute(x)` with an old fact $`x=0`$ |
| $`\phi`$ nodes one by one | 11                            | a loop that swaps `x` and `y`                                 |
| $`?`$ accepted as equal   | 572                           | any havoc before an execute                                   |

**Lemma 3 (freshness).** Let $`w=\mathrm{op}(\dots,x,\dots)`$ be an SSA definition, not a $`\phi`$, and let $`\mathrm{def}(w)`$ dominate a point $`U`$. Whenever $`U`$ is reached, $`w=\mathrm{op}(\dots,x,\dots)`$ holds for the current values.

*Proof.* Otherwise $`\mathrm{def}(x)`$ ran after the last $`\mathrm{def}(w)`$ and before $`U`$, so there is a path from $`\mathrm{def}(x)`$ to $`U`$ that avoids $`\mathrm{def}(w)`$. $`\mathrm{def}(x)`$ dominates $`\mathrm{def}(w)`$, so some path from the entry reaches $`\mathrm{def}(x)`$ without $`\mathrm{def}(w)`$. Joining both contradicts dominance. $`\square`$

The lemma decides when the solver may ask LLVM's ScalarEvolution *how* a value was computed: for arguments of the hook at hand always, for stored symbols only at sites that their definition dominates. Defect U2 was a violation of this lemma.

### 6.4 Residual monitors

**Theorem 5.** Under the assumptions of Theorem 3, deleting the checks at all sites with $`V=\mathsf{ok}`$ changes no report. An update of $`f`$ may be deleted only if no remaining check reads $`f`$ before its next update.

*Proof.* A deleted check would have accepted. A deleted update is never read. $`\square`$

This is the only planned form of cooperation of the two backends beyond sharing the rules. It is not implemented.

## 7. Termination, complexity and the partition limit

Let $`h`$ be the number of tracked fields and facts at a point and $`k`$ the limit.

**Theorem 6 (termination).** If a point is joined into one partition after $`k`$ changes and stays joined, it changes at most $`k+h+1`$ times, provided that chains of values have bounded length.

*Proof.* After the join there is one partition. Every change makes at least one field or fact weaker, which can happen at most $`h`$ times. The switch itself is one more change. $`\square`$

**"Any limit terminates" is false.** A limit that recomputes a point from its predecessors and merges the two smallest partitions is not monotone. It returned to an earlier state in 38 of 20,000 random programs [E-host].

$`\mathrm{AtLeast}(n)\sqsubset\mathrm{AtLeast}(n-1)\sqsubset\cdots`$ is a chain as long as the count, so the proviso fails for it. The solver widens to $`?`$ after 16 weakenings of a joined point. A loop that releases one of 100,000 items for each iteration needed 100,006 transfer steps before and needs 87 now.

**Theorem 7 (what a limit costs).** Let $`V_k`$ be the verdict with a limit and $`V`$ without. If $`V(\ell)\neq\mathsf{dead}`$ and $`V_k(\ell)\in\{\mathsf{ok},\mathsf{viol}\}`$, then $`V(\ell)=V_k(\ell)`$.

*Proof.* Every partition $`d`$ of the unlimited analysis lies below some $`d'`$ of the limited one. If $`d'`$ decides, $`d`$ decides equally, because the shared step is monotone. All $`d'`$ agree, so all $`d`$ do. $`\square`$

A limit can create *possible* violations, since it forgets that two branches are correlated. Dropping partitions instead of joining them is unsound (40 of 20,000 programs).

With $`E`$ edges, $`n`$ events, $`|F|`$ fields and $`C\le k+h+1`$ changes for each point,

```math
\text{time } O\big(C\,k\,(n|F|+E\,k\,h)\big),\qquad \text{memory } O(\text{blocks}\cdot k\cdot h).
```

Inlining is outside this bound and can be exponential in the call depth. On the corpus it is not a problem: the solver needs a median of 0.9 ms, and one of 489 contexts reaches the limit of 64 partitions.

## 8. How much of GEN/KEEP survives

GEN/KEEP keeps, for each field $`a`$, the set of its possible values (its *marginal*) and forgets relations between fields. For an event let $`A_{a,v}`$ be the set of pre-states from which $`a`$ can become $`v`$. A *rectangle* is a product of per-field sets, or empty.

**Theorem 9 (exact marginals).** The following are equivalent.

1. Some function on marginals is exact for the event on every nonempty set of states.
2. The complement of every $`A_{a,v}`$ is a rectangle.
3. Every $`A_{a,v}`$ is a union of conditions on one field each.

*Proof.* (2)⇔(3): the complement of $`\prod_c Y_c`$ is $`\bigcup_c\{\sigma\mid\sigma_c\notin Y_c\}`$. (3)⇒(1): $`v`$ is a possible new value iff the set of states meets $`A_{a,v}`$, iff some marginal meets the condition on its field. (1)⇒(2): let $`B`$ be the complement of $`A_{a,v}`$ and $`\bar B`$ the smallest rectangle that contains it. Both have the same marginals, so by (1) their images have the same marginals. No state of $`B`$ can produce $`v`$, so none of $`\bar B`$ can. Thus $`\bar B\subseteq B`$, and $`B`$ is a rectangle. $`\square`$

**Theorem 11 (exact guards).** "Some reachable state violates $`\mathrm{Req}`$" is decided exactly by marginals iff $`\mathrm{Req}`$ is a conjunction of conditions on single fields.

*Proof.* The argument of Theorem 9 with the set of bad states as $`A`$. $`\square`$

Both theorems were confirmed by complete enumeration on four small state spaces. **Smallest counterexample:** `if (*) { f:=1; s:=1 } else { f:=2; s:=2 }`, then require $`s=f`$. Every path is right. The marginals are $`\{1,2\}`$ for both fields, so GEN/KEEP reports a possible violation.

| Part of the current engine                                 | Keep?                       | Reason                                                             |
| ---------------------------------------------------------- | --------------------------- | ------------------------------------------------------------------ |
| Operation identity, dirty flags, requirements on one field | exact                       | Theorems 9 and 11                                                  |
| Operand snapshots                                          | no                          | the requirement $`\mathit{snap}=\mathit{oper}`$ is not a rectangle |
| Correlated branches                                        | no                          | a branch is a filter, and filters are not exact on marginals       |
| Procedure summaries                                        | exact for the eligible part | GEN/KEEP functions compose                                         |
| Counts, symbols                                            | no                          | no finite set of values                                            |

**Theorem 13 (eligibility).** For finite carriers it is decidable whether an event is exact on marginals.

*Proof.* Check condition 2 of Theorem 9 by enumerating the fields that each update reads. For the rules here these are at most two. $`\square`$

An event with an unknown argument needs care: `init(p); execute(p)` is always right, but each event alone looks eligible and forgets that $`p`$ is the same. Symbols solve this without splitting.

## 9. Shared registers: from declared to certain effects

SFPU operations keep constants in `LReg[12..14]` and programs in 32 replay slots. No hook reports who loads or reads them. The contract declares both sets for a function. The declaration covers all template instances, so the static backend refines it from decoded instruction words.

For an instance $`g`$ with owner $`o`$ let

- $`L^!`$ be cells that $`g`$ loads completely on **every** path to its exit,
- $`L^?\supseteq L^!`$ cells that $`g`$ may load,
- $`U^?`$ cells that $`g`$ may read before loading them itself, and
- $`U^!\subseteq U^?`$ cells that $`g`$ reads on every path.

The refined step requires and updates

```math
\nu(x)=\begin{cases}
\mathrm{eq}(\mathit{own}_x,o) & x\in U^!\\
\mathsf{ok}\ \text{if } \mathrm{eq}(\mathit{own}_x,o)=\mathsf{ok},\ \mathsf{unk}\ \text{otherwise} & x\in U^?\setminus U^!
\end{cases}
\qquad
\mathit{own}'_x=\begin{cases}
o & x\in L^!\\ ? & x\in L^?\setminus L^!\\ \mathit{own}_x & \text{otherwise.}
\end{cases}
```

**Theorem 16 (refinement).** Let $`L^!`$ and $`U^!`$ be under-approximations and $`L^?`$ and $`U^?`$ over-approximations of the true sets of $`g`$. If $`\mathit{own}`$ represents the last loader of each cell before $`g`$, it does so after $`g`$. If $`\nu(x)=\mathsf{ok}`$ for all $`x`$, every read of a cell in $`g`$ that $`g`$ did not load itself sees the value of the last loader with owner $`o`$. If $`\nu(x)=\mathsf{viol}`$, every run through $`g`$ reads a cell whose last loader is not $`o`$.

*Proof.* A cell in $`L^!`$ was loaded by $`g`$ in every run. A cell outside $`L^?`$ was not loaded, so its owner is unchanged. For all others $`?`$ represents every owner. A read of $`x`$ before a load by $`g`$ implies $`x\in U^?`$, and $`\nu(x)=\mathsf{ok}`$ only if $`\mathit{own}_x=o`$. $`\mathsf{viol}`$ occurs only for $`x\in U^!`$, which every run reads. $`\square`$

**What the theorem does not give.** Same owner does not mean same constants. If `exp_tile_init` has a fast and an exact mode, both are owned by `exp`, but the constants differ. The prototype therefore forms the owner from the operation *and* the template arguments that init and execute share. This is a contract decision, and Theorem 16 cannot validate it.

Implementation: $`L^!`$ uses post-dominators of the load in the inlined frame, $`U^!`$ those of the read. An instruction word that cannot be decoded, or a call that was not inlined, sends the declared sets to $`L^?`$ and $`U^?`$. Recorded instructions count as reads of the function that replays them. Each of these clauses was wrong in the first version (U5 to U9).

## 10. From contracts to hardware

Let $`\mu`$ map hardware states to contract states. Five more assumptions are needed.

- **(C)** Every operation changes $`\mu(h)`$ as its contract says and works whenever its requirement holds.
- **(V)** Every write to a tracked field belongs to an event with a contract or to a havoc.
- **(I)** No other thread changes a field that the analysis attributes to this thread.
- **(S)** Configuration writes take effect in program order, before the instructions that depend on them.
- **(B)**, **(H)** The GCC binary follows the analyzed control flow, and the entry state is represented by $`d_0`$.

**Theorem 8.** Under (A), (R), (K), (C), (V), (I), (S), (B) and (H), $`V(\ell)=\mathsf{ok}`$ implies that every execution of $`\ell`$ starts in a hardware state that satisfies its requirement.

*Proof.* The induction of Theorem 3 with $`\mu(h)`$ instead of the monitor state. (V), (I) and (S) ensure that $`\mu(h)`$ changes only as the contracts say. $`\square`$

The converse needs that the requirement is *necessary*. Otherwise a violation is a finding about API policy and not a hardware failure.

| Assumption | Evidence in this study                                                                                         | Status                   |
| ---------- | -------------------------------------------------------------------------------------------------------------- | ------------------------ |
| C          | register cases on two simulators and one card, PACK format defect on all three                                 | tested on few operations |
| V          | footprints list writes that no hook reports. Treating them as unknown leaves almost no context decided         | **does not hold today**  |
| I          | written bits are disjoint between threads in 126 kernels for each architecture, one exception found by reading | tested                   |
| S          | none                                                                                                           | assumed                  |
| B          | instruction traces match the ELF. Same calls in GCC and Clang were compared for selected kernels               | tested                   |
| H          | none. Registers from an earlier program are not modeled                                                        | assumed                  |

**Because (V) does not hold, a clean static result is not a hardware safety statement.** It says that no contract is violated.

**Theorem 15 (frame audit).** Let $`W^\uparrow(e)`$ over-approximate the bits that $`e`$ writes and $`\mathrm{supp}(f)`$ be the bits that $`\mu_f`$ reads.

1. If $`W^\uparrow(e)\cap\mathrm{supp}(f)=\emptyset`$ for all $`f\notin\mathrm{Mod}(e)`$, the frame of the contract is right.
2. The contract "havoc every $`f`$ with $`W^\uparrow(e)\cap\mathrm{supp}(f)\neq\emptyset`$ and keep the rest" is right for any operation, also for one that nobody modeled.
3. A trace in which $`e`$ changes $`\mu_f`$ for some $`f\notin\mathrm{Mod}(e)`$ refutes the contract.

*Proof.* $`\mu_f(h)`$ depends only on $`\mathrm{supp}(f)`$, so it can change only if one of these bits is written. (3) is the definition of a frame. $`\square`$

Static extraction can prove frames, and traces can refute them. **Neither shows that an update writes the right value.** Only output on a trusted device does.

## 11. Threads and progress

### 11.1 Model

Tensix threads synchronize through counters: circular buffer pages, the MATH_PACK semaphore, NoC transaction counts. Three hypotheses define the class for which the results hold.

- **(H1)** Every thread executes a fixed finite sequence of actions.
- **(H2)** For each counter one thread waits and takes, and one thread gives.
- **(H3)** Waits are thresholds $`c\ge n`$.

The *event graph* $`G`$ of a trace has program order edges and, for each wait, an edge from the first give after which enough units were given.

**Theorem C1 (one run decides).** Under (H1) to (H3) all maximal runs execute the same events and end in the same state. The runs are the linear extensions of the down-closed parts of $`G`$ without blocked events. The trace deadlocks iff $`G`$ has a cycle or a blocked event. Two conflicting accesses can be adjacent iff neither reaches the other in $`G`$.

*Proof.* Let $`r`$ be maximal and $`r'`$ any run. Suppose $`r'`$ contains events that $`r`$ lacks and let $`e`$ of thread $`p`$ be the first. The earlier events of $`p`$ are in $`r`$, so $`p`$ stands before $`e`$ at the end of $`r`$. If $`e`$ waits for counter $`c`$, only $`p`$ takes from $`c`$, so the same amount was taken in both runs. $`r`$ contains all gives that preceded $`e`$ in $`r'`$. So $`c`$ is at least as large as when $`e`$ fired, and $`e`$ is enabled at the end of $`r`$, a contradiction. Hence maximal runs are equal as sets, and the state is a function of the set.

An event is enabled iff its thread predecessor has run and enough units were given. With one giver this is the edge in $`G`$, which gives the second and third claim. If $`a`$ reaches $`b`$ in $`G`$ and both are accesses of different threads, the path contains another event, which must run in between. If neither reaches the other, run all their predecessors, then $`a`$, then $`b`$. $`\square`$

For general semaphores the question whether two events can be reordered is NP-complete. (H2) removes the difficulty, so a checker must verify it on the trace and refuse to answer otherwise.

**Theorem C2 (source order).** If executing the actions of the three compute threads in source order never blocks, every maximal run completes.

*Proof.* The source order is a complete run. Apply Theorem C1. $`\square`$ The converse is false (2,958 of 20,000 random systems), so a blocked source order is no alarm.

**Theorem C3 (any number of iterations).** Let all threads repeat their bodies $`N\ge1`$ times. If one iteration that starts with counters $`x`$ completes with counters $`x'\ge x`$, all $`N`$ iterations complete in every interleaving. If each iteration gives exactly what it takes, $`N`$ iterations complete iff one does.

*Proof.* A run stays a run if counters are larger. So the iterations can run one after another, which is a complete run, and Theorem C1 applies. For the converse suppose that one iteration does not complete. A cycle of its graph also exists in the graph of $`N`$ iterations. If instead an event needs more units than the initial value and the gives $`D`$ of one iteration supply, then in the last iteration it needs $`(N-1)D`$ more, while all gives supply $`ND`$. It is blocked there. $`\square`$

A body that leaks one credit for each iteration passes tests with few tiles and hangs later. One symbolic iteration finds it.

**Theorem C4 (networks).** Let the undirected graph of channels be a forest. On each channel let the producer move $`n`$ and the consumer $`k`$ pages at a time, with equal totals. If every capacity satisfies $`C\ge n+k-\gcd(n,k)`$, no run deadlocks, whatever the order in which threads serve their channels.

*Proof.* In a stuck state every unfinished thread is blocked on a channel whose other end is also unfinished. Following "blocked on" gives a cycle, which in a forest consists of two threads blocked on one channel. Its occupancy $`o`$ then satisfies $`o<k`$ and $`C-o<n`$. All amounts are multiples of $`g=\gcd(n,k)`$, so $`o\le k-g`$ and $`C<n+k-g`$, a contradiction. $`\square`$

**Proposition C5 (DST sections).** MATH in section $`i`$ and PACK in section $`j`$ never use the same of $`B`$ banks at the same time. If MATH runs $`m`$ and PACK $`p`$ sections, both complete iff $`p\le m\le p+B`$, and the next initialization returns iff $`p=m`$.

*Proof.* MATH acquires section $`i`$ only after at least $`i-B+1`$ releases, and PACK in section $`j`$ has released $`j`$ and seen more than $`j`$ commits. So $`0<i-j\le B-1`$, and the banks $`i\bmod B`$ and $`j\bmod B`$ differ. PACK's wait number $`j`$ needs $`j`$ commits and MATH's acquire number $`i`$ needs $`i-B`$ releases, which gives the bounds. The semaphore ends at $`m-p`$, and the initialization waits for zero. $`\square`$

**Proposition C6 (one thread alone).** If every field is written by one thread only and the rules of a thread read only its own fields, its verdicts are the same in every interleaving.

*Proof.* The thread executes a fixed event sequence (H1), and each step depends only on fields that no other thread changes. $`\square`$

### 11.2 Safety, liveness and what is implemented

| Statement                                            | Kind     | Holds for                              | State                        |
| ---------------------------------------------------- | -------- | -------------------------------------- | ---------------------------- |
| A thread uses only pages and DST tiles that it holds | safety   | all interleavings and iteration counts | implemented in both backends |
| No early publish or early reuse in a trace           | safety   | all interleavings of the trace         | proved and tested on models  |
| A compute kernel does not hang on its own counters   | progress | any number of tiles, by one iteration  | proved, not implemented      |
| A program does not hang                              | progress | needs buffer sizes and host arguments  | outside a kernel tool        |

**No deadlock freedom is claimed for any kernel in this study.** Exploring a few tiles would be testing, and Theorem C3 applies only after its hypotheses were checked on the real program.

Dropping a hypothesis makes the verdict depend on the schedule: several owners in 706, equality waits in 1,715 and polling in 174 of 20,000 random systems each. All three patterns occur in TT-Metal: two readers of one buffer, `noc_semaphore_wait`, and `cb_pages_available_at_front`.

## 12. Architecture

### 12.1 Overview

```mermaid
flowchart TB
    subgraph SRC["Source of truth, C++ next to the LLK functions"]
        HOOKS["Hooks<br/>what an LLK call does"]
        CON["Contracts<br/>windows, registers"]
        RULES["rules.hpp<br/>what it means"]
    end
    subgraph STATIC["Static backend, host"]
        LOW["Lowering<br/>marker calls in LLVM IR"]
        FOOT["Footprints and refinement"]
        SOLVE["Partitioned fixpoint"]
    end
    subgraph RUN["Runtime backend, device or simulator"]
        MON["Monitor<br/>values in L1"]
        DEC["Host decoder"]
    end
    HOOKS --> LOW
    CON --> LOW
    HOOKS --> MON
    CON --> MON
    RULES --> SOLVE
    RULES --> MON
    LOW --> FOOT --> SOLVE
    MON --> DEC
    SOLVE --> REP["Findings<br/>clause, slot, values, place"]
    DEC --> REP
    ORACLE["Conformance kernels<br/>output on simulator and card"] -. refutes .-> CON
    FOOT -. gaps .-> CON
```

The solid arrows are derivations. The dashed arrows are the only sources of evidence that a contract is *right*. A framework without them would check two tools against one opinion.

### 12.2 Components

| Component         | Responsibility                          | Input                         | Output                             | Guarantee                                          | Failure mode                                | Lines  |
| ----------------- | --------------------------------------- | ----------------------------- | ---------------------------------- | -------------------------------------------------- | ------------------------------------------- | ------ |
| Hooks             | state facts of an LLK call              | arguments, template arguments | one event                          | conversion to the field type                       | wrong or missing hook, found by 12.4        | in LLK |
| Rules             | meaning of events                       | machine, slots, values        | requirements, updates              | Theorem 2 for every rule without value branches    | none known, 202 lines to review             | 202    |
| Overlay generator | attach contracts to unmodified headers  | TT-Metal tree                 | edited copies, replacement table   | stops if a pattern does not match exactly          | build error with the function name          | 507    |
| Translation       | SFPI GCC command to Clang               | JIT log                       | Clang command                      | original command untouched, unknown flags rejected | error                                       | linter |
| Lowering          | hooks as marker calls, all code inlined | translation unit              | IR with events                     | same types as the monitor                          | contexts that Clang rejects                 | 619    |
| Footprints        | decode instruction words                | IR                            | writes, reads, certain or possible | Theorem 16                                         | undecodable word: contract kept as possible | 683    |
| Solver            | partitions, facts, verdicts             | events, IR                    | verdict for each site and slot     | Theorem 3                                          | undecided                                   | 1575   |
| Monitor           | evaluate rules while the kernel runs    | events                        | 12-byte records                    | Theorem 1 up to assumption (V)                     | too large for some kernels                  | 678    |
| Decoder           | names for units, fields, clauses        | records                       | text                               |                                                    |                                             | small  |

### 12.3 How one contract reaches both backends

```mermaid
sequenceDiagram
    participant K as Kernel
    participant L as LLK function
    participant H as SAN_HOOK
    participant R as rules.hpp
    K->>L: exp_tile(0)
    L->>H: registers_use(owner, uses, loads)
    alt device build
        H->>R: rule on the L1 machine
        R-->>H: report record if violated
    else static build
        H->>H: marker call remains in the IR
        Note over H,R: the solver runs the same rule<br/>on abstract values
    end
```

No code generator is involved. The static backend includes the rule header as C++ and instantiates it with abstract values. A contract argument reaches both sides through the same constructor, which is why assumption (A) holds by construction.

### 12.4 How errors in contracts are found

| Error                                           | Detector                                     | Kind of evidence                |
| ----------------------------------------------- | -------------------------------------------- | ------------------------------- |
| loads or uses more than declared                | footprint                                    | proof, for decoded instructions |
| declares more than an instance does             | footprint, contract is narrowed              | proof                           |
| no window on a function that addresses a buffer | list from `attach.py`                        | syntactic                       |
| hook text changed upstream                      | generator stops                              | syntactic                       |
| requirement too strong                          | kernel with right output and a report        | refutation                      |
| requirement too weak                            | kernel with wrong output and no report       | refutation                      |
| assertion macro lost                            | kernel with a false assertion in each thread | test                            |
| wrong value in a hook                           | **none**. A register read-back would find it |                                 |

### 12.5 Alternatives considered

[10](10-architectural-alternatives.md) compares five architectures. The three decisions that shape the result:

1. **Embedded C++ and no external language.** All rules fit into 202 lines without branches. A generator would add a parser, two backends and a binding to C++ templates, for no property that is missing today.
2. **LLVM IR and no Clang CFG.** Constants, callbacks, destructors and instruction words are only visible after inlining. The cost is the freedom of a second optimizer, assumption (B).
3. **Partitions and no SMT solver.** One of 489 contexts reaches the limit of 64 partitions, and a limit of 256 changes no verdict. What remains undecided depends on values from outside of the kernel, which a solver would not know either.

## 13. Experiments

### 13.1 Questions and method

| ID  | Question                                               | Hypothesis                    | Truth                         | Result                                                                            |
| --- | ------------------------------------------------------ | ----------------------------- | ----------------------------- | --------------------------------------------------------------------------------- |
| E1  | Do shared contracts find more than the existing tools? | yes                           | labels of 57 kernels          | confirmed, on seeded defects                                                      |
| E2  | Are the register contracts right?                      | yes, for the operations tried | device output                 | confirmed in 69 of 69 runs                                                        |
| E3  | Do both backends agree?                                | yes, by Theorem 3             | each other                    | confirmed, weak evidence                                                          |
| E4  | Does agreement show that contracts are right?          | no                            | library source, device output | **confirmed**, three wrong contracts, see [13](13-validation-and-benchmarking.md) |
| E5  | Can the static side decide production kernels?         | mostly                        | none                          | **not confirmed**, about a quarter fully decided                                  |
| E6  | Is path sensitivity worth its cost?                    | yes                           | ablation                      | confirmed                                                                         |
| E7  | Is the disabled framework free?                        | yes                           | byte comparison               | confirmed                                                                         |
| E8  | Is the monitor as cheap as the sanitizer?              | yes                           | same kernels, same simulator  | **refuted**                                                                       |

The complete protocol, all tables and the negative results are in [12](12-experimental-results.md) and [13](13-validation-and-benchmarking.md). All clocks on the host are read between sequentially consistent fences.

### 13.2 Detection (E1)

One thread of one kernel is one sample. An undecided check on a wrong thread counts as missed.

| Set                             | Tool                 | Found  | Missed | False alarms | Precision | Recall |
| ------------------------------- | -------------------- | ------ | ------ | ------------ | --------- | ------ |
| Lifecycle, 99 threads, 24 wrong | static, WH and BH    | **24** | 0      | 2            | 0.92      | 1.00   |
|                                 | monitor, WH and BH   | 22     | 2      | 2            | 0.92      | 0.92   |
|                                 | sanitizer, WH        | 15     | 9      | 2            | 0.88      | 0.63   |
|                                 | sanitizer, BH        | 13     | 11     | 2            | 0.87      | 0.54   |
|                                 | linter, WH           | 14     | 10     | 19           | 0.42      | 0.58   |
| Windows, 72 threads, 15 wrong   | static, WH and BH    | **15** | 0      | 0            | 1.00      | 1.00   |
|                                 | monitor, WH and BH   | **15** | 0      | 0            | 1.00      | 1.00   |
|                                 | sanitizer, WH and BH | 0      | 15     | 0            |           | 0.00   |
|                                 | linter, WH           | 4      | 11     | 2            | 0.67      | 0.27   |

The two false alarms are the missing MATH part of `reduce_uninit`, whose body is empty. The sanitizer reports them too. The monitor's two misses are kernels that the simulator aborts before the thread reaches its check.

**Limits.** The author of the rules wrote most of these kernels, as mutations of one fixture. The table compares tools on the same input. It is not an estimate of their detection rate in the field.

### 13.3 Registers against device output (E2)

| Target       | Runs | Wrong output | Static verdict right | Monitor right |
| ------------ | ---- | ------------ | -------------------- | ------------- |
| WH simulator | 24   | 5            | **24**               | 22            |
| BH simulator | 24   | 3            | **24**               | 22            |
| Card (BH)    | 21   | 4            | **21**               | 21            |

**One kernel separates simulator and silicon.** `add`, `cumsum` and fast `exp`, each initialized once, compute right values on both simulators and wrong ones on the card. Fast `exp` records 32 replay slots and overwrites the program of `cumsum`. Simulator builds define `DISABLE_SFPLOADMACRO`, so the recording never happens there. The static backend analyzes the silicon configuration and reports the lost owner. **Comparing outputs on the simulator cannot find this.**

The monitor reports this kernel on the simulators too, because its contracts cover all template instances. Measured against the simulator output, that is one of its two false alarms on each simulator. The other is `matmul` with `rand`.

### 13.4 Production kernels (E3, E5)

| TTNN contexts                      | WH, 489 | BH, 483 |
| ---------------------------------- | ------- | ------- |
| every check proved                 | 115     | 98      |
| no violation, some check undecided | 348     | 356     |
| violated on some states            | 15      | 19      |
| violated on all states             | 11      | 10      |

Most open checks are library assertions that compare registers read back from the device. If assertions are left out, 426 and 393 contexts are fully proved.

The violations are real violations of the protocol as far as they were examined: pops of more tiles than were waited for in `layernorm`, a pack without reserve in `sort` and `bilinear`. The monitor sees the same at run time. **None of them was shown to produce a wrong result**, because the data happened to be there. One finding, a `groupnorm` variant without any valid buffer format, is in a variant that the program compiles and never executes.

The programs also ran under the monitor. In 411 WH and 501 BH contexts it reported 13 slots for each architecture. The static side had claimed all of them, and it claimed no others as definite [E-sim]. This supports the solver and says nothing about the contracts.

As an independent check, all programs ran with the assertions of the library enabled. **None stopped**, in agreement with the static side, which makes no definite claim about an assertion in a context that ran. However, none of its 86 *possible* assertion violations was confirmed either. They are noise until the paths are examined.

### 13.5 What agreement hides (E4)

An independent reviewer searched for wrong kernels that the static side accepts and found twelve defects. All were fixed and rerun.

| Layer                            | Defects    | Monitor silent as well | Found by                              |
| -------------------------------- | ---------- | ---------------------- | ------------------------------------- |
| solver                           | U1 to U4   | no                     | directed kernels                      |
| refinement from instructions     | U5 to U9   | three of five          | directed kernels and a register model |
| contracts and assertion lowering | U10 to U12 | U10 and U11            | reading the library                   |

Before the review, both backends had agreed on 912 production contexts, on all labelled kernels, and in 384,000 random steps. **None of this had shown any of the twelve.** Counterexample for U10:

```cpp
exp_tile_init<true, 0x3F800000, InputClamping::None>();  // loads the constants of the fast mode
exp_tile(0);                                             // reads LReg[12] as a constant of the exact mode
```

Both backends saw `exp` as the owner and accepted. After the fix the owner includes the shared template arguments, and both report it. Both simulators and the card compute wrong values for it.

**Conclusion.** A framework with one source of truth needs an oracle outside of it. This study uses device output, register traces and footprints.

### 13.6 Cost (E7, E8)

| Cost                                          | Current tools             | Prototype                           |
| --------------------------------------------- | ------------------------- | ----------------------------------- |
| Static, wall time for one context             | 0.80 s, linter            | 1.10 s                              |
| Static, peak memory                           | 114 MiB                   | 139 MiB                             |
| Solver alone                                  |                           | 0.9 ms (median)                     |
| `.text` on UNPACK, MATH, PACK relative to off | 6.2, 6.6, 3.1 (sanitizer) | 11.5, 7.4, 3.9 (monitor)            |
| Simulated time relative to off                | 4.5, 5.0, 3.6 (sanitizer) | 5.4, 5.4, 4.3 (monitor)             |
| Disabled                                      | byte-identical            | byte-identical, 612 of 612 contexts |

The static cost is dominated by the Clang frontend. **The monitor is larger and slower than the sanitizer.** Seven WH and two BH programs do not fit into the kernel buffer with it. It also checks more, but parity requires at least equal cost for equal checks, and that was not reached.

### 13.7 Path sensitivity (E6)

| Configuration, WH TTNN          | Contexts proved | Contexts with a violation |
| ------------------------------- | --------------- | ------------------------- |
| states joined at every block    | 46              | 10                        |
| at most 4 partitions            | 115             | 23                        |
| at most 64 partitions (default) | 115             | 26                        |
| at most 256 partitions          | 115             | 26                        |
| unreported writes havoc         | **5**           | 24                        |

The last row is what assumption (V) of Theorem 8 would require today. It is the honest measure of the distance between "no contract is violated" and "the hardware is in the right state".

### 13.8 Second architecture

Blackhole needed a compiler profile, one additional hook repair, and its own derived register map. Rules, solver and monitor did not change. The register map differs in content: the same kernel can be right on one architecture and wrong on the other (13.3).

## 14. Threats to validity

| Kind         | Threat                                                                                                      | Consequence                                                          |
| ------------ | ----------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------- |
| Hardware     | no Wormhole silicon, one Blackhole card                                                                     | WH results depend on a vendor simulator                              |
| Oracle       | ttsim leaves out instructions and is not cycle accurate                                                     | silent on `SFPLOADMACRO`, simulated times give an order of magnitude |
| Construct    | labels by the author of the rules                                                                           | recall on seeded defects is optimistic                               |
| Construct    | a violation is not a wrong result                                                                           | classes are kept apart, no bug is claimed for production kernels     |
| Internal     | contracts are extracted and checked with the same decoder                                                   | "no gap" is not independent evidence                                 |
| Internal     | the reviewer was an agent directed by the author of the study                                               | independence is limited                                              |
| External     | 163 TTNN programs for each architecture, small inputs, no models, no sharded or multi-device programs       | shares do not estimate rates in real workloads                       |
| Soundness    | (V), (S), (H) do not hold or are assumed                                                                    | clean means "no contract violated"                                   |
| Compiler     | Clang analyzes, GCC compiles                                                                                | trace comparison found no difference, which is no proof              |
| Completeness | windows are missing for functions listed by `attach.py`; sequential packs after one reserve are not counted | possible misses, listed in [06](06-static-verification-backend.md)   |

## 15. Related work in one page

[09](09-related-work.md) contains the review with sources and the reading depth of each.

| Line of work                                       | What is used here                                         | What differs                                          |
| -------------------------------------------------- | --------------------------------------------------------- | ----------------------------------------------------- |
| Typestate, and property simulation in ESP          | states of operations, merging by property state           | the state includes values, counts and register owners |
| Abstract interpretation, IFDS and IDE              | soundness by relation, exactness of distributive analyses | inlined kernels need no summaries                     |
| Runtime verification with residual analysis, Clara | Theorem 5                                                 | not implemented here                                  |
| Device interface languages, Devil                  | description of registers with typed access                | contracts at the level of library calls               |
| Configuration removal for accelerators, accfg      | configuration as state that persists between calls        | verification instead of optimization                  |
| GPU verification, GPUVerify and TensorRace         | reasoning about all schedules from one abstraction        | counters with one owner instead of barriers           |
| Synchronous dataflow                               | Theorems C3 and C4                                        | applied to threads of one kernel                      |
| ISA specification, Sail                            | possible check of contracts against instructions          | no such model of Tensix exists                        |

**No novelty is claimed.** The search was targeted and not systematic.

## 16. Decision and roadmap

### 16.1 Recommendation [R]

1. **Adopt the shared contract architecture (S2)** and reach it through the adapter (S1), which needs no change in TT-LLK.
2. **Do not remove any check of the LLK Sanitizer now.** Its replacement is conditional on the gates below.
3. **Report the four hook errors and the PACK defect upstream now.** This is useful in any case.
4. **Keep the current linter's front half**: log parsing, translation, target policy, diagnostics.

### 16.2 Gates

```mermaid
flowchart LR
    M0["M0<br/>honest incompleteness<br/>in the current linter"] --> M1["M1<br/>IR backend<br/>published hooks"]
    M1 --> M2["M2<br/>windows, registers,<br/>Blackhole"]
    M3["M3<br/>hook repairs<br/>upstream"] --> M4
    M2 --> M4["M4<br/>shared rules<br/>in TT-LLK"]
    M4 --> M5["M5<br/>monitor default"] --> M6["M6<br/>sanitizer retired"]
    M2 --> M7["M7<br/>balance of threads"]
```

| Step | Depends on      | Accept if                                                                                                    | Stop if                                                       |
| ---- | --------------- | ------------------------------------------------------------------------------------------------------------ | ------------------------------------------------------------- |
| M0   |                 | known false alarms are gone or marked incomplete, no seeded defect is lost                                   |                                                               |
| M1   |                 | no new failures on the corpus, every difference explained                                                    | nothing found that the old backend misses, within one quarter |
| M2   | M1              | labelled kernels pass, at most one false definite finding for 500 contexts                                   | contracts cannot be kept free of false alarms                 |
| M3   |                 | accepted, or rejected with a reason                                                                          |                                                               |
| M4   | M2, M3, consent | parity P1 to P12 on both architectures, disabled build byte-identical                                        | TT-LLK declines: stay at M2 with the overlay                  |
| M5   | M4              | cost not above the sanitizer's, one release without unexplained differences, **one run on Wormhole silicon** | size cannot be reduced: monitor stays optional                |
| M6   | M5              | decision of the maintainers                                                                                  |                                                               |
| M7   | M2              | seeded imbalance found, no false alarm on the corpus                                                         | fewer than a fifth of the kernels fit the hypotheses          |

### 16.3 Experiments that must precede a replacement

1. The register and PACK cases on Wormhole silicon.
2. A set of kernels that someone else labels, from families that were not analyzed here.
3. Hook read-back: compare each recorded value with the register after the call.
4. A monitor that is not larger than the sanitizer on any thread of the corpus.
5. All programs of the corpus finish with the monitor.

## 17. Traceability of the main claims

| Claim                                                | Kind           | Source                                                                                                   |
| ---------------------------------------------------- | -------------- | -------------------------------------------------------------------------------------------------------- |
| Both backends use one rule text                      | implementation | `prototypes/contract/include/ttc/rules.hpp`, `static/domain.cpp`, `include/ttc/monitor.hpp`              |
| Theorems 1 to 9, 11, 13, 15, 16, C1 to C6            | proof          | sections 4 to 11, model checks in `results/B-checks/`                                                    |
| Detection numbers                                    | experiment     | `results/P-join.json`, `results/P-metrics.json`                                                          |
| Register verdicts                                    | experiment     | `results/P-registers/`                                                                                   |
| PACK defect                                          | experiment     | `results/C-reconfig-repro.jsonl`                                                                         |
| Corpus verdicts, ablation                            | experiment     | `results/P-corpus/`, `results/P-ablation.json`                                                           |
| Agreement on programs                                | experiment     | `results/P-monitor-join.json`                                                                            |
| Assertions on the simulator                          | experiment     | `results/P-assertions.json`                                                                              |
| Disabled identity, cost                              | experiment     | `results/P-disabled-identity.jsonl`, `P-overhead.json`, `P-latency.json`, `P-monitor-compile-cost.jsonl` |
| Twelve defects                                       | review         | `working/R-review.md`, `results/R-checks/`                                                               |
| Hook errors of the sanitizer                         | experiment     | `results/A-hook-experiments.json`, [02](02-llk-sanitizer-audit.md)                                       |
| Effort classes, "maintenance" in the decision matrix | **estimate**   | [10](10-architectural-alternatives.md), [15](15-migration-roadmap.md)                                    |

## 18. Reproduction

The scripts expect the pinned tools under `/home/user/ttkl-env`: TT-Metal, SFPI, ttsim with the tracing patch, and the build of `prototypes/contract`. **They do not run from a fresh clone.** `evaluate.py` also imports `docs/probe.py` of the earlier research, which is not on this branch.

```bash
cd docs/research/unified-verification/prototypes/contract
export TTKL_SFPI_ROOT=/home/user/ttkl-env/sfpi-7.90.0/sfpi
sh derive.sh                                   # contracts and overlays
bash tests/run_host_checks.sh OUT              # parity and domains, about 15 s
bash run_cases.sh OUT                          # labelled kernels, static
python3 corpus_eval.py OUT.jsonl wh --jobs 28  # 489 contexts
bash device/run_campaigns.sh OUT off monitor sanitizer
python3 device/join.py OUT JOIN.json           # static, monitor, sanitizer, linter
python3 metrics.py METRICS.json JOIN.json REGISTER_JOIN.json...
python3 latency.py LATENCY.json                # on an idle machine
```

Each script documents its arguments. The review scripts are described at the top of `working/R-review.md`.
