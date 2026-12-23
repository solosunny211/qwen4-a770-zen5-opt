#pragma once

#include "config.hpp"
#include "json.hpp"
#include "sysinfo.hpp"

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace ll {

enum class CheckLevel {
    Ok,
    Warn,
    Error,
};

struct CheckItem {
    CheckLevel level = CheckLevel::Ok;
    std::wstring name;
    std::wstring detail;
};

struct LaunchPlan {
    bool can_launch = true;
    int error_count = 0;
    int warning_count = 0;

    PresetMode preset = PresetMode::TextFast;
    std::filesystem::path runtime_dir;
    std::wstring runtime_source;
    std::filesystem::path server_exe;
    std::filesystem::path model_path;
    std::wstring model_short_name;
    uint64_t model_total_bytes = 0;
    int model_shard_count = 1;
    std::filesystem::path mmproj_path;
    bool mmproj_attached = false;
    bool mmproj_cpu_only = false;

    std::wstring host;
    int requested_port = 8080;
    int effective_port = 8080;
    bool port_incremented = false;

    uint32_t threads = 14;
    bool use_mtp = false;
    std::wstring mtp_reason;
    bool use_moe_cache = false;
    int moe_cache_mib = 0;
    bool use_rank_profile = false;
    std::wstring rank_reason;
    bool webui_enabled = true;

    GgufInfo gguf;
    CpuTopologyPlan cpu;
    MemorySnapshot mem;
    GpuMemoryInfo gpu;
    ExternalDepsCheck external_deps;
    std::vector<DllHashResult> dlls;
    std::vector<RunningProcInfo> existing_servers;

    std::vector<std::wstring> args;
    std::vector<std::pair<std::wstring, std::wstring>> env;
    std::vector<std::wstring> unset_env_keys;
    std::vector<CheckItem> checks;

    std::wstring command_line() const;
    std::wstring api_base_url() const;
    std::wstring webui_url() const;
    std::wstring api_chat_url() const;
    std::wstring api_key_value() const;
    std::wstring format_api_credentials_text(const std::wstring& alias) const;
    std::wstring format_agent_params_json(const std::wstring& alias, int ctx_size, bool reasoning_on, bool coding_agent) const;
    std::wstring format_curl_example(const std::wstring& alias) const;
    std::wstring format_python_example(const std::wstring& alias) const;
    std::wstring format_text_report() const;
    Json to_json() const;
};

LaunchPlan build_launch_plan(const LauncherConfig& cfg, bool force_rehash = false, uint32_t ignore_own_pid = 0);
std::vector<wchar_t> build_child_env_block(const LaunchPlan& plan);

} // namespace ll
