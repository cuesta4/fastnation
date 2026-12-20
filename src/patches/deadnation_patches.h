// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "main/config.h"
#include "orbis/core/module.h"
#include "patches/memory_patcher.h"

namespace Fastnation {
// Startup EBOOT patches for Dead Nation.
void ApplyDeadNationPatches(Core::Module& eboot, const Config& config, EbootVersion version);
// Logs once at boot whether the DLSS and FSR libraries were found.
void LogUpscalerLibraries();
// The game's button icons follow the device and the bindings, and its menus have fixed keys.
void AddDeadNationPrompts(std::vector<MemoryPatch>& patches, Core::Module& eboot, EbootVersion version);
void AddDeadNationMenu(std::vector<MemoryPatch>& patches, Core::Module& eboot, const Config& config, EbootVersion version);
// The game's own text language: its index in the game's order (DK first), past the last one for English.
int DeadNationTextLanguage();
}
