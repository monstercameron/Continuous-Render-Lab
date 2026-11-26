#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(_M_ARM64) || defined(__aarch64__)
#include <arm64_neon.h>
#define CONTINUOUS_RENDER_HAS_ARM64_NEON 1
#else
#define CONTINUOUS_RENDER_HAS_ARM64_NEON 0
#endif

namespace continuous_render_lab::simd {

inline constexpr const char* backend_name() {
#if CONTINUOUS_RENDER_HAS_ARM64_NEON
    return "arm64_neon";
#else
    return "scalar";
#endif
}

inline void advance_clamped_position(
    float& x,
    float& y,
    float& z,
    float delta_x,
    float delta_y,
    float delta_z,
    float min_x,
    float min_y,
    float min_z,
    float max_x,
    float max_y,
    float max_z) {
#if CONTINUOUS_RENDER_HAS_ARM64_NEON
    alignas(16) const float pos_lanes[4] = {x, y, z, 0.0f};
    alignas(16) const float delta_lanes[4] = {delta_x, delta_y, delta_z, 0.0f};
    alignas(16) const float min_lanes[4] = {min_x, min_y, min_z, 0.0f};
    alignas(16) const float max_lanes[4] = {max_x, max_y, max_z, 0.0f};
    const float32x4_t updated = vaddq_f32(vld1q_f32(pos_lanes), vld1q_f32(delta_lanes));
    const float32x4_t clamped = vminq_f32(vmaxq_f32(updated, vld1q_f32(min_lanes)), vld1q_f32(max_lanes));
    alignas(16) float out_lanes[4]{};
    vst1q_f32(out_lanes, clamped);
    x = out_lanes[0];
    y = out_lanes[1];
    z = out_lanes[2];
#else
    x = std::clamp(x + delta_x, min_x, max_x);
    y = std::clamp(y + delta_y, min_y, max_y);
    z = std::clamp(z + delta_z, min_z, max_z);
#endif
}

}
