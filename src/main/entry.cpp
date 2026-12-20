// SPDX-License-Identifier: GPL-2.0-or-later
#include "main/api.h"
#include "main/cpu.h"
#include "main/host.h"
#include "main/config.h"
#include "orbis/common/elf_info.h"
#include "orbis/common/path_util.h"
#include "orbis/common/ntapi.h"
#include "orbis/common/util.h"
#include "orbis/core/address_space.h"
#include "orbis/core/cpu_patches.h"
#include "orbis/core/aerolib/stubs.h"
#include "orbis/core/emulator_settings.h"
#include "orbis/core/file_sys/fs.h"
#include "orbis/internals/libs.h"
#include "orbis/core/linker.h"
#include "patches/extras.h"
#include "debug/live_boom.h"
#include "debug/live_debug.h"
#include "patches/deadnation_patches.h"
#include "patches/memory_patcher.h"
#include "present/window.h"
#include "input/deadnation_bindings.h"
#include "gpu/gpu_thread.h"
#ifndef _WIN32
#include "gpu/buffers.h"
#include "debug/s4_trace.h"
#endif
#include "gpu/shaders/shader_cache.h"
#include <format>
#include <stdexcept>
#include <array>
#include <atomic>
#include <csignal>
#include <cstdlib>
#ifndef _WIN32
#include <fstream>
#endif
#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#endif

namespace {
#ifdef _WIN32
// Crash dumps: _fastnation_\FASTNATION-crash-<date>_<time>.dmp whenever the process dies of an error: an exception nothing handled, abort
// and std::terminate (SIGABRT; the renderer's ASSERTs abort with no dialog), an invalid CRT parameter, a pure virtual
// call. Threads, their stacks and the memory they point at, not the gigabytes of guest memory: small enough to attach
// to an issue. Written by a thread of its own (the failing one may have no stack left), once.
wchar_t crash_dir[MAX_PATH]{};
std::filesystem::path crash_log;
std::atomic<bool> crash_dumped{false};
wchar_t crash_file[64]{};
// Resolved at startup, not imported: Defender's ML reads a MiniDumpWriteDump import as credential dumping (#124).
decltype(&MiniDumpWriteDump) write_minidump{};
struct CrashJob {
    EXCEPTION_POINTERS* info;
    DWORD thread;
};
DWORD WINAPI WriteCrashDumpThread(void* param) {
    const auto* job = static_cast<const CrashJob*>(param);
    if (!write_minidump) return crash_file[0] = 0, 1;
    SYSTEMTIME t;
    GetLocalTime(&t);
    swprintf(crash_file, std::size(crash_file), L"FASTNATION-crash-%04u-%02u-%02u_%02u-%02u-%02u.dmp", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
             t.wSecond);
    wchar_t path[MAX_PATH];
    swprintf(path, std::size(path), L"%ls\\%ls", crash_dir, crash_file);
    const HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return crash_file[0] = 0, 1;
    MINIDUMP_EXCEPTION_INFORMATION ex{job->thread, job->info, FALSE};
    const auto type = MINIDUMP_TYPE(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithUnloadedModules |
                                    MiniDumpWithProcessThreadData);
    const BOOL ok = write_minidump(GetCurrentProcess(), GetCurrentProcessId(), f, type, job->info ? &ex : nullptr, nullptr, nullptr);
    CloseHandle(f);
    if (!ok) crash_file[0] = 0;
    return 0;
}
// `why` names the path in fastnation.log; without exception pointers the calling thread's context stands in for them.
void WriteCrashDump(EXCEPTION_POINTERS* info, const char* why, DWORD timeout = 60000) {
    if (!crash_dir[0] || crash_dumped.exchange(true)) return;
    CONTEXT context{};
    EXCEPTION_RECORD record{};
    EXCEPTION_POINTERS here{&record, &context};
    if (!info) {
        RtlCaptureContext(&context);
        record.ExceptionCode = 0xE0000001;  // "no exception": abort, terminate, CRT check
        record.ExceptionAddress = reinterpret_cast<void*>(context.Rip);
        info = &here;
    }
    CrashJob job{info, GetCurrentThreadId()};
    if (const HANDLE h = CreateThread(nullptr, 1 << 20, WriteCrashDumpThread, &job, 0, nullptr)) {
        WaitForSingleObject(h, timeout);
        CloseHandle(h);
    }
    try {
        char name[64]{};
        for (size_t i = 0; i < std::size(name) - 1 && crash_file[i]; ++i) name[i] = char(crash_file[i]);
        Fastnation::TryLog(std::format("Crash ({}): {}", why, name[0] ? name : "no dump written"));
        Fastnation::FlushLog(crash_log);
    } catch (...) {
    }
}
void OnAbort(int) { WriteCrashDump(nullptr, "abort or std::terminate"); }
void OnInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t) {
    WriteCrashDump(nullptr, "invalid CRT parameter");
    std::abort();
}
void OnPureCall() {
    WriteCrashDump(nullptr, "pure virtual call");
    std::abort();
}

