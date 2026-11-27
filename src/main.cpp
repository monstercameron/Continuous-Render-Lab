#include "frame_pacer.h"
#include "job_system.h"
#include "renderer.h"
#include "runtime_state.h"
#include "simulation.h"
#include "tactical_range.h"

#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <system_error>

namespace {

class Handle {
public:
    Handle(HANDLE value, const char* operation) : value_(value) {
        if (!value_) {
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), operation);
        }
    }
    ~Handle() { CloseHandle(value_); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HANDLE get() const { return value_; }
private:
    HANDLE value_;
};

class RuntimeStatePublisher {
public:
    RuntimeStatePublisher(bool allow_tearing, bool waitable_swap_chain, bool gpu_timing_available)
        : mapping_(CreateFileMappingW(
              INVALID_HANDLE_VALUE,
              nullptr,
              PAGE_READWRITE,
              0,
              sizeof(continuous_render_lab::RuntimeState),
              continuous_render_lab::runtime_mapping_name(GetCurrentProcessId()).c_str()),
          "Create runtime state mapping") {
        state_ = static_cast<continuous_render_lab::RuntimeState*>(
            MapViewOfFile(mapping_.get(), FILE_MAP_ALL_ACCESS, 0, 0, sizeof(continuous_render_lab::RuntimeState)));
        if (!state_) {
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Map runtime state");
        }
        std::memset(state_, 0, sizeof(continuous_render_lab::RuntimeState));
        std::atomic_ref<std::uint32_t>(state_->process_id).store(GetCurrentProcessId(), std::memory_order_relaxed);
        std::atomic_ref<std::int32_t>(state_->running).store(1, std::memory_order_relaxed);
        std::atomic_ref<std::int32_t>(state_->allow_tearing_enabled).store(allow_tearing ? 1 : 0, std::memory_order_relaxed);
        std::atomic_ref<std::int32_t>(state_->waitable_swap_chain).store(waitable_swap_chain ? 1 : 0, std::memory_order_relaxed);
        std::atomic_ref<std::int32_t>(state_->gpu_timing_available).store(gpu_timing_available ? 1 : 0, std::memory_order_relaxed);
        std::atomic_ref<std::int64_t>(state_->last_feeder_gpu_us).store(-1, std::memory_order_relaxed);
        std::atomic_ref<std::int64_t>(state_->last_queue_gpu_us).store(-1, std::memory_order_relaxed);
        std::atomic_ref<std::int64_t>(state_->last_execute_gpu_us).store(-1, std::memory_order_relaxed);
        std::atomic_ref<std::int64_t>(state_->last_present_gpu_us).store(-1, std::memory_order_relaxed);
        std::atomic_ref<std::uint32_t>(state_->version).store(continuous_render_lab::runtime_state_version, std::memory_order_release);
        record_event(continuous_render_lab::RuntimeEventType::runtime_started, 0, 0);
    }

    ~RuntimeStatePublisher() {
        record_event(continuous_render_lab::RuntimeEventType::runtime_stopping, 0, 0);
        std::atomic_ref<std::int32_t>(state_->running).store(0, std::memory_order_release);
        UnmapViewOfFile(state_);
    }

    void update_window(std::int32_t width, std::int32_t height, std::int32_t resize_count, std::int32_t nominal_hz) {
        std::atomic_ref<std::int32_t>(state_->client_width).store(width, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->client_height).store(height, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->resize_count).store(resize_count, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->nominal_refresh_hz).store(nominal_hz, std::memory_order_release);
    }

