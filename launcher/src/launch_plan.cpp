#include "launch_plan.hpp"

#include "bundle.hpp"
#include "utf.hpp"

#include <algorithm>
#include <map>
#include <system_error>

namespace ll {

namespace fs = std::filesystem;

namespace {

struct WideCiLess {
    bool operator()(const std::wstring& a, const std::wstring& b) const {
        return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()),
                                    b.c_str(), static_cast<int>(b.size()), TRUE) == CSTR_LESS_THAN;
    }
};

void add_check(LaunchPlan& p, CheckLevel lvl, std::wstring name, std::wstring detail) {
    if (lvl == CheckLevel::Error) {
        ++p.error_count;
        p.can_launch = false;
    } else if (lvl == CheckLevel::Warn) {
        ++p.warning_count;
    }
    p.checks.push_back(CheckItem{lvl, std::move(name), std::move(detail)});
}

const wchar_t* level_tag(CheckLevel lvl) {
    switch (lvl) {
    case CheckLevel::Ok: return L"[OK]  ";
    case CheckLevel::Warn: return L"[WARN]";
    case CheckLevel::Error: return L"[ERR] ";
    }
    return L"[?]   ";
}

std::string level_str(CheckLevel lvl) {
    switch (lvl) {
    case CheckLevel::Ok: return "ok";
    case CheckLevel::Warn: return "warn";
    case CheckLevel::Error: return "error";
    }
    return "unknown";
}

double expected_vram_peak_gib(const LaunchPlan& p) {
    if (p.preset == PresetMode::TextFast) return 13.89;
    if (p.preset == PresetMode::Vision) return 14.29;
    return 0.0;
}

} // namespace

