#include "ttkl/contract/register_scope.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <map>
#include <optional>
#include <iterator>
#include <set>
#include <utility>
#include <vector>

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/CFG.h"

#include "call_frame.hpp"

namespace tt::lint::contract {

RegisterSet SharedRegistersOf(const HardwareEffect& access) {
    switch (access.space) {
        case StateSpace::kSfpuConfig:
            return access.address ? (RegisterSet{1} << *access.address) & kSharedSfpuRegisters : kSharedSfpuRegisters;
        case StateSpace::kSfpuData:
            return access.address ? RegisterSet{1} << (kFirstDataRegister + *access.address) : kSharedDataRegisters;
        case StateSpace::kAddressMode:
            return access.address ? (RegisterSet{1} << (kFirstAddressMode + *access.address)) & kSharedAddressModes
                                  : kSharedAddressModes;
        case StateSpace::kReplay: {
            if (!access.address || !access.value || *access.address >= kReplaySlots) {
                return kSharedReplaySlots;
            }
            const std::uint32_t length{*access.value == 0 ? kReplaySlots : *access.value};
            const std::uint32_t last{std::min(*access.address + length, kReplaySlots)};
            return ((RegisterSet{1} << last) - (RegisterSet{1} << *access.address)) << kFirstReplayRegister;
        }
        case StateSpace::kUnresolved: return kAllSharedRegisters;
        default: return 0;
    }
}

namespace {

constexpr std::uint32_t kTemplateWords{9};
constexpr std::uint32_t kOuterCount{0};
constexpr std::uint32_t kInnerCount{1};
constexpr std::uint32_t kFirstTemplate{2};
constexpr std::uint32_t kFirstEnd{3};
constexpr std::uint32_t kFirstSequence{4};
constexpr std::uint32_t kSequences{4};
constexpr RegisterSet kUsedByAnySequence{0x10f};

struct Use {
    RegisterSet reads{0};
    RegisterSet certain_reads{0};
    RegisterSet loads{0};
    RegisterSet certain_loads{0};
    RegisterSet runs{0};
    RegisterSet certain_runs{0};
    RegisterSet content_reads{0};
    RegisterSet content_loads{0};

    [[nodiscard]] Use WithoutCertainty() const { return {.reads = reads, .loads = loads, .runs = runs}; }

    [[nodiscard]] Use AsContent() const {
        return {
            .reads = reads,
            .loads = loads,
            .runs = runs,
            .content_reads = certain_reads | content_reads,
            .content_loads = certain_loads | content_loads};
    }

    void Then(const Use& next) {
        reads |= next.reads & ~certain_loads;
        certain_reads |= next.certain_reads & ~loads;
        content_reads |= next.content_reads & ~loads;
        content_loads |= next.content_loads;
        loads |= next.loads;
        certain_loads |= next.certain_loads;
        runs |= next.runs;
        certain_runs |= next.certain_runs;
    }

