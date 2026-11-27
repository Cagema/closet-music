#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace closet {

inline constexpr std::uint32_t kHookIpcVersion = 1;

// Use naturally aligned 32-bit fields so both sides can use Windows interlocked
// operations for concurrent access. The controller owns the parameter fields.
struct HookIpc {
    std::uint32_t version = kHookIpcVersion;

    std::int32_t preset = 3; // PresetId::NeighborWall
    float level_db = 0.0f;
    std::uint32_t enabled = 1;
    std::uint32_t match_lufs = 1;

    // The audio host owns telemetry. Zero active streams means idle.
    std::uint32_t active_streams = 0;
    std::uint32_t sample_rate = 0;
    std::uint32_t channels = 0;
    float last_src_lufs = -std::numeric_limits<float>::infinity();
};

static_assert(std::is_trivially_copyable_v<HookIpc>);
static_assert(std::is_standard_layout_v<HookIpc>);
static_assert(alignof(HookIpc) == 4 && sizeof(HookIpc) == 36);
static_assert(offsetof(HookIpc, preset) == 4);
static_assert(offsetof(HookIpc, active_streams) == 20);
static_assert(offsetof(HookIpc, last_src_lufs) == 32);

} // namespace closet
