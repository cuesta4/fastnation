// SPDX-License-Identifier: GPL-2.0-or-later
// Dead Nation's button icons and menu input. The game names every button by a character of its fonts: the port answers
// with its own icons (ui/deadnation_glyphs.h), those of the bindings in gameplay and those of fixed keys in the menus.
#include "patches/deadnation_patches.h"
#include "input/controller.h"
#include "input/deadnation_bindings.h"
#include "ui/deadnation_controls_ui.h"
#include "ui/deadnation_glyphs.h"
#include "ui/imgui_core.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>

namespace Fastnation {
namespace {
namespace Icons = DeadNationGlyphs;
using Icons::Shape;
using Input::DeadNation::Bindings;

constexpr u64 kTokenPlayer = 0x13b8b08;
uintptr_t base, icon_texts, settings_slot;

// The game's icons (the character U+FF00 + id) that stand for a button, and the bindings' output for it.
enum Id : u32 {
    Circle = 0x4b, Cross, Down, L1, L2, Left, LeftRight, Unused52, R1, R2, Right, Select, Square, Start, Triangle, Up, UpDown, DPad,
    L3 = 0x5e, LeftStick, R3, RightStick, TouchRight = 0x80, TapRight = 0x82
};
static_assert(Cross == 0x4c && R1 == 0x53 && Start == 0x58 && DPad == 0x5c && RightStick == 0x61);
constexpr std::pair<std::string_view, Id> outputs[]{
    {"cross", Cross}, {"circle", Circle}, {"square", Square}, {"triangle", Triangle}, {"l1", L1}, {"r1", R1}, {"l2", L2}, {"r2", R2},
    {"l3", L3}, {"r3", R3}, {"pad_up", Up}, {"pad_down", Down}, {"pad_left", Left}, {"pad_right", Right}, {"options", Start}};

Input::GameController& Controller(int player) { return *(*Common::Singleton<Input::GameControllers>::Instance())[player]; }

// The game's "enter button" setting: circle confirms and cross goes back.
bool ConfirmIsCircle() {
    void* const settings = *reinterpret_cast<void**>(settings_slot);
    if (!settings) return false;
    return reinterpret_cast<bool(PS4_SYSV_ABI*)(void*)>((*static_cast<uintptr_t**>(settings))[0x1b0 / 8])(settings);
}

// ---- Icons ----

const char* GameIcon(u32 id) { return reinterpret_cast<const char*>(icon_texts + id * 4); }
// The game spaces its round buttons, its shoulders and stick presses, its sticks and OPTIONS each in their own way: the
// one that stands for an icon's kind.
Id PlaceOf(u32 id) {
    switch (id) {
    case L1: case L2: case R1: case R2: case L3: case R3: return L1;
    case LeftStick: case RightStick: return LeftStick;
    case Start: return Start;
    default: return Cross;
    }
}
thread_local Id place = Cross;  // of the icon being replaced
const char* PortIcon(Icons::Icon icon) {
    icon.place = u8(place);
    static const auto texts = [] {  // U+FF00 + code in UTF-8
        std::array<std::array<char, 4>, 256> all{};
        for (u32 code = 0; code < 256; ++code) all[code] = {char(0xef), char(0xbc | code >> 6), char(0x80 | (code & 0x3f)), 0};
        return all;
    }();
    return texts[Icons::Code(icon)].data();
}
const char* KeyText(std::string text) { return PortIcon({Shape::Key, 0, std::move(text)}); }
const char* KeyIcon(std::string_view token) {
    constexpr std::string_view arrows[]{"up", "right", "down", "left"};
    if (const auto arrow = std::ranges::find(arrows, token); arrow != std::end(arrows)) return PortIcon({Shape::Arrow, u8(arrow - arrows), {}});
    if (token.starts_with("mousewheel")) return PortIcon({Shape::Mouse, 3, {}});
    if (const int button = DeadNationControlsUi::MouseButton(token)) return PortIcon({Shape::Mouse, u8(button), {}});
    return KeyText(DeadNationControlsUi::CapText(token));
}
// Several keys on one cap: their letters when each has one ("WASD", "A/D" with a separator), or what they are together.
const char* KeysIcon(std::initializer_list<std::string_view> tokens, std::string_view separator) {
    std::string text;
    bool letters = true, arrows = true;
    for (const std::string_view token : tokens) {
        const std::string cap = DeadNationControlsUi::CapText(token);
        letters &= cap.size() == 1, arrows &= token == "up" || token == "down" || token == "left" || token == "right";
        if (!text.empty()) text += separator;
        text += cap;
    }
    return KeyText(letters || !separator.empty() ? text : arrows ? "ARROWS" : "KEYS");
}

const char* XboxIcon(u32 id) {
    switch (id) {
    case Cross: return PortIcon({Shape::Round, 0, "A"});
    case Circle: return PortIcon({Shape::Round, 0, "B"});
    case Square: return PortIcon({Shape::Round, 0, "X"});
    case Triangle: return PortIcon({Shape::Round, 0, "Y"});
    case L1: return PortIcon({Shape::Bumper, 0, "LB"});
    case R1: return PortIcon({Shape::Bumper, 1, "RB"});
    case L2: return PortIcon({Shape::Trigger, 0, "LT"});
    case R2: return PortIcon({Shape::Trigger, 1, "RT"});
    case L3: return PortIcon({Shape::Stick, 0, "LS"});
    case R3: return PortIcon({Shape::Stick, 0, "RS"});
    case Start: return PortIcon({Shape::Menu, 0, {}});
    case Select: case TouchRight: case TapRight: return PortIcon({Shape::View, 0, {}});  // touchpad_right is on Back
    default: return GameIcon(id);  // the D-pad and the sticks are the same on both
    }
}

enum class Device { Keyboard, PlayStation, Xbox };
Device DeviceOf(ImGui::Core::Prompts prompts) {
    return prompts.style == PromptStyle::PC ? Device::Keyboard : prompts.style == PromptStyle::PlayStation ? Device::PlayStation : Device::Xbox;
}
// A player's device: the prompts setting if it is not automatic; else player 1's last one (the keyboard without a gamepad
// of their own), and player 2's gamepad.
Device PlayerDevice(int player) {
    const PromptStyle style = ImGui::Core::ControllerPrompts();
    if (style != PromptStyle::Auto && !(player && style == PromptStyle::PC)) return DeviceOf(ImGui::Core::EffectivePrompts());
    SDL_Gamepad* const pad = Controller(player).m_sdl_gamepad;
    if (!player && (!pad || !ImGui::Core::GamepadPrompts())) return Device::Keyboard;
    thread_local struct { SDL_Gamepad* pad; bool playstation; } known[2];
    if (known[player].pad != pad) known[player] = {pad, ImGui::Core::IsPlayStationGamepad(pad)};
    return !pad || known[player].playstation ? Device::PlayStation : Device::Xbox;
}

// What the player has on the button the game wants pressed.
const char* GameplayIcon(int player, u32 id) {
    const Device device = PlayerDevice(player);
    const auto bindings = Input::DeadNation::Published();
    if (!bindings) return GameIcon(id);
    const auto& slots = device == Device::Keyboard ? bindings->keys : bindings->pads[player];
    const auto bound = [&](u32 button) -> std::string_view {
        const auto output = std::ranges::find(outputs, button, [](const auto& o) { return u32(o.second); });
        if (output == std::end(outputs)) return {};
        for (int i = Input::DeadNation::FirstButton; i < Input::DeadNation::Count; ++i)
            if (output->first == Input::DeadNation::actions[i].output) return slots[i];
        return {};
    };
    if (device == Device::Keyboard) {
        switch (id) {
        case Start: return KeyIcon("escape");
        case LeftStick: return KeysIcon({slots[0], slots[1], slots[2], slots[3]}, "");
        case RightStick: return PortIcon({Shape::Mouse, 0, {}});
        case UpDown: return KeysIcon({bound(Up), bound(Down)}, "/");
        case LeftRight: return KeysIcon({bound(Left), bound(Right)}, "/");
        case DPad: return KeysIcon({bound(Up), bound(Left), bound(Down), bound(Right)}, "");
        default: break;
        }
        const std::string_view key = bound(id);
        return key.empty() ? GameIcon(id) : KeyIcon(key);
    }
    if (const auto input = std::ranges::find(outputs, bound(id), &std::pair<std::string_view, Id>::first); input != std::end(outputs)) id = input->second;
    return device == Device::Xbox ? XboxIcon(id) : GameIcon(id);
}

// The keys of ReadPad below.
const char* MenuIcon(u32 id) {
    const Device device = PlayerDevice(0);
    if (device != Device::Keyboard) return device == Device::Xbox ? XboxIcon(id) : GameIcon(id);
    switch (id) {
    case Cross: case Circle: return KeyIcon((id == Circle) == ConfirmIsCircle() ? "enter" : "escape");
    case Square: return KeyIcon("f");
    case Triangle: return KeyIcon("r");
    case L1: return KeyIcon("q");
    case R1: return KeyIcon("e");
    case L2: return KeyIcon("z");
    case R2: return KeyIcon("c");
    case L3: return KeyIcon("x");
    case R3: return KeyIcon("v");
    case Start: return KeyIcon("space");
    case Select: return KeyIcon("tab");
    case Up: return KeyIcon("up");
    case Down: return KeyIcon("down");
    case Left: return KeyIcon("left");
    case Right: return KeyIcon("right");
    case UpDown: return KeysIcon({"w", "s"}, "/");
    case LeftRight: return KeysIcon({"a", "d"}, "/");
    case LeftStick: case DPad: return KeysIcon({"w", "a", "s", "d"}, "");
    case RightStick: return PortIcon({Shape::Mouse, 0, {}});
    default: return GameIcon(id);
    }
}

thread_local int token_player = -1;  // the player of the text token being resolved: its buttons are gameplay's

// Replaces the game's function: the text of an icon. The other symbols of the font (cash, blocks, logos) go through it too.
const char* PS4_SYSV_ABI Icon(u32 id) {
    const bool button = (id >= Circle && id <= DPad && id != Unused52) || (id >= L3 && id <= RightStick) || id == TouchRight || id == TapRight;
    place = PlaceOf(id);
    return !button ? GameIcon(id) : token_player >= 0 ? GameplayIcon(token_player, id) : MenuIcon(id);
}

// A {TOKEN} of the game's texts. CTRL_1_ and CTRL_2_ are gameplay's actions; BTN_ is a plain button, gameplay's when the
// text is for a player and the menus' when it is not.
const char*(PS4_SYSV_ABI* resolve_token)(void*, const char*);
const char* PS4_SYSV_ABI Token(void* self, const char* name) {
    const std::string_view token = name ? name : "";
    const int player = *reinterpret_cast<const s32*>(base + kTokenPlayer);
    const bool control = token.starts_with("CTRL_");
    const int before = token_player;
    token_player = !control && !token.starts_with("BTN_") ? -1 : player >= 0 ? std::min(player, 1) : control ? token.starts_with("CTRL_2") : -1;
    const char* const text = resolve_token(self, name);
    token_player = before;
    return text;
}

// ---- The fonts' glyphs ----

struct Glyph { float u0, v0, u1, v1, x, y, w, h, advance; u32 pad; const void *kerning, *kerning_end; };
struct Page { Glyph *begin, *end; };
struct Font { u64 header[2]; Page *pages, *pages_end; };
static_assert(sizeof(Glyph) == 0x38 && offsetof(Glyph, kerning) == 0x28 && offsetof(Font, pages) == 0x10);

// The game's page U+FFxx ends at its last icon: each font with icons gets a copy with ours after them, and the v of all
// its glyphs for the atlas' new height.
struct Table { Font* font; u64 serial; std::array<Glyph, 256> glyphs; };
std::mutex tables_lock;
std::array<Table, 16> tables;
u32 table_count;

void AddGlyphs(Font* font) {
    if (!font || !font->pages || font->pages_end - font->pages != 256) return;
    Page& page = font->pages[0xff];
    const u64 serial = Icons::Serial();
    std::scoped_lock guard(tables_lock);
    Table* table = std::find_if(tables.data(), tables.data() + table_count, [&](const Table& t) { return t.font == font; });
    if (table == tables.data() + table_count || page.begin != table->glyphs.data()) {
        if (page.end - page.begin != Icons::FirstCode || table == tables.data() + tables.size()) return;
        const auto atlas = std::ranges::find_if(Icons::Fonts, [&](const Icons::Font& f) { return std::abs(f.cross_v - page.begin[Cross].v0) < 1e-4f; });
        if (atlas == std::end(Icons::Fonts)) return;
        for (const Page& p : std::span(font->pages, font->pages_end))
            for (Glyph& glyph : std::span(p.begin, p.end)) glyph.v0 *= float(atlas->rows) / Icons::Atlas, glyph.v1 *= float(atlas->rows) / Icons::Atlas;
        if (table == tables.data() + table_count) ++table_count;
        table->font = font, table->serial = 0;
        std::copy(page.begin, page.end, table->glyphs.begin());
        std::fill(table->glyphs.begin() + Icons::FirstCode, table->glyphs.end(), table->glyphs[Cross]);
        page = {table->glyphs.data(), table->glyphs.data() + table->glyphs.size()};
    }
    if (table->serial == serial) return;
    table->serial = serial;
    const Glyph& round = table->glyphs[Cross];  // ours are as tall and sit on the same line
    for (Glyph* glyph = &table->glyphs[Icons::FirstCode]; const Icons::Cell& cell : Icons::Cells()) {
        constexpr float texel = 1.f / Icons::Atlas;
        *glyph = round;
        glyph->u0 = cell.x * texel, glyph->v0 = cell.y * texel, glyph->u1 = (cell.x + cell.w) * texel, glyph->v1 = (cell.y + cell.h) * texel;
        glyph->w = cell.w / Icons::Em;
        // As much space around it as the icon it replaces had, the same on both sides (a letter's ink is 5.5 texels right of
        // the middle of its advance). The round ones lean right, next to the labels of the menus' footer: so do ours.
        const Glyph& replaced = table->glyphs[cell.place];
        const float margin = cell.place == L1 ? 18 : cell.place == LeftStick ? 10 : cell.place == Start ? 8 : Icons::Margin;
        glyph->advance = replaced.advance + glyph->w - replaced.w + 2 * (margin - Icons::Margin) / 64;
        if (cell.place != Cross) glyph->x = (glyph->advance - glyph->w) / 2 + 5.5f / 64;
        ++glyph;
    }
}

// Measures a text before it is drawn or laid out: the first use of a font, and after every new icon.
void(PS4_SYSV_ABI* measure)(float, void*, Font*, const u16*, const u16*, const float*);
void PS4_SYSV_ABI Measure(float width, void* out, Font* font, const u16* begin, const u16* end, const float* scale) {
    AddGlyphs(font);
    measure(width, out, font, begin, end, scale);
}

// ---- Menu input ----

// The game's pad objects, as its menus read them: buttons by code (the enum), triggers and axes by index.
enum Button { ButtonCross, ButtonCircle, ButtonSquare, ButtonTriangle, ButtonStart, ButtonSelect, ButtonL1, ButtonR1, ButtonL3 = 0xa, ButtonR3,
              ButtonUp, ButtonDown, ButtonLeft, ButtonRight, ButtonCount };
struct PadState {
    std::array<bool, ButtonCount> buttons;
    std::array<float, 2> triggers;
    std::array<float, 4> axes;  // left x, y, right x, y; up is positive
    bool escape, space;
};
struct ButtonObject { const uintptr_t* methods; bool held, pressed; };
struct ValueObject { const uintptr_t* methods; float value; };
struct PadObject {
    const uintptr_t* methods;
    PadObject* game;  // the game's own, for all the port does not answer
    std::array<ButtonObject, 16> buttons;
    std::array<ValueObject, 2> triggers;
    std::array<ValueObject, 4> axes;
};
template <typename T> uintptr_t Address(T* function) { return reinterpret_cast<uintptr_t>(function); }
template <unsigned Offset, typename R, typename... Args> R PS4_SYSV_ABI Forward(PadObject* pad, Args... args) {
    return reinterpret_cast<R(PS4_SYSV_ABI*)(PadObject*, Args...)>(pad->game->methods[Offset / 8])(pad->game, args...);
}
bool PS4_SYSV_ABI Held(ButtonObject* button) { return button->held; }
bool PS4_SYSV_ABI Never(ButtonObject*) { return false; }
bool PS4_SYSV_ABI Pressed(ButtonObject* button) { return button->pressed; }
float PS4_SYSV_ABI Value(ValueObject* object) { return object->value; }
ButtonObject* PS4_SYSV_ABI GetButton(PadObject* pad, u32 code) { return &pad->buttons[code & 15]; }
ValueObject* PS4_SYSV_ABI GetTrigger(PadObject* pad, u32 index) { return &pad->triggers[index & 1]; }
ValueObject* PS4_SYSV_ABI GetAxis(PadObject* pad, u32 index) { return &pad->axes[index & 3]; }

// The menus' input: the gamepad in its own layout and, for player 1, fixed keys. The bindings have no part in it.
PadState ReadPad(int player, bool confirm_is_circle) {
    PadState state{};
    if (SDL_Gamepad* const pad = Controller(player).m_sdl_gamepad) {
        constexpr std::pair<Button, SDL_GamepadButton> buttons[]{
            {ButtonCross, SDL_GAMEPAD_BUTTON_SOUTH}, {ButtonCircle, SDL_GAMEPAD_BUTTON_EAST}, {ButtonSquare, SDL_GAMEPAD_BUTTON_WEST},
            {ButtonTriangle, SDL_GAMEPAD_BUTTON_NORTH}, {ButtonStart, SDL_GAMEPAD_BUTTON_START}, {ButtonL1, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
            {ButtonR1, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER}, {ButtonL3, SDL_GAMEPAD_BUTTON_LEFT_STICK}, {ButtonR3, SDL_GAMEPAD_BUTTON_RIGHT_STICK},
            {ButtonUp, SDL_GAMEPAD_BUTTON_DPAD_UP}, {ButtonDown, SDL_GAMEPAD_BUTTON_DPAD_DOWN}, {ButtonLeft, SDL_GAMEPAD_BUTTON_DPAD_LEFT},
            {ButtonRight, SDL_GAMEPAD_BUTTON_DPAD_RIGHT}};
        for (const auto& [code, button] : buttons) state.buttons[code] = SDL_GetGamepadButton(pad, button);
        const auto axis = [&](SDL_GamepadAxis which) { return std::max(SDL_GetGamepadAxis(pad, which) / 32767.f, -1.f); };
        state.triggers = {axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER), axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)};
        state.axes = {axis(SDL_GAMEPAD_AXIS_LEFTX), -axis(SDL_GAMEPAD_AXIS_LEFTY), axis(SDL_GAMEPAD_AXIS_RIGHTX), -axis(SDL_GAMEPAD_AXIS_RIGHTY)};
        for (int stick = 0; stick < 4; stick += 2)
            if (std::hypot(state.axes[stick], state.axes[stick + 1]) < .2f) state.axes[stick] = state.axes[stick + 1] = 0;
    }
    // Alt: the window's own shortcuts.
    if (player || (SDL_GetModState() & SDL_KMOD_ALT)) return state;
    const bool* const keys = SDL_GetKeyboardState(nullptr);
    const auto held = [&](SDL_Keycode key) { return keys[SDL_GetScancodeFromKey(key, nullptr)]; };  // by what the layout types
    state.escape = held(SDLK_ESCAPE), state.space = held(SDLK_SPACE);
    const std::pair<Button, bool> buttons[]{
        {confirm_is_circle ? ButtonCircle : ButtonCross, held(SDLK_RETURN) || held(SDLK_KP_ENTER)},
        {confirm_is_circle ? ButtonCross : ButtonCircle, state.escape || held(SDLK_BACKSPACE)},
        {ButtonSquare, held(SDLK_F)}, {ButtonTriangle, held(SDLK_R)}, {ButtonSelect, held(SDLK_TAB)}, {ButtonL1, held(SDLK_Q)},
        {ButtonR1, held(SDLK_E)}, {ButtonL3, held(SDLK_X)}, {ButtonR3, held(SDLK_V)}, {ButtonUp, held(SDLK_UP)}, {ButtonDown, held(SDLK_DOWN)},
        {ButtonLeft, held(SDLK_LEFT)}, {ButtonRight, held(SDLK_RIGHT)}};
    for (const auto& [code, down] : buttons) state.buttons[code] |= down;
    if (held(SDLK_Z)) state.triggers[0] = 1;
    if (held(SDLK_C)) state.triggers[1] = 1;
    const float x = float(held(SDLK_D)) - float(held(SDLK_A)), y = float(held(SDLK_W)) - float(held(SDLK_S));
    if (x || y) state.axes[0] = x, state.axes[1] = y;
    return state;
}

struct MenuUi {
    u8 unknown0[0x48];
    PadObject* pads[4];
    s32 player;  // whose input it takes; -1: everyone's
    u8 unknown6c[0x78 - 0x6c];
    std::array<bool, 22> pressed, held;
};
static_assert(offsetof(MenuUi, player) == 0x68 && offsetof(MenuUi, pressed) == 0x78 && offsetof(MenuUi, held) == 0x8e);

// The one place the game's menus read the pads. It runs on them with the port's in their place.
void(PS4_SYSV_ABI* menu_input)(MenuUi*, u32, u32, u32, float);
void PS4_SYSV_ABI MenuInput(MenuUi* ui, u32 visible, u32 active, u32 vibrate, float alpha) {
    static const std::array<uintptr_t, 3> button_methods{Address(&Held), Address(&Never), Address(&Pressed)};
    static const std::array<uintptr_t, 1> value_methods{Address(&Value)};
    static const auto pad_methods = [] {
        std::array<uintptr_t, 16> methods{};
        methods[0x30 / 8] = Address(&GetButton), methods[0x38 / 8] = Address(&GetTrigger), methods[0x40 / 8] = Address(&GetAxis);
        methods[0x48 / 8] = Address(&Forward<0x48, void*, u32>);                     // touchpad
        methods[0x50 / 8] = reinterpret_cast<uintptr_t>(&Forward<0x50, void, u32, float>);  // a motor's strength
        methods[0x58 / 8] = Address(&Forward<0x58, bool>), methods[0x60 / 8] = Address(&Forward<0x60, bool>);  // connected, blocked
        return methods;
    }();
    static std::array<PadObject, 2> pads;
    static std::array<PadState, 2> last;
    static u64 last_time;

    // Held since before the menus last looked (a load, another screen of the port): not a press.
    const u64 now = SDL_GetTicks();
    const bool resumed = now - std::exchange(last_time, now) > 250, captured = ImGui::Core::IsGamepadInputCaptured();
    const bool confirm_is_circle = ConfirmIsCircle();
    PadObject* const game_pads[]{ui->pads[0], ui->pads[1]};
    bool escape{}, escaped{}, space{}, spaced{};
    for (int i = 0; i < 2; ++i) {
        if (!game_pads[i]) continue;
        PadState state = ReadPad(i, confirm_is_circle);
        const PadState before = std::exchange(last[i], state);
        if (captured) state = {};
        PadObject& pad = pads[i];
        pad.methods = pad_methods.data(), pad.game = game_pads[i];
        for (u32 code = 0; code < pad.buttons.size(); ++code) {
            const bool held = code < state.buttons.size() && state.buttons[code];
            pad.buttons[code] = {button_methods.data(), held, held && !resumed && !before.buttons[code]};
        }
        for (u32 j = 0; j < pad.triggers.size(); ++j) pad.triggers[j] = {value_methods.data(), state.triggers[j]};
        for (u32 j = 0; j < pad.axes.size(); ++j) pad.axes[j] = {value_methods.data(), state.axes[j]};
        escape |= state.escape, escaped |= state.escape && !resumed && !before.escape;
        space |= state.space, spaced |= state.space && !resumed && !before.space;
        ui->pads[i] = &pad;
    }
    menu_input(ui, visible, active, vibrate, alpha);
    ui->pads[0] = game_pads[0], ui->pads[1] = game_pads[1];

    // Escape also opens and closes the pause menu, and Space is the "start" of the screens that have one: Escape could not
    // be that button itself, which confirms too.
    if (u8(active) != 1 || ui->player > 0) return;
    enum { ConfirmOrStart = 0, Pause = 2, StartOnly = 4 };
    ui->held[Pause] |= escape, ui->pressed[Pause] |= escaped;
    for (const int slot : {ConfirmOrStart, StartOnly}) ui->held[slot] |= space, ui->pressed[slot] |= spaced;
}
}  // namespace

