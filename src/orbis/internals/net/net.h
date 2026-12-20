// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "orbis/common/types.h"
#include "orbis/internals/net/net_types.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::Net {

OrbisNetId PS4_SYSV_ABI sceNetAccept(OrbisNetId s, OrbisNetSockaddr* addr, u32* paddrlen);
s32 PS4_SYSV_ABI sceNetBandwidthControlSetPolicy();
s32 PS4_SYSV_ABI sceNetBind(OrbisNetId s, const OrbisNetSockaddr* addr, u32 addrlen);
s32 PS4_SYSV_ABI sceNetConnect(OrbisNetId s, const OrbisNetSockaddr* addr, u32 addrlen);
s32 PS4_SYSV_ABI sceNetEpollControl(OrbisNetId eid, s32 op, OrbisNetId id,
                                    OrbisNetEpollEvent* event);
OrbisNetId PS4_SYSV_ABI sceNetEpollCreate(const char* name, s32 flags);
s32 PS4_SYSV_ABI sceNetEpollDestroy(OrbisNetId eid);
s32 PS4_SYSV_ABI sceNetEpollWait(OrbisNetId eid, OrbisNetEpollEvent* events, s32 maxevents,
                                 s32 timeout_us);
s32* PS4_SYSV_ABI sceNetErrnoLoc();
s32 PS4_SYSV_ABI sceNetGetSockInfo(OrbisNetId s, OrbisNetSockInfo* info, s32 n, s32 flags);
u16 PS4_SYSV_ABI sceNetHtons(u16 host16);
const char* PS4_SYSV_ABI sceNetInetNtop(s32 af, const void* src, char* dst, u32 size);
s32 PS4_SYSV_ABI sceNetInetPton(s32 af, const char* src, void* dst);
s32 PS4_SYSV_ABI sceNetInit();
s32 PS4_SYSV_ABI sceNetListen(OrbisNetId s, s32 backlog);
u16 PS4_SYSV_ABI sceNetNtohs(u16 net16);
s32 PS4_SYSV_ABI sceNetPoolCreate(const char* name, s32 size, s32 flags);
s32 PS4_SYSV_ABI sceNetPoolDestroy(s32 pool_id);
s32 PS4_SYSV_ABI sceNetRecv(OrbisNetId s, void* buf, u64 len, s32 flags);
OrbisNetId PS4_SYSV_ABI sceNetResolverCreate(const char* name, s32 poolid, s32 flags);
s32 PS4_SYSV_ABI sceNetResolverDestroy(OrbisNetId rid);
s32 PS4_SYSV_ABI sceNetResolverStartNtoa(OrbisNetId rid, const char* hostname,
                                         OrbisNetInAddr* addr, s32 timeout, s32 retry, s32 flags);
s32 PS4_SYSV_ABI sceNetSend(OrbisNetId s, const void* buf, u64 len, s32 flags);
s32 PS4_SYSV_ABI sceNetSetsockopt(OrbisNetId s, s32 level, s32 optname, const void* optval,
                                  u32 optlen);
s32 PS4_SYSV_ABI sceNetShowIfconfig();
s32 PS4_SYSV_ABI sceNetSocketClose(OrbisNetId s);
OrbisNetId PS4_SYSV_ABI sceNetSocket(const char* name, s32 family, s32 type, s32 protocol);
s32 PS4_SYSV_ABI sceNetTerm();

void RegisterLib(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::Net
