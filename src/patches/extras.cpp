// SPDX-License-Identifier: GPL-2.0-or-later
#include "patches/extras.h"
#include "orbis/internals/audio/audioout.h"

#include <algorithm>
#include <atomic>
#include <format>
#include <mutex>
#include <stdexcept>

#include <SDL3/SDL_hints.h>

#include "main/host.h"
#include "ui/imgui_core.h"
#include "main/config.h"

namespace Fastnation::Extras {
namespace {

std::atomic<u32> g_vibration{100};
std::atomic<bool> g_controller_in_background{false};
std::atomic<u32> g_sharpness{0};
std::atomic<DlssPreset> g_preset{Config{}.dlss_preset};
std::mutex g_fsr_version_lock;
std::string g_fsr_version = Config{}.fsr_version;  // g_fsr_version_lock
std::atomic<u32> g_fsr_version_gen{0};

} // namespace

void LoadFromConfig(const Config& config) {
    SetVibration(config.vibration);
    SetPreset(config.dlss_preset);
    SetFsrVersion(config.fsr_version);
    SetSharpness(config.sharpness);
    Libraries::AudioOut::SetMuteInBackground(config.mute_in_background);
    SetControllerInBackground(config.controller_in_background);
    ImGui::Core::SetControllerPrompts(config.controller_prompts);
    ImGui::Core::SetKeepMouseCursorHidden(config.keep_mouse_cursor_hidden);
}

void WriteToConfig(Config& config) {
    config.vibration = Vibration();
    config.dlss_preset = Preset();
    config.fsr_version = FsrVersion();
    config.sharpness = Sharpness();
    config.mute_in_background = Libraries::AudioOut::MuteInBackground();
    config.controller_in_background = ControllerInBackground();
    config.controller_prompts = ImGui::Core::ControllerPrompts();
    config.keep_mouse_cursor_hidden = ImGui::Core::KeepMouseCursorHidden();
}

u32 Vibration() {
    return g_vibration.load(std::memory_order_relaxed);
}

void SetVibration(u32 percent) {
    g_vibration.store(std::min(percent, 100u), std::memory_order_relaxed);
}

bool ControllerInBackground() {
    return g_controller_in_background.load(std::memory_order_relaxed);
}

void SetControllerInBackground(bool enabled) {
    g_controller_in_background.store(enabled, std::memory_order_relaxed);
    SDL_SetHintWithPriority(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, enabled ? "1" : "0", SDL_HINT_OVERRIDE);
}

DlssPreset Preset() {
    return g_preset.load(std::memory_order_relaxed);
}

void SetPreset(DlssPreset preset) {
    g_preset.store(preset, std::memory_order_relaxed);
}

std::string FsrVersion() {
    std::scoped_lock lock(g_fsr_version_lock);
    return g_fsr_version;
}

void SetFsrVersion(std::string_view name) {
    std::scoped_lock lock(g_fsr_version_lock);
    g_fsr_version = name;
    g_fsr_version_gen.fetch_add(1, std::memory_order_release);
}

u32 Sharpness() {
    return g_sharpness.load(std::memory_order_relaxed);
}

void SetSharpness(u32 percent) {
    g_sharpness.store(percent, std::memory_order_relaxed);
}

u32 FsrVersionGeneration() {
    return g_fsr_version_gen.load(std::memory_order_acquire);
}

void Save() {
    static std::mutex mutex;
    std::scoped_lock lock(mutex);
    Config cfg;
    WriteToConfig(cfg);
    try {
        SaveExtrasConfig(PortDirectory() / PortDir::Settings / "config.cfg", cfg);
    } catch (const std::exception& error) {
        Log(std::format("Cannot save extras config: {}", error.what()));
    }
}

} // namespace Fastnation::Extras