void AddDeadNationPrompts(std::vector<MemoryPatch>& patches, Core::Module& eboot, EbootVersion version) {
    base = eboot.GetBaseAddress();
    // Dead Nation 1.03: the four functions move together, but the token player stays put.
    const bool eu = version == EbootVersion::DeadNationCusa00176;
    const u64 shift = eu ? 0x230 : 0;
    icon_texts = base + (eu ? 0x18b5cd8 : 0x18b5ca8);
    settings_slot = base + (eu ? 0x1bf6828 : 0x1bf67f8);
    Input::DeadNation::fixed_menus = Icons::enabled = true;
    const auto put = [](std::vector<u8>& code, const auto&... parts) { (code.insert(code.end(), std::begin(parts), std::end(parts)), ...); };
    const auto jump = [&](std::vector<u8>& code, uintptr_t target) {  // jmp [rip]
        put(code, std::array<u8, 6>{0xff, 0x25}, std::bit_cast<std::array<u8, 8>>(target));
    };
    u64 relay = 0x13b7100;  // the zeroed tail of the executable segment, after the menu's relays
    // Sends the function at `site` to the port's. Returns where its original can still be called: the moved instructions
    // (`entry`, position independent) and a jump to the rest.
    const auto hook = [&](u64 site, std::vector<u8> entry, uintptr_t target) {
        std::vector<u8> code;
        jump(code, target);
        const uintptr_t original = base + relay + code.size();
        put(code, entry);
        jump(code, base + site + entry.size());
        std::vector<u8> redirect{0xe9};
        put(redirect, std::bit_cast<std::array<u8, 4>>(s32(relay - (site + 5))));
        redirect.resize(entry.size(), 0x90);
        patches.push_back({site, std::move(entry), std::move(redirect)});
        patches.push_back({relay, std::vector<u8>(code.size()), code});
        relay += 0x40;
        return original;
    };
    const std::vector<u8> prologue{0x55, 0x48, 0x89, 0xe5, 0x41, 0x57};
    hook(0x4ea8a0 + shift, {0x89, 0xf8, 0x48, 0x8d, 0x0d}, Address(&Icon));  // replaced whole: its original is never called
    resolve_token = reinterpret_cast<decltype(resolve_token)>(hook(0x4e1ff0 + shift, prologue, Address(&Token)));
    measure = reinterpret_cast<decltype(measure)>(hook(0xcebd80 + shift, prologue, Address(&Measure)));
    menu_input = reinterpret_cast<decltype(menu_input)>(hook(0x4ee3b0 + shift, prologue, Address(&MenuInput)));
}
}  // namespace Fastnation
