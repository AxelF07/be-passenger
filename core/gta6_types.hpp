#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

namespace be_passenger {

inline constexpr uint32_t kBuild1021Timestamp = 0x6AF783D4u;

#pragma pack(push, 1)
struct Entity {
    uint64_t a = 0;
    uint64_t b = 0;

    bool valid() const { return a != 0 || b != 0; }
    bool operator==(const Entity& o) const { return a == o.a && b == o.b; }
    bool operator!=(const Entity& o) const { return !(*this == o); }
};

using Ped = Entity;
using Vehicle = Entity;

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float _w = 0.0f;
};
#pragma pack(pop)

static_assert(sizeof(Entity) == 16, "GTA VI Entity handle must be 16 bytes (2 VM cells)");
static_assert(sizeof(Vec3) == 16, "GTA VI Vector3 must be 16 bytes (2 VM cells)");

inline float Distance3D(const Vec3& a, const Vec3& b) {
    const float dx = a.x - b.x;
    const float dy = a.y - b.y;
    const float dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

inline uint64_t FloatToCell(float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    return static_cast<uint64_t>(bits);
}

inline float CellToFloat(uint64_t cell) {
    const uint32_t bits = static_cast<uint32_t>(cell & 0xFFFFFFFFull);
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

inline void PackVec3(const Vec3& v, uint64_t out[2]) {
    uint32_t bx = 0, by = 0, bz = 0;
    std::memcpy(&bx, &v.x, sizeof(bx));
    std::memcpy(&by, &v.y, sizeof(by));
    std::memcpy(&bz, &v.z, sizeof(bz));
    out[0] = static_cast<uint64_t>(bx) | (static_cast<uint64_t>(by) << 32);
    out[1] = static_cast<uint64_t>(bz);
}

inline Vec3 UnpackVec3(const uint64_t cells[2]) {
    Vec3 out{};
    const uint32_t bx = static_cast<uint32_t>(cells[0] & 0xFFFFFFFFull);
    const uint32_t by = static_cast<uint32_t>((cells[0] >> 32) & 0xFFFFFFFFull);
    const uint32_t bz = static_cast<uint32_t>(cells[1] & 0xFFFFFFFFull);
    std::memcpy(&out.x, &bx, sizeof(bx));
    std::memcpy(&out.y, &by, sizeof(by));
    std::memcpy(&out.z, &bz, sizeof(bz));
    return out;
}

inline void PackEntity(const Entity& e, uint64_t out[2]) {
    out[0] = e.a;
    out[1] = e.b;
}

inline Entity UnpackEntity(const uint64_t cells[2]) {
    return Entity{cells[0], cells[1]};
}

// Verified 64-bit GTA VI (Xbox Series build 1.0.2.1) native hashes.
// Cross-checked against VISE (profiles/natives.1.0.2.1.json) and ViceHook (sdk/inc/natives.h).
namespace natives {

// PLAYER
constexpr uint64_t PLAYER_PED_ID = 0x6471F11FF69D8A77ull;
constexpr uint64_t GET_PLAYER_INDEX = 0x26A8372BB81C7A4Full;
constexpr uint64_t GET_PLAYER_WANTED_LEVEL = 0xF6740262543ACD06ull;
constexpr uint64_t IS_PLAYER_FREE_AIMING = 0xB41E31626C906982ull;

// ENTITY
constexpr uint64_t DOES_ENTITY_EXIST = 0xD1F0E9882BD42914ull;
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;
constexpr uint64_t GET_ENTITY_SPEED = 0x5ACC207E04945AEFull;
constexpr uint64_t GET_ENTITY_FORWARD_VECTOR = 0xA44F6468DBED263Full;
constexpr uint64_t GET_OFFSET_FROM_ENTITY_GIVEN_WORLD_COORDS = 0xD3651963B68394E5ull;
constexpr uint64_t IS_ENTITY_DEAD = 0x18AFB44582A4E077ull;
constexpr uint64_t IS_ENTITY_A_VEHICLE = 0xA03313B33C26950Bull;
constexpr uint64_t GET_ENTITY_MODEL = 0x6DEF2C9A2589560Cull;
constexpr uint64_t HAS_ENTITY_BEEN_DAMAGED_BY_ANY_PED = 0xD2AD278166CB163Bull;
constexpr uint64_t HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE = 0x219A3BDC96A283D9ull;
constexpr uint64_t CLEAR_ENTITY_LAST_DAMAGE_ENTITY = 0xB23102F044E65382ull;

// PED
constexpr uint64_t IS_PED_DEAD_OR_DYING = 0x7736AFC7CCE82124ull;
constexpr uint64_t IS_PED_IN_ANY_VEHICLE = 0xE2DA35F466854298ull;
constexpr uint64_t IS_PED_SITTING_IN_VEHICLE = 0x86DCF03D57F755E2ull;
constexpr uint64_t IS_PED_GETTING_INTO_A_VEHICLE = 0xA8DDB87144F9D4D4ull;
constexpr uint64_t GET_VEHICLE_PED_IS_ENTERING = 0x27C85A0306D96E51ull;
constexpr uint64_t GET_VEHICLE_PED_IS_USING = 0xE5D157829F6B52FEull;
constexpr uint64_t GET_PED_NEARBY_VEHICLES = 0x05DEF27D30079634ull;
constexpr uint64_t IS_PED_RAGDOLL = 0xA7E3A4AAB81B1688ull;
constexpr uint64_t IS_PED_SHOOTING = 0x32F80E5ECB9E97D7ull;
constexpr uint64_t IS_PED_IN_COMBAT = 0x9959D871B7A60E03ull;
constexpr uint64_t IS_PED_RUNNING_MOBILE_PHONE_TASK = 0x7D0DA88AD501AD08ull;
constexpr uint64_t GET_PED_BLACKBOARD_BOOL = 0x67D296BAB670D188ull;
constexpr uint64_t DISABLE_CONTROL_ACTION = 0xF863094301664992ull;
constexpr uint64_t IS_CONTROL_PRESSED = 0x6A8DA5B50C5DE432ull;
constexpr uint32_t kInputVehShuffle = 0x99B377B8u; // INPUT_VEH_SHUFFLE, hash (not ordinal)
constexpr uint64_t IS_PED_JACKING = 0xE2049E25B51B006Eull;
constexpr uint64_t GET_JACK_TARGET = 0x6042CBD2AB795862ull;
constexpr uint64_t GET_PED_CONFIG_FLAG = 0x376D4AEC811ACEE7ull;
constexpr uint64_t SET_PED_CONFIG_FLAG = 0x40BE3B9CE6EC01B3ull;
constexpr uint64_t SET_PED_COMBAT_ATTRIBUTES = 0xF86A1FE660886B8Cull;
constexpr uint64_t SET_BLOCKING_OF_NON_TEMPORARY_EVENTS = 0x9268240B607556B2ull;
constexpr uint64_t SET_PED_FLEE_ATTRIBUTES = 0x837128368F5D2EECull;
constexpr uint64_t SET_PED_KEEP_TASK = 0xF043FD1068E2C789ull;
constexpr uint64_t GET_PED_RELATIONSHIP_GROUP_HASH = 0x9D26A0FB82422FB7ull;
constexpr uint64_t GET_PED_RELATIONSHIP_GROUP_DEFAULT_HASH = 0xE84E1C71BD022F0Full;
constexpr uint64_t SET_PED_RELATIONSHIP_GROUP_HASH = 0x7D62226D37F58B53ull;
constexpr uint64_t SET_RELATIONSHIP_BETWEEN_GROUPS = 0xC8A5C85240DA1476ull;
constexpr uint64_t SET_PED_INTO_VEHICLE = 0x61E3F9C208A4F29Dull;

// WORLD THREAT DETECTION (for Friendly NPC reactions)
constexpr uint64_t IS_BULLET_IN_AREA = 0x788D286139AD02CFull;
constexpr uint64_t IS_EXPLOSION_IN_SPHERE = 0x27D3446F29D227B9ull;
constexpr uint64_t GET_VEHICLE_BODY_HEALTH = 0x81CC3E91BDEEC47Aull;

// MOBILE / UI / GAME STATE
constexpr uint64_t GET_PED_PHONE_STATE = 0xA0567FFC02A30D36ull;
constexpr uint64_t IS_PED_MOBILE_PHONE_ACTIVE = 0x7030AF245D52AA90ull;
constexpr uint64_t IS_GAMEPLAY_CAM_RENDERING = 0xB7CB1BED799F158Eull;
constexpr uint64_t IS_SCREEN_FADED_OUT = 0x20D007B80AB8D37Full;
constexpr uint64_t GET_IS_LOADING_SCREEN_ACTIVE = 0x6F9A64F38E2B40A7ull;
constexpr uint64_t IS_CUTSCENE_ACTIVE = 0x5729033625EDA6F2ull;

// VEHICLE
constexpr uint64_t GET_CLOSEST_VEHICLE = 0xC9BAE7E4AD0BA2FCull;
constexpr uint64_t GET_ENTITY_BONE_INDEX_BY_NAME = 0x3893EDB145357016ull;
constexpr uint64_t DOES_VEHICLE_HAVE_DOOR = 0x668E1BDBC2DA5019ull;
constexpr uint64_t GET_VEHICLE_CLASS = 0xB9A1D69F41F0839Eull;
constexpr uint64_t IS_THIS_MODEL_A_BICYCLE = 0xD7CA5AE9D45F5198ull;
constexpr uint64_t IS_THIS_MODEL_A_BIKE = 0xDEDA33888CCE42E0ull;
constexpr uint64_t IS_THIS_MODEL_A_QUADBIKE = 0xEAFCEB0E8164EABFull;
constexpr uint64_t IS_THIS_MODEL_A_CAR = 0x53852E42645E00E9ull;
constexpr uint64_t IS_THIS_MODEL_A_BOAT = 0xA48BC4EA86630383ull;
constexpr uint64_t IS_THIS_MODEL_A_HELI = 0x6241EB3F464A92E9ull;
constexpr uint64_t IS_THIS_MODEL_A_PLANE = 0x535078529427C5E3ull;
constexpr uint64_t IS_THIS_MODEL_A_TRAIN = 0x3E120E8B03F73707ull;
constexpr uint64_t GET_SEAT_PED_IS_TRYING_TO_ENTER = 0x29BE432D90B37A53ull;
constexpr uint64_t IS_PED_A_PLAYER = 0x73934974EDACB3CBull;
constexpr uint64_t IS_ENTITY_A_MISSION_ENTITY = 0xB24B442EEC7E6F09ull;
constexpr uint64_t TASK_LEAVE_VEHICLE = 0x5B6F41FD2C24319Eull;
constexpr uint64_t GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS = 0xEA19D1F9563AA0E3ull;
constexpr uint64_t GET_VEHICLE_MODEL_NUMBER_OF_SEATS = 0x00C5E83C65A878C9ull;
constexpr uint64_t IS_VEHICLE_SEAT_FREE = 0x355B131B1FAD3E4Eull;
constexpr uint64_t IS_SEAT_WARP_ONLY = 0xB24186B0315E971Bull;
constexpr uint64_t GET_PED_IN_VEHICLE_SEAT = 0x8F49AC9944BF22DDull;
constexpr uint64_t GET_SEAT_PED_IS_USING = 0xDDD5FF1AB18934A8ull;
constexpr uint64_t GET_VEHICLE_DOOR_LOCK_STATUS = 0xB0DB962C379802EBull;
constexpr uint64_t SET_VEHICLE_DOORS_LOCKED = 0xF8A2AA2669087595ull;
constexpr uint64_t SET_VEHICLE_DOORS_LOCKED_FOR_ALL_PLAYERS = 0x56B70723DC7E6882ull;

// SHAPETEST
constexpr uint64_t START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE = 0x5CE1AA79C886F927ull;
constexpr uint64_t GET_SHAPE_TEST_RESULT = 0xAEF704E212175383ull;

// TASK
constexpr uint64_t GET_SCRIPT_TASK_STATUS = 0x79CD772A880E4147ull;
constexpr int kScriptTaskEnterVehicle = 48;  // 1.0.2.1 SCRIPT_TASK_ENTER_VEHICLE ordinal
constexpr uint64_t CLEAR_PED_TASKS = 0xE9500D321E10C3EDull;
constexpr uint64_t TASK_ENTER_VEHICLE = 0xB92F63573DF1AF55ull;

// Title build 1.0.2.1 ped flags. See ragetools/vi-natives, enums/b930.json.
// 3   (0x003) = PCF_DontAllowToBeDraggedOutOfVehicle
// 46  (0x02E) = PCF_PedsJackingMeDontGetIn
// 32  (0x020) = PCF_PreventPedFromReactingToBeingJacked
// 44  (0x02C) = PCF_AllowPlayerToInterruptVehicleEntryExit
// 51  (0x033) = PCF_PreventAutoShuffleToDriversSeat (was 184 in GTA V)
// 140 (0x08C) = PCF_PreventDraggedOutOfCarThreatResponse
// 215 (0x0D7) = PCF_StayInCarOnJack
constexpr int kPedConfigFlagDontAllowDraggedOut = 3;
constexpr int kPedConfigFlagJackerDoesntGetIn = 46;
constexpr int kPedConfigFlagPreventJackReaction = 32;
constexpr int kPedConfigFlagAllowInterruptEntry = 44;
constexpr int kPedConfigFlagPreventAutoShuffle = 51;
constexpr int kPedConfigFlagNotAllowedToJackPlayers = 103; // PCF_NotAllowedToJackAnyPlayers
constexpr int kPedConfigFlagPreventDraggedThreat = 140;
constexpr int kPedConfigFlagStayInCarOnJack = 215;

// GTA VI 1.0.2.1 eCombatAttributes (proven from game_scarlett_master.exe disassembly):
// 8  (0x08) = AlwaysFlee
// 75 (0x4B) = LeaveVehicles
constexpr int kCombatAttrAlwaysFlee = 8;
constexpr int kCombatAttrLeaveVehicles = 75;

// GTA VI 1.0.2.1 ped blackboard bool set while a shop rack menu is open.
constexpr int kShopMenuBlackboardBool = 1721729530;

}  // namespace natives

}  // namespace be_passenger
