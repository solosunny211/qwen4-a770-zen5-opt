#include "config.hpp"

#include "bundle.hpp"
#include "json.hpp"
#include "utf.hpp"

#include <algorithm>
#include <cstdlib>
#include <cwctype>
#include <map>
#include <set>
#include <system_error>

namespace ll {

namespace fs = std::filesystem;

namespace {

bool read_exact(HANDLE h, void* buf, size_t len) {
    auto* p = static_cast<uint8_t*>(buf);
    size_t got_total = 0;
    while (got_total < len) {
        DWORD got = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - got_total, 1u << 20));
        if (!ReadFile(h, p + got_total, chunk, &got, nullptr) || got == 0) return false;
        got_total += got;
    }
    return true;
}

bool skip_bytes(HANDLE h, uint64_t count) {
    if (count == 0) return true;
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(count);
    return SetFilePointerEx(h, li, nullptr, FILE_CURRENT) != 0;
}

uint64_t file_pos(HANDLE h) {
    LARGE_INTEGER zero{};
    LARGE_INTEGER cur{};
    if (!SetFilePointerEx(h, zero, &cur, FILE_CURRENT)) return 0;
    return static_cast<uint64_t>(cur.QuadPart);
}

enum GgufType : uint32_t {
    GGUF_UINT8 = 0,
    GGUF_INT8 = 1,
    GGUF_UINT16 = 2,
    GGUF_INT16 = 3,
    GGUF_UINT32 = 4,
    GGUF_INT32 = 5,
    GGUF_FLOAT32 = 6,
    GGUF_BOOL = 7,
    GGUF_STRING = 8,
    GGUF_ARRAY = 9,
    GGUF_UINT64 = 10,
    GGUF_INT64 = 11,
    GGUF_FLOAT64 = 12,
};

size_t scalar_size(uint32_t type) {
    switch (type) {
    case GGUF_UINT8:
    case GGUF_INT8:
    case GGUF_BOOL: return 1;
    case GGUF_UINT16:
    case GGUF_INT16: return 2;
    case GGUF_UINT32:
    case GGUF_INT32:
    case GGUF_FLOAT32: return 4;
    case GGUF_UINT64:
    case GGUF_INT64:
    case GGUF_FLOAT64: return 8;
    default: return 0;
    }
}

bool read_gguf_string(HANDLE h, std::string& out, uint64_t max_len = 4096, bool capture = true) {
    uint64_t len = 0;
    if (!read_exact(h, &len, sizeof(len))) return false;
    if (len > (1ull << 26)) return false;
    if (!capture || len > max_len) {
        out.clear();
        return skip_bytes(h, len);
    }
    out.resize(static_cast<size_t>(len));
    if (len > 0 && !read_exact(h, out.data(), static_cast<size_t>(len))) return false;
    return true;
}

bool read_gguf_int_value(HANDLE h, uint32_t type, int64_t& out) {
    switch (type) {
    case GGUF_UINT8: { uint8_t v{}; if (!read_exact(h, &v, 1)) return false; out = v; return true; }
    case GGUF_INT8: { int8_t v{}; if (!read_exact(h, &v, 1)) return false; out = v; return true; }
    case GGUF_UINT16: { uint16_t v{}; if (!read_exact(h, &v, 2)) return false; out = v; return true; }
    case GGUF_INT16: { int16_t v{}; if (!read_exact(h, &v, 2)) return false; out = v; return true; }
    case GGUF_UINT32: { uint32_t v{}; if (!read_exact(h, &v, 4)) return false; out = v; return true; }
    case GGUF_INT32: { int32_t v{}; if (!read_exact(h, &v, 4)) return false; out = v; return true; }
    case GGUF_UINT64: { uint64_t v{}; if (!read_exact(h, &v, 8)) return false; out = static_cast<int64_t>(v); return true; }
    case GGUF_INT64: { int64_t v{}; if (!read_exact(h, &v, 8)) return false; out = v; return true; }
    default: return false;
    }
}

