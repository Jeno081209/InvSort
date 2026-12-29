// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#include "Sorter.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <pladdr.hpp>

#include "GameLayout.hpp"
#include "Mem.hpp"
#include "Writer.hpp"
#include "Driver.hpp"
#include "Chest.hpp"
#include "../core/Log.hpp"
#include "../model/Rules.hpp"

namespace invsort::engine {
namespace {

constexpr std::size_t kStackSize = 0x98;
constexpr std::size_t kStackCount = 0x22;
constexpr std::size_t kItemDescriptionIdSlot = 5;
// ldrb w0,[x0,#0x88]; ret。26.66 在槽 101；26.70 的 Item 虚表少一个槽，最大堆叠在槽 100
// （26.66 槽 100 0x107a1118 经 zword 对应 26.70 槽 99；26.70 槽 100 即 ldrb#0x88）。
std::size_t itemMaxStackSlot() { return sig::isBuild2670() ? 100 : 101; }
constexpr int kSlots = 36;
constexpr int kSortStart = 9;    // 主背包第一格（0-8 快捷栏不碰）
constexpr int kSortCount = 27;

// 箱子：ChestContainerManagerController → registry("container_items") → ContainerModel

struct Entry {
    int slot{-1};
    int count{0};
    std::uintptr_t item{0};
    std::uintptr_t nbt{0};
    std::uintptr_t block{0};
    int cap{0};
    int cat{-1};
    int stacks{0};     // 同种物品（item+nbt）在本次快照里的栈数
    int total{0};      // 同种物品总数量
    int material{0};   // 材质等级，高→低
    int armorSlot{-1}; // 盔甲部位，头 0 → 脚 3
    int gameClass{4};  // 游戏自己的大类：0 block / 1 tool / 2 armor / 3 food / 4 other
    std::string name;
    std::string variant;   // ItemStack::getName()（带 NBT 变体；药水类型等）
};

struct MergeOp {
    int dst{-1};
    int src{-1};
    int dstCount{0};
    int srcCount{0};
};

struct SwapOp {
    int a{-1};
    int b{-1};
    // 计划里的前置状态（模拟布局得到），快速模式不再读实时格算方向。
    int aCount{0};
    int bCount{0};
    std::uintptr_t aItem{0};
    std::uintptr_t bItem{0};
    std::uintptr_t aNbt{0};
    std::uintptr_t bNbt{0};
};

Rules g_rules;
bool g_ready = false;

std::vector<MergeOp> g_merges;
std::vector<SwapOp> g_swaps;
std::size_t g_mergeIndex = 0;
std::size_t g_swapIndex = 0;
bool g_swapRepair = false;       // 快速模式校验失败后的保守修复 pass
bool g_verifyAfterSettle = false;
std::vector<Entry> g_target;     // buildSwaps 算出的目标布局（按槽位）
int g_phase = 0;   // 0=idle 1=merge 2=swap
bool g_mergeEnabled = false;
bool g_idSort = false;
bool g_rulesSort = false;
bool g_debugDump = false;
bool g_driverWrite = false;
int g_swapBatch = 1;
std::chrono::steady_clock::time_point g_sortStart{};
long long elapsedMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                 g_sortStart)
        .count();
}
int g_mergeSettle = 0;
std::size_t g_mergeStacksBefore = 0;
bool g_driverActive = false;
int g_driverWait = -1;
int g_driverSettle = 0;
int g_driverA = -1, g_driverB = -1;
int g_driverExpectA = 0, g_driverExpectB = 0;
std::uintptr_t g_driverItemA = 0, g_driverItemB = 0;
int g_fail = 0;
std::map<std::string, int> g_before;
alignas(16) std::byte g_emptyTemplate[kStackSize] = {};
bool g_haveEmptyTemplate = false;

// 当前整理目标（背包或箱子）
void *g_container = nullptr;
std::uintptr_t g_items = 0;
int g_rangeStart = kSortStart;
int g_rangeCount = kSortCount;
bool g_chest = false;

bool readPtr(std::uintptr_t address, std::uintptr_t &out);

bool readPtr(std::uintptr_t address, std::uintptr_t &out) {
    if (!address || !pladdr::readable(reinterpret_cast<const void *>(address), 8)) return false;
    std::memcpy(&out, reinterpret_cast<const void *>(address), 8);
    return true;
}

