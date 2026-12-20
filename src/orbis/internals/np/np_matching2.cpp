// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Offline port of shadPS4 np_matching2.cpp: context lifecycle mirrors it,
// ContextStart fails with the disconnected error shadPS4 observed on real
// hardware (0x804101e2), and async requests complete immediately through
// their RequestOptParam callback with NP_SIGNED_OUT. No signaling transport.

#include <cstring>
#include <fmt/format.h>
#include <mutex>
#include <unordered_map>

#include "orbis/internals/error_codes.h"
#include "orbis/internals/libs.h"
#include "orbis/internals/np/np_error.h"
#include "orbis/internals/np/np_matching2.h"
#include "orbis/logging/log.h"

namespace Libraries::Np::NpMatching2 {
namespace {

bool g_initialized = false;
u32 g_next_request_id = 1;

struct Context {
    bool started = false;
    OrbisNpMatching2ContextCallback context_callback = nullptr;
    void* context_arg = nullptr;
    OrbisNpMatching2RoomEventCallback room_callback = nullptr;
    void* room_arg = nullptr;
    OrbisNpMatching2SignalingCallback signaling_callback = nullptr;
    void* signaling_arg = nullptr;
    OrbisNpMatching2RequestOptParam default_opt{};
    bool has_default_opt = false;
};

std::mutex g_mutex;
std::unordered_map<OrbisNpMatching2ContextId, Context> g_contexts;
OrbisNpMatching2ContextCallback g_global_context_callback = nullptr;
void* g_global_context_arg = nullptr;

bool FindContext(OrbisNpMatching2ContextId ctx_id, Context** out) {
    const auto it = g_contexts.find(ctx_id);
    if (it == g_contexts.end()) {
        return false;
    }
    *out = &it->second;
    return true;
}

int CompleteRequest(OrbisNpMatching2ContextId ctx_id, OrbisNpMatching2RequestId req_id,
                    OrbisNpMatching2RequestOptParam* opt, OrbisNpMatching2Event event) {
    OrbisNpMatching2RequestCallback callback = nullptr;
    void* arg = nullptr;
    {
        std::scoped_lock lock{g_mutex};
        Context* ctx = nullptr;
        if (!FindContext(ctx_id, &ctx)) {
            return ORBIS_NP_MATCHING2_ERROR_INVALID_CONTEXT_ID;
        }
        const OrbisNpMatching2RequestOptParam* effective = opt;
        if (effective == nullptr && ctx->has_default_opt) {
            effective = &ctx->default_opt;
        }
        if (effective != nullptr) {
            callback = effective->callback;
            arg = effective->arg;
        }
    }
    if (callback != nullptr) {
        callback(ctx_id, req_id, event, ORBIS_NP_MATCHING2_ERROR_NP_SIGNED_OUT, nullptr,
                 arg);
    }
    return ORBIS_OK;
}

template <typename Request>
int StartRequest(OrbisNpMatching2ContextId ctx_id, Request* request,
                 OrbisNpMatching2RequestOptParam* request_opt,
                 OrbisNpMatching2RequestId* request_id, OrbisNpMatching2Event event) {
    {
        std::scoped_lock lock{g_mutex};
        if (!g_initialized) {
            return ORBIS_NP_MATCHING2_ERROR_NOT_INITIALIZED;
        }
        if (request == nullptr || request_id == nullptr) {
            return ORBIS_NP_MATCHING2_ERROR_INVALID_ARGUMENT;
        }
        Context* ctx = nullptr;
        if (!FindContext(ctx_id, &ctx)) {
            return ORBIS_NP_MATCHING2_ERROR_INVALID_CONTEXT_ID;
        }
        *request_id = g_next_request_id++;
        if (*request_id == 0) {
            *request_id = g_next_request_id++;
        }
    }
    return CompleteRequest(ctx_id, *request_id, request_opt, event);
}

} // namespace

int PS4_SYSV_ABI sceNpMatching2Initialize(OrbisNpMatching2InitializeParameter* param) {
    LOG_INFO(Lib_NpMatching2, "called, param = {}", fmt::ptr(param));
    std::scoped_lock lock{g_mutex};
    if (g_initialized) {
        return ORBIS_NP_MATCHING2_ERROR_ALREADY_INITIALIZED;
    }
    if (param == nullptr || (param->size != sizeof(OrbisNpMatching2InitializeParameter) &&
                             param->size != 0x28)) {
        return ORBIS_NP_MATCHING2_ERROR_INVALID_ARGUMENT;
    }
    g_initialized = true;
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceNpMatching2Terminate() {
    LOG_INFO(Lib_NpMatching2, "called");
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return ORBIS_NP_MATCHING2_ERROR_NOT_INITIALIZED;
    }
    g_contexts.clear();
    g_initialized = false;
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceNpMatching2CreateContext(const OrbisNpMatching2CreateContextParameter* param,
                                             OrbisNpMatching2ContextId* ctxId) {
    LOG_INFO(Lib_NpMatching2, "called, param = {}", fmt::ptr(param));
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return ORBIS_NP_MATCHING2_ERROR_NOT_INITIALIZED;
    }
    if (param == nullptr || param->size != sizeof(OrbisNpMatching2CreateContextParameter) ||
        param->npId == nullptr || ctxId == nullptr) {
        return ORBIS_NP_MATCHING2_ERROR_INVALID_ARGUMENT;
    }
    OrbisNpMatching2ContextId id = 1;
    while (g_contexts.contains(id)) {
        ++id;
    }
    g_contexts[id] = {};
    *ctxId = id;
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceNpMatching2DestroyContext(OrbisNpMatching2ContextId ctxId) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return ORBIS_NP_MATCHING2_ERROR_NOT_INITIALIZED;
    }
    if (g_contexts.erase(ctxId) == 0) {
        return ORBIS_NP_MATCHING2_ERROR_INVALID_CONTEXT_ID;
    }
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceNpMatching2ContextStart(OrbisNpMatching2ContextId ctxId, u64 timeout) {
    (void)timeout;
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return ORBIS_NP_MATCHING2_ERROR_NOT_INITIALIZED;
    }
    Context* ctx = nullptr;
    if (!FindContext(ctxId, &ctx)) {
        return ORBIS_NP_MATCHING2_ERROR_INVALID_CONTEXT_ID;
    }
    if (ctx->started) {
        return ORBIS_NP_MATCHING2_ERROR_CONTEXT_ALREADY_STARTED;
    }
    // shadPS4: real hardware returns this when the network is disconnected.
    return 0x804101e2;
}

