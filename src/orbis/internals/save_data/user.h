// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include "orbis/internals/system/userservice.h"

// Local co-op: two fixed users. Player 1 is pad port 1 (keyboard and first gamepad), player 2 the second gamepad.
// Player 1's id names the save directory (SaveData/<id>/<serial>), so it keeps the value saves were written under.
namespace Libraries::SaveData::User {

constexpr s32 Id = 1000; // player 1; player 2 is the next
constexpr int Players = 2;
constexpr const char* Names[Players]{"shadPS4", "Player 2"};
inline std::atomic_bool logged_in[Players]{};

/// The player (0 or 1) of a user id, or -1.
constexpr int Player(s32 id) {
    return id >= Id && id < Id + Players ? id - Id : -1;
}

/// Logs the player in once; later calls (a pad connected again) do nothing.
inline void Login(int player) {
    if (!logged_in[player].exchange(true)) {
        UserService::AddUserServiceEvent({UserService::OrbisUserServiceEventType::Login, Id + player});
    }
}

} // namespace Libraries::SaveData::User
