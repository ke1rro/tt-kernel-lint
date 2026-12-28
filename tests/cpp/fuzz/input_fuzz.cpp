#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

#include "llvm/ADT/IntrusiveRefCntPtr.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/capture.hpp"
#include "ttkl/contract/contract_library.hpp"
#include "ttkl/contract/hardware_effect.hpp"
#include "ttkl/sfpi_toolchain.hpp"
#include "ttkl/target_profile.hpp"
#include "ttkl/translator.hpp"

namespace {

using tt::lint::contract::Architecture;

void Require(const bool holds) {
    if (!holds) {
        std::abort();
    }
}

const tt::lint::SfpiToolchain& Toolchain() {
    static const auto& verified{tt::lint::WormholeSfpiProfile()};
    static const tt::lint::ToolchainProfile profile{
        verified.name, verified.sfpi_version, verified.compiler, verified.cpus, verified.macro_overrides, {}, {}};
    static const tt::lint::SfpiToolchain toolchain{[] {
        const std::string root{"/sfpi/"};
        const std::string compiler{root + "compiler/bin/" + std::string{verified.compiler}};
        const auto files{llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>()};
        files->addFile(compiler, 0, llvm::MemoryBuffer::getMemBuffer(""));
        for (const auto& cpu : verified.cpus) {
            for (const auto directory : cpu.system_include_directories) {
                files->addFile(root + std::string{directory} + "/file", 0, llvm::MemoryBuffer::getMemBuffer(""));
            }
        }
        return llvm::cantFail(tt::lint::SfpiToolchain::OpenForCompiler(compiler, profile, *files));
    }()};
    return toolchain;
}

void ReadLog(const llvm::StringRef text) {
    llvm::SmallString<128> path;
    int descriptor{0};
    Require(!llvm::sys::fs::createTemporaryFile("ttkl-input-fuzz", "log", descriptor, path));
    const llvm::FileRemover remover{path};
    llvm::raw_fd_ostream{descriptor, true} << text;
    auto contexts{tt::lint::ReadCaptureLog(path, {})};
    if (!contexts) {
        Require(!llvm::toString(contexts.takeError()).empty());
        return;
    }
    for (const auto& context : *contexts) {
        auto translated{tt::lint::TranslateSfpiCommand(context, Toolchain())};
        if (!translated) {
            Require(!llvm::toString(translated.takeError()).empty());
        }
    }
}

void ReadContracts(const llvm::StringRef text) {
    auto library{tt::lint::contract::ContractLibrary::Parse("input", text)};
    if (!library) {
        Require(!llvm::toString(library.takeError()).empty());
    }
}

void DecodeWords(llvm::StringRef bytes) {
    while (bytes.size() >= 2 * sizeof(std::uint32_t)) {
        tt::lint::contract::InstructionWord word;
        std::memcpy(&word.known, bytes.data(), sizeof(word.known));
        std::memcpy(&word.bits, bytes.data() + sizeof(word.known), sizeof(word.bits));
        word.bits &= word.known;
        for (const auto architecture : {Architecture::kWormhole, Architecture::kBlackhole}) {
            llvm::SmallVector<tt::lint::contract::HardwareEffect, 4> effects;
            const bool is_assigned{tt::lint::contract::AppendInstructionEffects(word, architecture, effects)};
            Require(is_assigned || effects.size() == 1);
            for (const auto& effect : effects) {
                Require(!effect.value || (*effect.value & ~effect.mask) == 0);
                Require(!effect.is_certain || effect.address.has_value());
            }
        }
        bytes = bytes.drop_front(2 * sizeof(std::uint32_t));
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* const data, const std::size_t size) {
    const llvm::StringRef input{reinterpret_cast<const char*>(data), size};
    if (input.empty()) {
        return 0;
    }
    switch (input.front()) {
        case 'L': ReadLog(input.drop_front()); break;
        case 'C': ReadContracts(input.drop_front()); break;
        case 'W': DecodeWords(input.drop_front()); break;
        default: return -1;
    }
    return 0;
}