int maxStackOf(void *item) {
    if (!item) return 0;
    std::uintptr_t vptr = 0, fn = 0;
    if (!readPtr(reinterpret_cast<std::uintptr_t>(item), vptr)) return 0;
    if (!readPtr(untag(vptr) + itemMaxStackSlot() * 8, fn)) return 0;
    fn = untag(fn);
    const std::uintptr_t base = moduleBase();
    if (base && fn > base && fn < base + 0x14000000) {
        using Fn = int (*)(const void *);
        const int v = reinterpret_cast<Fn>(fn)(item);
        if (v >= 1 && v <= 64) return v;
    }
    unsigned char b = 0;
    if (pladdr::readable(reinterpret_cast<const void *>(reinterpret_cast<std::uintptr_t>(item) + 0x88), 1)) {
        std::memcpy(&b, reinterpret_cast<const void *>(reinterpret_cast<std::uintptr_t>(item) + 0x88), 1);
    }
    return b;
}

std::string itemName(void *item) {
    if (!item) return {};
    std::uintptr_t vptr = 0;
    if (!readPtr(reinterpret_cast<std::uintptr_t>(item), vptr)) return {};
    std::uintptr_t fn = 0;
    if (!readPtr(untag(vptr) + kItemDescriptionIdSlot * 8, fn)) return {};
    fn = untag(fn);
    const std::uintptr_t base = moduleBase();
    if (!base || fn <= base || fn >= base + 0x14000000) return {};
    using Fn = const std::string &(*)(const void *);
    auto f = reinterpret_cast<Fn>(fn);
    if (!f) return {};
    const std::string &raw = f(item);
    if (raw.size() > 128) return {};
    std::string s = raw;
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const char *prefixes[] = {"minecraft:", "item.", "tile.", "name."};
    for (const char *pre : prefixes) {
        const std::string p(pre);
        if (s.rfind(p, 0) == 0) s = s.substr(p.size());
    }
    const char *suffixes[] = {".name", ".desc"};
    for (const char *suf : suffixes) {
        const std::string q(suf);
        if (s.size() > q.size() && s.compare(s.size() - q.size(), q.size(), q) == 0) s.resize(s.size() - q.size());
    }
    return s;
}

std::uintptr_t stackItem(void *player, int slot) {
    alignas(16) std::byte stack[kStackSize] = {};
    if (!readStack(player, slot, stack)) return 0;
    std::uintptr_t block = 0, item = 0;
    std::memcpy(&block, stack + 0x08, 8);
    if (block && readPtr(untag(block), item)) return untag(item);
    return 0;
}

std::vector<Entry> snapshotRange(void *player, std::uintptr_t items, int start, int count,
                                 bool inventorySource) {
    std::vector<Entry> out;
    out.reserve(count);
    for (int i = start; i < start + count; ++i) {
        alignas(16) std::byte stack[kStackSize] = {};
        const bool ok = inventorySource ? readStack(player, i, stack) : readStackAt(items, i, stack);
        if (!ok) continue;
        Entry e;
        e.slot = i;
        std::memcpy(&e.count, stack + kStackCount, 1);
        std::uintptr_t counter = 0, item = 0;
        std::memcpy(&counter, stack + 0x08, 8);
        if (counter && readPtr(untag(counter), item)) e.item = untag(item);
        std::memcpy(&e.nbt, stack + 0x10, 8);
        std::memcpy(&e.block, stack + 0x18, 8);
        e.nbt = untag(e.nbt);
        e.block = untag(e.block);
        if (e.count <= 0 || !e.item) continue;
        e.cap = maxStackOf(reinterpret_cast<void *>(e.item));
        e.name = itemName(reinterpret_cast<void *>(e.item));
        e.variant = stackDisplayName(stack);
        if (e.variant.empty()) e.variant = e.name;
        e.cat = g_rules.classify(e.name);
        out.push_back(std::move(e));
    }
    std::map<std::string, std::pair<int, int>> agg;
    for (const auto &e : out) {
        auto &v = agg[std::to_string(e.item) + "#" + std::to_string(e.nbt)];
        ++v.first;
        v.second += e.count;
    }
    for (auto &e : out) {
        const auto &v = agg[std::to_string(e.item) + "#" + std::to_string(e.nbt)];
        e.stacks = v.first;
        e.total = v.second;
        e.material = invsort::materialRank(e.name);
        e.armorSlot = invsort::armorSlotRank(e.name);
        e.gameClass = itemClassRank(reinterpret_cast<const void *>(e.item), e.name, e.block);
    }
    return out;
}

