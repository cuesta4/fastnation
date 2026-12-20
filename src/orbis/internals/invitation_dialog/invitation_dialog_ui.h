// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>
#include <vector>

#include "orbis/internals/invitation_dialog/invitation_dialog.h"
#include "ui/imgui_layer.h"

namespace Libraries::InvitationDialog {

// Data captured at Open()/OpenA(), displayed by the UI layer, and read back by
// GetResult()/GetResultA(). shadPS4 fills the RECV list from NpHandler; fastnation
// has no NpHandler yet, so the pending list stays empty.
struct DialogState {
    struct PendingInvitation {
        std::string invitation_id;
        std::string from_npid;
    };

    s32 mode = ORBIS_INVITATION_DIALOG_MODE_INVALID;
    CommonDialog::Result result = CommonDialog::Result::OK;
    bool user_editable = false; // USERENABLE recipient list (user picks in UI)
    // RECV: pending invitations (always empty without NpHandler) plus the selected index.
    std::vector<PendingInvitation> recv_invitations;
    int recv_selected = -1;
    std::string message;
    Libraries::UserService::OrbisUserServiceUserId user_id =
        Libraries::UserService::ORBIS_USER_SERVICE_USER_ID_INVALID;
    std::string session_id;
    void* callback_arg = nullptr;
    s32 error_code = 0;
    // USERDISABLE fixed recipient lists resolved at Open. Only one is populated per dialog:
    // online IDs (non-A path) or account IDs (A accountIds path).
    std::vector<Libraries::Np::OrbisNpOnlineId> online_ids;
    std::vector<Libraries::Np::OrbisNpAccountId> account_ids;
    // Recipients actually sent (SEND mode), echoed back by GetResult/GetResultA.
    std::vector<std::string> sent_online_ids;
    std::vector<Libraries::Np::OrbisNpAccountId> sent_account_ids;
};

// ImGui layer that renders the invitation dialog. Without NpHandler there is no
// friend picker and nothing to send to: a fixed-recipient Send completes locally
// (recording the recipients for GetResult), and every other path ends via Cancel.
class InvitationDialogUi final : public ImGui::Layer {
    bool first_render{false};
    CommonDialog::Status* status{nullptr};
    DialogState* state{nullptr};

public:
    explicit InvitationDialogUi(CommonDialog::Status* status = nullptr,
                                DialogState* state = nullptr);
    ~InvitationDialogUi() override;
    InvitationDialogUi(const InvitationDialogUi&) = delete;
    InvitationDialogUi& operator=(const InvitationDialogUi&) = delete;
    InvitationDialogUi(InvitationDialogUi&& other) noexcept;
    InvitationDialogUi& operator=(InvitationDialogUi&& other) noexcept;

    // Records the call result and transitions the dialog to FINISHED.
    void Finish(CommonDialog::Result result);

    void Draw() override;
};

} // namespace Libraries::InvitationDialog
