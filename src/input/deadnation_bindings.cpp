// SPDX-License-Identifier: GPL-2.0-or-later
#include "input/deadnation_bindings.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <mutex>
#include <SDL3/SDL.h>

#include "input/input_handler.h"
#include "input/input_mouse.h"
#include "orbis/common/path_util.h"
#include "orbis/common/util.h"

namespace Input::DeadNation {
namespace {
Bindings bindings;
std::mutex published_lock;
std::shared_ptr<const Bindings> published;

GameControllers& Controllers() { return *Common::Singleton<GameControllers>::Instance(); }
std::filesystem::path File() { return Common::FS::GetUserPath(Common::FS::PathType::UserDir) / "input_config" / "deadnation.ini"; }

void Write() {
    const auto path = File();
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::trunc);
    out << "# Dead Nation's controls, written by its controller screen.\n";
    if (Controllers().keyboard_player1) out << "# player1 = keyboard\n";
    out << "mouse_to_joystick = right\n";
    for (int i = 0; i < Count; ++i) out << actions[i].output << " = " << bindings.keys[i] << '\n';
    for (int player = 0; player < 2; ++player)
        for (int i = FirstButton; i < Count; ++i) out << actions[i].output << ':' << player + 1 << " = " << bindings.pads[player][i] << '\n';
    out << "# fixed\n";
    // The menus on the keyboard, the buttons no row has, and the sticks: each only while no row has taken its input.
    const auto add = [&](const auto& taken, const char* output, const std::string& suffix, const char* input) {
        if (!std::ranges::contains(taken, input)) out << output << suffix << " = " << input << '\n';
    };
    if (!fixed_menus) {
        add(bindings.keys, "cross", "", "enter");
        add(bindings.keys, "circle", "", "backspace");
    }
    add(bindings.keys, "options", "", "escape");
    for (int player = 0; player < 2; ++player) {
        const std::string suffix = fmt::format(":{}", player + 1);
        add(bindings.pads[player], "l3", suffix, "l3");
        add(bindings.pads[player], "options", suffix, "options");
        add(bindings.pads[player], "touchpad_right", suffix, "back");
        for (const char* axis : {"axis_left_x", "axis_left_y", "axis_right_x", "axis_right_y"}) out << axis << suffix << " = " << axis << '\n';
        for (const char* stick : {"leftjoystick", "rightjoystick"}) out << "analog_deadzone" << suffix << " = " << stick << ", 5, 127\n";
    }
}

void Publish() {
    auto now = std::make_shared<const Bindings>(bindings);
    std::scoped_lock lock(published_lock);
    published = std::move(now);
}
}  // namespace

void Enable() {
    enabled = true;
    EnableMouseAim();
}

const Bindings& Current() { return bindings; }
std::shared_ptr<const Bindings> Published() {
    std::scoped_lock lock(published_lock);
    return published;
}

void Reset(int player, bool keyboard) {
    for (int i = 0; i < Count; ++i) {
        if (keyboard) bindings.keys[i] = actions[i].key;
        else if (i >= FirstButton) bindings.pads[player][i] = actions[i].output;
    }
}

std::filesystem::path Load() {
    Reset(0, true), Reset(0, false), Reset(1, false);
    std::ifstream in(File());
    if (!in) {
        Write();
        Publish();
        return File();
    }
    Controllers().keyboard_player1 = false;
    bool rewrite = false;
    for (std::string line; std::getline(in, line);) {
        if (line.starts_with("# fixed")) {
            // A file from before the menus had their own keys sends Enter and Backspace to the game.
            while (fixed_menus && std::getline(in, line)) rewrite |= line.starts_with("cross = enter") || line.starts_with("circle = backspace");
            break;
        }
        if (line.starts_with("# player1 = keyboard")) Controllers().keyboard_player1 = true;
        std::erase_if(line, [](unsigned char c) { return std::isspace(c); });
        const size_t equal = line.find('=');
        if (line.starts_with('#') || equal == std::string::npos) continue;
        std::string output = line.substr(0, equal);
        const size_t colon = output.find(':');
        const int player = output.ends_with(":2");
        output.resize(std::min(output.size(), colon));
        const auto action = std::ranges::find_if(actions, [&](const Action& a) { return output == a.output; });
        if (action == std::end(actions)) continue;
        auto& slot = colon == std::string::npos ? bindings.keys : bindings.pads[player];
        slot[action - actions] = line.substr(equal + 1);
    }
    // The gamepads were handed out before this file was first read: player 1 on the keyboard holds none.
    if (Controllers().keyboard_player1) Controllers().SetPlayerGamepad(0, 0);
    in.close();
    if (rewrite) Write();
    Publish();
    return File();
}

void Save() {
    Write();
    SDL_Event reload{};
    reload.type = SDL_EVENT_RELOAD_INPUTS;
    SDL_PushEvent(&reload);
}

void Assign(int player, bool keyboard, int action, const std::string& token) {
    auto& slots = keyboard ? bindings.keys : bindings.pads[player];
    for (auto& other : slots)
        if (other == token) other = slots[action];
    slots[action] = token;
}

std::string HeldInput(SDL_Gamepad* pad) {
    if (pad) {
        for (const char* token : {"cross", "circle", "square", "triangle", "l1", "r1", "l3", "r3", "pad_up", "pad_down", "pad_left",
                                  "pad_right", "options"})
            if (SDL_GetGamepadButton(pad, SDL_GamepadButton(string_to_cbutton_map.at(token)))) return token;
        if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 16000) return "l2";
        if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 16000) return "r2";
        return {};
    }
    const SDL_MouseButtonFlags mouse = SDL_GetMouseState(nullptr, nullptr);
    constexpr const char* buttons[]{"leftbutton", "middlebutton", "rightbutton", "sidebuttonback", "sidebuttonforward"};  // SDL's order
    for (int i = 0; i < 5; ++i)
        if (mouse & SDL_BUTTON_MASK(i + 1)) return buttons[i];
    int count = 0;
    const bool* held = SDL_GetKeyboardState(&count);
    for (int code = 0; code < count; ++code) {
        if (!held[code]) continue;
        const SDL_Keycode key = SDL_GetKeyFromScancode(SDL_Scancode(code), SDL_KMOD_NONE, true);  // as key events carry it
        for (const auto& [name, value] : string_to_keyboard_key_map)
            if (value == key && !name.contains("button") && !name.starts_with("mouse") && name != "unmapped") return name;
    }
    return {};
}

}  // namespace Input::DeadNation
