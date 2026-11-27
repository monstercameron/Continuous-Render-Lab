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
    std::uint32_t anchor_ctrl[4];
    std::uint32_t uarch_v2_flags[4];
    float anchor_time_params[4];
    std::uint32_t world_lighting_params[4];
};

struct AnchorPoseGpuData {
    float pos_rcptany[4];
    float right_rcptanx[4];
    float up_time[4];
    float fwd_gen[4];
    float meta_extra[4];
};

struct PresentConstantsData {
    float viewport_and_flags[4];
    float motion_arrow_params[4];
    std::uint32_t tile_grid_params[4];
    float visual_flags[4];
    float cur_cam_pos_tany[4];
    float cur_cam_right_tanx[4];
    float cur_cam_up_warp[4];
    float cur_cam_fwd_unused[4];
    float pub_cam_pos_rcptany[4];
    float pub_cam_right_rcptanx[4];
    float pub_cam_up_unused[4];
    float pub_cam_fwd_unused[4];
};

struct HudConstantsData {
    float hud_panel_rect[4];
    float hud_graph_rect[4];
    float hud_graph_scale[4];
    std::uint32_t hud_text_meta[4];
    std::uint32_t hud_text_packed[64];
    float hud_graph_samples[hud_graph_sample_count][4];
};

struct RangeSceneConstantsData {
    float camera_position_tan_y[4];
    float camera_right_tan_x[4];
    float camera_up_rcp_width[4];
    float camera_forward_rcp_height[4];
    float previous_camera_position_rcp_tan_y[4];
    float previous_camera_right_rcp_tan_x[4];
    float previous_camera_up_cut[4];
    float previous_camera_forward_time[4];
    float muzzle_light_pos_intensity[4];
    float range_flags[4];
    std::uint32_t world_lighting_params[4];
};

static_assert(sizeof(TileUarchConstantsData) <= 512);
static_assert(sizeof(AnchorPoseGpuData) == 80);
static_assert(sizeof(PresentConstantsData) <= 512);
static_assert(sizeof(HudConstantsData) <= 2560);
static_assert(sizeof(RangeSceneConstantsData) <= 256);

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
    : fence_event_(CreateEventW(nullptr, FALSE, FALSE, nullptr), "Create D3D12 fence event"),
      paint_fence_event_(CreateEventW(nullptr, FALSE, FALSE, nullptr), "Create D3D12 paint fence event") {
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

    D3D12_COMMAND_QUEUE_DESC paint_queue_desc{};
    paint_queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    paint_queue_desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    check(device_->CreateCommandQueue(&paint_queue_desc, IID_PPV_ARGS(&paint_queue_)), "Create paint queue");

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
    compute_heap_desc.NumDescriptors = cache_slot_count * cache_slot_count * compute_descriptors_per_slot;
    compute_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    compute_heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    check(device_->CreateDescriptorHeap(&compute_heap_desc, IID_PPV_ARGS(&compute_heap_)), "Create compute descriptor heap");
    srv_descriptor_stride_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    D3D12_DESCRIPTOR_HEAP_DESC range_compute_heap_desc{};
    range_compute_heap_desc.NumDescriptors = 2u * cache_slot_count * cache_slot_count * range_compute_descriptors_per_slot;
    range_compute_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    range_compute_heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    check(device_->CreateDescriptorHeap(&range_compute_heap_desc, IID_PPV_ARGS(&range_compute_heap_)), "Create range compute descriptor heap");

    D3D12_DESCRIPTOR_HEAP_DESC range_pbr_heap_desc{};
    range_pbr_heap_desc.NumDescriptors = 21;
    range_pbr_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    range_pbr_heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    check(device_->CreateDescriptorHeap(&range_pbr_heap_desc, IID_PPV_ARGS(&range_pbr_srv_heap_)), "Create range PBR SRV heap");

    D3D12_DESCRIPTOR_HEAP_DESC range_rtv_desc{};
    range_rtv_desc.NumDescriptors = 8;
    range_rtv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    check(device_->CreateDescriptorHeap(&range_rtv_desc, IID_PPV_ARGS(&range_rtv_heap_)), "Create range RTV heap");

    D3D12_DESCRIPTOR_HEAP_DESC range_dsv_desc{};
    range_dsv_desc.NumDescriptors = 1;
    range_dsv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    check(device_->CreateDescriptorHeap(&range_dsv_desc, IID_PPV_ARGS(&range_dsv_heap_)), "Create range DSV heap");

    D3D12_DESCRIPTOR_HEAP_DESC present_heap_desc{};
    present_heap_desc.NumDescriptors = present_descriptors_total;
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

    check(
        device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&paint_allocator_)),
        "Create paint allocator");
    check(
        device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, paint_allocator_.Get(), nullptr, IID_PPV_ARGS(&paint_cmd_list_)),
        "Create paint command list");
    check(paint_cmd_list_->Close(), "Close initial paint command list");
    check(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&paint_fence_)), "Create paint fence");

    create_pipelines();
    create_constant_buffers();
    create_tile_uarch_buffers();
    create_pbr_textures();
    create_range_assets_and_meshes();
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
    srv_range.NumDescriptors = 14;
    srv_range.BaseShaderRegister = 0;

    D3D12_DESCRIPTOR_RANGE uav_range{};
    uav_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uav_range.NumDescriptors = 15;
    uav_range.BaseShaderRegister = 0;
    uav_range.OffsetInDescriptorsFromTableStart = 14;

    D3D12_DESCRIPTOR_RANGE compute_ranges[2] = {srv_range, uav_range};

    D3D12_ROOT_PARAMETER compute_params[3]{};
    compute_params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    compute_params[0].Descriptor.ShaderRegister = 0;
    compute_params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    compute_params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    compute_params[1].DescriptorTable.NumDescriptorRanges = 2;
    compute_params[1].DescriptorTable.pDescriptorRanges = compute_ranges;
    compute_params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    compute_params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    compute_params[2].Constants.ShaderRegister = 1;
    compute_params[2].Constants.Num32BitValues = 4;
    compute_params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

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

    D3D12_STATIC_SAMPLER_DESC compute_point_sampler{};
    compute_point_sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    compute_point_sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    compute_point_sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    compute_point_sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    compute_point_sampler.ShaderRegister = 2;
    compute_point_sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_STATIC_SAMPLER_DESC compute_samplers[3] = {linear_sampler, aniso_sampler, compute_point_sampler};

    D3D12_ROOT_SIGNATURE_DESC compute_rs_desc{};
    compute_rs_desc.NumParameters = 3;
    compute_rs_desc.pParameters = compute_params;
    compute_rs_desc.NumStaticSamplers = 3;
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
    present_srv_range.NumDescriptors = present_descriptors_total;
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

    const auto range_vs = load_shader_bytecode(dir / L"range_vs.cso");
    const auto range_vis_ps = load_shader_bytecode(dir / L"range_vis_ps.cso");
    const auto range_trans_ps = load_shader_bytecode(dir / L"range_transparent_ps.cso");
    const auto range_feeder_cs = load_shader_bytecode(dir / L"range_feeder_score_cs.cso");
    const auto range_admit_cs = load_shader_bytecode(dir / L"range_queue_admit_cs.cso");
    const auto range_execute_cs = load_shader_bytecode(dir / L"range_tile_execute_cs.cso");

    D3D12_STATIC_SAMPLER_DESC point_sampler{};
    point_sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    point_sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    point_sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    point_sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    point_sampler.ShaderRegister = 1;
    point_sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_STATIC_SAMPLER_DESC range_aniso_sampler = aniso_sampler;
    range_aniso_sampler.ShaderRegister = 2;
    D3D12_STATIC_SAMPLER_DESC range_samplers[3] = {linear_sampler, point_sampler, range_aniso_sampler};

    D3D12_DESCRIPTOR_RANGE range_pbr_range{};
    range_pbr_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range_pbr_range.NumDescriptors = 8;
    range_pbr_range.BaseShaderRegister = 3;

    D3D12_DESCRIPTOR_RANGE range_ext_range{};
    range_ext_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range_ext_range.NumDescriptors = 5;
    range_ext_range.BaseShaderRegister = 24;

    D3D12_ROOT_PARAMETER range_gfx_params[5]{};
    range_gfx_params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    range_gfx_params[0].Descriptor.ShaderRegister = 0;
    range_gfx_params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    range_gfx_params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    range_gfx_params[1].Constants.ShaderRegister = 1;
    range_gfx_params[1].Constants.Num32BitValues = 4;
    range_gfx_params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    range_gfx_params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    range_gfx_params[2].Descriptor.ShaderRegister = 0;
    range_gfx_params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
    range_gfx_params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    range_gfx_params[3].DescriptorTable.NumDescriptorRanges = 1;
    range_gfx_params[3].DescriptorTable.pDescriptorRanges = &range_pbr_range;
    range_gfx_params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    range_gfx_params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    range_gfx_params[4].DescriptorTable.NumDescriptorRanges = 1;
    range_gfx_params[4].DescriptorTable.pDescriptorRanges = &range_ext_range;
    range_gfx_params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_ROOT_SIGNATURE_DESC range_gfx_rs_desc{};
    range_gfx_rs_desc.NumParameters = 5;
    range_gfx_rs_desc.pParameters = range_gfx_params;
    range_gfx_rs_desc.NumStaticSamplers = 3;
    range_gfx_rs_desc.pStaticSamplers = range_samplers;
    range_gfx_rs_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    serialized.Reset();
    errors.Reset();
    check(D3D12SerializeRootSignature(&range_gfx_rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors), "Serialize range gfx root signature");
    check(device_->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&range_gfx_root_signature_)), "Create range gfx root signature");

    const D3D12_INPUT_ELEMENT_DESC range_layout[6] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TANGENT", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 36, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32_UINT, 0, 44, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 2, DXGI_FORMAT_R32_FLOAT, 0, 48, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    };

    D3D12_GRAPHICS_PIPELINE_STATE_DESC vis_pso_desc{};
    vis_pso_desc.pRootSignature = range_gfx_root_signature_.Get();
    vis_pso_desc.InputLayout = {range_layout, 6};
    vis_pso_desc.VS = {range_vs.data(), range_vs.size()};
    vis_pso_desc.PS = {range_vis_ps.data(), range_vis_ps.size()};
    for (UINT i = 0; i < 3; ++i) {
        vis_pso_desc.BlendState.RenderTarget[i].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    }
    vis_pso_desc.SampleMask = UINT_MAX;
    vis_pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    vis_pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    vis_pso_desc.RasterizerState.DepthClipEnable = TRUE;
    vis_pso_desc.DepthStencilState.DepthEnable = TRUE;
    vis_pso_desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    vis_pso_desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    vis_pso_desc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    vis_pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    vis_pso_desc.NumRenderTargets = 3;
    vis_pso_desc.RTVFormats[0] = DXGI_FORMAT_R32_UINT;
    vis_pso_desc.RTVFormats[1] = DXGI_FORMAT_R32_FLOAT;
    vis_pso_desc.RTVFormats[2] = DXGI_FORMAT_R16G16_FLOAT;
    vis_pso_desc.SampleDesc.Count = 1;
    check(device_->CreateGraphicsPipelineState(&vis_pso_desc, IID_PPV_ARGS(&range_vis_pipeline_)), "Create range VisBuffer PSO");
    // de_dust2 exports explicit coplanar back-to-back quads (opposite winding/normals) for rugs,
    // clotheslines, banners, tapestries, and netting; backface culling eliminates coplanar Z-fighting.
    vis_pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
    vis_pso_desc.RasterizerState.FrontCounterClockwise = FALSE;
    check(device_->CreateGraphicsPipelineState(&vis_pso_desc, IID_PPV_ARGS(&dust2_vis_pipeline_)), "Create Dust2 VisBuffer PSO");

    D3D12_DESCRIPTOR_RANGE trans_depth_range{};
    trans_depth_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    trans_depth_range.NumDescriptors = 1;
    trans_depth_range.BaseShaderRegister = 1;

    D3D12_ROOT_PARAMETER range_trans_params[6]{};
    for (int i = 0; i < 5; ++i) {
        range_trans_params[i] = range_gfx_params[i];
    }
    range_trans_params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    range_trans_params[5].DescriptorTable.NumDescriptorRanges = 1;
    range_trans_params[5].DescriptorTable.pDescriptorRanges = &trans_depth_range;
    range_trans_params[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_ROOT_SIGNATURE_DESC range_trans_rs_desc{};
    range_trans_rs_desc.NumParameters = 6;
    range_trans_rs_desc.pParameters = range_trans_params;
    range_trans_rs_desc.NumStaticSamplers = 3;
    range_trans_rs_desc.pStaticSamplers = range_samplers;
    range_trans_rs_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    serialized.Reset();
    errors.Reset();
    check(D3D12SerializeRootSignature(&range_trans_rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors), "Serialize range transparent root signature");
    check(device_->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&range_transparent_root_signature_)), "Create range transparent root signature");

    D3D12_GRAPHICS_PIPELINE_STATE_DESC trans_pso_desc = vis_pso_desc;
    trans_pso_desc.pRootSignature = range_transparent_root_signature_.Get();
    trans_pso_desc.PS = {range_trans_ps.data(), range_trans_ps.size()};
    trans_pso_desc.BlendState.RenderTarget[0].BlendEnable = TRUE;
    trans_pso_desc.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_SRC_ALPHA;
    trans_pso_desc.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    trans_pso_desc.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
    trans_pso_desc.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
    trans_pso_desc.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ZERO;
    trans_pso_desc.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
    trans_pso_desc.DepthStencilState.DepthEnable = FALSE;
    trans_pso_desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    trans_pso_desc.DSVFormat = DXGI_FORMAT_UNKNOWN;
    trans_pso_desc.NumRenderTargets = 1;
    trans_pso_desc.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
    trans_pso_desc.RTVFormats[1] = DXGI_FORMAT_UNKNOWN;
    trans_pso_desc.RTVFormats[2] = DXGI_FORMAT_UNKNOWN;
    check(device_->CreateGraphicsPipelineState(&trans_pso_desc, IID_PPV_ARGS(&range_transparent_pipeline_)), "Create range transparent PSO");

    D3D12_DESCRIPTOR_RANGE rc_srv_range{};
    rc_srv_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    rc_srv_range.NumDescriptors = 29;
    rc_srv_range.BaseShaderRegister = 0;

    D3D12_DESCRIPTOR_RANGE rc_uav_range{};
    rc_uav_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    rc_uav_range.NumDescriptors = 12;
    rc_uav_range.BaseShaderRegister = 0;
    rc_uav_range.OffsetInDescriptorsFromTableStart = 29;

    D3D12_DESCRIPTOR_RANGE rc_ranges[2] = {rc_srv_range, rc_uav_range};
    D3D12_ROOT_PARAMETER rc_params[3]{};
    rc_params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    rc_params[0].Descriptor.ShaderRegister = 0;
    rc_params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    rc_params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    rc_params[1].DescriptorTable.NumDescriptorRanges = 2;
    rc_params[1].DescriptorTable.pDescriptorRanges = rc_ranges;
    rc_params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    rc_params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    rc_params[2].Constants.ShaderRegister = 1;
    rc_params[2].Constants.Num32BitValues = 4;
    rc_params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rc_rs_desc{};
    rc_rs_desc.NumParameters = 3;
    rc_rs_desc.pParameters = rc_params;
    rc_rs_desc.NumStaticSamplers = 3;
    rc_rs_desc.pStaticSamplers = range_samplers;
    serialized.Reset();
    errors.Reset();
    check(D3D12SerializeRootSignature(&rc_rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors), "Serialize range compute root signature");
    check(device_->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&range_compute_root_signature_)), "Create range compute root signature");

    D3D12_COMPUTE_PIPELINE_STATE_DESC rc_pso{};
    rc_pso.pRootSignature = range_compute_root_signature_.Get();
    rc_pso.CS = {range_feeder_cs.data(), range_feeder_cs.size()};
    check(device_->CreateComputePipelineState(&rc_pso, IID_PPV_ARGS(&range_feeder_pipeline_)), "Create range feeder PSO");
    rc_pso.CS = {range_admit_cs.data(), range_admit_cs.size()};
    check(device_->CreateComputePipelineState(&rc_pso, IID_PPV_ARGS(&range_admit_pipeline_)), "Create range admit PSO");
    rc_pso.CS = {range_execute_cs.data(), range_execute_cs.size()};
    check(device_->CreateComputePipelineState(&rc_pso, IID_PPV_ARGS(&range_execute_pipeline_)), "Create range execute PSO");
}

void Renderer::create_constant_buffers() {
    const D3D12_HEAP_PROPERTIES upload_props = upload_heap_props();
    const D3D12_RESOURCE_DESC tile_cb_desc = buffer_desc(tile_constant_stride * swap_chain_buffer_count);
    check(
        device_->CreateCommittedResource(&upload_props, D3D12_HEAP_FLAG_NONE, &tile_cb_desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&tile_constant_buffer_)),
        "Create tile constant buffer");
    check(tile_constant_buffer_->Map(0, nullptr, reinterpret_cast<void**>(&mapped_tile_constants_)), "Map tile constant buffer");

    const D3D12_RESOURCE_DESC paint_cb_desc = buffer_desc(tile_constant_stride);
    check(
        device_->CreateCommittedResource(&upload_props, D3D12_HEAP_FLAG_NONE, &paint_cb_desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&paint_constant_buffer_)),
        "Create paint constant buffer");
    check(paint_constant_buffer_->Map(0, nullptr, reinterpret_cast<void**>(&mapped_paint_constants_)), "Map paint constant buffer");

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

    const D3D12_RESOURCE_DESC range_cb_desc = buffer_desc(256u * (swap_chain_buffer_count + 1u));
    check(
        device_->CreateCommittedResource(&upload_props, D3D12_HEAP_FLAG_NONE, &range_cb_desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&range_scene_cb_)),
        "Create range scene constant buffer");
    check(range_scene_cb_->Map(0, nullptr, reinterpret_cast<void**>(&mapped_range_scene_cb_)), "Map range scene constant buffer");

    const D3D12_RESOURCE_DESC pose_buf_desc = buffer_desc(static_cast<std::uint64_t>(anchor_pose_count) * sizeof(AnchorPoseGpuData));
    check(
        device_->CreateCommittedResource(&upload_props, D3D12_HEAP_FLAG_NONE, &pose_buf_desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&anchor_pose_buffer_)),
        "Create anchor pose buffer");
    check(anchor_pose_buffer_->Map(0, nullptr, reinterpret_cast<void**>(&mapped_anchor_poses_)), "Map anchor pose buffer");
    std::memset(mapped_anchor_poses_, 0, static_cast<std::size_t>(anchor_pose_count) * sizeof(AnchorPoseGpuData));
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

    const D3D12_RESOURCE_DESC paint_rb_desc = buffer_desc(indirect_bytes);
    check(
        device_->CreateCommittedResource(&readback_props, D3D12_HEAP_FLAG_NONE, &paint_rb_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&paint_stats_readback_)),
        "Create paint stats readback");
    check(paint_stats_readback_->Map(0, nullptr, reinterpret_cast<void**>(const_cast<std::uint32_t**>(&mapped_paint_stats_))), "Map paint stats readback");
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

