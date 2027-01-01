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
constexpr double kExitConfirmThresholdSeconds = 0.45;
constexpr double kBodyHealthCalibrateSeconds = 0.50;
constexpr float kThreatBulletRadius = 35.0f;
constexpr float kThreatExplosionRadius = 45.0f;
constexpr float kThreatBodyDamageDelta = 0.15f;
constexpr int kEnterTimeoutMs = -1;  // -1 disables RAGE's automatic timeout teleport into fleeing cars!
constexpr int kEnterFreeSeatFlags = 1 | 64;  // Preserve the established free-seat request.
// 1.0.2.1 CVehicleEnterExitFlags bit indices. On a marked pillion avoid
// WarpIfDoorBlocked (6) and request DontDefaultWarpIfDoorBlocked (8) and DontJackAnyone (14).
constexpr int kMarkedPillionFlags = 1 | (1 << 8) | (1 << 14);
// The previous occupied-seat request (1 | 8) produced instant placement.
// Use the JackIfOccupied bit without Warp. Keep normal free-seat entry separate.
constexpr int kEnterOccupiedPassenger = 1 | (1 << 2);
constexpr double kPassengerReactionSeconds = 6.0;
constexpr int kMaxSanePassengers = 15;  // 16 total including the driver
constexpr double kOccupantRefreshSeconds = 0.20;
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
    m_boardingStop.reset();
    m_boardingActive = false;
    m_boardingVehicle = Vehicle{};
    m_sessionMaxPassengers = 0;
    m_originalDriver = {};
    m_boardingPassenger = {};
    m_sawPassengerTarget = false;
    m_pendingExit.reset();
    m_notifyPending = false;
    m_sessionBike = false;
    m_boardingElapsedSeconds = 0.0;
    m_boardingStartDist = 0.0f;
    m_threatReleased = false;
    m_occupantRefresh = 0.0;
    m_passengerSessionActive = false;
    m_pendingReadinessCleanup = false;
    m_wasSeatedInSession = false;
    m_bodyHealthCalibrated = false;
    m_sessionSeat = -2;
    m_loggedSeat = m_loggedShuffleReset = m_loggedShuffleInput = m_loggedJack = m_loggedTarget = false;
    m_shuffleOriginal.reset();
    m_interruptOriginal.reset();
    m_protectedDriver = {};
    m_dragOriginal.reset();
    m_jackerOriginal.reset();
    m_passengerReactionOriginal.reset();
    m_passengerJackOriginal.reset();
    m_sessionGraceSeconds = 0.0;
    m_seatedElapsedSeconds = 0.0;
    m_exitConfirmSeconds = 0.0;
    m_sessionInitialWantedLevel = 0;
    m_sessionPlayerPed = Ped{};
    m_sessionVehicle = Vehicle{};
    m_sessionVehInitialBodyHealth = 1.0f;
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
    m_caps.getEntityModel = m_backend.NativeExists(natives::GET_ENTITY_MODEL);
    m_caps.hasBeenDamagedByPed = m_backend.NativeExists(natives::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_PED);
    m_caps.hasBeenDamagedByVehicle = m_backend.NativeExists(natives::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE);
    m_caps.clearLastDamage = m_backend.NativeExists(natives::CLEAR_ENTITY_LAST_DAMAGE_ENTITY);
    m_caps.isPedDeadOrDying = m_backend.NativeExists(natives::IS_PED_DEAD_OR_DYING);
    m_caps.isPedInAnyVehicle = m_backend.NativeExists(natives::IS_PED_IN_ANY_VEHICLE);
    m_caps.isPedGettingIntoVehicle = m_backend.NativeExists(natives::IS_PED_GETTING_INTO_A_VEHICLE);
    m_caps.getVehiclePedIsEntering = m_backend.NativeExists(natives::GET_VEHICLE_PED_IS_ENTERING);
    m_caps.getVehiclePedIsUsing = m_backend.NativeExists(natives::GET_VEHICLE_PED_IS_USING);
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
    m_caps.isPedJacking = m_backend.NativeExists(natives::IS_PED_JACKING);
    m_caps.isControlPressed = m_backend.NativeExists(natives::IS_CONTROL_PRESSED);
    m_caps.disableControlAction = m_backend.NativeExists(natives::DISABLE_CONTROL_ACTION);
    m_caps.getJackTarget = m_backend.NativeExists(natives::GET_JACK_TARGET);
    m_caps.getPedConfigFlag = m_backend.NativeExists(natives::GET_PED_CONFIG_FLAG);
    m_caps.isPedSittingInVehicle = m_backend.NativeExists(natives::IS_PED_SITTING_IN_VEHICLE);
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
    m_caps.getVehicleModelSeats = m_backend.NativeExists(natives::GET_VEHICLE_MODEL_NUMBER_OF_SEATS);
    m_caps.isSeatFree = m_backend.NativeExists(natives::IS_VEHICLE_SEAT_FREE);
    m_caps.isSeatWarpOnly = m_backend.NativeExists(natives::IS_SEAT_WARP_ONLY);
    m_caps.getPedInSeat = m_backend.NativeExists(natives::GET_PED_IN_VEHICLE_SEAT);
    m_caps.getSeatPedIsUsing = m_backend.NativeExists(natives::GET_SEAT_PED_IS_USING);
    m_caps.getDoorLockStatus = m_backend.NativeExists(natives::GET_VEHICLE_DOOR_LOCK_STATUS);
    m_caps.setDoorsLocked = m_backend.NativeExists(natives::SET_VEHICLE_DOORS_LOCKED);
    m_caps.setDoorsLockedForAll = m_backend.NativeExists(natives::SET_VEHICLE_DOORS_LOCKED_FOR_ALL_PLAYERS);
    m_caps.startLosProbe = m_backend.NativeExists(natives::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE);
    m_caps.getShapeTestResult = m_backend.NativeExists(natives::GET_SHAPE_TEST_RESULT);
    m_caps.clearPedTasks = m_backend.NativeExists(natives::CLEAR_PED_TASKS);
    m_caps.getScriptTaskStatus = m_backend.NativeExists(natives::GET_SCRIPT_TASK_STATUS);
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

    if (input.newControllerHold) {
        m_dpadLeftHoldSeconds = 0.0;
        m_dpadLeftTriggered = false;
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

    // Reconcile by ped, not seat. A passenger may move or a driver may spawn late.
    for (auto& entry : m_calmedNpcs) entry.present = false;
    const uint32_t playerGroup = GetPedRelationshipGroupHash(playerPed);
    int added = 0;
    for (int seat = -1; seat < maxPassengers; ++seat) {
        const Ped npc = GetPedInSeat(veh, seat);
        // Do not block the exit animation or keep the displaced passenger's old task.
        if (!npc.valid() || npc == playerPed || npc == m_boardingPassenger ||
            !DoesEntityExist(npc) || IsEntityDead(npc)) continue;

        auto it = std::find_if(m_calmedNpcs.begin(), m_calmedNpcs.end(),
                               [&](const CalmedNpc& entry) { return entry.ped == npc; });
        if (it == m_calmedNpcs.end()) {
            uint64_t args[2]{}, result{};
            PackEntity(npc, args);
            if (m_backend.NativeExists(natives::IS_PED_A_PLAYER) &&
                m_backend.InvokeNative(natives::IS_PED_A_PLAYER, args, 2, &result, 1) &&
                (result & 0xFF)) continue;
            m_calmedNpcs.emplace_back().ped = npc;
            it = m_calmedNpcs.end() - 1;
            ++added;
        }
        if (it->present) continue;
        it->present = true;

        // Retry transient reads, but never overwrite the saved group with our own.
        if (playerGroup && m_caps.setPedRelGroup) {
            uint32_t current = GetPedRelationshipGroupHash(npc);
            if (!current && !it->relGroupChanged) current = GetPedDefaultRelationshipGroupHash(npc);
            if (current && current != playerGroup) {
                if (!it->relGroupChanged) it->originalRelGroup = current;
                SetPedRelationshipGroupHash(npc, playerGroup);
                it->relGroupChanged = true;
            }
        }
        if (m_build1021Verified && m_caps.setPedConfigFlag) {
            ApplyFlag(npc, natives::kPedConfigFlagPreventJackReaction, it->preventJack);
            ApplyFlag(npc, natives::kPedConfigFlagPreventDraggedThreat, it->preventDragged);
            ApplyFlag(npc, natives::kPedConfigFlagStayInCarOnJack, it->stayOnJack);
        }
        SetBlockingOfNonTemporaryEvents(npc, true);
        if (m_build1021Verified) SetPedCombatAttributes(npc, natives::kCombatAttrLeaveVehicles, false);
        SetPedKeepTask(npc, true);
    }
    std::erase_if(m_calmedNpcs, [&](const CalmedNpc& entry) {
        if (entry.present) return false;
        // A seat query can briefly return no handle while a door opens.
        if (DoesEntityExist(entry.ped) && IsPedSittingInVehicle(entry.ped, veh)) return false;
        RestoreSingleNpc(entry);
        return true;
    });
    if (added) {
        char msg[128];
        std::snprintf(msg, sizeof(msg), "Calmed %d new occupant(s), tracking %zu (mode=%u)",
                      added, m_calmedNpcs.size(), static_cast<unsigned>(m_config.npcCalmMode));
        m_backend.Log(LogLevel::Info, msg);
    }
}

