#include "server_host.hpp"

#include "sysinfo.hpp"
#include "utf.hpp"

#include <winhttp.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace ll {

namespace fs = std::filesystem;

namespace {

bool parse_metric_line(const std::string& line, std::string& out_name, double& out_val) {
    if (line.empty() || line[0] == '#') return false;
    const size_t sp = line.find_first_of(" \t");
    if (sp == std::string::npos) return false;
    std::string key = line.substr(0, sp);
    const size_t brace = key.find('{');
    if (brace != std::string::npos) key = key.substr(0, brace);
    const std::string val_s = trim_ascii(line.substr(sp + 1));
    if (val_s.empty()) return false;
    char* endp = nullptr;
    const double v = std::strtod(val_s.c_str(), &endp);
    if (endp == val_s.c_str() || !std::isfinite(v)) return false;
    out_name = std::move(key);
    out_val = v;
    return true;
}

struct WinHttpHandle {
    HINTERNET h = nullptr;
    explicit WinHttpHandle(HINTERNET handle = nullptr) : h(handle) {}
    ~WinHttpHandle() {
        if (h) WinHttpCloseHandle(h);
    }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    operator HINTERNET() const { return h; }
};

} // namespace

ServerHost::ServerHost() {
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

ServerHost::~ServerHost() {
    stop(false);
    if (stop_event_) {
        CloseHandle(stop_event_);
        stop_event_ = nullptr;
    }
}

void ServerHost::set_callbacks(HostCallbacks cb) {
    std::lock_guard<std::mutex> lk(cb_mu_);
    cb_ = std::move(cb);
}

fs::path ServerHost::logs_dir() const {
    {
        std::lock_guard<std::mutex> lk(status_mu_);
        if (!last_logs_dir_.empty()) return fs::path(last_logs_dir_);
    }
    bool fallback = false;
    return resolve_writable_logs_dir(fallback);
}

ServerStatus ServerHost::status() const {
    std::lock_guard<std::mutex> lk(status_mu_);
    return status_;
}

bool ServerHost::is_busy() const {
    std::lock_guard<std::mutex> lk(status_mu_);
    return status_.state == ServerState::Starting ||
           status_.state == ServerState::Running ||
           status_.state == ServerState::Stopping;
}

void ServerHost::log_line(const std::wstring& line) {
    HostCallbacks cb_copy;
    {
        std::lock_guard<std::mutex> lk(cb_mu_);
        cb_copy = cb_;
    }
    if (cb_copy.on_log) cb_copy.on_log(line);
}

void ServerHost::publish_status() {
    ServerStatus snap;
    HostCallbacks cb_copy;
    {
        std::lock_guard<std::mutex> lk(status_mu_);
        snap = status_;
    }
    {
        std::lock_guard<std::mutex> lk(cb_mu_);
        cb_copy = cb_;
    }
    if (cb_copy.on_status) cb_copy.on_status(snap);
}

bool ServerHost::is_fatal_log_line(std::string_view line) {
    const std::string l = to_lower_ascii(line);
    return l.find("failed to load model") != std::string::npos ||
           l.find("error loading model") != std::string::npos ||
           l.find("out of memory") != std::string::npos ||
           l.find("outofdevicememory") != std::string::npos ||
           l.find("couldn't bind http") != std::string::npos ||
           l.find("invalid argument") != std::string::npos ||
           l.find("unknown argument") != std::string::npos ||
           l.find("vk::device") != std::string::npos ||
           l.find("devicelost") != std::string::npos ||
           l.find("error: ") != std::string::npos ||
           l.find("[fatal]") != std::string::npos;
}

bool ServerHost::is_port_bind_error_line(std::string_view line) {
    const std::string l = to_lower_ascii(line);
    return l.find("couldn't bind http") != std::string::npos ||
           l.find("failed to bind") != std::string::npos ||
           l.find("address already in use") != std::string::npos;
}

void ServerHost::rotate_old_logs(const fs::path& dir, size_t keep_count) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return;
    struct Item {
        fs::path path;
        fs::file_time_type mtime;
    };
    std::vector<Item> items;
    for (const auto& e : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
        if (ec) break;
        std::error_code ec2;
        if (!e.is_regular_file(ec2)) continue;
        const std::wstring fn = to_lower_wide(e.path().filename().wstring());
        if (fn.starts_with(L"server_") && fn.ends_with(L".log")) {
            items.push_back(Item{e.path(), e.last_write_time(ec2)});
        }
    }
    if (items.size() <= keep_count) return;
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        return a.mtime > b.mtime;
    });
    for (size_t i = keep_count; i < items.size(); ++i) {
        fs::remove(items[i].path, ec);
    }
}

