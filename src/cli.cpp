#include "runtime_state.h"

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

std::string narrow_ascii(const wchar_t* wide_text) {
    if (!wide_text) return {};
    std::string result;
    for (const wchar_t* cursor = wide_text; *cursor != L'\0'; ++cursor) {
        const wchar_t ch = *cursor;
        if (ch == L'"' || ch == L'\\') result.push_back('\\');
        result.push_back((ch >= 32 && ch < 127) ? static_cast<char>(ch) : '?');
    }
    return result;
}

class SharedStateView {
public:
    explicit SharedStateView(std::uint32_t pid) {
        mapping_ = OpenFileMappingW(FILE_MAP_READ, FALSE, continuous_render_lab::runtime_mapping_name(pid).c_str());
        if (mapping_) {
            state_ = static_cast<const continuous_render_lab::RuntimeState*>(
                MapViewOfFile(mapping_, FILE_MAP_READ, 0, 0, sizeof(continuous_render_lab::RuntimeState)));
        }
    }
    ~SharedStateView() {
        if (state_) UnmapViewOfFile(state_);
        if (mapping_) CloseHandle(mapping_);
    }
    SharedStateView(const SharedStateView&) = delete;
    SharedStateView& operator=(const SharedStateView&) = delete;
    const continuous_render_lab::RuntimeState* get() const { return state_; }
private:
    HANDLE mapping_ = nullptr;
    const continuous_render_lab::RuntimeState* state_ = nullptr;
};

struct WindowTarget {
    std::uint32_t pid;
    HWND hwnd;
};

std::vector<WindowTarget> enumerate_instances() {
    std::vector<WindowTarget> list;
    EnumWindows(
        [](HWND hwnd, LPARAM lparam) -> BOOL {
            wchar_t cls[128]{};
            if (GetClassNameW(hwnd, cls, 128) > 0 && std::wstring_view(cls) == continuous_render_lab::window_class_name) {
                DWORD pid = 0;
                GetWindowThreadProcessId(hwnd, &pid);
                reinterpret_cast<std::vector<WindowTarget>*>(lparam)->push_back(WindowTarget{pid, hwnd});
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&list));
    return list;
}

HWND find_window_for_pid(std::uint32_t pid) {
    for (const auto& entry : enumerate_instances()) {
        if (entry.pid == pid) return entry.hwnd;
    }
    return nullptr;
}

int print_help() {
    std::cout
        << "{\"ok\":true,\"schema_version\":2,\"app\":\"continuous_render_cli\",\"version\":\""
        << CONTINUOUS_RENDER_VERSION
        << "\",\"commands\":[\"help\",\"version\",\"capabilities\",\"start\",\"instances\",\"status\",\"trace\",\"set\",\"toggle\",\"calibrate\",\"resize\",\"pause\",\"resume\",\"reset\",\"step\",\"capture\",\"step_capture\",\"fire\",\"reload\",\"ads\",\"lua_reload\",\"event\",\"stop\"],"
        << "\"set_keys\":{\"scene\":[\"range\",\"corridor\",\"dust2\"],\"scene_density\":[\"standard\",\"heavy\"],\"half_res_baseline\":[\"on\",\"off\"],\"player_input\":\"0..127\",\"scenario\":[\"slow_object\",\"full_motion_4d\",\"pan_right\",\"pan_left\",\"tilt_up\",\"tilt_down\",\"forward_foe\",\"dynamic_light\",\"manual\"],"
        << "\"view\":[\"tiles_4d\",\"final\",\"priority_4d\",\"dims_split\"],"
        << "\"tile_shape\":[\"16x16\",\"8x8\",\"32x32\",\"4x16\",\"16x4\",\"8x16\",\"16x8\",\"16x16h\"],"
        << "\"tile_budget\":\"1..100\",\"coarse_blur\":[\"on\",\"off\"],\"leading_edge\":[\"on\",\"off\"],\"cache_reuse\":[\"on\",\"off\"],\"tile_grid\":[\"on\",\"off\"],\"pbr\":[\"on\",\"off\"],\"light_inval\":[\"on\",\"off\"],\"decoupled_light\":[\"on\",\"off\"],\"anchor_reproj\":[\"on\",\"off\"],\"per_tile_pub\":[\"on\",\"off\"],\"pixel_budget\":[\"on\",\"off\"],\"time_anchor\":[\"on\",\"off\"],\"persistent_sched\":[\"on\",\"off\"],\"async_present\":[\"on\",\"off\"],\"governor\":[\"on\",\"off\"],"
        << "\"load_pct\":\"0..300\",\"load_kind\":[\"alu\",\"ray_bw\"],"
        << "\"stress\":\"0..64\",\"overlay\":[\"on\",\"off\"],\"vsync\":[\"on\",\"off\"],"
        << "\"pacer\":[\"deadline\",\"vsync_only\",\"unlocked\"],\"target_fps\":\"0..500\",\"fixed_dt_us\":\"0..100000\"}}\n";
    return 0;
}

int print_version() {
    std::cout
        << "{\"ok\":true,\"schema_version\":2,\"app\":\"continuous_render_cli\",\"version\":\""
        << CONTINUOUS_RENDER_VERSION
        << "\",\"streamline_compiled\":" << (CONTINUOUS_RENDER_HAS_STREAMLINE ? "true" : "false") << "}\n";
    return 0;
}

int print_capabilities() {
    ComPtr<IDXGIFactory6> factory;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))) {
        std::cout << "{\"ok\":false,\"error\":\"CreateDXGIFactory2 failed\"}\n";
        return 1;
    }
    BOOL allow_tearing = FALSE;
    ComPtr<IDXGIFactory5> factory5;
    if (SUCCEEDED(factory.As(&factory5))) {
        factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow_tearing, sizeof(allow_tearing));
    }
    ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)))) {
        std::cout << "{\"ok\":false,\"error\":\"No DXGI adapter available\"}\n";
        return 1;
    }
    DXGI_ADAPTER_DESC1 desc{};
    adapter->GetDesc1(&desc);
    ComPtr<ID3D12Device> device;
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)))) {
        std::cout << "{\"ok\":false,\"error\":\"D3D12CreateDevice failed\"}\n";
        return 1;
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS6 options6{};
    const bool vrs_queried = SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS6, &options6, sizeof(options6)));
    const std::uint64_t vram_mib = static_cast<std::uint64_t>(desc.DedicatedVideoMemory) / (1024ULL * 1024ULL);
    std::cout
        << "{\"ok\":true,\"schema_version\":2,\"version\":\"" << CONTINUOUS_RENDER_VERSION
        << "\",\"streamline_compiled\":" << (CONTINUOUS_RENDER_HAS_STREAMLINE ? "true" : "false")
        << ",\"adapter\":\"" << narrow_ascii(desc.Description)
        << "\",\"dedicated_vram_mib\":" << vram_mib
        << ",\"allow_tearing_supported\":" << (allow_tearing ? "true" : "false")
        << ",\"vrs_tier\":" << (vrs_queried ? static_cast<int>(options6.VariableShadingRateTier) : 0)
        << ",\"vrs_tile_size\":" << (vrs_queried ? options6.ShadingRateImageTileSize : 0u)
        << "}\n";
    return 0;
}

