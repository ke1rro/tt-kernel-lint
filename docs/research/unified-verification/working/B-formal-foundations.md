# B. Formal foundations

Track B, against the revisions in `00-shared-baseline.md`. Source paths starting with `SAN/` are under `tt-metal/tt_metal/tt-llk/tools/include/sanitizer/`, `API/` under `tt-metal/tt_metal/hw/inc/api/`, `WHL/` under `tt-metal/tt_metal/tt-llk/tt_llk_wormhole_b0/`, `WH/` under `tt-metal/tt_metal/hw/ckernels/wormhole_b0/metal/llk_api/`, `ISA/` under `tt-isa-documentation/TensixTile/TensixCoprocessor/`. Checks are in `results/B-checks/`, each script with its JSON output.

Two statements are kept apart everywhere:

- **Consistency (Layer 1).** The static analysis and the monitor agree about the *contract*. It says nothing about the chip.
- **Hardware meaning (Layer 2).** The contract describes the chip.

Layer 1 can be proved. Layer 2 rests on assumptions, most of which can be falsified by experiment but not discharged.

## 1. Concrete semantics

### 1.1 State, events, contracts

A finite set of fields $`F`$ is given. Field $`f`$ has a carrier $`T_f`$, an owner $`\mathrm{own}(f)\in \mathit{Threads}\uplus\{\mathsf{shared}\}`$, and may be indexed by a finite resource name (CB 0–31, semaphore 0–7, NoC 0–1, LReg). $`T_f`$ may contain the ghost value $`\mathsf{unset}`$, meaning "no event of this run established $`f`$". It is a fact about the run history, not about the register. States are $`\Sigma=\prod_f T_f`$.

An event is $`e=op(\vec a)`$ on thread $`t`$, architecture $`A`$. A **contract** for $`(op,A)`$ is a finite list of cases $`c=(\mathrm{when}_c,\mathrm{En}_c,\mathrm{Req}_c,\mathrm{upd}_c)`$, where the first three are predicates on $`(\vec a,\sigma)`$ and $`\mathrm{upd}_c`$ maps each $`f\in\mathrm{Mod}(c)`$ to an expression over the **pre-state** and $`\vec a`$, or to $`\mathsf{havoc}`$.

```math
\llbracket e\rrbracket(\sigma)=
\begin{cases}
\{\mathsf{hole}\} & \text{no case has } \mathrm{when}_c(\vec a,\sigma)\\
\{\mathsf{wait}\} & \text{a case applies and }\sigma\notin\mathrm{En}_c\\
\{\mathsf{ok}\}\times R_c(\sigma) & \sigma\in\mathrm{En}_c\cap\mathrm{Req}_c\\
\{\mathsf{viol}\}\times \Pi(c,\sigma) & \sigma\in\mathrm{En}_c\setminus\mathrm{Req}_c
\end{cases}
```

$`R_c(\sigma)`$ is the set of $`\sigma'`$ with $`\sigma'_f=\mathrm{upd}_c(f)(\sigma,\vec a)`$ on assigned fields, any $`\sigma'_f\in T_f`$ on havocked fields, and $`\sigma'_f=\sigma_f`$ on the frame $`F\setminus\mathrm{Mod}(c)`$. If several cases apply, take the union, which the author must declare as intended nondeterminism (section 8).

**Change to the baseline.** $`(\Sigma,R,\mathrm{En},\mathrm{Req})`$ identifies a missing case with $`R_e(\sigma)=\emptyset`$. I add the outcome $`\mathsf{hole}`$, because with $`R_e(\sigma)=\emptyset`$ alone an analysis computes $`\bot`$ after the event and reports nothing downstream, so a specification error silently reads as "unreachable, hence ok". I also add the violation policy $`\Pi`$, since execution after a violation is otherwise undefined.

An operation **without** a contract is $`\mathsf{unsup}(M)`$: $`R=`$ havoc on its footprint $`M`$ (all fields of the unit if $`M`$ is unknown), and its own requirement has verdict *unknown*. It is never identity.

### 1.2 After a violation

$`\Pi`$ is one of *halt* (no successor), *continue* ($`R_c(\sigma)`$), or *havoc* (any value on $`\mathrm{Mod}(c)`$). The LLK Sanitizer implements halt when `ENABLE_LLK_ASSERT` is set and continue when only `DEBUG_PRINT_ENABLED` is (`SAN/settings.h:7-10`). The current engine uses continue.

**Lemma 1 (the first violation does not depend on the policy).** [P] Let two semantics differ only in $`\Pi`$. A run prefix whose events are all $`\mathsf{ok}`$ except possibly the last exists in one iff it exists in the other. Hence "some violation is reachable" and the set of sites that can be the *first* violation of a run are policy independent.

*Proof.* $`\Pi`$ is consulted only at states outside $`\mathrm{Req}`$. Before the first such state the two transition relations coincide. $`\square`$

What does depend on the policy: the number of reports, the later sites reported, and precision. Halt acts as a **filter** (later states satisfy $`\mathrm{Req}`$), which section 6.2 shows is not harmless for an independent-attribute analysis.

### 1.3 Waiting is not failing, and requirements must be stable

A blocking event changes nothing until enabled. Other threads may change shared fields meanwhile, so the point at which $`\mathrm{Req}`$ is sampled matters.

**Lemma 2.** [P] If $`\mathrm{Req}_c`$ reads only fields that no other thread writes while $`e`$ waits, then sampling $`\mathrm{Req}_c`$ on arrival and on firing gives the same result. *Proof.* The read fields are unchanged between the two instants. $`\square`$

The lemma fails for shared fields. "Do not `SEMPOST` at `Max`" can be false on arrival and true on firing. The rule for the contract language is therefore: $`\mathrm{Req}`$ may mention a shared field only through a predicate that is *stable* under the other threads' actions, for example "at least $`n`$ pages are available to the only consumer". Everything else on shared fields belongs to $`\mathrm{En}`$ or to the concurrency model.

### 1.4 Constructs, each with the problem that needs it

| Construct               | Verification problem that needs it                                                                                                 | Evidence                                                               |
| ----------------------- | ---------------------------------------------------------------------------------------------------------------------------------- | ---------------------------------------------------------------------- |
| Typed fields            | Execute must use the broadcast type it was initialized with                                                                        | `WH/llk_math_binary_api.h:41-49,73-79` [S]                             |
| Resource index          | `cb_pop_front(c1)` after waiting only on `c0`                                                                                      | `docs/02` missing-wait pair                                            |
| Event parameters        | Same function, different formats or fidelity                                                                                       | as row 1                                                               |
| Case guard              | `set_fp32_dest_acc<enable>` is a no-op when `enable == DST_ACCUM_MODE`                                                             | `API/compute/compute_kernel_hw_startup.h:203-212` [S]                  |
| Requirement             | Operand format at execute equals the format at init                                                                                | `SAN/impl.h:592-600` [S]                                               |
| Simultaneous update     | `SFPTRANSP` permutes LReg contents, so validity tags move together. Sequential assignment would overwrite a source                 | `tt-llk/common/ckernel_sfpu_welfords_common.h:81` [S]                  |
| Frame                   | A srcA-only reconfigure leaves srcB alone                                                                                          | `WH/llk_unpack_common_api.h:142-149` [S]                               |
| Havoc                   | The same hook discards face geometry the function goes on to program                                                               | same lines [S]                                                         |
| Exit obligation         | Kernel ends with a DST section held, or an unfinished NoC write                                                                    | `docs/02` omitted release, `API/dataflow/dataflow_api.h:1949`          |
| Enabledness             | `SEMWAIT` on `MATH_PACK`, `cb_wait_front`                                                                                          | `WHL/common/inc/cmath_common.h` `math_dest_wait`, [I] `ISA/SEMWAIT.md` |
| Asynchronous completion | Publishing a page before its NoC read has completed                                                                                | `docs/08` section D                                                    |
| Counters                | Pages available, DST semaphore value (saturates at 15, not at `Max`)                                                               | [I] `ISA/SEMPOST.md`                                                   |
| Architecture case       | `SEMPOST` at `Max` is non-contractual on Wormhole and Blackhole, but **waits** on Quasar. `reduce_uninit` differs per architecture | [I] `ISA/SyncUnit.md:74`, `API/compute/reduce.h:100-120`               |
| Unsupported             | Hooks marked `unsupported()`, inline assembly, direct configuration writes                                                         | `SAN/api.h:99-106` [S]                                                 |

Deliberately absent, because no demonstrated problem needs them: quantifiers, loops, recursion, temporal operators, heap predicates, user-defined functions, arithmetic other than adding a parameter to a counter. Without them every per-event question over finite carriers is decidable by enumeration.

