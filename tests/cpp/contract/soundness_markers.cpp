#include "soundness_markers.hpp"

#include <optional>
#include <set>

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/Twine.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/DIBuilder.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Type.h"
#include "llvm/Support/ModRef.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Utils/Cloning.h"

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

std::string Marker(const StringRef name) { return "N4ttkl6marker" + Component(name) + "E"; }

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

class FrameBuilder {
    llvm::LLVMContext& context_;
    llvm::DIBuilder builder_;
    llvm::DIFile* file_;
    unsigned next_line_{1};
    llvm::DISubprogram* outside_;

    llvm::DISubprogram* DescribeModule(const StringRef name) {
        builder_.createCompileUnit(llvm::dwarf::DW_LANG_C_plus_plus, file_, "test", true, "", 0);
        return Describe(name);
    }

    llvm::DISubprogram* Describe(const StringRef name) {
        auto* const type{builder_.createSubroutineType(builder_.getOrCreateTypeArray({}))};
        return builder_.createFunction(
            file_,
            name,
            name,
            file_,
            next_line_,
            type,
            next_line_,
            llvm::DINode::FlagZero,
            llvm::DISubprogram::SPFlagDefinition);
    }

public:
    struct Frame {
        llvm::DISubprogram* function{nullptr};
        llvm::DILocation* call{nullptr};
    };
    using Stack = llvm::SmallVector<Frame, 4>;

    explicit FrameBuilder(llvm::Function& function) :
        context_(function.getContext()),
        builder_(*function.getParent()),
        file_(builder_.createFile("sanitizer/api.h", "/")),
        outside_(DescribeModule(function.getName())) {
        function.setSubprogram(outside_);
        function.getParent()->addModuleFlag(llvm::Module::Warning, "Debug Info Version", llvm::DEBUG_METADATA_VERSION);
    }
    FrameBuilder(const FrameBuilder&) = delete;
    FrameBuilder& operator=(const FrameBuilder&) = delete;
    ~FrameBuilder() { builder_.finalize(); }

    [[nodiscard]] Stack Outside() const { return {Frame{outside_, nullptr}}; }
    [[nodiscard]] Frame Call(const StringRef name, const Frame& from) {
        auto* const place{llvm::DILocation::getDistinct(context_, next_line_++, 1, from.function, from.call)};
        return {Describe(name), place};
    }
    [[nodiscard]] llvm::DILocation* Location(const Frame& frame) {
        return llvm::DILocation::get(context_, next_line_++, 1, frame.function, frame.call);
    }
};

constexpr std::array<StringRef, 4> kPlainKinds{"SilentPush", "SilentPop", "Unsupported", "WindowUnstated"};

std::string DeclarationsOf(const StringRef text) {
    std::set<std::string> known;
    std::string result;
    std::size_t position{0};
    while ((position = text.find("call void @", position)) != StringRef::npos) {
        position += StringRef{"call void @"}.size();
        const auto call{text.substr(position)};
        const auto name{call.take_until([](const char symbol) { return symbol == '('; })};
        const auto declaration{("declare void @" + name + "(").str()};
        const bool is_marker{name.contains('.') || name == "Assertion" || llvm::is_contained(kPlainKinds, name)};
        if (name.starts_with("llvm.") || !is_marker || text.contains(declaration) || !known.insert(name.str()).second) {
            continue;
        }
        llvm::SmallVector<StringRef, 4> arguments;
        call.substr(name.size() + 1)
            .take_until([](const char symbol) { return symbol == ')'; })
            .split(arguments, ',', -1, false);
        std::vector<std::string> types;
        for (const auto argument : arguments) {
            types.push_back(argument.trim().take_until([](const char symbol) { return symbol == ' '; }).str());
        }
        result += declaration + llvm::join(types, ", ") + ")\n";
    }
    return result;
}

