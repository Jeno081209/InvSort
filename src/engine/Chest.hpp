// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#pragma once

// 箱子整理：不改 Container::setItem，也不碰玩家背包。
// 自造两个 0x200 视图（libc++ 短串 container_items + +0x18 槽键），
// 直调引擎移动驱动 0x1012D448。合并/排序都只动箱子槽位；
// 满箱走 driver 的交换语义，不碰空格依赖。

#include <string>

namespace invsort::engine {

bool initChest();
bool installMoveDriver();
bool installControllerCtorHook();
// 记录背包界面控制器（构造钩子，只观察）；扫堆是回退。
bool installCraftControllerHook();

void requestChestSort();
void chestTick(void *player);    // 每 tick 调用；空闲时立即返回
bool chestBusy();
void resetChestForPlayer();   // 切换世界/玩家时中断箱子计划并清缓存
int openContainerKind();   // 0=未开容器 1=箱子 2=其它容器
bool containerScreenOpen();  // 当前有容器界面（任意）打开
bool inventoryScreenOpen();  // 当前打开的是背包界面（Crafting 模型）
bool inventorySortAvailable();  // 背包或箱子界面（两者都能整理背包 9-35）

} // namespace invsort::engine