## 2. The monitor

### 2.1 An ideal three-valued monitor

Monitor values are $`V_f=T_f\uplus\{?\}`$ with $`\gamma(?)=T_f`$ and $`\gamma(x)=\{x\}`$. For $`m\in M=\prod_f V_f`$, $`\gamma(m)=\{\sigma\mid\forall f.\ \sigma_f\in\gamma(m_f)\}`$. Note that $`\mathsf{unset}\in T_f`$ is a known value while $`?`$ is ignorance.

A monitor has a step $`\delta_e:M\to M`$ and a verdict $`\chi_e:M\to\{\mathsf{ok},\mathsf{viol},\mathsf{unk}\}`$. It is **sound** if for all $`m`$ and $`\sigma\in\gamma(m)`$

```math
(\mathrm{S1})\ \sigma'\in R_e(\sigma)\Rightarrow\sigma'\in\gamma(\delta_e(m)),\qquad
(\mathrm{S2})\ \chi_e(m)=\mathsf{ok}\Rightarrow\sigma\in\mathrm{Req}_e,\quad \chi_e(m)=\mathsf{viol}\Rightarrow\sigma\notin\mathrm{Req}_e .
```

**Theorem 1 (tracking).** [P] Let a run be $`\sigma_0\,e_1\,\sigma_1\cdots e_n\,\sigma_n`$ and $`\sigma_0\in\gamma(m_0)`$. Assume *coverage*: every change of a tracked field is made by some $`e_i`$ that the monitor observes, with a contract satisfying (S1), and every value the monitor records for a parameter is that parameter's value or $`?`$. Then $`\sigma_i\in\gamma(m_i)`$ for all $`i`$, so an $`\mathsf{ok}`$ or $`\mathsf{viol}`$ verdict is correct about $`\sigma_{i-1}`$, and $`\mathsf{unk}`$ claims nothing.

*Proof.* Induction on $`i`$ with (S1). Then apply (S2). $`\square`$

**An operation the monitor does not see breaks both directions.** \[E-host, `b2_sanitizer.json`\] With one unhooked write $`h`$ to operand field $`f`$, the shortest witnesses are

- false violation: `configure f:=1`, `init snap:=2`, *$`h`$: f:=2*, `execute f=2`. The state is right, the monitor compares against 1.
- false ok: `configure f:=1`, `init snap:=1`, *$`h`$: f:=2*, `execute f=1`.

Replacing the unseen write by havoc removes every wrong verdict on the same state space (0 of 12,800 checked transitions, against 212 of 16,000 with the write unseen). Identity as the default for unknown code is therefore unsound in both directions, for monitors exactly as for static analysis.

**Kleene conjunction is sound but not the best verdict.** [P] For $`\mathrm{Req}=(f=1)\wedge(f=2)`$ and $`m_f=\,?`$ the best verdict is $`\mathsf{viol}`$, Kleene gives $`\mathsf{unk}`$. The loss is only towards $`\mathsf{unk}`$. It arises only if one unknown occurs in two conjuncts, which does happen (execute compares both its argument and the snapshot with the same operand field).

### 2.2 The LLK Sanitizer in this framework

Per execution unit the sanitizer's state is $`(\mathit{status},\mathit{seated},\mathit{spec},\mathit{snap},\mathit{oper},\mathit{silent})`$, the three field maps ranging over $`V_f`$. With `-` for a `StateDiscard` argument:

| Hook                                            | Update                                                                                                                | Report                                                                                                                                                                                                         |
| ----------------------------------------------- | --------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `configure`, `reconfigure` $`(\vec f:=\vec v)`$ | $`\mathit{oper}_f:=v`$, discarded fields **keep** their value                                                         | none                                                                                                                                                                                                           |
| `init<Op>`$`(\vec p,\vec f)`$                   | $`\mathit{status}:=I`$, $`\mathit{seated}:=Op`$, $`\mathit{spec}:=\,?`$ then $`p`$, $`\mathit{snap}:=\,?`$ then $`f`$ | none                                                                                                                                                                                                           |
| `execute<Op>`$`(\vec p,\vec f)`$                | if seated, $`\mathit{status}:=X`$. Otherwise nothing                                                                  | $`\mathit{seated}\ne Op`$. Or $`\mathit{spec}_p\ne v`$, or $`\mathit{oper}_f\ne v`$, where $`?\ne v`$ **counts as different**. Or $`\exists f.\ \mathit{snap}_f\ne\,?\wedge\mathit{snap}_f\ne\mathit{oper}_f`$ |
| `uninit<Op>`                                    | if seated, $`\mathit{status}:=U`$, $`\mathit{seated}`$ **unchanged**                                                  | same as execute                                                                                                                                                                                                |

[E-host] `b2_sanitizer_table.cpp` compiles the vendored headers and tabulates every event from every reachable state for two operations, two parameters, two operand fields, two values plus discard, and silent zones: 4,446 states and 1,138,176 transitions. The Python transcription of the table above agrees on all of them. This validates the transcription, not the sanitizer.

`init` does **not** copy the current operand. It records the values the *hook passes* (`SAN/impl.h:438-444`). This matters for section 7: the effect is a constant assignment, and only the guard relates two fields.

Deviations from the contract semantics. "False report" means a report although the requirement holds for some concrete state consistent with the record. "Miss" means silence although it fails.

| #   | Behaviour                                                           | Source                         | Consequence                                                                                                               | Class                       |
| --- | ------------------------------------------------------------------- | ------------------------------ | ------------------------------------------------------------------------------------------------------------------------- | --------------------------- |
| D1  | Field check fails on a recorded $`?`$                               | `SAN/types.h:570`              | False report. Sound only if $`?`$ is read as $`\mathsf{unset}`$ and "must have been declared" is part of $`\mathrm{Req}`$ | monitor mismatch            |
| D2  | Snapshot check skips $`?`$ in the snapshot                          | `SAN/types.h:605`              | Miss. Sound only if omitting a field asserts that the operation does not depend on it                                     | incomplete                  |
| D3  | $`?`$ in $`\mathit{oper}`$ with a known snapshot reports            | same line, via `equal`         | False report, as D1                                                                                                       | monitor mismatch            |
| D4  | $`\mathit{status}`$ is never tested. Seating is `record != nullptr` | `SAN/output.h:235`             | Miss: `init; uninit; execute` is accepted, and double `uninit`                                                            | incomplete                  |
| D5  | A discarded field in `reconfigure` keeps the old value              | `SAN/impl.h:417`               | Stale value: false report **and** miss. Real instance: `WH/llk_unpack_common_api.h:142-149`                               | monitor mismatch            |
| D6  | `hoistable` is stored and never read                                | `SAN/impl.h:199`               | Replacing a non-hoistable operation without `uninit` is accepted                                                          | incomplete                  |
| D7  | No exit check                                                       | no such entry point            | Missing `uninit` at kernel end is accepted                                                                                | incomplete                  |
| D8  | Discarded arguments of `execute` are not compared                   | `SAN/impl.h:468`               | Miss if the parameter matters                                                                                             | incomplete                  |
| D9  | One state per thread                                                | `SAN/api.h:26`, `trisck.cc:89` | Configuration written by another thread is unseen                                                                         | assumption (I) in section 5 |

The two treatments of $`?`$ (D1 against D2) are inconsistent only because one `known` bit encodes two different facts. A replacement needs **both** $`\mathsf{unset}`$ (a known fact, comparison fails) and $`?`$ (ignorance, comparison is unknown). With that split D1–D3 each become either a genuine violation or an honest unknown.

The exhaustive comparison with a concrete ground truth (one parameter, one operand field, every parameter assumed relevant) confirms D1–D5 and D8 with shortest witnesses, and finds no wrong $`\mathsf{ok}`$ or $`\mathsf{viol}`$ from the three-valued monitor when all writes are hooked. The transition counts in the JSON are sizes of a state graph, not frequencies in real kernels.

## 3. One rule text, two value domains (Layer 1)

This section covers the coordinator's prototype: rules `Configure`, `Reconfigure`, `Init`, `Execute`, `Uninit`, `Havoc`, written once over a value domain. Check: `b4_central.py`.

### 3.1 The shared step

A **value domain** $`D`$ provides constants, the two special values $`\mathsf{unset}`$ and $`?`$, and a comparison $`\mathrm{eq}_D:D\times D\to\{\mathsf{ok},\mathsf{unk},\mathsf{viol}\}`$. A **rule** is a straight-line program over load, assign (from an argument or a constant), reset, $`\mathrm{eq}_D`$, and Kleene conjunction ($`\mathsf{viol}`$ if any conjunct is $`\mathsf{viol}`$, else $`\mathsf{unk}`$ if any is, else $`\mathsf{ok}`$). Order verdicts by information: $`\mathsf{unk}\sqsubset\mathsf{ok}`$, $`\mathsf{unk}\sqsubset\mathsf{viol}`$.

