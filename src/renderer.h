#pragma once

#include "frame_pacer.h"
#include "runtime_state.h"
#include "simulation.h"

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>

namespace continuous_render_lab {

struct alignas(16) HudGraphSample {
    float present_interval_ms;
    float gpu_total_ms;
    float shaded_ratio;
    float unused;
};

struct HudOverlayState {
    char lines[4][64];
    std::array<HudGraphSample, hud_graph_sample_count> samples;
    std::uint32_t write_head;
    float max_graph_ms;
    float target_frame_ms;
    std::uint32_t alignment_padding;
};

struct TileUarchMetrics {
    std::uint32_t total_tiles = 0;
    std::uint32_t cached_tiles = 0;
    std::uint32_t shaded_tiles = 0;
    std::uint32_t coarse_tiles = 0;
    std::uint32_t starved_trailing_tiles = 0;
    std::uint32_t evicted_deferred_tiles = 0;
    std::uint32_t leading_edge_admitted = 0;
    std::uint32_t light_invalidated_tiles = 0;
    std::uint32_t dirty_pixel_count = 0;
    std::uint32_t shaded_pixel_count = 0;
    std::uint32_t mean_cache_age_x100 = 0;
};

struct FrameExecutionResult {
    std::int64_t feeder_gpu_us = -1;
    std::int64_t queue_gpu_us = -1;
    std::int64_t execute_gpu_us = -1;
    std::int64_t present_gpu_us = -1;
    TileUarchMetrics tile_metrics{};
    bool missed_deadline = false;
    bool has_completed_metrics = false;
    bool paint_completed = false;
    bool async_reused_present = false;
};

struct RenderFrameConfig {
    SceneSnapshot snapshot{};
    TileShape tile_shape = TileShape::square_16x16;
    DiagnosticView diagnostic_view = DiagnosticView::tiles_4d;
    std::int32_t tile_budget_pct = 18;
    std::uint32_t shader_load_iters = 0;
    LoadKind load_kind = LoadKind::alu;
    bool coarse_blur_enabled = true;
    bool leading_edge_enabled = true;
    bool cache_reuse_enabled = true;
    bool tile_grid_enabled = true;
    bool pbr_enabled = true;
    bool light_inval_enabled = true;
    bool decoupled_light_enabled = true;
    bool anchor_reproj_enabled = true;
    bool async_present_enabled = false;
    bool overlay_enabled = true;
    bool vsync_enabled = false;
    const HudOverlayState* hud = nullptr;
    const wchar_t* capture_output_path = nullptr;
};

class Renderer {
public:
    explicit Renderer(HWND window);
    ~Renderer() noexcept;

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool wait_for_frame_slot();
    FrameExecutionResult render_and_present(const RenderFrameConfig& config, FramePacer& pacer);
    void resize(UINT width, UINT height);
    void invalidate_cache();
    void flush();

    UINT viewport_width() const { return viewport_width_; }
    UINT viewport_height() const { return viewport_height_; }
    bool allow_tearing_enabled() const { return allow_tearing_supported_; }
    bool waitable_swap_chain_enabled() const { return frame_latency_waitable_object_ != nullptr; }
    bool gpu_timing_available() const { return timestamp_frequency_ > 0; }
    std::uint32_t directory_sram_bytes(TileShape shape) const;

private:
    static constexpr UINT swap_chain_buffer_count = 2;
    static constexpr UINT cache_slot_count = 3;
    static constexpr UINT anchor_slice_count = 16;
    static constexpr UINT compute_descriptors_per_slot = 23;
    static constexpr UINT present_descriptors_per_slot = 3;
    static constexpr UINT max_tile_capacity = 262144;
    static constexpr UINT indirect_u32_count = 32;
    static constexpr UINT timestamps_per_frame = 5;
    static constexpr UINT paint_timestamps_count = 4;
    static constexpr std::size_t tile_constant_stride = 1536;
    static constexpr std::size_t present_constant_stride = 512;
    static constexpr std::size_t hud_constant_stride = 2560;
    static constexpr DWORD gpu_wait_timeout_ms = 5000;