void PassengerMod::UpdateOccupants(double dtSeconds, Ped playerPed) {
    if (m_config.npcCalmMode == NpcCalmMode::Off || m_threatReleased) return;
    if (m_config.npcCalmMode == NpcCalmMode::Friendly) {
        const char* reason = nullptr;
        if (DetectWorldThreatForFriendlyNpcs(playerPed, reason)) {
            RestoreNpcWorldReactions(reason);
            return;
        }
    }
    // Entry tasks can reset reactions before the player sits down. Cover that
    // whole transition and the first seated frames, then refresh at 5 Hz.
    m_occupantRefresh -= dtSeconds;
    if (m_seatedElapsedSeconds < kBodyHealthCalibrateSeconds || m_occupantRefresh <= 0.0) {
        CalmVehicleOccupants(playerPed, m_sessionVehicle, m_sessionMaxPassengers);
        m_occupantRefresh = kOccupantRefreshSeconds;
    } else {
        // Traffic tasks can clear event blocking on a single frame.
        for (const auto& entry : m_calmedNpcs) {
            if (DoesEntityExist(entry.ped) && IsPedSittingInVehicle(entry.ped, m_sessionVehicle)) {
                SetBlockingOfNonTemporaryEvents(entry.ped, true);
            }
        }
    }
}

