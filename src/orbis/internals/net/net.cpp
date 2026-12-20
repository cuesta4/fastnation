// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// libSceNet over host sockets. Adapted from shadPS4's libSceNet (net.cpp +
// net_resolver.cpp), whose guest-object layer (Core::Net) fastnation does not
// carry: guest ids map to host sockets here, pools/epoll/resolver keep
// shadPS4's validation, error codes and offline resolver behaviour. The P2P
// socket kinds degrade to plain TCP/UDP (no shadNet transport).

#ifdef _WIN32
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#include <Ws2tcpip.h>
#include <afunix.h>
#include <winsock2.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <cstddef>
#include <atomic>
#include <bit>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "orbis/core/emulator_settings.h"
#include "orbis/internals/error_codes.h"
#include "orbis/internals/libs.h"
#include "orbis/internals/net/net.h"
#include "orbis/internals/net/net_error.h"
#include "orbis/logging/log.h"

namespace Libraries::Net {
namespace {

#ifdef _WIN32
using HostSocket = SOCKET;
constexpr HostSocket InvalidHostSocket = INVALID_SOCKET;
int HostErrno() { return WSAGetLastError(); }
int CloseHost(HostSocket s) { return closesocket(s); }
#else
using HostSocket = int;
constexpr HostSocket InvalidHostSocket = -1;
int HostErrno() { return errno; }
int CloseHost(HostSocket s) { return ::close(s); }
#endif

thread_local s32 g_net_errno = 0;

s32 SetErrno(int orbis_errno) {
    g_net_errno = orbis_errno;
    return ORBIS_NET_ERROR_BASE | orbis_errno;
}

int ToOrbisErrno(int host_errno) {
#ifdef _WIN32
    switch (host_errno) {
    case WSAEACCES: return ORBIS_NET_EACCES;
    case WSAEADDRINUSE: return ORBIS_NET_EADDRINUSE;
    case WSAEADDRNOTAVAIL: return ORBIS_NET_EADDRNOTAVAIL;
    case WSAECONNABORTED: return ORBIS_NET_ECONNABORTED;
    case WSAECONNRESET: return ORBIS_NET_ECONNRESET;
    case WSAEINPROGRESS: return ORBIS_NET_EINPROGRESS;
    case WSAEISCONN: return ORBIS_NET_EISCONN;
    case WSAEINVAL: return ORBIS_NET_EINVAL;
    case WSAENETDOWN: return ORBIS_NET_ENETDOWN;
    case WSAENETUNREACH: return ORBIS_NET_ENETUNREACH;
    case WSAENOTCONN: return ORBIS_NET_ENOTCONN;
    case WSAETIMEDOUT: return ORBIS_NET_ETIMEDOUT;
    case WSAECONNREFUSED: return ORBIS_NET_ECONNREFUSED;
    case WSAEALREADY: return ORBIS_NET_EALREADY;
    case WSAEWOULDBLOCK: return ORBIS_NET_EAGAIN;
    case WSAEMSGSIZE: return ORBIS_NET_EMSGSIZE;
    case WSAEOPNOTSUPP: return ORBIS_NET_EOPNOTSUPP;
    case WSAEPROTONOSUPPORT: return ORBIS_NET_EPROTONOSUPPORT;
    case WSAEPROTOTYPE: return ORBIS_NET_EPROTOTYPE;
    case WSAENOTSOCK: return ORBIS_NET_ENOTSOCK;
    case WSAEBADF: return ORBIS_NET_EBADF;
    case WSAENOBUFS: return ORBIS_NET_ENOBUFS;
    case WSAEFAULT: return ORBIS_NET_EFAULT;
    case WSAEINTR: return ORBIS_NET_EINTR;
    default: return ORBIS_NET_EIO;
    }
#else
    return (host_errno >= 1 && host_errno <= 206) ? host_errno : ORBIS_NET_EIO;
#endif
}

s32 HostFail() { return SetErrno(ToOrbisErrno(HostErrno())); }

struct SocketObj {
    HostSocket host = InvalidHostSocket;
    s32 guest_type = 0; // as passed to sceNetSocket
    int host_type = 0;
    int host_family = AF_INET;
    std::string name;
    bool nonblocking = false;
    bool listening = false;
    bool connected = false;
    s32 policy = ORBIS_NET_SOCK_POLICY_NA;
    s32 priority = 0;
    s32 snd_buf = 0;
    s32 rcv_buf = 0;
    std::map<std::pair<s32, s32>, s32> stored_options;
};

struct EpollEntry {
    u32 events = 0;
    u64 data = 0;
};

struct EpollObj {
    std::map<OrbisNetId, EpollEntry> entries;
};

struct ResolverObj {
    std::string name;
    std::mutex mutex;
    bool running = false;
    bool destroyed = false;
    u64 lookup = 0;
    s32 status = 0;
    std::array<bool, 2> pending_abort{}; // 0=Ntoa, 1=Aton
};

enum class ObjKind { Socket, Epoll, Resolver };

std::mutex g_objects_mutex;
std::unordered_map<OrbisNetId, ObjKind> g_kinds;
std::unordered_map<OrbisNetId, SocketObj> g_sockets;
std::unordered_map<OrbisNetId, EpollObj> g_epolls;
std::unordered_map<OrbisNetId, std::shared_ptr<ResolverObj>> g_resolvers;
s32 g_next_id = 1;

std::optional<ObjKind> GetKind(OrbisNetId id) {
    std::scoped_lock lock{g_objects_mutex};
    const auto it = g_kinds.find(id);
    return it == g_kinds.end() ? std::nullopt : std::optional<ObjKind>{it->second};
}

bool IsEpoll(OrbisNetId id) { return GetKind(id) == ObjKind::Epoll; }

OrbisNetId AllocId(ObjKind kind) {
    std::scoped_lock lock{g_objects_mutex};
    const OrbisNetId id = g_next_id++;
    g_kinds[id] = kind;
    return id;
}

void ReleaseId(OrbisNetId id) {
    std::scoped_lock lock{g_objects_mutex};
    g_kinds.erase(id);
}

bool SetHostNonBlocking(HostSocket s, bool enable) {
#ifdef _WIN32
    u_long mode = enable ? 1 : 0;
    return ioctlsocket(s, FIONBIO, &mode) == 0;
#else
    const int flags = fcntl(s, F_GETFL, 0);
    if (flags < 0) return false;
    return fcntl(s, F_SETFL, enable ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK)) == 0;
#endif
}

// sockaddr conversion, mirroring shadPS4 net_translate.cpp (IPv4/IPv6/Unix;
// socket creation there only offers AF_INET and AF_UNIX).
int ToHostSockaddr(const OrbisNetSockaddr* addr, u32 addrlen, sockaddr_storage* out,
                   socklen_t* out_len) {
    if (addr == nullptr) {
        return ORBIS_NET_EFAULT;
    }
    if (addrlen < 2) {
        return ORBIS_NET_EINVAL;
    }
    *out = {};
    switch (addr->sa_family) {
    case ORBIS_NET_AF_INET: {
        if (addrlen < sizeof(OrbisNetSockaddrIn)) {
            return ORBIS_NET_EINVAL;
        }
        OrbisNetSockaddrIn in;
        std::memcpy(&in, addr, sizeof(in));
        auto* host = reinterpret_cast<sockaddr_in*>(out);
        host->sin_family = AF_INET;
        host->sin_port = in.sin_port;
        std::memcpy(&host->sin_addr, &in.sin_addr, sizeof(in.sin_addr));
        *out_len = sizeof(sockaddr_in);
        return 0;
    }
    case ORBIS_NET_AF_INET6: {
        if (addrlen < sizeof(OrbisNetSockaddrIn6)) {
            return ORBIS_NET_EINVAL;
        }
        OrbisNetSockaddrIn6 in6;
        std::memcpy(&in6, addr, sizeof(in6));
        auto* host = reinterpret_cast<sockaddr_in6*>(out);
        host->sin6_family = AF_INET6;
        host->sin6_port = in6.sin6_port;
        host->sin6_flowinfo = in6.sin6_flowinfo;
        std::memcpy(&host->sin6_addr, in6.sin6_addr, sizeof(in6.sin6_addr));
        host->sin6_scope_id = in6.sin6_scope_id;
        *out_len = sizeof(sockaddr_in6);
        return 0;
    }
    case ORBIS_NET_AF_UNIX: {
        const u32 size = std::min<u32>(addrlen, sizeof(OrbisNetSockaddrUn));
        const char* path = reinterpret_cast<const char*>(addr) + 2;
        const size_t path_len = strnlen(path, size - 2);
        auto* host = reinterpret_cast<sockaddr_un*>(out);
        if (path_len >= sizeof(host->sun_path)) {
            return ORBIS_NET_ENAMETOOLONG;
        }
        host->sun_family = AF_UNIX;
        std::memcpy(host->sun_path, path, path_len);
        host->sun_path[path_len] = '\0';
        *out_len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + path_len + 1);
        return 0;
    }
    default:
        return ORBIS_NET_EAFNOSUPPORT;
    }
}

