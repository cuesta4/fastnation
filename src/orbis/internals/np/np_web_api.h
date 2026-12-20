// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Trimmed from shadPS4 np_web_api.h to the scoped functions.

#pragma once

#include "orbis/common/types.h"
#include "orbis/internals/np/np_types.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::Np::NpWebApi {

enum OrbisNpWebApiHttpMethod : s32 {
    ORBIS_NP_WEBAPI_HTTP_METHOD_GET = 0,
    ORBIS_NP_WEBAPI_HTTP_METHOD_POST = 1,
    ORBIS_NP_WEBAPI_HTTP_METHOD_PUT = 2,
    ORBIS_NP_WEBAPI_HTTP_METHOD_DELETE = 3,
    ORBIS_NP_WEBAPI_HTTP_METHOD_PATCH = 4,
};

struct OrbisNpWebApiContentParameter {
    u64 contentLength;
    const char* pContentType;
    u8 reserved[16];
};

struct OrbisNpWebApiPushEventFilterParameter {
    u32 reserved;
};

struct OrbisNpWebApiServicePushEventFilterParameter {
    u32 reserved;
};

using OrbisNpWebApiPushEventCallback = PS4_SYSV_ABI void (*)();
using OrbisNpWebApiServicePushEventCallback = PS4_SYSV_ABI void (*)();
using OrbisNpWebApiInternalServicePushEventCallback = PS4_SYSV_ABI void (*)();
using OrbisNpWebApiInternalServicePushEventCallbackA = PS4_SYSV_ABI void (*)();

struct OrbisNpWebApiResponseInformationOption {
    u64 size;
    u8 reserved[24];
};

s32 PS4_SYSV_ABI sceNpWebApiCreateContext(s32 libCtxId, OrbisNpOnlineId* onlineId);
s32 PS4_SYSV_ABI sceNpWebApiCreateHandle(s32 libCtxId);
s32 PS4_SYSV_ABI sceNpWebApiCreatePushEventFilter(
    s32 libCtxId, const OrbisNpWebApiPushEventFilterParameter* pFilterParam, u64 filterParamNum);
s32 PS4_SYSV_ABI sceNpWebApiCreateRequest(s32 titleUserCtxId, const char* pApiGroup,
                                          const char* pPath, OrbisNpWebApiHttpMethod method,
                                          const OrbisNpWebApiContentParameter* pContentParameter,
                                          s64* pRequestId);
s32 PS4_SYSV_ABI sceNpWebApiCreateServicePushEventFilter(
    s32 libCtxId, s32 handleId, const char* pNpServiceName, OrbisNpServiceLabel npServiceLabel,
    const OrbisNpWebApiServicePushEventFilterParameter* pFilterParam, u64 filterParamNum);
s32 PS4_SYSV_ABI sceNpWebApiDeleteContext(s32 titleUserCtxId);
s32 PS4_SYSV_ABI sceNpWebApiDeleteHandle(s32 libCtxId, s32 handleId);
s32 PS4_SYSV_ABI sceNpWebApiDeletePushEventFilter(s32 libCtxId, s32 filterId);
s32 PS4_SYSV_ABI sceNpWebApiDeleteRequest(s64 requestId);
s32 PS4_SYSV_ABI sceNpWebApiDeleteServicePushEventFilter(s32 libCtxId, s32 filterId);
s32 PS4_SYSV_ABI sceNpWebApiGetHttpResponseHeaderValue(s64 requestId, const char* pFieldName,
                                                       char* pValue, u64 valueSize);
s32 PS4_SYSV_ABI sceNpWebApiGetHttpStatusCode(s64 requestId, s32* pStatusCode);
s32 PS4_SYSV_ABI sceNpWebApiInitialize(s32 libHttpCtxId, u64 poolSize);
s32 PS4_SYSV_ABI sceNpWebApiReadData(s64 requestId, void* pData, u64 size);
s32 PS4_SYSV_ABI sceNpWebApiRegisterPushEventCallback(s32 titleUserCtxId, s32 filterId,
                                                      OrbisNpWebApiPushEventCallback cbFunc,
                                                      void* pUserArg);
s32 PS4_SYSV_ABI sceNpWebApiRegisterServicePushEventCallback(
    s32 titleUserCtxId, s32 filterId, OrbisNpWebApiServicePushEventCallback cbFunc,
    OrbisNpWebApiInternalServicePushEventCallback intCbFunc,
    OrbisNpWebApiInternalServicePushEventCallbackA intCbFuncA, void* pUserArg);
s32 PS4_SYSV_ABI sceNpWebApiSendRequest(s64 requestId, const void* pData, u64 dataSize);
s32 PS4_SYSV_ABI sceNpWebApiTerminate(s32 libCtxId);
s32 PS4_SYSV_ABI sceNpWebApiUnregisterPushEventCallback(s32 titleUserCtxId, s32 callbackId);
s32 PS4_SYSV_ABI sceNpWebApiUnregisterServicePushEventCallback(s32 titleUserCtxId, s32 callbackId);
s32 PS4_SYSV_ABI sceNpWebApiUtilityParseNpId(const char* pJsonNpId, OrbisNpId* pNpId);

void RegisterLib(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::Np::NpWebApi
