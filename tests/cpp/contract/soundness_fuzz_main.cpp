#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/DebugInfo.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Utils/Cloning.h"

#include "soundness_checker.hpp"
#include "soundness_generator.hpp"
#include "soundness_markers.hpp"
#include "soundness_reducer.hpp"

namespace {

using tt::lint::soundness::Coverage;
using tt::lint::soundness::Defect;
using tt::lint::soundness::DefectKind;
using tt::lint::soundness::FindDefects;
using tt::lint::soundness::GeneratedCase;
using tt::lint::soundness::PrintWithShortNames;
using tt::lint::soundness::ProbeSettings;

llvm::cl::opt<std::uint64_t> seeds{"seeds", llvm::cl::desc("Number of functions"), llvm::cl::init(1000)};
llvm::cl::opt<std::uint64_t> first{"first", llvm::cl::desc("First seed"), llvm::cl::init(0)};
llvm::cl::opt<unsigned> jobs{"jobs", llvm::cl::desc("Parallel processes"), llvm::cl::init(1)};
llvm::cl::opt<unsigned> runs{"runs", llvm::cl::desc("Exhaustive and random runs per function"), llvm::cl::init(512)};
llvm::cl::opt<unsigned> seconds{"seconds-per-seed", llvm::cl::desc("Seconds allowed for one seed"), llvm::cl::init(60)};
llvm::cl::opt<unsigned> stop_after{"stop-after-defects", llvm::cl::desc("Stop a process after this many defects")};
llvm::cl::opt<std::string> input{
    "input", llvm::cl::desc("Check the function in this file instead of generated ones. Markers have short names")};
llvm::cl::opt<unsigned> partition_limit{
    "partition-limit", llvm::cl::desc("Solver option for --input"), llvm::cl::init(64)};
llvm::cl::opt<bool> path_insensitive{"path-insensitive", llvm::cl::desc("Ignore branch conditions in the solver")};
llvm::cl::opt<bool> reduce{"reduce", llvm::cl::desc("Shrink each function with a wrong verdict")};
llvm::cl::opt<bool> data_registers{
    "data-registers",
    llvm::cl::desc("Generate uses of LReg[0] to LReg[7]"),
    llvm::cl::init(tt::lint::soundness::TracksDataRegisters())};
llvm::cl::opt<bool> print_function{"print", llvm::cl::desc("Print the generated functions and their verdicts")};

/** Results of one worker process, in memory that it shares with its parent. */
struct Progress {
    std::uint64_t seed;
    std::uint64_t finished;
    std::uint64_t functions;
    std::uint64_t unsupported;
    std::uint64_t defects;
    std::uint64_t crashes;
    std::uint64_t kinds[5];
    Coverage coverage;
};

ProbeSettings Effort(const std::uint64_t seed) {
    constexpr std::size_t kSteps{4096};
    return {runs, runs, kSteps, seed, tt::lint::soundness::TracksDataRegisters()};
}

void PrintNames(const llvm::StringRef title, const std::set<std::string>& names) {
    if (!names.empty()) {
        llvm::outs() << "    " << title << ": " << llvm::join(names, ", ") << '\n';
    }
}

void PrintDefect(const std::uint64_t seed, const GeneratedCase& sample, const Defect& defect) {
    llvm::outs() << "seed " << seed << ": " << Describe(defect.kind) << " " << defect.obligation
                 << "\n  options: partition_limit=" << sample.solver.partition_limit
                 << " path_sensitive=" << sample.solver.is_path_sensitive << " passes='" << sample.passes
                 << "'\n  choices:";
    constexpr std::size_t kShown{40};
    for (const auto choice : llvm::ArrayRef(defect.choices).take_front(kShown)) {
        llvm::outs() << ' ' << choice;
    }
    llvm::outs() << (defect.choices.size() > kShown ? " ...\n" : "\n");
    llvm::outs() << "  site:" << *defect.site << '\n';
}

void PrintReduced(const std::uint64_t seed, const GeneratedCase& sample, const DefectKind kind) {
    auto solver{sample.solver};
    auto effort{Effort(seed)};
    constexpr std::size_t kFewRuns{64};
    constexpr std::size_t kFewSteps{512};
    const auto is_wrong{[&](llvm::Function& function) {
        auto defects{FindDefects(function, solver, effort)};
        if (!defects) {
            llvm::consumeError(defects.takeError());
            return false;
        }
        return llvm::any_of(*defects, [&](const Defect& defect) { return defect.kind == kind; });
    }};
    solver = {};
    if (!is_wrong(*sample.function)) {
        solver = sample.solver;
    }
    effort = {kFewRuns, kFewRuns, kFewSteps, seed, effort.tracks_data_registers};
    if (!is_wrong(*sample.function)) {
        effort = Effort(seed);
    }
    const auto reduced{tt::lint::soundness::Reduce(*sample.function, is_wrong)};
    const auto described{llvm::CloneModule(*reduced)};
    llvm::StripDebugInfo(*described);
    const auto brief{PrintWithShortNames(*described)};
    auto& function{*llvm::find_if_not(*described, [](const llvm::Function& other) { return other.isDeclaration(); })};
    tt::lint::soundness::DescribeScopes(function);
    llvm::outs() << "reduced (partition_limit=" << solver.partition_limit
                 << " path_sensitive=" << solver.is_path_sensitive << "):\n"
                 << (is_wrong(function) ? brief : PrintWithShortNames(*reduced)) << '\n';
}

GeneratedCase ReadInput() {
    const auto buffer{llvm::MemoryBuffer::getFileOrSTDIN(input)};
    if (!buffer) {
        llvm::report_fatal_error("cannot read the input");
    }
    GeneratedCase sample;
    sample.context = std::make_unique<llvm::LLVMContext>();
    sample.module = tt::lint::soundness::ParseWithShortNames(*sample.context, (*buffer)->getBuffer());
    for (auto& function : *sample.module) {
        sample.function = function.isDeclaration() ? sample.function : &function;
    }
    sample.solver.partition_limit = partition_limit;
    return sample;
}

void CheckSeed(const std::uint64_t seed, Progress& progress) {
    auto sample{input.empty() ? tt::lint::soundness::Generate(seed, data_registers) : ReadInput()};
    sample.solver.is_path_sensitive &= !path_insensitive;
    ++progress.functions;
    if (print_function) {
        llvm::outs() << PrintWithShortNames(*sample.module);
        for (const auto& verdict : tt::lint::soundness::RunSolver(*sample.function, sample.solver).sites) {
            llvm::outs() << *verdict.site << "\n    satisfied " << verdict.satisfied << " violated " << verdict.violated
                         << " undecided " << verdict.undecided << " silenced " << verdict.silenced << '\n';
            PrintNames("violated", verdict.violated_obligations);
            PrintNames("open", verdict.open_obligations);
        }
    }
    auto defects{FindDefects(*sample.function, sample.solver, Effort(seed), &progress.coverage)};
    if (!defects) {
        ++progress.unsupported;
        const auto reason{toString(defects.takeError())};
        if (print_function) {
            llvm::outs() << reason << '\n';
        }
        return;
    }
    progress.defects += defects->empty() ? 0 : 1;
    for (const auto& defect : *defects) {
        ++progress.kinds[static_cast<std::size_t>(defect.kind)];
        PrintDefect(seed, sample, defect);
    }
    if (reduce && !defects->empty()) {
        PrintReduced(seed, sample, defects->front().kind);
    }
    llvm::outs().flush();
}

void Work(Progress& progress) {
    for (; progress.seed < first + seeds; progress.seed += jobs) {
        alarm(seconds);
        CheckSeed(progress.seed, progress);
        if (stop_after != 0 && progress.defects >= stop_after) {
            break;
        }
    }
    alarm(0);
    progress.finished = 1;
}

pid_t Start(Progress& progress) {
    llvm::outs().flush();
    const auto child{fork()};
    if (child == 0) {
        Work(progress);
        llvm::outs().flush();
        std::_Exit(0);
    }
    return child;
}

void PrintSummary(const Progress& total) {
    llvm::outs() << "functions " << total.functions << ", unsupported " << total.unsupported << ", wrong "
                 << total.defects << ", crashed or timed out " << total.crashes << '\n';
    for (std::size_t kind{0}; kind < std::size(total.kinds); ++kind) {
        llvm::outs() << "  " << Describe(static_cast<DefectKind>(kind)) << ' ' << total.kinds[kind] << '\n';
    }
    const auto& coverage{total.coverage};
    llvm::outs() << "runs " << coverage.runs << " (discarded " << coverage.discarded_runs << "), visits "
                 << coverage.visits << ", violations " << coverage.violations << "\nsites: satisfied "
                 << coverage.satisfied_sites << ", violated " << coverage.definite_sites << ", open "
                 << coverage.open_sites << ", silenced " << coverage.silenced_sites << ", last-iteration claims "
                 << coverage.last_iteration_claims
                 << "\nfunctions with all inputs enumerated: " << coverage.exhaustive_functions << '\n';
}

}  // namespace

