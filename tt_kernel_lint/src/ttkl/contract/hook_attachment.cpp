#include "ttkl/contract/hook_attachment.hpp"

#include <array>
#include <map>
#include <optional>
#include <set>
#include <system_error>
#include <utility>

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/GlobPattern.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/VirtualFileSystem.h"

#include "../error_util.hpp"
#include "embedded_files.hpp"

namespace tt::lint::contract {
namespace {

using llvm::StringRef;

constexpr const char* kHeaderMessage{"'{0}' is not in the include directories of the kernel"};
constexpr const char* kFunctionMessage{
    "{0}: no definition of '{1}' found; the contracts do not fit this TT-Metal tree"};
constexpr const char* kParameterMessage{"{0}: '{1}' has no parameter '{2}' that its contract uses"};
constexpr const char* kRepairMessage{"{0}: the text to repair occurs {1} times instead of {2}: {3}"};
constexpr const char* kSupportedMessage{"{0}: '{1}' does not say that it has no contract"};
constexpr const char* kArchitectureMessage{
    "no contracts for the architecture of this command; it needs -mcpu=tt-wh-tensix "
    "or -mcpu=tt-bh-tensix"};
constexpr llvm::StringLiteral kComputeApi{"api/compute"};
constexpr llvm::StringLiteral kSanitizerHeader{"sanitizer/api.h"};
constexpr llvm::StringLiteral kAssertHeader{"llk_assert.h"};
constexpr llvm::StringLiteral kUnpackApiHeader{"llk_unpack_common_api.h"};
constexpr llvm::StringLiteral kRegisterHeader{"cfg_defines.h"};
constexpr llvm::StringLiteral kInitSuffix{"_init"};
constexpr llvm::StringLiteral kIncludeHooks{"#pragma once\n#include \"sanitizer/api.h\""};
constexpr llvm::StringLiteral kPragmaOnce{"#pragma once\n"};
constexpr llvm::StringLiteral kUnsupportedHook{"SAN_HOOK(unsupported());"};

std::string NumberNextLine(const std::size_t number) { return "\n#line " + std::to_string(number); }

bool ContainsDirective(const StringRef text) { return text.starts_with("#") || text.contains("\n#"); }

std::string WithLineBreaks(const StringRef text, const std::size_t count) {
    std::string result;
    result.reserve(text.size() + count);
    std::size_t kept{0};
    for (const char character : text) {
        const bool is_break{character == '\n'};
        result += is_break && kept == count ? ' ' : character;
        kept += is_break && kept < count ? 1 : 0;
    }
    result.append(count - kept, '\n');
    return result;
}

bool IsIdentifier(const char character) { return llvm::isAlnum(character) || character == '_'; }

bool ContainsWord(const StringRef text, const StringRef word) {
    for (auto position{text.find(word)}; position != StringRef::npos; position = text.find(word, position + 1)) {
        const auto end{position + word.size()};
        if ((position == 0 || !IsIdentifier(text[position - 1])) && (end == text.size() || !IsIdentifier(text[end]))) {
            return true;
        }
    }
    return false;
}

std::vector<StringRef> Identifiers(const StringRef text) {
    std::vector<StringRef> result;
    for (std::size_t i{0}; i < text.size();) {
        if (!IsIdentifier(text[i])) {
            ++i;
            continue;
        }
        const auto start{i};
        while (i < text.size() && IsIdentifier(text[i])) {
            ++i;
        }
        if (!llvm::isDigit(text[start])) {
            result.push_back(text.slice(start, i));
        }
    }
    return result;
}

std::size_t FindClosing(const StringRef text, const std::size_t open) {
    const char opening{text[open]};
    const char closing{opening == '(' ? ')' : '}'};
    int depth{0};
    for (std::size_t i{open}; i < text.size(); ++i) {
        depth += text[i] == opening ? 1 : 0;
        depth -= text[i] == closing ? 1 : 0;
        if (depth == 0) {
            return i;
        }
    }
    return text.size();
}

struct Definition {
    StringRef name;
    bool returns_number;
    StringRef specifiers;
    StringRef parameters;
    std::size_t body;
};

std::vector<Definition> FindDefinitions(const StringRef text) {
    constexpr llvm::StringLiteral kVoid{"void "};
    constexpr llvm::StringLiteral kNumber{"uint32_t "};
    std::vector<Definition> result;
    for (std::size_t position{0}; position < text.size(); ++position) {
        const auto rest{text.substr(position)};
        const bool returns_number{rest.starts_with(kNumber)};
        if (!returns_number && !rest.starts_with(kVoid)) {
            continue;
        }
        const auto start_of_name{position + (returns_number ? kNumber : kVoid).size()};
        const auto name{text.substr(start_of_name).take_while(IsIdentifier)};
        const auto open{start_of_name + name.size()};
        if (name.empty() || open >= text.size() || text[open] != '(') {
            continue;
        }
        const auto before{text.take_front(position)};
        const auto close{FindClosing(text, open)};
        const auto body{text.find_first_not_of(" \t\r\n", close + 1)};
        if (body != StringRef::npos && text[body] == '{') {
            const auto start{before.find_last_of(";{}")};
            result.push_back(
                {name,
                 returns_number,
                 before.substr(start == StringRef::npos ? 0 : start + 1),
                 text.slice(open + 1, close),
                 body + 1});
        }
    }
    return result;
}

std::set<std::string> TemplateValues(const Definition& definition) {
    const auto start{definition.specifiers.rfind("template")};
    std::set<std::string> result;
    if (start == StringRef::npos) {
        return result;
    }
    const auto list{definition.specifiers.substr(start).split('<').second.rsplit('>').first};
    llvm::SmallVector<StringRef> parameters;
    list.split(parameters, ',');
    for (const auto parameter : parameters) {
        const auto declaration{parameter.split('=').first};
        const auto names{Identifiers(declaration)};
        const bool is_value{
            names.size() > 1 && names.front() != "typename" && names.front() != "class" &&
            !declaration.contains("...")};
        if (is_value) {
            result.insert(names.back().str());
        }
    }
    return result;
}

bool IsInline(const Definition& definition) {
    return ContainsWord(definition.specifiers, "inline") || ContainsWord(definition.specifiers, "ALWI");
}

std::optional<StringRef> FindUnboundName(const StringRef hook, const Definition& definition) {
    const auto parameters{Identifiers(definition.parameters)};
    const auto values{TemplateValues(definition)};
    for (const auto name : Identifiers(hook)) {
        const auto start{static_cast<std::size_t>(name.begin() - hook.begin())};
        const auto rest{hook.substr(start + name.size()).ltrim()};
        const auto before{hook.take_front(start)};
        const bool is_global{
            before.ends_with("::") || before.ends_with(").") || rest.starts_with("(") || rest.starts_with("<") ||
            rest.starts_with("::") || rest.starts_with("[")};
        const bool is_variable{llvm::isLower(name.front()) && !is_global && name != "true" && name != "false"};
        if (is_variable && !llvm::is_contained(parameters, name) && !values.contains(name.str())) {
            return name;
        }
    }
    return std::nullopt;
}

struct Insertion {
    std::size_t position;
    std::string text;
};

class HeaderSet {
    const CompileCommand& command_;
    llvm::vfs::FileSystem& file_system_;
    std::vector<std::string> directories_;
    std::map<std::string, std::string> texts_;
    std::set<std::string> changed_;
    std::set<std::string> hooked_;

