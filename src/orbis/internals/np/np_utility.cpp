// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Offline port of shadPS4 np_utility.cpp (NpLookup only): title-context and
// request maps mirror it; lookups complete with ORBIS_NP_ERROR_SIGNED_OUT,
// the result shadPS4's NpHandler returns with no signed-in client.

#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>

#include "orbis/internals/error_codes.h"
#include "orbis/internals/libs.h"
#include "orbis/internals/np/np_error.h"
#include "orbis/internals/np/np_utility.h"
#include "orbis/logging/log.h"

namespace Libraries::Np::NpUtility {
namespace {

struct RequestCtx {
    std::mutex mutex;
    std::condition_variable cv;
    std::optional<s32> result;
    s32 title_ctx_id = 0;
    bool is_async = false;
    bool used = false;
    bool aborted = false;
    void SetResult(s32 r) {
        {
            std::lock_guard lock{mutex};
            if (result.has_value()) return;
            result = r;
        }
        cv.notify_all();
    }
};

std::mutex g_mutex;
std::unordered_map<s32, OrbisNpId> g_title_ctxs;
std::unordered_map<s32, std::shared_ptr<RequestCtx>> g_requests;
s32 g_next_ctx = 1;
s32 g_next_req = 1;

std::shared_ptr<RequestCtx> LookupRequest(s32 req_id) {
    std::lock_guard lock{g_mutex};
    const auto it = g_requests.find(req_id);
    return it == g_requests.end() ? nullptr : it->second;
}

s32 CreateRequestImpl(s32 title_ctx_id, bool async) {
    std::lock_guard lock{g_mutex};
    if (!g_title_ctxs.contains(title_ctx_id)) {
        return ORBIS_NP_COMMUNITY_ERROR_INVALID_ID;
    }
    const s32 id = g_next_req++;
    auto req = std::make_shared<RequestCtx>();
    req->title_ctx_id = title_ctx_id;
    req->is_async = async;
    g_requests[id] = std::move(req);
    return id;
}

} // namespace

s32 PS4_SYSV_ABI sceNpLookupCreateTitleCtx(const OrbisNpId* selfNpId) {
    if (selfNpId == nullptr) {
        return ORBIS_NP_COMMUNITY_ERROR_INSUFFICIENT_ARGUMENT;
    }
    std::lock_guard lock{g_mutex};
    const s32 id = g_next_ctx++;
    g_title_ctxs[id] = *selfNpId;
    return id;
}

s32 PS4_SYSV_ABI sceNpLookupDeleteTitleCtx(OrbisNpLookupTitleCtxId titleCtxId) {
    std::lock_guard lock{g_mutex};
    if (!g_title_ctxs.contains(titleCtxId)) {
        return ORBIS_NP_COMMUNITY_ERROR_INVALID_ID;
    }
    for (auto it = g_requests.begin(); it != g_requests.end();) {
        if (it->second->title_ctx_id == titleCtxId) {
            it->second->SetResult(ORBIS_NP_COMMUNITY_ERROR_ABORTED);
            it = g_requests.erase(it);
        } else {
            ++it;
        }
    }
    g_title_ctxs.erase(titleCtxId);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpLookupCreateAsyncRequest(
    OrbisNpLookupTitleCtxId titleCtxId, const OrbisNpLookupCreateAsyncRequestParameter* param) {
    (void)param;
    return CreateRequestImpl(titleCtxId, true);
}

s32 PS4_SYSV_ABI sceNpLookupDeleteRequest(OrbisNpLookupRequestId reqId) {
    std::shared_ptr<RequestCtx> req;
    {
        std::lock_guard lock{g_mutex};
        const auto it = g_requests.find(reqId);
        if (it == g_requests.end()) {
            return ORBIS_NP_COMMUNITY_ERROR_INVALID_ID;
        }
        req = it->second;
        g_requests.erase(it);
    }
    {
        std::lock_guard rlock{req->mutex};
        req->aborted = true;
    }
    req->SetResult(ORBIS_NP_COMMUNITY_ERROR_ABORTED);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpLookupNpId(OrbisNpLookupRequestId reqId, const OrbisNpOnlineId* onlineId,
                                 OrbisNpId* npId, void* option) {
    if (option != nullptr) {
        return ORBIS_NP_COMMUNITY_ERROR_INVALID_ARGUMENT;
    }
    if (onlineId == nullptr || npId == nullptr) {
        return ORBIS_NP_COMMUNITY_ERROR_INSUFFICIENT_ARGUMENT;
    }
    const auto req = LookupRequest(reqId);
    if (!req) {
        return ORBIS_NP_COMMUNITY_ERROR_INVALID_ID;
    }
    {
        std::lock_guard rlock{req->mutex};
        if (req->aborted) {
            return ORBIS_NP_COMMUNITY_ERROR_ABORTED;
        }
        if (req->used) {
            return ORBIS_NP_COMMUNITY_ERROR_INVALID_TYPE;
        }
        req->used = true;
    }
    req->SetResult(ORBIS_NP_ERROR_SIGNED_OUT);
    if (!req->is_async) {
        std::unique_lock lock{req->mutex};
        req->cv.wait(lock, [&] { return req->result.has_value(); });
        return *req->result;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpLookupPollAsync(OrbisNpLookupRequestId reqId, s32* result) {
    const auto req = LookupRequest(reqId);
    if (!req) {
        return ORBIS_NP_COMMUNITY_ERROR_INVALID_ID;
    }
    std::lock_guard rlock{req->mutex};
    if (!req->result.has_value()) {
        return ORBIS_NP_LOOKUP_POLL_ASYNC_RET_RUNNING;
    }
    if (result != nullptr) {
        *result = *req->result;
    }
    return ORBIS_OK;
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("JA4+sS39GMs", "libSceNpUtility", 1, "libSceNpUtility",
                 sceNpLookupCreateAsyncRequest);
    LIB_FUNCTION("8533Q+LU7EQ", "libSceNpUtility", 1, "libSceNpUtility",
                 sceNpLookupCreateTitleCtx);
    LIB_FUNCTION("wLaxchvEEnk", "libSceNpUtility", 1, "libSceNpUtility", sceNpLookupDeleteRequest);
    LIB_FUNCTION("mtqDK9zkoIE", "libSceNpUtility", 1, "libSceNpUtility",
                 sceNpLookupDeleteTitleCtx);
    LIB_FUNCTION("T6tnM1Uti4g", "libSceNpUtility", 1, "libSceNpUtility", sceNpLookupNpId);
    LIB_FUNCTION("V4EVrruHuy8", "libSceNpUtility", 1, "libSceNpUtility", sceNpLookupPollAsync);
    LIB_FUNCTION("8533Q+LU7EQ", "libSceNpUtilityCompat", 1, "libSceNpUtility",
                 sceNpLookupCreateTitleCtx);
    LIB_FUNCTION("T6tnM1Uti4g", "libSceNpUtilityCompat", 1, "libSceNpUtility", sceNpLookupNpId);
}

} // namespace Libraries::Np::NpUtility
