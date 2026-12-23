// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#pragma once

// 游戏 tick 钩子 + LocalPlayer 跟踪 + 整理请求队列。
// 所有写操作都从 tickDetour 进入，保证在游戏线程执行。

namespace invsort::engine {

void installPlayerHook();     // 钩 NormalTick，捕获 LocalPlayer
void *currentPlayer();
void requestSort();

} // namespace invsort::engine