int PS4_SYSV_ABI sceNpMatching2AbortContextStart(OrbisNpMatching2ContextId ctxId) {
    (void)ctxId;
    LOG_INFO(Lib_NpMatching2, "called, ctxId = {}", ctxId);
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceNpMatching2ContextStop(OrbisNpMatching2ContextId ctxId) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return ORBIS_NP_MATCHING2_ERROR_NOT_INITIALIZED;
    }
    Context* ctx = nullptr;
    if (!FindContext(ctxId, &ctx)) {
        return ORBIS_NP_MATCHING2_ERROR_INVALID_CONTEXT_ID;
    }
    ctx->started = false;
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceNpMatching2RegisterContextCallback(OrbisNpMatching2ContextCallback callback,
                                                       void* userdata) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return ORBIS_NP_MATCHING2_ERROR_NOT_INITIALIZED;
    }
    if (callback == nullptr) {
        return ORBIS_NP_MATCHING2_ERROR_INVALID_ARGUMENT;
    }
    g_global_context_callback = callback;
    g_global_context_arg = userdata;
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceNpMatching2RegisterRoomEventCallback(OrbisNpMatching2ContextId ctxId,
                                                         OrbisNpMatching2RoomEventCallback callback,
                                                         void* userdata) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return ORBIS_NP_MATCHING2_ERROR_NOT_INITIALIZED;
    }
    Context* ctx = nullptr;
    if (!FindContext(ctxId, &ctx)) {
        return ORBIS_NP_MATCHING2_ERROR_INVALID_CONTEXT_ID;
    }
    ctx->room_callback = callback;
    ctx->room_arg = userdata;
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceNpMatching2RegisterSignalingCallback(
    OrbisNpMatching2ContextId ctxId, OrbisNpMatching2SignalingCallback callback, void* userdata) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return ORBIS_NP_MATCHING2_ERROR_NOT_INITIALIZED;
    }
    Context* ctx = nullptr;
    if (!FindContext(ctxId, &ctx)) {
        return ORBIS_NP_MATCHING2_ERROR_INVALID_CONTEXT_ID;
    }
    ctx->signaling_callback = callback;
    ctx->signaling_arg = userdata;
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceNpMatching2SetDefaultRequestOptParam(
    OrbisNpMatching2ContextId ctxId, OrbisNpMatching2RequestOptParam* requestOpt) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return ORBIS_NP_MATCHING2_ERROR_NOT_INITIALIZED;
    }
    if (requestOpt == nullptr) {
        return ORBIS_NP_MATCHING2_ERROR_INVALID_ARGUMENT;
    }
    Context* ctx = nullptr;
    if (!FindContext(ctxId, &ctx)) {
        return ORBIS_NP_MATCHING2_ERROR_INVALID_CONTEXT_ID;
    }
    ctx->default_opt = *requestOpt;
    ctx->has_default_opt = true;
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceNpMatching2GetServerId(OrbisNpMatching2ContextId ctxId,
                                           OrbisNpMatching2ServerId* serverId) {
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return ORBIS_NP_MATCHING2_ERROR_NOT_INITIALIZED;
    }
    if (serverId == nullptr) {
        return ORBIS_NP_MATCHING2_ERROR_INVALID_ARGUMENT;
    }
    Context* ctx = nullptr;
    if (!FindContext(ctxId, &ctx)) {
        return ORBIS_NP_MATCHING2_ERROR_INVALID_CONTEXT_ID;
    }
    *serverId = 0;
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceNpMatching2CreateJoinRoom(OrbisNpMatching2ContextId ctxId,
                                              OrbisNpMatching2CreateJoinRoomRequest* request,
                                              OrbisNpMatching2RequestOptParam* requestOpt,
                                              OrbisNpMatching2RequestId* requestId) {
    return StartRequest(ctxId, request, requestOpt, requestId,
                        ORBIS_NP_MATCHING2_REQUEST_EVENT_CREATE_JOIN_ROOM);
}

