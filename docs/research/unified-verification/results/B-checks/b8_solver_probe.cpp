#include <atomic>
#include <chrono>
#include <memory>

#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include "solver.hpp"

namespace {

using Clock = std::chrono::steady_clock;

Clock::time_point FencedNow() {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    const auto now{Clock::now()};
    std::atomic_thread_fence(std::memory_order_seq_cst);
    return now;
}

std::string Text(const ttc::AbstractValue value) {
    std::string text;
    llvm::raw_string_ostream stream{text};
    if (value.symbol != nullptr) {
        value.symbol->printAsOperand(stream, false);
    } else {
        stream << (value.kind == ttc::AbstractValue::Kind::kUnknown ? "unknown " : "") << value.bits;
    }
    return text;
}

llvm::json::Object Probe(llvm::Function& kernel) {
    ttc::Names names;
    const auto start{FencedNow()};
    const auto result{ttc::Solve(kernel, names, {})};
    const double seconds{std::chrono::duration<double>(FencedNow() - start).count()};
    llvm::json::Array sites;
    for (const auto& site : result.sites) {
        sites.push_back(
            llvm::json::Object{
                {"kind", static_cast<int>(site.hook->kind)},
                {"satisfied", site.satisfied},
                {"violated", site.violated},
                {"undecided", site.undecided},
                {"last_iteration", site.witness.in_last_iteration},
                {"expected", Text(site.witness.expected)},
                {"actual", Text(site.witness.actual)}});
    }
    return llvm::json::Object{
        {"sites", std::move(sites)},
        {"opaque_calls", result.opaque_calls.size()},
        {"max_partitions", result.max_partitions},
        {"seconds", seconds}};
}

}  // namespace

int main(const int argc, const char* const* const argv) {
    if (argc != 2) {
        llvm::errs() << "usage: b8_solver_probe KERNELS.ll\n";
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
        if (!function.isDeclaration() && !function.getName().starts_with("_Z")) {
            output[function.getName()] = Probe(function);
        }
    }
    llvm::outs() << llvm::json::Value(std::move(output)) << '\n';
    return 0;
}
