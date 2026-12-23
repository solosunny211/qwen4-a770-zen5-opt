#include "config.hpp"
#include "gui.hpp"
#include "launch_plan.hpp"
#include "server_host.hpp"
#include "utf.hpp"

#include <shellapi.h>

#include <atomic>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

HANDLE g_console_out = INVALID_HANDLE_VALUE;
bool g_console_is_tty = false;
bool g_attached_console = false;
std::atomic<bool> g_headless_stop{false};

void init_cli_output() {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD ftype = (h && h != INVALID_HANDLE_VALUE) ? GetFileType(h) : FILE_TYPE_UNKNOWN;
    if (ftype == FILE_TYPE_UNKNOWN) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            g_attached_console = true;
            h = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_EXISTING, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE) h = GetStdHandle(STD_OUTPUT_HANDLE);
        }
    }
    g_console_out = h;
    if (g_console_out && g_console_out != INVALID_HANDLE_VALUE) {
        DWORD mode = 0;
        g_console_is_tty = (GetConsoleMode(g_console_out, &mode) != 0);
    }
}

void write_cli_utf8(std::string_view utf8) {
    if (!g_console_out || g_console_out == INVALID_HANDLE_VALUE || utf8.empty()) return;
    if (g_console_is_tty) {
        const std::wstring w = ll::utf8_to_wide(utf8);
        DWORD written = 0;
        WriteConsoleW(g_console_out, w.c_str(), static_cast<DWORD>(w.size()), &written, nullptr);
    } else {
        DWORD written = 0;
        size_t off = 0;
        while (off < utf8.size()) {
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(utf8.size() - off, 1u << 16));
            if (!WriteFile(g_console_out, utf8.data() + off, chunk, &written, nullptr) || written == 0) break;
            off += written;
        }
    }
}

void write_cli_line(const std::wstring& line) {
    std::string u = ll::wide_to_utf8(line);
    u += "\n";
    write_cli_utf8(u);
}

BOOL WINAPI console_ctrl_handler(DWORD ctrl) {
    if (ctrl == CTRL_C_EVENT || ctrl == CTRL_BREAK_EVENT || ctrl == CTRL_CLOSE_EVENT) {
        g_headless_stop.store(true);
        return TRUE;
    }
    return FALSE;
}

bool parse_strict_int(const std::wstring& s, int min_v, int max_v, int& out) {
    if (s.empty()) return false;
    for (wchar_t c : s) {
        if (!iswdigit(c)) return false;
    }
    long long v = _wtoi64(s.c_str());
    if (v < min_v || v > max_v) return false;
    out = static_cast<int>(v);
    return true;
}

void print_help() {
    const std::wstring help =
        L"LocalLLM-Launcher.exe — Round 8 FINAL 原生启动器 (Intel Arc A770 + Ryzen 7 9700X)\r\n"
        L"\r\n"
        L"用法:\r\n"
        L"  LocalLLM-Launcher.exe                     启动现代化图形界面与系统托盘\r\n"
        L"  LocalLLM-Launcher.exe --dry-run [选项]    仅执行完整自检并打印命令行/环境变量（不启动模型）\r\n"
        L"  LocalLLM-Launcher.exe --status            以 JSON 输出当前系统/运行库/进程状态\r\n"
        L"  LocalLLM-Launcher.exe --headless [选项]   前台命令行模式运行服务（Ctrl+C 停止并清理）\r\n"
        L"  LocalLLM-Launcher.exe --help              显示此帮助\r\n"
        L"\r\n"
        L"选项:\r\n"
        L"  --preset <text|vision|auto>   预设档位（默认 text：35B 纯文本极速档 3768 MiB + CPU 视觉）\r\n"
        L"  --model <path>                指定主模型 GGUF 文件路径\r\n"
        L"  --mmproj <path|none>          指定视觉投影 mmproj 路径（传 none 禁用）\r\n"
        L"  --runtime <dir>               指定运行库目录（默认优先同级 runtime\\，否则 Round 8 FINAL）\r\n"
        L"  --config <path>               指定配置文件路径（默认同级 launcher-config.json）\r\n"
        L"  --host <ip>                   监听地址（默认 127.0.0.1）\r\n"
        L"  --port <1024..65535>          监听端口（默认 8080，冲突自动递增）\r\n"
        L"  --no-auto-port                端口冲突时报错而非自动递增\r\n"
        L"  --ctx <512..1048576>          上下文长度（默认 131072）\r\n"
        L"  --alias <name>                模型 API 别名（默认 qwen4）\r\n"
        L"  --mtp <auto|on|off>           MTP=1 投机解码开关（默认 auto）\r\n"
        L"  --webui <on|off>              是否启用内置 WebUI（默认 on；off 追加 --no-webui）\r\n"
        L"  --no-backend-sampling-off     不追加 --no-spec-draft-backend-sampling\r\n"
        L"  --no-rank                     强制禁用 rank.csv 静态热点表\r\n"
        L"  --no-trim                     禁用就绪后自动 EmptyWorkingSet 修剪\r\n"
        L"  --reserve-cpus <0..8>         为桌面预留的逻辑线程数（默认 2，动态按本机核数计算）\r\n"
        L"  --force-rehash                忽略哈希缓存强制重新计算 SHA-256\r\n"
        L"  --json                        与 --dry-run 配合输出 JSON 格式计划\r\n";
    write_cli_utf8(ll::wide_to_utf8(help));
}