void Renderer::create_range_assets_and_meshes() {
    pbr_assets_ = create_and_upload_pbr_assets(
        device_.Get(),
        command_queue_.Get(),
        command_allocators_[0].Get(),
        command_list_.Get(),
        fence_.Get(),
        fence_event_.get(),
        next_fence_value_,
        range_pbr_srv_heap_->GetCPUDescriptorHandleForHeapStart(),
        srv_descriptor_stride_);

    RangeGeometryPackage pkg = build_tactical_range_geometry();
    range_submeshes_ = pkg.submeshes;
    range_geometry_meta_.hero_pistol_gltf_loaded = pkg.hero_pistol_gltf_loaded;
    range_geometry_meta_.pistol_slide_offset = pkg.pistol_slide_offset;
    range_geometry_meta_.pistol_hammer_offset = pkg.pistol_hammer_offset;
    range_geometry_meta_.pistol_trigger_offset = pkg.pistol_trigger_offset;
    range_geometry_meta_.pistol_magazine_offset = pkg.pistol_magazine_offset;
    range_geometry_meta_.pistol_muzzle_offset = pkg.pistol_muzzle_offset;
    range_geometry_meta_.pistol_eject_offset = pkg.pistol_eject_offset;
    range_geometry_meta_.pistol_ads_sight_y = pkg.pistol_ads_sight_y;
    range_vertex_count_ = static_cast<UINT>(pkg.vertices.size());
    range_index_count_ = static_cast<UINT>(pkg.indices.size());

    const D3D12_HEAP_PROPERTIES default_props = default_heap_props();
    const D3D12_HEAP_PROPERTIES upload_props = upload_heap_props();
    const std::uint64_t vb_bytes = static_cast<std::uint64_t>(pkg.vertices.size()) * sizeof(RangeVertex);
    const std::uint64_t ib_bytes = static_cast<std::uint64_t>(pkg.indices.size()) * sizeof(std::uint32_t);
    const D3D12_RESOURCE_DESC vb_desc = buffer_desc(vb_bytes);
    const D3D12_RESOURCE_DESC ib_desc = buffer_desc(ib_bytes);

    check(device_->CreateCommittedResource(&default_props, D3D12_HEAP_FLAG_NONE, &vb_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&range_vertex_buffer_)), "Create range VB");
    check(device_->CreateCommittedResource(&default_props, D3D12_HEAP_FLAG_NONE, &ib_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&range_index_buffer_)), "Create range IB");

    ComPtr<ID3D12Resource> vb_up;
    ComPtr<ID3D12Resource> ib_up;
    check(device_->CreateCommittedResource(&upload_props, D3D12_HEAP_FLAG_NONE, &vb_desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&vb_up)), "Create range VB upload");
    check(device_->CreateCommittedResource(&upload_props, D3D12_HEAP_FLAG_NONE, &ib_desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&ib_up)), "Create range IB upload");
    void* mapped = nullptr;
    D3D12_RANGE empty_range{0, 0};
    check(vb_up->Map(0, &empty_range, &mapped), "Map range VB upload");
    std::memcpy(mapped, pkg.vertices.data(), static_cast<std::size_t>(vb_bytes));
    vb_up->Unmap(0, nullptr);
    check(ib_up->Map(0, &empty_range, &mapped), "Map range IB upload");
    std::memcpy(mapped, pkg.indices.data(), static_cast<std::size_t>(ib_bytes));
    ib_up->Unmap(0, nullptr);

    check(command_allocators_[0]->Reset(), "Reset range upload allocator");
    check(command_list_->Reset(command_allocators_[0].Get(), nullptr), "Reset range upload cmdlist");
    command_list_->CopyBufferRegion(range_vertex_buffer_.Get(), 0, vb_up.Get(), 0, vb_bytes);
    command_list_->CopyBufferRegion(range_index_buffer_.Get(), 0, ib_up.Get(), 0, ib_bytes);

    D3D12_RESOURCE_BARRIER b[2]{};
    b[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b[0].Transition.pResource = range_vertex_buffer_.Get();
    b[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b[0].Transition.StateAfter = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    b[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b[1].Transition.pResource = range_index_buffer_.Get();
    b[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b[1].Transition.StateAfter = D3D12_RESOURCE_STATE_INDEX_BUFFER | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    b[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    command_list_->ResourceBarrier(2, b);
    check(command_list_->Close(), "Close range upload cmdlist");
    ID3D12CommandList* lists[] = {command_list_.Get()};
    command_queue_->ExecuteCommandLists(1, lists);
    flush();

    range_vb_view_.BufferLocation = range_vertex_buffer_->GetGPUVirtualAddress();
    range_vb_view_.SizeInBytes = static_cast<UINT>(vb_bytes);
    range_vb_view_.StrideInBytes = static_cast<UINT>(sizeof(RangeVertex));
    range_ib_view_.BufferLocation = range_index_buffer_->GetGPUVirtualAddress();
    range_ib_view_.SizeInBytes = static_cast<UINT>(ib_bytes);
    range_ib_view_.Format = DXGI_FORMAT_R32_UINT;

    const std::uint64_t inst_bytes = static_cast<std::uint64_t>(max_range_instances) * sizeof(RangeInstanceGpu) * (swap_chain_buffer_count + 1u);
    const D3D12_RESOURCE_DESC inst_desc = buffer_desc(inst_bytes);
    check(device_->CreateCommittedResource(&upload_props, D3D12_HEAP_FLAG_NONE, &inst_desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&range_instance_buffer_)), "Create range instance buffer");
    check(range_instance_buffer_->Map(0, &empty_range, reinterpret_cast<void**>(&mapped_range_instances_)), "Map range instance buffer");

    auto upload_default_buffer = [&](const void* src, std::size_t bytes, D3D12_RESOURCE_STATES final_state, const char* label) -> ComPtr<ID3D12Resource> {
        const std::uint64_t safe_bytes = std::max<std::uint64_t>(bytes, 64ULL);
        const D3D12_RESOURCE_DESC desc = buffer_desc(safe_bytes);
        ComPtr<ID3D12Resource> dst_buf;
        ComPtr<ID3D12Resource> up_buf;
        check(device_->CreateCommittedResource(&default_props, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&dst_buf)), label);
        check(device_->CreateCommittedResource(&upload_props, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&up_buf)), label);
        void* p = nullptr;
        check(up_buf->Map(0, &empty_range, &p), label);
        if (src != nullptr && bytes > 0) {
            std::memcpy(p, src, bytes);
        } else {
            std::memset(p, 0, static_cast<std::size_t>(safe_bytes));
        }
        up_buf->Unmap(0, nullptr);
        check(command_allocators_[0]->Reset(), label);
        check(command_list_->Reset(command_allocators_[0].Get(), nullptr), label);
        command_list_->CopyBufferRegion(dst_buf.Get(), 0, up_buf.Get(), 0, safe_bytes);
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = dst_buf.Get();
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        barrier.Transition.StateAfter = final_state;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        command_list_->ResourceBarrier(1, &barrier);
        check(command_list_->Close(), label);
        ID3D12CommandList* cmd_lists[] = {command_list_.Get()};
        command_queue_->ExecuteCommandLists(1, cmd_lists);
        flush();
        return dst_buf;
    };

    const auto range_lights = build_range_cluster_lights();
    const auto range_probes = build_range_visibility_probes();
    range_light_count_ = static_cast<UINT>(range_lights.size());
    range_probe_count_ = static_cast<UINT>(range_probes.size());
    range_lights_buffer_ = upload_default_buffer(
        range_lights.data(),
        range_lights.size() * sizeof(GpuClusterLight),
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        "Upload range cluster lights");
    range_probes_buffer_ = upload_default_buffer(
        range_probes.data(),
        range_probes.size() * sizeof(OctreeVisProbeGpu),
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        "Upload range visibility probes");

    dust2_map_ = load_and_build_dust2_map();
    D3D12_CPU_DESCRIPTOR_HANDLE range_ext_cpu = range_pbr_srv_heap_->GetCPUDescriptorHandleForHeapStart();
    range_ext_cpu.ptr += 11ULL * srv_descriptor_stride_;
    D3D12_CPU_DESCRIPTOR_HANDLE dust2_ext_cpu = range_pbr_srv_heap_->GetCPUDescriptorHandleForHeapStart();
    dust2_ext_cpu.ptr += 16ULL * srv_descriptor_stride_;

    dust2_pbr_ = create_and_upload_dust2_pbr_assets(
        device_.Get(),
        command_queue_.Get(),
        command_allocators_[0].Get(),
        command_list_.Get(),
        fence_.Get(),
        fence_event_.get(),
        next_fence_value_,
        dust2_map_.texture_paths,
        dust2_ext_cpu,
        srv_descriptor_stride_);

    {
        const auto d2_alb_desc = dust2_pbr_.albedo_array->GetDesc();
        auto write_d2_arr = [&](ID3D12Resource* res, DXGI_FORMAT fmt, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
            D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.Format = fmt;
            srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
            srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            srv.Texture2DArray.MostDetailedMip = 0;
            srv.Texture2DArray.MipLevels = d2_alb_desc.MipLevels;
            srv.Texture2DArray.FirstArraySlice = 0;
            srv.Texture2DArray.ArraySize = std::max<UINT>(1u, dust2_pbr_.material_count);
            device_->CreateShaderResourceView(res, &srv, dst);
        };
        D3D12_CPU_DESCRIPTOR_HANDLE rc = range_ext_cpu;
        write_d2_arr(dust2_pbr_.albedo_array.Get(), DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, rc);
        rc.ptr += srv_descriptor_stride_;
        write_d2_arr(dust2_pbr_.normal_array.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, rc);
        rc.ptr += srv_descriptor_stride_;
        write_d2_arr(dust2_pbr_.orm_array.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, rc);
    }

    if (dust2_map_.loaded) {
        std::vector<RangeVertex> combined_d2_verts = dust2_map_.vertices;
        std::vector<std::uint32_t> combined_d2_indices = dust2_map_.indices;
        const auto pistol_v_base = static_cast<std::uint32_t>(combined_d2_verts.size());
        combined_d2_verts.insert(combined_d2_verts.end(), pkg.vertices.begin(), pkg.vertices.end());
        for (std::size_t mi = 0; mi < static_cast<std::size_t>(RangeMeshKind::count); ++mi) {
            const auto& rsm = range_submeshes_[mi];
            dust2_viewmodel_submeshes_[mi].index_offset = static_cast<std::uint32_t>(combined_d2_indices.size());
            dust2_viewmodel_submeshes_[mi].index_count = rsm.index_count;
            for (std::uint32_t ii = 0; ii < rsm.index_count; ++ii) {
                combined_d2_indices.push_back(pistol_v_base + pkg.indices[rsm.index_offset + ii]);
            }
        }
        dust2_vertex_count_ = static_cast<UINT>(combined_d2_verts.size());
        dust2_index_count_ = static_cast<UINT>(combined_d2_indices.size());
        const std::size_t d2_vb_bytes = combined_d2_verts.size() * sizeof(RangeVertex);
        const std::size_t d2_ib_bytes = combined_d2_indices.size() * sizeof(std::uint32_t);
        dust2_vertex_buffer_ = upload_default_buffer(
            combined_d2_verts.data(),
            d2_vb_bytes,
            D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            "Upload Dust2 vertex buffer");
        dust2_index_buffer_ = upload_default_buffer(
            combined_d2_indices.data(),
            d2_ib_bytes,
            D3D12_RESOURCE_STATE_INDEX_BUFFER | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            "Upload Dust2 index buffer");
        dust2_vb_view_.BufferLocation = dust2_vertex_buffer_->GetGPUVirtualAddress();
        dust2_vb_view_.SizeInBytes = static_cast<UINT>(d2_vb_bytes);
        dust2_vb_view_.StrideInBytes = static_cast<UINT>(sizeof(RangeVertex));
        dust2_ib_view_.BufferLocation = dust2_index_buffer_->GetGPUVirtualAddress();
        dust2_ib_view_.SizeInBytes = static_cast<UINT>(d2_ib_bytes);
        dust2_ib_view_.Format = DXGI_FORMAT_R32_UINT;

        dust2_lights_buffer_ = upload_default_buffer(
            dust2_map_.lights.data(),
            dust2_map_.lights.size() * sizeof(GpuClusterLight),
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            "Upload Dust2 cluster lights");
        dust2_probes_buffer_ = upload_default_buffer(
            dust2_map_.probes.data(),
            dust2_map_.probes.size() * sizeof(OctreeVisProbeGpu),
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            "Upload Dust2 octree probes");
    }

    auto write_ext_tail = [&](D3D12_CPU_DESCRIPTOR_HANDLE base_cpu, ID3D12Resource* lights_res, UINT light_cnt, ID3D12Resource* probes_res, UINT probe_cnt) {
        D3D12_CPU_DESCRIPTOR_HANDLE c{base_cpu.ptr + 3ULL * srv_descriptor_stride_};
        D3D12_SHADER_RESOURCE_VIEW_DESC lsrv{};
        lsrv.Format = DXGI_FORMAT_UNKNOWN;
        lsrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        lsrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        lsrv.Buffer.FirstElement = 0;
        lsrv.Buffer.NumElements = std::max<UINT>(light_cnt, 1u);
        lsrv.Buffer.StructureByteStride = sizeof(GpuClusterLight);
        device_->CreateShaderResourceView(lights_res, &lsrv, c);
        c.ptr += srv_descriptor_stride_;

        D3D12_SHADER_RESOURCE_VIEW_DESC psrv{};
        psrv.Format = DXGI_FORMAT_UNKNOWN;
        psrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        psrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        psrv.Buffer.FirstElement = 0;
        psrv.Buffer.NumElements = std::max<UINT>(probe_cnt, 1u);
        psrv.Buffer.StructureByteStride = sizeof(OctreeVisProbeGpu);
        device_->CreateShaderResourceView(probes_res, &psrv, c);
    };
    write_ext_tail(range_ext_cpu, range_lights_buffer_.Get(), range_light_count_, range_probes_buffer_.Get(), range_probe_count_);
    write_ext_tail(
        dust2_ext_cpu,
        dust2_lights_buffer_ ? dust2_lights_buffer_.Get() : range_lights_buffer_.Get(),
        dust2_lights_buffer_ ? static_cast<UINT>(dust2_map_.lights.size()) : range_light_count_,
        dust2_probes_buffer_ ? dust2_probes_buffer_.Get() : range_probes_buffer_.Get(),
        dust2_probes_buffer_ ? static_cast<UINT>(dust2_map_.probes.size()) : range_probe_count_);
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

    if (paint_queue_ && SUCCEEDED(paint_queue_->GetTimestampFrequency(&paint_timestamp_frequency_)) && paint_timestamp_frequency_ > 0) {
        D3D12_QUERY_HEAP_DESC paint_heap_desc{};
        paint_heap_desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        paint_heap_desc.Count = paint_timestamps_count;
        if (SUCCEEDED(device_->CreateQueryHeap(&paint_heap_desc, IID_PPV_ARGS(&paint_timestamp_heap_)))) {
            const D3D12_RESOURCE_DESC p_rb_desc = buffer_desc(static_cast<std::uint64_t>(paint_timestamps_count) * sizeof(std::uint64_t));
            check(
                device_->CreateCommittedResource(&readback_props, D3D12_HEAP_FLAG_NONE, &p_rb_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&paint_timestamp_readback_)),
                "Create paint timestamp readback");
            check(paint_timestamp_readback_->Map(0, nullptr, reinterpret_cast<void**>(const_cast<std::uint64_t**>(&mapped_paint_timestamps_))), "Map paint timestamp readback");
        } else {
            paint_timestamp_frequency_ = 0;
        }
    }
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

    auto make_tex = [&](UINT width, UINT height, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS extra_flags = D3D12_RESOURCE_FLAG_NONE, const D3D12_CLEAR_VALUE* clear_val = nullptr) {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = width;
        desc.Height = height;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = format;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS | extra_flags;
        ComPtr<ID3D12Resource> resource;
        check(
            device_->CreateCommittedResource(&default_props, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, clear_val, IID_PPV_ARGS(&resource)),
            "Create cache target");
        return resource;
    };

    D3D12_CLEAR_VALUE depth_clear{};
    depth_clear.Format = DXGI_FORMAT_R32_FLOAT;
    depth_clear.Color[0] = 1000.0f;
    depth_clear.Color[1] = 1000.0f;
    depth_clear.Color[2] = 1000.0f;
    depth_clear.Color[3] = 1000.0f;

    for (UINT i = 0; i < cache_slot_count; ++i) {
        cache_slots_[i].color_target = make_tex(viewport_width_, viewport_height_, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, nullptr);
        cache_slots_[i].depth_target = make_tex(viewport_width_, viewport_height_, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, &depth_clear);
        cache_slots_[i].vis_target = make_tex(viewport_width_, viewport_height_, DXGI_FORMAT_R32_UINT);
        cache_slots_[i].tile_dir_target = make_tex(dir_alloc_width_, dir_alloc_height_, DXGI_FORMAT_R32G32_UINT);
        cache_slots_[i].static_base_target = make_tex(viewport_width_, viewport_height_, DXGI_FORMAT_R8G8B8A8_UNORM);
        cache_slots_[i].static_nrm_target = make_tex(viewport_width_, viewport_height_, DXGI_FORMAT_R8G8B8A8_UNORM);
        cache_slots_[i].color_state = D3D12_RESOURCE_STATE_COMMON;
        cache_slots_[i].depth_state = D3D12_RESOURCE_STATE_COMMON;
        cache_slots_[i].vis_state = D3D12_RESOURCE_STATE_COMMON;
        cache_slots_[i].tile_dir_state = D3D12_RESOURCE_STATE_COMMON;
        cache_slots_[i].static_base_state = D3D12_RESOURCE_STATE_COMMON;
        cache_slots_[i].static_nrm_state = D3D12_RESOURCE_STATE_COMMON;
    }

    auto make_rt_tex = [&](DXGI_FORMAT format, const D3D12_CLEAR_VALUE& clear_val) {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = viewport_width_;
        desc.Height = viewport_height_;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = format;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
        ComPtr<ID3D12Resource> resource;
        check(
            device_->CreateCommittedResource(&default_props, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, &clear_val, IID_PPV_ARGS(&resource)),
            "Create range RT target");
        return resource;
    };

    D3D12_CLEAR_VALUE vis_clear{};
    vis_clear.Format = DXGI_FORMAT_R32_UINT;
    range_vis_raw_target_ = make_rt_tex(DXGI_FORMAT_R32_UINT, vis_clear);
    range_vis_raw_state_ = D3D12_RESOURCE_STATE_COMMON;

    D3D12_CLEAR_VALUE mot_clear{};
    mot_clear.Format = DXGI_FORMAT_R16G16_FLOAT;
    range_motion_target_ = make_rt_tex(DXGI_FORMAT_R16G16_FLOAT, mot_clear);
    range_motion_state_ = D3D12_RESOURCE_STATE_COMMON;

    D3D12_RESOURCE_DESC dsv_desc{};
    dsv_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    dsv_desc.Width = viewport_width_;
    dsv_desc.Height = viewport_height_;
    dsv_desc.DepthOrArraySize = 1;
    dsv_desc.MipLevels = 1;
    dsv_desc.Format = DXGI_FORMAT_D32_FLOAT;
    dsv_desc.SampleDesc.Count = 1;
    dsv_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    dsv_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    D3D12_CLEAR_VALUE dsv_clear{};
    dsv_clear.Format = DXGI_FORMAT_D32_FLOAT;
    dsv_clear.DepthStencil.Depth = 1.0f;
    dsv_clear.DepthStencil.Stencil = 0;
    check(
        device_->CreateCommittedResource(&default_props, D3D12_HEAP_FLAG_NONE, &dsv_desc, D3D12_RESOURCE_STATE_DEPTH_WRITE, &dsv_clear, IID_PPV_ARGS(&range_dsv_target_)),
        "Create range DSV target");

    {
        D3D12_CPU_DESCRIPTOR_HANDLE rtv_h = range_rtv_heap_->GetCPUDescriptorHandleForHeapStart();
        device_->CreateRenderTargetView(range_vis_raw_target_.Get(), nullptr, rtv_h);
        rtv_h.ptr += rtv_descriptor_stride_;
        device_->CreateRenderTargetView(range_motion_target_.Get(), nullptr, rtv_h);
        rtv_h.ptr += rtv_descriptor_stride_;
        for (UINT i = 0; i < cache_slot_count; ++i) {
            device_->CreateRenderTargetView(cache_slots_[i].depth_target.Get(), nullptr, rtv_h);
            rtv_h.ptr += rtv_descriptor_stride_;
        }
        for (UINT i = 0; i < cache_slot_count; ++i) {
            device_->CreateRenderTargetView(cache_slots_[i].color_target.Get(), nullptr, rtv_h);
            rtv_h.ptr += rtv_descriptor_stride_;
        }
        device_->CreateDepthStencilView(range_dsv_target_.Get(), nullptr, range_dsv_heap_->GetCPUDescriptorHandleForHeapStart());
    }

    auto make_tex_array = [&](UINT width, UINT height, UINT slices, DXGI_FORMAT format) {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = width;
        desc.Height = height;
        desc.DepthOrArraySize = static_cast<UINT16>(slices);
        desc.MipLevels = 1;
        desc.Format = format;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        ComPtr<ID3D12Resource> resource;
        check(
            device_->CreateCommittedResource(&default_props, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&resource)),
            "Create anchor array target");
        return resource;
    };

    const UINT atlas_w = anchor_pool_tiles_x * 16u;
    const UINT atlas_h = anchor_pool_tiles_y * 16u;
    const UINT macro_w = (viewport_width_ + 15u) / 16u;
    const UINT macro_h = (viewport_height_ + 15u) / 16u;
    anchor_pool_color_ = make_tex(atlas_w, atlas_h, DXGI_FORMAT_R10G10B10A2_UNORM);
    anchor_pool_depth_ = make_tex(atlas_w, atlas_h, DXGI_FORMAT_R32_FLOAT);
    anchor_pool_meta_ = make_tex(atlas_w, atlas_h, DXGI_FORMAT_R32_UINT);
    anchor_page_table_ = make_tex_array(macro_w, macro_h, anchor_pose_count, DXGI_FORMAT_R16_UINT);
    {
        const D3D12_RESOURCE_DESC slot_gen_desc = buffer_desc(
            static_cast<std::uint64_t>(anchor_pool_capacity) * sizeof(std::uint32_t),
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        check(
            device_->CreateCommittedResource(&default_props, D3D12_HEAP_FLAG_NONE, &slot_gen_desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&anchor_pool_slot_gen_)),
            "Create anchor pool slot gen buffer");
    }
    tile_pub_dir_target_ = make_tex(dir_alloc_width_, dir_alloc_height_, DXGI_FORMAT_R32_UINT);
    tile_pub_staging_target_ = make_tex(dir_alloc_width_, dir_alloc_height_, DXGI_FORMAT_R32_UINT);
    anchor_color_state_ = D3D12_RESOURCE_STATE_COMMON;
    anchor_depth_state_ = D3D12_RESOURCE_STATE_COMMON;
    anchor_meta_state_ = D3D12_RESOURCE_STATE_COMMON;
    anchor_page_state_ = D3D12_RESOURCE_STATE_COMMON;
    anchor_slot_gen_state_ = D3D12_RESOURCE_STATE_COMMON;
    tile_pub_dir_state_ = D3D12_RESOURCE_STATE_COMMON;
    tile_pub_staging_state_ = D3D12_RESOURCE_STATE_COMMON;
    anchor_vram_bytes_ = atlas_w * atlas_h * 12u + macro_w * macro_h * anchor_pose_count * 2u + anchor_pool_capacity * 4u;
    anchor_poses_.fill(AnchorPoseEntry{});
    anchor_gen_counter_ += 128u;
    anchor_pool_cursor_ = 0u;
    tile_pub_dir_initialized_ = false;
    pending_tile_pub_commit_ = false;
    pending_tile_pub_restore_staging_ = false;
    if (mapped_anchor_poses_) {
        std::memset(mapped_anchor_poses_, 0, static_cast<std::size_t>(anchor_pose_count) * sizeof(AnchorPoseGpuData));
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

    auto create_tex_array_uav = [&](ID3D12Resource* res, DXGI_FORMAT fmt, UINT slices, D3D12_CPU_DESCRIPTOR_HANDLE handle) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format = fmt;
        uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
        uav.Texture2DArray.ArraySize = slices;
        device_->CreateUnorderedAccessView(res, nullptr, &uav, handle);
    };

    auto create_structured_srv = [&](ID3D12Resource* res, UINT first_elem, UINT count, UINT stride, D3D12_CPU_DESCRIPTOR_HANDLE handle) {
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_UNKNOWN;
        srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Buffer.FirstElement = first_elem;
        srv.Buffer.NumElements = count;
        srv.Buffer.StructureByteStride = stride;
        device_->CreateShaderResourceView(res, &srv, handle);
    };

    for (UINT write_slot = 0; write_slot < cache_slot_count; ++write_slot) {
        for (UINT read_slot = 0; read_slot < cache_slot_count; ++read_slot) {
            const UINT table_index = write_slot * cache_slot_count + read_slot;
            D3D12_CPU_DESCRIPTOR_HANDLE h = compute_heap_->GetCPUDescriptorHandleForHeapStart();
            h.ptr += static_cast<SIZE_T>(table_index * compute_descriptors_per_slot) * srv_descriptor_stride_;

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
            create_tex_srv(cache_slots_[read_slot].static_base_target.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, h);
            h.ptr += srv_descriptor_stride_;
            create_tex_srv(cache_slots_[read_slot].static_nrm_target.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, h);
            h.ptr += srv_descriptor_stride_;
            create_tex_srv(anchor_pool_color_.Get(), DXGI_FORMAT_R10G10B10A2_UNORM, h);
            h.ptr += srv_descriptor_stride_;
            create_tex_srv(anchor_pool_depth_.Get(), DXGI_FORMAT_R32_FLOAT, h);
            h.ptr += srv_descriptor_stride_;
            create_tex_srv(anchor_pool_meta_.Get(), DXGI_FORMAT_R32_UINT, h);
            h.ptr += srv_descriptor_stride_;
            create_tex_array_srv(anchor_page_table_.Get(), DXGI_FORMAT_R16_UINT, 1u, anchor_pose_count, h);
            h.ptr += srv_descriptor_stride_;
            create_structured_srv(anchor_pose_buffer_.Get(), 0u, anchor_pose_count, static_cast<UINT>(sizeof(AnchorPoseGpuData)), h);
            h.ptr += srv_descriptor_stride_;
            create_structured_srv(anchor_pool_slot_gen_.Get(), 0u, anchor_pool_capacity, static_cast<UINT>(sizeof(std::uint32_t)), h);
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
            create_tex_uav(cache_slots_[write_slot].static_base_target.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, h);
            h.ptr += srv_descriptor_stride_;
            create_tex_uav(cache_slots_[write_slot].static_nrm_target.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, h);
            h.ptr += srv_descriptor_stride_;
            create_tex_uav(anchor_pool_color_.Get(), DXGI_FORMAT_R10G10B10A2_UNORM, h);
            h.ptr += srv_descriptor_stride_;
            create_tex_uav(anchor_pool_depth_.Get(), DXGI_FORMAT_R32_FLOAT, h);
            h.ptr += srv_descriptor_stride_;
            create_tex_uav(anchor_pool_meta_.Get(), DXGI_FORMAT_R32_UINT, h);
            h.ptr += srv_descriptor_stride_;
            create_tex_array_uav(anchor_page_table_.Get(), DXGI_FORMAT_R16_UINT, anchor_pose_count, h);
            h.ptr += srv_descriptor_stride_;
            create_tex_uav(tile_pub_staging_target_.Get(), DXGI_FORMAT_R32_UINT, h);
            h.ptr += srv_descriptor_stride_;
            create_structured_uav(anchor_pool_slot_gen_.Get(), anchor_pool_capacity, h);
        }
    }

    {
        D3D12_CPU_DESCRIPTOR_HANDLE h = present_srv_heap_->GetCPUDescriptorHandleForHeapStart();
        for (UINT slot = 0; slot < cache_slot_count; ++slot) {
            create_tex_srv(cache_slots_[slot].color_target.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, h);
            h.ptr += srv_descriptor_stride_;
        }
        for (UINT slot = 0; slot < cache_slot_count; ++slot) {
            create_tex_srv(cache_slots_[slot].tile_dir_target.Get(), DXGI_FORMAT_R32G32_UINT, h);
            h.ptr += srv_descriptor_stride_;
        }
        for (UINT slot = 0; slot < cache_slot_count; ++slot) {
            create_tex_srv(cache_slots_[slot].depth_target.Get(), DXGI_FORMAT_R32_FLOAT, h);
            h.ptr += srv_descriptor_stride_;
        }
        create_tex_srv(tile_pub_dir_target_.Get(), DXGI_FORMAT_R32_UINT, h);
        h.ptr += srv_descriptor_stride_;
        create_structured_srv(anchor_pose_buffer_.Get(), 0u, anchor_pose_count, static_cast<UINT>(sizeof(AnchorPoseGpuData)), h);
    }

    for (UINT slot = 0; slot < cache_slot_count; ++slot) {
        D3D12_CPU_DESCRIPTOR_HANDLE rd_h = range_pbr_srv_heap_->GetCPUDescriptorHandleForHeapStart();
        rd_h.ptr += static_cast<SIZE_T>(8u + slot) * srv_descriptor_stride_;
        create_tex_srv(cache_slots_[slot].depth_target.Get(), DXGI_FORMAT_R32_FLOAT, rd_h);
    }

    auto create_tex_mips_srv = [&](ID3D12Resource* res, DXGI_FORMAT fmt, UINT mips, D3D12_CPU_DESCRIPTOR_HANDLE handle) {
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = fmt;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = mips;
        device_->CreateShaderResourceView(res, &srv, handle);
    };

    auto create_cube_srv = [&](ID3D12Resource* res, DXGI_FORMAT fmt, UINT mips, D3D12_CPU_DESCRIPTOR_HANDLE handle) {
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = fmt;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.TextureCube.MipLevels = mips;
        device_->CreateShaderResourceView(res, &srv, handle);
    };

    const auto alb_desc = pbr_assets_.albedo_array->GetDesc();
    const auto nrm_desc = pbr_assets_.normal_array->GetDesc();
    const auto orm_desc = pbr_assets_.orm_array->GetDesc();
    const auto env_desc = pbr_assets_.env_cubemap->GetDesc();
    const auto halb_desc = pbr_assets_.hero_albedo->GetDesc();
    const auto hnrm_desc = pbr_assets_.hero_normal->GetDesc();
    const auto horm_desc = pbr_assets_.hero_orm->GetDesc();

    const auto d2_alb_desc = dust2_pbr_.albedo_array->GetDesc();
    const auto d2_nrm_desc = dust2_pbr_.normal_array->GetDesc();
    const auto d2_orm_desc = dust2_pbr_.orm_array->GetDesc();

    for (UINT world_idx = 0; world_idx < 2u; ++world_idx) {
        const bool is_d2_table = (world_idx == 1u) && dust2_vertex_buffer_ && dust2_index_buffer_;
        ID3D12Resource* vb_res = is_d2_table ? dust2_vertex_buffer_.Get() : range_vertex_buffer_.Get();
        ID3D12Resource* ib_res = is_d2_table ? dust2_index_buffer_.Get() : range_index_buffer_.Get();
        const UINT vb_cnt = is_d2_table ? dust2_vertex_count_ : range_vertex_count_;
        const UINT ib_cnt = is_d2_table ? dust2_index_count_ : range_index_count_;
        ID3D12Resource* lights_res = (is_d2_table && dust2_lights_buffer_) ? dust2_lights_buffer_.Get() : range_lights_buffer_.Get();
        const UINT light_cnt = (is_d2_table && dust2_lights_buffer_) ? static_cast<UINT>(dust2_map_.lights.size()) : range_light_count_;
        ID3D12Resource* probes_res = (is_d2_table && dust2_probes_buffer_) ? dust2_probes_buffer_.Get() : range_probes_buffer_.Get();
        const UINT probe_cnt = (is_d2_table && dust2_probes_buffer_) ? static_cast<UINT>(dust2_map_.probes.size()) : range_probe_count_;

        for (UINT write_slot = 0; write_slot < cache_slot_count; ++write_slot) {
            for (UINT read_slot = 0; read_slot < cache_slot_count; ++read_slot) {
                const UINT table_index = world_idx * cache_slot_count * cache_slot_count + write_slot * cache_slot_count + read_slot;
                D3D12_CPU_DESCRIPTOR_HANDLE h = range_compute_heap_->GetCPUDescriptorHandleForHeapStart();
                h.ptr += static_cast<SIZE_T>(table_index * range_compute_descriptors_per_slot) * srv_descriptor_stride_;

                create_tex_srv(cache_slots_[read_slot].color_target.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_srv(cache_slots_[read_slot].depth_target.Get(), DXGI_FORMAT_R32_FLOAT, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_srv(cache_slots_[read_slot].vis_target.Get(), DXGI_FORMAT_R32_UINT, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_array_srv(pbr_assets_.albedo_array.Get(), DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, alb_desc.MipLevels, alb_desc.DepthOrArraySize, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_array_srv(pbr_assets_.normal_array.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, nrm_desc.MipLevels, nrm_desc.DepthOrArraySize, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_array_srv(pbr_assets_.orm_array.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, orm_desc.MipLevels, orm_desc.DepthOrArraySize, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_mips_srv(pbr_assets_.dfg_lut.Get(), DXGI_FORMAT_R16G16_FLOAT, 1u, h);
                h.ptr += srv_descriptor_stride_;
                create_cube_srv(pbr_assets_.env_cubemap.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, env_desc.MipLevels, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_mips_srv(pbr_assets_.hero_albedo.Get(), DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, halb_desc.MipLevels, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_mips_srv(pbr_assets_.hero_normal.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, hnrm_desc.MipLevels, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_mips_srv(pbr_assets_.hero_orm.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, horm_desc.MipLevels, h);
                h.ptr += srv_descriptor_stride_;
                create_structured_srv(vb_res, 0u, vb_cnt, static_cast<UINT>(sizeof(RangeVertex)), h);
                h.ptr += srv_descriptor_stride_;
                create_structured_srv(ib_res, 0u, ib_cnt, static_cast<UINT>(sizeof(std::uint32_t)), h);
                h.ptr += srv_descriptor_stride_;
                create_structured_srv(range_instance_buffer_.Get(), write_slot * max_range_instances, max_range_instances, static_cast<UINT>(sizeof(RangeInstanceGpu)), h);
                h.ptr += srv_descriptor_stride_;
                create_tex_srv(range_vis_raw_target_.Get(), DXGI_FORMAT_R32_UINT, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_srv(cache_slots_[write_slot].depth_target.Get(), DXGI_FORMAT_R32_FLOAT, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_srv(range_motion_target_.Get(), DXGI_FORMAT_R16G16_FLOAT, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_srv(cache_slots_[read_slot].tile_dir_target.Get(), DXGI_FORMAT_R32G32_UINT, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_srv(anchor_pool_color_.Get(), DXGI_FORMAT_R10G10B10A2_UNORM, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_srv(anchor_pool_depth_.Get(), DXGI_FORMAT_R32_FLOAT, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_srv(anchor_pool_meta_.Get(), DXGI_FORMAT_R32_UINT, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_array_srv(anchor_page_table_.Get(), DXGI_FORMAT_R16_UINT, 1u, anchor_pose_count, h);
                h.ptr += srv_descriptor_stride_;
                create_structured_srv(anchor_pose_buffer_.Get(), 0u, anchor_pose_count, static_cast<UINT>(sizeof(AnchorPoseGpuData)), h);
                h.ptr += srv_descriptor_stride_;
                create_structured_srv(anchor_pool_slot_gen_.Get(), 0u, anchor_pool_capacity, static_cast<UINT>(sizeof(std::uint32_t)), h);
                h.ptr += srv_descriptor_stride_;
                create_tex_array_srv(dust2_pbr_.albedo_array.Get(), DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, d2_alb_desc.MipLevels, d2_alb_desc.DepthOrArraySize, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_array_srv(dust2_pbr_.normal_array.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, d2_nrm_desc.MipLevels, d2_nrm_desc.DepthOrArraySize, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_array_srv(dust2_pbr_.orm_array.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, d2_orm_desc.MipLevels, d2_orm_desc.DepthOrArraySize, h);
                h.ptr += srv_descriptor_stride_;
                create_structured_srv(lights_res, 0u, std::max<UINT>(light_cnt, 1u), static_cast<UINT>(sizeof(GpuClusterLight)), h);
                h.ptr += srv_descriptor_stride_;
                create_structured_srv(probes_res, 0u, std::max<UINT>(probe_cnt, 1u), static_cast<UINT>(sizeof(OctreeVisProbeGpu)), h);
                h.ptr += srv_descriptor_stride_;

                create_tex_uav(cache_slots_[write_slot].color_target.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, h);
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
                create_tex_uav(anchor_pool_color_.Get(), DXGI_FORMAT_R10G10B10A2_UNORM, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_uav(anchor_pool_depth_.Get(), DXGI_FORMAT_R32_FLOAT, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_uav(anchor_pool_meta_.Get(), DXGI_FORMAT_R32_UINT, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_array_uav(anchor_page_table_.Get(), DXGI_FORMAT_R16_UINT, anchor_pose_count, h);
                h.ptr += srv_descriptor_stride_;
                create_tex_uav(tile_pub_staging_target_.Get(), DXGI_FORMAT_R32_UINT, h);
                h.ptr += srv_descriptor_stride_;
                create_structured_uav(anchor_pool_slot_gen_.Get(), anchor_pool_capacity, h);
            }
        }
    }

    capture_readback_buffer_.Reset();
    capture_readback_row_pitch_ = ((viewport_width_ * 4u) + 255u) & ~255u;
    const D3D12_HEAP_PROPERTIES readback_props = readback_heap_props();
    const D3D12_RESOURCE_DESC cap_desc = buffer_desc(static_cast<std::uint64_t>(capture_readback_row_pitch_) * viewport_height_);
    check(
        device_->CreateCommittedResource(&readback_props, D3D12_HEAP_FLAG_NONE, &cap_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&capture_readback_buffer_)),
        "Create capture readback buffer");

    has_valid_cache_ = false;
    has_published_slot_ = false;
    paint_in_flight_ = false;
    paint_slice_active_ = false;
    paint_slice_first_chunk_ = false;
    has_async_paint_metrics_ = false;
    published_slot_ = 0;
    last_presented_slot_ = 0;
    slot_present_fence_values_.fill(0);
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

void Renderer::wait_for_paint_fence(std::uint64_t value) {
    if (value == 0 || !paint_fence_ || paint_fence_->GetCompletedValue() >= value) {
        return;
    }
    check(paint_fence_->SetEventOnCompletion(value, paint_fence_event_.get()), "SetEventOnCompletion paint");
    const DWORD wait_res = WaitForSingleObject(paint_fence_event_.get(), gpu_wait_timeout_ms);
    if (wait_res != WAIT_OBJECT_0) {
        const HRESULT removed = device_->GetDeviceRemovedReason();
        if (FAILED(removed)) {
            check(removed, "D3D12 device removed during paint wait");
        }
        throw std::runtime_error("Timed out waiting for D3D12 paint fence");
    }
}

void Renderer::flush_paint_queue() {
    if (!paint_queue_ || !paint_fence_) {
        paint_in_flight_ = false;
        return;
    }
    const std::uint64_t value = next_paint_fence_value_++;
    check(paint_queue_->Signal(paint_fence_.Get(), value), "Signal paint flush fence");
    wait_for_paint_fence(value);
    paint_in_flight_ = false;
}

void Renderer::flush() {
    flush_paint_queue();
    if (!command_queue_ || !fence_) {
        return;
    }
    const std::uint64_t value = next_fence_value_++;
    check(command_queue_->Signal(fence_.Get(), value), "Signal flush fence");
    wait_for_fence(value);
}

void Renderer::invalidate_cache() {
    has_valid_cache_ = false;
    has_published_slot_ = false;
    tile_pub_dir_initialized_ = false;
    pending_tile_pub_commit_ = false;
    pending_tile_pub_restore_staging_ = false;
    anchor_poses_.fill(AnchorPoseEntry{});
    anchor_gen_counter_ += 128u;
    anchor_pool_cursor_ = 0u;
    if (mapped_anchor_poses_) {
        std::memset(mapped_anchor_poses_, 0, static_cast<std::size_t>(anchor_pose_count) * sizeof(AnchorPoseGpuData));
    }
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
    const bool async_mode = config.async_present_enabled && paint_queue_ != nullptr;

    auto read_paint_ts_delta = [&](UINT a_idx, UINT b_idx) -> std::int64_t {
        if (paint_timestamp_frequency_ == 0 || !mapped_paint_timestamps_) {
            return 0;
        }
        const std::uint64_t a = mapped_paint_timestamps_[a_idx];
        const std::uint64_t b = mapped_paint_timestamps_[b_idx];
        if (b <= a) {
            return 0;
        }
        return static_cast<std::int64_t>(((b - a) * 1000000ULL) / paint_timestamp_frequency_);
    };

    auto update_paint_cost_ewma = [&](std::int64_t exec_us, std::uint32_t shaded_tiles) {
        if (exec_us > 0 && shaded_tiles > 0u) {
            const double sample = static_cast<double>(exec_us) / static_cast<double>(shaded_tiles);
            if (paint_us_per_tile_ewma_ <= 0.0) {
                paint_us_per_tile_ewma_ = sample;
            } else {
                const double alpha = (sample > paint_us_per_tile_ewma_) ? 0.45 : 0.15;
                paint_us_per_tile_ewma_ = paint_us_per_tile_ewma_ * (1.0 - alpha) + sample * alpha;
            }
        }
    };

    auto harvest_paint_metrics = [&](std::int64_t override_f, std::int64_t override_q, std::int64_t override_e) {
        if (override_f >= 0) {
            last_async_feeder_us_ = override_f;
            last_async_queue_us_ = override_q;
            last_async_execute_us_ = override_e;
        } else {
            last_async_feeder_us_ = read_paint_ts_delta(0u, 1u);
            last_async_queue_us_ = read_paint_ts_delta(1u, 2u);
            last_async_execute_us_ = read_paint_ts_delta(2u, 3u);
        }
        if (mapped_paint_stats_) {
            const std::uint32_t* st = mapped_paint_stats_;
            last_async_tile_metrics_.total_tiles = st[3];
            last_async_tile_metrics_.cached_tiles = st[4];
            last_async_tile_metrics_.shaded_tiles = st[5];
            last_async_tile_metrics_.coarse_tiles = st[6];
            last_async_tile_metrics_.starved_trailing_tiles = st[7];
            last_async_tile_metrics_.evicted_deferred_tiles = st[8];
            last_async_tile_metrics_.dirty_pixel_count = st[9];
            last_async_tile_metrics_.shaded_pixel_count = st[10];
            last_async_tile_metrics_.leading_edge_admitted = st[11];
            last_async_tile_metrics_.light_invalidated_tiles = st[14];
            last_async_tile_metrics_.mid_paint_published_tiles = st[50];
            last_async_tile_metrics_.mean_cache_age_x100 = (st[4] > 0u)
                ? static_cast<std::uint32_t>((static_cast<std::uint64_t>(st[12]) * 100ULL) / static_cast<std::uint64_t>(st[4]))
                : 0u;
            update_paint_cost_ewma(last_async_execute_us_, last_async_tile_metrics_.shaded_tiles);
        }
        has_async_paint_metrics_ = true;
    };

    if (async_mode != was_async_mode_ || config.scene_mode != last_scene_mode_) {
        flush();
        was_async_mode_ = async_mode;
        last_scene_mode_ = config.scene_mode;
        has_published_slot_ = false;
        has_valid_cache_ = false;
        tile_pub_dir_initialized_ = false;
        pending_tile_pub_commit_ = false;
        pending_tile_pub_restore_staging_ = false;
        paint_in_flight_ = false;
        paint_slice_active_ = false;
        paint_slice_first_chunk_ = false;
        has_async_paint_metrics_ = false;
        paint_is_range_ = false;
        paint_is_dust2_ = false;
        inflight_transparent_count_ = 0u;
        prev_muzzle_intensity_ = 0.0f;
        anchor_poses_.fill(AnchorPoseEntry{});
        anchor_gen_counter_ += 128u;
        anchor_pool_cursor_ = 0u;
        if (mapped_anchor_poses_) {
            std::memset(mapped_anchor_poses_, 0, static_cast<std::size_t>(anchor_pose_count) * sizeof(AnchorPoseGpuData));
        }
        for (UINT i = 0; i < swap_chain_buffer_count; ++i) {
            buffer_has_data_[i] = false;
        }
    }

    if (async_mode) {
        if (paint_in_flight_ && paint_fence_->GetCompletedValue() >= inflight_paint_fence_value_) {
            paint_in_flight_ = false;
            if (paint_slice_active_) {
                if (paint_slice_first_chunk_) {
                    paint_total_tiles_ = mapped_paint_stats_ ? mapped_paint_stats_[0] : 0u;
                    paint_feeder_accum_us_ = read_paint_ts_delta(0u, 1u);
                    paint_queue_accum_us_ = read_paint_ts_delta(1u, 2u);
                    paint_exec_accum_us_ = read_paint_ts_delta(2u, 3u);
                } else {
                    paint_exec_accum_us_ += read_paint_ts_delta(2u, 3u);
                }
                const CameraBasis& cur_c = config.snapshot.camera;
                const float dot_fwd = cur_c.forward.x * inflight_paint_camera_.forward.x
                    + cur_c.forward.y * inflight_paint_camera_.forward.y
                    + cur_c.forward.z * inflight_paint_camera_.forward.z;
                const float dpx = cur_c.position.x - inflight_paint_camera_.position.x;
                const float dpy = cur_c.position.y - inflight_paint_camera_.position.y;
                const float dpz = cur_c.position.z - inflight_paint_camera_.position.z;
                const float pos_d2 = dpx * dpx + dpy * dpy + dpz * dpz;
                const double age_sec = config.snapshot.scene_time_seconds - inflight_paint_time_;
                const bool paint_obsolete = (paint_next_tile_ < paint_total_tiles_)
                    && (config.snapshot.discontinuity || dot_fwd < 0.92f || pos_d2 > 0.72f || age_sec > 0.10);
                if (paint_obsolete) {
                    paint_slice_active_ = false;
                    paint_slice_first_chunk_ = false;
                    cancelled_paint_jobs_ += 1u;
                    pending_tile_pub_restore_staging_ = tile_pub_dir_initialized_;
                } else {
                    if (paint_per_tile_pub_) {
                        pending_tile_pub_commit_ = true;
                    }
                    if (paint_next_tile_ >= paint_total_tiles_) {
                        paint_slice_active_ = false;
                        paint_slice_first_chunk_ = false;
                        published_slot_ = paint_write_slot_;
                        published_camera_ = inflight_paint_camera_;
                        has_published_slot_ = true;
                        has_valid_cache_ = true;
                        result.paint_completed = true;
                        harvest_paint_metrics(paint_feeder_accum_us_, paint_queue_accum_us_, paint_exec_accum_us_);
                    }
                }
            } else {
                if (paint_per_tile_pub_) {
                    pending_tile_pub_commit_ = true;
                }
                published_slot_ = paint_write_slot_;
                published_camera_ = inflight_paint_camera_;
                has_published_slot_ = true;
                has_valid_cache_ = true;
                result.paint_completed = true;
                harvest_paint_metrics(-1, -1, -1);
            }
        }
        if (has_async_paint_metrics_) {
            result.has_completed_metrics = true;
            result.feeder_gpu_us = last_async_feeder_us_;
            result.queue_gpu_us = last_async_queue_us_;
            result.execute_gpu_us = last_async_execute_us_;
            result.tile_metrics = last_async_tile_metrics_;
        }
        if (buffer_has_data_[buffer_index] && timestamp_frequency_ > 0 && mapped_timestamps_) {
            const std::uint64_t* ts = mapped_timestamps_ + static_cast<std::size_t>(buffer_index) * timestamps_per_frame;
            result.present_gpu_us = (ts[4] > ts[3])
                ? static_cast<std::int64_t>(((ts[4] - ts[3]) * 1000000ULL) / timestamp_frequency_)
                : 0;
        }
    } else if (buffer_has_data_[buffer_index]) {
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
            result.tile_metrics.mid_paint_published_tiles = st[50];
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
    const CameraBasis& prev_cam = (async_mode && has_published_slot_) ? published_camera_ : config.snapshot.previous_camera;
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

    const bool use_dust2 = (config.scene_mode == SceneMode::de_dust2 && dust2_map_.loaded && dust2_vertex_buffer_ && dust2_index_buffer_ && config.range_frame != nullptr);
    const bool is_range = ((config.scene_mode == SceneMode::tactical_range || use_dust2) && config.range_frame != nullptr);
    const std::uint32_t active_lights = use_dust2 ? static_cast<std::uint32_t>(dust2_map_.lights.size()) : range_light_count_;
    const std::uint32_t active_probes = use_dust2 ? static_cast<std::uint32_t>(dust2_map_.probes.size()) : range_probe_count_;
    tile_cb.world_lighting_params[0] = active_lights;
    tile_cb.world_lighting_params[1] = active_probes;
    tile_cb.world_lighting_params[2] = use_dust2 ? 1u : 0u;
    tile_cb.world_lighting_params[3] = static_cast<std::uint32_t>(config.snapshot.frame_id & 0xFFFFFFFFULL);
    if (use_dust2) {
        select_dust2_octree_draws(
            dust2_map_,
            config.snapshot.camera,
            aspect,
            dust2_visible_chunks_,
            last_dust2_octree_telemetry_);
    }
    if (is_range) {
        const auto& hud = config.range_frame->hud;
        const float muzzle_intensity = hud.muzzle_flash_alpha * 1.4f;
        tile_cb.light0_pos_radius[0] = hud.muzzle_world_pos.x;
        tile_cb.light0_pos_radius[1] = hud.muzzle_world_pos.y;
        tile_cb.light0_pos_radius[2] = hud.muzzle_world_pos.z;
        tile_cb.light0_pos_radius[3] = muzzle_intensity;
        tile_cb.prev_light0_pos_inval[0] = prev_muzzle_pos_.x;
        tile_cb.prev_light0_pos_inval[1] = prev_muzzle_pos_.y;
        tile_cb.prev_light0_pos_inval[2] = prev_muzzle_pos_.z;
        tile_cb.prev_light0_pos_inval[3] = prev_muzzle_intensity_;
        tile_cb.light1_pos_radius[0] = 1.0f;
        tile_cb.light1_pos_radius[1] = 1.0f;
        tile_cb.light1_pos_radius[2] = static_cast<float>(prev_range_scene_time_);
        tile_cb.light1_pos_radius[3] = 0.0f;
        tile_cb.prev_light1_pos_pbr[0] = 0.0f;
        tile_cb.prev_light1_pos_pbr[1] = 0.0f;
        tile_cb.prev_light1_pos_pbr[2] = config.light_inval_enabled ? 1.0f : 0.0f;
        tile_cb.prev_light1_pos_pbr[3] = config.pbr_enabled ? 1.0f : 0.0f;
    } else {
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
    }

    auto upload_range_slot_data = [&](UINT slot) {
        if (!is_range) return;
        RangeSceneConstantsData rcb{};
        std::memcpy(rcb.camera_position_tan_y, tile_cb.camera_position_tan_y, sizeof(rcb.camera_position_tan_y));
        std::memcpy(rcb.camera_right_tan_x, tile_cb.camera_right_tan_x, sizeof(rcb.camera_right_tan_x));
        std::memcpy(rcb.camera_up_rcp_width, tile_cb.camera_up_rcp_width, sizeof(rcb.camera_up_rcp_width));
        std::memcpy(rcb.camera_forward_rcp_height, tile_cb.camera_forward_rcp_height, sizeof(rcb.camera_forward_rcp_height));
        std::memcpy(rcb.previous_camera_position_rcp_tan_y, tile_cb.previous_camera_position_rcp_tan_y, sizeof(rcb.previous_camera_position_rcp_tan_y));
        std::memcpy(rcb.previous_camera_right_rcp_tan_x, tile_cb.previous_camera_right_rcp_tan_x, sizeof(rcb.previous_camera_right_rcp_tan_x));
        std::memcpy(rcb.previous_camera_up_cut, tile_cb.previous_camera_up_cut, sizeof(rcb.previous_camera_up_cut));
        std::memcpy(rcb.previous_camera_forward_time, tile_cb.previous_camera_forward_time, sizeof(rcb.previous_camera_forward_time));
        std::memcpy(rcb.muzzle_light_pos_intensity, tile_cb.light0_pos_radius, sizeof(rcb.muzzle_light_pos_intensity));
        rcb.range_flags[0] = 1.0f;
        rcb.range_flags[1] = 1.0f;
        rcb.range_flags[2] = static_cast<float>(prev_range_scene_time_);
        rcb.range_flags[3] = 0.0f;
        std::memcpy(rcb.world_lighting_params, tile_cb.world_lighting_params, sizeof(rcb.world_lighting_params));
        std::memcpy(mapped_range_scene_cb_ + static_cast<std::size_t>(slot) * 256u, &rcb, sizeof(rcb));
        std::memcpy(
            mapped_range_instances_ + static_cast<std::size_t>(slot) * max_range_instances * sizeof(RangeInstanceGpu),
            config.range_frame->instances.data(),
            max_range_instances * sizeof(RangeInstanceGpu));
        prev_muzzle_pos_ = config.range_frame->hud.muzzle_world_pos;
        prev_muzzle_intensity_ = config.range_frame->hud.muzzle_flash_alpha * 1.4f;
        prev_range_scene_time_ = config.snapshot.scene_time_seconds;
    };

    auto record_range_vis_pass = [&](ID3D12GraphicsCommandList* cmd, UINT write_slot, const TacticalRangeFrame& rf) {
        D3D12_CPU_DESCRIPTOR_HANDLE rtv_base = range_rtv_heap_->GetCPUDescriptorHandleForHeapStart();
        D3D12_CPU_DESCRIPTOR_HANDLE rtvs[3]{
            rtv_base,
            D3D12_CPU_DESCRIPTOR_HANDLE{rtv_base.ptr + static_cast<SIZE_T>(2u + write_slot) * rtv_descriptor_stride_},
            D3D12_CPU_DESCRIPTOR_HANDLE{rtv_base.ptr + static_cast<SIZE_T>(1u) * rtv_descriptor_stride_},
        };
        D3D12_CPU_DESCRIPTOR_HANDLE dsv = range_dsv_heap_->GetCPUDescriptorHandleForHeapStart();
        const float clear_zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        const float clear_depth[4] = {1000.0f, 1000.0f, 1000.0f, 1000.0f};
        cmd->ClearRenderTargetView(rtvs[0], clear_zero, 0, nullptr);
        cmd->ClearRenderTargetView(rtvs[1], clear_depth, 0, nullptr);
        cmd->ClearRenderTargetView(rtvs[2], clear_zero, 0, nullptr);
        cmd->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);

        cmd->OMSetRenderTargets(3, rtvs, FALSE, &dsv);
        D3D12_VIEWPORT rvp{0.0f, 0.0f, static_cast<float>(viewport_width_), static_cast<float>(viewport_height_), 0.0f, 1.0f};
        D3D12_RECT rsc{0, 0, static_cast<LONG>(viewport_width_), static_cast<LONG>(viewport_height_)};
        cmd->RSSetViewports(1, &rvp);
        cmd->RSSetScissorRects(1, &rsc);
        cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cmd->IASetVertexBuffers(0, 1, use_dust2 ? &dust2_vb_view_ : &range_vb_view_);
        cmd->IASetIndexBuffer(use_dust2 ? &dust2_ib_view_ : &range_ib_view_);

        ID3D12DescriptorHeap* pbr_heaps[] = {range_pbr_srv_heap_.Get()};
        cmd->SetDescriptorHeaps(1, pbr_heaps);
        cmd->SetGraphicsRootSignature(range_gfx_root_signature_.Get());
        cmd->SetPipelineState(use_dust2 ? dust2_vis_pipeline_.Get() : range_vis_pipeline_.Get());
        cmd->SetGraphicsRootConstantBufferView(0, range_scene_cb_->GetGPUVirtualAddress() + static_cast<std::uint64_t>(write_slot) * 256u);
        cmd->SetGraphicsRootShaderResourceView(
            2,
            range_instance_buffer_->GetGPUVirtualAddress() + static_cast<std::uint64_t>(write_slot) * max_range_instances * sizeof(RangeInstanceGpu));
        cmd->SetGraphicsRootDescriptorTable(3, range_pbr_srv_heap_->GetGPUDescriptorHandleForHeapStart());
        D3D12_GPU_DESCRIPTOR_HANDLE ext_srv = range_pbr_srv_heap_->GetGPUDescriptorHandleForHeapStart();
        ext_srv.ptr += static_cast<UINT64>(use_dust2 ? 16u : 11u) * srv_descriptor_stride_;
        cmd->SetGraphicsRootDescriptorTable(4, ext_srv);

        const auto& active_submeshes = use_dust2 ? dust2_viewmodel_submeshes_ : range_submeshes_;
        if (use_dust2) {
            for (const auto& ch : dust2_visible_chunks_) {
                const std::uint32_t meta[4] = {0u, 0u, ch.index_offset / 3u, 0u};
                cmd->SetGraphicsRoot32BitConstants(1, 4, meta, 0);
                cmd->DrawIndexedInstanced(ch.index_count, 1u, ch.index_offset, 0, 0u);
            }
            cmd->SetPipelineState(range_vis_pipeline_.Get());
            for (std::uint32_t d = 0u; d < rf.draw_count; ++d) {
                const auto& draw = rf.draws[d];
                if (draw.viewmodel) continue;
                if (draw.mesh == RangeMeshKind::static_world
                    || draw.mesh == RangeMeshKind::target_plate
                    || draw.mesh == RangeMeshKind::transparent_glass) {
                    continue;
                }
                const auto& sub = active_submeshes[static_cast<std::size_t>(draw.mesh)];
                if (sub.index_count == 0u) continue;
                const std::uint32_t meta[4] = {draw.instance_index, 0u, sub.index_offset / 3u, 0u};
                cmd->SetGraphicsRoot32BitConstants(1, 4, meta, 0);
                cmd->DrawIndexedInstanced(sub.index_count, 1u, sub.index_offset, 0, 0u);
            }
        } else {
            for (std::uint32_t d = 0u; d < rf.draw_count; ++d) {
                const auto& draw = rf.draws[d];
                if (draw.viewmodel || draw.mesh == RangeMeshKind::transparent_glass) continue;
                const auto& sub = range_submeshes_[static_cast<std::size_t>(draw.mesh)];
                if (sub.index_count == 0u) continue;
                const std::uint32_t meta[4] = {draw.instance_index, 0u, sub.index_offset / 3u, 0u};
                cmd->SetGraphicsRoot32BitConstants(1, 4, meta, 0);
                cmd->DrawIndexedInstanced(sub.index_count, 1u, sub.index_offset, 0, 0u);
            }
        }
        cmd->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
        for (std::uint32_t d = 0u; d < rf.draw_count; ++d) {
            const auto& draw = rf.draws[d];
            if (!draw.viewmodel || draw.mesh == RangeMeshKind::transparent_glass) continue;
            const auto& sub = active_submeshes[static_cast<std::size_t>(draw.mesh)];
            if (sub.index_count == 0u) continue;
            const std::uint32_t meta[4] = {draw.instance_index, 1u, sub.index_offset / 3u, 0u};
            cmd->SetGraphicsRoot32BitConstants(1, 4, meta, 0);
            cmd->DrawIndexedInstanced(sub.index_count, 1u, sub.index_offset, 0, 0u);
        }
    };

    auto record_range_glass_pass = [&](ID3D12GraphicsCommandList* cmd, UINT write_slot, const RangeDrawCall* glass_draws, UINT glass_count) {
        if (glass_count == 0u) return;
        D3D12_CPU_DESCRIPTOR_HANDLE color_rtv = range_rtv_heap_->GetCPUDescriptorHandleForHeapStart();
        color_rtv.ptr += static_cast<SIZE_T>(5u + write_slot) * rtv_descriptor_stride_;
        cmd->OMSetRenderTargets(1, &color_rtv, FALSE, nullptr);
        D3D12_VIEWPORT rvp{0.0f, 0.0f, static_cast<float>(viewport_width_), static_cast<float>(viewport_height_), 0.0f, 1.0f};
        D3D12_RECT rsc{0, 0, static_cast<LONG>(viewport_width_), static_cast<LONG>(viewport_height_)};
        cmd->RSSetViewports(1, &rvp);
        cmd->RSSetScissorRects(1, &rsc);
        cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cmd->IASetVertexBuffers(0, 1, &range_vb_view_);
        cmd->IASetIndexBuffer(&range_ib_view_);

        ID3D12DescriptorHeap* pbr_heaps[] = {range_pbr_srv_heap_.Get()};
        cmd->SetDescriptorHeaps(1, pbr_heaps);
        cmd->SetGraphicsRootSignature(range_transparent_root_signature_.Get());
        cmd->SetPipelineState(range_transparent_pipeline_.Get());
        cmd->SetGraphicsRootConstantBufferView(0, range_scene_cb_->GetGPUVirtualAddress() + static_cast<std::uint64_t>(write_slot) * 256u);
        cmd->SetGraphicsRootShaderResourceView(
            2,
            range_instance_buffer_->GetGPUVirtualAddress() + static_cast<std::uint64_t>(write_slot) * max_range_instances * sizeof(RangeInstanceGpu));
        cmd->SetGraphicsRootDescriptorTable(3, range_pbr_srv_heap_->GetGPUDescriptorHandleForHeapStart());
        D3D12_GPU_DESCRIPTOR_HANDLE ext_srv = range_pbr_srv_heap_->GetGPUDescriptorHandleForHeapStart();
        ext_srv.ptr += static_cast<UINT64>(11u) * srv_descriptor_stride_;
        cmd->SetGraphicsRootDescriptorTable(4, ext_srv);
        D3D12_GPU_DESCRIPTOR_HANDLE depth_srv = range_pbr_srv_heap_->GetGPUDescriptorHandleForHeapStart();
        depth_srv.ptr += static_cast<UINT64>(8u + write_slot) * srv_descriptor_stride_;
        cmd->SetGraphicsRootDescriptorTable(5, depth_srv);

        for (UINT i = 0u; i < glass_count; ++i) {
            const auto& draw = glass_draws[i];
            const auto& sub = range_submeshes_[static_cast<std::size_t>(draw.mesh)];
            if (sub.index_count == 0u) continue;
            const std::uint32_t meta[4] = {draw.instance_index, draw.viewmodel ? 1u : 0u, sub.index_offset / 3u, 0u};
            cmd->SetGraphicsRoot32BitConstants(1, 4, meta, 0);
            cmd->DrawIndexedInstanced(sub.index_count, 1u, sub.index_offset, 0, 0u);
        }
    };

    const bool freeze_cache = config.freeze_cache_update && has_valid_cache_ && !config.snapshot.discontinuity && !async_mode;
    const bool starting_new_paint = !freeze_cache && (!async_mode || (!paint_in_flight_ && !paint_slice_active_));
    if (starting_new_paint) {
        if (!use_prev) {
            anchor_poses_.fill(AnchorPoseEntry{});
            anchor_gen_counter_ += 128u;
            anchor_pool_cursor_ = 0u;
        }
        anchor_gen_counter_ += 1u;
        if (anchor_gen_counter_ == 0u || anchor_gen_counter_ > 0x0FFFFFF0u) {
            anchor_poses_.fill(AnchorPoseEntry{});
            anchor_gen_counter_ = 1u;
        }
        const UINT cur_anchor_slot = anchor_gen_counter_ & (anchor_pose_count - 1u);
        anchor_poses_[cur_anchor_slot] = AnchorPoseEntry{cam, anchor_gen_counter_, config.snapshot.scene_time_seconds};
        pub_epoch_counter_ = (pub_epoch_counter_ + 1u) & 0x7FFFFFu;
        if (mapped_anchor_poses_) {
            auto* dst = reinterpret_cast<AnchorPoseGpuData*>(mapped_anchor_poses_);
            for (UINT i = 0u; i < anchor_pose_count; ++i) {
                const CameraBasis& ac = anchor_poses_[i].camera;
                const float ac_tan_x = ac.tan_half_fov_y * aspect;
                dst[i].pos_rcptany[0] = ac.position.x;
                dst[i].pos_rcptany[1] = ac.position.y;
                dst[i].pos_rcptany[2] = ac.position.z;
                dst[i].pos_rcptany[3] = 1.0f / std::max(ac.tan_half_fov_y, 1e-4f);
                dst[i].right_rcptanx[0] = ac.right.x;
                dst[i].right_rcptanx[1] = ac.right.y;
                dst[i].right_rcptanx[2] = ac.right.z;
                dst[i].right_rcptanx[3] = 1.0f / std::max(ac_tan_x, 1e-4f);
                dst[i].up_time[0] = ac.up.x;
                dst[i].up_time[1] = ac.up.y;
                dst[i].up_time[2] = ac.up.z;
                dst[i].up_time[3] = static_cast<float>(anchor_poses_[i].timestamp_seconds);
                dst[i].fwd_gen[0] = ac.forward.x;
                dst[i].fwd_gen[1] = ac.forward.y;
                dst[i].fwd_gen[2] = ac.forward.z;
                std::uint32_t g_bits = anchor_poses_[i].generation;
                std::memcpy(&dst[i].fwd_gen[3], &g_bits, sizeof(g_bits));
                dst[i].meta_extra[0] = aspect;
                dst[i].meta_extra[1] = 0.0f;
                dst[i].meta_extra[2] = 0.0f;
                dst[i].meta_extra[3] = 0.0f;
            }
        }
    }
    const UINT active_anchor_slot = anchor_gen_counter_ & (anchor_pose_count - 1u);
    const std::uint32_t total_viewport_px = viewport_width_ * viewport_height_;
    const std::uint32_t pixel_budget_px = config.cache_reuse_enabled
        ? std::max<std::uint32_t>(256u, (total_viewport_px * static_cast<std::uint32_t>(std::clamp(config.tile_budget_pct, 1, 100))) / 100u)
        : total_viewport_px;
    const UINT current_pool_base = anchor_pool_cursor_;
    if (starting_new_paint) {
        UINT step_slots = (tile_dims.width == 16u && tile_dims.height == 16u) ? effective_budget : total_tiles;
        if (config.pixel_budget_enabled && config.tile_shape == TileShape::hier_16x16) {
            step_slots = std::min<UINT>(total_tiles, step_slots * 2u);
        }
        anchor_pool_cursor_ = (anchor_pool_cursor_ + step_slots) & (anchor_pool_capacity - 1u);
    }
    tile_cb.anchor_ctrl[0] = (config.anchor_reproj_enabled && config.cache_reuse_enabled) ? 1u : 0u;
    tile_cb.anchor_ctrl[1] = anchor_gen_counter_;
    tile_cb.anchor_ctrl[2] = active_anchor_slot;
    tile_cb.anchor_ctrl[3] = config.time_anchor_enabled ? 1u : 0u;
    tile_cb.uarch_v2_flags[0] = (config.pixel_budget_enabled && config.cache_reuse_enabled) ? 1u : 0u;
    tile_cb.uarch_v2_flags[1] = pixel_budget_px;
    tile_cb.uarch_v2_flags[2] = 0u;
    tile_cb.uarch_v2_flags[3] = (config.persistent_sched_enabled ? 2u : 0u) | (config.half_res_baseline_enabled ? 4u : 0u);
    tile_cb.anchor_time_params[0] = static_cast<float>(config.snapshot.scene_time_seconds);
    tile_cb.anchor_time_params[1] = 0.65f;
    tile_cb.anchor_time_params[2] = static_cast<float>(current_pool_base);
    tile_cb.anchor_time_params[3] = 0.0f;

    std::memcpy(mapped_tile_constants_ + static_cast<std::size_t>(buffer_index) * tile_constant_stride, &tile_cb, sizeof(tile_cb));

    const std::uint64_t indirect_bytes = static_cast<std::uint64_t>(indirect_u32_count) * sizeof(std::uint32_t);
    UINT present_slot = freeze_cache ? last_presented_slot_ : active_write_slot_;

    if (async_mode) {
        if (!paint_in_flight_) {
            if (paint_slice_active_) {
                const UINT remaining = (paint_total_tiles_ > paint_next_tile_) ? (paint_total_tiles_ - paint_next_tile_) : 0u;
                const UINT this_count = std::min(paint_chunk_tiles_, remaining);
                const bool is_final = (paint_next_tile_ + this_count) >= paint_total_tiles_;

                check(paint_allocator_->Reset(), "Reset paint slice allocator");
                check(paint_cmd_list_->Reset(paint_allocator_.Get(), nullptr), "Reset paint slice cmdlist");

                ID3D12Resource* anc_res[5] = {
                    anchor_pool_color_.Get(),
                    anchor_pool_depth_.Get(),
                    anchor_pool_meta_.Get(),
                    anchor_page_table_.Get(),
                    anchor_pool_slot_gen_.Get(),
                };
                if (paint_use_persistent_) {
                    D3D12_RESOURCE_BARRIER r0{};
                    r0.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    r0.Transition.pResource = tile_indirect_args_uav_.Get();
                    r0.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                    r0.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
                    r0.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    paint_cmd_list_->ResourceBarrier(1, &r0);
                    paint_cmd_list_->CopyBufferRegion(tile_indirect_args_uav_.Get(), 196u, tile_indirect_args_init_upload_.Get(), 196u, 4u);
                    r0.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
                    r0.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    paint_cmd_list_->ResourceBarrier(1, &r0);
                }
                const std::uint32_t slice_consts[4] = {
                    paint_next_tile_,
                    1u,
                    paint_next_tile_ + this_count,
                    (paint_use_persistent_ ? 1u : 0u) | (is_final ? 0u : 2u),
                };
                if (paint_is_range_) {
                    D3D12_RESOURCE_BARRIER beg_b[13]{};
                    ID3D12Resource* uav_res[10] = {
                        cache_slots_[paint_write_slot_].color_target.Get(),
                        cache_slots_[paint_write_slot_].vis_target.Get(),
                        cache_slots_[paint_write_slot_].tile_dir_target.Get(),
                        tile_pub_staging_target_.Get(),
                        tile_indirect_args_uav_.Get(),
                        anc_res[0], anc_res[1], anc_res[2], anc_res[3], anc_res[4],
                    };
                    for (int r = 0; r < 10; ++r) {
                        beg_b[r].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        beg_b[r].Transition.pResource = uav_res[r];
                        beg_b[r].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                        beg_b[r].Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                        beg_b[r].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    }
                    ID3D12Resource* srv_res[3] = {
                        range_vis_raw_target_.Get(),
                        cache_slots_[paint_write_slot_].depth_target.Get(),
                        range_motion_target_.Get(),
                    };
                    for (int s = 0; s < 3; ++s) {
                        beg_b[10 + s].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        beg_b[10 + s].Transition.pResource = srv_res[s];
                        beg_b[10 + s].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                        beg_b[10 + s].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                        beg_b[10 + s].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    }
                    paint_cmd_list_->ResourceBarrier(13, beg_b);

                    if (paint_timestamp_frequency_ > 0 && paint_timestamp_heap_) {
                        paint_cmd_list_->EndQuery(paint_timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2u);
                    }

                    ID3D12DescriptorHeap* p_heaps[] = {range_compute_heap_.Get()};
                    paint_cmd_list_->SetDescriptorHeaps(1, p_heaps);
                    paint_cmd_list_->SetComputeRootSignature(range_compute_root_signature_.Get());
                    paint_cmd_list_->SetComputeRootConstantBufferView(0, paint_constant_buffer_->GetGPUVirtualAddress());
                    const UINT table_index = (paint_is_dust2_ ? cache_slot_count * cache_slot_count : 0u)
                        + paint_write_slot_ * cache_slot_count + paint_read_slot_;
                    D3D12_GPU_DESCRIPTOR_HANDLE p_handle = range_compute_heap_->GetGPUDescriptorHandleForHeapStart();
                    p_handle.ptr += static_cast<UINT64>(table_index * range_compute_descriptors_per_slot) * srv_descriptor_stride_;
                    paint_cmd_list_->SetComputeRootDescriptorTable(1, p_handle);
                    paint_cmd_list_->SetComputeRoot32BitConstants(2, 4, slice_consts, 0);

                    paint_cmd_list_->SetPipelineState(range_execute_pipeline_.Get());
                    if (this_count > 0u) {
                        paint_cmd_list_->Dispatch(paint_use_persistent_ ? persistent_worker_groups : this_count, 1u, 1u);
                    }
                    D3D12_RESOURCE_BARRIER p_uav_b{};
                    p_uav_b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                    p_uav_b.UAV.pResource = nullptr;
                    paint_cmd_list_->ResourceBarrier(1, &p_uav_b);

                    D3D12_RESOURCE_STATES color_end_before = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    D3D12_RESOURCE_STATES depth_end_before = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                    if (is_final && inflight_transparent_count_ > 0u) {
                        D3D12_RESOURCE_BARRIER g_b[2]{};
                        g_b[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        g_b[0].Transition.pResource = cache_slots_[paint_write_slot_].color_target.Get();
                        g_b[0].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                        g_b[0].Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
                        g_b[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                        g_b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        g_b[1].Transition.pResource = cache_slots_[paint_write_slot_].depth_target.Get();
                        g_b[1].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                        g_b[1].Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
                        g_b[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                        paint_cmd_list_->ResourceBarrier(2, g_b);
                        record_range_glass_pass(paint_cmd_list_.Get(), paint_write_slot_, inflight_transparent_draws_.data(), inflight_transparent_count_);
                        color_end_before = D3D12_RESOURCE_STATE_RENDER_TARGET;
                        depth_end_before = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
                    }

                    if (paint_timestamp_frequency_ > 0 && paint_timestamp_heap_) {
                        paint_cmd_list_->EndQuery(paint_timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 3u);
                        paint_cmd_list_->ResolveQueryData(
                            paint_timestamp_heap_.Get(),
                            D3D12_QUERY_TYPE_TIMESTAMP,
                            2u,
                            2u,
                            paint_timestamp_readback_.Get(),
                            2u * sizeof(std::uint64_t));
                    }

                    D3D12_RESOURCE_STATES ind_after = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    if (is_final) {
                        D3D12_RESOURCE_BARRIER to_src{};
                        to_src.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        to_src.Transition.pResource = tile_indirect_args_uav_.Get();
                        to_src.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                        to_src.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
                        to_src.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                        paint_cmd_list_->ResourceBarrier(1, &to_src);
                        paint_cmd_list_->CopyBufferRegion(paint_stats_readback_.Get(), 0, tile_indirect_args_uav_.Get(), 0, indirect_bytes);
                        ind_after = D3D12_RESOURCE_STATE_COPY_SOURCE;
                    }

                    D3D12_RESOURCE_BARRIER end_b[13]{};
                    end_b[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[0].Transition.pResource = cache_slots_[paint_write_slot_].color_target.Get();
                    end_b[0].Transition.StateBefore = color_end_before;
                    end_b[0].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    end_b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[1].Transition.pResource = cache_slots_[paint_write_slot_].vis_target.Get();
                    end_b[1].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    end_b[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    end_b[2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[2].Transition.pResource = cache_slots_[paint_write_slot_].tile_dir_target.Get();
                    end_b[2].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    end_b[2].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[2].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    end_b[3].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[3].Transition.pResource = tile_pub_staging_target_.Get();
                    end_b[3].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    end_b[3].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[3].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    end_b[4].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[4].Transition.pResource = tile_indirect_args_uav_.Get();
                    end_b[4].Transition.StateBefore = ind_after;
                    end_b[4].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[4].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    for (int a = 0; a < 5; ++a) {
                        end_b[5 + a].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        end_b[5 + a].Transition.pResource = anc_res[a];
                        end_b[5 + a].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                        end_b[5 + a].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                        end_b[5 + a].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    }
                    end_b[10].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[10].Transition.pResource = range_vis_raw_target_.Get();
                    end_b[10].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                    end_b[10].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[10].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    end_b[11].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[11].Transition.pResource = cache_slots_[paint_write_slot_].depth_target.Get();
                    end_b[11].Transition.StateBefore = depth_end_before;
                    end_b[11].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[11].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    end_b[12].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[12].Transition.pResource = range_motion_target_.Get();
                    end_b[12].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                    end_b[12].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[12].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    paint_cmd_list_->ResourceBarrier(13, end_b);
                } else {
                ID3D12Resource* write_res[7] = {
                    cache_slots_[paint_write_slot_].color_target.Get(),
                    cache_slots_[paint_write_slot_].depth_target.Get(),
                    cache_slots_[paint_write_slot_].vis_target.Get(),
                    cache_slots_[paint_write_slot_].tile_dir_target.Get(),
                    cache_slots_[paint_write_slot_].static_base_target.Get(),
                    cache_slots_[paint_write_slot_].static_nrm_target.Get(),
                    tile_pub_staging_target_.Get(),
                };
                D3D12_RESOURCE_BARRIER beg_b[13]{};
                for (int r = 0; r < 7; ++r) {
                    beg_b[r].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    beg_b[r].Transition.pResource = write_res[r];
                    beg_b[r].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                    beg_b[r].Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    beg_b[r].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                }
                beg_b[7].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                beg_b[7].Transition.pResource = tile_indirect_args_uav_.Get();
                beg_b[7].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                beg_b[7].Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                beg_b[7].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                for (int a = 0; a < 5; ++a) {
                    beg_b[8 + a].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    beg_b[8 + a].Transition.pResource = anc_res[a];
                    beg_b[8 + a].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                    beg_b[8 + a].Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    beg_b[8 + a].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                }
                paint_cmd_list_->ResourceBarrier(13, beg_b);

                if (paint_timestamp_frequency_ > 0 && paint_timestamp_heap_) {
                    paint_cmd_list_->EndQuery(paint_timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2u);
                }

                ID3D12DescriptorHeap* p_heaps[] = {compute_heap_.Get()};
                paint_cmd_list_->SetDescriptorHeaps(1, p_heaps);
                paint_cmd_list_->SetComputeRootSignature(tile_root_signature_.Get());
                paint_cmd_list_->SetComputeRootConstantBufferView(0, paint_constant_buffer_->GetGPUVirtualAddress());
                const UINT table_index = paint_write_slot_ * cache_slot_count + paint_read_slot_;
                D3D12_GPU_DESCRIPTOR_HANDLE p_handle = compute_heap_->GetGPUDescriptorHandleForHeapStart();
                p_handle.ptr += static_cast<UINT64>(table_index * compute_descriptors_per_slot) * srv_descriptor_stride_;
                paint_cmd_list_->SetComputeRootDescriptorTable(1, p_handle);
                paint_cmd_list_->SetComputeRoot32BitConstants(2, 4, slice_consts, 0);

                paint_cmd_list_->SetPipelineState(tile_execute_pipeline_.Get());
                if (this_count > 0u) {
                    paint_cmd_list_->Dispatch(paint_use_persistent_ ? persistent_worker_groups : this_count, 1u, 1u);
                }
                D3D12_RESOURCE_BARRIER p_uav_b{};
                p_uav_b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                p_uav_b.UAV.pResource = nullptr;
                paint_cmd_list_->ResourceBarrier(1, &p_uav_b);

                if (paint_timestamp_frequency_ > 0 && paint_timestamp_heap_) {
                    paint_cmd_list_->EndQuery(paint_timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 3u);
                    paint_cmd_list_->ResolveQueryData(
                        paint_timestamp_heap_.Get(),
                        D3D12_QUERY_TYPE_TIMESTAMP,
                        2u,
                        2u,
                        paint_timestamp_readback_.Get(),
                        2u * sizeof(std::uint64_t));
                }

                D3D12_RESOURCE_STATES ind_after = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                if (is_final) {
                    D3D12_RESOURCE_BARRIER to_src{};
                    to_src.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    to_src.Transition.pResource = tile_indirect_args_uav_.Get();
                    to_src.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    to_src.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
                    to_src.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    paint_cmd_list_->ResourceBarrier(1, &to_src);
                    paint_cmd_list_->CopyBufferRegion(paint_stats_readback_.Get(), 0, tile_indirect_args_uav_.Get(), 0, indirect_bytes);
                    ind_after = D3D12_RESOURCE_STATE_COPY_SOURCE;
                }

                D3D12_RESOURCE_BARRIER end_b[13]{};
                for (int r = 0; r < 7; ++r) {
                    end_b[r].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[r].Transition.pResource = write_res[r];
                    end_b[r].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    end_b[r].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[r].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                }
                end_b[7].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                end_b[7].Transition.pResource = tile_indirect_args_uav_.Get();
                end_b[7].Transition.StateBefore = ind_after;
                end_b[7].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                end_b[7].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                for (int a = 0; a < 5; ++a) {
                    end_b[8 + a].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[8 + a].Transition.pResource = anc_res[a];
                    end_b[8 + a].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    end_b[8 + a].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[8 + a].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                }
                paint_cmd_list_->ResourceBarrier(13, end_b);
                }

                check(paint_cmd_list_->Close(), "Close paint slice cmdlist");
                ID3D12CommandList* p_lists[] = {paint_cmd_list_.Get()};
                paint_queue_->ExecuteCommandLists(1, p_lists);
                inflight_paint_fence_value_ = next_paint_fence_value_++;
                check(paint_queue_->Signal(paint_fence_.Get(), inflight_paint_fence_value_), "Signal paint slice fence");
                paint_in_flight_ = true;
                paint_slice_first_chunk_ = false;
                paint_next_tile_ += this_count;
                result.async_reused_present = true;
            } else {
                UINT next_write = 0u;
                for (UINT cand = 0u; cand < cache_slot_count; ++cand) {
                    if ((!has_published_slot_ || cand != published_slot_) && (!has_published_slot_ || cand != last_presented_slot_)) {
                        next_write = cand;
                        break;
                    }
                }
                const UINT next_read = has_published_slot_ ? published_slot_ : ((next_write + 1u) % cache_slot_count);
                const bool use_per_tile_pub = config.per_tile_pub_enabled;
                const bool use_persistent = config.persistent_sched_enabled;
                tile_cb.uarch_v2_flags[2] = (next_write & 3u) | ((active_anchor_slot & 127u) << 2u) | ((pub_epoch_counter_ & 0x7FFFFFu) << 9u);
                tile_cb.uarch_v2_flags[3] = (use_per_tile_pub ? 1u : 0u) | (use_persistent ? 2u : 0u) | (config.half_res_baseline_enabled ? 4u : 0u);
                std::memcpy(mapped_paint_constants_, &tile_cb, sizeof(tile_cb));
                upload_range_slot_data(next_write);
                paint_is_range_ = is_range;
                paint_is_dust2_ = use_dust2;
                paint_pose_slot_ = active_anchor_slot;
                paint_use_persistent_ = use_persistent;
                paint_per_tile_pub_ = use_per_tile_pub;
                inflight_paint_time_ = config.snapshot.scene_time_seconds;
                inflight_transparent_count_ = 0u;
                if (is_range && !use_dust2) {
                    for (std::uint32_t d = 0u; d < config.range_frame->draw_count; ++d) {
                        if (config.range_frame->draws[d].mesh == RangeMeshKind::transparent_glass && inflight_transparent_count_ < inflight_transparent_draws_.size()) {
                            inflight_transparent_draws_[inflight_transparent_count_++] = config.range_frame->draws[d];
                        }
                    }
                }

                const double est_exec_us = static_cast<double>(effective_budget) * paint_us_per_tile_ewma_;
                UINT slice_chunk = effective_budget;
                bool use_slicing = false;
                if (has_published_slot_ && paint_us_per_tile_ewma_ > 0.0 && est_exec_us > 2800.0) {
                    slice_chunk = std::clamp(
                        static_cast<UINT>(2400.0 / paint_us_per_tile_ewma_),
                        64u,
                        effective_budget);
                    use_slicing = (slice_chunk < effective_budget);
                }

                check(paint_allocator_->Reset(), "Reset paint compute allocator");
                check(paint_cmd_list_->Reset(paint_allocator_.Get(), nullptr), "Reset paint compute cmdlist");

                bool need_wait_latest_present = false;
                if (pending_tile_pub_restore_staging_) {
                    D3D12_RESOURCE_BARRIER rb[2]{};
                    rb[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    rb[0].Transition.pResource = tile_pub_dir_target_.Get();
                    rb[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                    rb[0].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
                    rb[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    rb[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    rb[1].Transition.pResource = tile_pub_staging_target_.Get();
                    rb[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                    rb[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
                    rb[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    paint_cmd_list_->ResourceBarrier(2, rb);
                    paint_cmd_list_->CopyResource(tile_pub_staging_target_.Get(), tile_pub_dir_target_.Get());
                    rb[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
                    rb[0].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    rb[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
                    rb[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    paint_cmd_list_->ResourceBarrier(2, rb);
                    pending_tile_pub_restore_staging_ = false;
                    need_wait_latest_present = true;
                }

                ID3D12Resource* anc_res[5] = {
                    anchor_pool_color_.Get(),
                    anchor_pool_depth_.Get(),
                    anchor_pool_meta_.Get(),
                    anchor_page_table_.Get(),
                    anchor_pool_slot_gen_.Get(),
                };
                if (is_range) {
                    D3D12_RESOURCE_BARRIER vis_beg[3]{};
                    vis_beg[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    vis_beg[0].Transition.pResource = range_vis_raw_target_.Get();
                    vis_beg[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                    vis_beg[0].Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
                    vis_beg[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    vis_beg[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    vis_beg[1].Transition.pResource = cache_slots_[next_write].depth_target.Get();
                    vis_beg[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                    vis_beg[1].Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
                    vis_beg[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    vis_beg[2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    vis_beg[2].Transition.pResource = range_motion_target_.Get();
                    vis_beg[2].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                    vis_beg[2].Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
                    vis_beg[2].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    paint_cmd_list_->ResourceBarrier(3, vis_beg);

                    if (paint_timestamp_frequency_ > 0 && paint_timestamp_heap_) {
                        paint_cmd_list_->EndQuery(paint_timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0u);
                    }

                    record_range_vis_pass(paint_cmd_list_.Get(), next_write, *config.range_frame);

                    D3D12_RESOURCE_BARRIER beg_b[13]{};
                    beg_b[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    beg_b[0].Transition.pResource = range_vis_raw_target_.Get();
                    beg_b[0].Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
                    beg_b[0].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                    beg_b[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    beg_b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    beg_b[1].Transition.pResource = cache_slots_[next_write].depth_target.Get();
                    beg_b[1].Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
                    beg_b[1].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                    beg_b[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    beg_b[2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    beg_b[2].Transition.pResource = range_motion_target_.Get();
                    beg_b[2].Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
                    beg_b[2].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                    beg_b[2].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    ID3D12Resource* rw_uav[4] = {
                        cache_slots_[next_write].color_target.Get(),
                        cache_slots_[next_write].vis_target.Get(),
                        cache_slots_[next_write].tile_dir_target.Get(),
                        tile_pub_staging_target_.Get(),
                    };
                    for (int r = 0; r < 4; ++r) {
                        beg_b[3 + r].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        beg_b[3 + r].Transition.pResource = rw_uav[r];
                        beg_b[3 + r].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                        beg_b[3 + r].Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                        beg_b[3 + r].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    }
                    beg_b[7].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    beg_b[7].Transition.pResource = tile_indirect_args_uav_.Get();
                    beg_b[7].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                    beg_b[7].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
                    beg_b[7].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    for (int a = 0; a < 5; ++a) {
                        beg_b[8 + a].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        beg_b[8 + a].Transition.pResource = anc_res[a];
                        beg_b[8 + a].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                        beg_b[8 + a].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                        beg_b[8 + a].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    }
                    paint_cmd_list_->ResourceBarrier(13, beg_b);

                    paint_cmd_list_->CopyBufferRegion(tile_indirect_args_uav_.Get(), 0, tile_indirect_args_init_upload_.Get(), 0, indirect_bytes);
                    D3D12_RESOURCE_BARRIER ind_to_uav{};
                    ind_to_uav.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    ind_to_uav.Transition.pResource = tile_indirect_args_uav_.Get();
                    ind_to_uav.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
                    ind_to_uav.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    ind_to_uav.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    paint_cmd_list_->ResourceBarrier(1, &ind_to_uav);

                    ID3D12DescriptorHeap* p_heaps[] = {range_compute_heap_.Get()};
                    paint_cmd_list_->SetDescriptorHeaps(1, p_heaps);
                    paint_cmd_list_->SetComputeRootSignature(range_compute_root_signature_.Get());
                    paint_cmd_list_->SetComputeRootConstantBufferView(0, paint_constant_buffer_->GetGPUVirtualAddress());
                    const UINT table_index = (use_dust2 ? cache_slot_count * cache_slot_count : 0u)
                        + next_write * cache_slot_count + next_read;
                    D3D12_GPU_DESCRIPTOR_HANDLE p_handle = range_compute_heap_->GetGPUDescriptorHandleForHeapStart();
                    p_handle.ptr += static_cast<UINT64>(table_index * range_compute_descriptors_per_slot) * srv_descriptor_stride_;
                    paint_cmd_list_->SetComputeRootDescriptorTable(1, p_handle);

                    paint_cmd_list_->SetPipelineState(range_feeder_pipeline_.Get());
                    paint_cmd_list_->Dispatch(tiles_x, tiles_y, 1u);

                    D3D12_RESOURCE_BARRIER p_uav_b{};
                    p_uav_b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                    p_uav_b.UAV.pResource = nullptr;
                    paint_cmd_list_->ResourceBarrier(1, &p_uav_b);

                    if (paint_timestamp_frequency_ > 0 && paint_timestamp_heap_) {
                        paint_cmd_list_->EndQuery(paint_timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1u);
                    }

                    paint_cmd_list_->SetPipelineState(range_admit_pipeline_.Get());
                    paint_cmd_list_->Dispatch((morton_limit + 255u) / 256u, 1u, 1u);
                    paint_cmd_list_->ResourceBarrier(1, &p_uav_b);

                    if (paint_timestamp_frequency_ > 0 && paint_timestamp_heap_) {
                        paint_cmd_list_->EndQuery(paint_timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2u);
                    }

                    D3D12_RESOURCE_BARRIER anc_to_uav[5]{};
                    for (int a = 0; a < 5; ++a) {
                        anc_to_uav[a].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        anc_to_uav[a].Transition.pResource = anc_res[a];
                        anc_to_uav[a].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                        anc_to_uav[a].Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                        anc_to_uav[a].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    }
                    paint_cmd_list_->ResourceBarrier(5, anc_to_uav);

                    bool used_indirect_buf = false;
                    if (use_slicing) {
                        const std::uint32_t slice_consts[4] = {0u, 1u, slice_chunk, (use_persistent ? 1u : 0u) | 2u};
                        paint_cmd_list_->SetComputeRoot32BitConstants(2, 4, slice_consts, 0);
                        paint_cmd_list_->SetPipelineState(range_execute_pipeline_.Get());
                        paint_cmd_list_->Dispatch(use_persistent ? persistent_worker_groups : slice_chunk, 1u, 1u);
                        paint_cmd_list_->ResourceBarrier(1, &p_uav_b);
                    } else if (use_persistent) {
                        const std::uint32_t pers_consts[4] = {0u, 0u, 0xFFFFFFFFu, 1u};
                        paint_cmd_list_->SetComputeRoot32BitConstants(2, 4, pers_consts, 0);
                        paint_cmd_list_->SetPipelineState(range_execute_pipeline_.Get());
                        paint_cmd_list_->Dispatch(persistent_worker_groups, 1u, 1u);
                        paint_cmd_list_->ResourceBarrier(1, &p_uav_b);
                    } else {
                        used_indirect_buf = true;
                        D3D12_RESOURCE_BARRIER copy_ind[2]{};
                        copy_ind[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        copy_ind[0].Transition.pResource = tile_indirect_args_uav_.Get();
                        copy_ind[0].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                        copy_ind[0].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
                        copy_ind[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                        copy_ind[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        copy_ind[1].Transition.pResource = tile_dispatch_args_buffer_.Get();
                        copy_ind[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                        copy_ind[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
                        copy_ind[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                        paint_cmd_list_->ResourceBarrier(2, copy_ind);
                        paint_cmd_list_->CopyBufferRegion(tile_dispatch_args_buffer_.Get(), 0, tile_indirect_args_uav_.Get(), 0, sizeof(D3D12_DISPATCH_ARGUMENTS));
                        copy_ind[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
                        copy_ind[0].Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                        copy_ind[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
                        copy_ind[1].Transition.StateAfter = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
                        paint_cmd_list_->ResourceBarrier(2, copy_ind);

                        const std::uint32_t zero_consts[4] = {0u, 0u, 0xFFFFFFFFu, 0u};
                        paint_cmd_list_->SetComputeRoot32BitConstants(2, 4, zero_consts, 0);
                        paint_cmd_list_->SetPipelineState(range_execute_pipeline_.Get());
                        paint_cmd_list_->ExecuteIndirect(dispatch_command_signature_.Get(), 1u, tile_dispatch_args_buffer_.Get(), 0, nullptr, 0);
                        paint_cmd_list_->ResourceBarrier(1, &p_uav_b);
                    }

                    D3D12_RESOURCE_STATES color_end_before = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    D3D12_RESOURCE_STATES depth_end_before = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                    if (!use_slicing && inflight_transparent_count_ > 0u) {
                        D3D12_RESOURCE_BARRIER g_b[2]{};
                        g_b[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        g_b[0].Transition.pResource = cache_slots_[next_write].color_target.Get();
                        g_b[0].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                        g_b[0].Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
                        g_b[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                        g_b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        g_b[1].Transition.pResource = cache_slots_[next_write].depth_target.Get();
                        g_b[1].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                        g_b[1].Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
                        g_b[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                        paint_cmd_list_->ResourceBarrier(2, g_b);
                        record_range_glass_pass(paint_cmd_list_.Get(), next_write, inflight_transparent_draws_.data(), inflight_transparent_count_);
                        color_end_before = D3D12_RESOURCE_STATE_RENDER_TARGET;
                        depth_end_before = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
                    }

                    if (paint_timestamp_frequency_ > 0 && paint_timestamp_heap_) {
                        paint_cmd_list_->EndQuery(paint_timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 3u);
                        paint_cmd_list_->ResolveQueryData(
                            paint_timestamp_heap_.Get(),
                            D3D12_QUERY_TYPE_TIMESTAMP,
                            0u,
                            paint_timestamps_count,
                            paint_timestamp_readback_.Get(),
                            0u);
                    }

                    D3D12_RESOURCE_BARRIER stats_src{};
                    stats_src.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    stats_src.Transition.pResource = tile_indirect_args_uav_.Get();
                    stats_src.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    stats_src.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
                    stats_src.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    paint_cmd_list_->ResourceBarrier(1, &stats_src);
                    paint_cmd_list_->CopyBufferRegion(paint_stats_readback_.Get(), 0, tile_indirect_args_uav_.Get(), 0, indirect_bytes);

                    D3D12_RESOURCE_BARRIER end_b[14]{};
                    end_b[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[0].Transition.pResource = cache_slots_[next_write].color_target.Get();
                    end_b[0].Transition.StateBefore = color_end_before;
                    end_b[0].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    end_b[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[1].Transition.pResource = cache_slots_[next_write].vis_target.Get();
                    end_b[1].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    end_b[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    end_b[2].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[2].Transition.pResource = cache_slots_[next_write].tile_dir_target.Get();
                    end_b[2].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    end_b[2].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[2].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    end_b[3].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[3].Transition.pResource = tile_pub_staging_target_.Get();
                    end_b[3].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    end_b[3].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[3].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    end_b[4].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[4].Transition.pResource = tile_indirect_args_uav_.Get();
                    end_b[4].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
                    end_b[4].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[4].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    for (int a = 0; a < 5; ++a) {
                        end_b[5 + a].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        end_b[5 + a].Transition.pResource = anc_res[a];
                        end_b[5 + a].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                        end_b[5 + a].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                        end_b[5 + a].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    }
                    end_b[10].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[10].Transition.pResource = range_vis_raw_target_.Get();
                    end_b[10].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                    end_b[10].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[10].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    end_b[11].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[11].Transition.pResource = cache_slots_[next_write].depth_target.Get();
                    end_b[11].Transition.StateBefore = depth_end_before;
                    end_b[11].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[11].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    end_b[12].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[12].Transition.pResource = range_motion_target_.Get();
                    end_b[12].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                    end_b[12].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[12].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    UINT end_count = 13u;
                    if (used_indirect_buf) {
                        end_b[13].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        end_b[13].Transition.pResource = tile_dispatch_args_buffer_.Get();
                        end_b[13].Transition.StateBefore = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
                        end_b[13].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                        end_b[13].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                        end_count = 14u;
                    }
                    paint_cmd_list_->ResourceBarrier(end_count, end_b);
                } else {
                ID3D12Resource* write_res[7] = {
                    cache_slots_[next_write].color_target.Get(),
                    cache_slots_[next_write].depth_target.Get(),
                    cache_slots_[next_write].vis_target.Get(),
                    cache_slots_[next_write].tile_dir_target.Get(),
                    cache_slots_[next_write].static_base_target.Get(),
                    cache_slots_[next_write].static_nrm_target.Get(),
                    tile_pub_staging_target_.Get(),
                };
                D3D12_RESOURCE_BARRIER beg_b[13]{};
                for (int r = 0; r < 7; ++r) {
                    beg_b[r].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    beg_b[r].Transition.pResource = write_res[r];
                    beg_b[r].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                    beg_b[r].Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    beg_b[r].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                }
                beg_b[7].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                beg_b[7].Transition.pResource = tile_indirect_args_uav_.Get();
                beg_b[7].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                beg_b[7].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
                beg_b[7].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                for (int a = 0; a < 5; ++a) {
                    beg_b[8 + a].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    beg_b[8 + a].Transition.pResource = anc_res[a];
                    beg_b[8 + a].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                    beg_b[8 + a].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                    beg_b[8 + a].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                }
                paint_cmd_list_->ResourceBarrier(13, beg_b);

                paint_cmd_list_->CopyBufferRegion(tile_indirect_args_uav_.Get(), 0, tile_indirect_args_init_upload_.Get(), 0, indirect_bytes);
                D3D12_RESOURCE_BARRIER ind_to_uav{};
                ind_to_uav.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                ind_to_uav.Transition.pResource = tile_indirect_args_uav_.Get();
                ind_to_uav.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
                ind_to_uav.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                ind_to_uav.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                paint_cmd_list_->ResourceBarrier(1, &ind_to_uav);

                if (paint_timestamp_frequency_ > 0 && paint_timestamp_heap_) {
                    paint_cmd_list_->EndQuery(paint_timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0u);
                }

                ID3D12DescriptorHeap* p_heaps[] = {compute_heap_.Get()};
                paint_cmd_list_->SetDescriptorHeaps(1, p_heaps);
                paint_cmd_list_->SetComputeRootSignature(tile_root_signature_.Get());
                paint_cmd_list_->SetComputeRootConstantBufferView(0, paint_constant_buffer_->GetGPUVirtualAddress());
                const UINT table_index = next_write * cache_slot_count + next_read;
                D3D12_GPU_DESCRIPTOR_HANDLE p_handle = compute_heap_->GetGPUDescriptorHandleForHeapStart();
                p_handle.ptr += static_cast<UINT64>(table_index * compute_descriptors_per_slot) * srv_descriptor_stride_;
                paint_cmd_list_->SetComputeRootDescriptorTable(1, p_handle);

                paint_cmd_list_->SetPipelineState(feeder_score_pipeline_.Get());
                paint_cmd_list_->Dispatch(tiles_x, tiles_y, 1u);

                D3D12_RESOURCE_BARRIER p_uav_b{};
                p_uav_b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                p_uav_b.UAV.pResource = nullptr;
                paint_cmd_list_->ResourceBarrier(1, &p_uav_b);

                if (paint_timestamp_frequency_ > 0 && paint_timestamp_heap_) {
                    paint_cmd_list_->EndQuery(paint_timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1u);
                }

                paint_cmd_list_->SetPipelineState(queue_admit_pipeline_.Get());
                paint_cmd_list_->Dispatch((morton_limit + 255u) / 256u, 1u, 1u);
                paint_cmd_list_->ResourceBarrier(1, &p_uav_b);

                if (paint_timestamp_frequency_ > 0 && paint_timestamp_heap_) {
                    paint_cmd_list_->EndQuery(paint_timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2u);
                }

                D3D12_RESOURCE_BARRIER anc_to_uav[5]{};
                for (int a = 0; a < 5; ++a) {
                    anc_to_uav[a].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    anc_to_uav[a].Transition.pResource = anc_res[a];
                    anc_to_uav[a].Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                    anc_to_uav[a].Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    anc_to_uav[a].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                }
                paint_cmd_list_->ResourceBarrier(5, anc_to_uav);

                bool used_indirect_buf = false;
                if (use_slicing) {
                    const std::uint32_t slice_consts[4] = {0u, 1u, slice_chunk, (use_persistent ? 1u : 0u) | 2u};
                    paint_cmd_list_->SetComputeRoot32BitConstants(2, 4, slice_consts, 0);
                    paint_cmd_list_->SetPipelineState(tile_execute_pipeline_.Get());
                    paint_cmd_list_->Dispatch(use_persistent ? persistent_worker_groups : slice_chunk, 1u, 1u);
                    paint_cmd_list_->ResourceBarrier(1, &p_uav_b);
                } else if (use_persistent) {
                    const std::uint32_t pers_consts[4] = {0u, 0u, 0xFFFFFFFFu, 1u};
                    paint_cmd_list_->SetComputeRoot32BitConstants(2, 4, pers_consts, 0);
                    paint_cmd_list_->SetPipelineState(tile_execute_pipeline_.Get());
                    paint_cmd_list_->Dispatch(persistent_worker_groups, 1u, 1u);
                    paint_cmd_list_->ResourceBarrier(1, &p_uav_b);
                } else {
                    used_indirect_buf = true;
                    D3D12_RESOURCE_BARRIER copy_ind[2]{};
                    copy_ind[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    copy_ind[0].Transition.pResource = tile_indirect_args_uav_.Get();
                    copy_ind[0].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    copy_ind[0].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
                    copy_ind[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    copy_ind[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    copy_ind[1].Transition.pResource = tile_dispatch_args_buffer_.Get();
                    copy_ind[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
                    copy_ind[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
                    copy_ind[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    paint_cmd_list_->ResourceBarrier(2, copy_ind);
                    paint_cmd_list_->CopyBufferRegion(tile_dispatch_args_buffer_.Get(), 0, tile_indirect_args_uav_.Get(), 0, sizeof(D3D12_DISPATCH_ARGUMENTS));
                    copy_ind[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
                    copy_ind[0].Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    copy_ind[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
                    copy_ind[1].Transition.StateAfter = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
                    paint_cmd_list_->ResourceBarrier(2, copy_ind);

                    const std::uint32_t zero_consts[4] = {0u, 0u, 0xFFFFFFFFu, 0u};
                    paint_cmd_list_->SetComputeRoot32BitConstants(2, 4, zero_consts, 0);
                    paint_cmd_list_->SetPipelineState(tile_execute_pipeline_.Get());
                    paint_cmd_list_->ExecuteIndirect(dispatch_command_signature_.Get(), 1u, tile_dispatch_args_buffer_.Get(), 0, nullptr, 0);
                    paint_cmd_list_->ResourceBarrier(1, &p_uav_b);
                }

                if (paint_timestamp_frequency_ > 0 && paint_timestamp_heap_) {
                    paint_cmd_list_->EndQuery(paint_timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 3u);
                    paint_cmd_list_->ResolveQueryData(
                        paint_timestamp_heap_.Get(),
                        D3D12_QUERY_TYPE_TIMESTAMP,
                        0u,
                        paint_timestamps_count,
                        paint_timestamp_readback_.Get(),
                        0u);
                }

                D3D12_RESOURCE_BARRIER stats_src{};
                stats_src.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                stats_src.Transition.pResource = tile_indirect_args_uav_.Get();
                stats_src.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                stats_src.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
                stats_src.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                paint_cmd_list_->ResourceBarrier(1, &stats_src);
                paint_cmd_list_->CopyBufferRegion(paint_stats_readback_.Get(), 0, tile_indirect_args_uav_.Get(), 0, indirect_bytes);

                D3D12_RESOURCE_BARRIER end_b[14]{};
                for (int r = 0; r < 7; ++r) {
                    end_b[r].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[r].Transition.pResource = write_res[r];
                    end_b[r].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    end_b[r].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[r].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                }
                end_b[7].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                end_b[7].Transition.pResource = tile_indirect_args_uav_.Get();
                end_b[7].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
                end_b[7].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                end_b[7].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                for (int a = 0; a < 5; ++a) {
                    end_b[8 + a].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[8 + a].Transition.pResource = anc_res[a];
                    end_b[8 + a].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                    end_b[8 + a].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[8 + a].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                }
                UINT end_count = 13u;
                if (used_indirect_buf) {
                    end_b[13].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    end_b[13].Transition.pResource = tile_dispatch_args_buffer_.Get();
                    end_b[13].Transition.StateBefore = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
                    end_b[13].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
                    end_b[13].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    end_count = 14u;
                }
                paint_cmd_list_->ResourceBarrier(end_count, end_b);
                }

                check(paint_cmd_list_->Close(), "Close paint compute cmdlist");
                std::uint64_t wait_present_val = slot_present_fence_values_[next_write];
                if (need_wait_latest_present && next_fence_value_ > 1u) {
                    wait_present_val = std::max(wait_present_val, next_fence_value_ - 1u);
                }
                if (wait_present_val > 0 && fence_->GetCompletedValue() < wait_present_val) {
                    check(paint_queue_->Wait(fence_.Get(), wait_present_val), "Wait direct present fence on paint queue");
                }
                ID3D12CommandList* p_lists[] = {paint_cmd_list_.Get()};
                paint_queue_->ExecuteCommandLists(1, p_lists);
                inflight_paint_fence_value_ = next_paint_fence_value_++;
                check(paint_queue_->Signal(paint_fence_.Get(), inflight_paint_fence_value_), "Signal paint fence");
                paint_in_flight_ = true;
                paint_write_slot_ = next_write;
                paint_read_slot_ = next_read;
                inflight_paint_camera_ = cam;
                paint_slice_active_ = use_slicing;
                paint_slice_first_chunk_ = use_slicing;
                paint_next_tile_ = use_slicing ? slice_chunk : 0u;
                paint_total_tiles_ = effective_budget;
                paint_chunk_tiles_ = slice_chunk;

                if (!has_published_slot_) {
                    wait_for_paint_fence(inflight_paint_fence_value_);
                    paint_in_flight_ = false;
                    paint_slice_active_ = false;
                    paint_slice_first_chunk_ = false;
                    published_slot_ = paint_write_slot_;
                    published_camera_ = inflight_paint_camera_;
                    has_published_slot_ = true;
                    has_valid_cache_ = true;
                    pending_tile_pub_commit_ = use_per_tile_pub;
                    result.paint_completed = true;
                    harvest_paint_metrics(-1, -1, -1);
                }
            }
        } else {
            result.async_reused_present = true;
        }
        present_slot = published_slot_;
    }

    const CameraBasis& pub_cam = (async_mode && has_published_slot_) ? published_camera_ : cam;
    const float pub_tan_x = pub_cam.tan_half_fov_y * aspect;
    const float cam_diff = std::abs(cam.position.x - pub_cam.position.x)
        + std::abs(cam.position.y - pub_cam.position.y)
        + std::abs(cam.position.z - pub_cam.position.z)
        + std::abs(cam.forward.x - pub_cam.forward.x)
        + std::abs(cam.forward.y - pub_cam.forward.y)
        + std::abs(cam.forward.z - pub_cam.forward.z);
    const bool late_warp_active = async_mode && has_published_slot_ && (cam_diff > 1e-5f);

    PresentConstantsData present_cb{};
    present_cb.viewport_and_flags[0] = static_cast<float>(viewport_width_);
    present_cb.viewport_and_flags[1] = static_cast<float>(viewport_height_);
    present_cb.viewport_and_flags[2] = static_cast<float>(
        config.tile_grid_enabled ? static_cast<std::int32_t>(config.diagnostic_view) : static_cast<std::int32_t>(DiagnosticView::final_color));
    present_cb.viewport_and_flags[3] = config.overlay_enabled ? 1.0f : 0.0f;
    present_cb.motion_arrow_params[0] = config.snapshot.motion_4d.blur_dir_x;
    present_cb.motion_arrow_params[1] = config.snapshot.motion_4d.blur_dir_y;
    present_cb.motion_arrow_params[2] = config.snapshot.motion_4d.blur_speed;
    present_cb.motion_arrow_params[3] = config.snapshot.motion_4d.blur_foe_weight;
    present_cb.tile_grid_params[0] = tile_dims.width;
    present_cb.tile_grid_params[1] = tile_dims.height;
    present_cb.tile_grid_params[2] = tiles_x;
    present_cb.tile_grid_params[3] = tiles_y;
    present_cb.visual_flags[0] = config.coarse_blur_enabled ? 1.0f : 0.0f;
    present_cb.visual_flags[1] = config.tile_grid_enabled ? 1.0f : 0.0f;
    const bool per_tile_pub_present = async_mode && config.per_tile_pub_enabled && (tile_pub_dir_initialized_ || pending_tile_pub_commit_);
    present_cb.visual_flags[2] = per_tile_pub_present ? 1.0f : 0.0f;
    present_cb.visual_flags[3] = static_cast<float>(present_slot);
    present_cb.cur_cam_pos_tany[0] = cam.position.x;
    present_cb.cur_cam_pos_tany[1] = cam.position.y;
    present_cb.cur_cam_pos_tany[2] = cam.position.z;
    present_cb.cur_cam_pos_tany[3] = cam.tan_half_fov_y;
    present_cb.cur_cam_right_tanx[0] = cam.right.x;
    present_cb.cur_cam_right_tanx[1] = cam.right.y;
    present_cb.cur_cam_right_tanx[2] = cam.right.z;
    present_cb.cur_cam_right_tanx[3] = tan_x;
    present_cb.cur_cam_up_warp[0] = cam.up.x;
    present_cb.cur_cam_up_warp[1] = cam.up.y;
    present_cb.cur_cam_up_warp[2] = cam.up.z;
    present_cb.cur_cam_up_warp[3] = late_warp_active ? 1.0f : 0.0f;
    present_cb.cur_cam_fwd_unused[0] = cam.forward.x;
    present_cb.cur_cam_fwd_unused[1] = cam.forward.y;
    present_cb.cur_cam_fwd_unused[2] = cam.forward.z;
    present_cb.pub_cam_pos_rcptany[0] = pub_cam.position.x;
    present_cb.pub_cam_pos_rcptany[1] = pub_cam.position.y;
    present_cb.pub_cam_pos_rcptany[2] = pub_cam.position.z;
    present_cb.pub_cam_pos_rcptany[3] = 1.0f / std::max(pub_cam.tan_half_fov_y, 1e-4f);
    present_cb.pub_cam_right_rcptanx[0] = pub_cam.right.x;
    present_cb.pub_cam_right_rcptanx[1] = pub_cam.right.y;
    present_cb.pub_cam_right_rcptanx[2] = pub_cam.right.z;
    present_cb.pub_cam_right_rcptanx[3] = 1.0f / std::max(pub_tan_x, 1e-4f);
    present_cb.pub_cam_up_unused[0] = pub_cam.up.x;
    present_cb.pub_cam_up_unused[1] = pub_cam.up.y;
    present_cb.pub_cam_up_unused[2] = pub_cam.up.z;
    present_cb.pub_cam_fwd_unused[0] = pub_cam.forward.x;
    present_cb.pub_cam_fwd_unused[1] = pub_cam.forward.y;
    present_cb.pub_cam_fwd_unused[2] = pub_cam.forward.z;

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

    check(command_allocators_[buffer_index]->Reset(), "Reset command allocator");
    check(command_list_->Reset(command_allocators_[buffer_index].Get(), nullptr), "Reset command list");

    const UINT ts_base = buffer_index * timestamps_per_frame;
    if (!async_mode && freeze_cache) {
        present_slot = last_presented_slot_;
        transition_resource(command_list_.Get(), cache_slots_[present_slot].color_target.Get(), cache_slots_[present_slot].color_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        transition_resource(command_list_.Get(), cache_slots_[present_slot].tile_dir_target.Get(), cache_slots_[present_slot].tile_dir_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        transition_resource(command_list_.Get(), cache_slots_[present_slot].depth_target.Get(), cache_slots_[present_slot].depth_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    } else if (!async_mode) {
        const UINT write_slot = active_write_slot_;
        const UINT read_slot = (active_write_slot_ + cache_slot_count - 1u) % cache_slot_count;
        present_slot = write_slot;
        result.paint_completed = true;

        if (is_range) {
            upload_range_slot_data(write_slot);

            transition_resource(command_list_.Get(), range_vis_raw_target_.Get(), range_vis_raw_state_, D3D12_RESOURCE_STATE_RENDER_TARGET);
            transition_resource(command_list_.Get(), cache_slots_[write_slot].depth_target.Get(), cache_slots_[write_slot].depth_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
            transition_resource(command_list_.Get(), range_motion_target_.Get(), range_motion_state_, D3D12_RESOURCE_STATE_RENDER_TARGET);

            if (timestamp_frequency_ > 0 && timestamp_heap_) {
                command_list_->EndQuery(timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, ts_base + 0u);
            }

            record_range_vis_pass(command_list_.Get(), write_slot, *config.range_frame);

            transition_resource(command_list_.Get(), range_vis_raw_target_.Get(), range_vis_raw_state_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            transition_resource(command_list_.Get(), cache_slots_[write_slot].depth_target.Get(), cache_slots_[write_slot].depth_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            transition_resource(command_list_.Get(), range_motion_target_.Get(), range_motion_state_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

            transition_resource(command_list_.Get(), cache_slots_[read_slot].color_target.Get(), cache_slots_[read_slot].color_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            transition_resource(command_list_.Get(), cache_slots_[read_slot].depth_target.Get(), cache_slots_[read_slot].depth_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            transition_resource(command_list_.Get(), cache_slots_[read_slot].vis_target.Get(), cache_slots_[read_slot].vis_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            transition_resource(command_list_.Get(), cache_slots_[read_slot].tile_dir_target.Get(), cache_slots_[read_slot].tile_dir_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            transition_resource(command_list_.Get(), anchor_pool_color_.Get(), anchor_color_state_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            transition_resource(command_list_.Get(), anchor_pool_depth_.Get(), anchor_depth_state_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            transition_resource(command_list_.Get(), anchor_pool_meta_.Get(), anchor_meta_state_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            transition_resource(command_list_.Get(), anchor_page_table_.Get(), anchor_page_state_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            transition_resource(command_list_.Get(), anchor_pool_slot_gen_.Get(), anchor_slot_gen_state_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

            transition_resource(command_list_.Get(), cache_slots_[write_slot].color_target.Get(), cache_slots_[write_slot].color_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            transition_resource(command_list_.Get(), cache_slots_[write_slot].vis_target.Get(), cache_slots_[write_slot].vis_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            transition_resource(command_list_.Get(), cache_slots_[write_slot].tile_dir_target.Get(), cache_slots_[write_slot].tile_dir_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

            transition_resource(command_list_.Get(), tile_indirect_args_uav_.Get(), indirect_args_state_, D3D12_RESOURCE_STATE_COPY_DEST);
            command_list_->CopyBufferRegion(tile_indirect_args_uav_.Get(), 0, tile_indirect_args_init_upload_.Get(), 0, indirect_bytes);
            transition_resource(command_list_.Get(), tile_indirect_args_uav_.Get(), indirect_args_state_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

            ID3D12DescriptorHeap* compute_heaps[] = {range_compute_heap_.Get()};
            command_list_->SetDescriptorHeaps(1, compute_heaps);
            command_list_->SetComputeRootSignature(range_compute_root_signature_.Get());
            command_list_->SetComputeRootConstantBufferView(
                0,
                tile_constant_buffer_->GetGPUVirtualAddress() + static_cast<std::uint64_t>(buffer_index) * tile_constant_stride);
            const UINT table_index = (use_dust2 ? cache_slot_count * cache_slot_count : 0u)
                + write_slot * cache_slot_count + read_slot;
            D3D12_GPU_DESCRIPTOR_HANDLE compute_gpu_handle = range_compute_heap_->GetGPUDescriptorHandleForHeapStart();
            compute_gpu_handle.ptr += static_cast<UINT64>(table_index * range_compute_descriptors_per_slot) * srv_descriptor_stride_;
            command_list_->SetComputeRootDescriptorTable(1, compute_gpu_handle);

            command_list_->SetPipelineState(range_feeder_pipeline_.Get());
            command_list_->Dispatch(tiles_x, tiles_y, 1u);

            D3D12_RESOURCE_BARRIER uav_barrier{};
            uav_barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            uav_barrier.UAV.pResource = nullptr;
            command_list_->ResourceBarrier(1, &uav_barrier);

            if (timestamp_frequency_ > 0 && timestamp_heap_) {
                command_list_->EndQuery(timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, ts_base + 1u);
            }

            command_list_->SetPipelineState(range_admit_pipeline_.Get());
            command_list_->Dispatch((morton_limit + 255u) / 256u, 1u, 1u);
            command_list_->ResourceBarrier(1, &uav_barrier);

            if (timestamp_frequency_ > 0 && timestamp_heap_) {
                command_list_->EndQuery(timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, ts_base + 2u);
            }

            transition_resource(command_list_.Get(), anchor_pool_color_.Get(), anchor_color_state_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            transition_resource(command_list_.Get(), anchor_pool_depth_.Get(), anchor_depth_state_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            transition_resource(command_list_.Get(), anchor_pool_meta_.Get(), anchor_meta_state_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            transition_resource(command_list_.Get(), anchor_page_table_.Get(), anchor_page_state_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            transition_resource(command_list_.Get(), anchor_pool_slot_gen_.Get(), anchor_slot_gen_state_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

            if (config.persistent_sched_enabled) {
                const std::uint32_t pers_slice[4] = {0u, 0u, 0xFFFFFFFFu, 1u};
                command_list_->SetComputeRoot32BitConstants(2, 4, pers_slice, 0);
                command_list_->SetPipelineState(range_execute_pipeline_.Get());
                command_list_->Dispatch(persistent_worker_groups, 1u, 1u);
            } else {
                transition_resource(command_list_.Get(), tile_indirect_args_uav_.Get(), indirect_args_state_, D3D12_RESOURCE_STATE_COPY_SOURCE);
                transition_resource(command_list_.Get(), tile_dispatch_args_buffer_.Get(), dispatch_args_state_, D3D12_RESOURCE_STATE_COPY_DEST);
                command_list_->CopyBufferRegion(tile_dispatch_args_buffer_.Get(), 0, tile_indirect_args_uav_.Get(), 0, sizeof(D3D12_DISPATCH_ARGUMENTS));
                transition_resource(command_list_.Get(), tile_dispatch_args_buffer_.Get(), dispatch_args_state_, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                transition_resource(command_list_.Get(), tile_indirect_args_uav_.Get(), indirect_args_state_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                const std::uint32_t zero_slice[4] = {0u, 0u, 0xFFFFFFFFu, 0u};
                command_list_->SetComputeRoot32BitConstants(2, 4, zero_slice, 0);
                command_list_->SetPipelineState(range_execute_pipeline_.Get());
                command_list_->ExecuteIndirect(dispatch_command_signature_.Get(), 1u, tile_dispatch_args_buffer_.Get(), 0, nullptr, 0);
            }
            command_list_->ResourceBarrier(1, &uav_barrier);

            std::array<RangeDrawCall, 16> glass_draws{};
            UINT glass_count = 0u;
            if (!use_dust2) {
                for (std::uint32_t d = 0u; d < config.range_frame->draw_count; ++d) {
                    if (config.range_frame->draws[d].mesh == RangeMeshKind::transparent_glass && glass_count < glass_draws.size()) {
                        glass_draws[glass_count++] = config.range_frame->draws[d];
                    }
                }
            }
            if (glass_count > 0u) {
                transition_resource(command_list_.Get(), cache_slots_[write_slot].color_target.Get(), cache_slots_[write_slot].color_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
                transition_resource(command_list_.Get(), cache_slots_[write_slot].depth_target.Get(), cache_slots_[write_slot].depth_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                record_range_glass_pass(command_list_.Get(), write_slot, glass_draws.data(), glass_count);
            }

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

            transition_resource(command_list_.Get(), tile_indirect_args_uav_.Get(), indirect_args_state_, D3D12_RESOURCE_STATE_COMMON);
            transition_resource(command_list_.Get(), tile_dispatch_args_buffer_.Get(), dispatch_args_state_, D3D12_RESOURCE_STATE_COMMON);
            transition_resource(command_list_.Get(), range_vis_raw_target_.Get(), range_vis_raw_state_, D3D12_RESOURCE_STATE_COMMON);
            transition_resource(command_list_.Get(), range_motion_target_.Get(), range_motion_state_, D3D12_RESOURCE_STATE_COMMON);
            transition_resource(command_list_.Get(), anchor_pool_color_.Get(), anchor_color_state_, D3D12_RESOURCE_STATE_COMMON);
            transition_resource(command_list_.Get(), anchor_pool_depth_.Get(), anchor_depth_state_, D3D12_RESOURCE_STATE_COMMON);
            transition_resource(command_list_.Get(), anchor_pool_meta_.Get(), anchor_meta_state_, D3D12_RESOURCE_STATE_COMMON);
            transition_resource(command_list_.Get(), anchor_page_table_.Get(), anchor_page_state_, D3D12_RESOURCE_STATE_COMMON);
            transition_resource(command_list_.Get(), anchor_pool_slot_gen_.Get(), anchor_slot_gen_state_, D3D12_RESOURCE_STATE_COMMON);
            transition_resource(command_list_.Get(), cache_slots_[read_slot].color_target.Get(), cache_slots_[read_slot].color_state, D3D12_RESOURCE_STATE_COMMON);
            transition_resource(command_list_.Get(), cache_slots_[read_slot].depth_target.Get(), cache_slots_[read_slot].depth_state, D3D12_RESOURCE_STATE_COMMON);
            transition_resource(command_list_.Get(), cache_slots_[read_slot].vis_target.Get(), cache_slots_[read_slot].vis_state, D3D12_RESOURCE_STATE_COMMON);
            transition_resource(command_list_.Get(), cache_slots_[read_slot].tile_dir_target.Get(), cache_slots_[read_slot].tile_dir_state, D3D12_RESOURCE_STATE_COMMON);
            transition_resource(command_list_.Get(), cache_slots_[write_slot].vis_target.Get(), cache_slots_[write_slot].vis_state, D3D12_RESOURCE_STATE_COMMON);
            transition_resource(command_list_.Get(), cache_slots_[write_slot].color_target.Get(), cache_slots_[write_slot].color_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            transition_resource(command_list_.Get(), cache_slots_[write_slot].tile_dir_target.Get(), cache_slots_[write_slot].tile_dir_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            transition_resource(command_list_.Get(), cache_slots_[write_slot].depth_target.Get(), cache_slots_[write_slot].depth_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        } else {
        transition_resource(command_list_.Get(), cache_slots_[read_slot].color_target.Get(), cache_slots_[read_slot].color_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transition_resource(command_list_.Get(), cache_slots_[read_slot].depth_target.Get(), cache_slots_[read_slot].depth_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transition_resource(command_list_.Get(), cache_slots_[read_slot].vis_target.Get(), cache_slots_[read_slot].vis_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transition_resource(command_list_.Get(), cache_slots_[read_slot].tile_dir_target.Get(), cache_slots_[read_slot].tile_dir_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transition_resource(command_list_.Get(), cache_slots_[read_slot].static_base_target.Get(), cache_slots_[read_slot].static_base_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transition_resource(command_list_.Get(), cache_slots_[read_slot].static_nrm_target.Get(), cache_slots_[read_slot].static_nrm_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transition_resource(command_list_.Get(), anchor_pool_color_.Get(), anchor_color_state_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transition_resource(command_list_.Get(), anchor_pool_depth_.Get(), anchor_depth_state_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transition_resource(command_list_.Get(), anchor_pool_meta_.Get(), anchor_meta_state_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transition_resource(command_list_.Get(), anchor_page_table_.Get(), anchor_page_state_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        transition_resource(command_list_.Get(), anchor_pool_slot_gen_.Get(), anchor_slot_gen_state_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

        transition_resource(command_list_.Get(), cache_slots_[write_slot].color_target.Get(), cache_slots_[write_slot].color_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        transition_resource(command_list_.Get(), cache_slots_[write_slot].depth_target.Get(), cache_slots_[write_slot].depth_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        transition_resource(command_list_.Get(), cache_slots_[write_slot].vis_target.Get(), cache_slots_[write_slot].vis_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        transition_resource(command_list_.Get(), cache_slots_[write_slot].tile_dir_target.Get(), cache_slots_[write_slot].tile_dir_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        transition_resource(command_list_.Get(), cache_slots_[write_slot].static_base_target.Get(), cache_slots_[write_slot].static_base_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        transition_resource(command_list_.Get(), cache_slots_[write_slot].static_nrm_target.Get(), cache_slots_[write_slot].static_nrm_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        transition_resource(command_list_.Get(), tile_indirect_args_uav_.Get(), indirect_args_state_, D3D12_RESOURCE_STATE_COPY_DEST);
        command_list_->CopyBufferRegion(tile_indirect_args_uav_.Get(), 0, tile_indirect_args_init_upload_.Get(), 0, indirect_bytes);
        transition_resource(command_list_.Get(), tile_indirect_args_uav_.Get(), indirect_args_state_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        if (timestamp_frequency_ > 0 && timestamp_heap_) {
            command_list_->EndQuery(timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, ts_base + 0u);
        }

        ID3D12DescriptorHeap* compute_heaps[] = {compute_heap_.Get()};
        command_list_->SetDescriptorHeaps(1, compute_heaps);
        command_list_->SetComputeRootSignature(tile_root_signature_.Get());
        command_list_->SetComputeRootConstantBufferView(
            0,
            tile_constant_buffer_->GetGPUVirtualAddress() + static_cast<std::uint64_t>(buffer_index) * tile_constant_stride);
        const UINT table_index = write_slot * cache_slot_count + read_slot;
        D3D12_GPU_DESCRIPTOR_HANDLE compute_gpu_handle = compute_heap_->GetGPUDescriptorHandleForHeapStart();
        compute_gpu_handle.ptr += static_cast<UINT64>(table_index * compute_descriptors_per_slot) * srv_descriptor_stride_;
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

        transition_resource(command_list_.Get(), anchor_pool_color_.Get(), anchor_color_state_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        transition_resource(command_list_.Get(), anchor_pool_depth_.Get(), anchor_depth_state_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        transition_resource(command_list_.Get(), anchor_pool_meta_.Get(), anchor_meta_state_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        transition_resource(command_list_.Get(), anchor_page_table_.Get(), anchor_page_state_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        transition_resource(command_list_.Get(), anchor_pool_slot_gen_.Get(), anchor_slot_gen_state_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        if (config.persistent_sched_enabled) {
            const std::uint32_t pers_slice[4] = {0u, 0u, 0xFFFFFFFFu, 1u};
            command_list_->SetComputeRoot32BitConstants(2, 4, pers_slice, 0);
            command_list_->SetPipelineState(tile_execute_pipeline_.Get());
            command_list_->Dispatch(persistent_worker_groups, 1u, 1u);
        } else {
            transition_resource(command_list_.Get(), tile_indirect_args_uav_.Get(), indirect_args_state_, D3D12_RESOURCE_STATE_COPY_SOURCE);
            transition_resource(command_list_.Get(), tile_dispatch_args_buffer_.Get(), dispatch_args_state_, D3D12_RESOURCE_STATE_COPY_DEST);
            command_list_->CopyBufferRegion(tile_dispatch_args_buffer_.Get(), 0, tile_indirect_args_uav_.Get(), 0, sizeof(D3D12_DISPATCH_ARGUMENTS));
            transition_resource(command_list_.Get(), tile_dispatch_args_buffer_.Get(), dispatch_args_state_, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
            transition_resource(command_list_.Get(), tile_indirect_args_uav_.Get(), indirect_args_state_, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            const std::uint32_t zero_slice[4] = {0u, 0u, 0xFFFFFFFFu, 0u};
            command_list_->SetComputeRoot32BitConstants(2, 4, zero_slice, 0);
            command_list_->SetPipelineState(tile_execute_pipeline_.Get());
            command_list_->ExecuteIndirect(dispatch_command_signature_.Get(), 1u, tile_dispatch_args_buffer_.Get(), 0, nullptr, 0);
        }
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

        transition_resource(command_list_.Get(), tile_indirect_args_uav_.Get(), indirect_args_state_, D3D12_RESOURCE_STATE_COMMON);
        transition_resource(command_list_.Get(), tile_dispatch_args_buffer_.Get(), dispatch_args_state_, D3D12_RESOURCE_STATE_COMMON);
        transition_resource(command_list_.Get(), anchor_pool_color_.Get(), anchor_color_state_, D3D12_RESOURCE_STATE_COMMON);
        transition_resource(command_list_.Get(), anchor_pool_depth_.Get(), anchor_depth_state_, D3D12_RESOURCE_STATE_COMMON);
        transition_resource(command_list_.Get(), anchor_pool_meta_.Get(), anchor_meta_state_, D3D12_RESOURCE_STATE_COMMON);
        transition_resource(command_list_.Get(), anchor_page_table_.Get(), anchor_page_state_, D3D12_RESOURCE_STATE_COMMON);
        transition_resource(command_list_.Get(), anchor_pool_slot_gen_.Get(), anchor_slot_gen_state_, D3D12_RESOURCE_STATE_COMMON);
        transition_resource(command_list_.Get(), cache_slots_[read_slot].color_target.Get(), cache_slots_[read_slot].color_state, D3D12_RESOURCE_STATE_COMMON);
        transition_resource(command_list_.Get(), cache_slots_[read_slot].depth_target.Get(), cache_slots_[read_slot].depth_state, D3D12_RESOURCE_STATE_COMMON);
        transition_resource(command_list_.Get(), cache_slots_[read_slot].vis_target.Get(), cache_slots_[read_slot].vis_state, D3D12_RESOURCE_STATE_COMMON);
        transition_resource(command_list_.Get(), cache_slots_[read_slot].tile_dir_target.Get(), cache_slots_[read_slot].tile_dir_state, D3D12_RESOURCE_STATE_COMMON);
        transition_resource(command_list_.Get(), cache_slots_[read_slot].static_base_target.Get(), cache_slots_[read_slot].static_base_state, D3D12_RESOURCE_STATE_COMMON);
        transition_resource(command_list_.Get(), cache_slots_[read_slot].static_nrm_target.Get(), cache_slots_[read_slot].static_nrm_state, D3D12_RESOURCE_STATE_COMMON);
        transition_resource(command_list_.Get(), cache_slots_[write_slot].vis_target.Get(), cache_slots_[write_slot].vis_state, D3D12_RESOURCE_STATE_COMMON);
        transition_resource(command_list_.Get(), cache_slots_[write_slot].static_base_target.Get(), cache_slots_[write_slot].static_base_state, D3D12_RESOURCE_STATE_COMMON);
        transition_resource(command_list_.Get(), cache_slots_[write_slot].static_nrm_target.Get(), cache_slots_[write_slot].static_nrm_state, D3D12_RESOURCE_STATE_COMMON);
        transition_resource(command_list_.Get(), cache_slots_[write_slot].color_target.Get(), cache_slots_[write_slot].color_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        transition_resource(command_list_.Get(), cache_slots_[write_slot].tile_dir_target.Get(), cache_slots_[write_slot].tile_dir_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        transition_resource(command_list_.Get(), cache_slots_[write_slot].depth_target.Get(), cache_slots_[write_slot].depth_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
    } else {
        if (pending_tile_pub_commit_) {
            transition_resource(command_list_.Get(), tile_pub_staging_target_.Get(), tile_pub_staging_state_, D3D12_RESOURCE_STATE_COPY_SOURCE);
            transition_resource(command_list_.Get(), tile_pub_dir_target_.Get(), tile_pub_dir_state_, D3D12_RESOURCE_STATE_COPY_DEST);
            command_list_->CopyResource(tile_pub_dir_target_.Get(), tile_pub_staging_target_.Get());
            transition_resource(command_list_.Get(), tile_pub_staging_target_.Get(), tile_pub_staging_state_, D3D12_RESOURCE_STATE_COMMON);
            transition_resource(command_list_.Get(), tile_pub_dir_target_.Get(), tile_pub_dir_state_, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            pending_tile_pub_commit_ = false;
            tile_pub_dir_initialized_ = true;
        } else if (per_tile_pub_present) {
            transition_resource(command_list_.Get(), tile_pub_dir_target_.Get(), tile_pub_dir_state_, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
        if (timestamp_frequency_ > 0 && timestamp_heap_) {
            command_list_->EndQuery(timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, ts_base + 3u);
        }
    }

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
    command_list_->SetGraphicsRootDescriptorTable(2, present_srv_heap_->GetGPUDescriptorHandleForHeapStart());
    command_list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    command_list_->DrawInstanced(3u, 1u, 0u, 0u);

    if (!async_mode) {
        transition_resource(command_list_.Get(), cache_slots_[present_slot].color_target.Get(), cache_slots_[present_slot].color_state, D3D12_RESOURCE_STATE_COMMON);
        transition_resource(command_list_.Get(), cache_slots_[present_slot].tile_dir_target.Get(), cache_slots_[present_slot].tile_dir_state, D3D12_RESOURCE_STATE_COMMON);
        transition_resource(command_list_.Get(), cache_slots_[present_slot].depth_target.Get(), cache_slots_[present_slot].depth_state, D3D12_RESOURCE_STATE_COMMON);
    } else if (tile_pub_dir_state_ != D3D12_RESOURCE_STATE_COMMON) {
        transition_resource(command_list_.Get(), tile_pub_dir_target_.Get(), tile_pub_dir_state_, D3D12_RESOURCE_STATE_COMMON);
    }

    if (!freeze_cache && timestamp_frequency_ > 0 && timestamp_heap_) {
        command_list_->EndQuery(timestamp_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, ts_base + 4u);
        const UINT resolve_start = async_mode ? (ts_base + 3u) : ts_base;
        const UINT resolve_count = async_mode ? 2u : timestamps_per_frame;
        command_list_->ResolveQueryData(
            timestamp_heap_.Get(),
            D3D12_QUERY_TYPE_TIMESTAMP,
            resolve_start,
            resolve_count,
            timestamp_readback_.Get(),
            static_cast<std::uint64_t>(resolve_start) * sizeof(std::uint64_t));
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
    buffer_has_data_[buffer_index] = !freeze_cache;
    slot_present_fence_values_[present_slot] = signal_value;

    if (config.capture_output_path) {
        wait_for_fence(signal_value);
        write_ppm_capture(config.capture_output_path);
    }

    last_presented_slot_ = present_slot;
    if (!async_mode && !freeze_cache) {
        active_write_slot_ = (active_write_slot_ + 1u) % cache_slot_count;
        has_valid_cache_ = true;
    }
    return result;
}

}