bool skip_gguf_value(HANDLE h, uint32_t type, int depth = 0) {
    if (depth > 8) return false;
    if (const size_t sz = scalar_size(type); sz > 0) return skip_bytes(h, sz);
    if (type == GGUF_STRING) {
        std::string dummy;
        return read_gguf_string(h, dummy, 0, false);
    }
    if (type == GGUF_ARRAY) {
        uint32_t elem_type = 0;
        uint64_t count = 0;
        if (!read_exact(h, &elem_type, sizeof(elem_type))) return false;
        if (!read_exact(h, &count, sizeof(count))) return false;
        if (count > (1ull << 24)) return false;
        if (const size_t esz = scalar_size(elem_type); esz > 0) {
            return skip_bytes(h, count * static_cast<uint64_t>(esz));
        }
        for (uint64_t i = 0; i < count; ++i) {
            if (!skip_gguf_value(h, elem_type, depth + 1)) return false;
        }
        return true;
    }
    return false;
}

bool ends_with(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

bool parse_shard_suffix(const std::wstring& filename_lower, int& idx, int& total, std::wstring& base_stem) {
    if (filename_lower.size() < 20 || !filename_lower.ends_with(L".gguf")) return false;
    const std::wstring without_ext = filename_lower.substr(0, filename_lower.size() - 5);
    const size_t of_pos = without_ext.rfind(L"-of-");
    if (of_pos == std::wstring::npos || of_pos < 2) return false;
    const std::wstring total_str = without_ext.substr(of_pos + 4);
    if (total_str.empty() || !std::all_of(total_str.begin(), total_str.end(), iswdigit)) return false;
    const size_t idx_dash = without_ext.rfind(L'-', of_pos - 1);
    if (idx_dash == std::wstring::npos) return false;
    const std::wstring idx_str = without_ext.substr(idx_dash + 1, of_pos - idx_dash - 1);
    if (idx_str.empty() || !std::all_of(idx_str.begin(), idx_str.end(), iswdigit)) return false;
    idx = _wtoi(idx_str.c_str());
    total = _wtoi(total_str.c_str());
    if (idx <= 0 || total <= 0 || idx > total || total > 256) return false;
    base_stem = without_ext.substr(0, idx_dash);
    return true;
}

std::wstring format_gib_short(uint64_t bytes) {
    const double gib = static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0);
    wchar_t buf[32]{};
    swprintf_s(buf, L"%.1f GiB", gib);
    return buf;
}

void collect_gguf_files(const fs::path& dir, int depth, std::vector<fs::path>& out) {
    if (depth > 2) return;
    std::error_code ec;
    if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) return;
    for (const auto& entry : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
        if (ec) break;
        std::error_code ec2;
        if (entry.is_directory(ec2)) {
            collect_gguf_files(entry.path(), depth + 1, out);
        } else if (entry.is_regular_file(ec2)) {
            if (to_lower_wide(entry.path().extension().wstring()) == L".gguf") {
                out.push_back(entry.path());
            }
        }
    }
}

std::wstring find_matching_mmproj(const fs::path& model_path, const std::vector<fs::path>& all_ggufs) {
    const fs::path parent = model_path.parent_path();
    const std::wstring model_stem = to_lower_wide(model_path.stem().wstring());

    std::wstring same_dir_exact;
    std::wstring same_dir_any;
    for (const auto& g : all_ggufs) {
        const std::wstring fn_l = to_lower_wide(g.filename().wstring());
        if (!is_mmproj_filename(fn_l)) continue;
        if (g.parent_path() != parent) continue;
        if (same_dir_any.empty()) same_dir_any = g.wstring();
        if (model_stem.find(L"openuncensored_qwen4-35b-a3b") != std::wstring::npos &&
            fn_l.find(L"openuncensored_qwen4-35b-a3b") != std::wstring::npos) {
            same_dir_exact = g.wstring();
        }
    }
    if (!same_dir_exact.empty()) return same_dir_exact;
    if (!same_dir_any.empty()) {
        int sibling_main = 0;
        for (const auto& g : all_ggufs) {
            if (g.parent_path() != parent) continue;
            const std::wstring fn_l = to_lower_wide(g.filename().wstring());
            if (is_mmproj_filename(fn_l)) continue;
            int tot = 1;
            if (is_secondary_shard(fn_l, tot)) continue;
            ++sibling_main;
        }
        if (sibling_main <= 1) return same_dir_any;
    }
    return {};
}

std::wstring sanitize_cpu_share(const std::wstring& s) {
    std::string u = trim_ascii(wide_to_utf8(s));
    if (u.empty()) return L"1.0";
    char* endp = nullptr;
    double v = std::strtod(u.c_str(), &endp);
    if (endp != u.c_str() + u.size() || !std::isfinite(v)) return L"1.0";
    v = std::clamp(v, 0.0, 1.0);
    return utf8_to_wide(format_double(v, (v == 0.0 || v == 1.0) ? 1 : 2));
}

} // namespace

