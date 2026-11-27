#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace continuous_render_lab {

inline constexpr wchar_t window_class_name[] = L"ContinuousRenderLabWindow";
inline constexpr std::uint32_t runtime_state_version = 1;
inline constexpr std::size_t runtime_event_capacity = 64;
inline constexpr std::size_t runtime_frame_trace_capacity = 256;
inline constexpr std::size_t hud_graph_sample_count = 128;
inline constexpr std::int32_t max_stress_level = 64;
inline constexpr std::int32_t max_target_fps = 500;
inline constexpr UINT control_message = WM_APP + 1;

enum class ControlCommand : WPARAM {
    scene_pause = 1,
    scene_resume = 2,
    scene_reset = 3,
    set_scenario = 4,
    set_diagnostic_view = 5,
    set_tile_shape = 6,
    set_tile_budget_pct = 7,
    set_coarse_blur = 8,
    set_leading_edge_mode = 9,
    set_stress_level = 10,
    set_overlay_enabled = 11,
    set_vsync_enabled = 12,
    set_pacer_mode = 13,
    set_target_fps = 14,
    set_fixed_dt_us = 15,
    step_frames = 16,
    capture_frame = 17,
    toggle_motion_demo = 18,
    set_cache_reuse = 19,
    set_load_pct = 20,
    set_load_kind = 21,
    calibrate_load = 22,
    resize_window = 23,
    set_tile_grid = 24,
    set_pbr_enabled = 25,
    set_light_inval = 26,
    set_governor = 27,
    trigger_cut = 28,
    set_decoupled_light = 29,
    set_async_present = 30,
    set_anchor_reproj = 31,
    set_scene_mode = 32,
    range_fire = 33,
    range_reload = 34,
    range_ads = 35,
    reload_lua = 36,
    set_per_tile_pub = 37,
    set_pixel_budget = 38,
    set_time_anchor = 39,
    set_persistent_sched = 40,
    step_capture = 41,
    set_scene_density = 42,
    set_half_res_baseline = 43,
    set_player_test_input = 44,
    emit_range_event = 45,
};

enum class SceneMode : std::int32_t {
    tactical_range = 0,
    sdf_corridor = 1,
    de_dust2 = 2,
};

enum class LoadKind : std::int32_t {
    alu = 0,
    ray_bw = 1,
};

enum class DemoScenario : std::int32_t {
    slow_object = 0,
    full_motion_4d = 1,
    pan_right = 2,
    pan_left = 3,
    tilt_up = 4,
    tilt_down = 5,
    forward_foe = 6,
    dynamic_light = 7,
    manual = 8,
};

enum class DiagnosticView : std::int32_t {
    tiles_4d = 0,
    final_color = 1,
    priority_4d = 2,
    dims_split = 3,
};

enum class TileShape : std::int32_t {
    square_16x16 = 0,
    square_8x8 = 1,
    square_32x32 = 2,
    strip_4x16 = 3,
    strip_16x4 = 4,
    rect_8x16 = 5,
    rect_16x8 = 6,
    hier_16x16 = 7,
};

enum class PacerMode : std::int32_t {
    deadline = 0,
    vsync_only = 1,
    unlocked = 2,
};

enum class RuntimeEventType : std::int32_t {
    runtime_started = 1,
    swap_chain_resized = 2,
    runtime_stopping = 3,
    scene_paused = 4,
    scene_resumed = 5,
    scene_reset = 6,
    config_updated = 7,
};

struct TileDimensions {
    std::uint32_t width;
    std::uint32_t height;
};

inline constexpr TileDimensions tile_dimensions_for_shape(TileShape shape) {
    switch (shape) {
        case TileShape::square_8x8: return TileDimensions{8u, 8u};
        case TileShape::square_32x32: return TileDimensions{32u, 32u};
        case TileShape::strip_4x16: return TileDimensions{4u, 16u};
        case TileShape::strip_16x4: return TileDimensions{16u, 4u};
        case TileShape::rect_8x16: return TileDimensions{8u, 16u};
        case TileShape::rect_16x8: return TileDimensions{16u, 8u};
        case TileShape::hier_16x16: return TileDimensions{16u, 16u};
        case TileShape::square_16x16:
        default: return TileDimensions{16u, 16u};
    }
}

