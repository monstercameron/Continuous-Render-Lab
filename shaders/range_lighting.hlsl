struct GpuClusterLight {
    float4 pos_radius;
    float4 dir_cos_outer;
    float4 color_atten;
    float4 params;
};

struct OctreeVisProbeGpu {
    float4 pos_radius;
    float4 sky_bounce;
    float4 dir_vis_pos;
    float4 dir_vis_neg;
};

Texture2DArray<float4> dust2_albedo_array : register(t24);
Texture2DArray<float4> dust2_normal_array : register(t25);
Texture2DArray<float4> dust2_orm_array : register(t26);
StructuredBuffer<GpuClusterLight> cluster_lights_srv : register(t27);
StructuredBuffer<OctreeVisProbeGpu> octree_probes_srv : register(t28);

float3 eval_octree_probe_irradiance(float3 world_pos, float3 n, uint probe_count, bool is_dust2) {
    if (probe_count == 0u) {
        return is_dust2 ? float3(0.45, 0.42, 0.36) : float3(0.18, 0.19, 0.21);
    }
    uint step_n = max(1u, probe_count / 32u);
    float3 acc_rad = float3(0.0, 0.0, 0.0);
    float acc_w = 0.0;
    [loop]
    for (uint i = 0u; i < probe_count; i += step_n) {
        OctreeVisProbeGpu pr = octree_probes_srv[i];
        float3 d = world_pos - pr.pos_radius.xyz;
        float dist2 = dot(d, d);
        float r = max(pr.pos_radius.w, 4.0);
        if (dist2 > r * r * 2.5) continue;
        float w = rcp(1.0 + dist2 * (4.0 / (r * r)));
        float vx = n.x >= 0.0 ? pr.dir_vis_pos.x : pr.dir_vis_neg.x;
        float vy = n.y >= 0.0 ? pr.dir_vis_pos.y : pr.dir_vis_neg.y;
        float vz = n.z >= 0.0 ? pr.dir_vis_pos.z : pr.dir_vis_neg.z;
        float dir_open = saturate(abs(n.x) * vx + abs(n.y) * vy + abs(n.z) * vz);
        float3 sky_tint = is_dust2 ? float3(0.75, 0.85, 1.05) : float3(0.32, 0.36, 0.42);
        float3 probe_rad = pr.sky_bounce.rgb * (0.48 + 0.52 * dir_open) + sky_tint * (pr.sky_bounce.w * saturate(n.y * 0.5 + 0.5) * 0.55);
        acc_rad += probe_rad * w;
        acc_w += w;
    }
    if (acc_w > 1e-4) {
        return acc_rad / acc_w;
    }
    return is_dust2 ? float3(0.48, 0.44, 0.38) : float3(0.20, 0.21, 0.24);
}

