// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#pragma once
#include <cstdint>

namespace invsort::engine::sig {

enum class Id : std::uint8_t {
    BeginLegacyRequest,
    UpdateTransactions,
    AddInventoryAction,
    DestroyInventoryAction,
    CopyItemStack,
    CopyItemStackBase,
    Count
};

bool resolveAll(const char *library);
std::uintptr_t get(Id id);
bool isBuild2670();

} // namespace invsort::engine::sig
