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

Texture2D<float4> prev_color_texture : register(t0);
Texture2D<float> prev_depth_texture : register(t1);
Texture2D<uint> prev_vis_texture : register(t2);
Texture2D<uint2> prev_tile_dir_texture : register(t3);
Texture2DArray<float4> pbr_albedo_array : register(t4);
Texture2DArray<float4> pbr_normal_rough_array : register(t5);
Texture2D<float4> prev_static_base_texture : register(t6);
Texture2D<float4> prev_static_nrm_texture : register(t7);
Texture2D<float4> anchor_pool_color : register(t8);
Texture2D<float> anchor_pool_depth : register(t9);
Texture2D<uint> anchor_pool_meta : register(t10);
Texture2DArray<uint> anchor_page_table : register(t11);
StructuredBuffer<AnchorPoseGpu> anchor_pose_buffer : register(t12);
StructuredBuffer<uint> anchor_pool_slot_gen : register(t13);

RWTexture2D<float4> out_color_uav : register(u0);
RWTexture2D<float> out_depth_uav : register(u1);
RWTexture2D<uint> out_vis_uav : register(u2);
RWTexture2D<uint2> out_tile_dir_uav : register(u3);
RWStructuredBuffer<uint> tile_job_queue_uav : register(u4);
RWStructuredBuffer<uint> tile_candidate_meta_uav : register(u5);
RWByteAddressBuffer tile_indirect_args_uav : register(u6);
RWTexture2D<float4> out_static_base_uav : register(u7);
RWTexture2D<float4> out_static_nrm_uav : register(u8);
RWTexture2D<float4> anchor_pool_color_uav : register(u9);
RWTexture2D<float> anchor_pool_depth_uav : register(u10);
RWTexture2D<uint> anchor_pool_meta_uav : register(u11);
RWTexture2DArray<uint> anchor_page_table_uav : register(u12);
RWTexture2D<uint> tile_pub_dir_uav : register(u13);
RWStructuredBuffer<uint> anchor_pool_slot_gen_uav : register(u14);

SamplerState linear_clamp_sampler : register(s0);
SamplerState aniso_wrap_sampler : register(s1);
SamplerState point_clamp_sampler : register(s2);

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
groupshared uint g_subtile_dirty_mask;
groupshared uint g_active_subtiles[16];
groupshared uint g_active_subtile_count;
groupshared uint g_work_item_idx;

float box_distance(float3 world_position, float3 half_size) {
    float3 offset = abs(world_position) - half_size;
    return length(max(offset, 0.0)) + min(max(offset.x, max(offset.y, offset.z)), 0.0);
}

float2 scene_distance_geometry(float3 world_position, float3 ball_center) {
    float2 nearest = float2(world_position.y, 1.0);
    float wall_distance = 4.2 - abs(world_position.x);
    if (wall_distance < nearest.x) nearest = float2(wall_distance, 2.0);
    float ceiling_distance = 3.8 - world_position.y;
    if (ceiling_distance < nearest.x) nearest = float2(ceiling_distance, 2.0);
    float end_wall_distance = 28.0 - world_position.z;
    if (end_wall_distance < nearest.x) nearest = float2(end_wall_distance, 3.0);

    float3 pillar_bounds_offset = abs(world_position - float3(0.0, 1.7, 13.4)) - float3(2.20, 1.75, 6.80);
    float pillar_bounds_distance = length(max(pillar_bounds_offset, 0.0));
    if (pillar_bounds_distance < nearest.x) {
        [unroll]
        for (int pillar_index = 0; pillar_index < 5; ++pillar_index) {
            float pillar_z = 7.2 + pillar_index * 3.1;
            float pillar_x = (pillar_index % 2 == 0) ? -1.85 : 1.85;
            float pillar_distance = box_distance(world_position - float3(pillar_x, 1.7, pillar_z), float3(0.22, 1.7, 0.22));
            if (pillar_distance < nearest.x) nearest = float2(pillar_distance, 4.0);
        }
    }

    float ball_distance = length(world_position - ball_center) - 0.72;
    if (ball_distance < nearest.x) nearest = float2(ball_distance, 5.0);

    float rail_distance = box_distance(world_position - float3(2.8, 1.25, 18.0), float3(0.03, 1.25, 4.2));
    if (rail_distance < nearest.x) nearest = float2(rail_distance, 6.0);
    return nearest;
}

float scene_distance_occluders(float3 world_position, float3 ball_center) {
    float nearest = length(world_position - ball_center) - 0.72;
    float3 pillar_bounds_offset = abs(world_position - float3(0.0, 1.7, 13.4)) - float3(2.20, 1.75, 6.80);
    float pillar_bounds_distance = length(max(pillar_bounds_offset, 0.0));
    if (pillar_bounds_distance < nearest) {
        [unroll]
        for (int pillar_index = 0; pillar_index < 5; ++pillar_index) {
            float pillar_z = 7.2 + pillar_index * 3.1;
            float pillar_x = (pillar_index % 2 == 0) ? -1.85 : 1.85;
            float pillar_distance = box_distance(world_position - float3(pillar_x, 1.7, pillar_z), float3(0.22, 1.7, 0.22));
            nearest = min(nearest, pillar_distance);
        }
    }
    float rail_distance = box_distance(world_position - float3(2.8, 1.25, 18.0), float3(0.03, 1.25, 4.2));
    return min(nearest, rail_distance);
}

float2 scene_distance_primary(float3 world_position, float3 ball_center, float3 light0_pos, bool skip_ball, bool skip_lamp) {
    float2 nearest = float2(world_position.y, 1.0);
    float wall_distance = 4.2 - abs(world_position.x);
    if (wall_distance < nearest.x) nearest = float2(wall_distance, 2.0);
    float ceiling_distance = 3.8 - world_position.y;
    if (ceiling_distance < nearest.x) nearest = float2(ceiling_distance, 2.0);
    float end_wall_distance = 28.0 - world_position.z;
    if (end_wall_distance < nearest.x) nearest = float2(end_wall_distance, 3.0);

    float3 pillar_bounds_offset = abs(world_position - float3(0.0, 1.7, 13.4)) - float3(2.20, 1.75, 6.80);
    float pillar_bounds_distance = length(max(pillar_bounds_offset, 0.0));
    if (pillar_bounds_distance < nearest.x) {
        [unroll]
        for (int pillar_index = 0; pillar_index < 5; ++pillar_index) {
            float pillar_z = 7.2 + pillar_index * 3.1;
            float pillar_x = (pillar_index % 2 == 0) ? -1.85 : 1.85;
            float pillar_distance = box_distance(world_position - float3(pillar_x, 1.7, pillar_z), float3(0.22, 1.7, 0.22));
            if (pillar_distance < nearest.x) nearest = float2(pillar_distance, 4.0);
        }
    }

    if (!skip_ball) {
        float ball_distance = length(world_position - ball_center) - 0.72;
        if (ball_distance < nearest.x) nearest = float2(ball_distance, 5.0);
    }

    float rail_distance = box_distance(world_position - float3(2.8, 1.25, 18.0), float3(0.03, 1.25, 4.2));
    if (rail_distance < nearest.x) nearest = float2(rail_distance, 6.0);

    if (!skip_lamp) {
        float lamp_distance = length(world_position - light0_pos) - 0.16;
        if (lamp_distance < nearest.x) nearest = float2(lamp_distance, 7.0);
    }
    return nearest;
}

