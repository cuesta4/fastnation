// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Ported from shadPS4 netctl.cpp + net_ctl_obj.cpp, minus the NetUtil host-IP
// retrieval (fastnation has no NetUtil): the state is driven by
// EmulatorSettings.IsConnectedToNetwork() (false by default), and GetInfo
// reports shadPS4's offline error or placeholder values.

#include <algorithm>
#include <array>
#include <iterator>
#include <cstring>
#include <mutex>

#include "orbis/core/emulator_settings.h"
#include "orbis/internals/error_codes.h"
#include "orbis/internals/libs.h"
#include "orbis/internals/network/net_ctl_codes.h"
#include "orbis/internals/network/netctl.h"
#include "orbis/logging/log.h"

namespace Libraries::NetCtl {
namespace {

struct CallbackEntry {
    OrbisNetCtlCallback func{nullptr};
    void* arg{nullptr};
    s32 last_event{-1};
};

std::mutex g_mutex;
std::array<CallbackEntry, 8> g_callbacks{};

} // namespace

int PS4_SYSV_ABI sceNetCtlInit() {
    LOG_ERROR(Lib_NetCtl, "(STUBBED) called");
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceNetCtlTerm() {
    LOG_ERROR(Lib_NetCtl, "(STUBBED) called");
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceNetCtlGetState(int* state) {
    if (state == nullptr) {
        return ORBIS_NET_CTL_ERROR_INVALID_ADDR;
    }
    const bool connected = EmulatorSettings.IsConnectedToNetwork();
    LOG_DEBUG(Lib_NetCtl, "connected = {}", connected);
    *state = connected ? ORBIS_NET_CTL_STATE_IPOBTAINED : ORBIS_NET_CTL_STATE_DISCONNECTED;
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceNetCtlGetInfo(int code, OrbisNetCtlInfo* info) {
    LOG_DEBUG(Lib_NetCtl, "code = {}", code);
    if (info == nullptr) {
        return ORBIS_NET_CTL_ERROR_INVALID_ADDR;
    }
    if (!EmulatorSettings.IsConnectedToNetwork()) {
        return ORBIS_NET_CTL_ERROR_NOT_CONNECTED;
    }
    switch (code) {
    case ORBIS_NET_CTL_INFO_DEVICE:
        info->device = ORBIS_NET_CTL_DEVICE_WIRED;
        break;
    case ORBIS_NET_CTL_INFO_ETHER_ADDR:
        std::memset(info->ether_addr.data, 0, sizeof(info->ether_addr.data));
        break;
    case ORBIS_NET_CTL_INFO_MTU:
        info->mtu = 1500;
        break;
    case ORBIS_NET_CTL_INFO_LINK:
        info->link = ORBIS_NET_CTL_LINK_CONNECTED;
        break;
    case ORBIS_NET_CTL_INFO_IP_ADDRESS:
        std::strncpy(info->ip_address, "127.0.0.1", sizeof(info->ip_address));
        break;
    case ORBIS_NET_CTL_INFO_NETMASK:
        std::strncpy(info->netmask, "255.255.255.0", sizeof(info->netmask));
        break;
    case ORBIS_NET_CTL_INFO_DEFAULT_ROUTE:
        std::strncpy(info->default_route, "127.0.0.1", sizeof(info->default_route));
        break;
    case ORBIS_NET_CTL_INFO_PRIMARY_DNS:
    case ORBIS_NET_CTL_INFO_SECONDARY_DNS:
        std::strncpy(info->primary_dns, "127.0.0.1", sizeof(info->primary_dns));
        break;
    default:
        break;
    }
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceNetCtlRegisterCallback(OrbisNetCtlCallback func, void* arg, int* cid) {
    if (!func || !cid) {
        return ORBIS_NET_CTL_ERROR_INVALID_ADDR;
    }
    std::scoped_lock lock{g_mutex};
    const auto it = std::ranges::find(g_callbacks, nullptr, &CallbackEntry::func);
    if (it == g_callbacks.end()) {
        return ORBIS_NET_CTL_ERROR_CALLBACK_MAX;
    }
    const int next_id = static_cast<int>(std::distance(g_callbacks.begin(), it));
    g_callbacks[next_id].func = func;
    g_callbacks[next_id].arg = arg;
    g_callbacks[next_id].last_event = -1;
    *cid = next_id;
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceNetCtlUnregisterCallback(int cid) {
    std::scoped_lock lock{g_mutex};
    if (cid < 0 || cid >= static_cast<s32>(g_callbacks.size())) {
        return ORBIS_NET_CTL_ERROR_INVALID_ID;
    }
    if (g_callbacks[cid].func == nullptr) {
        return ORBIS_NET_CTL_ERROR_ID_NOT_FOUND;
    }
    g_callbacks[cid] = {};
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceNetCtlCheckCallback() {
    std::scoped_lock lock{g_mutex};
    const auto event = EmulatorSettings.IsConnectedToNetwork()
                           ? ORBIS_NET_CTL_EVENT_TYPE_IPOBTAINED
                           : ORBIS_NET_CTL_EVENT_TYPE_DISCONNECTED;
    // shadPS4 dispatches edge-triggered under the lock, on copies.
    std::array<CallbackEntry, 8> pending{};
    size_t count = 0;
    for (auto& entry : g_callbacks) {
        if (entry.func != nullptr && entry.last_event != event) {
            entry.last_event = event;
            pending[count++] = entry;
        }
    }
    for (size_t i = 0; i < count; ++i) {
        pending[i].func(event, pending[i].arg);
    }
    return ORBIS_OK;
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("iQw3iQPhvUQ", "libSceNetCtl", 1, "libSceNetCtl", sceNetCtlCheckCallback);
    LIB_FUNCTION("uBPlr0lbuiI", "libSceNetCtl", 1, "libSceNetCtl", sceNetCtlGetState);
    LIB_FUNCTION("gky0+oaNM4k", "libSceNetCtl", 1, "libSceNetCtl", sceNetCtlInit);
    LIB_FUNCTION("UJ+Z7Q+4ck0", "libSceNetCtl", 1, "libSceNetCtl", sceNetCtlRegisterCallback);
    LIB_FUNCTION("Z4wwCFiBELQ", "libSceNetCtl", 1, "libSceNetCtl", sceNetCtlTerm);
}

} // namespace Libraries::NetCtl
