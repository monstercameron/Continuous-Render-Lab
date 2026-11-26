#include "renderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace continuous_render_lab {

namespace {

struct TileUarchConstantsData {
    float camera_position_tan_y[4];
    float camera_right_tan_x[4];
    float camera_up_rcp_width[4];
    float camera_forward_rcp_height[4];
    float previous_camera_position_rcp_tan_y[4];
    float previous_camera_right_rcp_tan_x[4];
    float previous_camera_up_cut[4];
    float previous_camera_forward_time[4];
    float ball_center_stress[4];
    float previous_ball_center_unused[4];
    float motion_4d_params[4];
    float motion_4d_extra[4];
    std::uint32_t tile_grid_params[4];
    std::uint32_t viewport_and_budget[4];
    std::uint32_t policy_flags[4];
    float light0_pos_radius[4];
    float prev_light0_pos_inval[4];
    float light1_pos_radius[4];
    float prev_light1_pos_pbr[4];
};

struct PresentConstantsData {
    float viewport_and_flags[4];
    float motion_arrow_params[4];
    std::uint32_t tile_grid_params[4];
    float visual_flags[4];
};

struct HudConstantsData {
    float hud_panel_rect[4];
    float hud_graph_rect[4];
    float hud_graph_scale[4];
    std::uint32_t hud_text_meta[4];
    std::uint32_t hud_text_packed[64];
    float hud_graph_samples[hud_graph_sample_count][4];
};

static_assert(sizeof(TileUarchConstantsData) <= 512);
static_assert(sizeof(PresentConstantsData) <= 256);
static_assert(sizeof(HudConstantsData) <= 2560);

void check(HRESULT result, const char* operation) {
    if (FAILED(result)) {
        throw std::system_error(static_cast<int>(result), std::system_category(), operation);
    }
}

std::filesystem::path shader_directory() {
    wchar_t executable_path[32768]{};
    const DWORD path_length = GetModuleFileNameW(nullptr, executable_path, static_cast<DWORD>(std::size(executable_path)));
    if (path_length == 0 || path_length >= std::size(executable_path)) {
        throw std::runtime_error("Could not locate executable directory for shaders");
    }
    return std::filesystem::path(executable_path).parent_path() / L"shaders";
}

std::vector<std::uint8_t> load_shader_bytecode(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        throw std::runtime_error("Could not open compiled shader: " + path.string());
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        throw std::runtime_error("Compiled shader is empty: " + path.string());
    }
    std::vector<std::uint8_t> bytecode(static_cast<std::size_t>(size));
    file.seekg(0, std::ios::beg);
    if (!file.read(reinterpret_cast<char*>(bytecode.data()), size)) {
        throw std::runtime_error("Could not read compiled shader: " + path.string());
    }
    return bytecode;
}

D3D12_HEAP_PROPERTIES default_heap_props() {
    D3D12_HEAP_PROPERTIES props{};
    props.Type = D3D12_HEAP_TYPE_DEFAULT;
    return props;
}

D3D12_HEAP_PROPERTIES upload_heap_props() {
    D3D12_HEAP_PROPERTIES props{};
    props.Type = D3D12_HEAP_TYPE_UPLOAD;
    return props;
}

D3D12_HEAP_PROPERTIES readback_heap_props() {
    D3D12_HEAP_PROPERTIES props{};
    props.Type = D3D12_HEAP_TYPE_READBACK;
    return props;
}

D3D12_RESOURCE_DESC buffer_desc(std::uint64_t byte_size, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) {
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = byte_size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_UNKNOWN;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = flags;
    return desc;
}

std::uint32_t next_power_of_two(std::uint32_t value) {
    std::uint32_t result = 1u;
    while (result < value && result < 4096u) {
        result <<= 1u;
    }
    return result;
}

}

Renderer::OsHandle::OsHandle(HANDLE value, const char* operation) : value_(value) {
    if (!value_) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), operation);
    }
}

Renderer::OsHandle::~OsHandle() {
    CloseHandle(value_);
}

Renderer::Renderer(HWND window)
    : fence_event_(CreateEventW(nullptr, FALSE, FALSE, nullptr), "Create D3D12 fence event") {
    UINT dxgi_flags = 0;
#if defined(_DEBUG)
    ComPtr<ID3D12Debug> debug_controller;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug_controller)))) {
        debug_controller->EnableDebugLayer();
        dxgi_flags |= DXGI_CREATE_FACTORY_DEBUG;
    }
#endif

    check(CreateDXGIFactory2(dxgi_flags, IID_PPV_ARGS(&factory_)), "CreateDXGIFactory2");

    ComPtr<IDXGIFactory5> factory5;
    if (SUCCEEDED(factory_.As(&factory5))) {
        BOOL tearing = FALSE;
        if (SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing)))) {
            allow_tearing_supported_ = tearing == TRUE;
        }
    }

    ComPtr<IDXGIFactory6> factory6;
    ComPtr<IDXGIAdapter1> adapter;
    if (SUCCEEDED(factory_.As(&factory6))) {
        factory6->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
    }
    if (!adapter) {
        factory_->EnumAdapters1(0, &adapter);
    }
    if (!adapter) {
        throw std::runtime_error("No DXGI adapter available");
    }

    check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device_)), "D3D12CreateDevice");

    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    queue_desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_HIGH;
    if (FAILED(device_->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&command_queue_)))) {
        queue_desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        check(device_->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&command_queue_)), "CreateCommandQueue");
    }

    RECT client_rect{};
    GetClientRect(window, &client_rect);
    viewport_width_ = std::max<UINT>(160u, static_cast<UINT>(client_rect.right - client_rect.left));
    viewport_height_ = std::max<UINT>(120u, static_cast<UINT>(client_rect.bottom - client_rect.top));

    swap_chain_flags_ = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    if (allow_tearing_supported_) {
        swap_chain_flags_ |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    }

    DXGI_SWAP_CHAIN_DESC1 swap_desc{};
    swap_desc.Width = viewport_width_;
    swap_desc.Height = viewport_height_;
    swap_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    swap_desc.SampleDesc.Count = 1;
    swap_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    swap_desc.BufferCount = swap_chain_buffer_count;
    swap_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    swap_desc.Flags = swap_chain_flags_;

    ComPtr<IDXGISwapChain1> swap_chain1;
    check(
        factory_->CreateSwapChainForHwnd(command_queue_.Get(), window, &swap_desc, nullptr, nullptr, &swap_chain1),
        "CreateSwapChainForHwnd");
    factory_->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
    check(swap_chain1.As(&swap_chain_), "Query IDXGISwapChain3");

    ComPtr<IDXGISwapChain2> swap_chain2;
    if (SUCCEEDED(swap_chain_.As(&swap_chain2))) {
        swap_chain2->SetMaximumFrameLatency(1);
        frame_latency_waitable_object_ = swap_chain2->GetFrameLatencyWaitableObject();
    }

    D3D12_DESCRIPTOR_HEAP_DESC rtv_desc{};
    rtv_desc.NumDescriptors = swap_chain_buffer_count;
    rtv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    check(device_->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&rtv_heap_)), "Create RTV heap");
    rtv_descriptor_stride_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    D3D12_DESCRIPTOR_HEAP_DESC compute_heap_desc{};
    compute_heap_desc.NumDescriptors = cache_slot_count * compute_descriptors_per_slot;
    compute_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    compute_heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    check(device_->CreateDescriptorHeap(&compute_heap_desc, IID_PPV_ARGS(&compute_heap_)), "Create compute descriptor heap");
    srv_descriptor_stride_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    D3D12_DESCRIPTOR_HEAP_DESC present_heap_desc{};
    present_heap_desc.NumDescriptors = cache_slot_count * present_descriptors_per_slot;
    present_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    present_heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    check(device_->CreateDescriptorHeap(&present_heap_desc, IID_PPV_ARGS(&present_srv_heap_)), "Create present descriptor heap");

    for (UINT i = 0; i < swap_chain_buffer_count; ++i) {
        check(
            device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&command_allocators_[i])),
            "Create command allocator");
    }
    check(
        device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, command_allocators_[0].Get(), nullptr, IID_PPV_ARGS(&command_list_)),
        "Create command list");
    check(command_list_->Close(), "Close initial command list");
    check(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)), "Create D3D12 fence");

    create_pipelines();
    create_constant_buffers();
    create_tile_uarch_buffers();
    create_pbr_textures();
    create_timestamp_resources();
    create_swap_chain_targets();
    create_cache_targets();
}

Renderer::~Renderer() noexcept {
    try {
        flush();
    } catch (...) {
    }
    if (frame_latency_waitable_object_) {
        CloseHandle(frame_latency_waitable_object_);
        frame_latency_waitable_object_ = nullptr;
    }
}

std::uint32_t Renderer::directory_sram_bytes(TileShape shape) const {
    const TileDimensions dims = tile_dimensions_for_shape(shape);
    const std::uint32_t tiles_x = (viewport_width_ + dims.width - 1u) / dims.width;
    const std::uint32_t tiles_y = (viewport_height_ + dims.height - 1u) / dims.height;
    return tiles_x * tiles_y * 24u;
}