    static std::string Join(const StringRef directory, const StringRef file) {
        llvm::SmallString<256> path{directory};
        llvm::sys::path::append(path, file);
        llvm::sys::path::remove_dots(path, true);
        return std::string{path};
    }

public:
    HeaderSet(const CompileCommand& command, llvm::vfs::FileSystem& file_system) :
        command_(command), file_system_(file_system) {
        for (std::size_t i{0}; i < command.arguments.size(); ++i) {
            StringRef argument{command.arguments[i]};
            if (!argument.consume_front("-I")) {
                continue;
            }
            if (argument.empty() && i + 1 < command.arguments.size()) {
                argument = command.arguments[++i];
            }
            directories_.push_back(
                llvm::sys::path::is_absolute(argument) ? argument.str() : Join(command_.directory, argument));
        }
    }

    [[nodiscard]] llvm::Expected<std::string> Locate(const StringRef name) const {
        for (const auto& directory : directories_) {
            auto path{Join(directory, name)};
            if (file_system_.exists(path)) {
                return path;
            }
        }
        return MakeError(kHeaderMessage, name);
    }

    [[nodiscard]] llvm::Expected<std::vector<std::string>> ListHeaders(const StringRef root) const {
        std::vector<std::string> result;
        std::error_code error;
        for (llvm::vfs::recursive_directory_iterator entry{file_system_, root, error}, end; entry != end && !error;
             entry.increment(error)) {
            if (entry->path().ends_with(".h")) {
                result.push_back(entry->path().str());
            }
        }
        if (error) {
            return llvm::createFileError(root, error);
        }
        llvm::sort(result);
        return result;
    }