LaunchPlan build_launch_plan(const LauncherConfig& cfg, bool force_rehash, uint32_t ignore_own_pid) {
    LaunchPlan p{};
    p.preset = cfg.preset;
    p.host = trim_wide(cfg.host).empty() ? L"127.0.0.1" : trim_wide(cfg.host);
    p.requested_port = std::clamp(cfg.port, 1024, 65535);
    p.effective_port = p.requested_port;
    p.webui_enabled = cfg.enable_webui;

    // 1. Resolve and verify runtime directory + DLL SHA-256
    std::wstring rt_warn;
    p.runtime_dir = resolve_runtime_dir(cfg, p.runtime_source, &rt_warn);
    p.server_exe = p.runtime_dir / L"llama-server.exe";

    std::error_code ec;
    if (!rt_warn.empty() || !fs::exists(p.runtime_dir, ec) || !fs::is_directory(p.runtime_dir, ec)) {
        add_check(p, CheckLevel::Error, L"运行库目录",
                  rt_warn.empty() ? (L"不存在: " + p.runtime_dir.wstring()) : rt_warn);
    } else {
        p.dlls = verify_runtime_bundle(p.runtime_dir, force_rehash);
        bool base_ok = false, vk_ok = false, srv_ok = false;
        for (const auto& d : p.dlls) {
            const std::wstring cache_note = d.from_cache ? L" [缓存]" : L"";
            if (d.filename == L"llama-server.exe") {
                srv_ok = d.exists;
                if (!d.exists) {
                    add_check(p, CheckLevel::Error, L"llama-server.exe", L"运行库目录缺少 llama-server.exe");
                } else if (d.hash_match) {
                    add_check(p, CheckLevel::Ok, L"llama-server.exe",
                              L"SHA-256 与 Round 8 FINAL 一致 (" + utf8_to_wide(d.actual_sha256.substr(0, 16)) + L"...)" + cache_note);
                } else {
                    add_check(p, CheckLevel::Warn, L"llama-server.exe",
                              L"哈希不同于 bench2 记录: " + utf8_to_wide(d.actual_sha256.substr(0, 16)) + L"..." + cache_note);
                }
            } else if (d.required_exact) {
                if (d.filename == L"ggml-base.dll") base_ok = d.exists && d.hash_match;
                if (d.filename == L"ggml-vulkan.dll") vk_ok = d.exists && d.hash_match;
                if (!d.exists) {
                    add_check(p, CheckLevel::Error, d.filename, L"文件缺失: " + d.full_path.wstring());
                } else if (!d.hash_match) {
                    add_check(p, CheckLevel::Error, d.filename,
                              L"SHA-256 不匹配！实际=" + utf8_to_wide(d.actual_sha256) +
                                  L" 预期=" + utf8_to_wide(d.expected_sha256));
                } else {
                    add_check(p, CheckLevel::Ok, d.filename,
                              L"Round 8 FINAL 校验通过 (" + utf8_to_wide(d.actual_sha256.substr(0, 16)) + L"...)" + cache_note);
                }
            } else if (d.exists) {
                add_check(p, d.hash_match ? CheckLevel::Ok : CheckLevel::Warn, d.filename,
                          (d.hash_match ? L"哈希一致 (" : L"哈希不同 (") +
                              utf8_to_wide(d.actual_sha256.substr(0, 16)) + L"...)" + cache_note);
            }
        }
        if (base_ok && vk_ok && srv_ok) {
            add_check(p, CheckLevel::Ok, L"运行库来源", p.runtime_source + L" -> " + p.runtime_dir.wstring());
        }
    }

    // 1b. Check external system runtime dependencies (VC++ x64 redistributable + vulkan-1.dll)
    p.external_deps = check_external_runtime_deps(p.runtime_dir);
    add_check(p, p.external_deps.ok ? CheckLevel::Ok : CheckLevel::Error,
              L"外部系统依赖", p.external_deps.summary);

    // 2. CPU topology & affinity plan (dynamic based on host topology & reserve_desktop_threads)
    p.cpu = detect_cpu_topology(static_cast<uint32_t>(std::clamp(cfg.reserve_desktop_threads, 0, 8)));
    if (p.cpu.ok) {
        p.threads = std::max<uint32_t>(1u, p.cpu.inference_threads);
        const std::wstring detail =
            std::to_wstring(p.cpu.physical_cores) + L"C/" + std::to_wstring(p.cpu.logical_threads) +
            L"T | 推理掩码=" + format_hex_mask(p.cpu.inference_mask) +
            L" (" + std::to_wstring(p.threads) + L"T) | " +
            format_reserved_cpus_short(p.cpu) + L" (" +
            format_hex_mask(p.cpu.desktop_mask) + L")";
        add_check(p, CheckLevel::Ok, L"CPU 亲和性拓扑", detail);
    } else {
        p.threads = std::max<uint32_t>(1u, p.cpu.inference_threads ? p.cpu.inference_threads : 1u);
        add_check(p, CheckLevel::Warn, L"CPU 亲和性拓扑", p.cpu.error);
    }

    // 3. Existing llama-server.exe check (no game guard!)
    p.existing_servers = find_running_llama_servers(ignore_own_pid);
    if (!p.existing_servers.empty()) {
        std::wstring list;
        for (size_t i = 0; i < p.existing_servers.size(); ++i) {
            if (i) list += L"; ";
            list += L"PID=" + std::to_wstring(p.existing_servers[i].pid);
            if (!p.existing_servers[i].full_path.empty()) {
                list += L" (" + p.existing_servers[i].full_path + L")";
            }
        }
        add_check(p, CheckLevel::Error, L"重复实例检查",
                  L"检测到已有 llama-server.exe 运行中，禁止重复占卡启动: " + list);
    } else {
        add_check(p, CheckLevel::Ok, L"重复实例检查", L"未检测到残留 llama-server.exe");
    }

    // 4. Port check (with owner PID info + optional auto-increment)
    std::wstring port_err;
    if (is_tcp_port_available(p.host, p.requested_port, &port_err)) {
        add_check(p, CheckLevel::Ok, L"监听端口",
                  p.host + L":" + std::to_wstring(p.effective_port) + L" 空闲可用");
    } else if (cfg.auto_port_increment) {
        const int free_port = find_available_port(p.host, p.requested_port + 1, 32);
        if (free_port > 0) {
            p.effective_port = free_port;
            p.port_incremented = true;
            add_check(p, CheckLevel::Warn, L"监听端口",
                      std::to_wstring(p.requested_port) + L" " + port_err + L"，已自动递增至 " + std::to_wstring(free_port));
        } else {
            add_check(p, CheckLevel::Error, L"监听端口",
                      std::to_wstring(p.requested_port) + L" 至 " + std::to_wstring(p.requested_port + 32) +
                          L" 均不可用 (" + port_err + L")");
        }
    } else {
        add_check(p, CheckLevel::Error, L"监听端口",
                  p.host + L":" + std::to_wstring(p.requested_port) + L" 冲突: " + port_err);
    }

    // 5. Model & GGUF metadata inspection
    p.model_path = fs::path(cfg.model_path);
    p.model_short_name = p.model_path.stem().wstring();
    if (!cfg.model_path.empty()) {
        const fs::path models_root(cfg.models_dir);
        if (!models_root.empty() && p.model_path.parent_path() != models_root &&
            to_lower_wide(p.model_path.parent_path().parent_path().wstring()) ==
                to_lower_wide(models_root.wstring())) {
            p.model_short_name = p.model_path.parent_path().filename().wstring();
        }
    }
    if (cfg.model_path.empty() || !fs::is_regular_file(p.model_path, ec)) {
        add_check(p, CheckLevel::Error, L"主模型文件", L"不存在: " + cfg.model_path);
    } else if (is_mmproj_filename(to_lower_wide(p.model_path.filename().wstring()))) {
        add_check(p, CheckLevel::Error, L"主模型文件",
                  L"所选文件是视觉投影 (mmproj)，不能作为主模型加载: " + p.model_path.filename().wstring());
    } else {
        p.model_total_bytes = compute_model_total_bytes(p.model_path, p.model_shard_count);
        p.gguf = read_gguf_header(p.model_path);
        std::wstring detail = p.model_path.filename().wstring() + L" (" +
                              utf8_to_wide(format_double(static_cast<double>(p.model_total_bytes) / (1024.0 * 1024.0 * 1024.0), 2)) +
                              L" GiB" + (p.model_shard_count > 1 ? (L" / " + std::to_wstring(p.model_shard_count) + L"分片") : L"") +
                              L")";
        if (p.gguf.parsed) {
            detail += L" | arch=" + utf8_to_wide(p.gguf.architecture);
            if (p.gguf.is_moe()) {
                detail += L" MoE(" + std::to_wstring(p.gguf.expert_count) + L"e/" +
                          std::to_wstring(p.gguf.expert_used_count) + L")";
            } else {
                detail += L" Dense";
            }
            if (p.gguf.has_mtp()) detail += L" nextn=" + std::to_wstring(p.gguf.nextn_predict_layers);
        } else {
            add_check(p, CheckLevel::Warn, L"GGUF 文件头", L"未能解析元数据，将按扩展名/预设参数尝试加载");
        }
        add_check(p, CheckLevel::Ok, L"主模型文件", detail);
    }

    // 6. mmproj attachment logic
    if (!cfg.mmproj_path.empty()) {
        const fs::path mp(cfg.mmproj_path);
        if (fs::is_regular_file(mp, ec)) {
            p.mmproj_path = mp;
            p.mmproj_attached = true;
            p.mmproj_cpu_only = (cfg.preset == PresetMode::TextFast);
            add_check(p, CheckLevel::Ok, L"视觉投影 (mmproj)",
                      mp.filename().wstring() + (p.mmproj_cpu_only ? L" [留在 CPU 省显存]" : L" [GPU 加速]"));
        } else if (cfg.preset == PresetMode::Vision) {
            add_check(p, CheckLevel::Warn, L"视觉投影 (mmproj)",
                      L"视觉档未找到 mmproj 文件，将退回纯文本模式: " + cfg.mmproj_path);
        } else if (cfg.mmproj_explicit) {
            add_check(p, CheckLevel::Warn, L"视觉投影 (mmproj)", L"指定文件不存在，已自动忽略: " + cfg.mmproj_path);
        }
    } else if (cfg.preset == PresetMode::Vision) {
        add_check(p, CheckLevel::Warn, L"视觉投影 (mmproj)", L"视觉档未配置 mmproj，请确认模型是否带视觉投影");
    }

    // 7. System RAM & GPU VRAM advisory checks
    p.mem = query_system_memory();
    if (p.mem.ok) {
        const std::wstring ram_detail =
            L"物理可用 " + utf8_to_wide(format_double(p.mem.avail_ram_gib, 2)) + L" / " +
            utf8_to_wide(format_double(p.mem.total_ram_gib, 2)) + L" GiB | 提交可用 " +
            utf8_to_wide(format_double(p.mem.avail_commit_gib, 2)) + L" GiB";
        if (p.mem.avail_ram_gib < 4.0) {
            add_check(p, CheckLevel::Warn, L"系统内存余量", ram_detail + L" (偏紧，建议保留自动修剪工作集)");
        } else {
            add_check(p, CheckLevel::Ok, L"系统内存余量", ram_detail);
        }
    } else {
        add_check(p, CheckLevel::Warn, L"系统内存余量", L"GlobalMemoryStatusEx 查询失败");
    }

    p.gpu = query_best_gpu_memory();
    if (p.gpu.ok) {
        const double est = expected_vram_peak_gib(p);
        std::wstring gdetail = p.gpu.name + L" | 专用已用 " +
                               utf8_to_wide(format_double(p.gpu.dedicated_usage_gib, 2)) + L" / 预算 " +
                               utf8_to_wide(format_double(p.gpu.dedicated_budget_gib, 2)) + L" GiB (余量 " +
                               utf8_to_wide(format_double(p.gpu.dedicated_free_gib, 2)) + L" GiB)";
        if (est > 0.0 && p.gpu.dedicated_usage_gib + est > 15.81) {
            add_check(p, CheckLevel::Warn, L"独立显存余量",
                      gdetail + L"；当前占用叠加预计峰值 " + utf8_to_wide(format_double(est, 2)) +
                          L" GiB 接近 16 GiB 上限");
        } else {
            add_check(p, CheckLevel::Ok, L"独立显存余量", gdetail);
        }
    } else {
        add_check(p, CheckLevel::Warn, L"独立显存余量", L"DXGI 未获取到独显信息（不影响启动）");
    }

    // 8. Preset-specific MoE cache & static rank.csv decision (prefer embedded bundle rank.csv when available!)
    const bool model_matches_rank = model_matches_open_qwen4_rank(cfg.model_path);
    fs::path rank_path(cfg.rank_csv_path);
    if (has_embedded_bundle() &&
        (cfg.rank_csv_path.empty() ||
         normalize_path_lower(cfg.rank_csv_path) == normalize_path_lower(kDefaultRankCsvPath) ||
         !fs::is_regular_file(rank_path, ec))) {
        const auto bst = ensure_embedded_bundle_extracted(false);
        if (bst.extracted_ok && fs::is_regular_file(bst.rank_csv_path, ec)) {
            rank_path = bst.rank_csv_path;
        }
    }
    const bool rank_exists = !rank_path.empty() && fs::is_regular_file(rank_path, ec);

    if (cfg.preset == PresetMode::Auto) {
        p.use_moe_cache = false;
        p.use_rank_profile = false;
        p.rank_reason = L"通用自动模式，已自动关闭专属 rank.csv 与 --n-cpu-moe 30";
        add_check(p, CheckLevel::Ok, L"MoE 静态缓存", p.rank_reason);
    } else {
        p.use_moe_cache = true;
        p.moe_cache_mib = (cfg.preset == PresetMode::TextFast)
                              ? cfg.moe_cache_mib_text
                              : cfg.moe_cache_mib_vision;
        if (!cfg.use_rank_profile) {
            p.use_rank_profile = false;
            p.rank_reason = L"已手动关闭 rank.csv 静态热点表";
            add_check(p, CheckLevel::Ok, L"热点专家表", p.rank_reason);
        } else if (!model_matches_rank) {
            p.use_rank_profile = false;
            p.rank_reason = L"当前模型非 OpenUncensored Qwen4-35B-A3B，已自动关闭专属 rank.csv";
            add_check(p, CheckLevel::Warn, L"热点专家表", p.rank_reason);
        } else if (!rank_exists) {
            p.use_rank_profile = false;
            p.rank_reason = L"rank.csv 不存在，已自动关闭静态热点表: " + cfg.rank_csv_path;
            add_check(p, CheckLevel::Warn, L"热点专家表", p.rank_reason);
        } else {
            p.use_rank_profile = true;
            std::string rank_sha;
            std::wstring rank_err;
            bool cached = false;
            if (sha256_file(rank_path, rank_sha, &rank_err, force_rehash, &cached)) {
                const bool match = (to_lower_ascii(rank_sha) == to_lower_ascii(kExpectedRankCsvSha256));
                p.rank_reason = match ? L"已启用 OpenUncensored Qwen4-35B-A3B 专属 rank.csv (SHA-256 匹配)"
                                      : L"已启用 rank.csv (警告: SHA-256 与历史标定不同)";
                add_check(p, match ? CheckLevel::Ok : CheckLevel::Warn, L"热点专家表",
                          p.rank_reason + (cached ? L" [缓存]" : L"") + L" -> " + rank_path.wstring());
            } else {
                p.rank_reason = L"已启用 rank.csv";
                add_check(p, CheckLevel::Warn, L"热点专家表", L"无法计算 rank.csv 哈希: " + rank_err);
            }
        }
    }

    // 9. MTP decision
    if (cfg.mtp_mode == TriMode::On) {
        p.use_mtp = true;
        p.mtp_reason = L"强制开启 MTP=1";
    } else if (cfg.mtp_mode == TriMode::Off) {
        p.use_mtp = false;
        p.mtp_reason = L"已关闭 MTP";
    } else {
        if (p.gguf.parsed) {
            if (p.gguf.has_mtp()) {
                p.use_mtp = true;
                p.mtp_reason = L"GGUF 检测到 nextn_predict_layers=" +
                               std::to_wstring(p.gguf.nextn_predict_layers) + L"，自动启用 MTP=1";
            } else if (p.gguf.nextn_predict_layers == 0) {
                p.use_mtp = false;
                p.mtp_reason = L"GGUF 未包含 MTP 层，自动关闭 MTP";
            } else {
                p.use_mtp = (cfg.preset != PresetMode::Auto) ||
                            to_lower_wide(p.model_path.filename().wstring()).find(L"qwen4") != std::wstring::npos;
                p.mtp_reason = p.use_mtp ? L"模型系列默认启用 MTP=1" : L"未检测到 MTP 元数据，自动关闭";
            }
        } else {
            p.use_mtp = (cfg.preset != PresetMode::Auto);
            p.mtp_reason = p.use_mtp ? L"预设默认启用 MTP=1" : L"通用模式默认关闭 MTP";
        }
    }
    add_check(p, CheckLevel::Ok, L"MTP 投机解码", p.mtp_reason);

    // 10. Build exact command line matching Round 8 FINAL bench2/launch.json + prompt spec
    auto push_arg = [&](std::wstring a) { p.args.push_back(std::move(a)); };
    auto push_kv = [&](std::wstring k, std::wstring v) {
        p.args.push_back(std::move(k));
        p.args.push_back(std::move(v));
    };

    push_arg(p.server_exe.wstring());
    push_kv(L"--host", p.host);
    push_kv(L"--port", std::to_wstring(p.effective_port));
    if (!cfg.alias.empty()) push_kv(L"--alias", cfg.alias);
    push_kv(L"-m", p.model_path.wstring());
    if (p.mmproj_attached) push_kv(L"--mmproj", p.mmproj_path.wstring());

    push_kv(L"-ngl", L"99");
    push_kv(L"-c", std::to_wstring(cfg.ctx_size));
    push_kv(L"-t", std::to_wstring(p.threads));
    push_kv(L"-tb", std::to_wstring(p.threads));
    push_kv(L"--poll", std::to_wstring(cfg.poll));
    push_kv(L"--poll-batch", std::to_wstring(cfg.poll_batch));
    push_kv(L"-b", std::to_wstring(cfg.batch_size));
    push_kv(L"-ub", std::to_wstring(cfg.ubatch_size));
    push_kv(L"--parallel", std::to_wstring(cfg.parallel));
    push_kv(L"--flash-attn", L"on");
    push_kv(L"-ctk", L"q8_0");
    push_kv(L"-ctv", L"q8_0");
    push_arg(L"--no-op-offload");
    push_kv(L"--load-mode", L"mmap");
    push_kv(L"--lazy-mode", L"on");
    push_kv(L"--fit", L"off");
    push_arg(L"--jinja");
    push_kv(L"--reasoning", cfg.reasoning_on ? L"on" : L"off");
    push_arg(L"--no-warmup");
    if (!cfg.enable_webui) push_arg(L"--no-webui");

    if (p.use_mtp) {
        push_kv(L"--spec-type", L"draft-mtp");
        push_kv(L"--spec-draft-n-max", L"1");
        push_kv(L"--spec-draft-p-min", L"0");
        push_kv(L"-ctkd", L"q8_0");
        push_kv(L"-ctvd", L"q8_0");
        push_kv(L"--spec-draft-n-ubatch", std::to_wstring(cfg.spec_draft_n_ubatch));
        if (cfg.no_spec_draft_backend_sampling) push_arg(L"--no-spec-draft-backend-sampling");
    }

    push_kv(L"-lv", std::to_wstring(cfg.log_verbosity));
    if (p.use_moe_cache) {
        push_kv(L"--moe-cache-mib", std::to_wstring(p.moe_cache_mib));
        push_kv(L"--moe-cache-cpu-share", cfg.moe_cache_cpu_share.empty() ? L"1.0" : cfg.moe_cache_cpu_share);
    }
    push_arg(L"--metrics");
    push_kv(L"--threads-http", std::to_wstring(cfg.threads_http));
    if (p.use_moe_cache) push_kv(L"--n-cpu-moe", std::to_wstring(cfg.n_cpu_moe));
    if (p.mmproj_attached && p.mmproj_cpu_only) push_arg(L"--no-mmproj-offload");

    // 11. Build exact Round 8 FINAL environment variables
    auto set_env = [&](std::wstring k, std::wstring v) {
        p.env.emplace_back(std::move(k), std::move(v));
    };

    set_env(L"GGML_CPU_MMID_FAST_ALL_NEG", L"0");
    set_env(L"GGML_CPU_PROBE", L"0");
    set_env(L"GGML_E0_PROBE", L"0");
    set_env(L"GGML_VK_V1_NO_EMPTY_FENCE_SUBMIT", L"0");
    set_env(L"GGML_SCHED_DEDUP_PREFETCH_WAIT", L"0");
    set_env(L"GGML_LOGITS_HOOK", L"0");
    set_env(L"GGML_LOGITS_HOOK_TF", L"0");
    set_env(L"GGML_VK_REPLAY", L"0");
    set_env(L"GGML_VK_REPLAY_SHADOW", L"0");
    set_env(L"GGML_VK_REPLAY_VALIDATE", L"0");
    set_env(L"GGML_VK_REPLAY_STATS", L"0");
    set_env(L"GGML_VK_FORCE_STREAM_K", L"1");
    set_env(L"GGML_VK_FORCE_MAX_ALLOCATION_SIZE", L"268435456");
    set_env(L"GGML_VK_ENABLE_MEMORY_PRIORITY", L"1");
    set_env(L"GGML_SCHED_OVERLAP_GPU_CPU", L"1");
    if (p.use_rank_profile) {
        set_env(L"LLAMA_MOE_CACHE_STATIC_MAX_BATCH", std::to_wstring(cfg.static_max_batch));
        set_env(L"LLAMA_MOE_CACHE_PROFILE", rank_path.wstring());
    }
    set_env(L"GGML_VK_MOE_PRERECORD", L"1");
    set_env(L"GGML_VK_MOE_PRERECORD_STATS", L"0");
    set_env(L"GGML_VK_MOE_ASYNC_COLD", L"1");
    set_env(L"GGML_MOE_CPU_BUDGET", std::to_wstring(p.threads));

    p.unset_env_keys = {
        L"LLAMA_MOE_DEVICE_DOWN",
        L"GGML_MOE_CLOCK_MAP",
        L"GGML_VK_MOE_NO_XMX_SEM",
        L"GGML_VK_MOE_NO_RING",
        L"GGML_VK_MOE_OLD_LIMIT",
        L"GGML_VK_MOE_OLD_XMX",
        L"GGML_VK_MOE_NO_FUSE_PREFETCH",
        L"GGML_VK_MOE_NO_PRESUBMIT",
        L"GGML_VK_R8_NO_Q6K_FAST",
        L"GGML_VK_R8_NO_MMID_BATCH",
        L"GGML_VK_R8_NO_Q4K_SUB",
        L"GGML_VK_R8_NO_MOE_SUM",
        L"GGML_VK_R8_NO_RMS_VEC4",
        L"GGML_VK_R8_STATS",
    };
    if (!p.use_rank_profile) {
        p.unset_env_keys.push_back(L"LLAMA_MOE_CACHE_PROFILE");
        p.unset_env_keys.push_back(L"LLAMA_MOE_CACHE_STATIC_MAX_BATCH");
    }

    return p;
}

