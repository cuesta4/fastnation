// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "main/config.h"
#include "orbis/common/types.h"

namespace Fastnation::Extras {

void LoadFromConfig(const Config& config);
void WriteToConfig(Config& config);

u32 Vibration();
void SetVibration(u32 percent);
// Keeps the gamepad input flowing while the window is unfocused, applied live through SDL's joystick hint.
bool ControllerInBackground();
void SetControllerInBackground(bool enabled);
// The DLAA/DLSS preset, applied live: the renderer recreates its NGX feature at the next evaluation.
DlssPreset Preset();
void SetPreset(DlssPreset preset);
// The FSR SDK provider version name ("auto": the SDK's choice), applied live like the preset. The generation
// changes with each Set, so the renderer re-reads the name only then.
std::string FsrVersion();
void SetFsrVersion(std::string_view name);
u32 FsrVersionGeneration();
// Sharpening of the 3D scene in percent (SharpnessLevels, 0 is off), applied live.
u32 Sharpness();
void SetSharpness(u32 percent);

void Save();

} // namespace Fastnation::Extras
