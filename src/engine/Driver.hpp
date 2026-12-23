// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#pragma once

#include <string>

// 背包写入驱动（实验）：复用箱子整理的原生 move driver，
// 由引擎产生正常事务，避免 legacy 事务被服务器拒绝后回滚。
namespace invsort::engine {

bool inventoryDriverResolve(void *player, std::string &why);
bool inventoryDriverSwap(int a, int b, std::string &why);
bool inventoryDriverMerge(int src, int dst, std::string &why);

} // namespace invsort::engine
