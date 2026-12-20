// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "main/config.h"
#include "orbis/core/module.h"

namespace Fastnation {
struct MemoryPatch {
    u64 rva{};
    std::vector<u8> expected;
    std::vector<u8> replacement;
};
class MemoryPatcher {
public:
    explicit MemoryPatcher(Core::Module& module) : module(module) {}
    // `source` names the batch in the applied-patch table (fastnation_patches) that live tools read and toggle.
    void Apply(std::span<const MemoryPatch> patches, const char* source = "");
private:
    Core::Module& module;
};
// The eboot build found at the path, identified by the original bytes of its patch sites and
// checked before the window opens; each Dead Nation build carries its own patch list (deadnation_patches.cpp).
enum class EbootVersion { Unsupported, DeadNationCusa00236, DeadNationCusa00176 };
EbootVersion IdentifyEboot(const std::filesystem::path& path);
}