MetricsSnapshot ServerHost::parse_prometheus_metrics(const std::string& body, const MetricsSnapshot* prev) {
    MetricsSnapshot m{};
    size_t pos = 0;
    while (pos < body.size()) {
        size_t nl = body.find('\n', pos);
        if (nl == std::string::npos) nl = body.size();
        std::string line = body.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        pos = (nl < body.size()) ? (nl + 1) : nl;

        std::string name;
        double val = 0.0;
        if (!parse_metric_line(line, name, val)) continue;
        if (name == "llamacpp:prompt_tokens_total") m.prompt_tokens_total = val;
        else if (name == "llamacpp:prompt_seconds_total") m.prompt_seconds_total = val;
        else if (name == "llamacpp:tokens_predicted_total") m.predicted_tokens_total = val;
        else if (name == "llamacpp:tokens_predicted_seconds_total") m.predicted_seconds_total = val;
        else if (name == "llamacpp:spec_decode_num_draft_tokens_total") m.draft_tokens_total = val;
        else if (name == "llamacpp:spec_decode_num_accepted_tokens_total") m.accepted_tokens_total = val;
        else if (name == "llamacpp:requests_processing") m.requests_processing = val;
    }

    m.valid = true;
    if (m.predicted_seconds_total > 0.001 && m.predicted_tokens_total > 0.0) {
        m.avg_decode_tps = m.predicted_tokens_total / m.predicted_seconds_total;
    }
    if (m.draft_tokens_total > 0.0) {
        m.has_mtp_stats = true;
        m.mtp_accept_pct = std::clamp(100.0 * m.accepted_tokens_total / m.draft_tokens_total, 0.0, 100.0);
    }

    if (prev && prev->valid) {
        const double d_pred_tok = m.predicted_tokens_total - prev->predicted_tokens_total;
        const double d_pred_sec = m.predicted_seconds_total - prev->predicted_seconds_total;
        if (d_pred_tok > 0.5 && d_pred_sec > 0.01) {
            m.last_decode_tps = d_pred_tok / d_pred_sec;
        } else {
            m.last_decode_tps = prev->last_decode_tps > 0.0 ? prev->last_decode_tps : m.avg_decode_tps;
        }
        const double d_pr_tok = m.prompt_tokens_total - prev->prompt_tokens_total;
        const double d_pr_sec = m.prompt_seconds_total - prev->prompt_seconds_total;
        if (d_pr_tok > 0.5 && d_pr_sec > 0.005) {
            m.last_prompt_tps = d_pr_tok / d_pr_sec;
        } else {
            m.last_prompt_tps = prev->last_prompt_tps;
        }
    } else {
        m.last_decode_tps = m.avg_decode_tps;
        if (m.prompt_seconds_total > 0.005 && m.prompt_tokens_total > 0.0) {
            m.last_prompt_tps = m.prompt_tokens_total / m.prompt_seconds_total;
        }
    }
    return m;
}

