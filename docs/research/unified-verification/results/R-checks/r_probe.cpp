#include <chrono>

#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include "solver.hpp"

namespace {

unsigned OutermostLine(const llvm::Instruction& site) {
    const llvm::DILocation* place{site.getDebugLoc()};
    while (place != nullptr && place->getInlinedAt() != nullptr) {
        place = place->getInlinedAt();
    }
    return place != nullptr ? place->getLine() : 0;
}

llvm::json::Object Probe(llvm::Function& kernel) {
    ttc::Names names;
    const auto start{std::chrono::steady_clock::now()};
    const auto result{ttc::Solve(kernel, names, {})};
    const std::chrono::duration<double> elapsed{std::chrono::steady_clock::now() - start};
    llvm::json::Array sites;
    for (const auto& site : result.sites) {
        sites.push_back(
            llvm::json::Object{
                {"line", OutermostLine(*site.hook->site)},
                {"kind", static_cast<int>(site.hook->kind)},
                {"satisfied", site.satisfied},
                {"violated", site.violated},
                {"undecided", site.undecided},
                {"last_iteration", site.witness.in_last_iteration}});
    }
    llvm::json::Array gaps;
    for (const auto& gap : result.contract_gaps) {
        gaps.push_back(
            llvm::json::Object{
                {"undeclared_uses", gap.undeclared_uses},
                {"undeclared_loads", gap.undeclared_loads},
                {"unordered", gap.unordered}});
    }
    return llvm::json::Object{
        {"sites", std::move(sites)},
        {"gaps", std::move(gaps)},
        {"opaque_calls", llvm::json::Array(result.opaque_calls)},
        {"transfers", result.transfers},
        {"seconds", elapsed.count()}};
}

}  // namespace

int main(const int argc, const char* const* const argv) {
    if (argc != 2) {
        llvm::errs() << "usage: r_probe KERNELS.ll\n";
        return 2;
    }
    llvm::LLVMContext context;
    llvm::SMDiagnostic diagnostic;
    const auto module{llvm::parseIRFile(argv[1], diagnostic, context)};
    if (!module) {
        diagnostic.print(argv[0], llvm::errs());
        return 2;
    }
    llvm::json::Object output;
    for (auto& function : *module) {
        if (!function.isDeclaration() && function.getName().starts_with("k_")) {
            output[function.getName()] = Probe(function);
        }
    }
    llvm::outs() << llvm::json::Value(std::move(output)) << '\n';
    return 0;
}