std::string preset_to_id(PresetMode p) {
    switch (p) {
    case PresetMode::TextFast: return "text";
    case PresetMode::Vision: return "vision";
    case PresetMode::Auto: return "auto";
    }
    return "text";
}

bool try_parse_preset(std::string_view s, PresetMode& out) {
    const std::string l = to_lower_ascii(trim_ascii(s));
    if (l == "text" || l == "text-fast" || l == "fast") {
        out = PresetMode::TextFast;
        return true;
    }
    if (l == "vision" || l == "gpu-vision" || l == "vl") {
        out = PresetMode::Vision;
        return true;
    }
    if (l == "auto" || l == "generic" || l == "dense") {
        out = PresetMode::Auto;
        return true;
    }
    return false;
}

PresetMode preset_from_id(std::string_view s) {
    PresetMode p = PresetMode::TextFast;
    try_parse_preset(s, p);
    return p;
}

std::wstring preset_label(PresetMode p) {
    switch (p) {
    case PresetMode::TextFast:
        return L"文字对话优先（35B MoE 满血显存 · 3768 MiB 缓存）";
    case PresetMode::Vision:
        return L"图片/多模态优先（视觉投影上 GPU · 3000 MiB 缓存）";
    case PresetMode::Auto:
        return L"其他模型兼容（自动关闭 35B 专属缓存参数）";
    }
    return L"未知";
}

std::wstring preset_short_label(PresetMode p) {
    switch (p) {
    case PresetMode::TextFast: return L"文字对话优先";
    case PresetMode::Vision: return L"图片/多模态优先";
    case PresetMode::Auto: return L"其他模型兼容";
    }
    return L"未知";
}

std::wstring preset_description(PresetMode p) {
    switch (p) {
    case PresetMode::TextFast:
        return L"视觉投影留在 CPU，腾出 ~859 MiB 显存给 MoE 专家缓存（3768 MiB）；纯文字回答最快，仍支持慢速识图";
    case PresetMode::Vision:
        return L"视觉投影放上 GPU 加速识图，MoE 专家缓存调至 3000 MiB；适合频繁发送图片的对话场景";
    case PresetMode::Auto:
        return L"关闭 35B 专属热点表与 --n-cpu-moe 30，保留底层 Vulkan 优化；适合 Qwen3 / Dense 或其他 GGUF 模型";
    }
    return L"";
}

std::string trimode_to_id(TriMode m) {
    switch (m) {
    case TriMode::Auto: return "auto";
    case TriMode::On: return "on";
    case TriMode::Off: return "off";
    }
    return "auto";
}

bool try_parse_trimode(std::string_view s, TriMode& out) {
    const std::string l = to_lower_ascii(trim_ascii(s));
    if (l == "auto") {
        out = TriMode::Auto;
        return true;
    }
    if (l == "on" || l == "1" || l == "true") {
        out = TriMode::On;
        return true;
    }
    if (l == "off" || l == "0" || l == "false") {
        out = TriMode::Off;
        return true;
    }
    return false;
}

TriMode trimode_from_id(std::string_view s) {
    TriMode m = TriMode::Auto;
    try_parse_trimode(s, m);
    return m;
}

bool model_matches_open_qwen4_rank(const std::wstring& model_path) {
    const std::wstring l = to_lower_wide(fs::path(model_path).filename().wstring());
    return l.find(L"openuncensored") != std::wstring::npos &&
           l.find(L"qwen4-35b-a3b") != std::wstring::npos;
}

bool is_mmproj_filename(const std::wstring& filename_lower) {
    return filename_lower.starts_with(L"mmproj") || filename_lower.find(L"-mmproj") != std::wstring::npos;
}

bool is_secondary_shard(const std::wstring& filename_lower, int& out_shard_total) {
    int idx = 1;
    int total = 1;
    std::wstring stem;
    if (parse_shard_suffix(filename_lower, idx, total, stem)) {
        out_shard_total = total;
        return idx > 1;
    }
    out_shard_total = 1;
    return false;
}