std::wstring LaunchPlan::command_line() const {
    std::wstring out;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i) out.push_back(L' ');
        out += quote_win_arg(args[i]);
    }
    return out;
}

std::wstring LaunchPlan::api_base_url() const {
    return L"http://" + host + L":" + std::to_wstring(effective_port) + L"/v1";
}

std::wstring LaunchPlan::webui_url() const {
    return L"http://" + host + L":" + std::to_wstring(effective_port) + L"/";
}

std::wstring LaunchPlan::api_chat_url() const {
    return api_base_url() + L"/chat/completions";
}

std::wstring LaunchPlan::api_key_value() const {
    return L"sk-local";
}

std::wstring LaunchPlan::format_api_credentials_text(const std::wstring& alias) const {
    const std::wstring model = alias.empty() ? L"qwen4" : alias;
    return L"Base URL: " + api_base_url() + L"\r\n"
           L"Model ID: " + model + L"\r\n"
           L"API Key:  " + api_key_value();
}

std::wstring LaunchPlan::format_agent_params_json(const std::wstring& alias, int ctx_size,
                                                  bool reasoning_on, bool coding_agent) const {
    const std::wstring model = alias.empty() ? L"qwen4" : alias;
    if (coding_agent) {
        return L"{\r\n"
               L"  \"base_url\": \"" + api_base_url() + L"\",\r\n"
               L"  \"api_key\": \"" + api_key_value() + L"\",\r\n"
               L"  \"model\": \"" + model + L"\",\r\n"
               L"  \"temperature\": 0.2,\r\n"
               L"  \"top_p\": 0.9,\r\n"
               L"  \"top_k\": 20,\r\n"
               L"  \"min_p\": 0.0,\r\n"
               L"  \"max_tokens\": 4096,\r\n"
               L"  \"context_window\": " + std::to_wstring(ctx_size) + L",\r\n"
               L"  \"stream\": true,\r\n"
               L"  \"parallel_tool_calls\": false,\r\n"
               L"  \"cache_prompt\": true,\r\n"
               L"  \"timeout_sec\": 180,\r\n"
               L"  \"reasoning\": \"" + std::wstring(reasoning_on ? L"on" : L"off") + L"\"\r\n"
               L"}";
    }
    return L"{\r\n"
           L"  \"base_url\": \"" + api_base_url() + L"\",\r\n"
           L"  \"api_key\": \"" + api_key_value() + L"\",\r\n"
           L"  \"model\": \"" + model + L"\",\r\n"
           L"  \"temperature\": 0.7,\r\n"
           L"  \"top_p\": 0.9,\r\n"
           L"  \"top_k\": 20,\r\n"
           L"  \"min_p\": 0.05,\r\n"
           L"  \"repeat_penalty\": 1.05,\r\n"
           L"  \"max_tokens\": 4096,\r\n"
           L"  \"context_window\": " + std::to_wstring(ctx_size) + L",\r\n"
           L"  \"stream\": true,\r\n"
           L"  \"reasoning\": \"" + std::wstring(reasoning_on ? L"on" : L"off") + L"\"\r\n"
           L"}";
}

