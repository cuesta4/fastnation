// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "debug/debug.h"
#include "orbis/common/types.h"

// Debug S4 (FASTNATION_S4=1): which CPU code touches memory the GPU writes. Each submit's written colour/depth/stencil surfaces
// (context registers at each draw) and EVENT_WRITE destinations stay PAGE_NOACCESS until the next submit; the first CPU
// access to each page is recorded with its instruction address, then the page is reopened.
// Report: <port>/s4-gpu-written.txt, included in the session dump at exit.
namespace Fastnation::S4 {
inline const bool enabled = DebugDeep("FASTNATION_S4");
#ifndef _WIN32
void Install();
#endif
void Start();                                                 // the access handler and the report thread
void Stop();                                                  // stops the report thread and folds s4-gpu-written.txt into the session dump archive
void Packet(u32 header, const u32* p, u32 payload);           // each type 3 PM4 packet the GPU thread walks
void Arm();                                                   // end of a submit: reopen the previous pages, arm this submit's surfaces
} // namespace Fastnation::S4
