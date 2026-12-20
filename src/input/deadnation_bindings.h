// SPDX-License-Identifier: GPL-2.0-or-later
// Dead Nation's controls: the game keeps its own layout, and input_config/deadnation.ini translates to it.
#pragma once

#include <array>
#include <filesystem>
#include <iterator>
#include <memory>
#include <string>
#include <SDL3/SDL_gamepad.h>

namespace Input::DeadNation {

// An output the game reads and the default key or mouse button for it; the pad's default is the output itself. The first
// four are the keyboard's movement (the pad's sticks are not remapped), the rest the controller screen's rows in order.
struct Action { const char *output, *key; };
inline constexpr Action actions[]{
    {"axis_left_y_minus", "w"}, {"axis_left_x_minus", "a"}, {"axis_left_y_plus", "s"}, {"axis_left_x_plus", "d"},
    {"r1", "leftbutton"}, {"r3", "r"}, {"l1", "space"}, {"l2", "lshift"}, {"r2", "rightbutton"},
    {"pad_left", "left"}, {"pad_right", "right"}, {"pad_up", "up"}, {"pad_down", "down"},
    {"cross", "kp2"}, {"circle", "kp6"}, {"square", "kp4"}, {"triangle", "kp8"}};
inline constexpr int Count = int(std::size(actions)), FirstButton = 4;

struct Bindings {
    std::array<std::string, Count> keys;                 // player 1's keyboard and mouse
    std::array<std::array<std::string, Count>, 2> pads;  // each player's gamepad
};

inline bool enabled;  // the game is Dead Nation
// The game's menus have their own fixed keys (patches/deadnation_prompts.cpp): the bindings only act in gameplay.
inline bool fixed_menus;
void Enable();        // before the input config is first read
std::shared_ptr<const Bindings> Published();  // the bindings in use (any thread; null before the first read)
// Everything below belongs to the event thread.
const Bindings& Current();
std::filesystem::path Load();  // reads the file, writing it first if there is none
void Save();                   // writes it and has the event loop read it again
void Reset(int player, bool keyboard);
void Assign(int player, bool keyboard, int action, const std::string& token);  // trades with whoever had the token
std::string HeldInput(SDL_Gamepad* pad);  // an input held now on the gamepad, or (null) on the keyboard and mouse

}  // namespace Input::DeadNation
