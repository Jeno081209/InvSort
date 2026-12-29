// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#pragma once

// 进程内自省：模块基址、RTTI 名、按 u64 扫描可读内存。
// 只读；不写游戏内存。

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace invsort::engine {

// 取 libminecraftpe.so 的运行时基址（用任一已解析地址 dladdr 反推）。
std::uintptr_t moduleBase();

// 归一化带 tag 的指针（0xb4xxxxxxxxxxxx → 低位真实地址）。
inline std::uintptr_t untag(std::uintptr_t p) { return p & 0x00FFFFFFFFFFFFFFull; }

// 对象 vptr → typeinfo name（如 "19HudScreenController"）；失败返回空串。
std::string rttiNameOf(const void *object);

// 游戏自己的物品大类：0=block，1=tool，2=weapon，3=armor，4=food，5=other。
// 先看 Item 对象 RTTI 类名；RTTI 是通用 Item（或 26.70 无 RTTI）时，
// 用 stack 的 Block* 判方块，再用物品 ID 的名字兜底
// （Bedrock 不少武器/食物并没有专用 C++ 子类）。
int itemClassRank(const void *item, std::string_view name, std::uintptr_t blockPtr = 0);

// 在可读的匿名映射里扫描等于 needle 的 8 字节；返回命中地址（调用方再校验）。
std::vector<std::uintptr_t> findQwordInHeap(std::uint64_t needle, std::size_t maxHits = 16);

// 扫到第一个“vptr == vtable 且 RTTI 名包含 rttiSubstr”的对象就停；找不到返回 0。
// 用于避免 findQwordInHeap(...,8) 找齐 8 个命中后还要扫完整堆。
std::uintptr_t findObjectByVtable(std::uintptr_t vtable, const char *rttiSubstr);

// 26.70 无 RTTI 类名：按 vptr == vtable 且 *(u64*)(obj + fieldOffset) == fieldValue 定位对象。
std::uintptr_t findObjectByVtableAndField(std::uintptr_t vtable, std::size_t fieldOffset,
                                          std::uint64_t fieldValue);

// 读一个 u64（带可读性检查），失败返回 false。
bool readU64(std::uintptr_t address, std::uint64_t &out);

// ItemStackBase::getName()：带 NBT 变体的显示名/描述 ID（26.66 rva 0x107765C8）。
// 药水等同名不同 NBT 的物品靠它区分；失败返回空串（调用方回退到 Item 名）。
std::string stackDisplayName(const void *stack);

} // namespace invsort::engine
