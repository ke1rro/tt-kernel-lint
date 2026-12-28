#include "ttkl/contract/contract_library.hpp"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <optional>
#include <utility>

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/YAMLTraits.h"
#include "llvm/Support/raw_ostream.h"

#include "../error_util.hpp"
#include "embedded_files.hpp"

using tt::lint::contract::Architecture;
using tt::lint::contract::Category;
using tt::lint::contract::ContractLibrary;
using tt::lint::contract::DestinationEffect;
using tt::lint::contract::FieldRegisters;
using tt::lint::contract::HeaderRepair;
using tt::lint::contract::HookStatement;
using tt::lint::contract::IndependentRegisters;
using tt::lint::contract::InitDependency;
using tt::lint::contract::OperationGroup;
using tt::lint::contract::RegisterReference;
using tt::lint::contract::RestoredOperations;
using tt::lint::contract::StaleDataReads;
using tt::lint::contract::UncertainConsequence;

LLVM_YAML_IS_FLOW_SEQUENCE_VECTOR(Architecture)
LLVM_YAML_IS_SEQUENCE_VECTOR(HookStatement)
LLVM_YAML_IS_SEQUENCE_VECTOR(DestinationEffect)
LLVM_YAML_IS_SEQUENCE_VECTOR(HeaderRepair)
LLVM_YAML_IS_SEQUENCE_VECTOR(OperationGroup)
LLVM_YAML_IS_SEQUENCE_VECTOR(RegisterReference)
LLVM_YAML_IS_SEQUENCE_VECTOR(FieldRegisters)
LLVM_YAML_IS_SEQUENCE_VECTOR(IndependentRegisters)
LLVM_YAML_IS_SEQUENCE_VECTOR(StaleDataReads)
LLVM_YAML_IS_SEQUENCE_VECTOR(InitDependency)
LLVM_YAML_IS_SEQUENCE_VECTOR(RestoredOperations)
LLVM_YAML_IS_SEQUENCE_VECTOR(UncertainConsequence)

namespace llvm::yaml {

template <>
struct ScalarEnumerationTraits<Architecture> {
    static void enumeration(IO& io, Architecture& value) {
        io.enumCase(value, "wormhole", Architecture::kWormhole);
        io.enumCase(value, "blackhole", Architecture::kBlackhole);
    }
};

template <>
struct MappingTraits<HookStatement> {
    static void mapping(IO& io, HookStatement& statement) {
        io.mapRequired("header", statement.header);
        io.mapRequired("function", statement.function);
        io.mapOptional("architectures", statement.architectures);
        io.mapRequired("hooks", statement.hooks);
        io.mapOptional("replaces_unsupported", statement.replaces_unsupported);
    }
};

template <>
struct MappingTraits<DestinationEffect> {
    static void mapping(IO& io, DestinationEffect& effect) {
        io.mapRequired("reason", effect.reason);
        io.mapOptional("hook", effect.hook);
        io.mapRequired("functions", effect.functions);
    }
};

template <>
struct MappingTraits<HeaderRepair> {
    static void mapping(IO& io, HeaderRepair& repair) {
        io.mapRequired("header", repair.header);
        io.mapOptional("architectures", repair.architectures);
        io.mapRequired("reason", repair.reason);
        io.mapOptional("count", repair.count);
        io.mapRequired("published", repair.published);
        io.mapRequired("repaired", repair.repaired);
    }
};

template <>
struct MappingTraits<OperationGroup> {
    static void mapping(IO& io, OperationGroup& group) {
        io.mapRequired("name", group.name);
        io.mapOptional("header", group.header);
        io.mapOptional("architectures", group.architectures);
        io.mapRequired("functions", group.functions);
        io.mapOptional("delegates", group.delegates);
    }
};

template <>
struct MappingTraits<RegisterReference> {
    static void mapping(IO& io, RegisterReference& reference) {
        std::optional<Hex32> mask;
        io.mapRequired("name", reference.name);
        io.mapOptional("word", reference.word);
        io.mapOptional("mask", mask);
        reference.mask = mask;
    }
};

template <>
struct MappingTraits<FieldRegisters> {
    static void mapping(IO& io, FieldRegisters& entry) {
        io.mapRequired("field", entry.field);
        io.mapOptional("architectures", entry.architectures);
        io.mapRequired("registers", entry.registers);
    }
};

template <>
struct MappingTraits<IndependentRegisters> {
    static void mapping(IO& io, IndependentRegisters& entry) {
        io.mapRequired("reason", entry.reason);
        io.mapOptional("only_in_library", entry.only_in_library);
        io.mapOptional("architectures", entry.architectures);
        io.mapRequired("registers", entry.registers);
    }
};

template <>
struct MappingTraits<StaleDataReads> {
    static void mapping(IO& io, StaleDataReads& entry) {
        io.mapRequired("operation", entry.operation);
        io.mapRequired("reason", entry.reason);
        io.mapOptional("architectures", entry.architectures);
    }
};

template <>
struct MappingTraits<InitDependency> {
    static void mapping(IO& io, InitDependency& entry) {
        io.mapRequired("operations", entry.operations);
        io.mapRequired("fields", entry.fields);
        io.mapOptional("part", entry.part);
        io.mapRequired("reason", entry.reason);
        io.mapOptional("architectures", entry.architectures);
    }

