# 9. Related work

Question: **which published technique addresses a problem that was demonstrated in this project, and what would adopting it cost?**

The search was targeted and not systematic. "Not found" below does not mean "does not exist", and **nothing here supports a claim of novelty**. Detailed notes are in [working/B-related-work.md](working/B-related-work.md).

Reading depth: [F] full text opened and the used passages read, [A] abstract or official summary only, [M] cited from memory or through another source, not opened. Access date 2026-12-23.

## 9.1 Problems that a technique has to address

| Problem | Demonstrated by                                                                 |
| ------- | ------------------------------------------------------------------------------- |
| P1      | the same rule written twice, with differences ([02](02-llk-sanitizer-audit.md)) |
| P2      | stale configuration or operand snapshot (PACK reconfiguration defect)           |
| P3      | tiles or DST used without a credit                                              |
| P4      | early publish or early reuse around NoC transfers (`docs/pipeline.py`)          |
| P5      | hangs between threads and kernels                                               |
| P6      | contracts that do not match the library                                         |

## 9.2 One specification for static and runtime checking

| Work                               | What it shows                                                                                  | Limit                                                          | Used here                                                                   |
| ---------------------------------- | ---------------------------------------------------------------------------------------------- | -------------------------------------------------------------- | --------------------------------------------------------------------------- |
| E-ACSL, Frama-C [1] [F]            | one annotation language, compiled into C assertions and read by static plug-ins                | violations around functions without a body can go undetected   | P1. A write without a hook is the same hole. It must become "unknown"       |
| Clara [2] [F]                      | static analysis removes instrumentation, and the monitor still reports at the same places      | removing two events that are each removable alone can be wrong | Theorem 5: checks may be dropped, updates only if no later check reads them |
| Residual dynamic typestate [3] [A] | static typestate results shrink the dynamic analysis                                           | not read beyond the abstract                                   | as Clara                                                                    |
| StaRVOOrS, ppDATE [4] [F]          | automata for control, pre- and postconditions for data, one part proved and the rest monitored | needs a deductive prover, Java                                 | same structure, without a prover, since the domains are finite              |

**Sharing one contract between a static and a dynamic checker is an established idea.** This project applies it. None of the four relates its contracts to hardware registers, so P6 remains.

## 9.3 One semantics, several interpretations

| Work           | What it shows                                                                         | Limit                                           | Used here                                                                |
| -------------- | ------------------------------------------------------------------------------------- | ----------------------------------------------- | ------------------------------------------------------------------------ |
| TSL [5] [F]    | instruction semantics written once, analyses obtained by reinterpreting the operators | needs complete concrete semantics, own compiler | Theorem 2 is this argument. The C++ template is a small embedded version |
| Amurth [6] [A] | synthesis of most precise transformers, four unsound hand-written ones found          | needs logical semantics of the domain           | a warning: the operators are tested exhaustively on small domains        |
| IFDS [7] [F]   | finite distributive problems as graph reachability                                    | distributivity                                  | the current engine has this form. Theorem 9 states which rules qualify   |
| ESP [8] [A]    | branches are kept apart only if they differ in the property                           | correlations inside one property state are lost | the partitions of the static backend                                     |

## 9.4 Describing hardware

| Work                        | What it shows                                                            | Limit                                            | Used here                                                                |
| --------------------------- | ------------------------------------------------------------------------ | ------------------------------------------------ | ------------------------------------------------------------------------ |
| Sail [9] [F]                | executable ISA semantics, exported to provers and emulators              | derived from vendor-internal sources             | not adopted. No such source for Tensix, and far more than contracts need |
| ARM specifications [10] [A] | machine-readable specification, checked against processors               | five years inside the vendor                     | trust came from tests against hardware, not from the notation            |
| Devil [11] [F]              | register map with overlap and omission checks                            | no protocol over time                            | proposed for the field-to-register map: ownership per bit                |
| Termite [12] [F]            | driver synthesis from two state machines                                 | errors of the specification become driver errors | not needed, kernels are written by hand                                  |
| accfg [13] [F]              | accelerator configuration as an SSA value, unknown operations clobber it | removes redundant setup, does not find faults    | same treatment of unknown code                                           |
| Frame inference [14] [A]    | over-approximated write sets as frame axioms                             | pointer analysis                                 | direction of the footprint check, Theorem 15                             |

## 9.5 Concurrency

