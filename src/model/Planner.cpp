// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#include "Planner.hpp"

#include <algorithm>
#include <map>
#include <tuple>

namespace invsort {

namespace {

struct StackKey {
    std::string id;
    int count;

    bool operator<(const StackKey &o) const {
        return std::tie(id, count) < std::tie(o.id, o.count);
    }
    bool operator==(const StackKey &o) const { return id == o.id && count == o.count; }
};

std::vector<Slot> buildTarget(const Snapshot &snap, const Rules &rules, int slotCount) {
    auto totals = snap.totals();
    std::vector<std::pair<int, std::string>> order;   // (categoryRank, id)
    order.reserve(totals.size());
    for (const auto &kv : totals) {
        int cat = rules.classify(kv.first);
        if (cat < 0) cat = rules.categoryCount();      // 未归类排到最后
        order.emplace_back(cat, kv.first);
    }
    std::sort(order.begin(), order.end(), [](const auto &a, const auto &b) {
        if (a.first != b.first) return a.first < b.first;
        return a.second < b.second;
    });

    std::vector<Slot> target;
    target.reserve(static_cast<std::size_t>(slotCount));
    for (const auto &entry : order) {
        const std::string &id = entry.second;
        long long left = totals[id];
        const int cap = snap.maxOf(id);
        const int safeCap = cap > 0 ? cap : 64;
        while (left > 0) {
            Slot s;
            s.id = id;
            s.max = safeCap;
            s.count = static_cast<int>(std::min<long long>(left, safeCap));
            left -= s.count;
            target.push_back(std::move(s));
        }
    }
    target.resize(static_cast<std::size_t>(slotCount));
    return target;
}

bool sameStack(const Slot &a, const Slot &b) {
    if (a.empty() && b.empty()) return true;
    if (a.empty() != b.empty()) return false;
    return a.id == b.id && a.count == b.count;
}

// 目标布局与当前布局的"整栈多重集"是否一致（一致才能只靠 Swap 完成）。
bool sameStackMultiset(const std::vector<Slot> &cur, const std::vector<Slot> &target) {
    std::vector<StackKey> a, b;
    for (const auto &s : cur) if (!s.empty()) a.push_back({s.id, s.count});
    for (const auto &s : target) if (!s.empty()) b.push_back({s.id, s.count});
    std::sort(a.begin(), a.end());
    std::sort(b.begin(), b.end());
    return a == b;
}

} // namespace

void applySwap(std::vector<Slot> &slots, int a, int b) {
    if (a < 0 || b < 0 || a == b || a >= static_cast<int>(slots.size()) ||
        b >= static_cast<int>(slots.size())) {
        return;
    }
    std::swap(slots[static_cast<std::size_t>(a)], slots[static_cast<std::size_t>(b)]);
}

Plan buildPlan(const Snapshot &snap, const Rules &rules, int slotCount) {
    Plan plan;
    if (slotCount <= 0) {
        plan.reason = "invalid slot count";
        return plan;
    }
    std::vector<Slot> cur = snap.slots;
    cur.resize(static_cast<std::size_t>(slotCount));
    plan.target = buildTarget(snap, rules, slotCount);

    if (!sameStackMultiset(cur, plan.target)) {
        plan.reason = "needs reflow (merge/split required; MoveOne stage not implemented yet)";
        return plan;
    }

    // 目标格 i 需要的内容 → 找一个还没用过的、内容相同的源格。
    std::vector<int> sourceOf(static_cast<std::size_t>(slotCount), -1);
    std::vector<bool> used(static_cast<std::size_t>(slotCount), false);
    for (int i = 0; i < slotCount; ++i) {
        for (int j = 0; j < slotCount; ++j) {
            if (used[static_cast<std::size_t>(j)]) continue;
            if (sameStack(cur[static_cast<std::size_t>(j)], plan.target[static_cast<std::size_t>(i)])) {
                sourceOf[static_cast<std::size_t>(i)] = j;
                used[static_cast<std::size_t>(j)] = true;
                break;
            }
        }
    }

    // 把"目标格 i 需要 sourceOf[i] 号源格的物品"这个排列，用两两交换实现。
    // map[p] = 当前 p 格里放着的原始源格号；逐格把需要的那件换过来。
    std::vector<int> map(static_cast<std::size_t>(slotCount));
    for (int i = 0; i < slotCount; ++i) map[static_cast<std::size_t>(i)] = i;
    for (int i = 0; i < slotCount; ++i) {
        const int want = sourceOf[static_cast<std::size_t>(i)];
        if (map[static_cast<std::size_t>(i)] == want) continue;
        int p = i + 1;
        for (; p < slotCount; ++p) {
            if (map[static_cast<std::size_t>(p)] == want) break;
        }
        if (p >= slotCount) {
            plan.reason = "internal: permutation not decomposable";
            plan.ops.clear();
            return plan;
        }
        plan.ops.push_back(Op{OpKind::Swap, i, p});
        std::swap(map[static_cast<std::size_t>(i)], map[static_cast<std::size_t>(p)]);
    }

    plan.ok = true;
    return plan;
}

} // namespace invsort