inline constexpr const char* tile_shape_name(TileShape shape) {
    switch (shape) {
        case TileShape::square_8x8: return "8x8";
        case TileShape::square_32x32: return "32x32";
        case TileShape::strip_4x16: return "4x16";
        case TileShape::strip_16x4: return "16x4";
        case TileShape::rect_8x16: return "8x16";
        case TileShape::rect_16x8: return "16x8";
        case TileShape::hier_16x16: return "16x16h";
        case TileShape::square_16x16:
        default: return "16x16";
    }
}

inline constexpr const char* scenario_name(DemoScenario scenario) {
    switch (scenario) {
        case DemoScenario::slow_object: return "slow_object";
        case DemoScenario::full_motion_4d: return "full_motion_4d";
        case DemoScenario::pan_right: return "pan_right";
        case DemoScenario::pan_left: return "pan_left";
        case DemoScenario::tilt_up: return "tilt_up";
        case DemoScenario::tilt_down: return "tilt_down";
        case DemoScenario::forward_foe: return "forward_foe";
        case DemoScenario::dynamic_light: return "dynamic_light";
        case DemoScenario::manual: return "manual";
        default: return "slow_object";
    }
}

inline constexpr const char* diagnostic_view_name(DiagnosticView view) {
    switch (view) {
        case DiagnosticView::final_color: return "final";
        case DiagnosticView::priority_4d: return "priority_4d";
        case DiagnosticView::dims_split: return "dims_split";
        case DiagnosticView::tiles_4d:
        default: return "tiles_4d";
    }
}

inline constexpr const char* load_kind_name(LoadKind kind) {
    switch (kind) {
        case LoadKind::ray_bw: return "ray_bw";
        case LoadKind::alu:
        default: return "alu";
    }
}

inline constexpr const char* pacer_mode_name(PacerMode mode) {
    switch (mode) {
        case PacerMode::vsync_only: return "vsync_only";
        case PacerMode::unlocked: return "unlocked";
        case PacerMode::deadline:
        default: return "deadline";
    }
}

inline constexpr const char* scene_mode_name(SceneMode mode) {
    switch (mode) {
        case SceneMode::sdf_corridor: return "corridor";
        case SceneMode::de_dust2: return "dust2";
        case SceneMode::tactical_range:
        default: return "range";
    }
}

struct RuntimeEvent {
    std::uint64_t seqlock_version;
    std::int32_t sequence;
    std::uint32_t timestamp_low;
    std::uint32_t timestamp_high;
    std::int32_t event_type;
    std::int32_t command;
    std::int32_t value;
};

struct RuntimeFrameSample {
    std::uint64_t seqlock_version;
    std::int64_t sequence;
    std::int64_t frame_id;
    std::int64_t present_interval_us;
    std::int64_t feeder_gpu_us;
    std::int64_t queue_gpu_us;
    std::int64_t execute_gpu_us;
    std::int64_t present_gpu_us;
    std::uint32_t total_tiles;
    std::uint32_t cached_tiles;
    std::uint32_t shaded_tiles;
    std::uint32_t coarse_tiles;
    std::uint32_t starved_trailing_tiles;
    std::uint32_t evicted_deferred_tiles;
    std::uint32_t leading_edge_admitted;
    std::uint32_t dirty_pixel_count;
    std::uint32_t shaded_pixel_count;
    std::uint32_t mean_cache_age_x100;
    std::int32_t motion_speed_milli;
    std::int32_t decel_boost_milli;
    std::int32_t lead_dir_x_milli;
    std::int32_t lead_dir_y_milli;
    std::int32_t scenario;
    std::int32_t tile_shape;
    std::int32_t diagnostic_view;
    std::int32_t missed_deadline;
};