uint64_t compute_model_total_bytes(const fs::path& model_path, int& out_shard_count) {
    std::error_code ec;
    out_shard_count = 1;
    const std::wstring fn_l = to_lower_wide(model_path.filename().wstring());
    int idx = 1;
    int total = 1;
    std::wstring stem;
    if (!parse_shard_suffix(fn_l, idx, total, stem)) {
        const uint64_t sz = fs::file_size(model_path, ec);
        return ec ? 0 : sz;
    }
    out_shard_count = total;
    uint64_t sum = 0;
    const fs::path parent = model_path.parent_path();
    for (const auto& e : fs::directory_iterator(parent, fs::directory_options::skip_permission_denied, ec)) {
        if (ec) break;
        std::error_code ec2;
        if (!e.is_regular_file(ec2)) continue;
        int i2 = 0, t2 = 0;
        std::wstring s2;
        if (parse_shard_suffix(to_lower_wide(e.path().filename().wstring()), i2, t2, s2) &&
            t2 == total && s2 == stem) {
            const uint64_t sz = fs::file_size(e.path(), ec2);
            if (!ec2) sum += sz;
        }
    }
    return sum > 0 ? sum : (fs::file_size(model_path, ec));
}

GgufInfo read_gguf_header(const fs::path& path) {
    GgufInfo info{};
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return info;

    char magic[4]{};
    uint32_t version = 0;
    uint64_t tensor_count = 0;
    uint64_t kv_count = 0;
    if (!read_exact(h, magic, 4) || std::string_view(magic, 4) != "GGUF" ||
        !read_exact(h, &version, sizeof(version)) || version < 2 || version > 3 ||
        !read_exact(h, &tensor_count, sizeof(tensor_count)) ||
        !read_exact(h, &kv_count, sizeof(kv_count)) ||
        kv_count > 16384) {
        CloseHandle(h);
        return info;
    }

    info.version = version;
    const uint64_t max_scan_bytes = 64ull * 1024ull * 1024ull;
    std::string key;
    for (uint64_t i = 0; i < kv_count; ++i) {
        if (file_pos(h) > max_scan_bytes) break;
        if (!read_gguf_string(h, key, 256, true)) break;
        uint32_t vtype = 0;
        if (!read_exact(h, &vtype, sizeof(vtype))) break;

        if (key == "general.architecture" && vtype == GGUF_STRING) {
            if (!read_gguf_string(h, info.architecture, 128, true)) break;
        } else if (key == "general.name" && vtype == GGUF_STRING) {
            if (!read_gguf_string(h, info.name, 256, true)) break;
        } else if (ends_with(key, ".block_count")) {
            int64_t v = -1;
            if (!read_gguf_int_value(h, vtype, v)) break;
            info.block_count = v;
        } else if (ends_with(key, ".expert_count")) {
            int64_t v = -1;
            if (!read_gguf_int_value(h, vtype, v)) break;
            info.expert_count = v;
        } else if (ends_with(key, ".expert_used_count")) {
            int64_t v = -1;
            if (!read_gguf_int_value(h, vtype, v)) break;
            info.expert_used_count = v;
        } else if (ends_with(key, ".nextn_predict_layers")) {
            int64_t v = -1;
            if (!read_gguf_int_value(h, vtype, v)) break;
            info.nextn_predict_layers = v;
        } else if (ends_with(key, ".context_length")) {
            int64_t v = -1;
            if (!read_gguf_int_value(h, vtype, v)) break;
            info.context_length = v;
        } else {
            if (!skip_gguf_value(h, vtype)) break;
        }
        if (!info.architecture.empty() && info.block_count >= 0 && info.expert_count >= 0 &&
            info.nextn_predict_layers >= 0 && info.context_length >= 0) {
            info.parsed = true;
            break;
        }
    }
    if (!info.architecture.empty() || info.block_count >= 0) {
        info.parsed = true;
    }
    CloseHandle(h);
    return info;
}

