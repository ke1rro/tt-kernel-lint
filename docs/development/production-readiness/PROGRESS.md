# Progress

Newest entry first. Times are UTC. Numbers come from the TTNN corpora with 489 Wormhole and 483 Blackhole contexts, unless stated otherwise.

## 2026-12-24, SFPLOADMACRO

- **Question.** Does the analysis hold for kernels as they run on a device? The corpus was captured with `TT_METAL_DISABLE_SFPLOADMACRO=1`, because the simulator does not support the instruction.
- **Finding.** The prototype and the first port report `satisfied` for a kernel that initializes `max` and fast `exp` once and then runs both in a loop. The second init replaces the SFPLOADMACRO templates of the first.
- **Evidence.** On a Blackhole card the wrong kernel gives other data than the kernel that initializes each operation before use. The first tile even differs between runs. The right kernel is stable under five schedules. Data: [evidence/sfploadmacro-templates-blackhole.json](evidence/sfploadmacro-templates-blackhole.json).
- **Change.** SFPCONFIG destinations 0 to 8 are shared registers. The analysis follows `LReg[0]` to learn the content of a sequence and derives the templates and options that it uses.
- **Result.** The kernel is a violation on both architectures. With SFPLOADMACRO enabled, 3 of 489 and 4 of 483 contexts differ from the run without it, all by undecided register checks of `reduce`.
- **Rejected on the way.** Treating every template and the options as used gave 7 false reports on labelled kernels and one on `reduce` (`min_h`) of each architecture. The options matter only if a sequence stores or delays something.

## 2026-12-24, engine in the production tree

- Contracts are attached to the headers in memory. Nothing is written to the TT-Metal tree, and no script runs before the tool.
- All violations of the prototype on both corpora are found. 435 of 489 Wormhole contexts give the same sites. The other differences come from effects that the prototype ignored or from seats and teardowns that it lost.
- Naming the registers behind the operand fields raised the contexts with a satisfied configuration from 220 to 416 (Wormhole) and from 304 to 395 (Blackhole).
- Labelled kernels: no thread labelled as violated is missed. The known differences are in `tests/contract/exceptions.json`.
- Results do not depend on the state of the allocator: 972 of 972 are byte-identical in a second run with other allocation settings.
- The effect table covers all 128 Wormhole and 137 Blackhole opcodes. See [HARDWARE_EFFECTS.md](HARDWARE_EFFECTS.md).

## 2026-12-24, reproducible environment

- Portable corpus with 5,766 contexts, labelled kernels, one environment script and a CI workflow. The state before the port is in [BASELINE.md](BASELINE.md).
