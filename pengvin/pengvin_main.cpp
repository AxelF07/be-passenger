#include "pengvin_mod.h"

#include "core/native_backend.hpp"
#include "core/passenger_core.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>

namespace {

using namespace be_passenger;

constexpr uint32_t kMaxPadSlots = 8u;
// Verified GTA VI 1.0.2.1 pause state bytes (ViceHook patterns.cpp: paused_script, paused_screen, pause_request).
constexpr uintptr_t kRvaPausedScript = 0xABBE2E0u;
constexpr uintptr_t kRvaPausedScreen = 0xABBE2E1u;
constexpr uintptr_t kRvaPauseRequest = 0x7446278u;
constexpr float kStickCancelThreshold = 0.38f;
constexpr double kResumeSuppressSeconds = 0.40;
constexpr int64_t kNativeEnterPulseMs = 90;

bool PadCancelsBoarding(const pengvin_pad_t& pad) {
    return (pad.buttons & PENGVIN_PAD_B) != 0u ||
           pad.left_x * pad.left_x + pad.left_y * pad.left_y >
               kStickCancelThreshold * kStickCancelThreshold;
}

struct NativeEnterPulseState {
    std::atomic<uint32_t> connectedSlotsMask{0u};
    std::atomic<int32_t> triggerPadSlot{-1};
    std::atomic<int32_t> pulseTargetSlot{-1};
    std::atomic<bool> lastTriggerFromPad{false};
    std::atomic<int64_t> pulsePadYUntilMs{0};
    std::atomic<int64_t> pulseKeyEUntilMs{0};
    std::atomic<bool> keyECurrentlyHeld{false};
};

int64_t SteadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

pengvin_utf8_t Utf8FromCString(const char* s) {
    if (!s) return pengvin_utf8_t{nullptr, 0};
    return pengvin_utf8_t{reinterpret_cast<const uint8_t*>(s), std::strlen(s)};
}

pengvin_log_level_t MapLogLevel(LogLevel lvl) {
    switch (lvl) {
        case LogLevel::Error:
            return PENGVIN_LOG_ERROR;
        case LogLevel::Warn:
            return PENGVIN_LOG_WARN;
        case LogLevel::Info:
            return PENGVIN_LOG_INFO;
        case LogLevel::Debug:
        default:
            return PENGVIN_LOG_DEBUG;
    }
}

class PengVInBackend final : public INativeBackend {
public:
    PengVInBackend(const pengvin_host_api_t* host, NativeEnterPulseState& pulse)
        : m_host(host), m_pulse(pulse) {}

    bool NativeExists(uint64_t hash) const override {
        if (!m_host || !m_host->natives.exists) return false;
        return m_host->natives.exists(hash);
    }

    bool InvokeNative(
        uint64_t hash,
        const uint64_t* args,
        size_t argCount,
        uint64_t* results,
        size_t resultCap) override {
        if (!m_host || !m_host->natives.invoke) return false;
        if (m_host->natives.on_script_thread && !m_host->natives.on_script_thread()) {
            return false;
        }
        return m_host->natives.invoke(hash, args, argCount, results, resultCap);
    }

    bool ReadMemory(uintptr_t addr, void* out, size_t len) const override {
        if (!m_host || !m_host->memory.read || !out || len == 0 || addr == 0) return false;
        return m_host->memory.read(addr, static_cast<uint8_t*>(out), len);
    }

    bool RequestNativeEnterPulse() override {
        if (!m_host) return false;
        const int64_t until = SteadyNowMs() + kNativeEnterPulseMs;

        // Resolve a currently live pad slot, prioritizing the exact slot that triggered boarding.
        int32_t liveSlot = -1;
        const uint32_t mask = m_pulse.connectedSlotsMask.load(std::memory_order_acquire);
        const int32_t preferred = m_pulse.triggerPadSlot.load(std::memory_order_acquire);
        auto isSlotLive = [&](uint32_t slot) -> bool {
            if (slot >= kMaxPadSlots) return false;
            if ((mask & (1u << slot)) == 0u) return false;
            if (m_host->input.pad_state) {
                pengvin_pad_t tmp{};
                return m_host->input.pad_state(slot, &tmp);
            }
            return true;
        };
        if (preferred >= 0 && isSlotLive(static_cast<uint32_t>(preferred))) {
            liveSlot = preferred;
        } else {
            for (uint32_t s = 0u; s < kMaxPadSlots; ++s) {
                if (isSlotLive(s)) {
                    liveSlot = static_cast<int32_t>(s);
                    break;
                }
            }
        }

        const bool hasKeyInject =
            (m_host->size >= offsetof(pengvin_host_api_t, input_ext) + sizeof(pengvin_input_ext_api_t)) &&
            (m_host->input_ext.inject_key != nullptr);
        const bool fromPad = m_pulse.lastTriggerFromPad.load(std::memory_order_acquire);

        // Prefer pulsing the single active controller slot when triggered from a live controller
        // (or when keyboard injection is unavailable on an older host).
        if (liveSlot >= 0 && (fromPad || !hasKeyInject)) {
            m_pulse.pulseTargetSlot.store(liveSlot, std::memory_order_release);
            m_pulse.pulsePadYUntilMs.store(until, std::memory_order_release);
            return true;
        }

        // Keyboard fallback via ABI v1.2 input_ext.inject_key (RICO Enter Vehicle = E).
        if (hasKeyInject) {
            if (m_host->input_ext.inject_key(m_host->input_ext.ctx, PENGVIN_VK_E, true)) {
                m_pulse.keyECurrentlyHeld.store(true, std::memory_order_release);
                m_pulse.pulseKeyEUntilMs.store(until, std::memory_order_release);
                return true;
            }
        }

        if (liveSlot >= 0) {
            m_pulse.pulseTargetSlot.store(liveSlot, std::memory_order_release);
            m_pulse.pulsePadYUntilMs.store(until, std::memory_order_release);
            return true;
        }
        return false;
    }