void ToOrbisSockaddr(const sockaddr* addr, socklen_t len, OrbisNetSockaddr* out, u32* addrlen) {
    const auto copy_out = [&](const void* full, u32 full_len) {
        if (out != nullptr) {
            std::memcpy(out, full, std::min(*addrlen, full_len));
        }
        *addrlen = full_len;
    };
    if (addr->sa_family == AF_INET && len >= static_cast<socklen_t>(sizeof(sockaddr_in))) {
        const auto* host = reinterpret_cast<const sockaddr_in*>(addr);
        OrbisNetSockaddrIn in{};
        in.sin_len = sizeof(in);
        in.sin_family = ORBIS_NET_AF_INET;
        in.sin_port = host->sin_port;
        std::memcpy(&in.sin_addr, &host->sin_addr, sizeof(in.sin_addr));
        copy_out(&in, sizeof(in));
    } else if (addr->sa_family == AF_INET6 &&
               len >= static_cast<socklen_t>(sizeof(sockaddr_in6))) {
        const auto* host = reinterpret_cast<const sockaddr_in6*>(addr);
        OrbisNetSockaddrIn6 in6{};
        in6.sin6_len = sizeof(in6);
        in6.sin6_family = ORBIS_NET_AF_INET6;
        in6.sin6_port = host->sin6_port;
        in6.sin6_flowinfo = host->sin6_flowinfo;
        std::memcpy(in6.sin6_addr, &host->sin6_addr, sizeof(in6.sin6_addr));
        in6.sin6_scope_id = host->sin6_scope_id;
        copy_out(&in6, sizeof(in6));
    } else if (addr->sa_family == AF_UNIX) {
        const auto* host = reinterpret_cast<const sockaddr_un*>(addr);
        OrbisNetSockaddrUn un{};
        un.sun_len = sizeof(un);
        un.sun_family = ORBIS_NET_AF_UNIX;
        const auto offset = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path));
        if (len > offset) {
            const size_t max = std::min<size_t>(len - offset, sizeof(un.sun_path) - 1);
            std::memcpy(un.sun_path, host->sun_path, strnlen(host->sun_path, max));
        }
        copy_out(&un, sizeof(un));
    } else {
        *addrlen = 0;
    }
}

bool IsReservedPort(u16 port) { return port != 0 && port < 1024; }

s32 DefaultBuffer(int host_type) { return host_type == SOCK_STREAM ? 32768 : 9216; }

template <typename T>
constexpr T ToBigEndian(T value) {
    if constexpr (std::endian::native == std::endian::little) {
        return std::byteswap(value);
    } else {
        return value;
    }
}

} // namespace

// Memory pools (shadPS4 net.cpp: ids from 3000, 31 slots, resolvers hold a use).
namespace {
constexpr s32 FirstPoolId = 3000;
constexpr size_t MaxPools = 31;
constexpr s32 MinPoolSize = 4 * 1024;
struct Pool {
    bool in_use = false;
    s32 size = 0;
    s32 users = 0;
};
std::mutex g_pools_mutex;
std::array<Pool, MaxPools> g_pools{};
std::unordered_map<OrbisNetId, s32> g_resolver_pools;

Pool* FindPool(s32 memid) {
    const auto index = static_cast<size_t>(memid - FirstPoolId);
    if (memid < FirstPoolId || index >= g_pools.size() || !g_pools[index].in_use) {
        return nullptr;
    }
    return &g_pools[index];
}

void ReleaseResolverPool(OrbisNetId rid) {
    std::scoped_lock lock{g_pools_mutex};
    if (const auto it = g_resolver_pools.find(rid); it != g_resolver_pools.end()) {
        if (Pool* pool = FindPool(it->second)) {
            --pool->users;
        }
        g_resolver_pools.erase(it);
    }
}
} // namespace

namespace {

std::optional<HostSocket> FindHost(OrbisNetId id) {
    std::scoped_lock lock{g_objects_mutex};
    const auto it = g_sockets.find(id);
    return it == g_sockets.end() ? std::nullopt : std::optional<HostSocket>{it->second.host};
}

int HostFlags(s32 flags) {
    int host = 0;
    if (flags & ORBIS_NET_MSG_PEEK) host |= MSG_PEEK;
    if (flags & ORBIS_NET_MSG_WAITALL) host |= MSG_WAITALL;
#ifdef MSG_DONTWAIT
    if (flags & ORBIS_NET_MSG_DONTWAIT) host |= MSG_DONTWAIT;
#endif
    return host;
}

void EnsureHostInit() {
#ifdef _WIN32
    static const bool ready = [] {
        WSADATA wsa{};
        return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    }();
    (void)ready;
#endif
}

} // namespace