std::vector<Entry> snapshot(void *player) {
    return g_chest ? snapshotRange(player, g_items, g_rangeStart, g_rangeCount, false)
                   : snapshotRange(player, 0, g_rangeStart, g_rangeCount, true);
}

std::map<std::string, int> totalsOf(const std::vector<Entry> &v) {
    std::map<std::string, int> out;
    for (const auto &e : v) {
        // 只按 Item* 汇总：copyItemStack 出来的 NBT 指针每次可能不同。
        out[std::to_string(e.item)] += e.count;
    }
    return out;
}

const char *gameClassName(int c) {
    switch (c) {
        case 0: return "block";
        case 1: return "tool";
        case 2: return "weapon";
        case 3: return "armor";
        case 4: return "food";
        default: return "other";
    }
}

void dumpEntries(const char *tag, const std::vector<Entry> &v) {
    if (!g_debugDump) return;
    log().line("[dump] %s n=%zu", tag, v.size());
    for (const auto &e : v) {
        const char *cat = (e.cat >= 0 && e.cat < g_rules.categoryCount())
                              ? g_rules.category(e.cat).label.c_str()
                              : "-";
        log().line("[dump] %s slot=%02d cnt=%2d cls=%s raw=%s cat=%s mat=%d armor=%d st=%d tot=%d id=%s var=%s",
                   tag, e.slot, e.count, gameClassName(e.gameClass),
                   rttiNameOf(reinterpret_cast<const void *>(e.item)).c_str(), cat, e.material, e.armorSlot,
                   e.stacks, e.total, e.name.c_str(), e.variant.c_str());
    }
}

bool entryLess(const Entry &a, const Entry &b) {
    if (g_idSort) {
        if (a.name != b.name) return a.name < b.name;
        if (a.count != b.count) return a.count > b.count;
        return a.slot < b.slot;
    }
    int ca = 0, cb = 0;
    if (g_rulesSort) {
        ca = a.cat < 0 ? g_rules.categoryCount() : a.cat;
        cb = b.cat < 0 ? g_rules.categoryCount() : b.cat;
    } else {
        ca = a.gameClass;
        cb = b.gameClass;
    }
    if (ca != cb) return ca < cb;
    if (a.stacks != b.stacks) return a.stacks > b.stacks;
    if (a.total != b.total) return a.total > b.total;
    if (a.armorSlot >= 0 && b.armorSlot >= 0) {
        if (a.armorSlot != b.armorSlot) return a.armorSlot < b.armorSlot;   // 盔甲：头→胸→腿→靴
        if (a.material != b.material) return a.material > b.material;
    } else if (a.material != b.material) {
        return a.material > b.material;
    }
    if (a.name != b.name) return a.name < b.name;
    if (a.variant != b.variant) return a.variant < b.variant;   // 同种药水等按变体聚堆
    if (a.count != b.count) return a.count > b.count;
    return a.slot < b.slot;
}

// 合并阶段：只处理“无 NBT 的方块”，且该种类曾出现过 >1 的数量（排除 max=1 的物品）。
void buildMerges(const std::vector<Entry> &entries) {
    g_merges.clear();
    std::map<std::string, std::vector<Entry>> groups;
    for (const auto &e : entries) groups[std::to_string(e.item) + "#" + std::to_string(e.nbt)].push_back(e);

    for (auto &kv : groups) {
        auto &v = kv.second;
        if (v.size() < 2) continue;
        if (v.front().nbt != 0) continue;
        const int cap = v.front().cap;
        if (cap <= 1) continue;                           // 不可堆叠
        std::sort(v.begin(), v.end(), [](const Entry &a, const Entry &b) { return a.count > b.count; });
        Entry dst = v.front();
        for (std::size_t i = 1; i < v.size(); ++i) {
            Entry src = v[i];
            while (dst.count + src.count > cap) {
                const int need = cap - dst.count;
                if (need > 0) {
                    g_merges.push_back(MergeOp{dst.slot, src.slot, cap, src.count - need});
                    src.count -= need;
                    dst.count = cap;
                }
                dst = src;   // 余量成为新的目标堆
                src.count = 0;
                if (dst.count <= 0) break;
            }
            if (src.count > 0) {
                g_merges.push_back(MergeOp{dst.slot, src.slot, dst.count + src.count, 0});
                dst.count += src.count;
            }
        }
    }
}

