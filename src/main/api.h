// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
using FastnationPathChar = std::filesystem::path::value_type;
constexpr uint32_t FastnationInspect = 1;
constexpr uint32_t FastnationValidateRuntime = 2;
// Runs the runtime (entry.cpp) for the game folder; returns only on failure, with the reason in FastnationLastError().
int FastnationRun(const FastnationPathChar* executable_directory, const FastnationPathChar* game_directory, uint32_t flags);
const FastnationPathChar* FastnationLastError();
