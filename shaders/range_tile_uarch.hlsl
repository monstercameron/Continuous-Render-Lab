cbuffer TileUarchConstants : register(b0) {
    float4 camera_position_tan_y;
    float4 camera_right_tan_x;
    float4 camera_up_rcp_width;
    float4 camera_forward_rcp_height;
    float4 previous_camera_position_rcp_tan_y;
    float4 previous_camera_right_rcp_tan_x;
    float4 previous_camera_up_cut;
    float4 previous_camera_forward_time;
    float4 ball_center_stress;
    float4 previous_ball_center_unused;
    float4 motion_4d_params;
    float4 motion_4d_extra;
    uint4 tile_grid_params;
    uint4 viewport_and_budget;
    uint4 policy_flags;
    float4 light0_pos_radius;
    float4 prev_light0_pos_inval;
    float4 light1_pos_radius;
    float4 prev_light1_pos_pbr;
    uint4 anchor_ctrl;
    uint4 uarch_v2_flags;
    float4 anchor_time_params;
    uint4 world_lighting_params;
};

cbuffer TileExecSlice : register(b1) {
    uint exec_tile_offset;
    uint exec_use_slice;
    uint exec_tile_limit;
    uint exec_flags;
};

struct AnchorPoseGpu {
    float4 pos_rcptany;
    float4 right_rcptanx;
    float4 up_time;
    float4 fwd_gen;
    float4 meta_extra;
};

struct RangeVertexGpu {
    float3 position;
    float3 normal;
    float3 tangent;
    float2 uv;
    uint material_id;
    float emissive_weight;
};

struct InstanceData {
    float4x4 model;
    float4x4 prev_model;
    float4 tint_emissive;
    uint4 entity_meta;
};

Texture2D<float4> prev_color_texture : register(t0);
Texture2D<float> prev_depth_texture : register(t1);
Texture2D<uint> prev_vis_texture : register(t2);

#include "pbr_materials.hlsl"

Texture2D<float4> pbr_hero_albedo : register(t8);
Texture2D<float4> pbr_hero_normal : register(t9);
Texture2D<float4> pbr_hero_orm : register(t10);

StructuredBuffer<RangeVertexGpu> range_vertices : register(t11);
StructuredBuffer<uint> range_indices : register(t12);
StructuredBuffer<InstanceData> range_instances : register(t13);

Texture2D<uint> cur_vis_raw_texture : register(t14);
Texture2D<float> cur_depth_texture : register(t15);
Texture2D<float2> cur_motion_texture : register(t16);
Texture2D<uint2> prev_tile_dir_texture : register(t17);
Texture2D<float4> anchor_pool_color : register(t18);
Texture2D<float> anchor_pool_depth : register(t19);
Texture2D<uint> anchor_pool_meta : register(t20);
Texture2DArray<uint> anchor_page_table : register(t21);
StructuredBuffer<AnchorPoseGpu> anchor_pose_buffer : register(t22);
StructuredBuffer<uint> anchor_pool_slot_gen : register(t23);

RWTexture2D<float4> out_color_uav : register(u0);
RWTexture2D<uint> out_vis_uav : register(u1);
RWTexture2D<uint2> out_tile_dir_uav : register(u2);
RWStructuredBuffer<uint> tile_job_queue_uav : register(u3);
RWStructuredBuffer<uint> tile_candidate_meta_uav : register(u4);
RWByteAddressBuffer tile_indirect_args_uav : register(u5);
RWTexture2D<float4> anchor_pool_color_uav : register(u6);
RWTexture2D<float> anchor_pool_depth_uav : register(u7);
RWTexture2D<uint> anchor_pool_meta_uav : register(u8);
RWTexture2DArray<uint> anchor_page_table_uav : register(u9);
RWTexture2D<uint> tile_pub_dir_uav : register(u10);
RWStructuredBuffer<uint> anchor_pool_slot_gen_uav : register(u11);

SamplerState linear_clamp_sampler : register(s0);
SamplerState point_clamp_sampler : register(s1);

#include "range_lighting.hlsl"

groupshared uint g_dirty_pixel_count;
groupshared uint g_disoccluded_count;
groupshared uint g_moving_count;
groupshared uint g_light_dirty_count;
groupshared uint g_non_sky_count;
groupshared uint g_max_age_in_tile;
groupshared uint g_uncached_count;
groupshared uint g_softened_count;
groupshared uint g_max_blur_debt;
groupshared uint g_max_light_urgency;
groupshared uint g_viewmodel_count;
groupshared uint g_vm_disoccl_count;
groupshared uint g_subtile_dirty_mask;
groupshared uint g_active_subtiles[16];
groupshared uint g_active_subtile_count;
groupshared uint g_work_item_idx;

uint range_pack_vis(uint id_tag, uint age, uint blur_debt, uint anchor_slot, bool has_anchor, bool muzzle_lit) {
    uint blur_q = min(63u, (blur_debt + 3u) >> 2u);
    uint age_q = (age >= 255u) ? 127u : min(age, 126u);
    return (id_tag & 127u)
        | ((anchor_slot & 127u) << 7u)
        | ((has_anchor ? 1u : 0u) << 14u)
        | ((age_q & 127u) << 15u)
        | ((blur_q & 63u) << 22u)
        | ((muzzle_lit ? 1u : 0u) << 28u);
}

bool range_project_to_anchor_uv(float3 world_pos, AnchorPoseGpu pose, out float2 out_uv, out float out_view_z) {
    float3 relative = world_pos - pose.pos_rcptany.xyz;
    float view_z = dot(relative, pose.fwd_gen.xyz);
    out_view_z = view_z;
    if (view_z <= 0.04) {
        out_uv = float2(-1.0, -1.0);
        return false;
    }
    float inv_z = rcp(view_z);
    float ndc_x = dot(relative, pose.right_rcptanx.xyz) * inv_z * pose.right_rcptanx.w;
    float ndc_y = dot(relative, pose.up_time.xyz) * inv_z * pose.pos_rcptany.w;
    out_uv = float2(ndc_x * 0.5 + 0.5, 0.5 - ndc_y * 0.5);
    return out_uv.x >= 0.0 && out_uv.x <= 1.0 && out_uv.y >= 0.0 && out_uv.y <= 1.0;
}

float3 range_catmull_rom_prev(float2 uv, float2 viewport_size, float2 inv_size) {
    float2 sample_pos = uv * viewport_size;
    float2 tc1 = floor(sample_pos - 0.5) + 0.5;
    float2 f = sample_pos - tc1;
    float2 f2 = f * f;
    float2 f3 = f2 * f;

    float2 w0 = f2 - 0.5 * (f3 + f);
    float2 w1 = 1.5 * f3 - 2.5 * f2 + 1.0;
    float2 w3 = 0.5 * (f3 - f2);
    float2 w2 = 1.0 - w0 - w1 - w3;

    float2 w12 = w1 + w2;
    float2 offset12 = w2 / max(w12, float2(1e-4, 1e-4));

    float2 uv_min = 0.5 * inv_size;
    float2 uv_max = 1.0 - uv_min;
    float2 tc0 = clamp((tc1 - 1.0) * inv_size, uv_min, uv_max);
    float2 tc3 = clamp((tc1 + 2.0) * inv_size, uv_min, uv_max);
    float2 tc12 = clamp((tc1 + offset12) * inv_size, uv_min, uv_max);

    float3 s0 = prev_color_texture.SampleLevel(linear_clamp_sampler, float2(tc12.x, tc0.y), 0).rgb;
    float3 s1 = prev_color_texture.SampleLevel(linear_clamp_sampler, float2(tc0.x, tc12.y), 0).rgb;
    float3 s2 = prev_color_texture.SampleLevel(linear_clamp_sampler, float2(tc12.x, tc12.y), 0).rgb;
    float3 s3 = prev_color_texture.SampleLevel(linear_clamp_sampler, float2(tc3.x, tc12.y), 0).rgb;
    float3 s4 = prev_color_texture.SampleLevel(linear_clamp_sampler, float2(tc12.x, tc3.y), 0).rgb;

    float wt0 = w12.x * w0.y;
    float wt1 = w0.x * w12.y;
    float wt2 = w12.x * w12.y;
    float wt3 = w3.x * w12.y;
    float wt4 = w12.x * w3.y;
    float3 bicubic = (s0 * wt0 + s1 * wt1 + s2 * wt2 + s3 * wt3 + s4 * wt4) / max(wt0 + wt1 + wt2 + wt3 + wt4, 1e-4);
    float3 box_min = min(min(s0, s1), min(s2, min(s3, s4)));
    float3 box_max = max(max(s0, s1), max(s2, max(s3, s4)));
    return clamp(bicubic, box_min, box_max);
}

