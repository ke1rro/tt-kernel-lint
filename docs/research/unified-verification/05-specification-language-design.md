# 5. Specification language

Question: **where should hardware semantics be written down, so that static and dynamic checks cannot diverge and LLK developers will maintain it?**

## 5.1 Options

| Option                                                | Can both backends run it? | Follows C++ types and templates | New parser or generator         | Changes with the LLK function | Main risk                                              |
| ----------------------------------------------------- | ------------------------- | ------------------------------- | ------------------------------- | ----------------------------- | ------------------------------------------------------ |
| Extended YAML                                         | after code generation     | no, names and strings           | generator for each side         | no, separate file             | drifts silently. 754 entries exist, one is specialized |
| Textual DSL                                           | after code generation     | only if re-implemented          | parser, checker, two generators | no                            | a language to maintain for few users                   |
| Machine-readable export (JSON, CSV)                   | after code generation     | no                              | generators                      | no                            | same as YAML                                           |
| Contracts extracted from sanitizer hooks              | yes, once extracted       | partly                          | extractor per pattern           | yes                           | extraction breaks when the hook text changes           |
| Typed embedded C++, attached to the LLK               | **yes, directly**         | yes                             | none                            | yes                           | needs a frontend that can compile kernels              |
| **Hybrid**: embedded rules, structured data for facts | yes                       | yes                             | small, for data only            | yes                           | two places, with a clear split                         |

**Recommendation \[R\]: the hybrid.** Rules and contracts are typed C++ next to the LLK function. Facts that are measured rather than written, such as register footprints, are structured data generated from traces and code. A dedicated DSL is not justified: every rule needed so far fits in a few branch-free lines, and the third consumer that would justify a separate language does not exist yet.

The decisive experiment was that this works without any translation step. The static backend compiles the same header as the monitor and reads the rule as LLVM IR or as calls to a marker function.

## 5.2 Structure

```mermaid
flowchart TD
    subgraph LLK["TT-LLK repository"]
        HOOKS["Hooks in LLK functions<br/>configure, init, execute, uninit"]
        CONTRACTS["LLK_CONTRACT and window calls"]
    end
    subgraph SPEC["Shared headers"]
        RULES["rules.hpp<br/>effects and requirements"]
        TYPES["operations and operands<br/>typed fields"]
    end
    FACTS["Footprints<br/>generated data"] --> CONTRACTS
    HOOKS --> RULES
    CONTRACTS --> RULES
    TYPES --> RULES
    RULES --> MON["Monitor<br/>values in L1"]
    RULES --> STAT["Static backend<br/>abstract values"]
```

- **Hooks** state facts about a call: which operation, which fields. They exist today.
- **Rules** state what these facts mean. A rule is a template over a machine and is written once.
- **Machines** give values their meaning. There are two, and neither knows any operation.

A complete rule, as it is in `prototypes/contract/include/ttc/rules.hpp`:

```cpp
/** Gives `count` items back. More items than the window holds violate the contract. */
template <class Machine, class Slot, class Value>
constexpr void Close(Machine& machine, const Slot slot, const Value count) {
    const auto held{machine.Load(slot)};
    machine.Require(Clause::kBalance, slot, Not(machine.Less(held, count)), count);
    machine.Assign(slot, machine.Subtract(held, count));
}
```

Rules must not branch on values. Then Theorem 2 of [04](04-formal-foundations.md) applies to every rule without a new proof, and only the few machine operators need tests.

## 5.3 Concrete examples

The numerical resource and the parameterized operation exist in the prototype as shown. The other examples follow the existing syntax but are **design sketches** that were not compiled.

**A new FPU operation.** The library's own syntax is kept. A new operation declares its fields, and its functions state them. No engine changes.

```cpp
struct OperationFpuCopySign : Operation<Exu::Fpu, Hoistable::Yes> {
    template <typename T> using Field = StateField<OperationFpuCopySign, T>;
    struct BroadcastType : Field<std::uint32_t> {};
};

SAN_HOOK(init<OperationFpuCopySign>(StateVal<OperationFpuCopySign::BroadcastType>(to_underlying(bcast))));
SAN_HOOK(execute<OperationFpuCopySign>(StateVal<OperationFpuCopySign::BroadcastType>(to_underlying(bcast))));
```

