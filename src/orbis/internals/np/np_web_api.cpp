// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Offline port of shadPS4 np_web_api.cpp: lib/user contexts, handles,
// requests and push filters keep its id shapes and validation; SendRequest
// returns NOT_SIGNED_IN exactly as shadPS4 does with shadNet disabled, and
// no request ever reaches HTTP.

#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "orbis/common/elf_info.h"
#include "orbis/core/emulator_settings.h"
#include "orbis/internals/error_codes.h"
#include "orbis/internals/kernel/process.h"
#include "orbis/internals/libs.h"
#include "orbis/internals/np/np_error.h"
#include "orbis/internals/np/np_web_api.h"
#include "orbis/logging/log.h"

namespace Libraries::Np::NpWebApi {
namespace {

struct LibCtx {
    std::unordered_map<s32, s32> user_contexts; // userCtxId -> userId
    std::unordered_set<s32> handles;
    std::unordered_set<s32> push_filters;
    std::unordered_set<s32> service_push_filters;
};

struct UserCtx {
    s32 lib_ctx_id = 0;
};

struct Request {
    s32 user_ctx_id = 0;
    bool sent = false;
};

std::mutex g_mutex;
std::unordered_map<s32, LibCtx> g_lib_ctxs;
std::unordered_map<s32, UserCtx> g_user_ctxs;
std::unordered_map<s64, Request> g_requests;
s32 g_next_lib_ctx = 1;
s32 g_user_ctx_count = 0;
s32 g_next_handle = 1;
s32 g_next_filter = 1;
s64 g_next_request = 1;
s32 g_sdk_ver = -1;

bool SignedIn() {
    // No NpHandler in fastnation: nobody is signed in to NP, so SendRequest
    // takes shadPS4's NOT_SIGNED_IN path even if the shadNet setting is on.
    (void)EmulatorSettings.IsShadNetEnabled();
    return false;
}

std::string DecodeBase64(std::string_view in) {
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::string out;
    int buf = 0, bits = 0;
    for (char c : in) {
        if (c == '=' || c == '\0') break;
        const int v = val(c);
        if (v < 0) continue;
        buf = (buf << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((buf >> bits) & 0xFF));
        }
    }
    return out;
}

} // namespace

s32 PS4_SYSV_ABI sceNpWebApiInitialize(s32 libHttpCtxId, u64 poolSize) {
    (void)libHttpCtxId;
    (void)poolSize;
    std::scoped_lock lock{g_mutex};
    if (g_sdk_ver < 0) {
        Kernel::sceKernelGetCompiledSdkVersion(&g_sdk_ver);
    }
    ++g_next_lib_ctx;
    if (g_next_lib_ctx >= 0x8000) {
        g_next_lib_ctx = 1;
    }
    s32 ctx_id = g_next_lib_ctx;
    while (g_lib_ctxs.contains(ctx_id)) {
        --ctx_id;
    }
    if (ctx_id <= 0) {
        return ORBIS_NP_WEBAPI_ERROR_LIB_CONTEXT_MAX;
    }
    g_lib_ctxs[ctx_id] = {};
    return ctx_id;
}