void buildSwaps(std::vector<Entry> entries) {
    g_swaps.clear();
    g_target.clear();
    if (entries.empty()) return;
    std::vector<Entry> sorted = entries;
    std::sort(sorted.begin(), sorted.end(), entryLess);

    std::vector<Entry> cur(kSlots), target(kSlots);
    for (const auto &e : entries) cur[static_cast<std::size_t>(e.slot)] = e;
    for (std::size_t i = 0; i < sorted.size(); ++i) {
        target[static_cast<std::size_t>(g_rangeStart) + i] = sorted[i];
    }
    g_target.assign(kSlots, Entry{});
    for (int s = 0; s < kSlots; ++s) g_target[static_cast<std::size_t>(s)] = target[static_cast<std::size_t>(s)];

    for (int i = g_rangeStart; i < g_rangeStart + g_rangeCount; ++i) {
        const Entry &want = target[static_cast<std::size_t>(i)];
        const Entry &have = cur[static_cast<std::size_t>(i)];
        if (want.count == have.count && want.item == have.item && want.nbt == have.nbt) continue;
        int j = i + 1;
        for (; j < g_rangeStart + g_rangeCount; ++j) {
            const Entry &c = cur[static_cast<std::size_t>(j)];
            if (c.count == want.count && c.item == want.item && c.nbt == want.nbt) break;
        }
        if (j >= g_rangeStart + g_rangeCount) {
            log().line("[sort] no source for slot %d", i);
            g_swaps.clear();
            return;
        }
        SwapOp op{i, j};
        op.aCount = cur[static_cast<std::size_t>(i)].count;
        op.aItem = cur[static_cast<std::size_t>(i)].item;
        op.aNbt = cur[static_cast<std::size_t>(i)].nbt;
        op.bCount = cur[static_cast<std::size_t>(j)].count;
        op.bItem = cur[static_cast<std::size_t>(j)].item;
        op.bNbt = cur[static_cast<std::size_t>(j)].nbt;
        g_swaps.push_back(op);
        std::swap(cur[static_cast<std::size_t>(i)], cur[static_cast<std::size_t>(j)]);
    }
}

} // namespace

void setMergeEnabled(bool on) { g_mergeEnabled = on; }
void setIdSortEnabled(bool on) { g_idSort = on; }
bool idSortEnabled() { return g_idSort; }
void setRulesSortEnabled(bool on) { g_rulesSort = on; }
bool rulesSortEnabled() { return g_rulesSort; }
void setDebugDump(bool on) { g_debugDump = on; }
bool debugDumpEnabled() { return g_debugDump; }
void setInventoryDriverWrite(bool on) { g_driverWrite = on; }
bool inventoryDriverWriteEnabled() { return g_driverWrite; }
void setSwapBatch(int n) { g_swapBatch = std::clamp(n, 1, 4); }
int swapBatch() { return g_swapBatch; }
const char *sortModeName() {
    if (g_idSort) return "id";
    if (g_rulesSort) return "rules";
    return "default";
}
bool mergeEnabled() { return g_mergeEnabled; }

bool initSorter(const std::string &configDir) {
    std::string err;
    const std::string user = configDir + "/rules.json";
    const std::string def = configDir + "/rules.default.json";
    if (g_rules.loadFromFile(user, err)) {
        log().line("[sorter] rules loaded: %s", user.c_str());
    } else {
        log().line("[sorter] %s: %s; falling back", user.c_str(), err.c_str());
        if (!g_rules.loadFromFile(def, err)) {
            log().line("[sorter] rules load failed: %s", err.c_str());
            g_ready = false;
            return false;
        }
        log().line("[sorter] rules loaded: %s", def.c_str());
    }
    g_ready = true;
    log().line("[sorter] ready categories=%d", g_rules.categoryCount());
    return true;
}

bool sorterReady() { return g_ready; }

std::string itemNameOf(void *item) { return itemName(item); }
int maxStackOfItem(void *item) { return maxStackOf(item); }
const invsort::Rules &rules() { return g_rules; }
bool sortBusy() { return g_phase != 0; }

