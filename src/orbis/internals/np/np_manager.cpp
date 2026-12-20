// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Ported from shadPS4 np_manager.cpp with the shadNet/NpHandler layer removed:
// fastnation has no signed-in NP user, so every signed-in check fails exactly
// as shadPS4 does with shadNet disabled (g_shadnet_enabled stays false unless
// the setting is on, and IsPsnSignedIn is always false here). Request-id
// allocation, validation order and error codes are shadPS4's.

#include <array>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <vector>

#include "orbis/common/elf_info.h"
#include "orbis/core/emulator_settings.h"
#include "orbis/internals/error_codes.h"
#include "orbis/internals/kernel/process.h"
#include "orbis/internals/libs.h"
#include "orbis/internals/np/np_manager.h"
#include "orbis/internals/system/userservice.h"
#include "orbis/logging/log.h"

namespace Libraries::Np::NpManager {
namespace {

bool g_shadnet_enabled = false;
s32 g_firmware_version = -1;
s32 g_active_requests = 0;
std::mutex g_request_mutex;

std::map<std::string, std::function<void()>> g_np_callbacks;
std::mutex g_np_callbacks_mutex;
std::mutex g_np_state_events_mutex;
std::mutex g_np_state_callbacks_mutex;

enum class NpRequestState {
    None = 0,
    Ready = 1,
    Aborted = 2,
    Complete = 3,
};

struct NpRequest {
    NpRequestState state;
    bool async;
    s32 result;
};

std::vector<NpRequest> g_requests;

s32 CreateNpRequest(bool async) {
    std::scoped_lock lk{g_request_mutex};
    if (g_active_requests == ORBIS_NP_MANAGER_REQUEST_LIMIT) {
        return ORBIS_NP_ERROR_REQUEST_MAX;
    }
    s32 req_index = 0;
    while (req_index < static_cast<s32>(g_requests.size())) {
        if (g_requests[req_index].state == NpRequestState::None) {
            g_requests[req_index].state = NpRequestState::Ready;
            g_requests[req_index].async = async;
            break;
        }
        req_index++;
    }
    if (req_index == static_cast<s32>(g_requests.size())) {
        g_requests.emplace_back(NpRequest{NpRequestState::Ready, async, 0});
    }
    g_active_requests++;
    return req_index + ORBIS_NP_MANAGER_REQUEST_ID_OFFSET + 1;
}

NpRequest* GetRequest(s32 req_id, s32* out_err) {
    if (req_id == 0) {
        *out_err = ORBIS_NP_ERROR_INVALID_ARGUMENT;
        return nullptr;
    }
    s32 req_index = req_id - ORBIS_NP_MANAGER_REQUEST_ID_OFFSET - 1;
    if (g_active_requests == 0 || req_index < 0 ||
        req_index >= static_cast<s32>(g_requests.size()) ||
        g_requests[req_index].state == NpRequestState::None) {
        *out_err = ORBIS_NP_ERROR_REQUEST_NOT_FOUND;
        return nullptr;
    }
    auto& req = g_requests[req_index];
    if (req.state == NpRequestState::Complete) {
        req.result = ORBIS_NP_ERROR_INVALID_ARGUMENT;
        *out_err = ORBIS_NP_ERROR_INVALID_ARGUMENT;
        return nullptr;
    }
    if (req.state == NpRequestState::Aborted) {
        req.result = ORBIS_NP_ERROR_ABORTED;
        *out_err = ORBIS_NP_ERROR_ABORTED;
        return nullptr;
    }
    return &req;
}

s32 CompleteRequest(NpRequest& req, s32 result) {
    req.state = NpRequestState::Complete;
    req.result = result;
    if (result != ORBIS_OK && req.async) {
        return ORBIS_OK;
    }
    return result;
}

// No NpHandler in fastnation: nobody is ever signed in to NP.
bool IsSignedIn(Libraries::UserService::OrbisUserServiceUserId /*user_id*/) {
    return false;
}

bool SignedOut(Libraries::UserService::OrbisUserServiceUserId user_id) {
    return !g_shadnet_enabled || !IsSignedIn(user_id);
}

struct LegacyNpStateCallback {
    OrbisNpStateCallback func{nullptr};
    void* userdata{nullptr};
};

LegacyNpStateCallback g_legacy_cb;

struct PendingNpStateEvent {
    Libraries::UserService::OrbisUserServiceUserId user_id;
    OrbisNpState state;
};

std::deque<PendingNpStateEvent> g_np_state_events;
std::set<Libraries::UserService::OrbisUserServiceUserId> g_seeded_users;

Libraries::UserService::OrbisUserServiceUserId CurrentUser() {
    Libraries::UserService::OrbisUserServiceLoginUserIdList list{};
    if (Libraries::UserService::sceUserServiceGetLoginUserIdList(&list) != ORBIS_OK) {
        return Libraries::UserService::ORBIS_USER_SERVICE_USER_ID_INVALID;
    }
    return list.user_id[0];
}

void QueueSignedOutForCurrentUser() {
    const auto user_id = CurrentUser();
    if (user_id == Libraries::UserService::ORBIS_USER_SERVICE_USER_ID_INVALID) {
        return;
    }
    std::scoped_lock lk{g_np_state_events_mutex};
    if (!g_seeded_users.insert(user_id).second) {
        return;
    }
    g_np_state_events.push_back({user_id, OrbisNpState::SignedOut});
}

void DispatchPendingNpStateCallbacks() {
    std::deque<PendingNpStateEvent> pending;
    LegacyNpStateCallback legacy;
    {
        std::scoped_lock lk{g_np_state_events_mutex, g_np_state_callbacks_mutex};
        if (g_np_state_events.empty()) {
            return;
        }
        pending.swap(g_np_state_events);
        legacy = g_legacy_cb;
    }
    for (auto& event : pending) {
        if (legacy.func != nullptr) {
            legacy.func(event.user_id, event.state, nullptr, legacy.userdata);
        }
    }
}

} // namespace

s32 PS4_SYSV_ABI sceNpCreateRequest() {
    LOG_DEBUG(Lib_NpManager, "called");
    return CreateNpRequest(false);
}

s32 PS4_SYSV_ABI sceNpCreateAsyncRequest(const OrbisNpCreateAsyncRequestParameter* param) {
    LOG_DEBUG(Lib_NpManager, "called");
    if (param == nullptr) {
        return ORBIS_NP_ERROR_INVALID_ARGUMENT;
    }
    if (param->size != sizeof(OrbisNpCreateAsyncRequestParameter)) {
        return ORBIS_NP_ERROR_INVALID_SIZE;
    }
    return CreateNpRequest(true);
}

s32 PS4_SYSV_ABI sceNpCheckNpAvailability(s32 req_id, OrbisNpOnlineId* online_id) {
    if (online_id == nullptr) {
        return ORBIS_NP_ERROR_INVALID_ARGUMENT;
    }
    std::scoped_lock lk{g_request_mutex};
    s32 err;
    NpRequest* req = GetRequest(req_id, &err);
    if (!req) {
        return err;
    }
    return CompleteRequest(*req, ORBIS_NP_ERROR_SIGNED_OUT);
}

s32 PS4_SYSV_ABI sceNpCheckPlus(s32 req_id, const OrbisNpCheckPlusParameter* param,
                                OrbisNpCheckPlusResult* result) {
    if (req_id == 0 || param == nullptr || result == nullptr) {
        return ORBIS_NP_ERROR_INVALID_ARGUMENT;
    }
    if (param->size != sizeof(OrbisNpCheckPlusParameter)) {
        return ORBIS_NP_ERROR_INVALID_SIZE;
    }
    if (param->user_id == Libraries::UserService::ORBIS_USER_SERVICE_USER_ID_INVALID) {
        return ORBIS_NP_ERROR_INVALID_ARGUMENT;
    }
    if (param->features < 1 || param->features > 3) {
        return ORBIS_NP_ERROR_INVALID_ARGUMENT;
    }
    for (u8 b : param->reserved) {
        if (b != 0) {
            return ORBIS_NP_ERROR_INVALID_ARGUMENT;
        }
    }
    std::scoped_lock lk{g_request_mutex};
    s32 err;
    NpRequest* req = GetRequest(req_id, &err);
    if (!req) {
        return err;
    }
    return CompleteRequest(*req, ORBIS_NP_ERROR_SIGNED_OUT);
}

s32 PS4_SYSV_ABI sceNpAbortRequest(s32 req_id) {
    LOG_DEBUG(Lib_NpManager, "called req_id = {:#x}", req_id);
    std::scoped_lock lk{g_request_mutex};
    s32 req_index = req_id - ORBIS_NP_MANAGER_REQUEST_ID_OFFSET - 1;
    if (g_active_requests == 0 || req_index < 0 ||
        req_index >= static_cast<s32>(g_requests.size()) ||
        g_requests[req_index].state == NpRequestState::None) {
        return ORBIS_NP_ERROR_REQUEST_NOT_FOUND;
    }
    if (g_requests[req_index].state == NpRequestState::Complete) {
        return ORBIS_OK;
    }
    g_requests[req_index].state = NpRequestState::Aborted;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpPollAsync(s32 req_id, s32* result) {
    if (result == nullptr) {
        return ORBIS_NP_ERROR_INVALID_ARGUMENT;
    }
    std::scoped_lock lk{g_request_mutex};
    s32 req_index = req_id - ORBIS_NP_MANAGER_REQUEST_ID_OFFSET - 1;
    if (g_active_requests == 0 || req_index < 0 ||
        req_index >= static_cast<s32>(g_requests.size()) ||
        g_requests[req_index].state == NpRequestState::None) {
        return ORBIS_NP_ERROR_REQUEST_NOT_FOUND;
    }
    if (!g_requests[req_index].async || g_requests[req_index].state == NpRequestState::Ready) {
        return ORBIS_NP_ERROR_INVALID_ID;
    }
    *result = g_requests[req_index].result;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpDeleteRequest(s32 req_id) {
    LOG_DEBUG(Lib_NpManager, "called req_id = {:#x}", req_id);
    std::scoped_lock lk{g_request_mutex};
    s32 req_index = req_id - ORBIS_NP_MANAGER_REQUEST_ID_OFFSET - 1;
    if (g_active_requests == 0 || req_index < 0 ||
        req_index >= static_cast<s32>(g_requests.size()) ||
        g_requests[req_index].state == NpRequestState::None) {
        return ORBIS_NP_ERROR_REQUEST_NOT_FOUND;
    }
    g_active_requests--;
    g_requests[req_index].state = NpRequestState::None;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpGetAccountCountry(OrbisNpOnlineId* online_id,
                                        OrbisNpCountryCode* country_code) {
    if (online_id == nullptr || country_code == nullptr) {
        return ORBIS_NP_ERROR_INVALID_ARGUMENT;
    }
    // shadPS4 resolves the online id through NpHandler first; with no NP
    // user registered the signed-out error is the offline result.
    return ORBIS_NP_ERROR_SIGNED_OUT;
}

s32 PS4_SYSV_ABI sceNpGetNpId(Libraries::UserService::OrbisUserServiceUserId user_id,
                              OrbisNpId* np_id) {
    LOG_DEBUG(Lib_NpManager, "user_id {}", user_id);
    if (user_id == Libraries::UserService::ORBIS_USER_SERVICE_USER_ID_INVALID) {
        return (g_firmware_version >= 0 && g_firmware_version < Common::ElfInfo::FW_900)
                   ? ORBIS_NP_ERROR_USER_NOT_FOUND
                   : ORBIS_NP_ERROR_INVALID_ARGUMENT;
    }
    if (np_id == nullptr) {
        return ORBIS_NP_ERROR_INVALID_ARGUMENT;
    }
    (void)SignedOut(user_id); // always true here: nobody is signed in
    return ORBIS_NP_ERROR_SIGNED_OUT;
}

s32 PS4_SYSV_ABI sceNpGetOnlineId(Libraries::UserService::OrbisUserServiceUserId user_id,
                                  OrbisNpOnlineId* online_id) {
    LOG_DEBUG(Lib_NpManager, "user_id {}", user_id);
    if (user_id == Libraries::UserService::ORBIS_USER_SERVICE_USER_ID_INVALID) {
        return (g_firmware_version >= 0 && g_firmware_version < Common::ElfInfo::FW_900)
                   ? ORBIS_NP_ERROR_USER_NOT_FOUND
                   : ORBIS_NP_ERROR_INVALID_ARGUMENT;
    }
    if (online_id == nullptr) {
        return ORBIS_NP_ERROR_INVALID_ARGUMENT;
    }
    return ORBIS_NP_ERROR_SIGNED_OUT;
}

s32 PS4_SYSV_ABI sceNpGetParentalControlInfo(s32 req_id, OrbisNpOnlineId* online_id, s8* age,
                                             OrbisNpParentalControlInfo* info) {
    if (online_id == nullptr || age == nullptr || info == nullptr) {
        return ORBIS_NP_ERROR_INVALID_ARGUMENT;
    }
    std::scoped_lock lk{g_request_mutex};
    s32 err;
    NpRequest* req = GetRequest(req_id, &err);
    if (!req) {
        return err;
    }
    return CompleteRequest(*req, ORBIS_NP_ERROR_SIGNED_OUT);
}

s32 PS4_SYSV_ABI sceNpGetState(Libraries::UserService::OrbisUserServiceUserId user_id,
                               OrbisNpState* state) {
    if (state == nullptr) {
        return ORBIS_NP_ERROR_INVALID_ARGUMENT;
    }
    if (user_id == Libraries::UserService::ORBIS_USER_SERVICE_USER_ID_INVALID) {
        if (g_firmware_version < 0 || g_firmware_version >= Common::ElfInfo::FW_900) {
            return ORBIS_NP_ERROR_INVALID_ARGUMENT;
        }
    }
    (void)SignedOut(user_id); // always true here: nobody is signed in
    *state = OrbisNpState::SignedOut;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpSetContentRestriction(const OrbisNpContentRestriction* restriction) {
    LOG_ERROR(Lib_NpManager, "(STUBBED) called");
    if (restriction == nullptr) {
        return ORBIS_NP_ERROR_INVALID_ARGUMENT;
    }
    if (restriction->size != sizeof(OrbisNpContentRestriction)) {
        return ORBIS_NP_ERROR_INVALID_SIZE;
    }
    if (restriction->default_age_restriction < 0 || restriction->age_restriction_count > 0x100) {
        return ORBIS_NP_ERROR_INVALID_ARGUMENT;
    }
    if (restriction->age_restriction_count > 0 && restriction->age_restriction == nullptr) {
        return ORBIS_NP_ERROR_INVALID_ARGUMENT;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpSetNpTitleId(const OrbisNpTitleId* title_id,
                                   const OrbisNpTitleSecret* title_secret) {
    if (title_id == nullptr || title_secret == nullptr) {
        return ORBIS_NP_ERROR_INVALID_ARGUMENT;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpNotifyPlusFeature(void* param) {
    (void)param;
    LOG_DEBUG(Lib_NpManager, "called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpCheckCallback() {
    LOG_DEBUG(Lib_NpManager, "called");
    DispatchPendingNpStateCallbacks();
    std::scoped_lock lk{g_np_callbacks_mutex};
    for (auto& [key, cb] : g_np_callbacks) {
        cb();
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpRegisterStateCallback(OrbisNpStateCallback callback, void* userdata) {
    if (callback == nullptr) {
        return ORBIS_NP_ERROR_INVALID_ARGUMENT;
    }
    {
        std::scoped_lock lk{g_np_state_callbacks_mutex};
        if (g_legacy_cb.func != nullptr) {
            return ORBIS_NP_ERROR_CALLBACK_ALREADY_REGISTERED;
        }
        g_legacy_cb.func = callback;
        g_legacy_cb.userdata = userdata;
    }
    // No UserService login hook in fastnation: seed the SignedOut event the
    // way shadPS4's NotifyNpStateFromUserServiceEvent does on login.
    QueueSignedOutForCurrentUser();
    return ORBIS_OK;
}

void RegisterNpCallback(std::string key, std::function<void()> cb) {
    std::scoped_lock lk{g_np_callbacks_mutex};
    g_np_callbacks.emplace(key, cb);
}

void DeregisterNpCallback(std::string key) {
    std::scoped_lock lk{g_np_callbacks_mutex};
    g_np_callbacks.erase(key);
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    g_firmware_version = -1;
    Kernel::sceKernelGetCompiledSdkVersion(&g_firmware_version);
    g_shadnet_enabled = EmulatorSettings.IsShadNetEnabled();

    LIB_FUNCTION("OzKvTvg3ZYU", "libSceNpManager", 1, "libSceNpManager", sceNpAbortRequest);
    LIB_FUNCTION("3Zl8BePTh9Y", "libSceNpManager", 1, "libSceNpManager", sceNpCheckCallback);
    LIB_FUNCTION("2rsFmlGWleQ", "libSceNpManager", 1, "libSceNpManager", sceNpCheckNpAvailability);
    LIB_FUNCTION("r6MyYJkryz8", "libSceNpManager", 1, "libSceNpManager", sceNpCheckPlus);
    LIB_FUNCTION("eiqMCt9UshI", "libSceNpManager", 1, "libSceNpManager", sceNpCreateAsyncRequest);
    LIB_FUNCTION("GpLQDNKICac", "libSceNpManager", 1, "libSceNpManager", sceNpCreateRequest);
    LIB_FUNCTION("S7QTn72PrDw", "libSceNpManager", 1, "libSceNpManager", sceNpDeleteRequest);
    LIB_FUNCTION("Ghz9iWDUtC4", "libSceNpManager", 1, "libSceNpManager", sceNpGetAccountCountry);
    LIB_FUNCTION("p-o74CnoNzY", "libSceNpManager", 1, "libSceNpManager", sceNpGetNpId);
    LIB_FUNCTION("XDncXQIJUSk", "libSceNpManager", 1, "libSceNpManager", sceNpGetOnlineId);
    LIB_FUNCTION("ilwLM4zOmu4", "libSceNpManager", 1, "libSceNpManager",
                 sceNpGetParentalControlInfo);
    LIB_FUNCTION("eQH7nWPcAgc", "libSceNpManager", 1, "libSceNpManager", sceNpGetState);
    LIB_FUNCTION("Gaxrp3EWY-M", "libSceNpManager", 1, "libSceNpManager", sceNpNotifyPlusFeature);
    LIB_FUNCTION("uqcPJLWL08M", "libSceNpManager", 1, "libSceNpManager", sceNpPollAsync);
    LIB_FUNCTION("VfRSmPmj8Q8", "libSceNpManager", 1, "libSceNpManager", sceNpRegisterStateCallback);
    LIB_FUNCTION("A2CQ3kgSopQ", "libSceNpManager", 1, "libSceNpManager", sceNpSetContentRestriction);
    LIB_FUNCTION("Ec63y59l9tw", "libSceNpManager", 1, "libSceNpManager", sceNpSetNpTitleId);
    // Compat library aliases, as shadPS4 registers.
    LIB_FUNCTION("2rsFmlGWleQ", "libSceNpManagerCompat", 1, "libSceNpManager",
                 sceNpCheckNpAvailability);
    LIB_FUNCTION("Ghz9iWDUtC4", "libSceNpManagerCompat", 1, "libSceNpManager", sceNpGetAccountCountry);
    LIB_FUNCTION("ilwLM4zOmu4", "libSceNpManagerCompat", 1, "libSceNpManager",
                 sceNpGetParentalControlInfo);
}

} // namespace Libraries::Np::NpManager