bool ServerHost::http_get_session(void* raw_session, const std::wstring& host, int port, const wchar_t* path,
                                  DWORD timeout_ms, unsigned long& out_status, std::string& out_body) {
    out_status = 0;
    out_body.clear();
    HINTERNET hSession = static_cast<HINTERNET>(raw_session);
    if (!hSession) return false;

    WinHttpSetTimeouts(hSession, static_cast<int>(timeout_ms), static_cast<int>(timeout_ms),
                       static_cast<int>(timeout_ms), static_cast<int>(timeout_ms));

    std::wstring connect_host = host;
    if (connect_host == L"0.0.0.0" || connect_host.empty()) connect_host = L"127.0.0.1";
    WinHttpHandle hConnect(WinHttpConnect(hSession, connect_host.c_str(), static_cast<INTERNET_PORT>(port), 0));
    if (!hConnect) return false;

    WinHttpHandle hReq(WinHttpOpenRequest(hConnect, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                          WINHTTP_DEFAULT_ACCEPT_TYPES, 0));
    if (!hReq) return false;

    if (!WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hReq, nullptr)) {
        return false;
    }

    DWORD code = 0, sz = sizeof(code);
    if (!WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX)) {
        return false;
    }
    out_status = code;
    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
        if (out_body.size() > 2 * 1024 * 1024) break;
        const size_t cur = out_body.size();
        out_body.resize(cur + avail);
        DWORD read = 0;
        if (!WinHttpReadData(hReq, out_body.data() + cur, avail, &read)) break;
        out_body.resize(cur + read);
        if (read == 0) break;
    }
    return true;
}

bool ServerHost::start(const LaunchPlan& plan, const LauncherConfig& cfg, std::wstring& out_error,
                       DWORD health_timeout_ms) {
    stop(false);

    std::lock_guard<std::mutex> lk(life_mu_);
    if (!plan.can_launch) {
        out_error = L"启动前自检未通过，请先解决 [ERR] 错误。";
        return false;
    }

    bool log_fallback = false;
    const fs::path ldir = resolve_writable_logs_dir(log_fallback);
    rotate_old_logs(ldir, 20);
    const fs::path log_path = ldir / (L"server_" + format_timestamp_file() + L".log");
    if (log_fallback) {
        log_line(L"[WARN] 启动器目录不可写，日志已自动切换至: " + ldir.wstring());
    }

    // 1. Create Job Object with KILL_ON_JOB_CLOSE
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) {
        out_error = L"CreateJobObjectW 失败: " + format_win_error(GetLastError());
        return false;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
    jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli))) {
        out_error = L"SetInformationJobObject 失败: " + format_win_error(GetLastError());
        CloseHandle(job);
        return false;
    }

    // 2. Create anonymous stdout/stderr pipe
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE pipe_r = nullptr, pipe_w = nullptr;
    if (!CreatePipe(&pipe_r, &pipe_w, &sa, 0)) {
        out_error = L"CreatePipe 失败: " + format_win_error(GetLastError());
        CloseHandle(job);
        return false;
    }
    SetHandleInformation(pipe_r, HANDLE_FLAG_INHERIT, 0);

    // 3. Spawn SUSPENDED so Job + affinity apply before any DLL/VCOMP/Vulkan init
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = INVALID_HANDLE_VALUE;
    si.hStdOutput = pipe_w;
    si.hStdError = pipe_w;

    std::wstring cmdline = plan.command_line();
    std::vector<wchar_t> cmd_mut(cmdline.begin(), cmdline.end());
    cmd_mut.push_back(L'\0');
    std::vector<wchar_t> env_block = build_child_env_block(plan);

    DWORD flags = CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT;
    flags |= cfg.below_normal_priority ? BELOW_NORMAL_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS;

    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(
        plan.server_exe.c_str(),
        cmd_mut.data(),
        nullptr,
        nullptr,
        TRUE,
        flags,
        env_block.data(),
        plan.runtime_dir.c_str(),
        &si,
        &pi);

    CloseHandle(pipe_w);

    if (!ok) {
        out_error = L"CreateProcessW 启动失败: " + format_win_error(GetLastError());
        CloseHandle(pipe_r);
        CloseHandle(job);
        return false;
    }

    if (!AssignProcessToJobObject(job, pi.hProcess)) {
        out_error = L"AssignProcessToJobObject 失败: " + format_win_error(GetLastError());
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(pipe_r);
        CloseHandle(job);
        return false;
    }

    uint64_t applied_mask = plan.cpu.allowed_mask;
    if (plan.cpu.ok && plan.cpu.inference_mask != 0) {
        std::wstring aerr;
        if (!set_process_affinity_mask(pi.hProcess, plan.cpu.inference_mask, &aerr)) {
            log_line(L"[WARN] 设置 CPU 亲和性失败: " + aerr);
        } else {
            uint64_t check_mask = 0;
            if (get_process_affinity_mask(pi.hProcess, check_mask, &aerr)) {
                applied_mask = check_mask;
                if (check_mask != plan.cpu.inference_mask) {
                    log_line(L"[WARN] CPU 亲和性校验不一致: 实际=" + format_hex_mask(check_mask) +
                             L" 预期=" + format_hex_mask(plan.cpu.inference_mask));
                }
            }
        }
    }

    if (ResumeThread(pi.hThread) == static_cast<DWORD>(-1)) {
        out_error = L"ResumeThread 失败: " + format_win_error(GetLastError());
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(pipe_r);
        CloseHandle(job);
        return false;
    }
    CloseHandle(pi.hThread);

    job_ = job;
    proc_ = pi.hProcess;
    pipe_read_ = pipe_r;
    stop_requested_.store(false);
    if (stop_event_) ResetEvent(stop_event_);

    {
        std::lock_guard<std::mutex> slk(status_mu_);
        last_logs_dir_ = ldir.wstring();
        status_ = ServerStatus{};
        status_.state = ServerState::Starting;
        status_.pid = pi.dwProcessId;
        status_.port = plan.effective_port;
        status_.phase_detail = L"正在初始化模型与 Vulkan...";
        status_.api_url = plan.api_base_url();
        status_.webui_url = plan.webui_url();
        status_.affinity_mask = applied_mask;
        status_.affinity_threads = plan.threads;
        status_.log_file = log_path.wstring();
    }

    log_line(L"[INFO] 已拉起 llama-server.exe (PID=" + std::to_wstring(pi.dwProcessId) +
             L", 亲和=" + format_hex_mask(applied_mask) +
             L", 线程=" + std::to_wstring(plan.threads) +
             L", 优先级=" + std::wstring(cfg.below_normal_priority ? L"BELOW_NORMAL" : L"NORMAL") +
             L", JobObject=KILL_ON_CLOSE)");
    log_line(L"[INFO] 日志文件: " + log_path.wstring());
    publish_status();

    reader_thread_ = std::thread(&ServerHost::reader_loop, this, pipe_r, log_path);
    monitor_thread_ = std::thread(&ServerHost::monitor_loop, this,
                                  plan.effective_port, plan.host,
                                  (plan.cpu.ok ? plan.cpu.inference_mask : 0ull),
                                  cfg.enable_trim_own, health_timeout_ms);
    return true;
}

