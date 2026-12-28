#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/Error.h"
#include "llvm/Transforms/Utils/Local.h"

#include "soundness_checker.hpp"
#include "soundness_markers.hpp"
#include "soundness_solver_adapter.hpp"

namespace tt::lint::soundness {
namespace {

using Outcomes = std::vector<std::string>;

constexpr llvm::StringLiteral kReturn{"ret void\n"};

std::string Issue(const std::string& word) {
    return R"(call void asm sideeffect ".ttinsn $0", "r"(i32 )" + word + ")\n";
}

std::string Load(const unsigned constant) { return Issue(std::to_string(0x91000001U | (constant << 4U))); }

std::string LoadNumber(const unsigned constant, const unsigned number) {
    constexpr unsigned kLoadFirstRegister{0x71020000};
    constexpr unsigned kCopyFirstRegister{0x91000000};
    return Issue(std::to_string(kLoadFirstRegister | number)) +
           Issue(std::to_string(kCopyFirstRegister | (constant << 4U)));
}

std::string Read(const unsigned constant) { return Issue(std::to_string(0x84009900U | (constant << 16U))); }

std::string Replay(const unsigned first, const unsigned count) {
    return Issue(std::to_string(0x04000000U | (first << 14U) | (count << 4U)));
}

std::string Record(const unsigned first, const std::vector<std::string>& instructions) {
    const auto count{static_cast<unsigned>(instructions.size())};
    return Issue(std::to_string(0x04000001U | (first << 14U) | (count << 4U))) + llvm::join(instructions, "");
}

std::string WriteConfiguration(const unsigned address) { return Issue(std::to_string(0xb2000000U | (address << 16U))); }

std::string ProgramMode(const unsigned mode, const unsigned content) {
    constexpr unsigned kFirstWord{23};
    return Issue(std::to_string(0xb2000000U | ((kFirstWord + mode) << 16U) | content));
}

std::string UseMode(const unsigned mode) {
    constexpr unsigned kFirstUpperMode{4};
    return Issue(std::to_string(0x72900000U | ((mode - kFirstUpperMode) << 14U)));
}

constexpr unsigned kNopWord{0x02000000};

std::string Nop() { return Issue(std::to_string(kNopWord)); }

std::string Template(const std::vector<unsigned>& words) {
    constexpr unsigned kTemplate{0xffb80000};
    std::string result;
    for (std::size_t index{0}; index < words.size(); ++index) {
        result += "store volatile i32 " + std::to_string(words[index]) + ", ptr inttoptr (i32 " +
                  std::to_string(kTemplate + 4 * index) + " to ptr)\n";
    }
    return result;
}

std::string MayIssue(const unsigned word) {
    constexpr unsigned kLastWord{0xffb8001c};
    constexpr unsigned kRunLoops{0x01800000};
    return Template({1, 1, kNopWord, kNopWord, kNopWord, kNopWord, kNopWord, kNopWord, kNopWord}) +
           "%is_set = icmp eq i32 %a, 0\n%word = select i1 %is_set, i32 " + std::to_string(word) + ", i32 " +
           std::to_string(kNopWord) + "\nstore volatile i32 %word, ptr inttoptr (i32 " + std::to_string(kLastWord) +
           " to ptr)\n" + Issue(std::to_string(kRunLoops));
}

std::string MayUseRestingMode() {
    constexpr unsigned kUseMode{0x7290c000};
    constexpr unsigned kRunMasked{0x01000000};
    return Template({0, 0, kNopWord, kUseMode, kNopWord, kNopWord, kNopWord, kNopWord, kNopWord}) +
           Issue(std::to_string(kRunMasked));
}

std::string Operation(const unsigned owner, const std::string& body) {
    const auto suffix{std::to_string(owner) + "()\n"};
    return "call void @OperationEnter." + suffix + body + "call void @OperationLeave." + suffix;
}

std::string Repeat(const unsigned count, const llvm::StringRef statement) {
    std::string result;
    for (unsigned index{0}; index < count; ++index) {
        result += statement;
    }
    return result;
}

class Kernel {
    llvm::LLVMContext context_;
    std::unique_ptr<llvm::Module> module_;
    llvm::Function* function_{nullptr};

    static std::string OutcomeOf(const SiteVerdict& verdict) {
        if (verdict.violating_counter != nullptr) {
            return "violated in the last iteration";
        }
        if (verdict.undecided != 0 || (verdict.violated != 0 && verdict.satisfied + verdict.silenced != 0)) {
            return "undecided";
        }
        if (verdict.violated != 0) {
            return "violated";
        }
        return verdict.satisfied != 0 ? "satisfied" : "silenced";
    }

public:
    explicit Kernel(const llvm::StringRef body) :
        module_(ParseWithShortNames(
            context_,
            ("declare i32 @next_value()\n@vector = external global i32\n"
             "declare void @__builtin_rvtt_sfpmul(ptr sret(i32))\ndeclare void @__builtin_rvtt_sfpload(ptr sret(i32), "
             "i32)\ndefine void @kernel(i32 %a, i32 %b) {\n" +
             body + "}\n")
                .str())),
        function_(module_->getFunction("kernel")) {}

    void FoldConstantBranches() {
        for (auto& block : *function_) {
            llvm::ConstantFoldTerminator(&block);
        }
    }

    [[nodiscard]] Outcomes Verdicts(const llvm::StringRef hook, const SolverSettings& settings = {}) {
        Outcomes result;
        for (const auto& verdict : RunSolver(*function_, settings).sites) {
            const auto* const call{llvm::dyn_cast<llvm::CallInst>(verdict.site)};
            const auto name{call != nullptr ? ShortNameOf(*call) : "Exit"};
            if (name.starts_with(hook)) {
                result.push_back(OutcomeOf(verdict));
            }
        }
        return result;
    }

    [[nodiscard]] Outcomes RegisterUses(const SolverSettings& settings = {}) {
        Outcomes result;
        for (const auto& verdict : RunSolver(*function_, settings).sites) {
            if (verdict.is_register_use) {
                result.push_back(OutcomeOf(verdict));
            }
        }
        return result;
    }

    [[nodiscard]] std::size_t UncoveredWrites() { return RunSolver(*function_, {}).uncovered_writes; }

