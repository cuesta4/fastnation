// SPDX-License-Identifier: GPL-2.0-or-later
// The game's own splash image (sce_sys/pic1.png, else pic0.png), drawn from startup until the start menu.
#pragma once

namespace Fastnation::Splash {
// `logos`: the intro logos run, so the splash ends two seconds after the first non-black game frame.
void Show(bool logos);
bool NeedsFrameProbe();
void NonBlackFrame();
// The first-boot brightness screen is up.
void Reveal();
// The start menu is up (its music opened): the splash goes away.
void Dismiss();
// True for a guest path that is the start menu's music.
bool IsStartMenuMusic(const char* path);
} // namespace Fastnation::Splash