void ServerHost::stop(bool emit_log) {
    HANDLE proc_to_wait = nullptr;
    HANDLE job_to_close = nullptr;
    uint32_t old_pid = 0;

    {
        std::lock_guard<std::mutex> lk(life_mu_);
        if (!proc_ && !job_ && !reader_thread_.joinable() && !monitor_thread_.joinable()) return;
        stop_requested_.store(true);
        if (stop_event_) SetEvent(stop_event_);
        proc_to_wait = proc_;
        job_to_close = job_;
        {
            std::lock_guard<std::mutex> slk(status_mu_);
            old_pid = status_.pid;
            if (status_.state == ServerState::Starting || status_.state == ServerState::Running) {
                status_.state = ServerState::Stopping;
                status_.phase_detail = L"正在停止服务...";
            }
        }
    }

    if (emit_log && old_pid) {
        log_line(L"[INFO] 正在停止 llama-server.exe (PID=" + std::to_wstring(old_pid) + L")...");
        publish_status();
    }

    if (proc_to_wait) {
        if (WaitForSingleObject(proc_to_wait, 0) == WAIT_TIMEOUT) {
            TerminateProcess(proc_to_wait, 0);
        }
        WaitForSingleObject(proc_to_wait, 10000);
    }
    if (job_to_close) {
        TerminateJobObject(job_to_close, 0);
    }

    if (monitor_thread_.joinable()) monitor_thread_.join();
    if (reader_thread_.joinable()) reader_thread_.join();

    {
        std::lock_guard<std::mutex> lk(life_mu_);
        if (proc_) { CloseHandle(proc_); proc_ = nullptr; }
        if (job_) { CloseHandle(job_); job_ = nullptr; }
        if (pipe_read_) { CloseHandle(pipe_read_); pipe_read_ = nullptr; }
    }

    bool still_present = false;
    if (old_pid) {
        for (const auto& s : find_running_llama_servers()) {
            if (s.pid == old_pid) still_present = true;
        }
    }

    {
        std::lock_guard<std::mutex> slk(status_mu_);
        if (status_.state != ServerState::Error || emit_log) {
            status_.state = ServerState::Stopped;
            status_.phase_detail.clear();
        }
        status_.pid = 0;
        status_.loading_elapsed_sec = 0;
        status_.child_ws_mib = 0.0;
        status_.metrics = MetricsSnapshot{};
    }

    if (emit_log && old_pid) {
        const auto mem = query_system_memory();
        log_line(still_present
                     ? (L"[WARN] PID=" + std::to_wstring(old_pid) + L" 仍在进程列表中，请检查任务管理器")
                     : (L"[INFO] 服务已停止并释放 (PID=" + std::to_wstring(old_pid) +
                        L", 可用内存=" + utf8_to_wide(format_double(mem.avail_ram_gib, 2)) + L" GiB)"));
        publish_status();
    }
}

