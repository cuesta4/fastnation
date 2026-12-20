// SPDX-License-Identifier: GPL-2.0-or-later
#include "main/api.h"
#include "main/host.h"
#include "ui/game_language.h"
#include <cstdio>
#include <stdexcept>
#include <cstdlib>
#ifdef _WIN32
#ifdef FASTNATION_EXE_ICON
#include "exe_icon.h"
#endif
#ifdef FASTNATION_RELEASE_TAG
#include "main/update.h"
#include "present/window.h"
#endif
#include <shellapi.h>
#include <SDL3/SDL.h>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
#else
#include <SDL3/SDL.h>
#include "present/window.h"

int main(int count, char** args) {
    // The legacy AMD Vulkan layer can hide RADV unless asked for it before Vulkan starts.
    setenv("AMD_VULKAN_ICD", "RADV", 0);
#endif
    bool inspect{};
    bool validate_runtime{};
#ifdef _WIN32
    HANDLE parent{}, cancel{}, ready{};
    constexpr auto inspect_option = L"--inspect", validate_option = L"--validate-runtime", game_dir_option = L"--game-dir",
                   debug_option = L"--debug", deep_debug_option = L"--debug=2";
    constexpr auto usage = "Usage: fastnation.exe [--inspect | --validate-runtime] [--debug | --debug=2] [--game-dir <directory>]";
#else
    constexpr auto inspect_option = "--inspect", validate_option = "--validate-runtime", game_dir_option = "--game-dir",
                   debug_option = "--debug", deep_debug_option = "--debug=2";
    constexpr auto usage = "Usage: fastnation [--inspect | --validate-runtime] [--debug | --debug=2] [--game-dir <directory>]";
#endif
    try {
        const auto app = Fastnation::ExecutableDirectory();
        auto game = app;
#ifdef _WIN32
        int count{};
        auto args = CommandLineToArgvW(GetCommandLineW(), &count);
        if (!args) throw std::runtime_error(Fastnation::HostError("Read arguments"));
#else
        if (const char* image = std::getenv("APPIMAGE"); image && *image)
            game = std::filesystem::path(image).parent_path();
#endif
#if !defined(_WIN32) || defined(FASTNATION_RELEASE_TAG)
        std::string update_tag;
#ifdef _WIN32
        constexpr auto update_option = L"--update-offer";
#else
        constexpr auto update_option = "--update-offer";
#endif
        int first_option = 1;
        if (count >= 3 && std::basic_string_view<FastnationPathChar>(args[1]) == update_option) {
            const std::basic_string_view<FastnationPathChar> tag(args[2]);
            update_tag.assign(tag.begin(), tag.end());
            first_option = 3;
        }
#else
        constexpr int first_option = 1;
#endif
        bool valid = true;
        for (int i = first_option; i < count; ++i) {
            const std::basic_string_view<FastnationPathChar> arg(args[i]);
            if (arg == inspect_option) inspect = true;
            else if (arg == validate_option) validate_runtime = true;
            else if (arg == game_dir_option && i + 1 < count) game = args[++i];
            else if (arg == debug_option || arg == deep_debug_option) {} // read before main (DebugMode)
#ifdef _WIN32
            else if (arg == L"--restart-after" && i + 3 < count) {
                HANDLE* handles[]{&parent, &cancel, &ready};
                for (auto* handle : handles) {
                    wchar_t* end{};
                    const auto value = std::wcstoull(args[++i], &end, 10);
                    if (!value || *end) valid = false;
                    *handle = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(value));
                }
            }
#else
            else if (arg == "--restart") {} // AppRun skips its update check on relaunch.
#endif
            else valid = false;
        }
#ifdef _WIN32
        LocalFree(args);
#endif
        if (!valid || int(inspect) + int(validate_runtime) > 1)
            throw std::runtime_error(usage);
        Fastnation::UI::InitializeTextLanguage(game);
#if !defined(_WIN32) || defined(FASTNATION_RELEASE_TAG)
        if (!update_tag.empty()) Fastnation::Window::OfferUpdate(update_tag);
#endif
#ifdef _WIN32
        if (parent) {
            if (!SetEvent(ready)) throw std::runtime_error(Fastnation::HostError("Prepare restart"));
            const HANDLE waits[]{cancel, parent};
            const auto result = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            CloseHandle(ready);
            CloseHandle(cancel);
            CloseHandle(parent);
            if (result == WAIT_OBJECT_0) return 0;
            if (result != WAIT_OBJECT_0 + 1) throw std::runtime_error(Fastnation::HostError("Wait for previous game"));
        }
        if (!parent && !inspect && !validate_runtime) {
            // The runtime DLL, launchers and update stand-in of v0.1.5 to v0.2.1, which antiviruses flagged.
            for (const auto* name : {L"fastnation.dll", L"fastnation_debug.exe", L"fastnation_update.exe", L"fastnation_update.update.old"})
                DeleteFileW((app / name).c_str());
#ifdef FASTNATION_RELEASE_TAG
            if (Fastnation::Update::OfferAndInstall(app, game, FASTNATION_RELEASE_TAG)) return 0;
#elif defined(FASTNATION_EXE_ICON)
            Fastnation::EmbedGameIcon(game / L"sce_sys" / L"icon0.png");
#endif
        }
#endif
        const auto result = FastnationRun(app.c_str(), game.c_str(), inspect ? FastnationInspect :
                                    validate_runtime ? FastnationValidateRuntime : 0);
#ifdef _WIN32
        if (result && !inspect && !validate_runtime)
            MessageBoxW(nullptr, FastnationLastError(), L"fastnation", MB_OK | MB_ICONERROR);
#else
        if (result) {
            std::fprintf(stderr, "%s\n", FastnationLastError());
            if (!inspect && !validate_runtime)
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "fastnation", FastnationLastError(), nullptr);
        }
#endif
        return result;
    } catch (const std::exception& error) {
#ifdef _WIN32
        if (!inspect && !validate_runtime)
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Error starting the game", error.what(), nullptr);
#else
        std::fprintf(stderr, "%s\n", error.what());
#endif
        return 1;
    }
}