std::vector<ModelEntry> scan_models_dir(const fs::path& dir) {
    std::vector<fs::path> all_ggufs;
    collect_gguf_files(dir, 0, all_ggufs);
    std::sort(all_ggufs.begin(), all_ggufs.end());

    std::map<std::wstring, uint64_t> shard_sizes;
    for (const auto& p : all_ggufs) {
        const std::wstring fn_l = to_lower_wide(p.filename().wstring());
        int idx = 1, total = 1;
        std::wstring stem;
        if (parse_shard_suffix(fn_l, idx, total, stem)) {
            std::error_code ec;
            const uint64_t sz = fs::file_size(p, ec);
            if (!ec) shard_sizes[normalize_path_lower(p.parent_path().wstring()) + L"\\" + stem] += sz;
        }
    }

    std::set<std::wstring> seen_paths;
    std::vector<ModelEntry> entries;
    for (const auto& p : all_ggufs) {
        const std::wstring fn_l = to_lower_wide(p.filename().wstring());
        if (is_mmproj_filename(fn_l)) continue;
        int total = 1;
        if (is_secondary_shard(fn_l, total)) continue;

        const std::wstring norm = normalize_path_lower(p.wstring());
        if (!seen_paths.insert(norm).second) continue;

        ModelEntry e;
        e.model_path = p.wstring();
        e.shard_count = total;
        std::error_code ec;
        if (total > 1) {
            int idx = 1, tot = 1;
            std::wstring stem;
            parse_shard_suffix(fn_l, idx, tot, stem);
            e.total_size_bytes = shard_sizes[normalize_path_lower(p.parent_path().wstring()) + L"\\" + stem];
        } else {
            e.total_size_bytes = fs::file_size(p, ec);
        }
        e.mmproj_path = find_matching_mmproj(p, all_ggufs);
        e.matches_open_qwen4_rank = model_matches_open_qwen4_rank(e.model_path);
        e.gguf = read_gguf_header(p);

        std::wstring name = (p.parent_path() != dir)
                                ? p.parent_path().filename().wstring()
                                : p.stem().wstring();
        e.short_name = name;
        if (total > 1) name += L" (" + std::to_wstring(total) + L"分片)";
        std::wstring tags;
        if (e.gguf.is_moe()) tags += L"MoE";
        else if (e.gguf.parsed && !e.gguf.architecture.empty()) tags += L"Dense";
        if (e.gguf.has_mtp()) tags += (tags.empty() ? L"MTP" : L"+MTP");
        if (!e.mmproj_path.empty()) tags += (tags.empty() ? L"VL" : L"+VL");
        if (e.matches_open_qwen4_rank) tags += (tags.empty() ? L"R8标定" : L"+R8标定");

        e.display_name = name + L"  [" + format_gib_short(e.total_size_bytes);
        if (!tags.empty()) e.display_name += L" · " + tags;
        e.display_name += L"]";
        entries.push_back(std::move(e));
    }

    std::sort(entries.begin(), entries.end(), [](const ModelEntry& a, const ModelEntry& b) {
        if (a.matches_open_qwen4_rank != b.matches_open_qwen4_rank) {
            return a.matches_open_qwen4_rank > b.matches_open_qwen4_rank;
        }
        return to_lower_wide(a.display_name) < to_lower_wide(b.display_name);
    });
    return entries;
}

fs::path resolve_runtime_dir(const LauncherConfig& cfg, std::wstring& source_desc,
                             std::wstring* out_fallback_warning) {
    if (out_fallback_warning) out_fallback_warning->clear();
    std::error_code ec;
    const fs::path portable = exe_dir() / L"runtime";
    const bool portable_ok = fs::is_regular_file(portable / L"llama-server.exe", ec) &&
                             fs::is_regular_file(portable / L"ggml-vulkan.dll", ec) &&
                             fs::is_regular_file(portable / L"ggml-base.dll", ec);

    if (!cfg.runtime_dir.empty()) {
        const fs::path custom(cfg.runtime_dir);
        if (fs::is_directory(custom, ec)) {
            source_desc = L"用户指定目录";
            return custom;
        }
        if (out_fallback_warning) {
            *out_fallback_warning = L"指定运行库目录不存在: " + cfg.runtime_dir;
        }
        source_desc = L"用户指定目录 (缺失)";
        return custom;
    }
    if (portable_ok) {
        source_desc = L"便携包目录 (启动器同级 runtime\\)";
        return portable;
    }
    if (has_embedded_bundle()) {
        const auto bst = ensure_embedded_bundle_extracted(false);
        if (bst.extracted_ok) {
            source_desc = bst.extracted_fresh ? L"内置一体包 (首次自动释放并校验)"
                                              : L"内置一体包 (Round 8 FINAL 已校验)";
            return bst.runtime_dir;
        }
        if (out_fallback_warning) {
            *out_fallback_warning = L"内置一体包释放失败: " + bst.error;
        }
        source_desc = L"内置一体包 (释放失败)";
        return bst.runtime_dir;
    }
    source_desc = L"Round 8 FINAL 外部运行库";
    return fs::path(kDefaultRound8RuntimeDir);
}

