// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "orbis/logging/log.h"
#include "orbis/internals/kernel/kernel.h"
#include "orbis/internals/kernel/posix_error.h"
#include "orbis/internals/kernel/posix_sockets.h"
#include "orbis/internals/libs.h"

namespace Libraries::Kernel {

namespace {

s32 NetDown() {
    LOG_DEBUG(Lib_Kernel, "socket call with networking disabled");
    *Libraries::Kernel::__Error() = POSIX_ENETDOWN;
    return -1;
}

} // namespace

s32 PS4_SYSV_ABI posix_socket(s32 /*family*/, s32 /*type*/, s32 /*protocol*/) {
    return NetDown();
}

s32 PS4_SYSV_ABI posix_bind(s32 /*fd*/, const void* /*addr*/, u32 /*addrlen*/) {
    return NetDown();
}

s32 PS4_SYSV_ABI posix_connect(s32 /*fd*/, const void* /*addr*/, u32 /*addrlen*/) {
    return NetDown();
}

s32 PS4_SYSV_ABI posix_accept(s32 /*fd*/, void* /*addr*/, u32* /*addrlen*/) {
    return NetDown();
}

s32 PS4_SYSV_ABI posix_listen(s32 /*fd*/, s32 /*backlog*/) {
    return NetDown();
}

s32 PS4_SYSV_ABI posix_getsockopt(s32 /*fd*/, s32 /*level*/, s32 /*optname*/, void* /*optval*/,
                                  u32* /*optlen*/) {
    return NetDown();
}

s32 PS4_SYSV_ABI posix_setsockopt(s32 /*fd*/, s32 /*level*/, s32 /*optname*/,
                                  const void* /*optval*/, u32 /*optlen*/) {
    return NetDown();
}

s32 PS4_SYSV_ABI posix_getsockname(s32 /*fd*/, void* /*addr*/, u32* /*addrlen*/) {
    return NetDown();
}

s32 PS4_SYSV_ABI posix_getpeername(s32 /*fd*/, void* /*addr*/, u32* /*addrlen*/) {
    return NetDown();
}

s32 PS4_SYSV_ABI posix_shutdown(s32 /*fd*/, s32 /*how*/) {
    return NetDown();
}

s64 PS4_SYSV_ABI posix_send(s32 /*fd*/, const void* /*buf*/, u64 /*len*/, s32 /*flags*/) {
    return NetDown();
}

s64 PS4_SYSV_ABI posix_sendto(s32 /*fd*/, const void* /*buf*/, u64 /*len*/, s32 /*flags*/,
                              const void* /*addr*/, u32 /*addrlen*/) {
    return NetDown();
}

s64 PS4_SYSV_ABI posix_recv(s32 /*fd*/, void* /*buf*/, u64 /*len*/, s32 /*flags*/) {
    return NetDown();
}

s64 PS4_SYSV_ABI posix_recvfrom(s32 /*fd*/, void* /*buf*/, u64 /*len*/, s32 /*flags*/,
                                void* /*addr*/, u32* /*addrlen*/) {
    return NetDown();
}

void RegisterPosixSockets(Core::Loader::SymbolsResolver* sym) {
    // libkernel
    LIB_FUNCTION("TU-d9PfIHPM", "libkernel", 1, "libkernel", posix_socket);
    LIB_FUNCTION("KuOmgKoqCdY", "libkernel", 1, "libkernel", posix_bind);
    LIB_FUNCTION("XVL8So3QJUk", "libkernel", 1, "libkernel", posix_connect);
    LIB_FUNCTION("3e+4Iv7IJ8U", "libkernel", 1, "libkernel", posix_accept);
    LIB_FUNCTION("pxnCmagrtao", "libkernel", 1, "libkernel", posix_listen);
    LIB_FUNCTION("6O8EwYOgH9Y", "libkernel", 1, "libkernel", posix_getsockopt);
    LIB_FUNCTION("fFxGkxF2bVo", "libkernel", 1, "libkernel", posix_setsockopt);
    LIB_FUNCTION("TUuiYS2kE8s", "libkernel", 1, "libkernel", posix_shutdown);
    LIB_FUNCTION("fZOeZIOEmLw", "libkernel", 1, "libkernel", posix_send);
    LIB_FUNCTION("oBr313PppNE", "libkernel", 1, "libkernel", posix_sendto);
    LIB_FUNCTION("Ez8xjo9UF4E", "libkernel", 1, "libkernel", posix_recv);
    LIB_FUNCTION("lUk6wrGXyMw", "libkernel", 1, "libkernel", posix_recvfrom);

    // libScePosix (module libkernel), the library the game imports these from
    LIB_FUNCTION("TU-d9PfIHPM", "libScePosix", 1, "libkernel", posix_socket);
    LIB_FUNCTION("KuOmgKoqCdY", "libScePosix", 1, "libkernel", posix_bind);
    LIB_FUNCTION("XVL8So3QJUk", "libScePosix", 1, "libkernel", posix_connect);
    LIB_FUNCTION("3e+4Iv7IJ8U", "libScePosix", 1, "libkernel", posix_accept);
    LIB_FUNCTION("pxnCmagrtao", "libScePosix", 1, "libkernel", posix_listen);
    LIB_FUNCTION("6O8EwYOgH9Y", "libScePosix", 1, "libkernel", posix_getsockopt);
    LIB_FUNCTION("fFxGkxF2bVo", "libScePosix", 1, "libkernel", posix_setsockopt);
    LIB_FUNCTION("RenI1lL1WFk", "libScePosix", 1, "libkernel", posix_getsockname);
    LIB_FUNCTION("TXFFFiNldU8", "libScePosix", 1, "libkernel", posix_getpeername);
    LIB_FUNCTION("TUuiYS2kE8s", "libScePosix", 1, "libkernel", posix_shutdown);
    LIB_FUNCTION("fZOeZIOEmLw", "libScePosix", 1, "libkernel", posix_send);
    LIB_FUNCTION("oBr313PppNE", "libScePosix", 1, "libkernel", posix_sendto);
    LIB_FUNCTION("Ez8xjo9UF4E", "libScePosix", 1, "libkernel", posix_recv);
    LIB_FUNCTION("lUk6wrGXyMw", "libScePosix", 1, "libkernel", posix_recvfrom);
}

} // namespace Libraries::Kernel
