#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "core/native_backend.hpp"
#include "core/passenger_core.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

// Core ViceHook 0.1.0 imports (linked via ViceHook.def -> libViceHook.a).
// Explicitly importing ViceHook.dll ensures recognition by both upstream ViceHook
// and VISE's ViceHook compatibility layer.
extern "C" {
__declspec(dllimport) void scriptRegister(HMODULE module, void (*main)());
__declspec(dllimport) void scriptUnregister(HMODULE module);
__declspec(dllimport) void scriptWait(DWORD ms);
__declspec(dllimport) void nativeInit(uint64_t id);
__declspec(dllimport) void nativePush64(uint64_t cell);
__declspec(dllimport) uint64_t* nativeCall();
__declspec(dllimport) BOOL nativeExists(uint64_t id);
typedef void (*VhKeyboardHandler)(
    DWORD key, WORD repeats, BYTE scanCode, BOOL isExtended,
    BOOL isWithAlt, BOOL wasDownBefore, BOOL isUpNow);
__declspec(dllimport) void keyboardHandlerRegister(VhKeyboardHandler handler);
__declspec(dllimport) void keyboardHandlerUnregister(VhKeyboardHandler handler);
__declspec(dllimport) void showNotification(const char* utf8);
__declspec(dllimport) void logLine(const char* utf8);
}

