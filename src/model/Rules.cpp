// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#include "Rules.hpp"

#include <fstream>
#include <sstream>

#define JSON_NOEXCEPTION 1
#include "core/json.hpp"

namespace invsort {

std::string_view Rules::normalize(std::string_view id) {
    constexpr std::string_view kPrefix = "minecraft:";
    if (id.size() > kPrefix.size() && id.substr(0, kPrefix.size()) == kPrefix) {
        id.remove_prefix(kPrefix.size());
    }
    return id;
}

bool globMatch(std::string_view pattern, std::string_view text) {
    // 迭代式回溯，避免递归爆栈：遇到 '*' 记住回退点。
    std::size_t p = 0, t = 0;
    std::size_t star = std::string_view::npos, starT = 0;
    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            starT = t;
        } else if (star != std::string_view::npos) {
            p = star + 1;
            t = ++starT;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

bool Rules::loadFromJson(const std::string &text, std::string &error) {
    using json = nlohmann::json;
    m_categories.clear();
    json doc = json::parse(text, nullptr, false);   // 不抛异常版本
    if (doc.is_discarded()) {
        error = "json parse failed";
        return false;
    }
    if (!doc.contains("categories") || !doc["categories"].is_array()) {
        error = "missing categories[]";
        return false;
    }
    for (const auto &entry : doc["categories"]) {
        if (!entry.is_object()) continue;
        Category cat;
        if (entry.contains("label") && entry["label"].is_string()) cat.label = entry["label"].get<std::string>();
        if (entry.contains("hoist") && entry["hoist"].is_boolean()) cat.hoist = entry["hoist"].get<bool>();
        if (entry.contains("patterns") && entry["patterns"].is_array()) {
            for (const auto &p : entry["patterns"]) {
                if (p.is_string()) cat.patterns.push_back(p.get<std::string>());
            }
        }
        if (cat.patterns.empty()) continue;
        m_categories.push_back(std::move(cat));
    }
    if (m_categories.empty()) {
        error = "no category with patterns";
        return false;
    }
    return true;
}

bool Rules::loadFromFile(const std::string &path, std::string &error) {
    std::ifstream in(path);
    if (!in) {
        error = "cannot open " + path;
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return loadFromJson(ss.str(), error);
}

namespace {

std::string lowerCopy(std::string_view s) {
    std::string out(s);
    for (char &c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

// 按 '_' 分词比较，避免 "redstone" 命中 "stone"、"golden_apple" 命中 "gold" 之外的误伤。
bool hasToken(const std::string &s, std::string_view token) {
    std::size_t start = 0;
    while (start <= s.size()) {
        std::size_t end = s.find('_', start);
        if (end == std::string::npos) end = s.size();
        if (s.compare(start, end - start, token.data(), token.size()) == 0 &&
            end - start == token.size()) {
            return true;
        }
        if (end == s.size()) break;
        start = end + 1;
    }
    return false;
}

bool endsWith(const std::string &s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix.data(),
                                                  suffix.size()) == 0;
}

} // namespace

int materialRank(std::string_view itemId) {
    const std::string s = lowerCopy(Rules::normalize(itemId));
    if (hasToken(s, "netherite")) return 7;
    if (hasToken(s, "diamond")) return 6;
    if (hasToken(s, "gold") || hasToken(s, "golden")) return 5;
    if (hasToken(s, "iron")) return 4;
    if (hasToken(s, "chainmail")) return 3;
    if (hasToken(s, "leather")) return 2;
    if (hasToken(s, "copper") || hasToken(s, "stone") || hasToken(s, "cobblestone") ||
        hasToken(s, "deepslate")) {
        return 1;
    }
    return 0;
}

int armorSlotRank(std::string_view itemId) {
    const std::string s = lowerCopy(Rules::normalize(itemId));
    if (endsWith(s, "_helmet") || s == "turtle_helmet") return 0;
    if (endsWith(s, "_chestplate")) return 1;
    if (endsWith(s, "_leggings")) return 2;
    if (endsWith(s, "_boots")) return 3;
    if (endsWith(s, "_horse_armor") || s == "wolf_armor") return 4;
    return -1;
}

int Rules::classify(std::string_view itemId) const {
    const std::string_view id = normalize(itemId);
    for (std::size_t i = 0; i < m_categories.size(); ++i) {
        for (const auto &pattern : m_categories[i].patterns) {
            if (globMatch(normalize(pattern), id)) return static_cast<int>(i);
        }
    }
    return -1;
}

} // namespace invsort