float3 surface_normal(float3 world_position, float3 ball_center) {
    const float2 offset = float2(0.003, -0.003);
    float3 grad =
        offset.xyy * scene_distance_geometry(world_position + offset.xyy, ball_center).x +
        offset.yyx * scene_distance_geometry(world_position + offset.yyx, ball_center).x +
        offset.yxy * scene_distance_geometry(world_position + offset.yxy, ball_center).x +
        offset.xxx * scene_distance_geometry(world_position + offset.xxx, ball_center).x;
    return normalize(grad + float3(0.0, 1e-6, 0.0));
}

float3 analytic_or_sdf_normal(float3 world_position, uint mat_id, float3 ball_center) {
    if (mat_id == 1u) {
        return float3(0.0, 1.0, 0.0);
    }
    if (mat_id == 3u) {
        return float3(0.0, 0.0, -1.0);
    }
    if (mat_id == 2u) {
        if (world_position.y > 3.72) {
            return float3(0.0, -1.0, 0.0);
        }
        return float3(world_position.x > 0.0 ? -1.0 : 1.0, 0.0, 0.0);
    }
    if (mat_id == 5u) {
        return normalize(world_position - ball_center + float3(0.0, 1e-6, 0.0));
    }
    return surface_normal(world_position, ball_center);
}

float3 fallback_surface_color(float3 world_position, float material, float3 ball_center) {
    if (material < 1.5) {
        float checker = fmod(floor(world_position.x * 1.5) + floor(world_position.z * 1.5) + 200.0, 2.0);
        return lerp(float3(0.11, 0.16, 0.19), float3(0.30, 0.38, 0.41), checker);
    }
    if (material < 2.5) {
        float stripe = step(0.92, frac(world_position.z * 0.5));
        return lerp(float3(0.17, 0.22, 0.27), float3(0.60, 0.69, 0.72), stripe);
    }
    if (material < 3.5) {
        float grid = max(step(0.90, frac(world_position.x * 3.0)), step(0.90, frac(world_position.y * 3.0)));
        return lerp(float3(0.16, 0.25, 0.32), float3(0.84, 0.88, 0.80), grid);
    }
    if (material < 4.5) {
        float bands = step(0.5, frac(world_position.y * 2.0));
        return lerp(float3(0.94, 0.46, 0.11), float3(0.14, 0.18, 0.21), bands);
    }
    if (material < 5.5) {
        float3 local = world_position - ball_center;
        float checker = fmod(floor((atan2(local.z, local.x) + 3.14159) * 2.5) + floor((local.y + 1.0) * 5.0), 2.0);
        return lerp(float3(0.10, 0.62, 0.78), float3(0.96, 0.94, 0.82), checker);
    }
    if (material > 6.5) {
        return float3(2.4, 1.85, 0.95);
    }
    return float3(0.95, 0.78, 0.28);
}

void compute_surface_uv_tbn(
    float3 world_position,
    float3 geom_normal,
    uint mat_id,
    float3 ball_center,
    out float2 out_uv,
    out float out_slice,
    out float3 out_tangent,
    out float3 out_bitangent,
    out float out_uv_scale) {
    if (mat_id == 1u) {
        out_uv = world_position.xz * 0.42;
        out_slice = 0.0;
        out_tangent = float3(1.0, 0.0, 0.0);
        out_bitangent = float3(0.0, 0.0, 1.0);
        out_uv_scale = 0.42;
        return;
    }
    if (mat_id == 2u) {
        if (abs(geom_normal.y) > 0.7) {
            out_uv = float2(world_position.x * 0.35, frac(world_position.z * 0.25) * 0.68 + 0.14);
            out_tangent = float3(1.0, 0.0, 0.0);
            out_bitangent = float3(0.0, 0.0, 1.0);
        } else {
            out_uv = float2(world_position.z * 0.45, saturate(world_position.y / 3.8));
            out_tangent = float3(0.0, 0.0, 1.0);
            out_bitangent = float3(0.0, 1.0, 0.0);
        }
        out_slice = 1.0;
        out_uv_scale = 0.45;
        return;
    }
    if (mat_id == 3u) {
        out_uv = world_position.xy * 0.55;
        out_slice = 3.0;
        out_tangent = float3(1.0, 0.0, 0.0);
        out_bitangent = float3(0.0, 1.0, 0.0);
        out_uv_scale = 0.55;
        return;
    }
    if (mat_id == 4u) {
        if (abs(geom_normal.x) > 0.5) {
            out_uv = float2(world_position.z, world_position.y) * 0.85;
            out_tangent = float3(0.0, 0.0, 1.0);
            out_bitangent = float3(0.0, 1.0, 0.0);
        } else {
            out_uv = float2(world_position.x, world_position.y) * 0.85;
            out_tangent = float3(1.0, 0.0, 0.0);
            out_bitangent = float3(0.0, 1.0, 0.0);
        }
        out_slice = 2.0;
        out_uv_scale = 0.85;
        return;
    }
    if (mat_id == 5u) {
        float3 local = normalize(world_position - ball_center);
        float u = atan2(local.z, local.x) * (1.0 / 6.2831853) + 0.5;
        float v = acos(clamp(local.y, -1.0, 1.0)) * (1.0 / 3.14159265);
        out_uv = float2(u * 2.0, v * 2.0);
        out_slice = 3.0;
        out_tangent = normalize(float3(-local.z, 0.0, local.x) + float3(1e-4, 0.0, 0.0));
        out_bitangent = normalize(cross(geom_normal, out_tangent));
        out_uv_scale = 0.90;
        return;
    }
    out_uv = float2(world_position.z, world_position.y) * 0.75;
    out_slice = 2.0;
    out_tangent = float3(0.0, 0.0, 1.0);
    out_bitangent = float3(0.0, 1.0, 0.0);
    out_uv_scale = 0.75;
}

float3 aces_tonemap(float3 x) {
    float3 safe_x = (any(isnan(x)) || any(isinf(x))) ? float3(0.0, 0.0, 0.0) : clamp(x, 0.0, 64.0);
    return saturate((safe_x * (2.51 * safe_x + 0.03)) / (safe_x * (2.43 * safe_x + 0.59) + 0.14));
}

float trace_soft_shadow(float3 origin, float3 light_pos, float3 ball_center, int max_steps, float target_stop_radius, float jitter) {
    float3 to_light = light_pos - origin;
    float max_dist = length(to_light);
    float limit_dist = max_dist - target_stop_radius;
    if (limit_dist <= 0.04) return 1.0;
    float3 dir = to_light / max(max_dist, 1e-4);
    float t = 0.035 + 0.02 * jitter;
    float prev_d = 1e6;
    float shadow = 1.0;
    [loop]
    for (int i = 0; i < max_steps; ++i) {
        float d = scene_distance_geometry(origin + dir * t, ball_center).x;
        if (d < 0.0035) return 0.0;
        float y = (d * d) / max(2.0 * prev_d, 1e-4);
        float d_corr = sqrt(max(0.0, d * d - y * y));
        shadow = min(shadow, saturate(9.5 * d_corr / max(0.015, t - y)));
        prev_d = d;
        t += clamp(d, 0.015, 0.38);
        if (t >= limit_dist) break;
    }
    shadow = saturate(shadow);
    return shadow * shadow * (3.0 - 2.0 * shadow);
}

