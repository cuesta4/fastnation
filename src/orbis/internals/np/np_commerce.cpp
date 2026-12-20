// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Offline port of shadPS4 np_commerce.cpp's state machine, without its UI
// dialog: Open finishes immediately as USER_CANCELED, which is how the
// dialog ends with no store reachable.

#include <cstring>
#include <fmt/format.h>

#include "orbis/internals/error_codes.h"
#include "orbis/internals/libs.h"
#include "orbis/internals/np/np_commerce.h"
#include "orbis/logging/log.h"

namespace Libraries::Np::NpCommerce {
namespace {

Status g_dialog_status = Status::NONE;
s32 g_result_code = ORBIS_COMMON_DIALOG_RESULT_USER_CANCELED;
s32 g_mode = ORBIS_NP_COMMERCE_DIALOG_MODE_CATEGORY;
void* g_user_data = nullptr;

} // namespace

s32 PS4_SYSV_ABI sceNpCommerceDialogInitialize() {
    LOG_INFO(Lib_NpCommerce, "called");
    if (g_dialog_status != Status::NONE) {
        return static_cast<s32>(Error::ALREADY_INITIALIZED);
    }
    g_dialog_status = Status::INITIALIZED;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpCommerceDialogTerminate() {
    LOG_INFO(Lib_NpCommerce, "called");
    if (g_dialog_status == Status::NONE) {
        return static_cast<s32>(Error::NOT_INITIALIZED);
    }
    g_dialog_status = Status::NONE;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpCommerceDialogUpdateStatus() {
    LOG_DEBUG(Lib_NpCommerce, "called, status = {}", static_cast<u32>(g_dialog_status));
    return static_cast<s32>(g_dialog_status);
}

s32 PS4_SYSV_ABI sceNpCommerceDialogGetResult(OrbisNpCommerceDialogResult* result) {
    if (result == nullptr) {
        return static_cast<s32>(Error::ARG_NULL);
    }
    if (g_dialog_status != Status::FINISHED) {
        return static_cast<s32>(Error::NOT_FINISHED);
    }
    result->result = g_result_code;
    result->authorized = g_mode == ORBIS_NP_COMMERCE_DIALOG_MODE_PLUS &&
                         g_result_code == ORBIS_NP_COMMERCE_DIALOG_RESULT_PURCHASED;
    result->userData = g_user_data;
    std::memset(result->reserved, 0, sizeof(result->reserved));
    return g_result_code;
}

s32 PS4_SYSV_ABI sceNpCommerceDialogOpen(const OrbisNpCommerceDialogParam* param) {
    LOG_INFO(Lib_NpCommerce, "called, param = {}", fmt::ptr(param));
    if (g_dialog_status != Status::INITIALIZED && g_dialog_status != Status::FINISHED) {
        return static_cast<s32>(Error::NOT_INITIALIZED);
    }
    if (param == nullptr) {
        return static_cast<s32>(Error::ARG_NULL);
    }
    if (param->mode < ORBIS_NP_COMMERCE_DIALOG_MODE_CATEGORY ||
        param->mode > ORBIS_NP_COMMERCE_DIALOG_MODE_PLUS) {
        return static_cast<s32>(Error::PARAM_INVALID);
    }
    g_mode = param->mode;
    g_user_data = param->userData;
    g_result_code = ORBIS_COMMON_DIALOG_RESULT_USER_CANCELED;
    g_dialog_status = Status::FINISHED;
    return ORBIS_OK;
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("r42bWcQbtZY", "libSceNpCommerce", 1, "libSceNpCommerce",
                 sceNpCommerceDialogGetResult);
    LIB_FUNCTION("0aR2aWmQal4", "libSceNpCommerce", 1, "libSceNpCommerce",
                 sceNpCommerceDialogInitialize);
    LIB_FUNCTION("DfSCDRA3EjY", "libSceNpCommerce", 1, "libSceNpCommerce",
                 sceNpCommerceDialogOpen);
    LIB_FUNCTION("m-I92Ab50W8", "libSceNpCommerce", 1, "libSceNpCommerce",
                 sceNpCommerceDialogTerminate);
    LIB_FUNCTION("LR5cwFMMCVE", "libSceNpCommerce", 1, "libSceNpCommerce",
                 sceNpCommerceDialogUpdateStatus);
}

} // namespace Libraries::Np::NpCommerce