bool ServerHost::trim_now(std::wstring& out_message) {
    HANDLE h = nullptr;
    uint32_t pid = 0;
    {
        std::lock_guard<std::mutex> lk(life_mu_);
        h = proc_;
        if (h && WaitForSingleObject(h, 0) != WAIT_TIMEOUT) h = nullptr;
    }
    {
        std::lock_guard<std::mutex> slk(status_mu_);
        pid = status_.pid;
    }
    if (!h) {
        out_message = L"当前没有运行中的 llama-server.exe 进程。";
        return false;
    }
    const auto before = query_system_memory();
    const double ws_before = query_process_working_set_mib(h);
    std::wstring err;
    if (!trim_process_working_set(h, &err)) {
        out_message = L"工作集修剪失败: " + err;
        return false;
    }
    Sleep(300);
    const auto after = query_system_memory();
    const double ws_after = query_process_working_set_mib(h);
    const double delta = after.avail_ram_gib - before.avail_ram_gib;
    {
        std::lock_guard<std::mutex> slk(status_mu_);
        status_.trim_before_gib = before.avail_ram_gib;
        status_.trim_after_gib = after.avail_ram_gib;
        status_.trim_done = true;
        status_.child_ws_mib = ws_after;
        status_.sys_avail_gib = after.avail_ram_gib;
    }
    out_message = L"[TRIM] PID=" + std::to_wstring(pid) +
                  L" 工作集 " + utf8_to_wide(format_double(ws_before, 0)) + L" -> " +
                  utf8_to_wide(format_double(ws_after, 0)) + L" MiB | 系统可用 " +
                  utf8_to_wide(format_double(before.avail_ram_gib, 2)) + L" -> " +
                  utf8_to_wide(format_double(after.avail_ram_gib, 2)) + L" GiB (" +
                  (delta >= 0.0 ? L"+" : L"") + utf8_to_wide(format_double(delta, 2)) + L" GiB)";
    log_line(out_message);
    publish_status();
    return true;
}

