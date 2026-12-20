// SPDX-License-Identifier: GPL-2.0-or-later
#include "game_language.h"

#include <array>
#include <atomic>
#include <fstream>
#include <optional>

#include "main/host.h"
#include "orbis/core/emulator_settings.h"

namespace Fastnation::UI {
namespace {
std::atomic<GameLanguage> language{GameLanguage::English};
GameLanguage launch_language{GameLanguage::English};

std::optional<GameLanguage> ConsoleLanguage(int id) {
    using enum GameLanguage;
    constexpr GameLanguage languages[]{
        Japanese, English, French, Spanish, German, Italian, Dutch, Portuguese, Russian, Korean, Chinese,
        Chinese, Count, Count, Count, Count, Polish, BrazilianPortuguese, English, Turkish, LatinAmericanSpanish,
    };
    if (id < 0 || size_t(id) >= std::size(languages) || languages[id] == Count) return {};
    return languages[id];
}
}

GameLanguage TextLanguage() { return language.load(std::memory_order_relaxed); }
GameLanguage StartupTextLanguage() { return launch_language; }

void InitializeTextLanguage(const std::filesystem::path& game) {
    auto selected = ConsoleLanguage(EmulatorSettings.GetConsoleLanguage()).value_or(GameLanguage::English);
    const auto file = game / PortDir::Root / PortDir::Saves / "USERDATA" / "SAVEDATA";
    std::ifstream prefs(file, std::ios::binary);
    // The 1.02 preferences record is 32 bytes. Version 10 stores the text language at byte 12,
    // followed by the spoken language at byte 13.
    std::array<unsigned char, 32> data{};
    if (prefs.read(reinterpret_cast<char*>(data.data()), data.size()) && prefs.peek() == std::char_traits<char>::eof() &&
        data[0] == 10 && data[1] == 0 && data[2] == 0 && data[3] == 0) {
        selected = ConsoleLanguage(data[12]).value_or(selected);
    }
    launch_language = selected;
    language.store(selected, std::memory_order_relaxed);
}

} // namespace Fastnation::UI
