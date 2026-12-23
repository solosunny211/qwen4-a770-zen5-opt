#include "sysinfo.hpp"

#include "config.hpp"
#include "utf.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <dxgi1_4.h>
#include <iphlpapi.h>
#include <psapi.h>
#include <shellscalingapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <map>
#include <mutex>
#include <vector>

namespace ll {

namespace fs = std::filesystem;

namespace {

uint32_t popcount64(uint64_t x) {
    uint32_t c = 0;
    while (x) {
        x &= (x - 1);
        ++c;
    }
    return c;
}

std::string bytes_to_hex(const uint8_t* data, size_t n) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.resize(n * 2);
    for (size_t i = 0; i < n; ++i) {
        out[i * 2] = kHex[(data[i] >> 4) & 0xF];
        out[i * 2 + 1] = kHex[data[i] & 0xF];
    }
    return out;
}

struct WsaGuard {
    bool ok = false;
    WsaGuard() {
        WSADATA wsa{};
        ok = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    }
    ~WsaGuard() {
        if (ok) WSACleanup();
    }
};

void ensure_wsa() {
    static WsaGuard guard;
    (void)guard;
}

std::wstring query_full_proc_path(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return {};
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        DWORD sz = static_cast<DWORD>(buf.size());
        if (QueryFullProcessImageNameW(h, 0, buf.data(), &sz)) {
            buf.resize(sz);
            CloseHandle(h);
            return buf;
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || buf.size() >= 32768) {
            CloseHandle(h);
            return {};
        }
        buf.resize(buf.size() * 2);
    }
}

std::wstring describe_port_owner(int port) {
    ULONG size = 0;
    GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0);
    if (size == 0) return {};
    std::vector<uint8_t> buf(size);
    if (GetExtendedTcpTable(buf.data(), &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0) != NO_ERROR) {
        return {};
    }
    const auto* tbl = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(buf.data());
    for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
        const auto& row = tbl->table[i];
        const int local_port = ntohs(static_cast<u_short>(row.dwLocalPort));
        if (local_port == port) {
            std::wstring exe = query_full_proc_path(row.dwOwningPid);
            if (!exe.empty()) exe = fs::path(exe).filename().wstring();
            return L"PID=" + std::to_wstring(row.dwOwningPid) +
                   (exe.empty() ? L"" : (L" (" + exe + L")"));
        }
    }
    return {};
}

struct HashCacheEntry {
    uint64_t size = 0;
    uint64_t mtime_low = 0;
    uint64_t mtime_high = 0;
    std::string hex;
};

std::mutex g_hash_mu;
std::map<std::wstring, HashCacheEntry> g_hash_cache;

} // namespace

