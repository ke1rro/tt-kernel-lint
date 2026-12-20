#include "ttkl/check/check_registry.hpp"
#include "ttkl/check/dataflow_check.hpp"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "llvm/Support/Error.h"

#include "error_util.hpp"

namespace tt::lint {
namespace {

[[nodiscard]] constexpr bool IsAsciiSpace(char ch) noexcept {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f';
}

[[nodiscard]] constexpr bool IsValidNameChar(char ch) noexcept {
    return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-';
}

[[nodiscard]] constexpr bool IsValidGlobChar(char ch) noexcept { return IsValidNameChar(ch) || ch == '*'; }

[[nodiscard]] std::string_view TrimAscii(std::string_view text) noexcept {
    while (!text.empty() && IsAsciiSpace(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && IsAsciiSpace(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

[[nodiscard]] bool MatchWildcard(std::string_view pattern, std::string_view text) noexcept {
    std::size_t p{0};
    std::size_t t{0};
    std::optional<std::size_t> star_p;
    std::size_t star_t{0};

    while (t < text.size()) {
        if (p < pattern.size() && pattern[p] == '*') {
            star_p = p++;
            star_t = t;
        } else if (p < pattern.size() && pattern[p] == text[t]) {
            ++p;
            ++t;
        } else if (star_p.has_value()) {
            p = *star_p + 1;
            t = ++star_t;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') {
        ++p;
    }
    return p == pattern.size();
}

[[nodiscard]] bool IsValidCheckName(std::string_view name) noexcept {
    if (name.empty() || name.front() == '-' || name.back() == '-') {
        return false;
    }
    return std::all_of(name.begin(), name.end(), IsValidNameChar);
}

}  // namespace

llvm::Expected<GlobList> GlobList::Parse(std::string_view globs) {
    GlobList list;
    std::size_t start{0};
    while (start <= globs.size()) {
        const std::size_t comma{globs.find(',', start)};
        const std::size_t end{comma == std::string_view::npos ? globs.size() : comma};
        std::string_view token{TrimAscii(globs.substr(start, end - start))};

        if (!token.empty()) {
            bool is_positive{true};
            if (token.front() == '-') {
                is_positive = false;
                token.remove_prefix(1);
            }
            if (token.empty()) {
                return MakeError("empty negation pattern '-' in check glob '{0}'", globs);
            }
            for (const char ch : token) {
                if (!IsValidGlobChar(ch)) {
                    return MakeError(
                        "invalid character '{0}' in check glob pattern '{1}' (allowed: a-z, 0-9, '-', '*')", ch, token);
                }
            }
            list.entries_.push_back(Entry{std::string{token}, is_positive});
        }

        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
    return list;
}

bool GlobList::Contains(std::string_view name) const noexcept {
    bool matched{false};
    for (const Entry& entry : entries_) {
        if (entry.is_positive != matched && MatchWildcard(entry.pattern, name)) {
            matched = entry.is_positive;
        }
    }
    return matched;
}

CheckRegistry CheckRegistry::CreateDefault() {
    CheckRegistry registry;
    llvm::cantFail(registry.Register(std::make_unique<DataflowCheck>()));
    return registry;
}

llvm::Error CheckRegistry::Register(std::unique_ptr<LintCheck> check) {
    if (!check) {
        return MakeError("cannot register a null LintCheck provider");
    }
    const std::span<const CheckInfo> declared{check->Checks()};
    if (declared.empty()) {
        return MakeError("cannot register a LintCheck provider with no declared checks");
    }

    const std::vector<CheckInfo> existing{AllChecks()};
    for (std::size_t index{0}; index < declared.size(); ++index) {
        const std::string_view name{declared[index].name};
        if (!IsValidCheckName(name)) {
            return MakeError("invalid check name '{0}'", name);
        }
        for (std::size_t previous{0}; previous < index; ++previous) {
            if (declared[previous].name == name) {
                return MakeError("duplicate check name '{0}' within provider", name);
            }
        }
        const bool already_registered{
            std::any_of(existing.begin(), existing.end(), [name](const CheckInfo& info) { return info.name == name; })};
        if (already_registered) {
            return MakeError("check '{0}' is already registered", name);
        }
    }

    providers_.push_back(std::move(check));
    return llvm::Error::success();
}

std::vector<CheckInfo> CheckRegistry::AllChecks() const {
    std::vector<CheckInfo> result;
    for (const std::unique_ptr<LintCheck>& provider : providers_) {
        const std::span<const CheckInfo> checks{provider->Checks()};
        result.insert(result.end(), checks.begin(), checks.end());
    }
    std::sort(result.begin(), result.end(), [](const CheckInfo& left, const CheckInfo& right) {
        return left.name < right.name;
    });
    return result;
}

std::vector<CheckInfo> CheckRegistry::EnabledChecks(const GlobList& checks) const {
    std::vector<CheckInfo> result;
    for (const CheckInfo& info : AllChecks()) {
        if (checks.Contains(info.name)) {
            result.push_back(info);
        }
    }
    return result;
}

std::vector<const LintCheck*> CheckRegistry::EnabledProviders(const GlobList& checks) const {
    std::vector<const LintCheck*> result;
    for (const std::unique_ptr<LintCheck>& provider : providers_) {
        const std::span<const CheckInfo> declared{provider->Checks()};
        const bool any_enabled{std::any_of(
            declared.begin(), declared.end(), [&checks](const CheckInfo& info) { return checks.Contains(info.name); })};
        if (any_enabled) {
            result.push_back(provider.get());
        }
    }
    return result;
}

}  // namespace tt::lint