- Monitor domain $`D_m=T\uplus\{\mathsf{unset},?\}`$.
- Static domain $`D_s=\{\mathsf{unset},?\}\uplus\mathrm{Const}(T)\uplus\mathrm{Sym}(\mathit{SSA})`$.

Let $`\rho`$ map each SSA name to its **current** run-time value. Then $`\gamma_\rho(\mathsf{unset})=\{\mathsf{unset}\}`$, $`\gamma_\rho(\mathrm{Const}\,c)=\{c\}`$, $`\gamma_\rho(\mathrm{Sym}\,v)=\{\rho(v)\}`$, and $`\gamma_\rho(?)=D_m`$. The last one includes the monitor's own $`?`$, so the monitor may know less than the static analysis only where the static value is $`?`$.

**Sound eq.** $`\mathrm{eq}_s`$ is sound for $`\mathrm{eq}_m`$ under facts $`\varphi`$ if for all $`\rho\models\varphi`$, $`x,y\in D_s`$, $`a\in\gamma_\rho(x)`$, $`b\in\gamma_\rho(y)`$: $`\mathrm{eq}_s(x,y)\sqsubseteq\mathrm{eq}_m(a,b)`$.

Consequences for the implementation: $`\mathrm{eq}_s(?,\cdot)=\mathsf{unk}`$. $`\mathrm{eq}_s(\mathrm{Sym}\,v,\mathrm{Sym}\,w)`$ for $`v\ne w`$ is $`\mathsf{unk}`$ unless $`\varphi`$ fixes both. $`\mathrm{eq}_s(\mathsf{unset},\mathrm{Sym}\,v)`$ may be $`\mathsf{viol}`$ only because $`\mathrm{eq}_m(\mathsf{unset},c)`$ is $`\mathsf{viol}`$ for **every** $`c`$. Whatever the monitor decides for $`(\mathsf{unset},\mathsf{unset})`$, the static table must decide the same.

**Theorem 2 (one step).** [P] Let $`\mathrm{eq}_s`$ be sound, $`\rho\models\varphi`$, $`m_f\in\gamma_\rho(s_f)`$ for all $`f`$, and $`b_i\in\gamma_\rho(a_i)`$ for all arguments. Run the same rule on $`(s,\vec a)`$ in $`D_s`$ and on $`(m,\vec b)`$ in $`D_m`$, giving $`(\nu_s,s')`$ and $`(\nu_m,m')`$. Then $`m'_f\in\gamma_\rho(s'_f)`$ for all $`f`$, and $`\nu_s\sqsubseteq\nu_m`$. So $`\nu_s=\mathsf{ok}\Rightarrow\nu_m=\mathsf{ok}`$ and $`\nu_s=\mathsf{viol}\Rightarrow\nu_m=\mathsf{viol}`$.

*Proof.* Induction over the rule text. Load, assign and reset move related values. A constant $`c`$ is related to $`\mathrm{Const}\,c`$. Each comparison satisfies $`\sqsubseteq`$ by soundness of $`\mathrm{eq}_s`$. Kleene conjunction is monotone for $`\sqsubseteq`$. The rule has no branches, so both runs execute the same instructions. $`\square`$

Checked exhaustively on a 4-field instance: 1,775,844 combinations of abstract state, valuation, facts, concretization and arguments, no violation.

If rules were allowed to branch on values, the proof would need a decided branch condition in $`D_s`$. A guard that only tests build constants is resolved before the rule is chosen, so branch-freedom is not a restriction there.

### 3.2 From steps to sites

A **partition** is $`d=(s,\varphi)`$ with $`\gamma(d)=\{(m,\rho)\mid\rho\models\varphi,\ \forall f.\ m_f\in\gamma_\rho(s_f)\}`$. The analysis computes a finite set $`P(\ell)`$ for every point $`\ell`$ of the inlined CFG, closed under the steps, with entry partition $`d_0`$. Define the **site verdict**

```math
V(\ell)=\begin{cases}\mathsf{dead}&P(\ell)=\emptyset\\ \mathsf{ok}&\text{all partitions ok}\\ \mathsf{viol}&\text{all partitions viol}\\ \mathsf{possible}&\text{some but not all viol}\\ \mathsf{unknown}&\text{otherwise}\end{cases}
```

Assumptions, all about the *program and the tools*, none about the chip:

- **(T) Trace inclusion.** The sequence of events and arguments the monitor observes is the label sequence of some path of the analysed CFG, with some $`\rho`$ history.
- **(A) Argument parity.** The static argument abstracts the value the monitor compares, **after** conversion to the field type. An argument that one side discards, the other side treats as $`?`$.
- **(E) Entry.** The monitor's initial state is in $`\gamma(d_0)`$.
- **(R) Rule parity.** Both sides use the same rule text, and $`\mathrm{eq}_s`$ is sound.
- **(K) Symbol discipline.** Section 3.3.

**Theorem 3 (consistency).** [P] Under (T), (A), (E), (R), (K), for every run and every visit to $`\ell`$: the pair (monitor state, $`\rho`$) at that visit is in $`\gamma(d)`$ for some $`d\in P(\ell)`$. Hence $`V(\ell)=\mathsf{ok}`$ implies the monitor says $`\mathsf{ok}`$ at every visit, $`V(\ell)=\mathsf{viol}`$ implies it says $`\mathsf{viol}`$ at every visit, and $`V(\ell)=\mathsf{dead}`$ implies no visit.

*Proof.* Induction on the length of the run. The base case is (E). For an event use Theorem 2. For a definition use Theorem 4. For a branch, the taken edge adds a fact that $`\rho`$ satisfies, so the partition is not discarded. A cap replaces partitions by one with a larger $`\gamma`$. The verdict clauses follow from Theorem 2 applied to the containing partition. $`\square`$

**What the theorem does not say.** Coordinator question (1) is therefore *true for the site verdict and false for a single partition*:

- "Violated" at $`\ell`$ does not mean that a run reaches $`\ell`$. Among 20,000 random programs, 33 sites are violated in all partitions and are never reached.
- A violated *partition* next to an ok one proves nothing. In 8 sites no run violates. The branch facts may be jointly infeasible in a way the analysis does not see.

So only $`\mathsf{ok}`$ and "$`\mathsf{viol}`$, if reached" may be reported as facts. $`\mathsf{possible}`$ must be worded as such.

**Corollary (what a monitor report implies).** [P] If the monitor says $`\mathsf{viol}`$ at $`\ell`$ on some run, then $`V(\ell)\in\{\mathsf{viol},\mathsf{possible},\mathsf{unknown}\}`$, or one of (T), (A), (E), (R), (K) is false. Since both sides share the contract, a contradiction ($`V(\ell)=\mathsf{ok}`$, monitor $`\mathsf{viol}`$) can **never** be blamed on the contract. It is evidence of a frontend, coverage or implementation bug. Conversely, agreement is **no** evidence that the contract is right.

**A subtle failure.** If the static side learns something the monitor cannot, $`V=\mathsf{ok}`$ while the monitor says $`\mathsf{unk}`$. Two ways: the static side misses a havoc the monitor sees (mutant `havoc_is_identity`, 137 of 20,000 programs), or the entry partition assumes a value where the monitor starts with $`?`$. A monitor that *reports* on $`?`$, as the LLK Sanitizer does (D1), then fires at a site proved ok. With $`\mathsf{unk}`$ reported separately this is a harmless loss.

### 3.3 When equality of symbols is sound

A field holding $`\mathrm{Sym}(v)`$ records the value $`v`$ had at the assignment. $`\gamma_\rho`$ reads it as the value of $`v`$ *now*.

**Theorem 4 (kill discipline).** [P] The invariant $`s_f=\mathrm{Sym}(v)\Rightarrow m_f=\rho(v)`$ holds along every path, and $`\mathrm{eq}_s(\mathrm{Sym}\,v,\mathrm{Sym}\,v)=\mathsf{ok}`$ is sound, if

1. every execution of the instruction defining $`v`$ first replaces $`\mathrm{Sym}(v)`$ by $`?`$ in all fields and removes every branch fact about $`v`$,
2. the $`\phi`$ nodes of a block are one **parallel** assignment executed on every entry to the block. A field holding $`\mathrm{Sym}(u)`$ where $`u`$ is an incoming value on this edge may be renamed to the $`\phi`$ that receives it, simultaneously for all $`\phi`$,
3. equality is by **name**. No reasoning about how $`v`$ was computed,
4. $`v`$ is not `undef` or `poison`,
5. names belong to one activation: everything is inlined, no recursion.