const Core::Module* crashed_guest{};  // the guest module of a ReportGuestCrash fault
// The error mode below hides Windows' crash dialog, so without this a crash closes the game silently.
LONG WINAPI ReportUnhandledCrash(EXCEPTION_POINTERS* info) {
    WriteCrashDump(info, "unhandled exception");
    const auto* record = info->ExceptionRecord;
    const auto address = reinterpret_cast<uintptr_t>(record->ExceptionAddress);
    std::string where = std::format("{:#x}", address);
    HMODULE module{};
    char path[MAX_PATH]{};  // narrow and non-throwing: only the module's file name is shown
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(record->ExceptionAddress), &module) &&
        GetModuleFileNameA(module, path, MAX_PATH)) {
        const char* name = path;
        for (const char* c = path; *c; ++c)
            if (*c == '\\' || *c == '/') name = c + 1;
        where = std::format("{}+{:#x}", name, address - reinterpret_cast<uintptr_t>(module));
    } else if (crashed_guest) {
        where = std::format("{}+{:#x}", crashed_guest->name, address - crashed_guest->GetBaseAddress());  // EBOOT VA: 0x01000000 + offset
    }
    std::string text = std::format("Crash: exception {:#010x} at {}", static_cast<u32>(record->ExceptionCode), where);
    if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2)
        text += std::format(" ({} {:#x})", record->ExceptionInformation[0] ? "writing" : "reading",
                            record->ExceptionInformation[1]);
    Fastnation::TryLog(text);  // the dialog's text, kept in the log
    if (crash_file[0]) {
        char name[64]{};
        for (size_t i = 0; i < std::size(name) - 1 && crash_file[i]; ++i) name[i] = char(crash_file[i]);
        text += std::format("\n\nCrash dump: _fastnation_\\{} (attach it to an issue).", name);
    }
    text += "\n\nIf it happens while the game starts, make sure the Windows pagefile is enabled (system managed).";
    ShowFatalError(text.c_str());
    return EXCEPTION_EXECUTE_HANDLER; // ends the process
}
#endif

thread_local std::basic_string<FastnationPathChar> last_error;
std::filesystem::path validation_log;
void ObserveRuntimeImport(const char* name, const char* nid, void* caller) {
    const std::string_view function(name);
    if (function.starts_with("sceGnm") || function.starts_with("sceVideoOut")) {
        Fastnation::Log(std::format("RUNTIME_GRAPHICS_BOUNDARY {} [{}] caller={:#x}", name, nid,
                             reinterpret_cast<uintptr_t>(caller)));
        Fastnation::FlushLog(validation_log);
#ifdef _WIN32
        ExitProcess(2);
#else
        Fastnation::ExitImmediately(2);
#endif
    }
}
void StoreError(const char* error) {
#ifdef _WIN32
    const int size = MultiByteToWideChar(CP_UTF8, 0, error, -1, nullptr, 0);
    if (!size) { last_error = L"Runtime initialization failed"; return; }
    last_error.resize(static_cast<size_t>(size));
    MultiByteToWideChar(CP_UTF8, 0, error, -1, last_error.data(), size);
    last_error.resize(static_cast<size_t>(size - 1));
#else
    last_error = error;
#endif
}
}

const FastnationPathChar* FastnationLastError() { return last_error.c_str(); }

#ifdef _WIN32
void Fastnation::ReportGuestCrash(EXCEPTION_POINTERS* info) {
    crashed_guest = Common::Singleton<Core::Linker>::Instance()->FindByAddress(reinterpret_cast<VAddr>(info->ExceptionRecord->ExceptionAddress));
    if (!crashed_guest) return;
    ReportUnhandledCrash(info);
    TerminateProcess(GetCurrentProcess(), info->ExceptionRecord->ExceptionCode);
}
#endif