void resetSorterForPlayer() {
    g_phase = 0;
    g_merges.clear();
    g_swaps.clear();
    g_mergeIndex = 0;
    g_swapIndex = 0;
    g_fail = 0;
    g_driverActive = false;
    g_driverWait = -1;
    g_driverSettle = 0;
    g_mergeSettle = 0;
    g_swapRepair = false;
    g_verifyAfterSettle = false;
    g_target.clear();
    g_before.clear();
    g_haveEmptyTemplate = false;
    g_container = nullptr;
    g_items = 0;
    g_chest = false;
}

bool beginSort(void *player, std::string &why) {
    why.clear();
    if (!g_ready) { why = "sorter not ready"; return false; }
    if (g_phase) { why = "already sorting"; return false; }
    if (!inventorySortAvailable()) {
        why = "inventory/chest screen not open";
        log().line("[sort] ignored (%s)", why.c_str());
        return false;
    }
    // 背包整理固定走主背包（箱子有独立的 Chest 引擎）。
    g_chest = false;
    g_container = nullptr;
    g_items = 0;
    g_rangeStart = kSortStart;
    g_rangeCount = kSortCount;
    g_driverActive = false;
    g_driverWait = -1;
    if (g_driverWrite) {
        std::string dwhy;
        g_driverActive = inventoryDriverResolve(player, dwhy);
        log().line("[sort] server merge=%d (%s)", g_driverActive ? 1 : 0, dwhy.c_str());
        if (!g_driverActive && containerScreenOpen() && !inventoryScreenOpen()) {
            // 非背包界面且拿不到可用控制器：不要退回 legacy（第三方服务器会回滚）。
            why = dwhy;
            log().line("[sort] aborted: %s", dwhy.c_str());
            return false;
        }
    }
    log().line("[sort] state mode=%s merge=%d range=%d..%d", sortModeName(),
               g_mergeEnabled ? 1 : 0, g_rangeStart, g_rangeStart + g_rangeCount - 1);
    auto entries = snapshot(player);
    if (entries.empty()) { why = "empty main inventory"; return false; }
    g_mergeStacksBefore = entries.size();
    dumpEntries("inv-before", entries);

    g_haveEmptyTemplate = false;
    // 箱子模式不做合并，也就不需要玩家背包的空栈模板。
    for (int i = 0; !g_chest && i < 36; ++i) {
        alignas(16) std::byte probe[kStackSize] = {};
        if (!readStack(player, i, probe)) continue;
        if (probe[kStackCount] == std::byte{0}) {
            std::memcpy(g_emptyTemplate, probe, kStackSize);
            g_haveEmptyTemplate = true;
            releaseStack(probe);
            break;
        }
        releaseStack(probe);
    }
    if (!g_haveEmptyTemplate) log().line("[sort] no real empty slot; merges disabled this run");

    g_before = totalsOf(entries);
    g_merges.clear();
    g_swaps.clear();
    g_mergeIndex = 0;
    g_swapIndex = 0;
    g_fail = 0;
    g_swapRepair = false;
    g_verifyAfterSettle = false;
    g_target.clear();
    g_sortStart = std::chrono::steady_clock::now();
    if (!g_chest && g_mergeEnabled && g_haveEmptyTemplate) buildMerges(entries);
    // 驱动合并结束后不再等 5 tick 重算：合并前就按“预测布局”把交换计划算好，
    // 合并一结束直接发交换（顺序由计划前置状态保证，末尾统一校验）。
    if (g_driverActive && !g_merges.empty()) {
        std::vector<Entry> pred(static_cast<std::size_t>(kSlots));
        for (int i = 0; i < kSlots; ++i) pred[static_cast<std::size_t>(i)].slot = i;
        for (const auto &e : entries) pred[static_cast<std::size_t>(e.slot)] = e;
        for (const auto &op : g_merges) {
            if (op.dst >= 0 && op.dst < kSlots) {
                pred[static_cast<std::size_t>(op.dst)].count = op.dstCount;
            }
            if (op.src >= 0 && op.src < kSlots) {
                pred[static_cast<std::size_t>(op.src)].count = op.srcCount;
                if (op.srcCount <= 0) {
                    pred[static_cast<std::size_t>(op.src)].item = 0;
                    pred[static_cast<std::size_t>(op.src)].nbt = 0;
                }
            }
        }
        std::vector<Entry> predEntries;
        for (const auto &e : pred) {
            if (e.count > 0 && e.item) predEntries.push_back(e);
        }
        buildSwaps(predEntries);
        log().line("[sort] predicted swaps=%zu (planned before merge)", g_swaps.size());
    }
    if (g_merges.empty()) {
        buildSwaps(entries);
        g_phase = 2;
        why = std::to_string(g_swaps.size()) + " swaps";
    } else {
        g_phase = 1;
        why = std::to_string(g_merges.size()) + " merges";
    }
    log().line("[sort] begin: %s", why.c_str());
    return true;
}

