// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Trimmed from shadPS4 np_tus.h to the scoped functions; RtcTick is a u64
// here because fastnation's Rtc library is owned by another workstream.

#pragma once

#include "orbis/common/types.h"
#include "orbis/internals/np/np_types.h"

namespace Core::Loader {
class SymbolsResolver;
}

namespace Libraries::Np::NpTus {

struct OrbisNpTusVirtualUserId {
    char data[ORBIS_NP_ONLINEID_MAX_LENGTH];
    char term;
    char dummy[3];
};

enum class OrbisNpTssStatus : int {
    Ok = 0,
    Partial = 1,
    NotModified = 2,
};

struct OrbisNpTssDataStatus {
    u64 modified; // OrbisRtcTick
    OrbisNpTssStatus status;
    u64 contentLength;
};

struct OrbisNpTusDataInfo {
    u64 size;
    u8 data[384];
};

struct OrbisNpTusDataStatus {
    OrbisNpId ownerId;
    s32 hasData;
    u64 lastChangedDate; // OrbisRtcTick
    OrbisNpId lastChangedAuthorId;
    u8 pad[4];
    void* data;
    u64 dataSize;
    OrbisNpTusDataInfo info;
};

#pragma pack(push, 4)
struct OrbisNpTusVariable {
    OrbisNpId ownerId;
    s32 hasData;
    u8 pad[4];
    u64 lastChangedDate; // OrbisRtcTick
    OrbisNpId lastChangedAuthorId;
    s64 variable;
    s64 oldVariable;
    OrbisNpAccountId ownerAccountId;
    OrbisNpAccountId lastChangedAuthorAccountId;
};
#pragma pack(pop)

s32 PS4_SYSV_ABI sceNpTssCreateNpTitleCtx(OrbisNpServiceLabel serviceLabel, OrbisNpId* npId);
s32 PS4_SYSV_ABI sceNpTssGetDataAsync(int reqId, s32 slotId, OrbisNpTssDataStatus* dataStatus,
                                      u64 dataStatusSize, void* data, u64 dataSize,
                                      void* option);
s32 PS4_SYSV_ABI sceNpTusAddAndGetVariableVUserAsync(
    int reqId, const OrbisNpTusVirtualUserId* targetVirtualUserId, s32 slotId, s64 inVariable,
    const OrbisNpId* isLastChangedAuthor, const u64* isLastChangedDate,
    OrbisNpTusVariable* outVariable, u64 outVariableSize, void* option);
s32 PS4_SYSV_ABI sceNpTusCreateNpTitleCtx(OrbisNpServiceLabel serviceLabel, OrbisNpId* npId);
s32 PS4_SYSV_ABI sceNpTusCreateRequest(int libCtxId);
s32 PS4_SYSV_ABI sceNpTusDeleteNpTitleCtx(int ctxId);
s32 PS4_SYSV_ABI sceNpTusDeleteRequest(int requestId);
s32 PS4_SYSV_ABI sceNpTusGetDataAsync(int reqId, const OrbisNpId* targetNpId, s32 slotId,
                                      OrbisNpTusDataStatus* dataStatus, u64 dataStatusSize,
                                      void* data, u64 dataSize, void* option);
s32 PS4_SYSV_ABI sceNpTusGetMultiSlotVariableVUserAsync(
    int reqId, const OrbisNpTusVirtualUserId* targetVirtualUserId, s32* slotIds,
    OrbisNpTusVariable* variableArray, u64 variableArraySize, int arrayLen, void* option);
s32 PS4_SYSV_ABI sceNpTusPollAsync(int reqId, int* result);
s32 PS4_SYSV_ABI sceNpTusSetDataAsync(int reqId, const OrbisNpId* targetNpId, s32 slotId,
                                      u64 totalSize, u64 sendSize, const void* data,
                                      const OrbisNpTusDataInfo* info, u64 infoStructSize,
                                      const OrbisNpId* isLastChangedAuthor,
                                      const u64* isLastChangedDate, void* option);

void RegisterLib(Core::Loader::SymbolsResolver* sym);

} // namespace Libraries::Np::NpTus