| Work                                                       | What it shows                                                                  | Limit                                      | Used here                                                                          |
| ---------------------------------------------------------- | ------------------------------------------------------------------------------ | ------------------------------------------ | ---------------------------------------------------------------------------------- |
| Races with semaphores [15] [F]                             | reordering two events of a trace is NP-complete for general semaphores         | any process may increment and decrement    | delimits Theorem C1, whose premise "one owner" must be checked                     |
| Scratch [16] [F]                                           | DMA races on the IBM Cell, loops by k-induction                                | one accelerator core                       | closest match for P4                                                               |
| TensorRace [17] [F]                                        | happens-before with occurrence counts, machine-checked proofs, 345 GPU kernels | synchronization across blocks out of scope | a model for a symbolic version of Theorem C1. Preprint                             |
| GPUVerify [18] [F]                                         | reduction to two threads that run the same kernel                              | needs identical threads                    | does not transfer: UNPACK, MATH and PACK differ                                    |
| Interference freedom, rely-guarantee [19, 20] [M]          | assertions that other threads preserve                                         |                                            | definition behind Proposition C6                                                   |
| Synchronous dataflow [21] [A]                              | balance equations give static schedules                                        | rates known at compile time                | repetition counts of Theorem C3                                                    |
| Buffer bound for one edge [22] [F]                         | the bound $`n+k-\gcd(n,k)`$                                                    | one edge                                   | Theorem C4 for one channel is **known**. Its extension to forests was not searched |
| Cyclo-static dataflow, buffer sizing [23, 24] [A]          | periodic rates, minimal buffers                                                | whole graph known                          | not needed yet                                                                     |
| Persistent and conflict-free nets [25] [A]                 | no transition disables another                                                 |                                            | background of Theorem C1                                                           |
| Communicating automata and sessions [26, 27, 28] [F, A, A] | undecidable with unbounded channels, bounded variants                          | messages with content                      | circular buffers carry counts only                                                 |

TLA+, Alloy, P and SPIN explore interleavings of a model. In the class of Theorem C1 one run is enough, so no model checker was adopted. They remain an option for protocols outside that class, for example multi-core handshakes with several givers.

## 9.6 Tools for Tenstorrent hardware

| Tool                        | What it does                                           | Relation                                                                                                              |
| --------------------------- | ------------------------------------------------------ | --------------------------------------------------------------------------------------------------------------------- |
| LLK Sanitizer, `LLK_ASSERT` | runtime state monitor, register read-back              | [02](02-llk-sanitizer-audit.md)                                                                                       |
| Watcher [29]                | waypoints, NoC and buffer bounds, host polling         | finds a hang after it happened. Its events could feed the event graph of [08](08-concurrent-protocol-verification.md) |
| ttsim [30]                  | functional simulator of the vendor                     | source of the simulator evidence here                                                                                 |
| Wolfpine [31] [F]           | independent simulator for both architectures. Preprint | a second model that could expose simulator errors. Not tried                                                          |

Two searches for formal verification or static analysis of Tensix kernels returned no publication. That is too little to claim there is none.

## 9.7 Decisions

| Need                       | Decision                                                          |
| -------------------------- | ----------------------------------------------------------------- |
| One rule for two backends  | embedded template, local soundness per operator, exhaustive tests |
| Dropping proved checks     | Clara's guarantee: the reduced monitor reports at the same places |
| Unknown code               | havoc in both backends                                            |
| Contract against registers | over-approximated footprints now, bit-level ownership map next    |
| NoC transfers              | set of pending transfers per thread, event graph for traces       |
| Deadlock                   | balance and one iteration                                         |

## Bibliography