    void Or(const Use& other) {
        content_reads = (certain_reads | content_reads) & (other.certain_reads | other.content_reads);
        content_loads = (certain_loads | content_loads) & (other.certain_loads | other.content_loads);
        reads |= other.reads;
        certain_reads &= other.certain_reads;
        loads |= other.loads;
        certain_loads &= other.certain_loads;
        runs |= other.runs;
        certain_runs &= other.certain_runs;
    }
};

constexpr RegisterSet kEverySequence{0x0f0};
constexpr Use kAnyUse{.reads = kAllSharedRegisters, .loads = kAllSharedRegisters, .runs = kEverySequence};

Use UseOf(const HardwareEffect& effect, const bool is_certain) {
    const auto registers{SharedRegistersOf(effect)};
    if (effect.space == StateSpace::kUnresolved) {
        return {.reads = registers & ~kSharedDataRegisters, .loads = registers, .runs = kEverySequence};
    }
    const auto certain{is_certain ? registers : 0};
    switch (effect.access) {
        case AccessKind::kRead: return {.reads = registers, .certain_reads = certain};
        case AccessKind::kWrite: return {.loads = registers, .certain_loads = certain};
        case AccessKind::kRun:
            return {
                .reads = registers,
                .certain_reads = certain,
                .loads = kSharedDataRegisters,
                .runs = registers,
                .certain_runs = certain};
    }
    return {};
}

bool MayBecomeTemplate(const llvm::ArrayRef<HardwareEffect> effects) {
    constexpr std::uint32_t kTemplates{4};
    return llvm::any_of(effects, [](const HardwareEffect& effect) {
        return effect.space == StateSpace::kSfpuConfig && effect.access == AccessKind::kWrite &&
               effect.address.value_or(0) < kTemplates;
    });
}

Use UseOf(const InstructionWord word, const Architecture architecture) {
    llvm::SmallVector<HardwareEffect, 4> effects;
    if (!AppendInstructionEffects(word, architecture, effects)) {
        return kAnyUse;
    }
    Use result;
    for (const auto& effect : effects) {
        result.Then(UseOf(effect, effect.is_certain));
    }
    return effects.size() > 1 && MayBecomeTemplate(effects) ? result.WithoutCertainty() : result;
}

Use UseOfTemplateWord(const std::optional<InstructionWord> word, const Architecture architecture) {
    if (!word) {
        return kAnyUse;
    }
    const bool is_unused{word->known == ~std::uint32_t{0} && word->bits == 0};
    return is_unused ? Use{} : UseOf(*word, architecture);
}

template <class F>
void ForEachBit(const RegisterSet registers, const std::uint32_t first, const std::uint32_t count, const F& visit) {
    for (std::uint32_t index{0}; index < count; ++index) {
        if (((registers >> (first + index)) & 1U) != 0) {
            visit(index);
        }
    }
}

class SequenceContents {
    struct Sequence {
        std::optional<RegisterSet> in_every;
        RegisterSet in_some{0};
    };
    std::array<Sequence, kSequences> sequences_;

public:
    void AddWrite(const RegisterSet written, const std::optional<std::uint32_t> value) {
        ForEachBit(written, kFirstSequence, kSequences, [&](const std::uint32_t index) {
            auto& [in_every, in_some]{sequences_.at(index)};
            in_every = in_every.value_or(kUsedByAnySequence) & (value ? RegistersUsedBySequence(*value) : 0);
            in_some |= value ? RegistersUsedBySequence(*value) : kUsedByAnySequence;
        });
    }

    void LoseCertainty() {
        for (auto& sequence : sequences_) {
            sequence.in_every = sequence.in_every ? std::optional{RegisterSet{0}} : std::nullopt;
        }
    }

    [[nodiscard]] RegisterSet AlwaysUsed(const RegisterSet run) const {
        RegisterSet result{0};
        ForEachBit(run, kFirstSequence, kSequences, [&](const std::uint32_t index) {
            result |= sequences_.at(index).in_every.value_or(0);
        });
        return result;
    }

    [[nodiscard]] RegisterSet PossiblyUsed(const RegisterSet run) const {
        RegisterSet result{0};
        ForEachBit(run, kFirstSequence, kSequences, [&](const std::uint32_t index) {
            const auto& [in_every, in_some]{sequences_.at(index)};
            result |= in_every ? in_some : kUsedByAnySequence;
        });
        return result;
    }
};

class ReplayContents {
    struct Slot {
        unsigned recordings{0};
        bool may_hold_anything{false};
        std::map<const llvm::Instruction*, Use> words;
    };
    std::array<Slot, kReplaySlots> slots_;

public:
    void AddRecording(const RegisterSet registers) {
        ForEachBit(registers, kFirstReplayRegister, kReplaySlots, [&](const std::uint32_t slot) {
            ++slots_.at(slot).recordings;
        });
    }

    void AddUnknown(const RegisterSet registers) {
        ForEachBit(registers, kFirstReplayRegister, kReplaySlots, [&](const std::uint32_t slot) {
            slots_.at(slot).may_hold_anything = true;
        });
    }

    void AddWord(const std::uint32_t slot, const llvm::Instruction& site, const Use& use) {
        slots_.at(slot).words[&site].Then(use);
    }

    [[nodiscard]] Use At(const std::uint32_t slot) const {
        const auto& [recordings, may_hold_anything, words]{slots_.at(slot)};
        if (may_hold_anything) {
            return kAnyUse;
        }
        if (words.empty()) {
            return {};
        }
        auto result{words.begin()->second};
        for (const auto& [site, use] : words) {
            result.Or(use);
        }
        return recordings == words.size() ? result : result.WithoutCertainty();
    }
};

class TemplateContents {
    std::array<std::optional<Use>, kTemplateWords> words_;
    std::array<std::optional<bool>, kFirstTemplate> has_iterations_;
    bool may_skip_ends_{false};