int command_start() {
    wchar_t exe_path[32768]{};
    GetModuleFileNameW(nullptr, exe_path, static_cast<DWORD>(std::size(exe_path)));
    const std::filesystem::path app_path = std::filesystem::path(exe_path).parent_path() / L"continuous_render_lab.exe";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNORMAL;
    PROCESS_INFORMATION pi{};
    std::wstring cmdline = L"\"" + app_path.wstring() + L"\"";
    if (!CreateProcessW(app_path.c_str(), cmdline.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        std::cout << "{\"ok\":false,\"error\":\"CreateProcessW failed\"}\n";
        return 1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    std::cout << "{\"ok\":true,\"pid\":" << pi.dwProcessId << ",\"ready\":false}\n";
    return 0;
}

int command_instances() {
    const auto list = enumerate_instances();
    std::cout << "{\"ok\":true,\"instances\":[";
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (i > 0) std::cout << ",";
        std::cout << "{\"pid\":" << list[i].pid << "}";
    }
    std::cout << "]}\n";
    return 0;
}

int command_status(std::uint32_t pid) {
    SharedStateView view(pid);
    const auto* s = view.get();
    if (!s) {
        std::cout << "{\"ok\":false,\"error\":\"Runtime state not found for pid\"}\n";
        return 1;
    }
    const auto total_tiles = std::atomic_ref<const std::uint32_t>(s->last_total_tiles).load(std::memory_order_acquire);
    const auto cached_tiles = std::atomic_ref<const std::uint32_t>(s->last_cached_tiles).load(std::memory_order_acquire);
    const auto shaded_tiles = std::atomic_ref<const std::uint32_t>(s->last_shaded_tiles).load(std::memory_order_acquire);
    const auto coarse_tiles = std::atomic_ref<const std::uint32_t>(s->last_coarse_tiles).load(std::memory_order_acquire);
    const auto starved_tiles = std::atomic_ref<const std::uint32_t>(s->last_starved_trailing_tiles).load(std::memory_order_acquire);
    const auto evicted_tiles = std::atomic_ref<const std::uint32_t>(s->last_evicted_deferred_tiles).load(std::memory_order_acquire);
    const auto leading_admitted = std::atomic_ref<const std::uint32_t>(s->last_leading_edge_admitted).load(std::memory_order_acquire);
    const auto dirty_px = std::atomic_ref<const std::uint32_t>(s->last_dirty_pixel_count).load(std::memory_order_acquire);
    const auto shaded_px = std::atomic_ref<const std::uint32_t>(s->last_shaded_pixel_count).load(std::memory_order_acquire);
    const auto smoothed_us = std::atomic_ref<const std::int64_t>(s->smoothed_present_interval_us).load(std::memory_order_acquire);

    std::cout
        << "{\"ok\":true,\"pid\":" << pid
        << ",\"running\":" << (std::atomic_ref<const std::int32_t>(s->running).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"width\":" << std::atomic_ref<const std::int32_t>(s->client_width).load(std::memory_order_acquire)
        << ",\"height\":" << std::atomic_ref<const std::int32_t>(s->client_height).load(std::memory_order_acquire)
        << ",\"present_count\":" << std::atomic_ref<const std::int32_t>(s->present_count).load(std::memory_order_acquire)
        << ",\"nominal_refresh_hz\":" << std::atomic_ref<const std::int32_t>(s->nominal_refresh_hz).load(std::memory_order_acquire)
        << ",\"smoothed_present_interval_us\":" << smoothed_us
        << ",\"scene\":\"" << continuous_render_lab::scene_mode_name(static_cast<continuous_render_lab::SceneMode>(std::atomic_ref<const std::int32_t>(s->scene_mode).load(std::memory_order_acquire))) << "\""
        << ",\"scenario\":\"" << continuous_render_lab::scenario_name(static_cast<continuous_render_lab::DemoScenario>(std::atomic_ref<const std::int32_t>(s->scenario).load(std::memory_order_acquire))) << "\""
        << ",\"view\":\"" << continuous_render_lab::diagnostic_view_name(static_cast<continuous_render_lab::DiagnosticView>(std::atomic_ref<const std::int32_t>(s->diagnostic_view).load(std::memory_order_acquire))) << "\""
        << ",\"tile_shape\":\"" << continuous_render_lab::tile_shape_name(static_cast<continuous_render_lab::TileShape>(std::atomic_ref<const std::int32_t>(s->tile_shape).load(std::memory_order_acquire))) << "\""
        << ",\"tile_budget_pct\":" << std::atomic_ref<const std::int32_t>(s->tile_budget_pct).load(std::memory_order_acquire)
        << ",\"coarse_blur\":" << (std::atomic_ref<const std::int32_t>(s->coarse_blur_enabled).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"leading_edge\":" << (std::atomic_ref<const std::int32_t>(s->leading_edge_enabled).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"cache_reuse\":" << (std::atomic_ref<const std::int32_t>(s->cache_reuse_enabled).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"tile_grid\":" << (std::atomic_ref<const std::int32_t>(s->tile_grid_enabled).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"pbr\":" << (std::atomic_ref<const std::int32_t>(s->pbr_enabled).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"light_inval\":" << (std::atomic_ref<const std::int32_t>(s->light_inval_enabled).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"decoupled_light\":" << (std::atomic_ref<const std::int32_t>(s->decoupled_light_enabled).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"anchor_reproj\":" << (std::atomic_ref<const std::int32_t>(s->anchor_reproj_enabled).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"per_tile_pub\":" << (std::atomic_ref<const std::int32_t>(s->per_tile_pub_enabled).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"pixel_budget\":" << (std::atomic_ref<const std::int32_t>(s->pixel_budget_enabled).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"time_anchor\":" << (std::atomic_ref<const std::int32_t>(s->time_anchor_enabled).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"persistent_sched\":" << (std::atomic_ref<const std::int32_t>(s->persistent_sched_enabled).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"anchor_vram_bytes\":" << std::atomic_ref<const std::uint32_t>(s->anchor_vram_bytes).load(std::memory_order_acquire)
        << ",\"mid_paint_published_tiles\":" << std::atomic_ref<const std::uint32_t>(s->mid_paint_published_tiles).load(std::memory_order_acquire)
        << ",\"cancelled_paint_jobs\":" << std::atomic_ref<const std::uint64_t>(s->cancelled_paint_jobs).load(std::memory_order_acquire)
        << ",\"scene_density\":\"" << (std::atomic_ref<const std::int32_t>(s->scene_density).load(std::memory_order_acquire) != 0 ? "heavy" : "standard") << "\""
        << ",\"half_res_baseline\":" << (std::atomic_ref<const std::int32_t>(s->half_res_baseline_enabled).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"async_scanout\":{\"enabled\":" << (std::atomic_ref<const std::int32_t>(s->async_present_enabled).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"paint_count\":" << std::atomic_ref<const std::int64_t>(s->async_paint_count).load(std::memory_order_acquire)
        << ",\"reused_presents\":" << std::atomic_ref<const std::int64_t>(s->async_reused_presents).load(std::memory_order_acquire)
        << ",\"paint_hz\":" << (std::atomic_ref<const std::int32_t>(s->async_paint_hz_x10).load(std::memory_order_acquire) * 0.1) << "}"
        << ",\"governor\":{\"enabled\":" << (std::atomic_ref<const std::int32_t>(s->governor_enabled).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"bypass\":" << (std::atomic_ref<const std::int32_t>(s->governor_bypass_active).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"effective_budget_pct\":" << std::atomic_ref<const std::int32_t>(s->governor_effective_budget_pct).load(std::memory_order_acquire)
        << ",\"est_full_us\":" << std::atomic_ref<const std::int64_t>(s->governor_est_full_us).load(std::memory_order_acquire) << "}"
        << ",\"load\":{\"pct\":" << std::atomic_ref<const std::int32_t>(s->load_pct).load(std::memory_order_acquire)
        << ",\"kind\":\"" << continuous_render_lab::load_kind_name(static_cast<continuous_render_lab::LoadKind>(std::atomic_ref<const std::int32_t>(s->load_kind).load(std::memory_order_acquire))) << "\""
        << ",\"calibrated\":" << (std::atomic_ref<const std::int32_t>(s->load_calibrated).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"calibrating\":" << (std::atomic_ref<const std::int32_t>(s->load_calibrating).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"iters\":" << std::atomic_ref<const std::uint32_t>(s->resolved_load_iters).load(std::memory_order_acquire)
        << ",\"base_us\":" << std::atomic_ref<const std::int64_t>(s->calibrated_base_us).load(std::memory_order_acquire)
        << ",\"us_per_kiter\":" << std::atomic_ref<const std::int32_t>(s->calibrated_us_per_kiter).load(std::memory_order_acquire) << "}"
        << ",\"missed_deadlines\":" << std::atomic_ref<const std::int64_t>(s->missed_deadline_count).load(std::memory_order_acquire)
        << ",\"directory_sram_bytes\":" << std::atomic_ref<const std::uint32_t>(s->directory_sram_bytes).load(std::memory_order_acquire)
        << ",\"motion_4d\":{\"lead_dir_x\":" << (std::atomic_ref<const std::int32_t>(s->lead_dir_x_milli).load(std::memory_order_acquire) * 0.001)
        << ",\"lead_dir_y\":" << (std::atomic_ref<const std::int32_t>(s->lead_dir_y_milli).load(std::memory_order_acquire) * 0.001)
        << ",\"speed\":" << (std::atomic_ref<const std::int32_t>(s->motion_speed_milli).load(std::memory_order_acquire) * 0.001)
        << ",\"decel_boost\":" << (std::atomic_ref<const std::int32_t>(s->decel_boost_milli).load(std::memory_order_acquire) * 0.001) << "}"
        << ",\"gpu_us\":{\"feeder\":" << std::atomic_ref<const std::int64_t>(s->last_feeder_gpu_us).load(std::memory_order_acquire)
        << ",\"queue\":" << std::atomic_ref<const std::int64_t>(s->last_queue_gpu_us).load(std::memory_order_acquire)
        << ",\"execute\":" << std::atomic_ref<const std::int64_t>(s->last_execute_gpu_us).load(std::memory_order_acquire)
        << ",\"present\":" << std::atomic_ref<const std::int64_t>(s->last_present_gpu_us).load(std::memory_order_acquire) << "}"
        << ",\"tile_uarch\":{\"total\":" << total_tiles
        << ",\"cached\":" << cached_tiles
        << ",\"shaded\":" << shaded_tiles
        << ",\"coarse\":" << coarse_tiles
        << ",\"starved_trailing\":" << starved_tiles
        << ",\"evicted\":" << evicted_tiles
        << ",\"leading_edge_admitted\":" << leading_admitted
        << ",\"light_invalidated\":" << std::atomic_ref<const std::uint32_t>(s->last_light_invalidated_tiles).load(std::memory_order_acquire)
        << ",\"dirty_pixels\":" << dirty_px
        << ",\"shaded_pixels\":" << shaded_px
        << ",\"invalidation_amp\":" << (dirty_px > 0u ? (static_cast<double>(shaded_px) / static_cast<double>(dirty_px)) : 1.0)
        << ",\"mean_cache_age\":" << (std::atomic_ref<const std::uint32_t>(s->last_mean_cache_age_x100).load(std::memory_order_acquire) * 0.01)
        << "},\"tactical_range\":{\"ammo\":" << std::atomic_ref<const std::int32_t>(s->range_ammo).load(std::memory_order_acquire)
        << ",\"reserve\":" << std::atomic_ref<const std::int32_t>(s->range_reserve).load(std::memory_order_acquire)
        << ",\"shots\":" << std::atomic_ref<const std::int32_t>(s->range_shots).load(std::memory_order_acquire)
        << ",\"hits\":" << std::atomic_ref<const std::int32_t>(s->range_hits).load(std::memory_order_acquire)
        << ",\"headshots\":" << std::atomic_ref<const std::int32_t>(s->range_headshots).load(std::memory_order_acquire)
        << ",\"score\":" << std::atomic_ref<const std::int32_t>(s->range_score).load(std::memory_order_acquire)
        << ",\"targets_up\":" << std::atomic_ref<const std::int32_t>(s->range_targets_up).load(std::memory_order_acquire)
        << ",\"ecs_entities\":" << std::atomic_ref<const std::uint32_t>(s->ecs_entity_count).load(std::memory_order_acquire)
        << ",\"ecs_renderables\":" << std::atomic_ref<const std::uint32_t>(s->ecs_renderable_count).load(std::memory_order_acquire)
        << ",\"ecs_physics_bodies\":" << std::atomic_ref<const std::uint32_t>(s->ecs_physics_body_count).load(std::memory_order_acquire)
        << ",\"lua_loaded_scripts\":" << std::atomic_ref<const std::uint32_t>(s->lua_loaded_scripts).load(std::memory_order_acquire)
        << ",\"lua_reloads\":" << std::atomic_ref<const std::uint32_t>(s->lua_reload_count).load(std::memory_order_acquire)
        << ",\"lua_errors\":" << std::atomic_ref<const std::uint32_t>(s->lua_error_count).load(std::memory_order_acquire)
        << ",\"hero_pistol_gltf_loaded\":" << (std::atomic_ref<const std::int32_t>(s->hero_pistol_gltf_loaded).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << "},\"player_physics\":{\"grounded\":" << (std::atomic_ref<const std::int32_t>(s->player_grounded).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"touching_wall\":" << (std::atomic_ref<const std::int32_t>(s->player_touching_wall).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"crouched\":" << (std::atomic_ref<const std::int32_t>(s->player_crouched).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"speed_m_s\":" << (std::atomic_ref<const std::int32_t>(s->player_speed_cm_s).load(std::memory_order_acquire) * 0.01)
        << ",\"collisions\":" << std::atomic_ref<const std::int32_t>(s->player_collisions).load(std::memory_order_acquire)
        << ",\"feet_m\":[" << (std::atomic_ref<const std::int32_t>(s->player_feet_x_mm).load(std::memory_order_acquire) * 0.001)
        << "," << (std::atomic_ref<const std::int32_t>(s->player_feet_y_mm).load(std::memory_order_acquire) * 0.001)
        << "," << (std::atomic_ref<const std::int32_t>(s->player_feet_z_mm).load(std::memory_order_acquire) * 0.001) << "]"
        << "},\"dust2\":{\"loaded\":" << (std::atomic_ref<const std::int32_t>(s->dust2_loaded).load(std::memory_order_acquire) != 0 ? "true" : "false")
        << ",\"octree_nodes\":" << std::atomic_ref<const std::uint32_t>(s->dust2_octree_nodes).load(std::memory_order_acquire)
        << ",\"culled_nodes\":" << std::atomic_ref<const std::uint32_t>(s->dust2_culled_nodes).load(std::memory_order_acquire)
        << ",\"submitted_tris\":" << std::atomic_ref<const std::uint32_t>(s->dust2_submitted_tris).load(std::memory_order_acquire)
        << ",\"total_tris\":" << std::atomic_ref<const std::uint32_t>(s->dust2_total_tris).load(std::memory_order_acquire)
        << ",\"active_lights\":" << std::atomic_ref<const std::uint32_t>(s->dust2_active_lights).load(std::memory_order_acquire)
        << ",\"active_probes\":" << std::atomic_ref<const std::uint32_t>(s->dust2_active_probes).load(std::memory_order_acquire)
        << "}}\n";
    return 0;
}

int command_trace(std::uint32_t pid, int limit) {
    SharedStateView view(pid);
    const auto* s = view.get();
    if (!s) {
        std::cout << "{\"ok\":false,\"error\":\"Runtime state not found for pid\"}\n";
        return 1;
    }
    const std::int64_t latest = std::atomic_ref<const std::int64_t>(s->frame_trace_write_sequence).load(std::memory_order_acquire);
    const std::int64_t count = std::min<std::int64_t>(std::max(1, limit), std::min<std::int64_t>(latest, static_cast<std::int64_t>(continuous_render_lab::runtime_frame_trace_capacity)));
    std::vector<continuous_render_lab::RuntimeFrameSample> samples;
    samples.reserve(static_cast<std::size_t>(count));
    for (std::int64_t seq = latest - count + 1; seq <= latest; ++seq) {
        if (seq <= 0) continue;
        const auto& slot = s->frame_trace[static_cast<std::size_t>((seq - 1) % static_cast<std::int64_t>(continuous_render_lab::runtime_frame_trace_capacity))];
        const std::uint64_t v1 = std::atomic_ref<const std::uint64_t>(slot.seqlock_version).load(std::memory_order_acquire);
        if ((v1 & 1u) != 0u) continue;
        continuous_render_lab::RuntimeFrameSample copy = slot;
        const std::uint64_t v2 = std::atomic_ref<const std::uint64_t>(slot.seqlock_version).load(std::memory_order_acquire);
        if (v1 == v2 && copy.sequence == seq) {
            samples.push_back(copy);
        }
    }
    double sum_shaded_pct = 0.0;
    double sum_cached_pct = 0.0;
    double sum_starved_pct = 0.0;
    double sum_gpu_us = 0.0;
    int gpu_samples = 0;
    for (const auto& smp : samples) {
        if (smp.total_tiles > 0u) {
            sum_shaded_pct += 100.0 * static_cast<double>(smp.shaded_tiles) / static_cast<double>(smp.total_tiles);
            sum_cached_pct += 100.0 * static_cast<double>(smp.cached_tiles) / static_cast<double>(smp.total_tiles);
            sum_starved_pct += 100.0 * static_cast<double>(smp.starved_trailing_tiles) / static_cast<double>(smp.total_tiles);
        }
        if (smp.feeder_gpu_us >= 0) {
            sum_gpu_us += static_cast<double>(smp.feeder_gpu_us + smp.queue_gpu_us + smp.execute_gpu_us + smp.present_gpu_us);
            gpu_samples += 1;
        }
    }
    const double n = samples.empty() ? 1.0 : static_cast<double>(samples.size());
    std::cout
        << "{\"ok\":true,\"sample_count\":" << samples.size()
        << ",\"mean_shaded_pct\":" << (sum_shaded_pct / n)
        << ",\"mean_cached_pct\":" << (sum_cached_pct / n)
        << ",\"mean_starved_pct\":" << (sum_starved_pct / n)
        << ",\"mean_total_gpu_us\":" << (gpu_samples > 0 ? (sum_gpu_us / static_cast<double>(gpu_samples)) : -1.0)
        << "}\n";
    return 0;
}

bool send_control(std::uint32_t pid, continuous_render_lab::ControlCommand cmd, std::int32_t val) {
    HWND hwnd = find_window_for_pid(pid);
    if (!hwnd) return false;
    DWORD_PTR result = 0;
    return SendMessageTimeoutW(
        hwnd,
        continuous_render_lab::control_message,
        static_cast<WPARAM>(cmd),
        static_cast<LPARAM>(val),
        SMTO_ABORTIFHUNG,
        2000u,
        &result) != 0;
}

int command_set(std::uint32_t pid, std::string_view key, std::string_view value) {
    continuous_render_lab::ControlCommand cmd{};
    std::int32_t encoded = 0;
    if (key == "scene") {
        cmd = continuous_render_lab::ControlCommand::set_scene_mode;
        if (value == "range" || value == "tactical_range") encoded = 0;
        else if (value == "corridor" || value == "sdf_corridor") encoded = 1;
        else if (value == "dust2" || value == "de_dust2") encoded = 2;
        else { std::cout << "{\"ok\":false,\"error\":\"invalid scene\"}\n"; return 1; }
    } else if (key == "player_input") {
        cmd = continuous_render_lab::ControlCommand::set_player_test_input;
        encoded = std::clamp(std::stoi(std::string(value)), 0, 127);
    } else if (key == "scenario") {
        cmd = continuous_render_lab::ControlCommand::set_scenario;
        if (value == "slow_object") encoded = 0;
        else if (value == "full_motion_4d") encoded = 1;
        else if (value == "pan_right") encoded = 2;
        else if (value == "pan_left") encoded = 3;
        else if (value == "tilt_up") encoded = 4;
        else if (value == "tilt_down") encoded = 5;
        else if (value == "forward_foe") encoded = 6;
        else if (value == "dynamic_light") encoded = 7;
        else if (value == "manual") encoded = 8;
        else { std::cout << "{\"ok\":false,\"error\":\"invalid scenario\"}\n"; return 1; }
    } else if (key == "view") {
        cmd = continuous_render_lab::ControlCommand::set_diagnostic_view;
        if (value == "tiles_4d") encoded = 0;
        else if (value == "final") encoded = 1;
        else if (value == "priority_4d") encoded = 2;
        else if (value == "dims_split") encoded = 3;
        else { std::cout << "{\"ok\":false,\"error\":\"invalid view\"}\n"; return 1; }
    } else if (key == "tile_shape") {
        cmd = continuous_render_lab::ControlCommand::set_tile_shape;
        if (value == "16x16") encoded = 0;
        else if (value == "8x8") encoded = 1;
        else if (value == "32x32") encoded = 2;
        else if (value == "4x16") encoded = 3;
        else if (value == "16x4") encoded = 4;
        else if (value == "8x16") encoded = 5;
        else if (value == "16x8") encoded = 6;
        else if (value == "16x16h" || value == "hier_16x16") encoded = 7;
        else { std::cout << "{\"ok\":false,\"error\":\"invalid tile_shape\"}\n"; return 1; }
    } else if (key == "tile_budget" || key == "budget") {
        cmd = continuous_render_lab::ControlCommand::set_tile_budget_pct;
        encoded = std::stoi(std::string(value));
    } else if (key == "coarse_blur") {
        cmd = continuous_render_lab::ControlCommand::set_coarse_blur;
        encoded = (value == "on" || value == "1") ? 1 : 0;
    } else if (key == "leading_edge") {
        cmd = continuous_render_lab::ControlCommand::set_leading_edge_mode;
        encoded = (value == "on" || value == "1") ? 1 : 0;
    } else if (key == "cache_reuse") {
        cmd = continuous_render_lab::ControlCommand::set_cache_reuse;
        encoded = (value == "on" || value == "1") ? 1 : 0;
    } else if (key == "tile_grid") {
        cmd = continuous_render_lab::ControlCommand::set_tile_grid;
        encoded = (value == "on" || value == "1") ? 1 : 0;
    } else if (key == "pbr") {
        cmd = continuous_render_lab::ControlCommand::set_pbr_enabled;
        encoded = (value == "on" || value == "1") ? 1 : 0;
    } else if (key == "light_inval") {
        cmd = continuous_render_lab::ControlCommand::set_light_inval;
        encoded = (value == "on" || value == "1") ? 1 : 0;
    } else if (key == "decoupled_light") {
        cmd = continuous_render_lab::ControlCommand::set_decoupled_light;
        encoded = (value == "on" || value == "1") ? 1 : 0;
    } else if (key == "anchor_reproj") {
        cmd = continuous_render_lab::ControlCommand::set_anchor_reproj;
        encoded = (value == "on" || value == "1") ? 1 : 0;
    } else if (key == "per_tile_pub") {
        cmd = continuous_render_lab::ControlCommand::set_per_tile_pub;
        encoded = (value == "on" || value == "1") ? 1 : 0;
    } else if (key == "pixel_budget") {
        cmd = continuous_render_lab::ControlCommand::set_pixel_budget;
        encoded = (value == "on" || value == "1") ? 1 : 0;
    } else if (key == "time_anchor") {
        cmd = continuous_render_lab::ControlCommand::set_time_anchor;
        encoded = (value == "on" || value == "1") ? 1 : 0;
    } else if (key == "persistent_sched") {
        cmd = continuous_render_lab::ControlCommand::set_persistent_sched;
        encoded = (value == "on" || value == "1") ? 1 : 0;
    } else if (key == "scene_density") {
        cmd = continuous_render_lab::ControlCommand::set_scene_density;
        encoded = (value == "heavy" || value == "1") ? 1 : 0;
    } else if (key == "half_res_baseline") {
        cmd = continuous_render_lab::ControlCommand::set_half_res_baseline;
        encoded = (value == "on" || value == "1") ? 1 : 0;
    } else if (key == "async_present") {
        cmd = continuous_render_lab::ControlCommand::set_async_present;
        encoded = (value == "on" || value == "1") ? 1 : 0;
    } else if (key == "governor") {
        cmd = continuous_render_lab::ControlCommand::set_governor;
        encoded = (value == "on" || value == "1") ? 1 : 0;
    } else if (key == "load_pct") {
        cmd = continuous_render_lab::ControlCommand::set_load_pct;
        encoded = std::stoi(std::string(value));
    } else if (key == "load_kind") {
        cmd = continuous_render_lab::ControlCommand::set_load_kind;
        if (value == "alu") encoded = 0;
        else if (value == "ray_bw") encoded = 1;
        else { std::cout << "{\"ok\":false,\"error\":\"invalid load_kind\"}\n"; return 1; }
    } else if (key == "stress") {
        cmd = continuous_render_lab::ControlCommand::set_stress_level;
        encoded = std::stoi(std::string(value));
    } else if (key == "overlay") {
        cmd = continuous_render_lab::ControlCommand::set_overlay_enabled;
        encoded = (value == "on" || value == "1") ? 1 : 0;
    } else if (key == "vsync") {
        cmd = continuous_render_lab::ControlCommand::set_vsync_enabled;
        encoded = (value == "on" || value == "1") ? 1 : 0;
    } else if (key == "pacer") {
        cmd = continuous_render_lab::ControlCommand::set_pacer_mode;
        if (value == "deadline") encoded = 0;
        else if (value == "vsync_only") encoded = 1;
        else if (value == "unlocked") encoded = 2;
        else { std::cout << "{\"ok\":false,\"error\":\"invalid pacer\"}\n"; return 1; }
    } else if (key == "target_fps") {
        cmd = continuous_render_lab::ControlCommand::set_target_fps;
        encoded = std::stoi(std::string(value));
    } else if (key == "fixed_dt_us") {
        cmd = continuous_render_lab::ControlCommand::set_fixed_dt_us;
        encoded = std::stoi(std::string(value));
    } else {
        std::cout << "{\"ok\":false,\"error\":\"unknown key\"}\n";
        return 1;
    }

    if (!send_control(pid, cmd, encoded)) {
        std::cout << "{\"ok\":false,\"error\":\"instance window not found\"}\n";
        return 1;
    }
    std::cout << "{\"ok\":true,\"pid\":" << pid << ",\"key\":\"" << key << "\",\"value\":\"" << value << "\"}\n";
    return 0;
}

}

int main(int argc, char** argv) {
    const std::string_view command = (argc >= 2) ? std::string_view(argv[1]) : std::string_view("help");
    if (command == "help") return print_help();
    if (command == "version") return print_version();
    if (command == "capabilities") return print_capabilities();
    if (command == "start") return command_start();
    if (command == "instances") return command_instances();

    if (argc < 3) {
        std::cout << "{\"ok\":false,\"error\":\"missing pid\"}\n";
        return 1;
    }
    const auto pid = static_cast<std::uint32_t>(std::stoul(argv[2]));

    if (command == "status") return command_status(pid);
    if (command == "trace") return command_trace(pid, argc >= 4 ? std::stoi(argv[3]) : 64);
    if (command == "set") {
        if (argc < 5) {
            std::cout << "{\"ok\":false,\"error\":\"usage: set <pid> <key> <value>\"}\n";
            return 1;
        }
        return command_set(pid, argv[3], argv[4]);
    }
    if (command == "toggle") {
        if (!send_control(pid, continuous_render_lab::ControlCommand::toggle_motion_demo, 0)) {
            std::cout << "{\"ok\":false,\"error\":\"instance not found\"}\n";
            return 1;
        }
        std::cout << "{\"ok\":true,\"action\":\"toggle\"}\n";
        return 0;
    }
    if (command == "calibrate") {
        if (!send_control(pid, continuous_render_lab::ControlCommand::calibrate_load, 0)) {
            std::cout << "{\"ok\":false,\"error\":\"instance not found\"}\n";
            return 1;
        }
        std::cout << "{\"ok\":true,\"action\":\"calibrate\"}\n";
        return 0;
    }
    if (command == "resize") {
        if (argc < 5) {
            std::cout << "{\"ok\":false,\"error\":\"usage: resize <pid> <width> <height>\"}\n";
            return 1;
        }
        const int w = std::clamp(std::stoi(argv[3]), 320, 3840);
        const int h = std::clamp(std::stoi(argv[4]), 240, 2160);
        if (!send_control(pid, continuous_render_lab::ControlCommand::resize_window, (w << 16) | (h & 0xFFFF))) {
            std::cout << "{\"ok\":false,\"error\":\"instance not found\"}\n";
            return 1;
        }
        std::cout << "{\"ok\":true,\"action\":\"resize\",\"width\":" << w << ",\"height\":" << h << "}\n";
        return 0;
    }
    if (command == "pause") {
        send_control(pid, continuous_render_lab::ControlCommand::scene_pause, 0);
        std::cout << "{\"ok\":true,\"action\":\"pause\"}\n";
        return 0;
    }
    if (command == "resume") {
        send_control(pid, continuous_render_lab::ControlCommand::scene_resume, 0);
        std::cout << "{\"ok\":true,\"action\":\"resume\"}\n";
        return 0;
    }
    if (command == "reset") {
        send_control(pid, continuous_render_lab::ControlCommand::scene_reset, 0);
        std::cout << "{\"ok\":true,\"action\":\"reset\"}\n";
        return 0;
    }
    if (command == "step") {
        const int frames = argc >= 4 ? std::stoi(argv[3]) : 1;
        send_control(pid, continuous_render_lab::ControlCommand::step_frames, frames);
        std::cout << "{\"ok\":true,\"action\":\"step\",\"frames\":" << frames << "}\n";
        return 0;
    }
    if (command == "capture") {
        const int tag = argc >= 4 ? std::stoi(argv[3]) : 1;
        send_control(pid, continuous_render_lab::ControlCommand::capture_frame, tag);
        std::cout << "{\"ok\":true,\"action\":\"capture\",\"tag\":" << tag << "}\n";
        return 0;
    }
    if (command == "step_capture") {
        const int frames = std::clamp(argc >= 4 ? std::stoi(argv[3]) : 1, 1, 30000);
        const int tag = std::clamp(argc >= 5 ? std::stoi(argv[4]) : 1, 1, 65535);
        const std::int32_t packed = (frames << 16) | (tag & 0xFFFF);
        if (!send_control(pid, continuous_render_lab::ControlCommand::step_capture, packed)) {
            std::cout << "{\"ok\":false,\"error\":\"instance not found\"}\n";
            return 1;
        }
        std::cout << "{\"ok\":true,\"action\":\"step_capture\",\"frames\":" << frames << ",\"tag\":" << tag << "}\n";
        return 0;
    }
    if (command == "cut") {
        if (!send_control(pid, continuous_render_lab::ControlCommand::trigger_cut, 1)) {
            std::cout << "{\"ok\":false,\"error\":\"instance not found\"}\n";
            return 1;
        }
        std::cout << "{\"ok\":true,\"action\":\"cut\"}\n";
        return 0;
    }
    if (command == "fire") {
        if (!send_control(pid, continuous_render_lab::ControlCommand::range_fire, 1)) {
            std::cout << "{\"ok\":false,\"error\":\"instance not found\"}\n";
            return 1;
        }
        std::cout << "{\"ok\":true,\"action\":\"fire\"}\n";
        return 0;
    }
    if (command == "reload") {
        if (!send_control(pid, continuous_render_lab::ControlCommand::range_reload, 1)) {
            std::cout << "{\"ok\":false,\"error\":\"instance not found\"}\n";
            return 1;
        }
        std::cout << "{\"ok\":true,\"action\":\"reload\"}\n";
        return 0;
    }
    if (command == "ads") {
        const std::string_view v = argc >= 4 ? std::string_view(argv[3]) : std::string_view("on");
        const int on = (v == "on" || v == "1" || v == "true") ? 1 : 0;
        if (!send_control(pid, continuous_render_lab::ControlCommand::range_ads, on)) {
            std::cout << "{\"ok\":false,\"error\":\"instance not found\"}\n";
            return 1;
        }
        std::cout << "{\"ok\":true,\"action\":\"ads\",\"enabled\":" << (on ? "true" : "false") << "}\n";
        return 0;
    }
    if (command == "lua_reload") {
        if (!send_control(pid, continuous_render_lab::ControlCommand::reload_lua, 1)) {
            std::cout << "{\"ok\":false,\"error\":\"instance not found\"}\n";
            return 1;
        }
        std::cout << "{\"ok\":true,\"action\":\"lua_reload\"}\n";
        return 0;
    }
    if (command == "event") {
        if (argc < 4) {
            std::cout << "{\"ok\":false,\"error\":\"usage: event <pid> <fire|reload|reset_targets|reset_range|player_jump>\"}\n";
            return 1;
        }
        const std::string_view ev = argv[3];
        std::int32_t code = 0;
        if (ev == "fire" || ev == "weapon.fire_requested") code = 1;
        else if (ev == "reload" || ev == "weapon.reload_requested") code = 2;
        else if (ev == "reset_targets" || ev == "target.force_reset") code = 3;
        else if (ev == "reset_range" || ev == "range.reset") code = 4;
        else if (ev == "player_jump" || ev == "player.jump") code = 5;
        else { std::cout << "{\"ok\":false,\"error\":\"invalid event\"}\n"; return 1; }
        if (!send_control(pid, continuous_render_lab::ControlCommand::emit_range_event, code)) {
            std::cout << "{\"ok\":false,\"error\":\"instance not found\"}\n";
            return 1;
        }
        std::cout << "{\"ok\":true,\"action\":\"event\",\"event\":\"" << ev << "\"}\n";
        return 0;
    }
    if (command == "stop") {
        HWND hwnd = find_window_for_pid(pid);
        if (!hwnd) {
            std::cout << "{\"ok\":false,\"error\":\"instance not found\"}\n";
            return 1;
        }
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
        std::cout << "{\"ok\":true,\"action\":\"stop\"}\n";
        return 0;
    }

    std::cout << "{\"ok\":false,\"error\":\"unknown command\"}\n";
    return 1;
}
