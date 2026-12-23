// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

// host 侧纯逻辑测试：规则分类 + 目标布局 + 满容器交换规划。
// 不依赖游戏/Android，直接 clang++ 编译运行。

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "model/Planner.hpp"
#include "model/Rules.hpp"

using namespace invsort;

namespace {

int g_failed = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failed;                                                      \
        }                                                                    \
    } while (0)

Snapshot makeFull27() {
    // 27 个不同的方块，故意打乱顺序。
    static const char *kIds[] = {
        "diamond_block", "gold_block", "iron_block", "coal_block", "emerald_block",
        "redstone_block", "lapis_block", "copper_block", "netherite_block", "quartz_block",
        "stone", "cobblestone", "granite", "diorite", "andesite",
        "deepslate", "tuff", "basalt", "netherrack", "soul_soil",
        "sandstone", "dirt", "grass_block", "gravel", "clay",
        "obsidian", "glass",
    };
    Snapshot s;
    std::vector<std::string> ids(std::begin(kIds), std::end(kIds));
    std::sort(ids.begin(), ids.end());
    // 简单可复现的打乱：固定步长置换
    std::vector<std::string> shuffled;
    for (int i = 0; i < 27; ++i) shuffled.push_back(ids[(i * 11 + 5) % 27]);
    s.slots.resize(27);
    for (int i = 0; i < 27; ++i) {
        s.slots[static_cast<std::size_t>(i)].id = shuffled[static_cast<std::size_t>(i)];
        s.slots[static_cast<std::size_t>(i)].count = 64;
    }
    return s;
}

void runPlanAndVerify(const Snapshot &snap, int slotCount) {
    Rules rules;
    std::string err;
    CHECK(rules.loadFromFile(INVSORT_RULES, err));
    if (!err.empty()) std::printf("rules error: %s\n", err.c_str());

    Plan plan = buildPlan(snap, rules, slotCount);
    CHECK(plan.ok);
    if (!plan.ok) {
        std::printf("  reason: %s\n", plan.reason.c_str());
        return;
    }
    std::vector<Slot> cur = snap.slots;
    cur.resize(static_cast<std::size_t>(slotCount));
    const auto before = snap.totals();
    for (const auto &op : plan.ops) {
        CHECK(op.kind == OpKind::Swap);
        applySwap(cur, op.a, op.b);
    }
    // 终态 == 目标
    for (int i = 0; i < slotCount; ++i) {
        CHECK(cur[static_cast<std::size_t>(i)].id == plan.target[static_cast<std::size_t>(i)].id);
        CHECK(cur[static_cast<std::size_t>(i)].count == plan.target[static_cast<std::size_t>(i)].count);
    }
    // 总量守恒
    Snapshot after;
    after.slots = cur;
    CHECK(after.totals() == before);
}

void testRules() {
    Rules rules;
    std::string err;
    CHECK(rules.loadFromFile(INVSORT_RULES, err));
    CHECK(rules.categoryCount() == 40);
    CHECK(rules.classify("diamond_block") >= 0);
    CHECK(rules.classify("minecraft:dirt") == rules.classify("dirt"));
    CHECK(globMatch("dirt*", "dirt"));
    CHECK(globMatch("dirt*", "dirt_path"));
    CHECK(!globMatch("dirt*", "grass_block"));
    CHECK(globMatch("*_ingot", "iron_ingot"));
    CHECK(globMatch("a?c", "abc"));
    CHECK(!globMatch("a?c", "abbc"));
}

void testFull27Swap() {
    Snapshot snap = makeFull27();
    runPlanAndVerify(snap, 27);
}

void testChest54WithEmpties() {
    Snapshot snap;
    for (int i = 0; i < 54; ++i) {
        Slot s;
        if (i % 3 == 0) {
            s.id = "stone";
            s.count = 64;
        } else if (i % 3 == 1) {
            s.id = "dirt";
            s.count = 64;
        }
        snap.slots.push_back(s);
    }
    runPlanAndVerify(snap, 54);
}

void testNeedsReflowRejected() {
    Rules rules;
    std::string err;
    CHECK(rules.loadFromFile(INVSORT_RULES, err));
    Snapshot snap;
    Slot a; a.id = "dirt"; a.count = 32;
    Slot b; b.id = "dirt"; b.count = 32;
    snap.slots = {a, b};
    Plan plan = buildPlan(snap, rules, 27);
    CHECK(!plan.ok);
    CHECK(plan.reason.find("reflow") != std::string::npos);
}

} // namespace

extern "C" __attribute__((visibility("default"))) int run_planner_tests() {
    g_failed = 0;
    testRules();
    testFull27Swap();
    testChest54WithEmpties();
    testNeedsReflowRejected();
    if (g_failed == 0) {
        std::printf("planner tests: OK\n");
        return 0;
    }
    std::printf("planner tests: %d failure(s)\n", g_failed);
    return 1;
}
