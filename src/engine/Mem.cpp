// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#include "Mem.hpp"
#include "GameLayout.hpp"

#include <dlfcn.h>
#include <link.h>
#include <pladdr.hpp>

#include <cstdio>
#include <cstring>

namespace invsort::engine {

std::uintptr_t moduleBase() {
    // 用引擎里一根稳定指针反查：LocalPlayer vtable 所在模块。
    // 这里不依赖签名，直接 dlopen 拿 handle 再 dlinfo 太啰嗦；用 dladdr 探测一个已知函数。
    static std::uintptr_t cached = 0;
    if (cached) return cached;
    void *h = dlopen("libminecraftpe.so", RTLD_NOW | RTLD_NOLOAD);
    if (!h) return 0;
    // dlopen 成功后，用 dlsym 拿不到内部地址；改用一个已知导出/桩：退而求其次，
    // 通过 dl_iterate_phdr 找模块基址。
    dlclose(h);
    struct Ctx {
        const char *name;
        std::uintptr_t base;
    } ctx{"libminecraftpe.so", 0};
    dl_iterate_phdr(
        [](struct dl_phdr_info *info, size_t, void *data) -> int {
            auto *c = static_cast<Ctx *>(data);
            if (info->dlpi_name && std::strstr(info->dlpi_name, c->name)) {
                c->base = static_cast<std::uintptr_t>(info->dlpi_addr);
                return 1;
            }
            return 0;
        },
        &ctx);
    cached = ctx.base;
    return cached;
}

std::string rttiNameOf(const void *object) {
    if (!object) return {};
    const auto obj = reinterpret_cast<std::uintptr_t>(object);
    std::uint64_t vptr = 0, ti = 0, namep = 0;
    if (!readU64(obj, vptr)) return {};
    vptr = untag(vptr);
    if (!vptr) return {};
    if (!readU64(vptr - 0x10 + 8, ti)) return {};
    ti = untag(ti);
    if (!ti) return {};
    if (!readU64(ti + 8, namep)) return {};
    namep = untag(namep);
    if (!namep || !pladdr::readable(reinterpret_cast<const void *>(namep), 8)) return {};
    const char *s = reinterpret_cast<const char *>(namep);
    std::string out;
    for (int i = 0; i < 96 && s[i]; ++i) out.push_back(s[i]);
    return out;
}

int itemClassRank(const void *item, std::string_view name, std::uintptr_t blockPtr) {
    std::string cls = rttiNameOf(item);
    if (cls.empty()) {
        // 26.70 无 RTTI：stack 的 +0x18 是 Block*，非 0 即方块物品（26.66 上走 RTTI 分支）。
        if (blockPtr) return 0;
    } else {
        std::size_t i = 0;
        while (i < cls.size() && cls[i] >= '0' && cls[i] <= '9') ++i;
        const std::string base = cls.substr(i);
        int rank = 5;
        const bool startsBlock = base.size() >= 9 && base.compare(0, 5, "Block") == 0 &&
                                 base.compare(base.size() - 4, 4, "Item") == 0;
        if (base.find("BlockItem") != std::string::npos || startsBlock) rank = 0;
        else if (base.find("BowItem") != std::string::npos || base.find("CrossbowItem") != std::string::npos ||
                 base.find("MaceItem") != std::string::npos || base.find("SwordItem") != std::string::npos ||
                 base.find("TridentItem") != std::string::npos || base.find("ShieldItem") != std::string::npos) {
            rank = 2;
        } else if (base.find("ArmorItem") != std::string::npos) {
            rank = 3;
        } else if (base.find("FoodItem") != std::string::npos) {
            rank = 4;
        } else if (base.find("ToolItem") != std::string::npos || base.find("PickaxeItem") != std::string::npos ||
                   base.find("AxeItem") != std::string::npos || base.find("ShovelItem") != std::string::npos ||
                   base.find("HoeItem") != std::string::npos || base.find("ShearsItem") != std::string::npos ||
                   base.find("FishingRodItem") != std::string::npos ||
                   base.find("HatchetItem") != std::string::npos) {
            rank = 1;
        }
        if (rank != 5) return rank;
    }

    std::string n(name);
    for (char &c : n) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    auto ends = [&](const char *suf) {
        const std::size_t len = std::strlen(suf);
        return n.size() >= len && n.compare(n.size() - len, len, suf) == 0;
    };
    auto has = [&](const char *w) { return n.find(w) != std::string::npos; };
    // 武器：剑/矛/弓/弩/三叉戟/锤/盾
    if (ends("_sword") || ends("_spear") || n == "bow" || ends("_bow") || n == "crossbow" ||
        n == "trident" || n == "mace" || n == "shield") {
        return 2;
    }
    // 盔甲：26.70 无 RTTI，按名字兜底（26.66 由 RTTI ArmorItem 命中，不会走到这里）。
    if (ends("_helmet") || ends("_chestplate") || ends("_leggings") || ends("_boots") ||
        ends("_horse_armor") || n == "turtle_helmet" || n == "wolf_armor" || n == "elytra") {
        return 3;
    }
    // 工具：镐→斧→锹→锄；注意 pickaxe 也含 axe，必须先判
    if (ends("_pickaxe") || ends("_axe") || ends("_shovel") || ends("_hoe") || n == "shears" ||
        n == "fishing_rod" || n == "flint_and_steel" || ends("_on_a_stick") || n == "brush" ||
        n == "spyglass" || n == "clock" || n == "compass") {
        return 1;
    }
    // 食物：与自动补货的常见食物表一致
    static const char *kFoods[] = {
        "bread", "apple", "beef", "steak", "porkchop", "chicken", "mutton", "rabbit",
        "cod", "salmon", "tropical_fish", "pufferfish", "potato", "carrot", "beetroot",
        "cookie", "cake", "pie", "stew", "soup", "honey_bottle", "honey",
        "melon_slice", "sweet_berries", "glow_berries", "dried_kelp", "kelp",
        "chorus_fruit", "milk_bucket", "golden_carrot", "golden_apple", "baked_potato",
    };
    for (const char *f : kFoods) {
        if (has(f)) return 4;
    }
    return 5;
}

namespace {
using StackNameFn = std::string (*)(const void *);

StackNameFn stackNameFn() {
    static StackNameFn fn = []() -> StackNameFn {
        const std::uintptr_t base = moduleBase();
        if (!base) return nullptr;
        // 26.66 0x107765C8 / 26.70 0xFFEA0B8；两个构建的函数头逐字节一致。
        const std::uintptr_t addr = base + layout().stackNameRva;
        const unsigned char expect[16] = {0xfd, 0x7b, 0xbe, 0xa9, 0xf4, 0x4f, 0x01, 0xa9,
                                          0xfd, 0x03, 0x00, 0x91, 0x09, 0x04, 0x40, 0xf9};
        if (!pladdr::readable(reinterpret_cast<const void *>(addr), sizeof(expect))) return nullptr;
        if (std::memcmp(reinterpret_cast<const void *>(addr), expect, sizeof(expect)) != 0) return nullptr;
        return reinterpret_cast<StackNameFn>(addr);
    }();
    return fn;
}
} // namespace

std::string stackDisplayName(const void *stack) {
    StackNameFn fn = stackNameFn();
    if (!fn || !stack) return {};
    return fn(stack);
}

bool readU64(std::uintptr_t address, std::uint64_t &out) {
    if (!address || !pladdr::readable(reinterpret_cast<const void *>(address), 8)) return false;
    std::memcpy(&out, reinterpret_cast<const void *>(address), 8);
    return true;
}

std::vector<std::uintptr_t> findQwordInHeap(std::uint64_t needle, std::size_t maxHits) {
    std::vector<std::uintptr_t> hits;
    FILE *f = std::fopen("/proc/self/maps", "r");
    if (!f) return hits;
    char line[512];
    const unsigned char *pat = reinterpret_cast<const unsigned char *>(&needle);
    while (std::fgets(line, sizeof(line), f) && hits.size() < maxHits) {
        unsigned long long start = 0, end = 0;
        char perms[8] = {};
        char name[256] = {};
        if (std::sscanf(line, "%llx-%llx %7s %*s %*s %*s %255[^\n]", &start, &end, perms, name) < 3) {
            continue;
        }
        if (perms[0] != 'r') continue;
        // 只扫匿名可写区（堆/栈），跳过文件映射与只读段，速度与命中率都更好。
        if (perms[1] != 'w') continue;
        if (name[0] != '\0' && name[0] != '[') continue;
        const unsigned char *p = reinterpret_cast<const unsigned char *>(start);
        const std::size_t len = static_cast<std::size_t>(end - start);
        if (len < 8) continue;
        const unsigned char *cur = p;
        const unsigned char *last = p + len - 8;
        while (cur <= last && hits.size() < maxHits) {
            const void *m = ::memmem(cur, static_cast<std::size_t>(last - cur) + 8, pat, 8);
            if (!m) break;
            hits.push_back(reinterpret_cast<std::uintptr_t>(m));
            cur = static_cast<const unsigned char *>(m) + 1;
        }
    }
    std::fclose(f);
    return hits;
}

std::uintptr_t findObjectByVtable(std::uintptr_t vtable, const char *rttiSubstr) {
    if (!vtable || !rttiSubstr) return 0;
    const unsigned char *pat = reinterpret_cast<const unsigned char *>(&vtable);

    auto scan = [&](bool preferredOnly) -> std::uintptr_t {
        FILE *f = std::fopen("/proc/self/maps", "r");
        if (!f) return 0;
        char line[512];
        std::uintptr_t found = 0;
        while (std::fgets(line, sizeof(line), f)) {
            unsigned long long start = 0, end = 0;
            char perms[8] = {};
            char name[256] = {};
            if (std::sscanf(line, "%llx-%llx %7s %*s %*s %*s %255[^\n]", &start, &end, perms, name) < 3) continue;
            if (perms[0] != 'r' || perms[1] != 'w') continue;
            if (name[0] != '\0' && name[0] != '[') continue;
            if (preferredOnly) {
                const bool nativeHeap = std::strstr(name, "libc_malloc") || std::strstr(name, "scudo") ||
                                        std::strstr(name, "[heap]") || std::strstr(name, "anon:.bss");
                if (!nativeHeap) continue;
            }
            const unsigned char *p = reinterpret_cast<const unsigned char *>(start);
            const std::size_t len = static_cast<std::size_t>(end - start);
            if (len < 8) continue;
            const unsigned char *cur = p;
            const unsigned char *last = p + len - 8;
            while (cur <= last) {
                const void *m = ::memmem(cur, static_cast<std::size_t>(last - cur) + 8, pat, 8);
                if (!m) break;
                const auto addr = reinterpret_cast<std::uintptr_t>(m);
                const std::string nm = rttiNameOf(reinterpret_cast<const void *>(addr));
                if (nm.find(rttiSubstr) != std::string::npos) {
                    found = addr;
                    break;
                }
                cur = static_cast<const unsigned char *>(m) + 1;
            }
            if (found) break;
        }
        std::fclose(f);
        return found;
    };

    std::uintptr_t addr = scan(true);
    if (!addr) addr = scan(false);
    return addr;
}

std::uintptr_t findObjectByVtableAndField(std::uintptr_t vtable, std::size_t fieldOffset,
                                          std::uint64_t fieldValue) {
    if (!vtable) return 0;
    const unsigned char *pat = reinterpret_cast<const unsigned char *>(&vtable);

    auto scan = [&](bool preferredOnly) -> std::uintptr_t {
        FILE *f = std::fopen("/proc/self/maps", "r");
        if (!f) return 0;
        char line[512];
        std::uintptr_t found = 0;
        while (std::fgets(line, sizeof(line), f)) {
            unsigned long long start = 0, end = 0;
            char perms[8] = {};
            char name[256] = {};
            if (std::sscanf(line, "%llx-%llx %7s %*s %*s %*s %255[^\n]", &start, &end, perms, name) < 3) continue;
            if (perms[0] != 'r' || perms[1] != 'w') continue;
            if (name[0] != '\0' && name[0] != '[') continue;
            if (preferredOnly) {
                const bool nativeHeap = std::strstr(name, "libc_malloc") || std::strstr(name, "scudo") ||
                                        std::strstr(name, "[heap]") || std::strstr(name, "anon:.bss");
                if (!nativeHeap) continue;
            }
            const unsigned char *p = reinterpret_cast<const unsigned char *>(start);
            const std::size_t len = static_cast<std::size_t>(end - start);
            if (len < 8) continue;
            const unsigned char *cur = p;
            const unsigned char *last = p + len - 8;
            while (cur <= last) {
                const void *m = ::memmem(cur, static_cast<std::size_t>(last - cur) + 8, pat, 8);
                if (!m) break;
                const auto addr = reinterpret_cast<std::uintptr_t>(m);
                std::uint64_t v = 0;
                if (readU64(addr + fieldOffset, v) && untag(v) == untag(fieldValue)) {
                    found = addr;
                    break;
                }
                cur = static_cast<const unsigned char *>(m) + 1;
            }
            if (found) break;
        }
        std::fclose(f);
        return found;
    };

    std::uintptr_t addr = scan(true);
    if (!addr) addr = scan(false);
    return addr;
}

} // namespace invsort::engine
