#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "ttkl/kernel_api/common.hpp"

namespace tt::lint {

/** Index of an instruction in kInstructions (rules_db.hpp), which is sorted by name. */
using InstructionId = std::uint16_t;

/** What an instruction requires of one EXU, and the mode it sets. */
struct ExuTransition {
    // Any of these modes or meta-requirements is accepted; empty means no requirement.
    std::span<const ExuModeId> require;
    ExuModeId set{ExuModeId::kNone};
    ExuUnit unit{ExuUnit::kUnpack};
    bool dirty{false};

    [[nodiscard]] constexpr bool Matches(ExuModeId current_mode, bool is_dirty) const {
        if (require.empty()) {
            return true;
        }
        for (const ExuModeId required : require) {
            if (MatchesExuRequirement(current_mode, is_dirty, required)) {
                return true;
            }
        }
        return false;
    }
};

struct ResourceTransition {
    ResourceKind resource{ResourceKind::kDstMath};
    ResourceState require{ResourceState::kNone};
    ResourceState set{ResourceState::kNone};

    [[nodiscard]] constexpr bool Matches(ResourceState current) const {
        return require == ResourceState::kNone || current == require;
    }
};

struct ArgBinding {
    ArgRole role{ArgRole::kIcb0};
    std::uint8_t index{0};
};

/** A resolved template value selects the target instruction's base effects. A missing target skips this call. */
struct TemplateCase {
    std::string_view value;
    std::optional<InstructionId> target;
    ThreadKind thread;
};

struct TArgBinding {
    TArgRole role{TArgRole::kSrcOrder};
    std::uint8_t index{0};
    std::span<const TemplateCase> cases;
};

/** One API function of the specification. Its spans point into the constexpr pools of rules_db.hpp. */
struct Instruction {
    std::span<const ExuTransition> exu;
    std::span<const ResourceTransition> resources;
    // The uninit instructions that close the dirty modes this instruction sets.
    std::span<const InstructionId> uninits;
    // The acquire or release partners of this instruction.
    std::span<const InstructionId> pairs;
    std::span<const ArgBinding> args;
    std::span<const TArgBinding> targs;
    std::string_view name;
    std::string_view header;
    InstructionKind kind{InstructionKind::kOp};
    ThreadKind threads{ThreadKind::kNone};
    ArchMask arch{ArchMask::kAll};
    bool stateful{false};
    bool in_loop{true};
    bool deprecated{false};
    bool experimental{false};

    [[nodiscard]] constexpr bool SupportsArch(ArchMask target) const { return HasArch(arch, target); }

    [[nodiscard]] constexpr bool RunsOnThread(ThreadKind thread) const { return HasThread(threads, thread); }

    [[nodiscard]] constexpr bool MarksAnyExuDirty() const {
        for (const ExuTransition& transition : exu) {
            if (transition.dirty) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] constexpr std::optional<std::uint8_t> FindArgIndex(ArgRole role) const {
        for (const ArgBinding& binding : args) {
            if (binding.role == role) {
                return binding.index;
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] constexpr std::optional<std::uint8_t> FindTArgIndex(TArgRole role) const {
        for (const TArgBinding& binding : targs) {
            if (binding.role == role) {
                return binding.index;
            }
        }
        return std::nullopt;
    }
};

}  // namespace tt::lint
