cbuffer PresentConstants : register(b0) {
    float4 viewport_and_flags;
    float4 motion_arrow_params;
    uint4 tile_grid_params;
    float4 visual_flags;
    float4 cur_cam_pos_tany;
    float4 cur_cam_right_tanx;
    float4 cur_cam_up_warp;
    float4 cur_cam_fwd_unused;
    float4 pub_cam_pos_rcptany;
    float4 pub_cam_right_rcptanx;
    float4 pub_cam_up_unused;
    float4 pub_cam_fwd_unused;
};

cbuffer HudConstants : register(b1) {
    float4 hud_panel_rect;
    float4 hud_graph_rect;
    float4 hud_graph_scale;
    uint4 hud_text_meta;
    uint4 hud_text_packed[16];
    float4 hud_graph_samples[128];
};

struct AnchorPoseGpu {
    float4 pos_rcptany;
    float4 right_rcptanx;
    float4 up_time;
    float4 fwd_gen;
    float4 meta_extra;
};

Texture2D<float4> scene_color_slots[3] : register(t0);
Texture2D<uint2> tile_dir_slots[3] : register(t3);
Texture2D<float> scene_depth_slots[3] : register(t6);
Texture2D<uint> tile_pub_dir_texture : register(t9);
StructuredBuffer<AnchorPoseGpu> anchor_poses : register(t10);
SamplerState linear_clamp_sampler : register(s0);

float4 sample_color_slot(uint slot, float2 uv) {
    if (slot == 1u) return scene_color_slots[1].SampleLevel(linear_clamp_sampler, uv, 0);
    if (slot == 2u) return scene_color_slots[2].SampleLevel(linear_clamp_sampler, uv, 0);
    return scene_color_slots[0].SampleLevel(linear_clamp_sampler, uv, 0);
}

float sample_depth_slot(uint slot, float2 uv, float2 viewport_size) {
    int2 max_px = max(int2(viewport_size) - int2(1, 1), int2(0, 0));
    int2 px = clamp(int2(uv * viewport_size), int2(0, 0), max_px);
    if (slot == 1u) return scene_depth_slots[1].Load(int3(px, 0));
    if (slot == 2u) return scene_depth_slots[2].Load(int3(px, 0));
    return scene_depth_slots[0].Load(int3(px, 0));
}

uint2 load_dir_slot(uint slot, uint2 tile_coord) {
    if (slot == 1u) return tile_dir_slots[1].Load(int3(tile_coord, 0));
    if (slot == 2u) return tile_dir_slots[2].Load(int3(tile_coord, 0));
    return tile_dir_slots[0].Load(int3(tile_coord, 0));
}

struct VertexOutput {
    float4 position : SV_Position;
};

