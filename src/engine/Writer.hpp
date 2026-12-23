// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#pragma once

// 事务写路径（复用自动补货已验证的机制）：
//   Container::setItem（vtable 槽 13）+ legacy 事务（BeginLegacyRequest / UpdateTransactions）。
// 只做整栈换位；不自造 InventoryAction。

#include <cstdint>
#include <string>

namespace invsort::engine {

bool initWriter(const char *library);          // 解析事务签名
bool writerReady();

// 把玩家背包 container 的 a、b 两格整栈互换；失败时 why 给出原因。
bool swapInventorySlots(void *player, int a, int b, std::string &why);

// 读当前背包格数量（0..35），失败返回 -1。
int inventoryCount(void *player, int slot);

// 读整栈到 out（0x98 字节，调用方保证足够）；失败返回 false。
bool readStack(void *player, int slot, void *out);

// 把 out 构造成空栈：copyItemStack 之后清 item/count/valid。
bool makeEmptyStack(const void *src, void *out);

// 写入一格（legacy 事务 + setItem）；stack 为 0x98 字节 ItemStack。
bool setSlot(void *player, int slot, const void *stack, std::string &why);

// 释放一份 copyItemStack 出来的栈。
void releaseStack(void *stack);

// 通用容器写：items 为物品数组首址，container 为带 setItem 的容器对象。
bool readStackAt(std::uintptr_t items, int slot, void *out);
bool setSlotAt(void *player, void *container, int slot, const void *stack, std::string &why);
void *inventoryContainerPtr(void *player);
bool swapSlotsAt(void *player, void *container, std::uintptr_t items, int a, int b, std::string &why);

} // namespace invsort::engine