CpuTopologyPlan plan_cpu_affinity_from_cores(
    const std::vector<uint64_t>& raw_cores,
    uint64_t allowed_mask,
    uint64_t system_mask,
    uint32_t groups,
    uint32_t reserve_desktop_threads) {
    CpuTopologyPlan p{};
    p.processor_groups = groups;
    p.allowed_mask = allowed_mask;
    p.system_mask = system_mask;

    if (groups != 1) {
        p.ok = false;
        p.error = L"检测到多处理器组，保留系统默认亲和性";
        p.inference_mask = allowed_mask;
        const uint32_t avail = popcount64(allowed_mask);
        p.inference_threads = (avail > reserve_desktop_threads) ? (avail - reserve_desktop_threads) : 1u;
        return p;
    }

    std::vector<uint64_t> cores;
    for (uint64_t m : raw_cores) {
        if (m != 0) cores.push_back(m);
    }
    std::sort(cores.begin(), cores.end());
    p.core_masks = cores;
    p.physical_cores = static_cast<uint32_t>(cores.size());
    uint64_t union_mask = 0;
    for (uint64_t m : cores) union_mask |= m;
    p.logical_threads = popcount64(union_mask);

    if (allowed_mask == 0 || cores.empty()) {
        p.ok = false;
        p.error = L"CPU 拓扑为空或亲和性掩码无效";
        return p;
    }

    const uint32_t avail_threads = popcount64(allowed_mask);
    if (reserve_desktop_threads == 0 || avail_threads <= 1) {
        p.ok = true;
        p.inference_mask = allowed_mask;
        p.desktop_mask = 0;
        p.inference_threads = std::max(1u, avail_threads);
        return p;
    }

    // Clamp so inference always keeps at least 1 logical thread
    const uint32_t target_reserve = std::min(reserve_desktop_threads, avail_threads - 1);

    uint64_t reserved = 0;
    // First reserve whole highest physical core(s) while staying <= target_reserve
    for (auto it = cores.rbegin(); it != cores.rend(); ++it) {
        const uint64_t cand = (*it) & allowed_mask;
        if (cand == 0) continue;
        const uint32_t cur_cnt = popcount64(reserved);
        if (cur_cnt >= target_reserve) break;
        const uint32_t cand_cnt = popcount64(cand);
        const uint64_t remaining = allowed_mask & ~(reserved | cand);
        if (remaining == 0) continue;
        if (cur_cnt + cand_cnt <= target_reserve) {
            reserved |= cand;
        } else {
            // Odd target (e.g., reserve 1 or 3 on a 2-way SMT CPU): take highest logical threads from this core
            for (int b = 63; b >= 0 && popcount64(reserved) < target_reserve; --b) {
                if ((cand >> b) & 1ull) {
                    const uint64_t bit = 1ull << b;
                    if ((allowed_mask & ~(reserved | bit)) != 0) reserved |= bit;
                }
            }
            break;
        }
    }

    if (reserved == 0) {
        for (int b = 63; b >= 0 && popcount64(reserved) < target_reserve; --b) {
            if ((allowed_mask >> b) & 1ull) {
                const uint64_t bit = 1ull << b;
                if ((allowed_mask & ~(reserved | bit)) != 0) reserved |= bit;
            }
        }
    }

    p.desktop_mask = reserved;
    p.inference_mask = allowed_mask & ~reserved;
    p.inference_threads = popcount64(p.inference_mask);
    for (uint32_t bit = 0; bit < 64; ++bit) {
        if ((reserved >> bit) & 1ull) p.desktop_cpu_ids.push_back(bit);
    }
    p.exact_smt_reserve = (cores.size() == 8 && popcount64(union_mask) == 16 &&
                           p.desktop_mask == 0xc000ull && p.inference_mask == 0x3fffull);
    p.ok = (p.inference_threads > 0);
    return p;
}

CpuTopologyPlan detect_cpu_topology(uint32_t reserve_desktop_threads) {
    DWORD_PTR proc_mask = 0;
    DWORD_PTR sys_mask = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &proc_mask, &sys_mask)) {
        CpuTopologyPlan err{};
        err.error = L"GetProcessAffinityMask 失败: " + format_win_error(GetLastError());
        return err;
    }

    DWORD needed = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &needed);
    if (needed == 0) {
        CpuTopologyPlan err{};
        err.error = L"GetLogicalProcessorInformationEx 失败: " + format_win_error(GetLastError());
        return err;
    }
    std::vector<uint8_t> buf(needed);
    if (!GetLogicalProcessorInformationEx(
            RelationProcessorCore,
            reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()),
            &needed)) {
        CpuTopologyPlan err{};
        err.error = L"GetLogicalProcessorInformationEx 读取失败: " + format_win_error(GetLastError());
        return err;
    }

    std::vector<uint64_t> cores;
    uint32_t max_group = 0;
    bool multi_group = false;
    size_t offset = 0;
    while (offset + sizeof(DWORD) * 2 <= needed) {
        const auto* info = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data() + offset);
        if (info->Size == 0 || offset + info->Size > needed) break;
        if (info->Relationship == RelationProcessorCore) {
            if (info->Processor.GroupCount != 1 || info->Processor.GroupMask[0].Group != 0) {
                multi_group = true;
                max_group = std::max<uint32_t>(max_group, info->Processor.GroupCount);
            } else {
                cores.push_back(static_cast<uint64_t>(info->Processor.GroupMask[0].Mask));
            }
        }
        offset += info->Size;
    }

    return plan_cpu_affinity_from_cores(
        cores,
        static_cast<uint64_t>(proc_mask),
        static_cast<uint64_t>(sys_mask),
        multi_group ? std::max<uint32_t>(2u, max_group) : 1u,
        reserve_desktop_threads);
}

