// SPDX-License-Identifier: GPL-2.0-or-later
#include "present/trophy_toast.h"
#include <imgui_internal.h>
#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include "debug/debug.h"
#include "present/presenter.h"
#include "ui/deadnation_controls_ui.h"
#include "ui/fastnation_ui_theme.h"
#include "ui/imgui_layer.h"
#include "ui/imgui_texture.h"
#include "ui/trophies.h"

namespace Fastnation::TrophyToast {
namespace {
using Clock = std::chrono::steady_clock;
constexpr float kFadeIn = 0.30f, kHold = 3.0f, kFadeOut = 0.45f;
constexpr float kDuration = kFadeIn + kHold + kFadeOut;

float Scale(ImVec2 size) {
    return std::min({size.x / 424.0f, size.y / 240.0f,
        std::max(0.65f, std::min(size.x / 1920.0f, size.y / 1080.0f))});
}

int IconPixels(float scale) { return int(std::round(51 * scale)); }

struct Trophy {
    std::string name;
    ImGui::RefCountedTexture icon;
    const char* label;
};

void DrawToast(const Trophy& trophy, float alpha) {
    using UI::Fade;
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    const float scale = Scale(size);
    if (scale <= 0.0f || alpha <= 0.0f) return;

    auto* list = ImGui::GetForegroundDrawList();
    auto* font = DeadNationControlsUi::BoldFont();
    const auto image = trophy.icon.GetTexture();
    const bool has_name = !trophy.name.empty();
    const float width = 344 * scale, pad = 15 * scale, box = 51 * scale;
    const float inset = trophy.icon ? box + 13 * scale : 0;
    const float text_width = width - 2 * pad - inset;
    const float label_px = (has_name ? 13 : 17) * scale, name_px = 23 * scale;
    const float label_h = font->CalcTextSizeA(label_px, FLT_MAX, text_width, trophy.label).y;
    const float name_y = label_h + 4 * scale;
    const float text_h = has_name ? name_y + font->CalcTextSizeA(name_px, FLT_MAX, text_width, trophy.name.c_str()).y : label_h;
    const float margin = 36 * scale, rounding = 5 * scale;
    const ImVec2 lo{std::round(size.x - margin - width), std::round(margin)};
    const ImVec2 hi = lo + ImVec2{width, std::max(box, text_h) + 22 * scale};
    const int first = list->VtxBuffer.Size;
    list->AddRectFilled(lo, hi, Fade(IM_COL32(9, 9, 11, 245), alpha), rounding);
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(list, first, list->VtxBuffer.Size, lo, {hi.x, lo.y},
        IM_COL32(9, 9, 11, 255), IM_COL32(25, 22, 24, 255));
    list->AddRect(lo, hi, Fade(IM_COL32(238, 238, 238, 255), alpha), rounding, std::max(1.f, 1.7f * scale));

    const float center_y = (lo.y + hi.y) * .5f;
    const ImU32 white = Fade(IM_COL32_WHITE, alpha);
    if (trophy.icon && image.im_id.GetTexID() != ImTextureID_Invalid) {
        const float fit = IconPixels(scale) / float(std::max(image.width, image.height));
        const ImVec2 extent{std::round(fit * image.width), std::round(fit * image.height)};
        const ImVec2 start = ImFloor(ImVec2{lo.x + pad + box * .5f, center_y} - extent * .5f + ImVec2{.5f});
        list->AddImage(image.im_id, start, start + extent, {}, {1, 1}, white);
    }

    const ImVec2 text{lo.x + pad + inset, std::round(center_y - text_h * .5f)};
    list->AddText(font, label_px, text, white, trophy.label, nullptr, text_width);
    if (has_name) list->AddText(font, name_px, text + ImVec2{0, name_y}, white, trophy.name.c_str(), nullptr, text_width);
}

class Layer final : public ImGui::Layer {
public:
    void Enqueue(Trophy trophy) {
        std::scoped_lock lock(mutex);
        const bool first = queue.empty();
        queue.push_back(std::move(trophy));
        if (first) AddLayer(this);
    }

    void Draw() override {
        const auto now = Clock::now();
        const Trophy* trophy;
        float elapsed;
        {
            std::scoped_lock lock(mutex);
            if (shown == Clock::time_point{}) shown = now;
            elapsed = std::chrono::duration<float>(now - shown).count();
            if (elapsed >= kDuration) {
                queue.pop_front();
                shown = {};
                if (queue.empty()) {
                    RemoveLayer(this);
                    Presenter::Redraw();
                    return;
                }
                shown = now;
                elapsed = 0.0f;
            }
            trophy = &queue.front(); // Producers only append, preserving references to queued entries.
        }
        const float fade = std::min({1.0f, elapsed / kFadeIn, (kDuration - elapsed) / kFadeOut});
        DrawToast(*trophy, fade * fade * (3.0f - 2.0f * fade));
    }

private:
    std::mutex mutex;
    std::deque<Trophy> queue;
    Clock::time_point shown;
};

Layer layer;
} // namespace

void Show(int id, int language) {
    const auto [width, height] = Presenter::WindowSize();
    // Prefilter once on the trophy worker. Bilinear sampling alone skips texels at this reduction.
    const int pixels = IconPixels(Scale({float(width), float(height)}));
    const auto name = id < 0 ? std::string_view{} : Trophies::Name(id, language);
    auto icon = id < 0 ? ImGui::RefCountedTexture{} : Trophies::DecodeIcon(id, pixels);
    layer.Enqueue({std::string(name), std::move(icon), DeadNationControlsUi::TrophyUnlockedLabel(language)});
}
} // namespace Fastnation::TrophyToast

#ifdef _WIN32
extern "C" __declspec(dllexport)
#else
extern "C" __attribute__((visibility("default")))
#endif
int fastnation_debug_trophy_toast() {
    if (!Fastnation::DebugEnabled()) return 0;
    Fastnation::TrophyToast::Show();
    return 1;
}