    void Log(LogLevel level, const char* message) override {
        if (!m_host || !m_host->log || !message) return;
        m_host->log(m_host->ctx, MapLogLevel(level), Utf8FromCString(message));
    }

    void Toast(const char* message, uint32_t durationMs) override {
        if (!m_host || !m_host->toast || !message) return;
        m_host->toast(m_host->ctx, Utf8FromCString(message), durationMs);
    }

private:
    const pengvin_host_api_t* m_host = nullptr;
    NativeEnterPulseState& m_pulse;
};

struct PengVInModState {
    const pengvin_host_api_t* host = nullptr;
    NativeEnterPulseState pulse{};
    PengVInBackend backend;
    PassengerMod mod;

    std::mutex configMutex;
    PassengerConfig config{};
    std::atomic<bool> configDirty{false};
    std::atomic<bool> pendingActionTrigger{false};
    std::atomic<bool> pendingPadCancel{false};
    std::atomic<bool> requireControllerHold{false};
    std::atomic<bool> boundKeyEdgePending{false};
    std::atomic<int64_t> lastBoundKeyDownMs{0};
    std::atomic<bool> holdArmed{false};
    std::atomic<bool> newHold{false};
    std::atomic<uint32_t> holdArmedMask{0u};
    std::atomic<int32_t> holdArmedSlot{-1};
    pengvin_action_id_t enterActionId = 0;

    bool hasLastTickClock = false;
    std::chrono::steady_clock::time_point lastTickClock{};
    double postMenuSuppressSeconds = 0.0;

    explicit PengVInModState(const pengvin_host_api_t* h)
        : host(h), backend(h, pulse), mod(backend) {
        // Default: keyboard (G) + controller (DPadLeft) managed natively by PengVIn Hotkeys.
        // If user enables "Require short hold on controller", core handles the controller hold timer
        // armed strictly from a valid host action edge.
        config.gamepadMode = GamepadMode::Disabled;
        const bool verified1021 = (h != nullptr && h->title_timestamp == kBuild1021Timestamp);
        mod.SetBuild1021Verified(verified1021);
        if (!verified1021) {
            backend.Log(
                LogLevel::Warn,
                "Be Passenger: unverified title build timestamp; disabling build-specific flags and pause RVAs");
        }
    }

    void DisarmControllerHold() {
        holdArmed.store(false, std::memory_order_release);
        holdArmedMask.store(0u, std::memory_order_release);
        holdArmedSlot.store(-1, std::memory_order_release);
    }

    void ReleaseNativeEnterPulses(bool bestEffortShutdown = false) {
        pulse.pulsePadYUntilMs.store(0, std::memory_order_release);
        pulse.pulseTargetSlot.store(-1, std::memory_order_release);
        if (!pulse.keyECurrentlyHeld.load(std::memory_order_acquire)) {
            return;
        }
        bool released = false;
        if (host &&
            host->size >= offsetof(pengvin_host_api_t, input_ext) + sizeof(pengvin_input_ext_api_t) &&
            host->input_ext.inject_key) {
            released = host->input_ext.inject_key(host->input_ext.ctx, PENGVIN_VK_E, false);
        } else {
            released = true;
        }
        // Keep keyECurrentlyHeld set if the host queue was transiently full so the next tick retries.
        if (released || bestEffortShutdown) {
            pulse.keyECurrentlyHeld.store(false, std::memory_order_release);
            pulse.pulseKeyEUntilMs.store(0, std::memory_order_release);
        }
    }