const llvm::Value* IssuedWord(const llvm::Instruction& instruction) {
    if (const auto* const store{llvm::dyn_cast<llvm::StoreInst>(&instruction)}) {
        return store->getValueOperand();
    }
    const auto* const call{llvm::dyn_cast<llvm::CallInst>(&instruction)};
    return call != nullptr && call->isInlineAsm() && call->arg_size() == 1 ? call->getArgOperand(0) : nullptr;
}

bool WritesThreadConfiguration(const llvm::Instruction& instruction) {
    constexpr std::uint64_t kThreadConfiguration{0xb2};
    const auto* const word{llvm::dyn_cast_or_null<llvm::ConstantInt>(IssuedWord(instruction))};
    return word != nullptr && word->getZExtValue() >> 24U == kThreadConfiguration;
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
         {"OperationSfpuBinary", 2, true, {}, true},
         {"OperationPack", 3, false, {}},
         {"OperationPackUntilize", 3, true, kTransposed}}};
    return kOperations;
}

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
    function->addFnAttr(llvm::Attribute::NoMerge);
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
        ("_ZN4ttkl6marker5EventI" + Marker(kind) + subject + "J" + llvm::join(fields, "") + "EEEvDpNT1_4TypeE").str()};
    return Declare(name, short_name, flags);
}

llvm::Function* MarkerFactory::Plain(const StringRef kind) { return DeclareEvent(kind, "v", kind.str(), {}, {}); }

llvm::Function* MarkerFactory::ThreadInit(const llvm::ArrayRef<unsigned> units) {
    std::string groups;
    std::string digits;
    for (const auto unit : units) {
        groups += OperandsOf(Units()[unit]);
        digits += std::to_string(unit);
    }
    return DeclareEvent("ThreadInit", "N4ttkl6marker5UnitsIJ" + groups + "EEE", "ThreadInit." + digits, {}, {});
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
    return DeclareEvent(kind, "v", (kind + "." + llvm::Twine(unit) + "." + llvm::Twine(stated)).str(), fields, flags);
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
        "N4ttkl6marker9OperationIN" + qualified + "E" + UnitLiteral(operation.unit) +
        (operation.needs_uninit ? "Lb1E" : "Lb0E") + Group(qualified, parameters) +
        OperandsOf(Units()[operation.unit]) + (operation.may_stay_open ? "Lb1E" : "") + "EE"};
    return DeclareEvent(kind, subject, (kind + "." + operation.name + "." + llvm::Twine(stated)).str(), fields, flags);
}

llvm::Function* MarkerFactory::ForWindow(const StringRef kind, const unsigned window) {
    constexpr std::array<StringRef, 4> kWindows{"DestSection", "ReadableTiles", "WritableTiles", "UnmatchedSection"};
    const std::size_t count{kind == "WindowDrop" ? 1U : 2U};
    return DeclareEvent(
        kind,
        "N3llk3san" + Component(kWindows.at(window)) + "E",
        (kind + "." + llvm::Twine(window)).str(),
        std::vector<std::string>(count, Marker("Number")),
        llvm::SmallVector<bool, 2>(count, false));
}

llvm::Function* MarkerFactory::ForScope(
    const StringRef kind, const unsigned owner, const llvm::ArrayRef<unsigned> arguments) {
    std::string subject{"N4ttkl6marker5OwnerILj" + std::to_string(owner) + "EJ"};
    std::string short_name{(kind + "." + llvm::Twine(owner)).str()};
    for (const auto argument : arguments) {
        subject += "Lj" + std::to_string(argument) + "E";
        short_name += "." + std::to_string(argument);
    }
    return DeclareEvent(kind, subject + "EEE", short_name, {}, {});
}

llvm::Function* MarkerFactory::Assertion() { return Declare("_ZN4ttkl6marker9AssertionEbPKcS2_", "Assertion", {true}); }