void Renderer::create_pipelines() {
    const std::filesystem::path dir = shader_directory();
    const auto feeder_cs = load_shader_bytecode(dir / L"tile_feeder_score_cs.cso");
    const auto admit_cs = load_shader_bytecode(dir / L"tile_queue_admit_cs.cso");
    const auto execute_cs = load_shader_bytecode(dir / L"tile_execute_cs.cso");
    const auto present_vs = load_shader_bytecode(dir / L"present_vs.cso");
    const auto present_ps = load_shader_bytecode(dir / L"present_ps.cso");

    D3D12_DESCRIPTOR_RANGE srv_range{};
    srv_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srv_range.NumDescriptors = 8;
    srv_range.BaseShaderRegister = 0;

    D3D12_DESCRIPTOR_RANGE uav_range{};
    uav_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uav_range.NumDescriptors = 9;
    uav_range.BaseShaderRegister = 0;
    uav_range.OffsetInDescriptorsFromTableStart = 8;

    D3D12_DESCRIPTOR_RANGE compute_ranges[2] = {srv_range, uav_range};

    D3D12_ROOT_PARAMETER compute_params[2]{};
    compute_params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    compute_params[0].Descriptor.ShaderRegister = 0;
    compute_params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    compute_params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    compute_params[1].DescriptorTable.NumDescriptorRanges = 2;
    compute_params[1].DescriptorTable.pDescriptorRanges = compute_ranges;
    compute_params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_STATIC_SAMPLER_DESC linear_sampler{};
    linear_sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    linear_sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    linear_sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    linear_sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    linear_sampler.ShaderRegister = 0;
    linear_sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_STATIC_SAMPLER_DESC aniso_sampler{};
    aniso_sampler.Filter = D3D12_FILTER_ANISOTROPIC;
    aniso_sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    aniso_sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    aniso_sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    aniso_sampler.MaxAnisotropy = 8;
    aniso_sampler.MaxLOD = D3D12_FLOAT32_MAX;
    aniso_sampler.ShaderRegister = 1;
    aniso_sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_STATIC_SAMPLER_DESC compute_samplers[2] = {linear_sampler, aniso_sampler};

    D3D12_ROOT_SIGNATURE_DESC compute_rs_desc{};
    compute_rs_desc.NumParameters = 2;
    compute_rs_desc.pParameters = compute_params;
    compute_rs_desc.NumStaticSamplers = 2;
    compute_rs_desc.pStaticSamplers = compute_samplers;

    ComPtr<ID3DBlob> serialized;
    ComPtr<ID3DBlob> errors;
    check(D3D12SerializeRootSignature(&compute_rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors), "Serialize compute root signature");
    check(
        device_->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&tile_root_signature_)),
        "Create compute root signature");

    D3D12_COMPUTE_PIPELINE_STATE_DESC cs_desc{};
    cs_desc.pRootSignature = tile_root_signature_.Get();
    cs_desc.CS = {feeder_cs.data(), feeder_cs.size()};
    check(device_->CreateComputePipelineState(&cs_desc, IID_PPV_ARGS(&feeder_score_pipeline_)), "Create feeder score PSO");

    cs_desc.CS = {admit_cs.data(), admit_cs.size()};
    check(device_->CreateComputePipelineState(&cs_desc, IID_PPV_ARGS(&queue_admit_pipeline_)), "Create queue admit PSO");

    cs_desc.CS = {execute_cs.data(), execute_cs.size()};
    check(device_->CreateComputePipelineState(&cs_desc, IID_PPV_ARGS(&tile_execute_pipeline_)), "Create tile execute PSO");

    D3D12_INDIRECT_ARGUMENT_DESC indirect_arg{};
    indirect_arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
    D3D12_COMMAND_SIGNATURE_DESC sig_desc{};
    sig_desc.ByteStride = sizeof(D3D12_DISPATCH_ARGUMENTS);
    sig_desc.NumArgumentDescs = 1;
    sig_desc.pArgumentDescs = &indirect_arg;
    check(device_->CreateCommandSignature(&sig_desc, nullptr, IID_PPV_ARGS(&dispatch_command_signature_)), "Create dispatch command signature");

    D3D12_DESCRIPTOR_RANGE present_srv_range{};
    present_srv_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    present_srv_range.NumDescriptors = 3;
    present_srv_range.BaseShaderRegister = 0;

    D3D12_ROOT_PARAMETER present_params[3]{};
    present_params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    present_params[0].Descriptor.ShaderRegister = 0;
    present_params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    present_params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    present_params[1].Descriptor.ShaderRegister = 1;
    present_params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    present_params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    present_params[2].DescriptorTable.NumDescriptorRanges = 1;
    present_params[2].DescriptorTable.pDescriptorRanges = &present_srv_range;
    present_params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_ROOT_SIGNATURE_DESC present_rs_desc{};
    present_rs_desc.NumParameters = 3;
    present_rs_desc.pParameters = present_params;
    present_rs_desc.NumStaticSamplers = 1;
    present_rs_desc.pStaticSamplers = &linear_sampler;
    present_rs_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    serialized.Reset();
    errors.Reset();
    check(D3D12SerializeRootSignature(&present_rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors), "Serialize present root signature");
    check(
        device_->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&present_root_signature_)),
        "Create present root signature");

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc{};
    pso_desc.pRootSignature = present_root_signature_.Get();
    pso_desc.VS = {present_vs.data(), present_vs.size()};
    pso_desc.PS = {present_ps.data(), present_ps.size()};
    pso_desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso_desc.SampleMask = UINT_MAX;
    pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso_desc.NumRenderTargets = 1;
    pso_desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    pso_desc.SampleDesc.Count = 1;
    check(device_->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&present_pipeline_)), "Create present PSO");
}

void Renderer::create_constant_buffers() {
    const D3D12_HEAP_PROPERTIES upload_props = upload_heap_props();
    const D3D12_RESOURCE_DESC tile_cb_desc = buffer_desc(tile_constant_stride * swap_chain_buffer_count);
    check(
        device_->CreateCommittedResource(&upload_props, D3D12_HEAP_FLAG_NONE, &tile_cb_desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&tile_constant_buffer_)),
        "Create tile constant buffer");
    check(tile_constant_buffer_->Map(0, nullptr, reinterpret_cast<void**>(&mapped_tile_constants_)), "Map tile constant buffer");

    const D3D12_RESOURCE_DESC present_cb_desc = buffer_desc(present_constant_stride * swap_chain_buffer_count);
    check(
        device_->CreateCommittedResource(&upload_props, D3D12_HEAP_FLAG_NONE, &present_cb_desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&present_constant_buffer_)),
        "Create present constant buffer");
    check(present_constant_buffer_->Map(0, nullptr, reinterpret_cast<void**>(&mapped_present_constants_)), "Map present constant buffer");

    const D3D12_RESOURCE_DESC hud_cb_desc = buffer_desc(hud_constant_stride * swap_chain_buffer_count);
    check(
        device_->CreateCommittedResource(&upload_props, D3D12_HEAP_FLAG_NONE, &hud_cb_desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&hud_constant_buffer_)),
        "Create HUD constant buffer");
    check(hud_constant_buffer_->Map(0, nullptr, reinterpret_cast<void**>(&mapped_hud_constants_)), "Map HUD constant buffer");
}

void Renderer::create_tile_uarch_buffers() {
    const D3D12_HEAP_PROPERTIES default_props = default_heap_props();
    const D3D12_HEAP_PROPERTIES upload_props = upload_heap_props();
    const D3D12_HEAP_PROPERTIES readback_props = readback_heap_props();

    const D3D12_RESOURCE_DESC queue_desc = buffer_desc(static_cast<std::uint64_t>(max_tile_capacity) * sizeof(std::uint32_t), D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    check(
        device_->CreateCommittedResource(&default_props, D3D12_HEAP_FLAG_NONE, &queue_desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&tile_job_queue_uav_)),
        "Create tile job queue buffer");
    check(
        device_->CreateCommittedResource(&default_props, D3D12_HEAP_FLAG_NONE, &queue_desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&tile_candidate_meta_uav_)),
        "Create tile candidate meta buffer");

    const std::uint64_t indirect_bytes = static_cast<std::uint64_t>(indirect_u32_count) * sizeof(std::uint32_t);
    const D3D12_RESOURCE_DESC indirect_desc = buffer_desc(indirect_bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    check(
        device_->CreateCommittedResource(&default_props, D3D12_HEAP_FLAG_NONE, &indirect_desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&tile_indirect_args_uav_)),
        "Create tile indirect args buffer");
    indirect_args_state_ = D3D12_RESOURCE_STATE_COMMON;

    const D3D12_RESOURCE_DESC dispatch_desc = buffer_desc(sizeof(D3D12_DISPATCH_ARGUMENTS));
    check(
        device_->CreateCommittedResource(&default_props, D3D12_HEAP_FLAG_NONE, &dispatch_desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&tile_dispatch_args_buffer_)),
        "Create tile dispatch args buffer");
    dispatch_args_state_ = D3D12_RESOURCE_STATE_COMMON;

    const D3D12_RESOURCE_DESC init_desc = buffer_desc(indirect_bytes);
    check(
        device_->CreateCommittedResource(&upload_props, D3D12_HEAP_FLAG_NONE, &init_desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&tile_indirect_args_init_upload_)),
        "Create tile indirect init upload");
    std::uint32_t* init_ptr = nullptr;
    check(tile_indirect_args_init_upload_->Map(0, nullptr, reinterpret_cast<void**>(&init_ptr)), "Map tile indirect init");
    std::memset(init_ptr, 0, static_cast<std::size_t>(indirect_bytes));
    init_ptr[0] = 0u;
    init_ptr[1] = 1u;
    init_ptr[2] = 1u;
    tile_indirect_args_init_upload_->Unmap(0, nullptr);

    const D3D12_RESOURCE_DESC rb_desc = buffer_desc(indirect_bytes * swap_chain_buffer_count);
    check(
        device_->CreateCommittedResource(&readback_props, D3D12_HEAP_FLAG_NONE, &rb_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&tile_stats_readback_)),
        "Create tile stats readback");
    check(tile_stats_readback_->Map(0, nullptr, reinterpret_cast<void**>(const_cast<std::uint32_t**>(&mapped_tile_stats_))), "Map tile stats readback");
}