fs::path default_config_path() {
    return exe_dir() / L"launcher-config.json";
}

bool load_config(const fs::path& path, LauncherConfig& cfg, std::string* err) {
    std::string text;
    if (!read_utf8_file(path, text, err)) return false;
    Json root;
    if (!Json::parse(text, root, err) || !root.is_object()) {
        if (err && err->empty()) *err = "config root is not a JSON object";
        return false;
    }

    if (root.find("preset")) {
        PresetMode p = cfg.preset;
        if (try_parse_preset(root.get_string("preset", "text"), p)) cfg.preset = p;
    }
    if (root.find("runtime_dir")) cfg.runtime_dir = trim_wide(utf8_to_wide(root.get_string("runtime_dir")));
    if (root.find("models_dir")) {
        auto md = trim_wide(utf8_to_wide(root.get_string("models_dir")));
        if (!md.empty()) cfg.models_dir = md;
    }
    if (root.find("model_path")) cfg.model_path = trim_wide(utf8_to_wide(root.get_string("model_path")));
    if (root.find("mmproj_path")) cfg.mmproj_path = trim_wide(utf8_to_wide(root.get_string("mmproj_path")));
    if (root.find("mmproj_explicit")) cfg.mmproj_explicit = root.get_bool("mmproj_explicit", false);
    if (root.find("rank_csv_path")) cfg.rank_csv_path = trim_wide(utf8_to_wide(root.get_string("rank_csv_path")));

    if (root.find("host")) {
        auto h = trim_wide(utf8_to_wide(root.get_string("host", "127.0.0.1")));
        cfg.host = h.empty() ? L"127.0.0.1" : h;
    }
    if (root.find("port")) cfg.port = std::clamp(root.get_int("port", 8080), 1024, 65535);
    if (root.find("auto_port_increment")) cfg.auto_port_increment = root.get_bool("auto_port_increment", true);
    if (root.find("alias")) cfg.alias = trim_wide(utf8_to_wide(root.get_string("alias", "qwen4")));
    if (root.find("ctx_size")) cfg.ctx_size = std::clamp(root.get_int("ctx_size", 131072), 512, 1048576);
    if (root.find("batch_size")) cfg.batch_size = std::clamp(root.get_int("batch_size", 512), 16, 16384);
    if (root.find("ubatch_size")) cfg.ubatch_size = std::clamp(root.get_int("ubatch_size", 512), 16, 16384);
    if (root.find("parallel")) cfg.parallel = std::clamp(root.get_int("parallel", 1), 1, 16);
    if (root.find("poll")) cfg.poll = std::clamp(root.get_int("poll", 50), 0, 100);
    if (root.find("poll_batch")) cfg.poll_batch = std::clamp(root.get_int("poll_batch", 50), 0, 100);
    if (root.find("threads_http")) cfg.threads_http = std::clamp(root.get_int("threads_http", 2), 1, 16);
    if (root.find("log_verbosity")) cfg.log_verbosity = std::clamp(root.get_int("log_verbosity", 4), 0, 6);

    if (root.find("n_cpu_moe")) cfg.n_cpu_moe = std::clamp(root.get_int("n_cpu_moe", 30), 0, 128);
    if (root.find("moe_cache_mib_text")) cfg.moe_cache_mib_text = std::clamp(root.get_int("moe_cache_mib_text", 3768), 0, 16384);
    if (root.find("moe_cache_mib_vision")) cfg.moe_cache_mib_vision = std::clamp(root.get_int("moe_cache_mib_vision", 3000), 0, 16384);
    if (root.find("moe_cache_cpu_share")) {
        cfg.moe_cache_cpu_share = sanitize_cpu_share(utf8_to_wide(root.get_string("moe_cache_cpu_share", "1.0")));
    }
    if (root.find("static_max_batch")) cfg.static_max_batch = std::clamp(root.get_int("static_max_batch", 1024), 1, 8192);

    if (root.find("mtp_mode")) {
        TriMode m = cfg.mtp_mode;
        if (try_parse_trimode(root.get_string("mtp_mode", "auto"), m)) cfg.mtp_mode = m;
    }
    if (root.find("spec_draft_n_ubatch")) cfg.spec_draft_n_ubatch = std::clamp(root.get_int("spec_draft_n_ubatch", 128), 16, 4096);
    if (root.find("no_spec_draft_backend_sampling")) {
        cfg.no_spec_draft_backend_sampling = root.get_bool("no_spec_draft_backend_sampling", true);
    }

    if (root.find("enable_webui")) cfg.enable_webui = root.get_bool("enable_webui", true);
    if (root.find("reasoning_on")) cfg.reasoning_on = root.get_bool("reasoning_on", false);
    if (root.find("enable_trim_own")) cfg.enable_trim_own = root.get_bool("enable_trim_own", true);
    if (root.find("below_normal_priority")) cfg.below_normal_priority = root.get_bool("below_normal_priority", true);
    if (root.find("minimize_to_tray")) cfg.minimize_to_tray = root.get_bool("minimize_to_tray", true);
    if (root.find("use_rank_profile")) cfg.use_rank_profile = root.get_bool("use_rank_profile", true);
    if (root.find("reserve_desktop_threads")) {
        cfg.reserve_desktop_threads = std::clamp(root.get_int("reserve_desktop_threads", 2), 0, 8);
    }
    return true;
}

