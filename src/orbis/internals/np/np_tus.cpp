// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Offline port of shadPS4 np_tus.cpp: title-context/request maps mirror it;
// async ops complete with the error its NpHandler returns signed-out
// (ORBIS_NP_ERROR_SIGNED_OUT).

#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>

#include "orbis/internals/error_codes.h"
#include "orbis/internals/libs.h"
#include "orbis/internals/np/np_error.h"
#include "orbis/internals/np/np_tus.h"
#include "orbis/logging/log.h"

namespace Libraries::Np::NpTus {
namespace {

constexpr s32 kMaxTitleCtx = 32;

struct TitleCtx {
    OrbisNpServiceLabel service_label = 0;
};

struct RequestCtx {
    std::mutex mutex;
    std::condition_variable cv;
    std::optional<s32> result;
    void SetResult(s32 value) {
        {
            std::lock_guard lock{mutex};
            result = value;
        }
        cv.notify_all();
    }
};

std::mutex g_mutex;
std::unordered_map<s32, TitleCtx> g_title_ctxs;
std::unordered_map<s32, std::shared_ptr<RequestCtx>> g_requests;
s32 g_next_title_ctx = 1;
s32 g_next_request = 1;

std::shared_ptr<RequestCtx> LookupRequest(s32 req_id) {
    std::lock_guard lock{g_mutex};
    const auto it = g_requests.find(req_id);
    return it == g_requests.end() ? nullptr : it->second;
}

s32 CompleteAsync(s32 req_id) {
    const auto req = LookupRequest(req_id);
    if (!req) {
        return ORBIS_NP_COMMUNITY_ERROR_INVALID_ID;
    }
    req->SetResult(ORBIS_NP_ERROR_SIGNED_OUT);
    return ORBIS_OK;
}

s32 CreateTitleCtxImpl(OrbisNpServiceLabel service_label, const OrbisNpId* np_id) {
    if (np_id == nullptr) {
        return ORBIS_NP_COMMUNITY_ERROR_INSUFFICIENT_ARGUMENT;
    }
    if (service_label == static_cast<OrbisNpServiceLabel>(ORBIS_NP_INVALID_SERVICE_LABEL)) {
        return ORBIS_NP_COMMUNITY_ERROR_INVALID_ARGUMENT;
    }
    std::lock_guard lock{g_mutex};
    if (static_cast<s32>(g_title_ctxs.size()) >= kMaxTitleCtx) {
        return ORBIS_NP_COMMUNITY_ERROR_TOO_MANY_OBJECTS;
    }
    const s32 id = g_next_title_ctx++;
    g_title_ctxs[id] = TitleCtx{service_label};
    return id;
}

} // namespace

s32 PS4_SYSV_ABI sceNpTssCreateNpTitleCtx(OrbisNpServiceLabel serviceLabel, OrbisNpId* npId) {
    return CreateTitleCtxImpl(serviceLabel, npId);
}

s32 PS4_SYSV_ABI sceNpTusCreateNpTitleCtx(OrbisNpServiceLabel serviceLabel, OrbisNpId* npId) {
    return CreateTitleCtxImpl(serviceLabel, npId);
}

s32 PS4_SYSV_ABI sceNpTusDeleteNpTitleCtx(int ctxId) {
    std::lock_guard lock{g_mutex};
    if (g_title_ctxs.erase(ctxId) == 0) {
        return ORBIS_NP_COMMUNITY_ERROR_INVALID_ID;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpTusCreateRequest(int libCtxId) {
    std::lock_guard lock{g_mutex};
    if (!g_title_ctxs.contains(libCtxId)) {
        return ORBIS_NP_COMMUNITY_ERROR_INVALID_ID;
    }
    const s32 id = g_next_request++;
    g_requests[id] = std::make_shared<RequestCtx>();
    return id;
}

s32 PS4_SYSV_ABI sceNpTusDeleteRequest(int requestId) {
    std::lock_guard lock{g_mutex};
    if (g_requests.erase(requestId) == 0) {
        return ORBIS_NP_COMMUNITY_ERROR_INVALID_ID;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpTusPollAsync(int reqId, int* result) {
    const auto req = LookupRequest(reqId);
    if (!req) {
        return ORBIS_NP_COMMUNITY_ERROR_INVALID_ID;
    }
    std::lock_guard rlock{req->mutex};
    if (!req->result.has_value()) {
        return 1;
    }
    if (result != nullptr) {
        *result = *req->result;
    }
    return 0;
}

s32 PS4_SYSV_ABI sceNpTssGetDataAsync(int reqId, s32 slotId, OrbisNpTssDataStatus* dataStatus,
                                      u64 dataStatusSize, void* data, u64 dataSize,
                                      void* option) {
    (void)slotId;
    (void)dataStatus;
    (void)dataStatusSize;
    (void)data;
    (void)dataSize;
    (void)option;
    return CompleteAsync(reqId);
}

s32 PS4_SYSV_ABI sceNpTusGetDataAsync(int reqId, const OrbisNpId* targetNpId, s32 slotId,
                                      OrbisNpTusDataStatus* dataStatus, u64 dataStatusSize,
                                      void* data, u64 dataSize, void* option) {
    (void)targetNpId;
    (void)slotId;
    (void)dataStatus;
    (void)dataStatusSize;
    (void)data;
    (void)dataSize;
    (void)option;
    return CompleteAsync(reqId);
}

s32 PS4_SYSV_ABI sceNpTusSetDataAsync(int reqId, const OrbisNpId* targetNpId, s32 slotId,
                                      u64 totalSize, u64 sendSize, const void* data,
                                      const OrbisNpTusDataInfo* info, u64 infoStructSize,
                                      const OrbisNpId* isLastChangedAuthor,
                                      const u64* isLastChangedDate, void* option) {
    (void)targetNpId;
    (void)slotId;
    (void)totalSize;
    (void)sendSize;
    (void)data;
    (void)info;
    (void)infoStructSize;
    (void)isLastChangedAuthor;
    (void)isLastChangedDate;
    (void)option;
    return CompleteAsync(reqId);
}

s32 PS4_SYSV_ABI sceNpTusAddAndGetVariableVUserAsync(
    int reqId, const OrbisNpTusVirtualUserId* targetVirtualUserId, s32 slotId, s64 inVariable,
    const OrbisNpId* isLastChangedAuthor, const u64* isLastChangedDate,
    OrbisNpTusVariable* outVariable, u64 outVariableSize, void* option) {
    (void)targetVirtualUserId;
    (void)slotId;
    (void)inVariable;
    (void)isLastChangedAuthor;
    (void)isLastChangedDate;
    (void)outVariable;
    (void)outVariableSize;
    (void)option;
    return CompleteAsync(reqId);
}

s32 PS4_SYSV_ABI sceNpTusGetMultiSlotVariableVUserAsync(
    int reqId, const OrbisNpTusVirtualUserId* targetVirtualUserId, s32* slotIds,
    OrbisNpTusVariable* variableArray, u64 variableArraySize, int arrayLen, void* option) {
    (void)targetVirtualUserId;
    (void)slotIds;
    (void)variableArray;
    (void)variableArraySize;
    (void)arrayLen;
    (void)option;
    return CompleteAsync(reqId);
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("sRVb2Cf0GHg", "libSceNpTus", 1, "libSceNpTus", sceNpTssCreateNpTitleCtx);
    LIB_FUNCTION("DS2yu3Sjj1o", "libSceNpTus", 1, "libSceNpTus", sceNpTssGetDataAsync);
    LIB_FUNCTION("lliK9T6ylJg", "libSceNpTus", 1, "libSceNpTus",
                 sceNpTusAddAndGetVariableVUserAsync);
    LIB_FUNCTION("BIkMmUfNKWM", "libSceNpTus", 1, "libSceNpTus", sceNpTusCreateNpTitleCtx);
    LIB_FUNCTION("3bh2aBvvmvM", "libSceNpTus", 1, "libSceNpTus", sceNpTusCreateRequest);
    LIB_FUNCTION("H3uq7x0sZOI", "libSceNpTus", 1, "libSceNpTus", sceNpTusDeleteNpTitleCtx);
    LIB_FUNCTION("CcIH40dYS88", "libSceNpTus", 1, "libSceNpTus", sceNpTusDeleteRequest);
    LIB_FUNCTION("uHtKS5V1T5k", "libSceNpTus", 1, "libSceNpTus", sceNpTusGetDataAsync);
    LIB_FUNCTION("qp-rTrq1klk", "libSceNpTus", 1, "libSceNpTus",
                 sceNpTusGetMultiSlotVariableVUserAsync);
    LIB_FUNCTION("t7b6dmpQNiI", "libSceNpTus", 1, "libSceNpTus", sceNpTusPollAsync);
    LIB_FUNCTION("G68xdfQuiyU", "libSceNpTus", 1, "libSceNpTus", sceNpTusSetDataAsync);
    LIB_FUNCTION("sRVb2Cf0GHg", "libSceNpTusCompat", 1, "libSceNpTus", sceNpTssCreateNpTitleCtx);
    LIB_FUNCTION("lliK9T6ylJg", "libSceNpTusCompat", 1, "libSceNpTus",
                 sceNpTusAddAndGetVariableVUserAsync);
    LIB_FUNCTION("BIkMmUfNKWM", "libSceNpTusCompat", 1, "libSceNpTus", sceNpTusCreateNpTitleCtx);
    LIB_FUNCTION("uHtKS5V1T5k", "libSceNpTusCompat", 1, "libSceNpTus", sceNpTusGetDataAsync);
    LIB_FUNCTION("qp-rTrq1klk", "libSceNpTusCompat", 1, "libSceNpTus",
                 sceNpTusGetMultiSlotVariableVUserAsync);
    LIB_FUNCTION("G68xdfQuiyU", "libSceNpTusCompat", 1, "libSceNpTus", sceNpTusSetDataAsync);
}

} // namespace Libraries::Np::NpTus
