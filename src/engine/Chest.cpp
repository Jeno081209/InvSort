// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#include "Chest.hpp"
#include "Driver.hpp"

#include <pladdr.hpp>
#include <pl/memory/Hook.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <numeric>
#include <string>
#include <vector>

#include "GameLayout.hpp"
#include "Mem.hpp"
#include "Sorter.hpp"
#include "Probe.hpp"
#include "../core/Log.hpp"
#include "../model/Rules.hpp"

namespace invsort::engine {
namespace {

constexpr std::size_t kViewBytes = 0x200;
constexpr std::size_t kStackBytes = 0x98;
constexpr std::size_t kStackCount = 0x22;

// 构建相关的地址与偏移全部在 GameLayout.hpp（26.62/26.66 旧布局 / 26.70 新布局）。
// 26.70 是 RTTI 剥离构建：类名不可用，控制器识别改成 vtable 地址 + 字段自证。

using MoveFn = std::uint32_t (*)(void *, std::uintptr_t, void *, void *, void *, std::uintptr_t,
                                 std::uintptr_t, std::uintptr_t);

struct Entry {
    int slot{-1};
    int count{0};
    std::uintptr_t item{0};
    std::uintptr_t nbt{0};
    std::uintptr_t block{0};   // ItemStack+0x18 的 Block*，非 0 即方块物品（26.70 无 RTTI 时的分类依据）
    std::string name;
    std::string variant;
    int cat{-1};
    int cap{0};
    int stacks{0};
    int total{0};
    int material{0};
    int armorSlot{-1};
    int gameClass{4};
};

struct Move {
    int src{-1};
    int dst{-1};
    int expectedDst{0};   // 0 = 用源栈当前数量（排序步）；>0 = 合并后的目标数量
    int expectedSrc{0};   // 合并后源格剩余（部分合并 >0）；排序步为 0
    std::uintptr_t srcItem{0};   // 交换后 src 持有的物品（swap 用）
    std::uintptr_t dstItem{0};   // 交换后 dst 持有的物品（swap 用）
};

enum class Phase { Idle, Running };

bool readChestEntries(std::uintptr_t items, int slots, std::vector<Entry> &entries);
void dumpChestEntries(const char *tag, const std::vector<Entry> &entries);
extern std::uintptr_t g_cachedChestController;



MoveFn g_moveOrig = nullptr;

// 背包移动：合成 0x200 视图 + 当前界面控制器（背包/箱子控制器都行）。
struct InvDriver {
    bool valid = false;
    std::uintptr_t self = 0;
};
InvDriver g_invDriver;
// 最近创建的容器控制器（熔炉/铁砧等没有专用钩子，用基类构造记录）。
constexpr int kCtlRing = 32;
std::atomic<std::uintptr_t> g_ctlRing[kCtlRing];
std::atomic<unsigned> g_ctlSeq{0};
using BaseCtorFn = void (*)(void *, const void *);
BaseCtorFn g_baseCtorOrig = nullptr;
// 背包界面控制器：构造钩子优先（O(1)），扫堆作为回退。
std::atomic<std::uintptr_t> g_craftCtor{0};
std::uintptr_t g_craftVtable = 0;
using CraftCtorFn = void (*)(void *, const void *);
CraftCtorFn g_craftCtorOrig = nullptr;
std::uintptr_t g_cachedCraftController = 0;
std::uintptr_t g_cachedAnyModel = 0;
std::uintptr_t g_cachedAnyController = 0;
std::uintptr_t g_invSelfVtable = 0;

std::atomic<bool> g_pendingSort{false};

Phase g_phase = Phase::Idle;
std::vector<Move> g_plan;
std::size_t g_step = 0;
std::size_t g_applied = 0;
int g_waitTicks = -1;         // >=0 表示正在等上一步生效
int g_lastSrc = -1;
int g_lastDst = -1;
int g_expectDst = 0;
int g_expectSrc = 0;
bool g_swapSortMode = false;
std::uintptr_t g_expectSrcItem = 0;
std::uintptr_t g_expectDstItem = 0;
int g_settle = 0;        // 等待服务端落账的 tick 数
int g_settleAction = 0;  // 1=合并后重算排序 2=排序后核对总量
std::map<std::string, int> g_before;
bool g_mergeMode = false;
bool g_skipMerge = false;
int g_mergeMoves = 0;
// 批量执行 + 末尾布局校验（与背包整理同一套思路）
std::vector<Entry> g_target;
bool g_fastMoves = true;
bool g_repairMode = false;
bool g_repaired = false;
void *g_lastPlayer = nullptr;
std::uintptr_t g_liveController = 0;
std::uintptr_t g_liveManager = 0;
std::uintptr_t g_liveItems = 0;
int g_liveSlots = 0;

std::uintptr_t findChestController();
void buildView(std::array<std::byte, kViewBytes> &view, int slot);
std::uintptr_t itemAt(std::uintptr_t items, int slot);

bool screenLiveFor(std::uintptr_t manager) {
    if (!g_lastPlayer || !manager) return false;
    std::uintptr_t cur = 0;
    if (!readU64(untag(reinterpret_cast<std::uintptr_t>(g_lastPlayer)) + layout().playerOpenContainerModel, cur)) return false;
    return untag(cur) == manager;
}

bool chestScreenLive() { return screenLiveFor(g_liveManager); }

bool safeRead(std::uintptr_t address, void *out, std::size_t n) {
    if (!address || !out || !pladdr::readable(reinterpret_cast<const void *>(address), n)) return false;
    std::memcpy(out, reinterpret_cast<const void *>(address), n);
    return true;
}

// 句柄 +0x00 是 libc++ std::string：SSO 短串 [0]=(len<<1)，长串长度在 +8、指针在 +16。
// 从捕获到的 controller 重新走 registry → controller → model → ItemStack 向量。
// 只读；调用点必须在 tick 线程（registry lookup 是引擎函数）。
bool resolveFromController(void *controller, std::uintptr_t &manager, std::uintptr_t &model,
                           std::uintptr_t &items, int &slots, std::string &why) {
    why.clear();
    manager = model = items = 0;
    slots = 0;
    const std::uintptr_t base = moduleBase();
    if (!base) { why = "no module base"; return false; }
    if (!controller) { why = "no controller"; return false; }

    unsigned char ref[0x20] = {};
    const char *name = "container_items";
    const std::size_t n = std::strlen(name);
    ref[0] = static_cast<unsigned char>(n << 1);
    std::memcpy(ref + 1, name, n);

    using LookupFn = void *(*)(void *, const void *);
    auto lookup = reinterpret_cast<LookupFn>(base + layout().registryLookupRva);
    void *entry = lookup(reinterpret_cast<void *>(untag(reinterpret_cast<std::uintptr_t>(controller)) + 0x28), ref);
    if (!entry) { why = "lookup miss"; return false; }

    std::uintptr_t mgr = 0;
    if (!readU64(untag(reinterpret_cast<std::uintptr_t>(controller)) + 0xA0, mgr)) { why = "no manager"; return false; }
    mgr = untag(mgr);
    std::uintptr_t mvt = 0;
    if (!readU64(mgr, mvt) || untag(mvt) != base + layout().chestManagerVtableRva) { why = "unexpected manager"; return false; }

    std::uintptr_t cc = 0, m = 0;
    if (!readU64(untag(reinterpret_cast<std::uintptr_t>(entry)) + 0x28, cc)) { why = "no cc"; return false; }
    cc = untag(cc);
    if (!readU64(cc + 0x8, m)) { why = "no model"; return false; }
    m = untag(m);
    std::uintptr_t vt = 0;
    if (!readU64(m, vt) || untag(vt) != base + layout().chestModelVtableRva) {
        why = "unexpected model";
        return false;
    }
    std::uintptr_t beg = 0, end = 0;
    if (!readU64(m + 0xD8, beg) || !readU64(m + 0xE0, end)) { why = "no items vector"; return false; }
    beg = untag(beg);
    end = untag(end);
    if (end <= beg || (end - beg) % kStackBytes != 0) { why = "bad vector"; return false; }
    const int count = static_cast<int>((end - beg) / kStackBytes);
    if (count != 27 && count != 54) { why = "unsupported slots"; return false; }
    manager = mgr;
    model = m;
    items = beg;
    slots = count;
    return true;
}

int chestCount(std::uintptr_t items, int slot) {
    if (!items || slot < 0 || slot >= g_liveSlots) return -1;
    unsigned char c = 0;
    if (!safeRead(items + static_cast<std::uintptr_t>(slot) * kStackBytes + kStackCount, &c, 1)) return -1;
    return c;
}

std::string viewName(const std::byte *v) {
    if (!v) return {};
    const unsigned char b = static_cast<unsigned char>(v[0]);
    if ((b & 1u) == 0) {
        const std::size_t len = b >> 1;
        if (len == 0 || len > 22) return {};
        return std::string(reinterpret_cast<const char *>(v + 1), len);
    }
    std::uint64_t len = 0, ptr = 0;
    std::memcpy(&len, v + 8, 8);
    std::memcpy(&ptr, v + 16, 8);
    if (len == 0 || len > 64) return {};
    char buf[65] = {};
    if (!safeRead(static_cast<std::uintptr_t>(ptr), buf, static_cast<std::size_t>(len))) return {};
    return std::string(buf, static_cast<std::size_t>(len));
}

bool issueMove(int src, int dst) {
    if (!g_moveOrig || !g_liveController) return false;
    std::array<std::byte, kViewBytes> d{};
    std::array<std::byte, kViewBytes> s{};
    buildView(d, dst);
    buildView(s, src);
    const std::uint32_t rc = g_moveOrig(reinterpret_cast<void *>(g_liveController), 1, d.data(), s.data(),
                                        reinterpret_cast<void *>(1), 0, 1, 0);
    log().line("[chest] move %zu/%zu s%d -> s%d rc=%u", g_step + 1, g_plan.size(), src, dst, rc);
    return true;
}

void abortSort(const char *why) {
    log().line("[chest] ABORT at step %zu/%zu: %s", g_applied, g_plan.size(), why);
    g_phase = Phase::Idle;
    g_mergeMode = false;
    g_skipMerge = false;
    g_swapSortMode = false;
    g_settle = 0;
    g_settleAction = 0;
    g_plan.clear();
    g_step = g_applied = 0;
    g_waitTicks = -1;
}

void finishSort() {
    std::vector<Entry> afterEntries;
    readChestEntries(g_liveItems, g_liveSlots, afterEntries);
    dumpChestEntries("chest-after", afterEntries);
    std::map<std::string, int> after;
    for (const auto &e : afterEntries) after[std::to_string(e.item)] += e.count;
    int beforeTotal = 0, afterTotal = 0;
    for (const auto &kv : g_before) beforeTotal += kv.second;
    for (const auto &kv : after) afterTotal += kv.second;
    if (after != g_before) {
        for (const auto &kv : g_before) {
            auto it = after.find(kv.first);
            const int now = it == after.end() ? 0 : it->second;
            if (now != kv.second) {
                log().line("[chest] total %s: %d -> %d", kv.first.c_str(), kv.second, now);
            }
        }
        for (const auto &kv : after) {
            if (g_before.find(kv.first) == g_before.end()) {
                log().line("[chest] total %s: 0 -> %d", kv.first.c_str(), kv.second);
            }
        }
    }
    const bool ok = (after == g_before);
    log().line("[chest] done moves=%zu merges=%d totals %s (sum %d -> %d)", g_applied, g_mergeMoves,
               ok ? "conserved" : "MISMATCH", beforeTotal, afterTotal);
    g_phase = Phase::Idle;
    g_mergeMode = false;
    g_skipMerge = false;
    g_swapSortMode = false;
    g_settle = 0;
    g_settleAction = 0;
    g_plan.clear();
    g_step = g_applied = 0;
    g_waitTicks = -1;
}

const char *gameClassNameC(int c) {
    switch (c) {
        case 0: return "block";
        case 1: return "tool";
        case 2: return "weapon";
        case 3: return "armor";
        case 4: return "food";
        default: return "other";
    }
}

bool readChestEntries(std::uintptr_t items, int slots, std::vector<Entry> &entries) {
    entries.clear();
    for (int i = 0; i < slots; ++i) {
        std::byte buf[kStackBytes] = {};
        if (!safeRead(items + static_cast<std::uintptr_t>(i) * kStackBytes, buf, kStackBytes)) continue;
        const int count = static_cast<int>(static_cast<unsigned char>(buf[kStackCount]));
        std::uintptr_t block = 0, nbt = 0, blockPtr = 0;
        std::memcpy(&block, buf + 0x08, 8);
        std::memcpy(&nbt, buf + 0x10, 8);
        std::memcpy(&blockPtr, buf + 0x18, 8);
        if (count <= 0 || !block) continue;
        std::uintptr_t item = 0;
        if (!readU64(untag(block), item)) continue;
        item = untag(item);
        if (!item) continue;
        Entry e;
        e.slot = i;
        e.count = count;
        e.item = item;
        e.nbt = untag(nbt);
        e.block = untag(blockPtr);
        e.name = itemNameOf(reinterpret_cast<void *>(item));
        e.variant = stackDisplayName(buf);
        if (e.variant.empty()) e.variant = e.name;
        e.cat = rules().classify(e.name);
        e.cap = maxStackOfItem(reinterpret_cast<void *>(item));
        entries.push_back(std::move(e));
    }
    std::map<std::string, std::pair<int, int>> agg;
    for (const auto &e : entries) {
        auto &v = agg[std::to_string(e.item) + "#" + std::to_string(e.nbt)];
        ++v.first;
        v.second += e.count;
    }
    for (auto &e : entries) {
        const auto &v = agg[std::to_string(e.item) + "#" + std::to_string(e.nbt)];
        e.stacks = v.first;
        e.total = v.second;
        e.material = invsort::materialRank(e.name);
        e.armorSlot = invsort::armorSlotRank(e.name);
        e.gameClass = itemClassRank(reinterpret_cast<const void *>(e.item), e.name, e.block);
    }
    return true;
}

void dumpChestEntries(const char *tag, const std::vector<Entry> &entries) {
    if (!debugDumpEnabled()) return;
    log().line("[dump] %s n=%zu", tag, entries.size());
    for (const auto &e : entries) {
        const char *cat = (e.cat >= 0 && e.cat < rules().categoryCount())
                              ? rules().category(e.cat).label.c_str()
                              : "-";
        log().line("[dump] %s slot=%02d cnt=%2d cls=%s raw=%s cat=%s mat=%d armor=%d st=%d tot=%d id=%s var=%s",
                   tag, e.slot, e.count, gameClassNameC(e.gameClass),
                   rttiNameOf(reinterpret_cast<const void *>(e.item)).c_str(), cat, e.material, e.armorSlot,
                   e.stacks, e.total, e.name.c_str(), e.variant.c_str());
    }
}

bool chestEntryLess(const Entry &a, const Entry &b) {
    if (idSortEnabled()) {
        if (a.name != b.name) return a.name < b.name;
        if (a.count != b.count) return a.count > b.count;
        return a.slot < b.slot;
    }
    int ca = 0, cb = 0;
    if (rulesSortEnabled()) {
        ca = a.cat < 0 ? rules().categoryCount() : a.cat;
        cb = b.cat < 0 ? rules().categoryCount() : b.cat;
    } else {
        ca = a.gameClass;
        cb = b.gameClass;
    }
    if (ca != cb) return ca < cb;
    if (a.stacks != b.stacks) return a.stacks > b.stacks;
    if (a.total != b.total) return a.total > b.total;
    if (a.armorSlot >= 0 && b.armorSlot >= 0) {
        if (a.armorSlot != b.armorSlot) return a.armorSlot < b.armorSlot;
        if (a.material != b.material) return a.material > b.material;
    } else if (a.material != b.material) {
        return a.material > b.material;
    }
    if (a.name != b.name) return a.name < b.name;
    if (a.variant != b.variant) return a.variant < b.variant;
    if (a.count != b.count) return a.count > b.count;
    return a.slot < b.slot;
}

std::uintptr_t currentOpenManagerVtable() {
    if (!g_lastPlayer) return 0;
    std::uintptr_t mgr = 0;
    if (!readU64(untag(reinterpret_cast<std::uintptr_t>(g_lastPlayer)) + layout().playerOpenContainerModel, mgr)) return 0;
    mgr = untag(mgr);
    if (!mgr) return 0;
    std::uintptr_t vt = 0;
    if (!readU64(mgr, vt)) return 0;
    return untag(vt);
}

void startSort() {
    if (!sorterReady()) { log().line("[chest] rules not ready"); return; }
    const std::uintptr_t base = moduleBase();
    const std::uintptr_t openVt = currentOpenManagerVtable();
    if (openVt != base + layout().chestManagerVtableRva) {
        log().line("[chest] sort ignored: open container is not a chest/storage (manager vt=0x%zx)",
                   static_cast<std::size_t>(openVt));
        return;
    }
    const std::uintptr_t controller = findChestController();
    if (!controller) { log().line("[chest] sort: no open chest controller"); return; }
    if (!g_moveOrig) { log().line("[chest] sort: move driver not hooked"); return; }
    std::uintptr_t manager = 0, model = 0, items = 0;
    int slots = 0;
    std::string why;
    if (!resolveFromController(reinterpret_cast<void *>(controller), manager, model, items, slots, why)) {
        log().line("[chest] sort: resolve failed: %s", why.c_str());
        return;
    }
    if (!screenLiveFor(manager)) {
        log().line("[chest] sort: chest screen is not the live one");
        return;
    }
    g_liveController = controller;
    g_liveManager = manager;
    g_liveItems = items;
    g_liveSlots = slots;

    g_target.clear();
    g_fastMoves = !g_repairMode;
    std::vector<Entry> entries;
    readChestEntries(items, slots, entries);
    dumpChestEntries("chest-before", entries);
    g_before.clear();
    for (const auto &e : entries) g_before[std::to_string(e.item)] += e.count;
    int snapshotTotal = 0;
    for (const auto &e : entries) snapshotTotal += e.count;
    log().line("[chest] snapshot slots=%d items=%d total=%d", slots, static_cast<int>(entries.size()),
               snapshotTotal);

    if (!g_skipMerge) {
        std::map<std::string, std::vector<int>> groups;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            groups[std::to_string(entries[i].item) + "#" + std::to_string(entries[i].nbt)].push_back(
                static_cast<int>(i));
        }
        std::vector<Move> merges;
        for (auto &kv : groups) {
            auto &v = kv.second;
            if (v.size() < 2) continue;
            std::sort(v.begin(), v.end(), [&](int a, int b) {
                return entries[static_cast<std::size_t>(a)].count > entries[static_cast<std::size_t>(b)].count;
            });
            const int cap = entries[static_cast<std::size_t>(v.front())].cap;
            if (cap <= 1) continue;
            // 只处理未满的栈：满栈已经是终点，不能当源，也不能当目标。
            // 目标满了要换下一个未满栈；源超上限的余量留在源格，自动成为新目标。
            std::vector<int> parts;
            for (int idx : v) {
                const int c = entries[static_cast<std::size_t>(idx)].count;
                if (c > 0 && c < cap) parts.push_back(idx);
            }
            if (parts.size() < 2) continue;
            std::sort(parts.begin(), parts.end(), [&](int a, int b) {
                return entries[static_cast<std::size_t>(a)].count > entries[static_cast<std::size_t>(b)].count;
            });
            std::size_t ti = 0, si = 1;
            while (si < parts.size()) {
                const int t = parts[ti];
                const int src = parts[si];
                if (t == src) { ++si; continue; }
                int &tc = entries[static_cast<std::size_t>(t)].count;
                int &sc = entries[static_cast<std::size_t>(src)].count;
                if (tc >= cap) { ti = si; continue; }       // 目标满：改用当前源当目标
                if (sc <= 0) { ++si; continue; }            // 源空：下一个
                const int sum = tc + sc;
                const int newDst = sum < cap ? sum : cap;
                const int newSrc = sum - newDst;
                merges.push_back(Move{entries[static_cast<std::size_t>(src)].slot,
                                      entries[static_cast<std::size_t>(t)].slot, newDst, newSrc});
                tc = newDst;
                sc = newSrc;
                if (newSrc > 0) {
                    ti = si;       // 源余量成为新目标
                    ++si;
                } else {
                    ++si;
                }
            }
        }
        if (!merges.empty()) {
            g_plan = std::move(merges);
            g_mergeMode = true;
            g_step = g_applied = 0;
            g_waitTicks = -1;
            g_phase = Phase::Running;
            log().line("[chest] merge plan %zu moves slots=%d items=%d", g_plan.size(), slots,
                       static_cast<int>(entries.size()));
            return;
        }
    }
    g_mergeMode = false;

