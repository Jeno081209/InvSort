// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

// InvSort v10 —— preloader 生命周期入口（唯一导出符号 PLGetModRegistration）。
//
// v10 与 v9 的区别：不再需要"拖动标定"，直接读/写容器；
// 写路径 = Container::setItem + legacy 事务（每次事务按 guard vtable 槽 6 关闭）。

#include <pl/Mod.hpp>
#include <pl/ModMenu.hpp>
#include <plcfg.hpp>

#include "core/Log.hpp"
#include "engine/Chest.hpp"
#include "engine/Hotkeys.hpp"
#include "engine/Probe.hpp"
#include "engine/Sorter.hpp"
#include "engine/Writer.hpp"
#include "model/Rules.hpp"
#include "i18n/Language.hpp"

namespace {

class InvSortMod {
public:
    static InvSortMod &instance() {
        static InvSortMod mod;
        return mod;
    }

    bool load(pl::mod::ModContext &c) {
        mRoot = c.modRootPath().string();
        invsort::i18n::detect(c.javaVm());
        invsort::log().open(mRoot + "/invsort.log");
        invsort::log().line("[i18n] language=%s", invsort::i18n::chinese() ? "zh" : "en");
        invsort::log().line("[load] InvSort v10 (%s)", c.info().version.c_str());

        m_cfg.open(mRoot + "/invsort.cfg");
        m_merge = m_cfg.on("merge2", false);   // 合并会破坏拆分请求，默认关闭
        m_idsort = m_cfg.on("idsort", false);
        m_rulesort = m_cfg.on("rulesort", false);
        m_debug = m_cfg.on("debug", false);
        m_driverwrite = m_cfg.on("driverwrite", false);
        m_swapBatch = std::clamp(std::atoi(m_cfg.get("swapbatch", "1").c_str()), 1, 4);
        m_keyInv = std::clamp(std::atoi(m_cfg.get("keyInvCode", "25").c_str()), 0, 319);
        m_keyChest = std::clamp(std::atoi(m_cfg.get("keyChestCode", "24").c_str()), 0, 319);
        m_invHotkey = m_cfg.on("invHotkeyEnabled", true);
        m_chestHotkey = m_cfg.on("chestHotkeyEnabled", true);
        invsort::log().line(
            "[cfg] merge=%d idsort=%d rulesort=%d debug=%d driverwrite=%d swapbatch=%d",
            m_merge ? 1 : 0, m_idsort ? 1 : 0, m_rulesort ? 1 : 0, m_debug ? 1 : 0,
            m_driverwrite ? 1 : 0, m_swapBatch);
        invsort::log().line("[cfg] hotkeys inv=%d(%d) chest=%d(%d)", m_keyInv, m_invHotkey ? 1 : 0,
                            m_keyChest, m_chestHotkey ? 1 : 0);
        if (m_idsort && m_rulesort) invsort::log().line("[cfg] both id/rules on; ID wins");
        logState("load");

        std::string err;
        if (!m_rules.loadFromFile(mRoot + "/config/rules.json", err) &&
            !m_rules.loadFromFile(mRoot + "/config/rules.default.json", err)) {
            invsort::log().line("[rules] load failed: %s", err.c_str());
        } else {
            invsort::log().line("[rules] categories=%d", m_rules.categoryCount());
        }
        registerMenu(c.id());
        return true;
    }

    bool enable(pl::mod::ModContext &c) {
        m_enabled = true;
        invsort::engine::initWriter("libminecraftpe.so");
        invsort::engine::installPlayerHook();
        invsort::engine::initSorter(mRoot + "/config");
        invsort::engine::initChest();
        invsort::engine::installMoveDriver();
        invsort::engine::installControllerCtorHook();
        invsort::engine::installCraftControllerHook();
        invsort::engine::setMergeEnabled(m_merge);
        invsort::engine::setIdSortEnabled(m_idsort);
        invsort::engine::setRulesSortEnabled(m_rulesort);
        invsort::engine::setDebugDump(m_debug);
        invsort::engine::setInventoryDriverWrite(m_driverwrite);
        invsort::engine::setSwapBatch(m_swapBatch);
        invsort::engine::installHotkeys(c.javaVm(), m_keyInv, m_keyChest);
        invsort::engine::setHotkeyGates(m_invHotkey, m_chestHotkey);
        invsort::engine::setHotkeyRecordCallback([this](int action, int code) {
            if (action == 1) {
                m_keyInv = code;
                m_cfg.set("keyInvCode", std::to_string(code));
            } else {
                m_keyChest = code;
                m_cfg.set("keyChestCode", std::to_string(code));
            }
            logState("key-recorded");
        });
        logState("enable");
        invsort::log().line("[enable] ready");
        return true;
    }