    bool QueryBoundBindings(pengvin_key_chord_t& outKey, pengvin_pad_chord_t& outPad) const {
        outKey = pengvin_key_chord_t{PENGVIN_VK_G, 0u};
        outPad = pengvin_pad_chord_t{PENGVIN_PAD_DPAD_LEFT};
        if (host && enterActionId != 0 &&
            host->size >= offsetof(pengvin_host_api_t, actions_ext) + sizeof(pengvin_actions_ext_api_t) &&
            host->actions_ext.get_binding) {
            pengvin_key_chord_t key{};
            pengvin_pad_chord_t pad{};
            if (host->actions_ext.get_binding(host->actions_ext.ctx, enterActionId, &key, &pad)) {
                outKey = key;  // vk == 0 means keyboard unbound
                outPad = pad;  // buttons == 0 means controller unbound
                return true;
            }
        }
        return false;
    }

    bool IsBoundKeyChordDown(const pengvin_key_chord_t& key) const {
        if (!host || !host->input.is_key_down || key.vk == 0u) return false;
        if (!host->input.is_key_down(key.vk)) return false;
        auto modDown = [&](uint8_t leftVk, uint8_t rightVk, uint8_t genericVk) -> bool {
            return host->input.is_key_down(leftVk) || host->input.is_key_down(rightVk) ||
                   host->input.is_key_down(genericVk);
        };
        const bool ctrlDown = modDown(PENGVIN_VK_LCONTROL, PENGVIN_VK_RCONTROL, PENGVIN_VK_CONTROL);
        const bool shiftDown = modDown(PENGVIN_VK_LSHIFT, PENGVIN_VK_RSHIFT, PENGVIN_VK_SHIFT);
        const bool altDown = modDown(PENGVIN_VK_LMENU, PENGVIN_VK_RMENU, PENGVIN_VK_MENU);
        const bool wantCtrl = (key.modifiers & PENGVIN_MOD_CTRL) != 0u;
        const bool wantShift = (key.modifiers & PENGVIN_MOD_SHIFT) != 0u;
        const bool wantAlt = (key.modifiers & PENGVIN_MOD_ALT) != 0u;
        return ctrlDown == wantCtrl && shiftDown == wantShift && altDown == wantAlt;
    }

    int32_t FindMatchingPadSlot(uint32_t padMask) const {
        if (!host || !host->input.pad_state || padMask == 0u) return -1;
        for (uint32_t slot = 0u; slot < kMaxPadSlots; ++slot) {
            pengvin_pad_t pad{};
            if (host->input.pad_state(slot, &pad) && (pad.buttons & padMask) == padMask) {
                return static_cast<int32_t>(slot);
            }
        }
        return -1;
    }

    bool IsPadMaskDownOnSlot(int32_t slot, uint32_t padMask) const {
        if (!host || !host->input.pad_state || slot < 0 || static_cast<uint32_t>(slot) >= kMaxPadSlots ||
            padMask == 0u) {
            return false;
        }
        pengvin_pad_t pad{};
        return host->input.pad_state(static_cast<uint32_t>(slot), &pad) &&
               (pad.buttons & padMask) == padMask;
    }

    void ApplyConfigLocked() {
        configDirty.store(true, std::memory_order_release);
    }

    void SyncConfigIfDirty() {
        if (!configDirty.exchange(false, std::memory_order_acq_rel)) return;
        std::lock_guard<std::mutex> lock(configMutex);
        mod.SetConfig(config);
    }

    bool IsTitlePausedOrInMenu() const {
        if (!host || !host->memory.read || host->title_base == 0) return false;
        if (host->title_timestamp != kBuild1021Timestamp) return false;

        uint8_t pausedScript = 0;
        uint8_t pausedScreen = 0;
        uint8_t pauseRequest = 0;
        const bool ok1 = host->memory.read(host->title_base + kRvaPausedScript, &pausedScript, 1);
        const bool ok2 = host->memory.read(host->title_base + kRvaPausedScreen, &pausedScreen, 1);
        const bool ok3 = host->memory.read(host->title_base + kRvaPauseRequest, &pauseRequest, 1);
        return (ok1 && pausedScript != 0) || (ok2 && pausedScreen != 0) || (ok3 && pauseRequest != 0);
    }