    std::vector<int> order(entries.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        return chestEntryLess(entries[static_cast<std::size_t>(a)], entries[static_cast<std::size_t>(b)]);
    });

    std::vector<int> targetAt(static_cast<std::size_t>(slots), -1);
    std::vector<int> curAt(static_cast<std::size_t>(slots), -1);
    for (std::size_t r = 0; r < order.size(); ++r) targetAt[r] = order[r];
    for (std::size_t i = 0; i < entries.size(); ++i) curAt[static_cast<std::size_t>(entries[i].slot)] = static_cast<int>(i);

    // 满箱没有空格：用 driver 的交换语义做纯交换排序。
    // 同类物品视为同一组（item 指针相同即可互换），避免把同类栈“交换”成合并。
    if (entries.size() == static_cast<std::size_t>(slots)) {
        std::vector<std::uintptr_t> curGroup(static_cast<std::size_t>(slots), 0);
        std::vector<std::uintptr_t> targetGroup(static_cast<std::size_t>(slots), 0);
        for (const auto &e : entries) curGroup[static_cast<std::size_t>(e.slot)] = e.item;

        std::vector<int> sorder(entries.size());
        std::iota(sorder.begin(), sorder.end(), 0);
        std::sort(sorder.begin(), sorder.end(), [&](int a, int b) {
            const Entry &x = entries[static_cast<std::size_t>(a)];
            const Entry &y = entries[static_cast<std::size_t>(b)];
            if (x.item == y.item) return x.slot < y.slot;   // 同类保持原槽序
            return chestEntryLess(x, y);
        });
        for (std::size_t r = 0; r < sorder.size(); ++r) {
            targetGroup[r] = entries[static_cast<std::size_t>(sorder[r])].item;
        }
        std::map<std::uintptr_t, int> cntCur, cntTarget;
        for (auto g : curGroup) ++cntCur[g];
        for (auto g : targetGroup) ++cntTarget[g];
        if (cntCur != cntTarget) { log().line("[chest] swap plan: group multiset mismatch"); return; }

        std::vector<Move> swaps;
        std::string fail;
        for (int guard = 0; guard < slots * 4 + 8; ++guard) {
            int bad = -1;
            for (int i = 0; i < slots; ++i) {
                if (curGroup[static_cast<std::size_t>(i)] != targetGroup[static_cast<std::size_t>(i)]) {
                    bad = i;
                    break;
                }
            }
            if (bad < 0) break;
            const std::uintptr_t want = targetGroup[static_cast<std::size_t>(bad)];
            // 只挑“位置也不对”的 want：如果 want 已经在正确槽位，拿它来换会把
            // 一个已正确的槽位打破，重复组（同类多栈）会因此来回震荡。
            int j = -1;
            for (int i = 0; i < slots; ++i) {
                if (curGroup[static_cast<std::size_t>(i)] == want &&
                    curGroup[static_cast<std::size_t>(i)] != targetGroup[static_cast<std::size_t>(i)]) {
                    j = i;
                    break;
                }
            }
            if (j < 0) { fail = "swap target vanished (all correct)"; break; }
            const std::uintptr_t old = curGroup[static_cast<std::size_t>(bad)];
            if (old == want) { fail = "same group swap"; break; }
            swaps.push_back(Move{bad, j, 0, 0, want, old});
            std::swap(curGroup[static_cast<std::size_t>(bad)], curGroup[static_cast<std::size_t>(j)]);
        }
        if (!fail.empty()) { log().line("[chest] swap plan failed: %s", fail.c_str()); return; }
        int left = 0;
        for (int i = 0; i < slots; ++i) {
            if (curGroup[static_cast<std::size_t>(i)] != targetGroup[static_cast<std::size_t>(i)]) ++left;
        }
        if (left != 0) { log().line("[chest] swap plan did not converge (%d left)", left); return; }
        if (swaps.empty()) { log().line("[chest] already sorted (merges=%d)", g_mergeMoves); return; }
        g_target.assign(static_cast<std::size_t>(slots), Entry{});
        for (int r = 0; r < slots; ++r) {
            g_target[static_cast<std::size_t>(r)] = entries[static_cast<std::size_t>(sorder[static_cast<std::size_t>(r)])];
            g_target[static_cast<std::size_t>(r)].slot = r;
        }
        g_plan = std::move(swaps);
        g_swapSortMode = true;
        g_step = g_applied = 0;
        g_waitTicks = -1;
        g_phase = Phase::Running;
        log().line("[chest] swap plan %zu moves (full chest, %d slots)", g_plan.size(), slots);
        return;
    }
    g_swapSortMode = false;