float3 eval_rect_area_light(
    float3 world_pos,
    float3 n,
    float3 view_dir,
    float3 rect_center,
    float2 rect_half_xz,
    float3 radiance,
    float3 diffuse_color,
    float3 f0,
    float perceptual_roughness,
    float alpha,
    float3 energy_comp,
    float clearcoat,
    float cc_alpha) {
    float3 closest_diff = float3(
        clamp(world_pos.x, rect_center.x - rect_half_xz.x, rect_center.x + rect_half_xz.x),
        rect_center.y,
        clamp(world_pos.z, rect_center.z - rect_half_xz.y, rect_center.z + rect_half_xz.y));
    float3 to_diff = closest_diff - world_pos;
    float d2_diff = max(dot(to_diff, to_diff), 0.35);
    float dist_diff = sqrt(d2_diff);
    float3 l_diff = to_diff / dist_diff;
    float facing_diff = saturate(-l_diff.y * 1.35 + 0.15);
    float nol_diff = saturate(dot(n, l_diff));
    float area_term = (rect_half_xz.x * rect_half_xz.y * 4.0) / (d2_diff + 1.25);

    float3 refl = reflect(-view_dir, n);
    float3 mrp = closest_diff;
    if (refl.y > 0.03 && rect_center.y > world_pos.y) {
        float t_plane = (rect_center.y - world_pos.y) / refl.y;
        float3 hit_p = world_pos + refl * min(t_plane, 36.0);
        mrp = float3(
            clamp(hit_p.x, rect_center.x - rect_half_xz.x, rect_center.x + rect_half_xz.x),
            rect_center.y,
            clamp(hit_p.z, rect_center.z - rect_half_xz.y, rect_center.z + rect_half_xz.y));
    }
    float3 to_spec = mrp - world_pos;
    float d2_spec = max(dot(to_spec, to_spec), 0.25);
    float dist_spec = sqrt(d2_spec);
    float3 l_spec = to_spec / dist_spec;
    float nol_spec = saturate(dot(n, l_spec));
    float facing_spec = saturate(-l_spec.y * 1.45 + 0.12);

    float nov = max(dot(n, view_dir), 1e-4);
    float3 h = normalize(view_dir + l_spec);
    float noh = saturate(dot(n, h));
    float voh = saturate(dot(view_dir, h));
    float radius_eff = min(rect_half_xz.x, rect_half_xz.y) * 0.85;
    float alpha_prime = saturate(alpha + radius_eff / (2.0 * dist_spec));
    float norm_factor = (alpha * alpha) / max(alpha_prime * alpha_prime, 1e-4);
    float d_ggx = pbr_d_ggx(noh, alpha_prime) * norm_factor;
    float vis = pbr_v_smith_ggx_correlated(nov, max(nol_spec, 1e-4), alpha);
    float3 f = pbr_f_schlick(voh, f0, 1.0);
    float3 spec = (d_ggx * vis) * f * energy_comp * nol_spec * facing_spec;

    float3 diff = diffuse_color * k_pbr_inv_pi * nol_diff * facing_diff;
    float3 total = (diff + spec) * radiance * area_term;
    if (clearcoat > 0.005 && nol_spec > 0.0) {
        float cc_alpha_p = saturate(cc_alpha + radius_eff / (2.0 * dist_spec));
        float cc_norm = (cc_alpha * cc_alpha) / max(cc_alpha_p * cc_alpha_p, 1e-4);
        float d_cc = pbr_d_ggx(noh, cc_alpha_p) * cc_norm;
        float v_cc = pbr_v_kelemen(voh);
        float fc = (0.04 + 0.96 * pow(1.0 - voh, 5.0)) * clearcoat;
        total = total * (1.0 - fc) + radiance * area_term * (d_cc * v_cc * fc * nol_spec * facing_spec);
    }
    return total;
}

float3 eval_spot_light(
    float3 world_pos,
    float3 n,
    float3 view_dir,
    float3 light_pos,
    float3 spot_dir,
    float cos_inner,
    float cos_outer,
    float3 radiance,
    float atten_k,
    float3 diffuse_color,
    float3 f0,
    float perceptual_roughness,
    float alpha,
    float3 energy_comp,
    float clearcoat,
    float cc_alpha) {
    float3 to_l = light_pos - world_pos;
    float d2 = max(dot(to_l, to_l), 0.35);
    float3 l = to_l * rsqrt(d2);
    float cos_theta = dot(-l, spot_dir);
    float cone = saturate((cos_theta - cos_outer) / max(cos_inner - cos_outer, 1e-4));
    cone = cone * cone;
    if (cone <= 1e-4) return float3(0.0, 0.0, 0.0);
    float3 eff_rad = radiance * (cone / (1.0 + atten_k * d2));
    return pbr_eval_direct_light(n, view_dir, l, eff_rad, diffuse_color, f0, perceptual_roughness, alpha, energy_comp, clearcoat, cc_alpha);
}

float3 eval_single_gpu_light_full(
    GpuClusterLight lt,
    float3 world_pos,
    float3 n,
    float3 view_dir,
    float3 diffuse_color,
    float3 f0,
    float perceptual_roughness,
    float alpha,
    float3 energy_comp,
    float clearcoat,
    float cc_alpha) {
    uint ltype = (uint)(lt.params.x + 0.5);
    if (ltype == 2u) {
        return eval_rect_area_light(
            world_pos, n, view_dir,
            lt.pos_radius.xyz, lt.params.zw, lt.color_atten.rgb,
            diffuse_color, f0, perceptual_roughness, alpha, energy_comp, clearcoat, cc_alpha);
    }
    if (ltype == 3u) {
        float3 l = lt.dir_cos_outer.xyz;
        return pbr_eval_direct_light(n, view_dir, l, lt.color_atten.rgb, diffuse_color, f0, perceptual_roughness, alpha, energy_comp, clearcoat, cc_alpha);
    }
    float3 to_l = lt.pos_radius.xyz - world_pos;
    float d2 = dot(to_l, to_l);
    if (d2 > lt.pos_radius.w * lt.pos_radius.w) {
        return float3(0.0, 0.0, 0.0);
    }
    if (ltype == 1u) {
        return eval_spot_light(
            world_pos, n, view_dir,
            lt.pos_radius.xyz, lt.dir_cos_outer.xyz, lt.params.y, lt.dir_cos_outer.w,
            lt.color_atten.rgb, lt.color_atten.w,
            diffuse_color, f0, perceptual_roughness, alpha, energy_comp, clearcoat, cc_alpha);
    }
    float safe_d2 = max(d2, 0.25);
    float3 rad = lt.color_atten.rgb / (1.0 + lt.color_atten.w * safe_d2);
    return pbr_eval_direct_light(n, view_dir, to_l * rsqrt(safe_d2), rad, diffuse_color, f0, perceptual_roughness, alpha, energy_comp, clearcoat, cc_alpha);
}