struct CliOptions {
    bool cli_mode = false;
    bool show_help = false;
    bool dry_run = false;
    bool status_only = false;
    bool headless = false;
    bool json_out = false;
    bool force_rehash = false;
    fs::path config_path;
    bool has_config_override = false;

    bool has_render_preview = false;
    std::wstring preview_png_path;
    int preview_dpi = 120;
    int preview_tab = 0;
    int preview_subtab = 0;
    std::wstring preview_state = L"idle";

    bool has_preset = false;
    ll::PresetMode preset = ll::PresetMode::TextFast;
    bool has_model = false;
    std::wstring model_path;
    bool has_mmproj = false;
    std::wstring mmproj_path;
    bool has_runtime = false;
    std::wstring runtime_dir;
    bool has_host = false;
    std::wstring host;
    bool has_port = false;
    int port = 8080;
    bool no_auto_port = false;
    bool has_ctx = false;
    int ctx_size = 131072;
    bool has_alias = false;
    std::wstring alias;
    bool has_mtp = false;
    ll::TriMode mtp = ll::TriMode::Auto;
    bool has_webui = false;
    bool webui = true;
    bool no_backend_sampling_off = false;
    bool no_rank = false;
    bool no_trim = false;
    bool has_reserve_cpus = false;
    int reserve_cpus = 2;
    std::wstring parse_error;
};