    static bool MayBeNop(const InstructionWord word) {
        constexpr unsigned kOpcodeShift{24};
        constexpr std::uint32_t kNopOpcode{0x02};
        return (((word.bits >> kOpcodeShift) ^ kNopOpcode) & (word.known >> kOpcodeShift)) == 0;
    }

    void AddWord(
        const std::uint32_t index, const std::optional<InstructionWord> word, const Architecture architecture) {
        constexpr std::uint32_t kSmallestCountMask{0x7f};
        if (index >= kFirstTemplate) {
            const auto use{UseOfTemplateWord(word, architecture)};
            auto& known{words_.at(index)};
            known ? known->Or(use) : void(known = use);
            may_skip_ends_ |= index == kFirstEnd && (!word || MayBeNop(*word));
            return;
        }
        auto& has_iterations{has_iterations_.at(index)};
        has_iterations = has_iterations.value_or(true) && word && (word->known & word->bits & kSmallestCountMask) != 0;
    }

public:
    void AddWrite(const StateAccess& access, const Architecture architecture) {
        for (std::uint32_t index{0}; index < kTemplateWords; ++index) {
            if (access.effect.address.value_or(index) == index) {
                AddWord(index, access.template_word, architecture);
            }
        }
    }

    void AddUnknownWrite() {
        has_iterations_.fill(false);
        may_skip_ends_ = true;
    }

    [[nodiscard]] bool AlwaysIterates() const {
        return llvm::all_of(has_iterations_, [](const auto& has_iterations) { return has_iterations.value_or(false); });
    }

    [[nodiscard]] bool MaySkipEnds() const { return may_skip_ends_; }

    [[nodiscard]] Use At(const std::uint32_t index) const { return words_.at(index).value_or(Use{}); }
};

Use UseOfTemplate(const StateAccess& access, const Architecture architecture) {
    const auto& effect{access.effect};
    const auto index{effect.address.value_or(kFirstTemplate)};
    const bool is_template{
        effect.space == StateSpace::kMacroOperation && effect.access == AccessKind::kWrite && index >= kFirstTemplate &&
        index < kTemplateWords};
    if (!is_template) {
        return {};
    }
    return UseOfTemplateWord(access.template_word, architecture);
}

struct Recordings {
    SequenceContents sequences;
    ReplayContents replay;
    TemplateContents templates;

    void Add(const StateAccess& access, const Architecture architecture) {
        const auto& effect{access.effect};
        const auto registers{SharedRegistersOf(effect)};
        const bool is_write{effect.access == AccessKind::kWrite};
        if (effect.space == StateSpace::kUnresolved) {
            sequences.AddWrite(registers, std::nullopt);
            replay.AddUnknown(registers);
            templates.AddUnknownWrite();
        } else if (effect.space == StateSpace::kSfpuConfig && is_write) {
            sequences.AddWrite(registers, effect.value);
        }
        if (access.recorded_slot) {
            replay.AddWord(*access.recorded_slot, *access.site, UseOf(effect, access.is_certain));
        } else if (effect.space == StateSpace::kReplay && is_write) {
            replay.AddRecording(registers);
        } else if (effect.space == StateSpace::kMacroOperation && is_write) {
            templates.AddWrite(access, architecture);
            const auto loads{UseOfTemplate(access, architecture).loads};
            sequences.AddWrite(loads, std::nullopt);
            replay.AddUnknown(loads);
        }
    }

    void LoseCertainty() {
        sequences.LoseCertainty();
        replay.AddRecording(kSharedReplaySlots);
        templates.AddUnknownWrite();
    }
};

class Execution {
    const Recordings& own_;
    const Recordings& all_;

    [[nodiscard]] Use WithSequences(Use use) const {
        use.reads |= own_.sequences.PossiblyUsed(use.runs);
        use.content_reads |= all_.sequences.AlwaysUsed(use.certain_runs);
        return use;
    }