void ServerHost::reader_loop(HANDLE read_pipe, fs::path log_path) {
    HANDLE hf = CreateFileW(log_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    std::string carry;
    char buf[8192];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(read_pipe, buf, sizeof(buf), &got, nullptr) || got == 0) break;

        if (hf != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(hf, buf, got, &written, nullptr);
        }

        carry.append(buf, got);
        size_t pos = 0;
        for (;;) {
            const size_t nl = carry.find('\n', pos);
            if (nl == std::string::npos) break;
            std::string line = carry.substr(pos, nl - pos);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            pos = nl + 1;
            if (line.empty()) continue;

            std::wstring wline = utf8_to_wide(line);
            {
                std::lock_guard<std::mutex> slk(status_mu_);
                if (line.find("static profile loaded from") != std::string::npos) {
                    status_.layout_summary = wline;
                } else if (line.find("moe_budget enabled") != std::string::npos) {
                    status_.moe_budget_confirmed = true;
                }
                if (is_fatal_log_line(line)) {
                    status_.last_fatal_line = wline;
                }
            }
            log_line(wline);
        }
        if (pos > 0) carry.erase(0, pos);
        if (carry.size() > 65536) {
            log_line(utf8_to_wide(carry));
            carry.clear();
        }
    }
    if (!carry.empty()) {
        std::wstring wline = utf8_to_wide(carry);
        if (is_fatal_log_line(carry)) {
            std::lock_guard<std::mutex> slk(status_mu_);
            status_.last_fatal_line = wline;
        }
        log_line(wline);
    }
    if (hf != INVALID_HANDLE_VALUE) CloseHandle(hf);
}

