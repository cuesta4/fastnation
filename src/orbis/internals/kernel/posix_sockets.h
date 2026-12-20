// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "orbis/common/types.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::Kernel {

// libkernel / libScePosix socket calls. fastnation has no networking stack yet,
// so every call fails the way a disabled network does: -1 with ENETDOWN.
// The libSceNet implementation can replace this layer with real sockets.
s32 PS4_SYSV_ABI posix_socket(s32 family, s32 type, s32 protocol);
s32 PS4_SYSV_ABI posix_bind(s32 fd, const void* addr, u32 addrlen);
s32 PS4_SYSV_ABI posix_connect(s32 fd, const void* addr, u32 addrlen);
s32 PS4_SYSV_ABI posix_accept(s32 fd, void* addr, u32* addrlen);
s32 PS4_SYSV_ABI posix_listen(s32 fd, s32 backlog);
s32 PS4_SYSV_ABI posix_getsockopt(s32 fd, s32 level, s32 optname, void* optval, u32* optlen);
s32 PS4_SYSV_ABI posix_setsockopt(s32 fd, s32 level, s32 optname, const void* optval, u32 optlen);
s32 PS4_SYSV_ABI posix_getsockname(s32 fd, void* addr, u32* addrlen);
s32 PS4_SYSV_ABI posix_getpeername(s32 fd, void* addr, u32* addrlen);
s32 PS4_SYSV_ABI posix_shutdown(s32 fd, s32 how);
s64 PS4_SYSV_ABI posix_send(s32 fd, const void* buf, u64 len, s32 flags);
s64 PS4_SYSV_ABI posix_sendto(s32 fd, const void* buf, u64 len, s32 flags, const void* addr,
                              u32 addrlen);
s64 PS4_SYSV_ABI posix_recv(s32 fd, void* buf, u64 len, s32 flags);
s64 PS4_SYSV_ABI posix_recvfrom(s32 fd, void* buf, u64 len, s32 flags, void* addr, u32* addrlen);

void RegisterPosixSockets(Core::Loader::SymbolsResolver* sym);
} // namespace Libraries::Kernel
