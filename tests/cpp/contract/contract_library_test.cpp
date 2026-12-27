#include <string>

#include "gtest/gtest.h"
#include "llvm/Support/Error.h"

#include "ttkl/contract/contract_library.hpp"

namespace tt::lint::contract {
namespace {

std::string ErrorOf(const std::string& contracts) {
    auto library{ContractLibrary::Parse("extra.yaml", contracts)};
    return library ? std::string{} : llvm::toString(library.takeError());
}

TEST(ContractLibraryTest, RejectsDeepNestingInsteadOfOverflowingTheStack) {
    constexpr std::size_t kDepth{100'000};
    std::string sequences;
    for (std::size_t depth{0}; depth < kDepth; ++depth) {
        sequences += "- ";
    }
    EXPECT_NE(ErrorOf(std::string(kDepth, '[')).find("nested deeper"), std::string::npos);
    EXPECT_NE(ErrorOf(sequences).find("nested deeper"), std::string::npos);
    EXPECT_EQ(ErrorOf("declarations: ['struct A { int b[2]; };']"), "");
}

TEST(ContractLibraryTest, InitDependencyNamesTheUnitOfItsFields) {
    const std::string entry{"init_dependencies: [{operations: [OperationUnpackUnary], reason: unused, fields: "};
    EXPECT_NE(ErrorOf(entry + "[Unpack::InputFormatA, OutputFormatA]}]").find("needs its unit"), std::string::npos);
    EXPECT_EQ(ErrorOf(entry + "[Unpack::InputFormatA]}]"), "");
}

}  // namespace
}  // namespace tt::lint::contract