namespace {

using namespace be_passenger;

// Optional ViceHook exports (resolved dynamically so BePassenger.asi loads on any ViceHook version).
#pragma pack(push, 1)
struct VhPad {
    WORD buttons;
    BYTE leftTrigger, rightTrigger;
    SHORT thumbLX, thumbLY, thumbRX, thumbRY;
};
#pragma pack(pop)
static_assert(sizeof(VhPad) == 12, "VhPad size mismatch");

constexpr WORD kXInputGamepadDpadLeft = 0x0004u;
constexpr WORD kXInputGamepadLeftShoulder = 0x0100u;
constexpr WORD kXInputGamepadB = 0x2000u;
constexpr WORD kXInputGamepadY = 0x8000u;
constexpr DWORD kVkGamepadY = 0xC6u;
constexpr DWORD kVkGamepadLeftShoulder = 0xC8u;
constexpr DWORD kVkGamepadDpadLeft = 0xCDu;
constexpr SHORT kStickCancelRawThreshold = 12500;

constexpr int kVhWorldVehicles = 1;
constexpr uint32_t kVhStateBlockingMask =
    1u |      // LOADING
    2u |      // FADED_OUT
    4u |      // FADING
    8u |      // MAP
    16u |     // PAUSE_MENU
    32u |     // PAUSED
    64u |     // SWITCHING
    128u |    // CUTSCENE
    256u |    // DEAD
    512u |    // SHOP_MENU
    1024u |   // PHONE
    2048u |   // MENU (another mod's menu owns input)
    0x80000000u;  // NOT_READY

using GetPadStateFn = BOOL (*)(VhPad*);
using KeyIsDownFn = BOOL (*)(int);
using WorldGetAllFn = int (*)(int, Entity*, int);
using GameStateFn = uint32_t (*)(uint32_t*);
using InputClaimFn = int (*)(HMODULE, const char*, const int*, int, const char*);
using InputReleaseFn = void (*)(int);
using GetHookFeatureFn = int (*)(const char*);
using MemReadFn = BOOL (*)(const void*, void*, size_t);

HMODULE g_module = nullptr;
std::atomic<bool> g_pendingKeyTrigger{false};
std::atomic<bool> g_fallbackPadDpadLeftDown{false};
std::atomic<bool> g_fallbackPadYDown{false};
std::atomic<bool> g_fallbackPadLbDown{false};
std::atomic<uint8_t> g_configuredVk{0x47u};  // 'G'

GetPadStateFn g_getPadState = nullptr;
KeyIsDownFn g_keyIsDown = nullptr;
WorldGetAllFn g_worldGetAll = nullptr;
GameStateFn g_gameState = nullptr;
InputClaimFn g_inputClaim = nullptr;
InputReleaseFn g_inputRelease = nullptr;
GetHookFeatureFn g_getHookFeature = nullptr;
MemReadFn g_memRead = nullptr;
bool g_worldGetAllChecked = false;
bool g_worldGetAllSupported = false;

template <typename Fn>
Fn ResolveExport(HMODULE vh, const char* name) {
    FARPROC proc = GetProcAddress(vh, name);
    Fn fn = nullptr;
    if (proc) {
        std::memcpy(&fn, &proc, sizeof(fn));
    }
    return fn;
}

void ResolveOptionalViceHookExports() {
    HMODULE vh = GetModuleHandleA("ViceHook.dll");
    if (!vh) return;
    g_getPadState = ResolveExport<GetPadStateFn>(vh, "getPadState");
    g_keyIsDown = ResolveExport<KeyIsDownFn>(vh, "keyIsDown");
    g_worldGetAll = ResolveExport<WorldGetAllFn>(vh, "worldGetAll");
    g_gameState = ResolveExport<GameStateFn>(vh, "gameState");
    g_inputClaim = ResolveExport<InputClaimFn>(vh, "inputClaim");
    g_inputRelease = ResolveExport<InputReleaseFn>(vh, "inputRelease");
    g_getHookFeature = ResolveExport<GetHookFeatureFn>(vh, "getHookFeature");
    g_memRead = ResolveExport<MemReadFn>(vh, "memRead");
}

// ---- Minimal INI loader (reads BePassenger.ini beside BePassenger.asi) ----

std::string Trim(std::string s) {
    auto isSpace = [](unsigned char c) { return std::isspace(c) != 0; };
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

std::string ToLower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool ParseBool(const std::string& val, bool fallback) {
    const std::string low = ToLower(val);
    if (low == "1" || low == "true" || low == "yes" || low == "on") return true;
    if (low == "0" || low == "false" || low == "no" || low == "off") return false;
    return fallback;
}

uint8_t ParseVirtualKey(const std::string& val, uint8_t fallback) {
    const std::string trimmed = Trim(val);
    if (trimmed.empty()) return fallback;
    if (trimmed.size() == 1) {
        const unsigned char c = static_cast<unsigned char>(std::toupper(static_cast<unsigned char>(trimmed[0])));
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            return static_cast<uint8_t>(c);
        }
    }
    const std::string low = ToLower(trimmed);
    if (low.size() >= 2 && low[0] == 'f' && std::isdigit(static_cast<unsigned char>(low[1]))) {
        const int fnum = std::atoi(low.c_str() + 1);
        if (fnum >= 1 && fnum <= 12) {
            return static_cast<uint8_t>(VK_F1 + (fnum - 1));
        }
    }
    if (low == "tab") return VK_TAB;
    if (low == "space") return VK_SPACE;
    if (low == "insert") return VK_INSERT;
    if (low == "home") return VK_HOME;
    if (low == "end") return VK_END;

    char* endPtr = nullptr;
    const unsigned long parsed = std::strtoul(trimmed.c_str(), &endPtr, 0);
    if (endPtr && endPtr != trimmed.c_str() && parsed >= 1 && parsed <= 254) {
        return static_cast<uint8_t>(parsed);
    }
    return fallback;
}

std::string GetIniPath() {
    char buf[MAX_PATH] = {};
    if (!g_module || GetModuleFileNameA(g_module, buf, MAX_PATH) == 0) {
        return "BePassenger.ini";
    }
    std::string path(buf);
    const size_t slash = path.find_last_of("\\/");
    if (slash != std::string::npos) {
        path.resize(slash + 1);
        return path + "BePassenger.ini";
    }
    return "BePassenger.ini";
}

PassengerConfig LoadConfigFromIni() {
    PassengerConfig cfg{};
    std::ifstream in(GetIniPath());
    if (!in.is_open()) {
        return cfg;
    }

    std::string line;
    while (std::getline(in, line)) {
        const size_t comment = line.find_first_of(";#");
        if (comment != std::string::npos) line.resize(comment);
        line = Trim(line);
        if (line.empty() || line.front() == '[') continue;

        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = ToLower(Trim(line.substr(0, eq)));
        const std::string val = Trim(line.substr(eq + 1));
        const std::string lowVal = ToLower(val);

        if (key == "enabled") {
            cfg.enabled = ParseBool(val, cfg.enabled);
        } else if (key == "keyboard_key") {
            cfg.keyboardVk = ParseVirtualKey(val, cfg.keyboardVk);
        } else if (key == "gamepad_mode") {
            if (lowVal == "dpad_left" || lowVal == "0") cfg.gamepadMode = GamepadMode::DPadLeft;
            else if (lowVal == "hold_y" || lowVal == "1") cfg.gamepadMode = GamepadMode::HoldY;
            else if (lowVal == "lb_y" || lowVal == "2") cfg.gamepadMode = GamepadMode::LbPlusY;
            else if (lowVal == "disabled" || lowVal == "off" || lowVal == "3") cfg.gamepadMode = GamepadMode::Disabled;
        } else if (key == "controller_hold") {
            cfg.requireControllerHold = ParseBool(val, cfg.requireControllerHold);
        } else if (key == "hold_ms") {
            const int v = std::atoi(val.c_str());
            if (v >= 100 && v <= 2000) cfg.holdDurationMs = static_cast<uint32_t>(v);
        } else if (key == "seat_mode") {
            if (lowVal == "nearest" || lowVal == "0") cfg.seatMode = SeatSelectionMode::NearestFree;
            else if (lowVal == "front" || lowVal == "1") cfg.seatMode = SeatSelectionMode::FrontFirst;
            else if (lowVal == "rear" || lowVal == "2") cfg.seatMode = SeatSelectionMode::RearFirst;
        } else if (key == "npc_calm_mode") {
            if (lowVal == "friendly" || lowVal == "0") cfg.npcCalmMode = NpcCalmMode::Friendly;
            else if (lowVal == "ignore" || lowVal == "ignore_all" || lowVal == "1") cfg.npcCalmMode = NpcCalmMode::IgnoreEverything;
            else if (lowVal == "off" || lowVal == "2") cfg.npcCalmMode = NpcCalmMode::Off;
        } else if (key == "max_distance") {
            const float v = static_cast<float>(std::atof(val.c_str()));
            if (v >= 1.5f && v <= 15.0f) cfg.maxSearchDistance = v;
        } else if (key == "enter_speed") {
            if (lowVal == "auto" || lowVal == "0") cfg.enterSpeedMode = EnterSpeedMode::Auto;
            else if (lowVal == "walk" || lowVal == "1") cfg.enterSpeedMode = EnterSpeedMode::Walk;
            else if (lowVal == "run" || lowVal == "2") cfg.enterSpeedMode = EnterSpeedMode::Run;
            else if (lowVal == "warp" || lowVal == "3") cfg.enterSpeedMode = EnterSpeedMode::InstantWarp;
        } else if (key == "prevent_shuffle") {
            cfg.preventAutoShuffle = ParseBool(val, cfg.preventAutoShuffle);
        } else if (key == "show_toasts") {
            cfg.showToasts = ParseBool(val, cfg.showToasts);
        }
    }

    return cfg;
}

// ---- ViceHook Native Backend ----------------------------------------------

class ViceHookBackend final : public INativeBackend {
public:
    bool NativeExists(uint64_t hash) const override {
        return nativeExists(hash) != FALSE;
    }

