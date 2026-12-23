#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace ll {

inline constexpr int kPayloadResourceId = 201;

struct EmbeddedBundleStatus {
    bool embedded_present = false;
    bool extracted_ok = false;
    bool extracted_fresh = false;
    std::string bundle_id;
    std::filesystem::path bundle_dir;
    std::filesystem::path runtime_dir;
    std::filesystem::path rank_csv_path;
    uint32_t file_count = 0;
    std::wstring error;
};

// Returns true if this EXE was compiled with the embedded Round 8 FINAL payload (RCDATA #201).
bool has_embedded_bundle();

// Ensures the embedded Round 8 FINAL runtime + rank.csv are extracted & SHA-256 verified.
// Safe to call repeatedly; caches result after first verified extraction in the same process.
EmbeddedBundleStatus ensure_embedded_bundle_extracted(bool force_verify = false);

} // namespace ll
