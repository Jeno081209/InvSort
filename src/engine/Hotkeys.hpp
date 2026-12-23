// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#pragma once

#include <functional>

// 原生按键回调（不经过启动器 Keybind），照战斗辅助：
//   - 每个功能独立开关 + 录制键码
//   - 按下沿触发，长按不重复
//   - 录制/触发走 Android Toast 提示
namespace invsort::engine {

void installHotkeys(void *javaVm, int keyInventory, int keyChest);
void setHotkeys(int keyInventory, int keyChest);
void setHotkeyGates(bool inventoryOn, bool chestOn);
void setHotkeyRecordCallback(std::function<void(int action, int code)> cb);
void startHotkeyRecording(int action);   // 1=背包 2=箱子
void showHotkeyToast(const char *msg);
void setHotkeysEnabled(bool on);

} // namespace invsort::engine
