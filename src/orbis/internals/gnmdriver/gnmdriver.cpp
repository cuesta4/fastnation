// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// libSceGnmDriver imports used by the EBOOT, writing PM4 as the PS4 library does; submits go to the GPU thread
// (renderer/gpu_thread.cpp).
#include "orbis/internals/gnmdriver/gnmdriver.h"
#include <array>
#include <bit>
#include <cstring>
#include <mutex>
#include <optional>
#include "orbis/common/small_vector.h"
#include "orbis/core/memory.h"
#include "orbis/core/platform.h"
#include "orbis/logging/log.h"
#include "gpu/gpu_thread.h"
#include "orbis/internals/gnmdriver/gnm_error.h"
#include "orbis/internals/gnmdriver/gnmdriver_init.h"
#include "orbis/internals/kernel/equeue.h"
#include "orbis/internals/kernel/orbis_error.h"
#include "orbis/internals/kernel/process.h"
#include "orbis/internals/libs.h"
#include "orbis/internals/videoout/video_out.h"

namespace Libraries::GnmDriver {
namespace {
enum Op : u32 {
    Nop = 0x10,
    WriteData = 0x37,
    WaitRegMem = 0x3C,
    EventWriteEop = 0x47,
    AcquireMem = 0x58,
    SetContextReg = 0x69,
    SetShReg = 0x76,
};
constexpr u32 Type3(u32 op, u32 payload) { return 0xC0000000u | (payload - 1) << 16 | op << 8; }

template <class... T>
u32* SetReg(u32* cmd, u32 op, u32 reg, T... values) {
    *cmd++ = Type3(op, 1 + sizeof...(T));
    *cmd++ = reg;
    ((*cmd++ = values), ...);
    return cmd;
}
void TrailingNop(u32* cmd, u32 payload) { cmd[0] = Type3(Nop, payload); cmd[1] = 0; }

// Flip markers in NOP payloads (shadPS4 PM4CmdNop::PayloadType); the GPU thread signals the flip IRQ on PatchedFlip.
constexpr u32 PatchedFlip = 0x68750776u;
constexpr u32 PrepareFlip = 0x68750777u;
constexpr u32 PrepareFlipLabel = 0x68750778u;
constexpr u32 PrepareFlipInterrupt = 0x68750780u;
constexpr u32 PrepareFlipInterruptLabel = 0x68750781u;

// ASC compute queues mapped by sceGnmMapComputeQueue (shadPS4 Liverpool::NumComputePipes/NumQueuesPerPipe).
constexpr u32 NumComputePipes = 7;
constexpr u32 NumQueuesPerPipe = 8;
constexpr u32 NumComputeQueues = NumComputePipes * NumQueuesPerPipe;
struct AscQueue {
    u64 map_addr;
    u32* read_addr;
    u32 ring_size_dw;
    u32 pipe_id;
};
std::array<std::optional<AscQueue>, NumComputeQueues> asc_queues;
std::array<u32, NumComputeQueues> asc_next_offs_dw{};
std::mutex asc_mutex;

s32 PS4_SYSV_ABI sceGnmAddEqEvent(Kernel::OrbisKernelEqueue eq, u64 id, void* udata) {
    auto equeue = Kernel::GetEqueue(eq);
    if (!equeue) return ORBIS_KERNEL_ERROR_EBADF;
    Kernel::EqueueEvent kernel_event{};
    kernel_event.event.ident = id;
    kernel_event.event.filter = Kernel::OrbisKernelEvent::Filter::GraphicsCore;
    kernel_event.event.flags = Kernel::OrbisKernelEvent::Flags::Add;
    kernel_event.event.data = id;
    kernel_event.event.udata = udata;
    equeue->AddEvent(kernel_event);
    Platform::IrqC::Instance()->Register(
        static_cast<Platform::InterruptId>(id),
        [=](Platform::InterruptId irq) {
            if (u32(irq) <= u32(Platform::InterruptId::Compute6RelMem) || irq == Platform::InterruptId::GfxEop)
                equeue->TriggerEvent(id, Kernel::OrbisKernelEvent::Filter::GraphicsCore, reinterpret_cast<void*>(id));
        },
        equeue);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceGnmDeleteEqEvent(Kernel::OrbisKernelEqueue eq, u64 id) {
    auto equeue = Kernel::GetEqueue(eq);
    if (!equeue) return ORBIS_KERNEL_ERROR_EBADF;
    equeue->RemoveEvent(id, Kernel::OrbisKernelEvent::Filter::GraphicsCore);
    Platform::IrqC::Instance()->Unregister(static_cast<Platform::InterruptId>(id), equeue);
    return ORBIS_OK;
}

// The GPU thread queue never blocks submits, so there is no submission lock to report (shadPS4 locks after SubmitDone).
int PS4_SYSV_ABI sceGnmAreSubmitsAllowed() { return 1; }

constexpr std::array ClearStateSeq{0xc0012800u, 0x80000000u, 0x80000000u, 0xc0001200u, 0u, 0xc0055800u,
                                   0x2ec47fc0u, 0xffffffffu, 0u, 0u, 0u, 10u};

template <size_t N>
u32 DrawInit(u32* cmdbuf, u32 size, const std::array<u32, N>& sequence) {
    if (!cmdbuf || size < HwInitPacketSize) return 0;
    u32* const end = cmdbuf + HwInitPacketSize;
    std::memcpy(cmdbuf, ClearStateSeq.data(), sizeof(ClearStateSeq));
    cmdbuf += std::size(ClearStateSeq);
    std::memcpy(cmdbuf, sequence.data() + 2, (sequence.size() - 2) * 4);
    cmdbuf += sequence.size() - 2;
    TrailingNop(cmdbuf, u32(end - cmdbuf - 1));
    return HwInitPacketSize;
}

u32 PS4_SYSV_ABI sceGnmDrawInitDefaultHardwareState(u32* cmdbuf, u32 size) {
    return DrawInit(cmdbuf, size, InitSequence);
}

u32 PS4_SYSV_ABI sceGnmDrawInitDefaultHardwareState200(u32* cmdbuf, u32 size) {
    if (Kernel::sceKernelIsNeoMode()) return DrawInit(cmdbuf, size, InitSequence200Neo);
    return DrawInit(cmdbuf, size, InitSequence200);
}

u32 PS4_SYSV_ABI sceGnmDispatchInitDefaultHardwareState(u32* cmdbuf, u32 size) {
    if (!cmdbuf || size < HwInitPacketSize) return 0;
    u32* const start = cmdbuf;
    cmdbuf = SetReg(cmdbuf, SetShReg, 0x216u, 0xffffffffu);
    cmdbuf = SetReg(cmdbuf, SetShReg, 0x217u, 0xffffffffu);
    if (Kernel::sceKernelIsNeoMode()) {
        cmdbuf = SetReg(cmdbuf, SetShReg, 0x219u, 0xffffffffu);
        cmdbuf = SetReg(cmdbuf, SetShReg, 0x21au, 0xffffffffu);
    }
    cmdbuf = SetReg(cmdbuf, SetShReg, 0x215u, 0x170u);
    *cmdbuf++ = Type3(AcquireMem, 6);
    *cmdbuf++ = 0x28000000u;
    *cmdbuf++ = 0u;
    *cmdbuf++ = 0u;
    *cmdbuf++ = 0u;
    *cmdbuf++ = 0u;
    *cmdbuf++ = 0xau;
    // Trailing NOP fills the rest of the packet (shadPS4 sizes it 0xef base / 0xe9 neo; fill-to-end matches base).
    TrailingNop(cmdbuf, HwInitPacketSize - u32(cmdbuf - start) - 1);
    return HwInitPacketSize;
}

s32 InsertMarker(u32* cmdbuf, u32 size, u32 kind, const char* marker) {
    if (!cmdbuf || !marker) return -1;
    const auto length = std::strlen(marker);
    const u32 packet = u32(((length + 8) >> 2) + ((length + 0xc) >> 3) * 2);
    if (packet + 2 != size) return -1;
    cmdbuf[0] = Type3(Nop, packet + 1);
    cmdbuf[1] = kind;
    std::memset(cmdbuf + 2, 0, packet * 4);
    std::memcpy(cmdbuf + 2, marker, length);
    return ORBIS_OK;
}
s32 PS4_SYSV_ABI sceGnmInsertPushMarker(u32* cmdbuf, u32 size, const char* marker) {
    return InsertMarker(cmdbuf, size, 0x68750001u, marker);
}
s32 PS4_SYSV_ABI sceGnmInsertSetMarker(u32* cmdbuf, u32 size, const char* marker) {
    return InsertMarker(cmdbuf, size, 0x68750003u, marker);
}
s32 PS4_SYSV_ABI sceGnmInsertPopMarker(u32* cmdbuf, u32 size) {
    if (!cmdbuf || size != 6) return -1;
    cmdbuf[0] = Type3(Nop, 5);
    cmdbuf[1] = 0x68750002u;
    std::memset(cmdbuf + 2, 0, 16);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceGnmInsertWaitFlipDone(u32* cmdbuf, u32 size, s32 vo_handle, u32 buf_idx) {
    if (!cmdbuf || size != 7) return -1;
    uintptr_t label_addr{};
    if (VideoOut::sceVideoOutGetBufferLabelAddress(vo_handle, &label_addr) != 16) return -1;
    const u64 addr = (label_addr + buf_idx * sizeof(uintptr_t)) & ~0x3ull;
    cmdbuf[0] = Type3(WaitRegMem, 6);
    cmdbuf[1] = 0x13u;
    cmdbuf[2] = u32(addr);
    cmdbuf[3] = u32(addr >> 32);
    cmdbuf[4] = 0u;
    cmdbuf[5] = 0xffffffffu;
    cmdbuf[6] = 10u;
    return ORBIS_OK;
}

bool PS4_SYSV_ABI sceGnmIsUserPaEnabled() { return false; }

s32 PS4_SYSV_ABI sceGnmSetVsShader(u32* cmdbuf, u32 size, const u32* vs, u32 modifier) {
    if (!cmdbuf || size <= 0x1c || !vs || (modifier & 0xfcfffc3f) || vs[1]) return -1;
    const u32 rsrc1 = modifier == 0 ? vs[2] : (vs[2] & 0xfcfffc3f) | modifier;
    cmdbuf = SetReg(cmdbuf, SetShReg, 0x48u, vs[0], 0u);           // SPI_SHADER_PGM_LO/HI_VS
    cmdbuf = SetReg(cmdbuf, SetShReg, 0x4au, rsrc1, vs[3]);        // SPI_SHADER_PGM_RSRC1/2_VS
    cmdbuf = SetReg(cmdbuf, SetContextReg, 0x207u, vs[6]);         // PA_CL_VS_OUT_CNTL
    cmdbuf = SetReg(cmdbuf, SetContextReg, 0x1b1u, vs[4]);         // SPI_VS_OUT_CONFIG
    cmdbuf = SetReg(cmdbuf, SetContextReg, 0x1c3u, vs[5]);         // SPI_SHADER_POS_FORMAT
    TrailingNop(cmdbuf, 11);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceGnmSetPsShader(u32* cmdbuf, u32 size, const u32* ps) {
    if (!cmdbuf || size <= 0x27 || (ps && ps[1])) return -1;
    if (!ps) {
        cmdbuf = SetReg(cmdbuf, SetShReg, 8u, 0u, 0u);
        cmdbuf = SetReg(cmdbuf, SetContextReg, 0x203u, 0u);
        TrailingNop(cmdbuf, 0x20);
        return ORBIS_OK;
    }
    cmdbuf = SetReg(cmdbuf, SetShReg, 8u, ps[0], 0u);              // SPI_SHADER_PGM_LO/HI_PS
    cmdbuf = SetReg(cmdbuf, SetShReg, 10u, ps[2], ps[3]);          // SPI_SHADER_PGM_RSRC1/2_PS
    cmdbuf = SetReg(cmdbuf, SetContextReg, 0x1c4u, ps[4], ps[5]);  // SPI_SHADER_Z_FORMAT/COL_FORMAT
    cmdbuf = SetReg(cmdbuf, SetContextReg, 0x1b3u, ps[6], ps[7]);  // SPI_PS_INPUT_ENA/ADDR
    cmdbuf = SetReg(cmdbuf, SetContextReg, 0x1b6u, ps[8]);         // SPI_PS_IN_CONTROL
    cmdbuf = SetReg(cmdbuf, SetContextReg, 0x1b8u, ps[9]);         // SPI_BARYC_CNTL
    cmdbuf = SetReg(cmdbuf, SetContextReg, 0x203u, ps[10]);        // DB_SHADER_CONTROL
    cmdbuf = SetReg(cmdbuf, SetContextReg, 0x8fu, ps[11]);         // CB_SHADER_MASK
    TrailingNop(cmdbuf, 11);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceGnmSetCsShader(u32* cmdbuf, u32 size, const u32* cs) {
    if (!cmdbuf || size <= 0x18 || !cs || cs[1]) return -1;
    cmdbuf = SetReg(cmdbuf, SetShReg, 0x20cu, cs[0], 0u);          // COMPUTE_PGM_LO/HI
    cmdbuf = SetReg(cmdbuf, SetShReg, 0x212u, cs[2], cs[3]);       // COMPUTE_PGM_RSRC1/2
    cmdbuf = SetReg(cmdbuf, SetShReg, 0x207u, cs[4], cs[5], cs[6]); // COMPUTE_NUM_THREAD_X/Y/Z
    TrailingNop(cmdbuf, 11);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceGnmSetEsShader(u32* cmdbuf, u32 size, const u32* es, u32 modifier) {
    if (!cmdbuf || size < 0x14 || !es || (modifier & 0xfcfffc3f) || es[1]) return -1;
    const u32 rsrc1 = modifier == 0 ? es[2] : (es[2] & 0xfcfffc3f) | modifier;
    cmdbuf = SetReg(cmdbuf, SetShReg, 0xc8u, es[0], 0u);       // SPI_SHADER_PGM_LO/HI_ES
    cmdbuf = SetReg(cmdbuf, SetShReg, 0xcau, rsrc1, es[3]);    // SPI_SHADER_PGM_RSRC1/2_ES
    TrailingNop(cmdbuf, 11);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceGnmSetGsShader(u32* cmdbuf, u32 size, const u32* gs) {
    if (!cmdbuf || size < 0x1d || !gs || gs[1]) return -1;
    cmdbuf = SetReg(cmdbuf, SetShReg, 0x88u, gs[0], 0u);       // SPI_SHADER_PGM_LO/HI_GS
    cmdbuf = SetReg(cmdbuf, SetShReg, 0x8au, gs[2], gs[3]);    // SPI_SHADER_PGM_RSRC1/2_GS
    cmdbuf = SetReg(cmdbuf, SetContextReg, 0x2e5u, gs[4]);     // VGT_STRMOUT_CONFIG
    cmdbuf = SetReg(cmdbuf, SetContextReg, 0x29bu, gs[5]);     // VGT_GS_OUT_PRIM_TYPE
    cmdbuf = SetReg(cmdbuf, SetContextReg, 0x2e4u, gs[6]);     // VGT_GS_INSTANCE_CNT
    TrailingNop(cmdbuf, 11);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceGnmSetHsShader(u32* cmdbuf, u32 size, const u32* hs, u32 param4) {
    if (!cmdbuf || size < 0x1e || !hs || hs[1]) return -1;
    cmdbuf = SetReg(cmdbuf, SetShReg, 0x108u, hs[0], 0u);      // SPI_SHADER_PGM_LO/HI_HS
    cmdbuf = SetReg(cmdbuf, SetShReg, 0x10au, hs[2], hs[3]);   // SPI_SHADER_PGM_RSRC1/2_HS
    cmdbuf = SetReg(cmdbuf, SetContextReg, 0x286u, hs[5], hs[6]); // VGT_HOS_MAX/MIN_TESS_LEVEL
    cmdbuf = SetReg(cmdbuf, SetContextReg, 0x2dbu, hs[4]);     // VGT_TF_PARAM
    cmdbuf = SetReg(cmdbuf, SetContextReg, 0x2d6u, param4);    // VGT_LS_HS_CONFIG
    TrailingNop(cmdbuf, 11);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceGnmSetLsShader(u32* cmdbuf, u32 size, const u32* ls, u32 modifier) {
    if (!cmdbuf || size < 0x17 || !ls || ls[1]) return -1;
    const u32 mask = (modifier & 0xfffffc3f) == 0 ? 0xfffffc3fu : 0xfcfffc3fu;
    if (modifier & mask) return -1;
    const u32 rsrc1 = modifier == 0 ? ls[2] : (ls[2] & mask) | modifier;
    cmdbuf = SetReg(cmdbuf, SetShReg, 0x148u, ls[0], 0u);      // SPI_SHADER_PGM_LO/HI_LS
    cmdbuf = SetReg(cmdbuf, SetShReg, 0x14bu, ls[3]);          // SPI_SHADER_PGM_RSRC2_LS
    cmdbuf = SetReg(cmdbuf, SetShReg, 0x14au, rsrc1, ls[3]);   // SPI_SHADER_PGM_RSRC1_LS
    TrailingNop(cmdbuf, 11);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceGnmSetGsRingSizes(u32 esgs_ring_size, u32 gsvs_ring_size) {
    constexpr u32 MinRingSize = 0x400000, MaxRingSize = 0x800000, RingAlignment = 0x100000;
    const auto invalid = [](u32 s) { return s < MinRingSize || s > MaxRingSize || (s & (RingAlignment - 1)) != 0; };
    if (invalid(esgs_ring_size) || invalid(gsvs_ring_size)) return 0x08000000;
    // The renderer has no ES/GS ring register consumer yet; sizes are validated and dropped.
    return ORBIS_OK;
}

// Patch the flip packet in the last 64 dwords of a command buffer (prepareFlip -> lock label + PatchedFlip marker,
// plus the label/event writes the prepare packet carried), registering the EOP flip. Ported from shadPS4
// PatchFlipRequest; its asserts become INVALID_COMMAND_BUFFER returns (callers may fall back to a plain flip).
s32 PatchFlipRequest(u32* cmdbuf, u32 size_dw, u32 vo_handle, u32 buf_idx, u32 flip_mode, s64 flip_arg) {
    if (!cmdbuf || size_dw < 0x40 || buf_idx == 0xffffffffu)
        return ORBIS_GNM_ERROR_SUBMISSION_AND_FLIP_FAILED_INVALID_COMMAND_BUFFER;
    u32* tail = cmdbuf + size_dw - 64;
    std::array<u32, 7> backup{};
    std::memcpy(backup.data(), tail, sizeof(backup));
    if (backup[0] != 0xc03e1000u) return ORBIS_GNM_ERROR_SUBMISSION_AND_FLIP_FAILED_INVALID_COMMAND_BUFFER;
    const u32 kind = backup[1];
    if (kind != PrepareFlip && kind != PrepareFlipLabel && kind != PrepareFlipInterrupt &&
        kind != PrepareFlipInterruptLabel)
        return ORBIS_GNM_ERROR_SUBMISSION_AND_FLIP_FAILED_INVALID_COMMAND_BUFFER;
    if (kind == PrepareFlipLabel && (backup[2] & 3) != 0)
        return ORBIS_GNM_ERROR_SUBMISSION_AND_FLIP_FAILED_INVALID_COMMAND_BUFFER;

    const s32 flip_result =
        VideoOut::sceVideoOutSubmitEopFlip(static_cast<s32>(vo_handle), buf_idx, flip_mode, flip_arg, nullptr);
    if (flip_result != 0) {
        if (static_cast<u32>(flip_result) == 0x80290012u) return ORBIS_GNM_ERROR_SUBMISSION_AND_FLIP_FAILED_INVALID_QUEUE_FULL;
        return flip_result;
    }

    uintptr_t label_addr{};
    if (VideoOut::sceVideoOutGetBufferLabelAddress(static_cast<s32>(vo_handle), &label_addr) != 16)
        return ORBIS_GNM_ERROR_SUBMISSION_AND_FLIP_FAILED_INVALID_COMMAND_BUFFER;
    const u64 addr = (label_addr + buf_idx * sizeof(uintptr_t)) & ~0x3ull;

    // Write the buffer label, locking the surface for the EOP flip.
    tail[0] = Type3(WriteData, 4);
    tail[1] = 0x500u;
    tail[2] = u32(addr);
    tail[3] = u32(addr >> 32);
    tail[4] = 1;

    u32* nop = tail + 5;
    if (kind == PrepareFlip) {
        nop[0] = Type3(Nop, 0x3a);
        nop[1] = PatchedFlip;
        return ORBIS_OK;
    }
    if (kind == PrepareFlipLabel) {
        nop[0] = Type3(Nop, 0x35);
        nop[1] = PatchedFlip;
        u32* write_label = tail + 0x3b;
        write_label[0] = Type3(WriteData, 4);
        write_label[1] = 0x500u;
        write_label[2] = backup[2] & 0xfffffffcu;
        write_label[3] = backup[3];
        write_label[4] = backup[4];
        return ORBIS_OK;
    }
    // PrepareFlipInterrupt / PrepareFlipInterruptLabel: PatchedFlip marker, then the event write.
    nop[0] = Type3(Nop, 0x34);
    nop[1] = PatchedFlip;
    u32* write_eop = tail + 0x3a;
    write_eop[0] = Type3(EventWriteEop, 5);
    write_eop[1] = (backup[5] & 0x3f) + 0x500u + (backup[6] & 0x3f) * 0x1000;
    if (kind == PrepareFlipInterruptLabel) {
        write_eop[2] = backup[2] & 0xfffffffcu;
        write_eop[3] = (backup[3] & 0xffffu) | 0x22000000u;
        write_eop[4] = backup[4];
    } else {
        write_eop[2] = 0u;
        write_eop[3] = 0x1000000u;
        write_eop[4] = 0u;
    }
    write_eop[5] = 0u;
    return ORBIS_OK;
}

// Submit DCBs with each CCB right after its DCB (the GPU thread chain is one segment sequence, in order).
void SubmitAll(u32 count, u32* dcbs[], u32* dcb_sizes, u32* ccbs[], u32* ccb_sizes) {
    const u32 capacity = ccbs && ccb_sizes ? count * 2 : count;
    SmallVector<const u32*, 8> buffers(capacity == 0 ? 1 : capacity);
    SmallVector<u32, 8> dwords(capacity == 0 ? 1 : capacity);
    u32 n = 0;
    for (u32 i = 0; i < count; ++i) {
        buffers[n] = dcbs[i];
        dwords[n++] = dcb_sizes[i] / 4;
        if (ccbs && ccb_sizes && ccb_sizes[i] != 0) {
            buffers[n] = ccbs[i];
            dwords[n++] = ccb_sizes[i] / 4;
        }
    }
    Fastnation::GpuThread::Submit({buffers.data(), n}, {dwords.data(), n});
}

s32 PS4_SYSV_ABI sceGnmSubmitAndFlipCommandBuffers(u32 count, u32* dcb_gpu_addrs[],
                                                   u32* dcb_sizes_in_bytes, u32* ccb_gpu_addrs[],
                                                   u32* ccb_sizes_in_bytes, u32 vo_handle, u32 buf_idx,
                                                   u32 flip_mode, s64 flip_arg) {
    if (count == 0 || !dcb_gpu_addrs || !dcb_sizes_in_bytes) return ORBIS_GNM_ERROR_SUBMISSION_FAILED_INVALID_ARGUMENT;
    if (ccb_sizes_in_bytes && !ccb_gpu_addrs) return ORBIS_GNM_ERROR_SUBMISSION_FAILED_INVALID_ARGUMENT;
    for (u32 i = 0; i < count; ++i) {
        if (dcb_sizes_in_bytes[i] == 0 || dcb_sizes_in_bytes[i] > 0x3ffffc)
            return ORBIS_GNM_ERROR_SUBMISSION_FAILED_INVALID_ARGUMENT;
        if (ccb_sizes_in_bytes && ccb_sizes_in_bytes[i] > 0x3ffffc)
            return ORBIS_GNM_ERROR_SUBMISSION_FAILED_INVALID_ARGUMENT;
    }

    u32* const last = dcb_gpu_addrs[count - 1];
    const u32 last_dw = dcb_sizes_in_bytes[count - 1] / 4;
    const s32 patch = PatchFlipRequest(last, last_dw, vo_handle, buf_idx, flip_mode, flip_arg);
    if (patch == ORBIS_GNM_ERROR_SUBMISSION_AND_FLIP_FAILED_INVALID_COMMAND_BUFFER) {
        // No prepareFlip packet at the DCB tail (shadPS4 asserts here): submit anyway and queue a plain flip.
        LOG_ERROR(Lib_GnmDriver, "SubmitAndFlip: no prepareFlip packet at DCB tail, falling back to a plain flip");
        SubmitAll(count, dcb_gpu_addrs, dcb_sizes_in_bytes, ccb_gpu_addrs, ccb_sizes_in_bytes);
        VideoOut::sceVideoOutSubmitFlip(static_cast<s32>(vo_handle), static_cast<s32>(buf_idx),
                                        static_cast<s32>(flip_mode), flip_arg);
        return ORBIS_OK;
    }
    if (patch != ORBIS_OK) return patch;
    SubmitAll(count, dcb_gpu_addrs, dcb_sizes_in_bytes, ccb_gpu_addrs, ccb_sizes_in_bytes);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceGnmRequestFlipAndSubmitDone(u32* gpu_addr, u32 gpu_addr_size_in_bytes, u32 vo_handle,
                                                u32 display_buffer_index, u32 flip_mode, s64 flip_arg) {
    if (!gpu_addr || gpu_addr_size_in_bytes < 0x100) return ORBIS_GNM_ERROR_SUBMISSION_NOT_ENOUGH_RESOURCES;
    gpu_addr[0] = Type3(Nop, 0x3f);
    gpu_addr[1] = PrepareFlip;
    const s32 patch = PatchFlipRequest(gpu_addr, 0x40, vo_handle, display_buffer_index, flip_mode, flip_arg);
    if (patch != ORBIS_OK) return patch;
    const u32* buffer = gpu_addr;
    const u32 dwords = 0x40;
    Fastnation::GpuThread::Submit({&buffer, 1}, {&dwords, 1});
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceGnmSubmitCommandBuffers(u32 count, const u32* dcbs[], u32* dcb_sizes, const u32**, u32*) {
    if (!dcbs || !dcb_sizes) return 0x80d11000;
    SmallVector<u32, 64> dwords(count);
    for (u32 i = 0; i < count; ++i) dwords[i] = dcb_sizes[i] / 4;
    Fastnation::GpuThread::Submit({dcbs, count}, {dwords.data(), count});
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceGnmSubmitDone() { return ORBIS_OK; }

int PS4_SYSV_ABI sceGnmMapComputeQueue(u32 pipe_id, u32 queue_id, VAddr ring_base_addr, u32 ring_size_dw,
                                       u32* read_ptr_addr) {
    if (pipe_id >= NumComputePipes) return ORBIS_GNM_ERROR_COMPUTEQUEUE_INVALID_PIPE_ID;
    if (queue_id >= NumQueuesPerPipe) return ORBIS_GNM_ERROR_COMPUTEQUEUE_INVALID_QUEUE_ID;
    if (ring_base_addr % 256 != 0) return ORBIS_GNM_ERROR_COMPUTEQUEUE_INVALID_RING_BASE_ADDR;
    if (!std::has_single_bit(ring_size_dw)) return ORBIS_GNM_ERROR_COMPUTEQUEUE_INVALID_RING_SIZE;
    if (!read_ptr_addr || reinterpret_cast<uintptr_t>(read_ptr_addr) % 4 != 0)
        return ORBIS_GNM_ERROR_COMPUTEQUEUE_INVALID_READ_PTR_ADDR;

    std::scoped_lock lock{asc_mutex};
    for (u32 i = 0; i < NumComputeQueues; ++i) {
        if (asc_queues[i].has_value()) continue;
        asc_queues[i] = AscQueue{ring_base_addr, read_ptr_addr, ring_size_dw, pipe_id};
        asc_next_offs_dw[i] = 0;
        *read_ptr_addr = 0;
        return static_cast<int>(i + 1); // GNM vqid is 1-based; sceGnmDingDong assumes [1..64]
    }
    return ORBIS_GNM_ERROR_COMPUTEQUEUE_INTERNAL;
}

int PS4_SYSV_ABI sceGnmUnmapComputeQueue(u32 vqid) {
    if (vqid == 0) return ORBIS_OK;
    const u32 i = vqid - 1;
    std::scoped_lock lock{asc_mutex};
    if (i < NumComputeQueues) {
        asc_queues[i].reset();
        asc_next_offs_dw[i] = 0;
    }
    return ORBIS_OK;
}

void PS4_SYSV_ABI sceGnmDingDong(u32 gnm_vqid, u32 next_offs_dw) {
    if (gnm_vqid == 0) return;
    const u32 vqid = gnm_vqid - 1;
    std::scoped_lock lock{asc_mutex};
    if (vqid >= NumComputeQueues || !asc_queues[vqid].has_value()) return;
    const AscQueue queue = *asc_queues[vqid];
    u32 offs_dw = asc_next_offs_dw[vqid];
    if (next_offs_dw == offs_dw) return;

    const auto submit_span = [](const u32* ptr, u32 dwords) {
        if (dwords == 0) return;
        Fastnation::GpuThread::Submit({&ptr, 1}, {&dwords, 1});
    };
    const auto* ring = reinterpret_cast<const u32*>(queue.map_addr);
    if (next_offs_dw < offs_dw && next_offs_dw != 0) {
        // Submission split at the ring end: run the tail first, then the wrapped head below.
        submit_span(ring + offs_dw, queue.ring_size_dw - offs_dw);
        offs_dw = 0;
    }
    const u32 size_dw = (next_offs_dw ? next_offs_dw : queue.ring_size_dw) - offs_dw;
    asc_next_offs_dw[vqid] = next_offs_dw;
    submit_span(ring + offs_dw, size_dw);
    // No ASC processor consumes the ring here; report the new offset as read so ring writers can wrap.
    *queue.read_addr = next_offs_dw;
}

void PS4_SYSV_ABI sceGnmFlushGarlic() {}

int PS4_SYSV_ABI sceGnmDebugHardwareStatus() { return ORBIS_OK; }

bool PS4_SYSV_ABI sceGnmDriverCaptureInProgress() { return false; }

int PS4_SYSV_ABI sceGnmDriverTriggerCapture() { return ORBIS_GNM_ERROR_CAPTURE_RAZOR_NOT_LOADED; }

int PS4_SYSV_ABI sceGnmGetEqEventType(const Kernel::OrbisKernelEvent* ev) {
    if (!ev) return 0;
    return static_cast<int>(Kernel::sceKernelGetEventData(ev));
}

int PS4_SYSV_ABI sceGnmGetEqTimeStamp() { return ORBIS_OK; }

VAddr PS4_SYSV_ABI sceGnmGetTheTessellationFactorRingBufferBaseAddress() {
    static u64 tessellation_factors_ring_addr = ~0ull;
    if (tessellation_factors_ring_addr == ~0ull) {
        auto& address_space = Core::Memory::Instance()->GetAddressSpace();
        tessellation_factors_ring_addr = address_space.SystemReservedVirtualBase() +
                                         address_space.SystemReservedVirtualSize() - 0x10000000;
    }
    return static_cast<VAddr>(tessellation_factors_ring_addr);
}

int PS4_SYSV_ABI sceGnmLogicalCuIndexToPhysicalCuIndex() { return ORBIS_OK; }

s32 PS4_SYSV_ABI sceGnmLogicalCuMaskToPhysicalCuMask(s64, s32 logical_cu_mask) { return logical_cu_mask; }

int PS4_SYSV_ABI sceGnmDisableMipStatsReport() { return ORBIS_OK; }

int PS4_SYSV_ABI sceGnmRequestMipStatsReportAndReset() { return ORBIS_OK; }

s32 PS4_SYSV_ABI sceGnmSetupMipStatsReport(void* output_buffer, u32 size_in_bytes,
                                           u8 intervals_between_reports, u8 num_reports_before_reset,
                                           u32 mip_stats_reset_force) {
    (void)intervals_between_reports;
    (void)num_reports_before_reset;
    (void)mip_stats_reset_force;
    if (!output_buffer || (reinterpret_cast<uintptr_t>(output_buffer) & 0xffffff000000003fULL) != 0)
        return 0x80000001;
    if (size_in_bytes < 0x1040 || (size_in_bytes & 0x7ff) != 0x40) return 0x80000002;
    std::memset(output_buffer, 0, size_in_bytes);
    *static_cast<u32*>(output_buffer) = 0x40u;
    return ORBIS_OK;
}

int PS4_SYSV_ABI sceGnmSetSpiEnableSqCounters() { return ORBIS_GNM_ERROR_FAILURE; }

int PS4_SYSV_ABI sceGnmSetSpiEnableSqCountersForUnitInstance() { return ORBIS_GNM_ERROR_FAILURE; }

s32 PS4_SYSV_ABI sceGnmValidateCommandBuffers() { return ORBIS_GNM_ERROR_VALIDATION_NOT_ENABLED; }

int PS4_SYSV_ABI sceRazorCaptureCommandBuffersOnlyImmediate() { return ORBIS_GNM_ERROR_CAPTURE_FAILED_INTERNAL; }

int PS4_SYSV_ABI sceRazorCaptureCommandBuffersOnlySinceLastFlip() {
    return ORBIS_GNM_ERROR_CAPTURE_FAILED_INTERNAL;
}

int PS4_SYSV_ABI sceRazorCaptureImmediate() { return ORBIS_GNM_ERROR_CAPTURE_FAILED_INTERNAL; }

int PS4_SYSV_ABI sceRazorCaptureSinceLastFlip() { return ORBIS_GNM_ERROR_CAPTURE_FAILED_INTERNAL; }

bool PS4_SYSV_ABI sceRazorIsLoaded() { return false; }
} // namespace

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    Fastnation::GpuThread::Start();
    LIB_FUNCTION("b0xyllnVY-I", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmAddEqEvent);
    LIB_FUNCTION("b08AgtPlHPg", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmAreSubmitsAllowed);
    LIB_FUNCTION("qpGITzPE+Zc", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmDebugHardwareStatus);
    LIB_FUNCTION("PVT+fuoS9gU", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmDeleteEqEvent);
    LIB_FUNCTION("bX5IbRvECXk", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmDingDong);
    LIB_FUNCTION("HHo1BAljZO8", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmDisableMipStatsReport);
    LIB_FUNCTION("nF6bFRUBRAU", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmDispatchInitDefaultHardwareState);
    LIB_FUNCTION("Idffwf3yh8s", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmDrawInitDefaultHardwareState);
    LIB_FUNCTION("0H2vBYbTLHI", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmDrawInitDefaultHardwareState200);
    LIB_FUNCTION("TLV4mswiZ4A", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmDriverCaptureInProgress);
    LIB_FUNCTION("d88anrgNoKY", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmDriverTriggerCapture);
    LIB_FUNCTION("iBt3Oe00Kvc", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmFlushGarlic);
    LIB_FUNCTION("UoYY0DWMC0U", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmGetEqEventType);
    LIB_FUNCTION("H7-fgvEutM0", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmGetEqTimeStamp);
    LIB_FUNCTION("ln33zjBrfjk", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmGetTheTessellationFactorRingBufferBaseAddress);
    LIB_FUNCTION("1qXLHIpROPE", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmInsertWaitFlipDone);
    LIB_FUNCTION("7qZVNgEu+SY", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmInsertPopMarker);
    LIB_FUNCTION("W1Etj-jlW7Y", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmInsertPushMarker);
    LIB_FUNCTION("jiItzS6+22g", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmInsertSetMarker);
    LIB_FUNCTION("jg33rEKLfVs", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmIsUserPaEnabled);
    LIB_FUNCTION("26PM5Mzl8zc", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmLogicalCuIndexToPhysicalCuIndex);
    LIB_FUNCTION("RU74kek-N0c", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmLogicalCuMaskToPhysicalCuMask);
    LIB_FUNCTION("29oKvKXzEZo", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmMapComputeQueue);
    LIB_FUNCTION("gObODli-OH8", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmRequestFlipAndSubmitDone);
    LIB_FUNCTION("f85orjx7qts", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmRequestMipStatsReportAndReset);
    LIB_FUNCTION("KXltnCwEJHQ", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmSetCsShader);
    LIB_FUNCTION("FUHG8sQ3R58", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmSetEsShader);
    LIB_FUNCTION("jtkqXpAOY6w", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmSetGsRingSizes);
    LIB_FUNCTION("UJwNuMBcUAk", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmSetGsShader);
    LIB_FUNCTION("VJNjFtqiF5w", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmSetHsShader);
    LIB_FUNCTION("vckdzbQ46SI", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmSetLsShader);
    LIB_FUNCTION("bQVd5YzCal0", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmSetPsShader);
    LIB_FUNCTION("0O3xxFaiObw", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmSetSpiEnableSqCounters);
    LIB_FUNCTION("lN7Gk-p9u78", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmSetSpiEnableSqCountersForUnitInstance);
    LIB_FUNCTION("+xuDhxlWRPg", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmSetupMipStatsReport);
    LIB_FUNCTION("gAhCn6UiU4Y", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmSetVsShader);
    LIB_FUNCTION("xbxNatawohc", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmSubmitAndFlipCommandBuffers);
    LIB_FUNCTION("zwY0YV91TTI", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmSubmitCommandBuffers);
    LIB_FUNCTION("yvZ73uQUqrk", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmSubmitDone);
    LIB_FUNCTION("ArSg-TGinhk", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmUnmapComputeQueue);
    LIB_FUNCTION("iCO804ZgzdA", "libSceGnmDriver", 1, "libSceGnmDriver", sceGnmValidateCommandBuffers);
    LIB_FUNCTION("xeTLfxVIQO4", "libSceGnmDriver", 1, "libSceGnmDriver", sceRazorCaptureCommandBuffersOnlyImmediate);
    LIB_FUNCTION("9thMn+uB1is", "libSceGnmDriver", 1, "libSceGnmDriver", sceRazorCaptureCommandBuffersOnlySinceLastFlip);
    LIB_FUNCTION("u9YKpRRHe-M", "libSceGnmDriver", 1, "libSceGnmDriver", sceRazorCaptureImmediate);
    LIB_FUNCTION("4UFagYlfuAM", "libSceGnmDriver", 1, "libSceGnmDriver", sceRazorCaptureSinceLastFlip);
    LIB_FUNCTION("f33OrruQYbM", "libSceGnmDriver", 1, "libSceGnmDriver", sceRazorIsLoaded);
}
} // namespace Libraries::GnmDriver
