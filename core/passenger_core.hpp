#pragma once

#include "gta6_types.hpp"
#include "native_backend.hpp"
#include "passenger_config.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace be_passenger {

struct VehicleCandidate {
    Vehicle handle{};
    float distance = 0.0f;
    float speed = 0.0f;
    int maxPassengers = 0;
    int lockStatus = 0;
    int chosenSeat = -2;
    bool playerOnPassengerSide = false;
};

struct NativeCapabilities {
    bool probed = false;
    bool playerPedId = false;
    bool getPlayerIndex = false;
    bool getPlayerWantedLevel = false;
    bool isPlayerFreeAiming = false;
    bool doesEntityExist = false;
    bool getEntityCoords = false;
    bool getEntitySpeed = false;
    bool getEntityForwardVector = false;
    bool getOffsetFromEntity = false;
    bool isEntityDead = false;
    bool isEntityAVehicle = false;
    bool hasBeenDamagedByPed = false;
    bool hasBeenDamagedByVehicle = false;
    bool clearLastDamage = false;
    bool isPedDeadOrDying = false;
    bool isPedInAnyVehicle = false;
    bool isPedGettingIntoVehicle = false;
    bool getVehiclePedIsEntering = false;
    bool getPedNearbyVehicles = false;
    bool isPedRagdoll = false;
    bool isPedShooting = false;
    bool isPedInCombat = false;
    bool isPedRunningPhoneTask = false;
    bool getPedPhoneState = false;
    bool isPedMobilePhoneActive = false;
    bool getPedBlackboardBool = false;
    bool isGameplayCamRendering = false;
    bool isScreenFadedOut = false;
    bool isLoadingScreenActive = false;
    bool isCutsceneActive = false;
    bool setPedConfigFlag = false;
    bool setPedCombatAttributes = false;
    bool setBlockingNonTempEvents = false;
    bool setPedFleeAttributes = false;
    bool setPedKeepTask = false;
    bool getPedRelGroup = false;
    bool getPedDefaultRelGroup = false;
    bool setPedRelGroup = false;
    bool setPedIntoVehicle = false;
    bool isBulletInArea = false;
    bool isExplosionInSphere = false;
    bool getVehicleBodyHealth = false;
    bool getClosestVehicle = false;
    bool getMaxPassengers = false;
    bool isSeatFree = false;
    bool getPedInSeat = false;
    bool getDoorLockStatus = false;
    bool setDoorsLocked = false;
    bool setDoorsLockedForAll = false;
    bool startLosProbe = false;
    bool getShapeTestResult = false;
    bool clearPedTasks = false;
    bool taskEnterVehicle = false;
};

class PassengerMod {
public:
    explicit PassengerMod(INativeBackend& backend);

    void SetConfig(const PassengerConfig& config);
    const PassengerConfig& Config() const { return m_config; }

    // Gates build-specific config flags and blackboard hashes when running on an unverified title build.
    void SetBuild1021Verified(bool verified) { m_build1021Verified = verified; }
    bool IsBuild1021Verified() const { return m_build1021Verified; }

    // Called once per game script tick with frame delta (seconds), player readiness, and input state.
    EntryResult Tick(double dtSeconds, bool playerReady, const InputState& input);

    // Directly requests entering the best nearby vehicle as a passenger.
    EntryResult TryEnterNearestPassenger(bool allowOverrideEntering);

    // Resets runtime state (e.g. when player dies, leaves world, or reloads).
    void ResetRuntimeState();

    // Pure seat selection helper exposed for testing and diagnostics.
    static std::vector<int> BuildSeatPreferenceOrder(
        int maxPassengers,
        SeatSelectionMode mode,
        bool hasLocalOffset,
        const Vec3& localOffset);

    const NativeCapabilities& Capabilities() const { return m_caps; }

private:
    struct CalmedNpc {
        Ped ped{};
        uint32_t originalRelGroup = 0;
        bool relGroupChanged = false;
    };

    void ProbeNativesOnce();
    bool EvaluateInputTriggers(double dtSeconds, const InputState& input, bool& outAllowOverride);
    void MaintainPassengerSeatState(Ped playerPed);
    bool UpdateActiveBoarding(double dtSeconds, Ped playerPed, const InputState& input);
    void CancelActiveBoarding(Ped playerPed, const char* reason);
    void CleanupSession(Ped currentPlayerPed, bool cancelTasksIfBoarding, const char* reason);
    void ClearPlayerFlags(Ped ped, bool clearShuffle, bool clearInterrupt);
    void CalmVehicleOccupants(Ped playerPed, Vehicle veh, int maxPassengers);
    bool DetectWorldThreatForFriendlyNpcs(Ped playerPed, const char*& outReason) const;
    void RestoreSingleNpc(const CalmedNpc& entry);
    void RestoreNpcWorldReactions(const char* reason);
    void ReleaseCalmedNpcs();
    bool IsBlockedByGameUiOrPhone(Ped playerPed) const;