*Proof.* $`\rho`$ changes only at definitions. At a definition of $`v`$ no field mentions $`v`$ afterwards (1), other names keep their value, so the invariant is preserved. For $`\phi`$ nodes, $`\rho'(y_i)=\rho(u_i)`$ for all $`i`$ at once. A field renamed from $`\mathrm{Sym}(u_i)`$ to $`\mathrm{Sym}(y_i)`$ satisfies $`m_f=\rho(u_i)=\rho'(y_i)`$, a field holding a redefined name that no $`\phi`$ receives becomes $`?`$, others are unchanged (2). With (4), two uses of $`v`$ without an intervening definition see one value. $`\square`$

A value defined outside a loop is never killed inside it, so the usual case, initialize before the loop and execute inside with the same argument, stays provable. Two different loads of the same address have different names, so they compare as $`\mathsf{unk}`$ unless LLVM merged them.

Every condition is necessary. Each line below is a mutant of the same analysis on 20,000 random programs, compared with complete exploration of the concrete monitor.

| Condition dropped                         | Programs where Theorem 3 fails | Smallest failure                                                                                                    |
| ----------------------------------------- | ------------------------------ | ------------------------------------------------------------------------------------------------------------------- |
| none, no cap                              | 0                              |                                                                                                                     |
| none, cap 1, 2 or 4                       | 0                              |                                                                                                                     |
| (1) fields not killed                     | 101                            | `y=in; init(y); loop { execute(y); y=in }`: static ok, monitor ok or viol                                           |
| (1) facts not killed                      | 231                            | `loop { x=in }; execute(x)` after `init(1)`: old fact $`x=0`$ gives static viol, monitor ok or viol                 |
| (2) $`\phi`$ processed one by one         | 11                             | loop body swaps `x` and `y`: static ok, monitor ok or viol                                                          |
| (3) equality of stored names by structure | directed test                  | `loop { x=in; y=!x; execute(y); t=!x; init(t) }`: `y` and `t` have the same expression over different values of `x` |
| $`?`$ compares as ok                      | 572                            | any havoc before execute                                                                                            |

Condition 3 deserves care, because ScalarEvolution, GVN-style value numbers and "walk the operands" all reason about structure. The next lemma says when that is allowed.

**Lemma (freshness).** [P] Let $`w=\mathrm{op}(\dots,x,\dots)`$ in SSA form, $`w`$ not a $`\phi`$, and let $`U`$ be a point dominated by $`\mathrm{def}(w)`$. Whenever $`U`$ is reached, $`w`$ was computed after the most recent execution of $`\mathrm{def}(x)`$. So at $`U`$ the equation $`w=\mathrm{op}(\dots,x,\dots)`$ holds for the **current** values. *Proof.* Suppose $`\mathrm{def}(x)`$ ran after the last $`\mathrm{def}(w)`$ and before $`U`$. The rest of the run is a path from $`\mathrm{def}(x)`$ to $`U`$ that avoids $`\mathrm{def}(w)`$. Since $`\mathrm{def}(x)`$ dominates $`\mathrm{def}(w)`$, some path from the entry reaches $`\mathrm{def}(x)`$ without passing $`\mathrm{def}(w)`$. Joining both gives a path to $`U`$ that avoids $`\mathrm{def}(w)`$, contradicting dominance. $`\square`$ By induction it extends to operands of operands, up to $`\phi`$ nodes, loads and calls.

Two consequences:

- An **argument** of a hook may be evaluated structurally under the current facts, because its definition dominates the hook.
- A **stored** name may be stale. After the back edge, a field can hold $`\mathrm{Sym}(w)`$ from the previous iteration while $`x`$ is already new. Structural reasoning about it is allowed only at sites that $`\mathrm{def}(w)`$ dominates, or if a redefinition of $`x`$ also kills every stored name that transitively depends on $`x`$. Otherwise compare by name.

Condition 4: LLVM allows each use of an `undef` value to observe a different value ([L-full], LangRef, `B-related-work.md` [32]). In C++ this mostly needs an uninitialized read, which is undefined behaviour, so it is excluded by restricting the theorem to UB-free runs. The analysis should still demote a symbol to $`?`$ unless LLVM's `isGuaranteedNotToBeUndefOrPoison` holds.

**Argument parity is easy to break.** If a field is 8 bits wide, `init(256)` followed by `execute(0)` is ok for the monitor, while comparing the unconverted constants gives $`\mathsf{viol}`$. Arguments must be read after the conversion that the `StateVal` constructor performs, and a narrowing conversion of a symbol is a new symbol.

### 3.4 Removing checks that were proved

**Theorem 5 (residual monitor).** [P] Under the assumptions of Theorem 3, deleting the monitor's *check* at every site with $`V=\mathsf{ok}`$ does not change which runs report $`\mathsf{viol}`$. Deleting an *update* of field $`f`$ at an event is safe only if no remaining check reads $`f`$ before the next update of $`f`$.

*Proof.* A deleted check would have said ok. For updates, the condition says the deleted value is never read. $`\square`$

The second half is a backward liveness problem on the same CFG. The naive version is wrong: in `init(1); execute(1); if (b) execute(x)`, the first execute can be proved ok, but deleting the update made by `init` makes the second check read $`\mathsf{unset}`$. This is the residual-analysis idea of the runtime verification literature, see `B-related-work.md`.

### 3.5 Counts and lower bounds

The prototype adds windows (`Open`, `Use`, `Close`, `Drop`) over natural numbers, with operations `Less`, `Maximum`, `Subtract` and a static value $`\mathrm{AtLeast}(c)`$, $`\gamma=\{n\mid n\ge c\}`$. Theorem 2 extends without change if $`\mathrm{Less}_s`$ is sound in the sense above and, for $`f\in\{\max,\ominus\}`$ (saturating subtraction), $`f_m(a,b)\in\gamma_\rho(f_s(x,y))`$ for all represented $`a,b`$. [P] The induction has two more cases of the same form. The monitor stores counts in 16 bits, so parity also needs counts below 65,536.

$`\mathrm{AtLeast}(c)`$ breaks the bound on chains in section 4, because $`\mathrm{AtLeast}(c)\sqsubset\mathrm{AtLeast}(c-1)\sqsubset\dots`$ is as long as the largest count. Termination still holds, since the counts are well founded, but the bound then contains the value. Widening to $`?`$ after a fixed number of changes restores it.

### 3.6 Review of the prototype's solver

`b8_prototype.py` links the unmodified solver and monitor and runs both on the same small kernels. The prototype changed during the review, so there are two results, each with source hashes: `b8_prototype.json` (2026-12-23 19:37) and `b8_prototype_recheck.json` (19:52, after fixes by its author). The table describes the **first**.

| Kernel                                                        | Solver at the `use` site         | Monitor               | Broken hypothesis                                                                                                     |
| ------------------------------------------------------------- | -------------------------------- | --------------------- | --------------------------------------------------------------------------------------------------------------------- |
| `open(n); for (i=s;i<n;++i) { use(i); drop; open(i+1) }`      | satisfied in both states         | 8 reports for $`n=9`$ | Freshness: ScalarEvolution is asked about a stored $`\mathrm{Sym}(i{+}1)`$ at a site its definition does not dominate |
| `open(n); for (i=0;i<=n;++i) { if (i==n) open(n+1); use(i) }` | "violated in last iteration"     | no report             | The claim presumes that the slot is unchanged until the last iteration                                                |
| `open(8); recursive_function_that_drops(); use(0)`            | satisfied, call listed as opaque | 1 report              | (V): the havoc for opaque calls covers units, not windows                                                             |
| 16 independent `select` arguments in one block                | 65,536 states with a cap of 64   |                       | Theorem 6: the cap is applied on block entry only                                                                     |

The first and third are false ok verdicts, so Theorem 3 did **not** hold for that revision. The first needs a window whose size changes with the loop counter, which is unusual. The name-based rules (seat, fields, snapshot) are not affected. **In the second snapshot none of the four is reproduced.** The first and third are undecided, the second is no longer reported, and 16 selects end with 4 states. The calls that supply arguments in these kernels are opaque and now havoc the windows, which could hide the defects. So the first, second and fourth were repeated with arguments loaded from memory (`loaded_*`), with the same outcome. Controls: a loop with one use too many is still reported in its last iteration, and the correct loop is still proved. This is evidence on these inputs, not a proof of the solver.

By reading, not by proof, the kill discipline, the parallel treatment of $`\phi`$ nodes, and the evaluation of hook arguments meet Theorem 4 and the lemma.

The solver keys partitions by property state and intersects the facts of equal ones. Keys are never removed before the collapse, so a block changes at most $`k(1+f)+h+2`$ times for $`f`$ facts per partition, linear as in section 4.1.