float2 eval_dust2_pom_uv(
    float2 uv,
    float d2_slice,
    float3 world_pos,
    float3 cam_pos,
    float3 geo_t,
    float3 geo_b,
    float3 geo_n) {
    float3 to_cam = cam_pos - world_pos;
    float dist = length(to_cam);
    if (dist > 24.0 || dist < 0.15) {
        return uv;
    }
    float fade = 1.0 - smoothstep(10.0, 24.0, dist);
    float3 v_dir = to_cam / dist;
    float vz = dot(v_dir, geo_n);
    if (vz <= 0.18) {
        return uv;
    }
    float alpha0 = dust2_albedo_array.SampleLevel(pbr_aniso_sampler, float3(uv, d2_slice), 0.0).a;
    if (alpha0 < 0.95) {
        return uv;
    }
    float2 v_ts = float2(dot(v_dir, geo_t), dot(v_dir, geo_b));
    float2 p_step = (v_ts / max(vz, 0.35)) * (0.018 * fade * 0.25);
    float layer_d = 0.25;
    float cur_layer = 0.0;
    float2 cur_uv = uv;
    float cur_h = 1.0 - dust2_normal_array.SampleLevel(pbr_aniso_sampler, float3(cur_uv, d2_slice), 0.0).a;
    [unroll]
    for (int i = 0; i < 4; ++i) {
        if (cur_layer < cur_h) {
            cur_uv -= p_step;
            cur_h = 1.0 - dust2_normal_array.SampleLevel(pbr_aniso_sampler, float3(cur_uv, d2_slice), 0.0).a;
            cur_layer += layer_d;
        }
    }
    float2 prev_uv = cur_uv + p_step;
    float after_d = cur_h - cur_layer;
    float before_d = (1.0 - dust2_normal_array.SampleLevel(pbr_aniso_sampler, float3(prev_uv, d2_slice), 0.0).a) - (cur_layer - layer_d);
    float weight = saturate(after_d / max(after_d - before_d, 1e-4));
    return lerp(cur_uv, prev_uv, weight);
}

