#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace ll {

struct CpuTopologyPlan {
    bool ok = false;
    bool exact_smt_reserve = false;
    std::wstring error;
    uint32_t processor_groups = 0;
    uint32_t physical_cores = 0;
    uint32_t logical_threads = 0;
    std::vector<uint64_t> core_masks;
    uint64_t system_mask = 0;
    uint64_t allowed_mask = 0;
    uint64_t inference_mask = 0;
    uint64_t desktop_mask = 0;
    std::vector<uint32_t> desktop_cpu_ids;
    uint32_t inference_threads = 0;
};

struct MemorySnapshot {
    bool ok = false;
    double total_ram_gib = 0.0;
    double avail_ram_gib = 0.0;
    double total_commit_gib = 0.0;
    double avail_commit_gib = 0.0;
    uint32_t memory_load_pct = 0;
};

struct GpuMemoryInfo {
    bool ok = false;
    std::wstring name;
    double dedicated_total_gib = 0.0;
    double dedicated_budget_gib = 0.0;
    double dedicated_usage_gib = 0.0;
    double dedicated_free_gib = 0.0;
    double shared_total_gib = 0.0;
    double shared_usage_gib = 0.0;
    uint32_t vendor_id = 0;
    uint32_t device_id = 0;
};

struct RunningProcInfo {
    uint32_t pid = 0;
    std::wstring exe_name;
    std::wstring full_path;
};

struct DllHashResult {
    std::wstring filename;
    std::filesystem::path full_path;
    bool exists = false;
    bool from_cache = false;
    std::string actual_sha256;
    std::string expected_sha256;
    bool required_exact = false;
    bool hash_match = false;
    std::wstring error;
};

struct ExternalDepsCheck {
    bool ok = true;
    std::vector<std::wstring> missing_vcredist; // MSVCP140.dll, VCRUNTIME140.dll, VCRUNTIME140_1.dll, VCOMP140.DLL
    bool missing_vulkan = false;                // vulkan-1.dll
    std::wstring summary;
};

CpuTopologyPlan plan_cpu_affinity_from_cores(
    const std::vector<uint64_t>& core_masks,
    uint64_t allowed_mask,
    uint64_t system_mask,
    uint32_t groups = 1,
    uint32_t reserve_desktop_threads = 2);

CpuTopologyPlan detect_cpu_topology(uint32_t reserve_desktop_threads = 2);
std::wstring format_reserved_cpus_short(const CpuTopologyPlan& cpu);
std::wstring format_gpu_short_name(const std::wstring& full_name);
MemorySnapshot query_system_memory();
GpuMemoryInfo query_best_gpu_memory();

bool sha256_file(const std::filesystem::path& path, std::string& out_hex,
                 std::wstring* err = nullptr, bool force_rehash = false, bool* out_from_cache = nullptr);
std::vector<DllHashResult> verify_runtime_bundle(const std::filesystem::path& runtime_dir, bool force_rehash = false);
ExternalDepsCheck check_external_deps_in_dirs(const std::filesystem::path& runtime_dir,
                                              const std::vector<std::wstring>& search_dirs,
                                              bool allow_path_search = false);
ExternalDepsCheck check_external_runtime_deps(const std::filesystem::path& runtime_dir);

bool is_tcp_port_available(const std::wstring& host, int port, std::wstring* err = nullptr);
int find_available_port(const std::wstring& host, int start_port, int max_steps = 32);

std::vector<RunningProcInfo> find_running_llama_servers(uint32_t ignore_pid = 0);

double query_process_working_set_mib(HANDLE hProcess);
bool trim_process_working_set(HANDLE hProcess, std::wstring* err = nullptr);
bool get_process_affinity_mask(HANDLE hProcess, uint64_t& out_mask, std::wstring* err = nullptr);
bool set_process_affinity_mask(HANDLE hProcess, uint64_t mask, std::wstring* err = nullptr);

UINT query_monitor_dpi_at_cursor(RECT* out_work_area = nullptr);
UINT query_window_dpi_safe(HWND hwnd);

} // namespace ll