s32 PS4_SYSV_ABI sceNetInit() {
    LOG_INFO(Lib_Net, "called");
    EnsureHostInit();
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNetTerm() {
    LOG_INFO(Lib_Net, "called");
    return ORBIS_OK;
}

s32* PS4_SYSV_ABI sceNetErrnoLoc() {
    return &g_net_errno;
}

s32 PS4_SYSV_ABI sceNetBandwidthControlSetPolicy() {
    LOG_ERROR(Lib_Net, "(STUBBED) called");
    return ORBIS_OK;
}

u16 PS4_SYSV_ABI sceNetHtons(u16 host16) {
    return ToBigEndian(host16);
}

u16 PS4_SYSV_ABI sceNetNtohs(u16 net16) {
    return ToBigEndian(net16);
}

const char* PS4_SYSV_ABI sceNetInetNtop(s32 af, const void* src, char* dst, u32 size) {
    if (src == nullptr || dst == nullptr) {
        g_net_errno = ORBIS_NET_EFAULT;
        return nullptr;
    }
    int family = 0;
    if (af == ORBIS_NET_AF_INET) {
        family = AF_INET;
    } else if (af == ORBIS_NET_AF_INET6) {
        family = AF_INET6;
    } else {
        g_net_errno = ORBIS_NET_EAFNOSUPPORT;
        return nullptr;
    }
    if (inet_ntop(family, const_cast<void*>(src), dst, size) == nullptr) {
        g_net_errno = ORBIS_NET_ENOSPC;
        return nullptr;
    }
    return dst;
}

s32 PS4_SYSV_ABI sceNetInetPton(s32 af, const char* src, void* dst) {
    if (src == nullptr || dst == nullptr) {
        return SetErrno(ORBIS_NET_EFAULT);
    }
    int family = 0;
    if (af == ORBIS_NET_AF_INET) {
        family = AF_INET;
    } else if (af == ORBIS_NET_AF_INET6) {
        family = AF_INET6;
    } else {
        return SetErrno(ORBIS_NET_EAFNOSUPPORT);
    }
    return inet_pton(family, src, dst);
}

s32 PS4_SYSV_ABI sceNetPoolCreate(const char* name, s32 size, s32 flags) {
    if (name != nullptr &&
        strnlen(name, ORBIS_NET_DEBUG_NAME_LEN_MAX + 1) > ORBIS_NET_DEBUG_NAME_LEN_MAX) {
        return ORBIS_NET_ERROR_ENAMETOOLONG;
    }
    if (flags != 0 || size < MinPoolSize) {
        return ORBIS_NET_ERROR_EINVAL;
    }
    std::scoped_lock lock{g_pools_mutex};
    for (size_t i = 0; i < g_pools.size(); ++i) {
        if (!g_pools[i].in_use) {
            g_pools[i] = {true, size, 0};
            return FirstPoolId + static_cast<s32>(i);
        }
    }
    return ORBIS_NET_ERROR_ENFILE;
}

s32 PS4_SYSV_ABI sceNetPoolDestroy(s32 pool_id) {
    std::scoped_lock lock{g_pools_mutex};
    Pool* pool = FindPool(pool_id);
    if (pool == nullptr) {
        return ORBIS_NET_ERROR_EBADF;
    }
    if (pool->users > 0) {
        return ORBIS_NET_ERROR_ENOTEMPTY;
    }
    *pool = {};
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNetShowIfconfig() {
    LOG_ERROR(Lib_Net, "(STUBBED) called");
    return ORBIS_OK;
}

OrbisNetId PS4_SYSV_ABI sceNetSocket(const char* name, s32 family, s32 type, s32 protocol) {
    EnsureHostInit();
    int host_family = 0;
    int host_type = 0;
    bool p2p = false;
    if (family == ORBIS_NET_AF_UNIX) {
        if (type != ORBIS_NET_SOCK_STREAM && type != ORBIS_NET_SOCK_DGRAM) {
            return SetErrno(ORBIS_NET_EPROTONOSUPPORT);
        }
        host_family = AF_UNIX;
        host_type = type == ORBIS_NET_SOCK_STREAM ? SOCK_STREAM : SOCK_DGRAM;
    } else if (family == ORBIS_NET_AF_INET) {
        host_family = AF_INET;
        switch (type) {
        case ORBIS_NET_SOCK_STREAM: host_type = SOCK_STREAM; break;
        case ORBIS_NET_SOCK_DGRAM: host_type = SOCK_DGRAM; break;
        case ORBIS_NET_SOCK_RAW: host_type = SOCK_RAW; break;
        case ORBIS_NET_SOCK_DGRAM_P2P: host_type = SOCK_DGRAM; p2p = true; break;
        case ORBIS_NET_SOCK_STREAM_P2P: host_type = SOCK_STREAM; p2p = true; break;
        default: return SetErrno(ORBIS_NET_EPROTONOSUPPORT);
        }
        if (type != ORBIS_NET_SOCK_RAW && protocol != 0 && !p2p) {
            const s32 natural = host_type == SOCK_STREAM ? ORBIS_NET_IPPROTO_TCP
                                                          : ORBIS_NET_IPPROTO_UDP;
            if (protocol != natural) {
                return SetErrno(ORBIS_NET_EPROTOTYPE);
            }
        }
    } else {
        return SetErrno(ORBIS_NET_EPROTONOSUPPORT);
    }
    if (name != nullptr &&
        strnlen(name, ORBIS_NET_DEBUG_NAME_LEN_MAX + 1) > ORBIS_NET_DEBUG_NAME_LEN_MAX) {
        return SetErrno(ORBIS_NET_ENAMETOOLONG);
    }
    const int host_protocol = p2p ? 0 : protocol;
    const HostSocket host = socket(host_family, host_type, host_protocol);
    if (host == InvalidHostSocket) {
        return HostFail();
    }
    SocketObj obj;
    obj.host = host;
    obj.guest_type = type;
    obj.host_type = host_type;
    obj.host_family = host_family;
    obj.name = name != nullptr ? name : "";
    const OrbisNetId id = AllocId(ObjKind::Socket);
    LOG_INFO(Lib_Net, "socket '{}' family {} type {} protocol {} -> {}", obj.name, family, type,
             protocol, id);
    {
        std::scoped_lock lock{g_objects_mutex};
        g_sockets[id] = std::move(obj);
    }
    return id;
}

s32 PS4_SYSV_ABI sceNetSocketClose(OrbisNetId s) {
    HostSocket host = InvalidHostSocket;
    {
        std::scoped_lock lock{g_objects_mutex};
        const auto it = g_sockets.find(s);
        if (it == g_sockets.end()) {
            return SetErrno(ORBIS_NET_EBADF);
        }
        host = it->second.host;
        g_sockets.erase(it);
        for (auto& [eid, epoll] : g_epolls) {
            epoll.entries.erase(s);
        }
    }
    ReleaseId(s);
    if (CloseHost(host) != 0) {
        return HostFail();
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNetBind(OrbisNetId s, const OrbisNetSockaddr* addr, u32 addrlen) {
    const auto host = FindHost(s);
    if (!host) {
        return SetErrno(ORBIS_NET_EBADF);
    }
    sockaddr_storage storage{};
    socklen_t len = 0;
    if (const int e = ToHostSockaddr(addr, addrlen, &storage, &len); e != 0) {
        return SetErrno(e);
    }
    u16 port = 0;
    if (storage.ss_family == AF_INET) {
        port = ntohs(reinterpret_cast<const sockaddr_in*>(&storage)->sin_port);
    } else if (storage.ss_family == AF_INET6) {
        port = ntohs(reinterpret_cast<const sockaddr_in6*>(&storage)->sin6_port);
    }
    if (IsReservedPort(port)) {
        return SetErrno(ORBIS_NET_EACCES);
    }
    if (bind(*host, reinterpret_cast<const sockaddr*>(&storage), len) != 0) {
        return HostFail();
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNetListen(OrbisNetId s, s32 backlog) {
    const auto host = FindHost(s);
    if (!host) {
        return SetErrno(ORBIS_NET_EBADF);
    }
    if (listen(*host, backlog) != 0) {
        return HostFail();
    }
    std::scoped_lock lock{g_objects_mutex};
    if (const auto it = g_sockets.find(s); it != g_sockets.end()) {
        it->second.listening = true;
    }
    return ORBIS_OK;
}

OrbisNetId PS4_SYSV_ABI sceNetAccept(OrbisNetId s, OrbisNetSockaddr* addr, u32* paddrlen) {
    if (addr != nullptr && paddrlen == nullptr) {
        return SetErrno(ORBIS_NET_EFAULT);
    }
    const auto host = FindHost(s);
    if (!host) {
        return SetErrno(ORBIS_NET_EBADF);
    }
    sockaddr_storage storage{};
    socklen_t len = sizeof(storage);
    const HostSocket accepted =
        accept(*host, addr != nullptr ? reinterpret_cast<sockaddr*>(&storage) : nullptr,
               addr != nullptr ? &len : nullptr);
    if (accepted == InvalidHostSocket) {
        return HostFail();
    }
    SocketObj obj;
    obj.host = accepted;
    {
        std::scoped_lock lock{g_objects_mutex};
        const auto it = g_sockets.find(s);
        if (it != g_sockets.end()) {
            obj.guest_type = it->second.guest_type;
            obj.host_type = it->second.host_type;
            obj.host_family = it->second.host_family;
            obj.nonblocking = it->second.nonblocking;
        }
    }
    if (obj.nonblocking) {
        SetHostNonBlocking(accepted, true);
    }
    if (addr != nullptr) {
        ToOrbisSockaddr(reinterpret_cast<const sockaddr*>(&storage), len, addr, paddrlen);
    }
    const OrbisNetId id = AllocId(ObjKind::Socket);
    {
        std::scoped_lock lock{g_objects_mutex};
        g_sockets[id] = std::move(obj);
    }
    return id;
}

s32 PS4_SYSV_ABI sceNetConnect(OrbisNetId s, const OrbisNetSockaddr* addr, u32 addrlen) {
    const auto host = FindHost(s);
    if (!host) {
        return SetErrno(ORBIS_NET_EBADF);
    }
    sockaddr_storage storage{};
    socklen_t len = 0;
    if (const int e = ToHostSockaddr(addr, addrlen, &storage, &len); e != 0) {
        return SetErrno(e);
    }
    {
        std::scoped_lock lock{g_objects_mutex};
        const auto it = g_sockets.find(s);
        if (it != g_sockets.end() && it->second.host_type == SOCK_STREAM &&
            storage.ss_family == AF_INET &&
            reinterpret_cast<const sockaddr_in*>(&storage)->sin_addr.s_addr ==
                ORBIS_NET_INADDR_BROADCAST) {
            return SetErrno(ORBIS_NET_EACCES);
        }
        if (it != g_sockets.end() && it->second.listening) {
            return SetErrno(ORBIS_NET_EINVAL);
        }
    }
    if (connect(*host, reinterpret_cast<const sockaddr*>(&storage), len) != 0) {
        return HostFail();
    }
    {
        std::scoped_lock lock{g_objects_mutex};
        if (const auto it = g_sockets.find(s); it != g_sockets.end()) {
            it->second.connected = true;
        }
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNetSend(OrbisNetId s, const void* buf, u64 len, s32 flags) {
    if (buf == nullptr && len != 0) {
        return SetErrno(ORBIS_NET_EFAULT);
    }
    const auto host = FindHost(s);
    if (!host) {
        return SetErrno(ORBIS_NET_EBADF);
    }
    const u32 chunk = static_cast<u32>(std::min<u64>(len, INT32_MAX));
    const int sent = send(*host, static_cast<const char*>(buf), static_cast<int>(chunk),
                          HostFlags(flags));
    if (sent < 0) {
        return HostFail();
    }
    return sent;
}

s32 PS4_SYSV_ABI sceNetRecv(OrbisNetId s, void* buf, u64 len, s32 flags) {
    if (buf == nullptr && len != 0) {
        return SetErrno(ORBIS_NET_EFAULT);
    }
    const auto host = FindHost(s);
    if (!host) {
        return SetErrno(ORBIS_NET_EBADF);
    }
    const u32 chunk = static_cast<u32>(std::min<u64>(len, INT32_MAX));
    const int got = recv(*host, static_cast<char*>(buf), static_cast<int>(chunk), HostFlags(flags));
    if (got < 0) {
        return HostFail();
    }
    return got;
}

s32 PS4_SYSV_ABI sceNetSetsockopt(OrbisNetId s, s32 level, s32 optname, const void* optval,
                                  u32 optlen) {
    if (optval == nullptr && optlen != 0) {
        return SetErrno(ORBIS_NET_EFAULT);
    }
    const auto host = FindHost(s);
    if (!host) {
        return SetErrno(ORBIS_NET_EBADF);
    }
    s32 value = 0;
    bool has_int = false;
    if (optval != nullptr && optlen >= sizeof(s32)) {
        std::memcpy(&value, optval, sizeof(value));
        has_int = true;
    }
    const auto store = [&](s32 v) {
        std::scoped_lock lock{g_objects_mutex};
        if (const auto it = g_sockets.find(s); it != g_sockets.end()) {
            it->second.stored_options[{level, optname}] = v;
        }
        return ORBIS_OK;
    };
    const auto host_set_int = [&](int host_level, int host_name) {
        int v = value;
        if (setsockopt(*host, host_level, host_name, reinterpret_cast<const char*>(&v),
                       sizeof(v)) != 0) {
            return HostFail();
        }
        return ORBIS_OK;
    };
    if (level == ORBIS_NET_SOL_SOCKET) {
        switch (optname) {
        case ORBIS_NET_SO_NBIO: {
            if (!has_int) return SetErrno(ORBIS_NET_EINVAL);
            if (!SetHostNonBlocking(*host, value != 0)) return HostFail();
            std::scoped_lock lock{g_objects_mutex};
            if (const auto it = g_sockets.find(s); it != g_sockets.end()) {
                it->second.nonblocking = value != 0;
            }
            return ORBIS_OK;
        }
        case ORBIS_NET_SO_SNDBUF:
        case ORBIS_NET_SO_RCVBUF: {
            if (!has_int || value <= 0) return SetErrno(ORBIS_NET_EINVAL);
            value = std::min(value, 512 * 1024);
            {
                std::scoped_lock lock{g_objects_mutex};
                if (const auto it = g_sockets.find(s); it != g_sockets.end()) {
                    (optname == ORBIS_NET_SO_SNDBUF ? it->second.snd_buf : it->second.rcv_buf) =
                        value;
                }
            }
            return host_set_int(SOL_SOCKET, optname == ORBIS_NET_SO_SNDBUF ? SO_SNDBUF : SO_RCVBUF);
        }
        case ORBIS_NET_SO_REUSEADDR:
            if (!has_int) return SetErrno(ORBIS_NET_EINVAL);
            return host_set_int(SOL_SOCKET, SO_REUSEADDR);
        case ORBIS_NET_SO_BROADCAST:
            if (!has_int) return SetErrno(ORBIS_NET_EINVAL);
            return host_set_int(SOL_SOCKET, SO_BROADCAST);
        case ORBIS_NET_SO_KEEPALIVE:
            if (!has_int) return SetErrno(ORBIS_NET_EINVAL);
            return host_set_int(SOL_SOCKET, SO_KEEPALIVE);
        case ORBIS_NET_SO_LINGER: {
            if (optlen < sizeof(OrbisNetLinger)) return SetErrno(ORBIS_NET_EINVAL);
            OrbisNetLinger guest{};
            std::memcpy(&guest, optval, sizeof(guest));
            linger host_linger{};
            host_linger.l_onoff = static_cast<decltype(host_linger.l_onoff)>(guest.l_onoff);
            host_linger.l_linger = static_cast<decltype(host_linger.l_linger)>(guest.l_linger);
            if (setsockopt(*host, SOL_SOCKET, SO_LINGER,
                           reinterpret_cast<const char*>(&host_linger), sizeof(host_linger)) != 0) {
                return HostFail();
            }
            return ORBIS_OK;
        }
        case ORBIS_NET_SO_POLICY: {
            if (!has_int || (value != ORBIS_NET_SOCK_POLICY_NA &&
                             (value < ORBIS_NET_SOCK_POLICY_NUM_MIN ||
                              value > ORBIS_NET_SOCK_POLICY_NUM_MAX))) {
                return SetErrno(ORBIS_NET_EINVAL);
            }
            std::scoped_lock lock{g_objects_mutex};
            if (const auto it = g_sockets.find(s); it != g_sockets.end()) {
                it->second.policy = value;
            }
            return ORBIS_OK;
        }
        case ORBIS_NET_SO_PRIORITY: {
            if (!has_int || value < ORBIS_NET_SOCK_PRIORITY_NUM_USER_MIN ||
                value > ORBIS_NET_SOCK_PRIORITY_NUM_USER_MAX) {
                return SetErrno(ORBIS_NET_EINVAL);
            }
            std::scoped_lock lock{g_objects_mutex};
            if (const auto it = g_sockets.find(s); it != g_sockets.end()) {
                it->second.priority = value;
            }
            return ORBIS_OK;
        }
        case ORBIS_NET_SO_NAME: {
            const auto* text = static_cast<const char*>(optval);
            const size_t length = text ? strnlen(text, optlen) : 0;
            if (length > static_cast<size_t>(ORBIS_NET_DEBUG_NAME_LEN_MAX)) {
                return SetErrno(ORBIS_NET_ENAMETOOLONG);
            }
            std::scoped_lock lock{g_objects_mutex};
            if (const auto it = g_sockets.find(s); it != g_sockets.end()) {
                it->second.name.assign(text, length);
            }
            return ORBIS_OK;
        }
        case ORBIS_NET_SO_RCVTIMEO:
        case ORBIS_NET_SO_SNDTIMEO:
        case ORBIS_NET_SO_CONNECTTIMEO:
        case ORBIS_NET_SO_ACCEPTTIMEO:
        case ORBIS_NET_SO_REUSEPORT:
        case ORBIS_NET_SO_ONESBCAST:
            if (!has_int) return SetErrno(ORBIS_NET_EINVAL);
            return store(value);
        default:
            break;
        }
    }
    if (level == ORBIS_NET_IPPROTO_TCP && optname == ORBIS_NET_TCP_NODELAY) {
        if (!has_int) return SetErrno(ORBIS_NET_EINVAL);
        return host_set_int(IPPROTO_TCP, TCP_NODELAY);
    }
    if (level == ORBIS_NET_IPPROTO_IP &&
        (optname == ORBIS_NET_IP_TTL || optname == ORBIS_NET_IP_TOS ||
         optname == ORBIS_NET_IP_MULTICAST_TTL || optname == ORBIS_NET_IP_MULTICAST_LOOP)) {
        if (!has_int) return SetErrno(ORBIS_NET_EINVAL);
        return host_set_int(IPPROTO_IP, optname);
    }
    // Remaining known options are accepted and stored, as in shadPS4's
    // stored-option rules; unknown ones are ENOPROTOOPT.
    switch (optname) {
    case ORBIS_NET_SO_ERROR:
    case ORBIS_NET_SO_TYPE:
        return SetErrno(ORBIS_NET_ENOPROTOOPT);
    default:
        break;
    }
    if (level == ORBIS_NET_IPPROTO_IP || level == ORBIS_NET_IPPROTO_TCP ||
        level == ORBIS_NET_IPPROTO_UDP || level == ORBIS_NET_SOL_SOCKET) {
        if (!has_int) return SetErrno(ORBIS_NET_EINVAL);
        return store(value);
    }
    return SetErrno(ORBIS_NET_ENOPROTOOPT);
}

namespace {

bool FillSockInfo(OrbisNetId id, HostSocket host, const SocketObj& obj, OrbisNetSockInfo* out) {
    OrbisNetSockInfo record{};
    std::memcpy(record.name, obj.name.data(),
                std::min<size_t>(sizeof(record.name) - 1, obj.name.size()));
    record.s = id;
    record.socket_type = static_cast<s8>(obj.guest_type);
    record.policy = static_cast<s8>(obj.policy);
    record.priority = static_cast<s8>(obj.priority);
    record.flags = ORBIS_NET_SOCKINFO_F_SELF | (obj.nonblocking ? ORBIS_NET_SOCKINFO_F_NONBLOCK : 0);
    record.send_buffer_size = obj.snd_buf != 0 ? obj.snd_buf : DefaultBuffer(obj.host_type);
    record.recv_buffer_size = obj.rcv_buf != 0 ? obj.rcv_buf : DefaultBuffer(obj.host_type);
    record.state = obj.listening ? ORBIS_NET_SOCKINFO_STATE_LISTEN
                                 : ORBIS_NET_SOCKINFO_STATE_OPENED;
    sockaddr_storage storage{};
    socklen_t len = sizeof(storage);
    if (getsockname(host, reinterpret_cast<sockaddr*>(&storage), &len) == 0 &&
        storage.ss_family == AF_INET) {
        const auto* in = reinterpret_cast<const sockaddr_in*>(&storage);
        record.local_adr.inaddr_addr = in->sin_addr.s_addr;
        record.local_port = in->sin_port;
    }
    len = sizeof(storage);
    if (getpeername(host, reinterpret_cast<sockaddr*>(&storage), &len) == 0 &&
        storage.ss_family == AF_INET) {
        const auto* in = reinterpret_cast<const sockaddr_in*>(&storage);
        record.remote_adr.inaddr_addr = in->sin_addr.s_addr;
        record.remote_port = in->sin_port;
        record.state = ORBIS_NET_SOCKINFO_STATE_ESTABLISHED;
    }
    std::memcpy(out, &record, sizeof(record));
    return true;
}

} // namespace

s32 PS4_SYSV_ABI sceNetGetSockInfo(OrbisNetId s, OrbisNetSockInfo* info, s32 n, s32 flags) {
    (void)flags;
    if (info == nullptr) {
        if (s >= 0) {
            return SetErrno(ORBIS_NET_EINVAL);
        }
        std::scoped_lock lock{g_objects_mutex};
        return static_cast<s32>(g_sockets.size());
    }
    if (n <= 0) {
        return SetErrno(ORBIS_NET_EINVAL);
    }
    if (s >= 0) {
        std::scoped_lock lock{g_objects_mutex};
        const auto it = g_sockets.find(s);
        if (it == g_sockets.end()) {
            return SetErrno(ORBIS_NET_EBADF);
        }
        FillSockInfo(s, it->second.host, it->second, info);
        return 1;
    }
    s32 written = 0;
    std::scoped_lock lock{g_objects_mutex};
    for (const auto& [id, obj] : g_sockets) {
        if (written == n) break;
        FillSockInfo(id, obj.host, obj, &info[written]);
        ++written;
    }
    return written;
}

OrbisNetId PS4_SYSV_ABI sceNetEpollCreate(const char* name, s32 flags) {
    if (flags != 0) {
        return SetErrno(ORBIS_NET_EINVAL);
    }
    if (name != nullptr &&
        strnlen(name, ORBIS_NET_DEBUG_NAME_LEN_MAX + 1) > ORBIS_NET_DEBUG_NAME_LEN_MAX) {
        return SetErrno(ORBIS_NET_ENAMETOOLONG);
    }
    const OrbisNetId id = AllocId(ObjKind::Epoll);
    {
        std::scoped_lock lock{g_objects_mutex};
        g_epolls[id] = {};
    }
    return id;
}

s32 PS4_SYSV_ABI sceNetEpollDestroy(OrbisNetId eid) {
    if (const auto kind = GetKind(eid); kind && *kind != ObjKind::Epoll) {
        return SetErrno(ORBIS_NET_EPERM);
    }
    {
        std::scoped_lock lock{g_objects_mutex};
        if (g_epolls.erase(eid) == 0) {
            return SetErrno(ORBIS_NET_EBADF);
        }
    }
    ReleaseId(eid);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNetEpollControl(OrbisNetId eid, s32 op, OrbisNetId id,
                                    OrbisNetEpollEvent* event) {
    u32 guest_op;
    switch (op) {
    case ORBIS_NET_EPOLL_CTL_ADD: guest_op = 1; break;
    case ORBIS_NET_EPOLL_CTL_MOD: guest_op = 2; break;
    case ORBIS_NET_EPOLL_CTL_DEL: guest_op = 3; break;
    default: return SetErrno(ORBIS_NET_EINVAL);
    }
    const bool is_del = guest_op == ORBIS_NET_EPOLL_CTL_DEL;
    if (is_del != (event == nullptr)) {
        return SetErrno(ORBIS_NET_EINVAL);
    }
    const auto kind = GetKind(id);
    if (!IsEpoll(eid) || !kind) {
        return SetErrno(ORBIS_NET_EBADF);
    }
    if (*kind == ObjKind::Epoll) {
        return SetErrno(ORBIS_NET_EPERM);
    }
    if (event != nullptr && event->events == 0) {
        return SetErrno(ORBIS_NET_EINVAL);
    }
    std::scoped_lock lock{g_objects_mutex};
    auto& epoll = g_epolls[eid];
    if (is_del) {
        if (epoll.entries.erase(id) == 0) {
            return SetErrno(ORBIS_NET_EBADF);
        }
        return ORBIS_OK;
    }
    // shadPS4 treats MOD of an unregistered id as ADD.
    epoll.entries[id] = EpollEntry{event->events, event->data.data_u64};
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNetEpollWait(OrbisNetId eid, OrbisNetEpollEvent* events, s32 maxevents,
                                 s32 timeout_us) {
    if (!IsEpoll(eid)) {
        return SetErrno(ORBIS_NET_EBADF);
    }
    if (events == nullptr || maxevents <= 0) {
        return SetErrno(ORBIS_NET_EINVAL);
    }
    struct Watched {
        OrbisNetId id;
        HostSocket host;
        EpollEntry entry;
    };
    std::vector<Watched> watched;
    {
        std::scoped_lock lock{g_objects_mutex};
        const auto eit = g_epolls.find(eid);
        if (eit == g_epolls.end()) {
            return SetErrno(ORBIS_NET_EBADF);
        }
        for (const auto& [id, entry] : eit->second.entries) {
            const auto sit = g_sockets.find(id);
            if (sit != g_sockets.end()) {
                watched.push_back({id, sit->second.host, entry});
            }
        }
    }
    if (watched.empty()) {
        return 0;
    }
    std::vector<pollfd> fds;
    fds.reserve(watched.size());
    for (const auto& w : watched) {
        pollfd pfd{};
        pfd.fd = w.host;
        if (w.entry.events & ORBIS_NET_EPOLLIN) pfd.events |= POLLIN;
        if (w.entry.events & ORBIS_NET_EPOLLOUT) pfd.events |= POLLOUT;
        fds.push_back(pfd);
    }
    const int timeout_ms = timeout_us < 0 ? -1 : timeout_us / 1000;
#ifdef _WIN32
    const int ready = WSAPoll(fds.data(), static_cast<ULONG>(fds.size()), timeout_ms);
#else
    const int ready = poll(fds.data(), fds.size(), timeout_ms);
#endif
    if (ready < 0) {
        return HostFail();
    }
    if (ready == 0) {
        return 0;
    }
    s32 count = 0;
    for (size_t i = 0; i < fds.size() && count < maxevents; ++i) {
        const short re = fds[i].revents;
        if (re == 0) continue;
        u32 ev = 0;
        if (re & (POLLIN | POLLHUP | POLLERR)) ev |= ORBIS_NET_EPOLLIN;
        if (re & POLLOUT) ev |= ORBIS_NET_EPOLLOUT;
        if (re & POLLERR) ev |= ORBIS_NET_EPOLLERR;
        if (re & POLLHUP) ev |= ORBIS_NET_EPOLLHUP;
        if (ev == 0) ev = ORBIS_NET_EPOLLIN;
        events[count] = {};
        events[count].events = ev;
        events[count].ident = static_cast<u64>(watched[i].id);
        events[count].data.data_u64 = watched[i].entry.data;
        ++count;
    }
    return count;
}

namespace {

s32 ResolverReturnCode(s32 code) {
    if (code < 0) {
        g_net_errno = static_cast<s32>(static_cast<u32>(code) & 0xff);
    }
    return code;
}

std::shared_ptr<ResolverObj> FindResolver(OrbisNetId id) {
    std::scoped_lock lock{g_objects_mutex};
    const auto it = g_resolvers.find(id);
    return it == g_resolvers.end() ? nullptr : it->second;
}

// IPv4 only, at most 10 records; mirrors shadPS4 net_resolver.cpp Lookup().
s32 LookupHostname(const std::string& input, bool allow_literal, std::vector<u32>* addrs) {
    std::string hostname = input;
    if (!hostname.empty() && hostname.back() == '.') {
        hostname.pop_back();
    }
    if (hostname.compare(0, 9, "localhost") == 0) {
        addrs->push_back(htonl(INADDR_LOOPBACK));
        return 0;
    }
    if (allow_literal) {
        in_addr literal{};
        if (inet_pton(AF_INET, hostname.c_str(), &literal) == 1) {
            addrs->push_back(literal.s_addr);
            return 0;
        }
    }
    if (!EmulatorSettings.IsConnectedToNetwork()) {
        return ORBIS_NET_ERROR_RESOLVER_ENODNS;
    }
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* result = nullptr;
    const int gai = getaddrinfo(hostname.c_str(), nullptr, &hints, &result);
    if (gai != 0) {
        switch (gai) {
        case EAI_NONAME:
#if defined(EAI_NODATA) && EAI_NODATA != EAI_NONAME
        case EAI_NODATA:
#endif
            return ORBIS_NET_ERROR_RESOLVER_ENOHOST;
        case EAI_AGAIN:
            return ORBIS_NET_ERROR_RESOLVER_ETIMEDOUT;
        case EAI_FAIL:
            return ORBIS_NET_ERROR_RESOLVER_ESERVERFAILURE;
        default:
            return ORBIS_NET_ERROR_RESOLVER_EINTERNAL;
        }
    }
    for (const addrinfo* ai = result; ai != nullptr && addrs->size() < 10; ai = ai->ai_next) {
        if (ai->ai_family != AF_INET || ai->ai_addr == nullptr) continue;
        const u32 addr = reinterpret_cast<const sockaddr_in*>(ai->ai_addr)->sin_addr.s_addr;
        if (std::find(addrs->begin(), addrs->end(), addr) == addrs->end()) {
            addrs->push_back(addr);
        }
    }
    freeaddrinfo(result);
    return addrs->empty() ? ORBIS_NET_ERROR_RESOLVER_ENORECORD : 0;
}

template <typename Work, typename Deliver>
s32 RunLookup(OrbisNetId id, size_t kind, bool async, Work work, Deliver deliver) {
    const auto resolver = FindResolver(id);
    if (!resolver) {
        return ORBIS_NET_ERROR_EBADF;
    }
    u64 lookup = 0;
    {
        std::scoped_lock lock{resolver->mutex};
        if (resolver->running) {
            return ORBIS_NET_ERROR_RESOLVER_EBUSY;
        }
        if (std::exchange(resolver->pending_abort[kind], false)) {
            resolver->status = ORBIS_NET_ERROR_EINTR;
            return ORBIS_NET_ERROR_EINTR;
        }
        if (async) {
            resolver->running = true;
            resolver->status = 0;
            lookup = ++resolver->lookup;
        }
    }
    if (!async) {
        auto [status, result] = work();
        std::scoped_lock lock{resolver->mutex};
        if (status == 0) {
            status = deliver(result);
        }
        resolver->status = status;
        return ResolverReturnCode(status);
    }
    std::thread([resolver, lookup, work = std::move(work), deliver = std::move(deliver)]() mutable {
        auto [status, result] = work();
        std::scoped_lock lock{resolver->mutex};
        if (resolver->destroyed || resolver->lookup != lookup) {
            return;
        }
        if (status == 0) {
            status = deliver(result);
        }
        resolver->status = status;
        resolver->running = false;
    }).detach();
    return 0;
}

} // namespace

OrbisNetId PS4_SYSV_ABI sceNetResolverCreate(const char* name, s32 poolid, s32 flags) {
    if (flags != 0) {
        return SetErrno(ORBIS_NET_EINVAL);
    }
    if (name != nullptr &&
        strnlen(name, ORBIS_NET_DEBUG_NAME_LEN_MAX + 1) > ORBIS_NET_DEBUG_NAME_LEN_MAX) {
        return SetErrno(ORBIS_NET_ENAMETOOLONG);
    }
    Pool* pool = nullptr;
    {
        std::scoped_lock lock{g_pools_mutex};
        pool = FindPool(poolid);
        if (pool == nullptr) {
            return SetErrno(ORBIS_NET_EBADF);
        }
    }
    const OrbisNetId id = AllocId(ObjKind::Resolver);
    auto resolver = std::make_shared<ResolverObj>();
    resolver->name = name != nullptr ? name : "";
    {
        std::scoped_lock lock{g_objects_mutex};
        g_resolvers[id] = resolver;
    }
    {
        std::scoped_lock lock{g_pools_mutex};
        ++pool->users;
        g_resolver_pools[id] = poolid;
    }
    return id;
}

s32 PS4_SYSV_ABI sceNetResolverDestroy(OrbisNetId rid) {
    std::shared_ptr<ResolverObj> resolver;
    {
        std::scoped_lock lock{g_objects_mutex};
        const auto it = g_resolvers.find(rid);
        if (it == g_resolvers.end()) {
            return SetErrno(ORBIS_NET_EBADF);
        }
        resolver = std::move(it->second);
        g_resolvers.erase(it);
    }
    {
        std::scoped_lock lock{resolver->mutex};
        resolver->destroyed = true;
    }
    ReleaseId(rid);
    ReleaseResolverPool(rid);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceNetResolverStartNtoa(OrbisNetId rid, const char* hostname,
                                         OrbisNetInAddr* addr, s32 timeout, s32 retry, s32 flags) {
    (void)timeout;
    (void)retry;
    if (!FindResolver(rid)) {
        return ResolverReturnCode(ORBIS_NET_ERROR_EBADF);
    }
    if (hostname == nullptr || addr == nullptr) {
        return ResolverReturnCode(ORBIS_NET_ERROR_EINVAL);
    }
    const size_t length = strnlen(hostname, ORBIS_NET_RESOLVER_HOSTNAME_LEN_MAX + 1);
    if (length == 0 || length > static_cast<size_t>(ORBIS_NET_RESOLVER_HOSTNAME_LEN_MAX)) {
        return ResolverReturnCode(ORBIS_NET_ERROR_EINVAL);
    }
    const bool async = (flags & ORBIS_NET_RESOLVER_ASYNC) != 0;
    const bool allow_literal = (flags & ORBIS_NET_RESOLVER_START_NTOA_DISABLE_IPADDRESS) == 0;
    return RunLookup(
        rid, 0, async,
        [host = std::string{hostname}, allow_literal] {
            std::vector<u32> addrs;
            const s32 status = LookupHostname(host, allow_literal, &addrs);
            return std::pair{status, std::move(addrs)};
        },
        [addr](const std::vector<u32>& addrs) {
            addr->inaddr_addr = addrs.front();
            return s32{0};
        });
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("PIWqhn9oSxc", "libSceNet", 1, "libSceNet", sceNetAccept);
    LIB_FUNCTION("7Z1hhsEmkQU", "libSceNet", 1, "libSceNet", sceNetBandwidthControlSetPolicy);
    LIB_FUNCTION("bErx49PgxyY", "libSceNet", 1, "libSceNet", sceNetBind);
    LIB_FUNCTION("OXXX4mUk3uk", "libSceNet", 1, "libSceNet", sceNetConnect);
    LIB_FUNCTION("ZVw46bsasAk", "libSceNet", 1, "libSceNet", sceNetEpollControl);
    LIB_FUNCTION("SF47kB2MNTo", "libSceNet", 1, "libSceNet", sceNetEpollCreate);
    LIB_FUNCTION("Inp1lfL+Jdw", "libSceNet", 1, "libSceNet", sceNetEpollDestroy);
    LIB_FUNCTION("drjIbDbA7UQ", "libSceNet", 1, "libSceNet", sceNetEpollWait);
    LIB_FUNCTION("HQOwnfMGipQ", "libSceNet", 1, "libSceNet", sceNetErrnoLoc);
    LIB_FUNCTION("hLuXdjHnhiI", "libSceNet", 1, "libSceNet", sceNetGetSockInfo);
    LIB_FUNCTION("iWQWrwiSt8A", "libSceNet", 1, "libSceNet", sceNetHtons);
    LIB_FUNCTION("9vA2aW+CHuA", "libSceNet", 1, "libSceNet", sceNetInetNtop);
    LIB_FUNCTION("8Kcp5d-q1Uo", "libSceNet", 1, "libSceNet", sceNetInetPton);
    LIB_FUNCTION("Nlev7Lg8k3A", "libSceNet", 1, "libSceNet", sceNetInit);
    LIB_FUNCTION("kOj1HiAGE54", "libSceNet", 1, "libSceNet", sceNetListen);
    LIB_FUNCTION("Rbvt+5Y2iEw", "libSceNet", 1, "libSceNet", sceNetNtohs);
    LIB_FUNCTION("dgJBaeJnGpo", "libSceNet", 1, "libSceNet", sceNetPoolCreate);
    LIB_FUNCTION("K7RlrTkI-mw", "libSceNet", 1, "libSceNet", sceNetPoolDestroy);
    LIB_FUNCTION("9wO9XrMsNhc", "libSceNet", 1, "libSceNet", sceNetRecv);
    LIB_FUNCTION("C4UgDHHPvdw", "libSceNet", 1, "libSceNet", sceNetResolverCreate);
    LIB_FUNCTION("kJlYH5uMAWI", "libSceNet", 1, "libSceNet", sceNetResolverDestroy);
    LIB_FUNCTION("Nd91WaWmG2w", "libSceNet", 1, "libSceNet", sceNetResolverStartNtoa);
    LIB_FUNCTION("beRjXBn-z+o", "libSceNet", 1, "libSceNet", sceNetSend);
    LIB_FUNCTION("2mKX2Spso7I", "libSceNet", 1, "libSceNet", sceNetSetsockopt);
    LIB_FUNCTION("k1V1djYpk7k", "libSceNet", 1, "libSceNet", sceNetShowIfconfig);
    LIB_FUNCTION("45ggEzakPJQ", "libSceNet", 1, "libSceNet", sceNetSocketClose);
    LIB_FUNCTION("Q4qBuN-c0ZM", "libSceNet", 1, "libSceNet", sceNetSocket);
    LIB_FUNCTION("cTGkc6-TBlI", "libSceNet", 1, "libSceNet", sceNetTerm);
}

} // namespace Libraries::Net