float trace_directional_soft_shadow(float3 origin, float3 dir, float3 ball_center, float jitter) {
    float t = 0.04 + 0.025 * jitter;
    float prev_d = 1e6;
    float shadow = 1.0;
    [loop]
    for (int i = 0; i < 28; ++i) {
        float d = scene_distance_occluders(origin + dir * t, ball_center);
        if (d < 0.0035) return 0.0;
        float y = (d * d) / max(2.0 * prev_d, 1e-4);
        float d_corr = sqrt(max(0.0, d * d - y * y));
        shadow = min(shadow, saturate(8.5 * d_corr / max(0.015, t - y)));
        prev_d = d;
        t += clamp(d, 0.018, 0.50);
        if (t > 12.0) break;
    }
    shadow = saturate(shadow);
    return shadow * shadow * (3.0 - 2.0 * shadow);
}

float compute_sdf_ao(float3 world_position, float3 geom_normal, float3 ball_center) {
    float occ = 0.0;
    float weight = 1.0;
    [unroll]
    for (int i = 0; i < 5; ++i) {
        float dist = 0.05 + 0.11 * (float)i * (float)i;
        float d = scene_distance_geometry(world_position + geom_normal * dist, ball_center).x;
        occ += saturate((dist - d) / dist) * weight;
        weight *= 0.62;
    }
    return saturate(1.0 - occ * 0.72);
}

float3 sample_corridor_env(float3 refl_dir, float roughness) {
    float up = refl_dir.y;
    float3 floor_col = float3(0.03, 0.045, 0.06);
    float3 wall_col = float3(0.11, 0.10, 0.11);
    float3 ceil_col = float3(0.10, 0.14, 0.20);
    float3 env = (up >= 0.0) ? lerp(wall_col, ceil_col, pow(saturate(up), 0.7)) : lerp(wall_col, floor_col, saturate(-up * 1.6));
    float strip_sharpness = lerp(24.0, 2.5, roughness * roughness);
    float skylight_strip = saturate(exp(-abs(refl_dir.x) * strip_sharpness) * smoothstep(0.18, 0.72, up));
    env += float3(0.75, 0.88, 1.05) * skylight_strip * lerp(1.15, 0.22, roughness);
    float end_glow = saturate(refl_dir.z) * (1.0 - abs(up)) * 0.12;
    env += float3(0.10, 0.26, 0.36) * end_glow;
    return env;
}

float3 evaluate_cook_torrance(
    float3 normal,
    float3 view_dir,
    float3 light_dir,
    float3 radiance,
    float3 albedo,
    float roughness,
    float metallic) {
    float ndotl = saturate(dot(normal, light_dir));
    if (ndotl <= 0.0001) return float3(0.0, 0.0, 0.0);
    float ndotv = max(dot(normal, view_dir), 0.001);
    float3 half_vec = normalize(view_dir + light_dir);
    float ndoth = saturate(dot(normal, half_vec));
    float vdoth = saturate(dot(view_dir, half_vec));

    float a = max(roughness * roughness, 0.02);
    float a2 = a * a;
    float denom = ndoth * ndoth * (a2 - 1.0) + 1.0;
    float d_ggx = a2 / max(3.14159265 * denom * denom, 1e-4);

    float k = (roughness + 1.0);
    k = (k * k) * 0.125;
    float g_v = ndotv / (ndotv * (1.0 - k) + k);
    float g_l = ndotl / (ndotl * (1.0 - k) + k);
    float g_smith = g_v * g_l;

    float3 f0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);
    float3 fresnel = f0 + (1.0 - f0) * pow(1.0 - vdoth, 5.0);

    float3 specular = min((d_ggx * g_smith * fresnel) / max(4.0 * ndotv * ndotl, 0.004), 6.0);
    float3 kd = (1.0 - fresnel) * (1.0 - metallic);
    float3 diffuse = kd * albedo * (1.0 / 3.14159265);
    return (diffuse + specular) * radiance * ndotl;
}

float2 oct_encode(float3 n) {
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 1e-6);
    float2 p = n.xy;
    if (n.z < 0.0) {
        p = (1.0 - abs(p.yx)) * float2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
    }
    return saturate(p * 0.5 + 0.5);
}

float3 oct_decode(float2 e) {
    float2 p = e * 2.0 - 1.0;
    float3 n = float3(p.x, p.y, 1.0 - abs(p.x) - abs(p.y));
    float t = saturate(-n.z);
    n.x += (n.x >= 0.0) ? -t : t;
    n.y += (n.y >= 0.0) ? -t : t;
    return normalize(n);
}

float3 evaluate_dynamic_pbr_from_surface(
    float3 world_position,
    float3 ray_origin,
    float distance_travelled,
    uint mat_id,
    float3 ball_center,
    float shadow_jitter,
    float3 geom_normal,
    float3 albedo,
    float3 normal,
    float roughness,
    float metallic,
    float ao,
    float key_shadow) {
    float3 to_cam = ray_origin - world_position;
    float3 view_dir = to_cam * rsqrt(max(dot(to_cam, to_cam), 1e-6));
    float3 key_dir = float3(-0.45966, 0.77942, -0.41969);
    float3 color = evaluate_cook_torrance(normal, view_dir, key_dir, float3(1.15, 1.24, 1.38) * key_shadow, albedo, roughness, metallic);

    float ndotv = max(dot(normal, view_dir), 0.02);
    float hemi = normal.y * 0.5 + 0.5;
    float3 f0_amb = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);
    float3 f_ibl = f0_amb + (max(float3(1.0 - roughness, 1.0 - roughness, 1.0 - roughness), f0_amb) - f0_amb) * pow(1.0 - ndotv, 5.0);
    float3 kd_ibl = (1.0 - f_ibl) * (1.0 - metallic);
    float3 ambient_env = lerp(float3(0.028, 0.038, 0.052), float3(0.095, 0.130, 0.175), hemi) * ao;
    float3 refl_dir = reflect(-view_dir, normal);
    float spec_ao = saturate(pow(ndotv + ao, exp2(-16.0 * roughness - 1.0)) - 1.0 + ao) * ao;
    float3 env_spec = sample_corridor_env(refl_dir, roughness) * f_ibl * spec_ao * (1.0 - roughness * 0.55);
    color += kd_ibl * albedo * ambient_env + env_spec;

    float3 l0_vec = light0_pos_radius.xyz - world_position;
    float l0_dist = length(l0_vec);
    float l0_rad = light0_pos_radius.w;
    if (l0_dist < l0_rad && l0_dist > 0.02) {
        float3 l0_dir = l0_vec / l0_dist;
        float l0_geom_dot = dot(geom_normal, l0_dir);
        if (l0_geom_dot > 0.005) {
            float r0_norm = saturate(l0_dist / l0_rad);
            float win0 = saturate(1.0 - r0_norm * r0_norm);
            float atten = (win0 * win0 * 32.0) / (0.38 + l0_dist * l0_dist * 0.36);
            float shadow0 = trace_soft_shadow(world_position + geom_normal * 0.04, light0_pos_radius.xyz, ball_center, 32, 0.20, shadow_jitter);
            color += evaluate_cook_torrance(
                normal,
                view_dir,
                l0_dir,
                float3(1.0, 0.65, 0.26) * atten * shadow0,
                albedo,
                roughness,
                metallic);
        }
    }

    float3 l1_vec = light1_pos_radius.xyz - world_position;
    float l1_dist = length(l1_vec);
    float l1_rad = light1_pos_radius.w;
    if (l1_dist < l1_rad && l1_dist > 0.02 && mat_id != 5u) {
        float3 l1_dir = l1_vec / l1_dist;
        float l1_geom_dot = dot(geom_normal, l1_dir);
        if (l1_geom_dot > 0.005) {
            float r1_norm = saturate(l1_dist / l1_rad);
            float win1 = saturate(1.0 - r1_norm * r1_norm);
            float atten = (win1 * win1 * 16.0) / (0.38 + l1_dist * l1_dist * 0.48);
            float shadow1 = trace_soft_shadow(world_position + geom_normal * 0.04, light1_pos_radius.xyz, ball_center, 24, 0.78, shadow_jitter);
            color += evaluate_cook_torrance(
                normal,
                view_dir,
                l1_dir,
                float3(0.18, 0.84, 1.0) * atten * shadow1,
                albedo,
                roughness,
                metallic);
        }
    }

    return lerp(color, float3(0.032, 0.050, 0.072), saturate(distance_travelled * (1.0 / 54.0)));
}

