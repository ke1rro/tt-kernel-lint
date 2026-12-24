#include "ttkl/contract/unreported_write.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"

#include "call_frame.hpp"

namespace tt::lint::contract {
namespace {

using Operation = std::pair<std::uint8_t, std::uint32_t>;

class Footprint {
    std::map<std::pair<StateSpace, std::uint32_t>, std::uint32_t> words_;
    std::set<StateSpace> whole_;

public:
    Footprint() = default;

    explicit Footprint(const std::vector<RegisterBits>& registers) {
        for (const auto& [space, address, mask] : registers) {
            words_[{space, address}] |= mask;
        }
    }

    void Add(const HardwareEffect& write) {
        if (write.address && write.space != StateSpace::kUnresolved) {
            words_[{write.space, *write.address}] |= write.mask;
        } else {
            whole_.insert(write.space);
        }
    }

    [[nodiscard]] std::uint32_t Overlap(const HardwareEffect& write) const {
        if (write.space == StateSpace::kUnresolved || whole_.contains(StateSpace::kUnresolved) ||
            whole_.contains(write.space)) {
            return write.mask;
        }
        if (write.address) {
            const auto word{words_.find({write.space, *write.address})};
            return word != words_.end() ? word->second & write.mask : 0;
        }
        const auto first{words_.lower_bound({write.space, 0})};
        return first != words_.end() && first->first.first == write.space ? write.mask : 0;
    }
};

std::string OperandName(const Slot slot, const Names& names) {
    constexpr std::array<llvm::StringLiteral, kExecutionUnits> kUnits{"Unpack", "Fpu", "Sfpu", "Pack"};
    const llvm::StringRef field{names.Get(slot.field)};
    return (kUnits.at(slot.unit) + "::" + field.substr(field.rfind(':') + 1)).str();
}

struct Report {
    std::optional<Operation> initialized;
    std::vector<Slot> stated;
    std::vector<Slot> mentioned;
};

Report Summarize(const Hook& hook) {
    Report report;
    for (const auto& argument : hook.arguments) {
        if (argument.slot.bank == Bank::kOperand) {
            report.mentioned.push_back(argument.slot);
        }
    }
    if (hook.kind == HookKind::kInit) {
        report.initialized = Operation{hook.units.front().unit, hook.operation};
    } else if (hook.kind == HookKind::kConfigure || hook.kind == HookKind::kReconfigure) {
        for (const auto& argument : hook.arguments) {
            report.stated.push_back(argument.slot);
        }
    }
    return report;
}

bool IsCalledByLibrary(const llvm::Instruction& site) {
    const llvm::DILocation* const place{site.getDebugLoc()};
    const llvm::DILocation* const caller{place != nullptr ? place->getInlinedAt() : nullptr};
    return caller != nullptr && IsLibraryFile(place->getFilename()) && IsLibraryFile(caller->getFilename());
}

struct UntrustedWrites {
    std::vector<const StateAccess*> unreported;
    std::vector<std::pair<const llvm::Instruction*, std::vector<Slot>>> unmentioned;
};

class EffectMap {
    std::map<Slot, Footprint> operands_;
    std::set<Slot> described_;
    std::map<Operation, Footprint> operations_;
    std::set<Slot> unstated_;
    llvm::DenseMap<CallFrame, llvm::SmallVector<Report, 2>> reports_;
    llvm::DenseSet<CallFrame> startup_;
    Footprint independent_;
    Footprint restored_by_library_;

    [[nodiscard]] bool Learn(const StateAccess& access) {
        bool is_reported{false};
        ForEachFrame(*access.site, [&](const CallFrame& frame) {
            const auto found{reports_.find(frame)};
            if (found == reports_.end()) {
                return true;
            }
            is_reported = true;
            for (const auto& [initialized, stated, mentioned] : found->second) {
                if (initialized) {
                    operations_[*initialized].Add(access.effect);
                }
                for (const auto slot : stated) {
                    if (!described_.contains(slot)) {
                        operands_[slot].Add(access.effect);
                    }
                }
            }
            return true;
        });
        return is_reported;
    }