std::wstring format_reserved_cpus_short(const CpuTopologyPlan& cpu) {
    if (!cpu.ok) return L"默认调度";
    if (cpu.desktop_cpu_ids.empty()) return L"全核推理 (未预留)";
    std::wstring s = L"留 ";
    for (size_t i = 0; i < cpu.desktop_cpu_ids.size(); ++i) {
        if (i) s += L",";
        s += std::to_wstring(cpu.desktop_cpu_ids[i]);
    }
    s += L" 给桌面";
    return s;
}

std::wstring format_gpu_short_name(const std::wstring& full_name) {
    if (full_name.empty()) return L"未知 GPU";
    std::wstring out;
    out.reserve(full_name.size());
    for (size_t i = 0; i < full_name.size(); ++i) {
        if (full_name.compare(i, 3, L"(R)") == 0 || full_name.compare(i, 4, L"(TM)") == 0) {
            i += (full_name[i + 1] == L'R') ? 2 : 3;
            continue;
        }
        if (full_name.compare(i, 9, L" Graphics") == 0) {
            i += 8;
            continue;
        }
        out.push_back(full_name[i]);
    }
    return trim_wide(out);
}

MemorySnapshot query_system_memory() {
    MemorySnapshot s{};
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (!GlobalMemoryStatusEx(&ms)) return s;
    constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
    s.ok = true;
    s.total_ram_gib = static_cast<double>(ms.ullTotalPhys) / kGiB;
    s.avail_ram_gib = static_cast<double>(ms.ullAvailPhys) / kGiB;
    s.total_commit_gib = static_cast<double>(ms.ullTotalPageFile) / kGiB;
    s.avail_commit_gib = static_cast<double>(ms.ullAvailPageFile) / kGiB;
    s.memory_load_pct = ms.dwMemoryLoad;
    return s;
}

GpuMemoryInfo query_best_gpu_memory() {
    GpuMemoryInfo best{};
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) || !factory) {
        return best;
    }
    constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
    for (UINT idx = 0;; ++idx) {
        IDXGIAdapter1* adapter = nullptr;
        if (factory->EnumAdapters1(idx, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        if (!adapter) continue;

        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            GpuMemoryInfo cur{};
            cur.ok = true;
            cur.name = desc.Description;
            cur.vendor_id = desc.VendorId;
            cur.device_id = desc.DeviceId;
            cur.dedicated_total_gib = static_cast<double>(desc.DedicatedVideoMemory) / kGiB;
            cur.shared_total_gib = static_cast<double>(desc.SharedSystemMemory) / kGiB;
            cur.dedicated_budget_gib = cur.dedicated_total_gib;

            IDXGIAdapter3* adapter3 = nullptr;
            if (SUCCEEDED(adapter->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&adapter3))) &&
                adapter3) {
                DXGI_QUERY_VIDEO_MEMORY_INFO local_info{};
                if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local_info))) {
                    cur.dedicated_budget_gib = static_cast<double>(local_info.Budget) / kGiB;
                    cur.dedicated_usage_gib = static_cast<double>(local_info.CurrentUsage) / kGiB;
                    cur.dedicated_free_gib = std::max(0.0, cur.dedicated_budget_gib - cur.dedicated_usage_gib);
                }
                DXGI_QUERY_VIDEO_MEMORY_INFO nonlocal_info{};
                if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &nonlocal_info))) {
                    cur.shared_usage_gib = static_cast<double>(nonlocal_info.CurrentUsage) / kGiB;
                }
                adapter3->Release();
            }

            const bool cur_intel_dgpu = (cur.vendor_id == 0x8086 && cur.dedicated_total_gib > 2.0);
            const bool best_intel_dgpu = (best.ok && best.vendor_id == 0x8086 && best.dedicated_total_gib > 2.0);
            if (!best.ok || (cur_intel_dgpu && !best_intel_dgpu) ||
                (cur_intel_dgpu == best_intel_dgpu && cur.dedicated_total_gib > best.dedicated_total_gib)) {
                best = std::move(cur);
            }
        }
        adapter->Release();
    }
    factory->Release();
    return best;
}

