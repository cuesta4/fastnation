// SPDX-License-Identifier: GPL-2.0-or-later
// Button icons the port adds to Dead Nation's fonts. The game draws its icons as characters U+FF00 + id of three atlases,
// 4096 texels wide and full. Their memory is padded to 4096 rows: the port reads them as that tall, the glyphs' v scaled to
// match, and its icons go in the rows gained, on the characters after the game's own.
#pragma once

#include <functional>
#include <span>
#include <string>
#include "orbis/common/types.h"

namespace Fastnation::DeadNationGlyphs {
inline constexpr u32 FirstCode = 0x83, Atlas = 4096, Levels = 5;  // the game's codes end at 0x82; the mip levels written
inline constexpr struct Font { u32 rows; float cross_v; } Fonts[]{{3481, .935651f}, {3329, .906278f}, {3304, .924939f}};  // told apart by their cross icon
inline bool enabled = false;  // set before the game starts

enum class Shape : u8 {
    Key,    // a keyboard key with its legend
    Arrow,  // an arrow key: `part` 0 up, 1 right, 2 down, 3 left
    Mouse,  // `part` lit: 0 none, 1 left, 2 right, 3 wheel, 4 side back, 5 side forward
    Round,  // an Xbox gamepad's round button with its letter; the next ones are its other buttons
    Menu,
    View,
    Bumper,   // `part`: 0 left, 1 right
    Trigger,  // the same
    Stick,    // a stick pressed
};
struct Icon {
    Shape shape;
    u8 part{};
    std::string text;
    u8 place{};  // the id of the game's icon it is spaced as
    bool operator==(const Icon&) const = default;
};

u32 Code(const Icon& icon);  // its character (U+FF00 + code), given on first use (any thread)
u64 Serial();                // changes with every icon added; 0: none yet

inline constexpr float Em = 96;             // the texels of an em in the icons; the game's art has 64
inline constexpr float Margin = 9;          // around an icon in its cell, in the game's texels
struct Cell { u16 x, y, w, h; u8 place; };  // an icon's texels in the atlas
std::span<const Cell> Cells();              // of the characters from FirstCode on

// The GPU's copy of an atlas. `tiles` are its bytes in the game's memory (32-bit texels in 8x8 micro tiles).
struct Level { u64 offset; u32 pitch; };
// Hands `write` (offset, bytes, size) the tiles of the icons added after `since`. Returns the serial they are up to.
u64 Upload(u64 since, const u8* tiles, std::span<const Level, Levels> levels, const std::function<void(u64, const u8*, u64)>& write);
}
