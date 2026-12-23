// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

// 事务写路径签名：与 _work/autorestock/src/Sig.cpp 同源，26.62/26.66 双库唯一命中。
// 构建前由 tools/verify_sigs.py 强制校验，MISSING/AMBIGUOUS 拒绝出包。
#include "Sig.hpp"

#include <array>

#include <pl/memory/Signature.hpp>

namespace invsort::engine::sig {
namespace {

struct Entry {
    Id id;
    const char *pattern;
};

constexpr std::array<Entry, static_cast<std::size_t>(Id::Count)> kEntries{{
    {Id::BeginLegacyRequest,
     "FD 7B BE A9 F4 4F 01 A9 FD 03 00 91 F3 03 08 AA A0 01 00 B4 F4 03 00 AA ? ? ? 97 "
     "40 01 00 36 E0 03 14 AA ? ? ? 94 E0 00 00 B4 08 00 40 F9"},
    {Id::UpdateTransactions,
     "FD 7B BD A9 FC 57 01 A9 F4 4F 02 A9 FD 03 00 91 FF 83 0A D1 55 D0 3B D5 F3 03 00 AA "
     "00 60 27 91 A8 16 40 F9 A8 83 1F F8 ? ? ? 94 08 00 40 F9"},
    {Id::AddInventoryAction,
     "FD 7B BD A9 F5 0B 00 F9 F4 4F 02 A9 FD 03 00 91 F3 03 00 AA 00 00 40 F9 F4 03 02 2A "
     "F5 03 01 AA ? ? ? 97 A0 00 00 B4 08 00 40 F9 08 15 40 F9"},
    {Id::DestroyInventoryAction,
     "FF 43 01 D1 FD 7B 01 A9 F8 5F 02 A9 F6 57 03 A9 F4 4F 04 A9 FD 43 00 91 55 D0 3B D5 "
     "F3 03 00 AA ? ? ? D0 ? ? ? 91 A8 16 40 F9 ? ? ? D0 ? ? ? 91 E8 07 00 F9"},
    {Id::CopyItemStack,
     "FD 7B BD A9 F5 0B 00 F9 F4 4F 02 A9 FD 03 00 91 F5 03 01 AA F3 03 00 AA ? ? ? 97 "
     "? ? ? D0 ? ? ? 91 F4 03 13 AA 88 06 08 F8 E0 03 14 AA"},
    {Id::CopyItemStackBase,
     "FF C3 01 D1 FD 7B 02 A9 F9 1B 00 F9 F8 5F 04 A9 F6 57 05 A9 F4 4F 06 A9 FD 83 00 91 "
     "57 D0 3B D5 F3 03 00 AA E0 03 01 AA E8 16 40 F9 F4 03 01 AA A8 83 1F F8 E8 23 00 91 "
     "? ? ? 97 82 8A 40 39 E1 23 00 91 E0 03 13 AA ? ? ? 94 E0 0B 40 F9 80 00 00 B4 "
     "08 00 40 F9 08 49 40 F9 00 01 3F D6 ? ? ? 90 ? ? ? 91 60 62 00 91 68 02 00 F9 "
     "7F 4A 00 39 34 05 E4 97"},
}};

std::array<std::uintptr_t, static_cast<std::size_t>(Id::Count)> g_addr{};

} // namespace

bool resolveAll(const char *library) {
    bool ok = true;
    for (const auto &entry : kEntries) {
        const std::uintptr_t addr = pl::memory::resolveSignature(entry.pattern, library);
        g_addr[static_cast<std::size_t>(entry.id)] = addr;
        if (!addr) ok = false;
    }
    return ok;
}

std::uintptr_t get(Id id) { return g_addr[static_cast<std::size_t>(id)]; }

} // namespace invsort::engine::sig