bool sha256_file(const fs::path& path, std::string& out_hex, std::wstring* err,
                 bool force_rehash, bool* out_from_cache) {
    out_hex.clear();
    if (out_from_cache) *out_from_cache = false;

    HANDLE hf = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                            OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (hf == INVALID_HANDLE_VALUE) {
        if (err) *err = format_win_error(GetLastError());
        return false;
    }

    BY_HANDLE_FILE_INFORMATION fi{};
    const bool has_fi = (GetFileInformationByHandle(hf, &fi) != 0);
    const uint64_t fsize = has_fi ? ((uint64_t(fi.nFileSizeHigh) << 32) | fi.nFileSizeLow) : 0;
    const std::wstring cache_key = normalize_path_lower(path.wstring());

    if (has_fi && !force_rehash) {
        std::lock_guard<std::mutex> lk(g_hash_mu);
        auto it = g_hash_cache.find(cache_key);
        if (it != g_hash_cache.end() &&
            it->second.size == fsize &&
            it->second.mtime_low == fi.ftLastWriteTime.dwLowDateTime &&
            it->second.mtime_high == fi.ftLastWriteTime.dwHighDateTime) {
            out_hex = it->second.hex;
            if (out_from_cache) *out_from_cache = true;
            CloseHandle(hf);
            return true;
        }
    }

    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    if (st != 0) {
        CloseHandle(hf);
        if (err) *err = L"BCryptOpenAlgorithmProvider failed";
        return false;
    }

    DWORD obj_len = 0, cb_data = 0;
    st = BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_len), sizeof(obj_len), &cb_data, 0);
    if (st != 0 || obj_len == 0) {
        BCryptCloseAlgorithmProvider(alg, 0);
        CloseHandle(hf);
        if (err) *err = L"BCryptGetProperty(OBJECT_LENGTH) failed";
        return false;
    }

    std::vector<uint8_t> hash_obj(obj_len);
    st = BCryptCreateHash(alg, &hash, hash_obj.data(), obj_len, nullptr, 0, 0);
    if (st != 0) {
        BCryptCloseAlgorithmProvider(alg, 0);
        CloseHandle(hf);
        if (err) *err = L"BCryptCreateHash failed";
        return false;
    }

    constexpr size_t kChunk = 1u << 20; // 1 MiB chunk keeps peak RAM low
    std::vector<uint8_t> buf(kChunk);
    bool ok = true;
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(hf, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) {
            if (err) *err = format_win_error(GetLastError());
            ok = false;
            break;
        }
        if (got == 0) break;
        st = BCryptHashData(hash, buf.data(), got, 0);
        if (st != 0) {
            if (err) *err = L"BCryptHashData failed";
            ok = false;
            break;
        }
    }

    uint8_t digest[32]{};
    if (ok) {
        st = BCryptFinishHash(hash, digest, sizeof(digest), 0);
        if (st != 0) {
            if (err) *err = L"BCryptFinishHash failed";
            ok = false;
        } else {
            out_hex = bytes_to_hex(digest, sizeof(digest));
        }
    }

    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(hf);

    if (ok && has_fi) {
        std::lock_guard<std::mutex> lk(g_hash_mu);
        g_hash_cache[cache_key] = HashCacheEntry{
            fsize, fi.ftLastWriteTime.dwLowDateTime, fi.ftLastWriteTime.dwHighDateTime, out_hex};
    }
    return ok;
}

std::vector<DllHashResult> verify_runtime_bundle(const fs::path& runtime_dir, bool force_rehash) {
    struct Spec {
        const wchar_t* name;
        const char* expected;
        bool required_exact;
    };
    const Spec specs[] = {
        {L"ggml-base.dll", kExpectedGgmlBaseSha256, true},
        {L"ggml-vulkan.dll", kExpectedGgmlVulkanSha256, true},
        {L"llama-server.exe", kExpectedLlamaServerSha256, false},
        {L"ggml-cpu-zen4.dll", kExpectedGgmlCpuZen4Sha256, false},
    };

    std::vector<DllHashResult> results;
    for (const auto& s : specs) {
        DllHashResult r{};
        r.filename = s.name;
        r.full_path = runtime_dir / s.name;
        r.expected_sha256 = s.expected;
        r.required_exact = s.required_exact;
        std::error_code ec;
        r.exists = fs::is_regular_file(r.full_path, ec);
        if (!r.exists) {
            r.error = L"文件不存在";
        } else if (!sha256_file(r.full_path, r.actual_sha256, &r.error, force_rehash, &r.from_cache)) {
            r.hash_match = false;
        } else {
            r.hash_match = (to_lower_ascii(r.actual_sha256) == to_lower_ascii(r.expected_sha256));
        }
        results.push_back(std::move(r));
    }
    return results;
}

