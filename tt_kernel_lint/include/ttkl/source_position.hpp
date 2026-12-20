#pragma once

#include <compare>
#include <cstdint>
#include <string>

namespace tt::lint {

/** Presumed source file, 1-based line, and 1-based column of a location. */
struct SourcePosition {
    std::string file;
    std::uint32_t line{0};
    std::uint32_t column{0};

    [[nodiscard]] bool empty() const noexcept { return file.empty(); }

    /** Formats as "file:line:column" (omitting :column or :line:column when zero), or "<invalid>" if empty. */
    [[nodiscard]] std::string Format() const {
        if (file.empty()) {
            return "<invalid>";
        }
        if (line == 0) {
            return file;
        }
        if (column == 0) {
            return file + ":" + std::to_string(line);
        }
        return file + ":" + std::to_string(line) + ":" + std::to_string(column);
    }

    [[nodiscard]] auto operator<=>(const SourcePosition&) const = default;
};

}  // namespace tt::lint