    [[nodiscard]] Outcomes Contradictions(const SolverSettings& settings = {}) {
        Outcomes result;
        for (const auto& defect : llvm::cantFail(FindDefects(*function_, settings, {}))) {
            result.push_back((Describe(defect.kind) + " " + defect.obligation).str());
        }
        return result;
    }
};

TEST(LastIteration, CoversTheWholeWindow) {
    Kernel kernel{R"(
        call void @WindowOpen.1(i32 0, i32 %a)
        br label %loop
      loop:
        %i = phi i32 [ 0, %0 ], [ %next, %loop ]
        %next = add i32 %i, 1
        call void @WindowCover.1(i32 0, i32 %next)
        %more = icmp ne i32 %next, %a
        br i1 %more, label %loop, label %done
      done:
        ret void
    )"};
    EXPECT_EQ(kernel.Verdicts("WindowCover"), Outcomes{"undecided"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(LastIteration, UsesTheItemAfterTheWindow) {
    Kernel kernel{R"(
        call void @WindowOpen.1(i32 0, i32 %a)
        br label %loop
      loop:
        %i = phi i32 [ 0, %0 ], [ %next, %loop ]
        %next = add i32 %i, 1
        call void @WindowUse.1(i32 0, i32 %next)
        %more = icmp ne i32 %next, %a
        br i1 %more, label %loop, label %done
      done:
        ret void
    )"};
    EXPECT_EQ(kernel.Verdicts("WindowUse"), Outcomes{"violated in the last iteration"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(SilentZones, DoNotHideTheOtherPath) {
    Kernel kernel{R"(
        %first = icmp eq i32 %a, 0
        br i1 %first, label %quiet, label %loud
      quiet:
        call void @SilentPush()
        br label %use
      loud:
        br label %use
      use:
        call void @WindowUse.0(i32 0, i32 0)
        br i1 %first, label %restore, label %done
      restore:
        call void @SilentPop()
        br label %done
      done:
        call void @WindowUse.0(i32 0, i32 1)
        ret void
    )"};
    for (const SolverSettings settings : {SolverSettings{}, SolverSettings{1, true}, SolverSettings{64, false}}) {
        EXPECT_EQ(kernel.Verdicts("WindowUse", settings).front(), "undecided");
        EXPECT_NE(kernel.Verdicts("WindowUse", settings).back(), "silenced");
        EXPECT_EQ(kernel.Contradictions(settings), Outcomes{});
    }
}

TEST(SilentZones, SurviveDeepNesting) {
    constexpr unsigned kWrapsAByte{256};
    constexpr llvm::StringLiteral kUse{"call void @WindowUse.0(i32 0, i32 0)\n"};
    Kernel kernel{
        Repeat(kWrapsAByte, "call void @SilentPush()\n") + kUse.str() +
        Repeat(kWrapsAByte, "call void @SilentPop()\n") + kUse.str() + kReturn.str()};
    EXPECT_EQ(kernel.Verdicts("WindowUse"), (Outcomes{"silenced", "violated"}));
}

TEST(SilentZones, EndTheAnalysisOfAnUnbalancedLoop) {
    Kernel kernel{R"(
        br label %loop
      loop:
        call void @SilentPush()
        %more = load volatile i1, ptr inttoptr (i32 64 to ptr)
        br i1 %more, label %loop, label %done
      done:
        call void @WindowUse.0(i32 0, i32 0)
        ret void
    )"};
    EXPECT_EQ(kernel.Verdicts("WindowUse"), Outcomes{"silenced"});
}

TEST(OpaqueCalls, ReplaceTheirPreviousResult) {
    Kernel kernel{R"(
        br label %loop
      loop:
        %count = phi i32 [ 8, %0 ], [ 1, %loop ]
        %value = call i32 @next_value()
        call void @WindowOpen.1(i32 0, i32 %count)
        %stay = icmp eq i32 %value, 0
        br i1 %stay, label %loop, label %done
      done:
        call void @WindowUse.1(i32 0, i32 4)
        ret void
    )"};
    EXPECT_EQ(kernel.Verdicts("WindowUse"), Outcomes{"undecided"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(LoopValues, ChangeTogether) {
    Kernel kernel{R"(
        call void @WindowSet.1(i32 0, i32 1)
        call void @WindowSet.1(i32 1, i32 1)
        br label %loop
      loop:
        %index = phi i32 [ 0, %0 ], [ 1, %step ]
        %previous = phi i32 [ 0, %0 ], [ %index, %step ]
        %is_second = phi i1 [ false, %0 ], [ true, %step ]
        br i1 %is_second, label %use, label %step
      step:
        call void @WindowSet.1(i32 1, i32 2)
        br label %loop
      use:
        call void @WindowUse.1(i32 0, i32 %previous)
        ret void
    )"};
    EXPECT_EQ(kernel.Verdicts("WindowUse"), Outcomes{"satisfied"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(LoopValues, DifferFromTheirSuccessors) {
    Kernel kernel{R"(
        call void @WindowSet.1(i32 0, i32 1)
        call void @WindowSet.1(i32 1, i32 1)
        br label %loop
      loop:
        %value = phi i32 [ 0, %0 ], [ %next, %first ], [ %next, %second ]
        %previous = phi i32 [ 0, %0 ], [ %value, %first ], [ %value, %second ]
        %round = phi i32 [ 0, %0 ], [ 1, %first ], [ 2, %second ]
        %next = load volatile i32, ptr inttoptr (i32 64 to ptr)
        switch i32 %round, label %compare [ i32 0, label %first
                                            i32 1, label %second ]
      first:
        call void @WindowSet.1(i32 1, i32 2)
        br label %loop
      second:
        call void @WindowSet.1(i32 1, i32 3)
        br label %loop
      compare:
        %is_equal = icmp eq i32 %value, %previous
        br i1 %is_equal, label %done, label %use
      use:
        call void @WindowUse.1(i32 0, i32 1)
        br label %done
      done:
        ret void
    )"};
    EXPECT_EQ(kernel.Verdicts("WindowUse"), Outcomes{"violated"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(LoopValues, ReplaceThePreviousOnesInTheState) {
    Kernel kernel{R"(
        br label %loop
      loop:
        %is_second = phi i1 [ false, %0 ], [ true, %open ]
        %count = load volatile i32, ptr inttoptr (i32 64 to ptr)
        br i1 %is_second, label %cover, label %open
      open:
        call void @WindowSet.1(i32 0, i32 %count)
        br label %loop
      cover:
        call void @WindowCover.1(i32 0, i32 %count)
        ret void
    )"};
    EXPECT_EQ(kernel.Verdicts("WindowCover"), Outcomes{"undecided"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(Conditions, DoNotOutliveTheirOperands) {
    Kernel kernel{R"(
        call void @WindowOpen.1(i32 0, i32 1)
        call void @WindowOpen.1(i32 1, i32 1)
        br label %loop
      loop:
        %is_first = phi i1 [ true, %0 ], [ false, %next ]
        %device = load volatile i32, ptr inttoptr (i32 64 to ptr)
        %buffer = and i32 %device, 1
        br i1 %is_first, label %drop, label %use
      drop:
        call void @WindowDrop.1(i32 1)
        br label %compare
      use:
        call void @WindowUse.1(i32 %buffer, i32 0)
        br label %compare
      compare:
        %scaled = mul i32 %buffer, 5
        %index = add i32 %scaled, 2
        %leave = icmp uge i32 %index, 3
        br i1 %leave, label %done, label %next
      next:
        br label %loop
      done:
        ret void
    )"};
    EXPECT_EQ(kernel.Verdicts("WindowUse"), Outcomes{"undecided"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(Conditions, AreForgottenWherePathsMeet) {
    Kernel kernel{R"(
        call void @WindowOpen.1(i32 0, i32 1)
        call void @WindowOpen.1(i32 1, i32 1)
        br label %loop
      loop:
        %device = load volatile i32, ptr inttoptr (i32 64 to ptr)
        %buffer = and i32 %device, 1
        call void @WindowUse.1(i32 %buffer, i32 0)
        %scaled = mul i32 %buffer, 5
        %index = add i32 %scaled, 2
        %leave = icmp uge i32 %index, 3
        br i1 %leave, label %done, label %next
      next:
        call void @WindowDrop.1(i32 1)
        br label %loop
      done:
        ret void
    )"};
    EXPECT_EQ(kernel.Verdicts("WindowUse"), Outcomes{"undecided"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(Conditions, AreRememberedInTheFirstIteration) {
    Kernel kernel{R"(
        br label %loop
      loop:
        %i = phi i32 [ 0, %0 ], [ %next, %use ]
        %is_last = icmp eq i32 %i, 3
        %buffer = select i1 %is_last, i32 0, i32 1
        br i1 %is_last, label %last, label %other
      last:
        call void @WindowOpen.1(i32 0, i32 1)
        br label %use
      other:
        call void @WindowOpen.1(i32 1, i32 1)
        br label %use
      use:
        call void @WindowUse.1(i32 %buffer, i32 0)
        call void @WindowDrop.1(i32 %buffer)
        %next = add i32 %i, 1
        br i1 %is_last, label %done, label %loop
      done:
        ret void
    )"};
    EXPECT_EQ(kernel.Verdicts("WindowUse"), Outcomes{"satisfied"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(Numbers, KeepCountsThatDoNotFitTheOtherOperand) {
    Kernel kernel{R"(
        %narrow = trunc i32 %a to i8
        %is_large = icmp uge i8 %narrow, 128
        br i1 %is_large, label %use, label %done
      use:
        %count = zext i8 %narrow to i32
        call void @WindowOpen.1(i32 0, i32 %count)
        call void @WindowUse.1(i32 0, i32 300)
        call void @WindowCover.1(i32 0, i32 300)
        br label %done
      done:
        ret void
    )"};
    EXPECT_EQ(kernel.Verdicts("WindowUse"), Outcomes{"violated"});
    EXPECT_EQ(kernel.Verdicts("WindowCover"), Outcomes{"violated"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(Numbers, KeepAllBitsOfAWideSwitch) {
    Kernel kernel{R"(
        %value = load volatile i64, ptr inttoptr (i32 64 to ptr)
        switch i64 %value, label %done [ i64 4294967296, label %again ]
      again:
        switch i64 %value, label %use [ i64 0, label %done ]
      use:
        call void @WindowUse.0(i32 0, i32 0)
        br label %done
      done:
        ret void
    )"};
    EXPECT_EQ(kernel.Verdicts("WindowUse"), Outcomes{"violated"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(EndOfTheKernel, AcceptsAnOperationThatMayStayOpen) {
    const std::string stays_open{"call void @Init.OperationSfpuBinary.0()\n"};
    const std::string needs_uninit{"call void @Init.OperationFpuReduce.0()\n"};
    const auto check{[](const std::string& body, const llvm::StringRef expected) {
        Kernel kernel{body + kReturn.str()};
        EXPECT_EQ(kernel.Verdicts("Exit"), Outcomes{expected.str()});
        EXPECT_EQ(kernel.Contradictions(), Outcomes{});
    }};
    check(stays_open, "satisfied");
    check(needs_uninit, "violated");
    check(stays_open + needs_uninit, "violated");
    check(
        "%is_first = icmp eq i32 %a, 0\nbr i1 %is_first, label %first, label %last\nfirst:\n" + stays_open +
            "br label %last\nlast:\n",
        "satisfied");

    Kernel replaced{stays_open + "call void @Init.OperationSfpuUnary.0()\n" + kReturn.str()};
    EXPECT_EQ(replaced.Verdicts("Init.OperationSfpuUnary"), Outcomes{"violated"});
    EXPECT_EQ(replaced.Contradictions(), Outcomes{});
}

TEST(Startup, IsMissingWithoutAConfigure) {
    constexpr llvm::StringLiteral kInit{"call void @Init.OperationSfpuUnary.0()\n"};
    constexpr llvm::StringLiteral kExecute{"call void @Execute.OperationSfpuUnary.0()\n"};
    const auto check{[&](const std::string& before, const llvm::StringRef expected) {
        Kernel kernel{before + kInit.str() + kExecute.str() + kReturn.str()};
        EXPECT_EQ(kernel.Verdicts("Execute"), Outcomes{expected.str()});
        EXPECT_EQ(kernel.Contradictions(), Outcomes{});
    }};
    check("", "violated");
    check("call void @Configure.1.1(i32 1)\n", "satisfied");
    check("call void @Reconfigure.1.1(i32 1)\n", "violated");
    check("call void @Unsupported()\n", "undecided");
    check("call void @Configure.1.1(i32 1)\ncall void @ThreadInit.12()\n", "violated");
}

TEST(AddressModes, HoldWhatTheOperationLoadsItself) {
    const auto check{[](const std::string& body, const Outcomes& expected) {
        Kernel kernel{body + kReturn.str()};
        EXPECT_EQ(kernel.RegisterUses(), expected);
        EXPECT_EQ(kernel.Contradictions(), Outcomes{});
    }};
    const auto init{Operation(1, ProgramMode(6, 2))};
    const auto use{Operation(1, UseMode(6))};
    check(init + use, {"satisfied"});
    check(init + Operation(2, ProgramMode(6, 3)) + use, {"violated"});
    check(init + Operation(2, ProgramMode(6, 2)) + use, {"satisfied"});
    check(init + Operation(2, ProgramMode(6, 0x2002)) + use, {"satisfied"});
    check(use + init, {"violated"});
    check(use, {"violated"});
    check(Operation(2, ProgramMode(6, 3)) + use, {"undecided"});
    check(UseMode(6), {"violated"});
    check(Operation(2, ProgramMode(6, 3)) + UseMode(6), {"undecided"});
    check(ProgramMode(6, 3) + Operation(2, Nop()) + UseMode(6), {"satisfied"});
    check(ProgramMode(6, 3) + UseMode(6), {});
}

TEST(AddressModes, MayRest) {
    const auto check{[](const std::string& before, const llvm::StringRef expected) {
        Kernel kernel{before + Operation(1, UseMode(7)) + kReturn.str()};
        EXPECT_EQ(kernel.RegisterUses(), Outcomes{expected.str()});
        EXPECT_EQ(kernel.Contradictions(), Outcomes{});
    }};
    check("", "violated");
    check(Operation(2, ProgramMode(7, 0)), "satisfied");
    check(Operation(2, ProgramMode(7, 1)), "violated");
    check(Operation(2, ProgramMode(7, 1) + ProgramMode(7, 0)), "satisfied");
}

TEST(AddressModes, AreUsedByCompiledCode) {
    const std::string load{"call void @__builtin_rvtt_sfpload(ptr sret(i32) @vector, i32 2)\n"};
    Kernel kernel{
        Operation(1, ProgramMode(6, 1)) + Operation(2, ProgramMode(6, 2)) + Operation(1, load) + kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), Outcomes{"violated"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(AddressModes, AreUsedByAWordThatBecomesATemplate) {
    constexpr unsigned kStoreIntoTemplate{0x72c00000};
    Kernel kernel{Operation(1, Issue(std::to_string(kStoreIntoTemplate))) + kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), Outcomes{"violated"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(AddressModes, AreNoViolationIfTheyMayNotBeUsed) {
    Kernel foreign{Operation(2, ProgramMode(7, 1)) + Operation(1, MayUseRestingMode()) + kReturn.str()};
    EXPECT_EQ(foreign.RegisterUses(), Outcomes{"undecided"});
    EXPECT_EQ(foreign.Contradictions(), Outcomes{});
    Kernel resting{Operation(2, ProgramMode(7, 0)) + Operation(1, MayUseRestingMode()) + kReturn.str()};
    EXPECT_EQ(resting.RegisterUses(), Outcomes{"satisfied"});
    EXPECT_EQ(resting.Contradictions(), Outcomes{});
    Kernel unset{Operation(1, MayUseRestingMode()) + kReturn.str()};
    EXPECT_EQ(unset.RegisterUses(), Outcomes{"undecided"});
    EXPECT_EQ(unset.Contradictions(), Outcomes{});
}

TEST(AddressModes, AreNotLoadedByDeadCode) {
    Kernel kernel{
        Operation(2, ProgramMode(7, 1)) +
        Operation(
            1,
            "br i1 false, label %dead, label %live\ndead:\n" + ProgramMode(7, 1) + "br label %live\nlive:\n" +
                UseMode(7)) +
        kReturn.str()};
    kernel.FoldConstantBranches();
    EXPECT_EQ(kernel.RegisterUses(), Outcomes{"violated"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(AddressModes, MayBeLoadedByAnOpaqueCall) {
    const std::string opaque{"call i32 @next_value()\n"};
    const auto foreign{Operation(2, ProgramMode(7, 1))};
    Kernel inside{foreign + Operation(1, UseMode(7)) + Operation(1, opaque) + kReturn.str()};
    EXPECT_EQ(inside.RegisterUses(), (Outcomes{"undecided", "undecided"}));
    EXPECT_EQ(inside.Contradictions(), Outcomes{});
    Kernel own{Operation(1, opaque + MayUseRestingMode()) + kReturn.str()};
    EXPECT_EQ(own.RegisterUses(), Outcomes{"undecided"});
    EXPECT_EQ(own.Contradictions(), Outcomes{});
    Kernel outside{foreign + Operation(1, UseMode(7)) + opaque + kReturn.str()};
    EXPECT_EQ(outside.RegisterUses(), Outcomes{"undecided"});
    EXPECT_EQ(outside.Contradictions(), Outcomes{});
}

TEST(AddressModes, MayBeLoadedByATemplate) {
    constexpr unsigned kProgramMode{0xb21e0001};
    const std::vector<unsigned> words{
        1, 1, kNopWord, kNopWord, kNopWord, kProgramMode, kNopWord, kProgramMode, kProgramMode};
    Kernel kernel{
        Operation(1, Template(words)) + Operation(2, ProgramMode(7, 1)) + Operation(1, UseMode(7)) + kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), Outcomes{"undecided"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(AddressModes, AreUsedByTemplatesOutsideOfOperations) {
    constexpr unsigned kUseMode{0x72904000};
    constexpr unsigned kRunLoops{0x01800000};
    constexpr unsigned kNoIterations{0x80};
    const auto run{[](const unsigned count) {
        return Template({count, 1, kNopWord, kNopWord, kNopWord, kUseMode, kNopWord, kUseMode, kUseMode}) +
               Issue(std::to_string(kRunLoops)) + kReturn.str();
    }};
    Kernel certain{run(1)};
    EXPECT_EQ(certain.RegisterUses(), Outcomes{"violated"});
    EXPECT_EQ(certain.Contradictions(), Outcomes{});
    Kernel uncertain{run(kNoIterations)};
    EXPECT_EQ(uncertain.RegisterUses(), Outcomes{"undecided"});
    EXPECT_EQ(uncertain.Contradictions(), Outcomes{});
}

TEST(AddressModes, AreNotUsedByUnusedWordsOfATemplate) {
    constexpr unsigned kRunMasked{0x01000000};
    constexpr unsigned kUnknownWord{0x1a000000};
    const auto run{[](const unsigned unused) {
        return Template({0, 0, unused, kNopWord, unused, unused, unused, kNopWord, unused}) +
               Issue(std::to_string(kRunMasked)) + kReturn.str();
    }};
    Kernel empty{run(0)};
    EXPECT_EQ(empty.RegisterUses(), Outcomes{});
    Kernel unknown{run(kUnknownWord)};
    EXPECT_NE(unknown.RegisterUses(), Outcomes{});
}

TEST(UnreportedWrites, HideWhatTheOperationRecorded) {
    constexpr llvm::StringLiteral kConfigure{"call void @Configure.1.1(i32 1)\n"};
    constexpr llvm::StringLiteral kInit{"call void @Init.OperationFpuDatacopy.3(i32 1, i32 1)\n"};
    constexpr llvm::StringLiteral kElsewhere{"%elsewhere = add i32 %a, 1\n"};
    constexpr llvm::StringLiteral kReconfigure{"call void @Configure.1.1(i32 2)\n"};
    const auto run{[&](const unsigned written, const llvm::StringRef change, const unsigned broadcast) {
        return kConfigure.str() + kInit.str() + WriteConfiguration(5) + kElsewhere.str() + WriteConfiguration(written) +
               change.str() + "call void @Execute.OperationFpuDatacopy.1(i32 " + std::to_string(broadcast) + ")\n" +
               kReturn.str();
    }};
    Kernel other_field{run(5, "", 2)};
    EXPECT_EQ(other_field.Verdicts("Execute"), Outcomes{"undecided"});
    EXPECT_EQ(other_field.Contradictions(), Outcomes{});
    Kernel other_operand{run(5, kReconfigure, 1)};
    EXPECT_EQ(other_operand.Verdicts("Execute"), Outcomes{"undecided"});
    EXPECT_EQ(other_operand.Contradictions(), Outcomes{});
    Kernel unrelated{run(6, "", 2)};
    EXPECT_EQ(unrelated.Verdicts("Execute"), Outcomes{"violated"});
}

TEST(UnreportedWrites, HideTheRecordsOfAnOperationThatMayBeSeated) {
    Kernel kernel{
        "call void @Configure.1.1(i32 1)\n%is_seated = icmp eq i32 %a, 0\nbr i1 %is_seated, label %init, label "
        "%write\ninit:\n"
        "call void @Init.OperationFpuDatacopy.1(i32 1)\n" +
        WriteConfiguration(5) + "br label %write\nwrite:\n" + WriteConfiguration(5) +
        "call void @Execute.OperationFpuDatacopy.1(i32 2)\n" + kReturn.str()};
    for (const SolverSettings settings : {SolverSettings{}, SolverSettings{1, false}}) {
        EXPECT_EQ(kernel.Verdicts("Execute", settings), Outcomes{"undecided"});
        EXPECT_EQ(kernel.Contradictions(settings), Outcomes{});
    }
}

TEST(UnreportedWrites, MaySeatAnUnknownOperation) {
    constexpr unsigned kSetMacroMask{0x03000000};
    Kernel kernel{
        "call void @Configure.1.1(i32 1)\n" + Issue(std::to_string(kSetMacroMask)) +
        "call void @Execute.OperationFpuDatacopy.1(i32 1)\n" + kReturn.str()};
    EXPECT_EQ(kernel.Verdicts("Execute"), Outcomes{"undecided"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(UnreportedWrites, AreReportedInEveryState) {
    constexpr unsigned kSetMacroMask{0x03000000};
    Kernel nothing_configured{WriteConfiguration(5) + kReturn.str()};
    EXPECT_EQ(nothing_configured.UncoveredWrites(), 1U);
    Kernel forgotten{Issue(std::to_string(kSetMacroMask)) + WriteConfiguration(5) + kReturn.str()};
    EXPECT_EQ(forgotten.UncoveredWrites(), 2U);
}

TEST(UndescribedFunctions, MayStateWhatIsUnset) {
    constexpr llvm::StringLiteral kUndescribed{"call void @Unsupported()\n"};
    const auto execute{[](const unsigned format) {
        return "call void @Execute.OperationFpuDatacopy.3(i32 1, i32 " + std::to_string(format) + ")\n";
    }};
    Kernel nothing_stated{kUndescribed.str() + execute(1) + kReturn.str()};
    EXPECT_EQ(nothing_stated.Verdicts("Execute"), Outcomes{"undecided"});
    EXPECT_EQ(nothing_stated.Contradictions(), Outcomes{});
    const std::string init{"call void @Init.OperationFpuDatacopy.1(i32 1)\n"};
    Kernel only_seated{init + kUndescribed.str() + execute(1) + kReturn.str()};
    EXPECT_EQ(only_seated.Verdicts("Execute"), Outcomes{"undecided"});
    EXPECT_EQ(only_seated.Contradictions(), Outcomes{});
}

TEST(UndescribedFunctions, KeepWhatIsKnown) {
    Kernel kernel{R"(
        call void @Configure.1.1(i32 1)
        call void @Init.OperationFpuDatacopy.1(i32 1)
        call void @Unsupported()
        call void @Execute.OperationFpuDatacopy.3(i32 1, i32 1)
        call void @Execute.OperationFpuDatacopy.3(i32 1, i32 2)
        call void @WindowUse.1(i32 0, i32 0)
        ret void
    )"};
    EXPECT_EQ(kernel.Verdicts("Execute"), (Outcomes{"satisfied", "violated"}));
    EXPECT_EQ(kernel.Verdicts("WindowUse"), Outcomes{"violated"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(UnreportedWrites, MayChangeAnyOperandWithoutAKnownPlace) {
    const auto run{[](const std::string& other_word) {
        return "call void @Configure.1.1(i32 1)\n" + WriteConfiguration(3) +
               "%is_set = icmp eq i32 %a, 0\n%word = select i1 %is_set, i32 " + std::to_string(0xb2030000U) + ", i32 " +
               other_word + "\n" + Issue("%word") + "call void @Init.OperationFpuDatacopy.0()\n" +
               "call void @Execute.OperationFpuDatacopy.2(i32 1)\n" + kReturn.str();
    }};
    for (const unsigned other_word : {0U, 0xb2040000U}) {
        Kernel kernel{run(std::to_string(other_word))};
        EXPECT_EQ(kernel.Verdicts("Execute"), Outcomes{"undecided"});
        EXPECT_EQ(kernel.Contradictions(), Outcomes{});
    }
}

TEST(SharedRegisters, BelongToTheOutermostOperation) {
    const auto nested{Operation(1, Operation(2, Load(12)))};
    Kernel same{nested + Operation(1, Read(12)) + kReturn.str()};
    EXPECT_EQ(same.RegisterUses(), Outcomes{"satisfied"});
    Kernel other{nested + Operation(2, Read(12)) + kReturn.str()};
    EXPECT_EQ(other.RegisterUses(), Outcomes{"violated"});
}

TEST(SharedRegisters, DependOnTheTemplateArgumentsOfTheirOwner) {
    const std::string init{"call void @OperationEnter.1.1()\n" + Load(12) + "call void @OperationLeave.1.1()\n"};
    const auto execute{[](const std::string& owner) {
        return "call void @OperationEnter." + owner + "()\n" + Read(12) + "call void @OperationLeave." + owner + "()\n";
    }};
    Kernel kernel{init + execute("1.1") + execute("1.2") + execute("2.1") + kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), (Outcomes{"satisfied", "violated", "violated"}));
}

TEST(SharedRegisters, AreLostToAnUnreportedLoad) {
    Kernel kernel{Operation(1, Load(12)) + Load(12) + Operation(1, Read(12)) + kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), Outcomes{"undecided"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(SharedRegisters, MayBeReadByAWordThatIsNotConstant) {
    Kernel kernel{
        "%source = and i32 %a, 983040\n%word = or i32 %source, 2214631680\n" + Operation(1, Issue("%word")) +
        kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), Outcomes{"undecided"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(SharedRegisters, MayBeReadByAnOpaqueCall) {
    Kernel kernel{Operation(1, "call i32 @next_value()\n") + kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), Outcomes{"undecided"});
}

TEST(SharedRegisters, AreNotLoadedForSureByOnePath) {
    Kernel kernel{
        "%is_set = icmp eq i32 %a, 0\n" +
        Operation(1, "br i1 %is_set, label %load, label %skip\nload:\n" + Load(12) + "br label %skip\nskip:\n") +
        Operation(1, Read(12)) + kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), Outcomes{"undecided"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(SharedRegisters, HaveOneOwnerPerReplaySlot) {
    const auto record{Operation(1, Record(0, {Nop(), Nop(), Nop(), Nop()}))};
    Kernel same{record + Operation(1, Replay(0, 4)) + kReturn.str()};
    EXPECT_EQ(same.RegisterUses(), Outcomes{"satisfied"});
    Kernel more{record + Operation(1, Replay(0, 8)) + kReturn.str()};
    EXPECT_EQ(more.RegisterUses(), Outcomes{"violated"});
}

TEST(SharedRegisters, AreReadWhenTheRecordingRuns) {
    const auto init{Operation(1, Load(12) + Record(0, {Read(12), Nop()}))};
    const auto execute{Operation(1, Replay(0, 2))};
    Kernel right{init + execute + kReturn.str()};
    EXPECT_EQ(right.RegisterUses(), Outcomes{"satisfied"});
    Kernel wrong{init + Operation(2, LoadNumber(12, 1)) + execute + kReturn.str()};
    EXPECT_EQ(wrong.RegisterUses(), Outcomes{"violated"});
    EXPECT_EQ(wrong.Contradictions(), Outcomes{});
}

TEST(ProgrammableConstants, MayComeFromAnotherOperationWithEqualContent) {
    const auto check{[](const std::string& before, const llvm::StringRef expected) {
        Kernel kernel{before + Operation(1, Read(12)) + kReturn.str()};
        EXPECT_EQ(kernel.RegisterUses(), Outcomes{expected.str()});
        EXPECT_EQ(kernel.Contradictions(), Outcomes{});
    }};
    const auto init{Operation(1, LoadNumber(12, 7))};
    check(init + Operation(2, LoadNumber(12, 7)), "satisfied");
    check(init + Operation(2, LoadNumber(12, 8)), "violated");
    check(init + Operation(2, LoadNumber(12, 7) + LoadNumber(12, 8)), "violated");
    check(init + Operation(2, LoadNumber(12, 8) + LoadNumber(12, 7)), "satisfied");
    check(init + Operation(2, LoadNumber(13, 7)), "satisfied");
    check(Operation(2, LoadNumber(12, 7)), "violated");
    check(init + Operation(1, LoadNumber(12, 8)) + Operation(2, LoadNumber(12, 8)), "violated");
    check(init + Operation(1, LoadNumber(12, 8)) + Operation(2, LoadNumber(12, 7)), "violated");
    check(init + LoadNumber(12, 7), "undecided");
    check(Operation(1, Load(12)) + Operation(2, Load(12)), "satisfied");
}

TEST(ProgrammableConstants, HaveNoKnownContentAfterCodeThatMayLoadTheFirstRegister) {
    const auto init{Operation(1, LoadNumber(12, 7))};
    const std::string load{Issue(std::to_string(0x71020007))};
    const std::string copy{Issue(std::to_string(0x910000c0))};
    const auto check{[&](const std::string& between, const llvm::StringRef expected) {
        Kernel kernel{init + Operation(2, load + between + copy) + Operation(1, Read(12)) + kReturn.str()};
        EXPECT_EQ(kernel.RegisterUses().back(), expected);
        EXPECT_EQ(kernel.Contradictions(), Outcomes{});
    }};
    check(Nop(), "satisfied");
    check(Issue(std::to_string(0x71120008)), "satisfied");
    check(Issue(std::to_string(0x71020008)), "violated");
    check(Issue(std::to_string(0x84009900)), "violated");
    check("call void @__builtin_rvtt_sfpmul(ptr sret(i32) @vector)\n", "violated");
}

TEST(ProgrammableConstants, HaveTheNumberThatTheModesOfTheLoadsGive) {
    const std::string unsigned_seven{Issue(std::to_string(0x71020007))};
    const std::string zero_upper_half{Issue(std::to_string(0x71080000))};
    const std::string seven_lower_half{Issue(std::to_string(0x710a0007))};
    const std::string short_float_seven{Issue(std::to_string(0x71000007))};
    const std::string copy{Issue(std::to_string(0x910000c0))};
    const std::string copy_of_another_mode{Issue(std::to_string(0x910000c2))};
    const auto check{[&](const std::string& load, const llvm::StringRef expected) {
        Kernel kernel{
            Operation(1, unsigned_seven + copy) + Operation(2, load) + Operation(1, Read(12)) + kReturn.str()};
        EXPECT_EQ(kernel.RegisterUses(), Outcomes{expected.str()});
        EXPECT_EQ(kernel.Contradictions(), Outcomes{});
    }};
    check(zero_upper_half + seven_lower_half + copy, "satisfied");
    check(short_float_seven + copy, "violated");
    check(unsigned_seven + copy_of_another_mode, "violated");
}

TEST(ProgrammableConstants, MayComeFromAnOpaqueCallOutsideAllOperations) {
    Kernel kernel{
        "call i32 @next_value()\n" + Operation(1, LoadNumber(12, 7)) + Operation(2, LoadNumber(12, 7)) +
        Operation(1, Read(12)) + kReturn.str()};
    EXPECT_NE(kernel.RegisterUses(), Outcomes{"satisfied"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(ProgrammableConstants, HaveNoKnownContentAfterAnOpaqueCall) {
    const auto init{Operation(1, LoadNumber(12, 7))};
    const std::string load{Issue(std::to_string(0x71020007)) + "call i32 @next_value()\n"};
    const std::string copy{Issue(std::to_string(0x910000c0))};
    Kernel kernel{init + Operation(2, load + copy) + Operation(1, Read(12)) + kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses().back(), "violated");
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(ProgrammableConstants, AreEqualOnBothPaths) {
    const auto check{[](const unsigned number, const llvm::StringRef expected) {
        Kernel kernel{
            Operation(1, LoadNumber(12, 7)) + "%is_set = icmp eq i32 %a, 0\nbr i1 %is_set, label %load, label %use\n" +
            "load:\n" + Operation(2, LoadNumber(12, number)) + "br label %use\nuse:\n" + Operation(1, Read(12)) +
            kReturn.str()};
        EXPECT_EQ(kernel.RegisterUses(), Outcomes{expected.str()});
        EXPECT_EQ(kernel.Contradictions(), Outcomes{});
    }};
    check(7, "satisfied");
    check(8, "undecided");
}

TEST(RegisterUses, MayFollowALoadOnOnePath) {
    Kernel kernel{
        "%is_set = icmp eq i32 %a, 0\n" +
        Operation(
            1, "br i1 %is_set, label %load, label %use\nload:\n" + Load(12) + "br label %use\nuse:\n" + Read(12)) +
        kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), Outcomes{"undecided"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(RegisterUses, AreCheckedAfterAPathWithoutACheck) {
    const std::string checked{"checked:\n" + Read(12) + "br label %use\n"};
    const std::string unchecked{"unchecked:\nbr label %use\n"};
    for (const std::string targets : {"label %checked, label %unchecked", "label %unchecked, label %checked"}) {
        Kernel kernel{
            "%is_first = icmp eq i32 %a, 0\n" +
            Operation(1, "br i1 %is_first, " + targets + "\n" + checked + unchecked + "use:\n" + Read(12)) +
            kReturn.str()};
        EXPECT_EQ(kernel.RegisterUses(), (Outcomes{"violated", "violated"}));
        EXPECT_EQ(kernel.Contradictions(), Outcomes{});
    }
}

TEST(RegisterUses, MayBelongToALaterActivation) {
    Kernel kernel{
        "br label %loop\nloop:\n%is_last = load volatile i1, ptr inttoptr (i32 64 to ptr)\n"
        "call void @OperationEnter.1()\nbr i1 %is_last, label %use, label %skip\nskip:\n"
        "call void @OperationLeave.1()\nbr label %loop\nuse:\n" +
        Read(12) + "call void @OperationLeave.1()\n" + kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), Outcomes{"violated"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(RegisterUses, AreCheckedAgainAfterASilentZone) {
    const std::string silent{"call void @SilentPush()\n" + Read(12) + "call void @SilentPop()\n"};
    Kernel kernel{Operation(1, silent + Read(12)) + kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), (Outcomes{"silenced", "violated"}));
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(RegisterUses, AreCheckedAgainAfterTheThreadIsReset) {
    const std::string reset{"call void @ThreadInit.3()\n"};
    Kernel in_operation{Operation(1, Load(12) + reset + Read(12)) + kReturn.str()};
    EXPECT_EQ(in_operation.RegisterUses(), Outcomes{"violated"});
    EXPECT_EQ(in_operation.Contradictions(), Outcomes{});
    Kernel in_kernel{Load(11) + reset + Load(11) + Operation(1, Read(11)) + kReturn.str()};
    EXPECT_EQ(in_kernel.RegisterUses(), Outcomes{"undecided"});
    EXPECT_EQ(in_kernel.Contradictions(), Outcomes{});
}

TEST(RegisterUses, MayBeOneOfTwoWords) {
    Kernel kernel{
        "%is_set = icmp eq i32 %a, 0\n%word = select i1 %is_set, i32 " + std::to_string(0x840c9900U) + ", i32 " +
        std::to_string(0x84009900U) + "\n" + Operation(1, Issue("%word")) + kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), Outcomes{"undecided"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(RegisterUses, AreReportedOnceAfterAWordThatIsNotKnown) {
    constexpr unsigned kRunTemplates{0x01000000};
    Kernel kernel{
        "%is_set = icmp eq i32 %a, 0\n%word = select i1 %is_set, i32 " + std::to_string(0xb2030001) + ", i32 " +
        std::to_string(kNopWord) + "\n" +
        Operation(
            1,
            Issue("%word") + Template({1, 0, kNopWord, 0x85000e00, kNopWord, kNopWord, kNopWord, kNopWord, kNopWord}) +
                Issue(std::to_string(kRunTemplates))) +
        kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), Outcomes{"undecided"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(RegisterUses, MayBecomeATemplateInstead) {
    constexpr unsigned kStoreConstant{0x72b0c000};
    constexpr unsigned kStoreData{0x7270c000};
    Kernel kernel{
        "%is_set = icmp eq i32 %a, 0\n%word = select i1 %is_set, i32 " + std::to_string(kStoreConstant) + ", i32 " +
        std::to_string(kStoreData) + "\n" + Operation(1, Issue("%word")) + kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), Outcomes{"undecided"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(SharedRegisters, SurviveAChoiceBetweenConfigurationWrites) {
    constexpr unsigned kWriteConfiguration{0xb3ff0048};
    constexpr unsigned kWriteOtherConfiguration{0xb5ff0048};
    constexpr unsigned kRecordOneWord{0x04000011};
    const auto use_after{[](const unsigned word, const std::string& issued) {
        return Operation(1, Record(0, {Nop()})) + "%is_set = icmp eq i32 %a, 0\n%word = select i1 %is_set, i32 " +
               std::to_string(kWriteConfiguration) + ", i32 " + std::to_string(word) +
               "\n%data = and i32 %b, 65280\n%filled = or i32 %data, %word\n" + Issue(issued) + Nop() +
               Operation(1, Replay(0, 1)) + kReturn.str();
    }};
    for (const std::string issued : {"%word", "%filled"}) {
        Kernel harmless{use_after(kWriteOtherConfiguration, issued)};
        EXPECT_EQ(harmless.RegisterUses(), Outcomes{"satisfied"});
        EXPECT_EQ(harmless.Contradictions(), Outcomes{});
        Kernel recording{use_after(kRecordOneWord, issued)};
        EXPECT_EQ(recording.RegisterUses(), Outcomes{"undecided"});
        EXPECT_EQ(recording.Contradictions(), Outcomes{});
    }
}

TEST(MacroOperations, DoNotKeepTheIterationMaskAsAWord) {
    constexpr unsigned kSetIterationMask{0x03000000};
    Kernel kernel{
        Operation(1, Record(0, {Nop()}) + Issue(std::to_string(kSetIterationMask)) + Replay(0, 1)) + kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), Outcomes{});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(MacroOperations, MaySkipTheirTemplate) {
    constexpr unsigned kRunLoops{0x01800000};
    constexpr unsigned kRead{0x840c9900};
    const auto run{[](const unsigned outer, const unsigned inner) {
        return Operation(
                   1,
                   Template({outer, inner, kNopWord, kNopWord, kNopWord, kRead, kNopWord, kRead, kRead}) +
                       Issue(std::to_string(kRunLoops))) +
               kReturn.str();
    }};
    for (const auto& kernel_text : {run(0, 1), run(1, 0), run(0x80, 1)}) {
        Kernel kernel{kernel_text};
        EXPECT_EQ(kernel.RegisterUses(), Outcomes{"undecided"});
        EXPECT_EQ(kernel.Contradictions(), Outcomes{});
    }
    Kernel certain{run(1, 1)};
    EXPECT_EQ(certain.RegisterUses(), Outcomes{"violated"});
    EXPECT_EQ(certain.Contradictions(), Outcomes{});
}

TEST(MacroOperations, MayLoadWhatIsReadLater) {
    constexpr unsigned kRunLoops{0x01800000};
    constexpr unsigned kLoad{0x910000c1};
    constexpr unsigned kNoIterations{0x80};
    const auto run{[](const unsigned count) {
        return Operation(1, Load(12)) +
               Operation(
                   2,
                   Template({count, 1, kNopWord, kNopWord, kNopWord, kLoad, kNopWord, kLoad, kLoad}) +
                       Issue(std::to_string(kRunLoops)) + Read(12)) +
               kReturn.str();
    }};
    Kernel uncertain{run(kNoIterations)};
    EXPECT_EQ(uncertain.RegisterUses(), Outcomes{"undecided"});
    EXPECT_EQ(uncertain.Contradictions(), Outcomes{});
    Kernel certain{run(1)};
    EXPECT_EQ(certain.RegisterUses(), Outcomes{});
    EXPECT_EQ(certain.Contradictions(), Outcomes{});
}

TEST(MacroOperations, MayIssueAnythingIfAWordIsNotKnown) {
    constexpr unsigned kStoreRegister{0x7200c000};
    constexpr unsigned kLoadRegister{0x7000c000};
    Kernel kernel{
        Operation(2, Issue(std::to_string(kLoadRegister))) + Operation(1, MayIssue(kStoreRegister)) + kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), (Outcomes{"undecided", "undecided"}));
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(MacroOperations, MayRecordAnythingIfAWordIsNotKnown) {
    constexpr unsigned kRecordOneWord{0x04000011};
    Kernel kernel{Operation(1, MayIssue(kRecordOneWord) + UseMode(5)) + Operation(1, Replay(0, 1)) + kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), (Outcomes{"undecided", "undecided"}));
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(MacroOperations, MayRecordTheWordsThatFollow) {
    constexpr unsigned kRecordOneWord{0x04000011};
    constexpr unsigned kLoadRegister{0x7000c000};
    constexpr unsigned kStoreRegister{0x7200c000};
    const auto load{Issue(std::to_string(kLoadRegister))};
    Kernel kernel{
        Operation(2, load) + Operation(1, MayIssue(kRecordOneWord) + load) +
        Operation(1, Issue(std::to_string(kStoreRegister))) + kReturn.str()};
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(MacroOperations, MayIssueWordsThatBecomeTemplates) {
    constexpr unsigned kReadIntoTemplate{0x8400d9f0};
    Kernel kernel{
        Operation(
            1,
            Load(12) + Template({1, 1, kReadIntoTemplate, kNopWord, kNopWord, kNopWord, kNopWord, kNopWord, kNopWord}) +
                Issue(std::to_string(0x01800000))) +
        kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), Outcomes{"undecided"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(MacroOperations, RunTheSecondEndOnlyAfterTheFirst) {
    constexpr unsigned kRead{0x840c9900};
    constexpr unsigned kOtherEnd{0x84099900};
    const auto run{[](const unsigned first_end) {
        return Operation(
                   1,
                   Template({1, 1, kNopWord, first_end, kRead, kNopWord, kNopWord, kNopWord, kNopWord}) +
                       Issue(std::to_string(0x01800000))) +
               kReturn.str();
    }};
    Kernel skipped{run(kNopWord)};
    EXPECT_EQ(skipped.RegisterUses(), Outcomes{"undecided"});
    EXPECT_EQ(skipped.Contradictions(), Outcomes{});
    Kernel executed{run(kOtherEnd)};
    EXPECT_EQ(executed.RegisterUses(), Outcomes{"violated"});
    EXPECT_EQ(executed.Contradictions(), Outcomes{});
}

TEST(MacroOperations, LoadRegisters) {
    constexpr unsigned kLoad{0x910000c1};
    Kernel kernel{
        Operation(1, Load(12)) + Template({1, 1, kNopWord, kNopWord, kNopWord, kLoad, kNopWord, kLoad, kLoad}) +
        Issue(std::to_string(0x01800000)) + Operation(1, Read(12)) + kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), Outcomes{"undecided"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(MacroOperations, DoNotRunASequenceThatIsOnlyCopied) {
    constexpr unsigned kStoreSequence{0x91040641};
    constexpr unsigned kCopySequence{0x7c000408};
    constexpr unsigned kRunSequence{0x9300c000};
    const auto store{Issue(std::to_string(kStoreSequence))};
    Kernel copied{Operation(1, store + Issue(std::to_string(kCopySequence))) + kReturn.str()};
    EXPECT_EQ(copied.RegisterUses(), Outcomes{});
    EXPECT_EQ(copied.Contradictions(), Outcomes{});
    Kernel run{Operation(1, store + Issue(std::to_string(kRunSequence))) + kReturn.str()};
    EXPECT_EQ(run.RegisterUses(), Outcomes{"violated"});
    EXPECT_EQ(run.Contradictions(), Outcomes{});
}

TEST(MacroOperations, BlameTheSequenceOfAnotherOperation) {
    constexpr unsigned kUseTemplatesOneAndThree{0x91070541};
    constexpr unsigned kUseTemplatesZeroAndTwo{0x91040641};
    constexpr unsigned kRunFirstSequence{0x9300c000};
    Kernel kernel{
        Operation(1, Issue(std::to_string(kUseTemplatesOneAndThree))) +
        Operation(2, Issue(std::to_string(kRunFirstSequence)) + Issue(std::to_string(kUseTemplatesZeroAndTwo))) +
        kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), Outcomes{"violated"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(Replays, LoadRegistersWhenTheyRun) {
    const auto record{Operation(2, Record(0, {Load(12)}))};
    Kernel by_operation{
        record + Operation(1, Load(12)) + Operation(2, Replay(0, 1)) + Operation(1, Read(12)) + kReturn.str()};
    EXPECT_EQ(by_operation.RegisterUses().back(), "violated");
    EXPECT_EQ(by_operation.Contradictions(), Outcomes{});
    Kernel by_kernel{record + Operation(1, Load(12)) + Replay(0, 1) + Operation(1, Read(12)) + kReturn.str()};
    EXPECT_EQ(by_kernel.RegisterUses().back(), "undecided");
    EXPECT_EQ(by_kernel.Contradictions(), Outcomes{});
}

TEST(Replays, AreOnlyCertainForOwnRecordings) {
    const auto on_one_path{[](const std::string& statements) {
        return "%is_set = icmp eq i32 %a, 0\nbr i1 %is_set, label %some, label %all\nsome:\n" + statements +
               "br label %all\nall:\n";
    }};
    Kernel loads{
        on_one_path(Operation(1, Record(0, {Load(12)}))) + Operation(2, Load(12)) + Operation(1, Replay(0, 1)) +
        Operation(2, Read(12)) + kReturn.str()};
    EXPECT_EQ(loads.RegisterUses(), (Outcomes{"undecided", "undecided"}));
    EXPECT_EQ(loads.Contradictions(), Outcomes{});
    Kernel same_scope{
        on_one_path(Operation(1, Record(0, {Load(12)}))) + Operation(2, Load(12)) +
        Operation(1, Replay(0, 1) + Read(12)) + kReturn.str()};
    EXPECT_EQ(same_scope.RegisterUses(), (Outcomes{"undecided", "undecided"}));
    EXPECT_EQ(same_scope.Contradictions(), Outcomes{});
    Kernel reads{
        Operation(1, Record(0, {Read(12)})) + Operation(2, Record(0, {Nop()}) + Load(12)) + Operation(1, Replay(0, 1)) +
        kReturn.str()};
    EXPECT_EQ(reads.RegisterUses(), Outcomes{"violated"});
    EXPECT_EQ(reads.Contradictions(), Outcomes{});
}

TEST(Replays, MayLoadWhatTheyReadLater) {
    Kernel kernel{Operation(1, Record(0, {Load(12), Read(12)}) + Replay(0, 2)) + kReturn.str()};
    EXPECT_NE(kernel.RegisterUses(), Outcomes{"violated"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(Recordings, MayBeReplacedByWhatIsNotKnown) {
    constexpr unsigned kRecordOne{0x04000011};
    const auto record{Record(0, {Read(12)})};
    const auto word{
        "%is_set = icmp eq i32 %a, 0\n%word = select i1 %is_set, i32 " + std::to_string(kNopWord) + ", i32 " +
        std::to_string(kRecordOne) + "\n"};
    const auto templates{
        Template({1, 1, kRecordOne, kNopWord, kNopWord, kNopWord, kNopWord, kNopWord, kNopWord}) +
        Issue(std::to_string(0x01800000))};
    for (const auto& init :
         {Operation(1, record) + "call i32 @next_value()\n",
          word + Operation(1, record + Issue("%word") + Nop()),
          Operation(1, record + templates)}) {
        Kernel kernel{init + Operation(2, Load(12)) + Operation(1, Replay(0, 1)) + kReturn.str()};
        EXPECT_EQ(kernel.RegisterUses().back(), "undecided");
        EXPECT_EQ(kernel.Contradictions(), Outcomes{});
    }
}

TEST(MacroOperations, MayBeReplacedByAnOpaqueCall) {
    constexpr unsigned kRead{0x840c9900};
    const auto init{Template({1, 1, kNopWord, kNopWord, kNopWord, kRead, kNopWord, kRead, kRead})};
    Kernel kernel{
        Operation(1, init) + "call i32 @next_value()\n" + Operation(2, Load(12)) +
        Operation(1, Issue(std::to_string(0x01800000))) + kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), Outcomes{"undecided"});
}

TEST(Recordings, MayBeReplacedByTheCompiler) {
    const std::string compiled{"call void @__builtin_rvtt_sfpmul(ptr sret(i32) @vector)\n"};
    const auto init{Operation(1, Record(0, {Nop()}))};
    const auto run{Operation(1, Replay(0, 1)) + kReturn.str()};
    Kernel lost{init + Operation(2, compiled) + run};
    EXPECT_EQ(lost.RegisterUses(), Outcomes{"undecided"});
    EXPECT_EQ(lost.Contradictions(), Outcomes{});
    Kernel repeated{init + Operation(2, compiled) + init + run};
    EXPECT_EQ(repeated.RegisterUses(), Outcomes{"satisfied"});
    EXPECT_EQ(repeated.Contradictions(), Outcomes{});
}

TEST(Recordings, KeepWordsThatAlsoRunAtOnce) {
    constexpr unsigned kRecordAndExecute{0x04000013};
    const auto init{Load(12) + Issue(std::to_string(kRecordAndExecute)) + Read(12)};
    Kernel kernel{Operation(1, init) + Operation(2, LoadNumber(12, 1)) + Operation(1, Replay(0, 1)) + kReturn.str()};
    EXPECT_EQ(kernel.RegisterUses(), Outcomes{"violated"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

TEST(UndescribedFunctions, MayStateWhatIsUnsetInsideAnOperation) {
    Kernel kernel{
        Operation(1, "call void @Unsupported()\n") + "call void @Execute.OperationFpuDatacopy.3(i32 1, i32 1)\n" +
        kReturn.str()};
    EXPECT_EQ(kernel.Verdicts("Execute"), Outcomes{"undecided"});
    EXPECT_EQ(kernel.Contradictions(), Outcomes{});
}

}  // namespace
}  // namespace tt::lint::soundness