int PS4_SYSV_ABI sceNpMatching2JoinRoom(OrbisNpMatching2ContextId ctxId,
                                        OrbisNpMatching2JoinRoomRequest* request,
                                        OrbisNpMatching2RequestOptParam* requestOpt,
                                        OrbisNpMatching2RequestId* requestId) {
    return StartRequest(ctxId, request, requestOpt, requestId,
                        ORBIS_NP_MATCHING2_REQUEST_EVENT_JOIN_ROOM);
}

int PS4_SYSV_ABI sceNpMatching2LeaveRoom(OrbisNpMatching2ContextId ctxId,
                                         OrbisNpMatching2LeaveRoomRequest* request,
                                         OrbisNpMatching2RequestOptParam* requestOpt,
                                         OrbisNpMatching2RequestId* requestId) {
    return StartRequest(ctxId, request, requestOpt, requestId,
                        ORBIS_NP_MATCHING2_REQUEST_EVENT_LEAVE_ROOM);
}

int PS4_SYSV_ABI sceNpMatching2SearchRoom(OrbisNpMatching2ContextId ctxId,
                                          OrbisNpMatching2SearchRoomRequest* request,
                                          OrbisNpMatching2RequestOptParam* requestOpt,
                                          OrbisNpMatching2RequestId* requestId) {
    return StartRequest(ctxId, request, requestOpt, requestId,
                        ORBIS_NP_MATCHING2_REQUEST_EVENT_SEARCH_ROOM);
}

int PS4_SYSV_ABI sceNpMatching2SetRoomDataInternal(
    OrbisNpMatching2ContextId ctxId, OrbisNpMatching2SetRoomDataInternalRequest* request,
    OrbisNpMatching2RequestOptParam* requestOpt, OrbisNpMatching2RequestId* requestId) {
    return StartRequest(ctxId, request, requestOpt, requestId,
                        ORBIS_NP_MATCHING2_REQUEST_EVENT_SET_ROOM_DATA_INTERNAL);
}

int PS4_SYSV_ABI sceNpMatching2GetRoomDataInternal(
    OrbisNpMatching2ContextId ctxId, OrbisNpMatching2GetRoomDataInternalRequest* request,
    OrbisNpMatching2RequestOptParam* requestOpt, OrbisNpMatching2RequestId* requestId) {
    return StartRequest(ctxId, request, requestOpt, requestId,
                        ORBIS_NP_MATCHING2_REQUEST_EVENT_GET_ROOM_DATA_INTERNAL);
}

int PS4_SYSV_ABI sceNpMatching2GetWorldInfoList(OrbisNpMatching2ContextId ctxId,
                                                OrbisNpMatching2GetWorldInfoListRequest* request,
                                                OrbisNpMatching2RequestOptParam* requestOpt,
                                                OrbisNpMatching2RequestId* requestId) {
    return StartRequest(ctxId, request, requestOpt, requestId,
                        ORBIS_NP_MATCHING2_REQUEST_EVENT_GET_WORLD_INFO_LIST);
}