    class OsHandle {
    public:
        OsHandle(HANDLE value, const char* operation);
        ~OsHandle();
        OsHandle(const OsHandle&) = delete;
        OsHandle& operator=(const OsHandle&) = delete;
        HANDLE get() const { return value_; }
    private:
        HANDLE value_;
    };

    struct CacheSlot {
        Microsoft::WRL::ComPtr<ID3D12Resource> color_target;
        Microsoft::WRL::ComPtr<ID3D12Resource> depth_target;
        Microsoft::WRL::ComPtr<ID3D12Resource> vis_target;
        Microsoft::WRL::ComPtr<ID3D12Resource> tile_dir_target;
        Microsoft::WRL::ComPtr<ID3D12Resource> static_base_target;
        Microsoft::WRL::ComPtr<ID3D12Resource> static_nrm_target;
        D3D12_RESOURCE_STATES color_state = D3D12_RESOURCE_STATE_COMMON;
        D3D12_RESOURCE_STATES depth_state = D3D12_RESOURCE_STATE_COMMON;
        D3D12_RESOURCE_STATES vis_state = D3D12_RESOURCE_STATE_COMMON;
        D3D12_RESOURCE_STATES tile_dir_state = D3D12_RESOURCE_STATE_COMMON;
        D3D12_RESOURCE_STATES static_base_state = D3D12_RESOURCE_STATE_COMMON;
        D3D12_RESOURCE_STATES static_nrm_state = D3D12_RESOURCE_STATE_COMMON;
    };

    void create_pipelines();
    void create_constant_buffers();
    void create_tile_uarch_buffers();
    void create_pbr_textures();
    void create_timestamp_resources();
    void create_swap_chain_targets();
    void create_cache_targets();
    void wait_for_fence(std::uint64_t value);
    void wait_for_paint_fence(std::uint64_t value);
    void flush_paint_queue();
    void transition_resource(
        ID3D12GraphicsCommandList* cmd,
        ID3D12Resource* resource,
        D3D12_RESOURCE_STATES& current_state,
        D3D12_RESOURCE_STATES target_state);
    void write_ppm_capture(const wchar_t* path);

    OsHandle fence_event_;
    OsHandle paint_fence_event_;
    HANDLE frame_latency_waitable_object_ = nullptr;
    Microsoft::WRL::ComPtr<IDXGIFactory4> factory_;
    Microsoft::WRL::ComPtr<ID3D12Device> device_;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> command_queue_;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> paint_queue_;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> paint_allocator_;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> paint_cmd_list_;
    Microsoft::WRL::ComPtr<ID3D12Fence> paint_fence_;
    Microsoft::WRL::ComPtr<ID3D12Resource> paint_constant_buffer_;
    std::uint8_t* mapped_paint_constants_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D12Resource> paint_stats_readback_;
    const std::uint32_t* mapped_paint_stats_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> paint_timestamp_heap_;
    Microsoft::WRL::ComPtr<ID3D12Resource> paint_timestamp_readback_;
    const std::uint64_t* mapped_paint_timestamps_ = nullptr;
    std::uint64_t paint_timestamp_frequency_ = 0;
    std::uint64_t next_paint_fence_value_ = 1;
    std::uint64_t inflight_paint_fence_value_ = 0;
    bool paint_in_flight_ = false;
    bool has_published_slot_ = false;
    UINT published_slot_ = 0;
    UINT paint_write_slot_ = 0;
    UINT paint_read_slot_ = 0;
    UINT last_presented_slot_ = 0;
    std::array<std::uint64_t, cache_slot_count> slot_present_fence_values_{};
    CameraBasis published_camera_{};
    CameraBasis inflight_paint_camera_{};
    TileUarchMetrics last_async_tile_metrics_{};
    std::int64_t last_async_feeder_us_ = -1;
    std::int64_t last_async_queue_us_ = -1;
    std::int64_t last_async_execute_us_ = -1;
    bool has_async_paint_metrics_ = false;
    bool was_async_mode_ = false;
    bool paint_slice_active_ = false;
    bool paint_slice_first_chunk_ = false;
    UINT paint_next_tile_ = 0;
    UINT paint_total_tiles_ = 0;
    UINT paint_chunk_tiles_ = 0;
    std::int64_t paint_feeder_accum_us_ = 0;
    std::int64_t paint_queue_accum_us_ = 0;
    std::int64_t paint_exec_accum_us_ = 0;
    double paint_us_per_tile_ewma_ = 0.0;
    Microsoft::WRL::ComPtr<IDXGISwapChain3> swap_chain_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> rtv_heap_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> compute_heap_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> present_srv_heap_;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, swap_chain_buffer_count> render_targets_;
    std::array<Microsoft::WRL::ComPtr<ID3D12CommandAllocator>, swap_chain_buffer_count> command_allocators_;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> command_list_;
    struct AnchorPoseEntry {
        CameraBasis camera{};
        std::uint32_t generation = 0;
    };

