// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
#include "debug/debug.h" // the FASTNATION_DEBUG gate, for everything that includes the host header

namespace Fastnation {
#ifdef _WIN32
inline constexpr auto ExecutableName = L"fastnation.exe";
[[gnu::always_inline]] inline auto ThreadId() { return GetCurrentThreadId(); }
inline void LocalTime(std::tm& tm, std::time_t now) { localtime_s(&tm, &now); }
#else
inline constexpr auto ExecutableName = "fastnation";
inline auto ThreadId() { return static_cast<std::uint32_t>(gettid()); }
inline void LocalTime(std::tm& tm, std::time_t now) { localtime_r(&now, &tm); }
#endif
bool ReplaceFile(const std::filesystem::path& source, const std::filesystem::path& destination);
[[noreturn]] void ExitImmediately(int status);
// Port directory beside eboot.bin and its folders, each created by its first writer. The logs and diagnostic recordings
// (fastnation.log, frames-*.bin, video traces) are files in the Root itself; everything a debug run dumps goes under Dumps.
namespace PortDir {
inline constexpr const char *Root = "_fastnation_", *Settings = "settings", *ShaderCache = "shader_cache", *Saves = "saves",
                            *Screenshots = "screenshots", *Dumps = "dumps", *Home = "guest_home";
}
std::filesystem::path ExecutableDirectory();
// The upscaler libraries a release ships, in _fastnation_/dlls beside the executable or the AppImage (where the updater
// installs them; an AppImage runs from a temporary mount).
inline std::filesystem::path DllDirectory() {
#ifndef _WIN32
    if (const char* image = std::getenv("APPIMAGE"); image && *image) return std::filesystem::path(image).parent_path() / PortDir::Root / "dlls";
#endif
    return ExecutableDirectory() / PortDir::Root / "dlls";
}
// Port directory of the game, with its settings and logs folders.
std::filesystem::path PreparePortDirectory(const std::filesystem::path& game);
const std::filesystem::path& PortDirectory();
// Persistent session phase. True: the previous run died before the menu; acknowledge with EndLaunch().
bool BeginLaunchSession(const std::filesystem::path& port);
void MarkLaunchReady();
void EndLaunch(); // orderly exit or acknowledged startup error, safe from any thread
std::vector<unsigned char> ReadFile(const std::filesystem::path& path);
std::string HostError(std::string_view action);
// Cold: paths that log are laid out away from the hot code that branches to them.
[[gnu::cold]] void Log(std::string_view message);
// Log for the crash handler: gives up after ~50 ms instead of waiting on a lock the crashed thread may hold itself.
[[gnu::cold]] void TryLog(std::string_view message);
[[gnu::cold]] void FlushLog(const std::filesystem::path& path);
// Persists the failure reason and captures a Windows dump under the graphics shutdown watchdog.
[[gnu::cold]] void ReportGraphicsFailure(std::string_view kind, std::string_view reason);
#ifdef _WIN32
// On a guest thread, a fault nothing handled: if it is in guest code, dump, log and dialog, then ends the process. Guest frames
// carry no unwind data, so the dispatcher never reaches the unhandled exception filter from them (silent exit, log unflushed).
[[gnu::cold]] void ReportGuestCrash(EXCEPTION_POINTERS* info);
#endif
}
