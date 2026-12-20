// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <string>
#include <string_view>

struct ImFont;

namespace Fastnation::DeadNationControlsUi {
ImFont* BoldFont();
const char* TrophyUnlockedLabel(int game_language);
// Opens the controller screen of a player (0 or 1) over the game (any thread). The pad and the keyboard are its own until
// it is closed.
void Open(int player, int language);  // the game's language, in its own order
// Opens the trophy list over the gallery menu, in the game's language (its own order), as Open does (any thread).
void OpenTrophies(int language);
// What a key's cap reads for its token in the bindings, and a token's mouse button: 1 left, 2 right, 3 wheel, 4 side back,
// 5 side forward (0: a key).
std::string CapText(std::string_view token);
int MouseButton(std::string_view token);
}