void finishInventorySort(void *player) {
    auto afterEntries = snapshot(player);
    dumpEntries("inv-after", afterEntries);
    auto after = totalsOf(afterEntries);
    int beforeTotal = 0, afterTotal = 0;
    for (const auto &kv : g_before) beforeTotal += kv.second;
    for (const auto &kv : after) afterTotal += kv.second;
    if (after != g_before) {
        for (const auto &kv : g_before) {
            auto it = after.find(kv.first);
            const int now = it == after.end() ? 0 : it->second;
            if (now != kv.second) log().line("[sort] total %s: %d -> %d", kv.first.c_str(), kv.second, now);
        }
        for (const auto &kv : after) {
            if (g_before.find(kv.first) == g_before.end()) {
                log().line("[sort] total %s: 0 -> %d", kv.first.c_str(), kv.second);
            }
        }
    }
    const bool ok = (after == g_before);
    log().line("[sort] done: merges=%zu swaps=%zu fail=%d totals %s (sum %d -> %d) t=+%lldms",
               g_merges.size(), g_swaps.size(), g_fail, ok ? "conserved" : "MISMATCH", beforeTotal,
               afterTotal, elapsedMs());
    g_phase = 0;
    g_merges.clear();
    g_swaps.clear();
    g_driverWait = -1;
    g_driverSettle = 0;
    g_mergeSettle = 0;
    g_driverActive = false;
    g_swapRepair = false;
    g_verifyAfterSettle = false;
}

bool verifyLayout(void *player) {
    if (g_target.empty()) return true;
    const auto cur = snapshot(player);
    int bad = 0;
    for (int slot = g_rangeStart; slot < g_rangeStart + g_rangeCount; ++slot) {
        const Entry &want = g_target[static_cast<std::size_t>(slot)];
        const Entry *have = nullptr;
        for (const auto &e : cur) {
            if (e.slot == slot) { have = &e; break; }
        }
        const int hc = have ? have->count : 0;
        // 只比物品 + 数量：引擎移动栈会复制 NBT，指针变化不代表错位（实测误报源）。
        const bool ok = want.count == hc && (hc == 0 || want.item == have->item);
        if (!ok) {
            ++bad;
            if (bad <= 6) {
                log().line("[sort] verify slot %d want %d/%zx/%zx have %d/%zx/%zx", slot, want.count,
                           static_cast<std::size_t>(want.item), static_cast<std::size_t>(want.nbt), hc,
                           static_cast<std::size_t>(have ? have->item : 0),
                           static_cast<std::size_t>(have ? have->nbt : 0));
            }
        }
    }
    log().line("[sort] layout verify %s mismatches=%d t=+%lldms", bad ? "MISMATCH" : "OK", bad,
               elapsedMs());
    return bad == 0;
}

