// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#pragma once

// v10 数据模型：槽位/快照/物品栈上限。
// 只放纯数据与纯函数，不依赖游戏，便于 host 侧测试。

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace invsort {

struct Slot {
    std::string id;   // 物品标识（引擎侧来自 Item 的 identifier，测试里用字符串）
    int count{0};
    int max{64};      // 该物品的堆叠上限（引擎侧从 Item 数据读取）

    bool empty() const { return count <= 0 || id.empty(); }
};

struct Snapshot {
    std::vector<Slot> slots;
    std::map<std::string, int> maxStack;   // id → 上限，缺省 64

    int maxOf(const std::string &id) const {
        const auto it = maxStack.find(id);
        return it == maxStack.end() ? 64 : it->second;
    }

    std::map<std::string, long long> totals() const {
        std::map<std::string, long long> out;
        for (const auto &s : slots) {
            if (!s.empty()) out[s.id] += s.count;
        }
        return out;
    }
};

inline long long totalItems(const Snapshot &s) {
    long long n = 0;
    for (const auto &slot : s.slots) n += slot.count;
    return n;
}

} // namespace invsort