    bool disable(pl::mod::ModContext &) {
        m_enabled = false;
        invsort::engine::setHotkeysEnabled(false);
        invsort::log().line("[disable]");
        return true;
    }

    bool unload(pl::mod::ModContext &) {
        m_enabled = false;
        invsort::engine::setHotkeysEnabled(false);
        invsort::log().line("[unload]");
        return true;
    }

private:
    void logState(const char *where) {
        const char *mode = m_idsort ? "id" : (m_rulesort ? "rules" : "default");
        invsort::log().line("[state] %s merge=%d idsort=%d rulesort=%d mode=%s", where,
                            m_merge ? 1 : 0, m_idsort ? 1 : 0, m_rulesort ? 1 : 0, mode);
    }

    void registerMenu(const std::string &modId) {
        using namespace pl::modmenu;
        using invsort::i18n::trs;
        ModuleBuilder builder("InvSort", trs("背包整理 v10", "InvSort v10"));
        builder.modId(modId)
            .description(trs("一键整理主背包+箱子：同类合并 + 游戏大类/自定义规则/ID 排序（免标定）",
                             "One-tap inventory/chest sorting: stack merge + game class / custom rules / ID (no calibration)"))
            .defaultEnabled(true)
            .hideInHudEditor(true)
            .config("enabled", trs("启用", "Enabled"), ConfigType::Toggle, "true")
            .config("merge", trs("合并同类(实验，可能影响均分)", "Merge stacks (experimental; may affect splits)"),
                    ConfigType::Toggle, m_merge ? "true" : "false")
            .config("idsort", trs("按ID排序(关闭=规则/材质/盔甲)", "Sort by ID (off = rules/material/armor)"),
                    ConfigType::Toggle, m_idsort ? "true" : "false")
            .config("rulesort", trs("按自定义规则排序(需 config/rules.json)",
                                    "Sort by custom rules (needs config/rules.json)"),
                    ConfigType::Toggle, m_rulesort ? "true" : "false")
            .config("debug", trs("调试日志(before/after dump)", "Debug log (before/after dump)"),
                    ConfigType::Toggle, m_debug ? "true" : "false")
            .config("driverwrite", trs("服务器合并(免拖动)", "Server merge (no drag)"),
                    ConfigType::Toggle, m_driverwrite ? "true" : "false")
            .config("swapbatch", trs("整理步进(每tick步数: 1稳 4快，背包/箱子共用)", "Sort steps per tick (1 safe, 4 fast; both)"),
                    ConfigType::SliderInt, std::to_string(m_swapBatch), "1", "4")
            .config("invHotkeyEnabled", trs("背包整理快捷键控制", "Inventory hotkey control"),
                    ConfigType::Toggle, m_invHotkey ? "true" : "false")
            .config("recordInvKey", trs("录制背包整理快捷键(点此,再关菜单按键)",
                                       "Record inventory hotkey (tap, then close menu and press key)"),
                    ConfigType::Button, "", {}, {}, "invHotkeyEnabled")
            .config("chestHotkeyEnabled", trs("箱子整理快捷键控制", "Chest hotkey control"),
                    ConfigType::Toggle, m_chestHotkey ? "true" : "false")
            .config("recordChestKey", trs("录制箱子整理快捷键(点此,再关菜单按键)",
                                         "Record chest hotkey (tap, then close menu and press key)"),
                    ConfigType::Button, "", {}, {}, "chestHotkeyEnabled")
            .config("sort", trs("整理背包", "Sort inventory"), ConfigType::Button, "")
            .config("chestsort", trs("整理箱子(合并+排序)", "Sort chest (merge + sort)"), ConfigType::Button, "")
            .onToggle([](std::string_view, bool) {})
            .onConfigChanged([this](std::string_view, std::string_view key, std::string_view value) {
                const std::string k(key);
                const bool on = (value == "true" || value == "1");
                invsort::log().line("[menu] %s=%s", k.c_str(), std::string(value).c_str());
                if (k == "merge") {
                    m_merge = on;
                    m_cfg.set("merge2", on ? "1" : "0");
                    invsort::engine::setMergeEnabled(on);
                } else if (k == "idsort") {
                    m_idsort = on;
                    m_cfg.set("idsort", on ? "1" : "0");
                    invsort::engine::setIdSortEnabled(on);
                    logState("idsort-toggle");
                } else if (k == "rulesort") {
                    m_rulesort = on;
                    m_cfg.set("rulesort", on ? "1" : "0");
                    invsort::engine::setRulesSortEnabled(on);
                } else if (k == "debug") {
                    m_debug = on;
                    m_cfg.set("debug", on ? "1" : "0");
                    invsort::engine::setDebugDump(on);
                } else if (k == "swapbatch") {
                    const int v = std::clamp(std::atoi(std::string(value).c_str()), 1, 4);
                    if (v != m_swapBatch) {
                        m_swapBatch = v;
                        m_cfg.set("swapbatch", std::to_string(v));
                        invsort::engine::setSwapBatch(v);
                        invsort::log().line("[write] swap batch=%d", v);
                    }
                } else if (k == "driverwrite") {
                    m_driverwrite = on;
                    m_cfg.set("driverwrite", on ? "1" : "0");
                    invsort::engine::setInventoryDriverWrite(on);
                    invsort::log().line("[write] inventory driver=%d", on ? 1 : 0);
                } else if (k == "invHotkeyEnabled") {
                    m_invHotkey = on;
                    m_cfg.set("invHotkeyEnabled", on ? "1" : "0");
                    invsort::engine::setHotkeyGates(m_invHotkey, m_chestHotkey);
                    invsort::log().line("[key] inventory hotkey control=%d", on ? 1 : 0);
                } else if (k == "chestHotkeyEnabled") {
                    m_chestHotkey = on;
                    m_cfg.set("chestHotkeyEnabled", on ? "1" : "0");
                    invsort::engine::setHotkeyGates(m_invHotkey, m_chestHotkey);
                    invsort::log().line("[key] chest hotkey control=%d", on ? 1 : 0);
                } else if (k == "recordInvKey") {
                    if (!m_invHotkey) {
                        invsort::engine::showHotkeyToast(invsort::i18n::tr("先打开「背包整理快捷键控制」开关", "Enable the inventory hotkey control first").data());
                    } else {
                        invsort::engine::startHotkeyRecording(1);
                    }
                } else if (k == "recordChestKey") {
                    if (!m_chestHotkey) {
                        invsort::engine::showHotkeyToast(invsort::i18n::tr("先打开「箱子整理快捷键控制」开关", "Enable the chest hotkey control first").data());
                    } else {
                        invsort::engine::startHotkeyRecording(2);
                    }
                } else if (k == "sort") {
                    if (!invsort::engine::inventorySortAvailable()) {
                        invsort::engine::showHotkeyToast(
                            trs("先打开背包或箱子界面再整理", "Open inventory or a chest first").data());
                        invsort::log().line("[sort] button ignored (inventory screen not open)");
                    } else {
                        logState("sort-request");
                        invsort::engine::requestSort();
                    }
                } else if (k == "chestsort") {
                    logState("chestsort-request");
                    invsort::engine::requestChestSort();
                }
            });
        const bool ok = builder.registerModule();
        invsort::log().line("[menu] register=%d", ok ? 1 : 0);
    }

    std::string mRoot;
    invsort::Rules m_rules;
    pl::cfg::Store m_cfg;
    bool m_merge{false};
    bool m_idsort{false};
    bool m_rulesort{false};
    bool m_debug{false};
    bool m_driverwrite{false};
    int m_swapBatch{1};
    int m_keyInv{25};
    int m_keyChest{24};
    bool m_invHotkey{true};
    bool m_chestHotkey{true};
    bool m_enabled{false};
};

} // namespace

PL_REGISTER_MOD(InvSortMod, InvSortMod::instance())
