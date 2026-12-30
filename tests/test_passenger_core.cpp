#include "core/native_backend.hpp"
#include "core/passenger_core.hpp"
#include "pengvin/include/pengvin_mod.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace be_passenger;

namespace {

struct MockVehicle {
    Vehicle handle{};
    Vec3 pos{};
    Vec3 localPlayerOffset{};  // returned by GET_OFFSET_FROM_ENTITY_GIVEN_WORLD_COORDS
    float speed = 0.0f;
    int maxPassengers = 3;
    int lockStatus = 1;
    bool dead = false;
    std::set<int> occupiedSeats;
};

class MockGta6Backend final : public INativeBackend {
public:
    Ped playerPed{0x1111, 0x2222};
    Vec3 playerPos{0.0f, 0.0f, 0.0f};
    bool playerDead = false;
    bool playerInVehicle = false;
    bool playerGettingIntoVehicle = false;
    Vehicle enteringVehicle{};
    bool playerRagdoll = false;
    bool playerUsingPhone = false;
    bool gameplayCamRendering = true;
    Ped driverNpc{0xD001, 0xD002};
    bool hasDriverNpc = false;

    std::vector<MockVehicle> vehicles;
    bool disableClosestVehicle = false;
    Vehicle raycastForwardHit{};
    Vec3 playerForward{0.0f, 1.0f, 0.0f};
    std::vector<uint64_t> managedNearbyBuf;

    // Recorded native actions for assertions.
    int clearTasksCount = 0;
    int taskEnterCount = 0;
    int lastEnterTimeout = 0;
    Vehicle lastEnteredVehicle{};
    int lastEnteredSeat = -99;
    float lastEnterSpeed = 0.0f;
    int warpCount = 0;
    int unlockCalls = 0;
    int calmNonTempTrue = 0;
    int calmNonTempFalse = 0;
    int calmLeaveVehFalse = 0;
    int calmLeaveVehTrue = 0;
    int calmKeepTaskTrue = 0;
    uint32_t playerRelGroup = 0x11223344u;
    uint32_t driverRelGroup = 0x55667788u;
    int setRelGroupCalls = 0;
    int wantedLevel = 0;
    bool playerShooting = false;
    bool playerFreeAiming = false;
    bool bulletNearby = false;
    bool explosionNearby = false;
    bool vehicleDamagedByPed = false;
    float vehicleBodyHealth = 1.0f;
    bool enableNativeEnterPulse = false;
    int nativeEnterPulseCount = 0;
    std::vector<std::pair<int, bool>> configFlagCalls;
    std::vector<std::string> toasts;

    bool NativeExists(uint64_t /*hash*/) const override { return true; }

    bool RequestNativeEnterPulse() override {
        if (!enableNativeEnterPulse) return false;
        nativeEnterPulseCount++;
        return true;
    }

    bool ReadMemory(uintptr_t addr, void* out, size_t len) const override {
        if (!addr || !out || len == 0) return false;
        std::memcpy(out, reinterpret_cast<const void*>(addr), len);
        return true;
    }