CliOptions parse_cli(int argc, wchar_t** argv) {
    CliOptions o;
    auto need_val = [&](int& i, const wchar_t* flag, std::wstring& out) -> bool {
        if (i + 1 >= argc) {
            o.parse_error = std::wstring(L"缺少参数值: ") + flag;
            return false;
        }
        out = argv[++i];
        return true;
    };

    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--help" || a == L"-h" || a == L"/?") {
            o.cli_mode = true;
            o.show_help = true;
        } else if (a == L"--dry-run") {
            o.cli_mode = true;
            o.dry_run = true;
        } else if (a == L"--status") {
            o.cli_mode = true;
            o.status_only = true;
        } else if (a == L"--headless") {
            o.cli_mode = true;
            o.headless = true;
        } else if (a == L"--json") {
            o.cli_mode = true;
            o.json_out = true;
        } else if (a == L"--force-rehash") {
            o.force_rehash = true;
        } else if (a == L"--render-preview") {
            o.cli_mode = true;
            o.has_render_preview = true;
            if (!need_val(i, L"--render-preview", o.preview_png_path)) break;
        } else if (a == L"--dpi") {
            std::wstring v;
            if (!need_val(i, L"--dpi", v)) break;
            if (!parse_strict_int(v, 96, 288, o.preview_dpi)) {
                o.parse_error = L"DPI 必须在 96..288 之间: " + v;
                break;
            }
        } else if (a == L"--preview-tab") {
            std::wstring v;
            if (!need_val(i, L"--preview-tab", v)) break;
            if (!parse_strict_int(v, 0, 3, o.preview_tab)) {
                o.parse_error = L"preview-tab 必须是 0..3";
                break;
            }
        } else if (a == L"--preview-subtab") {
            std::wstring v;
            if (!need_val(i, L"--preview-subtab", v)) break;
            if (!parse_strict_int(v, 0, 2, o.preview_subtab)) {
                o.parse_error = L"preview-subtab 必须是 0, 1 或 2";
                break;
            }
        } else if (a == L"--preview-state") {
            if (!need_val(i, L"--preview-state", o.preview_state)) break;
        } else if (a == L"--preset") {
            std::wstring v;
            if (!need_val(i, L"--preset", v)) break;
            if (!ll::try_parse_preset(ll::wide_to_utf8(v), o.preset)) {
                o.parse_error = L"无效预设档位: " + v + L"（可选: text, vision, auto）";
                break;
            }
            o.has_preset = true;
        } else if (a == L"--model") {
            if (!need_val(i, L"--model", o.model_path)) break;
            o.has_model = true;
        } else if (a == L"--mmproj") {
            if (!need_val(i, L"--mmproj", o.mmproj_path)) break;
            o.has_mmproj = true;
            if (ll::to_lower_wide(o.mmproj_path) == L"none") o.mmproj_path.clear();
        } else if (a == L"--runtime") {
            if (!need_val(i, L"--runtime", o.runtime_dir)) break;
            o.has_runtime = true;
        } else if (a == L"--config") {
            std::wstring v;
            if (!need_val(i, L"--config", v)) break;
            o.has_config_override = true;
            o.config_path = v;
        } else if (a == L"--host") {
            if (!need_val(i, L"--host", o.host)) break;
            o.has_host = true;
        } else if (a == L"--port") {
            std::wstring v;
            if (!need_val(i, L"--port", v)) break;
            if (!parse_strict_int(v, 1024, 65535, o.port)) {
                o.parse_error = L"端口必须是 1024..65535 的整数: " + v;
                break;
            }
            o.has_port = true;
        } else if (a == L"--no-auto-port") {
            o.no_auto_port = true;
        } else if (a == L"--ctx") {
            std::wstring v;
            if (!need_val(i, L"--ctx", v)) break;
            if (!parse_strict_int(v, 512, 1048576, o.ctx_size)) {
                o.parse_error = L"上下文长度必须是 512..1048576 的整数: " + v;
                break;
            }
            o.has_ctx = true;
        } else if (a == L"--alias") {
            if (!need_val(i, L"--alias", o.alias)) break;
            o.has_alias = true;
        } else if (a == L"--mtp") {
            std::wstring v;
            if (!need_val(i, L"--mtp", v)) break;
            if (!ll::try_parse_trimode(ll::wide_to_utf8(v), o.mtp)) {
                o.parse_error = L"无效 --mtp 值: " + v + L"（可选: auto, on, off）";
                break;
            }
            o.has_mtp = true;
        } else if (a == L"--webui") {
            std::wstring v;
            if (!need_val(i, L"--webui", v)) break;
            const auto vl = ll::to_lower_wide(v);
            if (vl == L"on" || vl == L"1" || vl == L"true") o.webui = true;
            else if (vl == L"off" || vl == L"0" || vl == L"false") o.webui = false;
            else {
                o.parse_error = L"无效 --webui 值: " + v + L"（可选: on, off）";
                break;
            }
            o.has_webui = true;
        } else if (a == L"--no-backend-sampling-off") {
            o.no_backend_sampling_off = true;
        } else if (a == L"--no-rank") {
            o.no_rank = true;
        } else if (a == L"--no-trim") {
            o.no_trim = true;
        } else if (a == L"--reserve-cpus") {
            std::wstring v;
            if (!need_val(i, L"--reserve-cpus", v)) break;
            if (!parse_strict_int(v, 0, 8, o.reserve_cpus)) {
                o.parse_error = L"--reserve-cpus 必须是 0..8 的整数: " + v;
                break;
            }
            o.has_reserve_cpus = true;
        } else {
            o.cli_mode = true;
            o.parse_error = L"未知参数: " + a + L"（使用 --help 查看帮助）";
            break;
        }
    }
    return o;
}