    static std::string validate(IO& /*io*/, InitDependency& entry) {
        const auto names_unit{[](const llvm::StringRef field) { return field.contains("::"); }};
        return llvm::all_of(entry.fields, names_unit) ? "" : "a field needs its unit, as in 'Unpack::InputFormatA'";
    }
};

template <>
struct ScalarEnumerationTraits<Category> {
    static void enumeration(IO& io, Category& value) {
        io.enumCase(value, "unverified-value", Category::kUnverifiedValue);
        io.enumCase(value, "numerical", Category::kNumerical);
    }
};

template <>
struct MappingTraits<UncertainConsequence> {
    static void mapping(IO& io, UncertainConsequence& entry) {
        io.mapRequired("field", entry.field);
        io.mapOptional("values", entry.values);
        io.mapRequired("category", entry.category);
        io.mapRequired("reason", entry.reason);
    }
};

template <>
struct MappingTraits<RestoredOperations> {
    static void mapping(IO& io, RestoredOperations& entry) {
        io.mapRequired("operations", entry.operations);
        io.mapRequired("reason", entry.reason);
        io.mapOptional("architectures", entry.architectures);
    }
};

template <>
struct MappingTraits<ContractLibrary> {
    static void mapping(IO& io, ContractLibrary& library) {
        io.mapOptional("declarations", library.declarations);
        io.mapOptional("statements", library.statements);
        io.mapOptional("dest_effects", library.dest_effects);
        io.mapOptional("operations", library.operations);
        io.mapOptional("fields", library.fields);
        io.mapOptional("independent", library.independent);
        io.mapOptional("stale_data_reads", library.stale_data_reads);
        io.mapOptional("init_dependencies", library.init_dependencies);
        io.mapOptional("restored_at_startup", library.restored_at_startup);
        io.mapOptional("uncertain_consequences", library.uncertain_consequences);
        io.mapOptional("repairs", library.repairs);
    }
};

}  // namespace llvm::yaml

namespace tt::lint::contract {
namespace {

constexpr std::size_t kMaxNesting{200};
constexpr const char* kParseMessage{"cannot parse the contracts in '{0}':\n{1}"};
constexpr const char* kNestingMessage{"cannot parse the contracts in '{0}': line {1} is nested deeper than {2} levels"};

std::optional<std::size_t> FindDeeplyNestedLine(const llvm::StringRef text) {
    constexpr llvm::StringLiteral kBlockIndicators{" \t-?"};
    std::size_t open_brackets{0};
    std::size_t number{0};
    for (const auto line : llvm::split(text, '\n')) {
        ++number;
        std::size_t deepest{line.size() - line.ltrim(kBlockIndicators).size()};
        for (const char character : line) {
            if (character == '[' || character == '{') {
                deepest = std::max(deepest, ++open_brackets);
            } else if ((character == ']' || character == '}') && open_brackets > 0) {
                --open_brackets;
            }
        }
        if (deepest > kMaxNesting) {
            return number;
        }
    }
    return std::nullopt;
}

void CollectDiagnostic(const llvm::SMDiagnostic& diagnostic, void* const context) {
    llvm::raw_string_ostream stream{*static_cast<std::string*>(context)};
    diagnostic.print(nullptr, stream, false);
}

template <class T>
void MoveAppend(std::vector<T>& target, std::vector<T>& source) {
    target.insert(target.end(), std::make_move_iterator(source.begin()), std::make_move_iterator(source.end()));
}

}  // namespace

llvm::Expected<ContractLibrary> ContractLibrary::Parse(const llvm::StringRef name, const llvm::StringRef text) {
    if (const auto line{FindDeeplyNestedLine(text)}) {
        return MakeError(kNestingMessage, name, *line, kMaxNesting);
    }
    std::string diagnostics;
    llvm::yaml::Input input{llvm::MemoryBufferRef{text, name}, nullptr, CollectDiagnostic, &diagnostics};
    ContractLibrary library;
    input >> library;
    if (input.error()) {
        return MakeError(kParseMessage, name, diagnostics);
    }
    return library;
}

llvm::Expected<ContractLibrary> ContractLibrary::BuiltIn() { return Parse("llk_contracts.yaml", kContractsYaml); }

void ContractLibrary::Append(ContractLibrary other) {
    MoveAppend(declarations, other.declarations);
    MoveAppend(statements, other.statements);
    MoveAppend(repairs, other.repairs);
    MoveAppend(dest_effects, other.dest_effects);
    MoveAppend(operations, other.operations);
    MoveAppend(fields, other.fields);
    MoveAppend(independent, other.independent);
    MoveAppend(stale_data_reads, other.stale_data_reads);
    MoveAppend(init_dependencies, other.init_dependencies);
    MoveAppend(restored_at_startup, other.restored_at_startup);
    MoveAppend(uncertain_consequences, other.uncertain_consequences);
}

bool AppliesTo(const std::vector<Architecture>& architectures, const Architecture architecture) {
    return architectures.empty() || llvm::is_contained(architectures, architecture);
}

}  // namespace tt::lint::contract