struct RuntimeState {
    std::uint32_t version;
    std::uint32_t process_id;
    std::int32_t running;
    std::int32_t client_width;
    std::int32_t client_height;
    std::int32_t resize_count;
    std::int32_t present_count;
    std::int32_t scene_paused;
    std::int32_t mouse_look_active;
    std::int32_t scenario;
    std::int32_t diagnostic_view;
    std::int32_t tile_shape;
    std::int32_t tile_width;
    std::int32_t tile_height;
    std::int32_t tile_budget_pct;
    std::int32_t coarse_blur_enabled;
    std::int32_t leading_edge_enabled;
    std::int32_t cache_reuse_enabled;
    std::int32_t tile_grid_enabled;
    std::int32_t pbr_enabled;
    std::int32_t light_inval_enabled;
    std::int32_t decoupled_light_enabled;
    std::int32_t anchor_reproj_enabled;
    std::int32_t scene_mode;
    std::int32_t range_ammo;
    std::int32_t range_reserve;
    std::int32_t range_shots;
    std::int32_t range_hits;
    std::int32_t range_headshots;
    std::int32_t range_score;
    std::int32_t range_targets_up;
    std::uint32_t ecs_entity_count;
    std::uint32_t ecs_renderable_count;
    std::uint32_t ecs_physics_body_count;
    std::uint32_t lua_loaded_scripts;
    std::uint32_t lua_reload_count;
    std::uint32_t lua_error_count;
    std::int32_t hero_pistol_gltf_loaded;
    std::int32_t player_grounded;
    std::int32_t player_touching_wall;
    std::int32_t player_crouched;
    std::int32_t player_speed_cm_s;
    std::int32_t player_collisions;
    std::int32_t player_feet_x_mm;
    std::int32_t player_feet_y_mm;
    std::int32_t player_feet_z_mm;
    std::int32_t dust2_loaded;
    std::uint32_t dust2_octree_nodes;
    std::uint32_t dust2_culled_nodes;
    std::uint32_t dust2_submitted_tris;
    std::uint32_t dust2_total_tris;
    std::uint32_t dust2_active_lights;
    std::uint32_t dust2_active_probes;
    std::int32_t per_tile_pub_enabled;
    std::int32_t pixel_budget_enabled;
    std::int32_t time_anchor_enabled;
    std::int32_t persistent_sched_enabled;
    std::uint32_t anchor_vram_bytes;
    std::uint32_t mid_paint_published_tiles;
    std::uint64_t cancelled_paint_jobs;
    std::int32_t scene_density;
    std::int32_t half_res_baseline_enabled;
    std::int32_t async_present_enabled;
    std::int64_t async_paint_count;
    std::int64_t async_reused_presents;
    std::int32_t async_paint_hz_x10;
    std::int32_t governor_enabled;
    std::int32_t governor_bypass_active;
    std::int32_t governor_effective_budget_pct;
    std::int64_t governor_est_full_us;
    std::int32_t stress_level;
    std::int32_t load_pct;
    std::int32_t load_kind;
    std::int32_t load_calibrated;
    std::int32_t load_calibrating;
    std::uint32_t resolved_load_iters;
    std::int64_t calibrated_base_us;
    std::int32_t calibrated_us_per_kiter;
    std::int32_t overlay_enabled;
    std::int32_t vsync_enabled;
    std::int32_t pacer_mode;
    std::int32_t target_fps;
    std::int32_t fixed_dt_us;
    std::int32_t pending_step_frames;
    std::int32_t allow_tearing_enabled;
    std::int32_t waitable_swap_chain;
    std::int32_t gpu_timing_available;
    std::int32_t nominal_refresh_hz;
    std::int32_t camera_yaw_millideg;
    std::int32_t camera_pitch_millideg;
    std::int32_t lead_dir_x_milli;
    std::int32_t lead_dir_y_milli;
    std::int32_t motion_speed_milli;
    std::int32_t decel_boost_milli;
    std::int64_t scene_time_ms;
    std::int64_t target_period_us;
    std::int64_t last_present_interval_us;
    std::int64_t smoothed_present_interval_us;
    std::int64_t last_feeder_gpu_us;
    std::int64_t last_queue_gpu_us;
    std::int64_t last_execute_gpu_us;
    std::int64_t last_present_gpu_us;
    std::int64_t missed_deadline_count;
    std::uint32_t last_total_tiles;
    std::uint32_t last_cached_tiles;
    std::uint32_t last_shaded_tiles;
    std::uint32_t last_coarse_tiles;
    std::uint32_t last_starved_trailing_tiles;
    std::uint32_t last_evicted_deferred_tiles;
    std::uint32_t last_leading_edge_admitted;
    std::uint32_t last_light_invalidated_tiles;
    std::uint32_t last_dirty_pixel_count;
    std::uint32_t last_shaded_pixel_count;
    std::uint32_t last_mean_cache_age_x100;
    std::uint32_t directory_sram_bytes;
    std::uint32_t last_capture_tag;
    std::int64_t last_capture_frame_id;
    std::int64_t event_write_sequence;
    std::int64_t frame_trace_write_sequence;
    RuntimeEvent events[runtime_event_capacity];
    RuntimeFrameSample frame_trace[runtime_frame_trace_capacity];
};

inline std::wstring runtime_mapping_name(std::uint32_t process_id) {
    return L"Local\\ContinuousRenderLabState_" + std::to_wstring(process_id);
}

}
