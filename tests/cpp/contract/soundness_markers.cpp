#include "soundness_markers.hpp"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/Twine.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Type.h"
#include "llvm/Support/ModRef.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Utils/Cloning.h"

#include "soundness_solver_adapter.hpp"

namespace tt::lint::soundness {
namespace {

using llvm::StringRef;

constexpr StringRef kShortName{"short-name"};

constexpr std::array<FieldShape, 3> kUnpackOperands{{{"InputFormatA"}, {"OutputFormatA"}, {"DestWidth32", true}}};
constexpr std::array<FieldShape, 1> kMathOperands{{{"Format"}}};
constexpr std::array<FieldShape, 2> kPackOperands{{{"OutputFormat"}, {"NumFaces"}}};
constexpr std::array<FieldShape, 1> kBroadcast{{{"BroadcastType"}}};
constexpr std::array<FieldShape, 2> kTransposed{{{"Transpose", true}, {"BlockCtDim"}}};
constexpr std::array<FieldShape, 1> kPool{{{"PoolType"}}};

std::string Component(const StringRef name) { return (llvm::Twine(name.size()) + name).str(); }

std::string Components(const StringRef qualified) {
    llvm::SmallVector<StringRef, 4> parts;
    qualified.split(parts, "::");
    std::string result;
    for (const auto part : parts) {
        result += Component(part);
    }
    return result;
}

std::string UnitLiteral(const unsigned unit) { return ("LN3llk3san3ExuE" + llvm::Twine(unit) + "E").str(); }

std::string OperandGroup(const unsigned unit) { return "3llk3san7OperandI" + UnitLiteral(unit) + "E"; }

std::string OperandField(const unsigned unit, const StringRef field) {
    return "N" + OperandGroup(unit) + Component(field) + "E";
}

std::string ParameterField(const OperationShape& operation, const StringRef field) {
    return "N3llk3san" + Component(operation.name) + Component(field) + "E";
}

std::string Group(const StringRef name, const llvm::ArrayRef<std::string> fields) {
    return ("N3llk3san6detail15StateStructImplIN" + name + "EN3llk3san6detail9FieldListIJ" + llvm::join(fields, "") +
            "EEEvEE")
        .str();
}

std::string OperandsOf(const UnitShape& shape) {
    std::vector<std::string> fields;
    for (const auto& operand : shape.operands) {
        fields.push_back(OperandField(shape.unit, operand.name));
    }
    return Group(OperandGroup(shape.unit), fields);
}

}  // namespace

llvm::ArrayRef<UnitShape> Units() {
    static constexpr std::array<UnitShape, 4> kUnits{
        {{0, kUnpackOperands}, {1, kMathOperands}, {2, kMathOperands}, {3, kPackOperands}}};
    return kUnits;
}

llvm::ArrayRef<OperationShape> Operations() {
    static constexpr std::array<OperationShape, 9> kOperations{
        {{"OperationUnpackUnary", 0, false, kBroadcast},
         {"OperationUnpackBinary", 0, false, kTransposed},
         {"OperationUnpackTilize", 0, true, {}},
         {"OperationFpuDatacopy", 1, false, kBroadcast},
         {"OperationFpuReduce", 1, true, kPool},
         {"OperationSfpuUnary", 2, false, {}},
         {"OperationSfpuBinary", 2, true, {}},
         {"OperationPack", 3, false, {}},
         {"OperationPackUntilize", 3, true, kTransposed}}};
    return kOperations;
}

MarkerFactory::MarkerFactory(llvm::Module& module, const StringRef marker_namespace) :
    module_(module), scope_(Components(marker_namespace)) {}

std::string MarkerFactory::Scoped(const StringRef name) const { return "N" + scope_ + Component(name) + "E"; }

llvm::Function* MarkerFactory::Declare(
    const std::string& name, const std::string& short_name, const llvm::ArrayRef<bool> flags) {
    if (auto* const existing{module_.getFunction(name)}) {
        return existing;
    }
    auto& context{module_.getContext()};
    std::vector<llvm::Type*> parameters;
    for (const bool is_flag : flags) {
        parameters.push_back(is_flag ? llvm::Type::getInt1Ty(context) : llvm::Type::getInt32Ty(context));
    }
    auto* const type{llvm::FunctionType::get(llvm::Type::getVoidTy(context), parameters, false)};
    auto* const function{llvm::Function::Create(type, llvm::GlobalValue::ExternalLinkage, name, module_)};
    function->setMemoryEffects(llvm::MemoryEffects::inaccessibleMemOnly());
    function->addFnAttr(llvm::Attribute::WillReturn);
    function->setDoesNotThrow();
    function->addFnAttr(kShortName, short_name);
    return function;
}

llvm::Function* MarkerFactory::DeclareEvent(
    const StringRef kind,
    const StringRef subject,
    const std::string& short_name,
    const llvm::ArrayRef<std::string> fields,
    const llvm::ArrayRef<bool> flags) {
    const auto name{
        ("_ZN" + scope_ + "5EventI" + Scoped(kind) + subject + "J" + llvm::join(fields, "") + "EEEvDpNT1_4TypeE")
            .str()};
    return Declare(name, short_name, flags);
}

llvm::Function* MarkerFactory::Plain(const StringRef kind) { return DeclareEvent(kind, "v", kind.str(), {}, {}); }

llvm::Function* MarkerFactory::ForUnits(const StringRef kind, const llvm::ArrayRef<unsigned> units) {
    std::string groups;
    std::string digits;
    for (const auto unit : units) {
        groups += OperandsOf(Units()[unit]);
        digits += std::to_string(unit);
    }
    return DeclareEvent(kind, "N" + scope_ + "5UnitsIJ" + groups + "EEE", (kind + "." + digits).str(), {}, {});
}

llvm::Function* MarkerFactory::Configure(const StringRef kind, const unsigned unit, const std::uint32_t stated) {
    std::vector<std::string> fields;
    llvm::SmallVector<bool, 4> flags;
    for (const auto [index, operand] : llvm::enumerate(Units()[unit].operands)) {
        if (((stated >> index) & 1U) != 0) {
            fields.push_back(OperandField(unit, operand.name));
            flags.push_back(operand.is_flag);
        }
    }
    return DeclareEvent(
        kind, "v", (kind + "." + llvm::Twine(unit) + "." + llvm::Twine(stated)).str(), fields, flags);
}

llvm::Function* MarkerFactory::ForOperation(
    const StringRef kind, const OperationShape& operation, const std::uint32_t stated) {
    std::vector<std::string> parameters;
    std::vector<std::string> fields;
    llvm::SmallVector<bool, 4> flags;
    unsigned index{0};
    const auto add{[&](const FieldShape& shape, const std::string& name) {
        if (((stated >> index++) & 1U) != 0) {
            fields.push_back(name);
            flags.push_back(shape.is_flag);
        }
    }};
    for (const auto& parameter : operation.parameters) {
        parameters.push_back(ParameterField(operation, parameter.name));
        add(parameter, parameters.back());
    }
    for (const auto& operand : Units()[operation.unit].operands) {
        add(operand, OperandField(operation.unit, operand.name));
    }
    const auto qualified{"3llk3san" + Component(operation.name)};
    const auto subject{
        "N" + scope_ + "9OperationIN" + qualified + "E" + UnitLiteral(operation.unit) +
        (operation.needs_uninit ? "Lb1E" : "Lb0E") + Group(qualified, parameters) +
        OperandsOf(Units()[operation.unit]) + "EE"};
    return DeclareEvent(
        kind, subject, (kind + "." + operation.name + "." + llvm::Twine(stated)).str(), fields, flags);
}

llvm::Function* MarkerFactory::ForWindow(const StringRef kind, const unsigned window) {
    const auto subject{
        ("N" + scope_ + "6WindowILj" + llvm::Twine(window) + "E" + (window == 0 ? "Lb1E" : "Lb0E") + "EE").str()};
    const std::size_t count{kind == "WindowDrop" ? 1U : 2U};
    return DeclareEvent(
        kind,
        subject,
        (kind + "." + llvm::Twine(window)).str(),
        std::vector<std::string>(count, Scoped("Number")),
        llvm::SmallVector<bool, 2>(count, false));
}

llvm::Function* MarkerFactory::ForRegisters(const StringRef kind) {
    return DeclareEvent(kind, "v", kind.str(), std::vector<std::string>(2, Scoped("Number")), {false, false});
}

llvm::Function* MarkerFactory::Assertion() {
    return Declare("_ZN" + scope_ + "9AssertionEb", "Assertion", {true});
}

llvm::Function* MarkerFactory::FromShortName(const StringRef name) {
    constexpr std::array<StringRef, 5> kPlain{
        "RegistersForget", "SilentPush", "SilentPop", "ContractPush", "ContractPop"};
    llvm::SmallVector<StringRef, 3> parts;
    name.split(parts, '.');
    const auto kind{parts.front()};
    unsigned last{0};
    if (parts.size() == 1) {
        if (kind == "Assertion") {
            return Assertion();
        }
        if (kind == "RegistersUse" || kind == "RegistersLoad") {
            return ForRegisters(kind);
        }
        return llvm::is_contained(kPlain, kind) ? Plain(kind) : nullptr;
    }
    if (kind == "ThreadInit" || kind == "Unsupported" || kind.starts_with("Contract")) {
        llvm::SmallVector<unsigned, 4> units;
        for (const char digit : parts[1]) {
            units.push_back(static_cast<unsigned>(digit - '0'));
        }
        return ForUnits(kind, units);
    }
    if (parts.back().getAsInteger(10, last)) {
        return nullptr;
    }
    if (kind.starts_with("Window")) {
        return ForWindow(kind, last);
    }
    if (parts.size() != 3) {
        return nullptr;
    }
    if (unsigned unit{0}; kind.ends_with("onfigure") && !parts[1].getAsInteger(10, unit)) {
        return Configure(kind, unit, last);
    }
    const auto* const operation{
        llvm::find_if(Operations(), [&](const OperationShape& shape) { return shape.name == parts[1]; })};
    return operation != Operations().end() ? ForOperation(kind, *operation, last) : nullptr;
}

std::unique_ptr<llvm::Module> ParseWithShortNames(llvm::LLVMContext& context, const StringRef text) {
    llvm::SMDiagnostic problem;
    auto module{llvm::parseAssemblyString(text, problem, context)};
    if (!module) {
        problem.print("test", llvm::errs());
        llvm::report_fatal_error("the text is not valid LLVM IR");
    }
    MarkerFactory markers{*module, MarkerNamespace()};
    for (auto& function : llvm::make_early_inc_range(*module)) {
        auto* const marker{
            function.isDeclaration() && !function.hasFnAttribute(kShortName) ? markers.FromShortName(function.getName())
                                                                              : nullptr};
        if (marker != nullptr) {
            function.replaceAllUsesWith(marker);
            function.eraseFromParent();
        }
    }
    return module;
}

std::string PrintWithShortNames(const llvm::Module& module) {
    const auto copy{llvm::CloneModule(module)};
    for (auto& function : *copy) {
        if (function.hasFnAttribute(kShortName)) {
            function.setName(function.getFnAttribute(kShortName).getValueAsString());
            function.setAttributes({});
        }
    }
    std::string text;
    llvm::raw_string_ostream stream{text};
    copy->print(stream, nullptr);
    return text;
}

}  // namespace tt::lint::soundness