    [[nodiscard]] llvm::Expected<StringRef> Read(const std::string& path) {
        if (const auto known{texts_.find(path)}; known != texts_.end()) {
            return StringRef{known->second};
        }
        auto buffer{file_system_.getBufferForFile(path)};
        if (!buffer) {
            return llvm::createFileError(path, buffer.getError());
        }
        return StringRef{texts_.emplace(path, (*buffer)->getBuffer().str()).first->second};
    }

    void Replace(const std::string& path, std::string text) {
        texts_[path] = std::move(text);
        changed_.insert(path);
    }

    void Insert(const std::string& path, std::vector<Insertion> insertions) {
        if (insertions.empty()) {
            return;
        }
        llvm::sort(
            insertions, [](const Insertion& left, const Insertion& right) { return left.position < right.position; });
        const StringRef text{texts_[path]};
        std::string result;
        std::size_t start{0};
        for (const auto& [position, inserted] : insertions) {
            result += text.slice(start, position);
            result += WithLineBreaks(inserted, 0);
            start = position;
        }
        result += text.substr(start);
        Replace(path, std::move(result));
        hooked_.insert(path);
    }

    [[nodiscard]] std::vector<FileOverlay> TakeChanged() {
        std::vector<FileOverlay> result;
        result.reserve(changed_.size());
        for (const auto& path : changed_) {
            auto text{std::move(texts_[path])};
            const auto pragma{text.find(kPragmaOnce)};
            const bool includes_hooks{StringRef{text}.contains("\"sanitizer/api.h\"")};
            if (hooked_.contains(path) && !includes_hooks && pragma != std::string::npos) {
                const auto line{static_cast<std::size_t>(std::count(text.begin(), text.begin() + pragma, '\n')) + 1};
                text.replace(pragma, kPragmaOnce.size(), kIncludeHooks.str() + NumberNextLine(line + 1) + "\n");
            }
            result.push_back({path, std::move(text)});
        }
        return result;
    }
};

std::string SpecializeInitDependency(const InitDependency& entry) {
    std::string result;
    for (const auto& operation : entry.operations) {
        const auto type{"llk::san::" + operation};
        const auto part{entry.part.empty() ? "void" : type + "::" + entry.part};
        for (const auto& field : entry.fields) {
            const auto [unit, name]{StringRef{field}.split("::")};
            result += "\ntemplate <>\nstruct ttkl::marker::InitDependency<" + type +
                      ", llk::san::Operand<llk::san::Exu::" + unit.str() + ">::" + name.str() +
                      "> {\n    using Part = " + part + ";\n};\n";
        }
    }
    return result;
}

class Attacher {
    HeaderSet headers_;
    const ContractLibrary& library_;
    Architecture architecture_;
    std::vector<std::string> operations_;

    [[nodiscard]] llvm::Error Repair(const HeaderRepair& repair) {
        auto path{headers_.Locate(repair.header)};
        if (!path) {
            return path.takeError();
        }
        auto text{headers_.Read(*path)};
        if (!text) {
            return text.takeError();
        }
        const auto found{text->count(repair.published)};
        if (found == 0 || (repair.count && *repair.count != found)) {
            const auto expected{repair.count ? std::to_string(*repair.count) : std::string{"at least 1"}};
            return MakeError(kRepairMessage, repair.header, found, expected, repair.published);
        }
        const bool needs_own_lines{ContainsDirective(repair.repaired)};
        const auto breaks{StringRef{repair.published}.count('\n')};
        const auto repaired{needs_own_lines ? repair.repaired : WithLineBreaks(repair.repaired, breaks)};
        std::string result;
        StringRef rest{*text};
        std::size_t line{1};
        for (auto position{rest.find(repair.published)}; position != StringRef::npos;
             position = rest.find(repair.published)) {
            line += rest.take_front(position).count('\n') + breaks;
            result += rest.take_front(position);
            result += repaired;
            result += needs_own_lines ? NumberNextLine(line + 1) : "";
            rest = rest.substr(position + repair.published.size());
        }
        result += rest;
        headers_.Replace(*path, std::move(result));
        return llvm::Error::success();
    }

