// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#pragma once

#include <string>
#include <string_view>

namespace invsort::i18n {

enum class Language : int {
    Chinese = 0,
    English = 1,
};

// 跟随启动器/系统语言：启动时用 JNI 读一次 java/util/Locale，zh* -> 中文，其它 -> 英文。
// 菜单文本在注册时一次性下发，运行期不热更新；Toast 用当前值。
void detect(void *javaVm);

Language current();
inline bool chinese() { return current() == Language::Chinese; }

inline std::string_view tr(std::string_view zh, std::string_view en) {
    return chinese() ? zh : en;
}

inline std::string trs(std::string_view zh, std::string_view en) {
    return std::string(tr(zh, en));
}

} // namespace invsort::i18n