float3 range_catmull_rom_anchor_atlas(float2 local_pos, int2 tile_base) {
    float2 inv_atlas = float2(1.0 / 4096.0, 1.0 / 2048.0);
    float2 tc1 = floor(local_pos - 0.5) + 0.5;
    float2 f = local_pos - tc1;
    float2 f2 = f * f;
    float2 f3 = f2 * f;

    float2 w0 = f2 - 0.5 * (f3 + f);
    float2 w1 = 1.5 * f3 - 2.5 * f2 + 1.0;
    float2 w3 = 0.5 * (f3 - f2);
    float2 w2 = 1.0 - w0 - w1 - w3;

    float2 w12 = w1 + w2;
    float2 offset12 = w2 / max(w12, float2(1e-4, 1e-4));

    float2 lo = float2(tile_base) + 0.5;
    float2 hi = float2(tile_base) + 15.5;
    float2 tc0 = clamp(float2(tile_base) + tc1 - 1.0, lo, hi) * inv_atlas;
    float2 tc3 = clamp(float2(tile_base) + tc1 + 2.0, lo, hi) * inv_atlas;
    float2 tc12 = clamp(float2(tile_base) + tc1 + offset12, lo, hi) * inv_atlas;

    float3 s0 = anchor_pool_color.SampleLevel(linear_clamp_sampler, float2(tc12.x, tc0.y), 0).rgb;
    float3 s1 = anchor_pool_color.SampleLevel(linear_clamp_sampler, float2(tc0.x, tc12.y), 0).rgb;
    float3 s2 = anchor_pool_color.SampleLevel(linear_clamp_sampler, float2(tc12.x, tc12.y), 0).rgb;
    float3 s3 = anchor_pool_color.SampleLevel(linear_clamp_sampler, float2(tc3.x, tc12.y), 0).rgb;
    float3 s4 = anchor_pool_color.SampleLevel(linear_clamp_sampler, float2(tc12.x, tc3.y), 0).rgb;

    float wt0 = w12.x * w0.y;
    float wt1 = w0.x * w12.y;
    float wt2 = w12.x * w12.y;
    float wt3 = w3.x * w12.y;
    float wt4 = w12.x * w3.y;
    float3 bicubic = (s0 * wt0 + s1 * wt1 + s2 * wt2 + s3 * wt3 + s4 * wt4) / max(wt0 + wt1 + wt2 + wt3 + wt4, 1e-4);
    float3 box_min = min(min(s0, s1), min(s2, min(s3, s4)));
    float3 box_max = max(max(s0, s1), max(s2, max(s3, s4)));
    return clamp(bicubic, box_min, box_max);
}

float3 range_guarded_bilinear_anchor_atlas(
    float2 a_pos,
    int2 center_tile,
    int2 center_tile_base,
    uint anchor_slot,
    uint expected_gen,
    uint expected_meta,
    float ref_z,
    float z_tol,
    int2 max_vp,
    float3 fallback_color) {
    float2 p = a_pos - 0.5;
    int2 c0 = int2(floor(p));
    float2 f = saturate(p - float2(c0));
    f = f * f * (3.0 - 2.0 * f);
    float4 bw = float4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
    float3 acc = float3(0.0, 0.0, 0.0);
    float w_sum = 0.0;
    [unroll]
    for (int i = 0; i < 4; ++i) {
        int2 c = clamp(c0 + int2(i & 1, i >> 1), int2(0, 0), max_vp);
        int2 ct = c >> 4;
        int2 tb = center_tile_base;
        bool valid_tile = true;
        if (ct.x != center_tile.x || ct.y != center_tile.y) {
            uint pe = anchor_page_table.Load(int4(ct, (int)anchor_slot, 0));
            if (pe == 0u) {
                valid_tile = false;
            } else {
                uint ps = pe - 1u;
                if (anchor_pool_slot_gen[ps] != expected_gen) {
                    valid_tile = false;
                } else {
                    tb = int2((int)((ps & 255u) << 4u), (int)((ps >> 8u) << 4u));
                }
            }
        }
        if (valid_tile) {
            int2 apx = tb + (c & 15);
            if (anchor_pool_meta.Load(int3(apx, 0)) == expected_meta) {
                float cz = anchor_pool_depth.Load(int3(apx, 0));
                if (abs(cz - ref_z) <= z_tol) {
                    float w = bw[i];
                    acc += anchor_pool_color.Load(int3(apx, 0)).rgb * w;
                    w_sum += w;
                }
            }
        }
    }
    return (w_sum > 1e-4) ? (acc / w_sum) : fallback_color;
}

float3 range_guarded_bilinear_prev(
    float2 prev_pos,
    uint id_tag,
    float ref_z,
    float z_tol,
    int2 max_vp,
    float3 fallback_color) {
    float2 p = prev_pos - 0.5;
    int2 c0 = int2(floor(p));
    float2 f = saturate(p - float2(c0));
    f = f * f * (3.0 - 2.0 * f);
    float4 bw = float4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
    float3 acc = float3(0.0, 0.0, 0.0);
    float w_sum = 0.0;
    [unroll]
    for (int i = 0; i < 4; ++i) {
        int2 c = clamp(c0 + int2(i & 1, i >> 1), int2(0, 0), max_vp);
        if ((prev_vis_texture.Load(int3(c, 0)) & 127u) == id_tag) {
            float cz = prev_depth_texture.Load(int3(c, 0));
            if (abs(cz - ref_z) <= z_tol) {
                float w = bw[i];
                acc += prev_color_texture.Load(int3(c, 0)).rgb * w;
                w_sum += w;
            }
        }
    }
    return (w_sum > 1e-4) ? (acc / w_sum) : fallback_color;
}

float3 intersect_ray_triangle_bary(float3 ray_origin, float3 ray_dir, float3 wp0, float3 e1, float3 e2, float3 s) {
    float3 pvec = cross(ray_dir, e2);
    float det = dot(e1, pvec);
    float safe_det = (abs(det) > 1e-12) ? det : ((det >= 0.0) ? 1e-12 : -1e-12);
    float inv_det = rcp(safe_det);
    float u = dot(s, pvec) * inv_det;
    float3 qvec = cross(s, e1);
    float v = dot(ray_dir, qvec) * inv_det;
    return float3(1.0 - u - v, u, v);
}

uint range_compact_1_by_1(uint x) {
    x &= 0x55555555u;
    x = (x ^ (x >> 1u)) & 0x33333333u;
    x = (x ^ (x >> 2u)) & 0x0f0f0f0fu;
    x = (x ^ (x >> 4u)) & 0x00ff00ffu;
    x = (x ^ (x >> 8u)) & 0x0000ffffu;
    return x;
}

uint2 range_decode_morton_2d(uint code) {
    return uint2(range_compact_1_by_1(code), range_compact_1_by_1(code >> 1u));
}

float range_synthetic_stress(float3 world_pos, float3 normal, float2 uv, uint load_iters, uint load_kind) {
    if (load_iters == 0u) return 0.0;
    float acc = 0.0;
    if (load_kind == 1u) {
        uint passes = max(1u, load_iters / 24u);
        [loop]
        for (uint r = 0u; r < passes; ++r) {
            float a = (float)r * 2.3999632 + world_pos.x * 0.7 + world_pos.z * 0.3;
            float2 tap_uv = frac(uv + float2(cos(a), sin(a)) * (0.04 + 0.015 * (float)(r & 7u)));
            float3 c = prev_color_texture.SampleLevel(linear_clamp_sampler, tap_uv, 0).rgb;
            float d = prev_depth_texture.SampleLevel(linear_clamp_sampler, tap_uv, 0);
            acc += (dot(c, float3(0.3, 0.5, 0.2)) + d * 0.01) * 1e-5;
        }
        return acc;
    }
    float3 sp = world_pos + normal * 0.1;
    [loop]
    for (uint i = 0u; i < load_iters; ++i) {
        sp = sin(sp * 1.73205 + float3(0.31, 0.57, 0.83));
        acc += dot(sp, float3(0.17, 0.23, 0.19));
    }
    return acc * 1e-6;
}

