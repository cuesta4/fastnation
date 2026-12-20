// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <span>
struct SDL_Window;
union SDL_Event;
struct VkCommandBuffer_T;
struct VkQueue_T;
struct ImGui_ImplVulkan_PipelineInfo;
struct SDL_Gamepad;
namespace Fastnation { enum class PromptStyle; }
namespace ImGui::Core {
// `aspect`: the game's (width / height); the UI is laid out in that shape, letterboxed in the window like the game.
void Initialize(SDL_Window* window, float aspect);
void SetMouseCursorHidden(bool hidden);
bool KeepMouseCursorHidden();
void SetKeepMouseCursorHidden(bool enabled);
bool ProcessEvent(const SDL_Event& event);
void NewFrame();
// Records the last UI frame into a dynamic rendering pass; `queue` is idled before textures are destroyed.
void Render(VkCommandBuffer_T* cmd, VkQueue_T* queue);
// The caller has idled the device before replacing the pipeline.
void UseSdrPipeline(const ImGui_ImplVulkan_PipelineInfo& info);
void AcquireGamepadInputCapture();
void ReleaseGamepadInputCapture();
bool IsGamepadInputCaptured();
Fastnation::PromptStyle ControllerPrompts();
void SetControllerPrompts(Fastnation::PromptStyle style);
enum class ControllerImage { DualShock, DualSense, XboxOne, XboxSeries, SwitchPro, Keyboard, Count };
struct Prompts { Fastnation::PromptStyle style; ControllerImage image; };
Prompts EffectivePrompts();
bool GamepadPrompts();
void SetPromptDevice(unsigned gamepad);  // the one just chosen (0: the keyboard), until another is used (event thread)
bool PlayStationPrompts();  // gamepad glyph style, including the gamepad bindings column
bool IsPlayStationGamepad(SDL_Gamepad* gamepad);
std::span<const unsigned char> CinzelBoldFont();  // the TTF bytes of the UI's Cinzel Bold
void DrawLayers();
bool MustKeepDrawing();
}