    [[nodiscard]] std::vector<Slot> UnmentionedFields(const StateAccess& access) const {
        std::vector<Slot> fields;
        if (!access.effect.address || access.effect.space == StateSpace::kUnresolved) {
            return fields;
        }
        for (const auto slot : described_) {
            if (operands_.at(slot).Overlap(access.effect) != 0) {
                fields.push_back(slot);
            }
        }
        if (fields.empty()) {
            return fields;
        }
        ForEachFrame(*access.site, [&](const CallFrame& frame) {
            if (const auto found{reports_.find(frame)}; found != reports_.end()) {
                for (const auto& report : found->second) {
                    std::erase_if(fields, [&](const Slot slot) { return llvm::is_contained(report.mentioned, slot); });
                }
            }
            return !fields.empty();
        });
        return fields;
    }

    static bool MayDescribeOperands(const StateSpace space) {
        return space == StateSpace::kConfig || space == StateSpace::kUnresolved;
    }

public:
    EffectMap(const std::vector<Hook>& hooks, const Names& names, const RegisterMap& registers) :
        independent_(registers.independent), restored_by_library_(registers.restored_by_library) {
        for (const auto& hook : hooks) {
            if (hook.kind != HookKind::kThreadInit) {
                continue;
            }
            for (const auto& unit : hook.units) {
                for (const auto field : unit.operands) {
                    const Slot slot{unit.unit, Bank::kOperand, field};
                    const auto described{registers.fields.find(OperandName(slot, names))};
                    if (described == registers.fields.end()) {
                        unstated_.insert(slot);
                    } else {
                        described_.insert(slot);
                        operands_.emplace(slot, Footprint{described->second});
                    }
                }
            }
        }
        for (const auto& hook : hooks) {
            if (!IsConfigurationReport(hook.kind)) {
                continue;
            }
            auto report{Summarize(hook)};
            for (const auto slot : report.stated) {
                unstated_.erase(slot);
            }
            if (hook.kind == HookKind::kConfigure) {
                ForEachFrame(*hook.site, [&](const CallFrame& frame) {
                    return IsLibraryFile(frame.first->getFilename()) && startup_.insert(frame).second;
                });
            }
            if (const auto frame{ReportingFrame(*hook.site)}) {
                reports_[*frame].push_back(std::move(report));
            }
        }
    }

    [[nodiscard]] bool IsReported(const llvm::Instruction& site) const {
        bool is_reported{false};
        ForEachFrame(site, [&](const CallFrame& frame) {
            is_reported = reports_.contains(frame);
            return !is_reported;
        });
        return is_reported;
    }

    [[nodiscard]] bool IsStartup(const llvm::Instruction& site) const {
        bool is_startup{false};
        bool is_in_kernel{!site.getDebugLoc()};
        ForEachFrame(site, [&](const CallFrame& frame) {
            is_startup = startup_.contains(frame);
            is_in_kernel |= !IsLibraryFile(frame.first->getFilename());
            return !is_startup;
        });
        return is_startup || !is_in_kernel;
    }

    [[nodiscard]] UntrustedWrites LearnFrom(const ThreadAccesses& accesses) {
        UntrustedWrites result;
        for (const auto& access : accesses.accesses) {
            if (access.effect.access != AccessKind::kWrite) {
                continue;
            }
            if (!Learn(access)) {
                result.unreported.push_back(&access);
            } else if (auto fields{UnmentionedFields(access)}; !fields.empty()) {
                result.unmentioned.emplace_back(access.site, std::move(fields));
            }
        }
        return result;
    }