[numthreads(8, 8, 1)]
void range_feeder_score_main(
    uint3 group_id : SV_GroupID,
    uint3 group_thread_id : SV_GroupThreadID) {
    uint tile_w = tile_grid_params.x;
    uint tile_h = tile_grid_params.y;
    uint tiles_x = tile_grid_params.z;
    uint tiles_y = tile_grid_params.w;
    if (group_id.x >= tiles_x || group_id.y >= tiles_y) {
        return;
    }

    uint local_linear = group_thread_id.y * 8u + group_thread_id.x;
    if (local_linear == 0u) {
        g_dirty_pixel_count = 0u;
        g_disoccluded_count = 0u;
        g_moving_count = 0u;
        g_light_dirty_count = 0u;
        g_non_sky_count = 0u;
        g_max_age_in_tile = 0u;
        g_uncached_count = 0u;
        g_softened_count = 0u;
        g_max_blur_debt = 0u;
        g_max_light_urgency = 0u;
        g_viewmodel_count = 0u;
        g_vm_disoccl_count = 0u;
        g_subtile_dirty_mask = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    uint viewport_width = viewport_and_budget.x;
    uint viewport_height = viewport_and_budget.y;
    float2 viewport_size = float2((float)viewport_width, (float)viewport_height);
    float2 inv_viewport = float2(camera_up_rcp_width.w, camera_forward_rcp_height.w);
    bool has_prev_cache = (policy_flags.x != 0u) && (previous_camera_up_cut.w < 0.5);
    bool coarse_blur_enabled = (policy_flags.y != 0u);
    bool leading_edge_enabled = (policy_flags.z != 0u);
    bool light_inval_enabled = prev_light1_pos_pbr.z > 0.5;
    bool anchor_reproj_enabled = (anchor_ctrl.x != 0u);
    uint cur_anchor_gen = anchor_ctrl.y;

    float2 lead_dir = motion_4d_params.xy;
    float motion_speed = motion_4d_params.z;
    float decel_boost = motion_4d_params.w;
    float foe_weight = motion_4d_extra.x;
    bool full_camera_moving = motion_speed > 0.03;

    uint tile_origin_x = group_id.x * tile_w;
    uint tile_origin_y = group_id.y * tile_h;
    float2 tile_uv_center = (float2(tile_origin_x + tile_w * 0.5, tile_origin_y + tile_h * 0.5)) * inv_viewport;
    float2 tile_ndc = float2(tile_uv_center.x * 2.0 - 1.0, 1.0 - tile_uv_center.y * 2.0);

    float fovea_r = length(float2(tile_ndc.x * 0.85, tile_ndc.y * 1.05));
    bool in_center_core = (fovea_r <= 0.54);
    float rot_lead_alignment = dot(tile_ndc, lead_dir);
    float perp_lead = abs(tile_ndc.x * (-lead_dir.y) + tile_ndc.y * lead_dir.x);
    float foe_alignment = 1.0 - saturate(fovea_r * 0.78);
    float leading_alignment = lerp(rot_lead_alignment, foe_alignment * 2.0 - 1.0, foe_weight);
    float expected_lifetime = full_camera_moving
        ? saturate(0.5 + 0.58 * leading_alignment)
        : 1.0;
    bool on_leading_edge = full_camera_moving && (
        (foe_weight < 0.65 && rot_lead_alignment > 0.22)
        || (foe_weight >= 0.65 && fovea_r <= 0.60));

    float starve_threshold = lerp(0.24, 0.14, foe_weight);
    bool tile_is_trailing_starved = leading_edge_enabled && full_camera_moving
        && !in_center_core && !on_leading_edge
        && (expected_lifetime < starve_threshold);
    bool apply_velocity_blur = coarse_blur_enabled && full_camera_moving
        && (motion_speed > 0.25)
        && !in_center_core && !on_leading_edge
        && (fovea_r > 0.58)
        && (leading_alignment < 0.05);

    bool muzzle_active = (light0_pos_radius.w > 0.02) || (prev_light0_pos_inval.w > 0.02);
    float3 cam_pos = camera_position_tan_y.xyz;
    float3 cam_r = camera_right_tan_x.xyz * camera_right_tan_x.w;
    float3 cam_u = camera_up_rcp_width.xyz * camera_position_tan_y.w;
    float3 cam_f = camera_forward_rcp_height.xyz;

    uint local_dirty = 0u;
    uint local_disoccl = 0u;
    uint local_moving = 0u;
    uint local_light_dirty = 0u;
    uint local_non_sky = 0u;
    uint local_uncached = 0u;
    uint local_softened = 0u;
    uint local_max_age = 0u;
    uint local_max_blur = 0u;
    uint local_max_light_urg = 0u;
    uint local_viewmodel = 0u;
    uint local_vm_disoccl = 0u;
    uint local_subtile_mask = 0u;

    uint tile_pixels = tile_w * tile_h;
    for (uint pix_i = local_linear; pix_i < tile_pixels; pix_i += 64u) {
        uint lx = pix_i % tile_w;
        uint ly = pix_i / tile_w;
        uint px = tile_origin_x + lx;
        uint py = tile_origin_y + ly;
        if (px >= viewport_width || py >= viewport_height) {
            continue;
        }

        bool is_dust2_sky = (world_lighting_params.z & 1u) != 0u;
        float3 sky_col = is_dust2_sky ? float3(0.58, 0.68, 0.80) : float3(0.035, 0.050, 0.068);
        uint vis_raw = cur_vis_raw_texture.Load(int3(px, py, 0));
        if (vis_raw == 0u) {
            out_color_uav[uint2(px, py)] = float4(sky_col, 1.0);
            out_vis_uav[uint2(px, py)] = 0u;
            continue;
        }

        local_non_sky += 1u;
        uint inst_idx = (vis_raw >> 23u) - 1u;
        bool is_viewmodel = ((vis_raw >> 22u) & 1u) != 0u;
        if (is_viewmodel) {
            local_viewmodel += 1u;
        }
        uint tri_id_vis = vis_raw & 0x3FFFFFu;
        uint mat_or_inst = (inst_idx == 0u)
            ? range_vertices[range_indices[tri_id_vis * 3u]].material_id
            : inst_idx;
        uint id_tag = (1u + (mat_or_inst % 63u)) | (is_viewmodel ? 64u : 0u);
        float cur_z = cur_depth_texture.Load(int3(px, py, 0));
        float2 mv = cur_motion_texture.Load(int3(px, py, 0));
        float2 current_uv = (float2((float)px, (float)py) + 0.5) * inv_viewport;
        float2 ndc = float2(current_uv.x * 2.0 - 1.0, 1.0 - current_uv.y * 2.0);
        float3 world_position = cam_pos + (cam_r * ndc.x + cam_u * ndc.y + cam_f) * cur_z;

        float2 previous_uv = current_uv + mv;
        float2 mv_px = abs(mv * viewport_size);
        bool is_dynamic_inst = (inst_idx > 0u);
        bool pixel_moving = is_dynamic_inst && (is_viewmodel || (mv_px.x > 0.15) || (mv_px.y > 0.15));
        bool pixel_light_dirty = false;
        float3 dm = world_position - light0_pos_radius.xyz;
        float md2 = dot(dm, dm);
        float muzzle_irrad = light0_pos_radius.w / (1.0 + 0.35 * md2);
        if (light_inval_enabled && muzzle_active) {
            float3 prev_dm = world_position - prev_light0_pos_inval.xyz;
            float prev_muzzle_irrad = prev_light0_pos_inval.w / (1.0 + 0.35 * dot(prev_dm, prev_dm));
            float delta_irrad = abs(muzzle_irrad - prev_muzzle_irrad);
            if ((is_viewmodel && (light0_pos_radius.w > 0.02 || prev_light0_pos_inval.w > 0.02)) || (delta_irrad > 0.045 && md2 < 24.0)) {
                pixel_light_dirty = true;
                float urg = saturate(delta_irrad * 2.4);
                local_max_light_urg = max(local_max_light_urg, (uint)(110.0 + urg * 145.0));
            }
        }

        float3 cached_color = float3(0.035, 0.050, 0.068);
        uint pixel_age = 0u;
        uint pixel_blur_debt = 0u;
        uint pixel_anchor_slot = 0u;
        bool pixel_has_anchor = false;
        bool pixel_muzzle_lit = false;
        bool cache_hit = false;
        bool pixel_disoccluded = false;

        bool prev_in_bounds = previous_uv.x >= 0.0 && previous_uv.x <= 1.0 && previous_uv.y >= 0.0 && previous_uv.y <= 1.0;
        if (has_prev_cache && prev_in_bounds) {
            int2 prev_coord = clamp(
                int2(previous_uv * viewport_size),
                int2(0, 0),
                int2((int)viewport_width - 1, (int)viewport_height - 1));
            float prev_z = prev_depth_texture.Load(int3(prev_coord, 0));
            uint prev_vis = prev_vis_texture.Load(int3(prev_coord, 0));
            uint prev_id_tag = prev_vis & 127u;
            if (!is_viewmodel && ((prev_id_tag & 64u) != 0u)) {
                local_vm_disoccl += 1u;
            }
            uint prev_anchor_slot = (prev_vis >> 7u) & 127u;
            bool prev_has_anchor = ((prev_vis >> 14u) & 1u) != 0u;
            uint prev_age_raw = (prev_vis >> 15u) & 127u;
            uint prev_age = (prev_age_raw >= 127u) ? 255u : prev_age_raw;
            uint prev_blur = ((prev_vis >> 22u) & 63u) << 2u;
            bool prev_authoritative = (prev_id_tag != 0u) && (prev_age_raw < 127u);

            float expected_prev_z = cur_z;
            if (!is_dynamic_inst) {
                expected_prev_z = max(dot(world_position - previous_camera_position_rcp_tan_y.xyz, previous_camera_forward_time.xyz), 0.04);
            }
            float rel_z_err = abs(prev_z - expected_prev_z) / max(expected_prev_z, 0.25);
            float z_thresh = is_viewmodel ? 0.08 : (is_dynamic_inst ? 0.09 : 0.045);
            bool depth_match = rel_z_err < z_thresh;
            bool id_match = (prev_id_tag == id_tag);

            if (depth_match && id_match && prev_authoritative) {
                bool resampled = (mv_px.x > 0.08) || (mv_px.y > 0.08);
                bool used_anchor_1hop = false;
                bool prev_muzzle_lit = ((prev_vis >> 28u) & 1u) != 0u;
                if (prev_muzzle_lit && muzzle_irrad < 0.03) {
                    pixel_light_dirty = true;
                    local_max_light_urg = 255u;
                }
                pixel_muzzle_lit = prev_muzzle_lit;
                pixel_anchor_slot = is_dynamic_inst ? 0u : prev_anchor_slot;
                pixel_has_anchor = is_dynamic_inst ? false : prev_has_anchor;

                bool resolving_from_anchor = (!is_dynamic_inst && prev_has_anchor && prev_blur > 0u && prev_blur <= 64u);
                if (anchor_reproj_enabled && !is_dynamic_inst && prev_has_anchor && (resampled || resolving_from_anchor)) {
                    AnchorPoseGpu apose = anchor_pose_buffer[prev_anchor_slot];
                    uint a_gen = asuint(apose.fwd_gen.w);
                    bool time_mode = (anchor_ctrl.w != 0u);
                    float age_sec = anchor_time_params.x - apose.up_time.w;
                    bool gen_alive = (a_gen > 0u && a_gen < cur_anchor_gen) && (time_mode ? (age_sec >= -0.001 && age_sec <= anchor_time_params.y && (cur_anchor_gen - a_gen) < 128u) : ((cur_anchor_gen - a_gen) < 16u));
                    if (gen_alive) {
                        float2 anchor_uv;
                        float expected_az;
                        if (range_project_to_anchor_uv(world_position, apose, anchor_uv, expected_az)) {
                            float2 a_pos = anchor_uv * viewport_size;
                            int2 a_coord = clamp(
                                int2(a_pos),
                                int2(0, 0),
                                int2((int)viewport_width - 1, (int)viewport_height - 1));
                            uint pool_entry = anchor_page_table.Load(int4(a_coord >> 4, (int)prev_anchor_slot, 0));
                            if (pool_entry > 0u) {
                                uint pool_slot = pool_entry - 1u;
                                if (anchor_pool_slot_gen[pool_slot] == a_gen) {
                                    int2 tile_base = int2((int)((pool_slot & 255u) << 4u), (int)((pool_slot >> 8u) << 4u));
                                    int2 local_px = a_coord & 15;
                                    int2 atlas_px = tile_base + local_px;
                                    uint a_meta = anchor_pool_meta.Load(int3(atlas_px, 0));
                                    uint expected_meta = (id_tag & 127u) | ((a_gen & 0x01FFFFFFu) << 7u);
                                    if (a_meta == expected_meta) {
                                        float a_z = anchor_pool_depth.Load(int3(atlas_px, 0));
                                        float rel_az = abs(a_z - expected_az) / max(expected_az, 0.25);
                                        float mag_ratio = expected_az / max(cur_z, 0.1);
                                        if (rel_az < 0.045 && mag_ratio < 1.08 && mag_ratio > 0.88) {
                                            float az_tol = max(a_z * 0.08, 0.16);
                                            int2 max_vp = int2((int)viewport_width - 1, (int)viewport_height - 1);
                                            bool interior = (local_px.x >= 1 && local_px.x <= 14 && local_px.y >= 1 && local_px.y <= 14);
                                            if (interior) {
                                                float2 inv_atlas = float2(1.0 / 4096.0, 1.0 / 2048.0);
                                                float2 local_f = a_pos - float2((a_coord >> 4) << 4);
                                                float2 g_base = float2(tile_base) + floor(local_f - 0.5);
                                                float2 g00 = g_base * inv_atlas;
                                                float2 g10 = (g_base + float2(2.0, 0.0)) * inv_atlas;
                                                float2 g01 = (g_base + float2(0.0, 2.0)) * inv_atlas;
                                                float2 g11 = (g_base + float2(2.0, 2.0)) * inv_atlas;
                                                uint4 m00 = anchor_pool_meta.GatherRed(point_clamp_sampler, g00);
                                                uint4 m10 = anchor_pool_meta.GatherRed(point_clamp_sampler, g10);
                                                uint4 m01 = anchor_pool_meta.GatherRed(point_clamp_sampler, g01);
                                                uint4 m11 = anchor_pool_meta.GatherRed(point_clamp_sampler, g11);
                                                bool a_edge = any(m00 != expected_meta) || any(m10 != expected_meta) || any(m01 != expected_meta) || any(m11 != expected_meta);
                                                if (!a_edge) {
                                                    float4 z00 = anchor_pool_depth.GatherRed(point_clamp_sampler, g00);
                                                    float4 z10 = anchor_pool_depth.GatherRed(point_clamp_sampler, g10);
                                                    float4 z01 = anchor_pool_depth.GatherRed(point_clamp_sampler, g01);
                                                    float4 z11 = anchor_pool_depth.GatherRed(point_clamp_sampler, g11);
                                                    a_edge = any(abs(z00 - a_z) > az_tol) || any(abs(z10 - a_z) > az_tol) || any(abs(z01 - a_z) > az_tol) || any(abs(z11 - a_z) > az_tol);
                                                }
                                                if (a_edge) {
                                                    float3 pt_col = anchor_pool_color.Load(int3(atlas_px, 0)).rgb;
                                                    cached_color = range_guarded_bilinear_anchor_atlas(
                                                        a_pos, a_coord >> 4, tile_base, prev_anchor_slot, a_gen, expected_meta, a_z, az_tol, max_vp, pt_col);
                                                } else {
                                                    cached_color = range_catmull_rom_anchor_atlas(local_f, tile_base);
                                                }
                                            } else {
                                                float3 pt_col = anchor_pool_color.Load(int3(atlas_px, 0)).rgb;
                                                cached_color = range_guarded_bilinear_anchor_atlas(
                                                    a_pos, a_coord >> 4, tile_base, prev_anchor_slot, a_gen, expected_meta, a_z, az_tol, max_vp, pt_col);
                                            }
                                            used_anchor_1hop = true;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                if (!used_anchor_1hop) {
                    if (resampled) {
                        int max_x = (int)viewport_width - 1;
                        int max_y = (int)viewport_height - 1;
                        float2 prev_pos = previous_uv * viewport_size;
                        float2 g_base = floor(prev_pos - 0.5);
                        float2 g00 = g_base * inv_viewport;
                        float2 g10 = (g_base + float2(2.0, 0.0)) * inv_viewport;
                        float2 g01 = (g_base + float2(0.0, 2.0)) * inv_viewport;
                        float2 g11 = (g_base + float2(2.0, 2.0)) * inv_viewport;
                        uint4 v00 = prev_vis_texture.GatherRed(point_clamp_sampler, g00) & 127u;
                        uint4 v10 = prev_vis_texture.GatherRed(point_clamp_sampler, g10) & 127u;
                        uint4 v01 = prev_vis_texture.GatherRed(point_clamp_sampler, g01) & 127u;
                        uint4 v11 = prev_vis_texture.GatherRed(point_clamp_sampler, g11) & 127u;
                        bool id_edge = any(v00 != id_tag) || any(v10 != id_tag) || any(v01 != id_tag) || any(v11 != id_tag);
                        float z_tol = max(prev_z * 0.05, 0.10);
                        if (!id_edge) {
                            float4 z00 = prev_depth_texture.GatherRed(point_clamp_sampler, g00);
                            float4 z10 = prev_depth_texture.GatherRed(point_clamp_sampler, g10);
                            float4 z01 = prev_depth_texture.GatherRed(point_clamp_sampler, g01);
                            float4 z11 = prev_depth_texture.GatherRed(point_clamp_sampler, g11);
                            id_edge = any(abs(z00 - prev_z) > z_tol) || any(abs(z10 - prev_z) > z_tol) || any(abs(z01 - prev_z) > z_tol) || any(abs(z11 - prev_z) > z_tol);
                        }
                        if (id_edge) {
                            float3 pt_col = prev_color_texture.Load(int3(prev_coord, 0)).rgb;
                            cached_color = range_guarded_bilinear_prev(
                                prev_pos, id_tag, prev_z, z_tol, int2(max_x, max_y), pt_col);
                        } else {
                            cached_color = range_catmull_rom_prev(previous_uv, viewport_size, inv_viewport);
                        }
                    } else {
                        cached_color = prev_color_texture.Load(int3(prev_coord, 0)).rgb;
                    }
                }

                pixel_age = min(prev_age + 1u, 254u);
                bool still_resolving_free = false;
                if (used_anchor_1hop && resolving_from_anchor && !apply_velocity_blur) {
                    float3 prev_disp_col = prev_color_texture.Load(int3(prev_coord, 0)).rgb;
                    if (prev_blur > 32u) {
                        cached_color = lerp(prev_disp_col, cached_color, 0.45);
                        pixel_blur_debt = 32u;
                        still_resolving_free = true;
                    } else if (prev_blur > 16u) {
                        cached_color = lerp(prev_disp_col, cached_color, 0.68);
                        pixel_blur_debt = 16u;
                        still_resolving_free = true;
                    } else {
                        pixel_blur_debt = 0u;
                        still_resolving_free = true;
                    }
                } else {
                    uint added_debt = (resampled && !used_anchor_1hop && !pixel_moving) ? max(16u, min(96u, (uint)(length(mv_px) * 12.0))) : 0u;
                    if (apply_velocity_blur && !is_viewmodel) {
                        added_debt = max(added_debt, 64u);
                    }
                    pixel_blur_debt = (used_anchor_1hop || pixel_moving)
                        ? max(prev_blur, (apply_velocity_blur && !is_viewmodel) ? 64u : 0u)
                        : min(prev_blur + added_debt, 255u);
                }
                if (pixel_blur_debt > 0u && !still_resolving_free) {
                    local_softened += 1u;
                    local_max_blur = max(local_max_blur, pixel_blur_debt);
                }
                bool center_or_lead_soft = (in_center_core || on_leading_edge) && (pixel_blur_debt >= 40u) && !still_resolving_free;
                if (pixel_moving || pixel_light_dirty || center_or_lead_soft || (!full_camera_moving && pixel_blur_debt > 0u && !still_resolving_free)) {
                    cache_hit = false;
                } else {
                    cache_hit = true;
                }
            } else {
                pixel_age = 255u;
                pixel_blur_debt = 255u;
                local_uncached += 1u;
                local_softened += 1u;
                local_max_blur = 255u;
                if (!pixel_moving) {
                    pixel_disoccluded = true;
                }
            }
        } else {
            pixel_age = 255u;
            pixel_blur_debt = 255u;
            local_uncached += 1u;
            local_softened += 1u;
            local_max_blur = 255u;
            if (!pixel_moving) {
                pixel_disoccluded = true;
            }
        }

        if (!cache_hit) {
            local_dirty += 1u;
            uint sub_idx = ((ly >> 2u) << 2u) | (lx >> 2u);
            if (sub_idx < 16u) {
                local_subtile_mask |= (1u << sub_idx);
            }
        }
        if (pixel_disoccluded) local_disoccl += 1u;
        if (pixel_moving) local_moving += 1u;
        if (pixel_light_dirty) local_light_dirty += 1u;
        local_max_age = max(local_max_age, min(pixel_age, 254u));

        if (pixel_age == 255u) {
            uint tri_id = vis_raw & 0x3FFFFFu;
            uint base_i_fb = tri_id * 3u;
            RangeVertexGpu v0 = range_vertices[range_indices[base_i_fb + 0u]];
            RangeVertexGpu v1 = range_vertices[range_indices[base_i_fb + 1u]];
            RangeVertexGpu v2 = range_vertices[range_indices[base_i_fb + 2u]];
            InstanceData inst = range_instances[inst_idx];
            float3 wp0 = mul(inst.model, float4(v0.position, 1.0)).xyz;
            float3 wp1 = mul(inst.model, float4(v1.position, 1.0)).xyz;
            float3 wp2 = mul(inst.model, float4(v2.position, 1.0)).xyz;
            float3 rd_fb = cam_r * ndc.x + cam_u * ndc.y + cam_f;
            float3 b_fb = intersect_ray_triangle_bary(cam_pos, rd_fb, wp0, wp1 - wp0, wp2 - wp0, cam_pos - wp0);
            float2 uv_fb = v0.uv * b_fb.x + v1.uv * b_fb.y + v2.uv * b_fb.z;
            float3 n_interp = v0.normal * b_fb.x + v1.normal * b_fb.y + v2.normal * b_fb.z;
            float3 wn = normalize(mul(inst.model, float4(n_interp, 0.0)).xyz);
            float3 base_alb = float3(0.32, 0.36, 0.40);
            float metallic_fb = 0.05;
            float rough_fb = 0.65;
            if (v0.material_id >= 16u) {
                float d2_slice = clamp((float)(v0.material_id - 16u), 0.0, 99.0);
                base_alb = dust2_albedo_array.SampleLevel(pbr_aniso_sampler, float3(uv_fb, d2_slice), 0.0).rgb;
                float4 orm = dust2_orm_array.SampleLevel(pbr_aniso_sampler, float3(uv_fb, d2_slice), 0.0);
                rough_fb = clamp(orm.g, 0.08, 0.95);
                metallic_fb = saturate(orm.b);
            } else if (v0.material_id == 12u) {
                base_alb = pbr_hero_albedo.SampleLevel(pbr_aniso_sampler, uv_fb, 0.0).rgb;
                float4 orm = pbr_hero_orm.SampleLevel(pbr_aniso_sampler, uv_fb, 0.0);
                rough_fb = clamp(orm.g, 0.08, 0.95);
                metallic_fb = saturate(orm.b);
            } else {
                float slice = clamp((float)v0.material_id, 0.0, 11.0);
                base_alb = pbr_albedo_array.SampleLevel(pbr_aniso_sampler, float3(uv_fb, slice), 0.0).rgb;
                float4 orm = pbr_orm_array.SampleLevel(pbr_aniso_sampler, float3(uv_fb, slice), 0.0);
                rough_fb = clamp(orm.g, 0.08, 0.95);
                metallic_fb = saturate(orm.b);
            }
            base_alb *= inst.tint_emissive.rgb;
            float3 view_v = normalize(cam_pos - world_position);
            float3 refl_v = reflect(-view_v, wn);
            float3 env_fb = pbr_env_cubemap.SampleLevel(linear_clamp_sampler, refl_v, rough_fb * 4.0).rgb;
            float3 f0_fb = lerp(float3(0.04, 0.04, 0.04), base_alb, metallic_fb);
            float3 fb;
            if (is_dust2_sky) {
                GpuClusterLight sun_l = cluster_lights_srv[0];
                float3 sun_dir = normalize(sun_l.dir_cos_outer.xyz);
                float sun_ndotl = saturate(dot(wn, sun_dir));
                float3 warm_amb = lerp(float3(0.24, 0.21, 0.17), float3(0.46, 0.44, 0.40), saturate(wn.y * 0.5 + 0.5));
                fb = base_alb * (1.0 - metallic_fb) * (warm_amb + sun_l.color_atten.rgb * (sun_ndotl * 0.31831))
                    + env_fb * f0_fb * (0.48 - rough_fb * 0.28);
                if (!is_viewmodel) {
                    fb = lerp(fb, float3(0.74, 0.78, 0.84), saturate(cur_z * (1.0 / 220.0)));
                }
            } else {
                float hemi = 0.24 + 0.56 * saturate(wn.y * 0.5 + 0.5);
                fb = base_alb * (1.0 - metallic_fb) * hemi + env_fb * f0_fb * (1.15 - rough_fb * 0.65);
            }
            if (v0.emissive_weight > 0.5 || inst.tint_emissive.w > 0.1) {
                fb += inst.tint_emissive.rgb * max(v0.emissive_weight, inst.tint_emissive.w);
            }
            cached_color = pbr_aces_filmic(fb * 1.10);
        }

        out_vis_uav[uint2(px, py)] = range_pack_vis(id_tag, pixel_age, pixel_blur_debt, pixel_anchor_slot, pixel_has_anchor, pixel_muzzle_lit);
        out_color_uav[uint2(px, py)] = float4(cached_color, 1.0);
    }

    uint wave_dirty = WaveActiveSum(local_dirty);
    uint wave_disoccl = WaveActiveSum(local_disoccl);
    uint wave_moving = WaveActiveSum(local_moving);
    uint wave_light_dirty = WaveActiveSum(local_light_dirty);
    uint wave_non_sky = WaveActiveSum(local_non_sky);
    uint wave_uncached = WaveActiveSum(local_uncached);
    uint wave_softened = WaveActiveSum(local_softened);
    uint wave_max_age = WaveActiveMax(local_max_age);
    uint wave_max_blur = WaveActiveMax(local_max_blur);
    uint wave_max_light_urg = WaveActiveMax(local_max_light_urg);
    uint wave_viewmodel = WaveActiveSum(local_viewmodel);
    uint wave_vm_disoccl = WaveActiveSum(local_vm_disoccl);
    uint wave_subtile_mask = WaveActiveBitOr(local_subtile_mask);
    if (WaveIsFirstLane()) {
        uint unused_prev;
        if (wave_dirty > 0u) InterlockedAdd(g_dirty_pixel_count, wave_dirty, unused_prev);
        if (wave_disoccl > 0u) InterlockedAdd(g_disoccluded_count, wave_disoccl, unused_prev);
        if (wave_moving > 0u) InterlockedAdd(g_moving_count, wave_moving, unused_prev);
        if (wave_light_dirty > 0u) InterlockedAdd(g_light_dirty_count, wave_light_dirty, unused_prev);
        if (wave_non_sky > 0u) InterlockedAdd(g_non_sky_count, wave_non_sky, unused_prev);
        if (wave_uncached > 0u) InterlockedAdd(g_uncached_count, wave_uncached, unused_prev);
        if (wave_softened > 0u) InterlockedAdd(g_softened_count, wave_softened, unused_prev);
        if (wave_max_age > 0u) InterlockedMax(g_max_age_in_tile, wave_max_age, unused_prev);
        if (wave_max_blur > 0u) InterlockedMax(g_max_blur_debt, wave_max_blur, unused_prev);
        if (wave_max_light_urg > 0u) InterlockedMax(g_max_light_urgency, wave_max_light_urg, unused_prev);
        if (wave_viewmodel > 0u) InterlockedAdd(g_viewmodel_count, wave_viewmodel, unused_prev);
        if (wave_vm_disoccl > 0u) InterlockedAdd(g_vm_disoccl_count, wave_vm_disoccl, unused_prev);
        if (wave_subtile_mask > 0u) InterlockedOr(g_subtile_dirty_mask, wave_subtile_mask, unused_prev);
    }
    GroupMemoryBarrierWithGroupSync();

    if (local_linear == 0u) {
        float tile_area = max((float)(tile_w * tile_h), 1.0);
        float disoccl_frac = (float)g_disoccluded_count / tile_area;
        float moving_frac = (float)g_moving_count / tile_area;
        float light_frac = (float)g_light_dirty_count / tile_area;
        float dirty_frac = (float)g_dirty_pixel_count / tile_area;
        float blur_debt_norm = (float)g_max_blur_debt * (1.0 / 255.0);

        float dim_error = saturate(disoccl_frac * 2.2 + moving_frac * 2.0 + light_frac * 1.4 + dirty_frac * 1.0 + blur_debt_norm * 0.75);
        float2 gaze_end = lead_dir * (0.72 * motion_speed * (1.0 - foe_weight));
        float seg_len_sq = dot(gaze_end, gaze_end);
        float seg_t = (seg_len_sq > 1e-4) ? saturate(dot(tile_ndc, gaze_end) / seg_len_sq) : 0.0;
        float2 closest_on_gaze = gaze_end * seg_t;
        float gaze_dist_sq = dot(tile_ndc - closest_on_gaze, tile_ndc - closest_on_gaze);
        float center_gauss = exp(-2.2 * fovea_r * fovea_r);
        float leading_strip_boost = full_camera_moving ? saturate((leading_alignment - 0.15) * 1.35) * (1.0 - 0.28 * perp_lead) : 0.0;
        float dim_gaze = full_camera_moving
            ? saturate(max(center_gauss, exp(-2.0 * gaze_dist_sq) * 0.92) * 0.78 + leading_strip_boost * 0.55)
            : saturate(exp(-1.2 * fovea_r * fovea_r) * 0.78 + 0.22);
        float dim_lifetime = expected_lifetime;
        float age_norm = saturate((float)g_max_age_in_tile / 48.0);
        float dim_temporal = full_camera_moving
            ? saturate(0.30 + decel_boost * 0.55 + (g_uncached_count > 0u ? 0.45 : age_norm * 0.35))
            : saturate((g_dirty_pixel_count > 0u || g_softened_count > 0u) ? (0.45 + 0.55 * blur_debt_norm) : age_norm * 0.25);

        float combined_priority = 0.0;
        if (full_camera_moving) {
            if (leading_edge_enabled) {
                float base_e = max(dim_error, (on_leading_edge ? 0.48 : (in_center_core ? 0.30 : 0.06)));
                float life_term = (in_center_core || on_leading_edge) ? max(pow(dim_lifetime, 1.25), 0.55) : pow(dim_lifetime, 1.85);
                combined_priority = saturate(base_e * (0.20 + 1.45 * dim_gaze) * life_term * (0.45 + 0.75 * dim_temporal));
            } else {
                combined_priority = saturate(max(dim_error, 0.25) * (0.5 + 0.5 * dim_temporal));
            }
        } else {
            combined_priority = (g_dirty_pixel_count > 0u || g_softened_count > 0u)
                ? saturate((0.30 + 0.70 * dim_error) * (0.45 + 0.55 * dim_gaze))
                : 0.0;
        }

        uint prev_ver = (has_prev_cache ? (prev_tile_dir_texture.Load(int3(group_id.xy, 0)).y >> 24u) : 0u) & 255u;
        uint tile_id = group_id.y * tiles_x + group_id.x;
        uint unused_val;
        tile_indirect_args_uav.InterlockedAdd(12, 1u, unused_val);
        if (g_dirty_pixel_count > 0u) {
            tile_indirect_args_uav.InterlockedAdd(36, g_dirty_pixel_count, unused_val);
        }
        if (g_light_dirty_count > 0u) {
            tile_indirect_args_uav.InterlockedAdd(56, 1u, unused_val);
        }

        uint e8 = min(255u, (uint)(dim_error * 255.0 + 0.5));
        uint g8 = min(255u, (uint)(dim_gaze * 255.0 + 0.5));
        uint l8 = min(255u, (uint)(dim_lifetime * 255.0 + 0.5));
        uint t8 = min(255u, (uint)(dim_temporal * 255.0 + 0.5));
        uint p8 = min(255u, (uint)(combined_priority * 255.0 + 0.5));
        uint age8 = min(255u, g_max_age_in_tile);

        bool has_viewmodel = (g_viewmodel_count > 0u);
        bool has_vm_disoccl = (g_vm_disoccl_count > 0u);
        bool wants_full_shade = false;
        if (!has_prev_cache) {
            wants_full_shade = true;
        } else if (!full_camera_moving) {
            wants_full_shade = (g_dirty_pixel_count > 0u) || (g_softened_count > 0u) || has_viewmodel || has_vm_disoccl;
        } else {
            bool sharp_priority_zone = !leading_edge_enabled || in_center_core || on_leading_edge || (dim_gaze > 0.62 && dim_lifetime > 0.40);
            bool disoccl_repair = (g_disoccluded_count > 0u || g_moving_count > 0u)
                && (in_center_core || on_leading_edge || expected_lifetime > 0.22 || g_uncached_count >= (tile_w * tile_h) / 2u);
            wants_full_shade = has_viewmodel || has_vm_disoccl
                || (!tile_is_trailing_starved && (
                    (g_dirty_pixel_count > 0u && sharp_priority_zone)
                    || (leading_edge_enabled && on_leading_edge && (g_uncached_count > 0u || decel_boost > 0.08 || g_max_blur_debt >= 32u))
                    || (in_center_core && (g_uncached_count > 0u || g_max_blur_debt >= 40u || g_max_age_in_tile >= 10u))))
                || disoccl_repair;
        }

        uint tile_state = 0u;
        uint bucket = 7u;
        if (wants_full_shade) {
            bool has_uncached = (g_uncached_count > 0u);
            bool has_moving = (g_moving_count > 0u);
            if (!full_camera_moving) {
                if (has_viewmodel || has_vm_disoccl || (has_uncached && (in_center_core || has_moving)) || g_max_light_urgency >= 180u) {
                    bucket = 0u;
                } else if (has_uncached || (in_center_core && g_max_blur_debt > 0u) || g_max_light_urgency >= 110u) {
                    bucket = 1u;
                } else if (g_max_blur_debt >= 48u || (in_center_core && g_max_age_in_tile >= 4u)) {
                    bucket = 2u;
                } else if (g_max_blur_debt > 0u || g_max_age_in_tile >= 4u) {
                    bucket = 3u;
                } else if (g_max_age_in_tile >= 2u || g_max_light_urgency >= 60u) {
                    bucket = 4u;
                } else if (g_max_age_in_tile >= 1u) {
                    bucket = 5u;
                } else {
                    bucket = 7u;
                }
            } else {
                if (has_viewmodel || has_vm_disoccl
                    || (has_uncached && (on_leading_edge || in_center_core))
                    || g_max_light_urgency >= 180u) {
                    bucket = 0u;
                } else if (((on_leading_edge || in_center_core) && g_max_blur_debt >= 48u)
                    || (has_moving && in_center_core)) {
                    bucket = 1u;
                } else if ((has_moving && fovea_r < 0.85)
                    || (on_leading_edge && (g_dirty_pixel_count > 0u || decel_boost > 0.08 || g_max_age_in_tile >= 3u))
                    || (in_center_core && (g_dirty_pixel_count > 0u || g_max_age_in_tile >= 12u))) {
                    bucket = 2u;
                } else if (has_uncached && fovea_r < 0.82) {
                    bucket = 3u;
                } else if (has_uncached || has_moving) {
                    bucket = 4u;
                } else if (g_max_age_in_tile >= 8u) {
                    bucket = 5u;
                } else {
                    bucket = min(7u, max(6u, 7u - (p8 >> 7u)));
                }
            }
            bool is_leading = full_camera_moving ? (on_leading_edge || in_center_core) : (has_uncached || g_dirty_pixel_count > 0u);
            uint sub_mask = (g_subtile_dirty_mask != 0u) ? (g_subtile_dirty_mask & 0xFFFFu) : 0xFFFFu;
            bool hier_subtile_mode = (motion_4d_extra.w > 0.5) && (tile_w == 16u) && (tile_h == 16u);
            uint tile_px_cost = hier_subtile_mode ? max(16u, countbits(sub_mask) * 16u) : (tile_w * tile_h);
            tile_candidate_meta_uav[tile_id] = 0x80000000u | (bucket << 24u) | ((is_leading ? 1u : 0u) << 23u) | sub_mask;
            tile_indirect_args_uav.InterlockedAdd(64u + bucket * 4u, 1u, unused_val);
            tile_indirect_args_uav.InterlockedAdd(128u + bucket * 4u, tile_px_cost, unused_val);
            tile_state = 1u;
        } else if (tile_is_trailing_starved) {
            tile_candidate_meta_uav[tile_id] = 0u;
            tile_state = 3u;
            tile_indirect_args_uav.InterlockedAdd(28, 1u, unused_val);
        } else if (apply_velocity_blur || (g_uncached_count > 0u && coarse_blur_enabled)) {
            tile_candidate_meta_uav[tile_id] = 0u;
            tile_state = 2u;
            tile_indirect_args_uav.InterlockedAdd(24, 1u, unused_val);
        } else {
            tile_candidate_meta_uav[tile_id] = 0u;
            tile_state = 0u;
            tile_indirect_args_uav.InterlockedAdd(16, 1u, unused_val);
            tile_indirect_args_uav.InterlockedAdd(48, min(g_max_age_in_tile, 254u), unused_val);
        }

        if ((uarch_v2_flags.w & 1u) != 0u && tile_state != 1u) {
            tile_pub_dir_uav[group_id.xy] = uarch_v2_flags.z;
        }

        uint packed_r = (tile_state & 7u) | ((bucket & 7u) << 3u) | (p8 << 6u) | (e8 << 14u) | (g8 << 22u);
        uint packed_g = l8 | (t8 << 8u) | (age8 << 16u) | (prev_ver << 24u);
        out_tile_dir_uav[group_id.xy] = uint2(packed_r, packed_g);
    }
}

[numthreads(256, 1, 1)]
void range_queue_admit_main(uint3 dispatch_thread_id : SV_DispatchThreadID) {
    uint tile_w = tile_grid_params.x;
    uint tile_h = tile_grid_params.y;
    uint tiles_x = tile_grid_params.z;
    uint tiles_y = tile_grid_params.w;
    uint total_tiles = tiles_x * tiles_y;
    uint tile_budget = viewport_and_budget.z;
    uint morton_limit = viewport_and_budget.w;
    bool pixel_budget_mode = (uarch_v2_flags.x != 0u);
    uint pixel_budget = max(256u, uarch_v2_flags.y);
    bool hier_subtile_mode = (motion_4d_extra.w > 0.5) && (tile_w == 16u) && (tile_h == 16u);

    if (!pixel_budget_mode) {
        uint total_candidates = 0u;
        [unroll]
        for (uint b = 0u; b < 8u; ++b) {
            total_candidates += tile_indirect_args_uav.Load(64u + b * 4u);
        }
        uint admitted_total = min(total_candidates, tile_budget);
        if (dispatch_thread_id.x == 0u) {
            tile_indirect_args_uav.Store(0, admitted_total);
        }
    }

    if (dispatch_thread_id.x >= morton_limit) {
        return;
    }

    uint morton_mask = morton_limit - 1u;
    uint frame_xor = ((policy_flags.w * 2654435761u) & morton_mask) & ~3u;
    uint2 coord = range_decode_morton_2d(dispatch_thread_id.x ^ frame_xor);
    if (coord.x >= tiles_x || coord.y >= tiles_y) {
        return;
    }

    uint tile_id = coord.y * tiles_x + coord.x;
    if (tile_id >= total_tiles) {
        return;
    }

    uint meta = tile_candidate_meta_uav[tile_id];
    if ((meta & 0x80000000u) == 0u) {
        return;
    }

    uint bucket = (meta >> 24u) & 7u;
    bool is_leading = ((meta >> 23u) & 1u) != 0u;
    uint sub_mask = meta & 0xFFFFu;
    uint tile_px_cost = hier_subtile_mode ? max(16u, countbits(sub_mask) * 16u) : (tile_w * tile_h);

    uint bucket_start = 0u;
    [unroll]
    for (uint b2 = 0u; b2 < 8u; ++b2) {
        if (b2 < bucket) {
            bucket_start += tile_indirect_args_uav.Load(64u + b2 * 4u);
        }
    }

    bool admitted = false;
    uint global_slot = total_tiles;
    if (pixel_budget_mode) {
        uint bucket_px_start = 0u;
        [unroll]
        for (uint b3 = 0u; b3 < 8u; ++b3) {
            if (b3 < bucket) {
                bucket_px_start += tile_indirect_args_uav.Load(128u + b3 * 4u);
            }
        }
        if (bucket_px_start < pixel_budget) {
            uint local_px = 0u;
            tile_indirect_args_uav.InterlockedAdd(160u + bucket * 4u, tile_px_cost, local_px);
            if (bucket_px_start + local_px < pixel_budget) {
                uint local_slot = 0u;
                tile_indirect_args_uav.InterlockedAdd(96u + bucket * 4u, 1u, local_slot);
                global_slot = bucket_start + local_slot;
                if (global_slot < total_tiles) {
                    admitted = true;
                    uint prev_cnt = 0u;
                    tile_indirect_args_uav.InterlockedAdd(0, 1u, prev_cnt);
                }
            }
        }
    } else {
        if (bucket_start < tile_budget) {
            uint local_slot = 0u;
            tile_indirect_args_uav.InterlockedAdd(96u + bucket * 4u, 1u, local_slot);
            global_slot = bucket_start + local_slot;
            if (global_slot < tile_budget) {
                admitted = true;
            }
        }
    }

    uint unused_val;
    if (admitted) {
        tile_job_queue_uav[global_slot] = (coord.x & 0x7FFu) | ((coord.y & 0x7FFu) << 11u) | (bucket << 24u);
        tile_indirect_args_uav.InterlockedAdd(20, 1u, unused_val);
        if (is_leading) {
            tile_indirect_args_uav.InterlockedAdd(44, 1u, unused_val);
        }
    } else {
        uint2 dir_entry = out_tile_dir_uav[coord];
        uint new_state = (policy_flags.y != 0u && motion_4d_params.z > 0.05) ? 2u : 4u;
        dir_entry.x = (dir_entry.x & ~7u) | new_state;
        out_tile_dir_uav[coord] = dir_entry;
        if ((uarch_v2_flags.w & 1u) != 0u) {
            tile_pub_dir_uav[coord] = uarch_v2_flags.z;
        }
        tile_indirect_args_uav.InterlockedAdd(32, 1u, unused_val);
        if (new_state == 2u) {
            tile_indirect_args_uav.InterlockedAdd(24, 1u, unused_val);
        }
    }
}

[numthreads(8, 8, 1)]
void range_tile_execute_main(
    uint3 group_id : SV_GroupID,
    uint3 group_thread_id : SV_GroupThreadID) {
    uint tile_w = tile_grid_params.x;
    uint tile_h = tile_grid_params.y;
    uint tiles_x = tile_grid_params.z;
    uint viewport_width = viewport_and_budget.x;
    uint viewport_height = viewport_and_budget.y;
    float2 inv_viewport = float2(camera_up_rcp_width.w, camera_forward_rcp_height.w);
    uint load_iters = (uint)(ball_center_stress.w + 0.5);
    uint load_kind = (uint)(motion_4d_extra.z + 0.5);
    bool aniso_enabled = light1_pos_radius.y > 0.5;
    float scene_time = previous_camera_forward_time.w;
    uint shader_flags = (uint)(light1_pos_radius.w + 0.5);

    float3 cam_pos = camera_position_tan_y.xyz;
    float3 cam_r = camera_right_tan_x.xyz * camera_right_tan_x.w;
    float3 cam_u = camera_up_rcp_width.xyz * camera_position_tan_y.w;
    float3 cam_f = camera_forward_rcp_height.xyz;
    float dx_ndc = 2.0 * camera_up_rcp_width.w;
    float dy_ndc = -2.0 * camera_forward_rcp_height.w;

    uint local_linear = group_thread_id.y * 8u + group_thread_id.x;
    bool hier_subtile_mode = (motion_4d_extra.w > 0.5) && (tile_w == 16u) && (tile_h == 16u);
    bool anchor_reproj_enabled = (anchor_ctrl.x != 0u);
    uint cur_anchor_gen = anchor_ctrl.y;
    uint cur_anchor_slot = anchor_ctrl.z & 127u;
    uint anchor_pool_base = (uint)(anchor_time_params.z + 0.5);
    uint macro_tiles_x = (viewport_width + 15u) >> 4u;
    bool use_persistent = (exec_flags & 1u) != 0u;
    bool is_mid_slice = (exec_flags & 2u) != 0u;
    bool half_res_vrs = (uarch_v2_flags.w & 4u) != 0u;
    bool quad_split = use_persistent && !hier_subtile_mode && (tile_w == 16u) && (tile_h == 16u);

    uint admitted_total = tile_indirect_args_uav.Load(0);
    uint slice_start = (exec_use_slice != 0u) ? exec_tile_offset : 0u;
    uint slice_end = (exec_use_slice != 0u) ? min(admitted_total, exec_tile_limit) : admitted_total;
    if (slice_start >= slice_end) {
        return;
    }
    uint items_per_tile = quad_split ? 4u : 1u;
    uint total_work_items = (slice_end - slice_start) * items_per_tile;
    uint local_shaded = 0u;

    [loop]
    for (uint iter = 0u; iter < 4096u; ++iter) {
        uint work_idx = 0u;
        if (use_persistent) {
            if (local_linear == 0u) {
                uint prev_w = 0u;
                tile_indirect_args_uav.InterlockedAdd(196u, 1u, prev_w);
                g_work_item_idx = prev_w;
            }
            GroupMemoryBarrierWithGroupSync();
            work_idx = g_work_item_idx;
            if (work_idx >= total_work_items) {
                break;
            }
        } else {
            if (iter > 0u) {
                break;
            }
            work_idx = group_id.x;
            if (work_idx >= total_work_items) {
                break;
            }
        }

        uint job_idx = slice_start + (quad_split ? (work_idx >> 2u) : work_idx);
        uint quad_id = quad_split ? (work_idx & 3u) : 0u;
        uint packed = tile_job_queue_uav[job_idx];
        uint tile_x = packed & 0x7FFu;
        uint tile_y = (packed >> 11u) & 0x7FFu;
        uint tile_id = tile_y * tiles_x + tile_x;
        uint tile_origin_x = tile_x * tile_w;
        uint tile_origin_y = tile_y * tile_h;

        if (hier_subtile_mode) {
            if (local_linear == 0u) {
                uint sub_mask = tile_candidate_meta_uav[tile_id] & 0xFFFFu;
                if (sub_mask == 0u) sub_mask = 0xFFFFu;
                uint cnt = 0u;
                [unroll]
                for (uint sb = 0u; sb < 16u; ++sb) {
                    if ((sub_mask & (1u << sb)) != 0u) {
                        g_active_subtiles[cnt] = sb;
                        cnt += 1u;
                    }
                }
                g_active_subtile_count = cnt;
            }
            GroupMemoryBarrierWithGroupSync();
        }

        uint pool_slot_16 = (anchor_pool_base + job_idx) & 32767u;
        if (anchor_reproj_enabled && tile_w == 16u && tile_h == 16u && local_linear == 0u && (!quad_split || quad_id == 0u)) {
            anchor_page_table_uav[uint3(tile_x, tile_y, cur_anchor_slot)] = pool_slot_16 + 1u;
            anchor_pool_slot_gen_uav[pool_slot_16] = cur_anchor_gen;
        }

        uint total_exec_pixels = quad_split ? 64u : (hier_subtile_mode ? (g_active_subtile_count * 16u) : (tile_w * tile_h));

        for (uint pix_i = local_linear; pix_i < total_exec_pixels; pix_i += 64u) {
            uint lx = 0u;
            uint ly = 0u;
            if (quad_split) {
                lx = (quad_id & 1u) * 8u + group_thread_id.x;
                ly = (quad_id >> 1u) * 8u + group_thread_id.y;
            } else if (hier_subtile_mode) {
                uint sub_id = g_active_subtiles[pix_i >> 4u];
                uint sub_px = pix_i & 15u;
                lx = (sub_id & 3u) * 4u + (sub_px & 3u);
                ly = (sub_id >> 2u) * 4u + (sub_px >> 2u);
            } else {
                lx = pix_i % tile_w;
                ly = pix_i / tile_w;
            }
        uint px = tile_origin_x + lx;
        uint py = tile_origin_y + ly;
        if (px >= viewport_width || py >= viewport_height) {
            continue;
        }
        if (half_res_vrs && (((lx & 1u) != 0u) || ((ly & 1u) != 0u))) {
            continue;
        }
        local_shaded += 1u;

        bool is_dust2_exec = (world_lighting_params.z & 1u) != 0u;
        float4 exec_sky_col = is_dust2_exec ? float4(0.58, 0.68, 0.80, 1.0) : float4(0.035, 0.050, 0.068, 1.0);
        uint vis_raw = cur_vis_raw_texture.Load(int3(px, py, 0));
        if (vis_raw == 0u) {
            out_color_uav[uint2(px, py)] = exec_sky_col;
            out_vis_uav[uint2(px, py)] = 0u;
            if (half_res_vrs) {
                if (px + 1u < viewport_width) {
                    out_color_uav[uint2(px + 1u, py)] = exec_sky_col;
                    out_vis_uav[uint2(px + 1u, py)] = 0u;
                }
                if (py + 1u < viewport_height) {
                    out_color_uav[uint2(px, py + 1u)] = exec_sky_col;
                    out_vis_uav[uint2(px, py + 1u)] = 0u;
                }
                if (px + 1u < viewport_width && py + 1u < viewport_height) {
                    out_color_uav[uint2(px + 1u, py + 1u)] = exec_sky_col;
                    out_vis_uav[uint2(px + 1u, py + 1u)] = 0u;
                }
            }
            continue;
        }

        uint inst_idx = (vis_raw >> 23u) - 1u;
        bool is_viewmodel = ((vis_raw >> 22u) & 1u) != 0u;
        uint tri_id = vis_raw & 0x3FFFFFu;

        uint base_i = tri_id * 3u;
        RangeVertexGpu v0 = range_vertices[range_indices[base_i + 0u]];
        RangeVertexGpu v1 = range_vertices[range_indices[base_i + 1u]];
        RangeVertexGpu v2 = range_vertices[range_indices[base_i + 2u]];
        InstanceData inst = range_instances[inst_idx];
        uint mat_or_inst_exec = (inst_idx == 0u) ? v0.material_id : inst_idx;
        uint id_tag = (1u + (mat_or_inst_exec % 63u)) | (is_viewmodel ? 64u : 0u);

        float3 wp0 = mul(inst.model, float4(v0.position, 1.0)).xyz;
        float3 wp1 = mul(inst.model, float4(v1.position, 1.0)).xyz;
        float3 wp2 = mul(inst.model, float4(v2.position, 1.0)).xyz;

        float2 curr_uv = (float2((float)px, (float)py) + 0.5) * inv_viewport;
        float2 p_ndc = float2(curr_uv.x * 2.0 - 1.0, 1.0 - curr_uv.y * 2.0);
        float3 rd = cam_r * p_ndc.x + cam_u * p_ndc.y + cam_f;
        float3 rd_x = rd + cam_r * dx_ndc;
        float3 rd_y = rd + cam_u * dy_ndc;

        float3 e1 = wp1 - wp0;
        float3 e2 = wp2 - wp0;
        float3 s = cam_pos - wp0;
        float3 b = intersect_ray_triangle_bary(cam_pos, rd, wp0, e1, e2, s);
        float3 bx = intersect_ray_triangle_bary(cam_pos, rd_x, wp0, e1, e2, s);
        float3 by = intersect_ray_triangle_bary(cam_pos, rd_y, wp0, e1, e2, s);

        float3 world_pos = wp0 * b.x + wp1 * b.y + wp2 * b.z;
        float3 wn0 = normalize(mul(inst.model, float4(v0.normal, 0.0)).xyz);
        float3 wn1 = normalize(mul(inst.model, float4(v1.normal, 0.0)).xyz);
        float3 wn2 = normalize(mul(inst.model, float4(v2.normal, 0.0)).xyz);
        float3 wt0 = normalize(mul(inst.model, float4(v0.tangent, 0.0)).xyz);
        float3 wt1 = normalize(mul(inst.model, float4(v1.tangent, 0.0)).xyz);
        float3 wt2 = normalize(mul(inst.model, float4(v2.tangent, 0.0)).xyz);

        float3 geo_n = normalize(wn0 * b.x + wn1 * b.y + wn2 * b.z);
        float3 geo_nx = normalize(wn0 * bx.x + wn1 * bx.y + wn2 * bx.z);
        float3 geo_ny = normalize(wn0 * by.x + wn1 * by.y + wn2 * by.z);
        float3 geo_t = normalize(wt0 * b.x + wt1 * b.y + wt2 * b.z);

        float2 uv = v0.uv * b.x + v1.uv * b.y + v2.uv * b.z;
        float2 uv_x = v0.uv * bx.x + v1.uv * bx.y + v2.uv * bx.z;
        float2 uv_y = v0.uv * by.x + v1.uv * by.y + v2.uv * by.z;
        float em_w = v0.emissive_weight * b.x + v1.emissive_weight * b.y + v2.emissive_weight * b.z;

        float3 shaded = shade_range_surface_pbr(
            world_pos,
            geo_n,
            geo_t,
            uv,
            uv_x - uv,
            uv_y - uv,
            geo_nx - geo_n,
            geo_ny - geo_n,
            v0.material_id,
            inst.tint_emissive,
            em_w,
            is_viewmodel,
            aniso_enabled,
            scene_time,
            shader_flags,
            cam_pos,
            cam_f,
            light0_pos_radius,
            world_lighting_params,
            pbr_hero_albedo,
            pbr_hero_normal,
            pbr_hero_orm,
            linear_clamp_sampler);

        if (load_iters > 0u) {
            shaded = saturate(shaded + range_synthetic_stress(world_pos, geo_n, curr_uv, load_iters, load_kind));
        }

        float cur_z = cur_depth_texture.Load(int3(px, py, 0));
        float3 dm_exec = world_pos - light0_pos_radius.xyz;
        float muzzle_irrad_exec = light0_pos_radius.w / (1.0 + 0.35 * dot(dm_exec, dm_exec));
        bool pixel_muzzle_lit = (light0_pos_radius.w > 0.02) && (is_viewmodel || muzzle_irrad_exec > 0.03);
        bool store_anchor = anchor_reproj_enabled && (inst_idx == 0u) && !pixel_muzzle_lit;

        uint pre_vis = out_vis_uav[uint2(px, py)];
        uint pre_blur = ((pre_vis >> 22u) & 63u) << 2u;
        uint pre_age_raw = (pre_vis >> 15u) & 127u;
        float exec_fovea_r = length(float2(p_ndc.x * 0.85, p_ndc.y * 1.05));
        float2 lead_dir_exec = motion_4d_params.xy;
        float foe_w_exec = motion_4d_extra.x;
        bool exec_in_center = (exec_fovea_r <= 0.54);
        bool exec_on_lead = (motion_4d_params.z > 0.03) && ((foe_w_exec < 0.65 && dot(p_ndc, lead_dir_exec) > 0.22) || (foe_w_exec >= 0.65 && exec_fovea_r <= 0.60));
        bool has_prev_cache_exec = (policy_flags.x != 0u) && (previous_camera_up_cut.w < 0.5);
        // Only crossfade peripheral pixels that had valid temporally-reprojected history (pre_age_raw < 127u).
        // Never blend freshly shaded disoccluded pixels (pre_age_raw >= 127u) with the coarse unlit fallback.
        bool smooth_periph_resolve = has_prev_cache_exec && store_anchor && !exec_in_center && !exec_on_lead && (pre_blur >= 32u && pre_age_raw < 127u);

        float3 display_shaded = shaded;
        uint out_blur_debt = 0u;
        if (smooth_periph_resolve) {
            float3 prev_disp = out_color_uav[uint2(px, py)].rgb;
            display_shaded = lerp(prev_disp, shaded, 0.36);
            out_blur_debt = 48u;
        }
        uint packed_v = range_pack_vis(id_tag, 0u, out_blur_debt, cur_anchor_slot, store_anchor, pixel_muzzle_lit);
        out_color_uav[uint2(px, py)] = float4(display_shaded, 1.0);
        out_vis_uav[uint2(px, py)] = packed_v;
        if (half_res_vrs) {
            if (px + 1u < viewport_width) {
                out_color_uav[uint2(px + 1u, py)] = float4(display_shaded, 1.0);
                out_vis_uav[uint2(px + 1u, py)] = packed_v;
            }
            if (py + 1u < viewport_height) {
                out_color_uav[uint2(px, py + 1u)] = float4(display_shaded, 1.0);
                out_vis_uav[uint2(px, py + 1u)] = packed_v;
            }
            if (px + 1u < viewport_width && py + 1u < viewport_height) {
                out_color_uav[uint2(px + 1u, py + 1u)] = float4(display_shaded, 1.0);
                out_vis_uav[uint2(px + 1u, py + 1u)] = packed_v;
            }
        }
        if (store_anchor) {
            uint p_slot = (tile_w == 16u && tile_h == 16u)
                ? pool_slot_16
                : ((anchor_pool_base + (py >> 4u) * macro_tiles_x + (px >> 4u)) & 32767u);
            if (tile_w != 16u || tile_h != 16u) {
                anchor_page_table_uav[uint3(px >> 4u, py >> 4u, cur_anchor_slot)] = p_slot + 1u;
                anchor_pool_slot_gen_uav[p_slot] = cur_anchor_gen;
            }
            uint2 atlas_xy = uint2(((p_slot & 255u) << 4u) + (px & 15u), ((p_slot >> 8u) << 4u) + (py & 15u));
            anchor_pool_color_uav[atlas_xy] = float4(saturate(shaded), 1.0);
            anchor_pool_depth_uav[atlas_xy] = cur_z;
            anchor_pool_meta_uav[atlas_xy] = (id_tag & 127u) | ((cur_anchor_gen & 0x01FFFFFFu) << 7u);
        }
    }

    DeviceMemoryBarrierWithGroupSync();
    if (local_linear == 0u) {
        bool tile_finished = true;
        if (quad_split) {
            uint prev_q = 0u;
            InterlockedAdd(tile_candidate_meta_uav[tile_id], 0x00010000u, prev_q);
            tile_finished = (((prev_q >> 16u) & 3u) == 3u);
        }
        if (tile_finished) {
            uint2 dir_entry = out_tile_dir_uav[uint2(tile_x, tile_y)];
            uint next_ver = (((dir_entry.y >> 24u) & 255u) + 1u) & 255u;
            dir_entry.y = (dir_entry.y & 0x0000FFFFu) | (next_ver << 24u);
            out_tile_dir_uav[uint2(tile_x, tile_y)] = dir_entry;
            if ((uarch_v2_flags.w & 1u) != 0u) {
                tile_pub_dir_uav[uint2(tile_x, tile_y)] = uarch_v2_flags.z;
                if (is_mid_slice) {
                    uint u_pub;
                    tile_indirect_args_uav.InterlockedAdd(200u, 1u, u_pub);
                }
            }
        }
    }
    }

    uint wave_shaded = WaveActiveSum(local_shaded);
    if (WaveIsFirstLane() && wave_shaded > 0u) {
        uint unused_val;
        tile_indirect_args_uav.InterlockedAdd(40, wave_shaded, unused_val);
    }
}
