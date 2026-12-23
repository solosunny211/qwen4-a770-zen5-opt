#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "config.hpp"
#include "launch_plan.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace ll {

enum class ServerState {
    Stopped,
    Starting,
    Running,
    Stopping,
    Error,
};

struct MetricsSnapshot {
    bool valid = false;
    double prompt_tokens_total = 0.0;
    double prompt_seconds_total = 0.0;
    double predicted_tokens_total = 0.0;
    double predicted_seconds_total = 0.0;
    double draft_tokens_total = 0.0;
    double accepted_tokens_total = 0.0;
    double requests_processing = 0.0;

    double last_decode_tps = 0.0;
    double last_prompt_tps = 0.0;
    double avg_decode_tps = 0.0;
    double mtp_accept_pct = 0.0;
    bool has_mtp_stats = false;
};

struct ServerStatus {
    ServerState state = ServerState::Stopped;
    uint32_t pid = 0;
    int port = 0;
    int loading_elapsed_sec = 0;
    std::wstring phase_detail;
    std::wstring api_url;
    std::wstring webui_url;
    uint64_t affinity_mask = 0;
    uint32_t affinity_threads = 0;
    double child_ws_mib = 0.0;
    double sys_avail_gib = 0.0;
    double gpu_used_gib = 0.0;
    double gpu_budget_gib = 0.0;
    double trim_before_gib = 0.0;
    double trim_after_gib = 0.0;
    bool trim_done = false;
    bool moe_budget_confirmed = false;
    std::wstring layout_summary;
    std::wstring log_file;
    std::wstring last_error;
    std::wstring last_fatal_line;
    MetricsSnapshot metrics;
};

struct HostCallbacks {
    std::function<void(const std::wstring& line)> on_log;
    std::function<void(const ServerStatus& status)> on_status;
};

class ServerHost {
public:
    ServerHost();
    ~ServerHost();

    ServerHost(const ServerHost&) = delete;
    ServerHost& operator=(const ServerHost&) = delete;

    void set_callbacks(HostCallbacks cb);

    bool start(const LaunchPlan& plan, const LauncherConfig& cfg, std::wstring& out_error,
               DWORD health_timeout_ms = 180000);
    void stop(bool emit_log = true);
    bool trim_now(std::wstring& out_message);

    ServerStatus status() const;
    bool is_busy() const;
    std::filesystem::path logs_dir() const;

    static MetricsSnapshot parse_prometheus_metrics(const std::string& body, const MetricsSnapshot* prev);
    static bool is_fatal_log_line(std::string_view line);
    static bool is_port_bind_error_line(std::string_view line);
    static void rotate_old_logs(const std::filesystem::path& dir, size_t keep_count = 20);

private:
    void log_line(const std::wstring& line);
    void publish_status();
    void reader_loop(HANDLE read_pipe, std::filesystem::path log_path);
    void monitor_loop(int port, std::wstring host, uint64_t expected_mask,
                      bool enable_trim, DWORD health_timeout_ms);
    bool http_get_session(void* hSession, const std::wstring& host, int port, const wchar_t* path,
                          DWORD timeout_ms, unsigned long& out_status, std::string& out_body);

    mutable std::mutex cb_mu_;
    HostCallbacks cb_;

    mutable std::mutex status_mu_;
    ServerStatus status_{};

    std::mutex life_mu_;
    HANDLE job_ = nullptr;
    HANDLE proc_ = nullptr;
    HANDLE stop_event_ = nullptr;
    HANDLE pipe_read_ = nullptr;
    std::atomic<bool> stop_requested_{false};
    std::thread reader_thread_;
    std::thread monitor_thread_;
    std::wstring last_logs_dir_;
};

} // namespace ll