    bool InvokeNative(
        uint64_t hash,
        const uint64_t* args,
        size_t argCount,
        uint64_t* results,
        size_t resultCap) override {
        nativeInit(hash);
        for (size_t i = 0; i < argCount; ++i) {
            nativePush64(args[i]);
        }
        uint64_t* ret = nativeCall();
        if (results && resultCap > 0) {
            if (!ret) return false;
            for (size_t i = 0; i < resultCap; ++i) {
                results[i] = ret[i];
            }
        }
        return true;
    }

    bool ReadMemory(uintptr_t addr, void* out, size_t len) const override {
        if (!out || len == 0 || addr == 0) return false;
        if (g_memRead) {
            return g_memRead(reinterpret_cast<const void*>(addr), out, len) != FALSE;
        }
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == 0) return false;
        if (mbi.State != MEM_COMMIT) return false;
        const DWORD prot = mbi.Protect & 0xFFu;
        if (prot == PAGE_NOACCESS || (mbi.Protect & PAGE_GUARD) != 0) return false;
        const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (addr + len > regionEnd) return false;
        std::memcpy(out, reinterpret_cast<const void*>(addr), len);
        return true;
    }

    void EnumerateWorldVehicles(std::vector<Vehicle>& out) override {
        if (!g_worldGetAll) return;
        if (!g_worldGetAllChecked) {
            g_worldGetAllChecked = true;
            g_worldGetAllSupported =
                (!g_getHookFeature) || (g_getHookFeature("worldGetAll") == 1);
        }
        if (!g_worldGetAllSupported) return;

        Entity buffer[128] = {};
        const int count = g_worldGetAll(kVhWorldVehicles, buffer, 128);
        if (count <= 0) return;
        const int clamped = std::min(count, 128);
        out.reserve(out.size() + static_cast<size_t>(clamped));
        for (int i = 0; i < clamped; ++i) {
            if (buffer[i].valid()) out.push_back(buffer[i]);
        }
    }