std::wstring LaunchPlan::format_curl_example(const std::wstring& alias) const {
    const std::wstring model = alias.empty() ? L"qwen4" : alias;
    return L"curl -sS " + api_chat_url() + L" \\\r\n"
           L"  -H \"Content-Type: application/json\" \\\r\n"
           L"  -H \"Authorization: Bearer " + api_key_value() + L"\" \\\r\n"
           L"  -d \"{\\\"model\\\":\\\"" + model + L"\\\",\\\"temperature\\\":0.2,\\\"top_p\\\":0.9,\\\"stream\\\":false,"
           L"\\\"messages\\\":[{\\\"role\\\":\\\"user\\\",\\\"content\\\":\\\"你好，请用一句话介绍你自己。\\\"}]}\"";
}

std::wstring LaunchPlan::format_python_example(const std::wstring& alias) const {
    const std::wstring model = alias.empty() ? L"qwen4" : alias;
    return L"from openai import OpenAI\r\n"
           L"\r\n"
           L"client = OpenAI(\r\n"
           L"    base_url=\"" + api_base_url() + L"\",\r\n"
           L"    api_key=\"" + api_key_value() + L"\",\r\n"
           L"    timeout=180.0,\r\n"
           L")\r\n"
           L"resp = client.chat.completions.create(\r\n"
           L"    model=\"" + model + L"\",\r\n"
           L"    messages=[{\"role\": \"user\", \"content\": \"你好\"}],\r\n"
           L"    temperature=0.2,\r\n"
           L"    top_p=0.9,\r\n"
           L"    max_tokens=4096,\r\n"
           L"    parallel_tool_calls=False,\r\n"
           L")\r\n"
           L"print(resp.choices[0].message.content)";
}

