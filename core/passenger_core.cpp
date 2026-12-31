#include "passenger_core.hpp"

#include <algorithm>
#include <array>
#include <cstdio>

namespace be_passenger {

namespace {

constexpr double kTriggerCooldownSeconds = 0.60;
constexpr double kSessionEnterGraceSeconds = 12.0;
constexpr double kLockedDoorPromptGraceSeconds = 25.0;  // Time to choose lockpick / clone / smash on a locked front door
constexpr double kBoardingCancelGraceSeconds = 0.25;
constexpr double kBoardingMaxChaseSeconds = 7.0;
constexpr float kThreatBulletRadius = 35.0f;
constexpr float kThreatExplosionRadius = 45.0f;
constexpr float kThreatBodyDamageDelta = 0.03f;
constexpr int kEnterTimeoutMs = -1;  // -1 disables RAGE's automatic timeout teleport into fleeing cars!
constexpr int kEnterVehicleFlagsNormal = 1;       // ECF_RESUME_IF_INTERRUPTED
constexpr int kEnterVehicleFlagsDontJack = 1 | 64; // ECF_RESUME_IF_INTERRUPTED | ECF_DONT_JACK_ANYONE
constexpr int kMaxSanePassengers = 16;

// RAGE vehicle search masks covering BOTH occupied NPC traffic (bit 1 = 0x02 NOT set)
// and empty parked/mission/emergency/air/water vehicles.
constexpr std::array<int, 10> kClosestVehicleFlagMasks = {
    0,        // 0x00000: generic closest car/bike (occupied or empty)
    68,       // 0x00044: ambient vehicles WITHOUT empty-only bit (0x02) -> finds occupied NPC traffic!
    69,       // 0x00045: ambient + mission/player vehicles WITHOUT empty-only bit
    125,      // 0x0007D: emergency/police/special vehicles WITHOUT empty-only bit
    70,       // 0x00046: classic parked/empty cars & bikes
    71,       // 0x00047: parked/empty + mission/player vehicles
    127,      // 0x0007F: parked/empty + emergency/police
    0x10045,  // helicopters
    0x20045,  // planes
    0x40045,  // boats
};

const char* SeatDisplayName(int seat) {
    switch (seat) {
        case 0:
            return "front passenger";
        case 1:
            return "rear-left passenger";
        case 2:
            return "rear-right passenger";
        default:
            return "passenger";
    }
}

}  // namespace

PassengerMod::PassengerMod(INativeBackend& backend) : m_backend(backend) {}

void PassengerMod::SetConfig(const PassengerConfig& config) {
    m_config = config;
    if (m_config.holdDurationMs < 100) m_config.holdDurationMs = 100;
    if (m_config.holdDurationMs > 2000) m_config.holdDurationMs = 2000;
    if (m_config.maxSearchDistance < 1.5f) m_config.maxSearchDistance = 1.5f;
    if (m_config.maxSearchDistance > 15.0f) m_config.maxSearchDistance = 15.0f;
    if (m_config.maxVehicleSpeedMps < 1.0f) m_config.maxVehicleSpeedMps = 1.0f;
}

void PassengerMod::ResetRuntimeState() {
    m_yHoldSeconds = 0.0;
    m_yHoldTriggered = false;
    m_dpadLeftHoldSeconds = 0.0;
    m_lbYTriggered = false;
    m_dpadLeftTriggered = false;
    m_cooldownSeconds = 0.0;
    m_boardingActive = false;
    m_boardingVehicle = Vehicle{};
    m_boardingMaxPassengers = 0;
    m_boardingElapsedSeconds = 0.0;
    m_boardingStartDist = 0.0f;
    m_passengerSessionActive = false;
    m_shuffleFlagApplied = false;
    m_interruptFlagApplied = false;
    m_sessionGraceSeconds = 0.0;
    m_sessionPlayerPed = Ped{};
    m_sessionVehicle = Vehicle{};
    m_sessionVehInitialBodyHealth = 1.0f;
    m_npcWorldReactionsBlocked = false;
    m_calmedNpcs.clear();
}

void PassengerMod::ProbeNativesOnce() {
    if (m_caps.probed) return;
    m_caps.probed = true;

    m_caps.playerPedId = m_backend.NativeExists(natives::PLAYER_PED_ID);
    m_caps.getPlayerIndex = m_backend.NativeExists(natives::GET_PLAYER_INDEX);
    m_caps.getPlayerWantedLevel = m_backend.NativeExists(natives::GET_PLAYER_WANTED_LEVEL);
    m_caps.isPlayerFreeAiming = m_backend.NativeExists(natives::IS_PLAYER_FREE_AIMING);
    m_caps.doesEntityExist = m_backend.NativeExists(natives::DOES_ENTITY_EXIST);
    m_caps.getEntityCoords = m_backend.NativeExists(natives::GET_ENTITY_COORDS);
    m_caps.getEntitySpeed = m_backend.NativeExists(natives::GET_ENTITY_SPEED);
    m_caps.getEntityForwardVector = m_backend.NativeExists(natives::GET_ENTITY_FORWARD_VECTOR);
    m_caps.getOffsetFromEntity = m_backend.NativeExists(natives::GET_OFFSET_FROM_ENTITY_GIVEN_WORLD_COORDS);
    m_caps.isEntityDead = m_backend.NativeExists(natives::IS_ENTITY_DEAD);
    m_caps.isEntityAVehicle = m_backend.NativeExists(natives::IS_ENTITY_A_VEHICLE);
    m_caps.hasBeenDamagedByPed = m_backend.NativeExists(natives::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_PED);
    m_caps.hasBeenDamagedByVehicle = m_backend.NativeExists(natives::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE);
    m_caps.clearLastDamage = m_backend.NativeExists(natives::CLEAR_ENTITY_LAST_DAMAGE_ENTITY);
    m_caps.isPedDeadOrDying = m_backend.NativeExists(natives::IS_PED_DEAD_OR_DYING);
    m_caps.isPedInAnyVehicle = m_backend.NativeExists(natives::IS_PED_IN_ANY_VEHICLE);
    m_caps.isPedGettingIntoVehicle = m_backend.NativeExists(natives::IS_PED_GETTING_INTO_A_VEHICLE);
    m_caps.getVehiclePedIsEntering = m_backend.NativeExists(natives::GET_VEHICLE_PED_IS_ENTERING);
    m_caps.getPedNearbyVehicles = m_backend.NativeExists(natives::GET_PED_NEARBY_VEHICLES);
    m_caps.isPedRagdoll = m_backend.NativeExists(natives::IS_PED_RAGDOLL);
    m_caps.isPedShooting = m_backend.NativeExists(natives::IS_PED_SHOOTING);
    m_caps.isPedInCombat = m_backend.NativeExists(natives::IS_PED_IN_COMBAT);
    m_caps.isPedRunningPhoneTask = m_backend.NativeExists(natives::IS_PED_RUNNING_MOBILE_PHONE_TASK);
    m_caps.getPedPhoneState = m_backend.NativeExists(natives::GET_PED_PHONE_STATE);
    m_caps.isPedMobilePhoneActive = m_backend.NativeExists(natives::IS_PED_MOBILE_PHONE_ACTIVE);
    m_caps.getPedBlackboardBool = m_backend.NativeExists(natives::GET_PED_BLACKBOARD_BOOL);
    m_caps.isGameplayCamRendering = m_backend.NativeExists(natives::IS_GAMEPLAY_CAM_RENDERING);
    m_caps.isScreenFadedOut = m_backend.NativeExists(natives::IS_SCREEN_FADED_OUT);
    m_caps.isLoadingScreenActive = m_backend.NativeExists(natives::GET_IS_LOADING_SCREEN_ACTIVE);
    m_caps.isCutsceneActive = m_backend.NativeExists(natives::IS_CUTSCENE_ACTIVE);
    m_caps.setPedConfigFlag = m_backend.NativeExists(natives::SET_PED_CONFIG_FLAG);
    m_caps.setPedCombatAttributes = m_backend.NativeExists(natives::SET_PED_COMBAT_ATTRIBUTES);
    m_caps.setBlockingNonTempEvents = m_backend.NativeExists(natives::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS);
    m_caps.setPedFleeAttributes = m_backend.NativeExists(natives::SET_PED_FLEE_ATTRIBUTES);
    m_caps.setPedKeepTask = m_backend.NativeExists(natives::SET_PED_KEEP_TASK);
    m_caps.getPedRelGroup = m_backend.NativeExists(natives::GET_PED_RELATIONSHIP_GROUP_HASH);
    m_caps.getPedDefaultRelGroup = m_backend.NativeExists(natives::GET_PED_RELATIONSHIP_GROUP_DEFAULT_HASH);
    m_caps.setPedRelGroup = m_backend.NativeExists(natives::SET_PED_RELATIONSHIP_GROUP_HASH);
    m_caps.setPedIntoVehicle = m_backend.NativeExists(natives::SET_PED_INTO_VEHICLE);
    m_caps.isBulletInArea = m_backend.NativeExists(natives::IS_BULLET_IN_AREA);
    m_caps.isExplosionInSphere = m_backend.NativeExists(natives::IS_EXPLOSION_IN_SPHERE);
    m_caps.getVehicleBodyHealth = m_backend.NativeExists(natives::GET_VEHICLE_BODY_HEALTH);
    m_caps.getClosestVehicle = m_backend.NativeExists(natives::GET_CLOSEST_VEHICLE);
    m_caps.getMaxPassengers = m_backend.NativeExists(natives::GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS);
    m_caps.isSeatFree = m_backend.NativeExists(natives::IS_VEHICLE_SEAT_FREE);
    m_caps.getPedInSeat = m_backend.NativeExists(natives::GET_PED_IN_VEHICLE_SEAT);
    m_caps.getDoorLockStatus = m_backend.NativeExists(natives::GET_VEHICLE_DOOR_LOCK_STATUS);
    m_caps.setDoorsLocked = m_backend.NativeExists(natives::SET_VEHICLE_DOORS_LOCKED);
    m_caps.setDoorsLockedForAll = m_backend.NativeExists(natives::SET_VEHICLE_DOORS_LOCKED_FOR_ALL_PLAYERS);
    m_caps.startLosProbe = m_backend.NativeExists(natives::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE);
    m_caps.getShapeTestResult = m_backend.NativeExists(natives::GET_SHAPE_TEST_RESULT);
    m_caps.clearPedTasks = m_backend.NativeExists(natives::CLEAR_PED_TASKS);
    m_caps.taskEnterVehicle = m_backend.NativeExists(natives::TASK_ENTER_VEHICLE);

    char msg[320];
    std::snprintf(
        msg,
        sizeof(msg),
        "BePassenger natives probed: nearbyVeh=%d ray=%d/%d phone=%d/%d threats=%d/%d/%d/%d calm=%d/%d shuffle51=%d",
        m_caps.getPedNearbyVehicles ? 1 : 0,
        m_caps.startLosProbe ? 1 : 0,
        m_caps.getShapeTestResult ? 1 : 0,
        m_caps.isPedRunningPhoneTask ? 1 : 0,
        m_caps.getPedPhoneState ? 1 : 0,
        m_caps.getPlayerWantedLevel ? 1 : 0,
        m_caps.isBulletInArea ? 1 : 0,
        m_caps.isExplosionInSphere ? 1 : 0,
        m_caps.isPedShooting ? 1 : 0,
        m_caps.setBlockingNonTempEvents ? 1 : 0,
        m_caps.setPedCombatAttributes ? 1 : 0,
        m_caps.setPedConfigFlag ? 1 : 0);
    m_backend.Log(LogLevel::Info, msg);
}

bool PassengerMod::EvaluateInputTriggers(double dtSeconds, const InputState& input, bool& outAllowOverride) {
    outAllowOverride = false;

    if (m_cooldownSeconds > 0.0) {
        m_cooldownSeconds = std::max(0.0, m_cooldownSeconds - dtSeconds);
    }

    // Keyboard single-press trigger.
    if (input.keyboardTriggerPressed && m_cooldownSeconds <= 0.0) {
        outAllowOverride = true;
        return true;
    }

    const GamepadMode mode = m_config.gamepadMode;
    if (mode == GamepadMode::Disabled) {
        m_yHoldSeconds = 0.0;
        m_yHoldTriggered = false;
        m_lbYTriggered = false;
        m_dpadLeftTriggered = false;
        return false;
    }

    // Gamepad D-Pad Left (single press, or short hold when requireControllerHold is enabled).
    if (mode == GamepadMode::DPadLeft) {
        if (input.padDpadLeftDown) {
            if (m_config.requireControllerHold) {
                m_dpadLeftHoldSeconds += dtSeconds;
                const double threshold = static_cast<double>(m_config.holdDurationMs) / 1000.0;
                if (!m_dpadLeftTriggered && m_dpadLeftHoldSeconds >= threshold && m_cooldownSeconds <= 0.0) {
                    m_dpadLeftTriggered = true;
                    outAllowOverride = true;
                    return true;
                }
            } else {
                if (!m_dpadLeftTriggered && m_cooldownSeconds <= 0.0) {
                    m_dpadLeftTriggered = true;
                    outAllowOverride = true;
                    return true;
                }
            }
        } else {
            m_dpadLeftHoldSeconds = 0.0;
            m_dpadLeftTriggered = false;
        }
        return false;
    }
    m_dpadLeftHoldSeconds = 0.0;
    m_dpadLeftTriggered = false;

    // Gamepad LB + Y (instant chord).
    if (mode == GamepadMode::LbPlusY) {
        if (input.padLbDown && input.padYDown) {
            if (!m_lbYTriggered && m_cooldownSeconds <= 0.0) {
                m_lbYTriggered = true;
                outAllowOverride = true;
                return true;
            }
        } else {
            m_lbYTriggered = false;
        }
        return false;
    }
    m_lbYTriggered = false;

    // Gamepad Hold Y / Triangle.
    if (mode == GamepadMode::HoldY) {
        if (input.padYDown) {
            m_yHoldSeconds += dtSeconds;
            const double threshold = static_cast<double>(m_config.holdDurationMs) / 1000.0;
            if (!m_yHoldTriggered && m_yHoldSeconds >= threshold && m_cooldownSeconds <= 0.0) {
                m_yHoldTriggered = true;
                outAllowOverride = true;
                return true;
            }
        } else {
            m_yHoldSeconds = 0.0;
            m_yHoldTriggered = false;
        }
    } else {
        m_yHoldSeconds = 0.0;
        m_yHoldTriggered = false;
    }

    return false;
}

void PassengerMod::CalmVehicleOccupants(Ped playerPed, Vehicle veh, int maxPassengers) {
    if (m_config.npcCalmMode == NpcCalmMode::Off || !veh.valid() || !m_caps.getPedInSeat) return;

    const int seatLimit = std::min(std::max(maxPassengers, 1), kMaxSanePassengers);
    const uint32_t playerRelGroup =
        (m_caps.getPedRelGroup && playerPed.valid()) ? GetPedRelationshipGroupHash(playerPed) : 0u;
    int newlyCalmed = 0;

    // Seat -1 = driver, seats 0..seatLimit-1 = passengers.
    for (int seat = -1; seat < seatLimit; ++seat) {
        const Ped npc = GetPedInSeat(veh, seat);
        if (!npc.valid() || npc == playerPed || !DoesEntityExist(npc) || IsEntityDead(npc)) {
            continue;
        }

        const bool alreadyTracked = std::any_of(
            m_calmedNpcs.begin(),
            m_calmedNpcs.end(),
            [&](const CalmedNpc& c) { return c.ped == npc; });

        uint32_t origRelGroup = 0u;
        bool relChanged = false;
        if (!alreadyTracked && playerRelGroup != 0u && m_caps.setPedRelGroup) {
            if (m_caps.getPedRelGroup) {
                origRelGroup = GetPedRelationshipGroupHash(npc);
            }
            if (origRelGroup == 0u && m_caps.getPedDefaultRelGroup) {
                origRelGroup = GetPedDefaultRelationshipGroupHash(npc);
            }
            if (origRelGroup != playerRelGroup) {
                SetPedRelationshipGroupHash(npc, playerRelGroup);
                relChanged = true;
            }
        }

        if (m_build1021Verified && m_caps.setPedConfigFlag) {
            SetPedConfigFlag(npc, natives::kPedConfigFlagPreventJackReaction, true);
            SetPedConfigFlag(npc, natives::kPedConfigFlagPreventDraggedThreat, true);
            SetPedConfigFlag(npc, natives::kPedConfigFlagStayInCarOnJack, true);
        }
        if (m_caps.setBlockingNonTempEvents) {
            SetBlockingOfNonTemporaryEvents(npc, true);
        }
        if (m_build1021Verified && m_caps.setPedCombatAttributes) {
            SetPedCombatAttributes(npc, natives::kCombatAttrLeaveVehicles, false);
        }
        if (m_caps.setPedKeepTask) {
            SetPedKeepTask(npc, true);
        }

        if (!alreadyTracked) {
            m_calmedNpcs.push_back(CalmedNpc{npc, origRelGroup, relChanged});
            newlyCalmed++;
        }
    }

    if (!m_calmedNpcs.empty()) {
        m_npcWorldReactionsBlocked = true;
    }

    if (newlyCalmed > 0) {
        char msg[160];
        std::snprintf(
            msg,
            sizeof(msg),
            "Calmed %d vehicle NPC(s) (mode=%u, playerRel=0x%08X)",
            newlyCalmed,
            static_cast<unsigned>(m_config.npcCalmMode),
            playerRelGroup);
        m_backend.Log(LogLevel::Info, msg);
    }
}

bool PassengerMod::DetectWorldThreatForFriendlyNpcs(Ped playerPed, const char*& outReason) const {
    outReason = nullptr;
    if (!playerPed.valid() || !DoesEntityExist(playerPed)) return false;

    // 1) Police / wanted level active.
    if (m_caps.getPlayerWantedLevel && GetPlayerWantedLevel(playerPed) > 0) {
        outReason = "wanted level / police";
        return true;
    }

    // 2) Player shooting or aiming a weapon.
    if (m_caps.isPedShooting && IsPedShooting(playerPed)) {
        outReason = "player shooting";
        return true;
    }
    if (m_caps.getPlayerIndex && m_caps.isPlayerFreeAiming) {
        const int idx = GetPlayerIndex();
        if (IsPlayerFreeAiming(idx)) {
            outReason = "player aiming weapon";
            return true;
        }
    }

    // 3) Gunshots or explosions near the vehicle.
    const Vec3 checkPos =
        (m_sessionVehicle.valid() && DoesEntityExist(m_sessionVehicle))
            ? GetEntityCoords(m_sessionVehicle)
            : GetEntityCoords(playerPed);
    if (m_caps.isBulletInArea && IsBulletInArea(checkPos, kThreatBulletRadius)) {
        outReason = "gunshot nearby";
        return true;
    }
    if (m_caps.isExplosionInSphere && IsExplosionInSphere(checkPos, kThreatExplosionRadius)) {
        outReason = "explosion nearby";
        return true;
    }

    // 4) Vehicle or occupants harmed / significant crash.
    if (m_sessionVehicle.valid() && DoesEntityExist(m_sessionVehicle)) {
        if (m_caps.hasBeenDamagedByPed && HasEntityBeenDamagedByPed(m_sessionVehicle)) {
            outReason = "vehicle attacked by ped";
            return true;
        }
        if (m_caps.getVehicleBodyHealth) {
            const float curHealth = GetVehicleBodyHealth(m_sessionVehicle);
            if (curHealth + kThreatBodyDamageDelta < m_sessionVehInitialBodyHealth) {
                outReason = "vehicle damaged / crash";
                return true;
            }
        }
    }

    for (const CalmedNpc& entry : m_calmedNpcs) {
        if (entry.ped.valid() && DoesEntityExist(entry.ped)) {
            if (m_caps.hasBeenDamagedByPed && HasEntityBeenDamagedByPed(entry.ped)) {
                outReason = "occupant harmed";
                return true;
            }
        }
    }

    return false;
}

void PassengerMod::RestoreSingleNpc(const CalmedNpc& entry) {
    const Ped& npc = entry.ped;
    if (!npc.valid() || !DoesEntityExist(npc) || IsEntityDead(npc)) {
        return;
    }
    if (m_caps.setBlockingNonTempEvents) {
        SetBlockingOfNonTemporaryEvents(npc, false);
    }
    if (m_caps.setPedKeepTask) {
        SetPedKeepTask(npc, false);
    }
    if (m_build1021Verified && m_caps.setPedCombatAttributes) {
        SetPedCombatAttributes(npc, natives::kCombatAttrLeaveVehicles, true);
    }
    if (m_build1021Verified && m_caps.setPedConfigFlag) {
        SetPedConfigFlag(npc, natives::kPedConfigFlagPreventJackReaction, false);
        SetPedConfigFlag(npc, natives::kPedConfigFlagPreventDraggedThreat, false);
        SetPedConfigFlag(npc, natives::kPedConfigFlagStayInCarOnJack, false);
    }
    if (entry.relGroupChanged && entry.originalRelGroup != 0u && m_caps.setPedRelGroup) {
        SetPedRelationshipGroupHash(npc, entry.originalRelGroup);
    }
}

void PassengerMod::RestoreNpcWorldReactions(const char* reason) {
    if (!m_npcWorldReactionsBlocked) return;
    if (m_config.npcCalmMode == NpcCalmMode::IgnoreEverything) {
        return;  // User explicitly chose full ignore mode until exit.
    }
    for (const CalmedNpc& entry : m_calmedNpcs) {
        RestoreSingleNpc(entry);
    }
    m_npcWorldReactionsBlocked = false;
    m_calmedNpcs.clear();

    char msg[160];
    std::snprintf(msg, sizeof(msg), "Woke vehicle NPCs for world threat (%s)", reason ? reason : "threat");
    m_backend.Log(LogLevel::Info, msg);
}

void PassengerMod::ReleaseCalmedNpcs() {
    for (const CalmedNpc& entry : m_calmedNpcs) {
        RestoreSingleNpc(entry);
    }
    m_npcWorldReactionsBlocked = false;
    m_calmedNpcs.clear();
}

void PassengerMod::ClearPlayerFlags(Ped ped, bool clearShuffle, bool clearInterrupt) {
    if (!m_build1021Verified || !m_caps.setPedConfigFlag) {
        if (clearShuffle) m_shuffleFlagApplied = false;
        if (clearInterrupt) m_interruptFlagApplied = false;
        return;
    }

    const Ped target = m_sessionPlayerPed.valid() ? m_sessionPlayerPed : ped;
    const bool targetExists = target.valid() && DoesEntityExist(target);

    if (clearShuffle && m_shuffleFlagApplied) {
        if (targetExists) {
            SetPedConfigFlag(target, natives::kPedConfigFlagPreventAutoShuffle, false);
        }
        m_shuffleFlagApplied = false;
    }
    if (clearInterrupt && m_interruptFlagApplied) {
        if (targetExists) {
            SetPedConfigFlag(target, natives::kPedConfigFlagAllowInterruptEntry, false);
        }
        m_interruptFlagApplied = false;
    }
}

void PassengerMod::CleanupSession(Ped currentPlayerPed, bool cancelTasksIfBoarding, const char* reason) {
    const bool samePed =
        currentPlayerPed.valid() &&
        (!m_sessionPlayerPed.valid() || currentPlayerPed == m_sessionPlayerPed);
    const bool inGameplay =
        (!m_caps.isGameplayCamRendering || IsGameplayCamRendering()) &&
        (!m_caps.isCutsceneActive || !IsCutsceneActive());

    if (cancelTasksIfBoarding && m_boardingActive && samePed && inGameplay &&
        DoesEntityExist(currentPlayerPed) && !IsPedInAnyVehicle(currentPlayerPed)) {
        if (m_caps.clearPedTasks) {
            ClearPedTasks(currentPlayerPed);
        }
    }

    ClearPlayerFlags(currentPlayerPed, /*clearShuffle=*/true, /*clearInterrupt=*/true);
    ReleaseCalmedNpcs();

    m_boardingActive = false;
    m_boardingVehicle = Vehicle{};
    m_boardingMaxPassengers = 0;
    m_boardingElapsedSeconds = 0.0;
    m_boardingStartDist = 0.0f;
    m_passengerSessionActive = false;
    m_sessionGraceSeconds = 0.0;
    m_sessionPlayerPed = Ped{};
    m_sessionVehicle = Vehicle{};

    if (reason) {
        char msg[160];
        std::snprintf(msg, sizeof(msg), "Session cleaned up (%s)", reason);
        m_backend.Log(LogLevel::Info, msg);
    }
}

void PassengerMod::CancelActiveBoarding(Ped playerPed, const char* reason) {
    if (!m_boardingActive) return;

    CleanupSession(playerPed, /*cancelTasksIfBoarding=*/true, nullptr);
    m_cooldownSeconds = 0.35;

    char msg[160];
    std::snprintf(msg, sizeof(msg), "Boarding cancelled (%s)", reason ? reason : "unknown");
    m_backend.Log(LogLevel::Info, msg);
}

bool PassengerMod::UpdateActiveBoarding(double dtSeconds, Ped playerPed, const InputState& input) {
    if (!m_boardingActive) return false;

    // Abandon stale session without touching tasks on a different player ped or non-gameplay camera.
    if (m_sessionPlayerPed.valid() && playerPed != m_sessionPlayerPed) {
        CleanupSession(playerPed, /*cancelTasksIfBoarding=*/false, "player handle changed");
        return false;
    }
    if ((m_caps.isGameplayCamRendering && !IsGameplayCamRendering()) ||
        (m_caps.isCutsceneActive && IsCutsceneActive())) {
        CleanupSession(playerPed, /*cancelTasksIfBoarding=*/false, "non-gameplay camera or cutscene");
        return false;
    }

    if (!playerPed.valid() || !DoesEntityExist(playerPed) || IsEntityDead(playerPed) || IsPedRagdoll(playerPed)) {
        CancelActiveBoarding(playerPed, "player state changed");
        return false;
    }

    // Once the player is seated inside, boarding succeeded; clear entry-interrupt flag 44
    // while keeping auto-shuffle flag 51 active until exit.
    if (IsPedInAnyVehicle(playerPed)) {
        ClearPlayerFlags(playerPed, /*clearShuffle=*/false, /*clearInterrupt=*/true);
        if (m_sessionVehicle.valid() && DoesEntityExist(m_sessionVehicle)) {
            if (m_caps.clearLastDamage) {
                ClearEntityLastDamage(m_sessionVehicle);
            }
            if (m_caps.getVehicleBodyHealth) {
                m_sessionVehInitialBodyHealth = GetVehicleBodyHealth(m_sessionVehicle);
            }
        }
        if (m_caps.clearLastDamage) {
            for (const CalmedNpc& entry : m_calmedNpcs) {
                if (entry.ped.valid() && DoesEntityExist(entry.ped)) {
                    ClearEntityLastDamage(entry.ped);
                }
            }
        }
        m_boardingActive = false;
        m_boardingElapsedSeconds = 0.0;
        return false;
    }

    m_boardingElapsedSeconds += dtSeconds;

    // 1) Player pushed left stick / WASD / ZQSD / B / Space -> cancel immediately (after tiny 0.25s grace).
    if (m_boardingElapsedSeconds >= kBoardingCancelGraceSeconds && input.moveCancelRequested) {
        CancelActiveBoarding(playerPed, "player movement input");
        return true;
    }

    // 2) Target vehicle disappeared or drove away -> abort before RAGE can warp or chase forever.
    if (!m_boardingVehicle.valid() || !DoesEntityExist(m_boardingVehicle) || IsEntityDead(m_boardingVehicle)) {
        CancelActiveBoarding(playerPed, "vehicle gone");
        return true;
    }

    const float dist = Distance3D(GetEntityCoords(playerPed), GetEntityCoords(m_boardingVehicle));
    const float vehSpeed = m_caps.getEntitySpeed ? GetEntitySpeed(m_boardingVehicle) : 0.0f;
    const float maxChaseDist = std::max(m_config.maxSearchDistance + 5.0f, m_boardingStartDist + 4.5f);

    if (dist > maxChaseDist) {
        CancelActiveBoarding(playerPed, "vehicle drove away");
        return true;
    }
    if (dist > 3.5f && vehSpeed > std::max(6.5f, m_config.maxVehicleSpeedMps * 0.75f)) {
        CancelActiveBoarding(playerPed, "vehicle accelerated away");
        return true;
    }
    if (m_boardingElapsedSeconds > kBoardingMaxChaseSeconds) {
        CancelActiveBoarding(playerPed, "boarding timed out");
        return true;
    }

    // Keep calming occupants only while walking up to the door so the driver doesn't spook mid-approach.
    if (m_config.npcCalmMode != NpcCalmMode::Off && m_boardingElapsedSeconds < 1.5 && m_calmedNpcs.empty()) {
        CalmVehicleOccupants(playerPed, m_boardingVehicle, m_boardingMaxPassengers);
    }

    return false;
}

bool PassengerMod::IsBlockedByGameUiOrPhone(Ped playerPed) const {
    if (m_caps.isLoadingScreenActive && IsLoadingScreenActive()) return true;
    if (m_caps.isScreenFadedOut && IsScreenFadedOut()) return true;
    if (m_caps.isCutsceneActive && IsCutsceneActive()) return true;
    if (m_caps.isGameplayCamRendering && !IsGameplayCamRendering()) return true;
    if (playerPed.valid()) {
        if (IsPedUsingPhone(playerPed)) return true;
        if (m_build1021Verified && IsShopMenuOpen(playerPed)) return true;
    }
    return false;
}

void PassengerMod::MaintainPassengerSeatState(Ped playerPed) {
    if (!m_passengerSessionActive) return;

    if (m_sessionPlayerPed.valid() && playerPed != m_sessionPlayerPed) {
        CleanupSession(playerPed, /*cancelTasksIfBoarding=*/false, "session player changed");
        return;
    }

    const bool inVeh = IsPedInAnyVehicle(playerPed);
    const bool gettingIn = IsPedGettingIntoVehicle(playerPed);

    if (m_config.preventAutoShuffle && m_build1021Verified && m_caps.setPedConfigFlag &&
        (inVeh || gettingIn || m_sessionGraceSeconds > 0.0)) {
        SetPedConfigFlag(playerPed, natives::kPedConfigFlagPreventAutoShuffle, true);
        m_shuffleFlagApplied = true;
    }

    if (inVeh) {
        // Keep session active while seated; grace resets once inside and interrupt flag 44 is no longer needed.
        ClearPlayerFlags(playerPed, /*clearShuffle=*/false, /*clearInterrupt=*/true);
        m_sessionGraceSeconds = 0.0;
        return;
    }

    if (gettingIn && m_sessionGraceSeconds > 0.0) {
        return;
    }

    // Player exited or entry failed/timed out: restore normal shuffle/interrupt flags and release calmed NPCs.
    if (!inVeh && !gettingIn && m_sessionGraceSeconds <= 0.0) {
        CleanupSession(playerPed, /*cancelTasksIfBoarding=*/false, nullptr);
    }
}

EntryResult PassengerMod::Tick(double dtSeconds, bool playerReady, const InputState& input) {
    if (dtSeconds < 0.0 || dtSeconds > 0.5) {
        dtSeconds = 0.016;
    }

    if (!playerReady) {
        m_yHoldSeconds = 0.0;
        m_yHoldTriggered = false;
        m_dpadLeftHoldSeconds = 0.0;
        m_lbYTriggered = false;
        m_dpadLeftTriggered = false;
        // Clear active boarding so returning from load/cutscene/switch never cancels unrelated tasks.
        m_boardingActive = false;
        m_boardingVehicle = Vehicle{};
        m_boardingMaxPassengers = 0;
        m_boardingElapsedSeconds = 0.0;
        return EntryResult::NoAction;
    }

    ProbeNativesOnce();

    const Ped playerPed = GetPlayerPed();

    // Handle live mod disable immediately on the script thread before continuing any session state.
    if (!m_config.enabled) {
        m_yHoldSeconds = 0.0;
        m_yHoldTriggered = false;
        m_dpadLeftHoldSeconds = 0.0;
        m_lbYTriggered = false;
        m_dpadLeftTriggered = false;
        if (m_passengerSessionActive || m_boardingActive || !m_calmedNpcs.empty() ||
            m_shuffleFlagApplied || m_interruptFlagApplied) {
            CleanupSession(playerPed, /*cancelTasksIfBoarding=*/true, "mod disabled");
        }
        return EntryResult::NoAction;
    }

    // Handle live config changes mid-ride immediately on the script thread.
    if (m_config.npcCalmMode == NpcCalmMode::Off &&
        (!m_calmedNpcs.empty() || m_npcWorldReactionsBlocked)) {
        ReleaseCalmedNpcs();
    }
    if (!m_config.preventAutoShuffle && m_shuffleFlagApplied) {
        ClearPlayerFlags(playerPed, /*clearShuffle=*/true, /*clearInterrupt=*/false);
    }

    if (m_passengerSessionActive && m_sessionGraceSeconds > 0.0) {
        m_sessionGraceSeconds = std::max(0.0, m_sessionGraceSeconds - dtSeconds);
    }

    if (playerPed.valid()) {
        if (UpdateActiveBoarding(dtSeconds, playerPed, input)) {
            return EntryResult::CancelledBoarding;
        }
        // In Friendly mode, keep NPCs calm while the world is peaceful, and wake their full AI
        // immediately if police, gunshots, explosions, or collisions happen.
        if (m_npcWorldReactionsBlocked && m_config.npcCalmMode == NpcCalmMode::Friendly &&
            !m_boardingActive && IsPedInAnyVehicle(playerPed)) {
            const char* threatReason = nullptr;
            if (DetectWorldThreatForFriendlyNpcs(playerPed, threatReason)) {
                RestoreNpcWorldReactions(threatReason);
            }
        }
        MaintainPassengerSeatState(playerPed);
    }

    // Silently ignore triggers while Pause Menu, Map, Settings, Phone, Shop, or Cutscene is open.
    if (input.uiOrMenuBlocked || IsBlockedByGameUiOrPhone(playerPed)) {
        m_yHoldSeconds = 0.0;
        m_yHoldTriggered = false;
        m_dpadLeftHoldSeconds = 0.0;
        return EntryResult::NoAction;
    }

    bool allowOverride = false;
    if (!EvaluateInputTriggers(dtSeconds, input, allowOverride)) {
        return EntryResult::NoAction;
    }

    // Re-pressing the passenger trigger while walking toward a door cancels boarding cleanly.
    if (m_boardingActive && playerPed.valid() && !IsPedInAnyVehicle(playerPed)) {
        CancelActiveBoarding(playerPed, "cancelled by re-press");
        return EntryResult::CancelledBoarding;
    }

    const EntryResult result = TryEnterNearestPassenger(allowOverride);
    if (result == EntryResult::EnteredSeat) {
        m_cooldownSeconds = kTriggerCooldownSeconds;
    }
    return result;
}

bool PassengerMod::IsPlayerEligible(Ped ped, bool allowGettingIntoVehicle, EntryResult& outReason) const {
    if (!ped.valid() || !DoesEntityExist(ped)) {
        outReason = EntryResult::PlayerUnavailable;
        return false;
    }
    if (IsEntityDead(ped) || IsPedDeadOrDying(ped)) {
        outReason = EntryResult::PlayerUnavailable;
        return false;
    }
    if (IsPedInAnyVehicle(ped)) {
        outReason = EntryResult::AlreadyInVehicle;
        return false;
    }
    if (IsPedRagdoll(ped)) {
        outReason = EntryResult::PlayerUnavailable;
        return false;
    }
    if (!allowGettingIntoVehicle && IsPedGettingIntoVehicle(ped)) {
        outReason = EntryResult::PlayerUnavailable;
        return false;
    }
    outReason = EntryResult::NoAction;
    return true;
}

std::vector<int> PassengerMod::BuildSeatPreferenceOrder(
    int maxPassengers,
    SeatSelectionMode mode,
    bool hasLocalOffset,
    const Vec3& localOffset) {
    std::vector<int> order;
    if (maxPassengers <= 0) return order;
    const int capped = std::min(maxPassengers, kMaxSanePassengers);
    order.reserve(static_cast<size_t>(capped));

    auto addSeat = [&](int seat) {
        if (seat < 0 || seat >= capped) return;
        if (std::find(order.begin(), order.end(), seat) == order.end()) {
            order.push_back(seat);
        }
    };

    if (mode == SeatSelectionMode::FrontFirst || capped == 1 || !hasLocalOffset) {
        for (int s = 0; s < capped; ++s) addSeat(s);
        return order;
    }

    if (mode == SeatSelectionMode::RearFirst) {
        if (localOffset.x < 0.0f) {
            addSeat(1);
            addSeat(2);
        } else {
            addSeat(2);
            addSeat(1);
        }
        for (int s = 3; s < capped; ++s) addSeat(s);
        addSeat(0);
        return order;
    }

    // SeatSelectionMode::NearestFree:
    // Vehicle local coords: +X = right (passenger side), -X = left (driver side), +Y = front, -Y = rear.
    const bool isRear = localOffset.y < -0.25f;
    const bool isLeft = localOffset.x < 0.0f;

    if (isRear && capped >= 2) {
        if (capped >= 3) {
            if (isLeft) {
                addSeat(1);  // rear-left
                addSeat(2);  // rear-right
            } else {
                addSeat(2);  // rear-right
                addSeat(1);  // rear-left
            }
            for (int s = 3; s < capped; ++s) addSeat(s);
            addSeat(0);
        } else {
            // 3-seater (seats 0 and 1): rear prefers seat 1, fallback seat 0.
            addSeat(1);
            addSeat(0);
        }
    } else {
        // Front half (or standing ahead of B-pillar): front passenger seat 0 first.
        addSeat(0);
        if (isLeft) {
            addSeat(1);
            addSeat(2);
        } else {
            addSeat(2);
            addSeat(1);
        }
        for (int s = 3; s < capped; ++s) addSeat(s);
    }

    return order;
}

bool PassengerMod::IsSeatAvailable(Vehicle veh, int seatIndex) const {
    if (m_caps.isSeatFree) {
        return IsSeatFree(veh, seatIndex);
    }
    if (m_caps.getPedInSeat) {
        const Ped occupant = GetPedInSeat(veh, seatIndex);
        return !occupant.valid() || !DoesEntityExist(occupant);
    }
    return true;
}

int PassengerMod::FindFreePassengerSeat(Vehicle veh, int maxPassengers, const Vec3& playerPos) const {
    Vec3 localOffset{};
    const bool hasLocal = GetOffsetFromEntity(veh, playerPos, localOffset);
    const std::vector<int> preference =
        BuildSeatPreferenceOrder(maxPassengers, m_config.seatMode, hasLocal, localOffset);

    for (int seat : preference) {
        if (IsSeatAvailable(veh, seat)) {
            return seat;
        }
    }
    return -2;
}

std::optional<VehicleCandidate> PassengerMod::FindBestVehicle(
    Ped playerPed,
    const Vec3& playerPos,
    Vehicle enteringVehicle,
    EntryResult& outFailureReason) {
    outFailureReason = EntryResult::NoVehicleNearby;

    std::vector<Vehicle> candidates;
    std::vector<Vehicle> rayHitVehicles;
    candidates.reserve(32);
    rayHitVehicles.reserve(8);

    auto addUnique = [&](std::vector<Vehicle>& list, Vehicle v) {
        if (!v.valid()) return;
        if (std::find(list.begin(), list.end(), v) == list.end()) {
            list.push_back(v);
        }
    };

    if (enteringVehicle.valid()) {
        addUnique(candidates, enteringVehicle);
    }

    // 1) Short physics raycasts around the player: hits ANY vehicle's door/body (parked,
    //    occupied NPC traffic, owned, police, boats, helis) and prioritizes the faced vehicle.
    Vehicle facedVehicle{};
    size_t rayCount = 0;
    if (m_caps.startLosProbe && m_caps.getShapeTestResult) {
        Vec3 fwd = m_caps.getEntityForwardVector ? GetEntityForwardVector(playerPed) : Vec3{0.0f, 1.0f, 0.0f};
        const float horizLen = std::sqrt(fwd.x * fwd.x + fwd.y * fwd.y);
        if (horizLen > 1e-4f) {
            fwd.x /= horizLen;
            fwd.y /= horizLen;
        } else {
            fwd = Vec3{0.0f, 1.0f, 0.0f};
        }
        const Vec3 right{fwd.y, -fwd.x, 0.0f};
        const float rayDist = m_config.maxSearchDistance;

        const std::array<std::pair<float, float>, 6> dirs = {{
            {1.0f, 0.0f},    // straight ahead (highest priority)
            {0.707f, 0.707f},
            {0.707f, -0.707f},
            {0.0f, 1.0f},    // right shoulder
            {0.0f, -1.0f},   // left shoulder
            {-1.0f, 0.0f},   // behind
        }};
        const std::array<float, 2> zOffsets = {0.05f, -0.35f};

        for (size_t di = 0; di < dirs.size(); ++di) {
            const float dx = fwd.x * dirs[di].first + right.x * dirs[di].second;
            const float dy = fwd.y * dirs[di].first + right.y * dirs[di].second;
            for (float dz : zOffsets) {
                const Vec3 from{playerPos.x, playerPos.y, playerPos.z + dz};
                const Vec3 to{playerPos.x + dx * rayDist, playerPos.y + dy * rayDist, playerPos.z + dz};
                const Vehicle hit = RaycastVehicle(from, to, playerPed);
                if (hit.valid()) {
                    if (di == 0 && !facedVehicle.valid()) {
                        facedVehicle = hit;
                    }
                    addUnique(rayHitVehicles, hit);
                    addUnique(candidates, hit);
                    break;  // No need to double-cast same direction.
                }
            }
        }
        rayCount = rayHitVehicles.size();
    }

    // 2) PED::GET_PED_NEARBY_VEHICLES (finds ambient, parked, and NPC traffic around the player).
    std::vector<Vehicle> nearbyVehicles;
    if (m_caps.getPedNearbyVehicles) {
        ScanNearbyVehiclesManaged(playerPed, nearbyVehicles);
        for (const Vehicle& v : nearbyVehicles) {
            addUnique(candidates, v);
        }
    }

    // 3) Optional backend world list (e.g. ViceHook worldGetAll).
    std::vector<Vehicle> worldVehicles;
    m_backend.EnumerateWorldVehicles(worldVehicles);
    for (const Vehicle& v : worldVehicles) {
        addUnique(candidates, v);
    }

    // 4) GET_CLOSEST_VEHICLE fallback only if earlier discovery layers found nothing.
    size_t closestCount = 0;
    if (candidates.empty() && m_caps.getClosestVehicle) {
        for (int flags : kClosestVehicleFlagMasks) {
            const Vehicle v = GetClosestVehicle(playerPos, m_config.maxSearchDistance, flags);
            if (v.valid()) {
                const size_t before = candidates.size();
                addUnique(candidates, v);
                if (candidates.size() > before) closestCount++;
            }
        }
    }

    std::optional<VehicleCandidate> best;
    const bool warpMode = (m_config.enterSpeedMode == EnterSpeedMode::InstantWarp);

    for (const Vehicle& veh : candidates) {
        if (!DoesEntityExist(veh) || IsEntityDead(veh)) {
            continue;
        }
        if (m_caps.isEntityAVehicle && !IsEntityAVehicle(veh)) {
            continue;
        }

        const Vec3 vehPos = GetEntityCoords(veh);
        const float dist = Distance3D(playerPos, vehPos);
        const bool isEnteringTarget = enteringVehicle.valid() && veh == enteringVehicle;
        const bool wasRayHit =
            std::find(rayHitVehicles.begin(), rayHitVehicles.end(), veh) != rayHitVehicles.end();

        // A vehicle whose door/body was directly hit by our tight raycast can have its center
        // ~1.5-2.0m further (long SUVs, vans, trucks); non-raycast vehicles use the strict radius.
        const float maxDist = isEnteringTarget
                                  ? (m_config.maxSearchDistance + 2.5f)
                                  : (wasRayHit ? (m_config.maxSearchDistance + 2.0f) : m_config.maxSearchDistance);
        if (dist > maxDist) {
            continue;
        }

        const int maxPass = m_caps.getMaxPassengers ? GetMaxPassengers(veh) : 3;
        if (maxPass <= 0) {
            if (outFailureReason == EntryResult::NoVehicleNearby) {
                outFailureReason = EntryResult::NoFreePassengerSeat;
            }
            continue;
        }

        const float speed = m_caps.getEntitySpeed ? GetEntitySpeed(veh) : 0.0f;
        if (!warpMode && speed > m_config.maxVehicleSpeedMps) {
            if (outFailureReason == EntryResult::NoVehicleNearby) {
                outFailureReason = EntryResult::VehicleTooFast;
            }
            continue;
        }

        const int lockStatus = m_caps.getDoorLockStatus ? GetDoorLockStatus(veh) : 1;

        const int seat = FindFreePassengerSeat(veh, maxPass, playerPos);
        if (seat < 0) {
            if (outFailureReason == EntryResult::NoVehicleNearby) {
                outFailureReason = EntryResult::NoFreePassengerSeat;
            }
            continue;
        }

        Vec3 localOffset{};
        const bool hasLocal = GetOffsetFromEntity(veh, playerPos, localOffset);

        VehicleCandidate cand{};
        cand.handle = veh;
        cand.distance = dist;
        cand.speed = speed;
        cand.maxPassengers = maxPass;
        cand.lockStatus = lockStatus;
        cand.chosenSeat = seat;
        cand.playerOnPassengerSide = hasLocal && (localOffset.x >= 0.0f);

        // Priority 1: exact vehicle the player was already walking toward.
        if (isEnteringTarget) {
            return cand;
        }
        // Priority 2: exact vehicle directly in front of the player (forward raycast hit).
        if (facedVehicle.valid() && veh == facedVehicle) {
            return cand;
        }

        if (!best.has_value() || cand.distance < best->distance) {
            best = cand;
        }
    }

    if (!best.has_value()) {
        char diag[192];
        std::snprintf(
            diag,
            sizeof(diag),
            "Discovery summary: ray=%zu nearby=%zu world=%zu closest=%zu total=%zu",
            rayCount,
            nearbyVehicles.size(),
            worldVehicles.size(),
            closestCount,
            candidates.size());
        m_backend.Log(LogLevel::Info, diag);
    }

    return best;
}

EntryResult PassengerMod::TryEnterNearestPassenger(bool allowOverrideEntering) {
    ProbeNativesOnce();

    const Ped playerPed = GetPlayerPed();
    EntryResult eligFailure = EntryResult::NoAction;
    if (!IsPlayerEligible(playerPed, allowOverrideEntering, eligFailure)) {
        char diag[192];
        std::snprintf(
            diag,
            sizeof(diag),
            "Trigger ignored: result=%u pedValid=%d exists=%d dead=%d inVeh=%d gettingIn=%d ragdoll=%d",
            static_cast<unsigned>(eligFailure),
            playerPed.valid() ? 1 : 0,
            DoesEntityExist(playerPed) ? 1 : 0,
            (IsEntityDead(playerPed) || IsPedDeadOrDying(playerPed)) ? 1 : 0,
            IsPedInAnyVehicle(playerPed) ? 1 : 0,
            IsPedGettingIntoVehicle(playerPed) ? 1 : 0,
            IsPedRagdoll(playerPed) ? 1 : 0);
        m_backend.Log(LogLevel::Info, diag);
        return eligFailure;
    }

    const bool wasGettingIn = IsPedGettingIntoVehicle(playerPed);
    Vehicle enteringVeh{};
    if (wasGettingIn && m_caps.getVehiclePedIsEntering) {
        enteringVeh = GetVehiclePedIsEntering(playerPed);
    }

    const Vec3 playerPos = GetEntityCoords(playerPed);
    EntryResult findFailure = EntryResult::NoVehicleNearby;
    const std::optional<VehicleCandidate> best =
        FindBestVehicle(playerPed, playerPos, enteringVeh, findFailure);

    if (!best.has_value()) {
        char diag[192];
        std::snprintf(
            diag,
            sizeof(diag),
            "No target vehicle: reason=%u pos=(%.1f, %.1f, %.1f) radius=%.1fm enteringVehValid=%d",
            static_cast<unsigned>(findFailure),
            playerPos.x,
            playerPos.y,
            playerPos.z,
            m_config.maxSearchDistance,
            enteringVeh.valid() ? 1 : 0);
        m_backend.Log(LogLevel::Info, diag);

        if (m_config.showToasts) {
            if (findFailure == EntryResult::NoFreePassengerSeat) {
                m_backend.Toast("No free passenger seat", 1800);
            } else if (findFailure == EntryResult::VehicleTooFast) {
                m_backend.Toast("Vehicle is moving too fast", 1800);
            } else if (findFailure == EntryResult::NoVehicleNearby) {
                m_backend.Toast("No nearby vehicle", 1500);
            }
        }
        return findFailure;
    }

    m_sessionPlayerPed = playerPed;
    m_sessionVehicle = best->handle;
    if (m_caps.clearLastDamage) {
        ClearEntityLastDamage(best->handle);
    }
    if (m_caps.getVehicleBodyHealth) {
        m_sessionVehInitialBodyHealth = GetVehicleBodyHealth(best->handle);
    }

    // Apply auto-shuffle prevention & allow interrupting entry before boarding.
    if (m_build1021Verified && m_caps.setPedConfigFlag) {
        SetPedConfigFlag(playerPed, natives::kPedConfigFlagAllowInterruptEntry, true);
        m_interruptFlagApplied = true;
        if (m_config.preventAutoShuffle) {
            SetPedConfigFlag(playerPed, natives::kPedConfigFlagPreventAutoShuffle, true);
            m_shuffleFlagApplied = true;
        }
    }

    // Locked parked vehicle at front passenger door (e.g. lockStatus == 7): pulse native Enter so
    // the title tries the handle first and shows its built-in Lockpick / Key Cloner / Smash Window prompt.
    const bool useWarp =
        (m_config.enterSpeedMode == EnterSpeedMode::InstantWarp) || !m_caps.taskEnterVehicle;
    const bool driverSeatFree = IsSeatAvailable(best->handle, -1);
    if (!useWarp && driverSeatFree && best->lockStatus >= 2 && best->chosenSeat == 0 && best->playerOnPassengerSide) {
        if (m_backend.RequestNativeEnterPulse()) {
            m_boardingActive = false;
            m_passengerSessionActive = true;
            m_sessionGraceSeconds = kLockedDoorPromptGraceSeconds;

            char logMsg[192];
            std::snprintf(
                logMsg,
                sizeof(logMsg),
                "Locked front passenger door (lock=%d, dist=%.2fm): pulsing native Enter for lockpick/clone/smash prompt",
                best->lockStatus,
                best->distance);
            m_backend.Log(LogLevel::Info, logMsg);
            return EntryResult::EnteredSeat;
        }
    }

    // Keep any NPC driver / passengers calm before opening their door.
    if (m_config.npcCalmMode != NpcCalmMode::Off) {
        CalmVehicleOccupants(playerPed, best->handle, best->maxPassengers);
    }

    // Cancel any ongoing driver-seat entry task (e.g. triggered during Hold Y).
    if (wasGettingIn && m_caps.clearPedTasks) {
        ClearPedTasks(playerPed);
    }

    if (useWarp && m_caps.setPedIntoVehicle) {
        if (!SetPedIntoVehicle(playerPed, best->handle, best->chosenSeat)) {
            CleanupSession(playerPed, /*cancelTasksIfBoarding=*/false, "SET_PED_INTO_VEHICLE failed");
            return EntryResult::PlayerUnavailable;
        }
        ClearPlayerFlags(playerPed, /*clearShuffle=*/false, /*clearInterrupt=*/true);
        m_boardingActive = false;
    } else if (m_caps.taskEnterVehicle) {
        float enterSpeed = 1.0f;
        switch (m_config.enterSpeedMode) {
            case EnterSpeedMode::Walk:
                enterSpeed = 1.0f;
                break;
            case EnterSpeedMode::Run:
                enterSpeed = 2.0f;
                break;
            case EnterSpeedMode::Auto:
            default:
                enterSpeed = (best->speed >= 1.5f || best->distance >= 3.5f) ? 2.0f : 1.0f;
                break;
        }
        const int enterFlags =
            !m_calmedNpcs.empty() ? kEnterVehicleFlagsDontJack : kEnterVehicleFlagsNormal;
        if (!TaskEnterVehicle(
                playerPed,
                best->handle,
                kEnterTimeoutMs,
                best->chosenSeat,
                enterSpeed,
                enterFlags)) {
            CleanupSession(playerPed, /*cancelTasksIfBoarding=*/false, "TASK_ENTER_VEHICLE failed");
            return EntryResult::PlayerUnavailable;
        }
        m_boardingActive = true;
        m_boardingVehicle = best->handle;
        m_boardingMaxPassengers = best->maxPassengers;
        m_boardingElapsedSeconds = 0.0;
        m_boardingStartDist = best->distance;
    } else {
        CleanupSession(playerPed, /*cancelTasksIfBoarding=*/false, "enter native unavailable");
        m_backend.Log(LogLevel::Error, "Neither TASK_ENTER_VEHICLE nor SET_PED_INTO_VEHICLE is available.");
        return EntryResult::PlayerUnavailable;
    }

    m_passengerSessionActive = true;
    m_sessionGraceSeconds = kSessionEnterGraceSeconds;

    char logMsg[192];
    std::snprintf(
        logMsg,
        sizeof(logMsg),
        "Entering vehicle as passenger: seat=%d (%s), dist=%.2fm, speed=%.2fm/s, lock=%d, override=%d",
        best->chosenSeat,
        SeatDisplayName(best->chosenSeat),
        best->distance,
        best->speed,
        best->lockStatus,
        wasGettingIn ? 1 : 0);
    m_backend.Log(LogLevel::Info, logMsg);

    if (m_config.showToasts) {
        char toastMsg[96];
        std::snprintf(toastMsg, sizeof(toastMsg), "Entering %s seat", SeatDisplayName(best->chosenSeat));
        m_backend.Toast(toastMsg, 1600);
    }

    return EntryResult::EnteredSeat;
}

// ---- Typed GTA VI 1.0.2.1 Native Wrappers ---------------------------------

Ped PassengerMod::GetPlayerPed() const {
    if (!m_caps.playerPedId) return Ped{};
    uint64_t ret[2] = {0, 0};
    if (!m_backend.InvokeNative(natives::PLAYER_PED_ID, nullptr, 0, ret, 2)) return Ped{};
    return UnpackEntity(ret);
}

int PassengerMod::GetPlayerIndex() const {
    if (!m_caps.getPlayerIndex) return 0;
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::GET_PLAYER_INDEX, nullptr, 0, ret, 1)) return 0;
    return static_cast<int>(static_cast<int32_t>(ret[0] & 0xFFFFFFFFull));
}

