// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#include "Probe.hpp"

#include <pladdr.hpp>
#include <pl/memory/Hook.hpp>
#include <pl/memory/Signature.hpp>

#include <atomic>
#include <string>

#include "GameLayout.hpp"
#include "Mem.hpp"
#include "Chest.hpp"
#include "Sorter.hpp"
#include "../core/Log.hpp"

namespace invsort::engine {
namespace {

constexpr const char *kGameLib = "libminecraftpe.so";

constexpr const char *kNormalTickHead =
    "E8 0F 19 FC FD 7B 01 A9 FC 6F 02 A9 FA 67 03 A9 F8 5F 04 A9 F6 57 05 A9 "
    "F4 4F 06 A9 FD 43 00 91 FF C3 09 D1 54 D0 3B D5 F3 03 00 AA 88 16 40 F9";
constexpr const char *kNormalTickDeep =
    "? ? ? FC ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? 91 ? ? ? D1 "
    "54 D0 3B D5 F3 03 00 AA ? ? ? F9 ? ? ? F8 ? ? ? 39";

std::atomic<void *> g_player{nullptr};
std::atomic<int> g_pendingSort{0};
using TickFn = void (*)(void *);
TickFn g_tickOrig = nullptr;

void tickDetour(void *actor) {
    if (g_tickOrig) g_tickOrig(actor);
    // 写操作必须在游戏 tick 线程执行（CopyItemStack 有线程断言）。
    if (g_pendingSort.exchange(0) == 1) {
        void *player = g_player.load(std::memory_order_acquire);
        if (!player) {
            log().line("[sort] no player at tick");
        } else {
            std::string why;
            const bool ok = beginSort(player, why);
            log().line("[sort] start %s (%s)", ok ? "OK" : "FAIL", why.c_str());
        }
    }
    if (sortBusy()) sortTick(g_player.load(std::memory_order_acquire));
    chestTick(g_player.load(std::memory_order_acquire));
    if (actor && actor != g_player.load(std::memory_order_relaxed)) {
        // 26.70 剥离了 RTTI 类名：改按 vtable 地址点判定 LocalPlayer。
        // 旧构建仍保留 rttiNameOf 兜底（vtable 表也给了旧值，两条都对）。
        bool isLocal = false;
        if (const std::uintptr_t base = moduleBase()) {
            std::uint64_t vptr = 0;
            if (readU64(reinterpret_cast<std::uintptr_t>(actor), vptr)) {
                isLocal = untag(vptr) == base + layout().localPlayerVtableRva;
            }
        }
        const std::string name = isLocal ? std::string("LocalPlayer") : rttiNameOf(actor);
        if (isLocal || name.find("LocalPlayer") != std::string::npos) {
            void *old = g_player.exchange(actor, std::memory_order_acq_rel);
            if (old) {
                // 切换世界/重进后，旧 LocalPlayer 的 Inventory 指针会失效。
                resetSorterForPlayer();
                resetChestForPlayer();
                log().line("[probe] LocalPlayer changed %p -> %p; plans reset", old, actor);
            } else {
                log().line("[probe] LocalPlayer=%p class=%s", actor, name.c_str());
            }
        }
    }
}

} // namespace

void installPlayerHook() {
    if (g_tickOrig) return;
    std::uintptr_t addr = pl::memory::resolveSignature(kNormalTickHead, kGameLib);
    if (!addr) {
        addr = pl::memory::resolveSignature(kNormalTickDeep, kGameLib);
        log().line("[probe] NormalTick head miss, deep=%d", addr ? 1 : 0);
    }
    if (!addr) {
        log().line("[probe] NormalTick unresolved");
        return;
    }
    const int rc = pl::memory::hook(reinterpret_cast<void *>(addr),
                                    reinterpret_cast<void *>(&tickDetour),
                                    reinterpret_cast<void **>(&g_tickOrig));
    log().line("[probe] NormalTick hook rc=%d at 0x%zx", rc, static_cast<std::size_t>(addr));
}

void *currentPlayer() { return g_player.load(std::memory_order_acquire); }

void requestSort() {
    g_pendingSort.store(1);
    log().line("[sort] requested");
}

} // namespace invsort::engine