float3 evaluate_pbr_shading_and_cache(
    float3 world_position,
    float3 ray_origin,
    float distance_travelled,
    uint mat_id,
    float3 ball_center,
    float linear_view_depth,
    float shadow_jitter,
    out float4 out_static_base,
    out float4 out_static_nrm,
    out uint out_key_tag) {
    out_static_base = float4(0.0, 0.0, 0.0, 0.5);
    out_static_nrm = float4(0.0, 1.0, 0.0, 0.0);
    out_key_tag = 0u;
    if (mat_id == 7u) {
        return float3(2.8, 2.0, 0.95);
    }

    float3 geom_normal = analytic_or_sdf_normal(world_position, mat_id, ball_center);
    bool pbr_enabled = prev_light1_pos_pbr.w > 0.5;
    float3 to_cam = ray_origin - world_position;
    float3 view_dir = to_cam * rsqrt(max(dot(to_cam, to_cam), 1e-6));

    float3 albedo = fallback_surface_color(world_position, (float)mat_id, ball_center);
    float3 normal = geom_normal;
    float roughness = 0.55;
    float metallic = 0.05;

    if (pbr_enabled) {
        float2 tex_uv;
        float tex_slice;
        float3 tangent;
        float3 bitangent;
        float uv_scale;
        compute_surface_uv_tbn(world_position, geom_normal, mat_id, ball_center, tex_uv, tex_slice, tangent, bitangent, uv_scale);
        float3 ortho_t = tangent - geom_normal * dot(tangent, geom_normal);
        tangent = ortho_t * rsqrt(max(dot(ortho_t, ortho_t), 1e-6));
        bitangent = cross(geom_normal, tangent);

        float pixel_world_size = max(linear_view_depth * camera_position_tan_y.w * camera_forward_rcp_height.w * 2.0, 1e-4);
        float incidence = max(abs(dot(geom_normal, view_dir)), 0.18);
        float duv = pixel_world_size * uv_scale / incidence;
        float2 ddx_uv = float2(duv, 0.0);
        float2 ddy_uv = float2(0.0, duv);

        float4 albedo_sample = pbr_albedo_array.SampleGrad(aniso_wrap_sampler, float3(tex_uv, tex_slice), ddx_uv, ddy_uv);
        float4 nr_sample = pbr_normal_rough_array.SampleGrad(aniso_wrap_sampler, float3(tex_uv, tex_slice), ddx_uv, ddy_uv);

        albedo = pow(saturate(albedo_sample.rgb), 2.2);
        float2 n_xy = nr_sample.rg * 2.0 - 1.0;
        float n_z = sqrt(saturate(1.0 - dot(n_xy, n_xy)));
        normal = normalize(tangent * (n_xy.x * 0.85) + bitangent * (n_xy.y * 0.85) + geom_normal * n_z);
        roughness = clamp(nr_sample.b, 0.10, 0.95);
        metallic = saturate(nr_sample.a);
    }

    float3 key_dir = float3(-0.45966, 0.77942, -0.41969);
    float key_ndotl_geom = dot(geom_normal, key_dir);
    float key_shadow = (key_ndotl_geom > 0.01)
        ? trace_directional_soft_shadow(world_position + geom_normal * 0.04, key_dir, ball_center, shadow_jitter)
        : 0.0;
    float ao = compute_sdf_ao(world_position, geom_normal, ball_center);

    out_static_base = float4(pow(saturate(albedo), 1.0 / 2.2), roughness);
    out_static_nrm = float4(oct_encode(normal), metallic, ao);
    out_key_tag = 1u + min(254u, (uint)(saturate(key_shadow) * 254.0 + 0.5));

    return evaluate_dynamic_pbr_from_surface(
        world_position,
        ray_origin,
        distance_travelled,
        mat_id,
        ball_center,
        shadow_jitter,
        geom_normal,
        albedo,
        normal,
        roughness,
        metallic,
        ao,
        key_shadow);
}

float synthetic_stress_modulation(float3 world_position, float3 normal, float3 ball_center, float2 current_uv, uint load_iters, uint load_kind) {
    if (load_iters == 0u) return 0.0;
    float accumulator = 0.0;
    if (load_kind == 1u) {
        uint ray_passes = max(1u, load_iters / 24u);
        float3 origin = world_position + normal * 0.03;
        [loop]
        for (uint r = 0u; r < ray_passes; ++r) {
            float angle = (float)r * 2.3999632 + world_position.x * 0.7 + world_position.z * 0.3;
            float3 ray_dir = normalize(normal + float3(cos(angle) * 0.65, 0.45 + 0.35 * frac((float)r * 0.6180339), sin(angle) * 0.65));
            float t = 0.05;
            [loop]
            for (int step_i = 0; step_i < 12; ++step_i) {
                float d = scene_distance_geometry(origin + ray_dir * t, ball_center).x;
                t += max(d, 0.04);
                accumulator += d * 1e-4;
            }
            float2 tap_uv = frac(current_uv + float2(cos(angle), sin(angle)) * (0.04 + 0.015 * (float)(r & 7u)));
            float3 tap_col = prev_color_texture.SampleLevel(linear_clamp_sampler, tap_uv, 0).rgb;
            float tap_d = prev_depth_texture.SampleLevel(linear_clamp_sampler, tap_uv, 0);
            accumulator += (dot(tap_col, float3(0.3, 0.5, 0.2)) + tap_d * 0.01) * 1e-5;
        }
        uint tail_iters = (load_iters % 24u) * 8u;
        float3 sample_pos = world_position * 0.37 + float3(0.13, 0.29, 0.47);
        [loop]
        for (uint ti = 0u; ti < tail_iters; ++ti) {
            sample_pos = sin(sample_pos * 1.73205 + float3(0.31, 0.57, 0.83));
            accumulator += dot(sample_pos, float3(0.17, 0.23, 0.19)) * 1e-6;
        }
        return accumulator * 1e-3;
    }
    float3 sample_position = world_position * 0.37 + float3(0.13, 0.29, 0.47);
    [loop]
    for (uint index = 0u; index < load_iters; ++index) {
        sample_position = sin(sample_position * 1.73205 + float3(0.31, 0.57, 0.83));
        accumulator += dot(sample_position, float3(0.17, 0.23, 0.19));
    }
    return accumulator * 1e-6;
}

