// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "orbis/common/types.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::Http {

enum OrbisHttpNBEvents : u32 {
    ORBIS_HTTP_NB_EVENT_IN = 0x00000001U,
    ORBIS_HTTP_NB_EVENT_OUT = 0x00000002U,
    ORBIS_HTTP_NB_EVENT_SOCK_ERR = 0x00000008U,
    ORBIS_HTTP_NB_EVENT_HUP = 0x00000010U,
    ORBIS_HTTP_NB_EVENT_RESOLVED = 0x00010000U,
    ORBIS_HTTP_NB_EVENT_RESOLVER_ERR = 0x00020000U,
};

using OrbisHttpEpollHandle = void*;

struct OrbisHttpNBEvent {
    u32 events;
    u32 eventDetail;
    int id;
    void* userArg;
};

int PS4_SYSV_ABI sceHttpCreateConnectionWithURL(int tmplId, const char* url, bool enableKeepalive);
int PS4_SYSV_ABI sceHttpCreateEpoll(int libhttpCtxId, OrbisHttpEpollHandle* eh);
int PS4_SYSV_ABI sceHttpCreateRequestWithURL(int connId, s32 method, const char* url,
                                             u64 contentLength);
int PS4_SYSV_ABI sceHttpCreateTemplate(int libhttpCtxId, const char* userAgent, int httpVer,
                                       int isAutoProxyConf);
int PS4_SYSV_ABI sceHttpDeleteConnection(int connId);
int PS4_SYSV_ABI sceHttpDeleteRequest(int reqId);
int PS4_SYSV_ABI sceHttpDeleteTemplate(int tmplId);
int PS4_SYSV_ABI sceHttpDestroyEpoll(int libhttpCtxId, OrbisHttpEpollHandle eh);
int PS4_SYSV_ABI sceHttpGetResponseContentLength(int reqId, int* result, u64* contentLength);
int PS4_SYSV_ABI sceHttpGetStatusCode(int reqId, int* statusCode);
int PS4_SYSV_ABI sceHttpInit(int libnetMemId, int libsslCtxId, u64 poolSize);
int PS4_SYSV_ABI sceHttpReadData(s32 reqId, void* data, u64 size);
int PS4_SYSV_ABI sceHttpSendRequest(int reqId, const void* postData, u64 size);
int PS4_SYSV_ABI sceHttpSetEpoll(int id, OrbisHttpEpollHandle eh, void* userArg);
int PS4_SYSV_ABI sceHttpSetNonblock(int id, int isEnable);
int PS4_SYSV_ABI sceHttpTerm(int libhttpCtxId);
int PS4_SYSV_ABI sceHttpUnsetEpoll(int id);
int PS4_SYSV_ABI sceHttpWaitRequest(OrbisHttpEpollHandle eh, OrbisHttpNBEvent* nbev, int maxevents,
                                    int timeout);

void RegisterLib(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::Http