int main(const int argc, const char* const* const argv) {
    llvm::cl::ParseCommandLineOptions(argc, argv, "Compares the contract solver with a reference interpreter\n");
    if (!input.empty()) {
        seeds = 1;
        jobs = 1;
    }
    const std::size_t size{sizeof(Progress) * jobs};
    auto* const shared{mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0)};
    if (shared == MAP_FAILED) {
        std::perror("mmap");
        return 2;
    }
    auto* const progress{static_cast<Progress*>(shared)};
    std::map<pid_t, unsigned> running;
    for (unsigned worker{0}; worker < jobs; ++worker) {
        progress[worker] = {};
        progress[worker].seed = first + worker;
        running[Start(progress[worker])] = worker;
    }
    while (!running.empty()) {
        int status{0};
        const auto child{wait(&status)};
        const auto found{running.find(child)};
        if (found == running.end()) {
            continue;
        }
        const auto worker{found->second};
        running.erase(found);
        auto& state{progress[worker]};
        if (state.finished == 0) {
            const bool is_timeout{WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM};
            llvm::outs() << "seed " << state.seed << ": " << (is_timeout ? "timeout" : "crash") << '\n';
            ++state.crashes;
            state.seed += jobs;
            running[Start(state)] = worker;
        }
    }
    Progress total{};
    for (unsigned worker{0}; worker < jobs; ++worker) {
        const auto& state{progress[worker]};
        total.functions += state.functions;
        total.unsupported += state.unsupported;
        total.defects += state.defects;
        total.crashes += state.crashes;
        total.coverage += state.coverage;
        for (std::size_t kind{0}; kind < std::size(total.kinds); ++kind) {
            total.kinds[kind] += state.kinds[kind];
        }
    }
    PrintSummary(total);
    return total.defects + total.crashes == 0 ? 0 : 1;
}