    // 非满箱：沿置换环推进（1.04x 下界，来自 v9.34 的链式跟进）。
    // 目标布局：前 k 格放排序后的 entries，后面是空格。
    const int k = static_cast<int>(entries.size());
    std::vector<int> targetSlotOfEntry(entries.size(), -1);
    for (std::size_t r = 0; r < order.size(); ++r) targetSlotOfEntry[static_cast<std::size_t>(order[r])] =
        static_cast<int>(r);

    std::vector<int> rankAt(static_cast<std::size_t>(slots), -1);
    std::vector<int> slotOfRank(static_cast<std::size_t>(k), -1);
    for (int slot = 0; slot < slots; ++slot) {
        const int e = curAt[static_cast<std::size_t>(slot)];
        if (e < 0 || e >= k) continue;
        const int r = targetSlotOfEntry[static_cast<std::size_t>(e)];
        if (r < 0) continue;
        rankAt[static_cast<std::size_t>(slot)] = r;
        slotOfRank[static_cast<std::size_t>(r)] = slot;
    }

    std::vector<Move> plan;
    std::string fail;
    for (int guard = 0; guard < slots * 4 + 16; ++guard) {
        // ① 目标区里的空位，直接把它该有的物品搬进来（1 步到位）。
        int h = -1;
        for (int i = 0; i < k; ++i) {
            if (rankAt[static_cast<std::size_t>(i)] < 0 && slotOfRank[static_cast<std::size_t>(i)] != i) {
                h = i;
                break;
            }
        }
        if (h >= 0) {
            const int src = slotOfRank[static_cast<std::size_t>(h)];
            if (src < 0 || rankAt[static_cast<std::size_t>(src)] != h) { fail = "cycle rank mismatch"; break; }
            plan.push_back(Move{src, h});
            rankAt[static_cast<std::size_t>(h)] = h;
            slotOfRank[static_cast<std::size_t>(h)] = h;
            rankAt[static_cast<std::size_t>(src)] = -1;
            continue;
        }
        // ② 还有错位物品？
        int bad = -1;
        for (int i = 0; i < slots; ++i) {
            const int r = rankAt[static_cast<std::size_t>(i)];
            if (r >= 0 && r != i) { bad = i; break; }
        }
        if (bad < 0) break;
        // ③ 破环：优先寄放到目标区之外的空格，避免打扰未处理的目标格。
        int scratch = -1;
        for (int i = k; i < slots; ++i) {
            if (rankAt[static_cast<std::size_t>(i)] < 0) { scratch = i; break; }
        }
        if (scratch < 0) {
            for (int i = 0; i < slots; ++i) {
                if (rankAt[static_cast<std::size_t>(i)] < 0) { scratch = i; break; }
            }
        }
        if (scratch < 0) { fail = "chest full: need one empty slot"; break; }
        const int r = rankAt[static_cast<std::size_t>(bad)];
        plan.push_back(Move{bad, scratch});
        rankAt[static_cast<std::size_t>(scratch)] = r;
        slotOfRank[static_cast<std::size_t>(r)] = scratch;
        rankAt[static_cast<std::size_t>(bad)] = -1;
    }
    for (int i = 0; i < k; ++i) {
        if (rankAt[static_cast<std::size_t>(i)] != i) { fail = "cycle did not converge"; break; }
    }
    if (!fail.empty()) { log().line("[chest] plan failed: %s", fail.c_str()); return; }
    int mismatch = 0;
    for (int i = k; i < slots; ++i) {
        if (rankAt[static_cast<std::size_t>(i)] >= 0) ++mismatch;
    }
    if (mismatch != 0) { log().line("[chest] plan did not converge (%d leftovers)", mismatch); return; }
    if (plan.empty()) { log().line("[chest] already sorted (merges=%d)", g_mergeMoves); return; }
    g_target.assign(static_cast<std::size_t>(slots), Entry{});
    for (std::size_t r = 0; r < order.size(); ++r) {
        g_target[r] = entries[static_cast<std::size_t>(order[r])];
        g_target[r].slot = static_cast<int>(r);
    }

