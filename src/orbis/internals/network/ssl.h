// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>

#include "orbis/common/types.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::Ssl {

struct OrbisSslCaCerts;

struct OrbisSslCaList {
    void* certs;
    int certsNum;
};

int PS4_SYSV_ABI sceSslInit(std::size_t poolSize);
int PS4_SYSV_ABI sceSslTerm();

void RegisterLib(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::Ssl
