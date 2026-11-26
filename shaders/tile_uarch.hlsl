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
};

Texture2D<float4> prev_color_texture : register(t0);
Texture2D<float> prev_depth_texture : register(t1);
Texture2D<uint> prev_vis_texture : register(t2);
Texture2D<uint2> prev_tile_dir_texture : register(t3);

RWTexture2D<float4> out_color_uav : register(u0);
RWTexture2D<float> out_depth_uav : register(u1);
RWTexture2D<uint> out_vis_uav : register(u2);
RWTexture2D<uint2> out_tile_dir_uav : register(u3);
RWStructuredBuffer<uint> tile_job_queue_uav : register(u4);
RWStructuredBuffer<uint> tile_candidate_meta_uav : register(u5);
RWByteAddressBuffer tile_indirect_args_uav : register(u6);

SamplerState linear_clamp_sampler : register(s0);

groupshared uint g_dirty_pixel_count;
groupshared uint g_disoccluded_count;
groupshared uint g_moving_count;
groupshared uint g_non_sky_count;
groupshared uint g_max_age_in_tile;
groupshared uint g_uncached_count;
groupshared uint g_softened_count;
groupshared uint g_max_blur_debt;
groupshared float3 g_coarse_block_color[16];
groupshared uint g_coarse_block_mat[16];

float3 coarse_material_tint(uint mat_id) {
    if (mat_id == 1u) return float3(0.16, 0.21, 0.23);
    if (mat_id == 2u) return float3(0.19, 0.25, 0.29);
    if (mat_id == 3u) return float3(0.24, 0.31, 0.35);
    if (mat_id == 4u) return float3(0.45, 0.26, 0.12);
    if (mat_id == 5u) return float3(0.36, 0.56, 0.62);
    return float3(0.55, 0.45, 0.18);
}

float box_distance(float3 world_position, float3 half_size) {
    float3 offset = abs(world_position) - half_size;
    return length(max(offset, 0.0)) + min(max(offset.x, max(offset.y, offset.z)), 0.0);
}