void sample_range_pbr_material(
    float3 world_pos,
    float3 cam_pos,
    float3 geo_n,
    float3 geo_t,
    float2 uv,
    float2 duv_dx,
    float2 duv_dy,
    float3 dndu,
    float3 dndv,
    uint material_id,
    float4 tint_emissive,
    bool is_viewmodel,
    bool aniso_enabled,
    float scene_time,
    uint shader_flags,
    Texture2D<float4> hero_albedo_tex,
    Texture2D<float4> hero_normal_tex,
    Texture2D<float4> hero_orm_tex,
    out float3 out_albedo,
    out float3 out_n,
    out float3 out_geo_n,
    out float out_ao,
    out float out_roughness,
    out float out_metallic,
    out float out_clearcoat) {
    out_geo_n = normalize(geo_n);
    geo_t = normalize(geo_t - out_geo_n * dot(geo_t, out_geo_n));
    float3 geo_b = normalize(cross(out_geo_n, geo_t));

    if ((shader_flags & 2u) != 0u && !is_viewmodel && (material_id == 6u || material_id == 8u)) {
        uv += float2(scene_time * 0.55, scene_time * 0.35);
    }

    float3 ts_n;
    float4 orm;
    if (material_id >= 16u) {
        float d2_slice = clamp((float)(material_id - 16u), 0.0, 99.0);
        float2 d2_uv = aniso_enabled ? eval_dust2_pom_uv(uv, d2_slice, world_pos, cam_pos, geo_t, geo_b, out_geo_n) : uv;
        if (aniso_enabled) {
            out_albedo = dust2_albedo_array.SampleGrad(pbr_aniso_sampler, float3(d2_uv, d2_slice), duv_dx, duv_dy).rgb;
            ts_n = dust2_normal_array.SampleGrad(pbr_aniso_sampler, float3(d2_uv, d2_slice), duv_dx, duv_dy).xyz * 2.0 - 1.0;
            orm = dust2_orm_array.SampleGrad(pbr_aniso_sampler, float3(d2_uv, d2_slice), duv_dx, duv_dy);
        } else {
            out_albedo = dust2_albedo_array.SampleLevel(pbr_aniso_sampler, float3(d2_uv, d2_slice), 0.0).rgb;
            ts_n = dust2_normal_array.SampleLevel(pbr_aniso_sampler, float3(d2_uv, d2_slice), 0.0).xyz * 2.0 - 1.0;
            orm = dust2_orm_array.SampleLevel(pbr_aniso_sampler, float3(d2_uv, d2_slice), 0.0);
        }
    } else if (material_id == 12u) {
        if (aniso_enabled) {
            out_albedo = hero_albedo_tex.SampleGrad(pbr_aniso_sampler, uv, duv_dx, duv_dy).rgb;
            ts_n = hero_normal_tex.SampleGrad(pbr_aniso_sampler, uv, duv_dx, duv_dy).xyz * 2.0 - 1.0;
            orm = hero_orm_tex.SampleGrad(pbr_aniso_sampler, uv, duv_dx, duv_dy);
        } else {
            out_albedo = hero_albedo_tex.SampleLevel(pbr_aniso_sampler, uv, 0.0).rgb;
            ts_n = hero_normal_tex.SampleLevel(pbr_aniso_sampler, uv, 0.0).xyz * 2.0 - 1.0;
            orm = hero_orm_tex.SampleLevel(pbr_aniso_sampler, uv, 0.0);
        }
    } else {
        float slice = clamp((float)material_id, 0.0, 11.0);
        if (aniso_enabled) {
            out_albedo = pbr_albedo_array.SampleGrad(pbr_aniso_sampler, float3(uv, slice), duv_dx, duv_dy).rgb;
            ts_n = pbr_normal_array.SampleGrad(pbr_aniso_sampler, float3(uv, slice), duv_dx, duv_dy).xyz * 2.0 - 1.0;
            orm = pbr_orm_array.SampleGrad(pbr_aniso_sampler, float3(uv, slice), duv_dx, duv_dy);
        } else {
            out_albedo = pbr_albedo_array.SampleLevel(pbr_aniso_sampler, float3(uv, slice), 0.0).rgb;
            ts_n = pbr_normal_array.SampleLevel(pbr_aniso_sampler, float3(uv, slice), 0.0).xyz * 2.0 - 1.0;
            orm = pbr_orm_array.SampleLevel(pbr_aniso_sampler, float3(uv, slice), 0.0);
        }
    }

    out_albedo *= tint_emissive.rgb;
    out_n = normalize(geo_t * ts_n.x + geo_b * ts_n.y + out_geo_n * max(ts_n.z, 0.15));
    out_ao = saturate(orm.r);
    out_roughness = clamp(orm.g, 0.08, 1.0);
    out_metallic = saturate(orm.b);
    out_clearcoat = saturate(orm.a);
    if (aniso_enabled) {
        float geom_var = min(max(dot(dndu, dndu), dot(dndv, dndv)) * 0.5, 0.14);
        float a0 = out_roughness * out_roughness;
        out_roughness = sqrt(sqrt(saturate(a0 * a0 + geom_var)));
    }
}