bool is_tcp_port_available(const std::wstring& host, int port, std::wstring* err) {
    if (port < 1 || port > 65535) {
        if (err) *err = L"端口超出范围 (1..65535)";
        return false;
    }
    ensure_wsa();

    std::wstring bind_host = host.empty() ? L"127.0.0.1" : host;
    if (to_lower_wide(bind_host) == L"localhost") bind_host = L"127.0.0.1";
    const std::string host_u8 = wide_to_utf8(bind_host);
    char port_str[16]{};
    sprintf_s(port_str, "%d", port);

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_NUMERICHOST | AI_PASSIVE;

    addrinfo* res = nullptr;
    if (getaddrinfo(host_u8.c_str(), port_str, &hints, &res) != 0 || !res) {
        hints.ai_family = AF_INET;
        hints.ai_flags = AI_PASSIVE;
        if (getaddrinfo("127.0.0.1", port_str, &hints, &res) != 0 || !res) {
            if (err) *err = L"监听地址解析失败: " + bind_host;
            return false;
        }
    }

    SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s == INVALID_SOCKET) {
        const int e = WSAGetLastError();
        freeaddrinfo(res);
        if (err) *err = format_win_error(static_cast<DWORD>(e));
        return false;
    }

    const int exclusive = 1;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));

    const int rc = bind(s, res->ai_addr, static_cast<int>(res->ai_addrlen));
    const int bind_err = (rc == SOCKET_ERROR) ? WSAGetLastError() : 0;
    closesocket(s);
    freeaddrinfo(res);
    if (rc == SOCKET_ERROR) {
        if (err) {
            if (bind_err == WSAEADDRINUSE) {
                const std::wstring owner = describe_port_owner(port);
                *err = L"端口已被占用" + (owner.empty() ? L"" : (L" · " + owner));
            } else if (bind_err == WSAEACCES) {
                *err = L"端口被系统保留或无权限绑定 (WSAEACCES)";
            } else if (bind_err == WSAEADDRNOTAVAIL) {
                *err = L"监听地址在当前主机不可用: " + bind_host;
            } else {
                *err = L"端口绑定失败 (" + std::to_wstring(bind_err) + L")";
            }
        }
        return false;
    }
    return true;
}

int find_available_port(const std::wstring& host, int start_port, int max_steps) {
    for (int i = 0; i <= max_steps; ++i) {
        const int p = start_port + i;
        if (p > 65535) break;
        if (is_tcp_port_available(host, p)) return p;
    }
    return 0;
}

std::vector<RunningProcInfo> find_running_llama_servers(uint32_t ignore_pid) {
    std::vector<RunningProcInfo> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (ignore_pid != 0 && pe.th32ProcessID == ignore_pid) continue;
            if (to_lower_wide(pe.szExeFile) == L"llama-server.exe") {
                RunningProcInfo info{};
                info.pid = pe.th32ProcessID;
                info.exe_name = pe.szExeFile;
                info.full_path = query_full_proc_path(pe.th32ProcessID);
                out.push_back(std::move(info));
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return out;
}

double query_process_working_set_mib(HANDLE hProcess) {
    if (!hProcess) return 0.0;
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof(pmc);
    if (!K32GetProcessMemoryInfo(hProcess, &pmc, sizeof(pmc))) return 0.0;
    return static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
}

bool trim_process_working_set(HANDLE hProcess, std::wstring* err) {
    if (!hProcess) {
        if (err) *err = L"无效进程句柄";
        return false;
    }
    if (!K32EmptyWorkingSet(hProcess)) {
        if (err) *err = format_win_error(GetLastError());
        return false;
    }
    return true;
}

bool get_process_affinity_mask(HANDLE hProcess, uint64_t& out_mask, std::wstring* err) {
    DWORD_PTR pm = 0, sm = 0;
    if (!GetProcessAffinityMask(hProcess, &pm, &sm)) {
        if (err) *err = format_win_error(GetLastError());
        return false;
    }
    out_mask = static_cast<uint64_t>(pm);
    return true;
}

bool set_process_affinity_mask(HANDLE hProcess, uint64_t mask, std::wstring* err) {
    if (!SetProcessAffinityMask(hProcess, static_cast<DWORD_PTR>(mask))) {
        if (err) *err = format_win_error(GetLastError());
        return false;
    }
    return true;
}

UINT query_monitor_dpi_at_cursor(RECT* out_work_area) {
    POINT pt{};
    GetCursorPos(&pt);
    HMONITOR hmon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    if (out_work_area) {
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(hmon, &mi)) {
            *out_work_area = mi.rcWork;
        } else {
            out_work_area->left = 0;
            out_work_area->top = 0;
            out_work_area->right = GetSystemMetrics(SM_CXSCREEN);
            out_work_area->bottom = GetSystemMetrics(SM_CYSCREEN);
        }
    }
    UINT dx = 96, dy = 96;
    HMODULE shcore = LoadLibraryW(L"Shcore.dll");
    if (shcore) {
        using Fn = HRESULT(WINAPI*)(HMONITOR, MONITOR_DPI_TYPE, UINT*, UINT*);
        auto fn = reinterpret_cast<Fn>(GetProcAddress(shcore, "GetDpiForMonitor"));
        if (fn && SUCCEEDED(fn(hmon, MDT_EFFECTIVE_DPI, &dx, &dy)) && dx > 0) {
            FreeLibrary(shcore);
            return dx;
        }
        FreeLibrary(shcore);
    }
    const UINT sys = GetDpiForSystem();
    return sys ? sys : 96u;
}

