// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "orbis/common/assert.h"
#include "orbis/common/util.h"
#include "orbis/logging/log.h"
#include "orbis/internals/kernel/kernel.h"
#include "orbis/internals/kernel/posix_error.h"
#include "orbis/internals/kernel/threads/pthread.h"
#include "orbis/internals/libs.h"
#include "orbis/core/linker.h"
#include "orbis/core/tls.h"

namespace Libraries::Kernel {

static std::shared_mutex RtldLock;

Core::Tcb* TcbCtor(Pthread* thread, int initial) {
    std::scoped_lock lk{RtldLock};

    auto* linker = Common::Singleton<Core::Linker>::Instance();
    auto* addr_out = linker->AllocateTlsForThread(initial);
    ASSERT_MSG(addr_out, "Unable to allocate guest TCB");

    // Initialize allocated memory and allocate DTV table.
    const u32 num_dtvs = linker->MaxTlsIndex();
    const auto static_tls_size = linker->StaticTlsSize();
    auto* dtv_table = new Core::DtvEntry[num_dtvs + 2]{};

    // Initialize thread control block
    u8* addr = reinterpret_cast<u8*>(addr_out);
    auto* tcb = reinterpret_cast<Core::Tcb*>(addr + static_tls_size);
    memset(addr_out, 0, static_tls_size);
    tcb->tcb_self = tcb;
    tcb->tcb_dtv = dtv_table;

    // Dtv[0] is the generation counter. libkernel puts their number into dtv[1]
    dtv_table[0].counter = linker->GenerationCounter();
    dtv_table[1].counter = num_dtvs;

    // Copy init image of main module.
    auto* module = linker->GetModule(0);
    u8* dest = reinterpret_cast<u8*>(addr + static_tls_size - module->tls.offset);

    if (module->tls.image_size != 0) {
        if (module->tls.image_virtual_addr != 0) {
            const u8* src = reinterpret_cast<const u8*>(module->tls.image_virtual_addr);
            memcpy(dest, src, module->tls.init_image_size);
        }
        ASSERT_MSG(module->tls.modid > 0 && module->tls.modid <= num_dtvs);
        tcb->tcb_dtv[module->tls.modid + 1].pointer = dest;
    }

    if (tcb) {
        tcb->tcb_thread = thread;
        tcb->tcb_fiber = nullptr;
    }
    return tcb;
}

void TcbDtor(Core::Tcb* oldtls) {
    std::scoped_lock lk{RtldLock};
    auto* dtv_table = oldtls->tcb_dtv;

    auto* linker = Common::Singleton<Core::Linker>::Instance();
    const u32 max_tls_index = linker->MaxTlsIndex();
    const u32 num_dtvs = dtv_table[1].counter;
    ASSERT_MSG(num_dtvs <= max_tls_index, "Out of bounds DTV access");

    const u32 static_tls_size = linker->StaticTlsSize();
    u8* tls_base = (u8*)oldtls - static_tls_size;

    for (int i = 1; i < static_cast<int>(num_dtvs); i++) {
        u8* dtv_ptr = dtv_table[i + 1].pointer;
        if (dtv_ptr && (dtv_ptr < tls_base || (const u8*)oldtls < dtv_ptr)) {
            linker->FreeTlsForNonPrimaryThread(dtv_ptr);
        }
    }
    delete[] dtv_table;

    linker->FreeTlsForNonPrimaryThread(tls_base);
}

struct TlsIndex {
    u64 ti_module;
    u64 ti_offset;
};

void* PS4_SYSV_ABI __tls_get_addr(TlsIndex* index) {
    auto* linker = Common::Singleton<Core::Linker>::Instance();
    return linker->TlsGetAddr(index->ti_module, index->ti_offset);
}

// Guest context switching is not implemented; the runtime that owns guest signal
// frames never calls these successfully on hardware either outside the guest libc.
s32 PS4_SYSV_ABI __Ux86_64_setcontext(void* /*ucp*/) {
    LOG_ERROR(Lib_Kernel, "__Ux86_64_setcontext: guest context switching not implemented");
    *Kernel::__Error() = POSIX_ENOSYS;
    return -1;
}

s32 PS4_SYSV_ABI sigreturn(void* /*scf*/) {
    LOG_ERROR(Lib_Kernel, "sigreturn: not implemented");
    *Kernel::__Error() = POSIX_ENOSYS;
    return -1;
}

s32 PS4_SYSV_ABI _is_signal_return(void* /*addr*/) {
    return 0;
}

// Same rationale as the libSceLibcInternal __cxa_finalize: nothing is tracked
// and modules are never unloaded, so there are no destructors to run.
s32 PS4_SYSV_ABI __pthread_cxa_finalize(void* /*dso*/) {
    return 0;
}

void* PS4_SYSV_ABI __elf_phdr_match_addr(void* addr) {
    if (addr == nullptr) {
        return nullptr;
    }
    auto* linker = Common::Singleton<Core::Linker>::Instance();
    if (linker == nullptr) {
        return nullptr;
    }

    const u64 target = reinterpret_cast<u64>(addr);
    Core::Module* module = linker->FindByAddress(target);
    if (module == nullptr) {
        return nullptr;
    }

    const auto phdrs = module->elf.GetProgramHeader();
    const u64 base = module->GetBaseAddress();
    const u64 phoff = module->elf.GetElfHeader().e_phoff;

    u64 table_vaddr = 0;
    for (const auto& ph : phdrs) {
        if (ph.p_type == PT_LOAD && phoff >= ph.p_offset &&
            phoff < ph.p_offset + ph.p_filesz) {
            table_vaddr = ph.p_vaddr + (phoff - ph.p_offset);
            break;
        }
    }
    if (table_vaddr == 0) {
        return nullptr;
    }

    for (size_t i = 0; i < phdrs.size(); i++) {
        const auto& ph = phdrs[i];
        if (ph.p_type != PT_LOAD) {
            continue;
        }
        if (target >= base + ph.p_vaddr && target < base + ph.p_vaddr + ph.p_memsz) {
            return reinterpret_cast<void*>(base + table_vaddr +
                                           i * sizeof(elf_program_header));
        }
    }
    return nullptr;
}

void RegisterRtld(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("vNe1w4diLCs", "libkernel", 1, "libkernel", __tls_get_addr);
    LIB_FUNCTION("OjWstbIRPUo", "libkernel", 1, "libkernel", __Ux86_64_setcontext);
    LIB_FUNCTION("kbw4UHHSYy0", "libkernel", 1, "libkernel", __pthread_cxa_finalize);
    LIB_FUNCTION("crb5j7mkk1c", "libkernel", 1, "libkernel", _is_signal_return);
    LIB_FUNCTION("mo0bFmWppIw", "libkernel", 1, "libkernel", sigreturn);
    LIB_FUNCTION("Fjc4-n1+y2g", "libkernel", 1, "libkernel", __elf_phdr_match_addr);
}

} // namespace Libraries::Kernel