    void update_config(
        continuous_render_lab::SceneMode scene_mode,
        continuous_render_lab::DemoScenario scenario,
        continuous_render_lab::DiagnosticView view,
        continuous_render_lab::TileShape tile_shape,
        std::int32_t tile_budget_pct,
        bool coarse_blur_enabled,
        bool leading_edge_enabled,
        bool cache_reuse_enabled,
        bool tile_grid_enabled,
        bool pbr_enabled,
        bool light_inval_enabled,
        bool decoupled_light_enabled,
        bool anchor_reproj_enabled,
        bool per_tile_pub_enabled,
        bool pixel_budget_enabled,
        bool time_anchor_enabled,
        bool persistent_sched_enabled,
        std::uint32_t anchor_vram_bytes,
        std::uint32_t mid_paint_published_tiles,
        std::uint64_t cancelled_paint_jobs,
        std::int32_t scene_density,
        bool half_res_baseline_enabled,
        bool async_present_enabled,
        std::int64_t async_paint_count,
        std::int64_t async_reused_presents,
        std::int32_t async_paint_hz_x10,
        bool governor_enabled,
        bool governor_bypass_active,
        std::int32_t governor_effective_budget_pct,
        std::int64_t governor_est_full_us,
        std::int32_t stress_level,
        std::int32_t load_pct,
        continuous_render_lab::LoadKind load_kind,
        bool load_calibrated,
        bool load_calibrating,
        std::uint32_t resolved_load_iters,
        std::int64_t calibrated_base_us,
        std::int32_t calibrated_us_per_kiter,
        bool overlay_enabled,
        bool vsync_enabled,
        continuous_render_lab::PacerMode pacer_mode,
        std::int32_t target_fps,
        std::int64_t target_period_us,
        std::int32_t fixed_dt_us,
        std::uint32_t sram_bytes) {
        const auto dims = continuous_render_lab::tile_dimensions_for_shape(tile_shape);
        std::atomic_ref<std::int32_t>(state_->scene_mode).store(static_cast<std::int32_t>(scene_mode), std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->scenario).store(static_cast<std::int32_t>(scenario), std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->diagnostic_view).store(static_cast<std::int32_t>(view), std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->tile_shape).store(static_cast<std::int32_t>(tile_shape), std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->tile_width).store(static_cast<std::int32_t>(dims.width), std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->tile_height).store(static_cast<std::int32_t>(dims.height), std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->tile_budget_pct).store(tile_budget_pct, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->coarse_blur_enabled).store(coarse_blur_enabled ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->leading_edge_enabled).store(leading_edge_enabled ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->cache_reuse_enabled).store(cache_reuse_enabled ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->tile_grid_enabled).store(tile_grid_enabled ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->pbr_enabled).store(pbr_enabled ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->light_inval_enabled).store(light_inval_enabled ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->decoupled_light_enabled).store(decoupled_light_enabled ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->anchor_reproj_enabled).store(anchor_reproj_enabled ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->per_tile_pub_enabled).store(per_tile_pub_enabled ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->pixel_budget_enabled).store(pixel_budget_enabled ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->time_anchor_enabled).store(time_anchor_enabled ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->persistent_sched_enabled).store(persistent_sched_enabled ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::uint32_t>(state_->anchor_vram_bytes).store(anchor_vram_bytes, std::memory_order_release);
        std::atomic_ref<std::uint32_t>(state_->mid_paint_published_tiles).store(mid_paint_published_tiles, std::memory_order_release);
        std::atomic_ref<std::uint64_t>(state_->cancelled_paint_jobs).store(cancelled_paint_jobs, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->scene_density).store(scene_density, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->half_res_baseline_enabled).store(half_res_baseline_enabled ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->async_present_enabled).store(async_present_enabled ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int64_t>(state_->async_paint_count).store(async_paint_count, std::memory_order_release);
        std::atomic_ref<std::int64_t>(state_->async_reused_presents).store(async_reused_presents, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->async_paint_hz_x10).store(async_paint_hz_x10, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->governor_enabled).store(governor_enabled ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->governor_bypass_active).store(governor_bypass_active ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->governor_effective_budget_pct).store(governor_effective_budget_pct, std::memory_order_release);
        std::atomic_ref<std::int64_t>(state_->governor_est_full_us).store(governor_est_full_us, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->stress_level).store(stress_level, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->load_pct).store(load_pct, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->load_kind).store(static_cast<std::int32_t>(load_kind), std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->load_calibrated).store(load_calibrated ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->load_calibrating).store(load_calibrating ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::uint32_t>(state_->resolved_load_iters).store(resolved_load_iters, std::memory_order_release);
        std::atomic_ref<std::int64_t>(state_->calibrated_base_us).store(calibrated_base_us, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->calibrated_us_per_kiter).store(calibrated_us_per_kiter, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->overlay_enabled).store(overlay_enabled ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->vsync_enabled).store(vsync_enabled ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->pacer_mode).store(static_cast<std::int32_t>(pacer_mode), std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->target_fps).store(target_fps, std::memory_order_release);
        std::atomic_ref<std::int64_t>(state_->target_period_us).store(target_period_us, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->fixed_dt_us).store(fixed_dt_us, std::memory_order_release);
        std::atomic_ref<std::uint32_t>(state_->directory_sram_bytes).store(sram_bytes, std::memory_order_release);
    }

    void update_scene(
        double scene_time_seconds,
        bool paused,
        bool mouse_look_active,
        float yaw_deg,
        float pitch_deg,
        const continuous_render_lab::MotionTelemetry4D& motion,
        std::int32_t pending_steps) {
        std::atomic_ref<std::int64_t>(state_->scene_time_ms).store(static_cast<std::int64_t>(scene_time_seconds * 1000.0), std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->scene_paused).store(paused ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->mouse_look_active).store(mouse_look_active ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->camera_yaw_millideg).store(static_cast<std::int32_t>(yaw_deg * 1000.0f), std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->camera_pitch_millideg).store(static_cast<std::int32_t>(pitch_deg * 1000.0f), std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->lead_dir_x_milli).store(static_cast<std::int32_t>(motion.lead_dir_x * 1000.0f), std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->lead_dir_y_milli).store(static_cast<std::int32_t>(motion.lead_dir_y * 1000.0f), std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->motion_speed_milli).store(static_cast<std::int32_t>(motion.motion_speed * 1000.0f), std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->decel_boost_milli).store(static_cast<std::int32_t>(motion.decel_boost * 1000.0f), std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->pending_step_frames).store(pending_steps, std::memory_order_release);
    }

    void update_range_telemetry(
        const continuous_render_lab::TacticalHudSnapshot& hud,
        const continuous_render_lab::EcsLuaTelemetry& ecs) {
        std::atomic_ref<std::int32_t>(state_->range_ammo).store(hud.ammo_in_mag, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->range_reserve).store(hud.ammo_reserve, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->range_shots).store(hud.shots_fired, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->range_hits).store(hud.hits, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->range_headshots).store(hud.headshots, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->range_score).store(hud.score, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->range_targets_up).store(hud.targets_up, std::memory_order_release);
        std::atomic_ref<std::uint32_t>(state_->ecs_entity_count).store(ecs.entity_count, std::memory_order_release);
        std::atomic_ref<std::uint32_t>(state_->ecs_renderable_count).store(ecs.renderable_count, std::memory_order_release);
        std::atomic_ref<std::uint32_t>(state_->ecs_physics_body_count).store(ecs.physics_body_count, std::memory_order_release);
        std::atomic_ref<std::uint32_t>(state_->lua_loaded_scripts).store(ecs.lua_loaded_scripts, std::memory_order_release);
        std::atomic_ref<std::uint32_t>(state_->lua_reload_count).store(ecs.lua_reload_count, std::memory_order_release);
        std::atomic_ref<std::uint32_t>(state_->lua_error_count).store(ecs.lua_error_count, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->hero_pistol_gltf_loaded).store(ecs.hero_pistol_gltf_loaded ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->player_grounded).store(ecs.player_grounded ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->player_touching_wall).store(ecs.player_touching_wall ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->player_crouched).store(ecs.player_crouched ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->player_speed_cm_s).store(static_cast<std::int32_t>(std::lround(ecs.player_horizontal_speed * 100.0f)), std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->player_collisions).store(ecs.player_collision_count, std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->player_feet_x_mm).store(static_cast<std::int32_t>(std::lround(ecs.player_feet_pos.x * 1000.0f)), std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->player_feet_y_mm).store(static_cast<std::int32_t>(std::lround(ecs.player_feet_pos.y * 1000.0f)), std::memory_order_release);
        std::atomic_ref<std::int32_t>(state_->player_feet_z_mm).store(static_cast<std::int32_t>(std::lround(ecs.player_feet_pos.z * 1000.0f)), std::memory_order_release);
    }

    void update_dust2_telemetry(bool loaded, const continuous_render_lab::Dust2OctreeTelemetry& d) {
        std::atomic_ref<std::int32_t>(state_->dust2_loaded).store(loaded ? 1 : 0, std::memory_order_release);
        std::atomic_ref<std::uint32_t>(state_->dust2_octree_nodes).store(d.total_nodes, std::memory_order_release);
        std::atomic_ref<std::uint32_t>(state_->dust2_culled_nodes).store(d.culled_nodes, std::memory_order_release);
        std::atomic_ref<std::uint32_t>(state_->dust2_submitted_tris).store(d.submitted_triangles, std::memory_order_release);
        std::atomic_ref<std::uint32_t>(state_->dust2_total_tris).store(d.total_lod0_triangles, std::memory_order_release);
        std::atomic_ref<std::uint32_t>(state_->dust2_active_lights).store(d.active_lights, std::memory_order_release);
        std::atomic_ref<std::uint32_t>(state_->dust2_active_probes).store(d.active_probes, std::memory_order_release);
    }

    void record_light_invalidated(std::uint32_t count) {
        std::atomic_ref<std::uint32_t>(state_->last_light_invalidated_tiles).store(count, std::memory_order_release);
    }

    void record_capture(std::uint32_t tag, std::int64_t frame_id) {
        std::atomic_ref<std::int64_t>(state_->last_capture_frame_id).store(frame_id, std::memory_order_relaxed);
        std::atomic_ref<std::uint32_t>(state_->last_capture_tag).store(tag, std::memory_order_release);
    }

    void record_frame(const continuous_render_lab::RuntimeFrameSample& sample, std::int64_t smoothed_interval_us) {
        std::atomic_ref<std::int32_t>(state_->present_count).fetch_add(1, std::memory_order_release);
        std::atomic_ref<std::int64_t>(state_->last_present_interval_us).store(sample.present_interval_us, std::memory_order_release);
        std::atomic_ref<std::int64_t>(state_->smoothed_present_interval_us).store(smoothed_interval_us, std::memory_order_release);
        if (sample.missed_deadline) {
            std::atomic_ref<std::int64_t>(state_->missed_deadline_count).fetch_add(1, std::memory_order_release);
        }
        if (sample.feeder_gpu_us >= 0) {
            std::atomic_ref<std::int64_t>(state_->last_feeder_gpu_us).store(sample.feeder_gpu_us, std::memory_order_release);
            std::atomic_ref<std::int64_t>(state_->last_queue_gpu_us).store(sample.queue_gpu_us, std::memory_order_release);
            std::atomic_ref<std::int64_t>(state_->last_execute_gpu_us).store(sample.execute_gpu_us, std::memory_order_release);
            std::atomic_ref<std::int64_t>(state_->last_present_gpu_us).store(sample.present_gpu_us, std::memory_order_release);
        }
        if (sample.total_tiles > 0u) {
            std::atomic_ref<std::uint32_t>(state_->last_total_tiles).store(sample.total_tiles, std::memory_order_release);
            std::atomic_ref<std::uint32_t>(state_->last_cached_tiles).store(sample.cached_tiles, std::memory_order_release);
            std::atomic_ref<std::uint32_t>(state_->last_shaded_tiles).store(sample.shaded_tiles, std::memory_order_release);
            std::atomic_ref<std::uint32_t>(state_->last_coarse_tiles).store(sample.coarse_tiles, std::memory_order_release);
            std::atomic_ref<std::uint32_t>(state_->last_starved_trailing_tiles).store(sample.starved_trailing_tiles, std::memory_order_release);
            std::atomic_ref<std::uint32_t>(state_->last_evicted_deferred_tiles).store(sample.evicted_deferred_tiles, std::memory_order_release);
            std::atomic_ref<std::uint32_t>(state_->last_leading_edge_admitted).store(sample.leading_edge_admitted, std::memory_order_release);
            std::atomic_ref<std::uint32_t>(state_->last_dirty_pixel_count).store(sample.dirty_pixel_count, std::memory_order_release);
            std::atomic_ref<std::uint32_t>(state_->last_shaded_pixel_count).store(sample.shaded_pixel_count, std::memory_order_release);
            std::atomic_ref<std::uint32_t>(state_->last_mean_cache_age_x100).store(sample.mean_cache_age_x100, std::memory_order_release);
        }

        const std::int64_t seq = std::atomic_ref<std::int64_t>(state_->frame_trace_write_sequence).load(std::memory_order_relaxed) + 1;
        auto& slot = state_->frame_trace[static_cast<std::size_t>((seq - 1) % static_cast<std::int64_t>(continuous_render_lab::runtime_frame_trace_capacity))];
        const std::uint64_t ver = std::atomic_ref<std::uint64_t>(slot.seqlock_version).load(std::memory_order_relaxed);
        std::atomic_ref<std::uint64_t>(slot.seqlock_version).store(ver + 1, std::memory_order_release);
        slot = sample;
        slot.sequence = seq;
        std::atomic_ref<std::uint64_t>(slot.seqlock_version).store(ver + 2, std::memory_order_release);
        std::atomic_ref<std::int64_t>(state_->frame_trace_write_sequence).store(seq, std::memory_order_release);
    }

    void record_event(continuous_render_lab::RuntimeEventType type, std::int32_t cmd, std::int32_t value) {
        FILETIME ft{};
        GetSystemTimeAsFileTime(&ft);
        const std::int64_t seq = std::atomic_ref<std::int64_t>(state_->event_write_sequence).load(std::memory_order_relaxed) + 1;
        auto& slot = state_->events[static_cast<std::size_t>((seq - 1) % static_cast<std::int64_t>(continuous_render_lab::runtime_event_capacity))];
        const std::uint64_t ver = std::atomic_ref<std::uint64_t>(slot.seqlock_version).load(std::memory_order_relaxed);
        std::atomic_ref<std::uint64_t>(slot.seqlock_version).store(ver + 1, std::memory_order_release);
        slot.sequence = static_cast<std::int32_t>(seq);
        slot.timestamp_low = ft.dwLowDateTime;
        slot.timestamp_high = ft.dwHighDateTime;
        slot.event_type = static_cast<std::int32_t>(type);
        slot.command = cmd;
        slot.value = value;
        std::atomic_ref<std::uint64_t>(slot.seqlock_version).store(ver + 2, std::memory_order_release);
        std::atomic_ref<std::int64_t>(state_->event_write_sequence).store(seq, std::memory_order_release);
    }

private:
    Handle mapping_;
    continuous_render_lab::RuntimeState* state_ = nullptr;
};

struct LoadCalibrator {
    bool active = false;
    bool calibrated = false;
    int stage = 0;
    int stage_frames = 0;
    double sum_mid_us = 0.0;
    int mid_samples = 0;
    double sum_high_us = 0.0;
    int high_samples = 0;
    std::uint32_t mid_iters = 2000u;
    std::uint32_t high_iters = 4500u;
    double base_us = 240.0;
    double us_per_iter = 2.0;

    void start(continuous_render_lab::LoadKind kind) {
        active = true;
        calibrated = false;
        stage = 0;
        stage_frames = 0;
        sum_mid_us = 0.0;
        mid_samples = 0;
        sum_high_us = 0.0;
        high_samples = 0;
        if (kind == continuous_render_lab::LoadKind::ray_bw) {
            mid_iters = 192u;
            high_iters = 480u;
        } else {
            mid_iters = 2000u;
            high_iters = 4500u;
        }
    }

    std::uint32_t current_probe_iters() const {
        return (stage == 0) ? high_iters : mid_iters;
    }

    void observe_sample(std::int64_t total_gpu_us) {
        if (!active || total_gpu_us < 0) return;
        stage_frames += 1;
        if (stage == 0) {
            if (stage_frames >= 8) {
                sum_high_us += static_cast<double>(total_gpu_us);
                high_samples += 1;
            }
            if (high_samples >= 6) {
                stage = 1;
                stage_frames = 0;
            }
        } else {
            if (stage_frames >= 5) {
                sum_mid_us += static_cast<double>(total_gpu_us);
                mid_samples += 1;
            }
            if (mid_samples >= 6) {
                const double high_us = sum_high_us / static_cast<double>(std::max(high_samples, 1));
                const double mid_us = sum_mid_us / static_cast<double>(std::max(mid_samples, 1));
                const double iter_span = static_cast<double>(high_iters - mid_iters);
                us_per_iter = std::max((high_us - mid_us) / iter_span, 0.05);
                base_us = std::clamp(mid_us - us_per_iter * static_cast<double>(mid_iters), 150.0, 800.0);
                calibrated = true;
                active = false;
            }
        }
    }

    std::uint32_t resolve_iters(std::int32_t load_pct, std::int64_t target_period_us, std::int32_t legacy_stress) const {
        if (load_pct <= 0) {
            return static_cast<std::uint32_t>(std::max(0, legacy_stress) * 40);
        }
        if (!calibrated) {
            return 0u;
        }
        const double target_us = static_cast<double>(target_period_us) * (static_cast<double>(load_pct) / 100.0);
        if (target_us <= base_us) {
            return 0u;
        }
        const double needed = (target_us - base_us) / us_per_iter;
        return static_cast<std::uint32_t>(std::clamp(std::llround(needed), 0LL, 250000LL));
    }
};

struct BudgetGovernor {
    bool enabled = false;
    bool bypass_active = false;
    double ewma_fixed_us = 320.0;
    double ewma_us_per_tile = 0.25;
    double estimated_full_us = 900.0;
    double governed_budget_pct = 18.0;
    int emergency_frames = 0;

    void reset(std::int32_t initial_budget_pct) {
        bypass_active = false;
        ewma_fixed_us = 320.0;
        ewma_us_per_tile = 0.25;
        estimated_full_us = 900.0;
        governed_budget_pct = static_cast<double>(std::clamp(initial_budget_pct, 5, 100));
        emergency_frames = 0;
    }

    void observe(const continuous_render_lab::FrameExecutionResult& exec, std::int64_t target_period_us, bool discontinuity) {
        if (!exec.has_completed_metrics || exec.feeder_gpu_us < 0 || exec.tile_metrics.total_tiles == 0u) {
            return;
        }
        const double fixed_us = static_cast<double>(exec.feeder_gpu_us + exec.queue_gpu_us + exec.present_gpu_us);
        ewma_fixed_us = ewma_fixed_us * 0.80 + fixed_us * 0.20;
        if (exec.tile_metrics.shaded_tiles >= 32u && exec.execute_gpu_us > 0) {
            const double sample_us_per_tile = static_cast<double>(exec.execute_gpu_us) / static_cast<double>(exec.tile_metrics.shaded_tiles);
            ewma_us_per_tile = ewma_us_per_tile * 0.78 + sample_us_per_tile * 0.22;
        }
        const double total_tiles = static_cast<double>(exec.tile_metrics.total_tiles);
        estimated_full_us = ewma_fixed_us + ewma_us_per_tile * total_tiles;

        const double deadline_us = static_cast<double>(std::max<std::int64_t>(target_period_us, 2000));
        const double bypass_enter_us = deadline_us * 0.20;
        const double bypass_exit_us = deadline_us * 0.28;
        if (!bypass_active && estimated_full_us < bypass_enter_us) {
            bypass_active = true;
        } else if (bypass_active && estimated_full_us > bypass_exit_us) {
            bypass_active = false;
        }

        const double target_gpu_us = deadline_us * 0.58;
        if (discontinuity && estimated_full_us > target_gpu_us) {
            emergency_frames = 2;
        } else if (emergency_frames > 0) {
            emergency_frames -= 1;
        }

        if (bypass_active) {
            governed_budget_pct = 100.0;
            return;
        }

        const double exec_budget_us = std::max(target_gpu_us - ewma_fixed_us, 350.0);
        double desired_pct = std::clamp(
            (100.0 * exec_budget_us) / std::max(ewma_us_per_tile * total_tiles, 1.0),
            5.0,
            100.0);
        if (emergency_frames > 0) {
            desired_pct = std::min(desired_pct, 25.0);
        }
        const double alpha = (desired_pct < governed_budget_pct) ? 0.45 : 0.15;
        governed_budget_pct = std::clamp(governed_budget_pct * (1.0 - alpha) + desired_pct * alpha, 5.0, 100.0);
    }

    std::int32_t resolve_budget_pct(std::int32_t manual_budget_pct) const {
        if (!enabled) {
            return manual_budget_pct;
        }
        if (bypass_active) {
            return 100;
        }
        return std::clamp(static_cast<std::int32_t>(std::llround(governed_budget_pct)), 5, 100);
    }

    bool resolve_cache_reuse(bool manual_cache_reuse) const {
        if (!enabled) {
            return manual_cache_reuse;
        }
        return !bypass_active;
    }
};

struct AppContext {
    continuous_render_lab::SceneSimulation simulation;
    continuous_render_lab::TacticalRangeSimulation tactical_range;
    continuous_render_lab::FramePacer pacer;
    LoadCalibrator calibrator;
    BudgetGovernor governor;
    continuous_render_lab::Renderer* renderer = nullptr;
    RuntimeStatePublisher* publisher = nullptr;
    HWND window = nullptr;
    continuous_render_lab::SceneMode scene_mode = continuous_render_lab::SceneMode::de_dust2;
    continuous_render_lab::DiagnosticView view = continuous_render_lab::DiagnosticView::tiles_4d;
    continuous_render_lab::TileShape tile_shape = continuous_render_lab::TileShape::square_16x16;
    continuous_render_lab::LoadKind load_kind = continuous_render_lab::LoadKind::alu;
    std::int32_t tile_budget_pct = 18;
    std::int32_t stress_level = 0;
    std::int32_t load_pct = 0;
    std::int32_t fixed_dt_us = 0;
    std::int32_t pending_step_frames = 0;
    std::uint32_t pending_capture_tag = 0;
    std::int32_t resize_count = 0;
    bool coarse_blur_enabled = true;
    bool leading_edge_enabled = true;
    bool cache_reuse_enabled = true;
    bool tile_grid_enabled = false;
    bool pbr_enabled = true;
    bool light_inval_enabled = true;
    bool decoupled_light_enabled = true;
    bool anchor_reproj_enabled = true;
    bool per_tile_pub_enabled = true;
    bool pixel_budget_enabled = true;
    bool time_anchor_enabled = true;
    bool persistent_sched_enabled = true;
    std::int32_t scene_density = 0;
    bool half_res_baseline_enabled = false;
    bool async_present_enabled = false;
    bool range_ads_hold = false;
    bool range_ads_cli = false;
    bool jump_trigger_pending = false;
    std::uint32_t cli_player_input_mask = 0u;
    std::int64_t async_paint_count = 0;
    std::int64_t async_reused_presents = 0;
    double smoothed_paint_interval_us = 8333.0;
    std::chrono::steady_clock::time_point last_paint_complete_time{};
    bool has_paint_time = false;
    bool overlay_enabled = true;
    bool vsync_enabled = false;
    bool paused = false;
    bool running = true;
    bool mouse_drag_active = false;
    bool mouse_look_locked = false;
    bool raw_mouse_seen_this_frame = false;
    POINT last_mouse_pos{};
    POINT mouse_lock_center_screen{};
    float accumulated_mouse_dx = 0.0f;
    float accumulated_mouse_dy = 0.0f;
};

void apply_mouse_clip_and_center(AppContext& app) {
    if (!app.window) return;
    RECT rect{};
    if (!GetClientRect(app.window, &rect)) return;
    POINT tl{rect.left, rect.top};
    POINT br{rect.right, rect.bottom};
    ClientToScreen(app.window, &tl);
    ClientToScreen(app.window, &br);
    RECT clip{tl.x, tl.y, br.x, br.y};
    ClipCursor(&clip);
    app.mouse_lock_center_screen = POINT{(tl.x + br.x) / 2, (tl.y + br.y) / 2};
    SetCursorPos(app.mouse_lock_center_screen.x, app.mouse_lock_center_screen.y);
}

void set_mouse_look(AppContext& app, bool enabled) {
    if (app.mouse_drag_active) {
        app.mouse_drag_active = false;
        ReleaseCapture();
    }
    if (app.mouse_look_locked == enabled) {
        if (enabled) {
            apply_mouse_clip_and_center(app);
        } else {
            ClipCursor(nullptr);
            while (ShowCursor(TRUE) < 0) {}
        }
        return;
    }
    app.mouse_look_locked = enabled;
    app.raw_mouse_seen_this_frame = false;
    app.accumulated_mouse_dx = 0.0f;
    app.accumulated_mouse_dy = 0.0f;
    if (enabled) {
        while (ShowCursor(FALSE) >= 0) {}
        SetFocus(app.window);
        apply_mouse_clip_and_center(app);
    } else {
        app.range_ads_hold = false;
        ClipCursor(nullptr);
        while (ShowCursor(TRUE) < 0) {}
    }
}

bool is_tactical_world(continuous_render_lab::SceneMode mode) {
    return mode == continuous_render_lab::SceneMode::tactical_range
        || mode == continuous_render_lab::SceneMode::de_dust2;
}

void reset_active_scene(AppContext& app) {
    app.cli_player_input_mask = 0u;
    app.range_ads_hold = false;
    app.range_ads_cli = false;
    app.simulation.set_scripted_pose_override(false);
    if (app.scene_mode == continuous_render_lab::SceneMode::tactical_range) {
        app.simulation.reset_for_tactical_range();
        app.tactical_range.reset();
        app.tactical_range.sync_player_spawn(
            app.simulation.manual_camera_position(),
            app.simulation.manual_yaw_radians(),
            app.simulation.manual_pitch_radians(),
            false);
        app.simulation.set_manual_camera_position(app.tactical_range.player_camera_position());
    } else if (app.scene_mode == continuous_render_lab::SceneMode::de_dust2 && app.renderer && app.renderer->dust2_map().loaded) {
        const auto& d2 = app.renderer->dust2_map();
        app.simulation.reset_for_dust2(d2.spawn_pos, d2.spawn_yaw, d2.world_min, d2.world_max);
        app.tactical_range.reset();
        app.tactical_range.sync_player_spawn(
            app.simulation.manual_camera_position(),
            app.simulation.manual_yaw_radians(),
            app.simulation.manual_pitch_radians(),
            true);
        app.simulation.set_manual_camera_position(app.tactical_range.player_camera_position());
    } else {
        app.simulation.set_external_position_control(false);
        app.simulation.set_range_camera_modifiers(60.0f * 3.1415926535f / 180.0f, 0.0f, 0.0f, false);
        app.simulation.reset();
    }
    if (app.renderer) {
        app.renderer->invalidate_cache();
    }
}

void write_hud_line(char dst[64], const char* text) {
    std::memset(dst, ' ', 64);
    for (std::size_t i = 0; i < 64 && text[i] != '\0'; ++i) {
        char ch = text[i];
        if (ch >= 'a' && ch <= 'z') {
            ch = static_cast<char>(ch - 'a' + 'A');
        }
        dst[i] = ch;
    }
}

const char* direction_label(std::int32_t dir_idx) {
    switch (dir_idx) {
        case 1: return "RIGHT";
        case 2: return "LEFT";
        case 3: return "UP";
        case 4: return "DOWN";
        case 5: return "FWD-FOE";
        default: return "STILL";
    }
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    auto* app = reinterpret_cast<AppContext*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    if (!app) {
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }

    switch (msg) {
        case WM_CLOSE:
            set_mouse_look(*app, false);
            app->running = false;
            return 0;
        case WM_DESTROY:
            set_mouse_look(*app, false);
            app->running = false;
            PostQuitMessage(0);
            return 0;
        case WM_KILLFOCUS:
            set_mouse_look(*app, false);
            app->mouse_drag_active = false;
            app->range_ads_hold = false;
            return 0;
        case WM_ACTIVATE:
            if (LOWORD(wparam) == WA_INACTIVE) {
                set_mouse_look(*app, false);
                app->mouse_drag_active = false;
                app->range_ads_hold = false;
            }
            return 0;
        case WM_MOVE:
            if (app->mouse_look_locked) {
                apply_mouse_clip_and_center(*app);
            }
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lparam);
            mmi->ptMaxTrackSize.x = 4200;
            mmi->ptMaxTrackSize.y = 2400;
            return 0;
        }
        case WM_SIZE:
            if (wparam != SIZE_MINIMIZED && app->renderer) {
                const UINT w = LOWORD(lparam);
                const UINT h = HIWORD(lparam);
                if (w >= 160u && h >= 120u) {
                    app->renderer->resize(w, h);
                    app->resize_count += 1;
                    app->calibrator.calibrated = false;
                    if (app->load_pct > 0) {
                        app->calibrator.start(app->load_kind);
                    }
                    if (app->publisher) {
                        app->publisher->record_event(continuous_render_lab::RuntimeEventType::swap_chain_resized, 0, static_cast<std::int32_t>(w));
                    }
                    if (app->mouse_look_locked) {
                        apply_mouse_clip_and_center(*app);
                    }
                }
            }
            return 0;
        case WM_LBUTTONDOWN:
            if (!app->mouse_look_locked) {
                set_mouse_look(*app, true);
            } else if (is_tactical_world(app->scene_mode)) {
                app->tactical_range.request_fire();
            }
            return 0;
        case WM_LBUTTONUP:
            if (app->mouse_drag_active) {
                app->mouse_drag_active = false;
                ReleaseCapture();
            }
            return 0;
        case WM_RBUTTONDOWN:
            if (is_tactical_world(app->scene_mode)) {
                if (!app->mouse_look_locked) {
                    set_mouse_look(*app, true);
                }
                app->range_ads_hold = true;
            } else {
                set_mouse_look(*app, !app->mouse_look_locked);
            }
            return 0;
        case WM_RBUTTONUP:
            if (is_tactical_world(app->scene_mode)) {
                app->range_ads_hold = false;
            }
            return 0;
        case WM_MOUSEMOVE:
            if (app->mouse_look_locked) {
                POINT cur{};
                if (GetCursorPos(&cur)) {
                    const int dx = cur.x - app->mouse_lock_center_screen.x;
                    const int dy = cur.y - app->mouse_lock_center_screen.y;
                    if (dx != 0 || dy != 0) {
                        if (!app->raw_mouse_seen_this_frame) {
                            app->accumulated_mouse_dx += static_cast<float>(dx);
                            app->accumulated_mouse_dy += static_cast<float>(dy);
                        }
                        SetCursorPos(app->mouse_lock_center_screen.x, app->mouse_lock_center_screen.y);
                    }
                }
            } else if (app->mouse_drag_active) {
                const POINT cur{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
                app->accumulated_mouse_dx += static_cast<float>(cur.x - app->last_mouse_pos.x);
                app->accumulated_mouse_dy += static_cast<float>(cur.y - app->last_mouse_pos.y);
                app->last_mouse_pos = cur;
            }
            return 0;
        case WM_INPUT: {
            UINT size = 0;
            GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER));
            if (size > 0 && size <= 128u) {
                alignas(8) std::uint8_t buffer[128]{};
                if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, buffer, &size, sizeof(RAWINPUTHEADER)) == size) {
                    const auto* raw = reinterpret_cast<const RAWINPUT*>(buffer);
                    if (raw->header.dwType == RIM_TYPEMOUSE
                        && app->mouse_look_locked
                        && (raw->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0) {
                        app->accumulated_mouse_dx += static_cast<float>(raw->data.mouse.lLastX);
                        app->accumulated_mouse_dy += static_cast<float>(raw->data.mouse.lLastY);
                        app->raw_mouse_seen_this_frame = true;
                    }
                }
            }
            return 0;
        }
        case WM_KEYDOWN: {
            if (wparam == VK_ESCAPE) {
                set_mouse_look(*app, false);
                return 0;
            }
            if (wparam == VK_SPACE) {
                const bool tactical_manual = is_tactical_world(app->scene_mode)
                    && app->simulation.scenario() == continuous_render_lab::DemoScenario::manual;
                if (tactical_manual) {
                    app->jump_trigger_pending = true;
                } else {
                    app->simulation.toggle_motion_demo();
                    if (app->renderer) app->renderer->invalidate_cache();
                }
                return 0;
            }
            if (wparam >= '1' && wparam <= '8') {
                app->simulation.set_scenario(static_cast<continuous_render_lab::DemoScenario>(wparam - '1'));
                if (app->renderer) app->renderer->invalidate_cache();
                return 0;
            }
            if (wparam == 'T' || wparam == 'V') {
                app->tile_grid_enabled = true;
                app->view = static_cast<continuous_render_lab::DiagnosticView>((static_cast<int>(app->view) + 1) % 4);
                return 0;
            }
            if (wparam == 'G') {
                app->tile_grid_enabled = !app->tile_grid_enabled;
                return 0;
            }
            if (wparam == 'J') {
                app->pbr_enabled = !app->pbr_enabled;
                if (app->renderer) app->renderer->invalidate_cache();
                return 0;
            }
            if (wparam == 'I') {
                app->light_inval_enabled = !app->light_inval_enabled;
                return 0;
            }
            if (wparam == 'Y') {
                app->decoupled_light_enabled = !app->decoupled_light_enabled;
                if (app->renderer) app->renderer->invalidate_cache();
                return 0;
            }
            if (wparam == 'X') {
                app->anchor_reproj_enabled = !app->anchor_reproj_enabled;
                if (app->renderer) app->renderer->invalidate_cache();
                return 0;
            }
            if (wparam == 'N') {
                app->async_present_enabled = !app->async_present_enabled;
                app->async_paint_count = 0;
                app->async_reused_presents = 0;
                app->has_paint_time = false;
                if (app->renderer) app->renderer->invalidate_cache();
                return 0;
            }
            if (wparam == VK_TAB) {
                app->tile_shape = static_cast<continuous_render_lab::TileShape>((static_cast<int>(app->tile_shape) + 1) % 8);
                if (app->renderer) app->renderer->invalidate_cache();
                return 0;
            }
            if (wparam == 'B') {
                static constexpr std::int32_t k_budgets[6] = {18, 25, 10, 5, 50, 100};
                int idx = 0;
                for (int i = 0; i < 6; ++i) {
                    if (k_budgets[i] == app->tile_budget_pct) {
                        idx = (i + 1) % 6;
                        break;
                    }
                }
                app->tile_budget_pct = k_budgets[idx];
                return 0;
            }
            if (wparam == 'L') {
                app->leading_edge_enabled = !app->leading_edge_enabled;
                return 0;
            }
            if (wparam == 'F') {
                app->coarse_blur_enabled = !app->coarse_blur_enabled;
                return 0;
            }
            if (wparam == 'U') {
                app->cache_reuse_enabled = !app->cache_reuse_enabled;
                if (app->renderer) app->renderer->invalidate_cache();
                return 0;
            }
            if (wparam == 'H') {
                app->governor.enabled = !app->governor.enabled;
                if (app->governor.enabled) {
                    app->governor.reset(app->tile_budget_pct);
                }
                return 0;
            }
            if (wparam == 'C') {
                app->simulation.trigger_camera_cut();
                if (app->renderer) app->renderer->invalidate_cache();
                return 0;
            }
            if (wparam == 'K') {
                app->load_kind = (app->load_kind == continuous_render_lab::LoadKind::alu)
                    ? continuous_render_lab::LoadKind::ray_bw
                    : continuous_render_lab::LoadKind::alu;
                app->calibrator.start(app->load_kind);
                return 0;
            }
            if (wparam == VK_F1 || wparam == VK_F2 || wparam == VK_F3 || wparam == VK_F4 || wparam == VK_F5) {
                static constexpr std::int32_t k_presets[5] = {1, 25, 50, 99, 150};
                app->load_pct = k_presets[wparam - VK_F1];
                if (!app->calibrator.calibrated && !app->calibrator.active) {
                    app->calibrator.start(app->load_kind);
                }
                return 0;
            }
            if (wparam == VK_F6) {
                const bool has_dust2 = app->renderer && app->renderer->dust2_map().loaded;
                if (app->scene_mode == continuous_render_lab::SceneMode::de_dust2) {
                    app->scene_mode = continuous_render_lab::SceneMode::tactical_range;
                } else if (app->scene_mode == continuous_render_lab::SceneMode::tactical_range) {
                    app->scene_mode = continuous_render_lab::SceneMode::sdf_corridor;
                } else {
                    app->scene_mode = has_dust2
                        ? continuous_render_lab::SceneMode::de_dust2
                        : continuous_render_lab::SceneMode::tactical_range;
                }
                reset_active_scene(*app);
                return 0;
            }
            if (wparam == VK_F9) {
                app->tactical_range.reload_lua_scripts();
                return 0;
            }
            if (wparam == 'O') {
                app->overlay_enabled = !app->overlay_enabled;
                return 0;
            }
            if (wparam == 'P') {
                app->paused = !app->paused;
                return 0;
            }
            if (wparam == 'R') {
                const bool shift_down = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                if (is_tactical_world(app->scene_mode) && !shift_down) {
                    app->tactical_range.request_reload();
                } else {
                    reset_active_scene(*app);
                }
                return 0;
            }
            if (wparam == 'M') {
                set_mouse_look(*app, !app->mouse_look_locked);
                return 0;
            }
            if (wparam == VK_OEM_MINUS) {
                app->stress_level = std::max(0, app->stress_level - 4);
                return 0;
            }
            if (wparam == VK_OEM_PLUS) {
                app->stress_level = std::min(continuous_render_lab::max_stress_level, app->stress_level + 4);
                return 0;
            }
            return 0;
        }
        case continuous_render_lab::control_message: {
            const auto cmd = static_cast<continuous_render_lab::ControlCommand>(wparam);
            const auto val = static_cast<std::int32_t>(lparam);
            switch (cmd) {
                case continuous_render_lab::ControlCommand::scene_pause:
                    app->paused = true;
                    break;
                case continuous_render_lab::ControlCommand::scene_resume:
                    app->paused = false;
                    break;
                case continuous_render_lab::ControlCommand::scene_reset:
                    reset_active_scene(*app);
                    break;
                case continuous_render_lab::ControlCommand::toggle_motion_demo:
                    app->simulation.toggle_motion_demo();
                    if (app->renderer) app->renderer->invalidate_cache();
                    break;
                case continuous_render_lab::ControlCommand::set_scenario: {
                    const auto next_scen = static_cast<continuous_render_lab::DemoScenario>(std::clamp(val, 0, 8));
                    app->simulation.set_scenario(next_scen);
                    if (next_scen == continuous_render_lab::DemoScenario::manual && is_tactical_world(app->scene_mode)) {
                        app->tactical_range.sync_player_spawn(
                            app->simulation.manual_camera_position(),
                            app->simulation.manual_yaw_radians(),
                            app->simulation.manual_pitch_radians(),
                            app->scene_mode == continuous_render_lab::SceneMode::de_dust2);
                        app->simulation.set_manual_camera_position(app->tactical_range.player_camera_position());
                    }
                    if (app->renderer) app->renderer->invalidate_cache();
                    break;
                }
                case continuous_render_lab::ControlCommand::set_diagnostic_view:
                    app->view = static_cast<continuous_render_lab::DiagnosticView>(std::clamp(val, 0, 3));
                    break;
                case continuous_render_lab::ControlCommand::set_tile_shape:
                    app->tile_shape = static_cast<continuous_render_lab::TileShape>(std::clamp(val, 0, 7));
                    if (app->renderer) app->renderer->invalidate_cache();
                    break;
                case continuous_render_lab::ControlCommand::set_tile_budget_pct:
                    app->tile_budget_pct = std::clamp(val, 1, 100);
                    break;
                case continuous_render_lab::ControlCommand::set_coarse_blur:
                    app->coarse_blur_enabled = (val != 0);
                    break;
                case continuous_render_lab::ControlCommand::set_leading_edge_mode:
                    app->leading_edge_enabled = (val != 0);
                    break;
                case continuous_render_lab::ControlCommand::set_cache_reuse:
                    app->cache_reuse_enabled = (val != 0);
                    if (app->renderer) app->renderer->invalidate_cache();
                    break;
                case continuous_render_lab::ControlCommand::set_tile_grid:
                    app->tile_grid_enabled = (val != 0);
                    break;
                case continuous_render_lab::ControlCommand::set_pbr_enabled:
                    app->pbr_enabled = (val != 0);
                    if (app->renderer) app->renderer->invalidate_cache();
                    break;
                case continuous_render_lab::ControlCommand::set_light_inval:
                    app->light_inval_enabled = (val != 0);
                    break;
                case continuous_render_lab::ControlCommand::set_decoupled_light:
                    app->decoupled_light_enabled = (val != 0);
                    if (app->renderer) app->renderer->invalidate_cache();
                    break;
                case continuous_render_lab::ControlCommand::set_anchor_reproj:
                    app->anchor_reproj_enabled = (val != 0);
                    if (app->renderer) app->renderer->invalidate_cache();
                    break;
                case continuous_render_lab::ControlCommand::set_async_present:
                    app->async_present_enabled = (val != 0);
                    app->async_paint_count = 0;
                    app->async_reused_presents = 0;
                    app->has_paint_time = false;
                    if (app->renderer) app->renderer->invalidate_cache();
                    break;
                case continuous_render_lab::ControlCommand::set_governor:
                    app->governor.enabled = (val != 0);
                    if (app->governor.enabled) {
                        app->governor.reset(app->tile_budget_pct);
                    }
                    break;
                case continuous_render_lab::ControlCommand::trigger_cut:
                    app->simulation.trigger_camera_cut();
                    if (app->renderer) app->renderer->invalidate_cache();
                    break;
                case continuous_render_lab::ControlCommand::set_stress_level:
                    app->load_pct = 0;
                    app->stress_level = std::clamp(val, 0, continuous_render_lab::max_stress_level);
                    break;
                case continuous_render_lab::ControlCommand::set_load_pct:
                    app->load_pct = std::clamp(val, 0, 300);
                    if (app->load_pct > 0 && !app->calibrator.calibrated && !app->calibrator.active) {
                        app->calibrator.start(app->load_kind);
                    }
                    break;
                case continuous_render_lab::ControlCommand::set_load_kind:
                    app->load_kind = static_cast<continuous_render_lab::LoadKind>(std::clamp(val, 0, 1));
                    app->calibrator.start(app->load_kind);
                    break;
                case continuous_render_lab::ControlCommand::calibrate_load:
                    app->calibrator.start(app->load_kind);
                    break;
                case continuous_render_lab::ControlCommand::resize_window: {
                    const int target_w = std::clamp((val >> 16) & 0xFFFF, 320, 3840);
                    const int target_h = std::clamp(val & 0xFFFF, 240, 2160);
                    RECT r{0, 0, target_w, target_h};
                    AdjustWindowRect(&r, static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE)), FALSE);
                    SetWindowPos(hwnd, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
                    break;
                }
                case continuous_render_lab::ControlCommand::set_overlay_enabled:
                    app->overlay_enabled = (val != 0);
                    break;
                case continuous_render_lab::ControlCommand::set_vsync_enabled:
                    app->vsync_enabled = (val != 0);
                    break;
                case continuous_render_lab::ControlCommand::set_pacer_mode:
                    app->pacer.set_mode(static_cast<continuous_render_lab::PacerMode>(std::clamp(val, 0, 2)));
                    break;
                case continuous_render_lab::ControlCommand::set_target_fps:
                    app->pacer.set_target_fps(std::clamp(val, 0, continuous_render_lab::max_target_fps), hwnd);
                    break;
                case continuous_render_lab::ControlCommand::set_fixed_dt_us:
                    app->fixed_dt_us = std::clamp(val, 0, 100000);
                    break;
                case continuous_render_lab::ControlCommand::step_frames:
                    app->pending_step_frames = std::max(0, app->pending_step_frames + std::clamp(val, 1, 10000));
                    break;
                case continuous_render_lab::ControlCommand::capture_frame:
                    app->pending_capture_tag = static_cast<std::uint32_t>(std::max(val, 1));
                    break;
                case continuous_render_lab::ControlCommand::set_scene_mode: {
                    continuous_render_lab::SceneMode next_mode = continuous_render_lab::SceneMode::tactical_range;
                    if (val == 1) {
                        next_mode = continuous_render_lab::SceneMode::sdf_corridor;
                    } else if (val == 2) {
                        next_mode = (app->renderer && app->renderer->dust2_map().loaded)
                            ? continuous_render_lab::SceneMode::de_dust2
                            : continuous_render_lab::SceneMode::tactical_range;
                    }
                    if (app->scene_mode != next_mode) {
                        app->scene_mode = next_mode;
                        reset_active_scene(*app);
                    }
                    break;
                }
                case continuous_render_lab::ControlCommand::range_fire:
                    app->tactical_range.request_fire();
                    break;
                case continuous_render_lab::ControlCommand::range_reload:
                    app->tactical_range.request_reload();
                    break;
                case continuous_render_lab::ControlCommand::range_ads:
                    app->range_ads_cli = (val != 0);
                    break;
                case continuous_render_lab::ControlCommand::reload_lua:
                    app->tactical_range.reload_lua_scripts();
                    break;
                case continuous_render_lab::ControlCommand::set_per_tile_pub:
                    app->per_tile_pub_enabled = (val != 0);
                    if (app->renderer) app->renderer->invalidate_cache();
                    break;
                case continuous_render_lab::ControlCommand::set_pixel_budget:
                    app->pixel_budget_enabled = (val != 0);
                    break;
                case continuous_render_lab::ControlCommand::set_time_anchor:
                    app->time_anchor_enabled = (val != 0);
                    if (app->renderer) app->renderer->invalidate_cache();
                    break;
                case continuous_render_lab::ControlCommand::set_persistent_sched:
                    app->persistent_sched_enabled = (val != 0);
                    break;
                case continuous_render_lab::ControlCommand::step_capture: {
                    const std::int32_t frames = std::clamp((val >> 16) & 0x7FFF, 1, 30000);
                    const std::uint32_t tag = static_cast<std::uint32_t>(std::max(val & 0xFFFF, 1));
                    app->pending_step_frames = std::max(0, app->pending_step_frames + frames);
                    app->pending_capture_tag = tag;
                    break;
                }
                case continuous_render_lab::ControlCommand::set_scene_density:
                    app->scene_density = (val != 0) ? 1 : 0;
                    app->tactical_range.set_scene_density(app->scene_density != 0);
                    if (app->renderer) app->renderer->invalidate_cache();
                    break;
                case continuous_render_lab::ControlCommand::set_half_res_baseline:
                    app->half_res_baseline_enabled = (val != 0);
                    if (app->renderer) app->renderer->invalidate_cache();
                    break;
                case continuous_render_lab::ControlCommand::set_player_test_input:
                    app->cli_player_input_mask = static_cast<std::uint32_t>(val) & 0x7Fu;
                    break;
                case continuous_render_lab::ControlCommand::emit_range_event:
                    if (val == 1) app->tactical_range.emit_named_event("weapon.fire_requested");
                    else if (val == 2) app->tactical_range.emit_named_event("weapon.reload_requested");
                    else if (val == 3) app->tactical_range.emit_named_event("target.force_reset");
                    else if (val == 4) app->tactical_range.emit_named_event("range.reset");
                    else if (val == 5) app->tactical_range.emit_named_event("player.jump");
                    break;
            }
            if (app->publisher) {
                app->publisher->record_event(continuous_render_lab::RuntimeEventType::config_updated, static_cast<std::int32_t>(cmd), val);
            }
            return 0;
        }
        default:
            return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
}