    [[nodiscard]] llvm::Error Annotate(const HookStatement& statement) {
        auto path{headers_.Locate(statement.header)};
        if (!path) {
            return path.takeError();
        }
        auto text{headers_.Read(*path)};
        if (!text) {
            return text.takeError();
        }
        std::vector<Insertion> insertions;
        std::vector<std::size_t> replaced;
        for (const auto& definition : FindDefinitions(*text)) {
            if (definition.name != statement.function || !IsInline(definition)) {
                continue;
            }
            if (statement.replaces_unsupported) {
                const auto hook{text->find(kUnsupportedHook, definition.body)};
                if (hook == StringRef::npos || hook > FindClosing(*text, definition.body - 1)) {
                    return MakeError(kSupportedMessage, statement.header, statement.function);
                }
                replaced.push_back(hook);
            }
            std::string hooks;
            for (const auto& hook : statement.hooks) {
                if (const auto name{FindUnboundName(hook, definition)}) {
                    return MakeError(kParameterMessage, statement.header, statement.function, *name);
                }
                hooks += " SAN_HOOK(" + hook + ");";
            }
            insertions.push_back({definition.body, std::move(hooks)});
        }
        if (insertions.empty()) {
            return MakeError(kFunctionMessage, statement.header, statement.function);
        }
        if (!replaced.empty()) {
            auto changed{text->str()};
            for (const auto position : replaced) {
                changed.replace(position, kUnsupportedHook.size(), kUnsupportedHook.size(), ' ');
            }
            headers_.Replace(*path, std::move(changed));
        }
        headers_.Insert(*path, std::move(insertions));
        return llvm::Error::success();
    }

    struct Member {
        std::string path;
        std::string name;
        std::set<std::string> parameters;
        std::size_t body;
    };

    [[nodiscard]] llvm::Expected<std::vector<Member>> ReadFunctions(
        const std::vector<std::string>& paths, const StringRef specifier) {
        std::vector<Member> result;
        for (const auto& path : paths) {
            auto text{headers_.Read(path)};
            if (!text) {
                return text.takeError();
            }
            for (const auto& definition : FindDefinitions(*text)) {
                if (ContainsWord(definition.specifiers, specifier)) {
                    result.push_back({path, definition.name.str(), TemplateValues(definition), definition.body});
                }
            }
        }
        return result;
    }

    void AttachScope(
        const StringRef operation,
        const std::vector<const Member*>& members,
        const bool is_compute_api,
        std::map<std::string, std::vector<Insertion>>& insertions) {
        auto shared{members.front()->parameters};
        for (const auto* const member : members) {
            std::erase_if(shared, [&](const auto& name) { return !member->parameters.contains(name); });
        }
        std::string scope{
            (is_compute_api ? " LLK_MATH_OPERATION(" : " LLK_OPERATION(") + std::to_string(operations_.size())};
        for (const auto& parameter : shared) {
            scope += ", static_cast<std::uint32_t>(" + parameter + ")";
        }
        scope += ");";
        operations_.push_back(operation.str());
        for (const auto* const member : members) {
            insertions[member->path].push_back({member->body, scope});
        }
    }

    [[nodiscard]] llvm::Error AttachGroups(
        const StringRef header, const std::vector<std::string>& paths, const bool is_compute_api) {
        auto functions{ReadFunctions(paths, is_compute_api ? "ALWI" : "inline")};
        if (!functions) {
            return functions.takeError();
        }
        std::map<std::string, std::vector<Insertion>> insertions;
        std::set<const Member*> grouped;
        for (const auto& group : library_.operations) {
            if (group.header != header || !AppliesTo(group.architectures, architecture_)) {
                continue;
            }
            std::vector<const Member*> members;
            for (const auto& pattern : group.functions) {
                auto glob{llvm::GlobPattern::create(pattern)};
                if (!glob) {
                    return glob.takeError();
                }
                const auto before{members.size()};
                for (const auto& function : *functions) {
                    if (glob->match(function.name) && grouped.insert(&function).second) {
                        members.push_back(&function);
                    }
                }
                if (members.size() == before && !StringRef{pattern}.contains('*')) {
                    return MakeError(kFunctionMessage, is_compute_api ? kComputeApi : header, pattern);
                }
            }
            if (!members.empty() && !group.delegates) {
                AttachScope(group.name, members, is_compute_api, insertions);
            }
        }
        if (is_compute_api) {
            std::map<std::string, std::vector<const Member*>> pairs;
            for (const auto& function : *functions) {
                if (!grouped.contains(&function)) {
                    StringRef name{function.name};
                    name.consume_back(kInitSuffix);
                    pairs[name.str()].push_back(&function);
                }
            }
            for (const auto& [name, members] : pairs) {
                if (llvm::any_of(members, [&](const auto* member) { return member->name == name; }) &&
                    llvm::any_of(members, [&](const auto* member) { return member->name != name; })) {
                    AttachScope(name, members, is_compute_api, insertions);
                }
            }
        }
        for (auto& [path, scopes] : insertions) {
            headers_.Insert(path, std::move(scopes));
        }
        return llvm::Error::success();
    }