    g_plan = std::move(plan);
    g_step = g_applied = 0;
    g_waitTicks = -1;
    g_phase = Phase::Running;
    log().line("[chest] plan %zu moves slots=%d items=%d", g_plan.size(), slots,
               static_cast<int>(entries.size()));
}

bool verifyChestLayout() {
    if (g_target.empty()) return true;
    std::vector<Entry> cur;
    readChestEntries(g_liveItems, g_liveSlots, cur);
    int bad = 0;
    for (int slot = 0; slot < g_liveSlots; ++slot) {
        const Entry &want = g_target[static_cast<std::size_t>(slot)];
        const Entry *have = nullptr;
        for (const auto &e : cur) {
            if (e.slot == slot) { have = &e; break; }
        }
        const int hc = have ? have->count : 0;
        // 只比物品 + 数量：移动栈会复制 NBT，指针变化不算错位。
        const bool ok = want.count == hc && (hc == 0 || want.item == have->item);
        if (!ok) {
            ++bad;
            if (bad <= 6) {
                log().line("[chest] verify slot %d want %d/%zx have %d/%zx", slot, want.count,
                           static_cast<std::size_t>(want.item), hc,
                           static_cast<std::size_t>(have ? have->item : 0));
            }
        }
    }
    log().line("[chest] layout verify %s mismatches=%d", bad ? "MISMATCH" : "OK", bad);
    return bad == 0;
}

