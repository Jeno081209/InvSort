// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#pragma once

// v10 规划器（纯逻辑，host 可测）。
//
// 目标布局 = 类别顺序 → 同类按 id → 每个 id 先满堆、余量最后一堆 → 空格排到末尾。
// 本阶段只生成"整栈交换"序列（满容器也能整理）；需要合并/拆分的布局会返回
// needsReflow，由下一阶段（MoveOne 原语 + 空格缓冲）处理。
//
// 约定：Swap(a,b) 表示把两格内容整栈对调，执行器负责用引擎的"拿起/放下"实现。

#include <string>
#include <vector>

#include "Item.hpp"
#include "Rules.hpp"

namespace invsort {

enum class OpKind {
    Swap,    // 交换 a、b 两格整栈
    MoveOne  // 从 a 移动 1 件到 b（保留给下一阶段）
};

struct Op {
    OpKind kind{OpKind::Swap};
    int a{-1};
    int b{-1};
};

struct Plan {
    bool ok{false};
    std::string reason;          // ok=false 时说明原因
    std::vector<Slot> target;    // 目标布局（长度 = slotCount）
    std::vector<Op> ops;
};

// slotCount 必须是 27/54/36 等容器格数；越界的槽会被忽略。
Plan buildPlan(const Snapshot &snap, const Rules &rules, int slotCount);

// 测试/执行器共用的交换辅助。
void applySwap(std::vector<Slot> &slots, int a, int b);

} // namespace invsort
