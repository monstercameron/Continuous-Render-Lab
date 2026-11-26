#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>

using Microsoft::WRL::ComPtr;

namespace {

std::string narrow_ascii(const wchar_t* wide_text) {
    if (!wide_text) {
        return {};
    }
    std::string result;
    for (const wchar_t* cursor = wide_text; *cursor != L'\0'; ++cursor) {
        const wchar_t ch = *cursor;
        if (ch == L'"' || ch == L'\\') {
            result.push_back('\\');
        }
        result.push_back((ch >= 32 && ch < 127) ? static_cast<char>(ch) : '?');
    }
    return result;
}

int print_help() {
    std::cout
        << "{"
        << "\"schema_version\":1,"
        << "\"app\":\"continuous_render_cli\","
        << "\"version\":\"" << CONTINUOUS_RENDER_VERSION << "\","
        << "\"commands\":[\"help\",\"version\",\"capabilities\"]"
        << "}\n";
    return 0;
}

int print_version() {
    std::cout
        << "{"
        << "\"schema_version\":1,"
        << "\"app\":\"continuous_render_cli\","
        << "\"version\":\"" << CONTINUOUS_RENDER_VERSION << "\","
        << "\"streamline_compiled\":" << (CONTINUOUS_RENDER_HAS_STREAMLINE ? "true" : "false")
        << "}\n";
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
        factory5->CheckFeatureSupport(
            DXGI_FEATURE_PRESENT_ALLOW_TEARING,
            &allow_tearing,
            sizeof(allow_tearing));
    }

    ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(factory->EnumAdapterByGpuPreference(
            0,
            DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
            IID_PPV_ARGS(&adapter)))) {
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
    const bool vrs_queried = SUCCEEDED(device->CheckFeatureSupport(
        D3D12_FEATURE_D3D12_OPTIONS6,
        &options6,
        sizeof(options6)));

    const std::uint64_t vram_mib = static_cast<std::uint64_t>(desc.DedicatedVideoMemory) / (1024ULL * 1024ULL);

    std::cout
        << "{"
        << "\"ok\":true,"
        << "\"schema_version\":1,"
        << "\"version\":\"" << CONTINUOUS_RENDER_VERSION << "\","
        << "\"streamline_compiled\":" << (CONTINUOUS_RENDER_HAS_STREAMLINE ? "true" : "false") << ","
        << "\"adapter\":\"" << narrow_ascii(desc.Description) << "\","
        << "\"dedicated_vram_mib\":" << vram_mib << ","
        << "\"allow_tearing_supported\":" << (allow_tearing ? "true" : "false") << ","
        << "\"vrs_tier\":" << (vrs_queried ? static_cast<int>(options6.VariableShadingRateTier) : 0) << ","
        << "\"vrs_tile_size\":" << (vrs_queried ? options6.ShadingRateImageTileSize : 0u)
        << "}\n";
    return 0;
}

}

int main(int argc, char** argv) {
    const std::string_view command = (argc >= 2) ? std::string_view(argv[1]) : std::string_view("help");
    if (command == "help") {
        return print_help();
    }
    if (command == "version") {
        return print_version();
    }
    if (command == "capabilities") {
        return print_capabilities();
    }
    std::cout << "{\"ok\":false,\"error\":\"unknown command\"}\n";
    return 1;
}