    std::optional<VehicleCandidate> FindBestVehicle(
        Ped playerPed,
        const Vec3& playerPos,
        Vehicle enteringVehicle,
        EntryResult& outFailureReason);

    int FindFreePassengerSeat(
        Vehicle veh,
        int maxPassengers,
        const Vec3& playerPos) const;

    bool IsSeatAvailable(Vehicle veh, int seatIndex) const;
    bool IsPlayerEligible(Ped ped, bool allowGettingIntoVehicle, EntryResult& outReason) const;

    // Typed native wrappers using 1.0.2.1 64-bit VM cells.
    Ped GetPlayerPed() const;
    int GetPlayerIndex() const;
    int GetPlayerWantedLevel(Ped p) const;
    bool IsPlayerFreeAiming(int playerIndex) const;
    bool DoesEntityExist(Entity e) const;
    bool IsEntityDead(Entity e) const;
    bool IsEntityAVehicle(Entity e) const;
    bool HasEntityBeenDamagedByPed(Entity e) const;
    bool HasEntityBeenDamagedByVehicle(Entity e) const;
    void ClearEntityLastDamage(Entity e) const;
    Vec3 GetEntityCoords(Entity e) const;
    Vec3 GetEntityForwardVector(Entity e) const;
    float GetEntitySpeed(Entity e) const;
    bool GetOffsetFromEntity(Entity e, const Vec3& worldPos, Vec3& outLocal) const;
    bool IsPedDeadOrDying(Ped p) const;
    bool IsPedInAnyVehicle(Ped p) const;
    bool IsPedGettingIntoVehicle(Ped p) const;
    Vehicle GetVehiclePedIsEntering(Ped p) const;
    bool ScanNearbyVehiclesManaged(Ped p, std::vector<Vehicle>& out) const;
    Vehicle RaycastVehicle(const Vec3& from, const Vec3& to, Ped ignorePed) const;
    bool IsPedRagdoll(Ped p) const;
    bool IsPedShooting(Ped p) const;
    bool IsPedInCombat(Ped p) const;
    bool IsBulletInArea(const Vec3& pos, float radius) const;
    bool IsExplosionInSphere(const Vec3& pos, float radius) const;
    float GetVehicleBodyHealth(Vehicle v) const;
    bool IsPedUsingPhone(Ped p) const;
    bool IsShopMenuOpen(Ped p) const;
    bool IsGameplayCamRendering() const;
    bool IsScreenFadedOut() const;
    bool IsLoadingScreenActive() const;
    bool IsCutsceneActive() const;
    void SetPedConfigFlag(Ped p, int flagId, bool value) const;
    void SetPedCombatAttributes(Ped p, int attrId, bool value) const;
    void SetBlockingOfNonTemporaryEvents(Ped p, bool value) const;
    void SetPedFleeAttributes(Ped p, int flags, bool value) const;
    void SetPedKeepTask(Ped p, bool value) const;
    uint32_t GetPedRelationshipGroupHash(Ped p) const;
    uint32_t GetPedDefaultRelationshipGroupHash(Ped p) const;
    void SetPedRelationshipGroupHash(Ped p, uint32_t groupHash) const;
    bool SetPedIntoVehicle(Ped p, Vehicle v, int seat) const;
    Vehicle GetClosestVehicle(const Vec3& pos, float radius, int flags) const;
    int GetMaxPassengers(Vehicle v) const;
    bool IsSeatFree(Vehicle v, int seat) const;
    Ped GetPedInSeat(Vehicle v, int seat) const;
    int GetDoorLockStatus(Vehicle v) const;
    void SetDoorsLocked(Vehicle v, int lockStatus) const;
    void ClearPedTasks(Ped p) const;
    bool TaskEnterVehicle(Ped p, Vehicle v, int timeoutMs, int seat, float speed, int flags) const;

    INativeBackend& m_backend;
    PassengerConfig m_config{};
    NativeCapabilities m_caps{};
    bool m_build1021Verified = true;

    // Input hold / edge tracking.
    double m_yHoldSeconds = 0.0;
    bool m_yHoldTriggered = false;
    double m_dpadLeftHoldSeconds = 0.0;
    bool m_lbYTriggered = false;
    bool m_dpadLeftTriggered = false;
    double m_cooldownSeconds = 0.0;

    // Active boarding cancellation / runaway vehicle protection.
    bool m_boardingActive = false;
    Vehicle m_boardingVehicle{};
    int m_boardingMaxPassengers = 0;
    double m_boardingElapsedSeconds = 0.0;
    float m_boardingStartDist = 0.0f;

    // Auto-shuffle protection & calm NPC tracking.
    bool m_passengerSessionActive = false;
    bool m_shuffleFlagApplied = false;
    bool m_interruptFlagApplied = false;
    double m_sessionGraceSeconds = 0.0;
    Ped m_sessionPlayerPed{};
    Vehicle m_sessionVehicle{};
    float m_sessionVehInitialBodyHealth = 1.0f;
    bool m_npcWorldReactionsBlocked = false;
    std::vector<CalmedNpc> m_calmedNpcs;
};

}  // namespace be_passenger