VertexOutput vertex_main(uint vertex_id : SV_VertexID) {
    VertexOutput output;
    float2 corner = float2((vertex_id << 1) & 2, vertex_id & 2);
    output.position = float4(corner * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return output;
}

uint pack_rows_0_to_3(uint r0, uint r1, uint r2, uint r3) {
    return (r0 & 31u) | ((r1 & 31u) << 5u) | ((r2 & 31u) << 10u) | ((r3 & 31u) << 15u);
}

uint pack_rows_4_to_6(uint r4, uint r5, uint r6) {
    return (r4 & 31u) | ((r5 & 31u) << 5u) | ((r6 & 31u) << 10u);
}

uint2 glyph_bitmap_5x7(uint ascii_code) {
    if (ascii_code == 48u) return uint2(pack_rows_0_to_3(14, 17, 19, 21), pack_rows_4_to_6(25, 17, 14));
    if (ascii_code == 49u) return uint2(pack_rows_0_to_3(4, 12, 4, 4), pack_rows_4_to_6(4, 4, 14));
    if (ascii_code == 50u) return uint2(pack_rows_0_to_3(14, 17, 1, 2), pack_rows_4_to_6(4, 8, 31));
    if (ascii_code == 51u) return uint2(pack_rows_0_to_3(30, 1, 1, 14), pack_rows_4_to_6(1, 1, 30));
    if (ascii_code == 52u) return uint2(pack_rows_0_to_3(2, 6, 10, 18), pack_rows_4_to_6(31, 2, 2));
    if (ascii_code == 53u) return uint2(pack_rows_0_to_3(31, 16, 30, 1), pack_rows_4_to_6(1, 17, 14));
    if (ascii_code == 54u) return uint2(pack_rows_0_to_3(14, 16, 30, 17), pack_rows_4_to_6(17, 17, 14));
    if (ascii_code == 55u) return uint2(pack_rows_0_to_3(31, 1, 2, 4), pack_rows_4_to_6(8, 8, 8));
    if (ascii_code == 56u) return uint2(pack_rows_0_to_3(14, 17, 17, 14), pack_rows_4_to_6(17, 17, 14));
    if (ascii_code == 57u) return uint2(pack_rows_0_to_3(14, 17, 17, 15), pack_rows_4_to_6(1, 2, 12));

    if (ascii_code == 65u) return uint2(pack_rows_0_to_3(14, 17, 17, 31), pack_rows_4_to_6(17, 17, 17));
    if (ascii_code == 66u) return uint2(pack_rows_0_to_3(30, 17, 17, 30), pack_rows_4_to_6(17, 17, 30));
    if (ascii_code == 67u) return uint2(pack_rows_0_to_3(14, 17, 16, 16), pack_rows_4_to_6(16, 17, 14));
    if (ascii_code == 68u) return uint2(pack_rows_0_to_3(30, 17, 17, 17), pack_rows_4_to_6(17, 17, 30));
    if (ascii_code == 69u) return uint2(pack_rows_0_to_3(31, 16, 16, 30), pack_rows_4_to_6(16, 16, 31));
    if (ascii_code == 70u) return uint2(pack_rows_0_to_3(31, 16, 16, 30), pack_rows_4_to_6(16, 16, 16));
    if (ascii_code == 71u) return uint2(pack_rows_0_to_3(14, 17, 16, 23), pack_rows_4_to_6(17, 17, 14));
    if (ascii_code == 72u) return uint2(pack_rows_0_to_3(17, 17, 17, 31), pack_rows_4_to_6(17, 17, 17));
    if (ascii_code == 73u) return uint2(pack_rows_0_to_3(14, 4, 4, 4), pack_rows_4_to_6(4, 4, 14));
    if (ascii_code == 74u) return uint2(pack_rows_0_to_3(7, 2, 2, 2), pack_rows_4_to_6(18, 18, 12));
    if (ascii_code == 75u) return uint2(pack_rows_0_to_3(17, 18, 20, 24), pack_rows_4_to_6(20, 18, 17));
    if (ascii_code == 76u) return uint2(pack_rows_0_to_3(16, 16, 16, 16), pack_rows_4_to_6(16, 16, 31));
    if (ascii_code == 77u) return uint2(pack_rows_0_to_3(17, 27, 21, 21), pack_rows_4_to_6(17, 17, 17));
    if (ascii_code == 78u) return uint2(pack_rows_0_to_3(17, 25, 21, 19), pack_rows_4_to_6(17, 17, 17));
    if (ascii_code == 79u) return uint2(pack_rows_0_to_3(14, 17, 17, 17), pack_rows_4_to_6(17, 17, 14));
    if (ascii_code == 80u) return uint2(pack_rows_0_to_3(30, 17, 17, 30), pack_rows_4_to_6(16, 16, 16));
    if (ascii_code == 81u) return uint2(pack_rows_0_to_3(14, 17, 17, 17), pack_rows_4_to_6(21, 18, 13));
    if (ascii_code == 82u) return uint2(pack_rows_0_to_3(30, 17, 17, 30), pack_rows_4_to_6(20, 18, 17));
    if (ascii_code == 83u) return uint2(pack_rows_0_to_3(15, 16, 16, 14), pack_rows_4_to_6(1, 1, 30));
    if (ascii_code == 84u) return uint2(pack_rows_0_to_3(31, 4, 4, 4), pack_rows_4_to_6(4, 4, 4));
    if (ascii_code == 85u) return uint2(pack_rows_0_to_3(17, 17, 17, 17), pack_rows_4_to_6(17, 17, 14));
    if (ascii_code == 86u) return uint2(pack_rows_0_to_3(17, 17, 17, 17), pack_rows_4_to_6(17, 10, 4));
    if (ascii_code == 87u) return uint2(pack_rows_0_to_3(17, 17, 17, 21), pack_rows_4_to_6(21, 27, 17));
    if (ascii_code == 88u) return uint2(pack_rows_0_to_3(17, 17, 10, 4), pack_rows_4_to_6(10, 17, 17));
    if (ascii_code == 89u) return uint2(pack_rows_0_to_3(17, 17, 10, 4), pack_rows_4_to_6(4, 4, 4));
    if (ascii_code == 90u) return uint2(pack_rows_0_to_3(31, 1, 2, 4), pack_rows_4_to_6(8, 16, 31));

    if (ascii_code == 46u) return uint2(pack_rows_0_to_3(0, 0, 0, 0), pack_rows_4_to_6(0, 12, 12));
    if (ascii_code == 58u) return uint2(pack_rows_0_to_3(0, 12, 12, 0), pack_rows_4_to_6(12, 12, 0));
    if (ascii_code == 47u) return uint2(pack_rows_0_to_3(1, 1, 2, 4), pack_rows_4_to_6(8, 16, 16));
    if (ascii_code == 37u) return uint2(pack_rows_0_to_3(25, 25, 2, 4), pack_rows_4_to_6(8, 19, 19));
    if (ascii_code == 45u) return uint2(pack_rows_0_to_3(0, 0, 0, 31), pack_rows_4_to_6(0, 0, 0));
    if (ascii_code == 43u) return uint2(pack_rows_0_to_3(0, 4, 4, 31), pack_rows_4_to_6(4, 4, 0));
    if (ascii_code == 91u) return uint2(pack_rows_0_to_3(14, 8, 8, 8), pack_rows_4_to_6(8, 8, 14));
    if (ascii_code == 93u) return uint2(pack_rows_0_to_3(14, 2, 2, 2), pack_rows_4_to_6(2, 2, 14));
    if (ascii_code == 95u) return uint2(pack_rows_0_to_3(0, 0, 0, 0), pack_rows_4_to_6(0, 0, 31));
    return uint2(0u, 0u);
}

bool sample_glyph_pixel(uint ascii_code, uint local_x, uint local_y) {
    if (ascii_code <= 32u || local_x >= 5u || local_y >= 7u) return false;
    uint2 bits = glyph_bitmap_5x7(ascii_code);
    uint row_bits = (local_y < 4u)
        ? ((bits.x >> (local_y * 5u)) & 31u)
        : ((bits.y >> ((local_y - 4u) * 5u)) & 31u);
    uint column_mask = 1u << (4u - local_x);
    return (row_bits & column_mask) != 0u;
}

uint read_hud_char(uint line_index, uint col_index) {
    uint char_index = line_index * 64u + col_index;
    uint word_index = char_index >> 2u;
    uint vec_index = word_index >> 2u;
    uint comp_index = word_index & 3u;
    uint byte_shift = (char_index & 3u) * 8u;
    uint4 vector_word = hud_text_packed[vec_index];
    uint word = (comp_index == 0u) ? vector_word.x : (comp_index == 1u) ? vector_word.y : (comp_index == 2u) ? vector_word.z : vector_word.w;
    return (word >> byte_shift) & 255u;
}

float3 heatmap_4d(float value) {
    float v = saturate(value);
    if (v < 0.33) {
        return lerp(float3(0.05, 0.11, 0.28), float3(0.08, 0.76, 0.90), v * 3.0);
    }
    if (v < 0.66) {
        return lerp(float3(0.08, 0.76, 0.90), float3(0.98, 0.86, 0.16), (v - 0.33) * 3.0);
    }
    return lerp(float3(0.98, 0.86, 0.16), float3(1.0, 0.18, 0.12), (v - 0.66) * 3.0);
}

float3 composite_hud_layer(float2 pixel_pos, float3 base_color) {
    float2 panel_min = hud_panel_rect.xy;
    float2 panel_size = hud_panel_rect.zw;
    float2 panel_max = panel_min + panel_size;
    if (panel_size.x <= 1.0 || panel_size.y <= 1.0) return base_color;
    if (pixel_pos.x < panel_min.x || pixel_pos.x >= panel_max.x || pixel_pos.y < panel_min.y || pixel_pos.y >= panel_max.y) {
        return base_color;
    }

    float3 result = lerp(base_color, float3(0.04, 0.07, 0.10), 0.84);
    bool on_panel_border = pixel_pos.x < panel_min.x + 1.5 || pixel_pos.x >= panel_max.x - 1.5
        || pixel_pos.y < panel_min.y + 1.5 || pixel_pos.y >= panel_max.y - 1.5;
    if (on_panel_border) {
        result = lerp(result, float3(0.28, 0.56, 0.68), 0.80);
    }

    uint line_count = hud_text_meta.x;
    uint chars_per_line = hud_text_meta.y;
    uint char_scale = max(hud_text_meta.z, 1u);
    float2 text_origin = panel_min + float2(10.0, 8.0);
    float char_advance_x = 6.0 * (float)char_scale;
    float line_advance_y = 9.0 * (float)char_scale;
    float2 text_local = pixel_pos - text_origin;
    if (text_local.x >= 0.0 && text_local.y >= 0.0) {
        uint line_index = (uint)(text_local.y / line_advance_y);
        uint col_index = (uint)(text_local.x / char_advance_x);
        if (line_index < line_count && col_index < chars_per_line) {
            uint glyph_x = (uint)((text_local.x - (float)col_index * char_advance_x) / (float)char_scale);
            uint glyph_y = (uint)((text_local.y - (float)line_index * line_advance_y) / (float)char_scale);
            uint ascii_code = read_hud_char(line_index, col_index);
            if (sample_glyph_pixel(ascii_code, glyph_x, glyph_y)) {
                return (line_index == 0u) ? float3(0.96, 0.99, 1.0)
                    : (line_index == 1u) ? float3(0.42, 0.94, 0.98)
                    : (line_index == 2u) ? float3(0.98, 0.84, 0.36)
                    : float3(0.70, 0.80, 0.86);
            }
        }
    }

    float2 graph_min = hud_graph_rect.xy;
    float2 graph_size = hud_graph_rect.zw;
    float2 graph_max = graph_min + graph_size;
    if (pixel_pos.x >= graph_min.x && pixel_pos.x < graph_max.x && pixel_pos.y >= graph_min.y && pixel_pos.y < graph_max.y) {
        result = lerp(base_color, float3(0.03, 0.05, 0.07), 0.92);
        float max_ms = max(hud_graph_scale.x, 1.0);
        float target_ms = hud_graph_scale.y;
        float norm_x = saturate((pixel_pos.x - graph_min.x) / graph_size.x);
        float pixel_ms = saturate((graph_max.y - pixel_pos.y) / graph_size.y) * max_ms;

        float ref_target_y = graph_max.y - saturate(target_ms / max_ms) * graph_size.y;
        if (abs(pixel_pos.y - ref_target_y) < 0.75) {
            result = lerp(result, float3(0.24, 0.70, 0.45), 0.75);
        }

        uint sample_slot = min((uint)(norm_x * 128.0), 127u);
        uint write_head = (uint)(hud_graph_scale.w + 0.5);
        uint history_index = (write_head + sample_slot) & 127u;
        float4 sample_data = hud_graph_samples[history_index];
        float present_ms = sample_data.x;
        float gpu_ms = sample_data.y;
        float shaded_pct = sample_data.z;

        float3 bar_color = lerp(float3(0.16, 0.88, 0.96), float3(1.0, 0.64, 0.14), saturate(shaded_pct * 3.0));
        if (present_ms > 0.0) {
            float sample_y = graph_max.y - saturate(present_ms / max_ms) * graph_size.y;
            if (pixel_pos.y >= sample_y) {
                result = lerp(result, bar_color, 0.30);
            }
            if (abs(pixel_pos.y - sample_y) < 1.35) {
                result = bar_color;
            }
        }
        if (gpu_ms > 0.0 && pixel_ms <= gpu_ms) {
            result = lerp(result, float3(0.98, 0.94, 0.44), 0.78);
        }
        bool on_graph_border = pixel_pos.x < graph_min.x + 1.0 || pixel_pos.x >= graph_max.x - 1.0
            || pixel_pos.y < graph_min.y + 1.0 || pixel_pos.y >= graph_max.y - 1.0;
        if (on_graph_border) {
            result = float3(0.24, 0.38, 0.48);
        }
    }

    return result;
}

float4 pixel_main(VertexOutput input) : SV_Target {
    float2 viewport_size = viewport_and_flags.xy;
    int view_mode = (int)(viewport_and_flags.z + 0.5);
    bool overlay_enabled = viewport_and_flags.w > 0.5;
    float2 pixel_pos = input.position.xy;
    float2 uv = pixel_pos / max(viewport_size, float2(1.0, 1.0));

    uint tile_w = max(tile_grid_params.x, 4u);
    uint tile_h = max(tile_grid_params.y, 4u);
    uint tiles_x = max(tile_grid_params.z, 1u);
    uint tiles_y = max(tile_grid_params.w, 1u);

    uint2 tile_coord = min(uint2((uint)pixel_pos.x / tile_w, (uint)pixel_pos.y / tile_h), uint2(tiles_x - 1u, tiles_y - 1u));
    bool per_tile_pub_active = visual_flags.z > 0.5;
    uint active_slot = min((uint)(visual_flags.w + 0.5), 2u);
    float4 warp_pos_rcptany = pub_cam_pos_rcptany;
    float4 warp_right_rcptanx = pub_cam_right_rcptanx;
    float3 warp_up = pub_cam_up_unused.xyz;
    float3 warp_fwd = pub_cam_fwd_unused.xyz;
    bool tile_needs_warp = cur_cam_up_warp.w > 0.5;

    if (per_tile_pub_active) {
        uint pub_word = tile_pub_dir_texture.Load(int3(tile_coord, 0));
        active_slot = min(pub_word & 3u, 2u);
        uint pose_slot = (pub_word >> 2u) & 127u;
        AnchorPoseGpu tp = anchor_poses[pose_slot];
        if (asuint(tp.fwd_gen.w) > 0u) {
            warp_pos_rcptany = tp.pos_rcptany;
            warp_right_rcptanx = tp.right_rcptanx;
            warp_up = tp.up_time.xyz;
            warp_fwd = tp.fwd_gen.xyz;
            float3 dp = abs(cur_cam_pos_tany.xyz - warp_pos_rcptany.xyz);
            float3 df = abs(cur_cam_fwd_unused.xyz - warp_fwd);
            tile_needs_warp = (dp.x + dp.y + dp.z + df.x + df.y + df.z) > 1e-5;
        }
    }

    uint2 dir_word = load_dir_slot(active_slot, tile_coord);

    uint tile_state = dir_word.x & 7u;
    float prio = (float)((dir_word.x >> 6u) & 255u) * (1.0 / 255.0);
    float dim_e = (float)((dir_word.x >> 14u) & 255u) * (1.0 / 255.0);
    float dim_g = (float)((dir_word.x >> 22u) & 255u) * (1.0 / 255.0);
    float dim_l = (float)(dir_word.y & 255u) * (1.0 / 255.0);
    float dim_t = (float)((dir_word.y >> 8u) & 255u) * (1.0 / 255.0);

    float2 lead_dir = motion_arrow_params.xy;
    float motion_speed = motion_arrow_params.z;
    float foe_weight = motion_arrow_params.w;

    float2 sample_uv = uv;
    if (tile_needs_warp) {
        float2 ndc_cur = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
        float3 cur_ray = normalize(
            cur_cam_right_tanx.xyz * (ndc_cur.x * cur_cam_right_tanx.w)
            + cur_cam_up_warp.xyz * (ndc_cur.y * cur_cam_pos_tany.w)
            + cur_cam_fwd_unused.xyz);
        float approx_z = sample_depth_slot(active_slot, uv, viewport_size);
        float3 p_world = cur_cam_pos_tany.xyz + cur_ray * clamp(approx_z, 0.25, 36.0);
        float3 rel = p_world - warp_pos_rcptany.xyz;
        float pz = dot(rel, warp_fwd);
        if (pz > 0.05) {
            float inv_pz = rcp(pz);
            float2 uv1 = saturate(float2(
                dot(rel, warp_right_rcptanx.xyz) * inv_pz * warp_right_rcptanx.w * 0.5 + 0.5,
                0.5 - dot(rel, warp_up) * inv_pz * warp_pos_rcptany.w * 0.5));
            float refined_z = sample_depth_slot(active_slot, uv1, viewport_size);
            float3 p_world2 = cur_cam_pos_tany.xyz + cur_ray * clamp(refined_z, 0.25, 36.0);
            float3 rel2 = p_world2 - warp_pos_rcptany.xyz;
            float pz2 = dot(rel2, warp_fwd);
            if (pz2 > 0.05) {
                float inv_pz2 = rcp(pz2);
                sample_uv = saturate(float2(
                    dot(rel2, warp_right_rcptanx.xyz) * inv_pz2 * warp_right_rcptanx.w * 0.5 + 0.5,
                    0.5 - dot(rel2, warp_up) * inv_pz2 * warp_pos_rcptany.w * 0.5));
            }
        }
    }

    bool blur_enabled = visual_flags.x > 0.5;
    float3 linear_scene = sample_color_slot(active_slot, sample_uv).rgb;
    if (blur_enabled && motion_speed > 0.18) {
        float2 ndc_px = float2(sample_uv.x * 2.0 - 1.0, 1.0 - sample_uv.y * 2.0);
        float fovea_r = length(float2(ndc_px.x * 0.85, ndc_px.y * 1.05));
        float peripheral_mask = smoothstep(0.52, 1.05, fovea_r);
        float rot_align = dot(ndc_px, lead_dir);
        float trailing_mask = smoothstep(0.05, -0.68, rot_align);
        float vertical_periph = smoothstep(0.76, 1.18, fovea_r) * 0.35 * smoothstep(0.35, -0.10, rot_align);
        float rot_blur = peripheral_mask * saturate(trailing_mask + vertical_periph);
        float foe_blur = smoothstep(0.62, 1.15, fovea_r);
        float blur_weight = lerp(rot_blur, foe_blur, foe_weight) * saturate((motion_speed - 0.18) * 1.25);
        if (blur_weight > 0.015) {
            float center_depth = sample_depth_slot(active_slot, sample_uv, viewport_size);
            if (center_depth > 0.72) {
                float2 raw_axis = (foe_weight > 0.5)
                    ? ((sample_uv - 0.5) + float2(1e-4, 1e-4))
                    : (float2(lead_dir.x, -lead_dir.y) + float2(1e-4, 0.0));
                float2 blur_axis = normalize(raw_axis);
                float2 perp_axis = float2(-blur_axis.y, blur_axis.x);
                float inv_aspect = viewport_size.y / max(viewport_size.x, 1.0);
                float2 aspect_scale = float2(inv_aspect, 1.0);
                float blur_radius = blur_weight * 0.0042;
                float2 step_a = blur_axis * aspect_scale * (blur_radius * 0.5);
                float2 step_p = perp_axis * aspect_scale * (blur_radius * 0.5);

                float z_ap = sample_depth_slot(active_slot, saturate(sample_uv + step_a), viewport_size);
                float z_am = sample_depth_slot(active_slot, saturate(sample_uv - step_a), viewport_size);
                float dz_ap = z_ap - center_depth;
                float dz_am = center_depth - z_am;
                float slope_a = (abs(dz_ap) < abs(dz_am)) ? dz_ap : dz_am;

                float z_pp = sample_depth_slot(active_slot, saturate(sample_uv + step_p), viewport_size);
                float z_pm = sample_depth_slot(active_slot, saturate(sample_uv - step_p), viewport_size);
                float dz_pp = z_pp - center_depth;
                float dz_pm = center_depth - z_pm;
                float slope_p = (abs(dz_pp) < abs(dz_pm)) ? dz_pp : dz_pm;

                float max_slope = max(center_depth * 0.06, 0.08);
                slope_a = clamp(slope_a, -max_slope, max_slope) * 2.0;
                slope_p = clamp(slope_p, -max_slope, max_slope) * 2.0;

                float rand_phase = frac(52.9829189 * frac(dot(pixel_pos, float2(0.06711056, 0.00583715)))) * 6.2831853;
                float3 accum_color = linear_scene * 1.15;
                float accum_weight = 1.15;
                [unroll]
                for (int k = 0; k < 8; ++k) {
                    float angle = (float)k * 2.3999632 + rand_phase;
                    float rad = sqrt(((float)k + 0.5) * 0.125);
                    float ca = cos(angle) * 1.35 * rad;
                    float sp = sin(angle) * 0.75 * rad;
                    float2 tap_offset = (blur_axis * ca + perp_axis * sp) * aspect_scale * blur_radius;
                    float2 tap_uv = saturate(sample_uv + tap_offset);
                    float tap_depth = sample_depth_slot(active_slot, tap_uv, viewport_size);
                    if (tap_depth <= 0.72) continue;
                    float expected_d = max(center_depth + slope_a * ca + slope_p * sp, 0.1);
                    float rel_d = abs(tap_depth - expected_d) / max(min(tap_depth, expected_d), 0.35);
                    float depth_w = smoothstep(0.032, 0.006, rel_d);
                    if (depth_w <= 1e-3) continue;
                    float spatial_w = exp(-1.10 * rad * rad);
                    float w = depth_w * spatial_w;
                    accum_color += sample_color_slot(active_slot, tap_uv).rgb * w;
                    accum_weight += w;
                }
                linear_scene = accum_color / max(accum_weight, 1e-4);
            }
        }
    }
    float3 output_color = pow(saturate(linear_scene), 1.0 / 2.2);
    float dither_a = frac(52.9829189 * frac(dot(pixel_pos, float2(0.06711056, 0.00583715))));
    float dither_b = frac(52.9829189 * frac(dot(pixel_pos + float2(17.0, 31.0), float2(0.06711056, 0.00583715))));
    output_color = saturate(output_color + (dither_a - dither_b) * (1.0 / 255.0));

    float2 in_tile = float2((float)((uint)pixel_pos.x % tile_w), (float)((uint)pixel_pos.y % tile_h));
    bool on_tile_edge = (in_tile.x < 1.0) || (in_tile.y < 1.0);

    if (view_mode == 0) {
        if (tile_state == 1u) {
            float3 active_glow = lerp(float3(0.08, 0.94, 1.0), float3(1.0, 0.84, 0.14), prio);
            output_color = lerp(output_color, active_glow, 0.44);
            if (on_tile_edge || in_tile.x >= (float)(tile_w - 1u) || in_tile.y >= (float)(tile_h - 1u)) {
                output_color = active_glow;
            }
        } else if (tile_state == 2u) {
            output_color = lerp(output_color, float3(0.95, 0.56, 0.12), 0.24);
            if (on_tile_edge) {
                output_color = lerp(output_color, float3(0.95, 0.56, 0.12), 0.35);
            }
        } else if (tile_state == 3u) {
            output_color = lerp(output_color, float3(0.18, 0.03, 0.06), 0.52);
            if (on_tile_edge) {
                output_color = lerp(output_color, float3(0.55, 0.12, 0.18), 0.35);
            }
        } else if (tile_state == 4u) {
            output_color = lerp(output_color, float3(0.88, 0.16, 0.78), 0.35);
            if (on_tile_edge) {
                output_color = float3(0.94, 0.22, 0.86);
            }
        } else {
            output_color *= 0.82;
            if (on_tile_edge) {
                output_color = lerp(output_color, float3(0.10, 0.18, 0.22), 0.25);
            }
        }
    } else if (view_mode == 2) {
        output_color = lerp(output_color, heatmap_4d(prio), 0.62);
        if (on_tile_edge) {
            output_color = lerp(output_color, float3(0.04, 0.06, 0.08), 0.45);
        }
    } else if (view_mode == 3) {
        float2 quad_uv = frac(uv * 2.0);
        uint2 quad_tile = min(
            uint2((uint)(quad_uv.x * viewport_size.x) / tile_w, (uint)(quad_uv.y * viewport_size.y) / tile_h),
            uint2(tiles_x - 1u, tiles_y - 1u));
        uint2 q_word = load_dir_slot(active_slot, quad_tile);
        float qe = (float)((q_word.x >> 14u) & 255u) * (1.0 / 255.0);
        float qg = (float)((q_word.x >> 22u) & 255u) * (1.0 / 255.0);
        float ql = (float)(q_word.y & 255u) * (1.0 / 255.0);
        float qt = (float)((q_word.y >> 8u) & 255u) * (1.0 / 255.0);
        float3 q_scene = pow(saturate(sample_color_slot(active_slot, quad_uv).rgb), 1.0 / 2.2);
        float metric = (uv.y < 0.5) ? ((uv.x < 0.5) ? qe : qg) : ((uv.x < 0.5) ? ql : qt);
        output_color = lerp(q_scene * 0.45, heatmap_4d(metric), 0.72);
        if (abs(pixel_pos.x - viewport_size.x * 0.5) < 1.5 || abs(pixel_pos.y - viewport_size.y * 0.5) < 1.5) {
            output_color = float3(0.95, 0.98, 1.0);
        }
    }

    bool grid_overlay_on = visual_flags.y > 0.5;
    if (overlay_enabled && view_mode != 3) {
        if (grid_overlay_on) {
            float2 gaze_ndc = lead_dir * (0.72 * motion_speed * (1.0 - foe_weight));
            float2 gaze_px = float2(gaze_ndc.x * 0.5 + 0.5, 0.5 - gaze_ndc.y * 0.5) * viewport_size;
            float gaze_dist = length(pixel_pos - gaze_px);
            if (motion_speed > 0.04 && abs(gaze_dist - 16.0) < 1.5) {
                output_color = float3(1.0, 0.90, 0.24);
            }
        }
        float2 center_offset = abs(pixel_pos - viewport_size * 0.5);
        bool h_arm = center_offset.y < 1.0 && center_offset.x > 4.0 && center_offset.x < 12.0;
        bool v_arm = center_offset.x < 1.0 && center_offset.y > 4.0 && center_offset.y < 12.0;
        if (h_arm || v_arm) {
            output_color = float3(0.90, 0.96, 1.0);
        }
    }

    if (overlay_enabled) {
        output_color = composite_hud_layer(pixel_pos, output_color);
    }

    return float4(output_color, 1.0);
}