int PS4_SYSV_ABI sceNpMatching2SignalingGetConnectionInfo(OrbisNpMatching2ContextId ctxId,
                                                          OrbisNpMatching2RoomId roomId,
                                                          OrbisNpMatching2RoomMemberId memberId,
                                                          u32 infoType, void* connInfo) {
    (void)roomId;
    (void)memberId;
    (void)infoType;
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return ORBIS_NP_MATCHING2_ERROR_NOT_INITIALIZED;
    }
    Context* ctx = nullptr;
    if (!FindContext(ctxId, &ctx)) {
        return ORBIS_NP_MATCHING2_ERROR_INVALID_CONTEXT_ID;
    }
    if (connInfo == nullptr) {
        return ORBIS_NP_MATCHING2_ERROR_INVALID_ARGUMENT;
    }
    // No room is ever cached offline: shadPS4 zero-fills and returns OK.
    std::memset(connInfo, 0, sizeof(OrbisNpMatching2SignalingConnectionInfo));
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceNpMatching2SignalingGetLocalNetInfo(void* info) {
    {
        std::scoped_lock lock{g_mutex};
        if (!g_initialized) {
            return ORBIS_NP_MATCHING2_ERROR_NOT_INITIALIZED;
        }
    }
    if (info == nullptr) {
        return ORBIS_NP_MATCHING2_ERROR_INVALID_ARGUMENT;
    }
    auto* out = static_cast<OrbisNpSignalingNetInfo*>(info);
    if (out->size != sizeof(OrbisNpSignalingNetInfo)) {
        return ORBIS_NP_MATCHING2_ERROR_INVALID_ARGUMENT;
    }
    constexpr u32 loopback = 0x0100007f; // 127.0.0.1 in network byte order
    out->localAddr = loopback;
    out->mappedAddr = loopback;
    out->natStatus = 0;
    out->_pad_14 = 0;
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceNpMatching2SignalingGetPingInfo(OrbisNpMatching2ContextId ctxId,
                                                    const void* reqParam, const void* optParam,
                                                    s32* reqId) {
    (void)reqParam;
    (void)optParam;
    std::scoped_lock lock{g_mutex};
    if (!g_initialized) {
        return ORBIS_NP_MATCHING2_ERROR_NOT_INITIALIZED;
    }
    Context* ctx = nullptr;
    if (!FindContext(ctxId, &ctx)) {
        return ORBIS_NP_MATCHING2_ERROR_INVALID_CONTEXT_ID;
    }
    if (reqId == nullptr) {
        return ORBIS_NP_MATCHING2_ERROR_INVALID_ARGUMENT;
    }
    *reqId = static_cast<s32>(g_next_request_id++);
    return ORBIS_OK;
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("pFzhpCMlJXQ", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2AbortContextStart);
    LIB_FUNCTION("7vjNQ6Z1op0", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2ContextStart);
    LIB_FUNCTION("-f6M4caNe8k", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2ContextStop);
    LIB_FUNCTION("YfmpW719rMo", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2CreateContext);
    LIB_FUNCTION("zCWZmXXN600", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2CreateJoinRoom);
    LIB_FUNCTION("Nz-ZE7ur32I", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2DestroyContext);
    LIB_FUNCTION("Jraxifmoet4", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2GetRoomDataInternal);
    LIB_FUNCTION("LhCPctIICxQ", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2GetServerId);
    LIB_FUNCTION("rJNPJqDCpiI", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2GetWorldInfoList);
    LIB_FUNCTION("10t3e5+JPnU", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2Initialize);
    LIB_FUNCTION("CSIMDsVjs-g", "libSceNpMatching2", 1, "libSceNpMatching2", sceNpMatching2JoinRoom);
    LIB_FUNCTION("BD6kfx442Do", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2LeaveRoom);
    LIB_FUNCTION("fQQfP87I7hs", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2RegisterContextCallback);
    LIB_FUNCTION("p+2EnxmaAMM", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2RegisterRoomEventCallback);
    LIB_FUNCTION("0UMeWRGnZKA", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2RegisterSignalingCallback);
    LIB_FUNCTION("VqZX7POg2Mk", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2SearchRoom);
    LIB_FUNCTION("+8e7wXLmjds", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2SetDefaultRequestOptParam);
    LIB_FUNCTION("S9D8JSYIrjE", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2SetRoomDataInternal);
    LIB_FUNCTION("twVupeaYYrk", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2SignalingGetConnectionInfo);
    LIB_FUNCTION("380EWm2DrVg", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2SignalingGetLocalNetInfo);
    LIB_FUNCTION("wUmwXZHaX1w", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2SignalingGetPingInfo);
    LIB_FUNCTION("Mqp3lJ+sjy4", "libSceNpMatching2", 1, "libSceNpMatching2",
                 sceNpMatching2Terminate);
}

} // namespace Libraries::Np::NpMatching2