void stepSort() {
    if (g_phase != Phase::Running) return;
    if (!chestScreenLive()) { abortSort("chest screen closed"); return; }
    if (g_fastMoves) {
        const int batch = g_repairMode ? 1 : swapBatch();
        int issued = 0;
        while (issued < batch && g_step < g_plan.size()) {
            const Move m = g_plan[g_step];
            issueMove(m.src, m.dst);
            ++g_step;
            ++g_applied;
            ++issued;
        }
        if (g_step >= g_plan.size()) {
            if (g_mergeMode) {
                log().line("[chest] merge done moves=%zu", g_applied);
                g_mergeMoves += static_cast<int>(g_applied);
                g_mergeMode = false;
                g_skipMerge = true;
                g_phase = Phase::Idle;
                g_plan.clear();
                g_step = g_applied = 0;
                g_waitTicks = -1;
                g_settle = 2;
                g_settleAction = 1;
                log().line("[chest] merge settle 2 ticks before sort");
            } else {
                g_phase = Phase::Idle;
                g_settle = 5;
                g_settleAction = 2;
                log().line("[chest] settle 5 ticks before verify");
            }
        }
        return;
    }
    if (g_waitTicks >= 0) {
        const int sc = chestCount(g_liveItems, g_lastSrc);
        const int dc = chestCount(g_liveItems, g_lastDst);
        const bool itemsOk = !g_swapSortMode ||
                             (itemAt(g_liveItems, g_lastSrc) == g_expectSrcItem &&
                              itemAt(g_liveItems, g_lastDst) == g_expectDstItem);
        const bool countsOk = g_swapSortMode ? (sc > 0 && dc > 0)
                                             : (sc == g_expectSrc && dc == g_expectDst);
        if (countsOk && itemsOk) {
            ++g_applied;
            g_waitTicks = -1;
            // 确认成功立即在同一 tick 发下一步（1 步/tick，不再额外空一 tick）。
        } else {
            if (++g_waitTicks > 20) {
                log().line("[chest] move not applied: s%d=%d s%d=%d (expect %d/%d)", g_lastSrc, sc,
                           g_lastDst, dc, g_expectSrc, g_expectDst);
                abortSort("move not applied");
            }
            return;
        }
    }
    if (g_applied >= g_plan.size()) {
        if (g_mergeMode) {
            log().line("[chest] merge phase done moves=%zu", g_applied);
            g_mergeMoves += static_cast<int>(g_applied);
            g_mergeMode = false;
            g_skipMerge = true;
            g_phase = Phase::Idle;
            g_plan.clear();
            g_step = g_applied = 0;
            g_waitTicks = -1;
            g_settle = 5;
            g_settleAction = 1;
            log().line("[chest] merge settle 5 ticks before sort");
            return;
        }
        g_phase = Phase::Idle;
        g_settle = 5;
        g_settleAction = 2;
        log().line("[chest] settle 5 ticks before totals check");
        return;
    }
    if (g_step >= g_plan.size()) return;

    const Move m = g_plan[g_step];
    const int sc = chestCount(g_liveItems, m.src);
    const int dc = chestCount(g_liveItems, m.dst);
    if (g_swapSortMode) {
        log().line("[chest] swap s%d<->s%d", m.src, m.dst);
    } else if (g_mergeMode) {
        log().line("[chest] merge s%d(%d) -> s%d(%d) expect src=%d dst=%d", m.src, sc, m.dst, dc,
                   m.expectedSrc, m.expectedDst);
    }
    // 合并步的目标本来就不是空的：期望 dst 当前数量 + src 数量 == expectedDst。
    // 排序步仍然要求目标是空格。
    if (g_swapSortMode) {
        if (sc <= 0 || dc <= 0 || itemAt(g_liveItems, m.src) != m.dstItem ||
            itemAt(g_liveItems, m.dst) != m.srcItem) {
            log().line("[chest] swap precondition failed: s%d=%d/%zx s%d=%d/%zx", m.src, sc,
                       static_cast<std::size_t>(itemAt(g_liveItems, m.src)), m.dst, dc,
                       static_cast<std::size_t>(itemAt(g_liveItems, m.dst)));
            abortSort("swap precondition");
            return;
        }
    } else if (g_mergeMode) {
        if (sc <= 0 || m.expectedDst <= 0 || dc + sc != m.expectedDst + m.expectedSrc) {
            log().line("[chest] merge precondition failed: s%d=%d s%d=%d expect %d/%d", m.src, sc, m.dst,
                       dc, m.expectedDst, m.expectedSrc);
            abortSort("merge precondition");
            return;
        }
    } else if (sc <= 0 || dc != 0) {
        log().line("[chest] precondition failed: s%d=%d s%d=%d", m.src, sc, m.dst, dc);
        abortSort("precondition");
        return;
    }
    issueMove(m.src, m.dst);   // 返回值不参与判断，读回数量才是准据
    g_lastSrc = m.src;
    g_lastDst = m.dst;
    g_expectDst = m.expectedDst > 0 ? m.expectedDst : sc;
    g_expectSrc = m.expectedSrc;
    g_expectSrcItem = m.srcItem;
    g_expectDstItem = m.dstItem;
    g_waitTicks = 0;
    ++g_step;
}

std::uintptr_t g_cachedChestController = 0;

std::uintptr_t findChestController() {
    const std::uintptr_t base = moduleBase();
    if (!base) return 0;
    auto isLive = [&](std::uintptr_t addr) -> bool {
        if (!addr) return false;
        std::uint64_t vptr = 0;
        if (!readU64(addr, vptr) || untag(vptr) != base + layout().chestControllerVtableRva) {
            return false;
        }
        std::uintptr_t mgr = 0, cur = 0;
        if (!readU64(addr + 0xA0, mgr)) return false;
        if (!g_lastPlayer || !readU64(untag(reinterpret_cast<std::uintptr_t>(g_lastPlayer)) + layout().playerOpenContainerModel, cur)) {
            return false;
        }
        return untag(mgr) == untag(cur);
    };
    if (g_cachedChestController && isLive(g_cachedChestController)) return g_cachedChestController;
    // 26.70 没有 RTTI 类名：按 vtable + (+0xA0 == 当前打开的模型) 直接定位。
    std::uintptr_t curModel = 0;
    if (!g_lastPlayer ||
        !readU64(untag(reinterpret_cast<std::uintptr_t>(g_lastPlayer)) + layout().playerOpenContainerModel, curModel)) {
        log().line("[chest] controller scan skipped: no open container model");
        return 0;
    }
    const auto t0 = std::chrono::steady_clock::now();
    const std::uintptr_t addr = findObjectByVtableAndField(base + layout().chestControllerVtableRva, 0xA0, untag(curModel));
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    log().line("[chest] controller scan %.0f ms -> 0x%zx", static_cast<double>(ms),
               static_cast<std::size_t>(addr));
    if (addr && !isLive(addr)) {
        log().line("[chest] scan found a non-live controller, ignored");
        g_cachedChestController = 0;
        return 0;
    }
    g_cachedChestController = addr;
    return addr;
}