Verdicts are sound per **event**, not per clause. The static record of an operation keeps values that the monitor has overwritten after another operation was seated. Then the seat clause already fails, so the conjunction is right, but a comparison under a clause mask that hides the seat clause may disagree.

## 4. Partitions with a cap

Let $`h`$ be the number of tracked fields plus the maximum number of branch facts at a point, and order partitions by $`d\sqsubseteq d'`$ iff every field of $`d'`$ is $`?`$ or equal to that of $`d`$, and $`\varphi(d')\subseteq\varphi(d)`$. Every strict chain has at most $`h+1`$ elements, **independently of how many constants or symbols occur**. All steps are monotone.

### 4.1 Termination

**Refuted: any cap terminates.** Recomputing each point from its predecessors and then merging down to $`k`$ can cycle. In 38 of 20,000 random programs a cap of 2 returns to an earlier non-fixpoint state. The reason is that "merge the two smallest" is not monotone.

**Theorem 6 (termination).** [P] Update a point by $`X\leftarrow\max\big(\kappa(X\cup\Delta)\big)`$, where $`\max`$ keeps only $`\sqsubseteq`$-maximal elements and $`\kappa`$ replaces partitions by upper bounds until at most $`k`$ remain. Then each point changes at most $`\binom{h+k+1}{k}`$ times and the analysis terminates.

*Proof.* Write $`X\sqsubseteq_H Y`$ if every element of $`X`$ is below some element of $`Y`$. Each update gives $`X\sqsubseteq_H X'`$. Let the co-rank of $`d`$ be the length of the longest chain above it, in $`0..h`$, and let $`s(X)`$ be the ascending list of co-ranks padded with $`\infty`$ to length $`k`$. *Claim:* for antichains $`X\sqsubseteq_H Y`$, $`X\ne Y`$, $`s(Y)<s(X)`$ lexicographically. Take the least co-rank $`c`$ at which $`X`$ and $`Y`$ differ as sets. For $`x\in X`$ of co-rank $`c`$ there is $`y\in Y`$ with $`x\sqsubseteq y`$. If $`y`$ had co-rank below $`c`$, it would also be in $`X`$, and $`x\sqsubset y`$ contradicts the antichain. So $`y`$ has co-rank $`c`$, hence $`x=y`$. Thus $`X`$'s elements of co-rank $`c`$ are a proper subset of $`Y`$'s, which gives the claim. There are $`\binom{h+k+1}{k}`$ such lists. $`\square`$

The antichain step is needed: without it two equivalent sets can alternate. Exhaustive search on small lattices confirms the bound. It is attained for $`k=1`$, and is not tight for $`k\ge2`$ (for example 11 against 15 for three fields, two values, $`k=2`$).

**A linear bound.** [P] Cap the number of *changes* rather than the size: after $`k`$ changes at a point, join everything there into one partition and keep it joined. Then a point changes at most $`k+h+1`$ times. *Proof.* After the switch there is one partition, which can rise at most $`h`$ times, plus the switch itself. $`\square`$ For $`h=8,k=8`$ this is 17 instead of 24,310. A cap on the *size* that collapses permanently does not give this bound, since partitions may keep absorbing each other below the cap.

### 4.2 Complexity

Let $`E`$ be the CFG edges, $`n`$ the events, $`F`$ the fields, $`k`$ the cap, $`C`$ the bound on changes per point ($`k+h+1`$ or $`\binom{h+k+1}{k}`$). Each change can deliver up to $`k`$ partitions along an edge, and inserting one costs $`O(k\,h)`$ comparisons:

```math
\text{time } O\big(C\,k\,(nF+E\,k\,h)\big),\qquad \text{memory } O(\text{blocks}\cdot k\cdot h).
```

Reprocessing only the changed partition instead of all $`k`$ removes one factor $`k`$. Inlining is outside this bound. A full inline tree can be exponential in call depth, which is a property of the program size after inlining, not of the analysis. Recursion or an unresolved call must be reported as incomplete or treated as havoc.

Symbols must come from a finite set. Creating a fresh symbol for each visit ("the old $`v`$") makes the domain infinite. Height still bounds each partition, so Theorem 6 survives, but only together with the cap.

### 4.3 What is lost at the cap

**Theorem 7.** [P] Let $`V_k`$ be the site verdict with a cap and $`V`$ the one without. If $`V(\ell)\ne\mathsf{dead}`$ then $`V_k(\ell)\in\{\mathsf{ok},\mathsf{viol}\}`$ implies $`V(\ell)=V_k(\ell)`$. The cap never turns ok into violated or the reverse.

*Proof.* Every uncapped partition $`d\in P(\ell)`$ lies below some capped $`d'`$. If $`d'`$ decides, then by monotonicity of the shared step $`d`$ decides the same. All capped partitions decide alike, so all $`d`$ do. $`\square`$

Joining loses three things: a field on which the partitions differ becomes $`?`$, the relation *between* two such fields, and branch facts not common to all.

- `snap=1,oper=1` joined with `snap=2,oper=2` gives $`(?,?)`$. The equality check was ok in both and becomes unknown.
- **Losing facts can create violated partitions.** Merging $`\{x{=}1,y{=}1\}`$ and $`\{x{=}0,y{=}0\}`$ forgets $`x\Leftrightarrow y`$. A later `if (x) init(1) else init(0)` followed by `if (y) execute(1) else execute(0)` then has an infeasible path with a definite mismatch. Uncapped: both sites ok. Cap 2: both sites have one ok and one violated partition (`directed` in the JSON). So "the cap only produces unknown" is **false for partitions**, true for site verdicts, where this shows as *possible*.
- **Dead code can come alive.** If $`V(\ell)=\mathsf{dead}`$, the capped result may be $`\mathsf{viol}`$ (one case in 20,000). This is consistent with Theorem 3, since no run reaches $`\ell`$.
- **Dropping** partitions instead of joining them is unsound (40 of 20,000 programs).

Recommendation: join first the partitions that agree on all *fields* and differ only in facts (this loses only facts), then those that differ in the fewest checked fields. Print for each unknown whether it came from a join, a havoc or an unresolved argument, since only the first is cured by a larger cap.

## 5. What it means for the chip (Layer 2)

Let $`H`$ be hardware states and $`\mu:H\to\Sigma`$ the intended reading of registers as fields. Ghost fields such as $`\mathsf{unset}`$ or "seated operation" are defined by history. Further assumptions:

- **(C) Contract correctness.** Each executed operation changes $`\mu(h)`$ within $`R_e`$, and works as intended whenever $`\mu(h)\in\mathrm{Req}_e`$.
- **(V) Coverage.** Every instruction that changes a tracked field belongs to an event with a contract, or to a havoc that includes the field.
- **(I) Non-interference.** No other thread, core or DMA changes a field the analysis treats as thread-owned.
- **(S) Sequential effects.** Configuration writes take effect in program order before the instructions that depend on them.
- **(B) Binary fidelity.** The GCC binary's event sequence satisfies (T).
- **(H) Entry.** $`\mu(h_0)\in\gamma(d_0)`$ for the state left by firmware and the previous kernel.

**Theorem 8.** [P] Under Theorem 3's (A), (R), (K) and (C), (V), (I), (S), (B), (H): if $`V(\ell)=\mathsf{ok}`$, every execution of $`\ell`$ starts in a state satisfying its requirement. *Proof.* Induction as in Theorem 3 with $`\mu(h)`$ in place of the monitor state. (V), (I), (S) supply that $`\mu(h)`$ changes only as the contracts say. $`\square`$

The converse direction needs one more assumption, that $`\mathrm{Req}_e`$ is *necessary*. Without it a violation is an API-policy finding, not a hardware failure.