    void SampleInputs(uint32_t& outPadButtons, bool& outMoveCancel) const {
        outPadButtons = 0u;
        outMoveCancel = false;
        if (!host) return;

        if (host->input.pad_state) {
            for (uint32_t slot = 0u; slot < kMaxPadSlots; ++slot) {
                pengvin_pad_t pad{};
                if (host->input.pad_state(slot, &pad)) {
                    outPadButtons |= pad.buttons;
                    if (PadCancelsBoarding(pad)) outMoveCancel = true;
                }
            }
        }

        if (host->input.is_key_down) {
            // Support both QWERTY (WASD) and AZERTY (ZQSD) movement + Space/Escape cancel.
            static constexpr uint8_t kCancelKeys[] = {
                PENGVIN_VK_W, PENGVIN_VK_A, PENGVIN_VK_S, PENGVIN_VK_D,
                PENGVIN_VK_Z, PENGVIN_VK_Q, PENGVIN_VK_SPACE, PENGVIN_VK_ESCAPE,
            };
            for (uint8_t vk : kCancelKeys) {
                if (host->input.is_key_down(vk)) {
                    outMoveCancel = true;
                    break;
                }
            }
        }
    }
};

std::unique_ptr<PengVInModState> g_state;

// ---- Config & Action callbacks (all noexcept / catch-all across C ABI) ----

void OnEnabledChange(uintptr_t user, pengvin_config_id_t /*id*/, bool value) noexcept {
    try {
        auto* st = reinterpret_cast<PengVInModState*>(user);
        if (!st) return;
        std::lock_guard<std::mutex> lock(st->configMutex);
        st->config.enabled = value;
        st->ApplyConfigLocked();
    } catch (...) {}
}

void OnControllerHoldChange(uintptr_t user, pengvin_config_id_t /*id*/, bool value) noexcept {
    try {
        auto* st = reinterpret_cast<PengVInModState*>(user);
        if (!st) return;
        st->requireControllerHold.store(value, std::memory_order_release);
        if (!value) {
            st->DisarmControllerHold();
        }
        std::lock_guard<std::mutex> lock(st->configMutex);
        st->config.requireControllerHold = value;
        st->config.gamepadMode = value ? GamepadMode::DPadLeft : GamepadMode::Disabled;
        st->ApplyConfigLocked();
    } catch (...) {}
}

void OnSeatModeChange(uintptr_t user, pengvin_config_id_t /*id*/, uint32_t index) noexcept {
    try {
        auto* st = reinterpret_cast<PengVInModState*>(user);
        if (!st) return;
        std::lock_guard<std::mutex> lock(st->configMutex);
        st->config.seatMode = (index <= 2u) ? static_cast<SeatSelectionMode>(index) : SeatSelectionMode::NearestFree;
        st->ApplyConfigLocked();
    } catch (...) {}
}

void OnNpcCalmModeChange(uintptr_t user, pengvin_config_id_t /*id*/, uint32_t index) noexcept {
    try {
        auto* st = reinterpret_cast<PengVInModState*>(user);
        if (!st) return;
        std::lock_guard<std::mutex> lock(st->configMutex);
        st->config.npcCalmMode = (index <= 2u) ? static_cast<NpcCalmMode>(index) : NpcCalmMode::Friendly;
        st->ApplyConfigLocked();
    } catch (...) {}
}

void OnMaxDistanceChange(uintptr_t user, pengvin_config_id_t /*id*/, double value) noexcept {
    try {
        auto* st = reinterpret_cast<PengVInModState*>(user);
        if (!st) return;
        std::lock_guard<std::mutex> lock(st->configMutex);
        st->config.maxSearchDistance = static_cast<float>(value);
        st->ApplyConfigLocked();
    } catch (...) {}
}

void OnEnterSpeedChange(uintptr_t user, pengvin_config_id_t /*id*/, uint32_t index) noexcept {
    try {
        auto* st = reinterpret_cast<PengVInModState*>(user);
        if (!st) return;
        std::lock_guard<std::mutex> lock(st->configMutex);
        st->config.enterSpeedMode = (index <= 3u) ? static_cast<EnterSpeedMode>(index) : EnterSpeedMode::Auto;
        st->ApplyConfigLocked();
    } catch (...) {}
}

void OnPreventShuffleChange(uintptr_t user, pengvin_config_id_t /*id*/, bool value) noexcept {
    try {
        auto* st = reinterpret_cast<PengVInModState*>(user);
        if (!st) return;
        std::lock_guard<std::mutex> lock(st->configMutex);
        st->config.preventAutoShuffle = value;
        st->ApplyConfigLocked();
    } catch (...) {}
}

void OnShowToastsChange(uintptr_t user, pengvin_config_id_t /*id*/, bool value) noexcept {
    try {
        auto* st = reinterpret_cast<PengVInModState*>(user);
        if (!st) return;
        std::lock_guard<std::mutex> lock(st->configMutex);
        st->config.showToasts = value;
        st->ApplyConfigLocked();
    } catch (...) {}
}

bool OnKey(uintptr_t user, uint8_t vk, bool down, uint16_t repeats, uint8_t modifiers) noexcept {
    try {
        auto* st = reinterpret_cast<PengVInModState*>(user);
        if (!st || !down || repeats != 0u || st->IsTitlePausedOrInMenu()) return false;
        pengvin_key_chord_t boundKey{};
        pengvin_pad_chord_t boundPad{};
        st->QueryBoundBindings(boundKey, boundPad);
        constexpr uint8_t kModMask = PENGVIN_MOD_CTRL | PENGVIN_MOD_SHIFT | PENGVIN_MOD_ALT;
        if (boundKey.vk != 0u && vk == boundKey.vk &&
            (modifiers & kModMask) == (boundKey.modifiers & kModMask)) {
            st->lastBoundKeyDownMs.store(SteadyNowMs(), std::memory_order_release);
            st->boundKeyEdgePending.store(true, std::memory_order_release);
        }
    } catch (...) {}
    return false;
}

void OnEnterPassengerAction(uintptr_t user, pengvin_action_id_t /*id*/) noexcept {
    try {
        auto* st = reinterpret_cast<PengVInModState*>(user);
        if (!st) return;
        // Drop immediately if the title is paused (Pause Menu, Settings, Map).
        if (st->IsTitlePausedOrInMenu()) {
            st->boundKeyEdgePending.store(false, std::memory_order_release);
            return;
        }

        pengvin_key_chord_t boundKey{};
        pengvin_pad_chord_t boundPad{};
        st->QueryBoundBindings(boundKey, boundPad);

        const bool hadRecentKeyEdge =
            st->boundKeyEdgePending.exchange(false, std::memory_order_acq_rel) &&
            (SteadyNowMs() - st->lastBoundKeyDownMs.load(std::memory_order_acquire) <= 250);
        const bool keyChordDown = st->IsBoundKeyChordDown(boundKey);
        const int32_t matchedSlot = st->FindMatchingPadSlot(boundPad.buttons);
        const bool anyPadConnected =
            (st->pulse.connectedSlotsMask.load(std::memory_order_acquire) != 0u);

        // Identify genuine keyboard triggers without mistaking a quick released pad tap for keyboard.
        if (!boundKey.vk && !boundPad.buttons) return;
        const bool isKeyboardTrigger =
            boundKey.vk && (hadRecentKeyEdge || keyChordDown || !boundPad.buttons);

        if (st->requireControllerHold.load(std::memory_order_acquire)) {
            if (isKeyboardTrigger) {
                st->DisarmControllerHold();
                st->pulse.lastTriggerFromPad.store(false, std::memory_order_release);
                st->pendingActionTrigger.store(true, std::memory_order_release);
                return;
            }
            // Controller trigger: arm hold timer ONLY while the bound chord is still held on a
            // live slot. A quick tap released before dispatch is ignored instead of firing.
            if (boundPad.buttons != 0u && matchedSlot >= 0) {
                st->pulse.lastTriggerFromPad.store(true, std::memory_order_release);
                st->pulse.triggerPadSlot.store(matchedSlot, std::memory_order_release);
                st->holdArmedMask.store(boundPad.buttons, std::memory_order_release);
                st->holdArmedSlot.store(matchedSlot, std::memory_order_release);
                st->newHold.store(true, std::memory_order_release);
                st->holdArmed.store(true, std::memory_order_release);
            } else {
                st->DisarmControllerHold();
            }
            return;
        }

        if (!isKeyboardTrigger) {
            if (matchedSlot >= 0) {
                st->pulse.triggerPadSlot.store(matchedSlot, std::memory_order_release);
            }
            const bool haveTriggerPad =
                (matchedSlot >= 0) ||
                (anyPadConnected && st->pulse.triggerPadSlot.load(std::memory_order_acquire) >= 0);
            st->pulse.lastTriggerFromPad.store(haveTriggerPad, std::memory_order_release);
        } else {
            st->pulse.lastTriggerFromPad.store(false, std::memory_order_release);
        }
        st->pendingActionTrigger.store(true, std::memory_order_release);
    } catch (...) {}
}

// ---- PengVIn lifecycle callbacks ------------------------------------------

uint32_t OnGamepad(uintptr_t user, uint32_t slot, bool connected, pengvin_pad_t* pad) noexcept {
    try {
        auto* st = reinterpret_cast<PengVInModState*>(user);
        if (!st || slot >= kMaxPadSlots) return 0u;
        const uint32_t slotBit = (1u << slot);

        if (connected && pad) {
            // A short flick can return to center before the next script tick.
            if (PadCancelsBoarding(*pad)) st->pendingPadCancel.store(true, std::memory_order_release);
            st->pulse.connectedSlotsMask.fetch_or(slotBit, std::memory_order_acq_rel);

            // Only update triggerPadSlot when this slot actually matches the boarding chord,
            // so activity on a second controller never steals the locked-door Y pulse.
            pengvin_key_chord_t unusedKey{};
            pengvin_pad_chord_t boundPad{};
            st->QueryBoundBindings(unusedKey, boundPad);
            if (boundPad.buttons != 0u && (pad->buttons & boundPad.buttons) == boundPad.buttons) {
                st->pulse.triggerPadSlot.store(static_cast<int32_t>(slot), std::memory_order_release);
            }

            // The pad can release and re-press between two script ticks.
            if (st->holdArmedSlot.load(std::memory_order_acquire) == static_cast<int32_t>(slot) &&
                (!boundPad.buttons || (pad->buttons & boundPad.buttons) != boundPad.buttons)) {
                st->DisarmControllerHold();
            }

            const int64_t until = st->pulse.pulsePadYUntilMs.load(std::memory_order_acquire);
            const int32_t targetSlot = st->pulse.pulseTargetSlot.load(std::memory_order_acquire);
            if (until != 0 && targetSlot == static_cast<int32_t>(slot)) {
                if (SteadyNowMs() < until) {
                    // Inject native Y press on the single triggering controller slot so the title tries
                    // the locked front passenger door handle and shows its built-in entry prompt.
                    pad->buttons |= PENGVIN_PAD_Y;
                } else {
                    st->pulse.pulsePadYUntilMs.store(0, std::memory_order_release);
                    st->pulse.pulseTargetSlot.store(-1, std::memory_order_release);
                }
            }
        } else {
            st->pulse.connectedSlotsMask.fetch_and(~slotBit, std::memory_order_acq_rel);
            int32_t expectedTrigger = static_cast<int32_t>(slot);
            st->pulse.triggerPadSlot.compare_exchange_strong(
                expectedTrigger, -1, std::memory_order_acq_rel, std::memory_order_acquire);
            int32_t expectedTarget = static_cast<int32_t>(slot);
            if (st->pulse.pulseTargetSlot.compare_exchange_strong(
                    expectedTarget, -1, std::memory_order_acq_rel, std::memory_order_acquire)) {
                st->pulse.pulsePadYUntilMs.store(0, std::memory_order_release);
            }
            if (st->holdArmedSlot.load(std::memory_order_acquire) == static_cast<int32_t>(slot)) {
                st->DisarmControllerHold();
            }
        }
    } catch (...) {}
    return 0u;
}

void OnTick(uintptr_t user, uint32_t /*frame*/, double dt, bool playerReady) noexcept {
    try {
        auto* st = reinterpret_cast<PengVInModState*>(user);
        if (!st || !st->host) return;

        // Release any injected keyboard E pulse once its ~90ms window completes (retried if queue full).
        if (st->pulse.keyECurrentlyHeld.load(std::memory_order_acquire) &&
            SteadyNowMs() >= st->pulse.pulseKeyEUntilMs.load(std::memory_order_acquire)) {
            st->ReleaseNativeEnterPulses(false);
        }

        st->SyncConfigIfDirty();

        // Detect pause-menu / map pauses via both the title's pause bytes AND script-tick gaps.
        const auto now = std::chrono::steady_clock::now();
        double realDt = dt;
        if (st->hasLastTickClock) {
            realDt = std::chrono::duration<double>(now - st->lastTickClock).count();
        }
        st->lastTickClock = now;
        st->hasLastTickClock = true;

        const bool titlePaused = st->IsTitlePausedOrInMenu();
        const bool justUnpaused = (dt > 0.15) || (realDt > 0.15);
        // Capture suppression state BEFORE decrementing so boundary ticks still discard queued triggers.
        const bool wasSuppressed = (st->postMenuSuppressSeconds > 0.0);

        if (titlePaused || !playerReady) {
            st->ReleaseNativeEnterPulses(false);
        }
        if (titlePaused || justUnpaused) {
            st->postMenuSuppressSeconds = kResumeSuppressSeconds;
        } else if (wasSuppressed) {
            st->postMenuSuppressSeconds = std::max(0.0, st->postMenuSuppressSeconds - dt);
        }

        const bool uiBlocked = titlePaused || justUnpaused || wasSuppressed;
        if (uiBlocked || !playerReady) {
            st->boundKeyEdgePending.store(false, std::memory_order_release);
            st->DisarmControllerHold();
        }

        uint32_t padButtons = 0u;
        bool moveCancel = false;
        st->SampleInputs(padButtons, moveCancel);
        if (st->pendingPadCancel.exchange(false, std::memory_order_acq_rel)) moveCancel = true;

        // Always drain pendingActionTrigger even while uiBlocked so triggers pressed during
        // the post-menu suppression window never fire belatedly once suppression ends.
        const bool queuedAction = st->pendingActionTrigger.exchange(false, std::memory_order_acq_rel);
        // Expire any stale unconsumed on_key edge after a frame so it can never leak into a later pad tap.
        if (st->boundKeyEdgePending.load(std::memory_order_acquire) &&
            (SteadyNowMs() - st->lastBoundKeyDownMs.load(std::memory_order_acquire) > 250)) {
            st->boundKeyEdgePending.store(false, std::memory_order_release);
        }

        // Controller hold only advances while armed from a valid host action edge and the exact
        // same bound chord remains held on the originating slot without UI suppression or rebind.
        bool armedHoldStillDown = false;
        if (st->holdArmed.load(std::memory_order_acquire)) {
            pengvin_key_chord_t curKey{};
            pengvin_pad_chord_t curPad{};
            st->QueryBoundBindings(curKey, curPad);
            const uint32_t armedMask = st->holdArmedMask.load(std::memory_order_acquire);
            const int32_t armedSlot = st->holdArmedSlot.load(std::memory_order_acquire);
            const bool stillValid =
                !uiBlocked && playerReady &&
                st->requireControllerHold.load(std::memory_order_acquire) &&
                armedMask != 0u && curPad.buttons == armedMask &&
                st->IsPadMaskDownOnSlot(armedSlot, armedMask);
            if (stillValid) {
                armedHoldStillDown = true;
                st->pulse.lastTriggerFromPad.store(true, std::memory_order_release);
                st->pulse.triggerPadSlot.store(armedSlot, std::memory_order_release);
            } else {
                st->DisarmControllerHold();
            }
        }

        InputState input{};
        input.keyboardTriggerPressed = !uiBlocked && queuedAction;
        input.padDpadLeftDown = armedHoldStillDown;
        input.newControllerHold = st->newHold.exchange(false, std::memory_order_acq_rel);
        input.moveCancelRequested = !uiBlocked && moveCancel;
        input.uiOrMenuBlocked = uiBlocked;

        st->mod.Tick(dt, playerReady, input);
    } catch (...) {}
}

void OnShutdown(uintptr_t user) noexcept {
    try {
        auto* st = reinterpret_cast<PengVInModState*>(user);
        if (st) {
            st->ReleaseNativeEnterPulses(/*bestEffortShutdown=*/true);
            st->backend.Log(LogLevel::Info, "Be Passenger shutting down");
            st->mod.ResetRuntimeState();
        }
        g_state.reset();
    } catch (...) {}
}

void RegisterSettingsAndActions(PengVInModState* st) {
    const pengvin_host_api_t* host = st->host;
    const uintptr_t user = reinterpret_cast<uintptr_t>(st);

    if (host->config.register_bool && host->config.register_float && host->config.register_choice) {
        auto& cfg = host->config;

        const pengvin_config_id_t enabledId = cfg.register_bool(
            cfg.ctx,
            PENGVIN_UTF8_LIT("enabled"),
            PENGVIN_UTF8_LIT("Enable Be Passenger"),
            PENGVIN_UTF8_LIT("Allows entering any nearby vehicle as a passenger."),
            true,
            OnEnabledChange,
            user);
        if (enabledId != 0 && cfg.get_bool) {
            st->config.enabled = cfg.get_bool(cfg.ctx, enabledId);
        }

        const pengvin_config_id_t holdId = cfg.register_bool(
            cfg.ctx,
            PENGVIN_UTF8_LIT("controller_hold"),
            PENGVIN_UTF8_LIT("Require short hold on controller (0.3s)"),
            PENGVIN_UTF8_LIT("When enabled, hold the bound controller hotkey for 0.3s to board as passenger instead of single tap."),
            false,
            OnControllerHoldChange,
            user);
        if (holdId != 0 && cfg.get_bool) {
            const bool hold = cfg.get_bool(cfg.ctx, holdId);
            st->requireControllerHold.store(hold, std::memory_order_release);
            st->config.requireControllerHold = hold;
            st->config.gamepadMode = hold ? GamepadMode::DPadLeft : GamepadMode::Disabled;
        }

        static const pengvin_utf8_t kSeatModes[] = {
            PENGVIN_UTF8_LIT("Nearest Free Seat"),
            PENGVIN_UTF8_LIT("Front Passenger First"),
            PENGVIN_UTF8_LIT("Rear Seats First"),
        };
        const pengvin_config_id_t seatModeId = cfg.register_choice(
            cfg.ctx,
            PENGVIN_UTF8_LIT("seat_mode"),
            PENGVIN_UTF8_LIT("Seat selection"),
            PENGVIN_UTF8_LIT("Nearest Free Seat prefers the rear left when approaching from the driver side."),
            kSeatModes,
            3,
            0,
            OnSeatModeChange,
            user);
        if (seatModeId != 0 && cfg.get_choice) {
            const uint32_t v = cfg.get_choice(cfg.ctx, seatModeId);
            st->config.seatMode = (v <= 2u) ? static_cast<SeatSelectionMode>(v) : SeatSelectionMode::NearestFree;
        }

        static const pengvin_utf8_t kNpcCalmModes[] = {
            PENGVIN_UTF8_LIT("Friendly (Reacts to World)"),
            PENGVIN_UTF8_LIT("Ignore Everything"),
            PENGVIN_UTF8_LIT("Off (Vanilla Panic)"),
        };
        const pengvin_config_id_t calmId = cfg.register_choice(
            cfg.ctx,
            PENGVIN_UTF8_LIT("npc_calm_mode"),
            PENGVIN_UTF8_LIT("Vehicle NPC behavior"),
            PENGVIN_UTF8_LIT("Friendly makes vehicle NPCs accept you as a passenger while still reacting to police and gunshots; Ignore Everything prevents any panic until you exit."),
            kNpcCalmModes,
            3,
            0,
            OnNpcCalmModeChange,
            user);
        if (calmId != 0 && cfg.get_choice) {
            const uint32_t v = cfg.get_choice(cfg.ctx, calmId);
            st->config.npcCalmMode = (v <= 2u) ? static_cast<NpcCalmMode>(v) : NpcCalmMode::Friendly;
        }

        const pengvin_config_id_t distId = cfg.register_float(
            cfg.ctx,
            PENGVIN_UTF8_LIT("max_distance"),
            PENGVIN_UTF8_LIT("Max search radius (m)"),
            PENGVIN_UTF8_LIT("Maximum distance from the vehicle to board (keep small to avoid grabbing the wrong car)."),
            3.25,
            1.5,
            8.0,
            0.25,
            OnMaxDistanceChange,
            user);
        if (distId != 0 && cfg.get_float) {
            st->config.maxSearchDistance = static_cast<float>(cfg.get_float(cfg.ctx, distId));
        }

        static const pengvin_utf8_t kSpeedModes[] = {
            PENGVIN_UTF8_LIT("Auto (Walk / Run)"),
            PENGVIN_UTF8_LIT("Walk"),
            PENGVIN_UTF8_LIT("Run"),
            PENGVIN_UTF8_LIT("Instant Warp"),
        };
        const pengvin_config_id_t speedId = cfg.register_choice(
            cfg.ctx,
            PENGVIN_UTF8_LIT("enter_speed"),
            PENGVIN_UTF8_LIT("Boarding speed"),
            PENGVIN_UTF8_LIT("Movement speed while walking to the passenger door."),
            kSpeedModes,
            4,
            0,
            OnEnterSpeedChange,
            user);
        if (speedId != 0 && cfg.get_choice) {
            const uint32_t v = cfg.get_choice(cfg.ctx, speedId);
            st->config.enterSpeedMode = (v <= 3u) ? static_cast<EnterSpeedMode>(v) : EnterSpeedMode::Auto;
        }

        const pengvin_config_id_t shuffleId = cfg.register_bool(
            cfg.ctx,
            PENGVIN_UTF8_LIT("prevent_shuffle"),
            PENGVIN_UTF8_LIT("Stay in passenger seat"),
            PENGVIN_UTF8_LIT("Block seat changes from the front passenger seat or pillion and protect the NPC driver while calm."),
            true,
            OnPreventShuffleChange,
            user);
        if (shuffleId != 0 && cfg.get_bool) {
            st->config.preventAutoShuffle = cfg.get_bool(cfg.ctx, shuffleId);
        }

        const pengvin_config_id_t toastsId = cfg.register_bool(
            cfg.ctx,
            PENGVIN_UTF8_LIT("show_toasts"),
            PENGVIN_UTF8_LIT("Show notifications"),
            PENGVIN_UTF8_LIT("Displays a corner toast when boarding or when no vehicle/seat is available."),
            true,
            OnShowToastsChange,
            user);
        if (toastsId != 0 && cfg.get_bool) {
            st->config.showToasts = cfg.get_bool(cfg.ctx, toastsId);
        }
    }

    if (host->actions.register_action) {
        pengvin_action_desc_t desc{};
        desc.size = static_cast<uint32_t>(sizeof(pengvin_action_desc_t));
        desc.id = PENGVIN_UTF8_LIT("enter_passenger");
        desc.label = PENGVIN_UTF8_LIT("Enter as Passenger");
        desc.description = PENGVIN_UTF8_LIT("Board the closest vehicle into its nearest free passenger seat.");
        desc.default_key = pengvin_key_chord_t{PENGVIN_VK_G, 0};
        desc.consume = false;  // Keep G working as Horn and D-Pad Left working in menus/phone.
        desc.default_pad = pengvin_pad_chord_t{PENGVIN_PAD_DPAD_LEFT};
        desc.callback = OnEnterPassengerAction;
        desc.user = user;
        st->enterActionId = host->actions.register_action(host->actions.ctx, &desc);
    }

    st->mod.SetConfig(st->config);
}

}  // namespace

