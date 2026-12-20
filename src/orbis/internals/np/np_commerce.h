// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "orbis/common/types.h"
#include "orbis/internals/system/commondialog.h"
#include "orbis/internals/system/userservice.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::Np::NpCommerce {

using CommonDialog::BaseParam;
using CommonDialog::Error;
using CommonDialog::Status;

struct OrbisNpCommerceDialogParam {
    BaseParam baseParam;
    s32 size;
    Libraries::UserService::OrbisUserServiceUserId userId;
    s32 mode;
    u32 serviceLabel;
    const char* const* targets;
    u32 numTargets;
    s32 : 32;
    u64 features;
    void* userData;
    u8 reserved[32];
};
static_assert(sizeof(OrbisNpCommerceDialogParam) == 0x80);

struct OrbisNpCommerceDialogResult {
    s32 result;
    bool authorized;
    char : 8;
    short : 16;
    void* userData;
    u8 reserved[32];
};
static_assert(sizeof(OrbisNpCommerceDialogResult) == 0x30);

static constexpr s32 ORBIS_COMMON_DIALOG_RESULT_OK = 0;
static constexpr s32 ORBIS_COMMON_DIALOG_RESULT_USER_CANCELED = 1;
static constexpr s32 ORBIS_NP_COMMERCE_DIALOG_RESULT_PURCHASED = 2;

static constexpr s32 ORBIS_NP_COMMERCE_DIALOG_MODE_CATEGORY = 0;
static constexpr s32 ORBIS_NP_COMMERCE_DIALOG_MODE_PRODUCT = 1;
static constexpr s32 ORBIS_NP_COMMERCE_DIALOG_MODE_PRODUCT_CODE = 2;
static constexpr s32 ORBIS_NP_COMMERCE_DIALOG_MODE_CHECKOUT = 3;
static constexpr s32 ORBIS_NP_COMMERCE_DIALOG_MODE_DOWNLOADLIST = 4;
static constexpr s32 ORBIS_NP_COMMERCE_DIALOG_MODE_PLUS = 5;

s32 PS4_SYSV_ABI sceNpCommerceDialogGetResult(OrbisNpCommerceDialogResult* result);
s32 PS4_SYSV_ABI sceNpCommerceDialogInitialize();
s32 PS4_SYSV_ABI sceNpCommerceDialogOpen(const OrbisNpCommerceDialogParam* param);
s32 PS4_SYSV_ABI sceNpCommerceDialogTerminate();
s32 PS4_SYSV_ABI sceNpCommerceDialogUpdateStatus();

void RegisterLib(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::Np::NpCommerce
