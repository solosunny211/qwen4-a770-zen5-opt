#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>

namespace ll {

inline std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) {
        const int n2 = MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (n2 <= 0) return {};
        std::wstring out(static_cast<size_t>(n2), L'\0');
        MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), out.data(), n2);
        return out;
    }
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

inline std::string wide_to_utf8(std::wstring_view ws) {
    if (ws.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), n, nullptr, nullptr);
    return out;
}

inline std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

inline std::wstring to_lower_wide(std::wstring_view s) {
    std::wstring out(s);
    if (!out.empty()) {
        CharLowerBuffW(out.data(), static_cast<DWORD>(out.size()));
    }
    return out;
}

inline std::string trim_ascii(std::string_view s) {
    size_t a = 0;
    size_t b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return std::string(s.substr(a, b - a));
}

inline std::wstring trim_wide(std::wstring_view s) {
    size_t a = 0;
    size_t b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n')) ++a;
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n')) --b;
    return std::wstring(s.substr(a, b - a));
}

inline std::wstring exe_path() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) return {};
        if (len < buf.size() - 1) {
            buf.resize(len);
            return buf;
        }
        buf.resize(buf.size() * 2);
    }
}

inline std::filesystem::path exe_dir() {
    const std::wstring p = exe_path();
    if (p.empty()) return std::filesystem::current_path();
    return std::filesystem::path(p).parent_path();
}

inline std::wstring normalize_path_lower(const std::wstring& path) {
    if (path.empty()) return {};
    DWORD needed = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (needed == 0) return to_lower_wide(path);
    std::wstring buf(needed, L'\0');
    DWORD got = GetFullPathNameW(path.c_str(), needed, buf.data(), nullptr);
    if (got == 0 || got >= needed) return to_lower_wide(path);
    buf.resize(got);
    while (buf.size() > 3 && (buf.back() == L'\\' || buf.back() == L'/')) buf.pop_back();
    return to_lower_wide(buf);
}

inline std::wstring env_var_wide(const wchar_t* name) {
    DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) return {};
    std::wstring buf(needed, L'\0');
    DWORD got = GetEnvironmentVariableW(name, buf.data(), needed);
    if (got == 0 || got >= needed) return {};
    buf.resize(got);
    return buf;
}

inline std::wstring format_hex_mask(uint64_t mask) {
    wchar_t buf[32]{};
    swprintf_s(buf, L"0x%llx", static_cast<unsigned long long>(mask));
    return buf;
}

inline std::string format_hex_mask_utf8(uint64_t mask) {
    char buf[32]{};
    sprintf_s(buf, "0x%llx", static_cast<unsigned long long>(mask));
    return buf;
}

inline std::string format_double(double v, int prec = 2) {
    char fmt[16]{};
    sprintf_s(fmt, "%%.%df", prec);
    char buf[64]{};
    sprintf_s(buf, fmt, v);
    return buf;
}

inline std::wstring format_win_error(DWORD err) {
    wchar_t* msg = nullptr;
    const DWORD n = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, err, 0, reinterpret_cast<LPWSTR>(&msg), 0, nullptr);
    std::wstring out;
    if (n && msg) {
        out = trim_wide(std::wstring_view(msg, n));
        LocalFree(msg);
    }
    wchar_t code[32]{};
    swprintf_s(code, L" (err=%lu)", static_cast<unsigned long>(err));
    return out + code;
}

inline std::wstring quote_win_arg(std::wstring_view arg) {
    const bool need_quotes = arg.empty() || arg.find_first_of(L" \t\n\v\"") != std::wstring_view::npos;
    if (!need_quotes) return std::wstring(arg);
    std::wstring out;
    out.push_back(L'"');
    size_t backslashes = 0;
    for (wchar_t ch : arg) {
        if (ch == L'\\') {
            ++backslashes;
        } else if (ch == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            backslashes = 0;
            out.push_back(ch);
        }
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

inline std::wstring format_timestamp_hms() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[32]{};
    swprintf_s(buf, L"%02u:%02u:%02u", st.wHour, st.wMinute, st.wSecond);
    return buf;
}

inline std::wstring format_timestamp_file() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[32]{};
    swprintf_s(buf, L"%04u%02u%02u_%02u%02u%02u",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

inline bool write_utf8_file(const std::filesystem::path& p, std::string_view content, std::string* err = nullptr) {
    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (err) *err = wide_to_utf8(format_win_error(GetLastError()));
        return false;
    }
    DWORD written = 0;
    size_t offset = 0;
    while (offset < content.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(content.size() - offset, 1u << 20));
        if (!WriteFile(h, content.data() + offset, chunk, &written, nullptr) || written == 0) {
            if (err) *err = wide_to_utf8(format_win_error(GetLastError()));
            CloseHandle(h);
            return false;
        }
        offset += written;
    }
    FlushFileBuffers(h);
    CloseHandle(h);
    return true;
}

inline bool atomic_write_utf8_file(const std::filesystem::path& p, std::string_view content, std::string* err = nullptr) {
    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    std::filesystem::path tmp = p;
    tmp += L".tmp";
    if (!write_utf8_file(tmp, content, err)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD e = GetLastError();
        DeleteFileW(tmp.c_str());
        // Fallback: direct overwrite if target directory forbids rename replace
        if (!write_utf8_file(p, content, err)) {
            if (err && err->empty()) *err = wide_to_utf8(format_win_error(e));
            return false;
        }
    }
    return true;
}

inline bool read_utf8_file(const std::filesystem::path& p, std::string& out, std::string* err = nullptr) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (err) *err = wide_to_utf8(format_win_error(GetLastError()));
        return false;
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > 64 * 1024 * 1024) {
        if (err) *err = "invalid file size";
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(sz.QuadPart));
    size_t offset = 0;
    while (offset < out.size()) {
        DWORD got = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(out.size() - offset, 1u << 20));
        if (!ReadFile(h, out.data() + offset, chunk, &got, nullptr)) {
            if (err) *err = wide_to_utf8(format_win_error(GetLastError()));
            CloseHandle(h);
            return false;
        }
        if (got == 0) {
            out.resize(offset);
            break;
        }
        offset += got;
    }
    CloseHandle(h);
    if (out.size() >= 3 && static_cast<unsigned char>(out[0]) == 0xEF &&
        static_cast<unsigned char>(out[1]) == 0xBB && static_cast<unsigned char>(out[2]) == 0xBF) {
        out.erase(0, 3);
    }
    return true;
}

inline bool dir_is_writable(const std::filesystem::path& dir) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (!std::filesystem::is_directory(dir, ec)) return false;
    const std::filesystem::path probe = dir / (L".write_probe_" + std::to_wstring(GetCurrentProcessId()));
    HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

inline std::filesystem::path resolve_writable_logs_dir(bool& used_fallback) {
    const std::filesystem::path primary = exe_dir() / L"logs";
    if (dir_is_writable(primary)) {
        used_fallback = false;
        return primary;
    }
    used_fallback = true;
    if (auto la = env_var_wide(L"LOCALAPPDATA"); !la.empty()) {
        const std::filesystem::path p = std::filesystem::path(la) / L"LocalLLM-Launcher" / L"logs";
        if (dir_is_writable(p)) return p;
    }
    std::error_code ec;
    const std::filesystem::path tmp = std::filesystem::temp_directory_path(ec) / L"LocalLLM-Launcher" / L"logs";
    std::filesystem::create_directories(tmp, ec);
    return tmp;
}

} // namespace ll
