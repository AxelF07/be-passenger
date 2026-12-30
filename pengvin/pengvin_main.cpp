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
constexpr uint32_t kBuild1021Timestamp = 0x6AF783D4u;
// Verified GTA VI 1.0.2.1 pause state bytes (ViceHook patterns.cpp: paused_script, paused_screen, pause_request).
constexpr uintptr_t kRvaPausedScript = 0xABBE2E0u;
constexpr uintptr_t kRvaPausedScreen = 0xABBE2E1u;
constexpr uintptr_t kRvaPauseRequest = 0x7446278u;
constexpr float kStickCancelThreshold = 0.38f;
constexpr double kResumeSuppressSeconds = 0.40;
constexpr int64_t kNativeEnterPulseMs = 90;

struct NativeEnterPulseState {
    std::atomic<bool> padConnected{false};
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
        if (m_pulse.padConnected.load(std::memory_order_acquire)) {
            m_pulse.pulsePadYUntilMs.store(until, std::memory_order_release);
            return true;
        }
        // Keyboard fallback via ABI v1.2 input_ext.inject_key (RICO Enter Vehicle = E).
        if (m_host->size >= offsetof(pengvin_host_api_t, natives_ext) &&
            m_host->input_ext.inject_key) {
            if (m_host->input_ext.inject_key(m_host->input_ext.ctx, PENGVIN_VK_E, true)) {
                m_pulse.keyECurrentlyHeld.store(true, std::memory_order_release);
                m_pulse.pulseKeyEUntilMs.store(until, std::memory_order_release);
                return true;
            }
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
    std::atomic<bool> requireControllerHold{false};

    bool hasLastTickClock = false;
    std::chrono::steady_clock::time_point lastTickClock{};
    double postMenuSuppressSeconds = 0.0;

    explicit PengVInModState(const pengvin_host_api_t* h)
        : host(h), backend(h, pulse), mod(backend) {
        // Default: keyboard (G) + controller (DPadLeft) managed natively by PengVIn Hotkeys.
        // If user enables "Require short hold on controller", core handles the D-Pad Left hold timer.
        config.gamepadMode = GamepadMode::Disabled;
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
                    if (std::fabs(pad.left_x) > kStickCancelThreshold ||
                        std::fabs(pad.left_y) > kStickCancelThreshold ||
                        (pad.buttons & PENGVIN_PAD_B) != 0u) {
                        outMoveCancel = true;
                    }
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

void OnEnterPassengerAction(uintptr_t user, pengvin_action_id_t /*id*/) noexcept {
    try {
        auto* st = reinterpret_cast<PengVInModState*>(user);
        if (!st) return;
        // Drop immediately if the title is paused (Pause Menu, Settings, Map).
        if (st->IsTitlePausedOrInMenu()) return;

        // If controller hold mode is enabled and D-Pad Left is currently down, let the
        // hold timer in PassengerMod handle controller presses while keyboard stays instant.
        if (st->requireControllerHold.load(std::memory_order_acquire)) {
            uint32_t padButtons = 0u;
            bool unusedCancel = false;
            st->SampleInputs(padButtons, unusedCancel);
            if ((padButtons & PENGVIN_PAD_DPAD_LEFT) != 0u) {
                return;
            }
        }
        st->pendingActionTrigger.store(true, std::memory_order_release);
    } catch (...) {}
}

// ---- PengVIn lifecycle callbacks ------------------------------------------

uint32_t OnGamepad(uintptr_t user, uint32_t /*slot*/, bool connected, pengvin_pad_t* pad) noexcept {
    try {
        auto* st = reinterpret_cast<PengVInModState*>(user);
        if (!st) return 0u;
        if (connected && pad) {
            st->pulse.padConnected.store(true, std::memory_order_release);
            const int64_t until = st->pulse.pulsePadYUntilMs.load(std::memory_order_acquire);
            if (until != 0 && SteadyNowMs() < until) {
                // Inject native Y press so GTA VI tries the locked front passenger door handle
                // and displays its native Lockpick / Key Cloner / Smash Window choice prompt.
                pad->buttons |= PENGVIN_PAD_Y;
            }
        }
    } catch (...) {}
    return 0u;
}

void OnTick(uintptr_t user, uint32_t /*frame*/, double dt, bool playerReady) noexcept {
    try {
        auto* st = reinterpret_cast<PengVInModState*>(user);
        if (!st || !st->host) return;

        // Release any injected keyboard E pulse once its ~90ms window completes.
        if (st->pulse.keyECurrentlyHeld.load(std::memory_order_acquire) &&
            SteadyNowMs() >= st->pulse.pulseKeyEUntilMs.load(std::memory_order_acquire)) {
            if (st->host->size >= offsetof(pengvin_host_api_t, natives_ext) &&
                st->host->input_ext.inject_key) {
                st->host->input_ext.inject_key(st->host->input_ext.ctx, PENGVIN_VK_E, false);
            }
            st->pulse.keyECurrentlyHeld.store(false, std::memory_order_release);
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
        if (titlePaused || justUnpaused) {
            // Discard any D-Pad Left / key press queued while navigating Pause Menu / Map / Settings.
            st->pendingActionTrigger.store(false, std::memory_order_release);
            st->postMenuSuppressSeconds = kResumeSuppressSeconds;
        } else if (st->postMenuSuppressSeconds > 0.0) {
            st->postMenuSuppressSeconds = std::max(0.0, st->postMenuSuppressSeconds - dt);
        }

        const bool uiBlocked = titlePaused || justUnpaused || (st->postMenuSuppressSeconds > 0.0);

        uint32_t padButtons = 0u;
        bool moveCancel = false;
        st->SampleInputs(padButtons, moveCancel);

        InputState input{};
        input.keyboardTriggerPressed =
            uiBlocked ? false : st->pendingActionTrigger.exchange(false, std::memory_order_acq_rel);
        input.padDpadLeftDown = !uiBlocked && ((padButtons & PENGVIN_PAD_DPAD_LEFT) != 0u);
        input.moveCancelRequested = !uiBlocked && moveCancel;
        input.uiOrMenuBlocked = uiBlocked;

        st->mod.Tick(dt, playerReady, input);
    } catch (...) {}
}

void OnShutdown(uintptr_t user) noexcept {
    try {
        auto* st = reinterpret_cast<PengVInModState*>(user);
        if (st) {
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
            PENGVIN_UTF8_LIT("When enabled, hold D-Pad Left for 0.3s to board as passenger instead of single tap."),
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
            PENGVIN_UTF8_LIT("Which free passenger seat to pick when boarding."),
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
            PENGVIN_UTF8_LIT("Prevents auto-shuffling to the driver seat in empty cars."),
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
        host->actions.register_action(host->actions.ctx, &desc);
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
        callbacks->on_key = nullptr;
        callbacks->on_mouse = nullptr;
        callbacks->on_gamepad = OnGamepad;
        callbacks->shutdown = OnShutdown;

        g_state->backend.Log(
            LogLevel::Info,
            "Be Passenger v1.0.7 loaded (PengVIn native ABI v1; keyboard=G, controller=DPadLeft)");
        return true;
    } catch (...) {
        return false;
    }
}