UINT query_window_dpi_safe(HWND hwnd) {
    if (hwnd) {
        const UINT d = GetDpiForWindow(hwnd);
        if (d > 0) return d;
    }
    return query_monitor_dpi_at_cursor(nullptr);
}

ExternalDepsCheck check_external_deps_in_dirs(const fs::path& runtime_dir,
                                              const std::vector<std::wstring>& search_dirs,
                                              bool allow_path_search) {
    ExternalDepsCheck res{};
    std::error_code ec;
    auto exists_anywhere = [&](const wchar_t* dll_name) -> bool {
        if (!runtime_dir.empty() && fs::is_regular_file(runtime_dir / dll_name, ec)) {
            return true;
        }
        for (const auto& dir : search_dirs) {
            if (!dir.empty() && fs::is_regular_file(fs::path(dir) / dll_name, ec)) {
                return true;
            }
        }
        if (allow_path_search) {
            wchar_t found[MAX_PATH]{};
            if (SearchPathW(nullptr, dll_name, nullptr, static_cast<DWORD>(std::size(found)), found, nullptr) > 0) {
                return true;
            }
        }
        return false;
    };

    static const wchar_t* const kVcDlls[] = {
        L"MSVCP140.dll",
        L"VCRUNTIME140.dll",
        L"VCRUNTIME140_1.dll",
        L"VCOMP140.DLL",
    };
    for (const wchar_t* d : kVcDlls) {
        if (!exists_anywhere(d)) res.missing_vcredist.push_back(d);
    }
    res.missing_vulkan = !exists_anywhere(L"vulkan-1.dll");
    res.ok = res.missing_vcredist.empty() && !res.missing_vulkan;

    if (res.ok) {
        res.summary = L"VC++ 2015-2022 运行库 (x64) 与 Vulkan 驱动 (vulkan-1.dll) 均已就绪";
    } else {
        std::wstring parts;
        if (!res.missing_vcredist.empty()) {
            parts += L"缺少 Microsoft VC++ 2015-2022 运行库 (x64): ";
            for (size_t i = 0; i < res.missing_vcredist.size(); ++i) {
                if (i) parts += L", ";
                parts += res.missing_vcredist[i];
            }
            parts += L"（请安装微软官方 VC++ x64 运行库）";
        }
        if (res.missing_vulkan) {
            if (!parts.empty()) parts += L"；";
            parts += L"缺少 vulkan-1.dll（请安装或更新显卡驱动）";
        }
        res.summary = std::move(parts);
    }
    return res;
}

ExternalDepsCheck check_external_runtime_deps(const fs::path& runtime_dir) {
    std::vector<std::wstring> dirs;
    wchar_t sys_dir[MAX_PATH]{};
    const UINT n = GetSystemDirectoryW(sys_dir, static_cast<UINT>(std::size(sys_dir)));
    if (n > 0 && n < std::size(sys_dir)) dirs.emplace_back(sys_dir, n);
    return check_external_deps_in_dirs(runtime_dir, dirs, true);
}

} // namespace ll
