#include "../src/server_host.hpp"
#include "../src/sysinfo.hpp"
#include "../src/utf.hpp"

#include <iostream>
#include <mutex>
#include <string>
#include <vector>

using namespace ll;
namespace fs = std::filesystem;

static int g_pass = 0;
static int g_fail = 0;

static void expect(bool cond, const char* msg) {
    if (cond) ++g_pass;
    else {
        ++g_fail;
        std::cerr << "[FAIL] " << msg << "\n";
    }
}

static LaunchPlan make_mock_plan(const fs::path& mock_exe, int port, bool crash_startup = false, bool sleep_forever = false) {
    LaunchPlan p{};
    p.can_launch = true;
    p.runtime_dir = mock_exe.parent_path();
    p.server_exe = mock_exe;
    p.host = L"127.0.0.1";
    p.requested_port = port;
    p.effective_port = port;
    p.cpu = detect_cpu_topology();
    p.threads = p.cpu.ok ? p.cpu.inference_threads : 14u;
    p.args = {mock_exe.wstring(), L"--port", std::to_wstring(port)};
    if (crash_startup) p.args.push_back(L"--crash-startup");
    if (sleep_forever) p.args.push_back(L"--sleep-forever");
    p.env = {
        {L"GGML_VK_MOE_PRERECORD", L"1"},
        {L"GGML_MOE_CPU_BUDGET", std::to_wstring(p.threads)},
    };
    p.unset_env_keys = {L"LLAMA_MOE_DEVICE_DOWN", L"GGML_VK_R8_STATS"};
    return p;
}

int main() {
    const fs::path mock_exe = exe_dir() / L"mock_llama_server.exe";
    if (!fs::is_regular_file(mock_exe)) {
        std::cerr << "[FAIL] missing mock_llama_server.exe\n";
        return 1;
    }

    // 1. Full lifecycle: 503->200 health, affinity check, env strip, trim_own, /metrics, clean stop
    {
        SetEnvironmentVariableW(L"LLAMA_MOE_DEVICE_DOWN", L"1");
        SetEnvironmentVariableW(L"GGML_VK_R8_STATS", L"1");

        ServerHost host;
        std::mutex mu;
        std::vector<std::wstring> lines;
        HostCallbacks cb;
        cb.on_log = [&](const std::wstring& l) {
            std::lock_guard<std::mutex> lk(mu);
            lines.push_back(l);
        };
        host.set_callbacks(std::move(cb));

        const int port = find_available_port(L"127.0.0.1", 19450, 30);
        expect(port > 0, "found free test port");
        LauncherConfig cfg;
        cfg.enable_trim_own = true;
        cfg.below_normal_priority = true;
        auto plan = make_mock_plan(mock_exe, port);

        std::wstring err;
        expect(host.start(plan, cfg, err, 15000), "mock start succeeded");

        bool reached_running = false;
        bool got_metrics = false;
        for (int i = 0; i < 60; ++i) {
            auto st = host.status();
            if (st.state == ServerState::Running) {
                reached_running = true;
                if (st.metrics.valid && st.metrics.predicted_tokens_total >= 192.0) {
                    got_metrics = true;
                    break;
                }
            }
            if (st.state == ServerState::Error) break;
            Sleep(150);
        }
        expect(reached_running, "transitioned 503 -> 200 Running");
        expect(got_metrics, "scraped /metrics Prometheus counters");
        auto st = host.status();
        expect(st.trim_done, "auto own_trim executed");
        expect(st.moe_budget_confirmed, "moe_budget enabled detected");
        expect(!st.layout_summary.empty(), "static profile loaded detected");
        expect(st.metrics.mtp_accept_pct > 85.0 && st.metrics.mtp_accept_pct < 87.0, "MTP accept pct=86%");
        expect(st.affinity_mask == plan.cpu.inference_mask, "affinity mask bound correctly");
        const uint32_t child_pid = st.pid;

        host.stop(true);
        auto st_after = host.status();
        expect(st_after.state == ServerState::Stopped && st_after.pid == 0, "clean stop state");

        HANDLE probe = OpenProcess(SYNCHRONIZE, FALSE, child_pid);
        bool dead = true;
        if (probe) {
            dead = (WaitForSingleObject(probe, 2000) == WAIT_OBJECT_0);
            CloseHandle(probe);
        }
        expect(dead, "mock child process exited completely");

        // Verify inherited env & affinity printed inside child main()
        bool saw_aff = false, saw_pre = false, saw_no_down = false, saw_no_stats = false, saw_budget = false;
        const std::wstring want_aff = L"MOCK_AFFINITY=" + format_hex_mask(plan.cpu.inference_mask);
        const std::wstring want_budget = L"MOCK_ENV_BUDGET=" + std::to_wstring(plan.threads);
        std::lock_guard<std::mutex> lk(mu);
        for (const auto& l : lines) {
            if (l == want_aff) saw_aff = true;
            if (l == L"MOCK_ENV_PRERECORD=1") saw_pre = true;
            if (l == L"MOCK_ENV_DEVICE_DOWN=") saw_no_down = true;
            if (l == L"MOCK_ENV_R8_STATS=") saw_no_stats = true;
            if (l == want_budget) saw_budget = true;
        }
        expect(saw_aff, "child inherited exact CPU affinity mask at entry");
        expect(saw_pre, "child received GGML_VK_MOE_PRERECORD=1");
        expect(saw_no_down, "child stripped LLAMA_MOE_DEVICE_DOWN");
        expect(saw_no_stats, "child stripped GGML_VK_R8_STATS");
        expect(saw_budget, "child received GGML_MOE_CPU_BUDGET=14");
    }

    // 2. Startup crash surfacing fatal stderr line
    {
        ServerHost host;
        LauncherConfig cfg;
        auto plan = make_mock_plan(mock_exe, 19490, true, false);
        std::wstring err;
        expect(host.start(plan, cfg, err, 10000), "crash-test mock started");
        bool saw_err = false;
        for (int i = 0; i < 40; ++i) {
            if (host.status().state == ServerState::Error) {
                saw_err = true;
                break;
            }
            Sleep(100);
        }
        expect(saw_err, "startup crash transitioned to Error");
        const auto last_err = host.status().last_error;
        expect(last_err.find(L"OutOfDeviceMemory") != std::wstring::npos, "fatal error line surfaced to UI status");
        host.stop(false);
    }

    // 3. Health timeout test (sleep forever with 900ms timeout)
    {
        ServerHost host;
        LauncherConfig cfg;
        const int port = find_available_port(L"127.0.0.1", 19510, 20);
        auto plan = make_mock_plan(mock_exe, port, false, true);
        std::wstring err;
        expect(host.start(plan, cfg, err, 900), "timeout-test mock started");
        bool timed_out = false;
        for (int i = 0; i < 35; ++i) {
            if (host.status().state == ServerState::Error) {
                timed_out = true;
                break;
            }
            Sleep(100);
        }
        expect(timed_out, "health timeout transitioned to Error");
        host.stop(false);
    }

    std::cout << "E2E lifecycle tests passed: " << g_pass << ", failed: " << g_fail << "\n";
    return g_fail == 0 ? 0 : 1;
}