void buildSlotRefName(std::array<std::byte, 0x20> &ref, int slot, const char *name) {
    ref.fill(std::byte{0});
    const std::size_t n = std::strlen(name);
    ref[0] = static_cast<std::byte>(n << 1);
    std::memcpy(ref.data() + 1, name, n);
    std::memcpy(ref.data() + 0x18, &slot, sizeof(slot));
}

void buildViewNamed(std::array<std::byte, kViewBytes> &view, int slot, const char *name) {
    view.fill(std::byte{0});
    std::array<std::byte, 0x20> ref{};
    buildSlotRefName(ref, slot, name);
    std::memcpy(view.data(), ref.data(), ref.size());
}

void buildView(std::array<std::byte, kViewBytes> &view, int slot) {
    buildViewNamed(view, slot, "container_items");
}

std::uintptr_t itemAt(std::uintptr_t items, int slot) {
    std::byte buf[kStackBytes] = {};
    if (!safeRead(items + static_cast<std::uintptr_t>(slot) * kStackBytes, buf, kStackBytes)) return 0;
    std::uintptr_t block = 0, item = 0;
    std::memcpy(&block, buf + 0x08, 8);
    if (!block || !readU64(untag(block), item)) return 0;
    return untag(item);
}

} // namespace

namespace {
bool localKeyFor(int slot, std::uint32_t &key) {
    if (slot < 9 || slot > 35) return false;
    key = static_cast<std::uint32_t>(slot - 9);
    return true;
}
}

namespace {
void *registryEntry(std::uintptr_t controller, const char *name) {
    const std::uintptr_t base = moduleBase();
    if (!base || !controller || !name) return nullptr;
    unsigned char ref[0x20] = {};
    const std::size_t n = std::strlen(name);
    if (n == 0 || n > 22) return nullptr;
    ref[0] = static_cast<unsigned char>(n << 1);
    std::memcpy(ref + 1, name, n);
    using LookupFn = void *(*)(void *, const void *);
    auto lookup = reinterpret_cast<LookupFn>(base + layout().registryLookupRva);
    return lookup(reinterpret_cast<void *>(controller + 0x28), ref);
}

bool inventorySelfAlive(std::uintptr_t ctl) {
    std::uint64_t vptr = 0, model = 0;
    if (!ctl || !g_invSelfVtable || !readU64(ctl, vptr) || untag(vptr) != g_invSelfVtable) return false;
    if (!readU64(ctl + 0xA0, model) || !untag(model)) return false;
    return true;
}

bool craftControllerAlive(std::uintptr_t ctl) {
    const std::uintptr_t base = moduleBase();
    std::uint64_t vptr = 0, model = 0;
    return base && ctl && readU64(ctl, vptr) && untag(vptr) == base + layout().craftControllerVtableRva &&
           readU64(ctl + 0xA0, model) && untag(model) != 0;
}

// 背包界面 = Crafting 容器管理器：player+OpenContainerModel（26.66 0x578 / 26.70 0x590）指向它的模型（关界面为 0）。
// 控制器按 vtable 扫堆，再用 +0xA0 == 当前模型 做强存活校验（与箱子同款）。
// 缓存按模型地址失效，重开界面/换世界都会重新扫。
// 非背包/箱子容器（熔炉、铁砧等）：模型的控制器类各不相同，通用办法是
// 在堆里找 +0xA0 == 当前模型、且注册表能解析 inventory_items 的控制器。
std::uintptr_t findControllerForModel(std::uintptr_t model, std::string &why) {
    const std::uintptr_t base = moduleBase();
    if (!base || !model) { why = "no model"; return 0; }
    if (g_cachedAnyController && g_cachedAnyModel == model && inventorySelfAlive(g_cachedAnyController)) {
        return g_cachedAnyController;
    }
    const unsigned seq = g_ctlSeq.load(std::memory_order_acquire);
    for (int k = 0; k < kCtlRing; ++k) {
        if (seq == 0) break;
        const unsigned idx = (seq + kCtlRing - 1 - static_cast<unsigned>(k)) % kCtlRing;
        const std::uintptr_t ctl = g_ctlRing[idx].load(std::memory_order_acquire);
        if (!ctl) continue;
        std::uint64_t vptr = 0, m = 0;
        if (!readU64(ctl, vptr) || !readU64(ctl + 0x18, m)) continue;
        if (untag(m) != model) continue;
        vptr = untag(vptr);
        if (vptr <= base || vptr >= base + 0x14000000) continue;
        // 26.70 没有 RTTI 类名：Hud 控制器用 vtable 排除；基类构造环形表里
        // 其余都是 ContainerManagerController 派生类。
        if (vptr == base + layout().hudControllerVtableRva) continue;
        const std::string cls = rttiNameOf(reinterpret_cast<void *>(ctl));
        if (!registryEntry(ctl, "inventory_items")) {
            log().line("[inv] ring ctl=0x%zx cls=%s has no inventory_items", static_cast<std::size_t>(ctl),
                       cls.c_str());
            continue;
        }
        g_cachedAnyModel = model;
        g_cachedAnyController = ctl;
        g_invSelfVtable = vptr;
        log().line("[inv] ring controller=0x%zx cls=%s", static_cast<std::size_t>(ctl), cls.c_str());
        return ctl;
    }
    why = "no controller with inventory_items for this screen";
    return 0;
}

std::uintptr_t findInventoryController(void *player, std::uintptr_t &model, std::string &why) {
    model = 0;
    const std::uintptr_t base = moduleBase();
    if (!base) { why = "no module base"; return 0; }
    std::uintptr_t open = 0;
    if (!player || !readU64(untag(reinterpret_cast<std::uintptr_t>(player)) + layout().playerOpenContainerModel, open)) {
        why = "no open container model";
        return 0;
    }
    open = untag(open);
    if (!open) { why = "no container screen open"; return 0; }
    std::uint64_t ovt = 0;
    if (!readU64(open, ovt)) { why = "open model unreadable"; return 0; }
    const std::uintptr_t vt = untag(ovt);
    if (vt == base + layout().chestManagerVtableRva) {
        // 箱子界面里背包格也可见：箱子控制器的注册表同样有 inventory_items，
        // 直接拿它当 self，不必单独开物品栏。
        const std::uintptr_t ctl = findChestController();
        if (!ctl) { why = "chest screen is open but its controller is not live"; return 0; }
        if (!registryEntry(ctl, "inventory_items")) {
            why = "chest registry has no inventory_items";
            return 0;
        }
        model = open;
        return ctl;
    }
    if (vt != base + layout().craftModelVtableRva) {
        model = open;
        // 非背包界面（熔炉/铁砧等）：通用反查带 inventory_items 的控制器。
        return findControllerForModel(open, why);
    }
    model = open;
    // 构造钩子拿到的真对象：+0xA0 必须是这次打开界面的模型。
    const std::uintptr_t hooked = g_craftCtor.load(std::memory_order_acquire);
    if (hooked) {
        std::uint64_t m = 0;
        if (craftControllerAlive(hooked) && readU64(hooked + 0xA0, m) && untag(m) == model) {
            g_cachedCraftController = hooked;
            return hooked;
        }
    }
    if (g_cachedCraftController) {
        std::uint64_t m = 0;
        if (craftControllerAlive(g_cachedCraftController) &&
            readU64(g_cachedCraftController + 0xA0, m) && untag(m) == model) {
            return g_cachedCraftController;
        }
        g_cachedCraftController = 0;
    }
    const auto t0 = std::chrono::steady_clock::now();
    auto hits = findQwordInHeap(base + layout().craftControllerVtableRva, 8);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    log().line("[inv] controller scan %.0f ms hits=%zu", static_cast<double>(ms), hits.size());
    for (auto addr : hits) {
        std::uint64_t vptr = 0, m = 0;
        if (!readU64(addr, vptr) || untag(vptr) != base + layout().craftControllerVtableRva) continue;
        if (!readU64(addr + 0xA0, m) || untag(m) != model) continue;
        // 26.70 无 RTTI：vtable 与 +0xA0 模型双证已足够（构造钩子未命中时才走这里）。
        g_cachedCraftController = addr;
        return addr;
    }
    why = "crafting controller not found";
    return 0;
}

// 只读诊断：列出 controller+0x28 注册表里的键（libc++ unordered_map）。
// 布局：+0 bucket 数组，+8 bucket 数；节点 +0 next、+0x10 键串、+0x28 容器 shared_ptr。
void dumpRegistry(std::uintptr_t ctl, const char *tag) {
    const std::uintptr_t map = ctl + 0x28;
    std::uint64_t buckets = 0, nb = 0;
    if (!readU64(map, buckets) || !readU64(map + 8, nb)) {
        log().line("[inv] %s registry unreadable", tag);
        return;
    }
    std::uint64_t size = 0;
    readU64(map + 0x10, size);
    log().line("[inv] %s registry buckets=%llu size=%llu", tag,
               static_cast<unsigned long long>(nb), static_cast<unsigned long long>(untag(size)));
    if (!buckets || nb == 0 || nb > 4096) return;
    int shown = 0;
    for (std::uint64_t i = 0; i < nb && shown < 48; ++i) {
        std::uint64_t node = 0;
        if (!readU64(buckets + i * 8, node)) continue;
        for (int guard = 0; node && guard < 64 && shown < 48; ++guard) {
            std::byte sb[24] = {};
            if (pladdr::readable(reinterpret_cast<const void *>(node), 0x30)) {
                std::memcpy(sb, reinterpret_cast<const void *>(node + 0x10), sizeof(sb));
            }
            const std::string key = viewName(sb);
            std::uint64_t val = 0;
            readU64(node + 0x28, val);
            val = untag(val);
            std::uint64_t cvt = 0;
            if (val) readU64(val, cvt);
            log().line("[inv] %s reg[%d] key='%s' obj=0x%zx cls=%s", tag, shown, key.c_str(),
                       static_cast<std::size_t>(val),
                       val ? rttiNameOf(reinterpret_cast<void *>(val)).c_str() : "-");
            ++shown;
            std::uint64_t next = 0;
            if (!readU64(node, next)) break;
            node = untag(next);
        }
    }
}

// 背包合成视图：self = CraftingContainerManagerController，集合名 inventory_items，
// 槽键 = 背包格 - 9（真机拖动捕获的键序，0..26）。
bool ensureSyntheticInventoryDriver(void *player, std::string &why) {
    if (!g_moveOrig) { why = "move driver not hooked"; return false; }
    std::uintptr_t model = 0;
    const std::uintptr_t ctl = findInventoryController(player, model, why);
    if (!ctl) return false;
    void *entry = registryEntry(ctl, "inventory_items");
    if (!entry) {
        dumpRegistry(ctl, "sort");
        why = "inventory_items not in screen registry";
        return false;
    }
    g_invDriver.valid = true;
    g_invDriver.self = ctl;
    std::uint64_t selfVt = 0;
    if (readU64(ctl, selfVt)) g_invSelfVtable = untag(selfVt);
    log().line("[inv] controller=0x%zx model=0x%zx entry=0x%zx cls=%s",
               static_cast<std::size_t>(ctl), static_cast<std::size_t>(model),
               reinterpret_cast<std::uintptr_t>(entry),
               rttiNameOf(reinterpret_cast<void *>(ctl)).c_str());
    why = "screen controller (no drag)";
    return true;
}
} // namespace

