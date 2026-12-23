#include "bundle.hpp"

#include "config.hpp"
#include "sysinfo.hpp"
#include "utf.hpp"

#include <bcrypt.h>
#include <compressapi.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <vector>

namespace ll {

namespace fs = std::filesystem;

namespace {

std::mutex g_bundle_mu;
EmbeddedBundleStatus g_cached;
bool g_checked = false;

std::string bytes_to_hex(const uint8_t* data, size_t n) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(n * 2, '\0');
    for (size_t i = 0; i < n; ++i) {
        out[i * 2] = kHex[(data[i] >> 4) & 0xF];
        out[i * 2 + 1] = kHex[data[i] & 0xF];
    }
    return out;
}

bool sha256_buffer(const uint8_t* data, size_t len, uint8_t out[32]) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return false;
    DWORD obj_len = 0, cb = 0;
    if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_len), sizeof(obj_len), &cb, 0) != 0) {
        BCryptCloseAlgorithmProvider(alg, 0);
        return false;
    }
    std::vector<uint8_t> obj(obj_len);
    bool ok = (BCryptCreateHash(alg, &hash, obj.data(), obj_len, nullptr, 0, 0) == 0);
    size_t off = 0;
    while (ok && off < len) {
        const ULONG chunk = static_cast<ULONG>(std::min<size_t>(len - off, 1u << 24));
        ok = (BCryptHashData(hash, const_cast<PUCHAR>(data + off), chunk, 0) == 0);
        off += chunk;
    }
    if (ok) ok = (BCryptFinishHash(hash, out, 32, 0) == 0);
    if (hash) BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

bool is_safe_rel_path(std::string_view rel) {
    if (rel.empty() || rel.size() > 240) return false;
    if (rel[0] == '/' || rel[0] == '\\') return false;
    if (rel.find(':') != std::string_view::npos) return false;
    if (rel.find("..") != std::string_view::npos) return false;
    return true;
}

fs::path resolve_bundle_root(const std::string& bundle_id) {
    if (auto la = env_var_wide(L"LOCALAPPDATA"); !la.empty()) {
        fs::path root = fs::path(la) / L"LocalLLM-Launcher" / L"bundle";
        if (dir_is_writable(root)) return root / utf8_to_wide(bundle_id);
    }
    std::error_code ec;
    fs::path tmp = fs::temp_directory_path(ec) / L"LocalLLM-Launcher" / L"bundle";
    fs::create_directories(tmp, ec);
    return tmp / utf8_to_wide(bundle_id);
}

bool write_binary_atomic(const fs::path& dst, const uint8_t* data, size_t len, std::wstring* err) {
    std::error_code ec;
    if (dst.has_parent_path()) fs::create_directories(dst.parent_path(), ec);
    fs::path tmp = dst;
    tmp += L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (err) *err = format_win_error(GetLastError());
        return false;
    }
    size_t off = 0;
    while (off < len) {
        DWORD w = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - off, 1u << 22));
        if (!WriteFile(h, data + off, chunk, &w, nullptr) || w == 0) {
            if (err) *err = format_win_error(GetLastError());
            CloseHandle(h);
            DeleteFileW(tmp.c_str());
            return false;
        }
        off += w;
    }
    FlushFileBuffers(h);
    CloseHandle(h);
    if (!MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD e = GetLastError();
        DeleteFileW(tmp.c_str());
        if (err) *err = format_win_error(e);
        return false;
    }
    return true;
}

bool verify_extracted_key_files(const fs::path& dir, const std::string& expected_raw_sha, bool force_rehash) {
    std::error_code ec;
    std::string marker;
    if (!read_utf8_file(dir / L".ready", marker)) return false;
    if (trim_ascii(marker) != expected_raw_sha) return false;

    const fs::path rt = dir / L"runtime";
    const fs::path rank = dir / L"rank.csv";
    if (!fs::is_regular_file(rt / L"llama-server.exe", ec) ||
        !fs::is_regular_file(rt / L"ggml-base.dll", ec) ||
        !fs::is_regular_file(rt / L"ggml-vulkan.dll", ec) ||
        !fs::is_regular_file(rank, ec)) {
        return false;
    }
    std::string h_base, h_vk, h_rank;
    if (!sha256_file(rt / L"ggml-base.dll", h_base, nullptr, force_rehash) ||
        !sha256_file(rt / L"ggml-vulkan.dll", h_vk, nullptr, force_rehash) ||
        !sha256_file(rank, h_rank, nullptr, force_rehash)) {
        return false;
    }
    return to_lower_ascii(h_base) == to_lower_ascii(kExpectedGgmlBaseSha256) &&
           to_lower_ascii(h_vk) == to_lower_ascii(kExpectedGgmlVulkanSha256) &&
           to_lower_ascii(h_rank) == to_lower_ascii(kExpectedRankCsvSha256);
}

} // namespace

bool has_embedded_bundle() {
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(kPayloadResourceId), RT_RCDATA);
    return res != nullptr;
}