llvm::Function* MarkerFactory::FromShortName(const StringRef name) {
    llvm::SmallVector<StringRef, 3> parts;
    name.split(parts, '.');
    const auto kind{parts.front()};
    unsigned last{0};
    if (parts.size() == 1) {
        if (kind == "Assertion") {
            return Assertion();
        }
        return llvm::is_contained(kPlainKinds, kind) ? Plain(kind) : nullptr;
    }
    if (kind == "ThreadInit") {
        llvm::SmallVector<unsigned, 4> units;
        for (const char digit : parts[1]) {
            units.push_back(static_cast<unsigned>(digit - '0'));
        }
        return ThreadInit(units);
    }
    if (kind.starts_with("Operation")) {
        llvm::SmallVector<unsigned, 2> numbers(parts.size() - 1);
        for (const auto [index, number] : llvm::enumerate(numbers)) {
            if (parts[index + 1].getAsInteger(10, number)) {
                return nullptr;
            }
        }
        return ForScope(kind, numbers.front(), llvm::ArrayRef<unsigned>{numbers}.drop_front());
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

StringRef ShortNameOf(const llvm::CallBase& call) {
    const auto* const callee{call.getCalledFunction()};
    return callee != nullptr ? callee->getFnAttribute(kShortName).getValueAsString() : StringRef{};
}

void DescribeScopes(llvm::Function& function) {
    const auto name_of{[](const llvm::Instruction& instruction) {
        const auto* const call{llvm::dyn_cast<llvm::CallInst>(&instruction)};
        return call != nullptr ? ShortNameOf(*call) : StringRef{};
    }};
    if (llvm::none_of(llvm::instructions(function), [&](const llvm::Instruction& instruction) {
            return name_of(instruction).starts_with("OperationEnter") || WritesThreadConfiguration(instruction);
        })) {
        return;
    }
    FrameBuilder frames{function};
    llvm::DenseMap<const llvm::BasicBlock*, FrameBuilder::Stack> entered{{&function.getEntryBlock(), frames.Outside()}};
    for (auto* const block : llvm::ReversePostOrderTraversal<llvm::Function*>(&function)) {
        auto stack{entered.lookup(block)};
        std::optional<FrameBuilder::Frame> reporter;
        for (auto& instruction : *block) {
            const auto name{name_of(instruction)};
            const bool is_leave{name.starts_with("OperationLeave")};
            if (name.starts_with("OperationEnter")) {
                stack.push_back(frames.Call("operation", stack.back()));
            }
            auto frame{stack.back()};
            if (is_leave || name.starts_with("OperationEnter")) {
                frame = frames.Call(is_leave ? "~OperationScope" : "OperationScope", frame);
                reporter.reset();
            } else if (!name.empty()) {
                frame = frames.Call("reporter", frame);
                const bool programs_hardware{name.starts_with("Init.") || name.contains("onfigure.")};
                reporter = programs_hardware ? std::optional{frame} : std::nullopt;
            } else if (reporter && WritesThreadConfiguration(instruction)) {
                frame = *reporter;
            } else {
                reporter.reset();
            }
            instruction.setDebugLoc(frames.Location(name.empty() ? frame : frames.Call("hook", frame)));
            if (is_leave) {
                stack.pop_back();
            }
        }
        for (auto* const successor : llvm::successors(block)) {
            entered.try_emplace(successor, stack);
        }
    }
}

std::unique_ptr<llvm::Module> ParseWithShortNames(llvm::LLVMContext& context, const StringRef text) {
    llvm::SMDiagnostic problem;
    auto module{llvm::parseAssemblyString(DeclarationsOf(text) + text.str(), problem, context)};
    if (!module) {
        problem.print("test", llvm::errs());
        llvm::report_fatal_error("the text is not valid LLVM IR");
    }
    MarkerFactory markers{*module};
    for (auto& function : llvm::make_early_inc_range(*module)) {
        auto* const marker{
            function.isDeclaration() && !function.hasFnAttribute(kShortName) ? markers.FromShortName(function.getName())
                                                                             : nullptr};
        if (marker != nullptr) {
            function.replaceAllUsesWith(marker);
            function.eraseFromParent();
        }
    }
    for (auto& function : *module) {
        if (!function.isDeclaration() && function.getSubprogram() == nullptr) {
            DescribeScopes(function);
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
