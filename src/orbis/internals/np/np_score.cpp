// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Offline port of shadPS4 np_score.cpp: title-context/request maps and
// PollAsync shape are shadPS4's; async ops complete with the error its
// NpHandler returns with no signed-in client (ORBIS_NP_ERROR_SIGNED_OUT).

#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>

#include "orbis/internals/error_codes.h"
#include "orbis/internals/libs.h"
#include "orbis/internals/np/np_error.h"
#include "orbis/internals/np/np_score.h"
#include "orbis/logging/log.h"

namespace Libraries::Np::NpScore {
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

} // namespace

s32 PS4_SYSV_ABI sceNpScoreCreateNpTitleCtx(OrbisNpServiceLabel serviceLabel,
                                            const OrbisNpId* selfNpId) {
    if (serviceLabel == static_cast<OrbisNpServiceLabel>(ORBIS_NP_INVALID_SERVICE_LABEL)) {
        return ORBIS_NP_COMMUNITY_ERROR_INVALID_ARGUMENT;
    }
    if (selfNpId == nullptr) {
        return ORBIS_NP_COMMUNITY_ERROR_INSUFFICIENT_ARGUMENT;
    }
    std::lock_guard lock{g_mutex};
    if (static_cast<s32>(g_title_ctxs.size()) >= kMaxTitleCtx) {
        return ORBIS_NP_COMMUNITY_ERROR_TOO_MANY_OBJECTS;
    }
    const s32 id = g_next_title_ctx++;
    g_title_ctxs[id] = {};
    LOG_INFO(Lib_NpScore, "CreateNpTitleCtx id={} serviceLabel={}", id, serviceLabel);
    return id;
}

s32 PS4_SYSV_ABI sceNpScoreDeleteNpTitleCtx(s32 titleCtxId) {
    std::lock_guard lock{g_mutex};
    if (g_title_ctxs.erase(titleCtxId) == 0) {
        return ORBIS_NP_COMMUNITY_ERROR_INVALID_ID;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpScoreCreateRequest(s32 titleCtxId) {
    std::lock_guard lock{g_mutex};
    if (!g_title_ctxs.contains(titleCtxId)) {
        return ORBIS_NP_COMMUNITY_ERROR_INVALID_ID;
    }
    const s32 id = g_next_request++;
    g_requests[id] = std::make_shared<RequestCtx>();
    LOG_INFO(Lib_NpScore, "CreateRequest id={} titleCtxId={}", id, titleCtxId);
    return id;
}

s32 PS4_SYSV_ABI sceNpScoreDeleteRequest(s32 reqId) {
    std::lock_guard lock{g_mutex};
    if (g_requests.erase(reqId) == 0) {
        return ORBIS_NP_COMMUNITY_ERROR_INVALID_ID;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpScoreAbortRequest(s32 reqId) {
    const auto req = LookupRequest(reqId);
    if (!req) {
        return ORBIS_NP_COMMUNITY_ERROR_INVALID_ID;
    }
    req->SetResult(ORBIS_NP_COMMUNITY_ERROR_ABORTED);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpScorePollAsync(s32 reqId, s32* result) {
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

s32 PS4_SYSV_ABI sceNpScoreRecordScoreAsync(s32 reqId, OrbisNpScoreBoardId boardId,
                                            OrbisNpScoreValue score,
                                            const OrbisNpScoreComment* scoreComment,
                                            const OrbisNpScoreGameInfo* gameInfo,
                                            OrbisNpScoreRankNumber* tmpRank,
                                            const u64* compareDate, void* option) {
    (void)boardId;
    (void)score;
    (void)scoreComment;
    (void)gameInfo;
    (void)tmpRank;
    (void)compareDate;
    (void)option;
    return CompleteAsync(reqId);
}

s32 PS4_SYSV_ABI sceNpScoreGetRankingByRangeAsync(
    s32 reqId, OrbisNpScoreBoardId boardId, OrbisNpScoreRankNumber startSerialRank,
    OrbisNpScoreRankData* rankArray, u64 rankArraySize, OrbisNpScoreComment* commentArray,
    u64 commentArraySize, OrbisNpScoreGameInfo* infoArray, u64 infoArraySize, u64 arrayNum,
    u64* lastSortDate, OrbisNpScoreRankNumber* totalRecord, void* option) {
    (void)boardId;
    (void)startSerialRank;
    (void)rankArray;
    (void)rankArraySize;
    (void)commentArray;
    (void)commentArraySize;
    (void)infoArray;
    (void)infoArraySize;
    (void)arrayNum;
    (void)lastSortDate;
    (void)totalRecord;
    (void)option;
    return CompleteAsync(reqId);
}

s32 PS4_SYSV_ABI sceNpScoreGetRankingByNpIdAsync(
    s32 reqId, OrbisNpScoreBoardId boardId, const OrbisNpId* npIdArray, u64 npIdArraySize,
    OrbisNpScorePlayerRankData* rankArray, u64 rankArraySize, OrbisNpScoreComment* commentArray,
    u64 commentArraySize, OrbisNpScoreGameInfo* infoArray, u64 infoArraySize, u64 arrayNum,
    u64* lastSortDate, OrbisNpScoreRankNumber* totalRecord, void* option) {
    (void)boardId;
    (void)npIdArray;
    (void)npIdArraySize;
    (void)rankArray;
    (void)rankArraySize;
    (void)commentArray;
    (void)commentArraySize;
    (void)infoArray;
    (void)infoArraySize;
    (void)arrayNum;
    (void)lastSortDate;
    (void)totalRecord;
    (void)option;
    return CompleteAsync(reqId);
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("1i7kmKbX6hk", "libSceNpScore", 1, "libSceNpScore", sceNpScoreAbortRequest);
    LIB_FUNCTION("KnNA1TEgtBI", "libSceNpScore", 1, "libSceNpScore", sceNpScoreCreateNpTitleCtx);
    LIB_FUNCTION("gW8qyjYrUbk", "libSceNpScore", 1, "libSceNpScore", sceNpScoreCreateRequest);
    LIB_FUNCTION("G0pE+RNCwfk", "libSceNpScore", 1, "libSceNpScore", sceNpScoreDeleteNpTitleCtx);
    LIB_FUNCTION("dK8-SgYf6r4", "libSceNpScore", 1, "libSceNpScore", sceNpScoreDeleteRequest);
    LIB_FUNCTION("Rd27dqUFZV8", "libSceNpScore", 1, "libSceNpScore",
                 sceNpScoreGetRankingByNpIdAsync);
    LIB_FUNCTION("rShmqXHwoQE", "libSceNpScore", 1, "libSceNpScore",
                 sceNpScoreGetRankingByRangeAsync);
    LIB_FUNCTION("m1DfNRstkSQ", "libSceNpScore", 1, "libSceNpScore", sceNpScorePollAsync);
    LIB_FUNCTION("ANJssPz3mY0", "libSceNpScore", 1, "libSceNpScore", sceNpScoreRecordScoreAsync);
    LIB_FUNCTION("KnNA1TEgtBI", "libSceNpScoreCompat", 1, "libSceNpScore",
                 sceNpScoreCreateNpTitleCtx);
    LIB_FUNCTION("Rd27dqUFZV8", "libSceNpScoreCompat", 1, "libSceNpScore",
                 sceNpScoreGetRankingByNpIdAsync);
    LIB_FUNCTION("rShmqXHwoQE", "libSceNpScoreCompat", 1, "libSceNpScore",
                 sceNpScoreGetRankingByRangeAsync);
}

} // namespace Libraries::Np::NpScore
