#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <bcrypt.h>
#include <compressapi.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

bool sha256_bytes(const uint8_t* data, size_t len, uint8_t out[32]) {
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
    if (ok && len > 0) {
        size_t off = 0;
        while (off < len && ok) {
            const ULONG chunk = static_cast<ULONG>(std::min<size_t>(len - off, 1u << 24));
            ok = (BCryptHashData(hash, const_cast<PUCHAR>(data + off), chunk, 0) == 0);
            off += chunk;
        }
    }
    if (ok) ok = (BCryptFinishHash(hash, out, 32, 0) == 0);
    if (hash) BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

std::string wide_to_utf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), n, nullptr, nullptr);
    return out;
}

bool read_file_all(const fs::path& p, std::vector<uint8_t>& out) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > 512ll * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(sz.QuadPart));
    size_t off = 0;
    while (off < out.size()) {
        DWORD got = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(out.size() - off, 1u << 22));
        if (!ReadFile(h, out.data() + off, chunk, &got, nullptr) || got == 0) {
            CloseHandle(h);
            return false;
        }
        off += got;
    }
    CloseHandle(h);
    return true;
}

void append_bytes(std::vector<uint8_t>& dst, const void* p, size_t n) {
    const auto* b = static_cast<const uint8_t*>(p);
    dst.insert(dst.end(), b, b + n);
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 4) {
        std::wcerr << L"Usage: pack_payload <runtime_dir> <rank_csv> <out_pak>\n";
        return 2;
    }
    const fs::path rt_dir(argv[1]);
    const fs::path rank_csv(argv[2]);
    const fs::path out_pak(argv[3]);

    struct Item {
        fs::path src;
        std::string rel_utf8;
    };
    std::vector<Item> items;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(rt_dir, ec)) {
        if (ec) break;
        if (!e.is_regular_file(ec)) continue;
        std::wstring ext = e.path().extension().wstring();
        std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
        if (ext == L".exe" || ext == L".dll") {
            items.push_back(Item{e.path(), "runtime/" + wide_to_utf8(e.path().filename().wstring())});
        }
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        return a.rel_utf8 < b.rel_utf8;
    });
    if (fs::is_regular_file(rank_csv, ec)) {
        items.push_back(Item{rank_csv, "rank.csv"});
    } else {
        std::wcerr << L"[ERR] rank.csv not found: " << rank_csv.wstring() << L"\n";
        return 1;
    }
    if (items.empty()) {
        std::wcerr << L"[ERR] No runtime files found in " << rt_dir.wstring() << L"\n";
        return 1;
    }

    // Build uncompressed archive stream
    std::vector<uint8_t> raw;
    raw.reserve(105u << 20);
    const char magic[8] = {'L', 'L', 'M', 'B', 'N', 'D', '0', '1'};
    const uint32_t count = static_cast<uint32_t>(items.size());
    const uint32_t reserved = 0;
    append_bytes(raw, magic, 8);
    append_bytes(raw, &count, 4);
    append_bytes(raw, &reserved, 4);

    for (const auto& it : items) {
        std::vector<uint8_t> fdata;
        if (!read_file_all(it.src, fdata)) {
            std::wcerr << L"[ERR] Failed reading " << it.src.wstring() << L"\n";
            return 1;
        }
        uint8_t fsha[32]{};
        if (!sha256_bytes(fdata.data(), fdata.size(), fsha)) {
            std::wcerr << L"[ERR] SHA-256 failed for " << it.src.wstring() << L"\n";
            return 1;
        }
        const uint32_t plen = static_cast<uint32_t>(it.rel_utf8.size());
        const uint64_t fsz = static_cast<uint64_t>(fdata.size());
        append_bytes(raw, &plen, 4);
        append_bytes(raw, &fsz, 8);
        append_bytes(raw, fsha, 32);
        append_bytes(raw, it.rel_utf8.data(), it.rel_utf8.size());
        append_bytes(raw, fdata.data(), fdata.size());
    }

    uint8_t raw_sha[32]{};
    if (!sha256_bytes(raw.data(), raw.size(), raw_sha)) {
        std::wcerr << L"[ERR] Failed hashing raw archive\n";
        return 1;
    }

    // Compress using Windows native LZMS (high ratio across x64 DLLs + SPIR-V shaders)
    COMPRESSOR_HANDLE comp = nullptr;
    if (!CreateCompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &comp)) {
        std::wcerr << L"[ERR] CreateCompressor(LZMS) failed: " << GetLastError() << L"\n";
        return 1;
    }
    SIZE_T needed = 0;
    Compress(comp, raw.data(), raw.size(), nullptr, 0, &needed);
    if (needed == 0) needed = raw.size() + (1u << 20);
    std::vector<uint8_t> compressed(needed);
    SIZE_T comp_sz = 0;
    if (!Compress(comp, raw.data(), raw.size(), compressed.data(), compressed.size(), &comp_sz)) {
        std::wcerr << L"[ERR] Compress(LZMS) failed: " << GetLastError() << L"\n";
        CloseCompressor(comp);
        return 1;
    }
    CloseCompressor(comp);
    compressed.resize(comp_sz);

    // Write LLMPAK01 file
    if (out_pak.has_parent_path()) fs::create_directories(out_pak.parent_path(), ec);
    HANDLE ho = CreateFileW(out_pak.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    if (ho == INVALID_HANDLE_VALUE) {
        std::wcerr << L"[ERR] Failed creating " << out_pak.wstring() << L"\n";
        return 1;
    }
    const char pak_magic[8] = {'L', 'L', 'M', 'P', 'A', 'K', '0', '1'};
    const uint32_t algo = COMPRESS_ALGORITHM_LZMS;
    const uint64_t raw_total = static_cast<uint64_t>(raw.size());
    const uint64_t comp_total = static_cast<uint64_t>(compressed.size());
    auto write_all = [&](const void* p, size_t n) -> bool {
        const auto* b = static_cast<const uint8_t*>(p);
        size_t off = 0;
        while (off < n) {
            DWORD w = 0;
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(n - off, 1u << 22));
            if (!WriteFile(ho, b + off, chunk, &w, nullptr) || w == 0) return false;
            off += w;
        }
        return true;
    };
    bool ok = write_all(pak_magic, 8) &&
              write_all(&algo, 4) &&
              write_all(&reserved, 4) &&
              write_all(&raw_total, 8) &&
              write_all(&comp_total, 8) &&
              write_all(raw_sha, 32) &&
              write_all(compressed.data(), compressed.size());
    CloseHandle(ho);
    if (!ok) {
        std::wcerr << L"[ERR] Write failed\n";
        return 1;
    }

    const double raw_mib = static_cast<double>(raw.size()) / (1024.0 * 1024.0);
    const double cmp_mib = static_cast<double>(compressed.size() + 64) / (1024.0 * 1024.0);
    printf("[OK] Packed %u files: %.2f MiB raw -> %.2f MiB LZMS (%.1f%% ratio) -> %ls\n",
           count, raw_mib, cmp_mib, 100.0 * cmp_mib / raw_mib, out_pak.c_str());
    return 0;
}