| Assumption    | Used by                 | Can a tool discharge it?                                                                                                                                                                                                                                | Counterexample when dropped                                                                                                                                                                                                                               |
| ------------- | ----------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| (T), (B)      | both                    | Refutable: replay a recorded device trace through the CFG. Not provable by testing                                                                                                                                                                      | A `__cplusplus` branch that differs between GCC and Clang (`docs/02`). C++ leaves argument evaluation order open, so `f(init_a(), init_b())` may differ. In one probe the SFPI GCC and Clang for RISC-V both went left to right, which is not a guarantee |
| (A)           | both                    | Yes, by checking that arguments are taken after conversion                                                                                                                                                                                              | `init(256)`, 8-bit field                                                                                                                                                                                                                                  |
| (E), (H)      | E: consistency, H: chip | E: yes, compare `thread_init` with $`d_0`$. H: start from $`?`$ instead of assuming                                                                                                                                                                     | A register left by the previous kernel. `thread_init` marks the record unset, the register is not                                                                                                                                                         |
| (R), (K)      | both                    | R: by construction. K: yes, structural test of the pass                                                                                                                                                                                                 | Section 3.3                                                                                                                                                                                                                                               |
| (V)           | chip only               | Partly: every reachable hardware write without a contract becomes havoc. Needs a complete list of write primitives, including MMIO stores and inline assembly                                                                                           | Theorem 1's unhooked write                                                                                                                                                                                                                                |
| (C)           | chip only               | No. The frame part can be audited (section 8)                                                                                                                                                                                                           | A hook that records a wrong value satisfies every consistency test                                                                                                                                                                                        |
| (I)           | chip only               | Partly, from per-thread write footprints. The granularity is bits, not words: UNPACK and MATH write different bits of the word at `ALU_FORMAT_SPEC_REG0_SrcA_ADDR32` (`WHL/common/inc/cunpack_common.h:811-839`, `WHL/llk_lib/llk_math_common.h:33-51`) | UNPACK rewrites a format field that MATH assumes                                                                                                                                                                                                          |
| (S)           | chip only               | No general method here. Needs a separate fence check                                                                                                                                                                                                    | A RISC MMIO store overtaking queued Tensix instructions                                                                                                                                                                                                   |
| Req necessary | meaning of *viol*       | No                                                                                                                                                                                                                                                      | `reduce_uninit`'s MATH step has an empty body on Wormhole                                                                                                                                                                                                 |

**The Layer 1 rows are nearly all mechanical. The Layer 2 rows are not.** In particular interference and asynchrony do **not** affect monitor/static agreement, since the monitor's state is software driven only by the event sequence. A perfect agreement rate in testing therefore says nothing about (C), (V), (I) or (S).

## 6. Static domains compared

Notation: $`C\subseteq\Sigma`$ is a set of reachable states, $`n`$ statements, $`E`$ edges, $`w`$ the machine word size. "Exact" means the analysis computes the abstraction of the true collecting semantics of **the CFG**, in which every path counts as feasible.

### 6.1 Independent attributes

$`\alpha_I(C)_a=\{\sigma_a\mid\sigma\in C\}`$, $`\gamma_I(X)=\{\sigma\mid\forall a.\ \sigma_a\in X_a\}`$, ordered by inclusion, join is union, with a separate $`\bot`$ for "not reached". Let $`U=\biguplus_a T_a`$ be the set of facts, $`|U|=u`$.

Say that $`Z\subseteq\Sigma`$ is a **rectangle** if $`Z=\prod_a Z_a`$ or $`Z=\emptyset`$. For an event $`e`$ and an output fact $`(a,v)`$ let $`A_{a,v}=\{\sigma\mid\exists\sigma'\in R_e(\sigma).\ \sigma'_a=v\}`$, the pre-states from which $`a`$ can become $`v`$.

**Theorem 9 (when marginals are exact).** [P] For an event $`e`$ the following are equivalent.

1. Some function $`F`$ satisfies $`\alpha_I(R_e(C))=F(\alpha_I(C))`$ for every nonempty $`C`$. (Both sides may be $`\bot`$.)
2. For every output fact, $`\Sigma\setminus A_{a,v}`$ is a rectangle.
3. For every output fact, $`A_{a,v}`$ is a union of conditions on **one** attribute each: $`A_{a,v}=\bigcup_c\{\sigma\mid\sigma_c\in Z_c\}`$ (or all of $`\Sigma`$).

*Proof.* (2⇔3) The complement of $`\prod_c Y_c`$ is $`\bigcup_c\{\sigma_c\notin Y_c\}`$. (3⇒1) $`v\in\alpha_I(R_e(C))_a`$ iff $`C\cap A_{a,v}\ne\emptyset`$ iff some $`\alpha_I(C)_c\cap Z_c\ne\emptyset`$, which depends only on $`\alpha_I(C)`$. (1⇒2) Let $`B=\Sigma\setminus A_{a,v}\neq\emptyset`$ and $`\bar B=\gamma_I(\alpha_I(B))`$. Both have the same marginals, so by (1) $`R_e(B)`$ and $`R_e(\bar B)`$ have the same marginals. No state of $`B`$ yields $`(a,v)`$, so none of $`\bar B`$ does, hence $`\bar B\subseteq B`$ and $`B`$ is a rectangle. $`\square`$

*Corollary.* A deterministic event is exact iff each output attribute depends on at most one input attribute. *Proof.* If $`a`$ takes the values $`v_1,\dots,v_k`$, $`\{\sigma_a'\ne v_i\}`$ is a rectangle for each $`i`$, so $`\{\sigma'_a=v_i\}`$ is an intersection of rectangles, hence a rectangle whose complement is a rectangle. Such a set constrains a single attribute, and two of them can be disjoint only if it is the same one. $`\square`$

**Theorem 10 (paths).** [P] If every event of a program satisfies Theorem 9, the marginals at every point equal those of the relational analysis, over all valid call paths, and procedure summaries lose nothing. *Proof.* $`\alpha_I`$ commutes with each event and with unions, hence with every path and with the union over paths. $`F`$ is a union of unary conditions, so it distributes over union and summary composition is exact. $`\square`$

**Theorem 11 (guards).** [P] For a requirement $`\mathrm{Req}`$ with $`\mathrm{Bad}=\Sigma\setminus\mathrm{Req}`$: deciding "some state in $`C`$ is bad" from marginals is exact for all $`C`$ iff $`\mathrm{Req}`$ is a rectangle, that is, a conjunction of single-attribute conditions. Deciding "all states in $`C`$ are bad" is exact iff $`\mathrm{Bad}`$ is a rectangle. Both hold only for a condition on a single attribute. *Proof.* As (1⇔2) above, with $`\mathrm{Bad}`$ and $`\mathrm{Req}`$ in the role of $`A`$. $`\square`$

All three are confirmed exhaustively on state spaces $`2\times2`$, $`2\times3`$, $`2\times2\times2`$, $`3\times3`$: every subset as output fact or requirement, against every set of states (`b3_static_domains.json`, 0 disagreements).

### 6.2 The prior claim, corrected

The claim in `docs/claude-research/03` §3.3 is **true under its stated hypotheses** (each attribute gets a constant or its old value, guards test one attribute, nothing filters). It also needs totality of $`R_e`$ and the separate $`\bot`$, since $`G\cup(K\cap\emptyset)=G`$ would invent states on dead paths. Four corrections:

1. **Copies do not lose marginals.** The table in §3.5 says "copy operand format into a snapshot" loses information. By Theorem 9 a copy is exact on marginals (each output has one source). What fails is the later *guard* `snap = oper`, which is not a rectangle. The distinction matters for cost: copies need only a bit matrix, the guard needs correlation.
2. **The real `init` does not even copy.** It assigns hook arguments (section 2.2), so the *effect* is GEN/KEEP once the argument is known. The non-rectangular guard is the only obstacle. Baseline wording such as "snapshot := current operand" should be corrected.
3. **Filters are not covered.** With at least two non-trivial attributes, `assume a = 0` is never exact: from $`\{(0,0),(1,1)\}`$ the truth is $`b=0`$, marginals say $`b\in\{0,1\}`$. Branch conditions, waits, and halt-on-violation are all filters. The measured equality "with path sensitivity (140 = 140)" is therefore an observation about that corpus, **not** an instance of the theorem.
4. **State guards with effects** (`if a = 0 then b := 1`) are not exact. Guards on build constants are, because they are resolved first.

"Definite" from marginals is sound but incomplete for a conjunction of two attributes, as `docs/03` already notes. Theorem 11 says exactly when.

### 6.3 GEN/KEEP and bit matrices

GEN/KEEP is the subclass of Theorem 9 where each $`A_{a,v}`$ is $`\Sigma`$, $`\emptyset`$, or $`\{\sigma_a=v\}`$. The general class is a relation $`M\subseteq(U\uplus\{0\})\times U`$ (the 0 row holds generated facts), applied by union and composed as relations. This is the IFDS flow-function representation [L-full, introduction], Reps, Horwitz, Sagiv, `B-related-work.md` [7].

|                                                | GEN/KEEP               | bit matrix                                                                    |
| ---------------------------------------------- | ---------------------- | ----------------------------------------------------------------------------- |
| Composition                                    | $`O(u/w)`$             | $`O(u^3/w)`$ dense, $`O(\sum_a\lvert T_a\rvert^3/w)`$ if attributes never mix |
| Memory per summary                             | $`2u`$ bits            | $`(u+1)u`$ bits                                                               |
| Longest chain                                  | $`2u+2`$ with $`\bot`$ | $`u(u+1)+2`$                                                                  |
| Sweeps of a reducible CFG in reverse postorder | at most $`d+2`$        | not bounded by $`d`$                                                          |