void Renderer::create_pbr_textures() {
    constexpr UINT base_size = 512u;
    constexpr UINT mip_levels = 10u;
    constexpr UINT slice_count = 4u;
    constexpr UINT total_subresources = slice_count * mip_levels;

    auto hash2d = [](int x, int y, int seed) -> float {
        std::uint32_t h = static_cast<std::uint32_t>(x * 374761393 + y * 668265263 + seed * 2147483647);
        h = (h ^ (h >> 13u)) * 1274126177u;
        return static_cast<float>((h ^ (h >> 16u)) & 0xFFFFu) / 65535.0f;
    };

    auto smooth_noise = [&](float x, float y, int period, int seed) -> float {
        const int x0 = static_cast<int>(std::floor(x));
        const int y0 = static_cast<int>(std::floor(y));
        const float fx = x - static_cast<float>(x0);
        const float fy = y - static_cast<float>(y0);
        const float u = fx * fx * (3.0f - 2.0f * fx);
        const float v = fy * fy * (3.0f - 2.0f * fy);
        auto wrap = [&](int c) { return ((c % period) + period) % period; };
        const int wx0 = wrap(x0);
        const int wx1 = wrap(x0 + 1);
        const int wy0 = wrap(y0);
        const int wy1 = wrap(y0 + 1);
        const float a = hash2d(wx0, wy0, seed);
        const float b = hash2d(wx1, wy0, seed);
        const float c = hash2d(wx0, wy1, seed);
        const float d = hash2d(wx1, wy1, seed);
        return (a * (1.0f - u) + b * u) * (1.0f - v) + (c * (1.0f - u) + d * u) * v;
    };

    auto to_u8 = [](float v) -> std::uint8_t {
        return static_cast<std::uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
    };

    std::vector<std::vector<std::uint8_t>> albedo_mips(total_subresources);
    std::vector<std::vector<std::uint8_t>> nr_mips(total_subresources);
    std::vector<float> height_buf(static_cast<std::size_t>(base_size) * base_size);

    for (UINT slice = 0; slice < slice_count; ++slice) {
        const UINT sub0 = slice * mip_levels;
        auto& alb = albedo_mips[sub0];
        auto& nr = nr_mips[sub0];
        alb.resize(static_cast<std::size_t>(base_size) * base_size * 4u);
        nr.resize(static_cast<std::size_t>(base_size) * base_size * 4u);

        for (UINT y = 0; y < base_size; ++y) {
            for (UINT x = 0; x < base_size; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(base_size);
                const float v = static_cast<float>(y) / static_cast<float>(base_size);
                const float n1 = smooth_noise(u * 8.0f, v * 8.0f, 8, static_cast<int>(slice * 17 + 1));
                const float n2 = smooth_noise(u * 32.0f, v * 32.0f, 32, static_cast<int>(slice * 17 + 5));
                const float n3 = smooth_noise(u * 128.0f, v * 128.0f, 128, static_cast<int>(slice * 17 + 9));
                const float fbm = n1 * 0.55f + n2 * 0.30f + n3 * 0.15f;

                float r = 0.5f;
                float g = 0.5f;
                float b = 0.5f;
                float rough = 0.5f;
                float metal = 0.0f;
                float h = fbm;

                if (slice == 0u) {
                    const int tx = static_cast<int>(u * 4.0f);
                    const int ty = static_cast<int>(v * 4.0f);
                    const float lx = std::fmod(u * 4.0f, 1.0f);
                    const float ly = std::fmod(v * 4.0f, 1.0f);
                    const bool grout = (lx < 0.035f || lx > 0.965f || ly < 0.035f || ly > 0.965f);
                    const bool dark_tile = ((tx + ty) & 1) == 0;
                    const float puddle = smooth_noise(u * 3.0f, v * 3.0f, 3, 77);
                    const bool wet = (!grout) && (puddle > 0.58f);
                    const float base_l = grout ? 0.14f : (dark_tile ? 0.24f : 0.46f);
                    r = base_l * (0.86f + 0.24f * fbm);
                    g = base_l * (0.94f + 0.22f * fbm);
                    b = base_l * (1.02f + 0.20f * fbm);
                    if (wet) {
                        r *= 0.72f;
                        g *= 0.76f;
                        b *= 0.84f;
                    }
                    rough = grout ? 0.90f : (wet ? 0.10f : (0.48f + 0.28f * n2));
                    metal = wet ? 0.12f : 0.02f;
                    h = grout ? 0.12f : (0.55f + 0.25f * fbm + (wet ? 0.08f : 0.0f));
                } else if (slice == 1u) {
                    const int row = static_cast<int>(v * 8.0f);
                    const float shifted_u = std::fmod(u * 4.0f + ((row & 1) ? 0.5f : 0.0f), 1.0f);
                    const float ly = std::fmod(v * 8.0f, 1.0f);
                    const bool mortar = (shifted_u < 0.055f || shifted_u > 0.945f || ly < 0.09f || ly > 0.91f);
                    const bool trim = (v > 0.88f || v < 0.06f);
                    const float brick_var = hash2d(static_cast<int>(u * 4.0f + ((row & 1) ? 0.5f : 0.0f)), row, 31);
                    if (trim) {
                        const float brush = smooth_noise(u * 64.0f, v * 8.0f, 64, 41);
                        r = 0.56f + 0.14f * brush;
                        g = 0.62f + 0.14f * brush;
                        b = 0.68f + 0.14f * brush;
                        rough = 0.22f + 0.12f * brush;
                        metal = 0.88f;
                        h = 0.85f + 0.05f * brush;
                    } else if (mortar) {
                        r = 0.26f + 0.08f * n2;
                        g = 0.28f + 0.08f * n2;
                        b = 0.30f + 0.08f * n2;
                        rough = 0.92f;
                        metal = 0.0f;
                        h = 0.18f + 0.06f * n3;
                    } else {
                        r = (0.44f + 0.14f * brick_var) * (0.85f + 0.28f * fbm);
                        g = (0.31f + 0.09f * brick_var) * (0.85f + 0.28f * fbm);
                        b = (0.28f + 0.08f * brick_var) * (0.85f + 0.28f * fbm);
                        rough = 0.68f + 0.22f * n2;
                        metal = 0.0f;
                        h = 0.65f + 0.22f * fbm;
                    }
                } else if (slice == 2u) {
                    const float stripe_phase = std::fmod((u + v) * 4.0f, 1.0f);
                    const bool yellow_band = stripe_phase < 0.48f;
                    const float brush = smooth_noise(u * 8.0f, v * 96.0f, 96, 53);
                    const bool seam = (std::fmod(v * 4.0f, 1.0f) < 0.04f);
                    const float rx = std::fmod(u * 4.0f, 1.0f) - 0.5f;
                    const float ry = std::fmod(v * 4.0f, 1.0f) - 0.12f;
                    const bool rivet = (rx * rx + ry * ry) < 0.0025f;
                    if (seam) {
                        r = 0.10f; g = 0.12f; b = 0.14f;
                        rough = 0.75f; metal = 0.40f; h = 0.15f;
                    } else if (rivet) {
                        r = 0.78f; g = 0.80f; b = 0.84f;
                        rough = 0.16f; metal = 0.95f; h = 0.98f;
                    } else if (yellow_band) {
                        r = 0.90f * (0.88f + 0.18f * brush);
                        g = 0.48f * (0.88f + 0.18f * brush);
                        b = 0.10f * (0.88f + 0.18f * brush);
                        rough = 0.26f + 0.18f * n2;
                        metal = 0.25f;
                        h = 0.62f + 0.10f * brush;
                    } else {
                        r = 0.18f + 0.10f * brush;
                        g = 0.22f + 0.10f * brush;
                        b = 0.27f + 0.10f * brush;
                        rough = 0.20f + 0.15f * brush;
                        metal = 0.90f;
                        h = 0.58f + 0.12f * brush;
                    }
                } else {
                    const int cx = static_cast<int>(u * 8.0f);
                    const int cy = static_cast<int>(v * 8.0f);
                    const float lx = std::fmod(u * 8.0f, 1.0f);
                    const float ly = std::fmod(v * 8.0f, 1.0f);
                    const bool grid = (lx < 0.06f || ly < 0.06f);
                    const bool alt = ((cx + cy) & 1) == 0;
                    const float weave = 0.5f + 0.5f * std::sin(u * 125.66f) * std::sin(v * 125.66f);
                    if (grid) {
                        r = 0.86f; g = 0.92f; b = 0.96f;
                        rough = 0.14f; metal = 0.82f; h = 0.88f;
                    } else if (alt) {
                        r = 0.12f + 0.08f * weave;
                        g = 0.52f + 0.14f * weave;
                        b = 0.68f + 0.14f * weave;
                        rough = 0.18f + 0.12f * weave;
                        metal = 0.35f;
                        h = 0.50f + 0.18f * weave;
                    } else {
                        r = 0.20f + 0.10f * weave;
                        g = 0.25f + 0.10f * weave;
                        b = 0.32f + 0.10f * weave;
                        rough = 0.32f + 0.16f * weave;
                        metal = 0.65f;
                        h = 0.45f + 0.18f * weave;
                    }
                }

                const std::size_t idx = (static_cast<std::size_t>(y) * base_size + x) * 4u;
                alb[idx + 0u] = to_u8(r);
                alb[idx + 1u] = to_u8(g);
                alb[idx + 2u] = to_u8(b);
                alb[idx + 3u] = 255u;
                nr[idx + 2u] = to_u8(rough);
                nr[idx + 3u] = to_u8(metal);
                height_buf[static_cast<std::size_t>(y) * base_size + x] = h;
            }
        }

        for (UINT y = 0; y < base_size; ++y) {
            const UINT ym = (y + base_size - 1u) % base_size;
            const UINT yp = (y + 1u) % base_size;
            for (UINT x = 0; x < base_size; ++x) {
                const UINT xm = (x + base_size - 1u) % base_size;
                const UINT xp = (x + 1u) % base_size;
                const float dx = (height_buf[static_cast<std::size_t>(y) * base_size + xp] - height_buf[static_cast<std::size_t>(y) * base_size + xm]) * 2.8f;
                const float dy = (height_buf[static_cast<std::size_t>(yp) * base_size + x] - height_buf[static_cast<std::size_t>(ym) * base_size + x]) * 2.8f;
                const float inv_len = 1.0f / std::sqrt(dx * dx + dy * dy + 1.0f);
                const std::size_t idx = (static_cast<std::size_t>(y) * base_size + x) * 4u;
                nr[idx + 0u] = to_u8((-dx * inv_len) * 0.5f + 0.5f);
                nr[idx + 1u] = to_u8((-dy * inv_len) * 0.5f + 0.5f);
            }
        }

        for (UINT mip = 1u; mip < mip_levels; ++mip) {
            const UINT prev_w = std::max(1u, base_size >> (mip - 1u));
            const UINT cur_w = std::max(1u, base_size >> mip);
            const auto& prev_alb = albedo_mips[sub0 + mip - 1u];
            const auto& prev_nr = nr_mips[sub0 + mip - 1u];
            auto& cur_alb = albedo_mips[sub0 + mip];
            auto& cur_nr = nr_mips[sub0 + mip];
            cur_alb.resize(static_cast<std::size_t>(cur_w) * cur_w * 4u);
            cur_nr.resize(static_cast<std::size_t>(cur_w) * cur_w * 4u);
            for (UINT y = 0; y < cur_w; ++y) {
                for (UINT x = 0; x < cur_w; ++x) {
                    const UINT sx0 = x * 2u;
                    const UINT sy0 = y * 2u;
                    const UINT sx1 = std::min(sx0 + 1u, prev_w - 1u);
                    const UINT sy1 = std::min(sy0 + 1u, prev_w - 1u);
                    const std::size_t i00 = (static_cast<std::size_t>(sy0) * prev_w + sx0) * 4u;
                    const std::size_t i10 = (static_cast<std::size_t>(sy0) * prev_w + sx1) * 4u;
                    const std::size_t i01 = (static_cast<std::size_t>(sy1) * prev_w + sx0) * 4u;
                    const std::size_t i11 = (static_cast<std::size_t>(sy1) * prev_w + sx1) * 4u;
                    const std::size_t dst = (static_cast<std::size_t>(y) * cur_w + x) * 4u;
                    for (UINT c = 0; c < 4u; ++c) {
                        cur_alb[dst + c] = static_cast<std::uint8_t>((prev_alb[i00 + c] + prev_alb[i10 + c] + prev_alb[i01 + c] + prev_alb[i11 + c] + 2u) >> 2u);
                        cur_nr[dst + c] = static_cast<std::uint8_t>((prev_nr[i00 + c] + prev_nr[i10 + c] + prev_nr[i01 + c] + prev_nr[i11 + c] + 2u) >> 2u);
                    }
                }
            }
        }
    }

    D3D12_RESOURCE_DESC tex_desc{};
    tex_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    tex_desc.Width = base_size;
    tex_desc.Height = base_size;
    tex_desc.DepthOrArraySize = slice_count;
    tex_desc.MipLevels = mip_levels;
    tex_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    tex_desc.SampleDesc.Count = 1;
    tex_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    const D3D12_HEAP_PROPERTIES default_props = default_heap_props();
    const D3D12_HEAP_PROPERTIES upload_props = upload_heap_props();
    check(
        device_->CreateCommittedResource(&default_props, D3D12_HEAP_FLAG_NONE, &tex_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&pbr_albedo_array_)),
        "Create PBR albedo texture array");
    check(
        device_->CreateCommittedResource(&default_props, D3D12_HEAP_FLAG_NONE, &tex_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&pbr_normal_rough_array_)),
        "Create PBR normal/roughness texture array");

    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> layouts(total_subresources);
    std::vector<UINT> num_rows(total_subresources);
    std::vector<UINT64> row_sizes(total_subresources);
    UINT64 single_tex_bytes = 0;
    device_->GetCopyableFootprints(&tex_desc, 0, total_subresources, 0, layouts.data(), num_rows.data(), row_sizes.data(), &single_tex_bytes);
    const UINT64 second_offset = (single_tex_bytes + 511ULL) & ~511ULL;
    const UINT64 total_upload_bytes = second_offset + single_tex_bytes;

    ComPtr<ID3D12Resource> staging;
    const D3D12_RESOURCE_DESC staging_desc = buffer_desc(total_upload_bytes);
    check(
        device_->CreateCommittedResource(&upload_props, D3D12_HEAP_FLAG_NONE, &staging_desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&staging)),
        "Create PBR upload staging buffer");

    std::uint8_t* mapped = nullptr;
    check(staging->Map(0, nullptr, reinterpret_cast<void**>(&mapped)), "Map PBR staging buffer");
    for (UINT sub = 0; sub < total_subresources; ++sub) {
        const auto& fp = layouts[sub];
        const UINT mip_w = fp.Footprint.Width;
        const UINT row_bytes = mip_w * 4u;
        const auto& src_alb = albedo_mips[sub];
        const auto& src_nr = nr_mips[sub];
        for (UINT row = 0; row < num_rows[sub]; ++row) {
            std::memcpy(mapped + fp.Offset + static_cast<UINT64>(row) * fp.Footprint.RowPitch, src_alb.data() + static_cast<std::size_t>(row) * row_bytes, row_bytes);
            std::memcpy(mapped + second_offset + fp.Offset + static_cast<UINT64>(row) * fp.Footprint.RowPitch, src_nr.data() + static_cast<std::size_t>(row) * row_bytes, row_bytes);
        }
    }
    staging->Unmap(0, nullptr);

    check(command_allocators_[0]->Reset(), "Reset allocator for PBR upload");
    check(command_list_->Reset(command_allocators_[0].Get(), nullptr), "Reset cmdlist for PBR upload");

    for (UINT sub = 0; sub < total_subresources; ++sub) {
        D3D12_TEXTURE_COPY_LOCATION dst_alb{};
        dst_alb.pResource = pbr_albedo_array_.Get();
        dst_alb.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst_alb.SubresourceIndex = sub;
        D3D12_TEXTURE_COPY_LOCATION src_alb{};
        src_alb.pResource = staging.Get();
        src_alb.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src_alb.PlacedFootprint = layouts[sub];
        command_list_->CopyTextureRegion(&dst_alb, 0, 0, 0, &src_alb, nullptr);

        D3D12_TEXTURE_COPY_LOCATION dst_nr{};
        dst_nr.pResource = pbr_normal_rough_array_.Get();
        dst_nr.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst_nr.SubresourceIndex = sub;
        D3D12_TEXTURE_COPY_LOCATION src_nr{};
        src_nr.pResource = staging.Get();
        src_nr.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src_nr.PlacedFootprint = layouts[sub];
        src_nr.PlacedFootprint.Offset += second_offset;
        command_list_->CopyTextureRegion(&dst_nr, 0, 0, 0, &src_nr, nullptr);
    }

    D3D12_RESOURCE_BARRIER barriers[2]{};
    barriers[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barriers[0].Transition.pResource = pbr_albedo_array_.Get();
    barriers[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barriers[0].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    barriers[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barriers[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barriers[1].Transition.pResource = pbr_normal_rough_array_.Get();
    barriers[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barriers[1].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    barriers[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    command_list_->ResourceBarrier(2, barriers);

    check(command_list_->Close(), "Close PBR upload cmdlist");
    ID3D12CommandList* lists[] = {command_list_.Get()};
    command_queue_->ExecuteCommandLists(1, lists);
    flush();
}

void Renderer::create_timestamp_resources() {
    if (FAILED(command_queue_->GetTimestampFrequency(&timestamp_frequency_)) || timestamp_frequency_ == 0) {
        timestamp_frequency_ = 0;
        return;
    }
    D3D12_QUERY_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    heap_desc.Count = swap_chain_buffer_count * timestamps_per_frame;
    if (FAILED(device_->CreateQueryHeap(&heap_desc, IID_PPV_ARGS(&timestamp_heap_)))) {
        timestamp_frequency_ = 0;
        return;
    }
    const D3D12_HEAP_PROPERTIES readback_props = readback_heap_props();
    const D3D12_RESOURCE_DESC rb_desc = buffer_desc(static_cast<std::uint64_t>(heap_desc.Count) * sizeof(std::uint64_t));
    check(
        device_->CreateCommittedResource(&readback_props, D3D12_HEAP_FLAG_NONE, &rb_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&timestamp_readback_)),
        "Create timestamp readback");
    check(timestamp_readback_->Map(0, nullptr, reinterpret_cast<void**>(const_cast<std::uint64_t**>(&mapped_timestamps_))), "Map timestamp readback");
}

void Renderer::create_swap_chain_targets() {
    D3D12_CPU_DESCRIPTOR_HANDLE rtv_handle = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < swap_chain_buffer_count; ++i) {
        render_targets_[i].Reset();
        check(swap_chain_->GetBuffer(i, IID_PPV_ARGS(&render_targets_[i])), "Get swap chain buffer");
        device_->CreateRenderTargetView(render_targets_[i].Get(), nullptr, rtv_handle);
        rtv_handle.ptr += rtv_descriptor_stride_;
    }
}

void Renderer::create_cache_targets() {
    const D3D12_HEAP_PROPERTIES default_props = default_heap_props();
    dir_alloc_width_ = (viewport_width_ + 3u) / 4u;
    dir_alloc_height_ = (viewport_height_ + 3u) / 4u;

    auto make_tex = [&](UINT width, UINT height, DXGI_FORMAT format) {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = width;
        desc.Height = height;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = format;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        ComPtr<ID3D12Resource> resource;
        check(
            device_->CreateCommittedResource(&default_props, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&resource)),
            "Create cache target");
        return resource;
    };

    for (UINT i = 0; i < cache_slot_count; ++i) {
        cache_slots_[i].color_target = make_tex(viewport_width_, viewport_height_, DXGI_FORMAT_R16G16B16A16_FLOAT);
        cache_slots_[i].depth_target = make_tex(viewport_width_, viewport_height_, DXGI_FORMAT_R32_FLOAT);
        cache_slots_[i].vis_target = make_tex(viewport_width_, viewport_height_, DXGI_FORMAT_R32_UINT);
        cache_slots_[i].tile_dir_target = make_tex(dir_alloc_width_, dir_alloc_height_, DXGI_FORMAT_R32G32_UINT);
        cache_slots_[i].static_base_target = make_tex(viewport_width_, viewport_height_, DXGI_FORMAT_R16G16B16A16_FLOAT);
        cache_slots_[i].static_nrm_target = make_tex(viewport_width_, viewport_height_, DXGI_FORMAT_R16G16B16A16_FLOAT);
        cache_slots_[i].color_state = D3D12_RESOURCE_STATE_COMMON;
        cache_slots_[i].depth_state = D3D12_RESOURCE_STATE_COMMON;
        cache_slots_[i].vis_state = D3D12_RESOURCE_STATE_COMMON;
        cache_slots_[i].tile_dir_state = D3D12_RESOURCE_STATE_COMMON;
        cache_slots_[i].static_base_state = D3D12_RESOURCE_STATE_COMMON;
        cache_slots_[i].static_nrm_state = D3D12_RESOURCE_STATE_COMMON;
    }

    auto create_tex_srv = [&](ID3D12Resource* res, DXGI_FORMAT fmt, D3D12_CPU_DESCRIPTOR_HANDLE handle) {
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = fmt;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        device_->CreateShaderResourceView(res, &srv, handle);
    };

    auto create_tex_uav = [&](ID3D12Resource* res, DXGI_FORMAT fmt, D3D12_CPU_DESCRIPTOR_HANDLE handle) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format = fmt;
        uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        device_->CreateUnorderedAccessView(res, nullptr, &uav, handle);
    };

    auto create_structured_uav = [&](ID3D12Resource* res, UINT count, D3D12_CPU_DESCRIPTOR_HANDLE handle) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format = DXGI_FORMAT_UNKNOWN;
        uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        uav.Buffer.NumElements = count;
        uav.Buffer.StructureByteStride = sizeof(std::uint32_t);
        device_->CreateUnorderedAccessView(res, nullptr, &uav, handle);
    };

    auto create_raw_uav = [&](ID3D12Resource* res, UINT u32_count, D3D12_CPU_DESCRIPTOR_HANDLE handle) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format = DXGI_FORMAT_R32_TYPELESS;
        uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        uav.Buffer.NumElements = u32_count;
        uav.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        device_->CreateUnorderedAccessView(res, nullptr, &uav, handle);
    };

    auto create_tex_array_srv = [&](ID3D12Resource* res, DXGI_FORMAT fmt, UINT mips, UINT slices, D3D12_CPU_DESCRIPTOR_HANDLE handle) {
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = fmt;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2DArray.MipLevels = mips;
        srv.Texture2DArray.ArraySize = slices;
        device_->CreateShaderResourceView(res, &srv, handle);
    };

    for (UINT write_slot = 0; write_slot < cache_slot_count; ++write_slot) {
        const UINT read_slot = 1u - write_slot;
        D3D12_CPU_DESCRIPTOR_HANDLE h = compute_heap_->GetCPUDescriptorHandleForHeapStart();
        h.ptr += static_cast<SIZE_T>(write_slot * compute_descriptors_per_slot) * srv_descriptor_stride_;

        create_tex_srv(cache_slots_[read_slot].color_target.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, h);
        h.ptr += srv_descriptor_stride_;
        create_tex_srv(cache_slots_[read_slot].depth_target.Get(), DXGI_FORMAT_R32_FLOAT, h);
        h.ptr += srv_descriptor_stride_;
        create_tex_srv(cache_slots_[read_slot].vis_target.Get(), DXGI_FORMAT_R32_UINT, h);
        h.ptr += srv_descriptor_stride_;
        create_tex_srv(cache_slots_[read_slot].tile_dir_target.Get(), DXGI_FORMAT_R32G32_UINT, h);
        h.ptr += srv_descriptor_stride_;
        create_tex_array_srv(pbr_albedo_array_.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, 10u, 4u, h);
        h.ptr += srv_descriptor_stride_;
        create_tex_array_srv(pbr_normal_rough_array_.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, 10u, 4u, h);
        h.ptr += srv_descriptor_stride_;
        create_tex_srv(cache_slots_[read_slot].static_base_target.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, h);
        h.ptr += srv_descriptor_stride_;
        create_tex_srv(cache_slots_[read_slot].static_nrm_target.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, h);
        h.ptr += srv_descriptor_stride_;

        create_tex_uav(cache_slots_[write_slot].color_target.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, h);
        h.ptr += srv_descriptor_stride_;
        create_tex_uav(cache_slots_[write_slot].depth_target.Get(), DXGI_FORMAT_R32_FLOAT, h);
        h.ptr += srv_descriptor_stride_;
        create_tex_uav(cache_slots_[write_slot].vis_target.Get(), DXGI_FORMAT_R32_UINT, h);
        h.ptr += srv_descriptor_stride_;
        create_tex_uav(cache_slots_[write_slot].tile_dir_target.Get(), DXGI_FORMAT_R32G32_UINT, h);
        h.ptr += srv_descriptor_stride_;

        create_structured_uav(tile_job_queue_uav_.Get(), max_tile_capacity, h);
        h.ptr += srv_descriptor_stride_;
        create_structured_uav(tile_candidate_meta_uav_.Get(), max_tile_capacity, h);
        h.ptr += srv_descriptor_stride_;
        create_raw_uav(tile_indirect_args_uav_.Get(), indirect_u32_count, h);
        h.ptr += srv_descriptor_stride_;
        create_tex_uav(cache_slots_[write_slot].static_base_target.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, h);
        h.ptr += srv_descriptor_stride_;
        create_tex_uav(cache_slots_[write_slot].static_nrm_target.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, h);
    }

    for (UINT slot = 0; slot < cache_slot_count; ++slot) {
        D3D12_CPU_DESCRIPTOR_HANDLE h = present_srv_heap_->GetCPUDescriptorHandleForHeapStart();
        h.ptr += static_cast<SIZE_T>(slot * present_descriptors_per_slot) * srv_descriptor_stride_;
        create_tex_srv(cache_slots_[slot].color_target.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, h);
        h.ptr += srv_descriptor_stride_;
        create_tex_srv(cache_slots_[slot].tile_dir_target.Get(), DXGI_FORMAT_R32G32_UINT, h);
        h.ptr += srv_descriptor_stride_;
        create_tex_srv(cache_slots_[slot].depth_target.Get(), DXGI_FORMAT_R32_FLOAT, h);
    }

    capture_readback_buffer_.Reset();
    capture_readback_row_pitch_ = ((viewport_width_ * 4u) + 255u) & ~255u;
    const D3D12_HEAP_PROPERTIES readback_props = readback_heap_props();
    const D3D12_RESOURCE_DESC cap_desc = buffer_desc(static_cast<std::uint64_t>(capture_readback_row_pitch_) * viewport_height_);
    check(
        device_->CreateCommittedResource(&readback_props, D3D12_HEAP_FLAG_NONE, &cap_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&capture_readback_buffer_)),
        "Create capture readback buffer");

    has_valid_cache_ = false;
}

