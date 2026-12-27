#include <cstddef>
#include <string>

#include "gtest/gtest.h"
#include "llvm/ADT/IntrusiveRefCntPtr.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/VirtualFileSystem.h"

#include "ttkl/compilation_ctx.hpp"
#include "ttkl/contract/contract_library.hpp"
#include "ttkl/contract/hook_attachment.hpp"

namespace tt::lint::contract {
namespace {

constexpr llvm::StringLiteral kUnitHeader{R"(#pragma once
#include "first.h"
inline void llk_configure(int value) {
    before(value);
    after(value);
}
inline void llk_finish() { SAN_HOOK(init<Unit>(
    one,
    two)); }
inline void llk_last() {}
)"};

constexpr llvm::StringLiteral kContracts{R"yaml(
statements:
  - header: unit.h
    function: llk_configure
    hooks: ["reconfigure(value)", "execute(value)"]
repairs:
  - header: unit.h
    reason: more lines
    published: "before(value);"
    repaired: "before(value);\nmore(value);"
  - header: unit.h
    reason: fewer lines
    published: "one,\n    two"
    repaired: "both"
  - header: unit.h
    reason: a directive needs a line of its own
    published: "#include \"first.h\""
    repaired: "#include \"first.h\"\n#include \"second.h\""
)yaml"};

std::size_t ReportedLine(llvm::StringRef text, const llvm::StringRef wanted) {
    std::size_t number{1};
    while (!text.empty()) {
        auto [line, rest]{text.split('\n')};
        if (line.contains(wanted)) {
            return number;
        }
        ++number;
        if (line.consume_front("#line ")) {
            EXPECT_FALSE(line.getAsInteger(10, number));
        }
        text = rest;
    }
    return 0;
}

TEST(HookAttachmentTest, KeepsTheLineNumbersOfTheHeaders) {
    const auto files{llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>()};
    for (const llvm::StringRef name :
         {"sanitizer/api.h", "llk_assert.h", "llk_unpack_common_api.h", "cfg_defines.h", "api/compute/common.h"}) {
        files->addFile("/llk/" + name, 0, llvm::MemoryBuffer::getMemBuffer("#pragma once\n"));
    }
    files->addFile("/llk/unit.h", 0, llvm::MemoryBuffer::getMemBuffer(kUnitHeader));
    const CompileCommand command{"/", "/kernel.cpp", {"-mcpu=tt-wh-tensix", "-I/llk"}};
    auto library{ContractLibrary::Parse("contracts.yaml", kContracts)};
    ASSERT_TRUE(static_cast<bool>(library)) << llvm::toString(library.takeError());
    auto attachment{HookAttachment::Attach(command, *library, *files)};
    ASSERT_TRUE(static_cast<bool>(attachment)) << llvm::toString(attachment.takeError());

    std::string attached;
    for (const auto& overlay : attachment->overlays()) {
        attached = overlay.path == "/llk/unit.h" ? overlay.contents : attached;
    }
    for (const llvm::StringRef added : {"sanitizer/api.h", "second.h", "more(value)", "both", "execute(value)"}) {
        EXPECT_NE(ReportedLine(attached, added), 0U) << added.str();
    }
    for (const llvm::StringRef kept : {"first.h", "llk_configure", "before", "after", "llk_finish", "llk_last"}) {
        EXPECT_EQ(ReportedLine(attached, kept), ReportedLine(kUnitHeader, kept)) << attached;
    }
}

}  // namespace
}  // namespace tt::lint::contract