    [[nodiscard]] Use OfTemplates(const bool is_double_loop) const {
        Use result;
        for (std::uint32_t index{kFirstTemplate}; index < kTemplateWords; ++index) {
            const auto use{OfWord(own_.templates.At(index))};
            result.reads |= use.reads;
            result.loads |= use.loads;
        }
        if (!is_double_loop || !all_.templates.AlwaysIterates()) {
            return result;
        }
        constexpr std::uint32_t kStart{2};
        constexpr std::uint32_t kSecondEnd{4};
        constexpr std::uint32_t kLoop{5};
        constexpr std::uint32_t kOtherLoop{6};
        constexpr std::uint32_t kLastOfAll{7};
        constexpr std::uint32_t kLastOfInner{8};
        const auto word{[&](const std::uint32_t index) { return OfWord(all_.templates.At(index)); }};
        auto iteration{word(kLoop)};
        iteration.Or(word(kLastOfAll));
        iteration.Or(word(kLastOfInner));
        auto run{word(kStart)};
        run.Then(iteration);
        run.Then(word(kOtherLoop).WithoutCertainty());
        run.Then(word(kFirstEnd));
        const auto second_end{word(kSecondEnd)};
        run.Then(all_.templates.MaySkipEnds() ? second_end.WithoutCertainty() : second_end);
        result.reads |= run.certain_reads | run.content_reads;
        result.certain_reads = run.certain_reads;
        result.content_reads = run.content_reads;
        result.loads |= run.certain_loads | run.content_loads;
        result.certain_loads = run.certain_loads;
        result.content_loads = run.content_loads;
        return result;
    }

public:
    Execution(const Recordings& own, const Recordings& all) : own_(own), all_(all) {}

    [[nodiscard]] Use OfWord(const Use& word) const {
        auto result{WithSequences(word)};
        const auto replayed{result.reads & kSharedReplaySlots};
        const bool is_in_order{(result.certain_reads & kSharedReplaySlots) == replayed};
        Use run;
        ForEachBit(replayed, kFirstReplayRegister, kReplaySlots, [&](const std::uint32_t slot) {
            const auto use{WithSequences(own_.replay.At(slot))};
            if (is_in_order) {
                run.Then(use);
            } else {
                run.reads |= use.reads;
                run.loads |= use.loads;
            }
        });
        result.Then(run.AsContent());
        return result;
    }

    [[nodiscard]] Use Of(const StateAccess& access) const {
        const auto& effect{access.effect};
        const bool is_run{effect.space == StateSpace::kMacroOperation && effect.access == AccessKind::kRead};
        return is_run ? OfTemplates(effect.value == 1U) : OfWord(UseOf(effect, access.is_certain));
    }
};

struct Settled {
    RegisterSet loaded{~RegisterSet{0}};
    RegisterSet checked{~RegisterSet{0}};
    RegisterSet possibly_loaded{~RegisterSet{0}};
    RegisterSet possibly_read{~RegisterSet{0}};
    friend bool operator==(const Settled&, const Settled&) = default;

    static Settled Nothing() { return {0, 0, 0, 0}; }

    void Meet(const Settled& other) {
        loaded &= other.loaded;
        checked &= other.checked;
        possibly_loaded &= other.possibly_loaded;
        possibly_read &= other.possibly_read;
    }

    void ForgetChecks() {
        checked = loaded;
        possibly_read = loaded;
    }

    void Add(const Use& use) {
        loaded |= use.certain_loads;
        checked |= use.certain_loads | use.certain_reads;
        possibly_loaded |= use.loads;
        possibly_read |= use.certain_loads | use.reads;
    }

    [[nodiscard]] Use Open(const Use& use, const RegisterSet with_content) const {
        const auto certain_reads{use.certain_reads & ~checked};
        const auto certain_loads{use.certain_loads & ~(loaded & ~with_content)};
        return {
            .reads = use.reads & ~use.certain_reads & ~use.content_reads & ~possibly_read & ~checked,
            .certain_reads = certain_reads,
            .loads = use.loads & ~use.certain_loads & ~use.content_loads & ~(possibly_loaded & ~with_content),
            .certain_loads = certain_loads,
            .content_reads = use.content_reads & ~checked & ~certain_reads,
            .content_loads = use.content_loads & ~(loaded & ~with_content) & ~certain_loads};
    }
};

struct Point {
    const llvm::Instruction* site;
    std::optional<std::uint32_t> owner;
    Use use;
    bool starts_region{false};
    bool ends_silence{false};
};

class RegionFlow {
    llvm::DenseMap<const llvm::BasicBlock*, std::vector<Point>> points_;
    llvm::DenseMap<const llvm::BasicBlock*, Settled> entries_;
    llvm::Function& function_;