ConfigLoadResult load_config_safe(const fs::path& path, LauncherConfig& cfg) {
    ConfigLoadResult res{};
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        res.ok = true;
        res.existed = false;
        return res;
    }
    res.existed = true;
    std::string err;
    if (load_config(path, cfg, &err)) {
        res.ok = true;
        return res;
    }
    // Corrupted config: back up to .bak and restore safe defaults
    fs::path bak = path;
    bak += L".bak";
    const BOOL copied = CopyFileW(path.c_str(), bak.c_str(), FALSE);
    res.ok = false;
    res.corrupted_backed_up = (copied != 0);
    res.warning = L"配置文件损坏，已回退为默认配置" +
                  std::wstring(copied ? (L"（原文件已备份至 " + bak.filename().wstring() + L"）") : L"") +
                  L": " + utf8_to_wide(err);
    cfg = LauncherConfig{};
    return res;
}

bool save_config(const fs::path& path, const LauncherConfig& cfg, std::string* err) {
    Json root = Json::object();
    root.set("schema_version", 1);
    root.set("preset", preset_to_id(cfg.preset));
    root.set("runtime_dir", wide_to_utf8(cfg.runtime_dir));
    root.set("models_dir", wide_to_utf8(cfg.models_dir));
    root.set("model_path", wide_to_utf8(cfg.model_path));
    root.set("mmproj_path", wide_to_utf8(cfg.mmproj_path));
    root.set("mmproj_explicit", cfg.mmproj_explicit);
    root.set("rank_csv_path", wide_to_utf8(cfg.rank_csv_path));
    root.set("host", wide_to_utf8(cfg.host));
    root.set("port", cfg.port);
    root.set("auto_port_increment", cfg.auto_port_increment);
    root.set("alias", wide_to_utf8(cfg.alias));
    root.set("ctx_size", cfg.ctx_size);
    root.set("batch_size", cfg.batch_size);
    root.set("ubatch_size", cfg.ubatch_size);
    root.set("parallel", cfg.parallel);
    root.set("poll", cfg.poll);
    root.set("poll_batch", cfg.poll_batch);
    root.set("threads_http", cfg.threads_http);
    root.set("log_verbosity", cfg.log_verbosity);
    root.set("n_cpu_moe", cfg.n_cpu_moe);
    root.set("moe_cache_mib_text", cfg.moe_cache_mib_text);
    root.set("moe_cache_mib_vision", cfg.moe_cache_mib_vision);
    root.set("moe_cache_cpu_share", wide_to_utf8(sanitize_cpu_share(cfg.moe_cache_cpu_share)));
    root.set("static_max_batch", cfg.static_max_batch);
    root.set("mtp_mode", trimode_to_id(cfg.mtp_mode));
    root.set("spec_draft_n_ubatch", cfg.spec_draft_n_ubatch);
    root.set("no_spec_draft_backend_sampling", cfg.no_spec_draft_backend_sampling);
    root.set("enable_webui", cfg.enable_webui);
    root.set("reasoning_on", cfg.reasoning_on);
    root.set("enable_trim_own", cfg.enable_trim_own);
    root.set("below_normal_priority", cfg.below_normal_priority);
    root.set("minimize_to_tray", cfg.minimize_to_tray);
    root.set("use_rank_profile", cfg.use_rank_profile);
    root.set("reserve_desktop_threads", cfg.reserve_desktop_threads);
    return atomic_write_utf8_file(path, root.dump(2), err);
}

} // namespace ll