void sortTick(void *player) {
    if (!g_phase || !player) return;

    if (g_phase == 1) {
        if (g_driverActive) {
            if (g_mergeIndex >= g_merges.size()) {
                g_mergeIndex = 0;
                g_phase = 2;
                log().line("[sort] driver merge done, swaps=%zu (no settle) t=+%lldms", g_swaps.size(),
                           elapsedMs());
                return;
            }
            // 每 tick 最多 2 步：服务器一步一个往返，1/tick 看起来像“一格一格拖”。
            constexpr int kDriverMergesPerTick = 2;
            for (int n = 0; n < kDriverMergesPerTick && g_mergeIndex < g_merges.size(); ++n) {
                const MergeOp op = g_merges[g_mergeIndex];
                std::string why;
                if (!inventoryDriverMerge(op.src, op.dst, why)) {
                    log().line("[sort] driver merge %d->%d FAIL (%s)", op.src, op.dst, why.c_str());
                    ++g_fail;
                    g_phase = 0;
                    g_merges.clear();
                    g_swaps.clear();
                    return;
                }
                ++g_mergeIndex;
                log().line("[sort] driver merge %d->%d t=+%lldms", op.src, op.dst, elapsedMs());
            }
            if (g_mergeIndex >= g_merges.size()) {
                g_mergeIndex = 0;
                g_phase = 2;
                log().line("[sort] driver merge done, swaps=%zu (no settle) t=+%lldms", g_swaps.size(),
                           elapsedMs());
            }
            return;
        }
        constexpr int kMergesPerTick = 2;
        for (int n = 0; n < kMergesPerTick && g_mergeIndex < g_merges.size(); ++n) {
            const MergeOp op = g_merges[g_mergeIndex++];
            alignas(16) std::byte dstStack[kStackSize] = {};
            alignas(16) std::byte srcStack[kStackSize] = {};
            std::string why;
            if (!readStack(player, op.dst, dstStack)) { ++g_fail; break; }
            dstStack[kStackCount] = static_cast<std::byte>(op.dstCount);
            if (!setSlot(player, op.dst, dstStack, why)) {
                ++g_fail;
                log().line("[sort] merge dst %d FAIL (%s)", op.dst, why.c_str());
                break;
            }
            if (op.srcCount <= 0) {
                setSlot(player, op.src, g_emptyTemplate, why);
            } else if (readStack(player, op.src, srcStack)) {
                srcStack[kStackCount] = static_cast<std::byte>(op.srcCount);
                setSlot(player, op.src, srcStack, why);
            }
            releaseStack(dstStack);
            releaseStack(srcStack);
        }
        if (g_fail) {
            log().line("[sort] aborted in merge phase");
            g_phase = 0;
            g_merges.clear();
            g_swaps.clear();
            return;
        }
        if (g_mergeIndex >= g_merges.size()) {
            auto entries = snapshot(player);
            buildSwaps(entries);
            g_mergeIndex = 0;
            g_phase = 2;
            log().line("[sort] merge phase done, swaps=%zu", g_swaps.size());
        }
        return;
    }

    // phase 2：交换排序
    if (g_driverActive) {
        if (g_fail) { finishInventorySort(player); return; }
        if (g_driverSettle > 0) {
            if (--g_driverSettle == 0) {
                log().line("[sort] driver settle done, checking layout t=+%lldms", elapsedMs());
                if (g_verifyAfterSettle) {
                    g_verifyAfterSettle = false;
                    if (!verifyLayout(player)) {
                        if (!g_swapRepair) {
                            log().line("[sort] layout mismatch -> repair pass (confirmed)");
                            g_swapRepair = true;
                            g_swapIndex = 0;
                            buildSwaps(snapshot(player));
                            g_driverWait = -1;
                            return;
                        }
                        log().line("[sort] repair pass still mismatched");
                    }
                }
                finishInventorySort(player);
            }
            return;
        }
        if (g_swapRepair) {
            // 保守模式：每步读回确认，只用于快速模式校验失败后的修复。
            if (g_driverWait >= 0) {
                const int ca = inventoryCount(player, g_driverA);
                const int cb = inventoryCount(player, g_driverB);
                const std::uintptr_t ia = stackItem(player, g_driverA);
                const std::uintptr_t ib = stackItem(player, g_driverB);
                const bool ok = ca == g_driverExpectA && cb == g_driverExpectB &&
                                ia == g_driverItemA && ib == g_driverItemB;
                if (ok) {
                    g_driverWait = -1;
                } else {
                    if (++g_driverWait > 20) {
                        log().line("[sort] repair move not applied: s%d=%d s%d=%d (expect %d/%d)",
                                   g_driverA, ca, g_driverB, cb, g_driverExpectA, g_driverExpectB);
                        finishInventorySort(player);
                        return;
                    }
                    return;
                }
            }
            if (g_swapIndex >= g_swaps.size()) {
                g_driverSettle = 5;
                g_verifyAfterSettle = true;
                log().line("[sort] repair swaps done=%zu settle 5 ticks t=+%lldms", g_swaps.size(),
                           elapsedMs());
                return;
            }
            const SwapOp op = g_swaps[g_swapIndex];
            const int ca = inventoryCount(player, op.a);
            const int cb = inventoryCount(player, op.b);
            if (ca < 0 || cb < 0) {
                log().line("[sort] repair read failed: s%d=%d s%d=%d", op.a, ca, op.b, cb);
                finishInventorySort(player);
                return;
            }
            int src = op.a, dst = op.b;
            int expectA = 0, expectB = 0;
            std::uintptr_t itemA = 0, itemB = 0;
            if (ca > 0 && cb > 0) {
                const std::uintptr_t ia = stackItem(player, op.a);
                const std::uintptr_t ib = stackItem(player, op.b);
                expectA = cb;
                expectB = ca;
                itemA = ib;
                itemB = ia;
            } else if (ca > 0) {
                expectA = 0;
                expectB = ca;
                itemA = 0;
                itemB = stackItem(player, op.a);
            } else if (cb > 0) {
                src = op.b;
                dst = op.a;
                expectA = cb;
                expectB = 0;
                itemA = stackItem(player, op.b);
                itemB = 0;
            } else {
                ++g_swapIndex;
                return;
            }
            std::string why;
            if (!inventoryDriverSwap(src, dst, why)) {
                log().line("[sort] repair move %d->%d FAIL (%s)", src, dst, why.c_str());
                finishInventorySort(player);
                return;
            }
            g_driverA = op.a;
            g_driverB = op.b;
            g_driverExpectA = expectA;
            g_driverExpectB = expectB;
            g_driverItemA = itemA;
            g_driverItemB = itemB;
            log().line("[sort] repair %d->%d expect %d/%d t=+%lldms", src, dst, expectA, expectB,
                       elapsedMs());
            g_driverWait = 0;
            ++g_swapIndex;
            return;
        }

        // 快速模式：按 buildSwaps 记录的前置状态直接连发，不等本地读回；
        // 发完 settle 后统一校验布局，失败再走保守修复 pass。
        if (g_swapIndex >= g_swaps.size()) {
            g_driverSettle = 5;
            g_verifyAfterSettle = true;
            log().line("[sort] driver swaps issued=%zu settle 5 ticks t=+%lldms", g_swaps.size(),
                       elapsedMs());
            return;
        }
        int issued = 0;
        while (issued < g_swapBatch && g_swapIndex < g_swaps.size()) {
            const SwapOp &op = g_swaps[g_swapIndex];
            int src = -1, dst = -1;
            int expectA = 0, expectB = 0;
            std::uintptr_t itemA = 0, itemB = 0;
            if (op.aCount > 0 && op.bCount > 0) {
                src = op.a;
                dst = op.b;
                expectA = op.bCount;
                expectB = op.aCount;
                itemA = op.bItem;
                itemB = op.aItem;
            } else if (op.aCount > 0) {
                src = op.a;
                dst = op.b;
                expectA = 0;
                expectB = op.aCount;
                itemA = 0;
                itemB = op.aItem;
            } else if (op.bCount > 0) {
                src = op.b;
                dst = op.a;
                expectA = op.bCount;
                expectB = 0;
                itemA = op.bItem;
                itemB = 0;
            } else {
                ++g_swapIndex;
                continue;
            }
            std::string why;
            if (!inventoryDriverSwap(src, dst, why)) {
                log().line("[sort] driver move %d->%d FAIL (%s)", src, dst, why.c_str());
                ++g_fail;
                finishInventorySort(player);
                return;
            }
            g_driverA = op.a;
            g_driverB = op.b;
            g_driverExpectA = expectA;
            g_driverExpectB = expectB;
            g_driverItemA = itemA;
            g_driverItemB = itemB;
            log().line("[sort] driver %d->%d expect %d/%d t=+%lldms (fast %d/%d)", src, dst, expectA,
                       expectB, elapsedMs(), issued + 1, g_swapBatch);
            ++g_swapIndex;
            ++issued;
        }
        return;
    }

    constexpr int kSwapsPerTick = 4;
    for (int n = 0; n < kSwapsPerTick && g_swapIndex < g_swaps.size(); ++n) {
        const SwapOp op = g_swaps[g_swapIndex++];
        std::string why;
        const bool ok = g_chest ? swapSlotsAt(player, g_container, g_items, op.a, op.b, why)
                                : swapInventorySlots(player, op.a, op.b, why);
        if (!ok) {
            ++g_fail;
            log().line("[sort] swap %d<->%d FAIL (%s)", op.a, op.b, why.c_str());
            g_swaps.clear();
            break;
        }
    }
    if (g_swapIndex >= g_swaps.size() || g_fail) {
        finishInventorySort(player);
    }
}

} // namespace invsort::engine
