// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include <cstdlib>
#include "common/types.h"

namespace Shader {

/// bbport: PCI vendor of the GPU the game runs on, set by Vulkan::Instance once it picks the
/// physical device (0 until then).
inline std::atomic<u32>& GpuVendorId() {
    static std::atomic<u32> id{0};
    return id;
}

/// bbport (TOport 0.2.0): the AMD path. The fixes made for AMD (FMask reads with 4 components,
/// 2-byte buffers read by word, compile-thread copies with the asking draw's user data, no
/// reduced scene without DLSS) only run on AMD and other non-NVIDIA GPUs (Intel). NVIDIA keeps
/// the v0.1.7 code and shader cache versions, as it was tested and released.
/// BB_AMD_FIXES=1 or 0 forces either path (A/B tests).
inline bool AmdFixesEnabled() {
    static const int forced = [] {
        const char* env = std::getenv("BB_AMD_FIXES");
        return env && env[0] ? (env[0] != '0' ? 1 : 0) : -1;
    }();
    if (forced >= 0) {
        return forced == 1;
    }
    return GpuVendorId().load(std::memory_order_relaxed) != 0x10DE;
}

/// bbport: buffers of 2-byte elements read by 16-bit word, so the 2-byte part of their guest
/// offset is kept where the storage alignment is 4 (AMD). AMD path only (AmdFixesEnabled);
/// BB_U16_OFFSETS=0 turns it off for A/B tests; the shader cache version follows it, so both
/// builds of a shader never mix.
inline bool U16OffsetsEnabled() {
    static const bool env_on = [] {
        const char* env = std::getenv("BB_U16_OFFSETS");
        return !env || env[0] != '0';
    }();
    return env_on && AmdFixesEnabled();
}

struct Profile {
    u32 max_viewport_width{};
    u32 max_viewport_height{};
    u32 max_shared_memory_size{};
    u32 supported_spirv{0x00010000};
    u32 subgroup_size{};
    u32 sparse_page_shift{};
    bool support_int8{};
    bool support_int16{};
    bool support_int64{};
    bool support_float16{};
    bool support_float64{};
    bool supports_denorm_behavior_independence{};
    bool supports_rounding_mode_independence{};
    bool support_fp16_denorm_preserve{};
    bool support_fp16_denorm_flush{};
    bool support_fp16_round_to_zero{};
    bool support_fp32_denorm_preserve{};
    bool support_fp32_denorm_flush{};
    bool support_fp32_round_to_zero{};
    bool support_fp64_denorm_preserve{};
    bool support_fp64_denorm_flush{};
    bool support_fp64_round_to_zero{};
    bool support_fp16_signed_zero_inf_nan_preserve{};
    bool support_fp32_signed_zero_inf_nan_preserve{};
    bool support_fp64_signed_zero_inf_nan_preserve{};
    bool supports_image_load_store_lod{};
    bool supports_native_cube_calc{};
    bool supports_trinary_minmax{};
    bool supports_buffer_fp32_atomic_min_max{};
    bool supports_image_fp32_atomic_min_max{};
    bool supports_buffer_int64_atomics{};
    bool supports_shared_int64_atomics{};
    bool supports_workgroup_explicit_memory_layout{};
    bool supports_amd_shader_explicit_vertex_parameter{};
    bool supports_fragment_shader_barycentric{};
    bool supports_shader_subgroup_clock{};
    bool has_broken_spirv_clamp{};
    bool lower_left_origin_mode{};
    bool needs_manual_interpolation{};
    /// bbport: NVIDIA without fragment shader barycentrics (Pascal and older).
    bool needs_integer_interpolation_fix{};
    bool needs_lds_barriers{};
    bool needs_buffer_offsets{};
    bool needs_unorm_fixup{};
    bool needs_clip_distance_emulation{};
    bool supports_shader_stencil_export{};

    bool operator==(const Profile&) const = default;
};

} // namespace Shader
