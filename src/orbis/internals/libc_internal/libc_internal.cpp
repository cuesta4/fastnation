// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "orbis/common/va_ctx.h"
#include "orbis/common/assert.h"
#include "orbis/logging/log.h"
#include "orbis/internals/error_codes.h"
#include "orbis/internals/libs.h"
#include "libc_internal.h"
#include "libc_internal_ctype.h"
#include "libc_internal_io.h"
#include "libc_internal_math.h"
#include "libc_internal_memory.h"
#include "libc_internal_str.h"
#include "libc_internal_threads.h"
#include "libc_internal_time.h"
#include "printf.h"

namespace Libraries::LibcInternal {

// Marker the guest libc module imports to pull in this HLE module.
s32 PS4_SYSV_ABI internal_Need_sceLibcInternal() {
    return 0;
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    RegisterlibSceLibcInternalCtype(sym);
    RegisterlibSceLibcInternalMath(sym);
    RegisterlibSceLibcInternalStr(sym);
    RegisterlibSceLibcInternalMemory(sym);
    RegisterlibSceLibcInternalIo(sym);
    RegisterlibSceLibcInternalThreads(sym);
    RegisterlibSceLibcInternalTime(sym);
    LIB_FUNCTION("ZT4ODD2Ts9o", "libSceLibcInternal", 1, "libSceLibcInternal",
                 internal_Need_sceLibcInternal);
}

} // namespace Libraries::LibcInternal