void Renderer::transition_resource(
    ID3D12GraphicsCommandList* cmd,
    ID3D12Resource* resource,
    D3D12_RESOURCE_STATES& current_state,
    D3D12_RESOURCE_STATES target_state) {
    if (current_state == target_state) {
        return;
    }
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.StateBefore = current_state;
    barrier.Transition.StateAfter = target_state;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cmd->ResourceBarrier(1, &barrier);
    current_state = target_state;
}

void Renderer::wait_for_fence(std::uint64_t value) {
    if (value == 0 || fence_->GetCompletedValue() >= value) {
        return;
    }
    check(fence_->SetEventOnCompletion(value, fence_event_.get()), "SetEventOnCompletion");
    const DWORD wait_res = WaitForSingleObject(fence_event_.get(), gpu_wait_timeout_ms);
    if (wait_res != WAIT_OBJECT_0) {
        const HRESULT removed = device_->GetDeviceRemovedReason();
        if (FAILED(removed)) {
            check(removed, "D3D12 device removed during wait");
        }
        throw std::runtime_error("Timed out waiting for D3D12 GPU fence");
    }
}

void Renderer::flush() {
    if (!command_queue_ || !fence_) {
        return;
    }
    const std::uint64_t value = next_fence_value_++;
    check(command_queue_->Signal(fence_.Get(), value), "Signal flush fence");
    wait_for_fence(value);
}