    void Log(LogLevel level, const char* message) override {
        if (!message) return;
        const char* prefix = "[BePassenger] ";
        if (level == LogLevel::Error) prefix = "[BePassenger][ERROR] ";
        else if (level == LogLevel::Warn) prefix = "[BePassenger][WARN] ";
        std::string line = std::string(prefix) + message;
        logLine(line.c_str());
    }

    void Toast(const char* message, uint32_t /*durationMs*/) override {
        if (!message) return;
        showNotification(message);
    }
};

// ---- Keyboard & Pad Handler -----------------------------------------------

void OnViceHookKey(
    DWORD key, WORD /*repeats*/, BYTE /*scanCode*/, BOOL /*isExtended*/,
    BOOL /*isWithAlt*/, BOOL wasDownBefore, BOOL isUpNow) {
    if (key == kVkGamepadDpadLeft) {
        g_fallbackPadDpadLeftDown.store(!isUpNow, std::memory_order_release);
        return;
    }
    if (key == kVkGamepadY) {
        g_fallbackPadYDown.store(!isUpNow, std::memory_order_release);
        return;
    }
    if (key == kVkGamepadLeftShoulder) {
        g_fallbackPadLbDown.store(!isUpNow, std::memory_order_release);
        return;
    }
    if (!isUpNow && !wasDownBefore && key == static_cast<DWORD>(g_configuredVk.load(std::memory_order_acquire))) {
        g_pendingKeyTrigger.store(true, std::memory_order_release);
    }
}