    template <class F>
    Settled Walk(const llvm::BasicBlock& block, const F& visit) {
        auto settled{entries_[&block]};
        for (const auto& point : points_[&block]) {
            if (point.starts_region) {
                settled = Settled::Nothing();
            }
            if (point.ends_silence) {
                settled.ForgetChecks();
            }
            visit(point, settled);
            settled.Add(point.use);
        }
        return settled;
    }

public:
    explicit RegionFlow(llvm::Function& function) : function_(function) {}

    void Add(const Point& point) { points_[point.site->getParent()].push_back(point); }

    void Solve() {
        const llvm::ReversePostOrderTraversal<llvm::Function*> order{&function_};
        entries_[&function_.getEntryBlock()] = Settled::Nothing();
        for (bool has_changed{true}; has_changed;) {
            has_changed = false;
            for (const auto* const block : order) {
                const auto settled{Walk(*block, [](const Point&, const Settled&) {})};
                for (const auto* const successor : llvm::successors(block)) {
                    auto& entry{entries_[successor]};
                    const auto before{entry};
                    entry.Meet(settled);
                    has_changed |= entry != before;
                }
            }
        }
    }

    template <class F>
    void ForEachPoint(const F& visit) {
        for (const auto& block : function_) {
            static_cast<void>(Walk(block, visit));
        }
    }
};

std::optional<CallFrame> ScopeFrame(const llvm::Instruction& marker) {
    const auto is_scope{[](const llvm::DILocation& place) {
        const auto name{place.getScope()->getSubprogram()->getName()};
        return name.starts_with("OperationScope") || name.starts_with("~OperationScope");
    }};
    const llvm::DILocation* place{marker.getDebugLoc()};
    while (place != nullptr && !is_scope(*place)) {
        place = place->getInlinedAt();
    }
    while (place != nullptr && is_scope(*place)) {
        place = place->getInlinedAt();
    }
    return place != nullptr ? std::optional{FrameOf(*place)} : std::nullopt;
}

class RegisterContents {
    std::map<std::uint32_t, std::set<RegisterContent>> loaded_by_;
    bool has_opaque_calls_{false};
    llvm::DenseMap<const llvm::Instruction*, std::vector<RegisterContent>> loaded_at_;

public:
    void Add(const StateAccess& access, const std::uint32_t owner) {
        const auto& effect{access.effect};
        const bool is_load{effect.space == StateSpace::kUnresolved || effect.access == AccessKind::kWrite};
        const auto registers{is_load ? SharedRegistersOf(effect) & kContentRegisters : 0};
        if (!std::has_single_bit(registers)) {
            AddUnknown(registers, owner);
            return;
        }
        const RegisterContent loaded{
            .index = static_cast<std::uint32_t>(std::countr_zero(registers)), .content = effect.value};
        loaded_by_[owner].insert(loaded);
        if (!access.recorded_slot) {
            loaded_at_[access.site].push_back(loaded);
        }
    }

    void AddUnknown(const RegisterSet registers, const std::uint32_t owner) {
        ForEachBit(registers & kContentRegisters, 0, kSharedRegisters, [&](const std::uint32_t index) {
            loaded_by_[owner].insert({.index = index, .content = std::nullopt});
        });
    }

    void AddOpaqueCall(const std::optional<std::uint32_t> owner) {
        has_opaque_calls_ |= !owner;
        AddUnknown(kContentRegisters, owner.value_or(kNoOwner));
    }

    void AddTo(RegisterUse& use, const llvm::Instruction& site) {
        ForEachBit(use.Reads() & kContentRegisters, 0, kSharedRegisters, [&](const std::uint32_t index) {
            auto loaded{loaded_by_[use.owner]};
            if (has_opaque_calls_) {
                loaded.insert({.index = index, .content = std::nullopt});
            }
            llvm::copy_if(loaded, std::back_inserter(use.expected_contents), [&](const RegisterContent& entry) {
                return entry.index == index;
            });
        });
        if ((use.loaded & kContentRegisters) != 0) {
            use.loaded_contents = loaded_at_.lookup(&site);
        }
    }
};

bool IsScopeHook(const Hook& hook) {
    return hook.kind == HookKind::kOperationEnter || hook.kind == HookKind::kOperationLeave;
}

class ScopeTable {
    llvm::MapVector<CallFrame, std::uint32_t> owners_;
    llvm::DenseSet<const llvm::Instruction*> borders_;
    llvm::DenseSet<const llvm::Instruction*> silence_ends_;
    llvm::MapVector<const llvm::Instruction*, Use> uses_;
    std::vector<Hook> untraced_;
    std::map<std::uint32_t, Recordings> recordings_;
    Recordings all_;
    RegisterContents contents_;