    void AddTo(Clobber& clobber, HardwareEffect write, const bool is_library_code) const {
        const bool is_unresolved{write.space == StateSpace::kUnresolved};
        const bool programs_operation{write.space == StateSpace::kMacroOperation};
        if (write.address && !is_unresolved) {
            write.mask &= ~independent_.Overlap(write);
            write.mask &= is_library_code ? ~restored_by_library_.Overlap(write) : ~0U;
        }
        if (write.mask == 0) {
            return;
        }
        std::uint32_t covered{0};
        for (const auto& [slot, footprint] : operands_) {
            if (const auto bits{footprint.Overlap(write)}; bits != 0) {
                covered |= bits;
                clobber.operands.push_back(slot);
            }
        }
        for (const auto& [operation, footprint] : operations_) {
            if (const auto bits{footprint.Overlap(write)}; bits != 0) {
                covered |= bits;
                clobber.operations.push_back(operation);
            }
        }
        const bool is_covered{(write.mask & ~covered) == 0};
        if (MayDescribeOperands(write.space) && !is_covered) {
            clobber.operands.insert(clobber.operands.end(), unstated_.begin(), unstated_.end());
        }
        clobber.is_unresolved |= is_unresolved;
        clobber.may_seat |= is_unresolved || programs_operation;
        clobber.is_uncovered |= is_unresolved || programs_operation || !is_covered;
    }
};

class ContestedWords {
    using Word = std::pair<StateSpace, std::optional<std::uint32_t>>;

    struct Writers {
        std::set<std::uint32_t> owners;
        std::set<std::pair<std::uint32_t, std::optional<std::uint32_t>>> values;
    };

    std::map<Word, Writers> words_;

    static Word WordOf(const HardwareEffect& write) { return {write.space, write.address}; }

public:
    void Add(const HardwareEffect& write, const std::uint32_t owner) {
        auto& word{words_[WordOf(write)]};
        word.owners.insert(owner);
        word.values.emplace(write.mask, write.value);
    }

    [[nodiscard]] bool Contains(const HardwareEffect& write) const {
        const auto word{words_.find(WordOf(write))};
        if (!write.address || word == words_.end()) {
            return true;
        }
        const auto& [owners, values]{word->second};
        return owners.size() > 1 && (values.size() > 1 || !values.begin()->second);
    }
};

}  // namespace

void AddUnreportedWrites(
    const ThreadAccesses& accesses,
    const ScopedAccesses& scopes,
    const RegisterMap& registers,
    const Names& names,
    std::vector<Hook>& hooks) {
    EffectMap effects{hooks, names, registers};
    std::erase_if(
        hooks, [&](const Hook& hook) { return hook.kind == HookKind::kUnsupported && effects.IsReported(*hook.site); });
    llvm::MapVector<const llvm::Instruction*, Clobber> clobbers;
    const auto [unreported, unmentioned]{effects.LearnFrom(accesses)};
    ContestedWords contested;
    for (const auto* const access : unreported) {
        if (const auto owner{scopes.owners.find(access->site)}; owner != scopes.owners.end()) {
            contested.Add(access->effect, owner->second);
        }
    }
    for (const auto* const access : unreported) {
        if (SharedRegistersOf(access->effect) != 0 && access->effect.space != StateSpace::kUnresolved) {
            continue;
        }
        Clobber clobber;
        effects.AddTo(clobber, access->effect, IsCalledByLibrary(*access->site));
        const bool is_scoped{scopes.owners.contains(access->site)};
        clobber.is_uncovered &= clobber.is_unresolved || !is_scoped || contested.Contains(access->effect);
        if (clobber.HasEffect()) {
            clobber.is_outside_startup = !effects.IsStartup(*access->site);
            clobbers[access->site].Merge(clobber);
        }
    }
    for (const auto& [site, fields] : unmentioned) {
        auto& operands{clobbers[site].operands};
        operands.insert(operands.end(), fields.begin(), fields.end());
    }
    for (const auto& [site, registers_loaded] : scopes.unscoped_writes) {
        clobbers[site].registers |= registers_loaded;
    }
    for (auto& [site, clobber] : clobbers) {
        Hook write;
        write.kind = HookKind::kWrite;
        write.site = site;
        write.clobber = std::move(clobber);
        hooks.push_back(std::move(write));
    }
}

}  // namespace tt::lint::contract