    [[nodiscard]] llvm::Error AttachOperations() {
        std::set<std::string> headers;
        for (const auto& group : library_.operations) {
            headers.insert(group.header);
        }
        headers.erase("");
        for (const auto& header : headers) {
            auto path{headers_.Locate(header)};
            if (!path) {
                return path.takeError();
            }
            if (auto error{AttachGroups(header, {*path}, false)}) {
                return error;
            }
        }
        auto directory{headers_.Locate(kComputeApi)};
        if (!directory) {
            return directory.takeError();
        }
        auto paths{headers_.ListHeaders(*directory)};
        if (!paths) {
            return paths.takeError();
        }
        if (auto error{AttachGroups("", *paths, true)}) {
            return error;
        }
        return DescribeDestination(*paths);
    }

    [[nodiscard]] llvm::Error DescribeDestination(const std::vector<std::string>& paths) {
        std::vector<std::pair<StringRef, std::vector<Definition>>> definitions;
        definitions.reserve(paths.size());
        for (const auto& path : paths) {
            auto text{headers_.Read(path)};
            if (!text) {
                return text.takeError();
            }
            definitions.emplace_back(path, FindDefinitions(*text));
        }
        std::map<std::string, std::vector<Insertion>> insertions;
        std::set<std::pair<StringRef, std::size_t>> described;
        for (const auto& effect : library_.dest_effects) {
            for (const auto& pattern : effect.functions) {
                auto glob{llvm::GlobPattern::create(pattern)};
                if (!glob) {
                    return glob.takeError();
                }
                bool is_found{false};
                for (const auto& [path, functions] : definitions) {
                    for (const auto& definition : functions) {
                        if (!glob->match(definition.name) || !IsInline(definition)) {
                            continue;
                        }
                        is_found = true;
                        if (!described.emplace(path, definition.body).second) {
                            continue;
                        }
                        if (const auto name{FindUnboundName(effect.hook, definition)}) {
                            return MakeError(kParameterMessage, path, definition.name, *name);
                        }
                        const auto hook{effect.hook.empty() ? "" : " PACK(SAN_HOOK(" + effect.hook + "));"};
                        insertions[path.str()].push_back({definition.body, " LLK_DESCRIBED_MATH();" + hook});
                    }
                }
                if (!is_found) {
                    return MakeError(kFunctionMessage, kComputeApi, pattern);
                }
            }
        }
        for (auto& [path, hooks] : insertions) {
            headers_.Insert(path, std::move(hooks));
        }
        return llvm::Error::success();
    }

    [[nodiscard]] llvm::Error ReplaceHeader(const StringRef header, const StringRef contents) {
        auto path{headers_.Locate(header)};
        if (!path) {
            return path.takeError();
        }
        headers_.Replace(*path, contents.str());
        return llvm::Error::success();
    }

    [[nodiscard]] llvm::Error MarkUnstatedBufferUses() {
        constexpr std::array<llvm::StringLiteral, 3> kBufferAddresses{
            "fifo_rd_ptr", "fifo_wr_ptr", "get_output_tile_address"};
        auto anchor{headers_.Locate(kUnpackApiHeader)};
        if (!anchor) {
            return anchor.takeError();
        }
        auto paths{headers_.ListHeaders(llvm::sys::path::parent_path(*anchor))};
        if (!paths) {
            return paths.takeError();
        }
        for (const auto& path : *paths) {
            auto text{headers_.Read(path)};
            if (!text) {
                return text.takeError();
            }
            std::vector<Insertion> insertions;
            for (const auto& definition : FindDefinitions(*text)) {
                const auto body{text->slice(definition.body, FindClosing(*text, definition.body - 1))};
                const bool addresses_buffer{
                    llvm::any_of(kBufferAddresses, [&](const StringRef name) { return body.contains(name); })};
                if (addresses_buffer && !definition.returns_number && !body.contains("SAN_HOOK(window_")) {
                    insertions.push_back({definition.body, " SAN_HOOK(window_unstated());"});
                }
            }
            headers_.Insert(path, std::move(insertions));
        }
        return llvm::Error::success();
    }

public:
    Attacher(
        const CompileCommand& command,
        const ContractLibrary& library,
        llvm::vfs::FileSystem& file_system,
        const Architecture architecture) :
        headers_(command, file_system), library_(library), architecture_(architecture) {}

