#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace ll {

enum class PresetMode {
    TextFast, // ① Qwen4-35B-A3B 纯文本极速档 (2044 experts, 3768 MiB, --no-mmproj-offload)
    Vision,   // ② Qwen4-35B-A3B GPU 视觉多模态档 (3000 MiB, mmproj on GPU)
    Auto,     // ③ 通用 Qwen3/3.5/4 Dense 或其他 GGUF 自动模式
};

enum class TriMode {
    Auto,
    On,
    Off,
};

inline constexpr const wchar_t* kDefaultRound8RuntimeDir =
    L"F:\\LocalLLM\\phase4\\00-coordinator\\phase11\\round8\\rt\\timing_b8ee3ee6a55c23f0";
inline constexpr const wchar_t* kDefaultModelsDir = L"F:\\LocalLLM\\models";
inline constexpr const wchar_t* kDefaultModelPath =
    L"F:\\LocalLLM\\models\\OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf";
inline constexpr const wchar_t* kDefaultMmprojPath =
    L"F:\\LocalLLM\\models\\mmproj-OpenUncensored_Qwen4-35B-A3B-Uncensored-f16.gguf";
inline constexpr const wchar_t* kDefaultRankCsvPath = L"F:\\LocalLLM\\strata-sycl\\phase3\\rank.csv";

inline constexpr const char* kExpectedGgmlBaseSha256 =
    "45dcdabbd530ac10d8f656b80d643d9a578321819941c80c0a29a0294f0d7bbd";
inline constexpr const char* kExpectedGgmlVulkanSha256 =
    "f8ff77b82a3fa7a858a7329d10017f5fa3f05c0be76301613c35e8c230a7ee01";
inline constexpr const char* kExpectedGgmlCpuZen4Sha256 =
    "3f1625d629abaedcddbbd9eee140c1a57f32a7896c85c464bfcf5c9f6da35ea3";
inline constexpr const char* kExpectedLlamaServerSha256 =
    "0a354d21b0fe7077695ce5d23e1cca0a90db6022e5c4e9446c52eb1558363c7f";
inline constexpr const char* kExpectedRankCsvSha256 =
    "cb05f0eddf3ef295abc6e7a152b2fc88c38ea41d5d13b0bd87973d7a2ea8755e";

struct GgufInfo {
    bool parsed = false;
    uint32_t version = 0;
    std::string architecture;
    std::string name;
    int64_t block_count = -1;
    int64_t expert_count = -1;
    int64_t expert_used_count = -1;
    int64_t nextn_predict_layers = -1;
    int64_t context_length = -1;
    bool is_moe() const { return expert_count > 0; }
    bool has_mtp() const { return nextn_predict_layers > 0; }
};

struct ModelEntry {
    std::wstring display_name;
    std::wstring short_name;
    std::wstring model_path;
    std::wstring mmproj_path;
    uint64_t total_size_bytes = 0;
    int shard_count = 1;
    bool matches_open_qwen4_rank = false;
    GgufInfo gguf;
};

struct LauncherConfig {
    PresetMode preset = PresetMode::TextFast;
    std::wstring runtime_dir; // empty = auto-detect (<exe>\runtime\ then Round 8 FINAL path)
    std::wstring models_dir = kDefaultModelsDir;
    std::wstring model_path = kDefaultModelPath;
    std::wstring mmproj_path = kDefaultMmprojPath;
    bool mmproj_explicit = false;
    std::wstring rank_csv_path = kDefaultRankCsvPath;

    std::wstring host = L"127.0.0.1";
    int port = 8080;
    bool auto_port_increment = true;
    std::wstring alias = L"qwen4";
    int ctx_size = 131072;
    int batch_size = 512;
    int ubatch_size = 512;
    int parallel = 1;
    int poll = 50;
    int poll_batch = 50;
    int threads_http = 2;
    int log_verbosity = 4;

    int n_cpu_moe = 30;
    int moe_cache_mib_text = 3768;
    int moe_cache_mib_vision = 3000;
    std::wstring moe_cache_cpu_share = L"1.0";
    int static_max_batch = 1024;

    TriMode mtp_mode = TriMode::Auto;
    int spec_draft_n_ubatch = 128;
    bool no_spec_draft_backend_sampling = true;

    bool enable_webui = true;
    bool reasoning_on = false;
    bool enable_trim_own = true;
    bool below_normal_priority = true;
    bool minimize_to_tray = true;
    bool use_rank_profile = true;
    int reserve_desktop_threads = 2; // 0..8 logical CPUs reserved for desktop (9700X default=2 -> 0x3fff, 14T)
};

struct ConfigLoadResult {
    bool ok = true;
    bool existed = false;
    bool corrupted_backed_up = false;
    std::wstring warning;
};

std::string preset_to_id(PresetMode p);
bool try_parse_preset(std::string_view s, PresetMode& out);
PresetMode preset_from_id(std::string_view s);
std::wstring preset_label(PresetMode p);
std::wstring preset_short_label(PresetMode p);
std::wstring preset_description(PresetMode p);

std::string trimode_to_id(TriMode m);
bool try_parse_trimode(std::string_view s, TriMode& out);
TriMode trimode_from_id(std::string_view s);

bool model_matches_open_qwen4_rank(const std::wstring& model_path);
bool is_mmproj_filename(const std::wstring& filename_lower);
bool is_secondary_shard(const std::wstring& filename_lower, int& out_shard_total);
uint64_t compute_model_total_bytes(const std::filesystem::path& model_path, int& out_shard_count);

GgufInfo read_gguf_header(const std::filesystem::path& path);
std::vector<ModelEntry> scan_models_dir(const std::filesystem::path& dir);

std::filesystem::path resolve_runtime_dir(const LauncherConfig& cfg, std::wstring& source_desc,
                                          std::wstring* out_fallback_warning = nullptr);
std::filesystem::path default_config_path();

bool load_config(const std::filesystem::path& path, LauncherConfig& cfg, std::string* err = nullptr);
ConfigLoadResult load_config_safe(const std::filesystem::path& path, LauncherConfig& cfg);
bool save_config(const std::filesystem::path& path, const LauncherConfig& cfg, std::string* err = nullptr);

} // namespace ll