std::wstring LaunchPlan::format_text_report() const {
    std::wstring s;
    s += L"=== LocalLLM Launcher (Round 8 FINAL) 预检与启动计划 ===\r\n";
    s += L"档位: " + preset_label(preset) + L"\r\n";
    s += L"状态: " + std::wstring(can_launch ? L"通过 (可启动)" : L"阻断 (请先修复错误)") +
         L" | 错误=" + std::to_wstring(error_count) + L" 警告=" + std::to_wstring(warning_count) + L"\r\n";
    s += L"API 地址: " + api_base_url() + L"\r\n\r\n";

    s += L"--- 完整性与环境自检 ---\r\n";
    for (const auto& c : checks) {
        s += std::wstring(level_tag(c.level)) + L" " + c.name + L": " + c.detail + L"\r\n";
    }

    s += L"\r\n--- 环境变量 (" + std::to_wstring(env.size()) + L" 项) ---\r\n";
    for (const auto& [k, v] : env) {
        s += L"  " + k + L"=" + v + L"\r\n";
    }

    s += L"\r\n--- 启动命令行 ---\r\n  " + command_line() + L"\r\n";

    s += L"\r\n--- 与 Round 8 FINAL bench2/launch.json 对齐摘要 ---\r\n";
    s += L"  - 固定双 Q8_0 KV (-ctk q8_0 -ctv q8_0), --flash-attn on, -ngl 99, -b 512 -ub 512\r\n";
    s += L"  - 线程与预算: -t " + std::to_wstring(threads) + L" -tb " + std::to_wstring(threads) +
         L" GGML_MOE_CPU_BUDGET=" + std::to_wstring(threads) +
         L" 亲和掩码=" + format_hex_mask(cpu.inference_mask) + L"\r\n";
    s += L"  - MoE 缓存: " + (use_moe_cache ? (L"启用 (" + std::to_wstring(moe_cache_mib) + L" MiB)") : L"已关闭 (自动模式)") +
         L" | rank.csv: " + (use_rank_profile ? L"已启用" : L"已关闭") + L"\r\n";
    s += L"  - MTP=1: " + std::wstring(use_mtp ? L"启用" : L"关闭") +
         L" | WebUI: " + std::wstring(webui_enabled ? L"启用 (交互式默认；bench2 为 --no-webui)" : L"关闭 (--no-webui)") + L"\r\n";
    return s;
}

