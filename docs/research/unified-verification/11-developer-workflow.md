# 11. Developer workflow

Question: **what does an LLK developer, a kernel author or a tool maintainer do, and what stops a mistake at each step?**

The commands marked *exists* run in the prototype. Everything else is a proposal.

## 11.1 Adding an LLK operation

```mermaid
flowchart TD
    A["Write the LLK function"] --> B["State hooks<br/>init, execute, uninit"]
    B --> C["Declare the contract<br/>windows, registers"]
    C --> D["Static check of all<br/>kernels that use it"]
    D --> E{"Contract gaps?"}
    E -- "undeclared effect" --> C
    E -- none --> F["Conformance kernels<br/>correct and one mutation per clause"]
    F --> G["Simulator with monitor"]
    G --> H{"Output wrong and silent,<br/>or right and reported?"}
    H -- yes --> C
    H -- no --> I["Merge"]
```

| Step                  | Tool                                                                    | State                     |
| --------------------- | ----------------------------------------------------------------------- | ------------------------- |
| Hooks                 | the library's own syntax                                                | exists                    |
| Draft of the contract | `constants.py` and `derive.py` read the footprint from compiled kernels | exists for SFPU functions |
| Gap check             | `uvc` reports undeclared uses, undeclared loads, conditional loads      | exists                    |
| Conformance kernels   | case files with one label per thread                                    | exists, written by hand   |
| Mutations             | drop an init, a wait, a pop, an uninit, swap an operand                 | proposed as a generator   |

**The developer does not touch an engine.** The window family, the register family and 176 SFPU contracts were added without a change of the solver for a single operation. New *families* needed changes: a rule, a hook, and a state slot in each backend.

What a developer must know: which registers the operation leaves loaded for later, and which configuration it relies on. The footprint proposes both. **It cannot propose the meaning**, for example that `exp_tile` in exact mode needs the constants of the exact init. The derived contracts missed this until the review. The fix adds the template arguments that init and execute share to the owner.

## 11.2 Checking a kernel

1. The JIT build writes its log. The tool reads the exact command and the generated files from it.
2. `uvc --jit-log LOG --role math` prints one JSON object per context (*exists*).
3. Each finding has a clause, a slot, expected and actual value, branch conditions and a call stack with source lines.

Example, shortened, from the case `add_exp_exp_fast_init_once`:

```json
{"kind": "use-registers", "verdict": "violated-on-all-states",
 "clause": "owner", "slot": "LReg[12]",
 "stack": ["…", "ckernel::exp_tile@exp.h:75", "kernel_main@…"]}
```

How to read verdicts:

| Verdict                    | What to do                                                               |
| -------------------------- | ------------------------------------------------------------------------ |
| violated on all states     | fix it, or show that the line is never reached                           |
| violated in last iteration | check the loop bound                                                     |
| violated on some states    | read the listed branch conditions, the path may be impossible            |
| undecided                  | not an error. Run the monitor, or make the value a compile-time constant |
| satisfied                  | holds in every run, if the contracts are right                           |

## 11.3 Policies

Not every violation deserves the same reaction. The clause tells which class it is in ([03](03-hardware-semantic-model.md)).

| Clause                | Default in CI [R]                                                              |
| --------------------- | ------------------------------------------------------------------------------ |
| window, balance       | error if violated on all states                                                |
| owner                 | error if violated on all states                                                |
| seat, field, snapshot | error if violated on all states, warning on some states                        |
| teardown              | warning: many kernels end without uninit, and the next kernel configures again |
| assertion             | as the library's own assertion                                                 |
| undecided             | counted and shown, never an error, **never called safe**                       |

A finding that is accepted needs a reason in a reviewed baseline file. An `unsupported` effect is listed for each context, so that a clean result shows what it does not cover.

## 11.4 When TT-LLK changes

| Change                                    | What notices it                                  | State                          |
| ----------------------------------------- | ------------------------------------------------ | ------------------------------ |
| Function renamed, parameter removed       | `attach.py` stops with the function name         | exists                         |
| A repaired hook changes                   | the number of matches differs, `attach.py` stops | exists                         |
| New persistent write in a function        | footprint gap                                    | exists for shared registers    |
| New function that addresses a buffer      | list of functions without a window contract      | exists, printed by `attach.py` |
| New shared register or changed address    | per-bit ownership map                            | proposed                       |
| Behaviour changes without a visible write | conformance kernels on simulator and card        | partly                         |

Contracts that live in the TT-LLK headers do not need `attach.py`. The compiler then finds the first two changes.

## 11.5 Tests

Three layers, each with its own ground truth.

1. **Rules and domains.** Random traces, monitor against sanitizer and static domain against monitor. Host only, 15 seconds.
2. **Solver.** Small kernels with known loops and branches, solver against monitor by source line. Host only. **This layer found most soundness defects.**
3. **Contracts.** Kernels whose output shows whether the contract is right. Needs a simulator, and a card for what the simulator leaves out.

Layers 1 and 2 cannot show that a contract is wrong. Layer 3 cannot show that the solver is sound.