EmbeddedBundleStatus ensure_embedded_bundle_extracted(bool force_verify) {
    std::lock_guard<std::mutex> lk(g_bundle_mu);
    if (g_checked && !force_verify && g_cached.extracted_ok) return g_cached;

    EmbeddedBundleStatus st{};
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(kPayloadResourceId), RT_RCDATA);
    if (!res) {
        g_checked = true;
        g_cached = st;
        return st;
    }
    st.embedded_present = true;
    const DWORD pak_sz = SizeofResource(nullptr, res);
    HGLOBAL hglob = LoadResource(nullptr, res);
    const auto* pak = static_cast<const uint8_t*>(hglob ? LockResource(hglob) : nullptr);
    if (!pak || pak_sz < 64 || std::memcmp(pak, "LLMPAK01", 8) != 0) {
        st.error = L"内置运行库资源头损坏";
        g_checked = true;
        g_cached = st;
        return st;
    }

    uint32_t algo = 0;
    uint64_t raw_total = 0;
    uint64_t comp_total = 0;
    uint8_t raw_sha[32]{};
    std::memcpy(&algo, pak + 8, 4);
    std::memcpy(&raw_total, pak + 16, 8);
    std::memcpy(&comp_total, pak + 24, 8);
    std::memcpy(raw_sha, pak + 32, 32);

    if (64 + comp_total > pak_sz || raw_total == 0 || raw_total > 512ull * 1024 * 1024) {
        st.error = L"内置运行库压缩包长度异常";
        g_checked = true;
        g_cached = st;
        return st;
    }

    const std::string raw_sha_hex = bytes_to_hex(raw_sha, 32);
    st.bundle_id = raw_sha_hex.substr(0, 16);
    st.bundle_dir = resolve_bundle_root(st.bundle_id);
    st.runtime_dir = st.bundle_dir / L"runtime";
    st.rank_csv_path = st.bundle_dir / L"rank.csv";

    // Fast path: already extracted & verified
    if (verify_extracted_key_files(st.bundle_dir, raw_sha_hex, force_verify)) {
        st.extracted_ok = true;
        st.extracted_fresh = false;
        g_checked = true;
        g_cached = st;
        return st;
    }

    // Extract fresh using Windows native LZMS decompressor
    DECOMPRESSOR_HANDLE decomp = nullptr;
    if (!CreateDecompressor(static_cast<DWORD>(algo), nullptr, &decomp)) {
        st.error = L"CreateDecompressor 失败: " + format_win_error(GetLastError());
        g_checked = true;
        g_cached = st;
        return st;
    }
    std::vector<uint8_t> raw(static_cast<size_t>(raw_total));
    SIZE_T got_sz = 0;
    const BOOL dec_ok = Decompress(decomp, pak + 64, static_cast<SIZE_T>(comp_total),
                                   raw.data(), raw.size(), &got_sz);
    const DWORD dec_err = GetLastError();
    CloseDecompressor(decomp);
    if (!dec_ok || got_sz != raw_total) {
        st.error = L"内置运行库解压失败: " + format_win_error(dec_err);
        g_checked = true;
        g_cached = st;
        return st;
    }

    uint8_t actual_sha[32]{};
    if (!sha256_buffer(raw.data(), raw.size(), actual_sha) ||
        std::memcmp(actual_sha, raw_sha, 32) != 0) {
        st.error = L"内置运行库整体 SHA-256 校验失败（文件可能损坏）";
        g_checked = true;
        g_cached = st;
        return st;
    }

    if (raw.size() < 16 || std::memcmp(raw.data(), "LLMBND01", 8) != 0) {
        st.error = L"内置归档头格式无效";
        g_checked = true;
        g_cached = st;
        return st;
    }

    uint32_t count = 0;
    std::memcpy(&count, raw.data() + 8, 4);
    size_t pos = 16;
    std::error_code ec;
    fs::create_directories(st.bundle_dir, ec);

    for (uint32_t i = 0; i < count; ++i) {
        if (pos + 44 > raw.size()) {
            st.error = L"内置归档索引截断";
            g_checked = true;
            g_cached = st;
            return st;
        }
        uint32_t plen = 0;
        uint64_t fsz = 0;
        uint8_t fsha[32]{};
        std::memcpy(&plen, raw.data() + pos, 4); pos += 4;
        std::memcpy(&fsz, raw.data() + pos, 8); pos += 8;
        std::memcpy(fsha, raw.data() + pos, 32); pos += 32;
        if (pos + plen + fsz > raw.size()) {
            st.error = L"内置归档文件内容截断";
            g_checked = true;
            g_cached = st;
            return st;
        }
        std::string rel(reinterpret_cast<const char*>(raw.data() + pos), plen);
        pos += plen;
        if (!is_safe_rel_path(rel)) {
            st.error = L"内置归档包含非法路径";
            g_checked = true;
            g_cached = st;
            return st;
        }
        const uint8_t* fdata = raw.data() + pos;
        pos += static_cast<size_t>(fsz);

        uint8_t check_sha[32]{};
        if (!sha256_buffer(fdata, static_cast<size_t>(fsz), check_sha) ||
            std::memcmp(check_sha, fsha, 32) != 0) {
            st.error = L"内置文件哈希校验失败: " + utf8_to_wide(rel);
            g_checked = true;
            g_cached = st;
            return st;
        }

        // Convert forward slashes to Windows backslashes
        std::replace(rel.begin(), rel.end(), '/', '\\');
        const fs::path dst = st.bundle_dir / utf8_to_wide(rel);
        std::wstring werr;
        if (!write_binary_atomic(dst, fdata, static_cast<size_t>(fsz), &werr)) {
            st.error = L"释放内置文件失败 " + utf8_to_wide(rel) + L": " + werr;
            g_checked = true;
            g_cached = st;
            return st;
        }
    }

    st.file_count = count;
    std::string merr;
    atomic_write_utf8_file(st.bundle_dir / L".ready", raw_sha_hex + "\n", &merr);
    st.extracted_ok = true;
    st.extracted_fresh = true;
    g_checked = true;
    g_cached = st;
    return st;
}

} // namespace ll
