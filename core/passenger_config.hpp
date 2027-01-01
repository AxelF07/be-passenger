#pragma once

#include <cstdint>

namespace be_passenger {

enum class GamepadMode : uint32_t {
    DPadLeft = 0, // D-Pad Left (default, unused on foot, zero conflict with Y or LB+Y)
    HoldY = 1,    // Hold Y / Triangle
    LbPlusY = 2,  // LB + Y / L1 + Triangle
    Disabled = 3, // Keyboard only (or handled by host native Controller Hotkeys)
};

enum class SeatSelectionMode : uint32_t {
    NearestFree = 0, // Closest free passenger seat based on player side/front-back (default)
    FrontFirst = 1,  // Always prefer front passenger (0), then rear seats (1, 2, ...)
    RearFirst = 2,   // Prefer rear seats (1, 2, ...) before front passenger (0)
};

enum class EnterSpeedMode : uint32_t {
    Auto = 0,        // Walk (1.0) when stationary & close, Run (2.0) when farther or moving
    Walk = 1,        // Always walk (1.0)
    Run = 2,         // Always run (2.0)
    InstantWarp = 3, // Warp directly into seat (SET_PED_INTO_VEHICLE)
};

enum class NpcCalmMode : uint32_t {
    Friendly = 0,         // Set NPCs to player relationship group + boarding flags, keep world AI (police/gunshots) active
    IgnoreEverything = 1, // Keep non-temporary events blocked for the whole ride (never flees)
    Off = 2,              // Vanilla GTA behavior
};

struct PassengerConfig {
    bool enabled = true;
    GamepadMode gamepadMode = GamepadMode::DPadLeft;
    bool requireControllerHold = false;  // Optional short hold (~300ms) on controller D-Pad Left
    uint32_t holdDurationMs = 300;
    SeatSelectionMode seatMode = SeatSelectionMode::NearestFree;
    NpcCalmMode npcCalmMode = NpcCalmMode::Friendly;
    float maxSearchDistance = 3.25f;   // Tight door-hugging radius around vehicle center
    float maxVehicleSpeedMps = 12.0f;  // ~43 km/h max for animated entry
    EnterSpeedMode enterSpeedMode = EnterSpeedMode::Auto;
    bool preventAutoShuffle = true;
    bool showToasts = true;
    uint8_t keyboardVk = 0x47;  // 'G' by default (free on both PengVIn RICO & VISE/VODKA MnK)
};

struct InputState {
    bool keyboardTriggerPressed = false;  // Rising edge of configured keyboard/host hotkey
    bool padDpadLeftDown = false;         // Controller D-Pad Left currently held
    bool padYDown = false;                // Xbox Y / PlayStation Triangle currently held
    bool padLbDown = false;               // Xbox LB / PlayStation L1 currently held
    bool newControllerHold = false;  // Fresh host edge, even if a release fell between ticks.
    bool moveCancelRequested = false;     // Left stick pushed or WASD/ZQSD/B/Space pressed (cancels boarding)
    bool uiOrMenuBlocked = false;         // Host detected pause menu, map, phone, or mod menu open
};

enum class EntryResult : uint8_t {
    NoAction = 0,
    EnteredSeat = 1,
    AlreadyInVehicle = 2,
    PlayerUnavailable = 3,
    NoVehicleNearby = 4,
    NoFreePassengerSeat = 5,
    VehicleLocked = 6,
    VehicleTooFast = 7,
    BlockedByUi = 8,
    CancelledBoarding = 9,
    WaitingForPassenger = 10,
    MotorcycleOutOfReach = 11,
    PillionAnimationUnavailable = 12,
};

}  // namespace be_passenger
