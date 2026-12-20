// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <optional>
#include <string_view>
#include "orbis/common/types.h"

namespace ImGui { class RefCountedTexture; }

namespace Fastnation::Trophies {
constexpr int Count = 41;
constexpr int PlatinumId = 0;
enum class Grade { Bronze, Silver, Gold, Platinum };

// The trophy's name in the game's language `language`: its index in the game's order; past the last one, English.
std::string_view Name(int id, int language);
Grade GradeOf(int id);
ImGui::RefCountedTexture DecodeIcon(int id, int max_side = 0);
std::optional<u64> UnlockedMask();
void FlushProgressOnExit();
}
