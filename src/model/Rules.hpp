// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#pragma once

// v10 规则：按物品标识（identifier）做 glob 分类。
// 与 v9 的区别：不再依赖本地化显示名/短名，规则只吃 id。
// 规则文件格式沿用 v9 的 config/rules.default.json（categories[].label/patterns/hoist）。

#include <string>
#include <string_view>
#include <vector>

namespace invsort {

struct Category {
    std::string label;
    std::vector<std::string> patterns;
    bool hoist{false};
};

class Rules {
public:
    // 解析失败返回 false，error 里给出原因；成功时 categories 至少 1 个。
    bool loadFromJson(const std::string &text, std::string &error);
    bool loadFromFile(const std::string &path, std::string &error);

    // 返回类别下标；未命中返回 -1。
    int classify(std::string_view itemId) const;
    int categoryCount() const { return static_cast<int>(m_categories.size()); }
    const Category &category(int index) const { return m_categories[static_cast<std::size_t>(index)]; }

    // 去掉 "minecraft:" 前缀（比较时两边都去）。
    static std::string_view normalize(std::string_view id);

private:
    std::vector<Category> m_categories;
};

// 只支持 * 与 ?，大小写敏感；与 v9 的 globMatch 语义一致。
bool globMatch(std::string_view pattern, std::string_view text);

// 材质等级（高→低）：下界合金 7 / 钻石 6 / 金 5 / 铁 4 / 锁链 3 / 皮革 2 /
// 石 1 / 木 0；未知 0。按 '_' 分词匹配，避免 redstone 被当成 stone。
int materialRank(std::string_view itemId);

// 盔甲部位：头盔 0 / 胸甲 1 / 护腿 2 / 靴子 3 / 马铠·狼铠 4；非盔甲 -1。
int armorSlotRank(std::string_view itemId);

} // namespace invsort
