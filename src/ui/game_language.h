// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <filesystem>
#include <string_view>

namespace Fastnation::UI {

enum class GameLanguage { English, BrazilianPortuguese, German, Spanish, French, Italian, Japanese,
                          Korean, LatinAmericanSpanish, Dutch, Polish, Portuguese, Russian, Turkish,
                          Chinese, Count };

GameLanguage TextLanguage();
GameLanguage StartupTextLanguage();
void InitializeTextLanguage(const std::filesystem::path& game);

} // namespace Fastnation::UI
