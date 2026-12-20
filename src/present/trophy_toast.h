// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

namespace Fastnation::TrophyToast {
// Show the unlock notification. Omit the id for the debug preview.
// Safe to call from the trophy worker thread.
void Show(int id = -1, int language = -1);
} // namespace Fastnation::TrophyToast