bool inventoryDriverResolve(void *player, std::string &why) {
    why.clear();
    if (!g_moveOrig) { why = "move driver not available"; return false; }
    return ensureSyntheticInventoryDriver(player, why);
}

bool inventoryDriverSwap(int a, int b, std::string &why) {
    why.clear();
    if (!g_moveOrig) { why = "move driver not available"; return false; }
    std::uint32_t ka = 0, kb = 0;
    if (!localKeyFor(a, ka) || !localKeyFor(b, kb)) { why = "slot outside 9..35"; return false; }
    const std::uintptr_t ctl = g_invDriver.self;
    if (!g_invDriver.valid || !inventorySelfAlive(ctl)) {
        why = "inventory controller is not live";
        g_invDriver = InvDriver{};
        return false;
    }
    std::array<std::byte, kViewBytes> d{};
    std::array<std::byte, kViewBytes> s{};
    buildViewNamed(d, static_cast<int>(kb), "inventory_items");
    buildViewNamed(s, static_cast<int>(ka), "inventory_items");
    g_moveOrig(reinterpret_cast<void *>(ctl), 1, d.data(), s.data(), reinterpret_cast<void *>(1), 0, 1, 0);
    return true;
}

bool inventoryDriverMerge(int src, int dst, std::string &why) {
    return inventoryDriverSwap(src, dst, why);
}

bool initChest() {
    if (!sorterReady()) { log().line("[chest] rules not ready"); return false; }
    log().line("[chest] ready categories=%d", rules().categoryCount());
    return true;
}

namespace {
void controllerCtorDetour(void *self, const void *modelPair) {
    if (g_baseCtorOrig) g_baseCtorOrig(self, modelPair);
    if (!self) return;
    const unsigned i = g_ctlSeq.fetch_add(1, std::memory_order_acq_rel);
    g_ctlRing[i % kCtlRing].store(reinterpret_cast<std::uintptr_t>(self), std::memory_order_release);
}
} // namespace

bool installControllerCtorHook() {
    const std::uintptr_t base = moduleBase();
    if (!base) { log().line("[inv] no module base, controller ctor hook skipped"); return false; }
    const std::uintptr_t addr = base + layout().controllerBaseCtorRva;
    const unsigned char expect[16] = {0xfd, 0x7b, 0xbd, 0xa9, 0xf6, 0x57, 0x01, 0xa9,
                                      0xf4, 0x4f, 0x02, 0xa9, 0xfd, 0x03, 0x00, 0x91};
    if (!pladdr::readable(reinterpret_cast<const void *>(addr), sizeof(expect))) {
        log().line("[inv] controller ctor unreadable at 0x%zx", static_cast<std::size_t>(addr));
        return false;
    }
    if (std::memcmp(reinterpret_cast<const void *>(addr), expect, sizeof(expect)) != 0) {
        log().line("[inv] controller ctor byte mismatch at 0x%zx", static_cast<std::size_t>(addr));
        return false;
    }
    const int rc = pl::memory::hook(reinterpret_cast<void *>(addr),
                                    reinterpret_cast<void *>(&controllerCtorDetour),
                                    reinterpret_cast<void **>(&g_baseCtorOrig));
    log().line("[inv] controller ctor hook rc=%d orig=%p", rc, reinterpret_cast<void *>(g_baseCtorOrig));
    return rc == 0;
}