void apply_overrides(const CliOptions& o, ll::LauncherConfig& cfg) {
    if (o.has_preset) cfg.preset = o.preset;
    if (o.has_model) {
        cfg.model_path = o.model_path;
        if (!o.has_mmproj && !ll::model_matches_open_qwen4_rank(o.model_path)) {
            cfg.mmproj_path.clear();
            cfg.mmproj_explicit = false;
        }
    }
    if (o.has_mmproj) {
        cfg.mmproj_path = o.mmproj_path;
        cfg.mmproj_explicit = true;
    }
    if (o.has_runtime) cfg.runtime_dir = o.runtime_dir;
    if (o.has_host) cfg.host = o.host;
    if (o.has_port) cfg.port = o.port;
    if (o.no_auto_port) cfg.auto_port_increment = false;
    if (o.has_ctx) cfg.ctx_size = o.ctx_size;
    if (o.has_alias) cfg.alias = o.alias;
    if (o.has_mtp) cfg.mtp_mode = o.mtp;
    if (o.has_webui) cfg.enable_webui = o.webui;
    if (o.no_backend_sampling_off) cfg.no_spec_draft_backend_sampling = false;
    if (o.no_rank) cfg.use_rank_profile = false;
    if (o.no_trim) cfg.enable_trim_own = false;
    if (o.has_reserve_cpus) cfg.reserve_desktop_threads = o.reserve_cpus;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nCmdShow) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    CliOptions opts = argv ? parse_cli(argc, argv) : CliOptions{};
    if (argv) LocalFree(argv);

    const fs::path cfg_path = opts.has_config_override ? opts.config_path : ll::default_config_path();
    ll::LauncherConfig cfg;
    const ll::ConfigLoadResult cfg_res = ll::load_config_safe(cfg_path, cfg);
    apply_overrides(opts, cfg);

    if (opts.cli_mode || !opts.parse_error.empty()) {
        init_cli_output();
        if (!opts.parse_error.empty()) {
            write_cli_line(L"[ERR] " + opts.parse_error);
            if (g_attached_console && g_console_out != INVALID_HANDLE_VALUE) CloseHandle(g_console_out);
            return 2;
        }
        if (opts.show_help) {
            print_help();
            if (g_attached_console && g_console_out != INVALID_HANDLE_VALUE) CloseHandle(g_console_out);
            return 0;
        }
        if (opts.has_render_preview) {
            std::wstring err;
            const bool ok = ll::render_ui_preview_png(
                opts.preview_png_path, cfg, opts.preview_dpi, opts.preview_tab,
                opts.preview_subtab, opts.preview_state, err);
            if (!ok) write_cli_line(L"[ERR] " + err);
            else write_cli_line(L"[OK] rendered " + opts.preview_png_path);
            if (g_attached_console && g_console_out != INVALID_HANDLE_VALUE) CloseHandle(g_console_out);
            return ok ? 0 : 1;
        }
        if (opts.status_only || opts.dry_run) {
            if (!cfg_res.warning.empty() && !opts.json_out) {
                write_cli_line(L"[WARN] " + cfg_res.warning);
            }
            const ll::LaunchPlan plan = ll::build_launch_plan(cfg, opts.force_rehash);
            if (opts.json_out || opts.status_only) {
                ll::Json j = plan.to_json();
                if (!cfg_res.warning.empty()) j.set("config_warning", ll::wide_to_utf8(cfg_res.warning));
                write_cli_utf8(j.dump(2));
            } else {
                write_cli_utf8(ll::wide_to_utf8(plan.format_text_report()));
            }
            if (g_attached_console && g_console_out != INVALID_HANDLE_VALUE) CloseHandle(g_console_out);
            return opts.status_only ? 0 : (plan.can_launch ? 0 : 1);
        }
        if (opts.headless) {
            if (!cfg_res.warning.empty()) write_cli_line(L"[WARN] " + cfg_res.warning);
            const ll::LaunchPlan plan = ll::build_launch_plan(cfg, true);
            write_cli_utf8(ll::wide_to_utf8(plan.format_text_report()));
            if (!plan.can_launch) {
                if (g_attached_console && g_console_out != INVALID_HANDLE_VALUE) CloseHandle(g_console_out);
                return 1;
            }
            SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
            ll::ServerHost host;
            ll::HostCallbacks cb;
            cb.on_log = [](const std::wstring& line) { write_cli_line(line); };
            host.set_callbacks(std::move(cb));

            std::wstring start_err;
            if (!host.start(plan, cfg, start_err)) {
                write_cli_line(L"[ERR] " + start_err);
                if (g_attached_console && g_console_out != INVALID_HANDLE_VALUE) CloseHandle(g_console_out);
                return 1;
            }
            write_cli_line(L"[INFO] 按 Ctrl+C 停止服务。");
            while (!g_headless_stop.load()) {
                const auto st = host.status();
                if (st.state == ll::ServerState::Error || st.state == ll::ServerState::Stopped) break;
                Sleep(250);
            }
            host.stop(true);
            if (g_attached_console && g_console_out != INVALID_HANDLE_VALUE) CloseHandle(g_console_out);
            return 0;
        }
    }

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\LocalLLM_Launcher_GUI_SingleInstance");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(ll::kMainWindowClass, nullptr);
        if (existing) {
            ShowWindow(existing, SW_RESTORE);
            SetForegroundWindow(existing);
        }
        CloseHandle(mutex);
        return 0;
    }

    const int rc = ll::run_gui(hInst, cfg_path, std::move(cfg), cfg_res.warning, nCmdShow);
    if (mutex) {
        ReleaseMutex(mutex);
        CloseHandle(mutex);
    }
    return rc;
}
