// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Offline port of shadPS4 http.cpp: same context/template/connection/request/
// epoll state machine and validation, but every send completes synchronously
// with shadPS4's no-network transport failure (status 0, no content length,
// RESOLVER_ENODNS, epoll RESOLVER_ERR|HUP). No curl/OpenSSL transport here.

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "orbis/internals/error_codes.h"
#include "orbis/internals/libs.h"
#include "orbis/internals/network/http.h"
#include "orbis/internals/network/http_error.h"
#include "orbis/logging/log.h"

namespace Libraries::Http {
namespace {

enum class RequestState { Created, Sent, Aborted };

struct Binding {
    int epoll_id = 0;
    void* epoll_user_arg = nullptr;
    bool nonblock = false;
};

struct TemplateObj {
    int ctx_id = 0;
    Binding binding;
};

struct ConnectionObj {
    int tmpl_id = 0;
    std::string url;
    Binding binding;
};

struct RequestObj {
    int conn_id = 0;
    s32 method = 0;
    std::string url;
    u64 content_length = 0;
    RequestState state = RequestState::Created;
    s32 last_errno = 0;
    Binding binding;
};

struct EpollObj {
    int ctx_id = 0;
    std::deque<OrbisHttpNBEvent> events;
    std::condition_variable cv;
    bool destroyed = false;
    bool abort_requested = false;
};

struct State {
    std::mutex mutex;
    bool inited = false;
    int next_ctx_id = 0;
    int next_obj_id = 0;
    std::unordered_set<int> active_contexts;
    std::unordered_map<int, TemplateObj> templates;
    std::unordered_map<int, ConnectionObj> connections;
    std::unordered_map<int, RequestObj> requests;
    std::unordered_map<int, std::shared_ptr<EpollObj>> epolls;
};

State g_state;

OrbisHttpEpollHandle EncodeEpollHandle(int id) {
    return reinterpret_cast<OrbisHttpEpollHandle>(static_cast<intptr_t>(id));
}

int DecodeEpollHandle(OrbisHttpEpollHandle eh) {
    return static_cast<int>(reinterpret_cast<intptr_t>(eh));
}

Binding* ResolveBinding(int id) {
    if (auto it = g_state.templates.find(id); it != g_state.templates.end()) {
        return &it->second.binding;
    }
    if (auto it = g_state.connections.find(id); it != g_state.connections.end()) {
        return &it->second.binding;
    }
    if (auto it = g_state.requests.find(id); it != g_state.requests.end()) {
        return &it->second.binding;
    }
    return nullptr;
}

bool IEqualAscii(const std::string& a, const char* b) {
    size_t len = 0;
    while (b[len] != '\0') ++len;
    if (a.size() != len) return false;
    for (size_t i = 0; i < len; ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

// Returns http scheme part or an ORBIS_HTTP_ERROR_* code (mirrors CheckScheme
// plus the hostname requirement of sceHttpCreateConnectionWithURL).
int ValidateUrl(const char* url) {
    const std::string text = url;
    const size_t sep = text.find("://");
    if (sep == std::string::npos) {
        return ORBIS_HTTP_ERROR_INVALID_URL;
    }
    if (!IEqualAscii(text.substr(0, sep), "http") && !IEqualAscii(text.substr(0, sep), "https")) {
        return ORBIS_HTTP_ERROR_UNKNOWN_SCHEME;
    }
    const size_t host_begin = sep + 3;
    size_t host_end = text.find_first_of("/:?", host_begin);
    if (host_end == std::string::npos) {
        host_end = text.size();
    }
    if (host_end == host_begin) {
        return ORBIS_HTTP_ERROR_INVALID_URL;
    }
    return ORBIS_OK;
}

int WaitReady(const RequestObj& req) {
    if (req.state == RequestState::Aborted) {
        return ORBIS_HTTP_ERROR_ABORTED;
    }
    if (req.state == RequestState::Created) {
        return ORBIS_HTTP_ERROR_BEFORE_SEND;
    }
    return ORBIS_OK;
}

} // namespace

int PS4_SYSV_ABI sceHttpInit(int libnetMemId, int libsslCtxId, u64 poolSize) {
    (void)libnetMemId;
    (void)libsslCtxId;
    LOG_INFO(Lib_Http, "called poolSize={}", poolSize);
    std::lock_guard lock{g_state.mutex};
    if (poolSize == 0) {
        return ORBIS_HTTP_ERROR_INVALID_VALUE;
    }
    const int ctx_id = ++g_state.next_ctx_id;
    g_state.active_contexts.insert(ctx_id);
    g_state.inited = true;
    return ctx_id;
}

int PS4_SYSV_ABI sceHttpTerm(int libhttpCtxId) {
    std::lock_guard lock{g_state.mutex};
    if (!g_state.inited) {
        return ORBIS_HTTP_ERROR_BEFORE_INIT;
    }
    if (g_state.active_contexts.erase(libhttpCtxId) == 0) {
        return ORBIS_HTTP_ERROR_INVALID_ID;
    }
    if (g_state.active_contexts.empty()) {
        for (auto& [id, epoll] : g_state.epolls) {
            epoll->destroyed = true;
            epoll->cv.notify_all();
        }
        g_state.requests.clear();
        g_state.connections.clear();
        g_state.templates.clear();
        g_state.epolls.clear();
        g_state.inited = false;
    }
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceHttpCreateTemplate(int libhttpCtxId, const char* userAgent, int httpVer,
                                       int isAutoProxyConf) {
    (void)userAgent;
    (void)httpVer;
    (void)isAutoProxyConf;
    std::lock_guard lock{g_state.mutex};
    if (!g_state.inited) {
        return ORBIS_HTTP_ERROR_BEFORE_INIT;
    }
    if (!g_state.active_contexts.contains(libhttpCtxId)) {
        return ORBIS_HTTP_ERROR_INVALID_ID;
    }
    const int tmpl_id = ++g_state.next_obj_id;
    TemplateObj tmpl;
    tmpl.ctx_id = libhttpCtxId;
    g_state.templates.emplace(tmpl_id, tmpl);
    return tmpl_id;
}

int PS4_SYSV_ABI sceHttpDeleteTemplate(int tmplId) {
    std::lock_guard lock{g_state.mutex};
    if (!g_state.inited) {
        return ORBIS_HTTP_ERROR_BEFORE_INIT;
    }
    if (g_state.templates.erase(tmplId) == 0) {
        return ORBIS_HTTP_ERROR_INVALID_ID;
    }
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceHttpCreateConnectionWithURL(int tmplId, const char* url, bool enableKeepalive) {
    (void)enableKeepalive;
    {
        std::lock_guard lock{g_state.mutex};
        if (!g_state.inited) {
            return ORBIS_HTTP_ERROR_BEFORE_INIT;
        }
        if (!g_state.templates.contains(tmplId)) {
            return ORBIS_HTTP_ERROR_INVALID_ID;
        }
    }
    if (url == nullptr) {
        return ORBIS_HTTP_ERROR_INVALID_URL;
    }
    if (const int vr = ValidateUrl(url); vr < 0) {
        return vr;
    }
    std::lock_guard lock{g_state.mutex};
    if (!g_state.inited) {
        return ORBIS_HTTP_ERROR_BEFORE_INIT;
    }
    const auto tmpl_it = g_state.templates.find(tmplId);
    if (tmpl_it == g_state.templates.end()) {
        return ORBIS_HTTP_ERROR_INVALID_ID;
    }
    const int conn_id = ++g_state.next_obj_id;
    ConnectionObj conn;
    conn.tmpl_id = tmplId;
    conn.url = url;
    conn.binding = tmpl_it->second.binding;
    g_state.connections.emplace(conn_id, std::move(conn));
    return conn_id;
}

int PS4_SYSV_ABI sceHttpDeleteConnection(int connId) {
    std::lock_guard lock{g_state.mutex};
    if (!g_state.inited) {
        return ORBIS_HTTP_ERROR_BEFORE_INIT;
    }
    if (g_state.connections.erase(connId) == 0) {
        return ORBIS_HTTP_ERROR_INVALID_ID;
    }
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceHttpCreateRequestWithURL(int connId, s32 method, const char* url,
                                             u64 contentLength) {
    std::lock_guard lock{g_state.mutex};
    if (!g_state.inited) {
        return ORBIS_HTTP_ERROR_BEFORE_INIT;
    }
    const auto conn_it = g_state.connections.find(connId);
    if (conn_it == g_state.connections.end()) {
        return ORBIS_HTTP_ERROR_INVALID_ID;
    }
    if (url == nullptr) {
        return ORBIS_HTTP_ERROR_INVALID_URL;
    }
    if (method > 8 || ((0x177u >> (static_cast<u32>(method) & 0x1fu)) & 1u) == 0) {
        return ORBIS_HTTP_ERROR_UNKNOWN_METHOD;
    }
    const int req_id = ++g_state.next_obj_id;
    RequestObj req;
    req.conn_id = connId;
    req.method = method;
    req.url = url;
    req.content_length = contentLength;
    req.binding = conn_it->second.binding;
    g_state.requests.emplace(req_id, std::move(req));
    return req_id;
}

int PS4_SYSV_ABI sceHttpDeleteRequest(int reqId) {
    std::lock_guard lock{g_state.mutex};
    if (!g_state.inited) {
        return ORBIS_HTTP_ERROR_BEFORE_INIT;
    }
    if (g_state.requests.erase(reqId) == 0) {
        return ORBIS_HTTP_ERROR_INVALID_ID;
    }
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceHttpSendRequest(int reqId, const void* postData, u64 size) {
    (void)postData;
    (void)size;
    std::lock_guard lock{g_state.mutex};
    if (!g_state.inited) {
        return ORBIS_HTTP_ERROR_BEFORE_INIT;
    }
    const auto it = g_state.requests.find(reqId);
    if (it == g_state.requests.end()) {
        return ORBIS_HTTP_ERROR_INVALID_ID;
    }
    RequestObj& req = it->second;
    if (req.state == RequestState::Sent) {
        return ORBIS_HTTP_ERROR_AFTER_SEND;
    }
    if (req.state == RequestState::Aborted) {
        return ORBIS_HTTP_ERROR_ABORTED;
    }
    // Offline transport failure, completed synchronously (see file header).
    req.state = RequestState::Sent;
    req.last_errno = ORBIS_HTTP_ERROR_RESOLVER_ENODNS;
    if (req.binding.epoll_id != 0) {
        if (auto epoll_it = g_state.epolls.find(req.binding.epoll_id);
            epoll_it != g_state.epolls.end() && !epoll_it->second->destroyed) {
            constexpr u32 bits = ORBIS_HTTP_NB_EVENT_RESOLVER_ERR | ORBIS_HTTP_NB_EVENT_HUP;
            OrbisHttpNBEvent ev{};
            ev.events = bits;
            ev.eventDetail = bits;
            ev.id = reqId;
            ev.userArg = req.binding.epoll_user_arg;
            epoll_it->second->events.push_back(ev);
            epoll_it->second->cv.notify_all();
        }
    }
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceHttpReadData(s32 reqId, void* data, u64 size) {
    (void)size;
    std::lock_guard lock{g_state.mutex};
    if (!g_state.inited) {
        return ORBIS_HTTP_ERROR_BEFORE_INIT;
    }
    if (data == nullptr) {
        return ORBIS_HTTP_ERROR_INVALID_VALUE;
    }
    const auto it = g_state.requests.find(reqId);
    if (it == g_state.requests.end()) {
        return ORBIS_HTTP_ERROR_INVALID_ID;
    }
    if (const int wr = WaitReady(it->second); wr != ORBIS_OK) {
        return wr;
    }
    return 0; // transport failure: empty body
}

int PS4_SYSV_ABI sceHttpGetStatusCode(int reqId, int* statusCode) {
    std::lock_guard lock{g_state.mutex};
    if (!g_state.inited) {
        return ORBIS_HTTP_ERROR_BEFORE_INIT;
    }
    if (statusCode == nullptr) {
        return ORBIS_HTTP_ERROR_INVALID_VALUE;
    }
    const auto it = g_state.requests.find(reqId);
    if (it == g_state.requests.end()) {
        return ORBIS_HTTP_ERROR_INVALID_ID;
    }
    if (const int wr = WaitReady(it->second); wr != ORBIS_OK) {
        return wr;
    }
    // Sent but transport failed (status 0 with an errno): BEFORE_SEND.
    return ORBIS_HTTP_ERROR_BEFORE_SEND;
}

int PS4_SYSV_ABI sceHttpGetResponseContentLength(int reqId, int* result, u64* contentLength) {
    std::lock_guard lock{g_state.mutex};
    if (!g_state.inited) {
        return ORBIS_HTTP_ERROR_BEFORE_INIT;
    }
    if (result == nullptr || contentLength == nullptr) {
        return ORBIS_HTTP_ERROR_INVALID_VALUE;
    }
    const auto it = g_state.requests.find(reqId);
    if (it == g_state.requests.end()) {
        return ORBIS_HTTP_ERROR_INVALID_ID;
    }
    if (const int wr = WaitReady(it->second); wr != ORBIS_OK) {
        return wr;
    }
    *result = ORBIS_HTTP_ERROR_NO_CONTENT_LENGTH;
    *contentLength = 0;
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceHttpCreateEpoll(int libhttpCtxId, OrbisHttpEpollHandle* eh) {
    std::lock_guard lock{g_state.mutex};
    if (!g_state.inited) {
        return ORBIS_HTTP_ERROR_BEFORE_INIT;
    }
    if (!g_state.active_contexts.contains(libhttpCtxId)) {
        return ORBIS_HTTP_ERROR_INVALID_ID;
    }
    if (eh == nullptr) {
        return ORBIS_HTTP_ERROR_INVALID_VALUE;
    }
    const int epoll_id = ++g_state.next_obj_id;
    auto epoll = std::make_shared<EpollObj>();
    epoll->ctx_id = libhttpCtxId;
    g_state.epolls.emplace(epoll_id, std::move(epoll));
    *eh = EncodeEpollHandle(epoll_id);
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceHttpDestroyEpoll(int libhttpCtxId, OrbisHttpEpollHandle eh) {
    std::lock_guard lock{g_state.mutex};
    if (!g_state.inited) {
        return ORBIS_HTTP_ERROR_BEFORE_INIT;
    }
    if (!g_state.active_contexts.contains(libhttpCtxId)) {
        return ORBIS_HTTP_ERROR_INVALID_ID;
    }
    if (eh == nullptr) {
        return ORBIS_HTTP_ERROR_INVALID_VALUE;
    }
    const int epoll_id = DecodeEpollHandle(eh);
    const auto it = g_state.epolls.find(epoll_id);
    if (it == g_state.epolls.end()) {
        return ORBIS_HTTP_ERROR_INVALID_ID;
    }
    it->second->destroyed = true;
    it->second->cv.notify_all();
    g_state.epolls.erase(it);
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceHttpSetEpoll(int id, OrbisHttpEpollHandle eh, void* userArg) {
    std::lock_guard lock{g_state.mutex};
    if (!g_state.inited) {
        return ORBIS_HTTP_ERROR_BEFORE_INIT;
    }
    const int epoll_id = DecodeEpollHandle(eh);
    if (!g_state.epolls.contains(epoll_id)) {
        return ORBIS_HTTP_ERROR_INVALID_ID;
    }
    Binding* binding = ResolveBinding(id);
    if (binding == nullptr) {
        return ORBIS_HTTP_ERROR_INVALID_ID;
    }
    binding->epoll_id = epoll_id;
    binding->epoll_user_arg = userArg;
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceHttpUnsetEpoll(int id) {
    std::lock_guard lock{g_state.mutex};
    if (!g_state.inited) {
        return ORBIS_HTTP_ERROR_BEFORE_INIT;
    }
    const auto it = g_state.requests.find(id);
    if (it == g_state.requests.end()) {
        return ORBIS_HTTP_ERROR_INVALID_ID;
    }
    it->second.binding.epoll_id = 0;
    it->second.binding.epoll_user_arg = nullptr;
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceHttpSetNonblock(int id, int isEnable) {
    std::lock_guard lock{g_state.mutex};
    if (!g_state.inited) {
        return ORBIS_HTTP_ERROR_BEFORE_INIT;
    }
    Binding* binding = ResolveBinding(id);
    if (binding == nullptr) {
        return ORBIS_HTTP_ERROR_INVALID_ID;
    }
    binding->nonblock = isEnable != 0;
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceHttpWaitRequest(OrbisHttpEpollHandle eh, OrbisHttpNBEvent* nbev, int maxevents,
                                    int timeout) {
    std::unique_lock lock{g_state.mutex};
    if (!g_state.inited) {
        return ORBIS_HTTP_ERROR_BEFORE_INIT;
    }
    if (maxevents <= 0 || eh == nullptr || nbev == nullptr) {
        return ORBIS_HTTP_ERROR_INVALID_VALUE;
    }
    const int epoll_id = DecodeEpollHandle(eh);
    const auto it = g_state.epolls.find(epoll_id);
    if (it == g_state.epolls.end()) {
        return ORBIS_HTTP_ERROR_INVALID_ID;
    }
    EpollObj& epoll = *it->second;
    if (epoll.abort_requested) {
        return ORBIS_HTTP_ERROR_ABORTED;
    }
    const auto drain = [&]() {
        int count = 0;
        while (count < maxevents && !epoll.events.empty()) {
            nbev[count] = epoll.events.front();
            epoll.events.pop_front();
            ++count;
        }
        return count;
    };
    if (int count = drain(); count > 0) {
        return count;
    }
    if (timeout == 0 || epoll.destroyed) {
        return 0;
    }
    const auto predicate = [&]() {
        return !epoll.events.empty() || epoll.destroyed || epoll.abort_requested;
    };
    if (timeout < 0) {
        epoll.cv.wait(lock, predicate);
    } else {
        // timeout is in microseconds per the SCE API.
        epoll.cv.wait_for(lock, std::chrono::microseconds(timeout), predicate);
    }
    if (epoll.abort_requested) {
        return ORBIS_HTTP_ERROR_ABORTED;
    }
    return drain();
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("qgxDBjorUxs", "libSceHttp", 1, "libSceHttp", sceHttpCreateConnectionWithURL);
    LIB_FUNCTION("6381dWF+xsQ", "libSceHttp", 1, "libSceHttp", sceHttpCreateEpoll);
    LIB_FUNCTION("Aeu5wVKkF9w", "libSceHttp", 1, "libSceHttp", sceHttpCreateRequestWithURL);
    LIB_FUNCTION("0gYjPTR-6cY", "libSceHttp", 1, "libSceHttp", sceHttpCreateTemplate);
    LIB_FUNCTION("P6A3ytpsiYc", "libSceHttp", 1, "libSceHttp", sceHttpDeleteConnection);
    LIB_FUNCTION("qe7oZ+v4PWA", "libSceHttp", 1, "libSceHttp", sceHttpDeleteRequest);
    LIB_FUNCTION("4I8vEpuEhZ8", "libSceHttp", 1, "libSceHttp", sceHttpDeleteTemplate);
    LIB_FUNCTION("wYhXVfS2Et4", "libSceHttp", 1, "libSceHttp", sceHttpDestroyEpoll);
    LIB_FUNCTION("yuO2H2Uvnos", "libSceHttp", 1, "libSceHttp", sceHttpGetResponseContentLength);
    LIB_FUNCTION("0a2TBNfE3BU", "libSceHttp", 1, "libSceHttp", sceHttpGetStatusCode);
    LIB_FUNCTION("A9cVMUtEp4Y", "libSceHttp", 1, "libSceHttp", sceHttpInit);
    LIB_FUNCTION("P5pdoykPYTk", "libSceHttp", 1, "libSceHttp", sceHttpReadData);
    LIB_FUNCTION("1e2BNwI-XzE", "libSceHttp", 1, "libSceHttp", sceHttpSendRequest);
    LIB_FUNCTION("-xm7kZQNpHI", "libSceHttp", 1, "libSceHttp", sceHttpSetEpoll);
    LIB_FUNCTION("s2-NPIvz+iA", "libSceHttp", 1, "libSceHttp", sceHttpSetNonblock);
    LIB_FUNCTION("Ik-KpLTlf7Q", "libSceHttp", 1, "libSceHttp", sceHttpTerm);
    LIB_FUNCTION("59tL1AQBb8U", "libSceHttp", 1, "libSceHttp", sceHttpUnsetEpoll);
    LIB_FUNCTION("qISjDHrxONc", "libSceHttp", 1, "libSceHttp", sceHttpWaitRequest);
}

} // namespace Libraries::Http