    std::array<CacheSlot, cache_slot_count> cache_slots_;
    Microsoft::WRL::ComPtr<ID3D12Resource> anchor_color_array_;
    Microsoft::WRL::ComPtr<ID3D12Resource> anchor_depth_array_;
    Microsoft::WRL::ComPtr<ID3D12Resource> anchor_meta_array_;
    D3D12_RESOURCE_STATES anchor_color_state_ = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES anchor_depth_state_ = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES anchor_meta_state_ = D3D12_RESOURCE_STATE_COMMON;
    std::array<AnchorPoseEntry, anchor_slice_count> anchor_poses_{};
    std::uint32_t anchor_gen_counter_ = 0;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> tile_root_signature_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> feeder_score_pipeline_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> queue_admit_pipeline_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> tile_execute_pipeline_;
    Microsoft::WRL::ComPtr<ID3D12CommandSignature> dispatch_command_signature_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> present_root_signature_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> present_pipeline_;
    Microsoft::WRL::ComPtr<ID3D12Resource> tile_job_queue_uav_;
    Microsoft::WRL::ComPtr<ID3D12Resource> tile_candidate_meta_uav_;
    Microsoft::WRL::ComPtr<ID3D12Resource> tile_indirect_args_uav_;
    Microsoft::WRL::ComPtr<ID3D12Resource> tile_dispatch_args_buffer_;
    Microsoft::WRL::ComPtr<ID3D12Resource> tile_indirect_args_init_upload_;
    Microsoft::WRL::ComPtr<ID3D12Resource> tile_stats_readback_;
    Microsoft::WRL::ComPtr<ID3D12Resource> pbr_albedo_array_;
    Microsoft::WRL::ComPtr<ID3D12Resource> pbr_normal_rough_array_;
    const std::uint32_t* mapped_tile_stats_ = nullptr;
    D3D12_RESOURCE_STATES indirect_args_state_ = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES dispatch_args_state_ = D3D12_RESOURCE_STATE_COMMON;
    Microsoft::WRL::ComPtr<ID3D12Resource> tile_constant_buffer_;
    Microsoft::WRL::ComPtr<ID3D12Resource> present_constant_buffer_;
    Microsoft::WRL::ComPtr<ID3D12Resource> hud_constant_buffer_;
    std::uint8_t* mapped_tile_constants_ = nullptr;
    std::uint8_t* mapped_present_constants_ = nullptr;
    std::uint8_t* mapped_hud_constants_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> timestamp_heap_;
    Microsoft::WRL::ComPtr<ID3D12Resource> timestamp_readback_;
    const std::uint64_t* mapped_timestamps_ = nullptr;
    std::uint64_t timestamp_frequency_ = 0;
    Microsoft::WRL::ComPtr<ID3D12Resource> capture_readback_buffer_;
    UINT capture_readback_row_pitch_ = 0;
    std::array<std::uint64_t, swap_chain_buffer_count> buffer_fence_values_{};
    std::array<bool, swap_chain_buffer_count> buffer_has_data_{};
    std::uint64_t next_fence_value_ = 1;
    UINT active_write_slot_ = 0;
    bool has_valid_cache_ = false;
    UINT pending_buffer_index_ = 0;
    bool has_acquired_slot_ = false;
    UINT swap_chain_flags_ = 0;
    bool allow_tearing_supported_ = false;
    UINT rtv_descriptor_stride_ = 0;
    UINT srv_descriptor_stride_ = 0;
    UINT viewport_width_ = 0;
    UINT viewport_height_ = 0;
    UINT dir_alloc_width_ = 0;
    UINT dir_alloc_height_ = 0;
};

}