    [[nodiscard]] const CallFrame* OutermostAround(const llvm::Instruction& site) const {
        const CallFrame* outermost{nullptr};
        ForEachFrame(site, [&](const CallFrame& frame) {
            const auto* const found{owners_.find(frame)};
            outermost = found != owners_.end() ? &found->first : outermost;
            return true;
        });
        return outermost;
    }

    [[nodiscard]] std::optional<std::uint32_t> OwnerOf(const llvm::Instruction& site) const {
        const auto* const frame{OutermostAround(site)};
        return frame != nullptr ? std::optional{owners_.find(*frame)->second} : std::nullopt;
    }

    void AddUntraced(const Hook& hook) {
        auto use{hook};
        use.kind = HookKind::kRegisterUse;
        (hook.kind == HookKind::kOperationEnter ? use.registers.maybe_read : use.registers.maybe_loaded) =
            kAllSharedRegisters;
        untraced_.push_back(std::move(use));
    }

public:
    explicit ScopeTable(std::vector<Hook>& hooks) {
        llvm::DenseMap<const Hook*, CallFrame> frames;
        for (const auto& hook : hooks) {
            if (!IsScopeHook(hook)) {
                continue;
            }
            if (const auto frame{ScopeFrame(*hook.site)}) {
                owners_[*frame] = hook.registers.owner;
                frames[&hook] = *frame;
            } else {
                AddUntraced(hook);
            }
        }
        for (const auto& hook : hooks) {
            const auto frame{frames.find(&hook)};
            const auto* const outermost{frame != frames.end() ? OutermostAround(*hook.site) : nullptr};
            if (outermost != nullptr && *outermost == frame->second) {
                borders_.insert(hook.site);
            }
        }
        std::erase_if(hooks, IsScopeHook);
    }

