// SPDX-License-Identifier: GPL-2.0-or-later
#include "patches/memory_patcher.h"
#include "debug/debug.h"
#include "main/host.h"
#include "orbis/core/loader/elf.h"
#include "orbis/core/memory.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <deque>
#include <format>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace Fastnation {
namespace {
// Every applied patch, for tools/dnscope: it lists them and writes `expected` or `replacement` back to turn one off or on.
struct PatchRecord {
    u64 rva;
    u64 size;
    const u8* expected;
    const u8* replacement;
    const char* source;
};
std::mutex patch_table_mutex;
std::deque<MemoryPatch> applied_patches;  // stable addresses for the records' byte pointers
std::vector<PatchRecord> patch_records;

} // namespace
} // namespace Fastnation

#ifdef _WIN32
#define FASTNATION_EXPORT extern "C" __declspec(dllexport)
#else
#define FASTNATION_EXPORT extern "C" __attribute__((visibility("default")))
#endif
// Applied patches (rva relative to the EBOOT base); the array is valid until the next batch is applied.
FASTNATION_EXPORT const Fastnation::PatchRecord* fastnation_patches(u64* count) {
    std::scoped_lock lock(Fastnation::patch_table_mutex);
    *count = Fastnation::patch_records.size();
    return Fastnation::patch_records.data();
}

namespace Fastnation {
void MemoryPatcher::Apply(std::span<const MemoryPatch> patches, const char* source) {
    for (size_t i = 0; i < patches.size(); ++i) {
        const auto& p = patches[i];
        if (p.expected.empty() || p.expected.size() != p.replacement.size() ||
            !module.Contains(p.rva, p.expected.size()))
            throw std::runtime_error("Invalid patch range");
        if (std::memcmp(reinterpret_cast<const void*>(module.GetBaseAddress() + p.rva),
                        p.expected.data(), p.expected.size()))
            throw std::runtime_error("Patch original bytes do not match");
        for (size_t j = 0; j < i; ++j) {
            const auto& other = patches[j];
            if (p.rva < other.rva + other.expected.size() && other.rva < p.rva + p.expected.size())
                throw std::runtime_error("Overlapping patches");
        }
    }
    // Startup-only: write the loader's backing allocation without changing guest permissions.
    try {
        for (const auto& p : patches)
            if (!module.memory->TryWriteBacking(reinterpret_cast<void*>(module.GetBaseAddress() + p.rva),
                                                 p.replacement.data(), p.replacement.size()))
                throw std::runtime_error("Patch range has no writable loader backing");
#ifdef _WIN32
        if (!FlushInstructionCache(GetCurrentProcess(), nullptr, 0))
            throw std::runtime_error(HostError("Publish memory patches"));
#endif
    } catch (...) {
        for (const auto& p : patches)
            module.memory->TryWriteBacking(reinterpret_cast<void*>(module.GetBaseAddress() + p.rva),
                                            p.expected.data(), p.expected.size());
#ifdef _WIN32
        FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
#endif
        throw;
    }
    if (!Fastnation::DebugEnabled()) return;  // the table serves tools/dnscope in debug runs
    std::scoped_lock lock(patch_table_mutex);
    for (const auto& p : patches) {
        const auto& kept = applied_patches.emplace_back(p);
        patch_records.push_back({kept.rva, kept.expected.size(), kept.expected.data(), kept.replacement.data(), source});
    }
}

EbootVersion IdentifyEboot(const std::filesystem::path& path) {
    struct Site {
        u64 rva;
        std::array<u8, 5> bytes;
        u32 size;
    };
    Core::Loader::Elf elf;
    elf.Open(path);
    if (!elf.IsElfFile()) return EbootVersion::Unsupported;
    const auto headers = elf.GetProgramHeader();
    const auto matches = [&](std::span<const Site> sites) {
        return std::ranges::all_of(sites, [&](const Site& s) {
            const auto h = std::ranges::find_if(headers, [&](const auto& h) {
                return h.p_type == PT_LOAD && s.rva >= h.p_vaddr && s.rva + s.size <= h.p_vaddr + h.p_filesz;
            });
            std::array<u8, 5> got{};
            if (h == headers.end()) return false;
            elf.LoadSegment(reinterpret_cast<u64>(got.data()), h->p_offset + (s.rva - h->p_vaddr), s.size);
            return std::memcmp(got.data(), s.bytes.data(), s.size) == 0;
        });
    };
    // Dead Nation 1.03: frame count, resolution hook, lighting limit and Options' audio label lookup.
    const auto dead_nation = [&](u64 frames, u64 resolution, u64 lighting, u64 menu_call, u8 displacement) {
        const Site sites[]{{frames, {0x2c, 0x01, 0x00, 0x00}, 4},
                           {resolution, {0x49, 0x8b, 0x06, 0x49, 0x89}, 5},
                           {lighting, {0x41, 0x83, 0xff, 0x07}, 4},
                           {menu_call, {0xe8, displacement, 0x04, 0xea, 0xff}, 5}};
        return matches(sites);
    };
    if (dead_nation(0x44ff61, 0xc88010, 0x45a892, 0xe56b9f, 0xdc)) return EbootVersion::DeadNationCusa00236;
    if (dead_nation(0x450001, 0xc88240, 0x45a932, 0xe56dff, 0xac)) return EbootVersion::DeadNationCusa00176;
    return EbootVersion::Unsupported;
}

}