    bool InvokeNative(
        uint64_t hash,
        const uint64_t* args,
        size_t argCount,
        uint64_t* results,
        size_t resultCap) override {
        auto setBool = [&](bool v) {
            if (results && resultCap >= 1) results[0] = v ? 1ull : 0ull;
        };
        auto setInt = [&](int v) {
            if (results && resultCap >= 1) results[0] = static_cast<uint64_t>(static_cast<int64_t>(v));
        };
        auto setFloat = [&](float v) {
            if (results && resultCap >= 1) results[0] = FloatToCell(v);
        };
        auto setEntity = [&](Entity e) {
            if (results && resultCap >= 2) PackEntity(e, results);
        };
        auto setVec = [&](const Vec3& v) {
            if (results && resultCap >= 2) PackVec3(v, results);
        };

        auto findVeh = [&](Entity e) -> MockVehicle* {
            for (auto& mv : vehicles) {
                if (mv.handle == e) return &mv;
            }
            return nullptr;
        };

        switch (hash) {
            case natives::PLAYER_PED_ID:
                setEntity(playerPed);
                return true;

            case natives::DOES_ENTITY_EXIST: {
                assert(argCount == 2);
                const Entity e = UnpackEntity(args);
                setBool(e == playerPed || (hasDriverNpc && e == driverNpc) || findVeh(e) != nullptr);
                return true;
            }

            case natives::IS_ENTITY_DEAD: {
                assert(argCount == 2);
                const Entity e = UnpackEntity(args);
                if (e == playerPed) {
                    setBool(playerDead);
                } else if (hasDriverNpc && e == driverNpc) {
                    setBool(false);
                } else if (auto* mv = findVeh(e)) {
                    setBool(mv->dead);
                } else {
                    setBool(true);
                }
                return true;
            }

            case natives::GET_ENTITY_COORDS: {
                assert(argCount == 3);
                const Entity e = UnpackEntity(args);
                if (e == playerPed) {
                    setVec(playerPos);
                } else if (auto* mv = findVeh(e)) {
                    setVec(mv->pos);
                }
                return true;
            }

            case natives::GET_ENTITY_SPEED: {
                assert(argCount == 2);
                const Entity e = UnpackEntity(args);
                if (auto* mv = findVeh(e)) {
                    setFloat(mv->speed);
                } else {
                    setFloat(0.0f);
                }
                return true;
            }

            case natives::GET_OFFSET_FROM_ENTITY_GIVEN_WORLD_COORDS: {
                assert(argCount == 4);
                const Entity e = UnpackEntity(args);
                if (auto* mv = findVeh(e)) {
                    setVec(mv->localPlayerOffset);
                } else {
                    setVec(Vec3{});
                }
                return true;
            }

            case natives::IS_PED_DEAD_OR_DYING:
                assert(argCount == 3);
                setBool(playerDead);
                return true;

            case natives::IS_PED_IN_ANY_VEHICLE:
                assert(argCount == 5);
                setBool(playerInVehicle);
                return true;

            case natives::IS_PED_GETTING_INTO_A_VEHICLE:
                assert(argCount == 2);
                setBool(playerGettingIntoVehicle);
                return true;

            case natives::GET_VEHICLE_PED_IS_ENTERING:
                assert(argCount == 3);
                setEntity(enteringVehicle);
                return true;

            case natives::IS_PED_RAGDOLL:
                assert(argCount == 2);
                setBool(playerRagdoll);
                return true;

            case natives::IS_PED_RUNNING_MOBILE_PHONE_TASK:
                assert(argCount == 3);
                setBool(playerUsingPhone);
                return true;

            case natives::GET_PED_PHONE_STATE:
                assert(argCount == 2);
                setInt(playerUsingPhone ? 2 : 0);
                return true;

            case natives::IS_PED_MOBILE_PHONE_ACTIVE:
                assert(argCount == 2);
                setBool(playerUsingPhone);
                return true;

            case natives::GET_PED_BLACKBOARD_BOOL:
                assert(argCount == 3);
                setBool(false);
                return true;

            case natives::IS_GAMEPLAY_CAM_RENDERING:
                setBool(gameplayCamRendering);
                return true;

            case natives::IS_SCREEN_FADED_OUT:
            case natives::GET_IS_LOADING_SCREEN_ACTIVE:
            case natives::IS_CUTSCENE_ACTIVE:
                setBool(false);
                return true;

            case natives::SET_PED_CONFIG_FLAG:
                assert(argCount == 4);
                configFlagCalls.emplace_back(static_cast<int>(args[2]), args[3] != 0);
                return true;

            case natives::SET_PED_COMBAT_ATTRIBUTES:
                assert(argCount == 4);
                if (static_cast<int>(args[2]) == natives::kCombatAttrLeaveVehicles) {
                    if (args[3] == 0) calmLeaveVehFalse++;
                    else calmLeaveVehTrue++;
                }
                return true;

            case natives::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS:
                assert(argCount == 3);
                if (args[2] != 0) calmNonTempTrue++;
                else calmNonTempFalse++;
                return true;

            case natives::SET_PED_FLEE_ATTRIBUTES:
                assert(argCount == 4);
                return true;

            case natives::SET_PED_KEEP_TASK:
                assert(argCount == 3);
                if (args[2] != 0) calmKeepTaskTrue++;
                return true;

            case natives::GET_PED_RELATIONSHIP_GROUP_HASH:
            case natives::GET_PED_RELATIONSHIP_GROUP_DEFAULT_HASH: {
                assert(argCount == 2);
                const Entity e = UnpackEntity(args);
                setInt(static_cast<int>(e == playerPed ? playerRelGroup : driverRelGroup));
                return true;
            }

            case natives::SET_PED_RELATIONSHIP_GROUP_HASH: {
                assert(argCount == 3);
                const Entity e = UnpackEntity(args);
                if (e == driverNpc) {
                    driverRelGroup = static_cast<uint32_t>(args[2]);
                    setRelGroupCalls++;
                }
                return true;
            }

            case natives::SET_RELATIONSHIP_BETWEEN_GROUPS:
                assert(argCount == 3);
                return true;

            case natives::GET_PLAYER_INDEX:
                setInt(0);
                return true;

            case natives::GET_PLAYER_WANTED_LEVEL:
                assert(argCount == 2);
                setInt(wantedLevel);
                return true;

            case natives::IS_PLAYER_FREE_AIMING:
                assert(argCount == 1);
                setBool(playerFreeAiming);
                return true;

            case natives::IS_PED_SHOOTING:
                assert(argCount == 2);
                setBool(playerShooting);
                return true;

            case natives::IS_BULLET_IN_AREA:
                assert(argCount == 4);
                setBool(bulletNearby);
                return true;

            case natives::IS_EXPLOSION_IN_SPHERE:
                assert(argCount == 4);
                setBool(explosionNearby);
                return true;

            case natives::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_PED: {
                assert(argCount == 2);
                const Entity e = UnpackEntity(args);
                setBool(vehicleDamagedByPed && findVeh(e) != nullptr);
                return true;
            }

            case natives::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE:
                assert(argCount == 2);
                setBool(false);
                return true;

            case natives::CLEAR_ENTITY_LAST_DAMAGE_ENTITY:
                assert(argCount == 2);
                return true;

            case natives::GET_VEHICLE_BODY_HEALTH:
                assert(argCount == 2);
                setFloat(vehicleBodyHealth);
                return true;

            case natives::SET_PED_INTO_VEHICLE: {
                assert(argCount == 5);
                warpCount++;
                lastEnteredVehicle = UnpackEntity(&args[2]);
                lastEnteredSeat = static_cast<int>(static_cast<int64_t>(args[4]));
                return true;
            }

            case natives::IS_ENTITY_A_VEHICLE: {
                assert(argCount == 2);
                setBool(findVeh(UnpackEntity(args)) != nullptr);
                return true;
            }

            case natives::GET_ENTITY_FORWARD_VECTOR: {
                assert(argCount == 2);
                setVec(playerForward);
                return true;
            }

            case natives::GET_PED_NEARBY_VEHICLES: {
                assert(argCount == 3);
                managedNearbyBuf.assign(5 + vehicles.size() * 2, 0ull);
                managedNearbyBuf[2] = static_cast<uint64_t>(vehicles.size());
                for (size_t i = 0; i < vehicles.size(); ++i) {
                    managedNearbyBuf[5 + i * 2] = vehicles[i].handle.a;
                    managedNearbyBuf[6 + i * 2] = vehicles[i].handle.b;
                }
                auto* outBuf = reinterpret_cast<uint64_t*>(static_cast<uintptr_t>(args[2]));
                outBuf[0] = reinterpret_cast<uintptr_t>(managedNearbyBuf.data());
                return true;
            }

            case natives::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE: {
                assert(argCount == 8);
                const Vec3 from = UnpackVec3(&args[0]);
                const Vec3 to = UnpackVec3(&args[2]);
                // Handle 1 = forward ray, Handle 2 = other ray.
                const float dy = to.y - from.y;
                const float dx = to.x - from.x;
                const bool isForward = (dy * playerForward.y + dx * playerForward.x) > 0.9f * std::sqrt(dx * dx + dy * dy);
                setInt(isForward ? 1 : 2);
                return true;
            }

            case natives::GET_SHAPE_TEST_RESULT: {
                assert(argCount == 6);
                const uint32_t handle = static_cast<uint32_t>(args[0]);
                auto* struck = reinterpret_cast<uint64_t*>(static_cast<uintptr_t>(args[1]));
                auto* hitEnt = reinterpret_cast<Entity*>(static_cast<uintptr_t>(args[4]));
                if (handle == 1u && raycastForwardHit.valid()) {
                    struck[0] = 1u;
                    hitEnt[0] = raycastForwardHit;
                } else {
                    struck[0] = 0u;
                    hitEnt[0] = Entity{};
                }
                setInt(2);  // shape test complete
                return true;
            }

            case natives::GET_CLOSEST_VEHICLE: {
                assert(argCount == 5);
                if (disableClosestVehicle) {
                    setEntity(Entity{});
                    return true;
                }
                const Vec3 pos = UnpackVec3(args);
                const float radius = CellToFloat(args[2]);
                MockVehicle* best = nullptr;
                float bestDist = radius + 1.0f;
                for (auto& mv : vehicles) {
                    const float d = Distance3D(pos, mv.pos);
                    if (d <= radius && d < bestDist) {
                        bestDist = d;
                        best = &mv;
                    }
                }
                setEntity(best ? best->handle : Entity{});
                return true;
            }

            case natives::GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS: {
                assert(argCount == 2);
                auto* mv = findVeh(UnpackEntity(args));
                setInt(mv ? mv->maxPassengers : 0);
                return true;
            }

            case natives::IS_VEHICLE_SEAT_FREE: {
                assert(argCount == 3);
                auto* mv = findVeh(UnpackEntity(args));
                const int seat = static_cast<int>(static_cast<int64_t>(args[2]));
                setBool(mv && mv->occupiedSeats.count(seat) == 0);
                return true;
            }

            case natives::GET_PED_IN_VEHICLE_SEAT: {
                assert(argCount == 3);
                const int seat = static_cast<int>(static_cast<int64_t>(args[2]));
                if (hasDriverNpc && seat == -1) {
                    setEntity(driverNpc);
                } else {
                    setEntity(Entity{});
                }
                return true;
            }

            case natives::GET_VEHICLE_DOOR_LOCK_STATUS: {
                assert(argCount == 2);
                auto* mv = findVeh(UnpackEntity(args));
                setInt(mv ? mv->lockStatus : 1);
                return true;
            }

            case natives::SET_VEHICLE_DOORS_LOCKED: {
                assert(argCount == 3);
                auto* mv = findVeh(UnpackEntity(args));
                if (mv) {
                    mv->lockStatus = static_cast<int>(args[2]);
                    unlockCalls++;
                }
                return true;
            }

            case natives::SET_VEHICLE_DOORS_LOCKED_FOR_ALL_PLAYERS:
                assert(argCount == 3);
                return true;

            case natives::CLEAR_PED_TASKS:
                assert(argCount == 4);
                clearTasksCount++;
                return true;

            case natives::TASK_ENTER_VEHICLE:
                assert(argCount == 8);
                taskEnterCount++;
                lastEnteredVehicle = UnpackEntity(&args[2]);
                lastEnterTimeout = static_cast<int>(static_cast<int64_t>(args[4]));
                lastEnteredSeat = static_cast<int>(static_cast<int64_t>(args[5]));
                lastEnterSpeed = CellToFloat(args[6]);
                return true;

            default:
                return false;
        }
    }

