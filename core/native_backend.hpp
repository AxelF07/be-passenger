#pragma once

#include "gta6_types.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace be_passenger {

enum class LogLevel : uint8_t {
    Error = 0,
    Warn = 1,
    Info = 2,
    Debug = 3,
};

// Abstract host bridge implemented by PengVIn (.so), ViceHook (.asi), and unit test mocks.
class INativeBackend {
public:
    virtual ~INativeBackend() = default;

    // Returns true if the native hash is available in the running game build.
    virtual bool NativeExists(uint64_t hash) const = 0;

    // Invokes a GTA VI native on the script thread using 64-bit VM cells.
    // Returns true on success.
    virtual bool InvokeNative(
        uint64_t hash,
        const uint64_t* args,
        size_t argCount,
        uint64_t* results,
        size_t resultCap) = 0;

    // Guarded process memory read used for managed native buffers (e.g. GET_PED_NEARBY_VEHICLES).
    // Returns false if the address range is unreadable.
    virtual bool ReadMemory(uintptr_t addr, void* out, size_t len) const {
        (void)addr;
        (void)out;
        (void)len;
        return false;
    }

    // Optional extra vehicle enumeration (e.g., ViceHook worldGetAll).
    // Default returns empty; core uses GET_PED_NEARBY_VEHICLES + raycast + GET_CLOSEST_VEHICLE.
    virtual void EnumerateWorldVehicles(std::vector<Vehicle>& /*out*/) {}

    // Optional: pulse the game's own Enter Vehicle input (~80ms) so locked front passenger
    // doors trigger GTA VI's native "try handle -> locked -> lockpick / clone / smash" choice UI.
    // Returns true if the host accepted the pulse.
    virtual bool RequestNativeEnterPulse() { return false; }

    // Logging & user feedback.
    virtual void Log(LogLevel level, const char* message) = 0;
    virtual void Toast(const char* message, uint32_t durationMs) = 0;
};

}  // namespace be_passenger