void ScriptMain() {
    ResolveOptionalViceHookExports();

    ViceHookBackend backend;
    PassengerMod mod(backend);
    const HMODULE hook = GetModuleHandleA("ViceHook.dll");
    const auto getVersion = hook ? ResolveExport<uint32_t (*)()>(hook, "getGameVersion") : nullptr;
    mod.SetBuild1021Verified(getVersion && getVersion() == kBuild1021Timestamp);
    if (!mod.IsBuild1021Verified()) {
        backend.Log(LogLevel::Warn, "Be Passenger: unverified title timestamp, build-specific guards disabled");
    }

    const PassengerConfig cfg = LoadConfigFromIni();
    g_configuredVk.store(cfg.keyboardVk, std::memory_order_release);
    mod.SetConfig(cfg);

    int claimId = 0;
    if (g_inputClaim && cfg.keyboardVk != 0) {
        const int keys[1] = {static_cast<int>(cfg.keyboardVk)};
        claimId = g_inputClaim(g_module, "BePassenger", keys, 1, "Enter vehicle as passenger");
    }

    char bootMsg[160];
    std::snprintf(
        bootMsg,
        sizeof(bootMsg),
        "Be Passenger v1.0.13 initialized (VK=0x%02X, gamepadMode=%u, holdMs=%u, npcCalm=%u)",
        static_cast<unsigned>(cfg.keyboardVk),
        static_cast<unsigned>(cfg.gamepadMode),
        static_cast<unsigned>(cfg.holdDurationMs),
        static_cast<unsigned>(cfg.npcCalmMode));
    backend.Log(LogLevel::Info, bootMsg);

    LARGE_INTEGER freq{};
    LARGE_INTEGER lastCounter{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&lastCounter);

    for (;;) {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        double dt = 0.016;
        if (freq.QuadPart > 0) {
            dt = static_cast<double>(now.QuadPart - lastCounter.QuadPart) /
                 static_cast<double>(freq.QuadPart);
        }
        lastCounter = now;

        bool uiBlocked = (dt > 0.15);
        if (g_gameState) {
            const uint32_t st = g_gameState(nullptr);
            if ((st & kVhStateBlockingMask) != 0) {
                uiBlocked = true;
            }
        }

        InputState input{};
        input.uiOrMenuBlocked = uiBlocked;
        const bool queuedKey = g_pendingKeyTrigger.exchange(false, std::memory_order_acq_rel);
        input.keyboardTriggerPressed = !uiBlocked && queuedKey;

        if (g_getPadState) {
            VhPad pad{};
            if (g_getPadState(&pad) != FALSE) {
                input.padDpadLeftDown = !uiBlocked && ((pad.buttons & kXInputGamepadDpadLeft) != 0);
                input.padYDown = !uiBlocked && ((pad.buttons & kXInputGamepadY) != 0);
                input.padLbDown = !uiBlocked && ((pad.buttons & kXInputGamepadLeftShoulder) != 0);
                if (std::abs(static_cast<int>(pad.thumbLX)) > kStickCancelRawThreshold ||
                    std::abs(static_cast<int>(pad.thumbLY)) > kStickCancelRawThreshold ||
                    (pad.buttons & kXInputGamepadB) != 0) {
                    input.moveCancelRequested = true;
                }
            }
        } else {
            input.padDpadLeftDown = !uiBlocked && g_fallbackPadDpadLeftDown.load(std::memory_order_acquire);
            input.padYDown = !uiBlocked && g_fallbackPadYDown.load(std::memory_order_acquire);
            input.padLbDown = !uiBlocked && g_fallbackPadLbDown.load(std::memory_order_acquire);
        }

        auto isKeyHeld = [](int vk) -> bool {
            if (g_keyIsDown) return g_keyIsDown(vk) != FALSE;
            return (GetAsyncKeyState(vk) & 0x8000) != 0;
        };
        if (!uiBlocked && !input.moveCancelRequested) {
            static constexpr int kCancelVks[] = {'W', 'A', 'S', 'D', 'Z', 'Q', VK_SPACE, VK_ESCAPE};
            for (int vk : kCancelVks) {
                if (isKeyHeld(vk)) {
                    input.moveCancelRequested = true;
                    break;
                }
            }
        }

        mod.Tick(dt, !uiBlocked, input);
        scriptWait(0);
    }

    if (claimId != 0 && g_inputRelease) {
        g_inputRelease(claimId);
    }
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID /*reserved*/) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        g_module = module;
        scriptRegister(module, ScriptMain);
        keyboardHandlerRegister(OnViceHookKey);
    } else if (reason == DLL_PROCESS_DETACH) {
        keyboardHandlerUnregister(OnViceHookKey);
        scriptUnregister(module);
    }
    return TRUE;
}