$`d`$ is the largest number of back edges on an acyclic path.

**Proposition 12.** [P, given the cited acyclic-path property] Computing GEN/KEEP *summaries* needs at most $`d+2`$ sweeps, for irreducible graphs with $`d`$ taken for the chosen depth-first order. *Proof.* Appending an edge maps $`(G,K)`$ to $`(G_e\cup(K_e\cap G),\,K_e\cap K)`$. This is itself a GEN/KEEP function on $`2u`$ bits, and for such frameworks a fact arrives along an acyclic path from where it is generated (Kam and Ullman, [L-abs], `B-related-work.md` [33]). An acyclic path with $`r`$ retreating edges is traversed in $`r+1`$ sweeps, plus one to detect stability. $`\square`$ On 20,000 random graphs the bound is attained and never exceeded.

This sharpens the cost bound in `docs/claude-research/03` ($`O(E\cdot b\cdot b/64)`$): within one procedure it is $`O((d+2)(n+E)\,u/w)`$. Recursive components repeat it once per summary increase.

A matrix has no such bound. A loop that rotates $`p`$ states needs $`p+1`$ sweeps (measured: 3, 4, 6, 9, 17 for $`p=2,3,5,8,16`$). Real rotations: the DST half flips on every section (`WHL/common/inc/cmath_common.h` `dest_section_flip`), and a CB write pointer advances modulo the capacity.

*What GEN/KEEP cannot decide, minimal case:* flip a bit twice, require the original value. *What a matrix cannot decide:* `if (*) {f:=1; s:=1} else {f:=2; s:=2}`, require $`s=f`$.

### 6.4 Constant environments

$`\mathit{Env}=\prod_x(\mathit{Const}\cup\{\top\})`$ with $`\bot`$, join is equality-or-$`\top`$, height $`\lvert\mathit{Var}\rvert+2`$. Constant assignment and copy are distributive, $`x:=ay+b`$ is distributive in the IDE sense, $`z:=x+y`$ is not: joining $`\{1,2\}`$ with $`\{2,1\}`$ loses $`z=3`$. For non-distributive functions the fixpoint is sound but may be above the join over paths. Our contracts perform no arithmetic on configuration values, so within the rule text only comparisons lose, by the join.

Summaries: a finite table over *relevant* constants, or inlining. Time $`O(E\lvert\mathit{Var}\rvert^2)`$, memory $`O(\text{blocks}\cdot\lvert\mathit{Var}\rvert)`$. *Cannot decide:* the same $`s=f`$ example.

### 6.5 Property-indexed environments

$`D=Q\rightharpoonup\mathit{Env}`$: one environment per property state $`q\in Q`$, absent means unreachable. $`\alpha(C)(q)=\bigsqcup\{\beta(\mathit{env})\mid(q,\mathit{env})\in C\}`$, joins are per $`q`$. Transformers are monotone if the property step is monotone in the environment. They are not distributive (constants, and undecided branches go to both sides).

Height is $`\lvert Q\rvert(\lvert\mathit{Var}\rvert+2)`$. Time $`O(E\,\lvert Q\rvert^2\,\lvert\mathit{Var}\rvert^2)`$ in the worst case, because one state may split into all others, and $`O(E\,\lvert Q\rvert\,\lvert\mathit{Var}\rvert^2)`$ when each step has one successor. Summaries map entry states to exit states, a further factor $`\lvert Q\rvert`$. Section 4 is this domain with an explicit cap instead of a fixed $`Q`$. Trace partitioning is the same construction with control history as the index.

*Cannot decide:* two paths with **equal property state** and different correlated values: `if (b) fmt=1 else fmt=2` before any configure, then `configure(fmt)` and `if (b) execute(1) else execute(2)`. Property state is the same at the first join, so $`b\Leftrightarrow\mathit{fmt}`$ is lost. Adding $`b`$ to the index repairs this instance.

### 6.6 Credits

For one consumer of one CB, let $`\ell`$ be the number of pages the thread **knows** to be available. `wait_front(n)`: $`\ell:=\max(\ell,n)`$. `pop_front(n)`: require $`\ell\ge n`$, then $`\ell:=\ell-n`$. The producer side is symmetric with free pages and `reserve_back`, `push_back`. Order by $`\ge`$, join is $`\min`$, unreachable is $`\infty`$.

- **The knowledge is stable.** [P] The only other actor on this count, the producer, can only increase it. So "at least $`\ell`$ available" cannot be invalidated by the peer. This needs a single producer, a single consumer, and occupancy within $`[0,\mathit{capacity}]`$ so that 16-bit differences do not wrap (`WH/../llk_io/llk_io_unpack.h` `llk_wait_tiles`).
- **Exact for constant counts.** [P] The domain is a chain, so every monotone function distributes over $`\min`$, and "some path pops too much" holds iff the minimum over paths is below $`n`$.
- **Termination.** Lower bounds are natural numbers going down, so chains are finite without widening, but as long as the largest count. Widen to 0 after a few steps.
- **Summaries are not closed under join.** Functions $`\ell\mapsto\max(\ell+a,b)`$ compose exactly, with $`(a,b);(c,d)=(a+c,\max(b+c,d))`$. The pointwise minimum of two such functions is generally not one. Taking $`(\min a,\min b)`$ is sound and lossy: for $`\max(\ell-3,1)`$ and $`\max(\ell-2,0)`$ at $`\ell=3`$ the truth is 1, the summary gives 0. Keep a small set of pairs, or inline.

*Cannot decide:* symbolic counts, `wait(n); pop(m)` with $`n=m`$ only at run time. This needs equality of symbols as in section 3.3, then affine relations. Two further obligations are not about $`\ell`$: $`n\le\mathit{capacity}`$, else the wait never returns, and the pointer must hit the end of the buffer exactly, since only `==` wraps (`API/dataflow/dataflow_api.h:220-223`). The second is a rotation modulo the capacity, so a matrix, not GEN/KEEP.

## 7. Which backend does an event need?

**Input.** A finite contract case set after substitution of build constants. **Output.** For each output fact one of `gen`, `kill`, `keep`, `matrix`, `correlated`, and for each requirement whether it is a rectangle.

Procedure for each $`a\in\mathrm{Mod}(e)`$, with $`\mathrm{Dep}(a)`$ the attributes its update and the case guards read:

1. Enumerate $`\Pi=\prod_{c\in\mathrm{Dep}(a)}T_c`$ and compute $`A_{a,v}\subseteq\Pi`$ for each $`v`$.
2. $`A_{a,v}=\Pi`$: **gen**. $`A_{a,v}=\emptyset`$: **kill**. $`A_{a,v}=\{\sigma_a=v\}`$: **keep**.
3. Otherwise let $`B=\Pi\setminus A_{a,v}`$ with projections $`B_c`$. If $`\lvert B\rvert=\prod_c\lvert B_c\rvert`$: **matrix**, with an edge $`(c,x)\to(a,v)`$ for each $`x\in T_c\setminus B_c`$.
4. Otherwise **correlated**. Report the attributes $`c`$ with $`B_c\neq T_c`$ or on which membership depends. They must be tracked jointly.

Attributes outside $`\mathrm{Mod}(e)`$ are keep. Apply step 3's test to $`\mathrm{Req}`$ and to $`\mathrm{Bad}`$.

**Theorem 13.** [P] The result is `gen/kill/keep` for all facts iff some GEN/KEEP pair equals $`\alpha_I\circ R_e`$ on all nonempty sets, and never `correlated` iff any exact transformer on marginals exists. *Proof.* For the first part, apply a GEN/KEEP pair to a singleton $`\{\sigma\}`$: $`\sigma\in A_{a,v}`$ iff $`v\in G`$ or ($`v\in K`$ and $`\sigma_a=v`$), which gives exactly the three shapes. Conversely both sides are additive, so agreement on singletons suffices. The second part is Theorem 9, with $`\lvert B\rvert=\prod\lvert B_c\rvert`$ iff $`B=\prod B_c`$. $`\square`$ The brute-force search over all pairs $`(G,K)`$ agrees on every case of the four state spaces.

**Complexity.** $`O\big(\sum_a\lvert T_a\rvert\prod_{c\in\mathrm{Dep}(a)}\lvert T_c\rvert\big)`$ per event instance, exponential only in $`\lvert\mathrm{Dep}(a)\rvert`$, which is 0 to 2 for every rule in the prototype.

**The answer is a sound fallback, not a failure.** An event classified `correlated` may still be run on marginals with $`F(X)=\alpha_I(R_e(\gamma_I(X)))`$. It is then sound and imprecise, and the tool can say so.

