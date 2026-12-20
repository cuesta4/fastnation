// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "orbis/common/types.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::LibcInternal {

// FreeBSD struct tm as seen by guest code.
struct OrbisTm {
    s32 tm_sec;
    s32 tm_min;
    s32 tm_hour;
    s32 tm_mday;
    s32 tm_mon;
    s32 tm_year;
    s32 tm_wday;
    s32 tm_yday;
    s32 tm_isdst;
    s64 tm_gmtoff;
    const char* tm_zone;
};
static_assert(sizeof(OrbisTm) == 56);

s64 PS4_SYSV_ABI internal_time(s64* t);
OrbisTm* PS4_SYSV_ABI internal_gmtime(const s64* timep);
s32 PS4_SYSV_ABI internal_gmtime_s(const s64* timep, OrbisTm* result);
OrbisTm* PS4_SYSV_ABI internal_localtime(const s64* timep);
s64 PS4_SYSV_ABI internal_mktime(OrbisTm* tm);

void RegisterlibSceLibcInternalTime(Core::Loader::SymbolsResolver* sym);
} // namespace Libraries::LibcInternal