    void Log(LogLevel /*level*/, const char* /*message*/) override {}
    void Toast(const char* message, uint32_t /*durationMs*/) override {
        toasts.emplace_back(message ? message : "");
    }
};

void TestSeatPreferenceOrder() {
    // 4-door car: standing near rear-left door -> seat 1 first, then 2, then 0.
    auto rearLeft = PassengerMod::BuildSeatPreferenceOrder(
        3, SeatSelectionMode::NearestFree, true, Vec3{-1.2f, -1.0f, 0.0f});
    assert((rearLeft == std::vector<int>{1, 2, 0}));

    // 4-door car: standing near rear-right door -> seat 2 first, then 1, then 0.
    auto rearRight = PassengerMod::BuildSeatPreferenceOrder(
        3, SeatSelectionMode::NearestFree, true, Vec3{1.2f, -1.0f, 0.0f});
    assert((rearRight == std::vector<int>{2, 1, 0}));

    // 4-door car: standing near front passenger door -> seat 0 first, then 2, then 1.
    auto frontRight = PassengerMod::BuildSeatPreferenceOrder(
        3, SeatSelectionMode::NearestFree, true, Vec3{1.2f, 0.5f, 0.0f});
    assert((frontRight == std::vector<int>{0, 2, 1}));

    // 2-seater motorcycle / coupe -> only seat 0.
    auto bike = PassengerMod::BuildSeatPreferenceOrder(
        1, SeatSelectionMode::NearestFree, true, Vec3{-1.0f, -1.0f, 0.0f});
    assert((bike == std::vector<int>{0}));

    // FrontFirst mode ignores rear proximity.
    auto frontForced = PassengerMod::BuildSeatPreferenceOrder(
        3, SeatSelectionMode::FrontFirst, true, Vec3{-1.2f, -1.0f, 0.0f});
    assert((frontForced == std::vector<int>{0, 1, 2}));

    std::printf("[PASS] TestSeatPreferenceOrder\n");
}

void TestKeyboardEnterAndUnlock() {
    MockGta6Backend backend;
    MockVehicle npcCar{};
    npcCar.handle = Vehicle{0xA001, 0xB001};
    npcCar.pos = Vec3{2.0f, 0.0f, 0.0f};
    npcCar.localPlayerOffset = Vec3{1.4f, -0.8f, 0.0f};  // near rear-right door
    npcCar.maxPassengers = 3;
    npcCar.lockStatus = 2;  // locked NPC car
    npcCar.occupiedSeats = {-1};  // NPC driver in driver seat
    backend.vehicles.push_back(npcCar);

    PassengerMod mod(backend);
    InputState kbPress{};
    kbPress.keyboardTriggerPressed = true;

    const EntryResult res = mod.Tick(0.016, true, kbPress);
    assert(res == EntryResult::EnteredSeat);
    assert(backend.unlockCalls == 0);  // Locked vehicles are left to GTA VI's native entry handling
    assert(backend.taskEnterCount == 1);
    assert(backend.lastEnteredVehicle == npcCar.handle);
    assert(backend.lastEnteredSeat == 2);  // nearest free seat = rear-right
    assert(std::fabs(backend.lastEnterSpeed - 1.0f) < 0.01f);  // stationary & close -> Walk

    // Verify auto-shuffle flag was enabled with GTA VI 1.0.2.1 flag ID 51 (not GTA V's 184).
    assert(!backend.configFlagCalls.empty());
    assert(backend.configFlagCalls.back().first == 51);
    assert(backend.configFlagCalls.back().second == true);

    std::printf("[PASS] TestKeyboardEnterAndUnlock\n");
}

void TestAmbientNearbyAndFacedRaycastSelection() {
    MockGta6Backend backend;
    backend.disableClosestVehicle = true;  // Simulate ambient/parked cars missed by GET_CLOSEST_VEHICLE

    // Car A is slightly closer behind the player (2.0m), Car B is directly in front (2.6m, hit by forward raycast).
    MockVehicle carBehind{};
    carBehind.handle = Vehicle{0x1001, 0x2001};
    carBehind.pos = Vec3{0.0f, -2.0f, 0.0f};
    carBehind.localPlayerOffset = Vec3{1.0f, 0.5f, 0.0f};

    MockVehicle carFaced{};
    carFaced.handle = Vehicle{0x3001, 0x4001};
    carFaced.pos = Vec3{0.0f, 2.6f, 0.0f};
    carFaced.localPlayerOffset = Vec3{1.0f, 0.4f, 0.0f};
    carFaced.lockStatus = 2;  // locked NPC car

    backend.vehicles.push_back(carBehind);
    backend.vehicles.push_back(carFaced);
    backend.raycastForwardHit = carFaced.handle;

    PassengerMod mod(backend);
    InputState kb{};
    kb.keyboardTriggerPressed = true;

    assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
    assert(backend.lastEnteredVehicle == carFaced.handle);  // Faced car wins!
    assert(backend.unlockCalls == 0);

    // Car far away (> 3.25m default tight radius) is ignored when not raycast-hit.
    backend.vehicles.clear();
    backend.raycastForwardHit = Entity{};
    MockVehicle carFar{};
    carFar.handle = Vehicle{0x5001, 0x6001};
    carFar.pos = Vec3{0.0f, 5.0f, 0.0f};
    backend.vehicles.push_back(carFar);

    PassengerMod mod2(backend);
    assert(mod2.Tick(0.016, true, kb) == EntryResult::NoVehicleNearby);

    std::printf("[PASS] TestAmbientNearbyAndFacedRaycastSelection\n");
}

void TestHoldYOverridesDriverEntryWithoutAffectingShortTap() {
    MockGta6Backend backend;
    MockVehicle carA{};
    carA.handle = Vehicle{0xC001, 0xD001};
    carA.pos = Vec3{2.5f, 0.0f, 0.0f};
    carA.localPlayerOffset = Vec3{1.0f, 0.4f, 0.0f};
    carA.occupiedSeats = {0};  // front passenger occupied -> should pick rear-right (2)
    backend.vehicles.push_back(carA);

    PassengerMod mod(backend);
    PassengerConfig cfg{};
    cfg.gamepadMode = GamepadMode::HoldY;
    cfg.holdDurationMs = 350;
    mod.SetConfig(cfg);

    // Simulate a short Y tap (200 ms) -> must NOT trigger passenger mod!
    InputState yDown{};
    yDown.padYDown = true;
    for (int i = 0; i < 10; ++i) {
        assert(mod.Tick(0.02, true, yDown) == EntryResult::NoAction);
    }
    assert(backend.taskEnterCount == 0);

    // Release Y.
    assert(mod.Tick(0.02, true, InputState{}) == EntryResult::NoAction);

    // Now simulate holding Y for 360 ms while the game already began driver entry into carA.
    backend.playerGettingIntoVehicle = true;
    backend.enteringVehicle = carA.handle;

    EntryResult holdResult = EntryResult::NoAction;
    for (int i = 0; i < 20; ++i) {  // 20 * 0.02 = 400 ms
        const EntryResult r = mod.Tick(0.02, true, yDown);
        if (r != EntryResult::NoAction) {
            holdResult = r;
        }
    }
    assert(holdResult == EntryResult::EnteredSeat);
    assert(backend.clearTasksCount == 1);      // cancelled driver entry task
    assert(backend.taskEnterCount == 1);       // triggered exactly ONCE despite continuing to hold Y
    assert(backend.lastEnteredVehicle == carA.handle);
    assert(backend.lastEnteredSeat == 2);      // skipped occupied seat 0 -> chose seat 2

    std::printf("[PASS] TestHoldYOverridesDriverEntryWithoutAffectingShortTap\n");
}

void TestDPadLeftAndAutoShuffleCleanup() {
    MockGta6Backend backend;
    MockVehicle car{};
    car.handle = Vehicle{0xE001, 0xF001};
    car.pos = Vec3{2.8f, 0.0f, 0.0f};  // within tight 3.25m radius
    car.speed = 2.0f;                  // moving -> auto speed chooses Run (2.0)
    car.localPlayerOffset = Vec3{1.0f, 0.6f, 0.0f};
    backend.vehicles.push_back(car);

    PassengerMod mod(backend);
    PassengerConfig cfg{};
    cfg.gamepadMode = GamepadMode::DPadLeft;
    mod.SetConfig(cfg);

    InputState dpadLeft{};
    dpadLeft.padDpadLeftDown = true;

    // Fires immediately on first tick and does not re-fire while held.
    assert(mod.Tick(0.016, true, dpadLeft) == EntryResult::EnteredSeat);
    assert(mod.Tick(0.016, true, dpadLeft) == EntryResult::NoAction);
    assert(backend.lastEnteredSeat == 0);
    assert(std::fabs(backend.lastEnterSpeed - 2.0f) < 0.01f);

    // Simulate sitting inside, then exiting -> shuffle flag must reset to false.
    backend.playerInVehicle = true;
    mod.Tick(0.016, true, InputState{});
    backend.playerInVehicle = false;
    backend.playerGettingIntoVehicle = false;
    mod.Tick(0.016, true, InputState{});

    assert(!backend.configFlagCalls.empty());
    assert(backend.configFlagCalls.back().first == natives::kPedConfigFlagPreventAutoShuffle);
    assert(backend.configFlagCalls.back().second == false);

    std::printf("[PASS] TestDPadLeftAndAutoShuffleCleanup\n");
}

void TestSpeedGuards() {
    MockGta6Backend backend;
    MockVehicle car{};
    car.handle = Vehicle{0x9001, 0x9002};
    car.pos = Vec3{2.0f, 0.0f, 0.0f};
    car.lockStatus = 2;  // Locked car is NOT artificially rejected
    car.speed = 20.0f;   // Too fast in animated mode -> rejected; InstantWarp -> allowed.
    backend.vehicles.push_back(car);

    PassengerMod mod(backend);
    PassengerConfig cfg{};
    mod.SetConfig(cfg);

    InputState kb{};
    kb.keyboardTriggerPressed = true;
    assert(mod.Tick(0.016, true, kb) == EntryResult::VehicleTooFast);

    cfg.enterSpeedMode = EnterSpeedMode::InstantWarp;
    mod.SetConfig(cfg);
    assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
    assert(backend.warpCount == 1);

    std::printf("[PASS] TestSpeedGuards\n");
}

void TestCancelBoardingCalmNpcsAndUiPhoneBlock() {
    MockGta6Backend backend;
    backend.hasDriverNpc = true;
    MockVehicle car{};
    car.handle = Vehicle{0x7701, 0x7702};
    car.pos = Vec3{2.2f, 0.0f, 0.0f};
    car.localPlayerOffset = Vec3{1.0f, 0.4f, 0.0f};
    backend.vehicles.push_back(car);

    PassengerMod mod(backend);

    // 1) Blocked while phone is open.
    backend.playerUsingPhone = true;
    InputState kb{};
    kb.keyboardTriggerPressed = true;
    assert(mod.Tick(0.016, true, kb) == EntryResult::NoAction);
    assert(backend.taskEnterCount == 0);
    backend.playerUsingPhone = false;

    // 2) Blocked while Pause/Map UI is open.
    InputState uiKb{};
    uiKb.keyboardTriggerPressed = true;
    uiKb.uiOrMenuBlocked = true;
    assert(mod.Tick(0.016, true, uiKb) == EntryResult::NoAction);
    assert(backend.taskEnterCount == 0);

    // 3) Normal trigger calms NPC driver and uses timeoutMs = -1 (no game warp).
    assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
    assert(backend.lastEnterTimeout == -1);
    assert(backend.calmNonTempTrue >= 1);
    assert(backend.calmLeaveVehFalse >= 1);
    assert(backend.calmKeepTaskTrue >= 1);

    // 4) Pushing left stick after 0.25s grace cancels boarding cleanly & restores NPCs.
    InputState move{};
    move.moveCancelRequested = true;
    assert(mod.Tick(0.10, true, move) == EntryResult::NoAction);  // still in 0.25s grace
    assert(mod.Tick(0.20, true, move) == EntryResult::CancelledBoarding);
    assert(backend.clearTasksCount == 1);
    assert(backend.calmNonTempFalse >= 1);

    // 5) Runaway car auto-cancels before player chases forever.
    assert(mod.Tick(0.50, true, InputState{}) == EntryResult::NoAction);  // expire cooldown
    assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
    backend.vehicles[0].pos = Vec3{20.0f, 0.0f, 0.0f};  // car drove away!
    assert(mod.Tick(0.05, true, InputState{}) == EntryResult::CancelledBoarding);
    assert(backend.clearTasksCount == 2);

    // 6) Friendly mode keeps NPCs reliably calm during a peaceful ride (no premature timer release!),
    //    then immediately wakes full world AI when a real threat (gunshots, police, crash) happens!
    backend.vehicles[0].pos = Vec3{2.2f, 0.0f, 0.0f};
    const int beforeRestoreNonTemp = backend.calmNonTempFalse;
    const int beforeRestoreLeave = backend.calmLeaveVehTrue;
    assert(mod.Tick(0.50, true, InputState{}) == EntryResult::NoAction);
    assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
    assert(backend.driverRelGroup == backend.playerRelGroup);
    backend.playerInVehicle = true;
    // Ride peacefully for 3 seconds -> NPCs MUST stay calm (do not bail out!).
    for (int i = 0; i < 30; ++i) {
        mod.Tick(0.10, true, InputState{});
    }
    assert(backend.calmNonTempFalse == beforeRestoreNonTemp);
    assert(backend.calmLeaveVehTrue == beforeRestoreLeave);
    assert(backend.driverRelGroup == backend.playerRelGroup);

    // Now a gunshot happens nearby -> Friendly NPCs wake up immediately to react to the world!
    backend.bulletNearby = true;
    mod.Tick(0.016, true, InputState{});
    assert(backend.calmNonTempFalse > beforeRestoreNonTemp);
    assert(backend.calmLeaveVehTrue > beforeRestoreLeave);
    assert(backend.driverRelGroup == 0x55667788u);
    backend.bulletNearby = false;

    // Exit vehicle cleanly.
    backend.playerInVehicle = false;
    mod.Tick(0.016, true, InputState{});
    assert(backend.driverRelGroup == 0x55667788u);

    std::printf("[PASS] TestCancelBoardingCalmNpcsAndUiPhoneBlock\n");
}

void TestLockedFrontPassengerDoorNativePrompt() {
    MockGta6Backend backend;
    backend.enableNativeEnterPulse = true;

    MockVehicle lockedCar{};
    lockedCar.handle = Vehicle{0x8801, 0x8802};
    lockedCar.pos = Vec3{2.0f, 0.0f, 0.0f};
    lockedCar.localPlayerOffset = Vec3{1.1f, 0.4f, 0.0f};  // front passenger side (+X, front)
    lockedCar.maxPassengers = 3;
    lockedCar.lockStatus = 7;  // locked parked vehicle
    backend.vehicles.push_back(lockedCar);

    PassengerMod mod(backend);
    InputState kb{};
    kb.keyboardTriggerPressed = true;

    // Should pulse native Enter (so GTA VI tries handle & shows Lockpick/Cloner/Smash menu)
    // instead of skipping straight to TASK_ENTER_VEHICLE, while enabling flag 51 so player stays passenger!
    assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
    assert(backend.nativeEnterPulseCount == 1);
    assert(backend.taskEnterCount == 0);
    assert(!backend.configFlagCalls.empty());
    assert(backend.configFlagCalls.back().first == natives::kPedConfigFlagPreventAutoShuffle);
    assert(backend.configFlagCalls.back().second == true);

    // While player decides on the lockpick/cloner/smash prompt (10s), flag 51 remains active!
    for (int i = 0; i < 20; ++i) {
        mod.Tick(0.50, true, InputState{});
    }
    assert(backend.configFlagCalls.back().first == natives::kPedConfigFlagPreventAutoShuffle);
    assert(backend.configFlagCalls.back().second == true);

    // Occupied locked car does NOT pulse native Enter (uses calm passenger boarding instead).
    MockGta6Backend backendOcc;
    backendOcc.enableNativeEnterPulse = true;
    backendOcc.hasDriverNpc = true;
    MockVehicle lockedOcc = lockedCar;
    lockedOcc.occupiedSeats = {-1};
    backendOcc.vehicles.push_back(lockedOcc);
    PassengerMod modOcc(backendOcc);
    assert(modOcc.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
    assert(backendOcc.nativeEnterPulseCount == 0);
    assert(backendOcc.taskEnterCount == 1);

    std::printf("[PASS] TestLockedFrontPassengerDoorNativePrompt\n");
}

// ---- PengVIn .so ABI Smoke Test -------------------------------------------

static int g_mockConfigRegs = 0;
static int g_mockActionRegs = 0;
static int g_mockLogs = 0;

void MockLog(uintptr_t, pengvin_log_level_t, pengvin_utf8_t) { g_mockLogs++; }
void MockToast(uintptr_t, pengvin_utf8_t, uint32_t) {}
pengvin_action_id_t MockRegAction(uintptr_t, const pengvin_action_desc_t* d) {
    assert(d && d->size == sizeof(pengvin_action_desc_t));
    assert(d->default_key.vk == PENGVIN_VK_G);
    assert(d->default_pad.buttons == PENGVIN_PAD_DPAD_LEFT);
    assert(d->callback != nullptr);
    return static_cast<pengvin_action_id_t>(++g_mockActionRegs);
}
pengvin_config_id_t MockRegBool(uintptr_t, pengvin_utf8_t, pengvin_utf8_t, pengvin_utf8_t, bool, pengvin_config_bool_fn, uintptr_t) {
    return static_cast<pengvin_config_id_t>(++g_mockConfigRegs);
}
pengvin_config_id_t MockRegInt(uintptr_t, pengvin_utf8_t, pengvin_utf8_t, pengvin_utf8_t, int64_t, int64_t, int64_t, int64_t, pengvin_config_int_fn, uintptr_t) {
    return static_cast<pengvin_config_id_t>(++g_mockConfigRegs);
}
pengvin_config_id_t MockRegFloat(uintptr_t, pengvin_utf8_t, pengvin_utf8_t, pengvin_utf8_t, double, double, double, double, pengvin_config_float_fn, uintptr_t) {
    return static_cast<pengvin_config_id_t>(++g_mockConfigRegs);
}
pengvin_config_id_t MockRegChoice(uintptr_t, pengvin_utf8_t, pengvin_utf8_t, pengvin_utf8_t, const pengvin_utf8_t*, size_t, uint32_t, pengvin_config_choice_fn, uintptr_t) {
    return static_cast<pengvin_config_id_t>(++g_mockConfigRegs);
}
bool MockNativeExists(uint64_t) { return false; }
bool MockNativeInvoke(uint64_t, const uint64_t*, size_t, uint64_t*, size_t) { return false; }
bool MockOnScriptThread() { return true; }
bool MockPadState(uint32_t, pengvin_pad_t* out) {
    std::memset(out, 0, sizeof(*out));
    return true;
}

void TestPengVInSharedLibraryAbi(const char* soPath) {
    void* handle = dlopen(soPath, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        std::fprintf(stderr, "dlopen(%s) failed: %s\n", soPath, dlerror());
        assert(false);
    }

    auto entry = reinterpret_cast<pengvin_mod_entry_fn>(dlsym(handle, PENGVIN_MOD_ENTRY_SYMBOL));
    assert(entry != nullptr);

    pengvin_host_api_t host{};
    host.abi_version = PENGVIN_MOD_ABI_VERSION;
    host.size = static_cast<uint32_t>(sizeof(pengvin_host_api_t));
    host.log = MockLog;
    host.toast = MockToast;
    host.actions.register_action = MockRegAction;
    host.config.register_bool = MockRegBool;
    host.config.register_int = MockRegInt;
    host.config.register_float = MockRegFloat;
    host.config.register_choice = MockRegChoice;
    host.natives.exists = MockNativeExists;
    host.natives.invoke = MockNativeInvoke;
    host.natives.on_script_thread = MockOnScriptThread;
    host.input.pad_state = MockPadState;

    pengvin_mod_callbacks_t cbs{};
    cbs.size = static_cast<uint32_t>(sizeof(pengvin_mod_callbacks_t));

    const bool ok = entry(&host, &cbs);
    assert(ok);
    assert(cbs.tick != nullptr);
    assert(cbs.on_gamepad != nullptr);
    assert(cbs.shutdown != nullptr);
    assert(g_mockConfigRegs == 8);
    assert(g_mockActionRegs == 1);
    assert(g_mockLogs >= 1);

    pengvin_pad_t pad{};
    assert(cbs.on_gamepad(cbs.user, 0, true, &pad) == 0u);
    cbs.tick(cbs.user, 1, 0.016, true);
    cbs.shutdown(cbs.user);
    dlclose(handle);

    std::printf("[PASS] TestPengVInSharedLibraryAbi (%s)\n", soPath);
}

}  // namespace

int main(int argc, char** argv) {
    TestSeatPreferenceOrder();
    TestKeyboardEnterAndUnlock();
    TestAmbientNearbyAndFacedRaycastSelection();
    TestHoldYOverridesDriverEntryWithoutAffectingShortTap();
    TestDPadLeftAndAutoShuffleCleanup();
    TestSpeedGuards();
    TestCancelBoardingCalmNpcsAndUiPhoneBlock();
    TestLockedFrontPassengerDoorNativePrompt();

    if (argc >= 2) {
        TestPengVInSharedLibraryAbi(argv[1]);
    }

    std::printf("All Be Passenger tests passed!\n");
    return 0;
}