float2 scene_distance(float3 world_position, float3 ball_center) {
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

float3 surface_normal(float3 world_position, float3 ball_center) {
    const float2 offset = float2(0.003, -0.003);
    return normalize(
        offset.xyy * scene_distance(world_position + offset.xyy, ball_center).x +
        offset.yyx * scene_distance(world_position + offset.yyx, ball_center).x +
        offset.yxy * scene_distance(world_position + offset.yxy, ball_center).x +
        offset.xxx * scene_distance(world_position + offset.xxx, ball_center).x);
}

float3 surface_color(float3 world_position, float material, float3 ball_center) {
    if (material < 1.5) {
        float checker = fmod(floor(world_position.x * 1.5) + floor(world_position.z * 1.5) + 200.0, 2.0);
        float floor_marking = 1.0 - smoothstep(0.015, 0.04, abs(frac(world_position.z) - 0.5));
        return lerp(float3(0.11, 0.16, 0.19), float3(0.30, 0.38, 0.41), checker) + floor_marking * 0.07;
    }
    if (material < 2.5) {
        float stripe = step(0.92, frac(world_position.z * 0.5));
        float horiz = step(0.94, frac(world_position.y * 0.8));
        return lerp(float3(0.17, 0.22, 0.27), float3(0.60, 0.69, 0.72), max(stripe, horiz * 0.6));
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
    return float3(0.95, 0.78, 0.28);
}

float3 evaluate_full_shading(float3 world_position, float3 ray_origin, float distance_travelled, float material, float3 ball_center) {
    float3 normal = surface_normal(world_position, ball_center);
    float3 albedo = surface_color(world_position, material, ball_center);
    float3 sun_dir = float3(-0.392232, 0.784465, -0.490290);
    float3 view_dir = normalize(ray_origin - world_position);
    float3 half_vec = normalize(sun_dir + view_dir);
    float diffuse = 0.32 + 0.68 * saturate(dot(normal, sun_dir));
    float spec = pow(saturate(dot(normal, half_vec)), 40.0) * 0.45;
    float3 color = albedo * diffuse + float3(0.96, 0.92, 0.85) * spec;
    return lerp(color, float3(0.10, 0.14, 0.18), saturate(distance_travelled * (1.0 / 52.0)));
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
                float d = scene_distance(origin + ray_dir * t, ball_center).x;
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

uint pack_vis(uint material_id, uint age, uint blur_debt) {
    return (material_id & 255u) | ((min(age, 255u) & 255u) << 8u) | ((min(blur_debt, 255u) & 255u) << 16u);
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
        g_non_sky_count = 0u;
        g_max_age_in_tile = 0u;
        g_uncached_count = 0u;
        g_softened_count = 0u;
        g_max_blur_debt = 0u;
    }
    if (local_linear < 16u) {
        g_coarse_block_color[local_linear] = float3(0.035, 0.055, 0.07);
        g_coarse_block_mat[local_linear] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    uint viewport_width = viewport_and_budget.x;
    uint viewport_height = viewport_and_budget.y;
    float2 viewport_size = float2((float)viewport_width, (float)viewport_height);
    float2 inv_viewport = float2(camera_up_rcp_width.w, camera_forward_rcp_height.w);
    bool has_prev_cache = (policy_flags.x != 0u) && (previous_camera_up_cut.w < 0.5);
    bool coarse_blur_enabled = (policy_flags.y != 0u);
    bool leading_edge_enabled = (policy_flags.z != 0u);

    float2 lead_dir = motion_4d_params.xy;
    float motion_speed = motion_4d_params.z;
    float decel_boost = motion_4d_params.w;
    float foe_weight = motion_4d_extra.x;
    bool full_camera_moving = motion_speed > 0.03;

    uint tile_origin_x = group_id.x * tile_w;
    uint tile_origin_y = group_id.y * tile_h;
    float2 tile_uv_center = (float2(tile_origin_x + tile_w * 0.5, tile_origin_y + tile_h * 0.5)) * inv_viewport;
    float2 tile_ndc = float2(tile_uv_center.x * 2.0 - 1.0, 1.0 - tile_uv_center.y * 2.0);

    float rot_lead_alignment = dot(tile_ndc, lead_dir);
    float foe_alignment = 1.0 - saturate(length(tile_ndc) * 0.92);
    float leading_alignment = lerp(rot_lead_alignment, foe_alignment * 2.0 - 1.0, foe_weight);
    float expected_lifetime = full_camera_moving
        ? saturate(0.5 + 0.58 * leading_alignment)
        : 1.0;

    bool tile_is_trailing_starved = leading_edge_enabled && full_camera_moving && (expected_lifetime < 0.24);
    bool apply_velocity_blur = coarse_blur_enabled && full_camera_moving && (motion_speed > 0.22) && (leading_alignment < 0.25);

    uint local_dirty = 0u;
    uint local_disoccl = 0u;
    uint local_moving = 0u;
    uint local_non_sky = 0u;
    uint local_uncached = 0u;
    uint local_softened = 0u;
    uint local_max_age = 0u;
    uint local_max_blur = 0u;

    uint coarse_cells_x = max(min(tile_w / 4u, 4u), 1u);
    uint coarse_cells_y = max(min(tile_h / 4u, 4u), 1u);

    for (uint ly = group_thread_id.y; ly < tile_h; ly += 8u) {
        for (uint lx = group_thread_id.x; lx < tile_w; lx += 8u) {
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

            float distance_travelled = 0.0;
            float material = 0.0;
            float3 world_position = camera_position;
            [loop]
            for (int step_index = 0; step_index < 84; ++step_index) {
                world_position = camera_position + direction * distance_travelled;
                float2 distance_sample = scene_distance(world_position, ball_center);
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
            bool cache_hit = false;
            bool pixel_moving = false;
            bool pixel_disoccluded = false;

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
                    uint prev_mat = prev_vis & 255u;
                    uint prev_age = (prev_vis >> 8u) & 255u;
                    uint prev_blur = (prev_vis >> 16u) & 255u;
                    bool prev_authoritative = prev_age < 255u;

                    float2 uv_shift_px = abs((previous_uv - current_uv) * viewport_size);
                    bool resampled = (uv_shift_px.x > 0.08) || (uv_shift_px.y > 0.08);
                    if (resampled) {
                        cached_color = sample_catmull_rom_5tap(previous_uv, viewport_size, inv_viewport);
                    } else {
                        cached_color = prev_color_texture.Load(int3(prev_coord, 0)).rgb;
                    }

                    float rel_z_err = abs(prev_z - expected_prev_z) / max(expected_prev_z, 0.25);
                    bool depth_match = rel_z_err < 0.035;
                    bool mat_match = (prev_mat == mat_id);
                    if (depth_match && mat_match && !pixel_moving && prev_authoritative) {
                        pixel_age = min(prev_age + 1u, 254u);
                        uint added_debt = resampled ? max(16u, min(96u, (uint)(length(uv_shift_px) * 12.0))) : 0u;
                        if (apply_velocity_blur) {
                            added_debt = max(added_debt, 64u);
                        }
                        pixel_blur_debt = min(prev_blur + added_debt, 255u);
                        if (pixel_blur_debt > 0u) {
                            local_softened += 1u;
                            local_max_blur = max(local_max_blur, pixel_blur_debt);
                        }
                        if (!full_camera_moving && pixel_blur_debt > 0u) {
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
                }
                if (pixel_disoccluded) {
                    local_disoccl += 1u;
                }
                if (pixel_moving) {
                    local_moving += 1u;
                }
                local_max_age = max(local_max_age, min(pixel_age, 254u));

                uint cell_x = min((lx * coarse_cells_x) / tile_w, 3u);
                uint cell_y = min((ly * coarse_cells_y) / tile_h, 3u);
                uint cell_idx = cell_y * 4u + cell_x;
                if ((lx % max(tile_w / coarse_cells_x, 1u)) == 0u && (ly % max(tile_h / coarse_cells_y, 1u)) == 0u) {
                    float3 n_coarse = surface_normal(world_position, ball_center);
                    float l_coarse = 0.35 + 0.65 * saturate(dot(n_coarse, float3(-0.392232, 0.784465, -0.490290)));
                    float3 c_coarse = surface_color(world_position, material, ball_center) * l_coarse;
                    c_coarse = lerp(c_coarse, float3(0.10, 0.14, 0.18), saturate(distance_travelled * (1.0 / 52.0)));
                    g_coarse_block_color[cell_idx] = max(c_coarse, 0.0);
                    g_coarse_block_mat[cell_idx] = mat_id;
                }
            }

            out_depth_uav[uint2(px, py)] = linear_view_depth;
            out_vis_uav[uint2(px, py)] = pack_vis(mat_id, pixel_age, pixel_blur_debt);
            out_color_uav[uint2(px, py)] = float4(cached_color, 1.0);
        }
    }

    uint wave_dirty = WaveActiveSum(local_dirty);
    uint wave_disoccl = WaveActiveSum(local_disoccl);
    uint wave_moving = WaveActiveSum(local_moving);
    uint wave_non_sky = WaveActiveSum(local_non_sky);
    uint wave_uncached = WaveActiveSum(local_uncached);
    uint wave_softened = WaveActiveSum(local_softened);
    uint wave_max_age = WaveActiveMax(local_max_age);
    uint wave_max_blur = WaveActiveMax(local_max_blur);
    if (WaveIsFirstLane()) {
        uint unused_prev;
        if (wave_dirty > 0u) InterlockedAdd(g_dirty_pixel_count, wave_dirty, unused_prev);
        if (wave_disoccl > 0u) InterlockedAdd(g_disoccluded_count, wave_disoccl, unused_prev);
        if (wave_moving > 0u) InterlockedAdd(g_moving_count, wave_moving, unused_prev);
        if (wave_non_sky > 0u) InterlockedAdd(g_non_sky_count, wave_non_sky, unused_prev);
        if (wave_uncached > 0u) InterlockedAdd(g_uncached_count, wave_uncached, unused_prev);
        if (wave_softened > 0u) InterlockedAdd(g_softened_count, wave_softened, unused_prev);
        if (wave_max_age > 0u) InterlockedMax(g_max_age_in_tile, wave_max_age, unused_prev);
        if (wave_max_blur > 0u) InterlockedMax(g_max_blur_debt, wave_max_blur, unused_prev);
    }
    GroupMemoryBarrierWithGroupSync();

    if (coarse_blur_enabled && g_uncached_count > 0u) {
        for (uint ly2 = group_thread_id.y; ly2 < tile_h; ly2 += 8u) {
            for (uint lx2 = group_thread_id.x; lx2 < tile_w; lx2 += 8u) {
                uint px2 = tile_origin_x + lx2;
                uint py2 = tile_origin_y + ly2;
                if (px2 >= viewport_width || py2 >= viewport_height) {
                    continue;
                }
                uint vis_w = out_vis_uav[uint2(px2, py2)];
                uint m_id = vis_w & 255u;
                uint p_age = (vis_w >> 8u) & 255u;
                if (m_id > 0u && p_age == 255u) {
                    uint cell_x = min((lx2 * coarse_cells_x) / tile_w, 3u);
                    uint cell_y = min((ly2 * coarse_cells_y) / tile_h, 3u);
                    uint cell_idx = cell_y * 4u + cell_x;
                    float3 coarse_seed = (g_coarse_block_mat[cell_idx] == m_id)
                        ? g_coarse_block_color[cell_idx]
                        : coarse_material_tint(m_id);
                    out_color_uav[uint2(px2, py2)] = float4(coarse_seed, 1.0);
                }
            }
        }
    }

    if (local_linear == 0u) {
        float tile_area = max((float)(tile_w * tile_h), 1.0);
        float disoccl_frac = (float)g_disoccluded_count / tile_area;
        float moving_frac = (float)g_moving_count / tile_area;
        float dirty_frac = (float)g_dirty_pixel_count / tile_area;
        float blur_debt_norm = (float)g_max_blur_debt * (1.0 / 255.0);

        float dim_error = saturate(disoccl_frac * 2.2 + moving_frac * 2.0 + dirty_frac * 1.2 + blur_debt_norm * 0.85);

        float2 shifted_gaze = lead_dir * (0.62 * motion_speed * (1.0 - foe_weight));
        float gaze_dist_sq = dot(tile_ndc - shifted_gaze, tile_ndc - shifted_gaze);
        float leading_strip_boost = full_camera_moving ? saturate(leading_alignment * 1.35) : 0.0;
        float dim_gaze = full_camera_moving
            ? saturate(exp(-1.55 * gaze_dist_sq) * 0.70 + leading_strip_boost * 0.65)
            : saturate(exp(-0.85 * dot(tile_ndc, tile_ndc)) * 0.70 + 0.30);

        float dim_lifetime = expected_lifetime;

        float age_norm = saturate((float)g_max_age_in_tile / 48.0);
        float dim_temporal = full_camera_moving
            ? saturate(0.30 + decel_boost * 0.55 + (g_uncached_count > 0u ? 0.45 : age_norm * 0.35))
            : saturate((g_dirty_pixel_count > 0u || g_softened_count > 0u) ? (0.45 + 0.55 * blur_debt_norm) : age_norm * 0.25);

        float combined_priority = 0.0;
        if (full_camera_moving) {
            if (leading_edge_enabled) {
                float base_e = max(dim_error, (leading_alignment > 0.32 ? 0.38 : 0.08));
                combined_priority = saturate(base_e * (0.20 + 1.45 * dim_gaze) * pow(dim_lifetime, 1.65) * (0.45 + 0.75 * dim_temporal));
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
            bool on_leading_zone = !leading_edge_enabled || (leading_alignment > 0.18) || (dim_gaze > 0.68 && dim_lifetime > 0.45);
            wants_full_shade = !tile_is_trailing_starved && ((g_dirty_pixel_count > 0u && on_leading_zone) || (leading_edge_enabled && leading_alignment > 0.42 && (g_uncached_count > 0u || decel_boost > 0.08 || g_max_blur_debt > 32u)));
        }

        uint tile_state = 0u;
        uint bucket = 7u;

        if (wants_full_shade) {
            bucket = min(7u, 7u - (p8 >> 5u));
            if (g_moving_count > 0u && !full_camera_moving) {
                bucket = 0u;
            } else if (full_camera_moving && leading_alignment > 0.55 && g_uncached_count > 0u) {
                bucket = 0u;
            }
            bool is_leading = full_camera_moving ? (leading_alignment > 0.25) : (g_dirty_pixel_count > 0u);
            tile_candidate_meta_uav[tile_id] = 0x80000000u | (bucket << 24u) | (p8 << 16u) | (is_leading ? 1u : 0u);
            tile_indirect_args_uav.InterlockedAdd(64u + bucket * 4u, 1u, unused_val);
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

        uint packed_r = (tile_state & 7u) | ((bucket & 7u) << 3u) | (p8 << 6u) | (e8 << 14u) | (g8 << 22u);
        uint packed_g = l8 | (t8 << 8u) | (age8 << 16u) | (prev_ver << 24u);
        out_tile_dir_uav[group_id.xy] = uint2(packed_r, packed_g);
    }
}

[numthreads(256, 1, 1)]
void tile_queue_admit_main(uint3 dispatch_thread_id : SV_DispatchThreadID) {
    uint tiles_x = tile_grid_params.z;
    uint tiles_y = tile_grid_params.w;
    uint total_tiles = tiles_x * tiles_y;
    uint tile_budget = viewport_and_budget.z;
    uint morton_limit = viewport_and_budget.w;

    uint total_candidates = 0u;
    [unroll]
    for (uint b = 0u; b < 8u; ++b) {
        total_candidates += tile_indirect_args_uav.Load(64u + b * 4u);
    }

    uint admitted_total = min(total_candidates, tile_budget);
    if (dispatch_thread_id.x == 0u) {
        tile_indirect_args_uav.Store(0, admitted_total);
    }

    if (dispatch_thread_id.x >= morton_limit) {
        return;
    }

    uint2 coord = decode_morton_2d(dispatch_thread_id.x);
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
    bool is_leading = (meta & 1u) != 0u;

    uint bucket_start = 0u;
    [unroll]
    for (uint b2 = 0u; b2 < 8u; ++b2) {
        if (b2 < bucket) {
            bucket_start += tile_indirect_args_uav.Load(64u + b2 * 4u);
        }
    }

    uint global_slot = tile_budget;
    if (bucket_start < tile_budget) {
        uint local_slot = 0u;
        tile_indirect_args_uav.InterlockedAdd(96u + bucket * 4u, 1u, local_slot);
        global_slot = bucket_start + local_slot;
    }

    uint unused_val;
    if (global_slot < tile_budget) {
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
    uint packed = tile_job_queue_uav[group_id.x];
    uint tile_x = packed & 0x7FFu;
    uint tile_y = (packed >> 11u) & 0x7FFu;

    uint tile_w = tile_grid_params.x;
    uint tile_h = tile_grid_params.y;
    uint viewport_width = viewport_and_budget.x;
    uint viewport_height = viewport_and_budget.y;
    float2 inv_viewport = float2(camera_up_rcp_width.w, camera_forward_rcp_height.w);

    uint tile_origin_x = tile_x * tile_w;
    uint tile_origin_y = tile_y * tile_h;
    uint load_iters = (uint)(ball_center_stress.w + 0.5);
    uint load_kind = (uint)(motion_4d_extra.z + 0.5);
    float3 ball_center = ball_center_stress.xyz;
    float3 camera_position = camera_position_tan_y.xyz;
    float3 camera_right = camera_right_tan_x.xyz;
    float3 camera_up = camera_up_rcp_width.xyz;
    float3 camera_forward = camera_forward_rcp_height.xyz;

    uint local_shaded = 0u;

    for (uint ly = group_thread_id.y; ly < tile_h; ly += 8u) {
        for (uint lx = group_thread_id.x; lx < tile_w; lx += 8u) {
            uint px = tile_origin_x + lx;
            uint py = tile_origin_y + ly;
            if (px >= viewport_width || py >= viewport_height) {
                continue;
            }
            local_shaded += 1u;

            uint vis_word = out_vis_uav[uint2(px, py)];
            uint mat_id = vis_word & 255u;
            if (mat_id == 0u) {
                out_color_uav[uint2(px, py)] = float4(0.035, 0.055, 0.07, 1.0);
                out_vis_uav[uint2(px, py)] = pack_vis(0u, 0u, 0u);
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
            float3 shaded = evaluate_full_shading(world_position, camera_position, distance_travelled, (float)mat_id, ball_center);
            if (load_iters > 0u) {
                float3 n_stress = (load_kind == 1u) ? surface_normal(world_position, ball_center) : float3(0.0, 1.0, 0.0);
                shaded += synthetic_stress_modulation(world_position, n_stress, ball_center, current_uv, load_iters, load_kind);
            }

            out_color_uav[uint2(px, py)] = float4(max(shaded, 0.0), 1.0);
            out_vis_uav[uint2(px, py)] = pack_vis(mat_id, 0u, 0u);
        }
    }

    uint wave_shaded = WaveActiveSum(local_shaded);
    if (WaveIsFirstLane() && wave_shaded > 0u) {
        uint unused_val;
        tile_indirect_args_uav.InterlockedAdd(40, wave_shaded, unused_val);
    }

    if (group_thread_id.x == 0u && group_thread_id.y == 0u) {
        uint2 dir_entry = out_tile_dir_uav[uint2(tile_x, tile_y)];
        uint next_ver = (((dir_entry.y >> 24u) & 255u) + 1u) & 255u;
        dir_entry.y = (dir_entry.y & 0x0000FFFFu) | (next_ver << 24u);
        out_tile_dir_uav[uint2(tile_x, tile_y)] = dir_entry;
    }
}