bool PassengerMod::DetectWorldThreatForFriendlyNpcs(Ped playerPed, const char*& outReason) const {
    outReason = nullptr;
    if (!playerPed.valid() || !DoesEntityExist(playerPed)) return false;

    // 1) New police wanted level or escalation during the ride (pre-existing stars do not
    //    immediately cancel Friendly mode on the first seated frame).
    if (m_caps.getPlayerWantedLevel) {
        const int curWanted = GetPlayerWantedLevel(playerPed);
        if (curWanted > m_sessionInitialWantedLevel) {
            outReason = "wanted level / police";
            return true;
        }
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

    // 4) Vehicle or occupants harmed / significant crash (only after entry-door bump calibration).
    if (m_sessionVehicle.valid() && DoesEntityExist(m_sessionVehicle)) {
        if (m_bodyHealthCalibrated && m_caps.hasBeenDamagedByPed &&
            HasEntityBeenDamagedByPed(m_sessionVehicle)) {
            outReason = "vehicle attacked by ped";
            return true;
        }
        if (m_bodyHealthCalibrated && m_caps.getVehicleBodyHealth) {
            const float curHealth = GetVehicleBodyHealth(m_sessionVehicle);
            if (curHealth + kThreatBodyDamageDelta < m_sessionVehInitialBodyHealth) {
                outReason = "vehicle damaged / crash";
                return true;
            }
        }
    }

    if (m_bodyHealthCalibrated) {
        for (const CalmedNpc& entry : m_calmedNpcs) {
            if (entry.ped.valid() && DoesEntityExist(entry.ped)) {
                if (m_caps.hasBeenDamagedByPed && HasEntityBeenDamagedByPed(entry.ped)) {
                    outReason = "occupant harmed";
                    return true;
                }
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
        RestoreFlag(npc, natives::kPedConfigFlagPreventJackReaction, entry.preventJack);
        RestoreFlag(npc, natives::kPedConfigFlagPreventDraggedThreat, entry.preventDragged);
        RestoreFlag(npc, natives::kPedConfigFlagStayInCarOnJack, entry.stayOnJack);
    }
    if (entry.relGroupChanged && entry.originalRelGroup != 0u && m_caps.setPedRelGroup) {
        SetPedRelationshipGroupHash(npc, entry.originalRelGroup);
    }
}

void PassengerMod::RestoreNpcWorldReactions(const char* reason) {
    if (m_threatReleased) return;
    if (m_config.npcCalmMode == NpcCalmMode::IgnoreEverything) {
        return;  // User explicitly chose full ignore mode until exit.
    }
    m_threatReleased = true;
    ReleaseCalmedNpcs();

    char msg[160];
    std::snprintf(msg, sizeof(msg), "Woke vehicle NPCs for world threat (%s)", reason ? reason : "threat");
    m_backend.Log(LogLevel::Info, msg);
}

void PassengerMod::ReleasePassengerFlags() {
    // The target identity must survive a live switch to Off during boarding.
    if ((m_passengerReactionOriginal || m_passengerJackOriginal) &&
        m_boardingPassenger.valid() && DoesEntityExist(m_boardingPassenger)) {
        RestoreFlag(m_boardingPassenger, natives::kPedConfigFlagPreventJackReaction,
                    m_passengerReactionOriginal);
        RestoreFlag(m_boardingPassenger, natives::kPedConfigFlagNotAllowedToJackPlayers,
                    m_passengerJackOriginal);
    }
    m_passengerReactionOriginal.reset();
    m_passengerJackOriginal.reset();
}

void PassengerMod::ReleaseCalmedNpcs() {
    ReleasePassengerFlags();
    ReleaseDriver();
    for (const CalmedNpc& entry : m_calmedNpcs) {
        RestoreSingleNpc(entry);
    }
    m_calmedNpcs.clear();
}

// An unreadable flag is not an unset flag. Save it only on a successful
// read/write pair, and never replace the original value on a refresh.
void PassengerMod::ApplyFlag(Ped ped, int id, std::optional<bool>& original) {
    if (!m_build1021Verified || !m_caps.setPedConfigFlag) return;
    if (original.has_value()) {
        SetPedConfigFlag(ped, id, true);
        return;
    }
    const auto value = GetPedConfigFlag(ped, id);
    if (value && SetPedConfigFlag(ped, id, true)) original = value;
}

void PassengerMod::RestoreFlag(Ped ped, int id, const std::optional<bool>& original) {
    if (m_build1021Verified && original) SetPedConfigFlag(ped, id, *original);
}

void PassengerMod::ClearPlayerFlags(Ped ped, bool clearShuffle, bool clearInterrupt) {
    const Ped target = m_sessionPlayerPed.valid() ? m_sessionPlayerPed : ped;
    const bool exists = target.valid() && DoesEntityExist(target);
    if (clearShuffle) {
        if (exists) RestoreFlag(target, natives::kPedConfigFlagPreventAutoShuffle, m_shuffleOriginal);
        m_shuffleOriginal.reset();
    }
    if (clearInterrupt) {
        if (exists) RestoreFlag(target, natives::kPedConfigFlagAllowInterruptEntry, m_interruptOriginal);
        m_interruptOriginal.reset();
    }
}

void PassengerMod::ReleaseDriver() {
    if (m_protectedDriver.valid() && DoesEntityExist(m_protectedDriver)) {
        RestoreFlag(m_protectedDriver, natives::kPedConfigFlagDontAllowDraggedOut, m_dragOriginal);
        RestoreFlag(m_protectedDriver, natives::kPedConfigFlagJackerDoesntGetIn, m_jackerOriginal);
    }
    m_protectedDriver = {};
    m_dragOriginal.reset();
    m_jackerOriginal.reset();
}

// Slot 0 has a route to an occupied driver seat, including the pillion.
// Flag 51 on the player covers auto-shuffle. Flags 3 and 46 belong on
// the potential victim, not on the passenger trying to stay seated.
void PassengerMod::ProtectDriver(Ped driver) {
    if (!m_build1021Verified || !m_config.preventAutoShuffle || m_sessionSeat != 0 ||
        m_config.npcCalmMode == NpcCalmMode::Off || m_threatReleased ||
        !driver.valid() || driver == m_sessionPlayerPed ||
        !DoesEntityExist(driver) || IsEntityDead(driver)) {
        ReleaseDriver();
        return;
    }
    if (driver != m_protectedDriver) {
        ReleaseDriver();
        uint64_t args[2]{}, result{};
        PackEntity(driver, args);
        if (!m_backend.NativeExists(natives::IS_PED_A_PLAYER) ||
            !m_backend.InvokeNative(natives::IS_PED_A_PLAYER, args, 2, &result, 1) ||
            (result & 0xFF)) return;
        m_protectedDriver = driver;
    }
    ApplyFlag(driver, natives::kPedConfigFlagDontAllowDraggedOut, m_dragOriginal);
    ApplyFlag(driver, natives::kPedConfigFlagJackerDoesntGetIn, m_jackerOriginal);
}

void PassengerMod::CleanupSession(Ped currentPlayerPed, bool cancelTasksIfBoarding, const char* reason) {
    const bool samePed =
        currentPlayerPed.valid() &&
        (!m_sessionPlayerPed.valid() || currentPlayerPed == m_sessionPlayerPed);
    const bool inGameplay =
        (!m_caps.isGameplayCamRendering || IsGameplayCamRendering()) &&
        (!m_caps.isCutsceneActive || !IsCutsceneActive());

    if (cancelTasksIfBoarding && m_boardingActive && samePed && inGameplay &&
        DoesEntityExist(currentPlayerPed) && !IsEntityDead(currentPlayerPed) &&
        !IsPedRagdoll(currentPlayerPed) && !IsPedInAnyVehicle(currentPlayerPed) &&
        m_boardingVehicle.valid() && DoesEntityExist(m_boardingVehicle) &&
        !IsLoadingScreenActive() && !IsScreenFadedOut()) {
        const Vehicle entering = GetVehiclePedIsEntering(currentPlayerPed);
        if (m_caps.clearPedTasks && (!entering.valid() || entering == m_boardingVehicle)) {
            const int status = EntryTaskStatus(currentPlayerPed);
            // An already finished task with no entry target can have been
            // replaced by an unrelated action while we waited for the door.
            const bool sent = (status != 7 || entering.valid()) && ClearPedTasks(currentPlayerPed);
            char msg[160];
            std::snprintf(msg, sizeof(msg),
                "Boarding stop t=%.2fs targetSeen=%d entryTask=%d clearSent=%d",
                m_boardingElapsedSeconds, entering.valid(), status, sent);
            m_backend.Log(LogLevel::Info, msg);
            if (m_config.enabled && (status == 0 || status == 1))
                m_boardingStop = BoardingStop{currentPlayerPed, m_boardingVehicle, entering.valid()};
        }
    }

    ClearPlayerFlags(currentPlayerPed, /*clearShuffle=*/true, /*clearInterrupt=*/true);
    ReleaseCalmedNpcs();

    m_boardingActive = false;
    m_boardingVehicle = Vehicle{};
    m_sessionMaxPassengers = 0;
    m_originalDriver = {};
    m_boardingPassenger = {};
    m_sawPassengerTarget = false;
    m_pendingExit.reset();
    m_notifyPending = false;
    m_sessionBike = false;
    m_boardingElapsedSeconds = 0.0;
    m_boardingStartDist = 0.0f;
    m_threatReleased = false;
    m_occupantRefresh = 0.0;
    m_passengerSessionActive = false;
    m_wasSeatedInSession = false;
    m_bodyHealthCalibrated = false;
    m_sessionSeat = -2;
    m_loggedSeat = m_loggedShuffleReset = m_loggedShuffleInput = m_loggedJack = m_loggedTarget = false;
    m_sessionGraceSeconds = 0.0;
    m_seatedElapsedSeconds = 0.0;
    m_exitConfirmSeconds = 0.0;
    m_sessionInitialWantedLevel = 0;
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
    std::snprintf(msg, sizeof(msg), "Boarding cancellation requested (%s)", reason ? reason : "unknown");
    m_backend.Log(LogLevel::Info, msg);
}

// A successful native invocation does not guarantee that the approach stopped.
// Check only during the cancellation cooldown. Never retry after losing the
// original target, or without a queued/running scripted vehicle entry.
void PassengerMod::CheckBoardingStop(double dtSeconds, Ped player) {
    auto& stop = *m_boardingStop;
    stop.elapsed += dtSeconds;
    if (stop.elapsed > 0.35 || player != stop.player || !DoesEntityExist(player) ||
        IsEntityDead(player) || IsPedDeadOrDying(player) || IsPedRagdoll(player) ||
        IsPedInAnyVehicle(player) || IsBlockedByGameUiOrPhone(player) ||
        !DoesEntityExist(stop.vehicle) || IsEntityDead(stop.vehicle)) {
        m_boardingStop.reset();
        return;
    }
    const Vehicle entering = GetVehiclePedIsEntering(player);
    if ((entering.valid() || stop.targetSeen) && entering != stop.vehicle) {
        m_boardingStop.reset();
        return;
    }
    stop.targetSeen = entering.valid();
    const int status = EntryTaskStatus(player);
    if (status != 0 && status != 1) {
        m_backend.Log(LogLevel::Info, status == 7 ? "Boarding stop: entry task inactive"
                                                  : "Boarding stop: entry task unconfirmed");
        m_boardingStop.reset();
        return;
    }
    if (!stop.retried && stop.elapsed >= 0.10) {
        stop.retried = true;
        m_backend.Log(LogLevel::Info, ClearPedTasks(player) ? "Boarding stop: retry sent"
                                                            : "Boarding stop: retry failed");
    } else if (stop.retried && stop.elapsed >= 0.25) {
        m_backend.Log(LogLevel::Info, "Boarding stop: entry task still active after retry");
        m_boardingStop.reset();
    }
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

    const Vehicle entering = GetVehiclePedIsEntering(playerPed);
    if (entering.valid() && entering != m_boardingVehicle) {
        CleanupSession(playerPed, false, "entry target changed");
        return true;
    }
    // Guard on the first frame, even when automatic seat retention is off.
    const bool inside = IsPedInAnyVehicle(playerPed);
    if (!inside && DoesEntityExist(m_boardingVehicle)) {
        if (const char* reason = UnsafeEntryReason(playerPed, m_boardingVehicle)) {
            CancelActiveBoarding(playerPed, reason);
            return true;
        }
    }
    if (m_notifyPending && entering == m_boardingVehicle && IsPedGettingIntoVehicle(playerPed))
        NotifyBoarding();

    // Once the player is seated inside, boarding succeeded; clear entry-interrupt flag 44
    // while keeping auto-shuffle flag 51 active until exit.
    if (inside) {
        if (m_boardingPassenger.valid()) {
            char msg[160];
            std::snprintf(msg, sizeof(msg),
                "Occupied entry: flags=%d requestToVehicle=%.2fs passengerTargetSeen=%d",
                kEnterOccupiedPassenger, m_boardingElapsedSeconds + dtSeconds, m_sawPassengerTarget);
            m_backend.Log(LogLevel::Info, msg);
        }
        ClearPlayerFlags(playerPed, /*clearShuffle=*/false, /*clearInterrupt=*/true);
        m_wasSeatedInSession = true;
        m_seatedElapsedSeconds = 0.0;
        m_exitConfirmSeconds = 0.0;
        m_bodyHealthCalibrated = false;
        m_boardingActive = false;
        m_boardingElapsedSeconds = 0.0;
        return false;
    }

    m_boardingElapsedSeconds += dtSeconds;

    // Allow time to release movement held at the trigger, never discard a fresh tap.
    if (!input.moveCancelRequested) m_moveHeldAtStart = false;
    if (input.moveCancelRequested && (!m_moveHeldAtStart ||
                                      m_boardingElapsedSeconds >= kBoardingCancelGraceSeconds)) {
        CancelActiveBoarding(playerPed, "player movement input");
        return true;
    }

    // 2) Target vehicle disappeared or drove away -> abort before RAGE can warp or chase forever.
    if (!m_boardingVehicle.valid() || !DoesEntityExist(m_boardingVehicle) || IsEntityDead(m_boardingVehicle)) {
        CleanupSession(playerPed, false, "vehicle gone");
        return true;
    }

    const Vec3 vehiclePos = GetEntityCoords(m_boardingVehicle);
    const float dist = Distance3D(GetEntityCoords(playerPed), vehiclePos);
    const float vehSpeed = m_caps.getEntitySpeed ? GetEntitySpeed(m_boardingVehicle) : 0.0f;
    const float maxChaseDist = std::max(m_config.maxSearchDistance + 5.0f, m_boardingStartDist + 4.5f);

    // A running player can keep the gap constant while chasing a departing car.
    const bool chasing = !entering.valid() && dist > 2.5f && dist >= m_boardingStartDist - 0.5f &&
                         Distance3D(vehiclePos, m_boardingStartPos) > 4.0f;
    if (dist > maxChaseDist || chasing) {
        CancelActiveBoarding(playerPed, "vehicle drove away");
        return true;
    }
    if (dist > 3.5f && vehSpeed > std::max(6.5f, m_config.maxVehicleSpeedMps * 0.75f)) {
        CancelActiveBoarding(playerPed, "vehicle accelerated away");
        return true;
    }
    // A motorcycle can advertise a free seat but decline the scripted animation.
    // Release the rider promptly if the task ended before boarding even started.
    if (m_sessionBike && m_notifyPending && m_boardingElapsedSeconds >= 1.0 &&
        !entering.valid() && !IsPedGettingIntoVehicle(playerPed) && EntryTaskStatus(playerPed) == 7) {
        CleanupSession(playerPed, false, "pillion entry inactive before mount");
        if (m_config.showToasts) m_backend.Toast("Pillion animation unavailable", 1800);
        return true;
    }
    if (m_boardingElapsedSeconds > kBoardingMaxChaseSeconds) {
        if (m_config.showToasts) m_backend.Toast("Could not board vehicle", 1500);
        // The game can report no target until the player reaches the door.
        CancelActiveBoarding(playerPed, "boarding timed out");
        return true;
    }

    UpdateOccupants(dtSeconds, playerPed);
    if (m_sessionSeat == 0) ProtectDriver(GetPedInSeat(m_boardingVehicle, -1));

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

bool PassengerMod::IsJackingDriver(Ped playerPed, Vehicle veh) const {
    if (!m_caps.getJackTarget || !m_caps.getPedInSeat) return false;
    uint64_t args[2]{}, result[2]{};
    PackEntity(playerPed, args);
    if (!m_backend.InvokeNative(natives::GET_JACK_TARGET, args, 2, result, 2)) return false;
    const Ped target = UnpackEntity(result);
    return target.valid() && target != playerPed &&
           (target == m_originalDriver || target == GetPedInSeat(veh, -1));
}

const char* PassengerMod::UnsafeEntryReason(Ped player, Vehicle veh) {
    uint64_t args[2]{}, result[2]{};
    PackEntity(player, args);
    if (m_sessionBike) {
        Ped rider{}, passenger{};
        if (!ReadSeat(veh, -1, rider) || rider != m_originalDriver) return "motorcycle rider changed";
        if (!ReadSeat(veh, 0, passenger) || (passenger.valid() && passenger != player))
            return "pillion no longer free";
    }
    if (m_boardingPassenger.valid()) {
        Ped driver{}, passenger{};
        if (!ReadSeat(veh, -1, driver) || driver != m_originalDriver)
            return "driver changed during passenger removal";
        // An empty seat is normal once the passenger has been pulled out.
        if (!ReadSeat(veh, 0, passenger) ||
            (passenger.valid() && passenger != player &&
             (passenger != m_boardingPassenger || !IsReplaceablePassenger(passenger))))
            return "occupied passenger seat changed";
        if (!m_backend.InvokeNative(natives::GET_JACK_TARGET, args, 2, result, 2))
            return "passenger target unreadable";
        const Ped target = UnpackEntity(result);
        if (m_boardingActive && target == m_boardingPassenger && !m_sawPassengerTarget) {
            m_sawPassengerTarget = true;
            m_backend.Log(LogLevel::Info, "Occupied entry: original front passenger targeted");
        }
        if (target.valid() && target != m_boardingPassenger)
            return target == driver ? "entry targeted the driver" : "unexpected passenger target";
    } else if (IsJackingDriver(player, veh)) {
        return "entry targeted the driver";
    }
    if (IsPedGettingIntoVehicle(player) && GetVehiclePedIsEntering(player) == veh &&
        m_backend.NativeExists(natives::GET_SEAT_PED_IS_TRYING_TO_ENTER) &&
        m_backend.InvokeNative(natives::GET_SEAT_PED_IS_TRYING_TO_ENTER, args, 2, result, 1)) {
        const int seat = static_cast<int32_t>(result[0]);
        if (seat == -1) return "entry targeted the driver";
        if (m_boardingPassenger.valid() && seat > 0) return "entry targeted a different seat";
    }
    return nullptr;
}

void PassengerMod::GuardPassengerSeat(Ped player) {
    if (!m_build1021Verified || !m_caps.getSeatPedIsUsing ||
        GetVehiclePedIsUsing(player) != m_sessionVehicle || IsPedRagdoll(player)) return;

    const bool sitting = IsPedSittingInVehicle(player, m_sessionVehicle);
    const int seat = GetSeatPedIsUsing(player);
    Ped driver{};
    if (!ReadSeat(m_sessionVehicle, -1, driver)) return;
    const bool takeover = sitting && seat == -1 && driver == player;
    const bool confirmed = sitting && seat >= 0 && seat < m_sessionMaxPassengers &&
                           GetPedInSeat(m_sessionVehicle, seat) == player;
    if (confirmed) {
        m_sessionSeat = seat;
        ProtectDriver(driver);
    }

    bool input = false;
    bool blocked = false;
    if (confirmed && seat == 0 && m_config.preventAutoShuffle &&
        !IsPedUsingPhone(player) && !IsShopMenuOpen(player)) {
        // This action is disabled for one frame only. Exit, aim and fire stay live.
        uint64_t args[3]{0, natives::kInputVehShuffle, 1}, value{};
        input = m_caps.isControlPressed &&
                m_backend.InvokeNative(natives::IS_CONTROL_PRESSED, args, 2, &value, 1) && (value & 0xFF);
        blocked = m_caps.disableControlAction &&
                  m_backend.InvokeNative(natives::DISABLE_CONTROL_ACTION, args, 3, nullptr, 0);
    }
    uint64_t args[2]{}, value{};
    PackEntity(player, args);
    // Jacking can start during a transition where the seat reads are ambiguous.
    const bool jacking = m_caps.isPedJacking &&
        m_backend.InvokeNative(natives::IS_PED_JACKING, args, 2, &value, 1) && (value & 0xFF);
    const bool targeted = IsJackingDriver(player, m_sessionVehicle);
    if ((confirmed && !m_loggedSeat) || takeover || (input && !m_loggedShuffleInput) ||
        (jacking && !m_loggedJack) || (targeted && !m_loggedTarget)) {
        char msg[256];
        std::snprintf(msg, sizeof(msg),
            "Passenger %s t=%.2fs seat=%d bike=%d originalDriver=%d shuffleInput=%d blocked=%d "
            "jacking=%d driverTarget=%d flagsApplied[51,3,46]=%d,%d,%d",
            takeover ? "driver seat confirmed" : (confirmed ? "seat confirmed" : "in transition"),
            m_seatedElapsedSeconds,
            seat, m_sessionBike, driver.valid() && driver == m_originalDriver, input, blocked,
            jacking, targeted, m_shuffleOriginal.has_value(), m_dragOriginal.has_value(),
            m_jackerOriginal.has_value());
        m_backend.Log(takeover || targeted ? LogLevel::Warn : LogLevel::Info, msg);
        m_loggedSeat |= confirmed;
        m_loggedShuffleInput |= input;
        m_loggedJack |= jacking;
        m_loggedTarget |= targeted;
    }
    // Never clear a seated player's tasks or undo an ejection by warping.
    if (takeover) CleanupSession(player, false, "confirmed driver seat");
}

void PassengerMod::MaintainPassengerSeatState(double dtSeconds, Ped playerPed) {
    if (!m_passengerSessionActive) return;

    if (m_sessionPlayerPed.valid() && playerPed != m_sessionPlayerPed) {
        CleanupSession(playerPed, /*cancelTasksIfBoarding=*/false, "session player changed");
        return;
    }

    if (m_sessionVehicle.valid() && (!DoesEntityExist(m_sessionVehicle) || IsEntityDead(m_sessionVehicle))) {
        CleanupSession(playerPed, /*cancelTasksIfBoarding=*/false, "session vehicle gone");
        return;
    }

    const bool inVeh = IsPedInAnyVehicle(playerPed);
    const bool gettingIn = IsPedGettingIntoVehicle(playerPed);

    if (inVeh && m_sessionVehicle.valid() && m_caps.getVehiclePedIsUsing) {
        const Vehicle curVeh = GetVehiclePedIsUsing(playerPed);
        if (curVeh.valid() && curVeh != m_sessionVehicle) {
            CleanupSession(playerPed, /*cancelTasksIfBoarding=*/false, "entered different vehicle");
            return;
        }
    }

    if (m_config.preventAutoShuffle && m_build1021Verified && m_caps.setPedConfigFlag &&
        (inVeh || gettingIn || m_sessionGraceSeconds > 0.0 ||
         (m_wasSeatedInSession && m_exitConfirmSeconds < kExitConfirmThresholdSeconds))) {
        if (inVeh && m_shuffleOriginal && !m_loggedShuffleReset &&
            GetPedConfigFlag(playerPed, natives::kPedConfigFlagPreventAutoShuffle) == false) {
            m_backend.Log(LogLevel::Warn, "Passenger flag 51 was cleared during ride, reapplying");
            m_loggedShuffleReset = true;
        }
        ApplyFlag(playerPed, natives::kPedConfigFlagPreventAutoShuffle, m_shuffleOriginal);
    }

    if (inVeh) {
        if (m_notifyPending && GetPedInSeat(m_sessionVehicle, m_sessionSeat) == playerPed) {
            NotifyBoarding();
        }
        // Keep session active while seated; grace resets once inside and interrupt flag 44 is no longer needed.
        ClearPlayerFlags(playerPed, /*clearShuffle=*/false, /*clearInterrupt=*/true);
        m_wasSeatedInSession = true;
        m_sessionGraceSeconds = 0.0;
        m_exitConfirmSeconds = 0.0;
        m_seatedElapsedSeconds += dtSeconds;
        if (m_boardingPassenger.valid() && m_seatedElapsedSeconds >= kPassengerReactionSeconds) {
            ReleasePassengerFlags();
            m_boardingPassenger = {};
        }

        // Calibrate baseline damage/body health shortly after settling into the seat so entry door
        // bumps do not immediately trigger a false crash wake.
        if (!m_bodyHealthCalibrated && !m_threatReleased && m_config.npcCalmMode == NpcCalmMode::Friendly &&
            m_seatedElapsedSeconds >= kBodyHealthCalibrateSeconds) {
            m_bodyHealthCalibrated = true;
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
        }

        UpdateOccupants(dtSeconds, playerPed);
        GuardPassengerSeat(playerPed);
        return;
    }

    // A successful direct-placement invocation can still be declined by the title.
    // Avoid leaving a driver calmed for the full animated entry grace period.
    if (m_notifyPending && !m_boardingActive && !m_wasSeatedInSession &&
        m_sessionGraceSeconds <= kSessionEnterGraceSeconds - 1.0) {
        CleanupSession(playerPed, false, "direct placement unconfirmed");
        if (m_config.showToasts) m_backend.Toast("Passenger seat unavailable", 1500);
        return;
    }
    if (gettingIn && m_sessionGraceSeconds > 0.0) {
        m_exitConfirmSeconds = 0.0;
        return;
    }

    // Require brief consecutive on-foot confirmation after being seated so a 1-frame flicker of
    // IS_PED_IN_ANY_VEHICLE never drops flag 51 or calmed NPCs mid-ride.
    if (!inVeh && !gettingIn && m_sessionGraceSeconds <= 0.0) {
        if (m_wasSeatedInSession) {
            m_exitConfirmSeconds += dtSeconds;
            if (m_exitConfirmSeconds < kExitConfirmThresholdSeconds) {
                return;
            }
        }
        CleanupSession(playerPed, /*cancelTasksIfBoarding=*/false, "player exited vehicle");
    }
}

EntryResult PassengerMod::Tick(double dtSeconds, bool playerReady, const InputState& input) {
    if (!playerReady || !m_config.enabled || input.uiOrMenuBlocked || dtSeconds > 0.5)
        m_boardingStop.reset();
    if (dtSeconds < 0.0 || dtSeconds > 0.5) {
        dtSeconds = 0.016;
    }

    if (!playerReady) {
        m_pendingExit.reset();
        m_yHoldSeconds = 0.0;
        m_yHoldTriggered = false;
        m_dpadLeftHoldSeconds = 0.0;
        m_lbYTriggered = false;
        m_dpadLeftTriggered = false;
        // Mark pending cleanup so returning from a load/transition/reload clears stale flags,
        // grace timers, and calmed NPCs on the first ready script tick without ClearPedTasks.
        if (m_passengerSessionActive || m_boardingActive || !m_calmedNpcs.empty() ||
            m_shuffleOriginal || m_interruptOriginal) {
            m_pendingReadinessCleanup = true;
        }
        m_boardingActive = false;
        m_boardingVehicle = Vehicle{};
        m_boardingElapsedSeconds = 0.0;
        return EntryResult::NoAction;
    }

    ProbeNativesOnce();

    const Ped playerPed = GetPlayerPed();

    if (m_pendingReadinessCleanup) {
        m_pendingReadinessCleanup = false;
        const bool stillInSameRide =
            m_wasSeatedInSession &&
            playerPed.valid() && m_sessionPlayerPed.valid() && playerPed == m_sessionPlayerPed &&
            m_sessionVehicle.valid() && DoesEntityExist(m_sessionVehicle) &&
            !IsEntityDead(m_sessionVehicle) && IsPedInAnyVehicle(playerPed) &&
            ((m_caps.getVehiclePedIsUsing && GetVehiclePedIsUsing(playerPed) == m_sessionVehicle) ||
             IsPedSittingInVehicle(playerPed, m_sessionVehicle));
        if (!stillInSameRide) {
            CleanupSession(playerPed, /*cancelTasksIfBoarding=*/false, "readiness restored");
        }
    }

    // Handle live mod disable immediately on the script thread before continuing any session state.
    if (!m_config.enabled) {
        m_pendingExit.reset();
        m_yHoldSeconds = 0.0;
        m_yHoldTriggered = false;
        m_dpadLeftHoldSeconds = 0.0;
        m_lbYTriggered = false;
        m_dpadLeftTriggered = false;
        if (m_passengerSessionActive || m_boardingActive || !m_calmedNpcs.empty() ||
            m_shuffleOriginal || m_interruptOriginal) {
            CleanupSession(playerPed, /*cancelTasksIfBoarding=*/true, "mod disabled");
        }
        return EntryResult::NoAction;
    }

    // Handle live config changes mid-ride immediately on the script thread.
    if (m_config.npcCalmMode != NpcCalmMode::Friendly) {
        m_threatReleased = false;
        m_bodyHealthCalibrated = false;
    }
    if (m_config.npcCalmMode == NpcCalmMode::Off) {
        if (!m_calmedNpcs.empty() || m_protectedDriver.valid() ||
            m_passengerReactionOriginal || m_passengerJackOriginal) ReleaseCalmedNpcs();
        m_occupantRefresh = 0.0;
    }
    if (!m_config.preventAutoShuffle) {
        if (m_shuffleOriginal) ClearPlayerFlags(playerPed, true, false);
        ReleaseDriver();
    }

    // Continue to process disable/cleanup above, but do not advance boarding or
    // guard seats during a host pause or while a scripted camera owns the player.
    if (input.uiOrMenuBlocked) {
        m_pendingExit.reset();
        m_yHoldSeconds = m_dpadLeftHoldSeconds = 0.0;
        m_yHoldTriggered = false;
        return EntryResult::NoAction;
    }
    if (m_boardingStop) CheckBoardingStop(dtSeconds, playerPed);
    if (m_pendingExit) return UpdatePassengerExit(dtSeconds, playerPed, input);
    if (m_passengerSessionActive &&
        (!playerPed.valid() || playerPed != m_sessionPlayerPed || !DoesEntityExist(playerPed) ||
         IsEntityDead(playerPed) || IsPedDeadOrDying(playerPed))) {
        CleanupSession(playerPed, false, "session player changed or died");
        return EntryResult::NoAction;
    }
    if (m_passengerSessionActive && !m_boardingActive &&
        (IsCutsceneActive() || !IsGameplayCamRendering() || IsLoadingScreenActive() || IsScreenFadedOut())) {
        return EntryResult::NoAction;
    }
    if (m_passengerSessionActive && m_sessionGraceSeconds > 0.0) {
        m_sessionGraceSeconds = std::max(0.0, m_sessionGraceSeconds - dtSeconds);
    }

    if (playerPed.valid()) {
        if (UpdateActiveBoarding(dtSeconds, playerPed, input)) {
            return EntryResult::CancelledBoarding;
        }
        MaintainPassengerSeatState(dtSeconds, playerPed);
    }

    // Silently ignore triggers while Pause Menu, Map, Settings, Phone, Shop, or Cutscene is open.
    if (IsBlockedByGameUiOrPhone(playerPed)) {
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
    if (m_boardingActive) m_moveHeldAtStart = input.moveCancelRequested;
    if (result == EntryResult::EnteredSeat || result == EntryResult::WaitingForPassenger) {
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

    if (mode == SeatSelectionMode::FrontFirst || capped == 1 ||
        (!hasLocalOffset && mode != SeatSelectionMode::RearFirst)) {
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

    // Approaching from the left should never route through the driver door
    // while there is a free rear passenger seat.
    if (!isRear && !isLeft) addSeat(0);
    addSeat(isLeft ? 1 : 2);
    addSeat(isLeft ? 2 : 1);
    for (int s = 3; s < capped; ++s) addSeat(s);
    addSeat(0);

    return order;
}

// Bone names use lower-case JOAAT32, unlike the 64-bit model ID.
static constexpr uint32_t BoneKey(const char* name) {
    uint32_t h = 0;
    while (*name) {
        h += static_cast<unsigned char>(*name++);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    return h + (h << 15);
}

VehicleLayout PassengerMod::InspectVehicle(Vehicle veh) const {
    VehicleLayout layout{};
    if (!veh.valid()) return layout;
    layout.model = GetEntityModel(veh);
    if (layout.model) {
        // Test specific types first. Some hosts group all road vehicles as cars.
        static constexpr std::pair<uint64_t, VehicleKind> types[] = {
            {natives::IS_THIS_MODEL_A_BICYCLE, VehicleKind::Bicycle},
            {natives::IS_THIS_MODEL_A_QUADBIKE, VehicleKind::Quad},
            {natives::IS_THIS_MODEL_A_BIKE, VehicleKind::Motorcycle},
            {natives::IS_THIS_MODEL_A_CAR, VehicleKind::Car},
            {natives::IS_THIS_MODEL_A_BOAT, VehicleKind::Boat},
            {natives::IS_THIS_MODEL_A_HELI, VehicleKind::Helicopter},
            {natives::IS_THIS_MODEL_A_PLANE, VehicleKind::Plane},
            {natives::IS_THIS_MODEL_A_TRAIN, VehicleKind::Train},
        };
        for (auto [hash, kind] : types) {
            uint64_t result{};
            if (m_backend.NativeExists(hash) &&
                m_backend.InvokeNative(hash, &layout.model, 1, &result, 1) && (result & 0xFF)) {
                layout.kind = kind;
                break;
            }
        }
        // The car predicate also matches cargo vans and public transport. These
        // 1.0.2.1 model IDs distinguish cargo doors from passenger doors.
        switch (layout.model) {
            case 0xEFBDE46D13A6E565ull: // boxville
            case 0x6D2E53BDC0867BE1ull: // burrito
            case 0xF1F7FF01F23FE089ull: // rumpo
            case 0x72B512241F9BB986ull: // shifter
            case 0xFBE64412FD712CE6ull: // speedo
            case 0xCECE28CC3ED61D3Eull: // spritz
            case 0x17CBD2686317A450ull: // taco
            case 0x9694FFEC76339500ull: // youga2
            case 0x96E180FBD7265F71ull: // yougaxl
                layout.kind = VehicleKind::Van;
                break;
            case 0xEEBAE6AD3830E800ull: // airbus
            case 0x684A6B97B6B0AC27ull: // bus2
            case 0x49BCB0CD2D5CEE43ull: // coach
            case 0x8FDCF2BD589C7CA0ull: // rentalbus
                layout.kind = VehicleKind::Bus;
                break;
        }
        layout.seats = GetVehicleModelNumberOfSeats(layout.model);
    }
    if (m_caps.getMaxPassengers) layout.raw = GetMaxPassengers(veh);
    // Seatless objects can return true even for seat 99.
    if (!m_caps.isSeatFree || IsSeatFree(veh, 99)) return layout;
    const int modelLimit = layout.seats > 0 ? layout.seats - 1 : 1;
    layout.limit = std::clamp(layout.raw < 0 ? modelLimit : std::min(layout.raw, modelLimit),
                              0, kMaxSanePassengers);
    if (layout.kind == VehicleKind::Motorcycle || layout.kind == VehicleKind::Bicycle) {
        // The pillion uses passenger slot 0. Require positive capacity, never invent a second row.
        layout.limit = (layout.seats == 2 || (layout.limit > 0 && layout.raw > 0)) ? 1 : 0;
        return layout;
    }
    const bool van = layout.kind == VehicleKind::Van;
    if (layout.limit < 2 || (!van && layout.kind != VehicleKind::Car && layout.kind != VehicleKind::Unknown))
        return layout;

    uint64_t args[3]{}, result{};
    PackEntity(veh, args);
    if (m_backend.NativeExists(natives::DOES_VEHICLE_HAVE_DOOR)) {
        layout.doors = 0;
        for (int door = 0; door < 4; ++door) {
            args[2] = door;
            if (!m_backend.InvokeNative(natives::DOES_VEHICLE_HAVE_DOOR, args, 3, &result, 1)) {
                layout.doors = -1;
                break;
            }
            if (result & 0xFF) layout.doors |= 1 << door;
        }
    }
    // Counts may include cargo slots. Both 0b0101 and 0b0011 occur on
    // two-door cabins. Check for actual seating before discarding a coupe's rear row.
    const bool twoDoors = layout.doors == 5 || layout.doors == 3;
    if (van || twoDoors || layout.doors == 15) {
        auto hasBone = [&](uint32_t key) {
            args[2] = key;
            return m_backend.NativeExists(natives::GET_ENTITY_BONE_INDEX_BY_NAME) &&
                m_backend.InvokeNative(natives::GET_ENTITY_BONE_INDEX_BY_NAME, args, 3, &result, 1) &&
                static_cast<int32_t>(result) >= 0;
        };
        // Speedo and Rumpo report 3 passenger slots, 8 model seats and rear
        // markers even in the cargo layout. An actual rear occupant is stronger
        // evidence than a marker. Keep explicit warp mode and other layouts intact.
        const bool cargoMarkers = (layout.model == 0xFBE64412FD712CE6ull ||
                                   layout.model == 0xF1F7FF01F23FE089ull) &&
                                  layout.raw == 3 && layout.seats == 8 &&
                                  m_config.enterSpeedMode != EnterSpeedMode::InstantWarp;
        const bool rear = (!van && !twoDoors) ||
                          (!cargoMarkers && (hasBone(BoneKey("seat_dside_r")) ||
                                             hasBone(BoneKey("seat_pside_r")))) ||
                          (!van && (hasBone(BoneKey("seat_base_lr")) || hasBone(BoneKey("seat_base_rr")))) ||
                          GetPedInSeat(veh, 1).valid() || (layout.limit > 2 && GetPedInSeat(veh, 2).valid());
        if (!rear) layout.limit = 1;
        else if (layout.limit > 3 && !hasBone(BoneKey("seat_dside_r1")) &&
                 !hasBone(BoneKey("seat_pside_r1")) && !hasBone(BoneKey("seat_r1"))) {
            layout.limit = 3;
        }
    }
    return layout;
}

void PassengerMod::LogVehicle(Vehicle veh, const VehicleLayout& layout, const char* reason, int seat) const {
    static constexpr const char* kinds[] = {
        "unknown", "car", "motorcycle", "bicycle", "quad", "boat", "helicopter", "plane", "train", "van", "bus"
    };
    uint64_t args[2]{}, vehicleClass{};
    PackEntity(veh, args);
    const bool known = m_backend.NativeExists(natives::GET_VEHICLE_CLASS) &&
        m_backend.InvokeNative(natives::GET_VEHICLE_CLASS, args, 2, &vehicleClass, 1);
    char className[32] = "unknown";
    if (known) std::snprintf(className, sizeof(className), "0x%llX", static_cast<unsigned long long>(vehicleClass));
    char msg[300];
    std::snprintf(msg, sizeof(msg),
        "Vehicle type=%s model=0x%016llX class=%s raw=%d modelSeats=%d maxPass=%d doorsMask=%d seat=%d result=%s",
        kinds[static_cast<unsigned>(layout.kind)], static_cast<unsigned long long>(layout.model),
        className,
        layout.raw, layout.seats, layout.limit, layout.doors, seat, reason);
    m_backend.Log(LogLevel::Info, msg);
}

bool PassengerMod::IsSeatAvailable(Vehicle veh, int seatIndex, bool allowWarpOnly) const {
    if (!m_caps.isSeatFree || !IsSeatFree(veh, seatIndex)) {
        return false;
    }
    if (!allowWarpOnly && m_caps.isSeatWarpOnly && IsSeatWarpOnly(veh, seatIndex)) {
        return false;
    }
    Ped occupant{};
    return ReadSeat(veh, seatIndex, occupant) && !occupant.valid();
}

int PassengerMod::FindFreePassengerSeat(
    Vehicle veh,
    int maxPassengers,
    const Vec3& playerPos,
    bool allowWarpOnly) const {
    Vec3 localOffset{};
    const bool hasLocal = GetOffsetFromEntity(veh, playerPos, localOffset);
    const std::vector<int> preference =
        BuildSeatPreferenceOrder(maxPassengers, m_config.seatMode, hasLocal, localOffset);

    for (int seat : preference) {
        if (IsSeatAvailable(veh, seat, allowWarpOnly)) {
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

        VehicleCandidate cand{};
        cand.handle = veh;
        cand.distance = dist;
        cand.layout = InspectVehicle(veh);
        const auto& layout = cand.layout;
        const bool priority = isEnteringTarget || veh == facedVehicle;
        auto rejected = [&](EntryResult why, const char* reason) {
            if (priority || outFailureReason == EntryResult::NoVehicleNearby) outFailureReason = why;
            LogVehicle(veh, layout, reason);
        };
        if (layout.limit <= 0) {
            rejected(EntryResult::NoFreePassengerSeat, "no passenger capacity");
            if (priority) return std::nullopt;
            continue;
        }
        cand.speed = m_caps.getEntitySpeed ? GetEntitySpeed(veh) : 0.0f;
        if (!warpMode && cand.speed > m_config.maxVehicleSpeedMps) {
            rejected(EntryResult::VehicleTooFast, "too fast");
            if (priority) return std::nullopt;
            continue;
        }

        cand.lockStatus = m_caps.getDoorLockStatus ? GetDoorLockStatus(veh) : 1;
        Vec3 localOffset{};
        const bool hasLocal = GetOffsetFromEntity(veh, playerPos, localOffset);
        cand.playerOnPassengerSide = hasLocal && localOffset.x >= 0.0f;
        const bool bike = layout.kind == VehicleKind::Motorcycle;
        cand.markedPillion = bike && !warpMode && IsSeatWarpOnly(veh, 0);
        Ped driver{};
        if (!ReadSeat(veh, -1, driver)) {
            rejected(EntryResult::NoFreePassengerSeat, "driver unreadable");
            if (priority) return std::nullopt;
            continue;
        }
        if (bike && !warpMode && (driver.valid() || cand.markedPillion) &&
            (!m_caps.getEntitySpeed || dist > 2.5f || cand.speed > 0.5f)) {
            rejected(EntryResult::MotorcycleOutOfReach, "rider moving or too far");
            if (priority) return std::nullopt;
            continue;
        }
        // The layout marker does not tell us whether anyone occupies the seat.
        // Only bypass that marker for a verified two-seat motorcycle. Both
        // occupancy checks remain mandatory here and again at submission.
        if (cand.markedPillion && (!m_build1021Verified || layout.seats != 2 || layout.raw != 1 ||
            !m_caps.taskEnterVehicle || !m_caps.clearPedTasks || !m_caps.getJackTarget ||
            !m_backend.NativeExists(natives::GET_SEAT_PED_IS_TRYING_TO_ENTER))) {
            rejected(EntryResult::PillionAnimationUnavailable, "pillion animation unsupported");
            if (priority) return std::nullopt;
            continue;
        }
        cand.chosenSeat = FindFreePassengerSeat(veh, layout.limit, playerPos, warpMode || cand.markedPillion);
        if (cand.chosenSeat < 0) {
            Ped passenger{};
            if (enteringVehicle.valid() || !CanRequestExit(cand, playerPed, passenger)) {
                rejected(EntryResult::NoFreePassengerSeat, bike
                    ? "pillion occupied or unavailable" : "no accessible free seat");
                if (priority) return std::nullopt;
                continue;
            }
            cand.needsExit = true;
            cand.chosenSeat = 0;
        }
        // Priority 1: exact vehicle the player was already walking toward.
        if (isEnteringTarget) {
            return cand;
        }
        // Priority 2: exact vehicle directly in front of the player (forward raycast hit).
        if (facedVehicle.valid() && veh == facedVehicle) {
            return cand;
        }

        // Without a deliberate target, prefer a free seat to displacing any NPC.
        if (!best || (best->needsExit && !cand.needsExit) ||
            (best->needsExit == cand.needsExit && cand.distance < best->distance)) {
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

// Only a verified, stationary, fully occupied car may displace a passenger.
// A blocked/warp-only/unknown seat alone is never evidence of a full car.
bool PassengerMod::CanRequestExit(const VehicleCandidate& target, Ped player, Ped& passenger) const {
    const auto& layout = target.layout;
    const Vehicle veh = target.handle;
    if ((layout.kind != VehicleKind::Car && layout.kind != VehicleKind::Van) || layout.seats < 2 || layout.raw < 1 ||
        !m_caps.getEntitySpeed || target.speed > 0.5f || target.distance > 3.25f ||
        !m_caps.taskEnterVehicle || !m_caps.isSeatWarpOnly || IsSeatWarpOnly(veh, 0)) return false;
    if (layout.limit == 1) {
        // A two-door model can advertise several cargo slots. Use the effective
        // layout, and never approach an occupied seat through the driver's door.
        if (!m_build1021Verified || !target.playerOnPassengerSide ||
            m_config.enterSpeedMode == EnterSpeedMode::InstantWarp ||
            !m_caps.getJackTarget || !m_caps.clearPedTasks ||
            !m_backend.NativeExists(natives::GET_SEAT_PED_IS_TRYING_TO_ENTER)) return false;
    } else if (!m_backend.NativeExists(natives::TASK_LEAVE_VEHICLE)) {
        return false;
    }
    const Ped driver = GetPedInSeat(veh, -1);
    passenger = GetPedInSeat(veh, 0);
    if (!driver.valid() || !passenger.valid() || passenger == player || passenger == driver ||
        !DoesEntityExist(passenger) || IsEntityDead(passenger) ||
        !IsPedSittingInVehicle(passenger, veh) || GetSeatPedIsUsing(passenger) != 0 ||
        !IsPedSittingInVehicle(driver, veh) || GetSeatPedIsUsing(driver) != -1) return false;
    for (int i = 0; i < layout.limit; ++i) {
        const Ped occupant = GetPedInSeat(veh, i);
        if (!occupant.valid() || occupant == driver || occupant == player ||
            IsSeatFree(veh, i) || GetSeatPedIsUsing(occupant) != i) return false;
    }
    return IsReplaceablePassenger(passenger);
}

bool PassengerMod::IsReplaceablePassenger(Ped passenger) const {
    uint64_t args[2]{}, result{};
    PackEntity(passenger, args);
    for (auto hash : {natives::IS_PED_A_PLAYER, natives::IS_ENTITY_A_MISSION_ENTITY}) {
        if (!m_backend.NativeExists(hash) || !m_backend.InvokeNative(hash, args, 2, &result, 1) ||
            (result & 0xFF)) return false;
    }
    return true;
}

EntryResult PassengerMod::UpdatePassengerExit(double dt, Ped player, const InputState& input) {
    auto& request = *m_pendingExit;
    request.elapsed += dt;
    auto& target = request.target;
    const Vehicle veh = target.handle;
    auto cancel = [&](const char* reason) {
        m_backend.Log(LogLevel::Info, reason);
        m_pendingExit.reset();
        return EntryResult::CancelledBoarding;
    };
    EntryResult failure{};
    bool overrideEntry = false;
    if (player != request.player || !IsPlayerEligible(player, false, failure) ||
        IsBlockedByGameUiOrPhone(player) || input.moveCancelRequested ||
        EvaluateInputTriggers(dt, input, overrideEntry) || !DoesEntityExist(veh) || IsEntityDead(veh) ||
        GetPedInSeat(veh, -1) != request.driver || GetEntityModel(veh) != target.layout.model)
        return cancel("Passenger exit cancelled: player or target changed");
    target.speed = GetEntitySpeed(veh);
    const Vec3 position = GetEntityCoords(player);
    target.distance = Distance3D(position, GetEntityCoords(veh));
    if (target.speed > 0.5f || target.distance > 3.25f || request.elapsed > 6.0) {
        if (m_config.showToasts) m_backend.Toast("Passenger seat unavailable", 1500);
        return cancel(target.speed > 0.5f ? "Passenger exit cancelled: vehicle moving" :
                      target.distance > 3.25f ? "Passenger exit cancelled: out of range" :
                      "Passenger exit timed out");
    }
    Ped occupant{};
    if (!ReadSeat(veh, 0, occupant) || (occupant.valid() && occupant != request.passenger))
        return cancel("Passenger seat changed");
    if (occupant.valid() || !IsSeatAvailable(veh, 0) ||
        (DoesEntityExist(request.passenger) && IsPedSittingInVehicle(request.passenger, veh)))
        return EntryResult::WaitingForPassenger;
    VehicleCandidate ready = target;
    m_pendingExit.reset();
    ready.needsExit = false;
    Vec3 local{};
    ready.playerOnPassengerSide = GetOffsetFromEntity(veh, position, local) && local.x >= 0.0f;
    m_cooldownSeconds = kTriggerCooldownSeconds;
    return StartBoarding(player, ready, false);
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
            } else if (findFailure == EntryResult::MotorcycleOutOfReach) {
                m_backend.Toast("Move closer to a stopped motorcycle", 1800);
            } else if (findFailure == EntryResult::PillionAnimationUnavailable) {
                m_backend.Toast("Pillion animation unavailable", 1800);
            } else if (findFailure == EntryResult::VehicleTooFast) {
                m_backend.Toast("Vehicle is moving too fast", 1800);
            } else if (findFailure == EntryResult::NoVehicleNearby) {
                m_backend.Toast("No nearby vehicle", 1500);
            }
        }
        return findFailure;
    }

    if (m_passengerSessionActive) {
        CleanupSession(playerPed, false, "new passenger request");
    }
    if (best->needsExit && best->layout.limit > 1) {
        Ped passenger{};
        if (wasGettingIn || !CanRequestExit(*best, playerPed, passenger))
            return EntryResult::NoFreePassengerSeat;
        const Ped driver = GetPedInSeat(best->handle, -1);
        if (!driver.valid() || driver == passenger) return EntryResult::NoFreePassengerSeat;
        // TASK_LEAVE_VEHICLE(Ped, Vehicle, flags, Entity{}, 0, 0) = 9 VM cells.
        // No player tasks, session flags or calm effects until the seat is really free.
        uint64_t args[9]{};
        PackEntity(passenger, args);
        PackEntity(best->handle, args + 2);
        if (!m_backend.InvokeNative(natives::TASK_LEAVE_VEHICLE, args, 9, nullptr, 0)) {
            LogVehicle(best->handle, best->layout, "passenger exit request failed", 0);
            if (m_config.showToasts) m_backend.Toast("No free passenger seat", 1500);
            return EntryResult::NoFreePassengerSeat;
        }
        m_pendingExit = ExitRequest{*best, playerPed, passenger, driver};
        LogVehicle(best->handle, best->layout, "waiting for front passenger", 0);
        if (m_config.showToasts) m_backend.Toast("Waiting for passenger to exit", 1500);
        return EntryResult::WaitingForPassenger;
    }
    return StartBoarding(playerPed, *best, wasGettingIn);
}

EntryResult PassengerMod::StartBoarding(Ped playerPed, const VehicleCandidate& target, bool wasGettingIn) {
    m_boardingStop.reset();
    m_moveHeldAtStart = false;
    const bool useWarp = m_config.enterSpeedMode == EnterSpeedMode::InstantWarp;
    if (!useWarp && !m_caps.taskEnterVehicle) {
        LogVehicle(target.handle, target.layout, "animated entry unavailable", target.chosenSeat);
        return EntryResult::PlayerUnavailable;
    }
    Ped driver{}, passenger{};
    // Submit a single player task on two-seaters. Asking the NPC to leave
    // independently creates a gap in which it can re-board before the player.
    if (target.needsExit) {
        if (wasGettingIn || target.layout.limit != 1 || target.chosenSeat != 0 ||
            !CanRequestExit(target, playerPed, passenger)) return EntryResult::NoFreePassengerSeat;
    }
    if (!ReadSeat(target.handle, -1, driver) || target.chosenSeat < 0 ||
        (passenger.valid() ? (!driver.valid() || driver == passenger)
                           : !IsSeatAvailable(target.handle, target.chosenSeat, useWarp || target.markedPillion)) ||
        (useWarp && !m_caps.setPedIntoVehicle)) {
        LogVehicle(target.handle, target.layout, "seat no longer available", target.chosenSeat);
        return EntryResult::NoFreePassengerSeat;
    }
    m_originalDriver = driver;
    m_boardingPassenger = passenger;
    m_sessionBike = target.layout.kind == VehicleKind::Motorcycle;
    const char* action = target.markedPillion ? "animated pillion request (warp-only marker)" :
                         passenger.valid() ? "player removing front passenger" :
                         useWarp ? "direct request" : "animated request";
    LogVehicle(target.handle, target.layout, action, target.chosenSeat);
    m_sessionPlayerPed = playerPed;
    m_sessionVehicle = target.handle;
    m_sessionSeat = target.chosenSeat;
    m_sessionMaxPassengers = target.layout.limit;
    m_wasSeatedInSession = false;
    m_bodyHealthCalibrated = false;
    m_seatedElapsedSeconds = 0.0;
    m_exitConfirmSeconds = 0.0;
    m_sessionInitialWantedLevel = m_caps.getPlayerWantedLevel ? GetPlayerWantedLevel(playerPed) : 0;

    // Apply auto-shuffle prevention & allow interrupting entry before boarding.
    if (m_build1021Verified && m_caps.setPedConfigFlag) {
        ApplyFlag(playerPed, natives::kPedConfigFlagAllowInterruptEntry, m_interruptOriginal);
        if (m_config.preventAutoShuffle)
            ApplyFlag(playerPed, natives::kPedConfigFlagPreventAutoShuffle, m_shuffleOriginal);
    }

    // Locked parked vehicle at front passenger door (e.g. lockStatus == 7): pulse native Enter so
    // the title tries the handle first and shows its built-in Lockpick / Key Cloner / Smash Window prompt.
    const bool driverSeatFree = !driver.valid() && !m_sessionBike && IsSeatAvailable(target.handle, -1);
    if (!useWarp && driverSeatFree && target.lockStatus >= 2 && target.chosenSeat == 0 && target.playerOnPassengerSide) {
        if (m_backend.RequestNativeEnterPulse()) {
            m_boardingActive = false;
            m_passengerSessionActive = true;
            m_sessionGraceSeconds = kLockedDoorPromptGraceSeconds;

            char logMsg[192];
            std::snprintf(
                logMsg,
                sizeof(logMsg),
                "Locked front passenger door (lock=%d, dist=%.2fm): pulsing native Enter for lockpick/clone/smash prompt",
                target.lockStatus,
                target.distance);
            m_backend.Log(LogLevel::Info, logMsg);
            return EntryResult::EnteredSeat;
        }
    }

    // Keep any NPC driver / passengers calm before opening their door.
    UpdateOccupants(0.0, playerPed);
    ProtectDriver(driver);

    // Cancel any ongoing driver-seat entry task (e.g. triggered during Hold Y).
    if (wasGettingIn && m_caps.clearPedTasks) {
        ClearPedTasks(playerPed);
    }

    if (useWarp) {
        if (!SetPedIntoVehicle(playerPed, target.handle, target.chosenSeat)) {
            CleanupSession(playerPed, /*cancelTasksIfBoarding=*/false, "SET_PED_INTO_VEHICLE failed");
            return EntryResult::PlayerUnavailable;
        }
        ClearPlayerFlags(playerPed, /*clearShuffle=*/false, /*clearInterrupt=*/true);
        m_boardingActive = false;
    } else {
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
                enterSpeed = (target.speed >= 1.5f || target.distance >= 3.5f) ? 2.0f : 1.0f;
                break;
        }
        if (passenger.valid()) {
            if (const char* reason = UnsafeEntryReason(playerPed, target.handle)) {
                CleanupSession(playerPed, false, reason);
                return EntryResult::CancelledBoarding;
            }
        }
        // The displaced passenger must be able to leave. Never assign a task,
        // block world events or set StayInCarOnJack on this NPC.
        if (passenger.valid() && m_config.npcCalmMode != NpcCalmMode::Off && !m_threatReleased) {
            ApplyFlag(passenger, natives::kPedConfigFlagPreventJackReaction, m_passengerReactionOriginal);
            ApplyFlag(passenger, natives::kPedConfigFlagNotAllowedToJackPlayers, m_passengerJackOriginal);
        }
        const int enterFlags = target.markedPillion ? kMarkedPillionFlags :
                               passenger.valid() ? kEnterOccupiedPassenger : kEnterFreeSeatFlags;
        if (!TaskEnterVehicle(
                playerPed,
                target.handle,
                kEnterTimeoutMs,
                target.chosenSeat,
                enterSpeed,
                enterFlags)) {
            CleanupSession(playerPed, /*cancelTasksIfBoarding=*/false, "TASK_ENTER_VEHICLE failed");
            return EntryResult::PlayerUnavailable;
        }
        m_boardingActive = true;
        m_boardingVehicle = target.handle;
        m_boardingElapsedSeconds = 0.0;
        m_boardingStartDist = target.distance;
        m_boardingStartPos = GetEntityCoords(target.handle);
    }

    m_passengerSessionActive = true;
    m_sessionGraceSeconds = kSessionEnterGraceSeconds;

    if (m_boardingActive) {
        if (const char* reason = UnsafeEntryReason(playerPed, target.handle)) {
            CancelActiveBoarding(playerPed, reason);
            return EntryResult::CancelledBoarding;
        }
    }
    m_notifyPending = true;
    return EntryResult::EnteredSeat;
}

void PassengerMod::NotifyBoarding() {
    if (!m_notifyPending) return;
    m_notifyPending = false;
    m_backend.Log(LogLevel::Info, "Passenger entry observed");
    if (m_config.showToasts) {
        char msg[96];
        std::snprintf(msg, sizeof(msg), "Entering %s seat", m_sessionBike ? "pillion" : SeatDisplayName(m_sessionSeat));
        m_backend.Toast(msg, 1600);
    }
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

uint64_t PassengerMod::GetEntityModel(Entity e) const {
    if (!e.valid() || !m_caps.getEntityModel) return 0ull;
    uint64_t args[2] = {};
    PackEntity(e, args);
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::GET_ENTITY_MODEL, args, 2, ret, 1)) return 0ull;
    return ret[0];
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

    uint64_t header[3] = {};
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
    if (!m_backend.InvokeNative(natives::GET_ENTITY_SPEED, args, 2, ret, 1)) return INFINITY;
    const float speed = CellToFloat(ret[0]);
    return std::isfinite(speed) && speed >= 0.0f ? speed : INFINITY;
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
    // Title build 1.0.2.1 signature: GET_VEHICLE_PED_IS_ENTERING(Ped, BOOL) -> Vehicle
    uint64_t args[3] = {};
    PackEntity(p, args);
    args[2] = 0;
    uint64_t ret[2] = {0, 0};
    if (!m_backend.InvokeNative(natives::GET_VEHICLE_PED_IS_ENTERING, args, 3, ret, 2)) return Vehicle{};
    return UnpackEntity(ret);
}

Vehicle PassengerMod::GetVehiclePedIsUsing(Ped p) const {
    if (!p.valid() || !m_caps.getVehiclePedIsUsing) return Vehicle{};
    // Title build 1.0.2.1 signature: GET_VEHICLE_PED_IS_USING(Ped, BOOL) -> Vehicle (3 cells).
    uint64_t args[3] = {};
    PackEntity(p, args);
    args[2] = 0;
    uint64_t ret[2] = {0, 0};
    if (!m_backend.InvokeNative(natives::GET_VEHICLE_PED_IS_USING, args, 3, ret, 2)) return Vehicle{};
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

bool PassengerMod::IsPedSittingInVehicle(Ped p, Vehicle v) const {
    uint64_t args[4]{}, result[1]{};
    PackEntity(p, args);
    PackEntity(v, args + 2);
    return m_caps.isPedSittingInVehicle &&
           m_backend.InvokeNative(natives::IS_PED_SITTING_IN_VEHICLE, args, 4, result, 1) &&
           (result[0] & 0xFFu);
}

std::optional<bool> PassengerMod::GetPedConfigFlag(Ped p, int flagId) const {
    uint64_t args[3]{}, result[1]{};
    PackEntity(p, args);
    args[2] = static_cast<uint32_t>(flagId);
    if (!m_build1021Verified || !m_caps.getPedConfigFlag ||
        !m_backend.InvokeNative(natives::GET_PED_CONFIG_FLAG, args, 3, result, 1)) return std::nullopt;
    return (result[0] & 0xFFu) != 0;
}

bool PassengerMod::SetPedConfigFlag(Ped p, int flagId, bool value) const {
    if (!p.valid() || !m_caps.setPedConfigFlag) return false;
    uint64_t args[4] = {};
    PackEntity(p, args);
    args[2] = static_cast<uint64_t>(static_cast<uint32_t>(flagId));
    args[3] = value ? 1ull : 0ull;
    return m_backend.InvokeNative(natives::SET_PED_CONFIG_FLAG, args, 4, nullptr, 0);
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

int PassengerMod::GetVehicleModelNumberOfSeats(uint64_t modelHash) const {
    if (modelHash == 0ull || !m_caps.getVehicleModelSeats) return -1;
    uint64_t args[1] = {modelHash};
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::GET_VEHICLE_MODEL_NUMBER_OF_SEATS, args, 1, ret, 1)) {
        return -1;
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

bool PassengerMod::IsSeatWarpOnly(Vehicle v, int seat) const {
    if (!v.valid() || !m_caps.isSeatWarpOnly) return false;
    uint64_t args[3] = {};
    PackEntity(v, args);
    args[2] = static_cast<uint64_t>(static_cast<int64_t>(seat));
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::IS_SEAT_WARP_ONLY, args, 3, ret, 1)) return false;
    return (ret[0] & 0xFFull) != 0;
}

Ped PassengerMod::GetPedInSeat(Vehicle v, int seat) const {
    Ped occupant{};
    ReadSeat(v, seat, occupant);
    return occupant;
}

bool PassengerMod::ReadSeat(Vehicle v, int seat, Ped& occupant) const {
    if (!v.valid() || !m_caps.getPedInSeat) return false;
    uint64_t args[3] = {};
    PackEntity(v, args);
    args[2] = static_cast<uint64_t>(static_cast<int64_t>(seat));
    uint64_t ret[2] = {0, 0};
    if (!m_backend.InvokeNative(natives::GET_PED_IN_VEHICLE_SEAT, args, 3, ret, 2)) return false;
    occupant = UnpackEntity(ret);
    return true;
}

int PassengerMod::GetSeatPedIsUsing(Ped p) const {
    if (!p.valid() || !m_caps.getSeatPedIsUsing) return -3;
    uint64_t args[2] = {};
    PackEntity(p, args);
    uint64_t ret[1] = {0};
    if (!m_backend.InvokeNative(natives::GET_SEAT_PED_IS_USING, args, 2, ret, 1)) return -3;
    return static_cast<int>(static_cast<int32_t>(ret[0] & 0xFFFFFFFFull));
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

int PassengerMod::EntryTaskStatus(Ped p) const {
    if (!m_build1021Verified || !m_caps.getScriptTaskStatus || !p.valid()) return -1;
    uint64_t args[4]{}, result{};
    PackEntity(p, args);
    args[2] = natives::kScriptTaskEnterVehicle;
    if (!m_backend.InvokeNative(natives::GET_SCRIPT_TASK_STATUS, args, 4, &result, 1)) return -1;
    return static_cast<int32_t>(result);
}

bool PassengerMod::ClearPedTasks(Ped p) const {
    if (!p.valid() || !m_caps.clearPedTasks) return false;
    // GTA VI 1.0.2.1 signature: CLEAR_PED_TASKS(Ped, BOOL, BOOL)
    uint64_t args[4] = {};
    PackEntity(p, args);
    args[2] = 1;
    args[3] = 1;
    return m_backend.InvokeNative(natives::CLEAR_PED_TASKS, args, 4, nullptr, 0);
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