**A new SFPU operation with persistent register effects.** The prototype's macro takes owner, used registers, loaded registers and the treatment of hooks inside the function. Generated contracts write the sets as numbers. A maintained version should name them, as here.

```cpp
MATH(LLK_CONTRACT(owner_of("gelu"), /*uses=*/kNone, /*loads=*/kLReg12 | kLReg13 | kReplay0To7, kPreserveUnits);)
```

The execute function lists the same registers under *uses*. If another operation loads `LReg12` in between, both backends report the owner. Neither contract names the other operation.

**Architecture-specific reconfiguration.** The architecture is known when the kernel is compiled, so the choice is made before the rule runs. In the library this happens by directory, one header per architecture.

```cpp
#if defined(ARCH_WORMHOLE)
SAN_HOOK(reconfigure(StateVal<Operand<Exu::Fpu>::Format>(class_of(new_format))));    // programmed by MATH
#else
SAN_HOOK(reconfigure(StateVal<Operand<Exu::Fpu>::Int8Mode>(is_int8(new_format))));  // format follows the bank
#endif
```

**A parameterized operation.** Template arguments become constants of the event. `exp_tile<true, false, None>` and its default have different footprints. The contract states the union for the monitor, and the static backend refines it per instance from the IR ([06](06-static-verification-backend.md)). The owner is `ttc::Instance(operation, arguments shared by init and execute…)`. An init for the fast mode therefore does not count as the owner for the exact mode.

**A numerical resource.** A window: opened by a wait, consumed by an index or a count.

```cpp
SAN_HOOK(window_open<ttc::ReadableTiles>(operand, num_tiles));    // llk_wait_tiles
SAN_HOOK(window_use<ttc::ReadableTiles>(operandA, tile_index_a)); // llk_unpack_AB
SAN_HOOK(window_close<ttc::ReadableTiles>(operand, num_tiles));   // llk_pop_tiles
```

**An asynchronous operation (sketch).** The completion is an obligation, not a value.

```cpp
CONTRACT(noc_async_read(address, target, size)) { pending<NocRead>(target, size); }
CONTRACT(noc_async_read_barrier())              { settle<NocRead>(); }
CONTRACT(cb_push_back(cb, tiles))               { require_settled<NocRead>(pages(cb, tiles)); }
```

It fits the same form: a per-thread set with add, clear and a membership test. The property holds for all interleavings, since the issuing core alone decides when it waits.

## 5.4 Completeness and drift

A contract is worth as much as the mechanism that notices when it is wrong.

| Failure                                              | Mechanism                                                            | State                                          |
| ---------------------------------------------------- | -------------------------------------------------------------------- | ---------------------------------------------- |
| Operation has no contract                            | its writes are found in the IR and become unknown, with the location | works, measured                                |
| Contract omits a register it loads                   | footprint in the IR minus declared registers                         | works, found `exp_tile<true, false, None>`     |
| Contract declares a register it never loads          | the same comparison in the other direction                           | works, used to refine per instance             |
| Library function renamed or hook removed             | overlay generation fails on a pattern that no longer matches         | works for the prototype's patches              |
| Function addresses a buffer without a window hook    | list printed by `attach.py`                                          | works, 4 functions on WH, 22 on BH             |
| Assertion macro replaced by the library's own header | a kernel with a false assertion in every thread                      | works, added after the review                  |
| Requirement is wrong                                 | kernels with known output, on simulator and card                     | 69 of 69 register cases agree                  |
| Value written by a hook is wrong                     | register read-back after the call                                    | **not built**. `LLK_ASSERT` shows how          |
| Contract inconsistent in itself                      | totality, disjointness, reachability by enumeration                  | tried on the YAML, finds hygiene problems only |

## 5.5 What stays in YAML

The current `api_spec.yaml` describes Compute API names. Two parts remain useful: the list of supported and unsupported functions per architecture, and the texts for diagnostics. Effects should move to the hooks step by step ([15](15-migration-roadmap.md)). Running both on one kernel is a good transition test: a difference is either a missing hook or a wrong YAML entry.
