// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <string>
#include <string_view>
#include <fmt/format.h>
#include <imgui.h>

#include "orbis/logging/log.h"
#include "orbis/internals/game_custom_data_dialog/game_custom_data_dialog_ui.h"
#include "ui/imgui_std.h"

namespace Libraries::GameCustomDataDialog {

using CommonDialog::Result;
using CommonDialog::Status;

namespace {

constexpr ImVec2 kButtonSize{130.0f, 30.0f};
constexpr ImVec2 kThumbnailMax{192.0f, 108.0f};

std::string DescribeExpiry(s32 minutes) {
    if (minutes <= 0) {
        return "never";
    }
    if (minutes % (24 * 60) == 0) {
        const s32 days = minutes / (24 * 60);
        return fmt::format("in {} day{}", days, days == 1 ? "" : "s");
    }
    if (minutes % 60 == 0) {
        const s32 hours = minutes / 60;
        return fmt::format("in {} hour{}", hours, hours == 1 ? "" : "s");
    }
    return fmt::format("in {} minute{}", minutes, minutes == 1 ? "" : "s");
}

std::string Join(const std::vector<std::string>& items) {
    std::string out;
    for (const auto& item : items) {
        out += (out.empty() ? "" : ", ") + item;
    }
    return out;
}

void DrawThumbnail(const ImGui::RefCountedTexture& texture, bool has, ImVec2 max) {
    if (!has) {
        ImGui::Dummy(max);
        return;
    }
    ImVec2 size = max;
    if (texture) {
        const auto image = texture.GetTexture();
        if (image.width != 0 && image.height != 0) {
            const float scale = std::min(max.x / image.width, max.y / image.height);
            size = ImVec2(image.width * scale, image.height * scale);
        }
        if (image.im_id._TexData != nullptr) {
            ImGui::Image(image.im_id, size);
        } else {
            ImGui::Dummy(size); // still registering
        }
    } else {
        ImGui::Dummy(size); // still decoding
    }
}

} // namespace

GameCustomDataDialogUi::GameCustomDataDialogUi(Status* status, DialogState* state)
    : status(status), state(state) {
    if (status && *status == Status::RUNNING) {
        first_render = true;
        AddLayer(this);
    }
}

GameCustomDataDialogUi::~GameCustomDataDialogUi() {
    Finish(Result::USER_CANCELED);
}

GameCustomDataDialogUi::GameCustomDataDialogUi(GameCustomDataDialogUi&& other) noexcept
    : Layer(other), first_render(other.first_render), status(other.status), state(other.state) {
    other.status = nullptr;
    other.state = nullptr;
}

GameCustomDataDialogUi& GameCustomDataDialogUi::operator=(GameCustomDataDialogUi&& other) noexcept {
    first_render = other.first_render;
    status = other.status;
    state = other.state;
    other.status = nullptr;
    other.state = nullptr;
    if (status && *status == Status::RUNNING) {
        first_render = true;
        AddLayer(this);
    }
    return *this;
}

void GameCustomDataDialogUi::Finish(Result result) {
    if (status && *status == Status::RUNNING) {
        if (state) {
            state->result = result;
        }
        LOG_INFO(Lib_GameCustomDataDialog, "finished: {}",
                 result == Result::OK ? "OK" : "USER_CANCELED");
        *status = Status::FINISHED;
    }
    status = nullptr;
    RemoveLayer(this);
}

// send

void GameCustomDataDialogUi::DrawSend() {
    using namespace ImGui;
    const auto ws = GetWindowSize();
    const float content_height = ws.y - GetCursorPosY() - kButtonSize.y - 20.0f;

    if (BeginChild("##gcd_content", ImVec2(0.0f, content_height), false)) {
        if (state->has_thumbnail) {
            DrawThumbnail(state->thumbnail, true, kThumbnailMax);
            SameLine();
        }
        BeginGroup();
        SetWindowFontScale(1.15f);
        TextWrapped("%s", state->data_name.c_str());
        SetWindowFontScale(1.0f);
        TextWrapped("%s", state->data_detail.c_str());
        Spacing();
        if (state->mode == ORBIS_GAME_CUSTOM_DATA_DIALOG_MODE_SEND_URL) {
            TextDisabled("Link: %s%s", state->data_url.c_str(),
                         state->with_item_id ? " (+ item ID)" : "");
        } else {
            TextDisabled("Attached game data: %u bytes", state->data_size);
        }
        TextDisabled("Expires: %s", DescribeExpiry(state->expire_minutes).c_str());
        if (!state->platforms.empty()) {
            TextDisabled("Platforms: %s", Join(state->platforms).c_str());
        }
        EndGroup();

        Spacing();
        Text("Message");
        InputTextExLimited("##gcd_message", nullptr, state->message.data(),
                           static_cast<int>(state->message.size()), ImVec2(-1.0f, 70.0f),
                           ImGuiInputTextFlags_Multiline,
                           ORBIS_GAME_CUSTOM_DATA_DIALOG_MAX_USER_MSG_SIZE);

        Spacing();
        if (!state->user_editable) {
            std::vector<std::string> to = state->fixed_online_ids;
            for (const auto id : state->fixed_account_ids) {
                to.push_back(fmt::format("account {}", id));
            }
            TextWrapped("To: %s", Join(to).c_str());
        } else {
            // No friend list source without NpHandler; Send stays disabled.
            TextWrapped("To: choose up to %u friend%s", state->user_max_count,
                        state->user_max_count == 1 ? "" : "s");
            TextDisabled("No friends available.");
        }
    }
    EndChild();

    const float y = ws.y - 10.0f - kButtonSize.y;
    const bool send_disabled = state->user_editable;
    SetCursorPos({ws.x / 2.0f - kButtonSize.x - 10.0f, y});
    BeginDisabled(send_disabled);
    const bool send = Button("Send", kButtonSize);
    EndDisabled();
    if (first_render && !send_disabled) {
        SetItemCurrentNavFocus();
    }
    SameLine();
    SetCursorPos({ws.x / 2.0f + 10.0f, y});
    const bool cancel = Button("Cancel", kButtonSize);
    if (first_render && send_disabled) {
        SetItemCurrentNavFocus();
    }
    if (cancel) {
        LOG_INFO(Lib_GameCustomDataDialog, "player cancelled sending '{}'", state->data_name);
        Finish(Result::USER_CANCELED);
    } else if (send) {
        // No NpHandler in fastnation: record the fixed recipients and finish locally.
        std::vector<std::string> to = state->fixed_online_ids;
        for (const auto id : state->fixed_account_ids) {
            to.push_back(std::to_string(id));
        }
        LOG_INFO(Lib_GameCustomDataDialog, "player pressed Send: '{}' to {}", state->data_name,
                 Join(to));
        LOG_INFO(Lib_GameCustomDataDialog, "  final message: {:?}",
                 std::string_view(state->message.data()));
        state->sent_online_ids = state->fixed_online_ids;
        state->sent_account_ids = state->fixed_account_ids;
        Finish(Result::OK);
    }
}

// receive

void GameCustomDataDialogUi::DrawReceive() {
    using namespace ImGui;
    const auto ws = GetWindowSize();
    const float content_height = ws.y - GetCursorPosY() - kButtonSize.y - 20.0f;

    if (BeginChild("##gcd_received", ImVec2(0.0f, content_height), false)) {
        // No NpHandler in fastnation: nothing can be received.
        TextWrapped("There is no game data for you.");
    }
    EndChild();

    const float y = ws.y - 10.0f - kButtonSize.y;
    SetCursorPos({ws.x / 2.0f - kButtonSize.x - 10.0f, y});
    BeginDisabled(true);
    Button("Use", kButtonSize);
    EndDisabled();
    SameLine();
    SetCursorPos({ws.x / 2.0f + 10.0f, y});
    const bool close = Button("Close", kButtonSize);
    if (first_render) {
        SetItemCurrentNavFocus();
    }
    if (close) {
        Finish(Result::USER_CANCELED);
    }
}

void GameCustomDataDialogUi::Draw() {
    using namespace ImGui;
    if (status == nullptr || *status != Status::RUNNING || state == nullptr) {
        return;
    }
    const bool receive = state->mode == ORBIS_GAME_CUSTOM_DATA_DIALOG_MODE_RECV;

    const auto& io = GetIO();
    const ImVec2 window_size{
        std::min(io.DisplaySize.x, 620.0f),
        std::min(io.DisplaySize.y, 460.0f),
    };
    CentralizeNextWindow();
    SetNextWindowSize(window_size);
    SetNextWindowCollapsed(false);
    if (first_render || !io.NavActive) {
        SetNextWindowFocus();
    }
    KeepNavHighlight();
    if (Begin("Game Custom Data Dialog##GameCustomDataDialog", nullptr,
              ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings)) {
        DrawPrettyBackground();
        SetWindowFontScale(1.3f);
        Text("%s", receive ? "Received Game Data" : "Send Game Data");
        SetWindowFontScale(1.0f);
        Separator();
        Spacing();
        if (receive) {
            DrawReceive();
        } else {
            DrawSend();
        }
    }
    End();

    first_render = false;
}

} // namespace Libraries::GameCustomDataDialog
