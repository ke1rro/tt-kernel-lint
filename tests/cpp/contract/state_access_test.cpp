#include <algorithm>
#include <string>

#include "gtest/gtest.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/SourceMgr.h"

#include "ttkl/contract/state_access.hpp"

namespace tt::lint::contract {
namespace {

template <class F>
bool Inspect(const std::string& body, const F& inspect) {
    const std::string declarations{R"(
        @__instrn_buffer = external global [0 x i32]
        @cb_interface = external global i32
        declare void @llvm.assume(i1)
    )"};
    llvm::LLVMContext context;
    llvm::SMDiagnostic problem;
    const auto module{llvm::parseAssemblyString(
        declarations + "define void @thread() {\nentry:\n" + body + "\n}\n", problem, context)};
    EXPECT_NE(module, nullptr) << problem.getMessage().str();
    if (module == nullptr) {
        return true;
    }
    return inspect(CollectAccesses(*module->getFunction("thread"), Architecture::kBlackhole));
}

bool HasUnresolvedAccess(const std::string& body) {
    return Inspect(body, [](const ThreadAccesses& result) {
        return std::ranges::any_of(
            result.accesses, [](const StateAccess& access) { return access.effect.space == StateSpace::kUnresolved; });
    });
}

bool HasUntracedStore(const std::string& pointer) {
    const std::string values{R"(
        %index = load volatile i32, ptr @cb_interface
        %choice = icmp eq i32 %index, 0
        %unknown = inttoptr i32 %index to ptr
    )"};
    return Inspect(
        values + "%pointer = " + pointer + "\nstore volatile i32 1, ptr %pointer\nret void",
        [](const ThreadAccesses& result) { return !result.untraced_stores.empty(); });
}

TEST(StateAccessTest, LoopBoundsLimitAnInstructionWord) {
    EXPECT_FALSE(HasUnresolvedAccess(R"(
        br label %loop
    loop:
        %face = phi i32 [ 0, %entry ], [ %next, %loop ]
        %word = or disjoint i32 %face, 269402112
        store volatile i32 %word, ptr @__instrn_buffer
        %next = add nuw nsw i32 %face, 1
        %done = icmp eq i32 %next, 4
        br i1 %done, label %end, label %loop
    end:
        ret void
    )"));
}

TEST(StateAccessTest, OverlappingUnionKeepsTheOpcode) {
    EXPECT_FALSE(HasUnresolvedAccess(R"(
        br label %loop
    loop:
        %face = phi i32 [ 0, %entry ], [ %next, %loop ]
        %offset = shl nuw nsw i32 %face, 2
        %word = or i32 %offset, 269402116
        store volatile i32 %word, ptr @__instrn_buffer
        %next = add nuw nsw i32 %face, 1
        %done = icmp eq i32 %next, 4
        br i1 %done, label %end, label %loop
    end:
        ret void
    )"));
}

TEST(StateAccessTest, OneUnknownTargetLeavesAStoreUntraced) {
    EXPECT_TRUE(HasUntracedStore("select i1 %choice, ptr @cb_interface, ptr %unknown"));
    EXPECT_TRUE(HasUntracedStore("select i1 %choice, ptr %unknown, ptr inttoptr (i32 4096 to ptr)"));
    EXPECT_TRUE(HasUntracedStore("select i1 %choice, ptr @__instrn_buffer, ptr %unknown"));
    EXPECT_FALSE(HasUntracedStore("select i1 %choice, ptr @cb_interface, ptr inttoptr (i32 4096 to ptr)"));
}

TEST(StateAccessTest, AssertedBoundsLimitAnInstructionWord) {
    const std::string index{"%index = load i32, ptr @cb_interface\n"};
    const std::string bound{"%fits = icmp ult i32 %index, 8\ncall void @llvm.assume(i1 %fits)\n"};
    const std::string issue{R"(
        %word = add i32 %index, 269402112
        store volatile i32 %word, ptr @__instrn_buffer
        ret void
    )"};
    EXPECT_FALSE(HasUnresolvedAccess(index + bound + issue));
    EXPECT_TRUE(HasUnresolvedAccess(index + issue));
}

}  // namespace
}  // namespace tt::lint::contract
