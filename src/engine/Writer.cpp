// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#include "Writer.hpp"

#include <cstddef>
#include <cstring>
#include <string>
#include <pladdr.hpp>

#include "Mem.hpp"
#include "Sig.hpp"
#include "../core/Log.hpp"

namespace invsort::engine {
namespace {

constexpr std::size_t kStackSize = 0x98;
constexpr std::size_t kStackCount = 0x22;

constexpr std::size_t kPlayerInventory = 0x590;
constexpr std::size_t kInventoryContainer = 0xB8;
constexpr std::size_t kContainerItems = 0x140;
constexpr std::size_t kContainerSetItem = 13;

constexpr std::size_t kPlayerPendingTransaction = 0x9E0;
constexpr std::size_t kPlayerNetManager = 0xA20;
constexpr std::size_t kNetOpenRequest = 0x60;
constexpr std::size_t kNetLegacyRequestId = 0x50;
constexpr std::size_t kNetEnabledSlot = 2;
constexpr std::size_t kNetLegacyAllowedSlot = 5;

constexpr std::size_t kGuardSize = 0x48;

struct Guard {
    alignas(8) std::byte bytes[kGuardSize];
};

using BeginLegacyFn = Guard (*)(void *);
using UpdateFn = void (*)(void *);
using SetItemFn = void (*)(void *, int, const void *);
using CopyFn = void (*)(void *, const void *);
using NetQueryFn = bool (*)(void *);
using StackDtorFn = void (*)(void *);

BeginLegacyFn g_begin = nullptr;
UpdateFn g_update = nullptr;
CopyFn g_copy = nullptr;
bool g_ready = false;

template <typename T>
bool readAt(std::uintptr_t address, T &out) {
    if (!address || !pladdr::readable(reinterpret_cast<const void *>(address), sizeof(T))) return false;
    std::memcpy(&out, reinterpret_cast<const void *>(address), sizeof(T));
    return true;
}

void *vtableEntry(void *object, std::size_t slot) {
    if (!object) return nullptr;
    std::uintptr_t vptr = 0;
    if (!readAt(reinterpret_cast<std::uintptr_t>(object), vptr)) return nullptr;
    std::uintptr_t fn = 0;
    if (!readAt(untag(vptr) + slot * 8, fn)) return nullptr;
    return reinterpret_cast<void *>(untag(fn));
}

void *inventoryContainer(void *player) {
    std::uintptr_t proxy = 0, container = 0;
    if (!readAt(untag(reinterpret_cast<std::uintptr_t>(player)) + kPlayerInventory, proxy)) return nullptr;
    if (!readAt(untag(proxy) + kInventoryContainer, container)) return nullptr;
    return reinterpret_cast<void *>(untag(container));
}

void destroyStack(void *stack) {
    if (!stack) return;
    auto dtor = reinterpret_cast<StackDtorFn>(vtableEntry(stack, 0));
    if (dtor) dtor(stack);
}

void closeGuard(Guard &guard) {
    std::uintptr_t vt = 0, fn = 0;
    std::memcpy(&vt, guard.bytes, 8);
    vt = untag(vt);
    if (!vt || !readAt(vt + 6 * 8, fn)) return;
    fn = untag(fn);
    if (!fn) return;
    using CloseFn = void (*)(void *);
    reinterpret_cast<CloseFn>(fn)(&guard);   // 槽 6：清 netManager+0x50，释放请求对象
}

bool openLegacy(void *player, Guard &guard) {
    std::uintptr_t net = 0;
    if (!readAt(untag(reinterpret_cast<std::uintptr_t>(player)) + kPlayerNetManager, net)) return false;
    net = untag(net);
    if (!net) return false;
    auto enabled = reinterpret_cast<NetQueryFn>(vtableEntry(reinterpret_cast<void *>(net), kNetEnabledSlot));
    if (!enabled || !enabled(reinterpret_cast<void *>(net))) return false;

    std::uintptr_t pending = 0, openReq = 0;
    readAt(untag(reinterpret_cast<std::uintptr_t>(player)) + kPlayerPendingTransaction, pending);
    readAt(net + kNetOpenRequest, openReq);
    if (pending || openReq) return false;

    int before = 0;
    readAt(net + kNetLegacyRequestId, before);
    guard = g_begin(player);
    int after = 0;
    readAt(net + kNetLegacyRequestId, after);
    if (after == 0 || after == before) return false;

    auto allowed = reinterpret_cast<NetQueryFn>(vtableEntry(reinterpret_cast<void *>(net), kNetLegacyAllowedSlot));
    return allowed && allowed(reinterpret_cast<void *>(net));
}

bool flush(void *player) {
    std::uintptr_t pending = 0;
    if (readAt(untag(reinterpret_cast<std::uintptr_t>(player)) + kPlayerPendingTransaction, pending) && pending) {
        if (g_update) g_update(player);
    }
    return true;
}

} // namespace

bool initWriter(const char *library) {
    g_ready = false;
    if (!sig::resolveAll(library)) {
        log().line("[writer] signature resolve failed");
        return false;
    }
    g_begin = reinterpret_cast<BeginLegacyFn>(sig::get(sig::Id::BeginLegacyRequest));
    g_update = reinterpret_cast<UpdateFn>(sig::get(sig::Id::UpdateTransactions));
    g_copy = reinterpret_cast<CopyFn>(sig::get(sig::Id::CopyItemStack));
    g_ready = g_begin && g_update && g_copy;
    log().line("[writer] ready=%d begin=0x%zx update=0x%zx copy=0x%zx", g_ready ? 1 : 0,
               static_cast<std::size_t>(reinterpret_cast<std::uintptr_t>(g_begin)),
               static_cast<std::size_t>(reinterpret_cast<std::uintptr_t>(g_update)),
               static_cast<std::size_t>(reinterpret_cast<std::uintptr_t>(g_copy)));
    return g_ready;
}

bool writerReady() { return g_ready; }

int inventoryCount(void *player, int slot) {
    void *container = inventoryContainer(player);
    if (!container) return -1;
    std::uintptr_t items = 0;
    if (!readAt(reinterpret_cast<std::uintptr_t>(container) + kContainerItems, items)) return -1;
    unsigned char count = 0;
    if (!readAt(untag(items) + static_cast<std::uintptr_t>(slot) * kStackSize + kStackCount, count)) return -1;
    return count;
}

void releaseStack(void *stack) { destroyStack(stack); }

void *inventoryContainerPtr(void *player) { return inventoryContainer(player); }

bool readStackAt(std::uintptr_t items, int slot, void *out) {
    if (!items || !out) return false;
    g_copy(out, reinterpret_cast<const void *>(untag(items) + static_cast<std::uintptr_t>(slot) * kStackSize));
    return true;
}

bool setSlotAt(void *player, void *container, int slot, const void *stack, std::string &why) {
    why.clear();
    if (!g_ready) { why = "writer not ready"; return false; }
    if (!container) { why = "no container"; return false; }
    auto setItem = reinterpret_cast<SetItemFn>(vtableEntry(container, kContainerSetItem));
    if (!setItem) { why = "no setItem"; return false; }
    Guard guard{};
    if (!openLegacy(player, guard)) { why = "legacy refused"; return false; }
    setItem(container, slot, stack);
    flush(player);
    closeGuard(guard);
    return true;
}

bool swapSlotsAt(void *player, void *container, std::uintptr_t items, int a, int b, std::string &why) {
    why.clear();
    if (!g_ready) { why = "writer not ready"; return false; }
    if (!player || !container || !items || a == b) { why = "bad args"; return false; }
    auto setItem = reinterpret_cast<SetItemFn>(vtableEntry(container, kContainerSetItem));
    if (!setItem) { why = "no setItem"; return false; }

    alignas(16) std::byte copyA[kStackSize] = {};
    alignas(16) std::byte copyB[kStackSize] = {};
    if (!readStackAt(items, a, copyA) || !readStackAt(items, b, copyB)) {
        why = "read failed";
        return false;
    }
    unsigned char ca0 = 0, cb0 = 0;
    std::memcpy(&ca0, copyA + kStackCount, 1);
    std::memcpy(&cb0, copyB + kStackCount, 1);

    Guard guard{};
    if (!openLegacy(player, guard)) {
        releaseStack(copyA);
        releaseStack(copyB);
        why = "legacy refused";
        return false;
    }
    setItem(container, a, copyB);
    setItem(container, b, copyA);
    flush(player);
    closeGuard(guard);
    releaseStack(copyA);
    releaseStack(copyB);

    alignas(16) std::byte afterA[kStackSize] = {};
    alignas(16) std::byte afterB[kStackSize] = {};
    readStackAt(items, a, afterA);
    readStackAt(items, b, afterB);
    unsigned char ca = 0, cb = 0;
    std::memcpy(&ca, afterA + kStackCount, 1);
    std::memcpy(&cb, afterB + kStackCount, 1);
    releaseStack(afterA);
    releaseStack(afterB);
    why = std::to_string(ca0) + "/" + std::to_string(cb0) + " -> " + std::to_string(ca) + "/" + std::to_string(cb);
    return ca == cb0 && cb == ca0;
}

bool readStack(void *player, int slot, void *out) {
    void *container = inventoryContainer(player);
    if (!container || !out) return false;
    std::uintptr_t items = 0;
    if (!readAt(reinterpret_cast<std::uintptr_t>(container) + kContainerItems, items)) return false;
    g_copy(out, reinterpret_cast<const void *>(untag(items) + static_cast<std::uintptr_t>(slot) * kStackSize));
    return true;
}

bool makeEmptyStack(const void *src, void *out) {
    if (!src || !out) return false;
    g_copy(out, src);
    auto *p = static_cast<std::byte *>(out);
    std::memset(p + 0x08, 0, 8);    // Item*
    std::memset(p + 0x10, 0, 8);    // UserData*
    std::memset(p + 0x18, 0, 8);    // Block*
    p[0x22] = std::byte{0};         // count
    p[0x23] = std::byte{0};         // valid
    return true;
}

bool setSlot(void *player, int slot, const void *stack, std::string &why) {
    why.clear();
    if (!g_ready) { why = "writer not ready"; return false; }
    void *container = inventoryContainer(player);
    if (!container) { why = "no container"; return false; }
    auto setItem = reinterpret_cast<SetItemFn>(vtableEntry(container, kContainerSetItem));
    if (!setItem) { why = "no setItem"; return false; }
    Guard guard{};
    if (!openLegacy(player, guard)) { why = "legacy refused"; return false; }
    setItem(container, slot, stack);
    flush(player);
    closeGuard(guard);
    return true;
}


bool swapInventorySlots(void *player, int a, int b, std::string &why) {
    why.clear();
    if (!g_ready) { why = "writer not ready"; return false; }
    if (!player) { why = "no player"; return false; }
    if (a == b) { why = "same slot"; return false; }
    void *container = inventoryContainer(player);
    if (!container) { why = "no inventory container"; return false; }
    std::uintptr_t items = 0;
    if (!readAt(reinterpret_cast<std::uintptr_t>(container) + kContainerItems, items)) {
        why = "no items array";
        return false;
    }
    items = untag(items);
    auto setItem = reinterpret_cast<SetItemFn>(vtableEntry(container, kContainerSetItem));
    if (!setItem) { why = "no setItem"; return false; }

    const int beforeA = inventoryCount(player, a);
    const int beforeB = inventoryCount(player, b);

    alignas(16) std::byte copyA[kStackSize] = {};
    alignas(16) std::byte copyB[kStackSize] = {};
    g_copy(copyA, reinterpret_cast<const void *>(items + static_cast<std::uintptr_t>(a) * kStackSize));
    g_copy(copyB, reinterpret_cast<const void *>(items + static_cast<std::uintptr_t>(b) * kStackSize));

    Guard guard{};
    if (!openLegacy(player, guard)) {
        destroyStack(copyA);
        destroyStack(copyB);
        why = "legacy transaction refused";
        return false;
    }
    setItem(container, a, copyB);
    setItem(container, b, copyA);
    flush(player);
    closeGuard(guard);
    destroyStack(copyA);
    destroyStack(copyB);

    // 读回校验：数量应互换（空堆按 0 计）。
    const int ca = inventoryCount(player, a);
    const int cb = inventoryCount(player, b);
    why = std::to_string(beforeA) + "/" + std::to_string(beforeB) + " -> " +
          std::to_string(ca) + "/" + std::to_string(cb);
    const bool ok = (ca == beforeB && cb == beforeA);
    if (!ok) why += " (mismatch)";
    return ok;
}

} // namespace invsort::engine