    ScopedAccesses Resolve(
        llvm::Function& function,
        std::vector<Hook>& hooks,
        const ThreadAccesses& accesses,
        const Architecture architecture,
        const llvm::function_ref<bool(std::uint32_t)> ignores_stale_data) {
        ScopedAccesses result;
        bool may_record_what_follows{false};
        for (const auto& access : accesses.accesses) {
            all_.Add(access, architecture);
            const auto owner{OwnerOf(*access.site)};
            contents_.Add(access, owner.value_or(kNoOwner));
            const auto template_loads{UseOfTemplate(access, architecture).loads};
            contents_.AddUnknown(template_loads, owner.value_or(kNoOwner));
            may_record_what_follows |= (template_loads & kSharedReplaySlots) != 0;
            if (owner) {
                recordings_[*owner].Add(access, architecture);
                result.owners[access.site] = *owner;
            } else if (
                access.effect.space != StateSpace::kUnresolved && access.effect.space != StateSpace::kSfpuData &&
                access.effect.space != StateSpace::kAddressMode && UseOf(access.effect, false).reads != 0) {
                result.unscoped_reads.insert(access.site);
            }
        }
        if (llvm::any_of(hooks, [](const Hook& hook) { return hook.kind == HookKind::kOpaque; })) {
            all_.LoseCertainty();
            for (auto& recordings : llvm::make_second_range(recordings_)) {
                recordings.LoseCertainty();
            }
        }
        for (const auto& access : accesses.accesses) {
            if (!access.recorded_slot) {
                const auto owner{result.owners.find(access.site)};
                const bool is_scoped{owner != result.owners.end()};
                auto use{Execution{is_scoped ? recordings_[owner->second] : all_, all_}.Of(access)};
                if (!is_scoped) {
                    const bool is_unresolved{access.effect.space == StateSpace::kUnresolved};
                    use.reads &= is_unresolved ? 0 : UseOf(access.effect, false).reads | kSharedAddressModes;
                } else if (ignores_stale_data(owner->second)) {
                    use.reads &= ~kSharedDataRegisters;
                    use.certain_reads &= ~kSharedDataRegisters;
                    use.content_reads &= ~kSharedDataRegisters;
                }
                uses_[access.site].Then(may_record_what_follows ? use.WithoutCertainty() : use);
            }
        }
        llvm::DenseSet<std::uint32_t> beyond_sfpu;
        for (const auto* const site : accesses.beyond_sfpu) {
            if (const auto owner{OwnerOf(*site)}) {
                beyond_sfpu.insert(*owner);
            }
        }
        for (const auto& hook : hooks) {
            const auto owner{OwnerOf(*hook.site)};
            if (owner && hook.kind == HookKind::kUnsupported && !beyond_sfpu.contains(*owner)) {
                result.scoped_undescribed.insert(hook.site);
            } else if (hook.kind == HookKind::kThreadInit) {
                borders_.insert(hook.site);
            } else if (hook.kind == HookKind::kSilentPop) {
                silence_ends_.insert(hook.site);
            } else if (hook.kind == HookKind::kOpaque) {
                borders_.insert(hook.site);
                contents_.AddOpaqueCall(owner);
                if (owner) {
                    uses_[hook.site].Then(kAnyUse);
                    result.owners[hook.site] = *owner;
                }
            }
        }
        AddUses(function, hooks, result);
        return result;
    }

private:
    void AddUses(llvm::Function& function, std::vector<Hook>& hooks, ScopedAccesses& result) {
        RegionFlow flow{function};
        for (const auto& block : function) {
            for (const auto& instruction : block) {
                const auto* const use{uses_.find(&instruction)};
                const bool is_border{borders_.contains(&instruction)};
                const bool ends_silence{silence_ends_.contains(&instruction)};
                if (use != uses_.end() || is_border || ends_silence) {
                    const auto owner{result.owners.find(&instruction)};
                    flow.Add(
                        {.site = &instruction,
                         .owner = owner != result.owners.end() ? std::optional{owner->second} : std::nullopt,
                         .use = use != uses_.end() ? use->second : Use{},
                         .starts_region = is_border,
                         .ends_silence = ends_silence});
                }
            }
        }
        flow.Solve();
        RegisterSet needed{0};
        for (const auto& hook : untraced_) {
            needed |= hook.registers.maybe_read;
        }
        flow.ForEachPoint([&](const Point& point, const Settled& settled) {
            const auto open{settled.Open(point.use, point.owner ? kContentRegisters : kSharedAddressModes)};
            if (!point.owner) {
                if ((point.use.reads & kSharedDataRegisters & ~settled.loaded) != 0) {
                    result.unscoped_reads.insert(point.site);
                }
                result.unscoped_writes[point.site] =
                    (open.loads | open.certain_loads | open.content_loads) & ~kSharedAddressModes;
            }
            const auto usable{point.owner ? kAllSharedRegisters : kSharedAddressModes};
            Hook hook;
            hook.kind = HookKind::kRegisterUse;
            hook.site = point.site;
            hook.registers = {
                .owner = point.owner.value_or(kNoOwner),
                .read = open.certain_reads & usable,
                .maybe_read = open.reads & usable,
                .loaded = open.certain_loads & usable,
                .maybe_loaded = open.loads & usable,
                .content = point.use.reads & (kSharedReplaySlots | kEverySequence) & usable,
                .read_by_content = open.content_reads & usable,
                .loaded_by_content = open.content_loads & usable};
            contents_.AddTo(hook.registers, *point.site);
            needed |= hook.registers.Reads() | hook.registers.content;
            untraced_.push_back(std::move(hook));
        });
        for (auto& hook : untraced_) {
            hook.registers.loaded &= needed;
            hook.registers.maybe_loaded &= needed;
            hook.registers.loaded_by_content &= needed;
        }
        for (auto& [site, registers] : result.unscoped_writes) {
            registers &= needed;
        }
        result.unscoped_writes.remove_if([](const auto& entry) { return entry.second == 0; });
        std::erase_if(
            untraced_, [](const Hook& hook) { return (hook.registers.Reads() | hook.registers.Loads()) == 0; });
        hooks.insert(
            hooks.begin(), std::make_move_iterator(untraced_.begin()), std::make_move_iterator(untraced_.end()));
    }
};

}  // namespace

ScopedAccesses ResolveOperationScopes(
    llvm::Function& function,
    std::vector<Hook>& hooks,
    const ThreadAccesses& accesses,
    const Architecture architecture,
    const llvm::function_ref<bool(std::uint32_t)> ignores_stale_data) {
    return ScopeTable{hooks}.Resolve(function, hooks, accesses, architecture, ignores_stale_data);
}

}  // namespace tt::lint::contract
