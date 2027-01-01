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
#include <tuple>
#include <vector>

using namespace be_passenger;

namespace {

struct MockVehicle {
    Vehicle handle{};
    Vec3 pos{};
    Vec3 localPlayerOffset{};  // returned by GET_OFFSET_FROM_ENTITY_GIVEN_WORLD_COORDS
    float speed = 0.0f;
    int maxPassengers = 3;
    uint64_t modelHash = 0x12345678ull;
    int modelSeats = 0;  // 0 => default to maxPassengers + 1
    bool seatlessVehicle = false;
    int doors = -1;
    bool rearBone = false;
    VehicleKind kind = VehicleKind::Car;
    int lockStatus = 1;
    bool dead = false;
    std::set<int> occupiedSeats;
    std::set<int> warpOnlySeats;
};

class MockGta6Backend final : public INativeBackend {
public:
    Ped playerPed{0x1111, 0x2222};
    Vec3 playerPos{0.0f, 0.0f, 0.0f};
    bool playerDead = false;
    bool playerInVehicle = false;
    bool playerGettingIntoVehicle = false;
    Vehicle enteringVehicle{};
    Vehicle usingVehicle{};
    bool playerRagdoll = false;
    bool playerUsingPhone = false;
    bool gameplayCamRendering = true;
    bool cutsceneActive = false;
    bool failTaskEnterVehicle = false;
    bool failSetPedIntoVehicle = false;
    Ped driverNpc{0xD001, 0xD002};
    bool hasDriverNpc = false;
    Ped frontPassengerNpc{0xD010, 0xD011};
    bool hasFrontPassengerNpc = false;
    bool passengerOutside = false;
    int playerSeat = 0;
    bool driverLeft = false;
    bool reportPlayerInSeat = true;
    bool fullySeated = true;
    Ped jackTarget{};
    int tryingSeat = 0;
    bool missionPassenger = false;
    bool passengerIsPlayer = false;
    bool targetDriverOnTask = false;
    bool failLeave = false;
    bool unreadableSeat = false;
    bool rearOccupied = false;
    Ped rearLeft{0xC001, 0xC002}, rearRight{0xC003, 0xC004};
    std::vector<Ped> exitRequests;
    std::vector<std::string> logs;
    bool logged(const std::string& part) const {
        for (auto& line : logs) if (line.find(part) != std::string::npos) return true;
        return false;
    }
    std::set<int> initialFlags;
    std::set<int> failedReads;
    // Copy both packed VM cells into aligned values before constructing a key.
    static auto flagKey(Ped ped, int id) {
        const uint64_t a = ped.a, b = ped.b;
        return std::tuple{a, b, id};
    }
    std::map<std::tuple<uint64_t, uint64_t, int>, bool> flags;
    int shuffleBlocks = 0;
    bool shufflePressed = false;
    bool playerJacking = false;
    bool driverIsPlayer = false;
    bool flag(Ped ped, int id) const {
        auto it = flags.find(flagKey(ped, id));
        return it == flags.end() ? initialFlags.count(id) != 0 : it->second;
    }
    std::set<uint64_t> missingNatives;
    int damageClears = 0;

    std::vector<MockVehicle> vehicles;
    bool disableClosestVehicle = false;
    Vehicle raycastForwardHit{};
    Vec3 playerForward{0.0f, 1.0f, 0.0f};
    std::vector<uint64_t> managedNearbyBuf;

    // Recorded native actions for assertions.
    int clearTasksCount = 0;
    int entryTaskStatus = 7;
    int ignoredClears = 0;
    bool rejectClear = false;
    std::vector<Ped> clearTasksPeds;
    int taskEnterCount = 0;
    int lastEnterTimeout = 0;
    int lastEnterFlags = 0;
    int getVehiclePedIsUsingCalls = 0;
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
    int calmKeepTaskFalse = 0;
    uint32_t playerRelGroup = 0x11223344u;
    uint32_t driverRelGroup = 0x55667788u;
    int setRelGroupCalls = 0;
    int setRelBetweenGroupsCalls = 0;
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

    bool NativeExists(uint64_t hash) const override { return !missingNatives.count(hash); }

    bool RequestNativeEnterPulse() override {
        if (!enableNativeEnterPulse) return false;
        nativeEnterPulseCount++;
        return true;
    }

    bool ReadMemory(uintptr_t addr, void* out, size_t len) const override {
        const auto start = reinterpret_cast<uintptr_t>(managedNearbyBuf.data());
        const size_t size = managedNearbyBuf.size() * sizeof(uint64_t);
        if (!addr || !out || !len || addr < start || len > size || addr - start > size - len) return false;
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
                setBool(
                    e == playerPed || (hasDriverNpc && e == driverNpc) ||
                    ((hasFrontPassengerNpc || passengerOutside) && e == frontPassengerNpc) || findVeh(e) != nullptr);
                return true;
            }