float3 sample_catmull_rom_5tap(float2 uv, float2 viewport_size, float2 inv_size) {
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

float3 sample_catmull_rom_5tap_anchor_atlas(float2 local_pos, int2 tile_base) {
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

float3 sample_guarded_bilinear_anchor_atlas(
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

float3 sample_guarded_bilinear_prev(
    float2 prev_pos,
    uint mat_id,
    float ref_z,
    float z_tol,
    int2 max_vp,
    float3 fallback_color) {
    float2 p = prev_pos - 0.5;
    int2 c0 = int2(floor(p));
    float2 f = saturate(p - float2(c0));
    float4 bw = float4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
    float3 acc = float3(0.0, 0.0, 0.0);
    float w_sum = 0.0;
    [unroll]
    for (int i = 0; i < 4; ++i) {
        int2 c = clamp(c0 + int2(i & 1, i >> 1), int2(0, 0), max_vp);
        if ((prev_vis_texture.Load(int3(c, 0)) & 15u) == mat_id) {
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

bool project_to_anchor_uv(float3 world_pos, AnchorPoseGpu pose, out float2 out_uv, out float out_view_z) {
    float3 relative = world_pos - pose.pos_rcptany.xyz;
    float view_z = dot(relative, pose.fwd_gen.xyz);
    out_view_z = view_z;
    if (view_z <= 0.01) {
        out_uv = float2(-1.0, -1.0);
        return false;
    }
    float inv_z = rcp(view_z);
    float ndc_x = dot(relative, pose.right_rcptanx.xyz) * inv_z * pose.right_rcptanx.w;
    float ndc_y = dot(relative, pose.up_time.xyz) * inv_z * pose.pos_rcptany.w;
    out_uv = float2(ndc_x * 0.5 + 0.5, 0.5 - ndc_y * 0.5);
    return out_uv.x >= 0.0 && out_uv.x <= 1.0 && out_uv.y >= 0.0 && out_uv.y <= 1.0;
}

bool project_to_previous_uv(float3 previous_world_position, out float2 out_uv, out float out_view_z) {
    float3 relative = previous_world_position - previous_camera_position_rcp_tan_y.xyz;
    float view_z = dot(relative, previous_camera_forward_time.xyz);
    out_view_z = view_z;
    if (view_z <= 0.01) {
        out_uv = float2(-1.0, -1.0);
        return false;
    }
    float inv_z = rcp(view_z);
    float ndc_x = dot(relative, previous_camera_right_rcp_tan_x.xyz) * inv_z * previous_camera_right_rcp_tan_x.w;
    float ndc_y = dot(relative, previous_camera_up_cut.xyz) * inv_z * previous_camera_position_rcp_tan_y.w;
    out_uv = float2(ndc_x * 0.5 + 0.5, 0.5 - ndc_y * 0.5);
    return out_uv.x >= 0.0 && out_uv.x <= 1.0 && out_uv.y >= 0.0 && out_uv.y <= 1.0;
}

uint pack_vis(uint material_id, uint age, uint blur_debt, uint key_shadow_tag, uint anchor_slot, bool has_anchor) {
    uint blur_q = min(31u, (blur_debt + 7u) >> 3u);
    uint age_q = (age >= 255u) ? 127u : min(age, 126u);
    return (material_id & 15u)
        | ((anchor_slot & 127u) << 4u)
        | ((has_anchor ? 1u : 0u) << 11u)
        | ((age_q & 127u) << 12u)
        | ((blur_q & 31u) << 19u)
        | ((min(key_shadow_tag, 255u) & 255u) << 24u);
}

uint compact_1_by_1(uint x) {
    x &= 0x55555555u;
    x = (x ^ (x >> 1u)) & 0x33333333u;
    x = (x ^ (x >> 2u)) & 0x0f0f0f0fu;
    x = (x ^ (x >> 4u)) & 0x00ff00ffu;
    x = (x ^ (x >> 8u)) & 0x0000ffffu;
    return x;
}

uint2 decode_morton_2d(uint code) {
    return uint2(compact_1_by_1(code), compact_1_by_1(code >> 1u));
}

[numthreads(8, 8, 1)]
void tile_feeder_score_main(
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
    bool light_inval_enabled = prev_light0_pos_inval.w > 0.5;
    bool decoupled_light_enabled = previous_ball_center_unused.w > 0.5;
    bool anchor_reproj_enabled = (anchor_ctrl.x != 0u);
    uint cur_anchor_gen = anchor_ctrl.y;

    float3 light0_delta = light0_pos_radius.xyz - prev_light0_pos_inval.xyz;
    float3 light1_delta = light1_pos_radius.xyz - prev_light1_pos_pbr.xyz;
    bool light0_moved = dot(light0_delta, light0_delta) > 1e-6;
    bool light1_moved = dot(light1_delta, light1_delta) > 1e-6;
    float3 cam_trans = camera_position_tan_y.xyz - previous_camera_position_rcp_tan_y.xyz;
    bool cam_translated = dot(cam_trans, cam_trans) > 1e-5;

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

            float2 current_uv = (float2((float)px, (float)py) + 0.5) * inv_viewport;
            float2 ndc = float2(current_uv.x * 2.0 - 1.0, 1.0 - current_uv.y * 2.0);
            float3 camera_position = camera_position_tan_y.xyz;
            float3 camera_right = camera_right_tan_x.xyz;
            float3 camera_up = camera_up_rcp_width.xyz;
            float3 camera_forward = camera_forward_rcp_height.xyz;
            float3 direction = normalize(
                camera_right * (ndc.x * camera_right_tan_x.w)
                + camera_up * (ndc.y * camera_position_tan_y.w)
                + camera_forward);
            float3 ball_center = ball_center_stress.xyz;
            bool skip_ball = length(camera_position - ball_center) < 0.88;
            bool skip_lamp = length(camera_position - light0_pos_radius.xyz) < 0.32;

            float distance_travelled = 0.08;
            float material = 0.0;
            float3 world_position = camera_position + direction * distance_travelled;
            [loop]
            for (int step_index = 0; step_index < 84; ++step_index) {
                world_position = camera_position + direction * distance_travelled;
                float2 distance_sample = scene_distance_primary(world_position, ball_center, light0_pos_radius.xyz, skip_ball, skip_lamp);
                if (distance_sample.x < 0.0) {
                    distance_travelled += max(-distance_sample.x, 0.05);
                    if (distance_travelled > 36.0) break;
                    continue;
                }
                if (distance_sample.x < 0.003) {
                    material = distance_sample.y;
                    break;
                }
                distance_travelled += distance_sample.x;
                if (distance_travelled > 36.0) break;
            }

            uint mat_id = (uint)(material + 0.5);
            float linear_view_depth = 1000.0;
            float3 cached_color = float3(0.035, 0.055, 0.07);
            uint pixel_age = 0u;
            uint pixel_blur_debt = 0u;
            uint pixel_key_tag = 0u;
            uint pixel_anchor_slot = 0u;
            bool pixel_has_anchor = false;
            bool cache_hit = false;
            bool pixel_moving = false;
            bool pixel_disoccluded = false;
            bool pixel_light_dirty = false;
            bool pixel_key_shadow_dirty = false;

            if (material > 0.0) {
                local_non_sky += 1u;
                linear_view_depth = max(dot(world_position - camera_position, camera_forward), 0.01);
                float3 previous_world_position = world_position;
                if (mat_id == 5u) {
                    float3 ball_delta = ball_center - previous_ball_center_unused.xyz;
                    if (dot(ball_delta, ball_delta) > 1e-8) {
                        pixel_moving = true;
                        previous_world_position = world_position - ball_delta;
                    }
                } else if (mat_id == 7u && light0_moved) {
                    pixel_moving = true;
                    previous_world_position = world_position - light0_delta;
                }

                if (light_inval_enabled && mat_id != 7u) {
                    float r0_sq = light0_pos_radius.w * light0_pos_radius.w;
                    if (light0_moved) {
                        float3 d0_curr = world_position - light0_pos_radius.xyz;
                        float3 d0_prev = world_position - prev_light0_pos_inval.xyz;
                        float d0_min_sq = min(dot(d0_curr, d0_curr), dot(d0_prev, d0_prev));
                        if (d0_min_sq < r0_sq) {
                            pixel_light_dirty = true;
                            float win0 = saturate(1.0 - d0_min_sq / max(r0_sq, 1e-4));
                            local_max_light_urg = max(local_max_light_urg, (uint)(win0 * win0 * 255.0));
                        }
                    }
                    if (light1_moved && mat_id != 5u) {
                        float r1_sq = light1_pos_radius.w * light1_pos_radius.w;
                        float3 d1_curr = world_position - light1_pos_radius.xyz;
                        float3 d1_prev = world_position - prev_light1_pos_pbr.xyz;
                        float d1_min_sq = min(dot(d1_curr, d1_curr), dot(d1_prev, d1_prev));
                        if (d1_min_sq < r1_sq) {
                            pixel_light_dirty = true;
                            float win1 = saturate(1.0 - d1_min_sq / max(r1_sq, 1e-4));
                            local_max_light_urg = max(local_max_light_urg, (uint)(win1 * win1 * 235.0));
                        }
                        if (d1_min_sq < 4.84) {
                            pixel_key_shadow_dirty = true;
                        }
                        float3 key_dir = float3(-0.45966, 0.77942, -0.41969);
                        float3 to_b0 = ball_center - world_position;
                        float proj0 = dot(to_b0, key_dir);
                        float3 perp0 = to_b0 - key_dir * proj0;
                        float3 to_b1 = previous_ball_center_unused.xyz - world_position;
                        float proj1 = dot(to_b1, key_dir);
                        float3 perp1 = to_b1 - key_dir * proj1;
                        if ((proj0 > 0.0 && dot(perp0, perp0) < 1.35) || (proj1 > 0.0 && dot(perp1, perp1) < 1.35)) {
                            pixel_light_dirty = true;
                            pixel_key_shadow_dirty = true;
                            local_max_light_urg = max(local_max_light_urg, 240u);
                        }
                        float3 to_l0 = light0_pos_radius.xyz - world_position;
                        float l0_d2 = dot(to_l0, to_l0);
                        if (l0_d2 < r0_sq && l0_d2 > 1e-4) {
                            float l0_inv_d = rsqrt(l0_d2);
                            float3 l0_dir = to_l0 * l0_inv_d;
                            float l0_dist = l0_d2 * l0_inv_d;
                            float p0 = dot(to_b0, l0_dir);
                            float3 q0 = to_b0 - l0_dir * p0;
                            float p1 = dot(to_b1, l0_dir);
                            float3 q1 = to_b1 - l0_dir * p1;
                            if ((p0 > 0.0 && p0 < l0_dist && dot(q0, q0) < 1.35) || (p1 > 0.0 && p1 < l0_dist && dot(q1, q1) < 1.35)) {
                                pixel_light_dirty = true;
                                local_max_light_urg = max(local_max_light_urg, 240u);
                            }
                        }
                    }
                    if (!pixel_light_dirty && cam_translated && (mat_id == 1u || mat_id == 4u)) {
                        pixel_light_dirty = true;
                        local_max_light_urg = max(local_max_light_urg, 80u);
                    }
                }

                float2 previous_uv;
                float expected_prev_z;
                bool projected_ok = project_to_previous_uv(previous_world_position, previous_uv, expected_prev_z);

                if (has_prev_cache && projected_ok) {
                    int2 prev_coord = clamp(
                        int2(previous_uv * viewport_size),
                        int2(0, 0),
                        int2((int)viewport_width - 1, (int)viewport_height - 1));
                    float prev_z = prev_depth_texture.Load(int3(prev_coord, 0));
                    uint prev_vis = prev_vis_texture.Load(int3(prev_coord, 0));
                    uint prev_mat = prev_vis & 15u;
                    uint prev_anchor_slot = (prev_vis >> 4u) & 127u;
                    bool prev_has_anchor = ((prev_vis >> 11u) & 1u) != 0u;
                    uint prev_age_raw = (prev_vis >> 12u) & 127u;
                    uint prev_age = (prev_age_raw >= 127u) ? 255u : prev_age_raw;
                    uint prev_blur = ((prev_vis >> 19u) & 31u) << 3u;
                    uint prev_key_tag = (prev_vis >> 24u) & 255u;
                    bool prev_authoritative = prev_age_raw < 127u;

                    float rel_z_err = abs(prev_z - expected_prev_z) / max(expected_prev_z, 0.25);
                    bool depth_match = rel_z_err < (pixel_moving ? 0.065 : 0.035);
                    bool mat_match = (prev_mat == mat_id);
                    if (depth_match && mat_match && prev_authoritative) {
                        float2 uv_shift_px = abs((previous_uv - current_uv) * viewport_size);
                        bool resampled = (uv_shift_px.x > 0.08) || (uv_shift_px.y > 0.08);
                        bool used_anchor_1hop = false;
                        pixel_anchor_slot = pixel_moving ? 0u : prev_anchor_slot;
                        pixel_has_anchor = pixel_moving ? false : prev_has_anchor;

                        if (anchor_reproj_enabled && !pixel_moving && prev_has_anchor && resampled) {
                            AnchorPoseGpu apose = anchor_pose_buffer[prev_anchor_slot];
                            uint a_gen = asuint(apose.fwd_gen.w);
                            bool time_mode = (anchor_ctrl.w != 0u);
                            float age_sec = anchor_time_params.x - apose.up_time.w;
                            bool gen_alive = (a_gen > 0u && a_gen < cur_anchor_gen) && (time_mode ? (age_sec >= -0.001 && age_sec <= anchor_time_params.y && (cur_anchor_gen - a_gen) < 128u) : ((cur_anchor_gen - a_gen) < 16u));
                            if (gen_alive) {
                                float2 anchor_uv;
                                float expected_az;
                                if (project_to_anchor_uv(world_position, apose, anchor_uv, expected_az)) {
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
                                            uint expected_meta = (mat_id & 15u) | ((a_gen & 0xFFFFFFFu) << 4u);
                                            if (a_meta == expected_meta) {
                                                float a_z = anchor_pool_depth.Load(int3(atlas_px, 0));
                                                float rel_az = abs(a_z - expected_az) / max(expected_az, 0.25);
                                                float mag_ratio = expected_az / max(linear_view_depth, 0.1);
                                                if (rel_az < 0.035 && mag_ratio < 1.08 && mag_ratio > 0.88) {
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
                                                            cached_color = sample_guarded_bilinear_anchor_atlas(
                                                                a_pos, a_coord >> 4, tile_base, prev_anchor_slot, a_gen, expected_meta, a_z, az_tol, max_vp, pt_col);
                                                        } else {
                                                            cached_color = sample_catmull_rom_5tap_anchor_atlas(local_f, tile_base);
                                                        }
                                                    } else {
                                                        float3 pt_col = anchor_pool_color.Load(int3(atlas_px, 0)).rgb;
                                                        cached_color = sample_guarded_bilinear_anchor_atlas(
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
                                uint4 v00 = prev_vis_texture.GatherRed(point_clamp_sampler, g00) & 15u;
                                uint4 v10 = prev_vis_texture.GatherRed(point_clamp_sampler, g10) & 15u;
                                uint4 v01 = prev_vis_texture.GatherRed(point_clamp_sampler, g01) & 15u;
                                uint4 v11 = prev_vis_texture.GatherRed(point_clamp_sampler, g11) & 15u;
                                bool mat_edge = any(v00 != mat_id) || any(v10 != mat_id) || any(v01 != mat_id) || any(v11 != mat_id);
                                float z_tol = max(prev_z * 0.05, 0.10);
                                if (!mat_edge) {
                                    float4 z00 = prev_depth_texture.GatherRed(point_clamp_sampler, g00);
                                    float4 z10 = prev_depth_texture.GatherRed(point_clamp_sampler, g10);
                                    float4 z01 = prev_depth_texture.GatherRed(point_clamp_sampler, g01);
                                    float4 z11 = prev_depth_texture.GatherRed(point_clamp_sampler, g11);
                                    mat_edge = any(abs(z00 - prev_z) > z_tol) || any(abs(z10 - prev_z) > z_tol) || any(abs(z01 - prev_z) > z_tol) || any(abs(z11 - prev_z) > z_tol);
                                }
                                if (mat_edge) {
                                    float3 pt_col = prev_color_texture.Load(int3(prev_coord, 0)).rgb;
                                    cached_color = sample_guarded_bilinear_prev(
                                        prev_pos, mat_id, prev_z, z_tol, int2(max_x, max_y), pt_col);
                                } else {
                                    cached_color = sample_catmull_rom_5tap(previous_uv, viewport_size, inv_viewport);
                                }
                            } else {
                                cached_color = prev_color_texture.Load(int3(prev_coord, 0)).rgb;
                                if (!pixel_moving && decoupled_light_enabled && !pixel_key_shadow_dirty && prev_key_tag > 0u) {
                                    out_static_base_uav[uint2(px, py)] = prev_static_base_texture.Load(int3(prev_coord, 0));
                                    out_static_nrm_uav[uint2(px, py)] = prev_static_nrm_texture.Load(int3(prev_coord, 0));
                                    pixel_key_tag = prev_key_tag;
                                }
                            }
                        }
                        pixel_age = min(prev_age + 1u, 254u);
                        uint added_debt = (resampled && !used_anchor_1hop && !pixel_moving) ? max(16u, min(96u, (uint)(length(uv_shift_px) * 12.0))) : 0u;
                        if (apply_velocity_blur) {
                            added_debt = max(added_debt, 64u);
                        }
                        pixel_blur_debt = (used_anchor_1hop || pixel_moving) ? max(prev_blur, apply_velocity_blur ? 64u : 0u) : min(prev_blur + added_debt, 255u);
                        if (pixel_blur_debt > 0u) {
                            local_softened += 1u;
                            local_max_blur = max(local_max_blur, pixel_blur_debt);
                        }
                        bool center_or_lead_soft = (in_center_core || on_leading_edge) && (pixel_blur_debt >= 40u);
                        if (pixel_moving || pixel_light_dirty || center_or_lead_soft || (!full_camera_moving && pixel_blur_debt > 0u)) {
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
                if (pixel_disoccluded) {
                    local_disoccl += 1u;
                }
                if (pixel_moving) {
                    local_moving += 1u;
                }
                if (pixel_light_dirty) {
                    local_light_dirty += 1u;
                }
                local_max_age = max(local_max_age, min(pixel_age, 254u));

                if (pixel_age == 255u) {
                    if (mat_id == 7u) {
                        cached_color = float3(1.0, 0.85, 0.45);
                    } else {
                        float3 n_fb = analytic_or_sdf_normal(world_position, mat_id, ball_center);
                        float3 base_alb = fallback_surface_color(world_position, material, ball_center);
                        if (prev_light1_pos_pbr.w > 0.5) {
                            float2 c_uv;
                            float c_slice;
                            float3 c_t;
                            float3 c_b;
                            float c_scale;
                            compute_surface_uv_tbn(world_position, n_fb, mat_id, ball_center, c_uv, c_slice, c_t, c_b, c_scale);
                            base_alb = pow(saturate(pbr_albedo_array.SampleLevel(aniso_wrap_sampler, float3(c_uv, c_slice), 2.0).rgb), 2.2);
                        }
                        float3 light_sum = base_alb * (0.08 + 0.34 * saturate(dot(n_fb, float3(-0.45966, 0.77942, -0.41969))));
                        float3 l0_vec = light0_pos_radius.xyz - world_position;
                        float l0_dist_sq = dot(l0_vec, l0_vec);
                        float r0_sq = light0_pos_radius.w * light0_pos_radius.w;
                        if (l0_dist_sq < r0_sq) {
                            float l0_dist = sqrt(max(l0_dist_sq, 1e-4));
                            float r0_n = saturate(l0_dist / light0_pos_radius.w);
                            float w0 = saturate(1.0 - r0_n * r0_n);
                            float l0_atten = (w0 * w0 * 10.0) / (0.38 + l0_dist_sq * 0.36);
                            float l0_ndotl = saturate(dot(n_fb, l0_vec / l0_dist));
                            light_sum += base_alb * float3(1.0, 0.65, 0.26) * (l0_ndotl * l0_atten);
                        }
                        if (mat_id != 5u) {
                            float3 l1_vec = light1_pos_radius.xyz - world_position;
                            float l1_dist_sq = dot(l1_vec, l1_vec);
                            float r1_sq = light1_pos_radius.w * light1_pos_radius.w;
                            if (l1_dist_sq < r1_sq) {
                                float l1_dist = sqrt(max(l1_dist_sq, 1e-4));
                                float r1_n = saturate(l1_dist / light1_pos_radius.w);
                                float w1 = saturate(1.0 - r1_n * r1_n);
                                float l1_atten = (w1 * w1 * 5.0) / (0.38 + l1_dist_sq * 0.48);
                                float l1_ndotl = saturate(dot(n_fb, l1_vec / l1_dist));
                                light_sum += base_alb * float3(0.18, 0.84, 1.0) * (l1_ndotl * l1_atten);
                            }
                        }
                        light_sum = lerp(light_sum, float3(0.032, 0.050, 0.072), saturate(distance_travelled * (1.0 / 54.0)));
                        cached_color = aces_tonemap(light_sum);
                    }
                }
            }

            out_depth_uav[uint2(px, py)] = linear_view_depth;
            out_vis_uav[uint2(px, py)] = pack_vis(mat_id, pixel_age, pixel_blur_debt, pixel_key_tag, pixel_anchor_slot, pixel_has_anchor);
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

        bool wants_full_shade = false;
        if (!has_prev_cache) {
            wants_full_shade = true;
        } else if (!full_camera_moving) {
            wants_full_shade = (g_dirty_pixel_count > 0u) || (g_softened_count > 0u);
        } else {
            bool sharp_priority_zone = !leading_edge_enabled || in_center_core || on_leading_edge || (dim_gaze > 0.62 && dim_lifetime > 0.40);
            bool disoccl_repair = (g_disoccluded_count > 0u || g_moving_count > 0u)
                && (in_center_core || on_leading_edge || expected_lifetime > 0.22);
            wants_full_shade = (!tile_is_trailing_starved && (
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
                if ((has_uncached && (in_center_core || has_moving)) || (g_max_light_urgency >= 180u && in_center_core)) {
                    bucket = 0u;
                } else if (has_uncached || (in_center_core && g_max_blur_debt > 0u) || g_max_light_urgency >= 110u) {
                    bucket = 1u;
                } else if (g_max_blur_debt >= 48u || (in_center_core && g_max_age_in_tile >= 4u)) {
                    bucket = 2u;
                } else if (g_max_blur_debt > 0u || g_max_age_in_tile >= 4u || g_max_light_urgency >= 180u) {
                    bucket = 3u;
                } else if (g_max_age_in_tile >= 2u || g_max_light_urgency >= 60u) {
                    bucket = 4u;
                } else if (g_max_age_in_tile >= 1u) {
                    bucket = 5u;
                } else {
                    bucket = 7u;
                }
            } else {
                if ((has_uncached && (on_leading_edge || in_center_core))
                    || (g_max_light_urgency >= 180u && (in_center_core || on_leading_edge))) {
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
void tile_queue_admit_main(uint3 dispatch_thread_id : SV_DispatchThreadID) {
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
    uint2 coord = decode_morton_2d(dispatch_thread_id.x ^ frame_xor);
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
void tile_execute_main(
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
    float3 ball_center = ball_center_stress.xyz;
    float3 camera_position = camera_position_tan_y.xyz;
    float3 camera_right = camera_right_tan_x.xyz;
    float3 camera_up = camera_up_rcp_width.xyz;
    float3 camera_forward = camera_forward_rcp_height.xyz;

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
                if (sub_mask == 0u) {
                    sub_mask = 0xFFFFu;
                }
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

        uint vis_word = out_vis_uav[uint2(px, py)];
        uint mat_id = vis_word & 15u;
        uint key_tag = (vis_word >> 24u) & 255u;
        if (mat_id == 0u) {
            out_color_uav[uint2(px, py)] = float4(0.035, 0.055, 0.07, 1.0);
            out_vis_uav[uint2(px, py)] = pack_vis(0u, 0u, 0u, 0u, 0u, false);
            if (half_res_vrs) {
                if (px + 1u < viewport_width) {
                    out_color_uav[uint2(px + 1u, py)] = float4(0.035, 0.055, 0.07, 1.0);
                    out_vis_uav[uint2(px + 1u, py)] = pack_vis(0u, 0u, 0u, 0u, 0u, false);
                }
                if (py + 1u < viewport_height) {
                    out_color_uav[uint2(px, py + 1u)] = float4(0.035, 0.055, 0.07, 1.0);
                    out_vis_uav[uint2(px, py + 1u)] = pack_vis(0u, 0u, 0u, 0u, 0u, false);
                }
                if (px + 1u < viewport_width && py + 1u < viewport_height) {
                    out_color_uav[uint2(px + 1u, py + 1u)] = float4(0.035, 0.055, 0.07, 1.0);
                    out_vis_uav[uint2(px + 1u, py + 1u)] = pack_vis(0u, 0u, 0u, 0u, 0u, false);
                }
            }
            continue;
        }

        float linear_view_depth = out_depth_uav[uint2(px, py)];
        float2 current_uv = (float2((float)px, (float)py) + 0.5) * inv_viewport;
        float2 ndc = float2(current_uv.x * 2.0 - 1.0, 1.0 - current_uv.y * 2.0);
        float3 world_position = camera_position
            + camera_right * (ndc.x * camera_right_tan_x.w * linear_view_depth)
            + camera_up * (ndc.y * camera_position_tan_y.w * linear_view_depth)
            + camera_forward * linear_view_depth;

        float3 to_hit = world_position - camera_position;
        float distance_travelled = length(to_hit);
        float shadow_jitter = frac(52.9829189 * frac(dot(float2((float)px, (float)py), float2(0.06711056, 0.00583715))));
        bool decoupled_enabled = previous_ball_center_unused.w > 0.5;
        float3 shaded = float3(0.0, 0.0, 0.0);
        uint out_key_tag = key_tag;
        if (decoupled_enabled && key_tag > 0u && mat_id != 7u) {
            float4 s_base = out_static_base_uav[uint2(px, py)];
            float4 s_nrm = out_static_nrm_uav[uint2(px, py)];
            float3 cached_albedo = pow(saturate(s_base.rgb), 2.2);
            float3 cached_normal = oct_decode(s_nrm.rg);
            float cached_metallic = s_nrm.b;
            float cached_ao = s_nrm.a;
            float cached_key_shadow = (float)(key_tag - 1u) * (1.0 / 254.0);
            float3 geom_n = analytic_or_sdf_normal(world_position, mat_id, ball_center);
            shaded = evaluate_dynamic_pbr_from_surface(
                world_position,
                camera_position,
                distance_travelled,
                mat_id,
                ball_center,
                shadow_jitter,
                geom_n,
                cached_albedo,
                cached_normal,
                s_base.a,
                cached_metallic,
                cached_ao,
                cached_key_shadow);
        } else {
            float4 s_base;
            float4 s_nrm;
            shaded = evaluate_pbr_shading_and_cache(
                world_position,
                camera_position,
                distance_travelled,
                mat_id,
                ball_center,
                linear_view_depth,
                shadow_jitter,
                s_base,
                s_nrm,
                out_key_tag);
            if (decoupled_enabled && out_key_tag > 0u) {
                out_static_base_uav[uint2(px, py)] = s_base;
                out_static_nrm_uav[uint2(px, py)] = s_nrm;
            }
        }
        if (load_iters > 0u) {
            float3 n_stress = (load_kind == 1u) ? surface_normal(world_position, ball_center) : float3(0.0, 1.0, 0.0);
            shaded += synthetic_stress_modulation(world_position, n_stress, ball_center, current_uv, load_iters, load_kind);
        }

        float3 tonemapped = aces_tonemap(shaded);
        uint packed_v = pack_vis(mat_id, 0u, 0u, out_key_tag, cur_anchor_slot, anchor_reproj_enabled);
        out_color_uav[uint2(px, py)] = float4(tonemapped, 1.0);
        out_vis_uav[uint2(px, py)] = packed_v;
        if (half_res_vrs) {
            if (px + 1u < viewport_width) {
                out_color_uav[uint2(px + 1u, py)] = float4(tonemapped, 1.0);
                out_vis_uav[uint2(px + 1u, py)] = packed_v;
            }
            if (py + 1u < viewport_height) {
                out_color_uav[uint2(px, py + 1u)] = float4(tonemapped, 1.0);
                out_vis_uav[uint2(px, py + 1u)] = packed_v;
            }
            if (px + 1u < viewport_width && py + 1u < viewport_height) {
                out_color_uav[uint2(px + 1u, py + 1u)] = float4(tonemapped, 1.0);
                out_vis_uav[uint2(px + 1u, py + 1u)] = packed_v;
            }
        }
        if (anchor_reproj_enabled) {
            uint p_slot = (tile_w == 16u && tile_h == 16u)
                ? pool_slot_16
                : ((anchor_pool_base + (py >> 4u) * macro_tiles_x + (px >> 4u)) & 32767u);
            if (tile_w != 16u || tile_h != 16u) {
                anchor_page_table_uav[uint3(px >> 4u, py >> 4u, cur_anchor_slot)] = p_slot + 1u;
                anchor_pool_slot_gen_uav[p_slot] = cur_anchor_gen;
            }
            uint2 atlas_xy = uint2(((p_slot & 255u) << 4u) + (px & 15u), ((p_slot >> 8u) << 4u) + (py & 15u));
            anchor_pool_color_uav[atlas_xy] = float4(saturate(tonemapped), 1.0);
            anchor_pool_depth_uav[atlas_xy] = linear_view_depth;
            anchor_pool_meta_uav[atlas_xy] = (mat_id & 15u) | ((cur_anchor_gen & 0xFFFFFFFu) << 4u);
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