std::filesystem::path capture_file_path(std::uint32_t tag) {
    wchar_t exe_path[32768]{};
    GetModuleFileNameW(nullptr, exe_path, static_cast<DWORD>(std::size(exe_path)));
    const std::filesystem::path dir = std::filesystem::path(exe_path).parent_path() / L"captures";
    std::filesystem::create_directories(dir);
    return dir / (L"capture_" + std::to_wstring(tag) + L".ppm");
}

}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show_command) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = window_proc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = continuous_render_lab::window_class_name;
    if (!RegisterClassExW(&wc)) {
        return 1;
    }

    AppContext app{};
    RECT desired{0, 0, 1280, 720};
    AdjustWindowRect(&desired, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowExW(
        0,
        continuous_render_lab::window_class_name,
        L"Continuous Render Lab - 4D Tile uArch Demo (Click: Mouse Lock | ESC: Unlock | WASD: Move | TAB: Shapes | B: Budget)",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        desired.right - desired.left,
        desired.bottom - desired.top,
        nullptr,
        nullptr,
        instance,
        &app);
    if (!hwnd) {
        return 1;
    }
    app.window = hwnd;

    RAWINPUTDEVICE rid{};
    rid.usUsagePage = 0x01;
    rid.usUsage = 0x02;
    rid.hwndTarget = hwnd;
    RegisterRawInputDevices(&rid, 1, sizeof(rid));

    ShowWindow(hwnd, show_command == SW_HIDE ? SW_SHOWNORMAL : show_command);
    UpdateWindow(hwnd);

    try {
        continuous_render_lab::Renderer renderer(hwnd);
        app.renderer = &renderer;
        {
            const auto& meta = renderer.range_geometry_meta();
            app.tactical_range.set_hero_pistol_geometry_meta(
                meta.hero_pistol_gltf_loaded,
                meta.pistol_slide_offset,
                meta.pistol_hammer_offset,
                meta.pistol_trigger_offset,
                meta.pistol_magazine_offset,
                meta.pistol_muzzle_offset,
                meta.pistol_eject_offset,
                meta.pistol_ads_sight_y);
            const auto& d2 = renderer.dust2_map();
            if (d2.loaded) {
                app.tactical_range.set_dust2_collision_mesh(d2.vertices, d2.indices, d2.lod0_total_index_count);
                app.scene_mode = continuous_render_lab::SceneMode::de_dust2;
            } else {
                app.scene_mode = continuous_render_lab::SceneMode::tactical_range;
            }
            reset_active_scene(app);
        }
        RuntimeStatePublisher publisher(
            renderer.allow_tearing_enabled(),
            renderer.waitable_swap_chain_enabled(),
            renderer.gpu_timing_available());
        app.renderer = &renderer;
        app.publisher = &publisher;
        app.pacer.refresh_display_timing(hwnd);
        publisher.update_dust2_telemetry(renderer.dust2_map().loaded, renderer.dust2_octree_telemetry());
        publisher.update_config(
            app.scene_mode, app.simulation.scenario(), app.view, app.tile_shape, app.tile_budget_pct,
            app.coarse_blur_enabled, app.leading_edge_enabled, app.cache_reuse_enabled, app.tile_grid_enabled,
            app.pbr_enabled, app.light_inval_enabled, app.decoupled_light_enabled, app.anchor_reproj_enabled,
            app.per_tile_pub_enabled, app.pixel_budget_enabled, app.time_anchor_enabled, app.persistent_sched_enabled,
            renderer.anchor_vram_bytes(), 0u, renderer.cancelled_paint_jobs(), app.scene_density,
            app.half_res_baseline_enabled, app.async_present_enabled, 0, 0, 0,
            app.governor.enabled, app.governor.bypass_active, app.tile_budget_pct, 0,
            app.stress_level, app.load_pct, app.load_kind, app.calibrator.calibrated, app.calibrator.active, 0u, 0, 0,
            app.overlay_enabled, app.vsync_enabled, app.pacer.mode(), app.pacer.target_fps_override(),
            app.pacer.target_period_us(), app.fixed_dt_us, renderer.directory_sram_bytes(app.tile_shape));

        continuous_render_lab::HudOverlayState hud{};
        hud.max_graph_ms = 20.0f;
        hud.target_frame_ms = app.pacer.target_frame_ms();

        auto last_tick = std::chrono::steady_clock::now();
        auto last_hud_text_update = last_tick;
        std::int64_t smoothed_interval_us = app.pacer.target_period_us();
        std::int64_t frame_id = 0;

        auto pump_messages = [&]() {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) {
                    app.running = false;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        };

        while (app.running) {
            if (!app.calibrator.active) {
                app.pacer.wait_for_input_window(1200, pump_messages, app.running);
            }
            pump_messages();
            if (!app.running) break;

            renderer.wait_for_frame_slot();
            pump_messages();
            if (!app.running) break;

            const auto now = std::chrono::steady_clock::now();
            const std::int64_t raw_dt_us = std::chrono::duration_cast<std::chrono::microseconds>(now - last_tick).count();
            last_tick = now;

            double step_dt = std::clamp(static_cast<double>(raw_dt_us) * 1e-6, 0.0005, 0.05);
            bool effective_paused = app.paused;
            bool did_step = false;
            if (app.pending_step_frames > 0) {
                effective_paused = false;
                did_step = true;
                app.pending_step_frames -= 1;
            }
            if (app.fixed_dt_us > 0) {
                step_dt = static_cast<double>(app.fixed_dt_us) * 1e-6;
            }

            continuous_render_lab::ManualCameraInput input{};
            if (GetForegroundWindow() == hwnd) {
                if (GetAsyncKeyState('W') & 0x8000) input.forward_axis += 1.0f;
                if (GetAsyncKeyState('S') & 0x8000) input.forward_axis -= 1.0f;
                if (GetAsyncKeyState('D') & 0x8000) input.right_axis += 1.0f;
                if (GetAsyncKeyState('A') & 0x8000) input.right_axis -= 1.0f;
                if (GetAsyncKeyState('E') & 0x8000) input.vertical_axis += 1.0f;
                if (GetAsyncKeyState('Q') & 0x8000) input.vertical_axis -= 1.0f;
                if (GetAsyncKeyState(VK_RIGHT) & 0x8000) input.yaw_axis += 1.0f;
                if (GetAsyncKeyState(VK_LEFT) & 0x8000) input.yaw_axis -= 1.0f;
                if (GetAsyncKeyState(VK_UP) & 0x8000) input.pitch_axis += 1.0f;
                if (GetAsyncKeyState(VK_DOWN) & 0x8000) input.pitch_axis -= 1.0f;
                input.sprint_held = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
                input.crouch_held = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            }
            input.jump_pressed = app.jump_trigger_pending;
            app.jump_trigger_pending = false;
            if ((app.cli_player_input_mask & 1u) != 0u) input.forward_axis += 1.0f;
            if ((app.cli_player_input_mask & 2u) != 0u) input.forward_axis -= 1.0f;
            if ((app.cli_player_input_mask & 4u) != 0u) input.right_axis += 1.0f;
            if ((app.cli_player_input_mask & 8u) != 0u) input.right_axis -= 1.0f;
            if ((app.cli_player_input_mask & 16u) != 0u) input.jump_pressed = true;
            if ((app.cli_player_input_mask & 32u) != 0u) input.crouch_held = true;
            if ((app.cli_player_input_mask & 64u) != 0u) input.sprint_held = true;
            input.mouse_delta_x_px = app.accumulated_mouse_dx;
            input.mouse_delta_y_px = app.accumulated_mouse_dy;
            app.accumulated_mouse_dx = 0.0f;
            app.accumulated_mouse_dy = 0.0f;
            app.raw_mouse_seen_this_frame = false;

            const bool in_dust2 = (app.scene_mode == continuous_render_lab::SceneMode::de_dust2 && renderer.dust2_map().loaded);
            const bool in_tactical = is_tactical_world(app.scene_mode);
            if (app.simulation.take_manual_control_if_needed(input)) {
                if (in_tactical) {
                    app.tactical_range.sync_player_spawn(
                        app.simulation.manual_camera_position(),
                        app.simulation.manual_yaw_radians(),
                        app.simulation.manual_pitch_radians(),
                        in_dust2);
                    app.simulation.set_manual_camera_position(app.tactical_range.player_camera_position());
                }
                renderer.invalidate_cache();
            }

            const bool lua_player_physics_active = in_tactical
                && app.simulation.scenario() == continuous_render_lab::DemoScenario::manual;
            app.simulation.set_external_position_control(lua_player_physics_active);

            if (in_tactical) {
                app.tactical_range.set_ads_requested(app.range_ads_hold || app.range_ads_cli);
                app.simulation.set_range_camera_modifiers(
                    app.tactical_range.current_vertical_fov_radians(),
                    app.tactical_range.camera_recoil_pitch_radians(),
                    app.tactical_range.camera_recoil_yaw_radians(),
                    !in_dust2);
            } else {
                app.simulation.set_range_camera_modifiers(60.0f * 3.1415926535f / 180.0f, 0.0f, 0.0f, false);
            }

            app.simulation.advance(step_dt, effective_paused, input);
            if (in_dust2 && app.simulation.scenario() != continuous_render_lab::DemoScenario::manual) {
                continuous_render_lab::Float3 d2_pos{};
                float d2_yaw = 0.0f;
                float d2_pitch = 0.0f;
                continuous_render_lab::sample_dust2_scripted_pose(
                    renderer.dust2_map(),
                    app.simulation.scenario(),
                    app.simulation.time_seconds(),
                    d2_pos,
                    d2_yaw,
                    d2_pitch);
                app.simulation.set_scripted_pose_override(true, d2_pos, d2_yaw, d2_pitch);
            } else {
                app.simulation.set_scripted_pose_override(false);
            }
            if (in_tactical) {
                app.tactical_range.set_player_input(
                    input,
                    app.simulation.manual_yaw_radians(),
                    app.simulation.manual_pitch_radians(),
                    lua_player_physics_active,
                    in_dust2);
                app.tactical_range.step(step_dt, effective_paused, app.simulation.current_camera_basis());
                if (lua_player_physics_active) {
                    app.simulation.set_manual_camera_position(app.tactical_range.player_camera_position());
                }
                app.simulation.set_range_camera_modifiers(
                    app.tactical_range.current_vertical_fov_radians(),
                    app.tactical_range.camera_recoil_pitch_radians(),
                    app.tactical_range.camera_recoil_yaw_radians(),
                    !in_dust2);
            }
            frame_id += 1;
            const auto snapshot = app.simulation.capture_snapshot(frame_id);
            continuous_render_lab::TacticalRangeFrame range_frame{};
            if (in_tactical) {
                app.tactical_range.build_render_frame(snapshot.camera, snapshot.previous_camera, range_frame);
            }

            std::filesystem::path cap_path;
            const wchar_t* cap_ptr = nullptr;
            std::uint32_t active_cap_tag = 0;
            if (app.pending_capture_tag > 0u && app.pending_step_frames == 0) {
                active_cap_tag = app.pending_capture_tag;
                app.pending_capture_tag = 0u;
                cap_path = capture_file_path(active_cap_tag);
                cap_ptr = cap_path.c_str();
            }

            const std::uint32_t active_iters = app.calibrator.active
                ? app.calibrator.current_probe_iters()
                : app.calibrator.resolve_iters(app.load_pct, app.pacer.target_period_us(), app.stress_level);

            const std::int32_t effective_budget_pct = app.calibrator.active
                ? 100
                : app.governor.resolve_budget_pct(app.tile_budget_pct);
            const bool effective_cache_reuse = app.calibrator.active
                ? false
                : app.governor.resolve_cache_reuse(app.cache_reuse_enabled);

            continuous_render_lab::RenderFrameConfig cfg{};
            cfg.snapshot = snapshot;
            cfg.scene_mode = app.scene_mode;
            cfg.range_frame = in_tactical ? &range_frame : nullptr;
            cfg.tile_shape = app.tile_shape;
            cfg.diagnostic_view = app.view;
            cfg.tile_budget_pct = effective_budget_pct;
            cfg.shader_load_iters = active_iters;
            cfg.load_kind = app.load_kind;
            cfg.coarse_blur_enabled = app.calibrator.active ? false : app.coarse_blur_enabled;
            cfg.leading_edge_enabled = app.leading_edge_enabled;
            cfg.cache_reuse_enabled = effective_cache_reuse;
            cfg.tile_grid_enabled = app.tile_grid_enabled;
            cfg.pbr_enabled = app.pbr_enabled;
            cfg.light_inval_enabled = app.light_inval_enabled;
            cfg.decoupled_light_enabled = app.decoupled_light_enabled;
            cfg.anchor_reproj_enabled = app.anchor_reproj_enabled;
            cfg.per_tile_pub_enabled = app.per_tile_pub_enabled;
            cfg.pixel_budget_enabled = app.pixel_budget_enabled;
            cfg.time_anchor_enabled = app.time_anchor_enabled;
            cfg.persistent_sched_enabled = app.persistent_sched_enabled;
            cfg.async_present_enabled = app.calibrator.active ? false : app.async_present_enabled;
            cfg.freeze_cache_update = app.paused && !did_step && !app.calibrator.active;
            cfg.half_res_baseline_enabled = app.calibrator.active ? false : app.half_res_baseline_enabled;
            cfg.overlay_enabled = app.overlay_enabled;
            cfg.vsync_enabled = app.vsync_enabled;
            cfg.hud = &hud;
            cfg.capture_output_path = cap_ptr;

            const continuous_render_lab::PacerMode saved_pacer_mode = app.pacer.mode();
            if (app.calibrator.active && saved_pacer_mode != continuous_render_lab::PacerMode::unlocked) {
                app.pacer.set_mode(continuous_render_lab::PacerMode::unlocked);
            }
            const auto exec = renderer.render_and_present(cfg, app.pacer);
            if (app.calibrator.active && saved_pacer_mode != continuous_render_lab::PacerMode::unlocked) {
                app.pacer.set_mode(saved_pacer_mode);
            }
            if (app.calibrator.active && exec.has_completed_metrics && exec.feeder_gpu_us >= 0) {
                const std::int64_t total_us = exec.feeder_gpu_us + exec.queue_gpu_us + exec.execute_gpu_us + exec.present_gpu_us;
                app.calibrator.observe_sample(total_us);
                if (!app.calibrator.active) {
                    renderer.invalidate_cache();
                }
            } else if (!app.calibrator.active) {
                app.governor.observe(exec, app.pacer.target_period_us(), snapshot.discontinuity);
            }
            if (exec.paint_completed) {
                app.async_paint_count += 1;
                const auto paint_now = std::chrono::steady_clock::now();
                if (app.has_paint_time) {
                    const double p_dt = static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(paint_now - app.last_paint_complete_time).count());
                    app.smoothed_paint_interval_us = app.smoothed_paint_interval_us * 0.85 + std::clamp(p_dt, 500.0, 250000.0) * 0.15;
                }
                app.last_paint_complete_time = paint_now;
                app.has_paint_time = true;
            }
            if (exec.async_reused_present) {
                app.async_reused_presents += 1;
            }
            if (active_cap_tag > 0u) {
                publisher.record_capture(active_cap_tag, frame_id);
            }

            const std::int64_t interval_us = std::max<std::int64_t>(1, raw_dt_us);
            smoothed_interval_us = (smoothed_interval_us * 15 + interval_us) / 16;

            const float gpu_total_ms = exec.has_completed_metrics && exec.feeder_gpu_us >= 0
                ? static_cast<float>(exec.feeder_gpu_us + exec.queue_gpu_us + exec.execute_gpu_us + exec.present_gpu_us) * 0.001f
                : 0.0f;
            const float shaded_ratio = exec.tile_metrics.total_tiles > 0u
                ? static_cast<float>(exec.tile_metrics.shaded_tiles) / static_cast<float>(exec.tile_metrics.total_tiles)
                : 0.0f;

            hud.samples[hud.write_head] = continuous_render_lab::HudGraphSample{
                static_cast<float>(interval_us) * 0.001f,
                gpu_total_ms,
                shaded_ratio,
                0.0f};
            hud.write_head = (hud.write_head + 1u) & static_cast<std::uint32_t>(continuous_render_lab::hud_graph_sample_count - 1u);
            hud.target_frame_ms = app.pacer.target_frame_ms();

            const auto since_hud_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_hud_text_update).count();
            if (since_hud_ms >= 66 || frame_id <= 2) {
                last_hud_text_update = now;
                const double fps = smoothed_interval_us > 0 ? (1000000.0 / static_cast<double>(smoothed_interval_us)) : 0.0;
                const auto& m = exec.tile_metrics;
                const double shaded_pct = m.total_tiles > 0u ? (100.0 * m.shaded_tiles / m.total_tiles) : 0.0;
                const double cached_pct = m.total_tiles > 0u ? (100.0 * m.cached_tiles / m.total_tiles) : 0.0;
                const double starved_pct = m.total_tiles > 0u ? (100.0 * m.starved_trailing_tiles / m.total_tiles) : 0.0;
                const double sram_kb = static_cast<double>(renderer.directory_sram_bytes(app.tile_shape)) / 1024.0;
                const double amp = m.dirty_pixel_count > 0u
                    ? static_cast<double>(m.shaded_pixel_count) / static_cast<double>(m.dirty_pixel_count)
                    : 1.0;

                char line0[128]{};
                char line1[128]{};
                char line2[128]{};
                char line3[128]{};
                std::snprintf(
                    line0,
                    sizeof(line0),
                    "%.0fFPS %.2fMS  MODE:%s  DIR:%s  VIEW:%s",
                    fps,
                    static_cast<double>(smoothed_interval_us) * 0.001,
                    continuous_render_lab::scenario_name(app.simulation.scenario()),
                    direction_label(snapshot.motion_4d.active_direction_index),
                    app.tile_grid_enabled ? continuous_render_lab::diagnostic_view_name(app.view) : "CLEAN");
                std::snprintf(
                    line1,
                    sizeof(line1),
                    "TILE:%s %.0fKB  SHADE:%.1f%% CACHE:%.1f%% STARVE:%.1f%% AMP:%.2fX",
                    continuous_render_lab::tile_shape_name(app.tile_shape),
                    sram_kb,
                    shaded_pct,
                    cached_pct,
                    starved_pct,
                    amp);
                std::snprintf(
                    line2,
                    sizeof(line2),
                    "GPU F:%.2f Q:%.2f E:%.2f P:%.2fMS  ASY:%s GOV:%s LD:%d%%",
                    exec.feeder_gpu_us >= 0 ? exec.feeder_gpu_us * 0.001 : 0.0,
                    exec.queue_gpu_us >= 0 ? exec.queue_gpu_us * 0.001 : 0.0,
                    exec.execute_gpu_us >= 0 ? exec.execute_gpu_us * 0.001 : 0.0,
                    exec.present_gpu_us >= 0 ? exec.present_gpu_us * 0.001 : 0.0,
                    app.async_present_enabled ? "ON" : "OFF",
                    app.governor.enabled ? (app.governor.bypass_active ? "BYP" : "AUTO") : "MAN",
                    app.load_pct);
                if (in_dust2) {
                    const auto ecs_t = app.tactical_range.ecs_lua_telemetry();
                    const auto& d2t = renderer.dust2_octree_telemetry();
                    std::snprintf(
                        line3,
                        sizeof(line3),
                        "DUST2 AMMO:%d/%d SPD:%.1f GND:%c TRI:%uK [F6]SCN [F9]LUA",
                        range_frame.hud.ammo_in_mag,
                        range_frame.hud.ammo_reserve,
                        ecs_t.player_horizontal_speed,
                        ecs_t.player_grounded ? 'Y' : 'N',
                        d2t.submitted_triangles / 1000u);
                } else if (app.scene_mode == continuous_render_lab::SceneMode::tactical_range) {
                    const auto ecs_t = app.tactical_range.ecs_lua_telemetry();
                    std::snprintf(
                        line3,
                        sizeof(line3),
                        "RANGE AMMO:%d/%d HIT:%d SCR:%d TGT:%d LUA:%u [F6]DUST2",
                        range_frame.hud.ammo_in_mag,
                        range_frame.hud.ammo_reserve,
                        range_frame.hud.hits,
                        range_frame.hud.score,
                        range_frame.hud.targets_up,
                        ecs_t.lua_loaded_scripts);
                } else {
                    std::snprintf(
                        line3,
                        sizeof(line3),
                        "[SPC]4D [8]DYNLT [G]CLN [N]ASYNC [H]GOV [TAB]SHP [F6]RANGE");
                }
                write_hud_line(hud.lines[0], line0);
                write_hud_line(hud.lines[1], line1);
                write_hud_line(hud.lines[2], line2);
                write_hud_line(hud.lines[3], line3);
            }

            float yaw_deg = 0.0f;
            float pitch_deg = 0.0f;
            app.simulation.current_camera_angles_degrees(yaw_deg, pitch_deg);
            publisher.update_window(
                static_cast<std::int32_t>(renderer.viewport_width()),
                static_cast<std::int32_t>(renderer.viewport_height()),
                app.resize_count,
                app.pacer.nominal_refresh_hz());
            publisher.update_config(
                app.scene_mode,
                app.simulation.scenario(),
                app.view,
                app.tile_shape,
                app.tile_budget_pct,
                app.coarse_blur_enabled,
                app.leading_edge_enabled,
                app.cache_reuse_enabled,
                app.tile_grid_enabled,
                app.pbr_enabled,
                app.light_inval_enabled,
                app.decoupled_light_enabled,
                app.anchor_reproj_enabled,
                app.per_tile_pub_enabled,
                app.pixel_budget_enabled,
                app.time_anchor_enabled,
                app.persistent_sched_enabled,
                renderer.anchor_vram_bytes(),
                exec.tile_metrics.mid_paint_published_tiles,
                renderer.cancelled_paint_jobs(),
                app.scene_density,
                app.half_res_baseline_enabled,
                app.async_present_enabled,
                app.async_paint_count,
                app.async_reused_presents,
                static_cast<std::int32_t>(std::llround((app.smoothed_paint_interval_us > 1.0 ? (10000000.0 / app.smoothed_paint_interval_us) : 0.0))),
                app.governor.enabled,
                app.governor.bypass_active,
                effective_budget_pct,
                static_cast<std::int64_t>(std::llround(app.governor.estimated_full_us)),
                app.stress_level,
                app.load_pct,
                app.load_kind,
                app.calibrator.calibrated,
                app.calibrator.active,
                active_iters,
                static_cast<std::int64_t>(std::llround(app.calibrator.base_us)),
                static_cast<std::int32_t>(std::llround(app.calibrator.us_per_iter * 1000.0)),
                app.overlay_enabled,
                app.vsync_enabled,
                app.pacer.mode(),
                app.pacer.target_fps_override(),
                app.pacer.target_period_us(),
                app.fixed_dt_us,
                renderer.directory_sram_bytes(app.tile_shape));
            publisher.update_scene(
                snapshot.scene_time_seconds,
                app.paused,
                app.mouse_look_locked,
                yaw_deg,
                pitch_deg,
                snapshot.motion_4d,
                app.pending_step_frames);
            {
                const auto range_hud = in_tactical
                    ? range_frame.hud
                    : app.tactical_range.hud_snapshot(snapshot.camera);
                publisher.update_range_telemetry(range_hud, app.tactical_range.ecs_lua_telemetry());
                publisher.update_dust2_telemetry(renderer.dust2_map().loaded, renderer.dust2_octree_telemetry());
            }

            continuous_render_lab::RuntimeFrameSample sample{};
            sample.frame_id = frame_id;
            sample.present_interval_us = interval_us;
            sample.feeder_gpu_us = exec.feeder_gpu_us;
            sample.queue_gpu_us = exec.queue_gpu_us;
            sample.execute_gpu_us = exec.execute_gpu_us;
            sample.present_gpu_us = exec.present_gpu_us;
            sample.total_tiles = exec.tile_metrics.total_tiles;
            sample.cached_tiles = exec.tile_metrics.cached_tiles;
            sample.shaded_tiles = exec.tile_metrics.shaded_tiles;
            sample.coarse_tiles = exec.tile_metrics.coarse_tiles;
            sample.starved_trailing_tiles = exec.tile_metrics.starved_trailing_tiles;
            sample.evicted_deferred_tiles = exec.tile_metrics.evicted_deferred_tiles;
            sample.leading_edge_admitted = exec.tile_metrics.leading_edge_admitted;
            sample.dirty_pixel_count = exec.tile_metrics.dirty_pixel_count;
            sample.shaded_pixel_count = exec.tile_metrics.shaded_pixel_count;
            sample.mean_cache_age_x100 = exec.tile_metrics.mean_cache_age_x100;
            sample.motion_speed_milli = static_cast<std::int32_t>(snapshot.motion_4d.motion_speed * 1000.0f);
            sample.decel_boost_milli = static_cast<std::int32_t>(snapshot.motion_4d.decel_boost * 1000.0f);
            sample.lead_dir_x_milli = static_cast<std::int32_t>(snapshot.motion_4d.lead_dir_x * 1000.0f);
            sample.lead_dir_y_milli = static_cast<std::int32_t>(snapshot.motion_4d.lead_dir_y * 1000.0f);
            sample.scenario = static_cast<std::int32_t>(app.simulation.scenario());
            sample.tile_shape = static_cast<std::int32_t>(app.tile_shape);
            sample.diagnostic_view = static_cast<std::int32_t>(app.view);
            sample.missed_deadline = exec.missed_deadline ? 1 : 0;
            publisher.record_light_invalidated(exec.tile_metrics.light_invalidated_tiles);
            publisher.record_frame(sample, smoothed_interval_us);
        }
        app.renderer = nullptr;
        app.publisher = nullptr;
        renderer.flush();
    } catch (const std::exception& ex) {
        app.renderer = nullptr;
        app.publisher = nullptr;
        MessageBoxA(hwnd, ex.what(), "Continuous Render Lab Error", MB_OK | MB_ICONERROR);
        if (IsWindow(hwnd)) {
            DestroyWindow(hwnd);
        }
        continuous_render_lab::EngineJobSystem::global().shutdown();
        return 1;
    }

    if (IsWindow(hwnd)) {
        DestroyWindow(hwnd);
    }
    MSG drain{};
    while (PeekMessageW(&drain, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&drain);
        DispatchMessageW(&drain);
    }
    continuous_render_lab::EngineJobSystem::global().shutdown();
    return 0;
}
