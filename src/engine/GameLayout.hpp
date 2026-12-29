// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#pragma once

// 按构建区分的引擎布局与地址表。
//
// 旧构建（26.62 / 26.66）与 26.70 的差异：
//   · RTTI 类名被剥离（vtable[-1] 的 typeinfo 名字指针为空），按类名判断的路径全部失效；
//   · Player 字段整体 +0x18：OpenContainerModel 0x578→0x590、Inventory 0x590→0x5A8、
//     PendingTransaction 0x9E0→0x9F8、NetManager 0xA20→0xA38；
//   · 若干函数 / 容器类 vtable 换地址（由 26.70 构造函数写入的 vtable 反证）。
//
// 下面每个 26.70 数字都来自 lib/26.70/libminecraftpe.so 的反汇编：
//   · 基类构造 0xfa458b0 写 vtable 0x13e2d870（ContainerManagerController）
//   · Crafting 控制器构造 0xfa5df88 写 0x13e2d9d8
//   · 箱子控制器构造 0x80835b4 写 0x139cfc60
//   · 箱子模型构造 0x8063164 写 0x139cdce8（ChestContainerManagerModel）
//   · Crafting 模型构造 0xfa7b5c8 写 0x13e2df90
//   · LevelContainerModel 构造 0xfa38890 写 0x13e2c778
//   · move driver 0xfa487b0（函数头与 26.66 的 0x1012d448 逐字节一致）
//   · registry lookup 0x8076544（函数头与 26.66 的 0x9107ed4 逐字节一致）
//   · ItemStackBase::getName 0xffea0b8（函数头与 26.66 的 0x107765c8 逐字节一致）
//   · LocalPlayer vtable 地址点 0x13ba10b8（槽 25 = NormalTick 0xa4d327c）
#include <cstdint>

#include "Sig.hpp"

namespace invsort::engine {

struct GameLayout {
    std::size_t playerOpenContainerModel;
    std::size_t playerInventory;
    std::size_t playerPendingTransaction;
    std::size_t playerNetManager;

    std::uintptr_t moveDriverRva;
    std::uintptr_t chestControllerVtableRva;
    std::uintptr_t chestManagerVtableRva;
    std::uintptr_t chestModelVtableRva;
    std::uintptr_t craftControllerVtableRva;
    std::uintptr_t craftModelVtableRva;
    std::uintptr_t hudControllerVtableRva;
    std::uintptr_t craftCtorRva;
    std::uintptr_t registryLookupRva;
    std::uintptr_t controllerBaseCtorRva;
    std::uintptr_t stackNameRva;
    std::uintptr_t localPlayerVtableRva;
};

// 26.62 / 26.66
inline constexpr GameLayout kLayoutLegacy{
    /*playerOpenContainerModel*/ 0x578,
    /*playerInventory*/ 0x590,
    /*playerPendingTransaction*/ 0x9E0,
    /*playerNetManager*/ 0xA20,
    /*moveDriverRva*/ 0x1012D448,
    /*chestControllerVtableRva*/ 0x137EBA60,
    /*chestManagerVtableRva*/ 0x137E9A90,
    /*chestModelVtableRva*/ 0x13D34E28,
    /*craftControllerVtableRva*/ 0x13D35910,
    /*craftModelVtableRva*/ 0x13D35EC8,
    /*hudControllerVtableRva*/ 0x13D35A48,
    /*craftCtorRva*/ 0x10141E00,
    /*registryLookupRva*/ 0x9107ED4,
    /*controllerBaseCtorRva*/ 0x1012A1A0,
    /*stackNameRva*/ 0x107765C8,
    /*localPlayerVtableRva*/ 0x139F7A10,
};

// 26.70（RTTI 剥离构建）
inline constexpr GameLayout kLayout2670{
    /*playerOpenContainerModel*/ 0x590,
    /*playerInventory*/ 0x5A8,
    /*playerPendingTransaction*/ 0x9F8,
    /*playerNetManager*/ 0xA38,
    /*moveDriverRva*/ 0xFA487B0,
    /*chestControllerVtableRva*/ 0x139CFC60,
    /*chestManagerVtableRva*/ 0x139CDCE8,
    /*chestModelVtableRva*/ 0x13E2C778,
    /*craftControllerVtableRva*/ 0x13E2D9D8,
    /*craftModelVtableRva*/ 0x13E2DF90,
    /*hudControllerVtableRva*/ 0x13E2DB10,
    /*craftCtorRva*/ 0xFA5DF88,
    /*registryLookupRva*/ 0x8076544,
    /*controllerBaseCtorRva*/ 0xFA458B0,
    /*stackNameRva*/ 0xFFEA0B8,
    /*localPlayerVtableRva*/ 0x13BA10B8,
};

inline const GameLayout &layout() {
    return sig::isBuild2670() ? kLayout2670 : kLayoutLegacy;
}

} // namespace invsort::engine
