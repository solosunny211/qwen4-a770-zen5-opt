#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

static std::atomic<bool> g_stop{false};

int wmain(int argc, wchar_t** argv) {
    int port = 19090;
    bool crash_startup = false;
    bool sleep_forever = false;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--port" && i + 1 < argc) port = _wtoi(argv[++i]);
        else if (a == L"--crash-startup") crash_startup = true;
        else if (a == L"--sleep-forever") sleep_forever = true;
    }

    // Print inherited CPU affinity & key env vars immediately at entry
    DWORD_PTR proc_mask = 0, sys_mask = 0;
    GetProcessAffinityMask(GetCurrentProcess(), &proc_mask, &sys_mask);
    wchar_t env_pre[32]{}, env_down[32]{}, env_stats[32]{}, env_budget[32]{};
    GetEnvironmentVariableW(L"GGML_VK_MOE_PRERECORD", env_pre, 32);
    GetEnvironmentVariableW(L"LLAMA_MOE_DEVICE_DOWN", env_down, 32);
    GetEnvironmentVariableW(L"GGML_VK_R8_STATS", env_stats, 32);
    GetEnvironmentVariableW(L"GGML_MOE_CPU_BUDGET", env_budget, 32);

    printf("MOCK_AFFINITY=0x%llx\n", static_cast<unsigned long long>(proc_mask));
    printf("MOCK_ENV_PRERECORD=%ls\n", env_pre);
    printf("MOCK_ENV_DEVICE_DOWN=%ls\n", env_down);
    printf("MOCK_ENV_R8_STATS=%ls\n", env_stats);
    printf("MOCK_ENV_BUDGET=%ls\n", env_budget);
    printf("moe_budget enabled max=14\n");
    printf("static profile loaded from 'mock_rank.csv': 30/30 host layers cached, 2044 experts preloaded\n");
    fflush(stdout);

    if (crash_startup) {
        printf("error: failed to load model 'mock.gguf': vk::OutOfDeviceMemory\n");
        fflush(stdout);
        return 42;
    }

    // Allocate & touch 24 MiB so K32EmptyWorkingSet trim test observes real WS shrink
    std::vector<unsigned char> ballast(24u << 20, 0x5A);
    for (size_t i = 0; i < ballast.size(); i += 4096) ballast[i] = static_cast<unsigned char>(i & 0xFF);

    if (sleep_forever) {
        Sleep(60000);
        return 0;
    }

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 2;
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<u_short>(port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int opt = 1;
    setsockopt(ls, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&opt), sizeof(opt));
    if (bind(ls, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR || listen(ls, 8) == SOCKET_ERROR) {
        printf("couldn't bind HTTP server socket on port %d\n", port);
        fflush(stdout);
        closesocket(ls);
        WSACleanup();
        return 3;
    }

    const ULONGLONG ready_at = GetTickCount64() + 700; // simulate brief 503 loading
    while (!g_stop.load()) {
        SOCKET cs = accept(ls, nullptr, nullptr);
        if (cs == INVALID_SOCKET) break;
        char req[1024]{};
        int n = recv(cs, req, sizeof(req) - 1, 0);
        if (n > 0) {
            std::string body;
            int code = 200;
            const char* ctype = "application/json";
            if (strstr(req, "GET /health")) {
                if (GetTickCount64() < ready_at) {
                    code = 503;
                    body = "{\"error\":{\"message\":\"Loading model\"}}";
                } else {
                    code = 200;
                    body = "{\"status\":\"ok\"}";
                }
            } else if (strstr(req, "GET /metrics")) {
                ctype = "text/plain";
                body =
                    "llamacpp:prompt_tokens_total 120\n"
                    "llamacpp:prompt_seconds_total 0.90\n"
                    "llamacpp:tokens_predicted_total 192\n"
                    "llamacpp:tokens_predicted_seconds_total 4.15\n"
                    "llamacpp:spec_decode_num_draft_tokens_total 100\n"
                    "llamacpp:spec_decode_num_accepted_tokens_total 86\n";
            } else {
                body = "{\"ok\":true}";
            }
            char hdr[256]{};
            sprintf_s(hdr,
                      "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                      code, (code == 200 ? "OK" : "Service Unavailable"), ctype, body.size());
            send(cs, hdr, static_cast<int>(strlen(hdr)), 0);
            send(cs, body.data(), static_cast<int>(body.size()), 0);
        }
        closesocket(cs);
    }

    closesocket(ls);
    WSACleanup();
    return 0;
}