int PassengerMod::GetPlayerWantedLevel(Ped p) const {
    if (!p.valid() || !m_caps.getPlayerWantedLevel) return 0;
    uint64_t args[2] = {};
    PackEntity(p, args);
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::GET_PLAYER_WANTED_LEVEL, args, 2, ret, 1)) return 0;
    return static_cast<int>(static_cast<int32_t>(ret[0] & 0xFFFFFFFFull));
}

bool PassengerMod::IsPlayerFreeAiming(int playerIndex) const {
    if (!m_caps.isPlayerFreeAiming) return false;
    uint64_t args[1] = {static_cast<uint64_t>(static_cast<uint32_t>(playerIndex))};
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::IS_PLAYER_FREE_AIMING, args, 1, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

bool PassengerMod::HasEntityBeenDamagedByPed(Entity e) const {
    if (!e.valid() || !m_caps.hasBeenDamagedByPed) return false;
    uint64_t args[2] = {};
    PackEntity(e, args);
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_PED, args, 2, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

bool PassengerMod::HasEntityBeenDamagedByVehicle(Entity e) const {
    if (!e.valid() || !m_caps.hasBeenDamagedByVehicle) return false;
    uint64_t args[2] = {};
    PackEntity(e, args);
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE, args, 2, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

void PassengerMod::ClearEntityLastDamage(Entity e) const {
    if (!e.valid() || !m_caps.clearLastDamage) return;
    uint64_t args[2] = {};
    PackEntity(e, args);
    m_backend.InvokeNative(natives::CLEAR_ENTITY_LAST_DAMAGE_ENTITY, args, 2, nullptr, 0);
}

bool PassengerMod::IsPedShooting(Ped p) const {
    if (!p.valid() || !m_caps.isPedShooting) return false;
    uint64_t args[2] = {};
    PackEntity(p, args);
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::IS_PED_SHOOTING, args, 2, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

bool PassengerMod::IsPedInCombat(Ped p) const {
    if (!p.valid() || !m_caps.isPedInCombat) return false;
    uint64_t args[4] = {};
    PackEntity(p, args);
    // p1 = Entity{} (any target)
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::IS_PED_IN_COMBAT, args, 4, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

bool PassengerMod::IsBulletInArea(const Vec3& pos, float radius) const {
    if (!m_caps.isBulletInArea) return false;
    uint64_t args[4] = {};
    PackVec3(pos, args);
    args[2] = FloatToCell(radius);
    args[3] = 0;  // ownedByPlayer = FALSE (any bullet from anyone!)
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::IS_BULLET_IN_AREA, args, 4, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

bool PassengerMod::IsExplosionInSphere(const Vec3& pos, float radius) const {
    if (!m_caps.isExplosionInSphere) return false;
    uint64_t args[4] = {};
    args[0] = static_cast<uint64_t>(static_cast<int64_t>(-1));  // any explosion type
    PackVec3(pos, &args[1]);
    args[3] = FloatToCell(radius);
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::IS_EXPLOSION_IN_SPHERE, args, 4, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

float PassengerMod::GetVehicleBodyHealth(Vehicle v) const {
    if (!v.valid() || !m_caps.getVehicleBodyHealth) return 1.0f;
    uint64_t args[2] = {};
    PackEntity(v, args);
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::GET_VEHICLE_BODY_HEALTH, args, 2, ret, 1)) return 1.0f;
    return CellToFloat(ret[0]);
}

bool PassengerMod::DoesEntityExist(Entity e) const {
    if (!e.valid() || !m_caps.doesEntityExist) return false;
    uint64_t args[2] = {};
    PackEntity(e, args);
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::DOES_ENTITY_EXIST, args, 2, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

bool PassengerMod::IsEntityDead(Entity e) const {
    if (!e.valid() || !m_caps.isEntityDead) return false;
    uint64_t args[2] = {};
    PackEntity(e, args);
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::IS_ENTITY_DEAD, args, 2, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

bool PassengerMod::IsEntityAVehicle(Entity e) const {
    if (!e.valid() || !m_caps.isEntityAVehicle) return false;
    uint64_t args[2] = {};
    PackEntity(e, args);
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::IS_ENTITY_A_VEHICLE, args, 2, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

Vec3 PassengerMod::GetEntityCoords(Entity e) const {
    if (!e.valid() || !m_caps.getEntityCoords) return Vec3{};
    uint64_t args[3] = {};
    PackEntity(e, args);
    args[2] = 1;  // alive = TRUE (matches PengVIn cheat-menu native call)
    uint64_t ret[2] = {0, 0};
    if (!m_backend.InvokeNative(natives::GET_ENTITY_COORDS, args, 3, ret, 2)) return Vec3{};
    return UnpackVec3(ret);
}

Vec3 PassengerMod::GetEntityForwardVector(Entity e) const {
    if (!e.valid() || !m_caps.getEntityForwardVector) return Vec3{0.0f, 1.0f, 0.0f};
    uint64_t args[2] = {};
    PackEntity(e, args);
    uint64_t ret[2] = {0, 0};
    if (!m_backend.InvokeNative(natives::GET_ENTITY_FORWARD_VECTOR, args, 2, ret, 2)) {
        return Vec3{0.0f, 1.0f, 0.0f};
    }
    return UnpackVec3(ret);
}

bool PassengerMod::ScanNearbyVehiclesManaged(Ped p, std::vector<Vehicle>& out) const {
    if (!p.valid() || !m_caps.getPedNearbyVehicles) return false;
    // GTA VI 1.0.2.1 managed array layout (verified in Kerosene game.cpp scanManaged):
    // buf[0] receives pointer to managed header: q[2] = count (<= 512), entities at q[5 + i*2 .. 6 + i*2].
    alignas(16) uint64_t buf[8] = {};
    uint64_t args[3] = {};
    PackEntity(p, args);
    args[2] = reinterpret_cast<uintptr_t>(buf);
    if (!m_backend.InvokeNative(natives::GET_PED_NEARBY_VEHICLES, args, 3, nullptr, 0)) {
        return false;
    }

    const uintptr_t arrPtr = static_cast<uintptr_t>(buf[0]);
    if (arrPtr == 0) return false;

    uint64_t header[6] = {};
    if (!m_backend.ReadMemory(arrPtr, header, sizeof(header))) {
        return false;
    }

    const uint64_t count = header[2];
    if (count == 0) return true;
    if (count > 512) return false;

    std::vector<Entity> items(static_cast<size_t>(count));
    if (!m_backend.ReadMemory(arrPtr + 0x28u, items.data(), static_cast<size_t>(count) * sizeof(Entity))) {
        return false;
    }

    out.reserve(out.size() + items.size());
    for (const Entity& e : items) {
        if (e.valid()) {
            out.push_back(e);
        }
    }
    return true;
}

Vehicle PassengerMod::RaycastVehicle(const Vec3& from, const Vec3& to, Ped ignorePed) const {
    if (!m_caps.startLosProbe || !m_caps.getShapeTestResult) return Vehicle{};

    // START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE(from, to, flags=-1, ignorePed, options=4) -> handle
    uint64_t probeArgs[8] = {};
    PackVec3(from, &probeArgs[0]);
    PackVec3(to, &probeArgs[2]);
    probeArgs[4] = static_cast<uint64_t>(static_cast<uint32_t>(-1));  // VH_RAY_ALL
    PackEntity(ignorePed, &probeArgs[5]);
    probeArgs[7] = 4u;  // ignore glass (standard RAGE option)

    uint64_t probeRet[1] = {0};
    if (!m_backend.InvokeNative(
            natives::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE,
            probeArgs,
            8,
            probeRet,
            1)) {
        return Vehicle{};
    }

    const uint32_t handle = static_cast<uint32_t>(probeRet[0] & 0xFFFFFFFFull);
    if (handle == 0) return Vehicle{};

    // GET_SHAPE_TEST_RESULT requires 16-byte aligned output buffers (verified in ViceHook raycast.cpp).
    alignas(16) uint64_t struck[2] = {};
    alignas(16) float endCoords[4] = {};
    alignas(16) float surfaceNormal[4] = {};
    alignas(16) Entity hitEntity[1] = {};

    uint64_t resArgs[6] = {};
    resArgs[0] = static_cast<uint64_t>(handle);
    resArgs[1] = reinterpret_cast<uintptr_t>(struck);
    resArgs[2] = reinterpret_cast<uintptr_t>(endCoords);
    resArgs[3] = reinterpret_cast<uintptr_t>(surfaceNormal);
    resArgs[4] = reinterpret_cast<uintptr_t>(hitEntity);
    resArgs[5] = 1ull;  // return vehicle/ped/object handle only

    uint64_t resRet[1] = {0};
    if (!m_backend.InvokeNative(natives::GET_SHAPE_TEST_RESULT, resArgs, 6, resRet, 1)) {
        return Vehicle{};
    }

    const uint32_t state = static_cast<uint32_t>(resRet[0] & 0xFFFFFFFFull);
    if (state != 2u || static_cast<uint32_t>(struck[0] & 0xFFFFFFFFull) == 0u) {
        return Vehicle{};
    }

    const Entity hit = hitEntity[0];
    if (!hit.valid()) return Vehicle{};
    if (m_caps.isEntityAVehicle && !IsEntityAVehicle(hit)) {
        return Vehicle{};
    }
    return hit;
}

float PassengerMod::GetEntitySpeed(Entity e) const {
    if (!e.valid() || !m_caps.getEntitySpeed) return 0.0f;
    uint64_t args[2] = {};
    PackEntity(e, args);
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::GET_ENTITY_SPEED, args, 2, ret, 1)) return 0.0f;
    return CellToFloat(ret[0]);
}

bool PassengerMod::GetOffsetFromEntity(Entity e, const Vec3& worldPos, Vec3& outLocal) const {
    if (!e.valid() || !m_caps.getOffsetFromEntity) return false;
    uint64_t args[4] = {};
    PackEntity(e, args);
    PackVec3(worldPos, &args[2]);
    uint64_t ret[2] = {0, 0};
    if (!m_backend.InvokeNative(
            natives::GET_OFFSET_FROM_ENTITY_GIVEN_WORLD_COORDS, args, 4, ret, 2)) {
        return false;
    }
    outLocal = UnpackVec3(ret);
    return true;
}

bool PassengerMod::IsPedDeadOrDying(Ped p) const {
    if (!p.valid() || !m_caps.isPedDeadOrDying) return false;
    uint64_t args[3] = {};
    PackEntity(p, args);
    args[2] = 0;
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::IS_PED_DEAD_OR_DYING, args, 3, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

bool PassengerMod::IsPedInAnyVehicle(Ped p) const {
    if (!p.valid() || !m_caps.isPedInAnyVehicle) return false;
    // GTA VI 1.0.2.1 signature: IS_PED_IN_ANY_VEHICLE(Ped, BOOL, BOOL, BOOL) -> BOOL
    uint64_t args[5] = {};
    PackEntity(p, args);
    args[2] = 0;
    args[3] = 0;
    args[4] = 0;
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::IS_PED_IN_ANY_VEHICLE, args, 5, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

bool PassengerMod::IsPedGettingIntoVehicle(Ped p) const {
    if (!p.valid() || !m_caps.isPedGettingIntoVehicle) return false;
    uint64_t args[2] = {};
    PackEntity(p, args);
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::IS_PED_GETTING_INTO_A_VEHICLE, args, 2, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

Vehicle PassengerMod::GetVehiclePedIsEntering(Ped p) const {
    if (!p.valid() || !m_caps.getVehiclePedIsEntering) return Vehicle{};
    // GTA VI 1.0.2.1 signature: GET_VEHICLE_PED_IS_ENTERING(Ped, BOOL) -> Vehicle
    uint64_t args[3] = {};
    PackEntity(p, args);
    args[2] = 0;
    uint64_t ret[2] = {0, 0};
    if (!m_backend.InvokeNative(natives::GET_VEHICLE_PED_IS_ENTERING, args, 3, ret, 2)) return Vehicle{};
    return UnpackEntity(ret);
}

bool PassengerMod::IsPedRagdoll(Ped p) const {
    if (!p.valid() || !m_caps.isPedRagdoll) return false;
    uint64_t args[2] = {};
    PackEntity(p, args);
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::IS_PED_RAGDOLL, args, 2, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

bool PassengerMod::IsPedUsingPhone(Ped p) const {
    if (!p.valid()) return false;
    if (m_caps.isPedRunningPhoneTask) {
        uint64_t args[3] = {};
        PackEntity(p, args);
        args[2] = 0;
        uint64_t ret[1] = {0};
        if (m_backend.InvokeNative(natives::IS_PED_RUNNING_MOBILE_PHONE_TASK, args, 3, ret, 1) &&
            (ret[0] & 0xFFull) != 0) {
            return true;
        }
    }
    if (m_caps.getPedPhoneState) {
        uint64_t args[2] = {};
        PackEntity(p, args);
        uint64_t ret[1] = {0};
        if (m_backend.InvokeNative(natives::GET_PED_PHONE_STATE, args, 2, ret, 1) &&
            static_cast<int32_t>(ret[0] & 0xFFFFFFFFull) > 0) {
            return true;
        }
    }
    if (m_caps.isPedMobilePhoneActive) {
        uint64_t args[2] = {};
        PackEntity(p, args);
        uint64_t ret[1] = {0};
        if (m_backend.InvokeNative(natives::IS_PED_MOBILE_PHONE_ACTIVE, args, 2, ret, 1) &&
            (ret[0] & 0xFFull) != 0) {
            return true;
        }
    }
    return false;
}

bool PassengerMod::IsShopMenuOpen(Ped p) const {
    if (!p.valid() || !m_caps.getPedBlackboardBool) return false;
    uint64_t args[3] = {};
    PackEntity(p, args);
    args[2] = static_cast<uint64_t>(static_cast<uint32_t>(natives::kShopMenuBlackboardBool));
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::GET_PED_BLACKBOARD_BOOL, args, 3, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

bool PassengerMod::IsGameplayCamRendering() const {
    if (!m_caps.isGameplayCamRendering) return true;
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::IS_GAMEPLAY_CAM_RENDERING, nullptr, 0, ret, 1)) return true;
    return (ret[0] & 0xFFull) != 0;
}

bool PassengerMod::IsScreenFadedOut() const {
    if (!m_caps.isScreenFadedOut) return false;
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::IS_SCREEN_FADED_OUT, nullptr, 0, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

bool PassengerMod::IsLoadingScreenActive() const {
    if (!m_caps.isLoadingScreenActive) return false;
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::GET_IS_LOADING_SCREEN_ACTIVE, nullptr, 0, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

bool PassengerMod::IsCutsceneActive() const {
    if (!m_caps.isCutsceneActive) return false;
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::IS_CUTSCENE_ACTIVE, nullptr, 0, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

void PassengerMod::SetPedConfigFlag(Ped p, int flagId, bool value) const {
    if (!p.valid() || !m_caps.setPedConfigFlag) return;
    uint64_t args[4] = {};
    PackEntity(p, args);
    args[2] = static_cast<uint64_t>(static_cast<uint32_t>(flagId));
    args[3] = value ? 1ull : 0ull;
    m_backend.InvokeNative(natives::SET_PED_CONFIG_FLAG, args, 4, nullptr, 0);
}

void PassengerMod::SetPedCombatAttributes(Ped p, int attrId, bool value) const {
    if (!p.valid() || !m_caps.setPedCombatAttributes) return;
    uint64_t args[4] = {};
    PackEntity(p, args);
    args[2] = static_cast<uint64_t>(static_cast<uint32_t>(attrId));
    args[3] = value ? 1ull : 0ull;
    m_backend.InvokeNative(natives::SET_PED_COMBAT_ATTRIBUTES, args, 4, nullptr, 0);
}

void PassengerMod::SetBlockingOfNonTemporaryEvents(Ped p, bool value) const {
    if (!p.valid() || !m_caps.setBlockingNonTempEvents) return;
    uint64_t args[3] = {};
    PackEntity(p, args);
    args[2] = value ? 1ull : 0ull;
    m_backend.InvokeNative(natives::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS, args, 3, nullptr, 0);
}

void PassengerMod::SetPedFleeAttributes(Ped p, int flags, bool value) const {
    if (!p.valid() || !m_caps.setPedFleeAttributes) return;
    uint64_t args[4] = {};
    PackEntity(p, args);
    args[2] = static_cast<uint64_t>(static_cast<uint32_t>(flags));
    args[3] = value ? 1ull : 0ull;
    m_backend.InvokeNative(natives::SET_PED_FLEE_ATTRIBUTES, args, 4, nullptr, 0);
}

void PassengerMod::SetPedKeepTask(Ped p, bool value) const {
    if (!p.valid() || !m_caps.setPedKeepTask) return;
    uint64_t args[3] = {};
    PackEntity(p, args);
    args[2] = value ? 1ull : 0ull;
    m_backend.InvokeNative(natives::SET_PED_KEEP_TASK, args, 3, nullptr, 0);
}

uint32_t PassengerMod::GetPedRelationshipGroupHash(Ped p) const {
    if (!p.valid() || !m_caps.getPedRelGroup) return 0u;
    uint64_t args[2] = {};
    PackEntity(p, args);
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::GET_PED_RELATIONSHIP_GROUP_HASH, args, 2, ret, 1)) return 0u;
    return static_cast<uint32_t>(ret[0] & 0xFFFFFFFFull);
}

uint32_t PassengerMod::GetPedDefaultRelationshipGroupHash(Ped p) const {
    if (!p.valid() || !m_caps.getPedDefaultRelGroup) return 0u;
    uint64_t args[2] = {};
    PackEntity(p, args);
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::GET_PED_RELATIONSHIP_GROUP_DEFAULT_HASH, args, 2, ret, 1)) return 0u;
    return static_cast<uint32_t>(ret[0] & 0xFFFFFFFFull);
}

void PassengerMod::SetPedRelationshipGroupHash(Ped p, uint32_t groupHash) const {
    if (!p.valid() || groupHash == 0u || !m_caps.setPedRelGroup) return;
    uint64_t args[3] = {};
    PackEntity(p, args);
    args[2] = static_cast<uint64_t>(groupHash);
    m_backend.InvokeNative(natives::SET_PED_RELATIONSHIP_GROUP_HASH, args, 3, nullptr, 0);
}

bool PassengerMod::SetPedIntoVehicle(Ped p, Vehicle v, int seat) const {
    if (!p.valid() || !v.valid() || !m_caps.setPedIntoVehicle) return false;
    uint64_t args[5] = {};
    PackEntity(p, args);
    PackEntity(v, &args[2]);
    args[4] = static_cast<uint64_t>(static_cast<int64_t>(seat));
    return m_backend.InvokeNative(natives::SET_PED_INTO_VEHICLE, args, 5, nullptr, 0);
}

Vehicle PassengerMod::GetClosestVehicle(const Vec3& pos, float radius, int flags) const {
    if (!m_caps.getClosestVehicle) return Vehicle{};
    // GTA VI 1.0.2.1 signature: GET_CLOSEST_VEHICLE(Vec3, float radius, uint64_t modelHash, int flags) -> Vehicle
    uint64_t args[5] = {};
    PackVec3(pos, args);
    args[2] = FloatToCell(radius);
    args[3] = 0;  // any model
    args[4] = static_cast<uint64_t>(static_cast<uint32_t>(flags));
    uint64_t ret[2] = {0, 0};
    if (!m_backend.InvokeNative(natives::GET_CLOSEST_VEHICLE, args, 5, ret, 2)) return Vehicle{};
    return UnpackEntity(ret);
}

int PassengerMod::GetMaxPassengers(Vehicle v) const {
    if (!v.valid() || !m_caps.getMaxPassengers) return 0;
    uint64_t args[2] = {};
    PackEntity(v, args);
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS, args, 2, ret, 1)) {
        return 0;
    }
    return static_cast<int>(static_cast<int32_t>(ret[0] & 0xFFFFFFFFull));
}

bool PassengerMod::IsSeatFree(Vehicle v, int seat) const {
    if (!v.valid() || !m_caps.isSeatFree) return false;
    uint64_t args[3] = {};
    PackEntity(v, args);
    args[2] = static_cast<uint64_t>(static_cast<int64_t>(seat));
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::IS_VEHICLE_SEAT_FREE, args, 3, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

Ped PassengerMod::GetPedInSeat(Vehicle v, int seat) const {
    if (!v.valid() || !m_caps.getPedInSeat) return Ped{};
    uint64_t args[3] = {};
    PackEntity(v, args);
    args[2] = static_cast<uint64_t>(static_cast<int64_t>(seat));
    uint64_t ret[2] = {0, 0};
    if (!m_backend.InvokeNative(natives::GET_PED_IN_VEHICLE_SEAT, args, 3, ret, 2)) return Ped{};
    return UnpackEntity(ret);
}

int PassengerMod::GetDoorLockStatus(Vehicle v) const {
    if (!v.valid() || !m_caps.getDoorLockStatus) return 1;
    uint64_t args[2] = {};
    PackEntity(v, args);
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::GET_VEHICLE_DOOR_LOCK_STATUS, args, 2, ret, 1)) return 1;
    return static_cast<int>(static_cast<int32_t>(ret[0] & 0xFFFFFFFFull));
}

void PassengerMod::SetDoorsLocked(Vehicle v, int lockStatus) const {
    if (!v.valid()) return;
    if (m_caps.setDoorsLocked) {
        uint64_t args[3] = {};
        PackEntity(v, args);
        args[2] = static_cast<uint64_t>(static_cast<uint32_t>(lockStatus));
        m_backend.InvokeNative(natives::SET_VEHICLE_DOORS_LOCKED, args, 3, nullptr, 0);
    }
    if (lockStatus <= 1 && m_caps.setDoorsLockedForAll) {
        uint64_t args[3] = {};
        PackEntity(v, args);
        args[2] = 0;  // locked = FALSE
        m_backend.InvokeNative(natives::SET_VEHICLE_DOORS_LOCKED_FOR_ALL_PLAYERS, args, 3, nullptr, 0);
    }
}

void PassengerMod::ClearPedTasks(Ped p) const {
    if (!p.valid() || !m_caps.clearPedTasks) return;
    // GTA VI 1.0.2.1 signature: CLEAR_PED_TASKS(Ped, BOOL, BOOL)
    uint64_t args[4] = {};
    PackEntity(p, args);
    args[2] = 1;
    args[3] = 1;
    m_backend.InvokeNative(natives::CLEAR_PED_TASKS, args, 4, nullptr, 0);
}

bool PassengerMod::TaskEnterVehicle(
    Ped p,
    Vehicle v,
    int timeoutMs,
    int seat,
    float speed,
    int flags) const {
    if (!p.valid() || !v.valid() || !m_caps.taskEnterVehicle) return false;
    // Title build 1.0.2.1 signature: TASK_ENTER_VEHICLE(Ped, Vehicle, int timeoutMs, int seat, float speed, int flags)
    uint64_t args[8] = {};
    PackEntity(p, args);
    PackEntity(v, &args[2]);
    args[4] = static_cast<uint64_t>(static_cast<int64_t>(timeoutMs));
    args[5] = static_cast<uint64_t>(static_cast<int64_t>(seat));
    args[6] = FloatToCell(speed);
    args[7] = static_cast<uint64_t>(static_cast<uint32_t>(flags));
    return m_backend.InvokeNative(natives::TASK_ENTER_VEHICLE, args, 8, nullptr, 0);
}

}  // namespace be_passenger
