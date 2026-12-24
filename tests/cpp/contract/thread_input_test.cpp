#include <memory>
#include <set>

#include "gtest/gtest.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/InstrTypes.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/SourceMgr.h"

#include "ttkl/contract/thread_input.hpp"

namespace tt::lint::contract {
namespace {

using Inputs = std::set<ThreadInput>;

class ThreadInputTest : public testing::Test {
    llvm::LLVMContext context_;
    std::unique_ptr<llvm::Module> module_;

protected:
    ValueOrigin OriginOfCondition(const std::string& body) {
        const std::string declarations{R"(
            @cb_interface = external global [32 x i32]
            @rta_l1_base = external global ptr
            @other_state = external global i32
            declare void @use(i1)
        )"};
        llvm::SMDiagnostic problem;
        module_ = llvm::parseAssemblyString(
            declarations + "define void @thread() {\n" + body + "\ncall void @use(i1 %condition)\nret void\n}\n",
            problem,
            context_);
        EXPECT_NE(module_, nullptr) << problem.getMessage().str();
        for (const auto& instruction : llvm::instructions(module_->getFunction("thread"))) {
            if (const auto* const call{llvm::dyn_cast<llvm::CallBase>(&instruction)};
                call != nullptr && call->getCalledFunction() == module_->getFunction("use")) {
                return OriginTracer{*module_->getFunction("thread")}.Trace(*call->getArgOperand(0));
            }
        }
        return {};
    }
};

TEST_F(ThreadInputTest, FollowsArgumentsThroughTheirBasePointer) {
    const auto origin{OriginOfCondition(R"(
        %base = load ptr, ptr @rta_l1_base
        %place = getelementptr i32, ptr %base, i32 3
        %argument = load i32, ptr %place
        %pointer = load i32, ptr @cb_interface
        %condition = icmp ult i32 %argument, %pointer
    )")};
    EXPECT_EQ(origin.inputs, (Inputs{ThreadInput::kCircularBuffer, ThreadInput::kRuntimeArgument}));
    EXPECT_FALSE(origin.is_partial);
}

TEST_F(ThreadInputTest, FollowsLocalMemoryAndHardwareReads) {
    const auto origin{OriginOfCondition(R"(
        %index = load i32, ptr @other_state
        %address = inttoptr i32 %index to ptr
        %copy = alloca i32
        %register = load volatile i32, ptr %address
        store i32 %register, ptr %copy
        %value = load i32, ptr %copy
        %condition = icmp eq i32 %value, 1
    )")};
    EXPECT_EQ(origin.inputs, Inputs{ThreadInput::kHardware});
    EXPECT_FALSE(origin.is_partial);
}

TEST_F(ThreadInputTest, FollowsTheBranchThatSelectsAValue) {
    const auto origin{OriginOfCondition(R"(
        %pointer = load i32, ptr @cb_interface
        %choice = icmp eq i32 %pointer, 0
        br i1 %choice, label %left, label %right
    left:
        br label %end
    right:
        br label %end
    end:
        %condition = phi i1 [ true, %left ], [ false, %right ]
    )")};
    EXPECT_EQ(origin.inputs, Inputs{ThreadInput::kCircularBuffer});
}

TEST_F(ThreadInputTest, ReportsMemoryThatIsNoKnownInput) {
    const auto origin{OriginOfCondition(R"(
        %pointer = load i32, ptr @cb_interface
        %state = load i32, ptr @other_state
        %condition = icmp ult i32 %pointer, %state
    )")};
    EXPECT_TRUE(origin.is_partial);
}

}  // namespace
}  // namespace tt::lint::contract
