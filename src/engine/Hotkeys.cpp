// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Jeno081209

#include "Hotkeys.hpp"

#include <jni.h>

#include <atomic>
#include <cstdio>
#include <functional>

#include <pl/Input.hpp>

#include "Chest.hpp"
#include "Probe.hpp"
#include "Sorter.hpp"
#include "core/Log.hpp"
#include "i18n/Language.hpp"

namespace invsort::engine {
namespace {

std::atomic<int> g_keyInventory{25};   // KEYCODE_VOLUME_DOWN
std::atomic<int> g_keyChest{24};       // KEYCODE_VOLUME_UP
std::atomic<bool> g_gateInventory{true};
std::atomic<bool> g_gateChest{true};
std::atomic<int> g_captureAction{0};   // 0=idle 1=背包 2=箱子
std::atomic<bool> g_active{false};
JavaVM *g_vm = nullptr;
bool g_installed = false;
bool g_invHeld = false;
bool g_chestHeld = false;
std::function<void(int, int)> g_recordCb;

// 照战斗辅助 showToast：按键线程/菜单线程都能用，任何失败静默。
void toastNow(const char *msg) {
    if (!g_vm || !msg) return;
    JNIEnv *env = nullptr;
    bool attached = false;
    const jint st = g_vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6);
    if (st == JNI_EDETACHED) {
        if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
        attached = true;
    } else if (st != JNI_OK) {
        return;
    }
    if (env->PushLocalFrame(16) == 0) {
        jclass at = env->FindClass("android/app/ActivityThread");
        jmethodID cur = at ? env->GetStaticMethodID(
                                 at, "currentApplication", "()Landroid/app/Application;")
                           : nullptr;
        jobject app = cur ? env->CallStaticObjectMethod(at, cur) : nullptr;
        jclass toast = env->FindClass("android/widget/Toast");
        jmethodID make = toast ? env->GetStaticMethodID(
                                     toast, "makeText",
                                     "(Landroid/content/Context;Ljava/lang/CharSequence;I)"
                                     "Landroid/widget/Toast;")
                               : nullptr;
        if (app && make) {
            jstring js = env->NewStringUTF(msg);
            jobject t = env->CallStaticObjectMethod(toast, make, app, js, 0);
            if (t) {
                jmethodID show = env->GetMethodID(toast, "show", "()V");
                if (show) env->CallVoidMethod(t, show);
            }
        }
        env->PopLocalFrame(nullptr);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (attached) g_vm->DetachCurrentThread();
}

void toastf(const char *fmt, int code) {
    char buf[128];
    std::snprintf(buf, sizeof(buf), fmt, code);
    showHotkeyToast(buf);
}

bool onKey(const pl::input::KeyEvent &e) {
    if (!g_active.load(std::memory_order_relaxed)) return false;
    const int code = e.keyCode;

    // 录制态：吞掉按键，记录并自动停止。
    const int capture = g_captureAction.load(std::memory_order_relaxed);
    if (capture != 0) {
        if (!e.isKeyDown) return true;
        if (code <= 0) return true;
        if (capture == 1) {
            g_keyInventory.store(code, std::memory_order_relaxed);
            log().line("[key] recorded %d -> inventory", code);
            toastf(invsort::i18n::trs("已记录 %d：整理背包快捷键", "Recorded %d: inventory hotkey").c_str(), code);
        } else {
            g_keyChest.store(code, std::memory_order_relaxed);
            log().line("[key] recorded %d -> chest", code);
            toastf(invsort::i18n::trs("已记录 %d：整理箱子快捷键", "Recorded %d: chest hotkey").c_str(), code);
        }
        g_captureAction.store(0, std::memory_order_relaxed);
        if (g_recordCb) g_recordCb(capture, code);
        return true;
    }

    const int invCode = g_keyInventory.load(std::memory_order_relaxed);
    const int chestCode = g_keyChest.load(std::memory_order_relaxed);
    const bool invGate = g_gateInventory.load(std::memory_order_relaxed);
    const bool chestGate = g_gateChest.load(std::memory_order_relaxed);
    if (code != invCode && code != chestCode) return false;

    // 总开关关闭：对应键完全不响应、不消费（音量键恢复原职责）。
    if (code == invCode && !invGate) {
        static std::atomic<int> ignored{0};
        if (e.isKeyDown && ignored.fetch_add(1, std::memory_order_relaxed) < 5) {
            log().line("[key] %d ignored (inventory hotkey control=off)", code);
        }
        return false;
    }
    if (code == chestCode && !chestGate) {
        static std::atomic<int> ignored{0};
        if (e.isKeyDown && ignored.fetch_add(1, std::memory_order_relaxed) < 5) {
            log().line("[key] %d ignored (chest hotkey control=off)", code);
        }
        return false;
    }

    // 两个功能绑到同一个键：按当前是否打开箱子决定目标。
    if (invCode > 0 && invCode == chestCode && code == invCode) {
        if (!e.isKeyDown) {
            g_invHeld = false;
            g_chestHeld = false;
            return true;
        }
        const bool invOpen = inventorySortAvailable();
        const bool chestOpen = openContainerKind() == 1;
        if (!invOpen && !chestOpen) {
            g_invHeld = false;
            g_chestHeld = false;
            static std::atomic<int> ignoredShared{0};
            if (e.isKeyDown && ignoredShared.fetch_add(1, std::memory_order_relaxed) < 3) {
                log().line("[key] %d ignored (no container screen open)", code);
            }
            return false;   // 不消费：音量键保持系统职责
        }
        if (!g_invHeld) {
            g_invHeld = true;
            if (chestOpen) {
                if (!chestBusy()) requestChestSort();
                log().line("[key] %d -> chest(shared)", code);
                toastNow(invsort::i18n::tr("开始整理箱子", "Starting chest sort").data());
            } else {
                if (!sortBusy()) requestSort();
                log().line("[key] %d -> inventory(shared)", code);
                toastNow(invsort::i18n::tr("开始整理背包", "Starting inventory sort").data());
            }
        }
        return true;
    }

    if (code == invCode) {
        if (!inventorySortAvailable()) {
            g_invHeld = false;
            static std::atomic<int> ignoredInv{0};
            if (e.isKeyDown && ignoredInv.fetch_add(1, std::memory_order_relaxed) < 3) {
                log().line("[key] %d ignored (no inventory/chest screen open)", code);
            }
            return false;   // 不消费
        }
        if (!e.isKeyDown) { g_invHeld = false; return true; }
        if (!g_invHeld) {
            g_invHeld = true;
            if (!sortBusy()) requestSort();
            log().line("[key] %d -> inventory", code);
            toastNow(invsort::i18n::tr("开始整理背包", "Starting inventory sort").data());
        }
        return true;
    }

    if (code == chestCode) {
        if (openContainerKind() != 1) {
            g_chestHeld = false;
            static std::atomic<int> ignoredChest{0};
            if (e.isKeyDown && ignoredChest.fetch_add(1, std::memory_order_relaxed) < 3) {
                log().line("[key] %d ignored (no chest open)", code);
            }
            return false;   // 不消费
        }
        if (!e.isKeyDown) { g_chestHeld = false; return true; }
        if (!g_chestHeld) {
            g_chestHeld = true;
            if (openContainerKind() == 1) {
                if (!chestBusy()) requestChestSort();
                log().line("[key] %d -> chest", code);
                toastNow(invsort::i18n::tr("开始整理箱子", "Starting chest sort").data());
            } else {
                log().line("[key] %d ignored (no chest open)", code);
            }
        }
        return true;
    }
    return false;
}

} // namespace

void installHotkeys(void *javaVm, int keyInventory, int keyChest) {
    g_vm = reinterpret_cast<JavaVM *>(javaVm);
    setHotkeys(keyInventory, keyChest);
    g_active.store(true, std::memory_order_relaxed);
    if (g_installed) return;
    pl::input::registerKeyCallback([](const pl::input::KeyEvent &e) { return onKey(e); });
    g_installed = true;
    log().line("[key] native key callback installed (inv=%d chest=%d)",
               g_keyInventory.load(), g_keyChest.load());
}

void setHotkeys(int keyInventory, int keyChest) {
    g_keyInventory.store(keyInventory, std::memory_order_relaxed);
    g_keyChest.store(keyChest, std::memory_order_relaxed);
}

void setHotkeyGates(bool inventoryOn, bool chestOn) {
    g_gateInventory.store(inventoryOn, std::memory_order_relaxed);
    g_gateChest.store(chestOn, std::memory_order_relaxed);
}

void setHotkeyRecordCallback(std::function<void(int, int)> cb) { g_recordCb = std::move(cb); }

void startHotkeyRecording(int action) {
    if (action != 1 && action != 2) return;
    g_captureAction.store(action, std::memory_order_relaxed);
    log().line("[key] recording %s hotkey...", action == 1 ? "inventory" : "chest");
    toastNow(invsort::i18n::tr("请关掉菜单，按一下要绑定的键", "Close the menu, then press a key").data());
}

void showHotkeyToast(const char *msg) { toastNow(msg); }

void setHotkeysEnabled(bool on) { g_active.store(on, std::memory_order_relaxed); }

} // namespace invsort::engine
