// SPDX-License-Identifier: GPL-2.0-or-later
#include "patches/deadnation_patches.h"
#include "gpu/vk_gpu.h"
#include "input/controller.h"
#include "main/host.h"
#include "orbis/internals/audio/audioout.h"
#include "patches/extras.h"
#include "ui/deadnation_controls_ui.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cstring>
#include <format>
#include <string>

namespace Fastnation {
namespace {
// Dead Nation 1.03. The helpers below all move by 0x230 in CUSA00176.
uintptr_t helpers;
template <typename Fn> Fn Game(u64 address) { return reinterpret_cast<Fn>(helpers + address); }

struct Screen;
struct Action {
    u32 kind;
    Screen* child;
    void* name;
    u32 flags;
    bool sound;
};
struct Screen {
    uintptr_t* methods;
    u64 refs;
    Action action;
    bool paused;
};
static_assert(sizeof(Action) == 0x20 && offsetof(Screen, paused) == 0x30);
struct Menu {
    uintptr_t* methods;
    template <typename R, typename... Args> R Call(unsigned offset, Args... args) {
        return reinterpret_cast<R(PS4_SYSV_ABI*)(Menu*, Args...)>(methods[offset / 8])(this, args...);
    }
};

alignas(16) constexpr float normal[]{0.6f, 0.6f, 0.6f, 1.f};
alignas(16) constexpr float disabled[]{0.6f, 0.18f, 0.18f, 1.f};
alignas(16) constexpr float white[]{1.f, 1.f, 1.f, 1.f};

const char* Localized(int id) {
    return Game<const char*(PS4_SYSV_ABI*)(int, int)>(0xcf7080)(id, 1);
}

void Text(Menu* ui, const char* field, const char* value, int row = 0, const float* color = white, int style = 12) {
    void* text;
    Game<void(PS4_SYSV_ABI*)(void**, const char*)>(0xc82b90)(&text, value);
    const float origin[2]{};
    ui->Call<void>(0x58, field, &text, color, style, nullptr, origin, 0, 5, -float(row));
    Game<void(PS4_SYSV_ABI*)(void**)>(0xc82b60)(&text);
}

bool Button(Menu* ui, const char* label, bool enabled = true) {
    return ui->Call<bool>(0xa0, label, int(enabled), 5, normal, disabled, 0, -1);
}

// A row with a value: -1 or 1 when left or right is pressed on it.
int Adjust(Menu* ui, const char* label, bool enabled = true) {
    const int step = ui->Call<int>(0xa8, label, int(enabled), 5, normal, disabled, 1, 1, 0, -1, 0.f);
    return enabled && (step == 1 || step == -1) ? step : 0;
}

// Values go on the rows in the order the labels were added.
struct Values {
    Menu* ui;
    int row, selected, visible;
    void operator()(const char* text, bool enabled = true) {
        if (row < visible) Text(ui, "OptionValues", text, row, !enabled ? disabled : selected == row ? white : normal);
        ++row;
    }
};

void (PS4_SYSV_ABI* play_sound)(int id, int, float volume, const float* position, const float* velocity);
void Sound(int id) {  // 0x11f a slider moved, 0x123 it is at its end, 0x122 a choice changed
    constexpr float zero[3]{};
    play_sound(id, 1, 1.f, zero, zero);
}

int Step(Menu* ui, const char* label, bool enabled = true) {
    const int step = Adjust(ui, label, enabled);
    if (step) Sound(0x122);
    return step;
}

void Release(Screen* screen) {
    if (screen && !--screen->refs)
        reinterpret_cast<void(PS4_SYSV_ABI*)(Screen*)>(screen->methods[1])(screen);
}

void Navigate(Screen* current, Screen* child = nullptr) {
    Action action{};
    if (child)
        Game<Action*(PS4_SYSV_ABI*)(Action*, Screen**, int)>(0x4f1810)(&action, &child, 0);
    else
        Game<Action*(PS4_SYSV_ABI*)(Action*, const char*, int)>(0x4f17b0)(&action, nullptr, 0);
    Game<void(PS4_SYSV_ABI*)(Screen*, Action*, int)>(0x4f1ad0)(current, &action, 1);
    Game<void(PS4_SYSV_ABI*)(void**)>(0xc82b60)(&action.name);
    Release(action.child);
    Release(child);
}

constexpr unsigned ResolutionIndex(std::string_view name) {
    return unsigned(std::ranges::find(Resolutions, name, &Resolution::name) - Resolutions.begin());
}
constexpr std::array sizes{ResolutionIndex("854x480"), ResolutionIndex("1280x720"), NativeResolution,
                           ResolutionIndex("2560x1440"), ResolutionIndex("3200x1800"), ResolutionIndex("3840x2160")};
constexpr std::array rates{30, 40, 60, 120, 144, 180, 240, 480};

Config running, saved, draft;
bool confirming, save_failed;

// The port's menu text in every language of the game: each row is the English phrase, then the others.
struct Phrase {
    std::string_view english;
    const char* text[14];
};
constexpr Phrase phrases[]{
#include "deadnation_translations.inc"
};
static_assert(std::ranges::all_of(phrases, [](const Phrase& p) { return std::ranges::none_of(p.text, [](const char* t) { return !t; }); }));
// A phrase of the catalog: one that is missing does not compile.
struct Key {
    size_t index;
    consteval Key(const char* english) : index(std::ranges::find(phrases, std::string_view(english), &Phrase::english) - std::begin(phrases)) {
        if (index == std::size(phrases)) throw "untranslated menu text";
    }
};
// The game's "Sfx volume:" (text 0x200) differs in each language: it names the one selected in its options.
constexpr std::string_view sfx_volume[]{
    "Lydstyrke for effekter:", "Volume geluidseffecten:", "Tehosteiden voimakkuus:", "Volume effets sonores\u00a0:", "Effektlautstärke:",
    "Volume effetti:", "Lydeffektvolum:", "Głośność efektów:", "Volume dos efeitos:", "Громкость звуковых эффектов:",
    "Volumen de los efectos:", "Ljudeffektsvolym", "Volume dos efeitos sonoros:", "Volumen de efectos:",
};
size_t language = std::size(sfx_volume);  // English
void DetectLanguage() { language = std::ranges::find(sfx_volume, std::string_view(Localized(0x200))) - std::begin(sfx_volume); }
const char* Tr(Key key) {
    const Phrase& phrase = phrases[key.index];
    return language < std::size(sfx_volume) ? phrase.text[language] : phrase.english.data();
}

// The libraries ship in _fastnation_/dlls or beside the executable (DLSS also in $FASTNATION_DLSS_DIR), as the loaders search.
#ifdef _WIN32
constexpr const char* kDlssLibrary = "nvngx_dlss.dll";
constexpr const char* kFsrLibrary = "amd_fidelityfx_upscaler_vk.dll";
#else
constexpr const char* kDlssLibrary = "libnvidia-ngx-dlss.so";
constexpr const char* kFsrLibrary = nullptr;  // FSR is built from source on Linux
#endif
bool LibraryIn(const char* name) {
    std::error_code ec;
    return std::filesystem::exists(DllDirectory() / name, ec) || std::filesystem::exists(ExecutableDirectory() / name, ec);
}
bool DlssLibraryFound() {
    std::error_code ec;
    const char* env = std::getenv("FASTNATION_DLSS_DIR");
    return (env && *env && std::filesystem::exists(std::filesystem::path(env) / kDlssLibrary, ec)) || LibraryIn(kDlssLibrary);
}
bool FsrLibraryFound() { return !kFsrLibrary || LibraryIn(kFsrLibrary); }
enum Upscaler : u32 { NoUpscaler, DlssUpscaler, FsrUpscaler };

u32 Cycle(u32 index, int step, u32 count) { return u32((int(index) + step + int(count)) % int(count)); }
Upscaler UpscalerOf(const Config& c) { return UsesNgx(c) ? DlssUpscaler : c.anti_aliasing == AntiAliasing::Fsr ? FsrUpscaler : NoUpscaler; }
// DLAA is quality index 0 under DLSS; under FSR index 0 is Native AA.
u32 QualityIndex(const Config& c) {
    if (c.anti_aliasing == AntiAliasing::Dlaa) return 0;
    if (c.anti_aliasing == AntiAliasing::Fsr) return c.fsr_quality == UpscaleQuality::NativeAA ? 0 : u32(c.fsr_quality) + 1;
    return u32(c.dlss_quality) + 1;
}
void SetUpscaler(Config& c, Upscaler upscaler) {
    switch (upscaler) {
        case NoUpscaler: if (UsesTemporalAA(c)) c.anti_aliasing = AntiAliasing::None; break;
        case DlssUpscaler: if (!UsesNgx(c)) c.anti_aliasing = AntiAliasing::Dlss; break;
        case FsrUpscaler: c.anti_aliasing = AntiAliasing::Fsr; break;
    }
}
void SetQuality(Config& c, u32 index) {
    if (UpscalerOf(c) == FsrUpscaler) {
        c.fsr_quality = index ? UpscaleQuality(index - 1) : UpscaleQuality::NativeAA;
    } else if (index) {
        c.anti_aliasing = AntiAliasing::Dlss;
        c.dlss_quality = UpscaleQuality(index - 1);
    } else {
        c.anti_aliasing = AntiAliasing::Dlaa;
    }
}
const char* UpscalerText(u32 index) {
    return index == NoUpscaler ? Tr("Off") : index == DlssUpscaler ? "DLSS" : "FSR";
}
const char* QualityText(bool fsr, u32 index) {
    switch (index) {
        case 0: return fsr ? Tr("Native AA") : "DLAA";
        case 1: return Tr("Quality");
        case 2: return Tr("Balanced");
        case 3: return Tr("Performance");
        default: return Tr("Ultra Performance");
    }
}
std::string PresetText(u32 index) {
    constexpr const char* names[]{"", "E (CNN)", "J", "K", "L", "M"};
    return index ? std::format("{} {}", Tr("Preset"), names[index]) : Tr("Default");
}
// Index 0 is Auto; 1..N follow Gpu::Renderer::FsrVersions() offered by the driver for this GPU.
u32 FsrVersionIndex(std::string_view name) {
    const auto& versions = Gpu::Renderer::FsrVersions();
    const auto it = std::ranges::find(versions, name, &Gpu::Renderer::FsrVersion::name);
    return it != versions.end() ? u32(it - versions.begin()) + 1 : 0;
}
u32 FilterIndex(const Config& c) { return u32(std::ranges::find(AnisotropyLevels, c.anisotropy) - AnisotropyLevels.begin()); }
const char* FilterText(u32 index) {
    constexpr const char* names[]{"", "4x", "8x", "16x"};  // AnisotropyLevels
    return index ? names[index] : Tr("Default");
}

// What the startup patches, the window, the presenter and the renderer setup read. The DLSS preset applies live, and a
// quality mode counts only for the active upscaler: every mode has its own render size, and the game allocates its
// targets once.
bool NeedsRestart(const Config& a, const Config& b) {
    return a.resolution != b.resolution || a.fps != b.fps || a.balanced_lighting != b.balanced_lighting ||
           a.reduced_rendering != b.reduced_rendering || a.anti_aliasing != b.anti_aliasing ||
           (UpscalerOf(a) != NoUpscaler && QualityIndex(a) != QualityIndex(b)) || a.display_mode != b.display_mode ||
           a.vsync != b.vsync || a.vrr != b.vrr || a.nvidia_reflex != b.nvidia_reflex || a.hdr != b.hdr ||
           a.anisotropy != b.anisotropy || a.scaling_filter != b.scaling_filter;
}
bool Changed(const Config& a, const Config& b) {
    return NeedsRestart(a, b) || a.dlss_quality != b.dlss_quality || a.fsr_quality != b.fsr_quality;
}

bool Save(const Config& config) {
    try {
        SaveDeadNationGraphics(PortDirectory() / PortDir::Settings / "config.cfg", config);
        saved = config;
        save_failed = false;
        return true;
    } catch (const std::exception& error) {
        Log(std::format("Dead Nation graphics: {}", error.what()));
        save_failed = true;
        return false;
    }
}

const char* OnOff(bool on) { return Localized(on ? 0x1f1 : 0x1ec); }  // menu_options_enabled, menu_options_disabled

using Draw = void(PS4_SYSV_ABI*)(Screen*, Menu*, u8, u8, float);
using Name = const char*(PS4_SYSV_ABI*)(Screen*);

void OpenCustomPage(Screen* parent, std::array<uintptr_t, 16>& methods, Name name, Draw draw) {
    Screen* page;
    Game<Screen**(PS4_SYSV_ABI*)(Screen**, int)>(0x512260)(&page, parent->paused);
    // Keep the Video page's lifetime, pause handling and transitions. Override only this instance.
    std::copy_n(page->methods, methods.size(), methods.begin());
    methods[0x10 / 8] = reinterpret_cast<uintptr_t>(name);
    methods[0x68 / 8] = reinterpret_cast<uintptr_t>(draw);
    page->methods = methods.data();
    draft = saved;
    confirming = save_failed = false;
    Navigate(parent, page);
}

void DrawCustomPage(Screen* screen, Menu* ui, u8 active, const char* title, int (*rows)(Menu*, Values&), bool hud_warning = false) {
    if (!active) return;
    ui->Call<void>(0x18, "OptionsMenu");
    Text(ui, "Title", confirming ? Tr("SAVE CHANGES?") : title);
    ui->Call<void>(0x78, "MenuSelection", 1, 0.f);
    const int selected = ui->Call<int>(0xb0);
    const bool back = ui->Call<bool>(0xe8, 3);
    const char* message = nullptr;
    const bool editing = !confirming;
    int setting_rows{};
    int line{};  // first NotificationText row below the box
    if (confirming) {
        const bool apply = Button(ui, Tr("Save and return"));
        const bool discard = Button(ui, Tr("Discard changes"));
        const bool cancel = Button(ui, Tr("Keep editing"));
        if (back || cancel) {
            confirming = false;
            ui->Call<void>(0xb8, 0);
        } else if (discard || (apply && Save(draft))) {
            Navigate(screen);
        }
        line = 1;  // below the three confirmation buttons
        if (NeedsRestart(draft, running)) message = Tr("Changes take effect on restart.");
    } else {
        Values value{ui, 0, selected, ui->Call<int>(0x80)};
        setting_rows = rows(ui, value);
        line = setting_rows - 1;  // NotificationText row 3 sits below 5 menu rows; step ~68 px vs ~94 px menu row
        if (back) {
            if (Changed(draft, saved)) {
                confirming = true;
                ui->Call<void>(0xb8, 0);
            } else Navigate(screen);
        }
        if (NeedsRestart(draft, running))
            message = Changed(draft, saved) ? Tr("Changes take effect on restart.")
                                            : Tr("Saved. Restart the game to apply.");
    }
    if (save_failed) message = Tr("Could not save config.cfg");
    if (message) Text(ui, "NotificationText", message, line++, white, 10);
    if (hud_warning && draft.reduced_rendering)
        Text(ui, "NotificationText", Tr("Experimental: reduced rendering hides the HUD."), line, white, 10);
    ui->Call<void>(0x70, "ButtonHelp", editing && selected < setting_rows ? 0x4000000006ull : 7ull, 5, white, 0);
}

int VideoOutputRows(Menu* ui, Values& value) {
    if (const int step = Step(ui, Tr("Display mode")))
        draft.display_mode = DisplayMode(Cycle(u32(draft.display_mode), step, 3));
    if (const int step = Step(ui, Tr("Resolution")))
        draft.resolution = sizes[Cycle(u32(std::ranges::find(sizes, draft.resolution) - sizes.begin()) % sizes.size(), step, sizes.size())];
    if (const int step = Step(ui, Tr("Frame rate")))
        draft.fps = rates[Cycle(u32(std::ranges::find(rates, draft.fps) - rates.begin()) % rates.size(), step, rates.size())];
    if (const int step = Step(ui, "VSync")) draft.vsync = VSync(Cycle(u32(draft.vsync), step, 3));
    const bool vrr_enabled = draft.display_mode != DisplayMode::Windowed;
    if (Step(ui, "VRR", vrr_enabled)) draft.vrr = !draft.vrr;
    if (Step(ui, "NVIDIA Reflex")) draft.nvidia_reflex = !draft.nvidia_reflex;
    if (Step(ui, "HDR10")) draft.hdr = !draft.hdr;
    if (Step(ui, Tr("Scaling filter")))
        draft.scaling_filter = ScalingFilter(draft.scaling_filter == ScalingFilter::Bilinear);

    constexpr Key modes[]{"Windowed", "Borderless", "Full screen"};
    value(Tr(modes[u32(draft.display_mode)]));
    value(Resolutions[draft.resolution].name.data());
    const std::string rate = std::format("{} FPS", draft.fps);
    value(std::ranges::contains(rates, draft.fps) ? rate.c_str() : Tr("Custom"));
    value(draft.vsync == VSync::Fifo ? "FIFO" : draft.vsync == VSync::Mailbox ? "Mailbox" : OnOff(false));
    value(OnOff(draft.vrr), vrr_enabled);
    value(OnOff(draft.nvidia_reflex));
    value(OnOff(draft.hdr));
    value(draft.scaling_filter == ScalingFilter::Fsr1 ? "FSR 1" : Tr("Bilinear"));
    return value.row;
}

// The game's slider: full blocks, then empty ones.
std::string Blocks(u32 filled, u32 count) {
    std::string blocks;
    for (u32 i = 0; i < count; ++i) blocks += Game<const char*(PS4_SYSV_ABI*)(int)>(0x4ea8a0)(i < filled ? 0x72 : 0x71);
    return blocks;
}
u32 SharpnessIndex() { return u32(std::ranges::find(SharpnessLevels, Extras::Sharpness()) - SharpnessLevels.begin()); }

int GraphicsRows(Menu* ui, Values& value) {
    if (Step(ui, Tr("Lighting quality"))) draft.balanced_lighting = !draft.balanced_lighting;
    if (Step(ui, Tr("Rendering quality"))) draft.reduced_rendering = !draft.reduced_rendering;
    // The upscaler, then its quality mode, then its DLSS preset or FSR version.
    Upscaler upscaler = UpscalerOf(draft);
    static const bool offered[3]{true, DlssLibraryFound(), FsrLibraryFound()};  // a missing library leaves its upscaler out
    if (const int step = Step(ui, Tr("Upscaler"), offered[DlssUpscaler] || offered[FsrUpscaler])) {
        Upscaler next = upscaler;
        do next = Upscaler(Cycle(next, step, 3)); while (!offered[next] && next != upscaler);
        SetUpscaler(draft, next);
        upscaler = UpscalerOf(draft);
    }
    if (upscaler != NoUpscaler) {
        if (const int step = Step(ui, Tr("Quality mode"))) SetQuality(draft, Cycle(QualityIndex(draft), step, 5));
    }
    if (upscaler == DlssUpscaler) {
        if (const int step = Step(ui, Tr("DLSS preset"))) {
            // Applied and saved at once: the renderer recreates its NGX feature.
            draft.dlss_preset = saved.dlss_preset = running.dlss_preset = DlssPreset(Cycle(u32(draft.dlss_preset), step, 6));
            Extras::SetPreset(draft.dlss_preset);
            Extras::Save();
        }
    } else if (upscaler == FsrUpscaler) {
        const auto& versions = Gpu::Renderer::FsrVersions();
        if (const int step = Step(ui, Tr("FSR version"), !versions.empty())) {
            const u32 next = Cycle(FsrVersionIndex(draft.fsr_version), step, u32(versions.size()) + 1);
            draft.fsr_version = saved.fsr_version = running.fsr_version = next ? versions[next - 1].name : "auto";
            Extras::SetFsrVersion(draft.fsr_version);
            Extras::Save();
        }
    }
    if (const int step = Adjust(ui, Tr("Sharpening"))) {  // applied and saved at once too; no blocks is off
        const u32 current = SharpnessIndex(), next = u32(std::clamp(int(current) + step, 0, int(SharpnessLevels.size()) - 1));
        Sound(next != current ? 0x11f : 0x123);
        if (next != current) Extras::SetSharpness(SharpnessLevels[next]), Extras::Save();
    }
    if (const int step = Step(ui, Tr("Texture filtering")))
        draft.anisotropy = AnisotropyLevels[Cycle(FilterIndex(draft), step, u32(AnisotropyLevels.size()))];

    value(draft.balanced_lighting ? Tr("Balanced") : Tr("High"));
    value(draft.reduced_rendering ? Tr("Reduced") : Tr("Full"));
    value(UpscalerText(upscaler), offered[DlssUpscaler] || offered[FsrUpscaler]);
    if (upscaler != NoUpscaler) value(QualityText(upscaler == FsrUpscaler, QualityIndex(draft)));
    std::string fsr_label;
    if (upscaler == DlssUpscaler) {
        value(PresetText(u32(draft.dlss_preset)).c_str());
    } else if (upscaler == FsrUpscaler) {
        const auto& versions = Gpu::Renderer::FsrVersions();
        const u32 index = FsrVersionIndex(draft.fsr_version);
        if (index) {
            const std::string& name = versions[index - 1].name;
            fsr_label = name[0] >= '0' && name[0] <= '9' ? "FSR " + name : name;
        }
        value(index ? fsr_label.c_str() : Tr("Auto"), !versions.empty());
    }
    value(Blocks(SharpnessIndex(), u32(SharpnessLevels.size()) - 1).c_str());
    value(FilterText(FilterIndex(draft)));
    return value.row;
}

void PS4_SYSV_ABI VideoOutput(Screen* screen, Menu* ui, u8 active, u8, float) {
    DrawCustomPage(screen, ui, active, Tr("VIDEO OUTPUT"), VideoOutputRows);
}
void PS4_SYSV_ABI Graphics(Screen* screen, Menu* ui, u8 active, u8, float) {
    DrawCustomPage(screen, ui, active, Tr("GRAPHICS SETTINGS"), GraphicsRows, true);
}
const char* PS4_SYSV_ABI VideoOutputName(Screen*) { return "Screen_Options_VideoOutput"; }
const char* PS4_SYSV_ABI GraphicsName(Screen*) { return "Screen_Options_Graphics"; }

// Runs after Display settings. Return the displaced Audio settings label to the original caller.
const char* PS4_SYSV_ABI AddGraphics(Menu* ui, Screen* options) {
    DetectLanguage();
    if (Button(ui, Tr("Graphics settings"))) {
        static std::array<uintptr_t, 16> methods;
        OpenCustomPage(options, methods, &GraphicsName, &Graphics);
    }
    return Localized(0x1e4);
}

// Display and Audio settings, the game's own pages, get rows of ours below theirs. Their draw runs through a copy of the
// UI's methods that counts their rows, moves their notes below ours and sets the ButtonHelp mask on our rows.
struct Host {
    uintptr_t* methods;  // the UI's own
    int rows;            // the page's rows this frame
    float note_shift;    // NotificationText lines to move down (~1.4 per menu row past stock 5 rows)
    u64 appended_help;   // ButtonHelp mask when one of our rows is selected
} host;
std::array<uintptr_t, 64> proxy;

template <typename R, typename... Args> R Original(unsigned offset, Menu* ui, Args... args) {
    return reinterpret_cast<R(PS4_SYSV_ABI*)(Menu*, Args...)>(host.methods[offset / 8])(ui, args...);
}
// Button (0xa0) delegates virtually to Adjust (0xa8), so counting Adjust alone counts every row once.
int PS4_SYSV_ABI CountAdjust(Menu* ui, const char* label, int enabled, int layer, const float* on, const float* off, int a, int b,
                             int c, int d, float e) {
    ++host.rows;
    return Original<int>(0xa8, ui, label, enabled, layer, on, off, a, b, c, d, e);
}
void PS4_SYSV_ABI MoveNote(Menu* ui, const char* field, void** text, const float* color, int style, void* p, const float* origin,
                           int a, int b, float row) {
    if (std::string_view(field) == "NotificationText") row -= host.note_shift;
    Original<void>(0x58, ui, field, text, color, style, p, origin, a, b, row);
}
void PS4_SYSV_ABI MoveHelp(Menu* ui, const char* field, u64 buttons, int layer, const float* color, int a) {
    if (std::string_view(field) == "ButtonHelp" && Original<int>(0xb0, ui) >= host.rows) buttons = host.appended_help;
    Original<void>(0x70, ui, field, buttons, layer, color, a);
}

void DisplayRows(Screen* screen, Menu* ui, int) {
    if (Button(ui, Tr("Video output"))) {
        static std::array<uintptr_t, 16> methods;
        OpenCustomPage(screen, methods, &VideoOutputName, &VideoOutput);
    }
}

// Applied and saved at once. Vibration uses the game's slider: ten blocks of 10%.
void AudioRows(Screen*, Menu* ui, int rows) {
    if (const int step = Adjust(ui, Tr("Vibration"))) {
        const u32 current = Extras::Vibration(), next = u32(std::clamp(int(current + 5) / 10 + step, 0, 10)) * 10;
        Sound(next != current ? 0x11f : 0x123);
        if (next != current) {
            Extras::SetVibration(next);
            (*Common::Singleton<Input::GameControllers>::Instance())[0]->PreviewVibration();
            Extras::Save();
        }
    }
    if (Step(ui, Tr("Silence on background"))) {
        Libraries::AudioOut::SetMuteInBackground(!Libraries::AudioOut::MuteInBackground());
        Extras::Save();
    }
    Values value{ui, rows, ui->Call<int>(0xb0), ui->Call<int>(0x80)};
    value(Blocks((Extras::Vibration() + 5) / 10, 10).c_str());
    value(OnOff(Libraries::AudioOut::MuteInBackground()));
}

// The gallery's Trophies row: the list opens over this menu, as the controls screen does over the controller menu.
void GalleryRows(Screen*, Menu* ui, int) {
    if (Button(ui, Tr("Trophies"))) DeadNationControlsUi::OpenTrophies(int(language));
}

struct Page {
    u64 factory;  // the page's constructor, which Options_Rows calls to open it
    float note_shift;
    u64 appended_help;
    void (*append)(Screen* screen, Menu* ui, int rows);
    Draw draw{};
    std::array<uintptr_t, 16> methods{};
};
// Display (5 + 1 = 6 rows) and Audio (4 + 2 = 6 rows) both move their stock row-3 note down to row 4.5.
Page pages[]{{0x512260, 1.5f, 7ull, DisplayRows}, {0x545d10, 1.5f, 0x4000000006ull, AudioRows}, {0x5006c0, 0.f, 7ull, GalleryRows}};

template <size_t I> void PS4_SYSV_ABI HostDraw(Screen* screen, Menu* ui, u8 active, u8 focus, float time) {
    Page& page = pages[I];
    if (!active) return page.draw(screen, ui, active, focus, time);
    DetectLanguage();
    host = {ui->methods, 0, page.note_shift, page.appended_help};
    std::copy_n(host.methods, proxy.size(), proxy.begin());
    proxy[0x58 / 8] = reinterpret_cast<uintptr_t>(&MoveNote);
    proxy[0x70 / 8] = reinterpret_cast<uintptr_t>(&MoveHelp);
    proxy[0xa8 / 8] = reinterpret_cast<uintptr_t>(&CountAdjust);
    ui->methods = proxy.data();
    page.draw(screen, ui, active, focus, time);
    ui->methods = host.methods;
    page.append(screen, ui, host.rows);
}

// Like OpenCustomPage: keep the page's lifetime, pause handling and transitions, and override only this instance's draw.
template <size_t I> Screen** PS4_SYSV_ABI OpenPage(Screen** out, int paused) {
    Page& page = pages[I];
    Screen* screen = *Game<Screen**(PS4_SYSV_ABI*)(Screen**, int)>(page.factory)(out, paused);
    page.draw = reinterpret_cast<Draw>(screen->methods[0x68 / 8]);
    std::copy_n(screen->methods, page.methods.size(), page.methods.begin());
    page.methods[0x68 / 8] = reinterpret_cast<uintptr_t>(&HostDraw<I>);
    screen->methods = page.methods.data();
    save_failed = false;
    return out;
}

// The game's Yes/No confirmation (Screen_Dialog, flags 0xc0 as its own confirmations). No pops back to the main menu;
// Yes uses a no-op action (0x4f1770) so the dialog stays on screen without flashing the main menu while exiting.
Draw quit_dialog_draw;
bool quitting;
bool(PS4_SYSV_ABI* debug_entry)();

bool PS4_SYSV_ABI IgnoreButton(Menu*, int) { return false; }

void PS4_SYSV_ABI QuitDialogDraw(Screen* screen, Menu* ui, u8 active, u8 focus, float time) {
    if (quitting) {
        uintptr_t* original = ui->methods;
        std::copy_n(original, proxy.size(), proxy.begin());
        proxy[0xe8 / 8] = reinterpret_cast<uintptr_t>(&IgnoreButton);
        ui->methods = proxy.data();
        quit_dialog_draw(screen, ui, active, focus, time);
        ui->methods = original;
        return;
    }
    quit_dialog_draw(screen, ui, active, focus, time);
    if (reinterpret_cast<const u8*>(screen)[0x94]) {
        quitting = true;
        reinterpret_cast<u64*>(screen)[0x38 / 8] = 0;  // hide YES/NO prompt once confirmed
        Sound(0x125);
        // After the confirmation sound.
        SDL_AddTimer(600, [](void*, SDL_TimerID, u32) -> u32 {
            SDL_Event quit{};
            quit.type = SDL_EVENT_QUIT;
            SDL_PushEvent(&quit);
            return 0;
        }, nullptr);
    }
}

void AskQuit(Screen* menu) {
    void *text, *type;
    Game<void(PS4_SYSV_ABI*)(void**, const char*)>(0xc82b90)(&text, Tr("Quit the game?"));
    Game<void(PS4_SYSV_ABI*)(void**, const char*)>(0xc82b90)(&type, "FullScreenDialog");
    Action yes{}, no{};
    Game<Action*(PS4_SYSV_ABI*)(Action*)>(0x4f1770)(&yes);
    Game<Action*(PS4_SYSV_ABI*)(Action*, const char*, int)>(0x4f17b0)(&no, nullptr, 0);
    Screen* dialog{};
    Game<Screen**(PS4_SYSV_ABI*)(Screen**, void**, u64, Action*, Action*, void**, int, bool)>(0x4fcec0)(
        &dialog, &text, 0xc0, &yes, &no, &type, 0, false);
    for (Action* action : {&yes, &no}) {
        Game<void(PS4_SYSV_ABI*)(void**)>(0xc82b60)(&action->name);
        Release(action->child);
    }
    Game<void(PS4_SYSV_ABI*)(void**)>(0xc82b60)(&type);
    Game<void(PS4_SYSV_ABI*)(void**)>(0xc82b60)(&text);
    static std::array<uintptr_t, 18> methods;  // Screen_Dialog vtable has 17 slots (0x00..0x80)
    quit_dialog_draw = reinterpret_cast<Draw>(dialog->methods[0x68 / 8]);
    std::copy_n(dialog->methods, methods.size(), methods.begin());
    methods[0x68 / 8] = reinterpret_cast<uintptr_t>(&QuitDialogDraw);
    dialog->methods = methods.data();
    Navigate(menu, dialog);
}

// The "player 1" and "player 2" rows of the controller select screen push the game's configuration screen with
// Screen::SetAction: ours opens over the select screen instead. The caller releases the screen it made.
void PS4_SYSV_ABI OpenControls(Screen*, const Action* action, u8) {
    DetectLanguage();
    DeadNationControlsUi::Open(int(reinterpret_cast<const u32*>(action->child)[0x34 / 4]), int(language));  // its player, 0 or 1
}

// The select screen's row builder: Players 1 and 2 are its stock rows, and our toggle goes below them.
using SelectRows = void(PS4_SYSV_ABI*)(Screen*, Menu*, u32);
SelectRows select_rows;
void PS4_SYSV_ABI ControllerRows(Screen* screen, Menu* ui, u32 zero) {
    uintptr_t* original = ui->methods;
    host = {original, 0, 0.f, 0x4000000006ull};
    std::copy_n(original, proxy.size(), proxy.begin());
    proxy[0x70 / 8] = reinterpret_cast<uintptr_t>(&MoveHelp);
    proxy[0xa8 / 8] = reinterpret_cast<uintptr_t>(&CountAdjust);
    ui->methods = proxy.data();
    select_rows(screen, ui, zero);
    ui->methods = original;
    if (Step(ui, Tr("Controller in background"))) {
        Extras::SetControllerInBackground(!Extras::ControllerInBackground());
        Extras::Save();
    }
    Values value{ui, host.rows, ui->Call<int>(0xb0), ui->Call<int>(0x80)};
    value(OnOff(Extras::ControllerInBackground()));
}

// Runs where the main menu asks for its debug entry, after the last retail item. Returns that answer.
bool PS4_SYSV_ABI AddQuit(Menu* ui, Screen* menu) {
    DetectLanguage();
    if (Button(ui, Tr("Quit Game"))) AskQuit(menu);
    return debug_entry();
}
} // namespace

int DeadNationTextLanguage() {
    DetectLanguage();
    return int(language);
}

void AddDeadNationMenu(std::vector<MemoryPatch>& patches, Core::Module& eboot, const Config& config, EbootVersion version) {
    const bool us = version == EbootVersion::DeadNationCusa00236;
    helpers = eboot.GetBaseAddress() + (us ? 0 : 0x230);
    running = saved = config;
    const u64 site = us ? 0xe56b95 : 0xe56df5;
    constexpr u64 relay = 0x13b7000;
    // Options_Rows keeps the UI in r13 and the parent screen at [rbp-0x368].
    MemoryPatch entry{site, {0xbf, 0xe4, 1, 0, 0, 0xbe, 1, 0, 0, 0, 0xe8, u8(us ? 0xdc : 0xac), 4, 0xea, 0xff},
                            {0x4c, 0x89, 0xef, 0x48, 0x8b, 0xb5, 0x98, 0xfc, 0xff, 0xff, 0xe8, 0, 0, 0, 0}};
    const s32 displacement = s32(relay - (site + 15));
    std::memcpy(entry.replacement.data() + 11, &displacement, sizeof(displacement));
    MemoryPatch jump{relay, std::vector<u8>(14), {0xff, 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}};
    const auto target = reinterpret_cast<uintptr_t>(&AddGraphics);
    std::memcpy(jump.replacement.data() + 6, &target, sizeof(target));
    patches.push_back(std::move(entry));
    patches.push_back(std::move(jump));

    // Main menu rows: the call asking for the debug entry (false in retail) goes through AddQuit with the UI (r15) and the screen (r13).
    const u64 quit_site = us ? 0xe4469b : 0xe448fb;
    constexpr u64 quit_relay = 0x13b7040;
    debug_entry = reinterpret_cast<bool(PS4_SYSV_ABI*)()>(eboot.GetBaseAddress() + (us ? 0x443460 : 0x443500));
    MemoryPatch quit_call{quit_site, {0xe8, u8(us ? 0xc0 : 0), u8(us ? 0xed : 0xec), 0x5f, 0xff}, {0xe8, 0, 0, 0, 0}};
    const s32 quit_displacement = s32(quit_relay - (quit_site + 5));
    std::memcpy(quit_call.replacement.data() + 1, &quit_displacement, sizeof(quit_displacement));
    MemoryPatch quit_jump{quit_relay, std::vector<u8>(20), {0x4c, 0x89, 0xff, 0x4c, 0x89, 0xee, 0xff, 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}};
    const auto quit_target = reinterpret_cast<uintptr_t>(&AddQuit);
    std::memcpy(quit_jump.replacement.data() + 12, &quit_target, sizeof(quit_target));
    patches.push_back(std::move(quit_call));
    patches.push_back(std::move(quit_jump));

    // Options_Rows opens Display and Audio settings through OpenPage, which adds our rows to theirs.
    play_sound = reinterpret_cast<decltype(play_sound)>(eboot.GetBaseAddress() + (us ? 0x4d84c0 : 0x4d8560));
    const auto open = [&](u64 call, std::vector<u8> original, u64 page_relay, uintptr_t page_target) {
        MemoryPatch site{call, std::move(original), {0xe8, 0, 0, 0, 0}};
        const s32 to = s32(page_relay - (call + 5));
        std::memcpy(site.replacement.data() + 1, &to, sizeof(to));
        MemoryPatch page_jump{page_relay, std::vector<u8>(14), {0xff, 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}};
        std::memcpy(page_jump.replacement.data() + 6, &page_target, sizeof(page_target));
        patches.push_back(std::move(site));
        patches.push_back(std::move(page_jump));
    };
    open(us ? 0xe56b25 : 0xe56d85, {0xe8, u8(us ? 0x36 : 0x06), 0xb7, 0x6b, 0xff}, 0x13b7080, reinterpret_cast<uintptr_t>(&OpenPage<0>));
    open(us ? 0xe56c1d : 0xe56e7d, {0xe8, u8(us ? 0xee : 0xbe), 0xf0, 0x6e, 0xff}, 0x13b70a0, reinterpret_cast<uintptr_t>(&OpenPage<1>));
    // Controller select screen, players 1 and 2.
    open(us ? 0xe588d9 : 0xe58b39, {0xe8, u8(us ? 0xf2 : 0xc2), 0x91, 0x69, 0xff}, 0x13b70c0, reinterpret_cast<uintptr_t>(&OpenControls));
    open(us ? 0xe589cb : 0xe58c2b, {0xe8, u8(us ? 0x00 : 0xd0), u8(us ? 0x91 : 0x90), 0x69, 0xff}, 0x13b70e0, reinterpret_cast<uintptr_t>(&OpenControls));
    // The select screen's rows builder, called from its frame function with the UI and screen.
    select_rows = reinterpret_cast<SelectRows>(eboot.GetBaseAddress() + (us ? 0xe587e0 : 0xe58a40));
    open(us ? 0xe587af : 0xe58a0f, {0xe8, 0x2c, 0, 0, 0}, 0x13b7240, reinterpret_cast<uintptr_t>(&ControllerRows));
    // Gallery select screen: its Trophies row (after the prompts' relays, which end near 0x13b71e8).
    open(us ? 0xe445d4 : 0xe44834, {0xe8, u8(us ? 0xe7 : 0xb7), 0xc0, 0x6b, 0xff}, 0x13b7200, reinterpret_cast<uintptr_t>(&OpenPage<2>));
}
void LogUpscalerLibraries() {
    Log(std::format("Upscaler libraries: DLSS {}, FSR {}", DlssLibraryFound() ? "found" : "missing", FsrLibraryFound() ? "found" : "missing"));
}
} // namespace Fastnation
