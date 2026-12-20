// SPDX-License-Identifier: GPL-2.0-or-later
#include "present/splash.h"
#include <imgui.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include "orbis/common/elf_info.h"
#include "ui/imgui_layer.h"
#include "ui/imgui_texture.h"
#include "main/host.h"

namespace Fastnation::Splash {
namespace {
std::atomic<bool> start_menu;
std::atomic<bool> probe_frames;
std::atomic<std::chrono::steady_clock::rep> first_frame{};

class Layer final : public ImGui::Layer {
public:
    Layer(ImGui::RefCountedTexture texture, bool logos) : texture(std::move(texture)), logos(logos) {}
    void Draw() override {
        if (removed) return;
        const auto first = first_frame.load(std::memory_order_acquire);
        const bool intro_ready = first && std::chrono::steady_clock::now().time_since_epoch() - std::chrono::steady_clock::duration(first) >= std::chrono::seconds(2);
        if (start_menu.load() || (logos && intro_ready)) {
            probe_frames.store(false, std::memory_order_release);
            removed = true, texture = {};
            RemoveLayer(this);
            return;
        }
        const ImVec2 size = ImGui::GetIO().DisplaySize;
        auto* list = ImGui::GetBackgroundDrawList();
        list->AddRectFilled({}, size, IM_COL32_BLACK);
        const auto image = texture.GetTexture();
        const float scale = std::min(size.x / image.width, size.y / image.height);
        const ImVec2 origin{(size.x - image.width * scale) / 2, (size.y - image.height * scale) / 2};
        list->AddImage(image.im_id, origin, {size.x - origin.x, size.y - origin.y});
    }

private:
    ImGui::RefCountedTexture texture;
    bool logos, removed{};
};
std::optional<Layer> layer;
} // namespace

void Show(bool logos) {
    ImGui::RefCountedTexture texture;
    for (const char* name : {"pic1.png", "pic0.png"}) {
        const auto image = Common::ElfInfo::Instance().GetGameFolder() / "sce_sys" / name;
        if (std::filesystem::exists(image) && (texture = ImGui::RefCountedTexture::DecodePngFile(image))) break;
        Log(std::string("Cannot load ") + name);
    }
    if (!texture) return Log("No splash image; starting without a splash screen");
    probe_frames.store(logos, std::memory_order_release);
    layer.emplace(std::move(texture), logos);
    ImGui::Layer::AddLayer(&*layer);
}

bool NeedsFrameProbe() { return probe_frames.load(std::memory_order_acquire) && !first_frame.load(std::memory_order_acquire); }
void NonBlackFrame() {
    auto expected = std::chrono::steady_clock::rep{};
    first_frame.compare_exchange_strong(expected, std::chrono::steady_clock::now().time_since_epoch().count(), std::memory_order_release);
}

void Reveal() { start_menu = true; }
void Dismiss() {
    Reveal();
    MarkLaunchReady();
}

bool IsStartMenuMusic(const char* path) { return std::strstr(path, "MENU_LOOP") != nullptr; }
} // namespace Fastnation::Splash