s32 PS4_SYSV_ABI sceNpWebApiTerminate(s32 libCtxId) {
    std::scoped_lock lock{g_mutex};
    const auto it = g_lib_ctxs.find(libCtxId);
    if (it == g_lib_ctxs.end()) {
        return ORBIS_NP_WEBAPI_ERROR_LIB_CONTEXT_NOT_FOUND;
    }
    for (const auto& [user_ctx_id, user_id] : it->second.user_contexts) {
        (void)user_id;
        g_user_ctxs.erase(user_ctx_id);
    }
    g_lib_ctxs.erase(it);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpWebApiCreateContext(s32 libCtxId, OrbisNpOnlineId* onlineId) {
    (void)onlineId;
    std::scoped_lock lock{g_mutex};
    const auto it = g_lib_ctxs.find(libCtxId);
    if (it == g_lib_ctxs.end()) {
        return ORBIS_NP_WEBAPI_ERROR_LIB_CONTEXT_NOT_FOUND;
    }
    // shadPS4 creates the user context for the initial user without a
    // sign-in check here; sign-in is enforced at SendRequest.
    ++g_user_ctx_count;
    if (g_user_ctx_count >= 0x10000) {
        g_user_ctx_count = 1;
    }
    s32 user_ctx_id = (libCtxId << 0x10) | g_user_ctx_count;
    while (g_user_ctxs.contains(user_ctx_id)) {
        --user_ctx_id;
    }
    if (user_ctx_id <= (libCtxId << 0x10)) {
        return ORBIS_NP_WEBAPI_ERROR_USER_CONTEXT_MAX;
    }
    g_user_ctxs[user_ctx_id] = UserCtx{libCtxId};
    it->second.user_contexts[user_ctx_id] = 0;
    return user_ctx_id;
}

s32 PS4_SYSV_ABI sceNpWebApiDeleteContext(s32 titleUserCtxId) {
    std::scoped_lock lock{g_mutex};
    const auto uit = g_user_ctxs.find(titleUserCtxId);
    if (uit == g_user_ctxs.end()) {
        return ORBIS_NP_WEBAPI_ERROR_USER_CONTEXT_NOT_FOUND;
    }
    const s32 lib_ctx_id = uit->second.lib_ctx_id;
    g_user_ctxs.erase(uit);
    if (auto lit = g_lib_ctxs.find(lib_ctx_id); lit != g_lib_ctxs.end()) {
        lit->second.user_contexts.erase(titleUserCtxId);
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpWebApiCreateHandle(s32 libCtxId) {
    std::scoped_lock lock{g_mutex};
    const auto it = g_lib_ctxs.find(libCtxId);
    if (it == g_lib_ctxs.end()) {
        return ORBIS_NP_WEBAPI_ERROR_LIB_CONTEXT_NOT_FOUND;
    }
    const s32 handle = g_next_handle++;
    it->second.handles.insert(handle);
    return handle;
}

s32 PS4_SYSV_ABI sceNpWebApiDeleteHandle(s32 libCtxId, s32 handleId) {
    std::scoped_lock lock{g_mutex};
    const auto it = g_lib_ctxs.find(libCtxId);
    if (it == g_lib_ctxs.end()) {
        return ORBIS_NP_WEBAPI_ERROR_LIB_CONTEXT_NOT_FOUND;
    }
    if (it->second.handles.erase(handleId) == 0) {
        return ORBIS_NP_WEBAPI_ERROR_HANDLE_NOT_FOUND;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpWebApiCreateRequest(s32 titleUserCtxId, const char* pApiGroup,
                                          const char* pPath, OrbisNpWebApiHttpMethod method,
                                          const OrbisNpWebApiContentParameter* pContentParameter,
                                          s64* pRequestId) {
    if (pApiGroup == nullptr || pPath == nullptr || pRequestId == nullptr) {
        return ORBIS_NP_WEBAPI_ERROR_INVALID_ARGUMENT;
    }
    if (pContentParameter != nullptr && pContentParameter->contentLength != 0 &&
        pContentParameter->pContentType == nullptr) {
        return ORBIS_NP_WEBAPI_ERROR_INVALID_CONTENT_PARAMETER;
    }
    if (g_sdk_ver >= Common::ElfInfo::FW_250 && method > ORBIS_NP_WEBAPI_HTTP_METHOD_DELETE) {
        return ORBIS_NP_WEBAPI_ERROR_INVALID_ARGUMENT;
    }
    std::scoped_lock lock{g_mutex};
    if (!g_user_ctxs.contains(titleUserCtxId)) {
        return ORBIS_NP_WEBAPI_ERROR_USER_CONTEXT_NOT_FOUND;
    }
    const s64 req_id = g_next_request++;
    g_requests[req_id] = Request{titleUserCtxId, false};
    *pRequestId = req_id;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpWebApiDeleteRequest(s64 requestId) {
    std::scoped_lock lock{g_mutex};
    if (g_requests.erase(requestId) == 0) {
        return ORBIS_NP_WEBAPI_ERROR_REQUEST_NOT_FOUND;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpWebApiSendRequest(s64 requestId, const void* pData, u64 dataSize) {
    (void)pData;
    (void)dataSize;
    std::scoped_lock lock{g_mutex};
    const auto it = g_requests.find(requestId);
    if (it == g_requests.end()) {
        return ORBIS_NP_WEBAPI_ERROR_REQUEST_NOT_FOUND;
    }
    if (!SignedIn()) {
        return ORBIS_NP_WEBAPI_ERROR_NOT_SIGNED_IN;
    }
    return ORBIS_NP_WEBAPI_ERROR_NOT_SIGNED_IN;
}

s32 PS4_SYSV_ABI sceNpWebApiReadData(s64 requestId, void* pData, u64 size) {
    if (pData == nullptr || size == 0) {
        return ORBIS_NP_WEBAPI_ERROR_INVALID_ARGUMENT;
    }
    std::scoped_lock lock{g_mutex};
    if (!g_requests.contains(requestId)) {
        return ORBIS_NP_WEBAPI_ERROR_REQUEST_NOT_FOUND;
    }
    return ORBIS_NP_WEBAPI_ERROR_NOT_SIGNED_IN;
}

s32 PS4_SYSV_ABI sceNpWebApiGetHttpStatusCode(s64 requestId, s32* pStatusCode) {
    std::scoped_lock lock{g_mutex};
    if (!g_requests.contains(requestId)) {
        return ORBIS_NP_WEBAPI_ERROR_REQUEST_NOT_FOUND;
    }
    if (pStatusCode != nullptr) {
        *pStatusCode = 0;
    }
    return ORBIS_NP_WEBAPI_ERROR_NOT_SIGNED_IN;
}

s32 PS4_SYSV_ABI sceNpWebApiGetHttpResponseHeaderValue(s64 requestId, const char* pFieldName,
                                                       char* pValue, u64 valueSize) {
    if (pFieldName == nullptr || pValue == nullptr || valueSize == 0) {
        return ORBIS_NP_WEBAPI_ERROR_INVALID_ARGUMENT;
    }
    std::scoped_lock lock{g_mutex};
    if (!g_requests.contains(requestId)) {
        return ORBIS_NP_WEBAPI_ERROR_REQUEST_NOT_FOUND;
    }
    return ORBIS_NP_WEBAPI_ERROR_NOT_SIGNED_IN;
}

s32 PS4_SYSV_ABI sceNpWebApiCreatePushEventFilter(
    s32 libCtxId, const OrbisNpWebApiPushEventFilterParameter* pFilterParam,
    u64 filterParamNum) {
    (void)pFilterParam;
    (void)filterParamNum;
    std::scoped_lock lock{g_mutex};
    const auto it = g_lib_ctxs.find(libCtxId);
    if (it == g_lib_ctxs.end()) {
        return ORBIS_NP_WEBAPI_ERROR_LIB_CONTEXT_NOT_FOUND;
    }
    const s32 id = g_next_filter++;
    it->second.push_filters.insert(id);
    return id;
}

s32 PS4_SYSV_ABI sceNpWebApiDeletePushEventFilter(s32 libCtxId, s32 filterId) {
    std::scoped_lock lock{g_mutex};
    const auto it = g_lib_ctxs.find(libCtxId);
    if (it == g_lib_ctxs.end()) {
        return ORBIS_NP_WEBAPI_ERROR_LIB_CONTEXT_NOT_FOUND;
    }
    if (it->second.push_filters.erase(filterId) == 0) {
        return ORBIS_NP_WEBAPI_ERROR_PUSH_EVENT_FILTER_NOT_FOUND;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpWebApiCreateServicePushEventFilter(
    s32 libCtxId, s32 handleId, const char* pNpServiceName, OrbisNpServiceLabel npServiceLabel,
    const OrbisNpWebApiServicePushEventFilterParameter* pFilterParam, u64 filterParamNum) {
    (void)handleId;
    (void)pNpServiceName;
    (void)npServiceLabel;
    (void)pFilterParam;
    (void)filterParamNum;
    std::scoped_lock lock{g_mutex};
    const auto it = g_lib_ctxs.find(libCtxId);
    if (it == g_lib_ctxs.end()) {
        return ORBIS_NP_WEBAPI_ERROR_LIB_CONTEXT_NOT_FOUND;
    }
    const s32 id = g_next_filter++;
    it->second.service_push_filters.insert(id);
    return id;
}

s32 PS4_SYSV_ABI sceNpWebApiDeleteServicePushEventFilter(s32 libCtxId, s32 filterId) {
    std::scoped_lock lock{g_mutex};
    const auto it = g_lib_ctxs.find(libCtxId);
    if (it == g_lib_ctxs.end()) {
        return ORBIS_NP_WEBAPI_ERROR_LIB_CONTEXT_NOT_FOUND;
    }
    if (it->second.service_push_filters.erase(filterId) == 0) {
        return ORBIS_NP_WEBAPI_ERROR_SERVICE_PUSH_EVENT_FILTER_NOT_FOUND;
    }
    return ORBIS_OK;
}

namespace {
s32 g_next_callback = 1;
}

s32 PS4_SYSV_ABI sceNpWebApiRegisterPushEventCallback(s32 titleUserCtxId, s32 filterId,
                                                      OrbisNpWebApiPushEventCallback cbFunc,
                                                      void* pUserArg) {
    (void)pUserArg;
    if (cbFunc == nullptr) {
        return ORBIS_NP_WEBAPI_ERROR_INVALID_ARGUMENT;
    }
    std::scoped_lock lock{g_mutex};
    if (!g_user_ctxs.contains(titleUserCtxId)) {
        return ORBIS_NP_WEBAPI_ERROR_USER_CONTEXT_NOT_FOUND;
    }
    const s32 lib_ctx_id = g_user_ctxs[titleUserCtxId].lib_ctx_id;
    const auto lit = g_lib_ctxs.find(lib_ctx_id);
    if (lit == g_lib_ctxs.end() || !lit->second.push_filters.contains(filterId)) {
        return ORBIS_NP_WEBAPI_ERROR_PUSH_EVENT_FILTER_NOT_FOUND;
    }
    return g_next_callback++;
}

s32 PS4_SYSV_ABI sceNpWebApiUnregisterPushEventCallback(s32 titleUserCtxId, s32 callbackId) {
    (void)titleUserCtxId;
    (void)callbackId;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpWebApiRegisterServicePushEventCallback(
    s32 titleUserCtxId, s32 filterId, OrbisNpWebApiServicePushEventCallback cbFunc,
    OrbisNpWebApiInternalServicePushEventCallback intCbFunc,
    OrbisNpWebApiInternalServicePushEventCallbackA intCbFuncA, void* pUserArg) {
    (void)pUserArg;
    (void)intCbFunc;
    (void)intCbFuncA;
    if (cbFunc == nullptr && intCbFunc == nullptr && intCbFuncA == nullptr) {
        return ORBIS_NP_WEBAPI_ERROR_INVALID_ARGUMENT;
    }
    std::scoped_lock lock{g_mutex};
    if (!g_user_ctxs.contains(titleUserCtxId)) {
        return ORBIS_NP_WEBAPI_ERROR_USER_CONTEXT_NOT_FOUND;
    }
    const s32 lib_ctx_id = g_user_ctxs[titleUserCtxId].lib_ctx_id;
    const auto lit = g_lib_ctxs.find(lib_ctx_id);
    if (lit == g_lib_ctxs.end() || !lit->second.service_push_filters.contains(filterId)) {
        return ORBIS_NP_WEBAPI_ERROR_SERVICE_PUSH_EVENT_FILTER_NOT_FOUND;
    }
    return g_next_callback++;
}

s32 PS4_SYSV_ABI sceNpWebApiUnregisterServicePushEventCallback(s32 titleUserCtxId,
                                                              s32 callbackId) {
    (void)titleUserCtxId;
    (void)callbackId;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNpWebApiUtilityParseNpId(const char* pJsonNpId, OrbisNpId* pNpId) {
    if (pJsonNpId == nullptr) {
        return ORBIS_NP_ERROR_INVALID_ARGUMENT;
    }
    const std::string decoded = DecodeBase64(pJsonNpId);
    std::string handle;
    std::string opt;
    const size_t at = decoded.find('@');
    if (at == std::string::npos) {
        handle = decoded;
    } else {
        handle = decoded.substr(0, at);
        for (size_t i = at + 1; i < decoded.size(); ++i) {
            if (decoded[i] != '/' && decoded[i] != '.') {
                opt.push_back(decoded[i]);
            }
        }
    }
    if (pNpId != nullptr) {
        std::memset(pNpId, 0, sizeof(OrbisNpId));
        std::memcpy(pNpId->handle.data, handle.data(),
                    std::min<size_t>(handle.size(), ORBIS_NP_ONLINEID_MAX_LENGTH));
        std::memcpy(pNpId->opt, opt.data(), std::min<size_t>(opt.size(), sizeof(pNpId->opt)));
        pNpId->reserved[0] = 0x01;
    }
    return ORBIS_OK;
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("x1Y7yiYSk7c", "libSceNpWebApi", 1, "libSceNpWebApi", sceNpWebApiCreateContext);
    LIB_FUNCTION("79M-JqvvGo0", "libSceNpWebApi", 1, "libSceNpWebApi", sceNpWebApiCreateHandle);
    LIB_FUNCTION("y5Ta5JCzQHY", "libSceNpWebApi", 1, "libSceNpWebApi",
                 sceNpWebApiCreatePushEventFilter);
    LIB_FUNCTION("rdgs5Z1MyFw", "libSceNpWebApi", 1, "libSceNpWebApi", sceNpWebApiCreateRequest);
    LIB_FUNCTION("sIFx734+xys", "libSceNpWebApi", 1, "libSceNpWebApi",
                 sceNpWebApiCreateServicePushEventFilter);
    LIB_FUNCTION("XUjdsSTTZ3U", "libSceNpWebApi", 1, "libSceNpWebApi", sceNpWebApiDeleteContext);
    LIB_FUNCTION("5Mn7TYwpl30", "libSceNpWebApi", 1, "libSceNpWebApi", sceNpWebApiDeleteHandle);
    LIB_FUNCTION("zE+R6Rcx3W0", "libSceNpWebApi", 1, "libSceNpWebApi",
                 sceNpWebApiDeletePushEventFilter);
    LIB_FUNCTION("noQgleu+KLE", "libSceNpWebApi", 1, "libSceNpWebApi", sceNpWebApiDeleteRequest);
    LIB_FUNCTION("PfQ+f6ws764", "libSceNpWebApi", 1, "libSceNpWebApi",
                 sceNpWebApiDeleteServicePushEventFilter);
    LIB_FUNCTION("VwJ5L0Higg0", "libSceNpWebApi", 1, "libSceNpWebApi",
                 sceNpWebApiGetHttpResponseHeaderValue);
    LIB_FUNCTION("k210oKgP80Y", "libSceNpWebApi", 1, "libSceNpWebApi",
                 sceNpWebApiGetHttpStatusCode);
    LIB_FUNCTION("G3AnLNdRBjE", "libSceNpWebApi", 1, "libSceNpWebApi", sceNpWebApiInitialize);
    LIB_FUNCTION("CQtPRSF6Ds8", "libSceNpWebApi", 1, "libSceNpWebApi", sceNpWebApiReadData);
    LIB_FUNCTION("PfSTDCgNMgc", "libSceNpWebApi", 1, "libSceNpWebApi",
                 sceNpWebApiRegisterPushEventCallback);
    LIB_FUNCTION("kJQJE0uKm5w", "libSceNpWebApi", 1, "libSceNpWebApi",
                 sceNpWebApiRegisterServicePushEventCallback);
    LIB_FUNCTION("kVbL4hL3K7w", "libSceNpWebApi", 1, "libSceNpWebApi", sceNpWebApiSendRequest);
    LIB_FUNCTION("asz3TtIqGF8", "libSceNpWebApi", 1, "libSceNpWebApi", sceNpWebApiTerminate);
    LIB_FUNCTION("qK4o2656W4w", "libSceNpWebApi", 1, "libSceNpWebApi",
                 sceNpWebApiUnregisterPushEventCallback);
    LIB_FUNCTION("2edrkr0c-wg", "libSceNpWebApi", 1, "libSceNpWebApi",
                 sceNpWebApiUnregisterServicePushEventCallback);
    LIB_FUNCTION("or0e885BlXo", "libSceNpWebApi", 1, "libSceNpWebApi",
                 sceNpWebApiUtilityParseNpId);
}

} // namespace Libraries::Np::NpWebApi
