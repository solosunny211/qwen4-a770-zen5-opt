#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <cstdio>

// Synchronous snapshots of this process only. Do not assume these are peaks.
void probe_memory(const char* phase) {
    using Microsoft::WRL::ComPtr;
    PROCESS_MEMORY_COUNTERS_EX mem{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem), sizeof(mem))) return;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return;
    for (UINT i=0; ; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, &adapter) != S_OK) return;
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc)) || desc.VendorId != 0x8086 || desc.DeviceId != 0x56a0) continue;
        ComPtr<IDXGIAdapter3> dev;
        DXGI_QUERY_VIDEO_MEMORY_INFO a{}, b{};
        if (FAILED(adapter.As(&dev)) ||
            FAILED(dev->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&a)) ||
            FAILED(dev->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL,&b))) return;
        constexpr double mib = 1048576.0;
        std::printf("Process MiB %s: WorkingSet=%.3f PrivateBytes=%.3f DXGI_Local=%.3f DXGI_NonLocal=%.3f LocalBudget=%.3f\n",
            phase, mem.WorkingSetSize/mib, mem.PrivateUsage/mib, a.CurrentUsage/mib, b.CurrentUsage/mib, a.Budget/mib);
        return;
    }
}