bool installMoveDriver() {
    const std::uintptr_t base = moduleBase();
    if (!base) { log().line("[move] no module base"); return false; }
    const std::uintptr_t addr = base + layout().moveDriverRva;
    const unsigned char expect[16] = {0xfd, 0x7b, 0xba, 0xa9, 0xfc, 0x6f, 0x01, 0xa9,
                                      0xfa, 0x67, 0x02, 0xa9, 0xf8, 0x5f, 0x03, 0xa9};
    if (!pladdr::readable(reinterpret_cast<const void *>(addr), sizeof(expect))) {
        log().line("[move] driver unreadable at 0x%zx", static_cast<std::size_t>(addr));
        return false;
    }
    if (std::memcmp(reinterpret_cast<const void *>(addr), expect, sizeof(expect)) != 0) {
        log().line("[move] driver byte mismatch at 0x%zx", static_cast<std::size_t>(addr));
        return false;
    }
    g_moveOrig = reinterpret_cast<MoveFn>(addr);
    log().line("[move] driver=0x%zx", static_cast<std::size_t>(addr));
    return true;
}

namespace {
// 只记录，不拦：先跑原构造，再核对 vptr 是 26.66 的 Crafting 控制器。
void craftCtorDetour(void *self, const void *model) {
    if (g_craftCtorOrig) g_craftCtorOrig(self, model);
    if (!self) return;
    std::uint64_t vptr = 0;
    if (!readU64(reinterpret_cast<std::uintptr_t>(self), vptr)) return;
    if (!g_craftVtable || untag(vptr) != g_craftVtable) return;
    const auto addr = reinterpret_cast<std::uintptr_t>(self);
    const auto old = g_craftCtor.exchange(addr, std::memory_order_acq_rel);
    if (old != addr) {
        log().line("[inv] crafting ctor=0x%zx model=0x%zx", static_cast<std::size_t>(addr),
                   static_cast<std::size_t>(untag(reinterpret_cast<std::uintptr_t>(model))));
    }
}
} // namespace

bool installCraftControllerHook() {
    const std::uintptr_t base = moduleBase();
    if (!base) { log().line("[inv] no module base, craft ctor hook skipped"); return false; }
    g_craftVtable = base + layout().craftControllerVtableRva;
    const std::uintptr_t addr = base + layout().craftCtorRva;
    // 26.66：sub sp,#0x170 / stp x29,x30,[sp,#0x110] / ...；26.70 栈帧小 0x10，
    // 保存寄存器的 imm 全部减 8（0x110→0x100 等）。两个构建各自校验自己的函数头。
    static const unsigned char kExpectLegacy[20] = {0xff, 0xc3, 0x05, 0xd1, 0xfd, 0x7b, 0x11, 0xa9, 0xfc, 0x6f,
                                                    0x12, 0xa9, 0xfa, 0x67, 0x13, 0xa9, 0xf8, 0x5f, 0x14, 0xa9};
    static const unsigned char kExpect2670[20] = {0xff, 0x83, 0x05, 0xd1, 0xfd, 0x7b, 0x10, 0xa9, 0xfc, 0x6f,
                                                  0x11, 0xa9, 0xfa, 0x67, 0x12, 0xa9, 0xf8, 0x5f, 0x13, 0xa9};
    const unsigned char *expect = sig::isBuild2670() ? kExpect2670 : kExpectLegacy;
    if (!pladdr::readable(reinterpret_cast<const void *>(addr), 20)) {
        log().line("[inv] craft ctor unreadable at 0x%zx", static_cast<std::size_t>(addr));
        return false;
    }
    if (std::memcmp(reinterpret_cast<const void *>(addr), expect, 20) != 0) {
        log().line("[inv] craft ctor byte mismatch at 0x%zx", static_cast<std::size_t>(addr));
        return false;
    }
    const int rc = pl::memory::hook(reinterpret_cast<void *>(addr), reinterpret_cast<void *>(&craftCtorDetour),
                                    reinterpret_cast<void **>(&g_craftCtorOrig));
    log().line("[inv] craft ctor hook rc=%d orig=%p", rc, reinterpret_cast<void *>(g_craftCtorOrig));
    return rc == 0;
}

void requestChestSort() {
    g_skipMerge = false;
    g_mergeMoves = 0;
    g_repairMode = false;
    g_repaired = false;
    g_fastMoves = true;
    g_target.clear();
    g_pendingSort.store(true, std::memory_order_release);
    log().line("[chest] sort requested");
}

bool chestBusy() { return g_phase == Phase::Running; }

void resetChestForPlayer() {
    g_phase = Phase::Idle;
    g_plan.clear();
    g_step = g_applied = 0;
    g_waitTicks = -1;
    g_settle = 0;
    g_settleAction = 0;
    g_mergeMode = false;
    g_skipMerge = false;
    g_swapSortMode = false;
    g_before.clear();
    g_mergeMoves = 0;
    g_lastPlayer = nullptr;
    g_liveController = 0;
    g_liveManager = 0;
    g_liveItems = 0;
    g_liveSlots = 0;
    g_pendingSort.store(false, std::memory_order_release);
    g_cachedChestController = 0;
    g_invDriver = InvDriver{};
    g_cachedCraftController = 0;
    g_cachedAnyModel = 0;
    g_cachedAnyController = 0;
    g_invSelfVtable = 0;
    g_repairMode = false;
    g_repaired = false;
    g_fastMoves = true;
    g_target.clear();
}

namespace {
bool openModelVtable(std::uintptr_t &mgr, std::uintptr_t &vt) {
    mgr = vt = 0;
    void *p = currentPlayer();
    if (!p) return false;
    std::uint64_t m = 0;
    if (!readU64(untag(reinterpret_cast<std::uintptr_t>(p)) + layout().playerOpenContainerModel, m)) return false;
    mgr = untag(m);
    if (!mgr) return false;
    std::uint64_t v = 0;
    if (!readU64(mgr, v)) return false;
    vt = untag(v);
    const std::uintptr_t base = moduleBase();
    return base && vt > base && vt < base + 0x14000000;
}
} // namespace

bool containerScreenOpen() {
    std::uintptr_t mgr = 0, vt = 0;
    return openModelVtable(mgr, vt);
}

bool inventoryScreenOpen() {
    std::uintptr_t mgr = 0, vt = 0;
    if (!openModelVtable(mgr, vt)) return false;
    return vt == moduleBase() + layout().craftModelVtableRva;
}

bool inventorySortAvailable() {
    return containerScreenOpen();   // 任意容器界面都尝试；控制器解析失败时 beginSort 会拒绝
}

int openContainerKind() {
    void *p = currentPlayer();
    if (!p) return 0;
    std::uintptr_t mgr = 0;
    if (!readU64(untag(reinterpret_cast<std::uintptr_t>(p)) + layout().playerOpenContainerModel, mgr)) return 0;
    mgr = untag(mgr);
    if (!mgr) return 0;
    std::uintptr_t vt = 0;
    if (!readU64(mgr, vt)) return 2;
    return untag(vt) == moduleBase() + layout().chestManagerVtableRva ? 1 : 2;
}

void chestTick(void *player) {
    g_lastPlayer = player;
    if (g_pendingSort.exchange(false, std::memory_order_acquire)) startSort();
    if (g_settle > 0) {
        if (--g_settle == 0) {
            const int action = g_settleAction;
            g_settleAction = 0;
            if (action == 1) {
                startSort();
            } else if (action == 2) {
                if (!g_repairMode && !g_repaired && !verifyChestLayout()) {
                    log().line("[chest] layout mismatch -> repair pass (confirmed)");
                    g_repaired = true;
                    g_repairMode = true;
                    g_fastMoves = false;
                    g_skipMerge = true;
                    g_step = g_applied = 0;
                    g_plan.clear();
                    g_waitTicks = -1;
                    g_settle = 0;
                    startSort();
                    return;
                }
                finishSort();
            }
        }
        return;
    }
    if (g_phase == Phase::Running) stepSort();
}

} // namespace invsort::engine