extern "C" __attribute__((visibility("default"))) bool pengvin_mod_entry(
    const pengvin_host_api_t* host,
    pengvin_mod_callbacks_t* callbacks) {
    try {
        // Require only ABI v1.0 fields (through host->input), ensuring compatibility with all
        // PengVIn unstable builds (ABI 1.0 through 1.4+).
        const size_t minHostSize = offsetof(pengvin_host_api_t, audio);
        if (!host || !callbacks ||
            host->abi_version != PENGVIN_MOD_ABI_VERSION ||
            host->size < minHostSize ||
            callbacks->size < sizeof(pengvin_mod_callbacks_t)) {
            return false;
        }

        g_state = std::make_unique<PengVInModState>(host);
        RegisterSettingsAndActions(g_state.get());

        callbacks->user = reinterpret_cast<uintptr_t>(g_state.get());
        callbacks->tick = OnTick;
        callbacks->overlay = nullptr;
        callbacks->on_key = OnKey;
        callbacks->on_mouse = nullptr;
        callbacks->on_gamepad = OnGamepad;
        callbacks->shutdown = OnShutdown;

        g_state->backend.Log(
            LogLevel::Info,
            "Be Passenger v1.0.16 loaded (PengVIn native ABI v1; keyboard=G, controller=DPadLeft)");
        return true;
    } catch (...) {
        return false;
    }
}