void Fastnation::ReportGraphicsFailure(std::string_view kind, std::string_view reason) {
    try {
        const auto line = std::format("{} (closing): {}\n", kind, reason);
        const auto path = PortDirectory() / "fastnation.log";
        // Save the reason even if another thread is holding the log mutex.
#ifdef _WIN32
        const auto file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            DWORD written;
            WriteFile(file, line.data(), DWORD(line.size()), &written, nullptr);
            CloseHandle(file);
        }
#else
        std::ofstream file(path, std::ios::app | std::ios::binary);
        file.write(line.data(), line.size());
#endif
    } catch (...) {}
#ifdef _WIN32
    // The graphics watchdog bounds the wait. Keep the reporting thread's context alive until the writer finishes.
    WriteCrashDump(nullptr, "graphics failure", INFINITE);
#endif
}

int FastnationRun(const FastnationPathChar* executable_directory, const FastnationPathChar* game_directory, uint32_t flags) {
    using namespace Fastnation;
    std::filesystem::path log_path;
    last_error.clear();
    try {
        if (!executable_directory || !game_directory ||
            (flags != 0 && flags != FastnationInspect && flags != FastnationValidateRuntime))
            throw std::runtime_error("Invalid runtime arguments");
        const auto game = std::filesystem::absolute(game_directory);
        if (flags == 0 && !std::filesystem::is_regular_file(game / "eboot.bin")) {
            // A packaged game is only looked for when there is no eboot.bin.
            std::error_code error;
            const auto packaged = std::ranges::any_of(std::filesystem::directory_iterator(game, error), [](const auto& entry) {
#ifdef _WIN32
                return _wcsicmp(entry.path().extension().c_str(), L".fpkg") == 0;
#else
                return Common::ToLower(entry.path().extension().string()) == ".fpkg";
#endif
            });
            Window::ReportStartupError(packaged ? Window::StartupError::Packaged : Window::StartupError::NoGame);
        }
        const auto app = PreparePortDirectory(game);
        log_path = app / "fastnation.log";
        // The processes this one starts again (after a crash, a settings change) get no --debug: the variable carries the mode.
        if (DebugEnabled()) {
#ifdef _WIN32
            SetEnvironmentVariableA("FASTNATION_DEBUG", DebugLevel() == 2 ? "2" : "1");
#else
            setenv("FASTNATION_DEBUG", DebugLevel() == 2 ? "2" : "1", 1);
#endif
        }
        if (DebugEnabled()) FlushLog(log_path); // debug lines are written through from here on
        if (DebugEnabled()) Log(std::format("FASTNATION Orbis runtime initialization; debug mode {}", DebugLevel()));
#ifdef _WIN32
        Common::NtApi::Initialize();
#endif
        Log(Cpu::Describe());
#ifdef _WIN32
        SetErrorMode(GetErrorMode() | SEM_NOGPFAULTERRORBOX);
        SetUnhandledExceptionFilter(ReportUnhandledCrash);
        swprintf(crash_dir, std::size(crash_dir), L"%ls", log_path.parent_path().wstring().c_str());
        crash_log = log_path;
        write_minidump = reinterpret_cast<decltype(&MiniDumpWriteDump)>(GetProcAddress(LoadLibraryW(L"dbghelp.dll"), "MiniDumpWriteDump"));
        std::signal(SIGABRT, OnAbort);
        _set_invalid_parameter_handler(OnInvalidParameter);
        _set_purecall_handler(OnPureCall);
#endif
        auto config = LoadConfig(app / PortDir::Settings / "config.cfg");
        Extras::LoadFromConfig(config);
        GpuThread::Configure(config);
        if (UsesTemporalAA(config) && config.msaa != 1)
            Log("Temporal AA: MSAA is forced to 1x (the saved MSAA choice is kept)");
        if (config.anti_aliasing == AntiAliasing::Dlss) {
            const auto [render_w, render_h] = RenderSize(config);
            Log(std::format("DLSS: renders at {}x{}, output {}x{} (perf quality {})", render_w, render_h,
                            Resolutions[config.resolution].width, Resolutions[config.resolution].height, NgxPerfQuality(config)));
        }
        if (DebugEnabled()) Log(std::format("Configuration: {} at {:.2f} fps, skip intro {}, skip videos {}, mode {}",
                        Resolutions[config.resolution].name, GameFrameRate(config.fps), config.skip_intro, config.skip_videos,
                        static_cast<int>(config.display_mode)));
        // By Common::FS::PathType; data this game does not use stays under the guest home, which nothing creates (its
        // sys_modules and custom_modules are only looked up for user-provided modules).
        const auto home = std::filesystem::path(PortDir::Home);
        const std::array<std::filesystem::path, size_t(Common::FS::PathType::Count)> paths{PortDir::Settings, PortDir::Dumps,
            PortDir::Screenshots, PortDir::ShaderCache, home / "temp", home / "data", home / "sys_modules", home / "download",
            PortDir::Dumps, home / "cheats", home / "patches", home / "game_data", home / "custom_trophy",
            std::filesystem::path(PortDir::Settings) / "custom_configs", home / "cache", home / "fonts", home / "trophy",
            home, home / "custom_modules", home / "licenses", PortDir::Saves};
        for (size_t i = 0; i < paths.size(); ++i) Common::FS::SetUserPath(static_cast<Common::FS::PathType>(i), app / paths[i]);
        EmulatorSettings.SetSysModulesDir(app / home / "sys_modules");
        EmulatorSettings.SetHomeDir(app / home);
        const unsigned arena = VideoArenaHighByte(config);
        EmulatorSettings.SetExtraDmemInMBytes(CalculateExtraDmemMb(arena)); // Video Arena enlarged by the patches (1:1 over base)
        if (DebugEnabled()) Log(std::format("Video Arena 1:1 DMEM alignment: extra {} MiB allocated (Base 1280 MiB -> Total Arena {} MiB)",
                        CalculateExtraDmemMb(arena), arena * 16));
        Common::ElfInfo::Instance().Initialize(game);
        EbootVersion eboot_version = EbootVersion::Unsupported;
        if (flags == 0) {
            eboot_version = IdentifyEboot(game / "eboot.bin");
            if (eboot_version == EbootVersion::Unsupported) Window::ReportStartupError(Window::StartupError::WrongVersion);
            if (DebugEnabled()) Log(std::format("Eboot version identified: {}", static_cast<int>(eboot_version)));
            // No launch session: the port crashes often while it is brought up, and a crash must not ask anything next run.
        }
        // Unpatched Dead Nation presents every second vblank (sceVideoOutSetFlipRate(1)).
        const bool dead_nation = eboot_version == EbootVersion::DeadNationCusa00236 || eboot_version == EbootVersion::DeadNationCusa00176;
        EmulatorSettings.SetVblankFrequency(dead_nation && config.fps == 30 ? 60 : config.fps);
        bool early_window = false;
#ifdef _WIN32
        // Create the NGX-capable Vulkan device before the guest reserves its address space.
        // NVIDIA's Windows ICD can fail in vkCreateDevice with NVX_binary_import after that reservation.
        early_window = flags == 0 && UsesNgx(config);
        if (early_window) {
            // Keep the guest within the renderer's 32 GiB mirror. The NVIDIA driver reserves tens of GB for CUDA from
            // 0x200000000, at a moment of its choosing, which put the guest heap above 32 GiB and lost the device.
            // Hold this range as placeholders during Vulkan startup; Orbis adopts them, so it is never free meanwhile.
            constexpr uintptr_t limit = 1ull << 35;
            for (uintptr_t addr = 0x80000000; addr < limit;) {
                MEMORY_BASIC_INFORMATION region{};
                if (!VirtualQuery(reinterpret_cast<const void*>(addr), &region, sizeof(region))) break;
                const auto end = std::min(limit, reinterpret_cast<uintptr_t>(region.BaseAddress) + region.RegionSize);
                const uintptr_t base = (addr + 0xffff) & ~uintptr_t(0xffff), top = end & ~uintptr_t(0xffff);  // allocation granularity
                if (region.State == MEM_FREE && top > base &&
                    VirtualAlloc2(GetCurrentProcess(), reinterpret_cast<void*>(base), top - base, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0))
                    Core::early_placeholders.emplace_back(base, top - base);
                addr = end;
            }
            Window::Open(config);
        }
#endif
        auto* mounts = Common::Singleton<Core::FileSys::MntPoints>::Instance();
        mounts->Mount(game, "/app0", true);
        mounts->Mount(game, "/hostapp", true);
        Common::Singleton<Core::FileSys::HandleTable>::Instance()->CreateStdHandles();
        auto* linker = Common::Singleton<Core::Linker>::Instance();
        Libraries::InitHLELibs(&linker->GetHLESymbols());
        if (flags == 0) {
            // The JIT's shaders and pipelines persist in the shader cache, so a later run skips their translation.
            // FASTNATION_NO_SHADER_CACHE (debug.ps1 -GpuAv) turns it off.
            if (!std::getenv("FASTNATION_NO_SHADER_CACHE")) Gpu::ShaderCache::Instance().Configure(app / PortDir::ShaderCache);
            if (!early_window) Window::Open(config);
#ifndef _WIN32
            if (S4::enabled) S4::Install();
            GuestMemory::Install();
#endif
        }
#ifdef _WIN32
        Core::WindowsGuestRedZoneProtection::SetActiveMode(WindowsGuestRedZoneProtectionMode::StaticPatching);
#endif
        if (linker->LoadModule(game / "eboot.bin") != 0) throw std::runtime_error("Cannot load eboot.bin");
        if (flags == 0) {  // only Dead Nation gets here: other eboots stopped at the window above
            Core::Module& eboot = *linker->GetModule(0);
            Input::DeadNation::Enable();
            ApplyDeadNationPatches(eboot, config, eboot_version);
            LogUpscalerLibraries();
            if (DebugEnabled()) {  // tools/dnscope's live support and the boom detector: debug runs only
                LiveDebug::Install(eboot, eboot.GetBaseAddress());
                LiveBoom::Install(eboot.GetBaseAddress());
            }
        }
        for (const auto* name : {"libc.prx", "libSceFios2.prx"})
            if (linker->LoadModule(game / "sce_module" / name) < 0)
                throw std::runtime_error(std::string("Cannot load game module") + " · " + name);
        // No system module ships with the Port: Linker::Execute maps libSceLibcInternal only from a user-provided
        // sys_modules directory and otherwise registers the HLE implementation.
        for (s32 i = 0; const auto* module = linker->GetModule(i); ++i)
            if (DebugEnabled()) Log(std::format("Mapped {} base={:#x} entry={:#x}", module->name,
                            module->GetBaseAddress(), module->GetEntryAddress()));
        linker->RelocateAllImports();
        linker->PrepareStaticTls();
        const auto graphics_import = [](const auto& symbol) {
            return symbol.library == "libSceGnmDriver" || symbol.library == "libSceVideoOut";
        };
        const auto pending_graphics = std::ranges::count_if(linker->UnresolvedImports(), graphics_import);
        if (DebugEnabled()) {
#ifdef _WIN32
            Log(std::format("Registered Orbis symbols: {}; pending graphics imports: {}; upstream runtime fallbacks: {}; Windows TCB slot: {}",
                            linker->GetHLESymbols().GetSize(), pending_graphics,
                            linker->UnresolvedImports().size() - pending_graphics, Core::GetTcbKey()));
#else
            Log(std::format("Registered Orbis symbols: {}; pending graphics imports: {}; upstream runtime fallbacks: {}",
                            linker->GetHLESymbols().GetSize(), pending_graphics,
                            linker->UnresolvedImports().size() - pending_graphics));
#endif
        }
        for (const auto& symbol : linker->UnresolvedImports())
            if (DebugEnabled()) Log(std::format("{} {} [{}] library={} module={}",
                            graphics_import(symbol) ? "PENDING_GRAPHICS" : "UPSTREAM_FALLBACK", symbol.nidName,
                            symbol.name, symbol.library, symbol.module));
        if (flags & FastnationInspect) {
            FlushLog(log_path);
            return 0;
        }
        FlushLog(log_path);
        if (flags & FastnationValidateRuntime) {
            validation_log = log_path;
            Core::AeroLib::SetStubObserver(ObserveRuntimeImport);
        }
        static const std::vector<std::string> args{"/app0/eboot.bin"}; // the guest main thread keeps a reference
        linker->Execute(args);
        if (flags & FastnationValidateRuntime) {
#ifdef _WIN32
            Sleep(INFINITE);
#else
            for (;;) pause();
#endif
        }
        Window::RunEventLoop(log_path, game);
    } catch (const std::exception& error) {
        EndLaunch(); // reported to the user: not a crash
        std::string message = std::string("Error starting the game") + "\n\n" + error.what();
        Log(std::string("STARTUP: ") + error.what());
        if (!log_path.empty()) {
            try { FlushLog(log_path); } catch (...) { message += "\n" + std::string("Could not write fastnation.log."); }
        }
        StoreError(message.c_str());
        return 1;
    } catch (...) {
        EndLaunch();
        StoreError("Unexpected error starting the game");
        return 1;
    }
}
