// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <ctime>

#include "orbis/internals/kernel/kernel.h"
#include "orbis/internals/kernel/posix_error.h"
#include "orbis/internals/libc_internal/libc_internal_time.h"
#include "orbis/internals/libs.h"

namespace Libraries::LibcInternal {

namespace {

void FromHost(const std::tm& host, OrbisTm* out) {
    out->tm_sec = host.tm_sec;
    out->tm_min = host.tm_min;
    out->tm_hour = host.tm_hour;
    out->tm_mday = host.tm_mday;
    out->tm_mon = host.tm_mon;
    out->tm_year = host.tm_year;
    out->tm_wday = host.tm_wday;
    out->tm_yday = host.tm_yday;
    out->tm_isdst = host.tm_isdst;
#ifdef _WIN32
    out->tm_gmtoff = -_timezone;
    out->tm_zone = _tzname[host.tm_isdst > 0 ? 1 : 0];
#else
    out->tm_gmtoff = host.tm_gmtoff;
    out->tm_zone = host.tm_zone ? host.tm_zone : "";
#endif
}

std::tm ToHost(const OrbisTm* in) {
    std::tm host{};
    host.tm_sec = in->tm_sec;
    host.tm_min = in->tm_min;
    host.tm_hour = in->tm_hour;
    host.tm_mday = in->tm_mday;
    host.tm_mon = in->tm_mon;
    host.tm_year = in->tm_year;
    host.tm_wday = in->tm_wday;
    host.tm_yday = in->tm_yday;
    host.tm_isdst = in->tm_isdst;
    return host;
}

bool BrokenDown(const s64* timep, bool local, std::tm& host) {
#ifdef _WIN32
    return local ? localtime_s(&host, reinterpret_cast<const time_t*>(timep)) == 0
                 : gmtime_s(&host, reinterpret_cast<const time_t*>(timep)) == 0;
#else
    return local ? localtime_r(reinterpret_cast<const time_t*>(timep), &host) != nullptr
                 : gmtime_r(reinterpret_cast<const time_t*>(timep), &host) != nullptr;
#endif
}

} // namespace

s64 PS4_SYSV_ABI internal_time(s64* t) {
    const s64 now = static_cast<s64>(std::time(nullptr));
    if (t != nullptr) {
        *t = now;
    }
    return now;
}

OrbisTm* PS4_SYSV_ABI internal_gmtime(const s64* timep) {
    thread_local OrbisTm result{};
    std::tm host{};
    if (timep == nullptr || !BrokenDown(timep, false, host)) {
        *Kernel::__Error() = POSIX_EINVAL;
        return nullptr;
    }
    FromHost(host, &result);
    result.tm_gmtoff = 0;
    result.tm_zone = "UTC";
    return &result;
}

s32 PS4_SYSV_ABI internal_gmtime_s(const s64* timep, OrbisTm* result) {
    if (timep == nullptr || result == nullptr) {
        *Kernel::__Error() = POSIX_EINVAL;
        return POSIX_EINVAL;
    }
    std::tm host{};
    if (!BrokenDown(timep, false, host)) {
        *Kernel::__Error() = POSIX_EINVAL;
        return POSIX_EINVAL;
    }
    FromHost(host, result);
    result->tm_gmtoff = 0;
    result->tm_zone = "UTC";
    return 0;
}

OrbisTm* PS4_SYSV_ABI internal_localtime(const s64* timep) {
    thread_local OrbisTm result{};
    std::tm host{};
    if (timep == nullptr || !BrokenDown(timep, true, host)) {
        *Kernel::__Error() = POSIX_EINVAL;
        return nullptr;
    }
    FromHost(host, &result);
    return &result;
}

s64 PS4_SYSV_ABI internal_mktime(OrbisTm* tm) {
    if (tm == nullptr) {
        *Kernel::__Error() = POSIX_EINVAL;
        return -1;
    }
    std::tm host = ToHost(tm);
    const time_t result = std::mktime(&host);
    if (result != static_cast<time_t>(-1)) {
        const s64 gmtoff = tm->tm_gmtoff;
        const char* zone = tm->tm_zone;
        FromHost(host, tm);
        tm->tm_gmtoff = gmtoff;
        tm->tm_zone = zone;
    }
    return static_cast<s64>(result);
}

void RegisterlibSceLibcInternalTime(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("wLlFkwG9UcQ", "libSceLibcInternal", 1, "libSceLibcInternal", internal_time);
    LIB_FUNCTION("1mecP7RgI2A", "libSceLibcInternal", 1, "libSceLibcInternal", internal_gmtime);
    LIB_FUNCTION("5bBacGLyLOs", "libSceLibcInternal", 1, "libSceLibcInternal", internal_gmtime_s);
    LIB_FUNCTION("efhK-YSUYYQ", "libSceLibcInternal", 1, "libSceLibcInternal", internal_localtime);
    LIB_FUNCTION("n7AepwR0s34", "libSceLibcInternal", 1, "libSceLibcInternal", internal_mktime);
}

} // namespace Libraries::LibcInternal