            case natives::IS_ENTITY_DEAD: {
                assert(argCount == 2);
                const Entity e = UnpackEntity(args);
                if (e == playerPed) {
                    setBool(playerDead);
                } else if (
                    (hasDriverNpc && e == driverNpc) ||
                    ((hasFrontPassengerNpc || passengerOutside) && e == frontPassengerNpc)) {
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

            case natives::GET_VEHICLE_PED_IS_USING:
                assert(argCount == 3);
                assert(args[2] == 0);
                getVehiclePedIsUsingCalls++;
                setEntity(usingVehicle);
                return true;

            case natives::IS_PED_SITTING_IN_VEHICLE:
                assert(argCount == 4 && resultCap == 1);
                if (UnpackEntity(args) == driverNpc) {
                    setBool(hasDriverNpc && !driverLeft && playerSeat != -1 &&
                            !vehicles.empty() && UnpackEntity(args + 2) == vehicles[0].handle);
                } else if (UnpackEntity(args) == frontPassengerNpc) {
                    setBool(hasFrontPassengerNpc && !vehicles.empty() && UnpackEntity(args + 2) == vehicles[0].handle);
                } else {
                    setBool(fullySeated && playerInVehicle && UnpackEntity(args) == playerPed &&
                            UnpackEntity(args + 2) == usingVehicle);
                }
                return true;

            case natives::IS_CONTROL_PRESSED:
                assert(argCount == 2 && resultCap == 1 && args[0] == 0 && args[1] == 0x99B377B8u);
                setBool(shufflePressed);
                return true;
            case natives::DISABLE_CONTROL_ACTION:
                assert(argCount == 3 && !resultCap && args[0] == 0 && args[1] == 0x99B377B8u && args[2] == 1);
                ++shuffleBlocks;
                return true;
            case natives::IS_PED_JACKING:
                assert(argCount == 2 && resultCap == 1 && UnpackEntity(args) == playerPed);
                setBool(playerJacking);
                return true;
            case natives::GET_JACK_TARGET:
                assert(argCount == 2 && resultCap == 2);
                setEntity(jackTarget);
                return true;

            case natives::GET_PED_CONFIG_FLAG:
                assert(argCount == 3 && resultCap == 1);
                if (failedReads.count(static_cast<int>(args[2]))) return false;
                setBool(flag(UnpackEntity(args), static_cast<int>(args[2])));
                return true;

            case natives::GET_SEAT_PED_IS_USING:
                assert(argCount == 2);
                if (UnpackEntity(args) == driverNpc) setInt(-1);
                else if (UnpackEntity(args) == frontPassengerNpc) setInt(0);
                else if (UnpackEntity(args) == rearLeft) setInt(1);
                else if (UnpackEntity(args) == rearRight) setInt(2);
                else setInt(playerInVehicle ? playerSeat : -3);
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
                setBool(false);
                return true;

            case natives::IS_CUTSCENE_ACTIVE:
                setBool(cutsceneActive);
                return true;

            case natives::SET_PED_CONFIG_FLAG:
                assert(argCount == 4);
                if (args[2] == 3 || args[2] == 46) assert(UnpackEntity(args) == driverNpc);
                flags[flagKey(UnpackEntity(args), static_cast<int>(args[2]))] = args[3] != 0;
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
                else calmKeepTaskFalse++;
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
                setRelBetweenGroupsCalls++;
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
                ++damageClears;
                assert(argCount == 2);
                return true;

            case natives::GET_VEHICLE_BODY_HEALTH:
                assert(argCount == 2);
                setFloat(vehicleBodyHealth);
                return true;

            case natives::SET_PED_INTO_VEHICLE: {
                assert(argCount == 5);
                if (failSetPedIntoVehicle) return false;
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

            case natives::GET_SEAT_PED_IS_TRYING_TO_ENTER:
                assert(argCount == 2 && UnpackEntity(args) == playerPed);
                setInt(tryingSeat);
                return true;
            case natives::IS_PED_A_PLAYER:
                assert(argCount == 2);
                setBool((UnpackEntity(args) == driverNpc && driverIsPlayer) ||
                        (UnpackEntity(args) == frontPassengerNpc && passengerIsPlayer));
                return true;
            case natives::IS_ENTITY_A_MISSION_ENTITY:
                assert(argCount == 2 && UnpackEntity(args) == frontPassengerNpc);
                setBool(hash == natives::IS_ENTITY_A_MISSION_ENTITY && missionPassenger);
                return true;
            case natives::TASK_LEAVE_VEHICLE:
                assert(argCount == 9 && UnpackEntity(args) == frontPassengerNpc);
                assert(UnpackEntity(args + 2) == vehicles[0].handle);
                for (int i = 4; i < 9; ++i) assert(!args[i]);
                if (failLeave) return false;
                exitRequests.push_back(UnpackEntity(args));
                return true;
            case natives::IS_THIS_MODEL_A_CAR:
            case natives::IS_THIS_MODEL_A_BIKE:
            case natives::IS_THIS_MODEL_A_BOAT:
            case natives::IS_THIS_MODEL_A_BICYCLE:
                assert(argCount == 1 && resultCap == 1);
                for (auto& mv : vehicles) {
                    if (args[0] != mv.modelHash) continue;
                    setBool((hash == natives::IS_THIS_MODEL_A_CAR && mv.kind == VehicleKind::Car) ||
                            (hash == natives::IS_THIS_MODEL_A_BIKE && mv.kind == VehicleKind::Motorcycle) ||
                            (hash == natives::IS_THIS_MODEL_A_BOAT && mv.kind == VehicleKind::Boat) ||
                            (hash == natives::IS_THIS_MODEL_A_BICYCLE && mv.kind == VehicleKind::Bicycle));
                    return true;
                }
                return false;
            case natives::GET_VEHICLE_CLASS:
                assert(argCount == 2 && resultCap == 1);
                setInt(42);
                return true;
            case natives::DOES_VEHICLE_HAVE_DOOR: {
                assert(argCount == 3 && args[2] < 4);
                auto* mv = findVeh(UnpackEntity(args));
                if (!mv || mv->doors < 0) return false;
                setBool(mv->doors & (1 << args[2]));
                return true;
            }
            case natives::GET_ENTITY_BONE_INDEX_BY_NAME: {
                assert(argCount == 3);
                auto* mv = findVeh(UnpackEntity(args));
                setInt(mv && mv->rearBone ? 12 : -1);
                return true;
            }
            case natives::GET_ENTITY_MODEL: {
                assert(argCount == 2);
                auto* mv = findVeh(UnpackEntity(args));
                if (results && resultCap >= 1) results[0] = mv ? mv->modelHash : 0ull;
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

            case natives::GET_VEHICLE_MODEL_NUMBER_OF_SEATS: {
                assert(argCount == 1);
                const uint64_t hash = args[0];
                int seats = 0;
                for (const auto& mv : vehicles) {
                    if (mv.modelHash == hash) {
                        seats = (mv.modelSeats > 0) ? mv.modelSeats : (mv.maxPassengers + 1);
                        break;
                    }
                }
                setInt(seats);
                return true;
            }

            case natives::IS_VEHICLE_SEAT_FREE: {
                assert(argCount == 3);
                auto* mv = findVeh(UnpackEntity(args));
                const int seat = static_cast<int>(static_cast<int64_t>(args[2]));
                if (!mv) {
                    setBool(false);
                } else if (mv->seatlessVehicle) {
                    setBool(true);  // Seatless vehicles answer true for any seat including 99.
                } else if (seat < -1 || seat >= mv->maxPassengers) {
                    setBool(false);
                } else {
                    setBool(mv->occupiedSeats.count(seat) == 0);
                }
                return true;
            }

            case natives::IS_SEAT_WARP_ONLY: {
                assert(argCount == 3);
                auto* mv = findVeh(UnpackEntity(args));
                const int seat = static_cast<int>(static_cast<int64_t>(args[2]));
                setBool(mv && mv->warpOnlySeats.count(seat) != 0);
                return true;
            }

            case natives::GET_PED_IN_VEHICLE_SEAT: {
                if (unreadableSeat) return false;
                assert(argCount == 3);
                const int seat = static_cast<int>(static_cast<int64_t>(args[2]));
                if (reportPlayerInSeat && playerInVehicle && usingVehicle == UnpackEntity(args) && seat == playerSeat) {
                    setEntity(playerPed);
                } else if (hasDriverNpc && !driverLeft && seat == -1) {
                    setEntity(driverNpc);
                } else if (hasFrontPassengerNpc && seat == 0) {
                    setEntity(frontPassengerNpc);
                } else if (rearOccupied && (seat == 1 || seat == 2)) {
                    setEntity(seat == 1 ? rearLeft : rearRight);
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

            case natives::GET_SCRIPT_TASK_STATUS:
                assert(argCount == 4 && UnpackEntity(args) == playerPed);
                assert(args[2] == 48 && args[3] == 0 && resultCap == 1);
                setInt(entryTaskStatus);
                return true;

            case natives::CLEAR_PED_TASKS:
                assert(argCount == 4 && args[2] == 1 && args[3] == 1);
                clearTasksCount++;
                clearTasksPeds.push_back(UnpackEntity(args));
                if (rejectClear) return false;
                if (ignoredClears > 0) --ignoredClears;
                else entryTaskStatus = 7;
                return true;

            case natives::TASK_ENTER_VEHICLE:
                assert(argCount == 8);
                if (failTaskEnterVehicle) return false;
                entryTaskStatus = 1;
                taskEnterCount++;
                if (targetDriverOnTask) jackTarget = driverNpc;
                lastEnteredVehicle = UnpackEntity(&args[2]);
                lastEnterTimeout = static_cast<int>(static_cast<int64_t>(args[4]));
                lastEnteredSeat = static_cast<int>(static_cast<int64_t>(args[5]));
                lastEnterSpeed = CellToFloat(args[6]);
                lastEnterFlags = static_cast<int>(args[7]);
                return true;

            default:
                return false;
        }
    }

    void Log(LogLevel, const char* message) override { logs.emplace_back(message); }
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

    // Simulate sitting inside, then exiting -> shuffle flag 51 and interrupt flag 44 must reset to false.
    backend.playerInVehicle = true;
    mod.Tick(0.016, true, InputState{});
    backend.playerInVehicle = false;
    backend.playerGettingIntoVehicle = false;
    mod.Tick(0.25, true, InputState{});
    mod.Tick(0.25, true, InputState{});

    auto lastFlagVal = [&](int flagId) -> int {
        int val = -1;
        for (const auto& kv : backend.configFlagCalls) {
            if (kv.first == flagId) val = kv.second ? 1 : 0;
        }
        return val;
    };
    assert(lastFlagVal(natives::kPedConfigFlagPreventAutoShuffle) == 0);
    assert(lastFlagVal(natives::kPedConfigFlagAllowInterruptEntry) == 0);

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
    InputState walking = kb;
    walking.moveCancelRequested = true;
    assert(mod.Tick(0.016, true, walking) == EntryResult::EnteredSeat);
    assert(backend.lastEnterTimeout == -1);
    assert(backend.calmNonTempTrue >= 1);
    assert(backend.calmLeaveVehFalse >= 1);
    assert(backend.calmKeepTaskTrue >= 1);

    // 4) Movement held from the trigger gets a short grace period for release.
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

void TestNoGlobalRelationshipWritesAndKeepTaskRestored() {
    MockGta6Backend backend;
    backend.hasDriverNpc = true;
    MockVehicle car{};
    car.handle = Vehicle{0x6101, 0x6102};
    car.pos = Vec3{2.0f, 0.0f, 0.0f};
    car.localPlayerOffset = Vec3{1.0f, 0.4f, 0.0f};
    car.occupiedSeats = {-1};
    backend.vehicles.push_back(car);

    PassengerMod mod(backend);
    InputState kb{};
    kb.keyboardTriggerPressed = true;

    // 1) Board -> cancel: zero global relationship writes, SetPedKeepTask(false) restored.
    assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
    assert(backend.setRelBetweenGroupsCalls == 0);
    assert(backend.calmKeepTaskTrue == 1);
    assert(backend.driverRelGroup == backend.playerRelGroup);

    InputState cancelMove{};
    cancelMove.moveCancelRequested = true;
    mod.Tick(0.30, true, cancelMove);
    assert(backend.calmKeepTaskFalse == 1);
    assert(backend.driverRelGroup == 0x55667788u);
    assert(backend.setRelBetweenGroupsCalls == 0);

    // 2) Board -> seated -> threat wake: SetPedKeepTask(false) and relationship restored.
    mod.Tick(0.50, true, InputState{});
    assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
    assert(backend.calmKeepTaskTrue >= 2);
    backend.playerInVehicle = true;
    mod.Tick(0.016, true, InputState{});
    backend.bulletNearby = true;
    mod.Tick(0.016, true, InputState{});
    assert(backend.calmKeepTaskFalse == 2);
    assert(backend.driverRelGroup == 0x55667788u);
    assert(backend.setRelBetweenGroupsCalls == 0);
    backend.bulletNearby = false;
    backend.playerInVehicle = false;
    mod.Tick(0.25, true, InputState{});
    mod.Tick(0.25, true, InputState{});

    // 3) Board -> seated -> exit: SetPedKeepTask(false) restored cleanly on exit.
    mod.Tick(0.35, true, InputState{});
    mod.Tick(0.35, true, InputState{});
    assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
    backend.playerInVehicle = true;
    mod.Tick(0.016, true, InputState{});
    backend.playerInVehicle = false;
    mod.Tick(0.25, true, InputState{});
    mod.Tick(0.25, true, InputState{});
    assert(backend.calmKeepTaskFalse == 3);
    assert(backend.driverRelGroup == 0x55667788u);
    assert(backend.setRelBetweenGroupsCalls == 0);

    std::printf("[PASS] TestNoGlobalRelationshipWritesAndKeepTaskRestored\n");
}

void TestLiveDisableAndConfigToggleCleanup() {
    auto lastFlagVal = [](const MockGta6Backend& b, int flagId) -> int {
        int val = -1;
        for (const auto& kv : b.configFlagCalls) {
            if (kv.first == flagId) val = kv.second ? 1 : 0;
        }
        return val;
    };

    // 1) Toggling preventAutoShuffle=false and npcCalmMode=Off mid-ride cleans up immediately.
    {
        MockGta6Backend backend;
        backend.hasDriverNpc = true;
        MockVehicle car{};
        car.handle = Vehicle{0x6201, 0x6202};
        car.pos = Vec3{2.0f, 0.0f, 0.0f};
        car.localPlayerOffset = Vec3{1.0f, 0.4f, 0.0f};
        backend.vehicles.push_back(car);

        PassengerMod mod(backend);
        InputState kb{};
        kb.keyboardTriggerPressed = true;
        assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
        backend.playerInVehicle = true;
        mod.Tick(0.016, true, InputState{});
        assert(lastFlagVal(backend, natives::kPedConfigFlagPreventAutoShuffle) == 1);
        assert(lastFlagVal(backend, natives::kPedConfigFlagAllowInterruptEntry) == 0);
        assert(backend.driverRelGroup == backend.playerRelGroup);

        PassengerConfig cfg = mod.Config();
        cfg.preventAutoShuffle = false;
        mod.SetConfig(cfg);
        mod.Tick(0.016, true, InputState{});
        assert(lastFlagVal(backend, natives::kPedConfigFlagPreventAutoShuffle) == 0);

        cfg.npcCalmMode = NpcCalmMode::Off;
        mod.SetConfig(cfg);
        mod.Tick(0.016, true, InputState{});
        assert(backend.calmNonTempFalse >= 1);
        assert(backend.calmKeepTaskFalse >= 1);
        assert(backend.driverRelGroup == 0x55667788u);
    }

    // 2) Disabling mod mid-ride immediately clears flag 51/44 and releases calmed NPCs.
    {
        MockGta6Backend backend;
        backend.hasDriverNpc = true;
        MockVehicle car{};
        car.handle = Vehicle{0x6301, 0x6302};
        car.pos = Vec3{2.0f, 0.0f, 0.0f};
        car.localPlayerOffset = Vec3{1.0f, 0.4f, 0.0f};
        backend.vehicles.push_back(car);

        PassengerMod mod(backend);
        InputState kb{};
        kb.keyboardTriggerPressed = true;
        assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
        assert(lastFlagVal(backend, natives::kPedConfigFlagPreventAutoShuffle) == 1);
        assert(lastFlagVal(backend, natives::kPedConfigFlagAllowInterruptEntry) == 1);
        assert(backend.driverRelGroup == backend.playerRelGroup);

        PassengerConfig cfg = mod.Config();
        cfg.enabled = false;
        mod.SetConfig(cfg);
        mod.Tick(0.016, true, InputState{});

        assert(lastFlagVal(backend, natives::kPedConfigFlagPreventAutoShuffle) == 0);
        assert(lastFlagVal(backend, natives::kPedConfigFlagAllowInterruptEntry) == 0);
        assert(backend.calmNonTempFalse >= 1);
        assert(backend.calmKeepTaskFalse >= 1);
        assert(backend.driverRelGroup == 0x55667788u);
    }

    std::printf("[PASS] TestLiveDisableAndConfigToggleCleanup\n");
}

void TestStaleSessionPlayerChangeAndFailedTaskEnterRollback() {
    auto lastFlagVal = [](const MockGta6Backend& b, int flagId) -> int {
        int val = -1;
        for (const auto& kv : b.configFlagCalls) {
            if (kv.first == flagId) val = kv.second ? 1 : 0;
        }
        return val;
    };

    // 1) Failed TASK_ENTER_VEHICLE rolls back flags & NPCs, emits no toast, and does not ClearPedTasks later.
    {
        MockGta6Backend backend;
        backend.hasDriverNpc = true;
        backend.failTaskEnterVehicle = true;
        MockVehicle car{};
        car.handle = Vehicle{0x6401, 0x6402};
        car.pos = Vec3{2.0f, 0.0f, 0.0f};
        car.localPlayerOffset = Vec3{1.0f, 0.4f, 0.0f};
        backend.vehicles.push_back(car);

        PassengerMod mod(backend);
        InputState kb{};
        kb.keyboardTriggerPressed = true;
        assert(mod.Tick(0.016, true, kb) == EntryResult::PlayerUnavailable);
        assert(backend.toasts.empty());
        assert(lastFlagVal(backend, natives::kPedConfigFlagPreventAutoShuffle) == 0);
        assert(lastFlagVal(backend, natives::kPedConfigFlagAllowInterruptEntry) == 0);
        assert(backend.calmNonTempFalse >= 1);
        assert(backend.calmKeepTaskFalse >= 1);
        assert(backend.driverRelGroup == 0x55667788u);

        InputState move{};
        move.moveCancelRequested = true;
        assert(mod.Tick(0.50, true, move) == EntryResult::NoAction);
        assert(backend.clearTasksCount == 0);
    }

    // 2) Failed SET_PED_INTO_VEHICLE (InstantWarp) rolls back cleanly.
    {
        MockGta6Backend backend;
        backend.hasDriverNpc = true;
        backend.failSetPedIntoVehicle = true;
        MockVehicle car{};
        car.handle = Vehicle{0x6411, 0x6412};
        car.pos = Vec3{2.0f, 0.0f, 0.0f};
        car.localPlayerOffset = Vec3{1.0f, 0.4f, 0.0f};
        backend.vehicles.push_back(car);

        PassengerMod mod(backend);
        PassengerConfig cfg{};
        cfg.enterSpeedMode = EnterSpeedMode::InstantWarp;
        mod.SetConfig(cfg);
        InputState kb{};
        kb.keyboardTriggerPressed = true;
        assert(mod.Tick(0.016, true, kb) == EntryResult::PlayerUnavailable);
        assert(backend.toasts.empty());
        assert(lastFlagVal(backend, natives::kPedConfigFlagPreventAutoShuffle) == 0);
        assert(backend.driverRelGroup == 0x55667788u);
    }

    // 3) Player handle changes (or readiness drops) mid-boarding -> must NOT ClearPedTasks on the new ped!
    {
        MockGta6Backend backend;
        backend.hasDriverNpc = true;
        MockVehicle car{};
        car.handle = Vehicle{0x6421, 0x6422};
        car.pos = Vec3{2.0f, 0.0f, 0.0f};
        car.localPlayerOffset = Vec3{1.0f, 0.4f, 0.0f};
        backend.vehicles.push_back(car);

        PassengerMod mod(backend);
        InputState kb{};
        kb.keyboardTriggerPressed = true;
        assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);

        // Character switch / reload: playerPed changes and old car disappears.
        backend.playerPed = Ped{0x9999, 0xAAAA};
        backend.vehicles.clear();
        mod.Tick(0.016, true, InputState{});
        assert(backend.clearTasksCount == 0);
        assert(backend.driverRelGroup == 0x55667788u);
    }

    // 4) Cutscene / non-gameplay camera starts mid-boarding -> abandon without ClearPedTasks.
    {
        MockGta6Backend backend;
        MockVehicle car{};
        car.handle = Vehicle{0x6431, 0x6432};
        car.pos = Vec3{2.0f, 0.0f, 0.0f};
        car.localPlayerOffset = Vec3{1.0f, 0.4f, 0.0f};
        backend.vehicles.push_back(car);

        PassengerMod mod(backend);
        InputState kb{};
        kb.keyboardTriggerPressed = true;
        assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);

        backend.gameplayCamRendering = false;
        backend.vehicles.clear();
        mod.Tick(0.016, true, InputState{});
        assert(backend.clearTasksCount == 0);
    }

    std::printf("[PASS] TestStaleSessionPlayerChangeAndFailedTaskEnterRollback\n");
}

void TestFailedRelGroupReadAndReadinessLossCleanup() {
    auto lastFlagVal = [](const MockGta6Backend& b, int flagId) -> int {
        int val = -1;
        for (const auto& kv : b.configFlagCalls) {
            if (kv.first == flagId) val = kv.second ? 1 : 0;
        }
        return val;
    };

    // 1) Failed relationship-group reads (both return 0) must NOT overwrite NPC relationship group.
    {
        MockGta6Backend backend;
        backend.hasDriverNpc = true;
        backend.driverRelGroup = 0u;
        MockVehicle car{};
        car.handle = Vehicle{0x6501, 0x6502};
        car.pos = Vec3{2.0f, 0.0f, 0.0f};
        car.localPlayerOffset = Vec3{1.0f, 0.4f, 0.0f};
        backend.vehicles.push_back(car);

        PassengerMod mod(backend);
        InputState kb{};
        kb.keyboardTriggerPressed = true;
        assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
        assert(backend.setRelGroupCalls == 0);
        assert(backend.driverRelGroup == 0u);
    }

    // 2) Readiness loss (!playerReady) schedules session cleanup on the first ready tick without ClearPedTasks.
    {
        MockGta6Backend backend;
        backend.hasDriverNpc = true;
        MockVehicle car{};
        car.handle = Vehicle{0x6511, 0x6512};
        car.pos = Vec3{2.0f, 0.0f, 0.0f};
        car.localPlayerOffset = Vec3{1.0f, 0.4f, 0.0f};
        backend.vehicles.push_back(car);

        PassengerMod mod(backend);
        InputState kb{};
        kb.keyboardTriggerPressed = true;
        assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
        assert(lastFlagVal(backend, natives::kPedConfigFlagPreventAutoShuffle) == 1);
        assert(lastFlagVal(backend, natives::kPedConfigFlagAllowInterruptEntry) == 1);
        assert(backend.driverRelGroup == backend.playerRelGroup);

        // Readiness drops (transition/reload), original vehicle disappears, same player ped returns on foot.
        mod.Tick(0.016, false, InputState{});
        backend.vehicles.clear();
        backend.playerInVehicle = false;
        backend.playerGettingIntoVehicle = false;

        // First ready tick must immediately clear flags 51/44 and release calmed NPCs without ClearPedTasks.
        mod.Tick(0.016, true, InputState{});
        assert(backend.clearTasksCount == 0);
        assert(lastFlagVal(backend, natives::kPedConfigFlagPreventAutoShuffle) == 0);
        assert(lastFlagVal(backend, natives::kPedConfigFlagAllowInterruptEntry) == 0);
        assert(backend.calmNonTempFalse >= 1);
        assert(backend.calmKeepTaskFalse >= 1);
        assert(backend.driverRelGroup == 0x55667788u);
    }

    // 3) Switching to a different vehicle cleans up the old passenger session immediately.
    {
        MockGta6Backend backend;
        backend.hasDriverNpc = true;
        MockVehicle carA{};
        carA.handle = Vehicle{0x6521, 0x6522};
        carA.pos = Vec3{2.0f, 0.0f, 0.0f};
        carA.localPlayerOffset = Vec3{1.0f, 0.4f, 0.0f};
        MockVehicle carB{};
        carB.handle = Vehicle{0x6531, 0x6532};
        carB.pos = Vec3{3.0f, 0.0f, 0.0f};
        backend.vehicles.push_back(carA);
        backend.vehicles.push_back(carB);

        PassengerMod mod(backend);
        InputState kb{};
        kb.keyboardTriggerPressed = true;
        assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
        backend.playerInVehicle = true;
        backend.usingVehicle = carA.handle;
        mod.Tick(0.016, true, InputState{});
        assert(lastFlagVal(backend, natives::kPedConfigFlagPreventAutoShuffle) == 1);

        // Player is now in a different vehicle -> stale session cleaned up immediately.
        backend.usingVehicle = carB.handle;
        mod.Tick(0.016, true, InputState{});
        assert(lastFlagVal(backend, natives::kPedConfigFlagPreventAutoShuffle) == 0);
        assert(backend.driverRelGroup == 0x55667788u);
    }

    std::printf("[PASS] TestFailedRelGroupReadAndReadinessLossCleanup\n");
}

void TestTwoSeaterAndWarpOnlyNeverPickPhantomRearSeat() {
    // 1) 2-seater where GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS over-reports (2) while
    //    GET_VEHICLE_MODEL_NUMBER_OF_SEATS accurately reports 2 total seats -> ONLY seat 0 exists!
    {
        MockGta6Backend backend;
        MockVehicle coupe{};
        coupe.handle = Vehicle{0x7101, 0x7102};
        coupe.pos = Vec3{2.0f, 0.0f, 0.0f};
        coupe.localPlayerOffset = Vec3{1.1f, -1.2f, 0.0f};  // standing near rear of 2-seater!
        coupe.maxPassengers = 2;  // buggy/over-reported raw maxPassengers
        coupe.modelHash = 0x22220001ull;
        coupe.modelSeats = 2;     // driver + front passenger ONLY
        backend.vehicles.push_back(coupe);

        PassengerMod mod(backend);
        InputState kb{};
        kb.keyboardTriggerPressed = true;
        assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
        assert(backend.lastEnteredSeat == 0);  // Must pick front passenger, NEVER phantom seat 1!
    }

    // 2) 2-seater with front passenger occupied -> returns NoFreePassengerSeat (never phantom rear seat).
    {
        MockGta6Backend backend;
        backend.hasFrontPassengerNpc = true;
        MockVehicle coupe{};
        coupe.handle = Vehicle{0x7111, 0x7112};
        coupe.pos = Vec3{2.0f, 0.0f, 0.0f};
        coupe.localPlayerOffset = Vec3{1.1f, -1.2f, 0.0f};
        coupe.maxPassengers = 3;  // even if rawMaxPass over-reports 3!
        coupe.modelHash = 0x22220002ull;
        coupe.modelSeats = 2;
        backend.vehicles.push_back(coupe);

        PassengerMod mod(backend);
        InputState kb{};
        kb.keyboardTriggerPressed = true;
        assert(mod.Tick(0.016, true, kb) == EntryResult::NoFreePassengerSeat);
        assert(backend.taskEnterCount == 0);
    }

    // 3) 2-door pickup with warp-only rear bed seats: animated mode skips warp-only seats,
    //    while InstantWarp can still enter them.
    {
        MockGta6Backend backend;
        MockVehicle pickup{};
        pickup.handle = Vehicle{0x7121, 0x7122};
        pickup.pos = Vec3{2.0f, 0.0f, 0.0f};
        pickup.localPlayerOffset = Vec3{1.1f, -1.2f, 0.0f};  // near rear bed
        pickup.maxPassengers = 3;
        pickup.modelHash = 0x22220003ull;
        pickup.modelSeats = 4;
        pickup.warpOnlySeats = {1, 2};
        backend.vehicles.push_back(pickup);

        PassengerMod mod(backend);
        InputState kb{};
        kb.keyboardTriggerPressed = true;
        assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
        assert(backend.lastEnteredSeat == 0);  // Skips warp-only bed seats 1 & 2 in animated mode!

        // When front passenger is also occupied, animated mode rejects instead of getting stuck.
        MockGta6Backend backendFull;
        pickup.occupiedSeats = {0};
        backendFull.vehicles.push_back(pickup);
        PassengerMod modFull(backendFull);
        assert(modFull.Tick(0.016, true, kb) == EntryResult::NoFreePassengerSeat);

        // InstantWarp mode can still warp into warp-only bed seat.
        PassengerConfig warpCfg = modFull.Config();
        warpCfg.enterSpeedMode = EnterSpeedMode::InstantWarp;
        modFull.SetConfig(warpCfg);
        assert(modFull.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
        assert(backendFull.warpCount == 1);
        assert(backendFull.lastEnteredSeat == 2);
    }

    // 4) Seatless vehicle (IS_VEHICLE_SEAT_FREE(v, 99) == true) is rejected cleanly.
    {
        MockGta6Backend backend;
        MockVehicle trailer{};
        trailer.handle = Vehicle{0x7131, 0x7132};
        trailer.pos = Vec3{2.0f, 0.0f, 0.0f};
        trailer.seatlessVehicle = true;
        backend.vehicles.push_back(trailer);

        PassengerMod mod(backend);
        InputState kb{};
        kb.keyboardTriggerPressed = true;
        assert(mod.Tick(0.016, true, kb) == EntryResult::NoFreePassengerSeat);
        assert(backend.taskEnterCount == 0);
    }

    std::printf("[PASS] TestTwoSeaterAndWarpOnlyNeverPickPhantomRearSeat\n");
}

void TestStayPassengerHysteresisAnd3CellVehicleUsing() {
    auto lastFlagVal = [](const MockGta6Backend& b, int flagId) -> int {
        int val = -1;
        for (const auto& kv : b.configFlagCalls) {
            if (kv.first == flagId) val = kv.second ? 1 : 0;
        }
        return val;
    };

    MockGta6Backend backend;
    backend.hasDriverNpc = true;
    MockVehicle car{};
    car.handle = Vehicle{0x7201, 0x7202};
    car.pos = Vec3{2.0f, 0.0f, 0.0f};
    car.localPlayerOffset = Vec3{1.0f, 0.4f, 0.0f};
    backend.vehicles.push_back(car);

    PassengerMod mod(backend);
    InputState kb{};
    kb.keyboardTriggerPressed = true;
    assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
    // Keep the existing free car seat request unchanged.
    assert(backend.lastEnterFlags == (1 | 64));

    // Sit inside the car.
    backend.playerInVehicle = true;
    backend.usingVehicle = car.handle;
    mod.Tick(0.016, true, InputState{});
    assert(backend.getVehiclePedIsUsingCalls >= 1);  // Verified 3-cell signature in MockGta6Backend!
    assert(lastFlagVal(backend, natives::kPedConfigFlagPreventAutoShuffle) == 1);
    assert(backend.driverRelGroup == backend.playerRelGroup);

    // 1) Brief 1-frame (or 0.20s) IS_PED_IN_ANY_VEHICLE flicker must NOT drop flag 51 or NPCs!
    backend.playerInVehicle = false;
    mod.Tick(0.10, true, InputState{});
    mod.Tick(0.10, true, InputState{});
    assert(lastFlagVal(backend, natives::kPedConfigFlagPreventAutoShuffle) == 1);
    assert(backend.calmNonTempFalse == 0);
    assert(backend.driverRelGroup == backend.playerRelGroup);

    // Back in vehicle resets exit timer.
    backend.playerInVehicle = true;
    mod.Tick(0.016, true, InputState{});
    assert(lastFlagVal(backend, natives::kPedConfigFlagPreventAutoShuffle) == 1);

    // 2) Brief !playerReady flicker while STILL seated in the same car must NOT drop the ride!
    mod.Tick(0.016, false, InputState{});
    mod.Tick(0.016, true, InputState{});
    assert(lastFlagVal(backend, natives::kPedConfigFlagPreventAutoShuffle) == 1);
    assert(backend.calmNonTempFalse == 0);
    assert(backend.driverRelGroup == backend.playerRelGroup);

    // 3) Genuine sustained on-foot exit (>= 0.45s) cleanly resets flag 51 and restores NPCs.
    backend.playerInVehicle = false;
    mod.Tick(0.25, true, InputState{});
    mod.Tick(0.25, true, InputState{});
    assert(lastFlagVal(backend, natives::kPedConfigFlagPreventAutoShuffle) == 0);
    assert(backend.calmNonTempFalse >= 1);
    assert(backend.calmKeepTaskFalse >= 1);
    assert(backend.driverRelGroup == 0x55667788u);

    std::printf("[PASS] TestStayPassengerHysteresisAnd3CellVehicleUsing\n");
}

void TestFriendlyModePreexistingWantedAndBumpCalibration() {
    // 1) Pre-existing wanted level (1 star) does NOT immediately cancel Friendly mode;
    //    escalating to 2 stars DOES wake NPCs cleanly.
    {
        MockGta6Backend backend;
        backend.hasDriverNpc = true;
        backend.wantedLevel = 1;
        MockVehicle car{};
        car.handle = Vehicle{0x7301, 0x7302};
        car.pos = Vec3{2.0f, 0.0f, 0.0f};
        car.localPlayerOffset = Vec3{1.0f, 0.4f, 0.0f};
        backend.vehicles.push_back(car);

        PassengerMod mod(backend);
        InputState kb{};
        kb.keyboardTriggerPressed = true;
        assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
        backend.playerInVehicle = true;
        backend.usingVehicle = car.handle;

        const int calmTrueBefore = backend.calmNonTempTrue;
        for (int i = 0; i < 15; ++i) {
            mod.Tick(0.10, true, InputState{});
        }
        // NPCs must remain calm, calm flags re-asserted during peaceful ride, zero global rel writes.
        assert(backend.calmNonTempFalse == 0);
        assert(backend.calmNonTempTrue > calmTrueBefore);
        assert(backend.driverRelGroup == backend.playerRelGroup);
        assert(backend.setRelBetweenGroupsCalls == 0);

        // Escalating wanted level (1 -> 2) wakes NPCs immediately!
        backend.wantedLevel = 2;
        mod.Tick(0.016, true, InputState{});
        assert(backend.calmNonTempFalse >= 1);
        assert(backend.calmKeepTaskFalse >= 1);
        assert(backend.driverRelGroup == 0x55667788u);
    }

    // 2) Small entry/curb bump (0.05f body health drop) does NOT false-wake Friendly NPCs;
    //    real crash (> 0.15f drop after 0.50s calibration) DOES wake NPCs.
    {
        MockGta6Backend backend;
        backend.hasDriverNpc = true;
        backend.vehicleBodyHealth = 1.0f;
        MockVehicle car{};
        car.handle = Vehicle{0x7311, 0x7312};
        car.pos = Vec3{2.0f, 0.0f, 0.0f};
        car.localPlayerOffset = Vec3{1.0f, 0.4f, 0.0f};
        backend.vehicles.push_back(car);

        PassengerMod mod(backend);
        InputState kb{};
        kb.keyboardTriggerPressed = true;
        assert(mod.Tick(0.016, true, kb) == EntryResult::EnteredSeat);
        backend.playerInVehicle = true;
        backend.usingVehicle = car.handle;

        // Entry door bump during first 0.50s calibration window -> ignored.
        backend.vehicleBodyHealth = 0.94f;
        for (int i = 0; i < 6; ++i) {
            mod.Tick(0.10, true, InputState{});
        }
        assert(backend.calmNonTempFalse == 0);

        // Minor 0.05f curb scrape after calibration -> still ignored.
        backend.vehicleBodyHealth = 0.89f;
        mod.Tick(0.10, true, InputState{});
        assert(backend.calmNonTempFalse == 0);

        // Significant crash (> 0.15f drop from 0.94f calibrated baseline) -> wakes NPCs!
        backend.vehicleBodyHealth = 0.70f;
        mod.Tick(0.10, true, InputState{});
        assert(backend.calmNonTempFalse >= 1);
        assert(backend.calmKeepTaskFalse >= 1);
        assert(backend.driverRelGroup == 0x55667788u);
    }

    std::printf("[PASS] TestFriendlyModePreexistingWantedAndBumpCalibration\n");
}

struct Ride {
    MockGta6Backend game;
    PassengerMod mod{game};

    Ride() {
        game.hasDriverNpc = true;
        MockVehicle car{};
        car.handle = Vehicle{0x8421, 0x8422};
        car.pos = Vec3{1.5f, 0.0f, 0.0f};
        car.localPlayerOffset = Vec3{1.0f, 0.5f, 0.0f};
        car.occupiedSeats = {-1};
        game.vehicles.push_back(car);
    }
    EntryResult press() { return mod.Tick(0.016, true, InputState{.keyboardTriggerPressed=true}); }
    void sit(int seat = 0) {
        game.playerInVehicle = true;
        game.usingVehicle = game.vehicles[0].handle;
        game.playerSeat = seat;
        mod.Tick(0.016, true, {});
    }
    void advance(int frames) {
        for (int i = 0; i < frames; ++i) mod.Tick(1.0 / 60.0, true, {});
    }
};

void TestApproachTimeoutWithoutDoorTarget() {
    for (int i = 0; i < 3; ++i) {
        Ride r;
        auto& g = r.game;
        g.vehicles.front().localPlayerOffset = {-1, -1, 0};
        if (i == 1) g.missingNatives.insert(natives::GET_SCRIPT_TASK_STATUS);
        assert(r.press() == EntryResult::EnteredSeat && g.lastEnteredSeat == 1);
        assert(!g.enteringVehicle.valid() && !g.playerGettingIntoVehicle && g.lastEnterTimeout == -1);
        if (i == 2) g.entryTaskStatus = 7;  // replaced by unrelated action
        r.advance(410);
        assert(!g.clearTasksCount);
        r.advance(40);
        assert(g.logged("boarding timed out") && !g.warpCount && g.calmKeepTaskFalse == 1);
        assert(!g.flag(g.playerPed, 44) && !g.flag(g.playerPed, 51));
        assert(g.clearTasksCount == (i == 2 ? 0 : 1));
        if (i == 0) assert(g.logged("entry task inactive"));
    }
    std::printf("[PASS] TestApproachTimeoutWithoutDoorTarget\n");
}

void TestApproachMovementAndChase() {
    InputState move{.moveCancelRequested=true};
    Ride tap;
    assert(tap.press() == EntryResult::EnteredSeat);
    assert(tap.mod.Tick(.016, true, move) == EntryResult::CancelledBoarding);
    tap.advance(30);
    assert(tap.game.clearTasksCount == 1 && !tap.game.warpCount);

    Ride walking;
    assert(walking.mod.Tick(.016, true, InputState{.keyboardTriggerPressed=true, .moveCancelRequested=true})
           == EntryResult::EnteredSeat);
    walking.advance(2);
    assert(!walking.game.clearTasksCount);
    assert(walking.mod.Tick(.016, true, move) == EntryResult::CancelledBoarding);

    Ride chase;
    auto& car = chase.game.vehicles[0];
    car.pos.x = 3.0f;
    assert(chase.press() == EntryResult::EnteredSeat);
    car.speed = 3.0f;
    for (int i = 0; i < 90; ++i) {
        car.pos.x += .05f;
        chase.game.playerPos.x += .05f;
        chase.advance(1);
    }
    assert(chase.game.logged("vehicle drove away") && chase.game.clearTasksCount == 1);
    assert(chase.game.entryTaskStatus == 7 && !chase.game.warpCount);
    Ride stationary;
    assert(stationary.press() == EntryResult::EnteredSeat);
    stationary.game.playerPos.x = -2.0f;  // walking around a parked vehicle
    stationary.advance(120);
    assert(!stationary.game.clearTasksCount);
    std::printf("[PASS] TestApproachMovementAndChase\n");
}

void TestBoundedBoardingStop() {
    for (int i = 0; i < 3; ++i) {
        Ride r;
        auto& g = r.game;
        assert(r.press() == EntryResult::EnteredSeat);
        g.ignoredClears = i == 0 ? 1 : i == 1 ? 0 : 10;
        g.rejectClear = i == 1;
        if (i == 1) g.entryTaskStatus = 0;
        assert(r.mod.Tick(.02, true, InputState{.moveCancelRequested=true}) == EntryResult::CancelledBoarding);
        g.rejectClear = false;
        assert(g.clearTasksCount == 1 && g.calmKeepTaskFalse == 1);
        r.advance(4);
        assert(g.clearTasksCount == 1);
        r.advance(90);
        assert(g.clearTasksCount == 2 && g.clearTasksPeds.back() == g.playerPed);
        assert(g.taskEnterCount == 1 && !g.warpCount && g.logged("retry sent"));
        assert(i == 2 ? g.logged("still active after retry") : g.entryTaskStatus == 7);
    }
    std::printf("[PASS] TestBoundedBoardingStop\n");
}

void TestStopDoesNotFollowPlayerTransitions() {
    for (int i = 0; i < 13; ++i) {
        Ride r;
        auto& g = r.game;
        if (i == 11) r.mod.SetBuild1021Verified(false);
        assert(r.press() == EntryResult::EnteredSeat);
        if (i == 12) g.enteringVehicle = g.vehicles[0].handle;
        g.ignoredClears = 1;
        assert(r.mod.Tick(.1, true, InputState{.moveCancelRequested=true}) == EntryResult::CancelledBoarding);
        assert(g.clearTasksCount == 1);
        if (i == 0) g.playerPed = {0xCA, 0xFE};
        if (i == 1) g.enteringVehicle = {0xCA, 0xFE};
        if (i == 2) g.playerInVehicle = true;
        if (i == 3) g.vehicles.clear();
        if (i == 4) g.entryTaskStatus = 7;
        if (i == 5) g.cutsceneActive = true;
        if (i == 6) g.playerRagdoll = true;
        if (i == 7) r.mod.Tick(.02, false, {});
        if (i == 8) r.mod.Tick(.02, true, InputState{.uiOrMenuBlocked=true});
        if (i == 9) r.mod.SetConfig(PassengerConfig{.enabled=false});
        if (i == 10) r.mod.ResetRuntimeState();
        if (i == 12) g.enteringVehicle = {};
        r.advance(25);
        assert(g.clearTasksCount == 1 && !g.warpCount);
    }
    std::printf("[PASS] TestStopDoesNotFollowPlayerTransitions\n");
}

void TestCabinEvidenceAndVehicleLogs() {
    for (auto mode : {SeatSelectionMode::NearestFree, SeatSelectionMode::RearFirst}) {
        for (int doors : {3, 5, 15}) {
            Ride r;
            auto& van = r.game.vehicles.front();
            van.maxPassengers = 6;
            van.modelSeats = 7;
            van.doors = doors;
            if (doors == 15) van.modelHash = 0xFBE64412FD712CE6ull;
            van.localPlayerOffset = {-1.0f, -1.5f, 0.0f};
            PassengerConfig config{};
            config.seatMode = mode;
            r.mod.SetConfig(config);
            assert(r.press() == EntryResult::EnteredSeat);
            assert(r.game.lastEnteredSeat == 0);
            assert(r.game.logged("raw=6 modelSeats=7 maxPass=1"));
            if (doors == 15) assert(r.game.logged("type=van model=0xFBE64412FD712CE6"));
        }
    }
    Ride coupe;
    auto& car = coupe.game.vehicles.front();
    car.doors = 3;
    car.rearBone = true;
    car.localPlayerOffset.y = -1;
    assert(coupe.press() == EntryResult::EnteredSeat && coupe.game.lastEnteredSeat == 2);
    Ride boat;
    boat.game.vehicles[0].kind = VehicleKind::Boat;
    boat.game.vehicles[0].occupiedSeats = {-1, 0, 1, 2};
    assert(boat.press() == EntryResult::NoFreePassengerSeat);
    assert(boat.game.logged("type=boat") && boat.game.logged("result=no accessible free seat"));
    assert(boat.game.exitRequests.empty());
    std::printf("[PASS] TestCabinEvidenceAndVehicleLogs\n");
}

void TestDriverSideAndEarlyInterruption() {
    Ride left;
    left.game.vehicles[0].localPlayerOffset.x = -1;
    assert(left.press() == EntryResult::EnteredSeat);
    assert(left.game.taskEnterCount == 1 && left.game.warpCount == 0 && left.game.lastEnteredSeat == 1);
    assert(!left.game.nativeEnterPulseCount && left.game.exitRequests.empty());
    Ride rear;
    rear.game.vehicles[0].localPlayerOffset = {-1, -1, 0};
    assert(rear.press() == EntryResult::EnteredSeat);
    assert(rear.game.taskEnterCount == 1 && rear.game.lastEnteredSeat == 1);
    Ride moving;
    moving.game.vehicles[0].localPlayerOffset.x = -1;
    moving.game.vehicles[0].speed = 2;
    assert(moving.press() == EntryResult::EnteredSeat);
    assert(!moving.game.warpCount && moving.game.taskEnterCount && moving.game.lastEnteredSeat == 1);
    Ride leftOccupied;
    leftOccupied.game.vehicles[0].localPlayerOffset.x = -1;
    leftOccupied.game.vehicles[0].occupiedSeats.insert(1);
    assert(leftOccupied.press() == EntryResult::EnteredSeat && leftOccupied.game.lastEnteredSeat == 2);
    Ride two;
    two.game.vehicles[0].localPlayerOffset.x = -1;
    two.game.vehicles[0].modelSeats = 2;
    assert(two.press() == EntryResult::EnteredSeat && two.game.lastEnteredSeat == 0);
    assert(!two.game.warpCount && two.game.taskEnterCount == 1);
    Ride missing;
    missing.game.missingNatives.insert(natives::TASK_ENTER_VEHICLE);
    assert(missing.press() == EntryResult::PlayerUnavailable);
    assert(!missing.game.warpCount && missing.game.configFlagCalls.empty());
    for (bool useJackTarget : {false, true}) {
        Ride r;
        PassengerConfig cfg{};
        cfg.preventAutoShuffle = false;
        cfg.npcCalmMode = NpcCalmMode::Off;
        r.mod.SetConfig(cfg);
        assert(r.press() == EntryResult::EnteredSeat && r.game.toasts.empty());
        if (useJackTarget) {
            r.game.driverLeft = true;
            r.game.jackTarget = r.game.driverNpc;
        } else {
            r.game.playerGettingIntoVehicle = true;
            r.game.enteringVehicle = r.game.vehicles[0].handle;
            r.game.tryingSeat = -1;
        }
        assert(r.mod.Tick(0.016, true, {}) == EntryResult::CancelledBoarding);
        assert(r.game.clearTasksCount == 1 && r.game.clearTasksPeds.front() == r.game.playerPed);
        assert(!r.game.warpCount && r.game.toasts.empty());
    }
    Ride bad;
    bad.game.unreadableSeat = true;
    assert(bad.press() == EntryResult::NoFreePassengerSeat && bad.game.exitRequests.empty());
    std::printf("[PASS] TestDriverSideAndEarlyInterruption\n");
}

void TestUnconfirmedPlacementCleanup() {
    Ride r;
    r.mod.SetConfig(PassengerConfig{.enterSpeedMode=EnterSpeedMode::InstantWarp});
    r.game.vehicles[0].localPlayerOffset.x = -1;
    assert(r.press() == EntryResult::EnteredSeat && r.game.warpCount == 1);
    r.advance(90);
    assert(r.game.logged("direct placement unconfirmed"));
    assert(r.game.calmKeepTaskFalse == 1 && r.game.driverRelGroup == 0x55667788u);
    assert(!r.game.clearTasksCount && r.game.toasts.size() == 1);
    assert(r.game.toasts.front().find("Entering") == std::string::npos);
    Ride stale;
    assert(stale.press() == EntryResult::EnteredSeat);
    stale.game.vehicles.clear();
    stale.advance(1);
    assert(!stale.game.clearTasksCount && stale.game.calmKeepTaskFalse == 1);
    std::printf("[PASS] TestUnconfirmedPlacementCleanup\n");
}

void TestMotorcyclePillion() {
    for (int count : {0, 1, 5}) {
        Ride r;
        auto& bike = r.game.vehicles.front();
        bike.kind = VehicleKind::Motorcycle;
        bike.modelSeats = 2;
        bike.maxPassengers = count;
        bike.localPlayerOffset.x = -1;
        // A missing raw slot must still pass the independent free-seat check.
        const auto result = r.press();
        if (count == 0) {
            assert(result == EntryResult::NoFreePassengerSeat && !r.game.warpCount);
            continue;
        }
        assert(result == EntryResult::EnteredSeat);
        assert(r.game.logged("type=motorcycle") && r.game.logged("maxPass=1"));
        assert(r.game.lastEnteredSeat == 0 && !r.game.warpCount && r.game.taskEnterCount == 1);
        assert(!r.game.nativeEnterPulseCount && r.game.toasts.empty());
        r.sit();
        assert(r.game.toasts.size() == 1 && r.game.toasts[0].find("pillion") != std::string::npos);
    }
    for (int scenario = 0; scenario < 4; ++scenario) {
        Ride r;
        auto& bike = r.game.vehicles.front();
        bike.kind = VehicleKind::Motorcycle;
        if (scenario == 0) bike.modelSeats = 1;
        if (scenario == 1) r.game.hasFrontPassengerNpc = true;
        if (scenario == 2) bike.speed = 4;
        if (scenario == 3) bike.pos.x = 3;
        assert(r.press() != EntryResult::EnteredSeat);
        assert(!r.game.warpCount && !r.game.taskEnterCount && r.game.exitRequests.empty());
    }
    Ride limited;
    limited.game.vehicles[0].kind = VehicleKind::Motorcycle;
    limited.game.vehicles[0].warpOnlySeats.insert(0);
    assert(limited.press() == EntryResult::PillionAnimationUnavailable);
    assert(limited.game.logged("pillion animation unsupported") && !limited.game.warpCount);
    limited.mod.SetConfig(PassengerConfig{.enterSpeedMode=EnterSpeedMode::InstantWarp});
    assert(limited.press() == EntryResult::EnteredSeat && limited.game.warpCount == 1);
    std::printf("[PASS] TestMotorcyclePillion\n");
}

struct MarkedMotorcycle : Ride {
    MarkedMotorcycle() {
        auto& bike = game.vehicles[0];
        bike.kind = VehicleKind::Motorcycle;
        bike.modelHash = 0x303FCE14BF767611ull;
        bike.modelSeats = 2;
        bike.maxPassengers = 1;
        bike.warpOnlySeats.insert(0);
    }
};

void TestMarkedMotorcycleEntry() {
    for (auto mode : {EnterSpeedMode::Auto, EnterSpeedMode::Walk, EnterSpeedMode::Run}) {
        MarkedMotorcycle r;
        auto& g = r.game;
        r.mod.SetConfig(PassengerConfig{.enterSpeedMode=mode});
        assert(r.press() == EntryResult::EnteredSeat);
        assert(g.taskEnterCount == 1 && g.lastEnterTimeout == -1 && g.lastEnteredSeat == 0);
        assert(g.lastEnterFlags == (1 | 256 | 16384) && !g.warpCount && g.exitRequests.empty());
        assert(g.logged("animated pillion request") && g.toasts.empty());
        assert(g.flag(g.driverNpc, 3) && g.flag(g.driverNpc, 46));
        g.enteringVehicle = g.vehicles[0].handle;
        g.playerGettingIntoVehicle = true;
        r.advance(10);
        assert(g.toasts.size() == 1 && g.toasts[0].find("pillion") != std::string::npos);
        g.enteringVehicle = {};
        g.playerGettingIntoVehicle = false;
        r.sit();
        r.advance(1800);
        assert(g.logged("bike=1 originalDriver=1") && g.shuffleBlocks == 1801);
        assert(!g.warpCount && !g.clearTasksCount && g.taskEnterCount == 1);
    }
    MarkedMotorcycle direct;
    direct.mod.SetConfig(PassengerConfig{.enterSpeedMode=EnterSpeedMode::InstantWarp});
    assert(direct.press() == EntryResult::EnteredSeat && direct.game.warpCount == 1);
    assert(!direct.game.taskEnterCount);
    std::printf("[PASS] TestMarkedMotorcycleEntry\n");
}

void TestMarkedMotorcycleEligibility() {
    for (int i = 0; i < 13; ++i) {
        MarkedMotorcycle r;
        auto& g = r.game;
        auto& bike = g.vehicles[0];
        if (i == 0) bike.occupiedSeats.insert(0);
        if (i == 1) g.hasFrontPassengerNpc = true;
        if (i == 2) bike.speed = 0.6f;
        if (i == 3) bike.pos.x = 2.6f;
        if (i == 4) bike.modelSeats = 1;
        if (i == 5) r.mod.SetBuild1021Verified(false);
        if (i == 6) g.missingNatives.insert(natives::CLEAR_PED_TASKS);
        if (i == 7) g.missingNatives.insert(natives::GET_JACK_TARGET);
        if (i == 8) g.missingNatives.insert(natives::GET_SEAT_PED_IS_TRYING_TO_ENTER);
        if (i == 9) g.unreadableSeat = true;
        if (i == 10) bike.kind = VehicleKind::Bicycle;
        if (i == 11) bike.kind = VehicleKind::Car;
        if (i == 12) g.missingNatives.insert(natives::GET_ENTITY_SPEED);
        const auto result = r.press();
        assert(result != EntryResult::EnteredSeat && !g.warpCount && !g.taskEnterCount);
        assert(g.configFlagCalls.empty() && g.exitRequests.empty() && !g.calmKeepTaskTrue);
        if (i == 2 || i == 3) assert(result == EntryResult::MotorcycleOutOfReach);
        if (i == 0 || i == 1) assert(result == EntryResult::NoFreePassengerSeat);
    }
    std::printf("[PASS] TestMarkedMotorcycleEligibility\n");
}

void TestMarkedMotorcycleInterruption() {
    for (int i = 0; i < 6; ++i) {
        MarkedMotorcycle r;
        auto& g = r.game;
        if (i == 0) g.failTaskEnterVehicle = true;
        if (i == 1) g.targetDriverOnTask = true;
        const auto start = r.press();
        if (i == 0) assert(start == EntryResult::PlayerUnavailable);
        if (i == 1) assert(start == EntryResult::CancelledBoarding);
        if (i >= 2) assert(start == EntryResult::EnteredSeat);
        if (i == 2) g.driverLeft = true;
        if (i == 3) g.hasFrontPassengerNpc = true;
        if (i == 4) g.entryTaskStatus = 7;
        if (i == 5) r.mod.Tick(.02, true, InputState{.moveCancelRequested=true});
        r.advance(80);
        if (i == 4) {
            assert(g.logged("pillion entry inactive before mount") && g.toasts.size() == 1);
            assert(g.toasts[0] == "Pillion animation unavailable");
        } else assert(g.toasts.empty());
        assert(!g.warpCount && g.exitRequests.empty() && g.calmKeepTaskFalse == 1);
        assert(!g.flag(g.driverNpc, 3) && !g.flag(g.driverNpc, 46));
        assert(!g.flag(g.playerPed, 51) && !g.flag(g.playerPed, 44));
        assert(g.clearTasksCount == (i == 0 || i == 4 ? 0 : 1));
    }
    std::printf("[PASS] TestMarkedMotorcycleInterruption\n");
}

struct FullRide : Ride {
    FullRide() {
        auto& car = game.vehicles[0];
        car.maxPassengers = 6;
        car.modelSeats = 7;
        car.doors = 15;
        car.occupiedSeats = {-1, 0, 1, 2};
        game.rearOccupied = game.hasFrontPassengerNpc = true;
    }
    void vacant() {
        game.vehicles[0].occupiedSeats.erase(0);
        game.hasFrontPassengerNpc = false;
    }
};

struct OccupiedCoupe : Ride {
    OccupiedCoupe() {
        // Layout reported by the Blista in the 1.0.13 field log.
        auto& car = game.vehicles[0];
        car.modelHash = 0x2C2AED8CDC208C27ull;
        car.maxPassengers = 6;
        car.modelSeats = 7;
        car.doors = 5;
        car.occupiedSeats = {-1, 0};
        game.hasFrontPassengerNpc = true;
    }
};

void TestOccupiedCoupePlayerEntry() {
    for (bool reportedTwo : {false, true}) {
        OccupiedCoupe r;
        auto& g = r.game;
        if (reportedTwo) {
            g.vehicles[0].modelSeats = 2;
            g.vehicles[0].maxPassengers = 1;
        }
        g.missingNatives.insert(natives::TASK_LEAVE_VEHICLE);
        assert(r.press() == EntryResult::EnteredSeat);
        assert(g.taskEnterCount == 1 && g.lastEnteredSeat == 0 && g.lastEnterFlags == 5);
        assert((g.lastEnterFlags & 8) == 0); // Warp in the 1.0.14 field test
        assert(!g.warpCount && g.exitRequests.empty() && g.toasts.empty());
        assert(g.logged("player removing front passenger") && g.flag(g.driverNpc, 3));
        assert(g.calmKeepTaskTrue == 1 && !g.flag(g.frontPassengerNpc, 215));
        g.playerGettingIntoVehicle = true;
        g.enteringVehicle = g.vehicles[0].handle;
        g.jackTarget = g.frontPassengerNpc;
        r.advance(30);
        assert(!g.flag(g.frontPassengerNpc, 215) && !g.clearTasksCount);
        g.vehicles[0].occupiedSeats.erase(0);
        g.hasFrontPassengerNpc = false;
        g.passengerOutside = true;
        g.jackTarget = {};
        r.advance(5);
        g.playerGettingIntoVehicle = false;
        r.sit();
        r.advance(90);
        assert(g.logged("seat=0 bike=0 originalDriver=1"));
        assert(g.logged("flags=5 requestToVehicle=") && g.logged("passengerTargetSeen=1"));
        assert(g.flag(g.frontPassengerNpc, 32) && g.flag(g.frontPassengerNpc, 103));
        assert(g.taskEnterCount == 1 && g.exitRequests.empty() && !g.clearTasksCount && !g.warpCount);
        assert(g.toasts.size() == 1 && g.toasts[0].find("Entering") == 0);
        g.playerInVehicle = false;
        r.advance(40);
        assert(!g.flag(g.driverNpc, 3) && !g.flag(g.playerPed, 51));
        assert(g.calmKeepTaskFalse == 1 && !g.setRelBetweenGroupsCalls);
        assert(!g.flag(g.frontPassengerNpc, 32) && !g.flag(g.frontPassengerNpc, 103));
    }
    std::printf("[PASS] TestOccupiedCoupePlayerEntry\n");
}

void TestCargoVanMarkers() {
    for (auto model : {0xFBE64412FD712CE6ull, 0xF1F7FF01F23FE089ull}) {
        for (int scenario = 0; scenario < 5; ++scenario) {
            OccupiedCoupe r;
            auto& g = r.game;
            auto& van = g.vehicles.front();
            van.modelHash = model;
            van.maxPassengers = 3;
            van.modelSeats = 8;
            van.doors = 15;
            van.rearBone = true;
            van.localPlayerOffset = {1, -1, 0};
            if (scenario == 1) {
                van.occupiedSeats.erase(0);
                g.hasFrontPassengerNpc = false;
            }
            if (scenario == 2) {
                van.occupiedSeats = {-1, 0, 1, 2};
                g.rearOccupied = true;
                assert(r.press() == EntryResult::WaitingForPassenger);
                assert(g.logged("maxPass=3") && !g.taskEnterCount);
                continue;
            }
            if (scenario == 3) {
                r.mod.SetConfig(PassengerConfig{.enterSpeedMode=EnterSpeedMode::InstantWarp});
                assert(r.press() == EntryResult::EnteredSeat && g.lastEnteredSeat == 2 && g.warpCount == 1);
                continue;
            }
            if (scenario == 4) {
                g.missionPassenger = true;
                assert(r.press() == EntryResult::NoFreePassengerSeat);
                assert(g.exitRequests.empty() && !g.taskEnterCount && !g.warpCount);
                continue;
            }
            assert(r.press() == EntryResult::EnteredSeat);
            assert(g.logged("type=van") && g.logged("raw=3 modelSeats=8 maxPass=1 doorsMask=15 seat=0"));
            assert(g.lastEnteredSeat == 0 && g.lastEnterFlags == (scenario == 0 ? 5 : 65));
            assert(g.taskEnterCount == 1 && !g.warpCount && g.exitRequests.empty());
        }
    }
    std::printf("[PASS] TestCargoVanMarkers\n");
}

void TestDisplacedPassengerLifetime() {
    for (int scenario = 0; scenario < 9; ++scenario) {
        OccupiedCoupe r;
        auto& g = r.game;
        const Ped npc = g.frontPassengerNpc;
        if (scenario == 1) g.flags[g.flagKey(npc, 32)] = true;
        if (scenario == 2) g.failedReads = {32, 103};
        if (scenario == 3) r.mod.SetConfig(PassengerConfig{.npcCalmMode=NpcCalmMode::Off});
        if (scenario == 4) g.failTaskEnterVehicle = true;
        const auto result = r.press();
        if (scenario == 4) {
            assert(result == EntryResult::PlayerUnavailable);
        } else {
            assert(result == EntryResult::EnteredSeat);
            if (scenario == 2 || scenario == 3) {
                assert(!g.flags.count(g.flagKey(npc, 32)) && !g.flags.count(g.flagKey(npc, 103)));
                continue;
            }
            assert(g.flag(npc, 32) && g.flag(npc, 103) && !g.flag(npc, 215));
            assert(!g.flag(g.driverNpc, 103) && !g.flag(g.playerPed, 103));
            if (scenario == 5) {
                r.mod.SetConfig(PassengerConfig{.npcCalmMode=NpcCalmMode::Off});
                r.advance(1);
                g.jackTarget = g.driverNpc;
                assert(r.mod.Tick(.016, true, {}) == EntryResult::CancelledBoarding);
            } else if (scenario == 6) {
                r.mod.Tick(.016, false, {});
                r.advance(1);
                assert(!g.clearTasksCount);
            } else {
                g.passengerOutside = true;
                g.hasFrontPassengerNpc = false;
                g.vehicles[0].occupiedSeats.erase(0);
                r.sit();
                r.advance(60);
                assert(g.flag(npc, 103));
                if (scenario == 7) g.playerShooting = true;
                else if (scenario == 8) r.mod.SetConfig(PassengerConfig{.enabled=false});
                else r.advance(310);
                r.advance(1);
                assert(!g.clearTasksCount);
            }
        }
        assert(!g.flag(npc, 103) && g.flag(npc, 32) == (scenario == 1));
    }
    std::printf("[PASS] TestDisplacedPassengerLifetime\n");
}

void TestOccupiedCoupeFailClosed() {
    for (int i = 0; i < 10; ++i) {
        OccupiedCoupe r;
        auto& g = r.game;
        if (i == 0) g.vehicles[0].localPlayerOffset.x = -1;
        if (i == 1) g.vehicles[0].speed = 2;
        if (i == 2) g.missionPassenger = true;
        if (i == 3) g.passengerIsPlayer = true;
        if (i == 4) r.mod.SetBuild1021Verified(false);
        if (i == 5) g.missingNatives.insert(natives::GET_JACK_TARGET);
        if (i == 6) g.vehicles[0].warpOnlySeats.insert(0);
        if (i == 7) r.mod.SetConfig(PassengerConfig{.enterSpeedMode=EnterSpeedMode::InstantWarp});
        if (i == 8) g.missingNatives.insert(natives::CLEAR_PED_TASKS);
        if (i == 9) g.hasFrontPassengerNpc = false;
        assert(r.press() == EntryResult::NoFreePassengerSeat);
        assert(!g.taskEnterCount && !g.warpCount && g.exitRequests.empty());
        assert(!g.clearTasksCount && !g.calmKeepTaskTrue && g.configFlagCalls.empty());
    }
    for (int i = 0; i < 7; ++i) {
        OccupiedCoupe r;
        auto& g = r.game;
        if (i == 0) g.targetDriverOnTask = true;
        if (i == 1) g.failTaskEnterVehicle = true;
        auto result = r.press();
        if (i >= 2) {
            assert(result == EntryResult::EnteredSeat);
            if (i == 2) g.frontPassengerNpc = {0xBB, 0xAA};
            if (i == 3) g.missionPassenger = true;
            if (i == 4) g.jackTarget = g.driverNpc;
            if (i == 5) g.driverLeft = true;
            if (i == 6) g.jackTarget = {0xCA, 0xFE};
            result = r.mod.Tick(.016, true, {});
        }
        assert(result == (i == 1 ? EntryResult::PlayerUnavailable : EntryResult::CancelledBoarding));
        assert(g.clearTasksCount == (i == 1 ? 0 : 1));
        if (g.clearTasksCount) assert(g.clearTasksPeds.front() == g.playerPed);
        assert(g.toasts.empty() && !g.warpCount && g.exitRequests.empty());
        assert(!g.flag(g.driverNpc, 3) && !g.flag(g.driverNpc, 46));
        assert(!g.flag(g.playerPed, 51) && !g.flag(g.playerPed, 44));
        assert(g.driverRelGroup == 0x55667788u);
    }
    std::printf("[PASS] TestOccupiedCoupeFailClosed\n");
}

void TestFullVehicleWaitsForVacancy() {
    FullRide r;
    assert(r.press() == EntryResult::WaitingForPassenger);
    assert(r.game.exitRequests.size() == 1 && r.game.exitRequests.front() == r.game.frontPassengerNpc);
    assert(r.game.toasts.size() == 1 && r.game.toasts.front().find("Waiting") == 0);
    r.advance(45);
    assert(!r.game.taskEnterCount && !r.game.warpCount && r.game.configFlagCalls.empty());
    assert(!r.game.calmKeepTaskTrue && !r.game.clearTasksCount);
    r.vacant();
    r.advance(2);
    assert(r.game.taskEnterCount == 1 && r.game.lastEnteredSeat == 0 && r.game.lastEnterFlags == 65);
    assert(r.game.toasts.size() == 1);
    r.sit();
    assert(r.game.toasts.size() == 2 && r.game.toasts.back().find("Entering") == 0);
    assert(!r.game.setRelBetweenGroupsCalls && r.game.exitRequests.size() == 1);
    FullRide free;
    free.game.rearOccupied = false;
    free.game.vehicles[0].occupiedSeats.erase(2);
    assert(free.press() == EntryResult::EnteredSeat && free.game.lastEnteredSeat == 2);
    assert(free.game.exitRequests.empty());
    std::printf("[PASS] TestFullVehicleWaitsForVacancy\n");
}

void TestFullVehicleCancellationAndFailures() {
    for (int i = 0; i < 7; ++i) {
        FullRide r;
        if (i == 0) r.game.missionPassenger = true;
        if (i == 1) r.game.failLeave = true;
        if (i == 2) r.game.vehicles[0].speed = 1;
        if (i == 3) r.game.missingNatives.insert(natives::IS_PED_A_PLAYER);
        if (i == 4) r.game.frontPassengerNpc = r.game.driverNpc;
        if (i == 5) r.game.hasDriverNpc = false;
        if (i == 6) r.game.rearOccupied = false;
        assert(r.press() == EntryResult::NoFreePassengerSeat);
        assert(r.game.exitRequests.empty() && !r.game.taskEnterCount && !r.game.warpCount);
    }
    for (int i = 0; i < 9; ++i) {
        FullRide r;
        assert(r.press() == EntryResult::WaitingForPassenger);
        if (i == 0) r.game.driverLeft = true;
        if (i == 1) r.game.playerPed = {0x9432, 0x335};
        if (i == 2) r.game.vehicles[0].speed = 3;
        if (i == 3) r.advance(370);
        if (i == 4) r.mod.Tick(.02, false, {});
        if (i == 5) r.mod.Tick(.02, true, InputState{.moveCancelRequested=true});
        if (i == 6) r.mod.Tick(.02, true, InputState{.uiOrMenuBlocked=true});
        if (i == 7) r.mod.SetConfig(PassengerConfig{.enabled=false});
        if (i == 8) r.game.frontPassengerNpc = {0x1010, 0x2020};
        r.advance(1);
        r.vacant();
        r.mod.SetConfig(PassengerConfig{});
        r.advance(10);
        assert(r.game.exitRequests.size() == 1 && !r.game.taskEnterCount && !r.game.warpCount);
        assert(!r.game.clearTasksCount && !r.game.calmKeepTaskTrue && r.game.configFlagCalls.empty());
    }
    FullRide failed;
    assert(failed.press() == EntryResult::WaitingForPassenger);
    failed.vacant();
    failed.game.failTaskEnterVehicle = true;
    assert(failed.mod.Tick(.02, true, {}) == EntryResult::PlayerUnavailable);
    assert(failed.game.driverRelGroup == 0x55667788u && failed.game.calmKeepTaskFalse);
    assert(!failed.game.clearTasksCount && failed.game.toasts.size() == 1);
    std::printf("[PASS] TestFullVehicleCancellationAndFailures\n");
}

void TestUncertainCapacityAndFullTarget() {
    Ride empty;
    empty.game.vehicles.clear();
    assert(empty.press() == EntryResult::NoVehicleNearby);
    for (auto mode : {SeatSelectionMode::NearestFree, SeatSelectionMode::RearFirst, SeatSelectionMode::FrontFirst}) {
        Ride r;
        auto& car = r.game.vehicles.front();
        car.localPlayerOffset.y = -1.5f;
        car.maxPassengers = 3;
        r.game.missingNatives.insert(natives::GET_VEHICLE_MODEL_NUMBER_OF_SEATS);
        PassengerConfig cfg{};
        cfg.seatMode = mode;
        r.mod.SetConfig(cfg);
        assert(r.press() == EntryResult::EnteredSeat);
        assert(r.game.lastEnteredSeat == 0);
    }
    Ride full;
    full.game.vehicles[0].modelSeats = 2;
    full.game.vehicles[0].occupiedSeats.insert(0);
    full.game.raycastForwardHit = full.game.vehicles[0].handle;
    MockVehicle other{};
    other.handle = Vehicle{0xAAAA, 0xBBBB};
    other.modelHash = 0x325;
    other.pos = Vec3{1.0f, 0.0f, 0.0f};
    full.game.vehicles.push_back(other);
    assert(full.press() == EntryResult::NoFreePassengerSeat);
    assert(!full.game.taskEnterCount && !full.game.warpCount);
    Ride unreadable;
    unreadable.game.missingNatives.insert(natives::IS_VEHICLE_SEAT_FREE);
    assert(unreadable.press() == EntryResult::NoFreePassengerSeat);
    std::printf("[PASS] TestUncertainCapacityAndFullTarget\n");
}

void TestDriverTakeoverWithoutWarp() {
    Ride approach;
    assert(approach.press() == EntryResult::EnteredSeat);
    approach.game.jackTarget = approach.game.driverNpc;
    assert(approach.mod.Tick(0.02, true, {}) == EntryResult::CancelledBoarding);
    assert(approach.game.clearTasksCount == 1 && approach.game.warpCount == 0);
    assert(approach.game.driverRelGroup == 0x55667788u);

    Ride early;
    assert(early.press() == EntryResult::EnteredSeat);
    early.sit();
    early.game.jackTarget = early.game.driverNpc;
    early.advance(1);
    assert(!early.game.warpCount && early.game.logged("driverTarget=1"));
    assert(!early.game.clearTasksCount);

    Ride r;
    r.game.vehicles[0].localPlayerOffset.y = -1.0f;
    assert(r.press() == EntryResult::EnteredSeat);
    assert(r.game.lastEnteredSeat == 2);
    r.sit(2);
    r.advance(65 * 60);
    assert(!r.game.warpCount && !r.game.calmNonTempFalse);
    r.game.playerSeat = -1;
    r.game.reportPlayerInSeat = false;  // inconsistent seat report
    r.advance(1);
    assert(!r.game.warpCount);
    r.game.reportPlayerInSeat = true;
    r.game.fullySeated = false;
    r.advance(1);
    assert(!r.game.warpCount);
    r.game.fullySeated = true;
    r.mod.Tick(0.05, true, InputState{.uiOrMenuBlocked=true});
    assert(!r.game.warpCount);
    r.advance(1);
    assert(r.game.logged("driver seat confirmed") && !r.game.warpCount);
    assert(r.game.calmKeepTaskFalse == 1 && !r.game.flag(r.game.playerPed, 51));
    r.advance(180);
    assert(!r.game.warpCount && !r.game.clearTasksCount && !r.game.shuffleBlocks);
    std::printf("[PASS] TestDriverTakeoverWithoutWarp\n");
}

void TestFrontAndPillionProtection() {
    for (auto kind : {VehicleKind::Car, VehicleKind::Motorcycle}) {
        Ride r;
        auto& game = r.game;
        game.vehicles[0].kind = kind;
        game.vehicles[0].modelSeats = 2;
        assert(r.press() == EntryResult::EnteredSeat && !game.warpCount);
        assert(game.flag(game.driverNpc, 3) && game.flag(game.driverNpc, 46));
        assert(game.flag(game.playerPed, 51) && !game.shuffleBlocks);
        r.sit();
        r.advance(3600);
        assert(game.shuffleBlocks == 3601 && !game.clearTasksCount && !game.warpCount);
        game.shufflePressed = true;
        game.flags[game.flagKey(game.playerPed, 51)] = false;
        game.flags[game.flagKey(game.driverNpc, 3)] = false;
        r.advance(1);
        assert(game.logged("shuffleInput=1 blocked=1") && game.logged("flag 51 was cleared"));
        assert(game.flag(game.playerPed, 51) && game.flag(game.driverNpc, 3));
        game.playerJacking = true;
        game.fullySeated = false;
        r.advance(1);
        assert(game.logged("in transition") && game.logged("jacking=1"));
        game.jackTarget = game.driverNpc;
        r.advance(1);
        assert(game.logged("driverTarget=1") && !game.warpCount && !game.clearTasksCount);
        game.fullySeated = true;
        const int before = game.shuffleBlocks;
        game.playerUsingPhone = true;
        r.advance(1);
        game.playerUsingPhone = false;
        r.mod.Tick(.02, true, InputState{.uiOrMenuBlocked=true});
        game.cutsceneActive = true;
        r.advance(1);
        game.cutsceneActive = false;
        r.mod.Tick(.02, false, {});
        assert(game.shuffleBlocks == before);
        r.advance(1);
        assert(game.shuffleBlocks == before + 1);
        r.sit(-1);
        assert(game.logged("driver seat confirmed") && !game.warpCount && !game.clearTasksCount);
        assert(!game.flag(game.driverNpc, 3) && !game.flag(game.driverNpc, 46));
        assert(!game.flag(game.playerPed, 51) && game.shuffleBlocks == before + 1);
    }
    std::printf("[PASS] TestFrontAndPillionProtection\n");
}

void TestDriverFlagOwnership() {
    for (int scenario = 0; scenario < 10; ++scenario) {
        Ride r;
        auto& game = r.game;
        game.initialFlags = {46};
        if (scenario == 0) game.failTaskEnterVehicle = true;
        const auto start = r.press();
        if (scenario == 0) {
            assert(start == EntryResult::PlayerUnavailable && !game.clearTasksCount);
        } else {
            assert(start == EntryResult::EnteredSeat && game.flag(game.driverNpc, 3));
            if (scenario == 1) {
                game.jackTarget = game.driverNpc;
            } else {
                r.sit();
                if (scenario == 2) game.driverLeft = true;
                if (scenario == 3) game.playerInVehicle = false;
                if (scenario == 4) r.mod.SetConfig(PassengerConfig{.enabled=false});
                if (scenario == 5) r.mod.SetConfig(PassengerConfig{.preventAutoShuffle=false});
                if (scenario == 6) r.mod.SetConfig(PassengerConfig{.npcCalmMode=NpcCalmMode::Off});
                if (scenario == 7) game.playerShooting = true;
                if (scenario == 8) game.usingVehicle = {456, 457};
                if (scenario == 9) {
                    r.mod.Tick(.02, false, {});
                    game.playerInVehicle = false;
                }
            }
            r.advance(40);
        }
        assert(!game.flag(game.driverNpc, 3) && game.flag(game.driverNpc, 46));
        assert(game.clearTasksCount == (scenario == 1 ? 1 : 0));
        assert(!game.warpCount);
    }
    Ride bad;
    bad.game.failedReads = {3, 46, 51, 44, 32};
    assert(bad.press() == EntryResult::EnteredSeat);
    bad.sit();
    bad.mod.SetConfig(PassengerConfig{.enabled=false});
    bad.advance(1);
    for (auto [id, value] : bad.game.configFlagCalls) assert(!bad.game.failedReads.count(id));
    Ride other;
    other.game.driverIsPlayer = true;
    assert(other.press() == EntryResult::EnteredSeat);
    other.sit();
    assert(!other.game.flag(other.game.driverNpc, 3) && !other.game.flag(other.game.driverNpc, 46));
    assert(!other.game.calmKeepTaskTrue && other.game.driverRelGroup == 0x55667788u);
    std::printf("[PASS] TestDriverFlagOwnership\n");
}

void TestSeatGuardSafety() {
    Ride full;
    full.game.vehicles[0].modelSeats = 2;
    assert(full.press() == EntryResult::EnteredSeat);
    full.sit();
    full.game.hasFrontPassengerNpc = true;
    full.sit(-1);
    full.advance(60);
    assert(!full.game.warpCount && !full.game.clearTasksCount);

    Ride alternate;
    assert(alternate.press() == EntryResult::EnteredSeat);
    alternate.sit();
    alternate.game.hasFrontPassengerNpc = true;
    alternate.sit(-1);
    assert(!alternate.game.warpCount && alternate.game.logged("driver seat confirmed"));

    for (int scenario = 0; scenario < 6; ++scenario) {
        Ride r;
        if (scenario == 0) r.mod.SetBuild1021Verified(false);
        if (scenario == 1) r.game.missingNatives.insert(natives::IS_PED_SITTING_IN_VEHICLE);
        assert(r.press() == EntryResult::EnteredSeat);
        r.sit();
        if (scenario == 2) {
            PassengerConfig cfg{};
            cfg.preventAutoShuffle = false;
            r.mod.SetConfig(cfg);
        }
        if (scenario == 3) r.game.cutsceneActive = true;
        if (scenario == 4) r.game.usingVehicle = Vehicle{0xBB, 0xDD};
        if (scenario == 5) r.game.playerInVehicle = false;
        r.game.playerSeat = -1;
        r.advance(90);
        assert(!r.game.warpCount && !r.game.clearTasksCount);
    }
    for (bool gone : {false, true}) {
        Ride r;
        assert(r.press() == EntryResult::EnteredSeat);
        if (gone) r.game.vehicles.clear();
        else r.game.enteringVehicle = {0xCA, 0xFE};
        r.mod.SetConfig(PassengerConfig{.enabled=false});
        r.advance(1);
        assert(!r.game.clearTasksCount && !r.game.flag(r.game.driverNpc, 3));
    }
    std::printf("[PASS] TestSeatGuardSafety\n");
}

void TestFriendlyRefreshDepartureAndLiveEnable() {
    Ride r;
    r.game.initialFlags = {natives::kPedConfigFlagStayInCarOnJack, natives::kPedConfigFlagPreventAutoShuffle};
    assert(r.press() == EntryResult::EnteredSeat);
    r.advance(150);  // still approaching, beyond the old 1.5 second window
    r.game.driverRelGroup = 0x55667788u;
    int before = r.game.calmNonTempTrue;
    r.advance(1);
    assert(r.game.calmNonTempTrue > before && r.game.driverRelGroup == r.game.playerRelGroup);
    r.sit();
    r.advance(120);
    r.game.driverRelGroup = 0x55667788u;
    r.advance(15);
    assert(r.game.driverRelGroup == r.game.playerRelGroup);
    r.game.driverLeft = true;
    r.advance(15);
    assert(r.game.driverRelGroup == 0x55667788u && r.game.calmKeepTaskFalse == 1);
    before = r.game.calmNonTempTrue;
    r.advance(30);
    assert(before == r.game.calmNonTempTrue);
    r.game.driverLeft = false;
    r.advance(15);
    assert(r.game.driverRelGroup == r.game.playerRelGroup);
    PassengerConfig cfg{};
    cfg.npcCalmMode = NpcCalmMode::Off;
    r.mod.SetConfig(cfg);
    r.advance(1);
    assert(r.game.driverRelGroup == 0x55667788u);
    cfg.npcCalmMode = NpcCalmMode::Friendly;
    r.mod.SetConfig(cfg);
    r.advance(1);
    assert(r.game.driverRelGroup == r.game.playerRelGroup);
    cfg.enabled = false;
    r.mod.SetConfig(cfg);
    r.advance(1);
    for (int flag : r.game.initialFlags) {
        int last = -1;
        for (auto [id, value] : r.game.configFlagCalls) if (flag == id) last = value;
        assert(last == 1);
    }
    assert(!r.game.setRelBetweenGroupsCalls && r.game.driverRelGroup == 0x55667788u);
    std::printf("[PASS] TestFriendlyRefreshDepartureAndLiveEnable\n");
}

void TestFriendlyThreatDuringEntryAndLateDriver() {
    Ride r;
    r.game.hasDriverNpc = false;
    assert(r.press() == EntryResult::EnteredSeat);
    r.advance(120);
    r.game.hasDriverNpc = true;
    r.advance(1);
    assert(r.game.driverRelGroup == r.game.playerRelGroup);
    r.game.wantedLevel = 1;
    r.advance(1);
    assert(r.game.driverRelGroup == 0x55667788u);
    r.game.wantedLevel = 0;
    r.sit();
    r.advance(120);
    assert(r.game.calmNonTempFalse == 1 && r.game.driverRelGroup == 0x55667788u);
    assert(!r.game.setRelBetweenGroupsCalls);

    Ride off;
    PassengerConfig cfg{};
    cfg.npcCalmMode = NpcCalmMode::Off;
    off.mod.SetConfig(cfg);
    assert(off.press() == EntryResult::EnteredSeat);
    off.sit();
    off.advance(120);
    assert(!off.game.damageClears && !off.game.calmNonTempTrue);
    std::printf("[PASS] TestFriendlyThreatDuringEntryAndLateDriver\n");
}

// ---- PengVIn .so ABI Smoke & Integration Tests ----------------------------

struct MockPengVInHostHarness {
    MockGta6Backend game;
    int configRegs = 0;
    int actionRegs = 0;
    int logs = 0;
    pengvin_action_fn actionCallback = nullptr;
    uintptr_t actionUser = 0;
    pengvin_config_bool_fn controllerHoldCb = nullptr;
    uintptr_t controllerHoldUser = 0;
    pengvin_pad_chord_t boundPad{PENGVIN_PAD_DPAD_LEFT};
    pengvin_key_chord_t boundKey{PENGVIN_VK_G, 0};
    pengvin_pad_t livePads[8]{};
    bool padSlotConnected[8]{};
    bool keysDown[256]{};
    bool failNextInjectKeyRelease = false;
    std::vector<std::pair<uint8_t, bool>> injectedKeys;
};

static MockPengVInHostHarness* g_harness = nullptr;

void MockLog(uintptr_t, pengvin_log_level_t, pengvin_utf8_t) {
    if (g_harness) g_harness->logs++;
}
void MockToast(uintptr_t, pengvin_utf8_t, uint32_t) {}
pengvin_action_id_t MockRegAction(uintptr_t, const pengvin_action_desc_t* d) {
    assert(d && d->size == sizeof(pengvin_action_desc_t));
    assert(d->default_key.vk == PENGVIN_VK_G);
    assert(d->default_pad.buttons == PENGVIN_PAD_DPAD_LEFT);
    assert(d->callback != nullptr);
    g_harness->actionCallback = d->callback;
    g_harness->actionUser = d->user;
    return static_cast<pengvin_action_id_t>(++g_harness->actionRegs);
}
bool MockGetBinding(uintptr_t, pengvin_action_id_t, pengvin_key_chord_t* outKey, pengvin_pad_chord_t* outPad) {
    if (outKey) *outKey = g_harness->boundKey;
    if (outPad) *outPad = g_harness->boundPad;
    return true;
}
pengvin_config_id_t MockRegBool(
    uintptr_t, pengvin_utf8_t key, pengvin_utf8_t, pengvin_utf8_t, bool, pengvin_config_bool_fn cb, uintptr_t user) {
    if (key.data && key.len == 15 && std::memcmp(key.data, "controller_hold", 15) == 0) {
        g_harness->controllerHoldCb = cb;
        g_harness->controllerHoldUser = user;
    }
    return static_cast<pengvin_config_id_t>(++g_harness->configRegs);
}
pengvin_config_id_t MockRegInt(uintptr_t, pengvin_utf8_t, pengvin_utf8_t, pengvin_utf8_t, int64_t, int64_t, int64_t, int64_t, pengvin_config_int_fn, uintptr_t) {
    return static_cast<pengvin_config_id_t>(++g_harness->configRegs);
}
pengvin_config_id_t MockRegFloat(uintptr_t, pengvin_utf8_t, pengvin_utf8_t, pengvin_utf8_t, double, double, double, double, pengvin_config_float_fn, uintptr_t) {
    return static_cast<pengvin_config_id_t>(++g_harness->configRegs);
}
pengvin_config_id_t MockRegChoice(uintptr_t, pengvin_utf8_t, pengvin_utf8_t, pengvin_utf8_t, const pengvin_utf8_t*, size_t, uint32_t, pengvin_config_choice_fn, uintptr_t) {
    return static_cast<pengvin_config_id_t>(++g_harness->configRegs);
}
bool MockNativeExists(uint64_t hash) {
    return g_harness ? g_harness->game.NativeExists(hash) : false;
}
bool MockNativeInvoke(uint64_t hash, const uint64_t* args, size_t argCount, uint64_t* res, size_t resCap) {
    return g_harness ? g_harness->game.InvokeNative(hash, args, argCount, res, resCap) : false;
}
bool MockOnScriptThread() { return true; }
bool MockMemRead(uintptr_t addr, uint8_t* out, size_t len) {
    return g_harness ? g_harness->game.ReadMemory(addr, out, len) : false;
}
bool MockPadState(uint32_t slot, pengvin_pad_t* out) {
    if (!g_harness || slot >= 8u || !g_harness->padSlotConnected[slot]) return false;
    *out = g_harness->livePads[slot];
    return true;
}
bool MockIsKeyDown(uint8_t vk) {
    return g_harness ? g_harness->keysDown[vk] : false;
}
bool MockInjectKey(uintptr_t, uint8_t vk, bool down) {
    if (!g_harness) return false;
    if (!down && g_harness->failNextInjectKeyRelease) {
        g_harness->failNextInjectKeyRelease = false;
        return false;
    }
    g_harness->injectedKeys.emplace_back(vk, down);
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

    MockPengVInHostHarness harness;
    g_harness = &harness;

    MockVehicle car{};
    car.handle = Vehicle{0xA101, 0xA102};
    car.pos = Vec3{2.0f, 0.0f, 0.0f};
    car.localPlayerOffset = Vec3{1.1f, 0.4f, 0.0f};
    car.lockStatus = 1;
    harness.game.vehicles.push_back(car);

    pengvin_host_api_t host{};
    host.abi_version = PENGVIN_MOD_ABI_VERSION;
    host.size = static_cast<uint32_t>(sizeof(pengvin_host_api_t));
    host.title_timestamp = 0x6AF783D4u;  // Verified title build 1.0.2.1
    host.log = MockLog;
    host.toast = MockToast;
    host.actions.register_action = MockRegAction;
    host.actions_ext.get_binding = MockGetBinding;
    host.config.register_bool = MockRegBool;
    host.config.register_int = MockRegInt;
    host.config.register_float = MockRegFloat;
    host.config.register_choice = MockRegChoice;
    host.natives.exists = MockNativeExists;
    host.natives.invoke = MockNativeInvoke;
    host.natives.on_script_thread = MockOnScriptThread;
    host.memory.read = MockMemRead;
    host.input.pad_state = MockPadState;
    host.input.is_key_down = MockIsKeyDown;
    host.input_ext.inject_key = MockInjectKey;

    pengvin_mod_callbacks_t cbs{};
    cbs.size = static_cast<uint32_t>(sizeof(pengvin_mod_callbacks_t));

    const bool ok = entry(&host, &cbs);
    assert(ok);
    assert(cbs.tick != nullptr);
    assert(cbs.on_key != nullptr);
    assert(cbs.on_gamepad != nullptr);
    assert(cbs.shutdown != nullptr);
    assert(harness.configRegs == 8);
    assert(harness.actionRegs == 1);
    assert(harness.logs >= 1);
    assert(harness.actionCallback != nullptr);
    assert(harness.controllerHoldCb != nullptr);

    // 1) Post-menu suppression (including the exact boundary tick reaching 0) must drain queued triggers.
    cbs.tick(cbs.user, 1, 0.016, true);
    cbs.tick(cbs.user, 2, 0.25, true);  // triggers 0.40s postMenuSuppressSeconds
    for (int i = 0; i < 19; ++i) {      // 19 * 0.02 = 0.38s -> 0.02s remaining
        cbs.tick(cbs.user, static_cast<uint32_t>(3 + i), 0.02, true);
    }
    cbs.on_key(cbs.user, PENGVIN_VK_G, true, 0, 0);
    harness.actionCallback(harness.actionUser, 1);  // queued during final 20ms of suppression!
    cbs.tick(cbs.user, 22, 0.02, true);             // boundary tick where postMenuSuppressSeconds hits 0
    cbs.tick(cbs.user, 23, 0.02, true);
    assert(harness.game.taskEnterCount == 0);

    // 2) Controller hold mode:
    //    - Quick pad tap released before actionCallback must NOT be mistaken for keyboard!
    //    - Reverse-order chord (LB+X held without host actionCallback) must NOT trigger!
    //    - Valid-order chord (actionCallback while LB+X held) fires after 0.3s hold.
    //    - Rebinding mid-hold immediately disarms.
    //    - Genuine keyboard tap (on_key + actionCallback) fires immediately even with hold enabled!
    harness.controllerHoldCb(harness.controllerHoldUser, 2, true);
    harness.boundPad.buttons = PENGVIN_PAD_LEFT_SHOULDER | PENGVIN_PAD_X;
    harness.padSlotConnected[0] = true;
    harness.livePads[0].buttons = 0u;  // pad already released before actionCallback runs (quick tap!)
    cbs.on_gamepad(cbs.user, 0, true, &harness.livePads[0]);
    harness.actionCallback(harness.actionUser, 1);
    cbs.tick(cbs.user, 40, 0.02, true);
    assert(harness.game.taskEnterCount == 0);  // quick pad tap must NOT bypass hold!

    // Reverse-order chord held without host actionCallback -> must NOT arm or fire!
    harness.livePads[0].buttons = PENGVIN_PAD_LEFT_SHOULDER | PENGVIN_PAD_X;
    for (int i = 0; i < 25; ++i) {
        cbs.tick(cbs.user, static_cast<uint32_t>(50 + i), 0.02, true);
    }
    assert(harness.game.taskEnterCount == 0);

    // Valid-order chord: host fires actionCallback while LB + X is held -> arms hold timer.
    harness.actionCallback(harness.actionUser, 1);
    cbs.tick(cbs.user, 80, 0.02, true);
    assert(harness.game.taskEnterCount == 0);  // still < 0.3s
    // Rebind mid-hold -> must disarm immediately and NOT fire!
    harness.boundPad.buttons = PENGVIN_PAD_DPAD_RIGHT;
    for (int i = 0; i < 20; ++i) {
        cbs.tick(cbs.user, static_cast<uint32_t>(81 + i), 0.02, true);
    }
    assert(harness.game.taskEnterCount == 0);

    // A release and a new valid press between ticks cannot combine two short holds.
    harness.boundPad.buttons = PENGVIN_PAD_LEFT_SHOULDER | PENGVIN_PAD_X;
    harness.actionCallback(harness.actionUser, 1);
    for (int i = 0; i < 10; ++i) cbs.tick(cbs.user, 101, 0.02, true);
    harness.livePads[0].buttons = 0u;
    cbs.on_gamepad(cbs.user, 0, true, &harness.livePads[0]);
    harness.livePads[0].buttons = harness.boundPad.buttons;
    cbs.on_gamepad(cbs.user, 0, true, &harness.livePads[0]);
    harness.actionCallback(harness.actionUser, 1);
    for (int i = 0; i < 10; ++i) cbs.tick(cbs.user, 102, 0.02, true);
    assert(harness.game.taskEnterCount == 0);
    harness.livePads[0].buttons = 0u;
    cbs.on_gamepad(cbs.user, 0, true, &harness.livePads[0]);
    harness.livePads[0].buttons = harness.boundPad.buttons;
    // A reverse-order re-press without a new host action must not revive the timer.
    for (int i = 0; i < 20; ++i) cbs.tick(cbs.user, 103, 0.02, true);
    assert(harness.game.taskEnterCount == 0);

    // Restore LB + X, arm properly, and hold full 0.3s -> fires!
    harness.boundPad.buttons = PENGVIN_PAD_LEFT_SHOULDER | PENGVIN_PAD_X;
    harness.actionCallback(harness.actionUser, 1);
    for (int i = 0; i < 20; ++i) {
        cbs.tick(cbs.user, static_cast<uint32_t>(105 + i), 0.02, true);
    }
    assert(harness.game.taskEnterCount == 1);

    // Clean up session & cooldown, then verify genuine quick keyboard tap STILL fires immediately!
    harness.livePads[0].buttons = 0u;
    harness.game.playerInVehicle = true;
    cbs.tick(cbs.user, 130, 0.02, true);
    harness.game.playerInVehicle = false;
    cbs.tick(cbs.user, 131, 0.02, true);
    for (int i = 0; i < 35; ++i) cbs.tick(cbs.user, static_cast<uint32_t>(132 + i), 0.02, true);

    cbs.on_key(cbs.user, PENGVIN_VK_G, true, 0, 0);
    harness.actionCallback(harness.actionUser, 1);
    cbs.tick(cbs.user, 170, 0.02, true);
    assert(harness.game.taskEnterCount == 2);

    // A diagonal flick entirely between script ticks must survive release.
    auto& flick = harness.livePads[0];
    flick.left_x = flick.left_y = 0.30f;
    cbs.on_gamepad(cbs.user, 0, true, &flick);
    flick.left_x = flick.left_y = 0.0f;
    cbs.on_gamepad(cbs.user, 0, true, &flick);
    cbs.tick(cbs.user, 171, 0.02, true);
    assert(harness.game.clearTasksCount == 1 && harness.game.entryTaskStatus == 7);

    cbs.tick(cbs.user, 172, 0.02, true);
    for (int i = 0; i < 35; ++i) cbs.tick(cbs.user, static_cast<uint32_t>(173 + i), 0.02, true);

    // 3) Triggering slot targeting (noise on slot 1 must NOT steal locked-door Y pulse from slot 0)
    //    + keyboard VK_E fallback after disconnect + retry when VK_E release is transiently rejected!
    harness.controllerHoldCb(harness.controllerHoldUser, 2, false);
    harness.boundPad.buttons = PENGVIN_PAD_DPAD_LEFT;
    harness.game.vehicles[0].lockStatus = 7;  // locked parked car at front passenger door

    harness.padSlotConnected[0] = true;
    harness.padSlotConnected[1] = true;
    pengvin_pad_t pad0{};
    pengvin_pad_t pad1{};
    pad0.buttons = PENGVIN_PAD_DPAD_LEFT;  // slot 0 triggers!
    pad1.buttons = PENGVIN_PAD_A;          // slot 1 has unrelated activity!
    pad1.left_x = 0.9f;
    harness.livePads[0] = pad0;
    harness.livePads[1] = pad1;
    cbs.on_gamepad(cbs.user, 0, true, &pad0);
    cbs.on_gamepad(cbs.user, 1, true, &pad1);
    harness.actionCallback(harness.actionUser, 1);
    cbs.tick(cbs.user, 220, 0.02, true);

    // Next gamepad callbacks: ONLY slot 0 gets PENGVIN_PAD_Y, NOT slot 1!
    pad0.buttons = 0u;
    pad1.buttons = 0u;
    cbs.on_gamepad(cbs.user, 0, true, &pad0);
    cbs.on_gamepad(cbs.user, 1, true, &pad1);
    assert((pad0.buttons & PENGVIN_PAD_Y) != 0u);
    assert((pad1.buttons & PENGVIN_PAD_Y) == 0u);
    assert(harness.injectedKeys.empty());

    // Disconnect BOTH controllers and trigger via keyboard -> must fall back to inject_key(VK_E, true).
    harness.padSlotConnected[0] = false;
    harness.padSlotConnected[1] = false;
    cbs.on_gamepad(cbs.user, 0, false, nullptr);
    cbs.on_gamepad(cbs.user, 1, false, nullptr);
    for (int i = 0; i < 35; ++i) cbs.tick(cbs.user, static_cast<uint32_t>(230 + i), 0.02, true);

    cbs.on_key(cbs.user, PENGVIN_VK_G, true, 0, 0);
    harness.actionCallback(harness.actionUser, 1);
    cbs.tick(cbs.user, 270, 0.02, true);
    assert(harness.injectedKeys.size() == 1);
    assert(harness.injectedKeys[0].first == PENGVIN_VK_E && harness.injectedKeys[0].second == true);

    // Simulate a transiently full host queue rejecting the first VK_E release on pause -> next tick retries!
    harness.failNextInjectKeyRelease = true;
    cbs.tick(cbs.user, 271, 0.02, false);  // !playerReady tries release -> rejected
    assert(harness.injectedKeys.size() == 1);
    cbs.tick(cbs.user, 272, 0.02, false);  // retries release -> succeeds!
    assert(harness.injectedKeys.size() == 2);
    assert(harness.injectedKeys[1].first == PENGVIN_VK_E && harness.injectedKeys[1].second == false);

    cbs.shutdown(cbs.user);

    // 4) Unverified title_timestamp (0) must NOT write build-specific config flags (44/51).
    MockPengVInHostHarness unverifiedHarness;
    g_harness = &unverifiedHarness;
    unverifiedHarness.game.vehicles.push_back(car);
    host.title_timestamp = 0u;
    pengvin_mod_callbacks_t cbs2{};
    cbs2.size = static_cast<uint32_t>(sizeof(pengvin_mod_callbacks_t));
    assert(entry(&host, &cbs2));
    cbs2.on_key(cbs2.user, PENGVIN_VK_G, true, 0, 0);
    unverifiedHarness.actionCallback(unverifiedHarness.actionUser, 1);
    cbs2.tick(cbs2.user, 1, 0.016, true);
    assert(unverifiedHarness.game.taskEnterCount == 1);
    assert(unverifiedHarness.game.configFlagCalls.empty());
    cbs2.shutdown(cbs2.user);

    g_harness = nullptr;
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
    TestApproachTimeoutWithoutDoorTarget();
    TestApproachMovementAndChase();
    TestBoundedBoardingStop();
    TestStopDoesNotFollowPlayerTransitions();
    TestLockedFrontPassengerDoorNativePrompt();
    TestNoGlobalRelationshipWritesAndKeepTaskRestored();
    TestLiveDisableAndConfigToggleCleanup();
    TestStaleSessionPlayerChangeAndFailedTaskEnterRollback();
    TestFailedRelGroupReadAndReadinessLossCleanup();
    TestTwoSeaterAndWarpOnlyNeverPickPhantomRearSeat();
    TestStayPassengerHysteresisAnd3CellVehicleUsing();
    TestFriendlyModePreexistingWantedAndBumpCalibration();
    TestCabinEvidenceAndVehicleLogs();
    TestDriverSideAndEarlyInterruption();
    TestUnconfirmedPlacementCleanup();
    TestMotorcyclePillion();
    TestMarkedMotorcycleEntry();
    TestMarkedMotorcycleEligibility();
    TestMarkedMotorcycleInterruption();
    TestOccupiedCoupePlayerEntry();
    TestOccupiedCoupeFailClosed();
    TestCargoVanMarkers();
    TestDisplacedPassengerLifetime();
    TestFullVehicleWaitsForVacancy();
    TestFullVehicleCancellationAndFailures();
    TestUncertainCapacityAndFullTarget();
    TestDriverTakeoverWithoutWarp();
    TestFrontAndPillionProtection();
    TestDriverFlagOwnership();
    TestSeatGuardSafety();
    TestFriendlyRefreshDepartureAndLiveEnable();
    TestFriendlyThreatDuringEntryAndLateDriver();

    if (argc >= 2) {
        TestPengVInSharedLibraryAbi(argv[1]);
    }

    std::printf("All Be Passenger tests passed!\n");
    return 0;
}