01. J. Signoles, B. Desloges, K. Vorobyov. [E-ACSL User Manual](https://frama-c.com/download/e-acsl/e-acsl-manual-33.0-Arsenic.pdf), Frama-C 33.0.
02. E. Bodden, P. Lam, L. Hendren. Partially Evaluating Finite-State Runtime Monitors Ahead of Time. TOPLAS 34, 2012. [doi:10.1145/2220365.2220366](https://doi.org/10.1145/2220365.2220366).
03. M. Dwyer, R. Purandare. Residual Dynamic Typestate Analysis. ASE 2007. [doi:10.1145/1321631.1321651](https://doi.org/10.1145/1321631.1321651).
04. W. Ahrendt, J. M. Chimento, G. Pace, G. Schneider. Verifying Data- and Control-Oriented Properties Combining Static and Runtime Verification. FMSD 2017. [doi:10.1007/s10703-017-0274-y](https://doi.org/10.1007/s10703-017-0274-y).
05. J. Lim, T. Reps. [TSL: A System for Generating Abstract Interpreters](https://research.cs.wisc.edu/wpis/papers/toplas13-tsl-final.pdf). TOPLAS 35, 2013.
06. P. Kalita, S. Muduli, L. D'Antoni, T. Reps, S. Roy. [Synthesizing Abstract Transformers](https://arxiv.org/pdf/2105.00493). OOPSLA 2022.
07. T. Reps, S. Horwitz, M. Sagiv. [Precise Interprocedural Dataflow Analysis via Graph Reachability](https://www.cs.cornell.edu/courses/cs711/2005fa/papers/rhs-popl95.pdf). POPL 1995.
08. M. Das, S. Lerner, M. Seigle. [ESP: Path-Sensitive Program Verification in Polynomial Time](https://www.cs.tufts.edu/comp/150CMP/papers/das02esp.pdf). PLDI 2002.
09. A. Armstrong et al. [ISA Semantics for ARMv8-A, RISC-V, and CHERI-MIPS](https://www.cl.cam.ac.uk/~pes20/sail/sail-popl2019.pdf). POPL 2019.
10. A. Reid. [Trustworthy Specifications of ARM v8-A and v8-M System Level Architecture](https://alastairreid.github.io/papers/FMCAD_16). FMCAD 2016.
11. F. Mérillon et al. [Devil: An IDL for Hardware Programming](https://www.usenix.org/legacy/events/osdi00/full_papers/merillon/merillon_html/index.html). OSDI 2000.
12. L. Ryzhyk et al. [Automatic Device Driver Synthesis with Termite](https://ww/w.sigops.org/s/conferences/sosp/2009/papers/ryzhyk-sosp09.pdf). SOSP 2009.
13. J. Van Delm et al. [The Configuration Wall](https://arxiv.org/html/2511.10397v1). arXiv 2511.10397, 2025.
14. Z. Rakamarić, A. Hu. [Automatic Inference of Frame Axioms Using Static Analysis](https://www-new.llvm.org/pubs/2008-09-ASE-FrameAxioms.pdf). ASE 2008.
15. P. Klein, H. Lu, R. Netzer. [Detecting Race Conditions in Parallel Programs that Use Semaphores](https://arxiv.org/abs/cs/0208004). 2002.
16. A. Donaldson, D. Kroening, P. Rümmer. [Automatic Analysis of Scratch-Pad Memory Code for Heterogeneous Multicore Processors](https://www.doc.ic.ac.uk/~afd/papers/2010/TACAS.pdf). TACAS 2010.
17. G. Yang, Y. Rong, W. Qiang, R. Gu. [TensorRace](https://arxiv.org/abs/2612.03145). arXiv 2612.03145, 2026. Preprint.
18. A. Betts et al. [GPUVerify: A Verifier for GPU Kernels](https://www.doc.ic.ac.uk/~afd/papers/2012/OOPSLA.pdf). OOPSLA 2012.
19. S. Owicki, D. Gries. An Axiomatic Proof Technique for Parallel Programs I. Acta Informatica, 1976.
20. C. Jones. Tentative Steps Toward a Development Method for Interfering Programs. TOPLAS, 1983.
21. E. Lee, D. Messerschmitt. [Synchronous Data Flow](https://ptolemy.berkeley.edu/publications/papers/87/synchdataflow/). Proceedings of the IEEE 75(9), 1987.
22. P. Murthy, S. Bhattacharyya, E. Lee. [Joint Minimization of Code and Data for Synchronous Dataflow Programs](https://ptolemy.berkeley.edu/publications/papers/97/jointCodeDataMinimize/jfm.pdf). 1997. The formula was reconstructed from extracted text and not from a rendered page.
23. G. Bilsen et al. Cyclo-Static Dataflow. IEEE Transactions on Signal Processing 44(2), 1996. [doi:10.1109/78.485935](https://doi.org/10.1109/78.485935).
24. S. Stuijk, M. Geilen, T. Basten. [Throughput-Buffering Trade-Off Exploration](https://www.es.ele.tue.nl/sdf3/publications/tc_csdf_buffersizing.php). IEEE Transactions on Computers.
25. L. Landweber, E. Robertson. [Properties of Conflict-Free and Persistent Petri Nets](https://research.cs.wisc.edu/techreports/viewreport.php?report=264). JACM 25(3), 1978.
26. D. Brand, P. Zafiropulo. [On Communicating Finite-State Machines](https://lclem.github.io/formal_verification_2025-2026/assets/pdf/CFSM.pdf). JACM 30(2), 1983.
27. B. Genest, D. Kuske, A. Muscholl. [On Communicating Automata with Bounded Channels](https://eiche.theoinf.tu-ilmenau.de/person/kuske/public_html/Publications/gkm07.pdf). Fundamenta Informaticae 80, 2007.
28. J. Lange, N. Yoshida. [Verifying Asynchronous Interactions via Communicating Session Automata](https://arxiv.org/pdf/1901.09606). 2019.
29. Tenstorrent. Watcher documentation, `docs/source/tt-metalium/tools/watcher.rst` at the pinned TT-Metal revision.
30. Tenstorrent. ttsim, revision 3006b5c.
31. N. Brown, D. Arshad. [A RISC-V Simulator for the Tenstorrent Tensix Architecture](https://arxiv.org/pdf/2611.04740). arXiv 2611.04740, 2026. Preprint.
32. J. Kam, J. Ullman. Global Data Flow Analysis and Iterative Algorithms. JACM 23(1), 1976. [doi:10.1145/321921.321938](https://doi.org/10.1145/321921.321938). [A], used for Proposition 12.