void Renderer::invalidate_cache() {
    has_valid_cache_ = false;
}

void Renderer::resize(UINT width, UINT height) {
    if (width < 160u || height < 120u) {
        return;
    }
    if (width == viewport_width_ && height == viewport_height_) {
        return;
    }
    flush();
    for (UINT i = 0; i < swap_chain_buffer_count; ++i) {
        render_targets_[i].Reset();
        buffer_fence_values_[i] = 0;
        buffer_has_data_[i] = false;
    }
    check(swap_chain_->ResizeBuffers(swap_chain_buffer_count, width, height, DXGI_FORMAT_R8G8B8A8_UNORM, swap_chain_flags_), "ResizeBuffers");
    viewport_width_ = width;
    viewport_height_ = height;
    has_acquired_slot_ = false;
    create_swap_chain_targets();
    create_cache_targets();
}

bool Renderer::wait_for_frame_slot() {
    if (frame_latency_waitable_object_) {
        WaitForSingleObjectEx(frame_latency_waitable_object_, 1000, TRUE);
    }
    pending_buffer_index_ = swap_chain_->GetCurrentBackBufferIndex();
    wait_for_fence(buffer_fence_values_[pending_buffer_index_]);
    has_acquired_slot_ = true;
    return true;
}

void Renderer::write_ppm_capture(const wchar_t* path) {
    if (!path || !capture_readback_buffer_) {
        return;
    }
    const std::uint8_t* mapped = nullptr;
    D3D12_RANGE read_range{0, static_cast<SIZE_T>(capture_readback_row_pitch_) * viewport_height_};
    check(capture_readback_buffer_->Map(0, &read_range, reinterpret_cast<void**>(const_cast<std::uint8_t**>(&mapped))), "Map capture readback");
    std::ofstream out(std::filesystem::path(path), std::ios::binary);
    if (out) {
        out << "P6\n" << viewport_width_ << " " << viewport_height_ << "\n255\n";
        std::vector<std::uint8_t> row_rgb(static_cast<std::size_t>(viewport_width_) * 3u);
        for (UINT y = 0; y < viewport_height_; ++y) {
            const std::uint8_t* src = mapped + static_cast<std::size_t>(y) * capture_readback_row_pitch_;
            for (UINT x = 0; x < viewport_width_; ++x) {
                row_rgb[x * 3u + 0u] = src[x * 4u + 0u];
                row_rgb[x * 3u + 1u] = src[x * 4u + 1u];
                row_rgb[x * 3u + 2u] = src[x * 4u + 2u];
            }
            out.write(reinterpret_cast<const char*>(row_rgb.data()), static_cast<std::streamsize>(row_rgb.size()));
        }
    }
    D3D12_RANGE empty_range{0, 0};
    capture_readback_buffer_->Unmap(0, &empty_range);
}

