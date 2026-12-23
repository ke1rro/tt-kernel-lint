# Shared baseline for all research tracks

Every track works against these revisions and uses this vocabulary. Change this file only through the coordinator.

## Revisions and environment

| Item                        | Value                                                                                                                                                  |
| --------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------ |
| tt-kernel-lint              | `4316f5fac4d5c3b27bb70bffe16fa8ac9d610f76` (`main`), build in `build/`                                                                                 |
| TT-Metal and bundled TT-LLK | `07fac6de536ed428e55db2a700812086bc763ba0`, read-only at `tt-metal/`                                                                                   |
| TT-Metal executable build   | same revision, separate clone at `/home/user/ttkl-env/tt-metal`                                                                                        |
| ISA documentation           | `36f660f9d9e299467906c1e2c907f306c2c658b4` at `tt-isa-documentation/`                                                                                  |
| SFPI                        | 7.90.0 build 1068 at `/home/user/ttkl-env/sfpi-7.90.0/sfpi` (hash verified)                                                                            |
| Simulator                   | ttsim v1.19.0 and v1.15.1 binaries in `/home/user/ttkl-env/ttsim/`, source at `/home/user/ttkl-env/ttsim-src`                                          |
| Host                        | 96 hardware threads, 503 GiB, Ubuntu 22.04, LLVM/Clang 20.1.8                                                                                          |
| Device                      | one **Blackhole p150b** at `/dev/tenstorrent/1` (PCI `1e52:b140`). It is **not** a Wormhole, although the pod's welcome text and the assignment say so |

Consequence: Wormhole execution evidence comes from ttsim only. Silicon evidence is available for Blackhole only. Never write "hardware" for a simulator result.

The system install `/home/user/tt-metal` (v0.81.1) and `/opt/tenstorrent/sfpi` (7.67.0) are **different revisions**. Do not use them. Unset `LD_LIBRARY_PATH`, `TT_METAL_HOME` and `PYTHONPATH` before running anything from the pinned build.

## Prior research

| Set                  | Location                                                                                | Notes                                                                                                                                                                        |
| -------------------- | --------------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Codex investigation  | `docs/01-*.md` to `docs/09-*.md`, `docs/README.md`, `docs/probe.py`, `docs/pipeline.py` | The assignment calls this `docs/research/`                                                                                                                                   |
| Claude investigation | `docs/claude-research/`                                                                 | The assignment calls this `claude-kernel-lint/`. Its `experiments/` directory is **absent** from the repository and all branches, so its numbers are claims until reproduced |

Read both before starting. Do not edit them.

## Evidence labels

- **[S]** read in source at the pinned revision, with `path:line`.
- **[I]** stated by the ISA documentation, with path.
- **[P]** proved, with the proof or sketch given.
- **[E-host]**, **[E-sim]**, **[E-bh]** measured on the host, on ttsim, on the Blackhole card.
- **[L]** primary literature, actually opened. Mark anything recalled but not opened as **[L?]**.
- **[H]** hypothesis. **[R]** recommendation. **[EST]** engineering estimate.

## Outcome vocabulary

A finding belongs to exactly one class: *hardware failure* (wrong state or hang demonstrated on simulator or silicon), *numerical failure*, *protocol violation*, *monitor mismatch* (the sanitizer rejects it, consequence not shown), *API policy*, *unsupported*, *incomplete*, *unresolved*.

A check has three verdicts: **ok**, **violated**, **unknown**. Unknown is never reported as ok. An unmodelled effect is havoc on its declared footprint, or on the whole unit if the footprint is not known. It is never identity.

## Notation

- $`\Sigma`$: concrete states, valuations of typed fields $`f \in F`$ with finite carrier $`T_f`$.
- An event is an operation with evaluated parameters, $`e = op(\vec a)`$, on thread $`t`$ and architecture $`A`$.
- $`R_e \subseteq \Sigma \times \Sigma`$: effect. $`\mathrm{En}_e \subseteq \Sigma`$: enabledness, used for blocking. $`\mathrm{Req}_e \subseteq \Sigma`$: requirement. **These are three different things.** $`\sigma \notin \mathrm{Req}_e`$ is a violation, $`\sigma \notin \mathrm{En}_e`$ is a wait, $`R_e(\sigma) = \emptyset`$ with $`\sigma \in \mathrm{En}_e`$ is a specification error.
- $`V_f = T_f \uplus \{?\}`$: monitor values. $`?`$ means the monitor does not know.
- $`\alpha, \gamma`$: abstraction and concretization. $`\llbracket e \rrbracket^\sharp`$: abstract transformer.
- GEN/KEEP transformer: $`T(S) = G \cup (K \cap S)`$.
- Mod(e), Use(e): fields written and read. The frame of $`e`$ is $`F \setminus \mathrm{Mod}(e)`$.

## Working hypotheses to attack

- **H1.** A monitor and a static analyzer are two abstractions of one contract semantics, so a single interpreter parameterized by the value domain can serve both.
- **H2.** The existing hook vocabulary (`configure`, `reconfigure`, `init`, `execute`, `uninit`, typed fields) is nearly sufficient as an authoring layer. What is missing is modification footprints, guards, and status rules.
- **H3.** Footprints can be extracted mechanically, from Clang on LLK source or from traced configuration writes in ttsim, and used to detect wrong or missing effects in contracts.
- **H4.** GEN/KEEP can remain as a specialized backend, with eligibility decided by enumeration.
- **H5.** The existing sanitizer has false negatives and false positives of its own that a replacement must not inherit.

## File ownership

| Track       | May write                                                                     |
| ----------- | ----------------------------------------------------------------------------- |
| A           | `working/A-*.md`, `results/A-*`                                               |
| B           | `working/B-*.md`, `results/B-*`                                               |
| C           | `working/C-*.md`, `results/C-*`, `prototypes/corpus/`, `prototypes/simtrace/` |
| Coordinator | everything else in `docs/research/unified-verification/`                      |

Nobody edits production code, `tt-metal/`, `tt-isa-documentation/`, prior research, or another track's files. Large artifacts go under `/home/user/ttkl-env/`. No agent spawns agents, commits, or pushes. The repository ignores `*.csv`, `*.log`, `test_*`, `build*`, so store raw results as `.json`, `.jsonl` or `.tsv`.

Device use is exclusive: take `flock /home/user/ttkl-env/device.lock` for every run on the card, always with a timeout, and only from track C or the coordinator. Do not change drivers or firmware.