Json LaunchPlan::to_json() const {
    Json root = Json::object();
    root.set("can_launch", can_launch);
    root.set("error_count", error_count);
    root.set("warning_count", warning_count);
    root.set("preset", preset_to_id(preset));
    root.set("runtime_dir", wide_to_utf8(runtime_dir.wstring()));
    root.set("runtime_source", wide_to_utf8(runtime_source));
    root.set("api_base_url", wide_to_utf8(api_base_url()));
    root.set("webui_url", wide_to_utf8(webui_url()));
    root.set("requested_port", requested_port);
    root.set("effective_port", effective_port);
    root.set("port_incremented", port_incremented);
    root.set("threads", static_cast<int>(threads));
    root.set("model_total_bytes", static_cast<double>(model_total_bytes));
    root.set("model_shard_count", model_shard_count);
    root.set("use_mtp", use_mtp);
    root.set("use_moe_cache", use_moe_cache);
    root.set("moe_cache_mib", moe_cache_mib);
    root.set("use_rank_profile", use_rank_profile);
    root.set("mmproj_attached", mmproj_attached);
    root.set("mmproj_cpu_only", mmproj_cpu_only);
    root.set("webui_enabled", webui_enabled);

    Json aff = Json::object();
    aff.set("ok", cpu.ok);
    aff.set("physical_cores", static_cast<int>(cpu.physical_cores));
    aff.set("logical_threads", static_cast<int>(cpu.logical_threads));
    aff.set("inference_mask", format_hex_mask_utf8(cpu.inference_mask));
    aff.set("desktop_mask", format_hex_mask_utf8(cpu.desktop_mask));
    aff.set("inference_threads", static_cast<int>(cpu.inference_threads));
    aff.set("exact_smt_reserve", cpu.exact_smt_reserve);
    Json dids = Json::array();
    for (uint32_t id : cpu.desktop_cpu_ids) dids.push_back(static_cast<int>(id));
    aff.set("desktop_ids", std::move(dids));
    Json cmasks = Json::array();
    for (uint64_t m : cpu.core_masks) cmasks.push_back(format_hex_mask_utf8(m));
    aff.set("cores", std::move(cmasks));
    root.set("affinity", std::move(aff));

    Json memj = Json::object();
    memj.set("ok", mem.ok);
    memj.set("total_ram_gib", mem.total_ram_gib);
    memj.set("avail_ram_gib", mem.avail_ram_gib);
    memj.set("avail_commit_gib", mem.avail_commit_gib);
    root.set("memory", std::move(memj));

    Json gpuj = Json::object();
    gpuj.set("ok", gpu.ok);
    gpuj.set("name", wide_to_utf8(gpu.name));
    gpuj.set("dedicated_total_gib", gpu.dedicated_total_gib);
    gpuj.set("dedicated_budget_gib", gpu.dedicated_budget_gib);
    gpuj.set("dedicated_usage_gib", gpu.dedicated_usage_gib);
    gpuj.set("dedicated_free_gib", gpu.dedicated_free_gib);
    root.set("gpu", std::move(gpuj));

    Json dlls_j = Json::object();
    for (const auto& d : dlls) {
        Json dj = Json::object();
        dj.set("exists", d.exists);
        dj.set("from_cache", d.from_cache);
        dj.set("actual_sha256", d.actual_sha256);
        dj.set("expected_sha256", d.expected_sha256);
        dj.set("required_exact", d.required_exact);
        dj.set("hash_match", d.hash_match);
        dlls_j.set(wide_to_utf8(d.filename), std::move(dj));
    }
    root.set("dlls", std::move(dlls_j));

    Json existing_j = Json::array();
    for (const auto& s : existing_servers) {
        Json sj = Json::object();
        sj.set("pid", static_cast<int>(s.pid));
        sj.set("full_path", wide_to_utf8(s.full_path));
        existing_j.push_back(std::move(sj));
    }
    root.set("existing_llama_servers", std::move(existing_j));

    Json cmd_j = Json::array();
    for (const auto& a : args) cmd_j.push_back(wide_to_utf8(a));
    root.set("command", std::move(cmd_j));
    root.set("command_line", wide_to_utf8(command_line()));

    Json env_j = Json::object();
    for (const auto& [k, v] : env) env_j.set(wide_to_utf8(k), wide_to_utf8(v));
    root.set("env", std::move(env_j));

    Json unset_j = Json::array();
    for (const auto& k : unset_env_keys) unset_j.push_back(wide_to_utf8(k));
    root.set("unset_env", std::move(unset_j));

    Json miss_j = Json::array();
    for (const auto& d : external_deps.missing_vcredist) miss_j.push_back(wide_to_utf8(d));
    if (external_deps.missing_vulkan) miss_j.push_back(std::string("vulkan-1.dll"));
    root.set("missing_dependencies", std::move(miss_j));

    Json checks_j = Json::array();
    for (const auto& c : checks) {
        Json cj = Json::object();
        cj.set("level", level_str(c.level));
        cj.set("name", wide_to_utf8(c.name));
        cj.set("detail", wide_to_utf8(c.detail));
        checks_j.push_back(std::move(cj));
    }
    root.set("checks", std::move(checks_j));
    return root;
}

std::vector<wchar_t> build_child_env_block(const LaunchPlan& plan) {
    std::map<std::wstring, std::wstring, WideCiLess> env_map;
    wchar_t* raw = GetEnvironmentStringsW();
    if (raw) {
        for (const wchar_t* cur = raw; *cur != L'\0';) {
            std::wstring entry(cur);
            cur += entry.size() + 1;
            const size_t eq = entry.find(L'=');
            if (eq == std::wstring::npos || eq == 0) continue;
            env_map[entry.substr(0, eq)] = entry.substr(eq + 1);
        }
        FreeEnvironmentStringsW(raw);
    }

    for (const auto& k : plan.unset_env_keys) env_map.erase(k);
    for (const auto& [k, v] : plan.env) env_map[k] = v;

    std::vector<wchar_t> block;
    size_t total = 1;
    for (const auto& [k, v] : env_map) total += k.size() + 1 + v.size() + 1;
    block.reserve(total);
    for (const auto& [k, v] : env_map) {
        block.insert(block.end(), k.begin(), k.end());
        block.push_back(L'=');
        block.insert(block.end(), v.begin(), v.end());
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}

} // namespace ll