void ServerHost::monitor_loop(int port, std::wstring host, uint64_t expected_mask,
                              bool enable_trim, DWORD health_timeout_ms) {
    HANDLE hProc = nullptr;
    {
        std::lock_guard<std::mutex> lk(life_mu_);
        hProc = proc_;
    }
    if (!hProc) return;

    WinHttpHandle session(WinHttpOpen(
        L"LocalLLM-Launcher/2.0",
        WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0));

    const ULONGLONG start_tick = GetTickCount64();
    bool ready = false;
    HANDLE waits[2] = {stop_event_, hProc};
    int last_reported_sec = -1;

    while (!stop_requested_.load()) {
        unsigned long code = 0;
        std::string body;
        if (http_get_session(session, host, port, L"/health", 1200, code, body)) {
            if (code == 200) {
                ready = true;
                break;
            }
            if (code == 503) {
                std::lock_guard<std::mutex> slk(status_mu_);
                status_.phase_detail = L"正在加载模型权重...";
            }
        }

        const int elapsed_sec = static_cast<int>((GetTickCount64() - start_tick) / 1000);
        if (elapsed_sec != last_reported_sec) {
            last_reported_sec = elapsed_sec;
            const auto mem = query_system_memory();
            const auto gpu = query_best_gpu_memory();
            {
                std::lock_guard<std::mutex> slk(status_mu_);
                status_.loading_elapsed_sec = elapsed_sec;
                status_.child_ws_mib = query_process_working_set_mib(hProc);
                status_.sys_avail_gib = mem.avail_ram_gib;
                if (gpu.ok) {
                    status_.gpu_used_gib = gpu.dedicated_usage_gib;
                    status_.gpu_budget_gib = gpu.dedicated_budget_gib;
                }
            }
            publish_status();
        }

        const DWORD w = WaitForMultipleObjects(2, waits, FALSE, 450);
        if (w == WAIT_OBJECT_0) return;
        if (w == WAIT_OBJECT_0 + 1) {
            DWORD exit_code = 0;
            GetExitCodeProcess(hProc, &exit_code);
            // Allow reader thread brief moment to capture final stderr line
            Sleep(120);
            std::wstring log_file, fatal;
            {
                std::lock_guard<std::mutex> slk(status_mu_);
                log_file = status_.log_file;
                fatal = status_.last_fatal_line;
                status_.state = ServerState::Error;
                status_.pid = 0;
                status_.last_error = fatal.empty()
                                         ? (L"llama-server.exe 启动阶段退出 (exit=" + std::to_wstring(exit_code) + L")")
                                         : (L"启动失败 (exit=" + std::to_wstring(exit_code) + L"): " + fatal);
            }
            log_line(L"[ERR] " + status().last_error + L"；完整日志: " + log_file);
            publish_status();
            return;
        }
        if (GetTickCount64() - start_tick > health_timeout_ms) {
            {
                std::lock_guard<std::mutex> slk(status_mu_);
                status_.state = ServerState::Error;
                status_.last_error = L"等待 /health 就绪超时 (" +
                                     std::to_wstring(health_timeout_ms / 1000) + L"s)";
            }
            log_line(L"[ERR] " + status().last_error);
            publish_status();
            return;
        }
    }

    if (!ready || stop_requested_.load()) return;

    if (expected_mask != 0) {
        uint64_t got = 0;
        std::wstring aerr;
        if (get_process_affinity_mask(hProc, got, &aerr)) {
            if (got != expected_mask) {
                log_line(L"[WARN] 就绪后亲和性漂移 (" + format_hex_mask(got) +
                         L")，重新绑定至 " + format_hex_mask(expected_mask));
                set_process_affinity_mask(hProc, expected_mask, &aerr);
                get_process_affinity_mask(hProc, got, &aerr);
            }
            std::lock_guard<std::mutex> slk(status_mu_);
            status_.affinity_mask = got;
        }
    }

    if (enable_trim && !stop_requested_.load()) {
        std::wstring msg;
        trim_now(msg);
    }

    {
        const auto mem = query_system_memory();
        const auto gpu = query_best_gpu_memory();
        std::lock_guard<std::mutex> slk(status_mu_);
        status_.state = ServerState::Running;
        status_.phase_detail = L"服务就绪";
        status_.child_ws_mib = query_process_working_set_mib(hProc);
        status_.sys_avail_gib = mem.avail_ram_gib;
        if (gpu.ok) {
            status_.gpu_used_gib = gpu.dedicated_usage_gib;
            status_.gpu_budget_gib = gpu.dedicated_budget_gib;
        }
    }
    log_line(L"[READY] 模型服务已就绪！API: http://" + host + L":" + std::to_wstring(port) + L"/v1");
    publish_status();

    MetricsSnapshot prev_metrics{};
    int tick_count = 0;
    while (!stop_requested_.load()) {
        const DWORD w = WaitForMultipleObjects(2, waits, FALSE, 1500);
        if (w == WAIT_OBJECT_0) return;
        if (w == WAIT_OBJECT_0 + 1) {
            DWORD exit_code = 0;
            GetExitCodeProcess(hProc, &exit_code);
            Sleep(120);
            std::wstring log_file, fatal;
            {
                std::lock_guard<std::mutex> slk(status_mu_);
                log_file = status_.log_file;
                fatal = status_.last_fatal_line;
                status_.state = ServerState::Error;
                status_.pid = 0;
                status_.last_error = fatal.empty()
                                         ? (L"llama-server.exe 异常退出 (exit=" + std::to_wstring(exit_code) + L")")
                                         : (L"异常退出 (exit=" + std::to_wstring(exit_code) + L"): " + fatal);
            }
            log_line(L"[ERR] " + status().last_error + L"；日志: " + log_file);
            publish_status();
            return;
        }

        unsigned long code = 0;
        std::string body;
        MetricsSnapshot cur = prev_metrics;
        if (http_get_session(session, host, port, L"/metrics", 900, code, body) && code == 200) {
            cur = parse_prometheus_metrics(body, prev_metrics.valid ? &prev_metrics : nullptr);
            prev_metrics = cur;
        }

        if (expected_mask != 0 && (++tick_count % 4 == 0)) {
            uint64_t got = 0;
            std::wstring aerr;
            if (get_process_affinity_mask(hProc, got, &aerr) && got != expected_mask) {
                log_line(L"[WARN] 检测到亲和性变化 " + format_hex_mask(got) +
                         L"，已恢复 " + format_hex_mask(expected_mask));
                set_process_affinity_mask(hProc, expected_mask, &aerr);
            }
        }

        const auto mem = query_system_memory();
        const auto gpu = query_best_gpu_memory();
        const double ws = query_process_working_set_mib(hProc);
        {
            std::lock_guard<std::mutex> slk(status_mu_);
            status_.child_ws_mib = ws;
            status_.sys_avail_gib = mem.avail_ram_gib;
            if (gpu.ok) {
                status_.gpu_used_gib = gpu.dedicated_usage_gib;
                status_.gpu_budget_gib = gpu.dedicated_budget_gib;
            }
            if (cur.valid) status_.metrics = cur;
        }
        publish_status();
    }
}

} // namespace ll
