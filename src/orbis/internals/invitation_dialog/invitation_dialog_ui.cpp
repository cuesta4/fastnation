// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstring>
#include <string>
#include <imgui.h>

#include "orbis/logging/log.h"
#include "orbis/internals/invitation_dialog/invitation_dialog_ui.h"
#include "ui/imgui_std.h"

static constexpr ImVec2 BUTTON_SIZE{130.0f, 30.0f};

namespace Libraries::InvitationDialog {

using CommonDialog::Result;
using CommonDialog::Status;

InvitationDialogUi::InvitationDialogUi(Status* status, DialogState* state)
    : status(status), state(state) {
    if (status && *status == Status::RUNNING) {
        first_render = true;
        AddLayer(this);
    }
}

InvitationDialogUi::~InvitationDialogUi() {
    Finish(Result::OK);
}

InvitationDialogUi::InvitationDialogUi(InvitationDialogUi&& other) noexcept
    : Layer(other), first_render(other.first_render), status(other.status), state(other.state) {
    other.status = nullptr;
    other.state = nullptr;
}

InvitationDialogUi& InvitationDialogUi::operator=(InvitationDialogUi&& other) noexcept {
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

void InvitationDialogUi::Finish(Result result) {
    if (state) {
        state->result = result;
    }
    if (status) {
        *status = Status::FINISHED;
    }
    status = nullptr;
    RemoveLayer(this);
}

void InvitationDialogUi::Draw() {
    using namespace ImGui;
    if (status == nullptr || *status != Status::RUNNING || state == nullptr) {
        return;
    }
    const auto& io = GetIO();
    const ImVec2 window_size{
        std::min(io.DisplaySize.x, 500.0f),
        std::min(io.DisplaySize.y, 320.0f),
    };

    CentralizeNextWindow();
    SetNextWindowSize(window_size);
    SetNextWindowCollapsed(false);
    if (first_render || !io.NavActive) {
        SetNextWindowFocus();
    }
    KeepNavHighlight();
    if (Begin("Invitation Dialog##InvitationDialog", nullptr,
              ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings)) {
        DrawPrettyBackground();

        const bool send_mode = state->mode == ORBIS_INVITATION_DIALOG_MODE_SEND;
        SetWindowFontScale(1.3f);
        Text("%s", send_mode ? "Send Invitation" : "Invitations");
        SetWindowFontScale(1.0f);
        Separator();
        Spacing();

        if (send_mode) {
            if (!state->session_id.empty()) {
                TextWrapped("Session: %s", state->session_id.c_str());
            }
            if (state->user_editable) {
                // No friend list source without NpHandler; Send stays disabled.
                TextDisabled("No friends available.");
            } else {
                std::string to;
                for (const auto& oid : state->online_ids) {
                    const size_t n = strnlen(oid.data, sizeof(oid.data));
                    to += (to.empty() ? "" : ", ") + std::string(oid.data, n);
                }
                for (const auto id : state->account_ids) {
                    to += (to.empty() ? "" : ", ") + std::to_string(id);
                }
                if (!to.empty()) {
                    TextWrapped("To: %s", to.c_str());
                }
            }
            if (!state->message.empty()) {
                Spacing();
                TextWrapped("Message: %s", state->message.c_str());
            }
        } else {
            TextWrapped("You have no pending invitations.");
        }

        const auto ws = GetWindowSize();
        const float y = ws.y - 10.0f - BUTTON_SIZE.y;

        if (send_mode) {
            // Without a friend picker only the fixed-recipient list can be sent.
            const bool send_disabled = state->user_editable;
            SetCursorPos({ws.x / 2.0f - BUTTON_SIZE.x - 10.0f, y});
            BeginDisabled(send_disabled);
            if (Button("Send", BUTTON_SIZE)) {
                for (const auto& oid : state->online_ids) {
                    const size_t n = strnlen(oid.data, sizeof(oid.data));
                    state->sent_online_ids.emplace_back(oid.data, n);
                }
                state->sent_account_ids = state->account_ids;
                LOG_INFO(Lib_InvitationDialog, "invitation completed locally (no NpHandler)");
                Finish(Result::OK);
            }
            EndDisabled();
            if (first_render && !send_disabled) {
                SetItemCurrentNavFocus();
            }
            SameLine();
            SetCursorPos({ws.x / 2.0f + 10.0f, y});
            if (Button("Cancel", BUTTON_SIZE)) {
                Finish(Result::USER_CANCELED);
            }
            if (first_render && send_disabled) {
                SetItemCurrentNavFocus();
            }
        } else {
            SetCursorPos({ws.x / 2.0f - BUTTON_SIZE.x / 2.0f, y});
            if (Button("Cancel", BUTTON_SIZE)) {
                Finish(Result::USER_CANCELED);
            }
            if (first_render) {
                SetItemCurrentNavFocus();
            }
        }
    }
    End();

    first_render = false;
}

} // namespace Libraries::InvitationDialog
