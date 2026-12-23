// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#pragma once

// 整理器：快照 → 分类排序方案 → （下一阶段）写回。
// 当前阶段只做只读预览，不写游戏状态。

#include <cstdint>
#include <string>

#include "../model/Rules.hpp"

namespace invsort::engine {

bool initSorter(const std::string &configDir);   // 优先 config/rules.json，缺失回落 rules.default.json
bool sorterReady();

// 执行器：纯交换排序（不合并/拆分，保持每个栈的 net id 不变）。
bool beginSort(void *player, std::string &why);
void sortTick(void *player);
bool sortBusy();
void resetSorterForPlayer();   // 切换世界/玩家时清掉未完成的整理计划

// 给箱子整理复用同一套物品名/堆叠上限/规则表，避免两份实现。
std::string itemNameOf(void *item);
int maxStackOfItem(void *item);
const invsort::Rules &rules();

// 运行时配置
void setMergeEnabled(bool on);
bool mergeEnabled();
void setIdSortEnabled(bool on);      // true = 按物品 ID 字典序，优先级最高
bool idSortEnabled();
void setRulesSortEnabled(bool on);   // true = 按 config/rules.json 的类别顺序；ID 开时被覆盖
bool rulesSortEnabled();
void setDebugDump(bool on);          // 详细 before/after dump，默认关
bool debugDumpEnabled();
void setInventoryDriverWrite(bool on);   // true = 背包用原生 move driver（服务器防回滚）
bool inventoryDriverWriteEnabled();
void setSwapBatch(int n);            // 交换阶段每 tick 最多推进几步（1..4）
int swapBatch();
const char *sortModeName();          // "id" / "rules" / "default"

} // namespace invsort::engine
