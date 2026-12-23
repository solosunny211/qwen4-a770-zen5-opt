#include "../src/config.hpp"
#include "../src/json.hpp"
#include "../src/launch_plan.hpp"
#include "../src/server_host.hpp"
#include "../src/sysinfo.hpp"
#include "../src/utf.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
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

static bool near_eq(double a, double b, double eps = 1e-3) {
    return std::fabs(a - b) < eps;
}

int main() {
    // 1. JSON parse & dump round-trip (including Unicode & escapes)
    {
        Json obj = Json::object();
        obj.set("name", std::string("Qwen4-35B \xE4\xB8\xAD\xE6\x96\x87"));
        obj.set("port", 8080);
        obj.set("ok", true);
        obj.set("ratio", 1.5);
        obj.set("path", std::string("F:\\LocalLLM\\models\\test.gguf"));
        Json arr = Json::array();
        arr.push_back(14);
        arr.push_back(15);
        obj.set("desktop_ids", std::move(arr));

        const std::string dumped = obj.dump(2);
        Json parsed;
        std::string err;
        expect(Json::parse(dumped, parsed, &err), "json round-trip parse");
        expect(parsed.get_int("port") == 8080, "json int");
        expect(parsed.get_bool("ok") == true, "json bool");
        expect(near_eq(parsed.get_double("ratio"), 1.5), "json double");
        expect(parsed.get_string("path") == "F:\\LocalLLM\\models\\test.gguf", "json backslash");
        expect(parsed.get_string("name") == "Qwen4-35B \xE4\xB8\xAD\xE6\x96\x87", "json utf8");
        Json bad;
        expect(!Json::parse("{unterminated", bad, &err), "json rejects invalid input");
    }

    // 2. Strict enum parsing (no silent fallbacks on CLI typos)
    {
        PresetMode p{};
        expect(try_parse_preset("text", p) && p == PresetMode::TextFast, "parse text");
        expect(try_parse_preset("vision", p) && p == PresetMode::Vision, "parse vision");
        expect(try_parse_preset("auto", p) && p == PresetMode::Auto, "parse auto");
        expect(!try_parse_preset("bogus", p), "reject bogus preset");
        TriMode m{};
        expect(try_parse_trimode("auto", m) && m == TriMode::Auto, "parse mtp auto");
        expect(try_parse_trimode("on", m) && m == TriMode::On, "parse mtp on");
        expect(try_parse_trimode("off", m) && m == TriMode::Off, "parse mtp off");
        expect(!try_parse_trimode("maybe", m), "reject bogus mtp");
    }

    // 3. Win32 command-line quoting
    {
        expect(quote_win_arg(L"simple") == L"simple", "quote plain");
        expect(quote_win_arg(L"") == L"\"\"", "quote empty");
        expect(quote_win_arg(L"a b c") == L"\"a b c\"", "quote spaces");
        expect(quote_win_arg(L"F:\\dir with space\\") == L"\"F:\\dir with space\\\\\"", "quote trailing backslash");
        expect(quote_win_arg(L"say \"hi\"") == L"\"say \\\"hi\\\"\"", "quote inner quotes");
    }

    // 4. CPU topology affinity math (Ryzen 7 9700X 8C/16T SMT -> 0x3fff, reserved 0xc000 / {14, 15})
    {
        std::vector<uint64_t> zen5_cores = {0x3, 0xc, 0x30, 0xc0, 0x300, 0xc00, 0x3000, 0xc000};
        auto plan = plan_cpu_affinity_from_cores(zen5_cores, 0xffff, 0xffff, 1);
        expect(plan.ok && plan.exact_smt_reserve && plan.inference_mask == 0x3fff &&
               plan.desktop_mask == 0xc000 && plan.inference_threads == 14, "9700X affinity plan");
        expect(plan.desktop_cpu_ids.size() == 2 && plan.desktop_cpu_ids[0] == 14 && plan.desktop_cpu_ids[1] == 15,
               "9700X reserved ids 14,15");
        std::vector<uint64_t> nonsmt = {0x1, 0x2, 0x4, 0x8, 0x10, 0x20, 0x40, 0x80};
        auto p2 = plan_cpu_affinity_from_cores(nonsmt, 0xff, 0xff, 1);
        expect(p2.ok && p2.inference_mask == 0x3f && p2.inference_threads == 6, "8C/8T reserves 2 cores");
        std::vector<uint64_t> tiny = {0x1, 0x2};
        auto p3 = plan_cpu_affinity_from_cores(tiny, 0x3, 0x3, 1, 2);
        expect(p3.ok && p3.inference_mask == 0x1 && p3.inference_threads == 1 && p3.desktop_mask == 0x2, "2T safe clamp leaves 1T inference + 1T desktop");
        auto p4 = plan_cpu_affinity_from_cores(zen5_cores, 0xffff, 0xffff, 2);
        expect(!p4.ok && p4.inference_mask == 0xffff, "multi-group fallback");

        // Dynamic reserve_desktop_threads on 9700X (0, 1, 2, 4)
        auto r0 = plan_cpu_affinity_from_cores(zen5_cores, 0xffff, 0xffff, 1, 0);
        expect(r0.ok && r0.inference_mask == 0xffff && r0.inference_threads == 16 && r0.desktop_cpu_ids.empty(),
               "9700X reserve=0 uses all 16T");
        auto r1 = plan_cpu_affinity_from_cores(zen5_cores, 0xffff, 0xffff, 1, 1);
        expect(r1.ok && r1.inference_mask == 0x7fff && r1.inference_threads == 15 && r1.desktop_cpu_ids.size() == 1,
               "9700X reserve=1 leaves CPU 15");
        auto r4 = plan_cpu_affinity_from_cores(zen5_cores, 0xffff, 0xffff, 1, 4);
        expect(r4.ok && r4.inference_mask == 0x0fff && r4.inference_threads == 12 && r4.desktop_cpu_ids.size() == 4,
               "9700X reserve=4 leaves CPUs 12..15");

        // Dynamic 12C/24T host (reserve=2 -> 22T, leaves 22,23)
        std::vector<uint64_t> c12;
        for (int i = 0; i < 12; ++i) c12.push_back(3ull << (i * 2));
        auto p12 = plan_cpu_affinity_from_cores(c12, (1ull << 24) - 1, (1ull << 24) - 1, 1, 2);
        expect(p12.ok && p12.inference_threads == 22 && p12.desktop_cpu_ids.size() == 2 &&
               p12.desktop_cpu_ids[0] == 22 && p12.desktop_cpu_ids[1] == 23, "12C/24T dynamic reserve=2");

        // Dynamic 6C/12T host (reserve=2 -> 10T, leaves 10,11)
        std::vector<uint64_t> c6;
        for (int i = 0; i < 6; ++i) c6.push_back(3ull << (i * 2));
        auto p6 = plan_cpu_affinity_from_cores(c6, (1ull << 12) - 1, (1ull << 12) - 1, 1, 2);
        expect(p6.ok && p6.inference_threads == 10 && p6.desktop_mask == 0xc00ull, "6C/12T dynamic reserve=2");
    }

    // 5. Atomic config save + corrupted config backup-and-fallback
    {
        const fs::path tmp_dir = exe_dir() / L"test_tmp_cfg";
        std::error_code ec;
        fs::remove_all(tmp_dir, ec);
        fs::create_directories(tmp_dir, ec);
        const fs::path cfg_p = tmp_dir / L"launcher-config.json";

        LauncherConfig c;
        c.port = 9091;
        c.preset = PresetMode::Vision;
        c.mtp_mode = TriMode::Auto;
        c.moe_cache_cpu_share = L"not_a_number";
        std::string err;
        expect(save_config(cfg_p, c, &err), "atomic save config");
        LauncherConfig loaded;
        auto res = load_config_safe(cfg_p, loaded);
        expect(res.ok && res.existed && !res.corrupted_backed_up, "load valid config");
        expect(loaded.port == 9091 && loaded.preset == PresetMode::Vision &&
               loaded.mtp_mode == TriMode::Auto && loaded.moe_cache_cpu_share == L"1.0",
               "config preserves auto mtp and sanitizes cpu_share");

        // Corrupt JSON -> should back up to .bak and restore defaults
        write_utf8_file(cfg_p, "{corrupted json!!!", &err);
        LauncherConfig recovered;
        auto res2 = load_config_safe(cfg_p, recovered);
        expect(!res2.ok && res2.corrupted_backed_up && !res2.warning.empty(), "corrupted config backed up");
        expect(recovered.port == 8080 && recovered.preset == PresetMode::TextFast, "corrupted config restored defaults");
        expect(fs::is_regular_file(tmp_dir / L"launcher-config.json.bak", ec), ".bak file exists");

        // Log rotation keeps newest 3 files
        const fs::path ldir = tmp_dir / L"logs";
        fs::create_directories(ldir, ec);
        for (int i = 0; i < 6; ++i) {
            write_utf8_file(ldir / (L"server_2026010" + std::to_wstring(i) + L"_000000.log"), "ok", &err);
            Sleep(15);
        }
        ServerHost::rotate_old_logs(ldir, 3);
        int left = 0;
        for (const auto& e : fs::directory_iterator(ldir, ec)) { (void)e; ++left; }
        expect(left == 3, "log rotation keeps 3 newest");

        fs::remove_all(tmp_dir, ec);
    }

    // 6. Fatal & port-bind log classifiers + Prometheus /metrics parser
    {
        expect(ServerHost::is_fatal_log_line("error: failed to load model 'x.gguf'"), "detect failed to load");
        expect(ServerHost::is_fatal_log_line("vk::OutOfDeviceMemory"), "detect OOM");
        expect(ServerHost::is_port_bind_error_line("couldn't bind HTTP server socket"), "detect port bind error");
        expect(!ServerHost::is_fatal_log_line("main: model loaded"), "ignore benign log");

        const std::string m1 =
            "llamacpp:prompt_tokens_total 58\n"
            "llamacpp:prompt_seconds_total 0.545\n"
            "llamacpp:tokens_predicted_total 192\n"
            "llamacpp:tokens_predicted_seconds_total 4.759\n"
            "llamacpp:spec_decode_num_draft_tokens_total 115\n"
            "llamacpp:spec_decode_num_accepted_tokens_total 76\n";
        auto s1 = ServerHost::parse_prometheus_metrics(m1, nullptr);
        expect(s1.valid && near_eq(s1.avg_decode_tps, 192.0 / 4.759, 0.05), "metrics avg tps");
        expect(s1.has_mtp_stats && near_eq(s1.mtp_accept_pct, 100.0 * 76.0 / 115.0, 0.1), "metrics mtp pct");
        const std::string m2 =
            "llamacpp:prompt_tokens_total 143\n"
            "llamacpp:prompt_seconds_total 1.294\n"
            "llamacpp:tokens_predicted_total 384\n"
            "llamacpp:tokens_predicted_seconds_total 8.759\n"
            "llamacpp:spec_decode_num_draft_tokens_total 215\n"
            "llamacpp:spec_decode_num_accepted_tokens_total 167\n";
        auto s2 = ServerHost::parse_prometheus_metrics(m2, &s1);
        expect(near_eq(s2.last_decode_tps, 192.0 / 4.0, 0.1), "metrics delta tps");
    }

    // 7. SHA-256 cache hit verification (on small rank.csv)
    {
        std::string h1, h2;
        std::wstring err;
        bool c1 = false, c2 = false;
        expect(sha256_file(kDefaultRankCsvPath, h1, &err, true, &c1) && !c1, "rank.csv fresh hash");
        expect(sha256_file(kDefaultRankCsvPath, h2, &err, false, &c2) && c2 && h1 == h2, "rank.csv cache hit");
        expect(to_lower_ascii(h1) == to_lower_ascii(kExpectedRankCsvSha256), "rank.csv expected sha256");
    }

    // 8. Model matching, shard total size, and mmproj-as-main rejection
    {
        expect(model_matches_open_qwen4_rank(kDefaultModelPath), "matches OpenUncensored Qwen4");
        const wchar_t* sc117 = L"F:\\LocalLLM\\models\\SC117-Qwen4-35B-A3B-abliterated-UD-Q4_K_M\\Qwen4-35B-A3B-abliterated-UD-Q4_K_M-00001-of-00002.gguf";
        expect(!model_matches_open_qwen4_rank(sc117), "does not match SC117");
        int shards = 0;
        const uint64_t total_sz = compute_model_total_bytes(sc117, shards);
        expect(shards == 2 && total_sz > 32ull * 1024ull * 1024ull * 1024ull, "SC117 sums both shards >32 GiB");

        LauncherConfig bad_m;
        bad_m.model_path = kDefaultMmprojPath;
        auto bad_p = build_launch_plan(bad_m);
        expect(!bad_p.can_launch, "blocks mmproj selected as main model");
    }

    // 9. Preset invariants & child env block isolation
    {
        auto has_arg = [](const LaunchPlan& p, const std::wstring& k) {
            for (const auto& a : p.args) if (a == k) return true;
            return false;
        };
        auto get_arg_val = [](const LaunchPlan& p, const std::wstring& k) -> std::wstring {
            for (size_t i = 0; i + 1 < p.args.size(); ++i) if (p.args[i] == k) return p.args[i + 1];
            return {};
        };
        auto get_env_val = [](const LaunchPlan& p, const std::wstring& k) -> std::wstring {
            for (const auto& [ek, ev] : p.env) if (ek == k) return ev;
            return {};
        };

        LauncherConfig c_text;
        auto p_text = build_launch_plan(c_text);
        expect(get_arg_val(p_text, L"--moe-cache-mib") == L"3768" && has_arg(p_text, L"--no-mmproj-offload"),
               "text preset 3768 + no-mmproj-offload");
        expect(!get_env_val(p_text, L"LLAMA_MOE_CACHE_PROFILE").empty(), "text enables rank.csv");

        LauncherConfig c_vis = c_text;
        c_vis.preset = PresetMode::Vision;
        auto p_vis = build_launch_plan(c_vis);
        expect(get_arg_val(p_vis, L"--moe-cache-mib") == L"3000" && !has_arg(p_vis, L"--no-mmproj-offload"),
               "vision preset 3000 without no-mmproj-offload");

        LauncherConfig c_auto = c_text;
        c_auto.preset = PresetMode::Auto;
        c_auto.model_path = L"F:\\LocalLLM\\models\\SC117-Qwen4-35B-A3B-abliterated-UD-Q4_K_M\\Qwen4-35B-A3B-abliterated-UD-Q4_K_M-00001-of-00002.gguf";
        c_auto.mmproj_path.clear();
        auto p_auto = build_launch_plan(c_auto);
        expect(!has_arg(p_auto, L"--n-cpu-moe") && get_env_val(p_auto, L"LLAMA_MOE_CACHE_PROFILE").empty(),
               "auto drops n-cpu-moe and rank.csv");

        SetEnvironmentVariableW(L"LLAMA_MOE_DEVICE_DOWN", L"1");
        SetEnvironmentVariableW(L"GGML_VK_R8_STATS", L"1");
        auto block = build_child_env_block(p_text);
        bool saw_pre = false, saw_down = false, saw_stats = false;
        for (size_t i = 0; i < block.size() && block[i] != L'\0';) {
            std::wstring entry(&block[i]);
            i += entry.size() + 1;
            if (entry == L"GGML_VK_MOE_PRERECORD=1") saw_pre = true;
            if (entry.starts_with(L"LLAMA_MOE_DEVICE_DOWN=")) saw_down = true;
            if (entry.starts_with(L"GGML_VK_R8_STATS=")) saw_stats = true;
        }
        expect(saw_pre && !saw_down && !saw_stats, "env block overrides & strips kill-switches");

        // 10. API credentials & Agent recommended parameter templates
        const std::wstring creds = p_text.format_api_credentials_text(L"qwen4-local");
        expect(creds.find(L"Base URL:") != std::wstring::npos &&
               creds.find(L"Model ID: qwen4-local") != std::wstring::npos &&
               creds.find(L"API Key:") != std::wstring::npos &&
               creds.find(L"sk-local") != std::wstring::npos,
               "api credentials 3-tuple text");

        const std::wstring coding_json_w = p_text.format_agent_params_json(L"qwen4-local", 65536, true, true);
        Json cj;
        std::string jerr;
        expect(Json::parse(wide_to_utf8(coding_json_w), cj, &jerr), "coding agent json parses");
        expect(cj.get_string("model") == "qwen4-local" &&
               cj.get_int("context_window") == 65536 &&
               cj.get_bool("parallel_tool_calls") == false &&
               cj.get_string("reasoning") == "on",
               "coding agent json fields");

        const std::wstring chat_json_w = p_text.format_agent_params_json(L"qwen4", 131072, false, false);
        Json chj;
        expect(Json::parse(wide_to_utf8(chat_json_w), chj, &jerr), "chat agent json parses");
        expect(near_eq(chj.get_double("temperature"), 0.7) &&
               chj.get_string("reasoning") == "off",
               "chat agent json fields");

        const std::wstring curl_s = p_text.format_curl_example(L"qwen4-local");
        const std::wstring py_s = p_text.format_python_example(L"qwen4-local");
        expect(curl_s.find(L"/v1/chat/completions") != std::wstring::npos &&
               curl_s.find(L"Bearer sk-local") != std::wstring::npos &&
               curl_s.find(L"qwen4-local") != std::wstring::npos,
               "curl example contains endpoint/key/model");
        expect(py_s.find(L"from openai import OpenAI") != std::wstring::npos &&
               py_s.find(L"parallel_tool_calls=False") != std::wstring::npos,
               "python example valid");

        // 11. External system dependency check (VC++ x64 + vulkan-1.dll)
        const fs::path dep_tmp = exe_dir() / L"test_tmp_deps";
        std::error_code ec;
        fs::remove_all(dep_tmp, ec);
        fs::create_directories(dep_tmp, ec);
        auto d_empty = check_external_deps_in_dirs(dep_tmp, {}, false);
        expect(!d_empty.ok && d_empty.missing_vcredist.size() == 4 && d_empty.missing_vulkan,
               "detects all missing external runtime deps");
        std::string derr;
        write_utf8_file(dep_tmp / L"MSVCP140.dll", "x", &derr);
        write_utf8_file(dep_tmp / L"VCRUNTIME140.dll", "x", &derr);
        write_utf8_file(dep_tmp / L"VCRUNTIME140_1.dll", "x", &derr);
        auto d_part = check_external_deps_in_dirs(dep_tmp, {}, false);
        expect(!d_part.ok && d_part.missing_vcredist.size() == 1 &&
               d_part.missing_vcredist[0] == L"VCOMP140.DLL" && d_part.missing_vulkan &&
               d_part.summary.find(L"VCOMP140.DLL") != std::wstring::npos &&
               d_part.summary.find(L"vulkan-1.dll") != std::wstring::npos,
               "detects partial missing external deps with clear summary");
        fs::remove_all(dep_tmp, ec);
        auto d_host = check_external_runtime_deps(L"");
        expect(d_host.ok, "host has VC++ x64 and vulkan-1.dll");
    }

    std::cout << "Core unit tests passed: " << g_pass << ", failed: " << g_fail << "\n";
    return g_fail == 0 ? 0 : 1;
}