FrameExecutionResult Renderer::render_and_present(const RenderFrameConfig& config, FramePacer& pacer) {
    if (!has_acquired_slot_) {
        wait_for_frame_slot();
    }
    const UINT buffer_index = pending_buffer_index_;
    has_acquired_slot_ = false;

    FrameExecutionResult result{};
    if (buffer_has_data_[buffer_index]) {
        result.has_completed_metrics = true;
        if (timestamp_frequency_ > 0 && mapped_timestamps_) {
            const std::uint64_t* ts = mapped_timestamps_ + static_cast<std::size_t>(buffer_index) * timestamps_per_frame;
            auto delta_us = [&](std::uint64_t a, std::uint64_t b) -> std::int64_t {
                if (b <= a) return 0;
                return static_cast<std::int64_t>(((b - a) * 1000000ULL) / timestamp_frequency_);
            };
            result.feeder_gpu_us = delta_us(ts[0], ts[1]);
            result.queue_gpu_us = delta_us(ts[1], ts[2]);
            result.execute_gpu_us = delta_us(ts[2], ts[3]);
            result.present_gpu_us = delta_us(ts[3], ts[4]);
        }
        if (mapped_tile_stats_) {
            const std::uint32_t* st = mapped_tile_stats_ + static_cast<std::size_t>(buffer_index) * indirect_u32_count;
            result.tile_metrics.total_tiles = st[3];
            result.tile_metrics.cached_tiles = st[4];
            result.tile_metrics.shaded_tiles = st[5];
            result.tile_metrics.coarse_tiles = st[6];
            result.tile_metrics.starved_trailing_tiles = st[7];
            result.tile_metrics.evicted_deferred_tiles = st[8];
            result.tile_metrics.dirty_pixel_count = st[9];
            result.tile_metrics.shaded_pixel_count = st[10];
            result.tile_metrics.leading_edge_admitted = st[11];
            result.tile_metrics.light_invalidated_tiles = st[14];
            if (st[4] > 0u) {
                result.tile_metrics.mean_cache_age_x100 = static_cast<std::uint32_t>(
                    (static_cast<std::uint64_t>(st[12]) * 100ULL) / static_cast<std::uint64_t>(st[4]));
            }
        }
    }

    const TileDimensions tile_dims = tile_dimensions_for_shape(config.tile_shape);
    const std::uint32_t tiles_x = (viewport_width_ + tile_dims.width - 1u) / tile_dims.width;
    const std::uint32_t tiles_y = (viewport_height_ + tile_dims.height - 1u) / tile_dims.height;
    const std::uint32_t total_tiles = tiles_x * tiles_y;
    const std::uint32_t morton_side = next_power_of_two(std::max(tiles_x, tiles_y));
    const std::uint32_t morton_limit = morton_side * morton_side;

    const bool use_prev = config.cache_reuse_enabled && has_valid_cache_ && !config.snapshot.discontinuity;
    const std::uint32_t effective_budget = config.cache_reuse_enabled
        ? std::max<std::uint32_t>(1u, (total_tiles * static_cast<std::uint32_t>(std::clamp(config.tile_budget_pct, 1, 100))) / 100u)
        : total_tiles;

    const float aspect = static_cast<float>(viewport_width_) / static_cast<float>(viewport_height_);
    const CameraBasis& cam = config.snapshot.camera;
    const CameraBasis& prev_cam = config.snapshot.previous_camera;
    const float tan_x = cam.tan_half_fov_y * aspect;
    const float prev_tan_x = prev_cam.tan_half_fov_y * aspect;

    TileUarchConstantsData tile_cb{};
    tile_cb.camera_position_tan_y[0] = cam.position.x;
    tile_cb.camera_position_tan_y[1] = cam.position.y;
    tile_cb.camera_position_tan_y[2] = cam.position.z;
    tile_cb.camera_position_tan_y[3] = cam.tan_half_fov_y;
    tile_cb.camera_right_tan_x[0] = cam.right.x;
    tile_cb.camera_right_tan_x[1] = cam.right.y;
    tile_cb.camera_right_tan_x[2] = cam.right.z;
    tile_cb.camera_right_tan_x[3] = tan_x;
    tile_cb.camera_up_rcp_width[0] = cam.up.x;
    tile_cb.camera_up_rcp_width[1] = cam.up.y;
    tile_cb.camera_up_rcp_width[2] = cam.up.z;
    tile_cb.camera_up_rcp_width[3] = 1.0f / static_cast<float>(viewport_width_);
    tile_cb.camera_forward_rcp_height[0] = cam.forward.x;
    tile_cb.camera_forward_rcp_height[1] = cam.forward.y;
    tile_cb.camera_forward_rcp_height[2] = cam.forward.z;
    tile_cb.camera_forward_rcp_height[3] = 1.0f / static_cast<float>(viewport_height_);

    tile_cb.previous_camera_position_rcp_tan_y[0] = prev_cam.position.x;
    tile_cb.previous_camera_position_rcp_tan_y[1] = prev_cam.position.y;
    tile_cb.previous_camera_position_rcp_tan_y[2] = prev_cam.position.z;
    tile_cb.previous_camera_position_rcp_tan_y[3] = 1.0f / std::max(prev_cam.tan_half_fov_y, 1e-4f);
    tile_cb.previous_camera_right_rcp_tan_x[0] = prev_cam.right.x;
    tile_cb.previous_camera_right_rcp_tan_x[1] = prev_cam.right.y;
    tile_cb.previous_camera_right_rcp_tan_x[2] = prev_cam.right.z;
    tile_cb.previous_camera_right_rcp_tan_x[3] = 1.0f / std::max(prev_tan_x, 1e-4f);
    tile_cb.previous_camera_up_cut[0] = prev_cam.up.x;
    tile_cb.previous_camera_up_cut[1] = prev_cam.up.y;
    tile_cb.previous_camera_up_cut[2] = prev_cam.up.z;
    tile_cb.previous_camera_up_cut[3] = config.snapshot.discontinuity ? 1.0f : 0.0f;
    tile_cb.previous_camera_forward_time[0] = prev_cam.forward.x;
    tile_cb.previous_camera_forward_time[1] = prev_cam.forward.y;
    tile_cb.previous_camera_forward_time[2] = prev_cam.forward.z;
    tile_cb.previous_camera_forward_time[3] = static_cast<float>(config.snapshot.scene_time_seconds);

    tile_cb.ball_center_stress[0] = config.snapshot.ball_center.x;
    tile_cb.ball_center_stress[1] = config.snapshot.ball_center.y;
    tile_cb.ball_center_stress[2] = config.snapshot.ball_center.z;
    tile_cb.ball_center_stress[3] = static_cast<float>(config.shader_load_iters);
    tile_cb.previous_ball_center_unused[0] = config.snapshot.previous_ball_center.x;
    tile_cb.previous_ball_center_unused[1] = config.snapshot.previous_ball_center.y;
    tile_cb.previous_ball_center_unused[2] = config.snapshot.previous_ball_center.z;
    tile_cb.previous_ball_center_unused[3] = config.decoupled_light_enabled ? 1.0f : 0.0f;

    tile_cb.motion_4d_params[0] = config.snapshot.motion_4d.lead_dir_x;
    tile_cb.motion_4d_params[1] = config.snapshot.motion_4d.lead_dir_y;
    tile_cb.motion_4d_params[2] = config.snapshot.motion_4d.motion_speed;
    tile_cb.motion_4d_params[3] = config.snapshot.motion_4d.decel_boost;
    tile_cb.motion_4d_extra[0] = config.snapshot.motion_4d.forward_foe_weight;
    tile_cb.motion_4d_extra[1] = config.snapshot.motion_4d.angular_speed_deg_s;
    tile_cb.motion_4d_extra[2] = static_cast<float>(static_cast<std::int32_t>(config.load_kind));
    tile_cb.motion_4d_extra[3] = (config.tile_shape == TileShape::hier_16x16) ? 1.0f : 0.0f;

    tile_cb.tile_grid_params[0] = tile_dims.width;
    tile_cb.tile_grid_params[1] = tile_dims.height;
    tile_cb.tile_grid_params[2] = tiles_x;
    tile_cb.tile_grid_params[3] = tiles_y;
    tile_cb.viewport_and_budget[0] = viewport_width_;
    tile_cb.viewport_and_budget[1] = viewport_height_;
    tile_cb.viewport_and_budget[2] = effective_budget;
    tile_cb.viewport_and_budget[3] = morton_limit;
    tile_cb.policy_flags[0] = use_prev ? 1u : 0u;
    tile_cb.policy_flags[1] = config.coarse_blur_enabled ? 1u : 0u;
    tile_cb.policy_flags[2] = config.leading_edge_enabled ? 1u : 0u;
    tile_cb.policy_flags[3] = static_cast<std::uint32_t>(config.snapshot.frame_id & 0xFFFFFFFFULL);

    tile_cb.light0_pos_radius[0] = config.snapshot.light0_position.x;
    tile_cb.light0_pos_radius[1] = config.snapshot.light0_position.y;
    tile_cb.light0_pos_radius[2] = config.snapshot.light0_position.z;
    tile_cb.light0_pos_radius[3] = 6.5f;
    tile_cb.prev_light0_pos_inval[0] = config.snapshot.previous_light0_position.x;
    tile_cb.prev_light0_pos_inval[1] = config.snapshot.previous_light0_position.y;
    tile_cb.prev_light0_pos_inval[2] = config.snapshot.previous_light0_position.z;
    tile_cb.prev_light0_pos_inval[3] = config.light_inval_enabled ? 1.0f : 0.0f;

    tile_cb.light1_pos_radius[0] = config.snapshot.ball_center.x;
    tile_cb.light1_pos_radius[1] = config.snapshot.ball_center.y;
    tile_cb.light1_pos_radius[2] = config.snapshot.ball_center.z;
    tile_cb.light1_pos_radius[3] = 3.2f;
    tile_cb.prev_light1_pos_pbr[0] = config.snapshot.previous_ball_center.x;
    tile_cb.prev_light1_pos_pbr[1] = config.snapshot.previous_ball_center.y;
    tile_cb.prev_light1_pos_pbr[2] = config.snapshot.previous_ball_center.z;
    tile_cb.prev_light1_pos_pbr[3] = config.pbr_enabled ? 1.0f : 0.0f;

    std::memcpy(mapped_tile_constants_ + static_cast<std::size_t>(buffer_index) * tile_constant_stride, &tile_cb, sizeof(tile_cb));

    PresentConstantsData present_cb{};
    present_cb.viewport_and_flags[0] = static_cast<float>(viewport_width_);
    present_cb.viewport_and_flags[1] = static_cast<float>(viewport_height_);
    present_cb.viewport_and_flags[2] = static_cast<float>(
        config.tile_grid_enabled ? static_cast<std::int32_t>(config.diagnostic_view) : static_cast<std::int32_t>(DiagnosticView::final_color));
    present_cb.viewport_and_flags[3] = config.overlay_enabled ? 1.0f : 0.0f;
    present_cb.motion_arrow_params[0] = config.snapshot.motion_4d.lead_dir_x;
    present_cb.motion_arrow_params[1] = config.snapshot.motion_4d.lead_dir_y;
    present_cb.motion_arrow_params[2] = config.snapshot.motion_4d.motion_speed;
    present_cb.motion_arrow_params[3] = config.snapshot.motion_4d.forward_foe_weight;
    present_cb.tile_grid_params[0] = tile_dims.width;
    present_cb.tile_grid_params[1] = tile_dims.height;
    present_cb.tile_grid_params[2] = tiles_x;
    present_cb.tile_grid_params[3] = tiles_y;
    present_cb.visual_flags[0] = config.coarse_blur_enabled ? 1.0f : 0.0f;
    present_cb.visual_flags[1] = config.tile_grid_enabled ? 1.0f : 0.0f;

    std::memcpy(mapped_present_constants_ + static_cast<std::size_t>(buffer_index) * present_constant_stride, &present_cb, sizeof(present_cb));

    HudConstantsData hud_cb{};
    if (config.hud && config.overlay_enabled) {
        const float panel_w = std::min(780.0f, static_cast<float>(viewport_width_) - 24.0f);
        const float panel_h = 154.0f;
        hud_cb.hud_panel_rect[0] = 12.0f;
        hud_cb.hud_panel_rect[1] = 12.0f;
        hud_cb.hud_panel_rect[2] = panel_w;
        hud_cb.hud_panel_rect[3] = panel_h;
        hud_cb.hud_graph_rect[0] = 22.0f;
        hud_cb.hud_graph_rect[1] = 92.0f;
        hud_cb.hud_graph_rect[2] = std::max(panel_w - 20.0f, 120.0f);
        hud_cb.hud_graph_rect[3] = 64.0f;
        hud_cb.hud_graph_scale[0] = config.hud->max_graph_ms;
        hud_cb.hud_graph_scale[1] = config.hud->target_frame_ms;
        hud_cb.hud_graph_scale[2] = 0.0f;
        hud_cb.hud_graph_scale[3] = static_cast<float>(config.hud->write_head);
        hud_cb.hud_text_meta[0] = 4u;
        hud_cb.hud_text_meta[1] = 64u;
        hud_cb.hud_text_meta[2] = 2u;
        hud_cb.hud_text_meta[3] = 0u;
        std::memcpy(hud_cb.hud_text_packed, config.hud->lines, sizeof(config.hud->lines));
        for (std::size_t s = 0; s < hud_graph_sample_count; ++s) {
            hud_cb.hud_graph_samples[s][0] = config.hud->samples[s].present_interval_ms;
            hud_cb.hud_graph_samples[s][1] = config.hud->samples[s].gpu_total_ms;
            hud_cb.hud_graph_samples[s][2] = config.hud->samples[s].shaded_ratio;
            hud_cb.hud_graph_samples[s][3] = 0.0f;
        }
    }
    std::memcpy(mapped_hud_constants_ + static_cast<std::size_t>(buffer_index) * hud_constant_stride, &hud_cb, sizeof(hud_cb));

    const UINT write_slot = active_write_slot_;
    const UINT read_slot = 1u - write_slot;

    check(command_allocators_[buffer_index]->Reset(), "Reset command allocator");
    check(command_list_->Reset(command_allocators_[buffer_index].Get(), nullptr), "Reset command list");

    transition_resource(command_list_.Get(), cache_slots_[read_slot].color_target.Get(), cache_slots_[read_slot].color_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition_resource(command_list_.Get(), cache_slots_[read_slot].depth_target.Get(), cache_slots_[read_slot].depth_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition_resource(command_list_.Get(), cache_slots_[read_slot].vis_target.Get(), cache_slots_[read_slot].vis_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition_resource(command_list_.Get(), cache_slots_[read_slot].tile_dir_target.Get(), cache_slots_[read_slot].tile_dir_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition_resource(command_list_.Get(), cache_slots_[read_slot].static_base_target.Get(), cache_slots_[read_slot].static_base_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition_resource(command_list_.Get(), cache_slots_[read_slot].static_nrm_target.Get(), cache_slots_[read_slot].static_nrm_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    transition_resource(command_list_.Get(), cache_slots_[write_slot].color_target.Get(), cache_slots_[write_slot].color_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    transition_resource(command_list_.Get(), cache_slots_[write_slot].depth_target.Get(), cache_slots_[write_slot].depth_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    transition_resource(command_list_.Get(), cache_slots_[write_slot].vis_target.Get(), cache_slots_[write_slot].vis_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    transition_resource(command_list_.Get(), cache_slots_[write_slot].tile_dir_target.Get(), cache_slots_[write_slot].tile_dir_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    transition_resource(command_list_.Get(), cache_slots_[write_slot].static_base_target.Get(), cache_slots_[write_slot].static_base_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    transition_resource(command_list_.Get(), cache_slots_[write_slot].static_nrm_target.Get(), cache_slots_[write_slot].static_nrm_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    const std::uint64_t indirect_bytes = static_cast<std::uint64_t>(indirect_u32_count) * sizeof(std::uint32_t);
    transition_resource(command_list_.Get(), tile_indirect_args_uav_.Get(), indirect_args_state_, D3D12_RESOURCE_STATE_COPY_DEST);
    command_list_->CopyBufferRegion(tile_indirect_args_uav_.Get(), 0, tile_indirect_args_init_upload_.Get(), 0, indirect_bytes);
    transition_resource(command_list_.Get(), tile_indirect_args_uav_.Get(), indirect_args_state_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    const UINT ts_base = buffer_index * timestamps_per_frame;
    if (timestamp_frequency_ > 0 && timestamp_heap_) {
        command_list_->EndQuery(timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, ts_base + 0u);
    }

    ID3D12DescriptorHeap* compute_heaps[] = {compute_heap_.Get()};
    command_list_->SetDescriptorHeaps(1, compute_heaps);
    command_list_->SetComputeRootSignature(tile_root_signature_.Get());
    command_list_->SetComputeRootConstantBufferView(
        0,
        tile_constant_buffer_->GetGPUVirtualAddress() + static_cast<std::uint64_t>(buffer_index) * tile_constant_stride);
    D3D12_GPU_DESCRIPTOR_HANDLE compute_gpu_handle = compute_heap_->GetGPUDescriptorHandleForHeapStart();
    compute_gpu_handle.ptr += static_cast<UINT64>(write_slot * compute_descriptors_per_slot) * srv_descriptor_stride_;
    command_list_->SetComputeRootDescriptorTable(1, compute_gpu_handle);

    command_list_->SetPipelineState(feeder_score_pipeline_.Get());
    command_list_->Dispatch(tiles_x, tiles_y, 1u);

    D3D12_RESOURCE_BARRIER uav_barrier{};
    uav_barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    uav_barrier.UAV.pResource = nullptr;
    command_list_->ResourceBarrier(1, &uav_barrier);

    if (timestamp_frequency_ > 0 && timestamp_heap_) {
        command_list_->EndQuery(timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, ts_base + 1u);
    }

    command_list_->SetPipelineState(queue_admit_pipeline_.Get());
    command_list_->Dispatch((morton_limit + 255u) / 256u, 1u, 1u);
    command_list_->ResourceBarrier(1, &uav_barrier);

    if (timestamp_frequency_ > 0 && timestamp_heap_) {
        command_list_->EndQuery(timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, ts_base + 2u);
    }

    transition_resource(command_list_.Get(), tile_indirect_args_uav_.Get(), indirect_args_state_, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition_resource(command_list_.Get(), tile_dispatch_args_buffer_.Get(), dispatch_args_state_, D3D12_RESOURCE_STATE_COPY_DEST);
    command_list_->CopyBufferRegion(tile_dispatch_args_buffer_.Get(), 0, tile_indirect_args_uav_.Get(), 0, sizeof(D3D12_DISPATCH_ARGUMENTS));
    transition_resource(command_list_.Get(), tile_dispatch_args_buffer_.Get(), dispatch_args_state_, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    transition_resource(command_list_.Get(), tile_indirect_args_uav_.Get(), indirect_args_state_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    command_list_->SetPipelineState(tile_execute_pipeline_.Get());
    command_list_->ExecuteIndirect(dispatch_command_signature_.Get(), 1u, tile_dispatch_args_buffer_.Get(), 0, nullptr, 0);
    command_list_->ResourceBarrier(1, &uav_barrier);

    if (timestamp_frequency_ > 0 && timestamp_heap_) {
        command_list_->EndQuery(timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, ts_base + 3u);
    }

    transition_resource(command_list_.Get(), tile_indirect_args_uav_.Get(), indirect_args_state_, D3D12_RESOURCE_STATE_COPY_SOURCE);
    command_list_->CopyBufferRegion(
        tile_stats_readback_.Get(),
        static_cast<std::uint64_t>(buffer_index) * indirect_bytes,
        tile_indirect_args_uav_.Get(),
        0,
        indirect_bytes);

    transition_resource(command_list_.Get(), cache_slots_[write_slot].color_target.Get(), cache_slots_[write_slot].color_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    transition_resource(command_list_.Get(), cache_slots_[write_slot].tile_dir_target.Get(), cache_slots_[write_slot].tile_dir_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    transition_resource(command_list_.Get(), cache_slots_[write_slot].depth_target.Get(), cache_slots_[write_slot].depth_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

    D3D12_RESOURCE_BARRIER bb_to_rtv{};
    bb_to_rtv.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bb_to_rtv.Transition.pResource = render_targets_[buffer_index].Get();
    bb_to_rtv.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    bb_to_rtv.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    bb_to_rtv.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    command_list_->ResourceBarrier(1, &bb_to_rtv);

    D3D12_CPU_DESCRIPTOR_HANDLE rtv_handle = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
    rtv_handle.ptr += static_cast<SIZE_T>(buffer_index) * rtv_descriptor_stride_;
    command_list_->OMSetRenderTargets(1, &rtv_handle, FALSE, nullptr);

    D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(viewport_width_), static_cast<float>(viewport_height_), 0.0f, 1.0f};
    D3D12_RECT scissor{0, 0, static_cast<LONG>(viewport_width_), static_cast<LONG>(viewport_height_)};
    command_list_->RSSetViewports(1, &vp);
    command_list_->RSSetScissorRects(1, &scissor);

    ID3D12DescriptorHeap* present_heaps[] = {present_srv_heap_.Get()};
    command_list_->SetDescriptorHeaps(1, present_heaps);
    command_list_->SetGraphicsRootSignature(present_root_signature_.Get());
    command_list_->SetPipelineState(present_pipeline_.Get());
    command_list_->SetGraphicsRootConstantBufferView(
        0,
        present_constant_buffer_->GetGPUVirtualAddress() + static_cast<std::uint64_t>(buffer_index) * present_constant_stride);
    command_list_->SetGraphicsRootConstantBufferView(
        1,
        hud_constant_buffer_->GetGPUVirtualAddress() + static_cast<std::uint64_t>(buffer_index) * hud_constant_stride);
    D3D12_GPU_DESCRIPTOR_HANDLE present_gpu_handle = present_srv_heap_->GetGPUDescriptorHandleForHeapStart();
    present_gpu_handle.ptr += static_cast<UINT64>(write_slot * present_descriptors_per_slot) * srv_descriptor_stride_;
    command_list_->SetGraphicsRootDescriptorTable(2, present_gpu_handle);
    command_list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    command_list_->DrawInstanced(3u, 1u, 0u, 0u);

    if (timestamp_frequency_ > 0 && timestamp_heap_) {
        command_list_->EndQuery(timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, ts_base + 4u);
        command_list_->ResolveQueryData(
            timestamp_heap_.Get(),
            D3D12_QUERY_TYPE_TIMESTAMP,
            ts_base,
            timestamps_per_frame,
            timestamp_readback_.Get(),
            static_cast<std::uint64_t>(ts_base) * sizeof(std::uint64_t));
    }

    if (config.capture_output_path) {
        D3D12_RESOURCE_BARRIER bb_to_copy{};
        bb_to_copy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bb_to_copy.Transition.pResource = render_targets_[buffer_index].Get();
        bb_to_copy.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        bb_to_copy.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        bb_to_copy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        command_list_->ResourceBarrier(1, &bb_to_copy);

        D3D12_TEXTURE_COPY_LOCATION src_loc{};
        src_loc.pResource = render_targets_[buffer_index].Get();
        src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_TEXTURE_COPY_LOCATION dst_loc{};
        dst_loc.pResource = capture_readback_buffer_.Get();
        dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst_loc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        dst_loc.PlacedFootprint.Footprint.Width = viewport_width_;
        dst_loc.PlacedFootprint.Footprint.Height = viewport_height_;
        dst_loc.PlacedFootprint.Footprint.Depth = 1;
        dst_loc.PlacedFootprint.Footprint.RowPitch = capture_readback_row_pitch_;
        command_list_->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);

        D3D12_RESOURCE_BARRIER bb_to_present{};
        bb_to_present.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bb_to_present.Transition.pResource = render_targets_[buffer_index].Get();
        bb_to_present.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
        bb_to_present.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        bb_to_present.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        command_list_->ResourceBarrier(1, &bb_to_present);
    } else {
        D3D12_RESOURCE_BARRIER bb_to_present{};
        bb_to_present.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bb_to_present.Transition.pResource = render_targets_[buffer_index].Get();
        bb_to_present.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        bb_to_present.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        bb_to_present.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        command_list_->ResourceBarrier(1, &bb_to_present);
    }

    check(command_list_->Close(), "Close command list");
    ID3D12CommandList* lists[] = {command_list_.Get()};
    command_queue_->ExecuteCommandLists(1, lists);

    result.missed_deadline = pacer.wait_for_present_deadline();

    const UINT sync_interval = config.vsync_enabled ? 1u : 0u;
    const UINT present_flags = (!config.vsync_enabled && allow_tearing_supported_) ? DXGI_PRESENT_ALLOW_TEARING : 0u;
    check(swap_chain_->Present(sync_interval, present_flags), "SwapChain Present");

    const std::uint64_t signal_value = next_fence_value_++;
    check(command_queue_->Signal(fence_.Get(), signal_value), "Signal frame fence");
    buffer_fence_values_[buffer_index] = signal_value;
    buffer_has_data_[buffer_index] = true;

    if (config.capture_output_path) {
        wait_for_fence(signal_value);
        write_ppm_capture(config.capture_output_path);
    }

    active_write_slot_ = read_slot;
    has_valid_cache_ = true;
    return result;
}

}