**Unknown parameters.**

- *Fresh.* If the parameter may be any $`p\in P'`$ and is not used again, the event is $`\bigcup_p R_{e_p}`$ and $`A_{a,v}=\bigcup_pA^p_{a,v}`$. [P] Each class is closed under this union (`gen` absorbs, `keep` ∪ `kill` is `keep`, unions of unary conditions are unary), so **eligibility survives**, and $`(\bigcup G_p,\bigcup K_p)`$ is exact. An unknown constant assignment becomes "generate every candidate". Requirements intersect over $`p`$, and rectangles are closed under intersection.
- *Rigid.* If the same unknown $`p`$ is used by two events, $`\bigcup_p(R_{e_p};R_{e'_p})\subsetneq(\bigcup_pR_{e_p});(\bigcup_pR_{e'_p})`$. Example: `init(p); execute(p)` with $`p\in\{1,2\}`$ is always right, joined events report a possible mismatch. Each event is individually eligible, so an event-local procedure **cannot** detect this. Remedy: partition on $`p`$, or use $`\mathrm{Sym}(p)`$.
- *Unbounded $`P'`$.* The rule text only copies and compares for equality. The finite set of constants occurring in one build plus one value "other" suffices, provided `other = other` evaluates to $`\mathsf{unk}`$. Treating it as equal is unsound.

So the decision must be made per **build-specialized** instance, and its result is a property of events, not of whole programs.

## 8. Contract well-formedness

All algorithms enumerate finite carriers restricted to the fields a contract reads. None of them uses hardware evidence except the frame audit.

**Cases.** Total: $`\bigcup_c\mathrm{when}_c=\Pi`$. Disjoint: $`\mathrm{when}_c\cap\mathrm{when}_{c'}=\emptyset`$ unless declared nondeterministic. $`O(\#\text{cases}\cdot\lvert\Pi\rvert)`$. In general coNP-complete (tautology), here $`\lvert\Pi\rvert`$ is small. Also check $`R_c(\sigma)\neq\emptyset`$ on $`\mathrm{En}_c`$.

**Invariants.** For a declared $`\mathrm{Inv}`$: $`\Sigma_0\subseteq\mathrm{Inv}`$, and $`R_c(\mathrm{Inv}\cap\mathrm{En}_c\cap\mathrm{Req}_c)\subseteq\mathrm{Inv}`$ for all $`c`$. If execution continues after violations, the second must hold without $`\mathrm{Req}_c`$.

**Reachability.** Starting from $`\Sigma_0`$, close under all *legal* events in any order. A requirement disjoint from the result can never be met, so the rule is wrong or dead. A state outside it is dead. Per attribute this is a graph search in $`O(\text{states}\cdot\text{rules})`$, over-approximate because legality is itself a filter. So "unsatisfiable" is reliable and "satisfiable" is not.

I ran it on `specs/api_spec.yaml` (`b7_wellformed.json`). It finds **one** anomaly: on Wormhole, `pack_tile` and `pack_block` accept mode `custom_mm_pack`, which only Blackhole rules set. That is harmless. The known wrong entries (`reduce_uninit` on UNPACK, `set_fp32_dest_acc`, `tile_regs_wait`) are **not** found, because they are internally consistent. *Internal checks measure hygiene, not correctness.*

**Architecture overrides.** Let $`\mathcal C_A`$ be the base contract with overrides applied. Mechanical errors: an override of a missing operation or case, two overrides of one case, cases no longer total. Beyond that, say $`\mathcal C_A`$ *refines* the base if $`\mathrm{Req}_{base}\subseteq\mathrm{Req}_A`$, $`\mathrm{En}_{base}\subseteq\mathrm{En}_A`$, and $`R_A(\sigma)\subseteq R_{base}(\sigma)`$ for $`\sigma\in\mathrm{Req}_{base}`$.

**Proposition 14.** [P] If $`\mathcal C_A`$ refines the base, a program with $`V=\mathsf{ok}`$ everywhere under the base satisfies all requirements on $`A`$. *Proof.* Induction along a run: each state is reachable under the base, so it is in $`\mathrm{Req}_{base}\subseteq\mathrm{Req}_A`$, and the next state is allowed by $`R_{base}`$. $`\square`$ Without refinement the analysis must run once per architecture. Refinement on $`\mathrm{En}`$ says nothing about progress unless no wait is added: `SEMPOST` at `Max` waits on Quasar only, so it does not refine.

### 8.1 What a frame audit proves

Let $`\mathrm{supp}(f)`$ be the registers (as **bits**) that $`\mu_f`$ reads, $`W(e)`$ the bits some execution of $`e`$ writes, $`W^{\uparrow}\supseteq W(e)`$ an over-approximation (static extraction with all paths and resolved addresses), and $`W^{\downarrow}\subseteq W(e)`$ an under-approximation (traced writes in ttsim).

**Theorem 15.** [P]

1. *Frame.* If $`W^{\uparrow}\cap\mathrm{supp}(f)=\emptyset`$ for every $`f\notin\mathrm{Mod}(e)`$, then $`e`$ really leaves those fields unchanged.
2. *Havoc.* The contract "havoc every $`f`$ with $`W^{\uparrow}\cap\mathrm{supp}(f)\ne\emptyset`$, keep the rest" is correct for **any** operation, including one nobody has modelled.
3. *Missing effect.* If a trace shows a write that **changes** $`\mu_f`$ for some $`f\notin\mathrm{Mod}(e)`$, the contract is wrong.
4. *Fictitious effect.* If $`f:=c`$ is claimed and $`W^{\uparrow}\cap\mathrm{supp}(f)=\emptyset`$, the claim is false from every pre-state with $`\mu_f\ne c`$.

*Proof.* $`\mu_f(h)`$ depends only on $`\mathrm{supp}(f)`$, so it can change only if a supporting bit is written. (3) and (4) are direct. $`\square`$

| Footprint                   | $`f\notin\mathrm{Mod}`$ but written                                   | $`f\in\mathrm{Mod}`$ but not written |
| --------------------------- | --------------------------------------------------------------------- | ------------------------------------ |
| Over-approximation          | Candidate only, may be a path that never runs                         | **Proof** of a fictitious effect     |
| Under-approximation (trace) | **Proof** if the value changed. Writing the same value is no evidence | Candidate only                       |

*Not proved by any frame audit:* the value written, the condition under which it is written, the requirement, the order of writes, writes by other threads, and the choice of $`\mathrm{supp}`$ itself. A clean audit against a **trace** proves nothing about the frame (1,016 of 8,192 cases of the small model have a clean trace audit and a wrong frame).

Two limits deserve emphasis.

- **Ghost fields escape.** If $`\mathrm{supp}(f)=\emptyset`$, as for a mode that is only the name of an API call, the audit is vacuous. The value of the method depends on giving each mode a register support (MOP configuration, address modifiers, format fields). This is the practical reason to describe modes by what they write.
- **Kill needs *must*-write.** $`f:=c`$ erases the old value on every path. That requires $`f`$ to be written on **every** path of $`e`$, which neither $`W^{\uparrow}`$ nor $`W^{\downarrow}`$ shows. Use a separate must-write set (intersection over paths). Otherwise use "keep or $`c`$".

Read footprints help dually: if $`e`$ reads bits of $`\mathrm{supp}(f)`$ and $`\mathrm{Req}_e`$ does not mention $`f`$, a requirement may be missing. If $`\mathrm{Req}_e`$ mentions $`f`$ but no over-approximated read touches $`\mathrm{supp}(f)`$, the requirement is an *API policy*, not a hardware need. That gives a mechanical criterion for the baseline's outcome classes.

## 9. Checks

| Script                                                     | Covers                                       | Result                                                                                                                                                |
| ---------------------------------------------------------- | -------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------- |
| `b2_sanitizer.py`, `b2_sanitizer_table.cpp`                | Section 2                                    | Model equals the headers on 1,138,176 transitions. Deviations D1–D5, D8 reproduced                                                                    |
| `b3_static_domains.py`                                     | Theorems 9, 11, 13, Propositions 12, credits | 0 disagreements                                                                                                                                       |
| `b4_central.py`                                            | Theorems 2–4, 6, 7                           | 0 failures in 20,000 programs for six cap settings. All mutants but structural equality are killed by random programs, that one by a directed program |
| `b7_wellformed.py`                                         | Theorem 15, section 8                        | 0 failures, one anomaly in the rule file                                                                                                              |
| `b8_prototype.py`, `b8_kernels.cpp`, `b8_solver_probe.cpp` | Section 3.6                                  | Four defects in the first snapshot, none in the second                                                                                                |

Random programs have at most two input variables, one unit, and structured control flow. They support the proofs and do not replace them.
