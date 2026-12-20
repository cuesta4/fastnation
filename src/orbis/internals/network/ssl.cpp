// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// shadPS4's libSceSsl is a dummy (no Mocana/OpenSSL transport): Init hands
// out incrementing context ids, Term succeeds. Ported as-is.

#include "orbis/internals/libs.h"
#include "orbis/internals/network/ssl.h"
#include "orbis/logging/log.h"

namespace Libraries::Ssl {

int PS4_SYSV_ABI sceSslInit(std::size_t poolSize) {
    LOG_ERROR(Lib_Ssl, "(DUMMY) called poolSize = {}", poolSize);
    static int id = 0;
    return ++id;
}

int PS4_SYSV_ABI sceSslTerm() {
    LOG_ERROR(Lib_Ssl, "(STUBBED) called");
    return 0;
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("hdpVEUDFW3s", "libSceSsl", 1, "libSceSsl", sceSslInit);
    LIB_FUNCTION("0K1yQ6Lv-Yc", "libSceSsl", 1, "libSceSsl", sceSslTerm);
}

} // namespace Libraries::Ssl