    [[nodiscard]] llvm::Error Run() {
        for (const auto& repair : library_.repairs) {
            if (AppliesTo(repair.architectures, architecture_)) {
                if (auto error{Repair(repair)}) {
                    return error;
                }
            }
        }
        for (const auto& statement : library_.statements) {
            if (AppliesTo(statement.architectures, architecture_)) {
                if (auto error{Annotate(statement)}) {
                    return error;
                }
            }
        }
        if (auto error{MarkUnstatedBufferUses()}) {
            return error;
        }
        if (auto error{AttachOperations()}) {
            return error;
        }
        auto hooks{kSanitizerApiHeader.str()};
        for (const auto& declaration : library_.declarations) {
            hooks += "\nnamespace llk::san {\n" + declaration + "\n}\n";
        }
        for (const auto& entry : library_.init_dependencies) {
            if (AppliesTo(entry.architectures, architecture_)) {
                hooks += SpecializeInitDependency(entry);
            }
        }
        for (const auto& entry : library_.restored_at_startup) {
            if (AppliesTo(entry.architectures, architecture_)) {
                for (const auto& operation : entry.operations) {
                    hooks += "\ntemplate <>\ninline constexpr bool ttkl::marker::kMayStayOpen<llk::san::" + operation +
                             ">{true};\n";
                }
            }
        }
        if (auto error{ReplaceHeader(kSanitizerHeader, hooks)}) {
            return error;
        }
        return ReplaceHeader(kAssertHeader, kLlkAssertHeader);
    }

    [[nodiscard]] llvm::Expected<RegisterMap> ResolveRegisters() {
        auto path{headers_.Locate(kRegisterHeader)};
        if (!path) {
            return path.takeError();
        }
        auto text{headers_.Read(*path)};
        if (!text) {
            return text.takeError();
        }
        auto registers{RegisterMap::Resolve(library_, architecture_, *text)};
        if (!registers) {
            return registers.takeError();
        }
        for (std::uint32_t number{0}; number < operations_.size(); ++number) {
            if (llvm::any_of(library_.stale_data_reads, [&](const StaleDataReads& entry) {
                    return entry.operation == operations_[number] && AppliesTo(entry.architectures, architecture_);
                })) {
                registers->ignores_stale_data.insert(number);
            }
        }
        return registers;
    }

    [[nodiscard]] std::vector<FileOverlay> TakeOverlays() { return headers_.TakeChanged(); }
    [[nodiscard]] std::vector<std::string> TakeOperations() { return std::move(operations_); }
};

}  // namespace

HookAttachment::HookAttachment(
    std::vector<FileOverlay> overlays, std::vector<std::string> operations, RegisterMap registers) :
    overlays_(std::move(overlays)), operations_(std::move(operations)), registers_(std::move(registers)) {}

llvm::Expected<HookAttachment> HookAttachment::Attach(
    const CompileCommand& command, const ContractLibrary& library, llvm::vfs::FileSystem& file_system) {
    auto architecture{ArchitectureOf(command)};
    if (!architecture) {
        return architecture.takeError();
    }
    Attacher attacher{command, library, file_system, *architecture};
    if (auto error{attacher.Run()}) {
        return std::move(error);
    }
    auto registers{attacher.ResolveRegisters()};
    if (!registers) {
        return registers.takeError();
    }
    return HookAttachment{attacher.TakeOverlays(), attacher.TakeOperations(), std::move(*registers)};
}

llvm::Expected<Architecture> ArchitectureOf(const CompileCommand& command) {
    if (llvm::is_contained(command.arguments, "-mcpu=tt-wh-tensix")) {
        return Architecture::kWormhole;
    }
    if (llvm::is_contained(command.arguments, "-mcpu=tt-bh-tensix")) {
        return Architecture::kBlackhole;
    }
    return MakeError(kArchitectureMessage);
}

}  // namespace tt::lint::contract