float3 shade_range_surface_pbr(
    float3 world_pos,
    float3 geo_n,
    float3 geo_t,
    float2 uv,
    float2 duv_dx,
    float2 duv_dy,
    float3 dndu,
    float3 dndv,
    uint material_id,
    float4 tint_emissive,
    float emissive_weight,
    bool is_viewmodel,
    bool aniso_enabled,
    float scene_time,
    uint shader_flags,
    float3 cam_pos,
    float3 cam_forward,
    float4 muzzle_light_pos_intensity,
    uint4 world_lighting_params,
    Texture2D<float4> hero_albedo_tex,
    Texture2D<float4> hero_normal_tex,
    Texture2D<float4> hero_orm_tex,
    SamplerState clamp_sampler) {
    float3 albedo, n, out_geo_n;
    float ao, perceptual_roughness, metallic, clearcoat;
    sample_range_pbr_material(
        world_pos, cam_pos,
        geo_n, geo_t, uv, duv_dx, duv_dy, dndu, dndv,
        material_id, tint_emissive, is_viewmodel, aniso_enabled, scene_time, shader_flags,
        hero_albedo_tex, hero_normal_tex, hero_orm_tex,
        albedo, n, out_geo_n, ao, perceptual_roughness, metallic, clearcoat);

    uint active_light_count = min(max(world_lighting_params.x, 1u), 64u);
    uint active_probe_count = world_lighting_params.y;
    bool is_dust2 = (world_lighting_params.z & 1u) != 0u;

    float3 view_dir = normalize(cam_pos - world_pos);
    float nov = max(dot(n, view_dir), 1e-4);
    float alpha = max(0.008, perceptual_roughness * perceptual_roughness);
    float cc_roughness = 0.12;
    float cc_alpha = cc_roughness * cc_roughness;

    float3 f0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);
    float3 diffuse_color = albedo * (1.0 - metallic);
    float2 dfg = pbr_dfg_lut.SampleLevel(clamp_sampler, float2(nov, perceptual_roughness), 0.0);
    float3 energy_comp = 1.0 + f0 * (rcp(max(dfg.x + dfg.y, 0.08)) - 1.0);

    float3 refl = reflect(-view_dir, n);
    float3 env_diff = is_dust2
        ? eval_octree_probe_irradiance(world_pos, n, active_probe_count, true) * 0.72
        : pbr_env_cubemap.SampleLevel(clamp_sampler, n, 5.0).rgb * 0.42;
    float3 env_spec = pbr_env_cubemap.SampleLevel(clamp_sampler, refl, perceptual_roughness * 4.0).rgb;
    float spec_ao = pbr_specular_ao(nov, ao, perceptual_roughness);
    float3 color = diffuse_color * env_diff * ao + env_spec * (f0 * dfg.x + dfg.y) * energy_comp * spec_ao * (is_dust2 ? 0.48 : 0.42);

    if (clearcoat > 0.005) {
        float2 dfg_cc = pbr_dfg_lut.SampleLevel(clamp_sampler, float2(nov, cc_roughness), 0.0);
        float fc_ibl = (0.04 + 0.96 * pow(saturate(1.0 - nov), 5.0)) * clearcoat;
        float3 env_cc = pbr_env_cubemap.SampleLevel(clamp_sampler, reflect(-view_dir, out_geo_n), cc_roughness * 4.0).rgb;
        color = color * (1.0 - fc_ibl) + env_cc * (0.04 * dfg_cc.x + dfg_cc.y) * clearcoat * spec_ao * 0.55;
    }

    [loop]
    for (uint li = 0u; li < active_light_count; ++li) {
        color += eval_single_gpu_light_full(
            cluster_lights_srv[li], world_pos, n, view_dir,
            diffuse_color, f0, perceptual_roughness, alpha, energy_comp, clearcoat, cc_alpha);
    }

    if (muzzle_light_pos_intensity.w > 0.01) {
        float3 to_m = muzzle_light_pos_intensity.xyz - world_pos;
        float md2 = max(dot(to_m, to_m), 0.08);
        float3 mrad = float3(20.0, 12.0, 4.2) * (muzzle_light_pos_intensity.w / (1.0 + 1.3 * md2));
        color += pbr_eval_direct_light(n, view_dir, to_m * rsqrt(md2), mrad, diffuse_color, f0, perceptual_roughness, alpha, energy_comp, clearcoat, cc_alpha);
    }

    float em_pulse = ((shader_flags & 16u) != 0u) ? (0.20 + 1.65 * (0.5 + 0.5 * sin(scene_time * 9.5 + world_pos.z * 0.7))) : 1.0;
    if (emissive_weight > 25.0) {
        color += float3(0.16, 0.85, 1.35) * (3.8 * em_pulse);
    } else if (emissive_weight > 15.0) {
        color += float3(1.45, 0.72, 0.12) * (3.8 * em_pulse);
    } else if (emissive_weight > 8.0) {
        color += float3(1.65, 0.10, 0.08) * (4.4 * em_pulse);
    } else {
        float em_total = emissive_weight * max(tint_emissive.w, 1.0) + (emissive_weight < 0.01 ? tint_emissive.w : 0.0);
        if (em_total > 0.001) {
            float3 em_col = (emissive_weight > 0.5 && tint_emissive.w > 0.5)
                ? tint_emissive.rgb
                : (emissive_weight > 0.5 ? float3(0.96, 0.97, 1.0) : tint_emissive.rgb);
            color += em_col * em_total;
        }
    }

    float view_z = max(dot(world_pos - cam_pos, cam_forward), 0.04);
    if (!is_viewmodel) {
        float3 fog_col = is_dust2 ? float3(0.74, 0.78, 0.84) : float3(0.08, 0.09, 0.11);
        float fog_scale = is_dust2 ? (1.0 / 220.0) : (1.0 / 95.0);
        color = lerp(color, fog_col, saturate(view_z * fog_scale));
    }

    return pbr_aces_filmic(color * 1.10);
}
