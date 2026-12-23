#include "gui.hpp"

#include "bundle.hpp"
#include "launch_plan.hpp"
#include "server_host.hpp"
#include "sysinfo.hpp"
#include "utf.hpp"

#include <commdlg.h>
#include <d2d1.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <functional>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

namespace ll {

namespace fs = std::filesystem;

namespace {

constexpr UINT WM_APP_LOG_READY = WM_APP + 1;
constexpr UINT WM_APP_STATUS = WM_APP + 2;
constexpr UINT WM_APP_PREFLIGHT = WM_APP + 3;
constexpr UINT WM_APP_WORKER_DONE = WM_APP + 4;
constexpr UINT WM_APP_TRAY = WM_APP + 10;

constexpr UINT kTrayIconId = 1;
constexpr UINT_PTR kTimerAnim = 1;
constexpr UINT_PTR kTimerSysRefresh = 2;

constexpr int IDC_EDT_HOST = 1001;
constexpr int IDC_EDT_PORT = 1002;
constexpr int IDC_EDT_ALIAS = 1003;
constexpr int IDC_EDT_RT = 1004;
constexpr int IDC_EDT_MMPROJ = 1005;
constexpr int IDC_EDT_RANK = 1006;
constexpr int IDC_EDT_OV_URL = 1010;
constexpr int IDC_EDT_OV_MODEL = 1011;
constexpr int IDC_EDT_OV_KEY = 1012;
constexpr int IDC_EDT_API_URL = 1013;
constexpr int IDC_EDT_API_MODEL = 1014;
constexpr int IDC_EDT_API_KEY = 1015;
constexpr int IDC_EDT_API_CHAT = 1016;
constexpr int IDC_EDT_API_TPL = 1017;

constexpr int IDM_TRAY_SHOW = 500;
constexpr int IDM_TRAY_START = 501;
constexpr int IDM_TRAY_STOP = 502;
constexpr int IDM_TRAY_RESTART = 503;
constexpr int IDM_TRAY_TRIM = 504;
constexpr int IDM_TRAY_WEBUI = 505;
constexpr int IDM_TRAY_COPY_API = 506;
constexpr int IDM_TRAY_EXIT = 507;

template <typename T>
void safe_release(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

inline D2D1_COLOR_F hex_c(uint32_t rgb, float a = 1.0f) {
    return D2D1::ColorF(
        ((rgb >> 16) & 0xFF) / 255.0f,
        ((rgb >> 8) & 0xFF) / 255.0f,
        (rgb & 0xFF) / 255.0f,
        a);
}

namespace Col {
inline constexpr uint32_t BgWindow = 0xF5F5F7;
inline constexpr uint32_t BgSidebar = 0xEBEBF0;
inline constexpr uint32_t BgCard = 0xFFFFFF;
inline constexpr uint32_t BgSurface = 0xF2F2F7;
inline constexpr uint32_t BgSurfaceHover = 0xE6E6EC;
inline constexpr uint32_t BgSurfaceDown = 0xDADAE2;
inline constexpr uint32_t BgSegTrack = 0xE5E5EA;
inline constexpr uint32_t BgSidebarSel = 0xDCDCE3;
inline constexpr uint32_t BgTerminal = 0x1C1C1E;
inline constexpr uint32_t BgTerminalBar = 0x262629;
inline constexpr uint32_t Border = 0xE5E5EA;
inline constexpr uint32_t BorderStrong = 0xD1D1D6;
inline constexpr uint32_t TextPrimary = 0x1D1D1F;
inline constexpr uint32_t TextSecondary = 0x6E6E73;
inline constexpr uint32_t TextTertiary = 0x8E8E93;
inline constexpr uint32_t Blue = 0x007AFF;
inline constexpr uint32_t BlueHover = 0x0066D6;
inline constexpr uint32_t BlueSoft = 0xE8F2FF;
inline constexpr uint32_t Indigo = 0x5856D6;
inline constexpr uint32_t Green = 0x34C759;
inline constexpr uint32_t GreenDark = 0x1F8E3D;
inline constexpr uint32_t GreenSoft = 0xE8F8ED;
inline constexpr uint32_t Amber = 0xFF9500;
inline constexpr uint32_t AmberDark = 0xB86800;
inline constexpr uint32_t AmberSoft = 0xFFF4E5;
inline constexpr uint32_t Red = 0xFF3B30;
inline constexpr uint32_t RedHover = 0xE02D22;
inline constexpr uint32_t RedSoft = 0xFFECEB;
inline constexpr uint32_t PurpleSoft = 0xF0EFFF;
} // namespace Col

enum class HitId {
    None = 0,
    NavOverview,
    NavApi,
    NavSettings,
    NavDiagnostics,

    BannerDismiss,
    BannerActionLogs,
    BannerActionRecheck,

    BtnStart,
    BtnStop,
    BtnRestart,
    BtnWebUI,
    BtnCopyApi,
    BtnTrim,
    BtnDryRun,
    BtnRefreshModels,
    BtnBrowseModel,
    ModelDropdown,
    PresetSeg0,
    PresetSeg1,
    PresetSeg2,

    ApiGoTab,
    ApiCopyUrl,
    ApiCopyModel,
    ApiCopyKey,
    ApiCopyChatUrl,
    ApiCopyAll,
    ApiCopyAgentCoding,
    ApiCopyAgentChat,
    ApiTplSeg0,
    ApiTplSeg1,
    ApiTplSeg2,
    ApiCopyTemplate,

    TermCopy,
    TermClear,
    TermOpenLogs,
    TermExpand,
    TermExport,

    CtxDropdown,
    CpuRes0,
    CpuRes1,
    CpuRes2,
    CpuRes4,
    MtpSegAuto,
    MtpSegOn,
    MtpSegOff,
    TglAutoPort,
    TglNoBsamp,
    TglWebUI,
    TglTrim,
    TglRank,
    TglBelowNormal,
    TglMinTray,
    BtnBrowseRt,
    BtnResetRt,
    BtnBrowseMmproj,
    BtnClearMmproj,
    BtnBrowseRank,
    BtnResetRank,
    BtnResetDefaults,
    BtnSaveConfig,

    DiagSub0,
    DiagSub1,
    DiagSub2,
    DiagRecheck,
    PreviewCopyCmd,
    PreviewCopyJson,

    PopoverBackdrop,
    ModelItemBase = 1000,
    CtxItemBase = 2000,
};

struct HitBox {
    D2D1_RECT_F rc{};
    HitId id = HitId::None;
    int param = 0;
};

inline bool pt_in_rect(float x, float y, const D2D1_RECT_F& r) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

std::wstring format_ctx_short(int ctx) {
    if (ctx >= 1024 && ctx % 1024 == 0) {
        return std::to_wstring(ctx / 1024) + L"K";
    }
    return std::to_wstring(ctx);
}

std::wstring truncate_middle(const std::wstring& s, size_t max_chars) {
    if (s.size() <= max_chars || max_chars < 12) return s;
    const size_t head = (max_chars - 3) * 2 / 3;
    const size_t tail = (max_chars - 3) - head;
    return s.substr(0, head) + L"..." + s.substr(s.size() - tail);
}

HICON create_tray_status_icon(uint32_t dot_rgb, int size) {
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = size;
    bi.bV5Height = -size;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP hColor = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (!hColor || !bits) return LoadIconW(nullptr, IDI_APPLICATION);

    auto* px = static_cast<uint32_t*>(bits);
    const float br = static_cast<float>((dot_rgb >> 16) & 0xFF);
    const float bg = static_cast<float>((dot_rgb >> 8) & 0xFF);
    const float bb = static_cast<float>(dot_rgb & 0xFF);
    const float c = (size - 1) * 0.5f;

    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const float u = (x - c) / (size * 0.45f);
            const float v = (y - c) / (size * 0.45f);
            const float sq = std::pow(std::pow(std::fabs(u), 4.5f) + std::pow(std::fabs(v), 4.5f), 1.0f / 4.5f) - 1.0f;
            const float a = std::clamp(0.5f - sq * (size * 0.35f), 0.0f, 1.0f);
            if (a <= 0.0f) {
                px[y * size + x] = 0;
                continue;
            }
            const float t = std::clamp((u * 0.5f + v * 0.5f) * 0.5f + 0.5f, 0.0f, 1.0f);
            float r = br * (1.0f - 0.18f * t) + (1.0f - t) * 18.0f;
            float g = bg * (1.0f - 0.18f * t) + (1.0f - t) * 18.0f;
            float b = bb * (1.0f - 0.12f * t) + (1.0f - t) * 18.0f;
            const float d = std::hypot(u, v);
            if (d < 0.38f) {
                const float inner = std::clamp((0.38f - d) * 8.0f, 0.0f, 1.0f);
                r = r * (1.0f - inner) + 255.0f * inner;
                g = g * (1.0f - inner) + 255.0f * inner;
                b = b * (1.0f - inner) + 255.0f * inner;
            }
            const uint32_t au = static_cast<uint32_t>(a * 255.0f);
            const uint32_t ru = static_cast<uint32_t>(std::clamp(r, 0.0f, 255.0f));
            const uint32_t gu = static_cast<uint32_t>(std::clamp(g, 0.0f, 255.0f));
            const uint32_t bu = static_cast<uint32_t>(std::clamp(b, 0.0f, 255.0f));
            px[y * size + x] = (au << 24) | (ru << 16) | (gu << 8) | bu;
        }
    }

    HBITMAP hMask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO ii{TRUE, 0, 0, hMask, hColor};
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(hColor);
    DeleteObject(hMask);
    return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}

void copy_text_to_clipboard(HWND hwnd, const std::wstring& text) {
    if (!OpenClipboard(hwnd)) return;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (void* p = GlobalLock(hg)) {
            memcpy(p, text.c_str(), bytes);
            GlobalUnlock(hg);
            SetClipboardData(CF_UNICODETEXT, hg);
        } else {
            GlobalFree(hg);
        }
    }
    CloseClipboard();
}

std::wstring browse_file_dialog(HWND hwnd, const wchar_t* title, const wchar_t* filter) {
    wchar_t buf[1024]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(buf));
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameW(&ofn) ? std::wstring(buf) : std::wstring{};
}

std::wstring save_file_dialog(HWND hwnd, const wchar_t* title, const wchar_t* filter, const wchar_t* def_name) {
    wchar_t buf[1024]{};
    if (def_name) wcsncpy_s(buf, def_name, _TRUNCATE);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(buf));
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetSaveFileNameW(&ofn) ? std::wstring(buf) : std::wstring{};
}

std::wstring browse_folder_dialog(HWND hwnd, const wchar_t* title) {
    BROWSEINFOW bi{};
    bi.hwndOwner = hwnd;
    bi.lpszTitle = title;
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return {};
    wchar_t path[MAX_PATH]{};
    std::wstring out;
    if (SHGetPathFromIDListW(pidl, path)) out = path;
    CoTaskMemFree(pidl);
    return out;
}

void apply_modern_window_chrome(HWND hwnd) {
    // Windows 11 rounded corners + seamless macOS light titlebar (#F5F5F7)
    const DWORD corner = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &corner, sizeof(corner));
    const COLORREF caption = RGB(0xF5, 0xF5, 0xF7);
    DwmSetWindowAttribute(hwnd, 35 /* DWMWA_CAPTION_COLOR */, &caption, sizeof(caption));
    const COLORREF text = RGB(0x1D, 0x1D, 0x1F);
    DwmSetWindowAttribute(hwnd, 36 /* DWMWA_TEXT_COLOR */, &text, sizeof(text));
    const COLORREF border = RGB(0xD2, 0xD2, 0xD7);
    DwmSetWindowAttribute(hwnd, 34 /* DWMWA_BORDER_COLOR */, &border, sizeof(border));
    const BOOL dark = FALSE;
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
}

struct D2DResources {
    ID2D1Factory* d2d = nullptr;
    IDWriteFactory* dw = nullptr;
    IDWriteTextFormat* f_app = nullptr;
    IDWriteTextFormat* f_title = nullptr;
    IDWriteTextFormat* f_h2 = nullptr;
    IDWriteTextFormat* f_body = nullptr;
    IDWriteTextFormat* f_body_sb = nullptr;
    IDWriteTextFormat* f_small = nullptr;
    IDWriteTextFormat* f_small_sb = nullptr;
    IDWriteTextFormat* f_caption = nullptr;
    IDWriteTextFormat* f_kpi = nullptr;
    IDWriteTextFormat* f_mono = nullptr;
    IDWriteTextFormat* f_mono_sm = nullptr;
    IDWriteInlineObject* ell_app = nullptr;
    IDWriteInlineObject* ell_title = nullptr;
    IDWriteInlineObject* ell_h2 = nullptr;
    IDWriteInlineObject* ell_body = nullptr;
    IDWriteInlineObject* ell_body_sb = nullptr;
    IDWriteInlineObject* ell_small = nullptr;
    IDWriteInlineObject* ell_small_sb = nullptr;
    IDWriteInlineObject* ell_caption = nullptr;
    IDWriteInlineObject* ell_kpi = nullptr;
    IDWriteInlineObject* ell_mono = nullptr;

    IDWriteInlineObject* ellipsis_for(IDWriteTextFormat* fmt) const {
        if (fmt == f_app) return ell_app;
        if (fmt == f_title) return ell_title;
        if (fmt == f_h2) return ell_h2;
        if (fmt == f_body) return ell_body;
        if (fmt == f_body_sb) return ell_body_sb;
        if (fmt == f_small) return ell_small;
        if (fmt == f_small_sb) return ell_small_sb;
        if (fmt == f_caption) return ell_caption;
        if (fmt == f_kpi) return ell_kpi;
        if (fmt == f_mono) return ell_mono;
        return nullptr;
    }

    bool init() {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2d))) return false;
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(&dw)))) return false;

        auto mk = [&](const wchar_t* fam, float dip_sz, DWRITE_FONT_WEIGHT w, IDWriteTextFormat** out,
                      IDWriteInlineObject** out_ell,
                      DWRITE_WORD_WRAPPING wrap = DWRITE_WORD_WRAPPING_NO_WRAP) {
            if (FAILED(dw->CreateTextFormat(fam, nullptr, w, DWRITE_FONT_STYLE_NORMAL,
                                            DWRITE_FONT_STRETCH_NORMAL, dip_sz, L"zh-CN", out))) {
                return false;
            }
            (*out)->SetWordWrapping(wrap);
            (*out)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            if (out_ell) {
                dw->CreateEllipsisTrimmingSign(*out, out_ell);
                DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                (*out)->SetTrimming(&trim, *out_ell);
            }
            return true;
        };

        const wchar_t* ui = L"Microsoft YaHei UI";
        const wchar_t* mono = L"Consolas";
        bool ok = mk(ui, 15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &f_app, &ell_app) &&
                  mk(ui, 21.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &f_title, &ell_title) &&
                  mk(ui, 15.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &f_h2, &ell_h2) &&
                  mk(ui, 12.5f, DWRITE_FONT_WEIGHT_NORMAL, &f_body, &ell_body) &&
                  mk(ui, 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &f_body_sb, &ell_body_sb) &&
                  mk(ui, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, &f_small, &ell_small) &&
                  mk(ui, 11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &f_small_sb, &ell_small_sb) &&
                  mk(ui, 10.5f, DWRITE_FONT_WEIGHT_NORMAL, &f_caption, &ell_caption) &&
                  mk(ui, 22.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &f_kpi, &ell_kpi) &&
                  mk(mono, 11.2f, DWRITE_FONT_WEIGHT_NORMAL, &f_mono, &ell_mono) &&
                  mk(mono, 10.5f, DWRITE_FONT_WEIGHT_NORMAL, &f_mono_sm, nullptr, DWRITE_WORD_WRAPPING_WRAP);
        if (f_mono_sm) f_mono_sm->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        return ok;
    }

    ~D2DResources() {
        safe_release(ell_app);
        safe_release(ell_title);
        safe_release(ell_h2);
        safe_release(ell_body);
        safe_release(ell_body_sb);
        safe_release(ell_small);
        safe_release(ell_small_sb);
        safe_release(ell_caption);
        safe_release(ell_kpi);
        safe_release(ell_mono);
        safe_release(f_app);
        safe_release(f_title);
        safe_release(f_h2);
        safe_release(f_body);
        safe_release(f_body_sb);
        safe_release(f_small);
        safe_release(f_small_sb);
        safe_release(f_caption);
        safe_release(f_kpi);
        safe_release(f_mono);
        safe_release(f_mono_sm);
        safe_release(dw);
        safe_release(d2d);
    }
};

struct UiModel {
    int tab = 0;         // 0=Overview, 1=API & Agent, 2=Settings, 3=Diagnostics
    int api_tpl_idx = 0; // 0=OpenAI JSON, 1=curl, 2=Python SDK
    int diag_sub = 0;    // 0=Checklist, 1=Full Terminal, 2=Command Preview

    LauncherConfig cfg;
    std::vector<ModelEntry> models;
    LaunchPlan plan;
    bool has_plan = false;
    ServerStatus status{};

    std::wstring banner_text;
    CheckLevel banner_level = CheckLevel::Ok;
    bool banner_visible = false;
    std::wstring toast_text;
    ULONGLONG toast_until = 0;

    std::deque<std::wstring> logs;
    int term_scroll = 0;
    int term_max_scroll = 0;
    int settings_scroll = 0;
    int settings_max_scroll = 0;
    int diag_scroll = 0;
    int diag_max_scroll = 0;

    D2D1_RECT_F term_area{};
    D2D1_RECT_F settings_area{};
    D2D1_RECT_F diag_area{};

    bool model_popover = false;
    bool ctx_popover = false;
    int popover_scroll = 0;
    D2D1_RECT_F model_anchor{};
    D2D1_RECT_F ctx_anchor{};

    HitId hover_id = HitId::None;
    int hover_param = -1;
    HitId down_id = HitId::None;
    int down_param = -1;
    int focused_edit = 0;

    // Time-based cubic ease-out animations (0 CPU when idle, butter-smooth on software D2D)
    struct AnimValue {
        float start = 0.0f;
        float cur = 0.0f;
        float target = 0.0f;
        ULONGLONG t0 = 0;
        DWORD dur_ms = 140;
        bool active = false;

        void snap(float v) { start = cur = target = v; active = false; }
        void set_target(float v, ULONGLONG now, DWORD ms = 140) {
            if (std::fabs(v - target) < 0.001f && active) return;
            if (std::fabs(v - cur) < 0.001f) { snap(v); return; }
            start = cur;
            target = v;
            t0 = now;
            dur_ms = ms;
            active = true;
        }
        bool step(ULONGLONG now) {
            if (!active) return false;
            const double elapsed = static_cast<double>(now >= t0 ? now - t0 : dur_ms);
            const double p = std::clamp(elapsed / static_cast<double>(dur_ms), 0.0, 1.0);
            const double ease = 1.0 - std::pow(1.0 - p, 3.0);
            cur = static_cast<float>(start + (target - start) * ease);
            if (p >= 1.0) {
                cur = target;
                active = false;
                return false;
            }
            return true;
        }
    };

    AnimValue preset_anim;
    AnimValue api_tpl_anim;
    AnimValue mtp_anim;
    AnimValue cpu_res_anim;
    AnimValue tgl_anim[7];
    D2D1_RECT_F rc_preset_seg{};
    D2D1_RECT_F rc_preset_track{};
    D2D1_RECT_F rc_preset_desc{};
    D2D1_RECT_F rc_api_tpl_seg{};
    D2D1_RECT_F rc_api_tpl_track{};
    D2D1_RECT_F rc_mtp_seg{};
    D2D1_RECT_F rc_mtp_track{};
    D2D1_RECT_F rc_cpu_seg{};
    D2D1_RECT_F rc_cpu_track{};
    D2D1_RECT_F rc_tgl[7]{};
    bool tgl_enabled[7]{true, true, true, true, true, true, true};
    bool deferred_preflight = false;

    // Cached inline edit target rects (DIPs)
    bool show_host_edit = false; D2D1_RECT_F rc_host_edit{};
    bool show_port_edit = false; D2D1_RECT_F rc_port_edit{};
    bool show_alias_edit = false; D2D1_RECT_F rc_alias_edit{};
    bool show_rt_edit = false; D2D1_RECT_F rc_rt_edit{};
    bool show_mmproj_edit = false; D2D1_RECT_F rc_mmproj_edit{};
    bool show_rank_edit = false; D2D1_RECT_F rc_rank_edit{};
    bool show_ov_url = false; D2D1_RECT_F rc_ov_url{};
    bool show_ov_model = false; D2D1_RECT_F rc_ov_model{};
    bool show_ov_key = false; D2D1_RECT_F rc_ov_key{};
    bool show_api_url = false; D2D1_RECT_F rc_api_url{};
    bool show_api_model = false; D2D1_RECT_F rc_api_model{};
    bool show_api_key = false; D2D1_RECT_F rc_api_key{};
    bool show_api_chat = false; D2D1_RECT_F rc_api_chat{};
    bool show_api_tpl = false; D2D1_RECT_F rc_api_tpl{};

    std::vector<HitBox> hits;

    std::wstring effective_alias() const {
        return cfg.alias.empty() ? L"qwen4" : cfg.alias;
    }

    std::wstring effective_api_base() const {
        if (!status.api_url.empty()) return status.api_url;
        if (has_plan) return plan.api_base_url();
        return L"http://" + (cfg.host.empty() ? L"127.0.0.1" : cfg.host) + L":" + std::to_wstring(cfg.port) + L"/v1";
    }

    std::wstring effective_chat_url() const {
        return effective_api_base() + L"/chat/completions";
    }

    std::wstring effective_api_key() const {
        return has_plan ? plan.api_key_value() : L"sk-local";
    }

    std::wstring current_api_template() const {
        const std::wstring alias = effective_alias();
        LaunchPlan tmp;
        const LaunchPlan& ref = has_plan ? plan : tmp;
        if (!has_plan) {
            tmp.host = cfg.host.empty() ? L"127.0.0.1" : cfg.host;
            tmp.effective_port = cfg.port;
        }
        if (api_tpl_idx == 1) return ref.format_curl_example(alias);
        if (api_tpl_idx == 2) return ref.format_python_example(alias);
        return ref.format_agent_params_json(alias, cfg.ctx_size, cfg.reasoning_on, true);
    }

    bool find_hit_rect(HitId id, int param, D2D1_RECT_F& out) const {
        if (id == HitId::None) return false;
        for (auto it = hits.rbegin(); it != hits.rend(); ++it) {
            if (it->id == id && (param < 0 || it->param == param)) {
                out = it->rc;
                return true;
            }
        }
        return false;
    }

    const ModelEntry* selected_model() const {
        const std::wstring target = normalize_path_lower(cfg.model_path);
        for (const auto& m : models) {
            if (normalize_path_lower(m.model_path) == target) return &m;
        }
        return nullptr;
    }

    float preset_target() const {
        if (cfg.preset == PresetMode::Vision) return 1.0f;
        if (cfg.preset == PresetMode::Auto) return 2.0f;
        return 0.0f;
    }

    float mtp_target() const {
        if (cfg.mtp_mode == TriMode::On) return 1.0f;
        if (cfg.mtp_mode == TriMode::Off) return 2.0f;
        return 0.0f;
    }

    float cpu_res_target() const {
        if (cfg.reserve_desktop_threads <= 0) return 0.0f;
        if (cfg.reserve_desktop_threads == 1) return 1.0f;
        if (cfg.reserve_desktop_threads <= 2) return 2.0f;
        return 3.0f;
    }

    void sync_anims_immediate() {
        preset_anim.snap(preset_target());
        api_tpl_anim.snap(static_cast<float>(std::clamp(api_tpl_idx, 0, 2)));
        mtp_anim.snap(mtp_target());
        cpu_res_anim.snap(cpu_res_target());
        tgl_anim[0].snap(cfg.auto_port_increment ? 1.0f : 0.0f);
        tgl_anim[1].snap(cfg.no_spec_draft_backend_sampling ? 1.0f : 0.0f);
        tgl_anim[2].snap(cfg.enable_webui ? 1.0f : 0.0f);
        tgl_anim[3].snap(cfg.enable_trim_own ? 1.0f : 0.0f);
        tgl_anim[4].snap(cfg.use_rank_profile ? 1.0f : 0.0f);
        tgl_anim[5].snap(cfg.below_normal_priority ? 1.0f : 0.0f);
        tgl_anim[6].snap(cfg.minimize_to_tray ? 1.0f : 0.0f);
    }

    bool trigger_anim_targets() {
        const ULONGLONG now = GetTickCount64();
        preset_anim.set_target(preset_target(), now, 130);
        api_tpl_anim.set_target(static_cast<float>(std::clamp(api_tpl_idx, 0, 2)), now, 120);
        mtp_anim.set_target(mtp_target(), now, 120);
        cpu_res_anim.set_target(cpu_res_target(), now, 120);
        tgl_anim[0].set_target(cfg.auto_port_increment ? 1.0f : 0.0f, now, 110);
        tgl_anim[1].set_target(cfg.no_spec_draft_backend_sampling ? 1.0f : 0.0f, now, 110);
        tgl_anim[2].set_target(cfg.enable_webui ? 1.0f : 0.0f, now, 110);
        tgl_anim[3].set_target(cfg.enable_trim_own ? 1.0f : 0.0f, now, 110);
        tgl_anim[4].set_target(cfg.use_rank_profile ? 1.0f : 0.0f, now, 110);
        tgl_anim[5].set_target(cfg.below_normal_priority ? 1.0f : 0.0f, now, 110);
        tgl_anim[6].set_target(cfg.minimize_to_tray ? 1.0f : 0.0f, now, 110);
        bool any = preset_anim.active || api_tpl_anim.active || mtp_anim.active || cpu_res_anim.active;
        for (const auto& t : tgl_anim) if (t.active) any = true;
        return any;
    }

    bool step_anims(std::vector<D2D1_RECT_F>& out_dirty) {
        const ULONGLONG now = GetTickCount64();
        bool moving = false;
        auto chk = [&](AnimValue& a, const D2D1_RECT_F& rc) {
            if (a.active) {
                const bool still = a.step(now);
                if (rc.right > rc.left && rc.bottom > rc.top) out_dirty.push_back(rc);
                if (still) moving = true;
            }
        };
        if (tab == 0) chk(preset_anim, rc_preset_seg);
        else { preset_anim.snap(preset_target()); }
        if (tab == 1) chk(api_tpl_anim, rc_api_tpl_seg);
        else { api_tpl_anim.snap(static_cast<float>(std::clamp(api_tpl_idx, 0, 2))); }
        if (tab == 2) {
            chk(mtp_anim, rc_mtp_seg);
            chk(cpu_res_anim, rc_cpu_seg);
            for (int i = 0; i < 7; ++i) chk(tgl_anim[i], rc_tgl[i]);
        } else {
            mtp_anim.snap(mtp_target());
            cpu_res_anim.snap(cpu_res_target());
            tgl_anim[0].snap(cfg.auto_port_increment ? 1.0f : 0.0f);
            tgl_anim[1].snap(cfg.no_spec_draft_backend_sampling ? 1.0f : 0.0f);
            tgl_anim[2].snap(cfg.enable_webui ? 1.0f : 0.0f);
            tgl_anim[3].snap(cfg.enable_trim_own ? 1.0f : 0.0f);
            tgl_anim[4].snap(cfg.use_rank_profile ? 1.0f : 0.0f);
            tgl_anim[5].snap(cfg.below_normal_priority ? 1.0f : 0.0f);
            tgl_anim[6].snap(cfg.minimize_to_tray ? 1.0f : 0.0f);
        }
        return moving;
    }
};

class Painter {
public:
    Painter(ID2D1RenderTarget* rt, D2DResources& res, UiModel& ui, float W, float H)
        : rt_(rt), res_(res), ui_(ui), W_(W), H_(H) {
        rt_->CreateSolidColorBrush(hex_c(Col::TextPrimary), &br_);
    }
    ~Painter() { safe_release(br_); }

    void paint(bool worker_busy, bool preview_mode, const D2D1_RECT_F* clip_opt = nullptr, bool anim_only = false) {
        clip_opt_ = clip_opt;
        anim_only_ = anim_only;
        rebuild_hits_ = (!clip_opt && !anim_only);

        // Fast zero-lag path: redraw ONLY sliding segmented thumbs / toggles inside dirty clip
        if (anim_only && clip_opt) {
            paint_anim_only();
            return;
        }

        if (rebuild_hits_) {
            ui_.hits.clear();
            ui_.show_host_edit = ui_.show_port_edit = ui_.show_alias_edit = false;
            ui_.show_rt_edit = ui_.show_mmproj_edit = ui_.show_rank_edit = false;
            ui_.show_ov_url = ui_.show_ov_model = ui_.show_ov_key = false;
            ui_.show_api_url = ui_.show_api_model = ui_.show_api_key = false;
            ui_.show_api_chat = ui_.show_api_tpl = false;
        }

        if (!clip_opt) {
            rt_->Clear(hex_c(Col::BgWindow));
        } else {
            color(Col::BgWindow);
            rt_->FillRectangle(*clip_opt, br_);
        }

        constexpr float kSidebarW = 216.0f;
        if (in_clip(D2D1::RectF(0, 0, kSidebarW, H_))) {
            draw_sidebar(kSidebarW);
        }

        const D2D1_RECT_F content = D2D1::RectF(kSidebarW, 0, W_, H_);
        if (in_clip(D2D1::RectF(kSidebarW, 0, W_, 58.0f))) {
            draw_header(content);
        }

        float top = 60.0f;
        if (ui_.banner_visible && !ui_.banner_text.empty()) {
            const D2D1_RECT_F brc = D2D1::RectF(kSidebarW + 24.0f, top, W_ - 24.0f, top + 38.0f);
            if (in_clip(brc)) draw_banner(brc);
            top += 50.0f;
        }

        const D2D1_RECT_F body = D2D1::RectF(kSidebarW + 24.0f, top, W_ - 24.0f, H_ - 20.0f);
        if (ui_.tab == 0) draw_overview(body, worker_busy, preview_mode);
        else if (ui_.tab == 1) draw_api_page(body, preview_mode);
        else if (ui_.tab == 2) draw_settings(body, preview_mode);
        else draw_diagnostics(body, worker_busy);

        // Toast pill bottom-right
        if (!ui_.toast_text.empty() && (preview_mode || GetTickCount64() < ui_.toast_until)) {
            if (in_clip(D2D1::RectF(W_ - 480.0f, H_ - 70.0f, W_, H_))) draw_toast();
        }

        // Floating popovers (drawn last so hit boxes take priority)
        if (ui_.model_popover) draw_model_popover();
        if (ui_.ctx_popover) draw_ctx_popover();
    }

private:
    ID2D1RenderTarget* rt_;
    D2DResources& res_;
    UiModel& ui_;
    float W_, H_;
    ID2D1SolidColorBrush* br_ = nullptr;
    const D2D1_RECT_F* clip_opt_ = nullptr;
    bool anim_only_ = false;
    bool rebuild_hits_ = true;

    bool in_clip(const D2D1_RECT_F& r) const {
        if (!clip_opt_) return true;
        constexpr float kPad = 5.0f;
        return !(r.right + kPad < clip_opt_->left || r.left - kPad > clip_opt_->right ||
                 r.bottom + kPad < clip_opt_->top || r.top - kPad > clip_opt_->bottom);
    }

    void paint_anim_only() {
        if (ui_.tab == 0) {
            if (ui_.rc_preset_track.right > ui_.rc_preset_track.left && in_clip(ui_.rc_preset_seg)) {
                color(Col::BgCard);
                rt_->FillRectangle(ui_.rc_preset_seg, br_);
                draw_segmented_3(ui_.rc_preset_track,
                                 L"文字对话优先", L"图片/多模态优先", L"其他模型兼容",
                                 ui_.preset_anim.cur,
                                 HitId::PresetSeg0, HitId::PresetSeg1, HitId::PresetSeg2);
            }
            if (ui_.rc_preset_desc.right > ui_.rc_preset_desc.left && in_clip(ui_.rc_preset_desc)) {
                color(Col::BgCard);
                rt_->FillRectangle(ui_.rc_preset_desc, br_);
                draw_preset_desc_strip(ui_.rc_preset_desc);
            }
        } else if (ui_.tab == 1) {
            if (ui_.rc_api_tpl_track.right > ui_.rc_api_tpl_track.left && in_clip(ui_.rc_api_tpl_seg)) {
                color(Col::BgTerminalBar);
                rt_->FillRectangle(ui_.rc_api_tpl_seg, br_);
                draw_segmented_3_dark(ui_.rc_api_tpl_track,
                                      L"OpenAI JSON", L"curl 测试", L"Python SDK",
                                      ui_.api_tpl_anim.cur,
                                      HitId::ApiTplSeg0, HitId::ApiTplSeg1, HitId::ApiTplSeg2);
            }
        } else if (ui_.tab == 2) {
            rt_->PushAxisAlignedClip(ui_.settings_area, D2D1_ANTIALIAS_MODE_ALIASED);
            if (ui_.rc_cpu_track.right > ui_.rc_cpu_track.left && in_clip(ui_.rc_cpu_seg)) {
                static const wchar_t* const kCpuLbls[4] = {L"0", L"1", L"2 推荐", L"4"};
                static const HitId kCpuIds[4] = {HitId::CpuRes0, HitId::CpuRes1, HitId::CpuRes2, HitId::CpuRes4};
                color(Col::BgCard);
                rt_->FillRectangle(ui_.rc_cpu_seg, br_);
                draw_segmented_4(ui_.rc_cpu_track, kCpuLbls, ui_.cpu_res_anim.cur, kCpuIds);
            }
            if (ui_.rc_mtp_track.right > ui_.rc_mtp_track.left && in_clip(ui_.rc_mtp_seg)) {
                color(Col::BgCard);
                rt_->FillRectangle(ui_.rc_mtp_seg, br_);
                draw_segmented_3(ui_.rc_mtp_track, L"自动", L"开启", L"关闭", ui_.mtp_anim.cur,
                                 HitId::MtpSegAuto, HitId::MtpSegOn, HitId::MtpSegOff);
            }
            static const HitId kTglIds[7] = {
                HitId::TglAutoPort, HitId::TglNoBsamp, HitId::TglWebUI,
                HitId::TglTrim, HitId::TglRank, HitId::TglBelowNormal, HitId::TglMinTray
            };
            for (int i = 0; i < 7; ++i) {
                if (ui_.rc_tgl[i].right > ui_.rc_tgl[i].left && in_clip(ui_.rc_tgl[i])) {
                    color(Col::BgCard);
                    rt_->FillRectangle(ui_.rc_tgl[i], br_);
                    draw_toggle(ui_.rc_tgl[i].right - 3.0f,
                                (ui_.rc_tgl[i].top + ui_.rc_tgl[i].bottom) * 0.5f,
                                ui_.tgl_anim[i].cur, kTglIds[i], ui_.tgl_enabled[i], -1);
                }
            }
            rt_->PopAxisAlignedClip();
        }
    }

    void color(uint32_t rgb, float a = 1.0f) { br_->SetColor(hex_c(rgb, a)); }

    void fill_rr(const D2D1_RECT_F& r, float rad, uint32_t rgb, float a = 1.0f) {
        color(rgb, a);
        rt_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), br_);
    }

    void stroke_rr(const D2D1_RECT_F& r, float rad, uint32_t rgb, float w = 1.0f, float a = 1.0f) {
        color(rgb, a);
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(r, rad, rad), br_, w);
    }

    void fill_card(const D2D1_RECT_F& r, float rad = 12.0f) {
        // Soft subtle Apple drop shadow (layered translucent rounded rects, 0 GPU blur cost)
        fill_rr(D2D1::RectF(r.left, r.top + 2.0f, r.right, r.bottom + 3.0f), rad + 1.0f, 0x000000, 0.032f);
        fill_rr(D2D1::RectF(r.left, r.top + 1.0f, r.right, r.bottom + 1.5f), rad, 0x000000, 0.028f);
        fill_rr(r, rad, Col::BgCard);
        stroke_rr(r, rad, Col::Border, 1.0f);
    }

    void line(float x1, float y1, float x2, float y2, uint32_t rgb, float w = 1.0f, float a = 1.0f) {
        color(rgb, a);
        rt_->DrawLine(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), br_, w);
    }

    void text(std::wstring_view s, const D2D1_RECT_F& r, IDWriteTextFormat* fmt, uint32_t rgb,
              DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING,
              bool ellipsis = true, float a = 1.0f) {
        if (s.empty() || !fmt) return;
        fmt->SetTextAlignment(align);
        if (!ellipsis) {
            DWRITE_TRIMMING no_trim{DWRITE_TRIMMING_GRANULARITY_NONE, 0, 0};
            fmt->SetTrimming(&no_trim, nullptr);
        } else {
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            fmt->SetTrimming(&trim, res_.ellipsis_for(fmt));
        }
        color(rgb, a);
        rt_->DrawTextW(s.data(), static_cast<UINT32>(s.size()), fmt, r, br_, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    float measure_text_w(std::wstring_view s, IDWriteTextFormat* fmt) {
        if (s.empty() || !fmt) return 0.0f;
        IDWriteTextLayout* lay = nullptr;
        float w = 0.0f;
        if (SUCCEEDED(res_.dw->CreateTextLayout(s.data(), static_cast<UINT32>(s.size()), fmt, 2000.0f, 64.0f, &lay)) && lay) {
            DWRITE_TEXT_METRICS m{};
            if (SUCCEEDED(lay->GetMetrics(&m))) w = m.widthIncludingTrailingWhitespace;
            lay->Release();
        }
        return w;
    }

    void add_hit(const D2D1_RECT_F& r, HitId id, int param = 0) {
        if (rebuild_hits_) ui_.hits.push_back(HitBox{r, id, param});
    }

    bool is_hot(HitId id, int param = 0) const {
        return ui_.hover_id == id && (param == 0 || ui_.hover_param == param);
    }

    void draw_app_badge(float x, float y, float sz) {
        const D2D1_RECT_F r = D2D1::RectF(x, y, x + sz, y + sz);
        ID2D1LinearGradientBrush* grad = nullptr;
        ID2D1GradientStopCollection* stops = nullptr;
        D2D1_GRADIENT_STOP gs[2] = {
            {0.0f, hex_c(0x0A84FF)},
            {1.0f, hex_c(0x5E5CE6)},
        };
        if (SUCCEEDED(rt_->CreateGradientStopCollection(gs, 2, &stops)) &&
            SUCCEEDED(rt_->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(x, y), D2D1::Point2F(x + sz, y + sz)),
                stops, &grad))) {
            rt_->FillRoundedRectangle(D2D1::RoundedRect(r, sz * 0.24f, sz * 0.24f), grad);
        } else {
            fill_rr(r, sz * 0.24f, Col::Blue);
        }
        safe_release(grad);
        safe_release(stops);

        // Clean geometric neural hexagon emblem
        const float cx = x + sz * 0.5f;
        const float cy = y + sz * 0.5f;
        const float rad = sz * 0.26f;
        D2D1_POINT_2F pts[6];
        for (int i = 0; i < 6; ++i) {
            const float ang = static_cast<float>(i) * 1.04719755f - 1.57079633f;
            pts[i] = D2D1::Point2F(cx + std::cos(ang) * rad, cy + std::sin(ang) * rad);
        }
        color(0xFFFFFF, 0.85f);
        for (int i = 0; i < 6; ++i) {
            rt_->DrawLine(pts[i], pts[(i + 1) % 6], br_, 1.25f);
            rt_->DrawLine(D2D1::Point2F(cx, cy), pts[i], br_, 1.0f);
        }
        color(0xFFFFFF);
        for (int i = 0; i < 6; ++i) rt_->FillEllipse(D2D1::Ellipse(pts[i], 2.0f, 2.0f), br_);
        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 3.1f, 3.1f), br_);
        color(Col::Blue);
        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 1.4f, 1.4f), br_);
    }

    void draw_nav_icon(int idx, float cx, float cy, uint32_t rgb) {
        color(rgb);
        if (idx == 0) {
            // Minimalist rounded grid (Overview)
            const float s = 5.4f, g = 1.6f;
            rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - s - g / 2, cy - s - g / 2, cx - g / 2, cy - g / 2), 1.5f, 1.5f), br_);
            rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx + g / 2, cy - s - g / 2, cx + s + g / 2, cy - g / 2), 1.5f, 1.5f), br_);
            rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - s - g / 2, cy + g / 2, cx - g / 2, cy + s + g / 2), 1.5f, 1.5f), br_);
            rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx + g / 2, cy + g / 2, cx + s + g / 2, cy + s + g / 2), 1.5f, 1.5f), br_);
        } else if (idx == 1) {
            // Minimalist code/API brackets < >
            rt_->DrawLine(D2D1::Point2F(cx - 2.6f, cy - 4.4f), D2D1::Point2F(cx - 6.6f, cy), br_, 1.5f);
            rt_->DrawLine(D2D1::Point2F(cx - 6.6f, cy), D2D1::Point2F(cx - 2.6f, cy + 4.4f), br_, 1.5f);
            rt_->DrawLine(D2D1::Point2F(cx + 2.6f, cy - 4.4f), D2D1::Point2F(cx + 6.6f, cy), br_, 1.5f);
            rt_->DrawLine(D2D1::Point2F(cx + 6.6f, cy), D2D1::Point2F(cx + 2.6f, cy + 4.4f), br_, 1.5f);
            rt_->DrawLine(D2D1::Point2F(cx + 1.2f, cy - 5.2f), D2D1::Point2F(cx - 1.2f, cy + 5.2f), br_, 1.3f);
        } else if (idx == 2) {
            // Minimalist sliders (Settings)
            rt_->DrawLine(D2D1::Point2F(cx - 6.5f, cy - 3.5f), D2D1::Point2F(cx + 6.5f, cy - 3.5f), br_, 1.5f);
            rt_->DrawLine(D2D1::Point2F(cx - 6.5f, cy + 3.5f), D2D1::Point2F(cx + 6.5f, cy + 3.5f), br_, 1.5f);
            color(rgb);
            rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 2.2f, cy - 3.5f), 2.4f, 2.4f), br_);
            rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - 2.4f, cy + 3.5f), 2.4f, 2.4f), br_);
        } else {
            // Terminal prompt >_
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 6.8f, cy - 5.2f, cx + 6.8f, cy + 5.2f), 2.2f, 2.2f), br_, 1.4f);
            rt_->DrawLine(D2D1::Point2F(cx - 3.6f, cy - 2.0f), D2D1::Point2F(cx - 1.2f, cy), br_, 1.4f);
            rt_->DrawLine(D2D1::Point2F(cx - 1.2f, cy), D2D1::Point2F(cx - 3.6f, cy + 2.0f), br_, 1.4f);
            rt_->DrawLine(D2D1::Point2F(cx + 0.5f, cy + 2.0f), D2D1::Point2F(cx + 3.8f, cy + 2.0f), br_, 1.4f);
        }
    }

    void draw_sidebar(float sw) {
        color(Col::BgSidebar);
        rt_->FillRectangle(D2D1::RectF(0, 0, sw, H_), br_);
        line(sw - 0.5f, 0, sw - 0.5f, H_, 0xD8D8DF, 1.0f);

        // App identity (dynamic GPU subtitle)
        draw_app_badge(18.0f, 18.0f, 36.0f);
        text(L"LocalLLM", D2D1::RectF(64.0f, 17.0f, sw - 14.0f, 37.0f), res_.f_app, Col::TextPrimary);
        const std::wstring gpu_sub = (ui_.has_plan && ui_.plan.gpu.ok)
                                         ? (L"R8 一体包 · " + format_gpu_short_name(ui_.plan.gpu.name))
                                         : (has_embedded_bundle() ? L"R8 内置一体包" : L"Round 8 FINAL");
        text(gpu_sub, D2D1::RectF(64.0f, 36.0f, sw - 14.0f, 52.0f), res_.f_caption, Col::TextSecondary);

        // Nav items (4 tabs)
        const wchar_t* labels[4] = {L"概览与启动", L"API 与接入", L"运行参数", L"预检与日志"};
        const HitId ids[4] = {HitId::NavOverview, HitId::NavApi, HitId::NavSettings, HitId::NavDiagnostics};
        float ny = 74.0f;
        for (int i = 0; i < 4; ++i) {
            const D2D1_RECT_F r = D2D1::RectF(12.0f, ny, sw - 12.0f, ny + 36.0f);
            const bool active = (ui_.tab == i);
            const bool hot = is_hot(ids[i]);
            if (active) fill_rr(r, 8.0f, Col::BgSidebarSel);
            else if (hot) fill_rr(r, 8.0f, 0xE2E2E8);
            draw_nav_icon(i, r.left + 18.0f, (r.top + r.bottom) * 0.5f, active ? Col::Blue : Col::TextSecondary);
            text(labels[i], D2D1::RectF(r.left + 34.0f, r.top, r.right - 8.0f, r.bottom),
                 active ? res_.f_body_sb : res_.f_body, active ? Col::TextPrimary : Col::TextSecondary);
            add_hit(r, ids[i]);
            ny += 40.0f;
        }

        // Bottom System Health Mini-Card
        const float ch = 132.0f;
        const D2D1_RECT_F card = D2D1::RectF(12.0f, H_ - ch - 14.0f, sw - 12.0f, H_ - 14.0f);
        fill_rr(card, 11.0f, Col::BgCard, 0.92f);
        stroke_rr(card, 11.0f, 0xDCDCE2, 1.0f);

        bool dll_ok = false;
        if (ui_.has_plan) {
            bool b_ok = false, v_ok = false;
            for (const auto& d : ui_.plan.dlls) {
                if (d.filename == L"ggml-base.dll" && d.hash_match) b_ok = true;
                if (d.filename == L"ggml-vulkan.dll" && d.hash_match) v_ok = true;
            }
            dll_ok = b_ok && v_ok;
        }
        color(ui_.has_plan ? (dll_ok ? Col::Green : Col::Red) : Col::TextTertiary);
        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(card.left + 16.0f, card.top + 19.0f), 4.0f, 4.0f), br_);
        const bool is_bundled = ui_.has_plan
                                    ? (ui_.plan.runtime_source.find(L"内置") != std::wstring::npos)
                                    : has_embedded_bundle();
        const wchar_t* health_title = !ui_.has_plan
                                          ? L"正在校验运行库..."
                                          : (dll_ok ? (is_bundled ? L"内置一体包 · R8" : L"外部运行库 · R8") : L"运行库校验异常");
        text(health_title,
             D2D1::RectF(card.left + 26.0f, card.top + 9.0f, card.right - 10.0f, card.top + 29.0f),
             res_.f_small_sb, ui_.has_plan ? (dll_ok ? Col::GreenDark : Col::Red) : Col::TextSecondary);

        std::wstring cpu_line = L"CPU · 检测中";
        if (ui_.has_plan && ui_.plan.cpu.ok) {
            cpu_line = std::to_wstring(ui_.plan.cpu.physical_cores) + L"C/" +
                       std::to_wstring(ui_.plan.cpu.logical_threads) + L"T · " +
                       format_hex_mask(ui_.plan.cpu.inference_mask);
            if (!ui_.plan.cpu.desktop_cpu_ids.empty()) {
                cpu_line += L" (留";
                for (size_t i = 0; i < ui_.plan.cpu.desktop_cpu_ids.size(); ++i) {
                    if (i) cpu_line += L",";
                    cpu_line += std::to_wstring(ui_.plan.cpu.desktop_cpu_ids[i]);
                }
                cpu_line += L")";
            }
        }
        text(cpu_line, D2D1::RectF(card.left + 12.0f, card.top + 32.0f, card.right - 10.0f, card.top + 50.0f),
             res_.f_caption, Col::TextSecondary);

        // RAM mini bar
        double ram_used_ratio = 0.0;
        std::wstring ram_txt = L"内存 · -";
        if (ui_.has_plan && ui_.plan.mem.total_ram_gib > 0.1) {
            const double avail = ui_.status.sys_avail_gib > 0.0 ? ui_.status.sys_avail_gib : ui_.plan.mem.avail_ram_gib;
            ram_used_ratio = std::clamp(1.0 - avail / ui_.plan.mem.total_ram_gib, 0.0, 1.0);
            ram_txt = L"可用内存 " + utf8_to_wide(format_double(avail, 1)) + L" / " +
                      utf8_to_wide(format_double(ui_.plan.mem.total_ram_gib, 1)) + L"G";
        }
        text(ram_txt, D2D1::RectF(card.left + 12.0f, card.top + 56.0f, card.right - 10.0f, card.top + 72.0f),
             res_.f_caption, Col::TextTertiary);
        draw_bar(D2D1::RectF(card.left + 12.0f, card.top + 74.0f, card.right - 12.0f, card.top + 79.0f),
                 static_cast<float>(ram_used_ratio), ram_used_ratio > 0.85 ? Col::Amber : Col::Blue);

        // GPU VRAM mini bar
        double vram_ratio = 0.0;
        std::wstring vram_txt = L"显存 · -";
        const double g_bud = ui_.status.gpu_budget_gib > 0.0 ? ui_.status.gpu_budget_gib
                             : (ui_.has_plan ? ui_.plan.gpu.dedicated_budget_gib : 0.0);
        const double g_use = ui_.status.gpu_budget_gib > 0.0 ? ui_.status.gpu_used_gib
                             : (ui_.has_plan ? ui_.plan.gpu.dedicated_usage_gib : 0.0);
        if (g_bud > 0.1) {
            vram_ratio = std::clamp(g_use / g_bud, 0.0, 1.0);
            vram_txt = L"独显已用 " + utf8_to_wide(format_double(g_use, 1)) + L" / " +
                       utf8_to_wide(format_double(g_bud, 1)) + L"G";
        }
        text(vram_txt, D2D1::RectF(card.left + 12.0f, card.top + 90.0f, card.right - 10.0f, card.top + 106.0f),
             res_.f_caption, Col::TextTertiary);
        draw_bar(D2D1::RectF(card.left + 12.0f, card.top + 108.0f, card.right - 12.0f, card.top + 113.0f),
                 static_cast<float>(vram_ratio), vram_ratio > 0.90 ? Col::Red : Col::Indigo);
    }

    void draw_bar(const D2D1_RECT_F& r, float ratio, uint32_t fill_rgb) {
        const float rad = (r.bottom - r.top) * 0.5f;
        fill_rr(r, rad, 0xE5E5EA);
        if (ratio > 0.01f) {
            const float fw = std::max(r.bottom - r.top, (r.right - r.left) * std::clamp(ratio, 0.0f, 1.0f));
            fill_rr(D2D1::RectF(r.left, r.top, std::min(r.right, r.left + fw), r.bottom), rad, fill_rgb);
        }
    }

    void draw_pill_btn(const D2D1_RECT_F& r, std::wstring_view label, HitId id,
                       uint32_t bg, uint32_t bg_hover, uint32_t fg, bool enabled = true,
                       bool border = false, int param = 0, float rad = 8.0f, IDWriteTextFormat* fmt = nullptr) {
        const bool hot = enabled && is_hot(id, param);
        const bool down = enabled && (ui_.down_id == id && (param == 0 || ui_.down_param == param));
        uint32_t use_bg = enabled ? (hot ? bg_hover : bg) : Col::BgSurface;
        float alpha = enabled ? (down ? 0.86f : 1.0f) : 0.55f;
        fill_rr(r, rad, use_bg, alpha);
        if (border) stroke_rr(r, rad, enabled ? Col::BorderStrong : Col::Border, 1.0f, 0.85f);
        text(label, r, fmt ? fmt : res_.f_small_sb, enabled ? fg : Col::TextTertiary,
             DWRITE_TEXT_ALIGNMENT_CENTER, true, enabled ? 1.0f : 0.7f);
        if (enabled && id != HitId::None) add_hit(r, id, param);
    }

    void draw_chip(float x, float y, std::wstring_view label, uint32_t bg, uint32_t fg, float& out_x) {
        const float w = measure_text_w(label, res_.f_caption) + 16.0f;
        const D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + 20.0f);
        fill_rr(r, 10.0f, bg);
        text(label, r, res_.f_caption, fg, DWRITE_TEXT_ALIGNMENT_CENTER, false);
        out_x = x + w + 6.0f;
    }

    void draw_header(const D2D1_RECT_F& area) {
        const wchar_t* titles[4] = {L"概览与启动", L"API 与接入", L"运行参数", L"预检与日志"};
        text(titles[std::clamp(ui_.tab, 0, 3)],
             D2D1::RectF(area.left + 24.0f, 12.0f, area.left + 260.0f, 52.0f),
             res_.f_title, Col::TextPrimary);

        // Status pill on right
        uint32_t pill_bg = 0xE8E8ED, pill_dot = Col::TextTertiary, pill_fg = Col::TextSecondary;
        std::wstring pill_txt = L"已停止";
        switch (ui_.status.state) {
        case ServerState::Starting:
            pill_bg = Col::AmberSoft; pill_dot = Col::Amber; pill_fg = Col::AmberDark;
            pill_txt = L"加载中 · " + std::to_wstring(ui_.status.loading_elapsed_sec) + L"s";
            break;
        case ServerState::Running:
            pill_bg = Col::GreenSoft; pill_dot = Col::Green; pill_fg = Col::GreenDark;
            pill_txt = L"运行中 :" + std::to_wstring(ui_.status.port);
            break;
        case ServerState::Stopping:
            pill_bg = Col::AmberSoft; pill_dot = Col::Amber; pill_fg = Col::AmberDark;
            pill_txt = L"正在停止...";
            break;
        case ServerState::Error:
            pill_bg = Col::RedSoft; pill_dot = Col::Red; pill_fg = Col::Red;
            pill_txt = L"异常退出";
            break;
        case ServerState::Stopped:
        default:
            break;
        }
        const float pw = std::max(86.0f, measure_text_w(pill_txt, res_.f_small_sb) + 34.0f);
        const D2D1_RECT_F pr = D2D1::RectF(area.right - 24.0f - pw, 19.0f, area.right - 24.0f, 45.0f);
        fill_rr(pr, 13.0f, pill_bg);
        color(pill_dot);
        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pr.left + 13.0f, (pr.top + pr.bottom) * 0.5f), 4.0f, 4.0f), br_);
        text(pill_txt, D2D1::RectF(pr.left + 22.0f, pr.top, pr.right - 10.0f, pr.bottom),
             res_.f_small_sb, pill_fg, DWRITE_TEXT_ALIGNMENT_CENTER, false);
    }

    void draw_banner(const D2D1_RECT_F& r) {
        const bool is_err = (ui_.banner_level == CheckLevel::Error);
        const uint32_t bg = is_err ? Col::RedSoft : Col::AmberSoft;
        const uint32_t fg = is_err ? Col::Red : Col::AmberDark;
        fill_rr(r, 10.0f, bg);
        stroke_rr(r, 10.0f, is_err ? 0xF5C2BF : 0xF5D7A8, 1.0f);
        text(ui_.banner_text, D2D1::RectF(r.left + 14.0f, r.top, r.right - 168.0f, r.bottom),
             res_.f_small, fg, DWRITE_TEXT_ALIGNMENT_LEADING, true);
        draw_pill_btn(D2D1::RectF(r.right - 160.0f, r.top + 7.0f, r.right - 92.0f, r.bottom - 7.0f),
                      L"查看详情", HitId::BannerActionLogs, 0xFFFFFF, Col::BgSurface, fg, true, true, 0, 7.0f);
        draw_pill_btn(D2D1::RectF(r.right - 84.0f, r.top + 7.0f, r.right - 34.0f, r.bottom - 7.0f),
                      L"重检", HitId::BannerActionRecheck, 0xFFFFFF, Col::BgSurface, Col::TextPrimary, true, true, 0, 7.0f);
        draw_pill_btn(D2D1::RectF(r.right - 28.0f, r.top + 9.0f, r.right - 8.0f, r.bottom - 9.0f),
                      L"×", HitId::BannerDismiss, bg, is_err ? 0xFADBD8 : 0xF5E0C2, fg, true, false, 0, 6.0f);
    }

    void draw_preset_desc_strip(const D2D1_RECT_F& desc_rc) {
        const uint32_t desc_bg = (ui_.cfg.preset == PresetMode::TextFast) ? Col::BlueSoft
                                 : (ui_.cfg.preset == PresetMode::Vision) ? Col::GreenSoft
                                                                          : Col::PurpleSoft;
        const uint32_t desc_dot = (ui_.cfg.preset == PresetMode::TextFast) ? Col::Blue
                                  : (ui_.cfg.preset == PresetMode::Vision) ? Col::Green
                                                                           : Col::Indigo;
        const uint32_t desc_fg = (ui_.cfg.preset == PresetMode::TextFast) ? 0x0B56B3
                                 : (ui_.cfg.preset == PresetMode::Vision) ? Col::GreenDark
                                                                          : 0x4240B8;
        fill_rr(desc_rc, 7.5f, desc_bg, 0.72f);
        color(desc_dot);
        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(desc_rc.left + 12.0f, (desc_rc.top + desc_rc.bottom) * 0.5f), 3.4f, 3.4f), br_);
        text(preset_description(ui_.cfg.preset),
             D2D1::RectF(desc_rc.left + 22.0f, desc_rc.top, desc_rc.right - 12.0f, desc_rc.bottom),
             res_.f_small, desc_fg);
    }

    void draw_overview(const D2D1_RECT_F& body, bool worker_busy, bool preview_mode) {
        const float bw = body.right - body.left;
        const bool active = (ui_.status.state == ServerState::Starting ||
                             ui_.status.state == ServerState::Running ||
                             ui_.status.state == ServerState::Stopping);
        const bool running = (ui_.status.state == ServerState::Running);

        // 1. Hero Server Card (tightened cleanly so API Strip + KPI + Terminal all fit!)
        const float hero_h = 198.0f;
        const D2D1_RECT_F hero = D2D1::RectF(body.left, body.top, body.right, body.top + hero_h);
        if (in_clip(hero)) {
            fill_card(hero, 14.0f);

            std::wstring mtitle = ui_.has_plan && !ui_.plan.model_short_name.empty()
                                      ? ui_.plan.model_short_name
                                      : fs::path(ui_.cfg.model_path).stem().wstring();
            if (mtitle.empty()) mtitle = L"未选择模型";
            const float cta_area_w = active ? 210.0f : 132.0f;
            text(mtitle, D2D1::RectF(hero.left + 20.0f, hero.top + 12.0f, hero.right - cta_area_w - 18.0f, hero.top + 36.0f),
                 res_.f_h2, Col::TextPrimary);

            // Metadata chips
            float cx = hero.left + 20.0f;
            const float cy = hero.top + 40.0f;
            if (ui_.has_plan && ui_.plan.model_total_bytes > 0) {
                draw_chip(cx, cy,
                          utf8_to_wide(format_double(static_cast<double>(ui_.plan.model_total_bytes) / (1024.0 * 1024.0 * 1024.0), 1)) + L" GiB",
                          Col::BgSurface, Col::TextSecondary, cx);
            }
            if (ui_.has_plan && ui_.plan.gguf.is_moe()) {
                draw_chip(cx, cy, L"MoE " + std::to_wstring(ui_.plan.gguf.expert_count) + L"e",
                          Col::PurpleSoft, Col::Indigo, cx);
            }
            if (ui_.has_plan && ui_.plan.use_mtp) {
                draw_chip(cx, cy, L"MTP=1", Col::BlueSoft, Col::Blue, cx);
            }
            draw_chip(cx, cy, L"双 Q8_0 KV", Col::BgSurface, Col::TextSecondary, cx);
            draw_chip(cx, cy, format_ctx_short(ui_.cfg.ctx_size), Col::BgSurface, Col::TextSecondary, cx);
            if (ui_.has_plan && ui_.plan.mmproj_attached) {
                draw_chip(cx, cy, ui_.plan.mmproj_cpu_only ? L"视觉留 CPU" : L"视觉上 GPU",
                          ui_.plan.mmproj_cpu_only ? Col::BgSurface : Col::GreenSoft,
                          ui_.plan.mmproj_cpu_only ? Col::TextSecondary : Col::GreenDark, cx);
            }

            // Hero CTA buttons (top-right)
            if (!active) {
                draw_pill_btn(D2D1::RectF(hero.right - 134.0f, hero.top + 16.0f, hero.right - 20.0f, hero.top + 52.0f),
                              worker_busy ? L"检查中..." : L"▶  启动服务", HitId::BtnStart,
                              Col::Blue, Col::BlueHover, 0xFFFFFF, !worker_busy, false, 0, 10.0f);
            } else {
                draw_pill_btn(D2D1::RectF(hero.right - 204.0f, hero.top + 16.0f, hero.right - 114.0f, hero.top + 52.0f),
                              L"↻ 重启", HitId::BtnRestart,
                              Col::BgSurface, Col::BgSurfaceHover, Col::TextPrimary, !worker_busy, true, 0, 10.0f);
                draw_pill_btn(D2D1::RectF(hero.right - 104.0f, hero.top + 16.0f, hero.right - 20.0f, hero.top + 52.0f),
                              L"■ 停止", HitId::BtnStop,
                              Col::Red, Col::RedHover, 0xFFFFFF, !worker_busy, false, 0, 10.0f);
            }

            // Model picker row
            const float my = hero.top + 72.0f;
            text(L"当前模型", D2D1::RectF(hero.left + 20.0f, my, hero.left + 78.0f, my + 32.0f),
                 res_.f_small_sb, Col::TextSecondary);
            const D2D1_RECT_F mdrop = D2D1::RectF(hero.left + 80.0f, my, hero.right - 208.0f, my + 32.0f);
            ui_.model_anchor = mdrop;
            fill_rr(mdrop, 9.0f, is_hot(HitId::ModelDropdown) ? Col::BgSurfaceHover : Col::BgSurface);
            stroke_rr(mdrop, 9.0f, ui_.model_popover ? Col::Blue : Col::BorderStrong, ui_.model_popover ? 1.5f : 1.0f);
            std::wstring mdisplay = ui_.cfg.model_path.empty() ? L"点击选择已扫描模型..." : fs::path(ui_.cfg.model_path).filename().wstring();
            if (const auto* sel = ui_.selected_model()) mdisplay = sel->display_name;
            text(mdisplay, D2D1::RectF(mdrop.left + 12.0f, mdrop.top, mdrop.right - 28.0f, mdrop.bottom),
                 res_.f_small, Col::TextPrimary);
            const float chx = mdrop.right - 15.0f, chy = (mdrop.top + mdrop.bottom) * 0.5f;
            color(Col::TextSecondary);
            rt_->DrawLine(D2D1::Point2F(chx - 4.0f, chy - 2.0f), D2D1::Point2F(chx, chy + 2.5f), br_, 1.5f);
            rt_->DrawLine(D2D1::Point2F(chx, chy + 2.5f), D2D1::Point2F(chx + 4.0f, chy - 2.0f), br_, 1.5f);
            add_hit(mdrop, HitId::ModelDropdown);

            draw_pill_btn(D2D1::RectF(hero.right - 200.0f, my, hero.right - 122.0f, my + 32.0f),
                          L"刷新列表", HitId::BtnRefreshModels, Col::BgSurface, Col::BgSurfaceHover, Col::TextPrimary, true, true, 0, 9.0f);
            draw_pill_btn(D2D1::RectF(hero.right - 114.0f, my, hero.right - 20.0f, my + 32.0f),
                          L"+ 导入 .gguf", HitId::BtnBrowseModel, Col::BlueSoft, 0xD8EAFF, Col::Blue, true, false, 0, 9.0f);

            // Apple sliding Segmented Control (Presets with clear everyday Chinese names)
            const float sy = hero.top + 114.0f;
            text(L"运行模式", D2D1::RectF(hero.left + 20.0f, sy, hero.left + 78.0f, sy + 32.0f),
                 res_.f_small_sb, Col::TextSecondary);
            const float seg_w = std::min(436.0f, bw - 310.0f);
            const D2D1_RECT_F seg_track = D2D1::RectF(hero.left + 80.0f, sy, hero.left + 80.0f + std::max(300.0f, seg_w), sy + 32.0f);
            ui_.rc_preset_track = seg_track;
            ui_.rc_preset_seg = D2D1::RectF(seg_track.left - 3.0f, seg_track.top - 3.0f, seg_track.right + 3.0f, seg_track.bottom + 3.0f);
            draw_segmented_3(seg_track,
                             L"文字对话优先", L"图片/多模态优先", L"其他模型兼容",
                             ui_.preset_anim.cur,
                             HitId::PresetSeg0, HitId::PresetSeg1, HitId::PresetSeg2);

            // Right quick pills on preset row
            float qx = hero.right - 20.0f;
            auto rpill = [&](std::wstring_view lbl, float w, HitId id, bool en) {
                const D2D1_RECT_F r = D2D1::RectF(qx - w, sy + 1.0f, qx, sy + 31.0f);
                draw_pill_btn(r, lbl, id, Col::BgSurface, Col::BgSurfaceHover, Col::TextPrimary, en, true, 0, 8.0f);
                qx -= w + 6.0f;
            };
            rpill(L"预检", 52.0f, HitId::BtnDryRun, !worker_busy);
            rpill(L"修剪内存", 68.0f, HitId::BtnTrim, running && !worker_busy);
            rpill(L"WebUI", 58.0f, HitId::BtnWebUI, running);

            // Plain-language explanation strip directly under preset selector
            const D2D1_RECT_F desc_rc = D2D1::RectF(hero.left + 20.0f, sy + 42.0f, hero.right - 20.0f, sy + 68.0f);
            ui_.rc_preset_desc = desc_rc;
            draw_preset_desc_strip(desc_rc);
        }

        // 2. Always-visible 3-field API Strip (selectable native EDIT boxes + 1-click copy!)
        const float api_y = hero.bottom + 10.0f;
        const float api_h = 68.0f;
        const D2D1_RECT_F api_card = D2D1::RectF(body.left, api_y, body.right, api_y + api_h);
        if (in_clip(api_card)) {
            fill_card(api_card, 12.0f);
            text(L"API 接入信息", D2D1::RectF(api_card.left + 16.0f, api_card.top + 6.0f, api_card.left + 112.0f, api_card.top + 26.0f),
                 res_.f_small_sb, Col::TextPrimary);
            text(L"OpenAI 兼容 · 文本可直接框选复制，接入工具请点右侧“Agent 参数”",
                 D2D1::RectF(api_card.left + 106.0f, api_card.top + 6.0f, api_card.right - 190.0f, api_card.top + 26.0f),
                 res_.f_caption, Col::TextTertiary);
            draw_pill_btn(D2D1::RectF(api_card.right - 180.0f, api_card.top + 6.0f, api_card.right - 108.0f, api_card.top + 27.0f),
                          L"复制全部", HitId::ApiCopyAll, Col::BgSurface, Col::BgSurfaceHover, Col::TextPrimary, true, true, 0, 6.0f, res_.f_caption);
            draw_pill_btn(D2D1::RectF(api_card.right - 100.0f, api_card.top + 6.0f, api_card.right - 14.0f, api_card.top + 27.0f),
                          L"Agent 参数 →", HitId::ApiGoTab, Col::BlueSoft, 0xD8EAFF, Col::Blue, true, false, 0, 6.0f, res_.f_caption);

            const float ftop = api_card.top + 32.0f;
            const float fbot = api_card.bottom - 9.0f;
            const float inner_w = api_card.right - api_card.left - 32.0f;
            const float w_url = std::floor(inner_w * 0.46f);
            const float w_model = std::floor(inner_w * 0.28f);
            const float w_key = inner_w - w_url - w_model - 20.0f;

            auto draw_mini_field = [&](float fx, float fw, std::wstring_view lbl, std::wstring_view val,
                                       HitId copy_id, bool& show_f, D2D1_RECT_F& out_rc) {
                const float lw = measure_text_w(lbl, res_.f_caption) + 8.0f;
                const D2D1_RECT_F box = D2D1::RectF(fx, ftop, fx + fw, fbot);
                fill_rr(box, 7.0f, Col::BgSurface);
                stroke_rr(box, 7.0f, Col::Border, 1.0f);
                text(lbl, D2D1::RectF(box.left + 8.0f, box.top, box.left + lw, box.bottom),
                     res_.f_caption, Col::TextSecondary, DWRITE_TEXT_ALIGNMENT_LEADING, false);
                const D2D1_RECT_F vr = D2D1::RectF(box.left + lw + 2.0f, box.top + 1.0f, box.right - 44.0f, box.bottom - 1.0f);
                if (preview_mode) {
                    text(val, D2D1::RectF(vr.left + 2.0f, vr.top, vr.right, vr.bottom), res_.f_mono, Col::TextPrimary);
                } else {
                    show_f = true;
                    out_rc = vr;
                }
                draw_pill_btn(D2D1::RectF(box.right - 41.0f, box.top + 3.0f, box.right - 3.0f, box.bottom - 3.0f),
                              L"复制", copy_id, 0xFFFFFF, Col::BlueSoft, Col::Blue, true, true, 0, 5.0f, res_.f_caption);
            };
            float fx = api_card.left + 16.0f;
            draw_mini_field(fx, w_url, L"URL", ui_.effective_api_base(), HitId::ApiCopyUrl, ui_.show_ov_url, ui_.rc_ov_url);
            fx += w_url + 10.0f;
            draw_mini_field(fx, w_model, L"Model", ui_.effective_alias(), HitId::ApiCopyModel, ui_.show_ov_model, ui_.rc_ov_model);
            fx += w_model + 10.0f;
            draw_mini_field(fx, w_key, L"Key", ui_.effective_api_key(), HitId::ApiCopyKey, ui_.show_ov_key, ui_.rc_ov_key);
        }

        // 3. 4 KPI Metric Cards
        const float kpi_y = api_card.bottom + 10.0f;
        const float kpi_h = 78.0f;
        const float gap = 12.0f;
        const float kw = (bw - gap * 3.0f) / 4.0f;

        if (in_clip(D2D1::RectF(body.left, kpi_y, body.right, kpi_y + kpi_h))) {
            std::wstring v_spd = L"—", s_spd = running ? L"等待首个请求" : L"MTP=1 单草稿已就绪";
            if (ui_.status.metrics.valid && ui_.status.metrics.predicted_tokens_total > 0.0) {
                v_spd = utf8_to_wide(format_double(ui_.status.metrics.last_decode_tps, 1)) + L" t/s";
                s_spd = ui_.status.metrics.has_mtp_stats
                            ? (L"MTP 接受率 " + utf8_to_wide(format_double(ui_.status.metrics.mtp_accept_pct, 0)) + L"%")
                            : (L"累计 " + std::to_wstring(static_cast<int>(ui_.status.metrics.predicted_tokens_total)) + L" tok");
            }

            const double avail_ram = ui_.status.sys_avail_gib > 0.0 ? ui_.status.sys_avail_gib
                                     : (ui_.has_plan ? ui_.plan.mem.avail_ram_gib : 0.0);
            const double total_ram = ui_.has_plan ? ui_.plan.mem.total_ram_gib : 0.0;
            std::wstring v_ram = total_ram > 0 ? (utf8_to_wide(format_double(avail_ram, 1)) + L" GiB") : L"—";
            std::wstring s_ram = ui_.status.trim_done
                                     ? (L"已修剪 " + utf8_to_wide(format_double(ui_.status.trim_before_gib, 1)) + L" → " +
                                        utf8_to_wide(format_double(ui_.status.trim_after_gib, 1)) + L"G")
                                     : (total_ram > 0 ? (L"总内存 " + utf8_to_wide(format_double(total_ram, 1)) + L" GiB") : L"待查询");

            const double g_bud = ui_.status.gpu_budget_gib > 0.0 ? ui_.status.gpu_budget_gib
                                 : (ui_.has_plan ? ui_.plan.gpu.dedicated_budget_gib : 0.0);
            const double g_use = ui_.status.gpu_budget_gib > 0.0 ? ui_.status.gpu_used_gib
                                 : (ui_.has_plan ? ui_.plan.gpu.dedicated_usage_gib : 0.0);
            const std::wstring gpu_short = (ui_.has_plan && ui_.plan.gpu.ok) ? format_gpu_short_name(ui_.plan.gpu.name) : L"独显";
            std::wstring v_vram = g_bud > 0 ? (utf8_to_wide(format_double(g_use, 1)) + L" / " +
                                               utf8_to_wide(format_double(g_bud, 1)) + L"G")
                                            : L"—";
            std::wstring s_vram = g_bud > 0 ? (L"余量 " + utf8_to_wide(format_double(std::max(0.0, g_bud - g_use), 1)) + L"G · " + gpu_short)
                                            : L"未检测到独显";

            std::wstring v_cpu = (ui_.has_plan && ui_.plan.cpu.ok)
                                     ? (std::to_wstring(ui_.plan.threads) + L" / " + std::to_wstring(ui_.plan.cpu.logical_threads) + L"T")
                                     : L"—";
            std::wstring s_cpu = (ui_.has_plan && ui_.plan.cpu.ok)
                                     ? (format_hex_mask(ui_.plan.cpu.inference_mask) + L" · " +
                                        (ui_.status.pid ? (L"PID " + std::to_wstring(ui_.status.pid))
                                                        : format_reserved_cpus_short(ui_.plan.cpu)))
                                     : L"拓扑未读取";

            draw_kpi_card(D2D1::RectF(body.left, kpi_y, body.left + kw, kpi_y + kpi_h), L"生成速度", v_spd, s_spd, Col::Blue);
            draw_kpi_card(D2D1::RectF(body.left + (kw + gap), kpi_y, body.left + kw * 2 + gap, kpi_y + kpi_h), L"桌面可用内存", v_ram, s_ram, Col::GreenDark);
            draw_kpi_card(D2D1::RectF(body.left + (kw + gap) * 2, kpi_y, body.left + kw * 3 + gap * 2, kpi_y + kpi_h), L"独立显存占用", v_vram, s_vram, Col::Indigo);
            draw_kpi_card(D2D1::RectF(body.left + (kw + gap) * 3, kpi_y, body.right, kpi_y + kpi_h), L"CPU 亲和调度", v_cpu, s_cpu, Col::TextPrimary);
        }

        // 4. Compact Live Terminal Card
        const float ty = kpi_y + kpi_h + 10.0f;
        const D2D1_RECT_F trc = D2D1::RectF(body.left, ty, body.right, body.bottom);
        ui_.term_area = trc;
        if (in_clip(trc)) draw_terminal_card(trc, true);
    }

    void draw_api_page(const D2D1_RECT_F& body, bool preview_mode) {
        const float L = body.left, R = body.right;
        const float bw = R - L;
        const bool running = (ui_.status.state == ServerState::Running);

        // Card 1: Complete visible API credentials (all 4 fields are native selectable EDITs!)
        const float c1h = 148.0f;
        const D2D1_RECT_F c1 = D2D1::RectF(L, body.top, R, body.top + c1h);
        if (in_clip(c1)) {
            fill_card(c1, 13.0f);
            text(L"完整 API 接入凭据", D2D1::RectF(c1.left + 18.0f, c1.top + 10.0f, c1.left + 210.0f, c1.top + 32.0f),
                 res_.f_h2, Col::TextPrimary);
            text(L"OpenAI 兼容协议 · 支持鼠标框选 Ctrl+C 或一键复制",
                 D2D1::RectF(c1.left + 18.0f, c1.top + 30.0f, c1.right - 220.0f, c1.top + 48.0f),
                 res_.f_caption, Col::TextSecondary);
            draw_pill_btn(D2D1::RectF(c1.right - 196.0f, c1.top + 14.0f, c1.right - 116.0f, c1.top + 42.0f),
                          L"打开 WebUI", HitId::BtnWebUI, Col::BgSurface, Col::BgSurfaceHover, Col::TextPrimary, running, true, 0, 8.0f);
            draw_pill_btn(D2D1::RectF(c1.right - 108.0f, c1.top + 14.0f, c1.right - 16.0f, c1.top + 42.0f),
                          L"复制全部信息", HitId::ApiCopyAll, Col::Blue, Col::BlueHover, 0xFFFFFF, true, false, 0, 8.0f);
            line(c1.left + 16.0f, c1.top + 52.0f, c1.right - 16.0f, c1.top + 52.0f, 0xECECEF);

            const float col_gap = 16.0f;
            const float cw = (bw - 32.0f - col_gap) * 0.5f;
            auto draw_cred_row = [&](float x0, float y0, float w, const wchar_t* lbl, const std::wstring& val,
                                     HitId copy_id, bool& show_f, D2D1_RECT_F& out_rc) {
                text(lbl, D2D1::RectF(x0, y0, x0 + 70.0f, y0 + 34.0f), res_.f_small_sb, Col::TextSecondary);
                const D2D1_RECT_F box = D2D1::RectF(x0 + 72.0f, y0 + 2.0f, x0 + w - 58.0f, y0 + 32.0f);
                fill_rr(box, 7.0f, Col::BgSurface);
                stroke_rr(box, 7.0f, Col::BorderStrong, 1.0f);
                if (preview_mode) {
                    text(val, D2D1::RectF(box.left + 8.0f, box.top, box.right - 8.0f, box.bottom), res_.f_mono, Col::TextPrimary);
                } else {
                    show_f = true;
                    out_rc = box;
                }
                draw_pill_btn(D2D1::RectF(x0 + w - 52.0f, y0 + 2.0f, x0 + w, y0 + 32.0f),
                              L"复制", copy_id, 0xFFFFFF, Col::BlueSoft, Col::Blue, true, true, 0, 7.0f);
            };
            const float xL = c1.left + 16.0f;
            const float xR = xL + cw + col_gap;
            draw_cred_row(xL, c1.top + 60.0f, cw, L"Base URL", ui_.effective_api_base(),
                          HitId::ApiCopyUrl, ui_.show_api_url, ui_.rc_api_url);
            draw_cred_row(xR, c1.top + 60.0f, cw, L"Model ID", ui_.effective_alias(),
                          HitId::ApiCopyModel, ui_.show_api_model, ui_.rc_api_model);
            draw_cred_row(xL, c1.top + 102.0f, cw, L"API Key", ui_.effective_api_key(),
                          HitId::ApiCopyKey, ui_.show_api_key, ui_.rc_api_key);
            draw_cred_row(xR, c1.top + 102.0f, cw, L"Chat 端点", ui_.effective_chat_url(),
                          HitId::ApiCopyChatUrl, ui_.show_api_chat, ui_.rc_api_chat);
        }

        // Card 2: 2 side-by-side Agent / Client recommended parameter cards
        const float c2y = c1.bottom + 12.0f;
        const float c2h = 176.0f;
        const float gap2 = 12.0f;
        const float half_w = (bw - gap2) * 0.5f;
        const D2D1_RECT_F aL = D2D1::RectF(L, c2y, L + half_w, c2y + c2h);
        const D2D1_RECT_F aR = D2D1::RectF(L + half_w + gap2, c2y, R, c2y + c2h);

        auto draw_param_kv = [&](float x0, float y0, float w, const wchar_t* k, const std::wstring& v) {
            text(k, D2D1::RectF(x0, y0, x0 + w * 0.58f, y0 + 20.0f), res_.f_small, Col::TextSecondary);
            text(v, D2D1::RectF(x0 + w * 0.54f, y0, x0 + w, y0 + 20.0f), res_.f_mono, Col::TextPrimary, DWRITE_TEXT_ALIGNMENT_TRAILING);
        };

        if (in_clip(aL)) {
            fill_card(aL, 12.0f);
            text(L"编码 / Agent 工具调用（推荐）", D2D1::RectF(aL.left + 16.0f, aL.top + 10.0f, aL.right - 104.0f, aL.top + 32.0f),
                 res_.f_body_sb, Col::TextPrimary);
            draw_pill_btn(D2D1::RectF(aL.right - 96.0f, aL.top + 10.0f, aL.right - 14.0f, aL.top + 34.0f),
                          L"复制 JSON", HitId::ApiCopyAgentCoding, Col::BlueSoft, 0xD8EAFF, Col::Blue, true, false, 0, 7.0f, res_.f_caption);
            line(aL.left + 14.0f, aL.top + 40.0f, aL.right - 14.0f, aL.top + 40.0f, 0xECECEF);
            const float cw = (half_w - 44.0f) * 0.5f;
            const float cx0 = aL.left + 16.0f, cx1 = cx0 + cw + 12.0f;
            draw_param_kv(cx0, aL.top + 48.0f, cw, L"temperature", L"0.2");
            draw_param_kv(cx1, aL.top + 48.0f, cw, L"top_p / top_k", L"0.9 / 20");
            draw_param_kv(cx0, aL.top + 71.0f, cw, L"min_p", L"0.0");
            draw_param_kv(cx1, aL.top + 71.0f, cw, L"max_tokens", L"4096");
            draw_param_kv(cx0, aL.top + 94.0f, cw, L"stream / cache", L"true / true");
            draw_param_kv(cx1, aL.top + 94.0f, cw, L"parallel_tools", L"false");
            draw_param_kv(cx0, aL.top + 117.0f, cw, L"timeout_sec", L"180 s");
            draw_param_kv(cx1, aL.top + 117.0f, cw, L"context_window", std::to_wstring(ui_.cfg.ctx_size));
            const D2D1_RECT_F note = D2D1::RectF(aL.left + 14.0f, aL.bottom - 33.0f, aL.right - 14.0f, aL.bottom - 9.0f);
            fill_rr(note, 6.0f, Col::BlueSoft, 0.72f);
            text(L"已启用 --jinja 与 --parallel 1：关闭并行工具调用避免排队超时",
                 D2D1::RectF(note.left + 10.0f, note.top, note.right - 10.0f, note.bottom), res_.f_caption, 0x0B56B3);
        }

        if (in_clip(aR)) {
            fill_card(aR, 12.0f);
            text(L"通用对话 / 长文本写作", D2D1::RectF(aR.left + 16.0f, aR.top + 10.0f, aR.right - 104.0f, aR.top + 32.0f),
                 res_.f_body_sb, Col::TextPrimary);
            draw_pill_btn(D2D1::RectF(aR.right - 96.0f, aR.top + 10.0f, aR.right - 14.0f, aR.top + 34.0f),
                          L"复制 JSON", HitId::ApiCopyAgentChat, Col::GreenSoft, 0xD2F2DC, Col::GreenDark, true, false, 0, 7.0f, res_.f_caption);
            line(aR.left + 14.0f, aR.top + 40.0f, aR.right - 14.0f, aR.top + 40.0f, 0xECECEF);
            const float cw = (half_w - 44.0f) * 0.5f;
            const float cx0 = aR.left + 16.0f, cx1 = cx0 + cw + 12.0f;
            draw_param_kv(cx0, aR.top + 48.0f, cw, L"temperature", L"0.7");
            draw_param_kv(cx1, aR.top + 48.0f, cw, L"top_p / top_k", L"0.9 / 20");
            draw_param_kv(cx0, aR.top + 71.0f, cw, L"min_p", L"0.05");
            draw_param_kv(cx1, aR.top + 71.0f, cw, L"repeat_penalty", L"1.05");
            draw_param_kv(cx0, aR.top + 94.0f, cw, L"max_tokens", L"4096");
            draw_param_kv(cx1, aR.top + 94.0f, cw, L"stream", L"true");
            draw_param_kv(cx0, aR.top + 117.0f, cw, L"reasoning", ui_.cfg.reasoning_on ? L"on" : L"off");
            draw_param_kv(cx1, aR.top + 117.0f, cw, L"context_window", std::to_wstring(ui_.cfg.ctx_size));
            const D2D1_RECT_F note = D2D1::RectF(aR.left + 14.0f, aR.bottom - 33.0f, aR.right - 14.0f, aR.bottom - 9.0f);
            fill_rr(note, 6.0f, Col::GreenSoft, 0.72f);
            text(L"MTP=1 + 双 Q8_0 KV 已就绪；长文建议客户端保留 prompt cache",
                 D2D1::RectF(note.left + 10.0f, note.top, note.right - 10.0f, note.bottom), res_.f_caption, Col::GreenDark);
        }

        // Card 3: Dark selectable code template card
        const D2D1_RECT_F c3 = D2D1::RectF(L, c2y + c2h + 12.0f, R, body.bottom);
        if (in_clip(c3)) {
            fill_rr(c3, 12.0f, Col::BgTerminal);
            stroke_rr(c3, 12.0f, 0x333338, 1.0f);

            const float bar_h = 38.0f;
            const D2D1_RECT_F bar = D2D1::RectF(c3.left, c3.top, c3.right, c3.top + bar_h);
            fill_rr(bar, 12.0f, Col::BgTerminalBar);
            color(Col::BgTerminalBar);
            rt_->FillRectangle(D2D1::RectF(c3.left, c3.top + 16.0f, c3.right, c3.top + bar_h), br_);
            line(c3.left, c3.top + bar_h, c3.right, c3.top + bar_h, 0x38383D, 1.0f);

            const float dy = c3.top + bar_h * 0.5f;
            color(0xFF5F57); rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c3.left + 16.0f, dy), 4.5f, 4.5f), br_);
            color(0xFEBC2E); rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c3.left + 31.0f, dy), 4.5f, 4.5f), br_);
            color(0x28C840); rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c3.left + 46.0f, dy), 4.5f, 4.5f), br_);

            const D2D1_RECT_F seg = D2D1::RectF(c3.left + 66.0f, c3.top + 6.0f, c3.left + 368.0f, c3.top + bar_h - 6.0f);
            ui_.rc_api_tpl_track = seg;
            ui_.rc_api_tpl_seg = D2D1::RectF(seg.left - 3.0f, seg.top - 2.0f, seg.right + 3.0f, seg.bottom + 2.0f);
            draw_segmented_3_dark(seg, L"OpenAI JSON", L"curl 测试", L"Python SDK",
                                  ui_.api_tpl_anim.cur,
                                  HitId::ApiTplSeg0, HitId::ApiTplSeg1, HitId::ApiTplSeg2);

            draw_pill_btn(D2D1::RectF(c3.right - 92.0f, c3.top + 7.0f, c3.right - 12.0f, c3.top + bar_h - 7.0f),
                          L"复制模板", HitId::ApiCopyTemplate, 0x3A3A40, 0x4B4B52, 0xFFFFFF, true, false, 0, 7.0f, res_.f_caption);

            const D2D1_RECT_F code_rc = D2D1::RectF(c3.left + 14.0f, c3.top + bar_h + 10.0f, c3.right - 12.0f, c3.bottom - 10.0f);
            if (preview_mode) {
                text(ui_.current_api_template(), code_rc, res_.f_mono_sm, 0xE5E5EA,
                     DWRITE_TEXT_ALIGNMENT_LEADING, false);
            } else {
                ui_.show_api_tpl = true;
                ui_.rc_api_tpl = code_rc;
            }
        }
    }

    void draw_segmented_3_dark(const D2D1_RECT_F& track, std::wstring_view l0, std::wstring_view l1, std::wstring_view l2,
                               float anim_pos, HitId id0, HitId id1, HitId id2) {
        fill_rr(track, 7.0f, 0x1E1E22);
        const float pad = 2.0f;
        const float iw = (track.right - track.left - pad * 2.0f) / 3.0f;
        const float px = track.left + pad + anim_pos * iw;
        fill_rr(D2D1::RectF(px, track.top + pad, px + iw, track.bottom - pad), 5.5f, 0x48484F);
        const wchar_t* labels[3] = {l0.data(), l1.data(), l2.data()};
        const size_t lens[3] = {l0.size(), l1.size(), l2.size()};
        const HitId ids[3] = {id0, id1, id2};
        for (int i = 0; i < 3; ++i) {
            const D2D1_RECT_F seg = D2D1::RectF(track.left + pad + i * iw, track.top,
                                                track.left + pad + (i + 1) * iw, track.bottom);
            const bool active = (std::fabs(anim_pos - static_cast<float>(i)) < 0.5f);
            text(std::wstring_view(labels[i], lens[i]), seg,
                 active ? res_.f_caption : res_.f_caption,
                 active ? 0xFFFFFF : 0xAEAEB2,
                 DWRITE_TEXT_ALIGNMENT_CENTER, false);
            add_hit(seg, ids[i]);
        }
    }

    void draw_kpi_card(const D2D1_RECT_F& r, std::wstring_view title, std::wstring_view val,
                       std::wstring_view sub, uint32_t accent) {
        fill_card(r, 12.0f);
        text(title, D2D1::RectF(r.left + 15.0f, r.top + 11.0f, r.right - 12.0f, r.top + 28.0f),
             res_.f_small, Col::TextSecondary);
        text(val, D2D1::RectF(r.left + 15.0f, r.top + 29.0f, r.right - 12.0f, r.top + 59.0f),
             res_.f_kpi, accent);
        text(sub, D2D1::RectF(r.left + 15.0f, r.top + 59.0f, r.right - 12.0f, r.top + 76.0f),
             res_.f_caption, Col::TextTertiary);
    }

    void draw_segmented_3(const D2D1_RECT_F& track, std::wstring_view l0, std::wstring_view l1, std::wstring_view l2,
                          float anim_pos, HitId id0, HitId id1, HitId id2) {
        fill_rr(track, 9.0f, Col::BgSegTrack);
        const float pad = 2.5f;
        const float iw = (track.right - track.left - pad * 2.0f) / 3.0f;
        const float px = track.left + pad + anim_pos * iw;
        const D2D1_RECT_F thumb = D2D1::RectF(px, track.top + pad, px + iw, track.bottom - pad);
        fill_rr(D2D1::RectF(thumb.left, thumb.top + 1.0f, thumb.right, thumb.bottom + 1.5f), 7.0f, 0x000000, 0.08f);
        fill_rr(thumb, 7.0f, 0xFFFFFF);

        const wchar_t* labels[3] = {l0.data(), l1.data(), l2.data()};
        const size_t lens[3] = {l0.size(), l1.size(), l2.size()};
        const HitId ids[3] = {id0, id1, id2};
        for (int i = 0; i < 3; ++i) {
            const D2D1_RECT_F seg = D2D1::RectF(track.left + pad + i * iw, track.top,
                                                track.left + pad + (i + 1) * iw, track.bottom);
            const bool active = (std::fabs(anim_pos - static_cast<float>(i)) < 0.5f);
            text(std::wstring_view(labels[i], lens[i]), seg,
                 active ? res_.f_small_sb : res_.f_small,
                 active ? Col::TextPrimary : Col::TextSecondary,
                 DWRITE_TEXT_ALIGNMENT_CENTER, false);
            add_hit(seg, ids[i]);
        }
    }

    void draw_segmented_4(const D2D1_RECT_F& track, const wchar_t* const labels[4],
                          float anim_pos, const HitId ids[4]) {
        fill_rr(track, 9.0f, Col::BgSegTrack);
        const float pad = 2.5f;
        const float iw = (track.right - track.left - pad * 2.0f) / 4.0f;
        const float px = track.left + pad + anim_pos * iw;
        const D2D1_RECT_F thumb = D2D1::RectF(px, track.top + pad, px + iw, track.bottom - pad);
        fill_rr(D2D1::RectF(thumb.left, thumb.top + 1.0f, thumb.right, thumb.bottom + 1.5f), 7.0f, 0x000000, 0.08f);
        fill_rr(thumb, 7.0f, 0xFFFFFF);
        for (int i = 0; i < 4; ++i) {
            const D2D1_RECT_F seg = D2D1::RectF(track.left + pad + i * iw, track.top,
                                                track.left + pad + (i + 1) * iw, track.bottom);
            const bool active = (std::fabs(anim_pos - static_cast<float>(i)) < 0.5f);
            text(labels[i], seg, active ? res_.f_small_sb : res_.f_small,
                 active ? Col::TextPrimary : Col::TextSecondary,
                 DWRITE_TEXT_ALIGNMENT_CENTER, false);
            add_hit(seg, ids[i]);
        }
    }

    void draw_toggle(float right_x, float cy, float state, HitId id, bool enabled = true, int tgl_idx = -1) {
        const float tw = 40.0f, th = 22.0f;
        const D2D1_RECT_F r = D2D1::RectF(right_x - tw, cy - th * 0.5f, right_x, cy + th * 0.5f);
        if (tgl_idx >= 0 && tgl_idx < 7) {
            ui_.rc_tgl[tgl_idx] = D2D1::RectF(r.left - 3.0f, r.top - 3.0f, r.right + 3.0f, r.bottom + 3.0f);
            ui_.tgl_enabled[tgl_idx] = enabled;
        }
        const float t = std::clamp(state, 0.0f, 1.0f);
        const uint8_t cr = static_cast<uint8_t>(0xE5 + (0x34 - 0xE5) * t);
        const uint8_t cg = static_cast<uint8_t>(0xE5 + (0xC7 - 0xE5) * t);
        const uint8_t cb = static_cast<uint8_t>(0xEA + (0x59 - 0xEA) * t);
        const uint32_t bg = (uint32_t(cr) << 16) | (uint32_t(cg) << 8) | cb;
        fill_rr(r, th * 0.5f, bg, enabled ? 1.0f : 0.45f);
        const float tr = 9.0f;
        const float tx = r.left + 2.0f + tr + t * (tw - 4.0f - tr * 2.0f);
        color(0x000000, 0.14f);
        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(tx, cy + 1.0f), tr, tr), br_);
        color(0xFFFFFF);
        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(tx, cy), tr, tr), br_);
        if (enabled) add_hit(r, id);
    }

    void draw_terminal_card(const D2D1_RECT_F& r, bool compact) {
        ui_.term_area = r;
        fill_rr(r, 12.0f, Col::BgTerminal);
        stroke_rr(r, 12.0f, 0x333338, 1.0f);

        // Top toolbar
        const float bar_h = 34.0f;
        const D2D1_RECT_F bar = D2D1::RectF(r.left, r.top, r.right, r.top + bar_h);
        fill_rr(bar, 12.0f, Col::BgTerminalBar);
        color(Col::BgTerminalBar);
        rt_->FillRectangle(D2D1::RectF(r.left, r.top + 16.0f, r.right, r.top + bar_h), br_);
        line(r.left, r.top + bar_h, r.right, r.top + bar_h, 0x38383D, 1.0f);

        // Subtle macOS traffic-light dots
        const float dy = r.top + bar_h * 0.5f;
        color(0xFF5F57); rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(r.left + 16.0f, dy), 4.5f, 4.5f), br_);
        color(0xFEBC2E); rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(r.left + 31.0f, dy), 4.5f, 4.5f), br_);
        color(0x28C840); rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(r.left + 46.0f, dy), 4.5f, 4.5f), br_);

        text(compact ? L"实时输出" : L"完整终端日志",
             D2D1::RectF(r.left + 62.0f, r.top, r.left + 200.0f, r.top + bar_h),
             res_.f_small_sb, 0xD1D1D6);

        // Toolbar buttons on right
        float bx = r.right - 10.0f;
        auto tbtn = [&](std::wstring_view lbl, float w, HitId id) {
            const D2D1_RECT_F br_rc = D2D1::RectF(bx - w, r.top + 6.0f, bx, r.top + bar_h - 6.0f);
            fill_rr(br_rc, 6.0f, is_hot(id) ? 0x3A3A40 : 0x2F2F35);
            text(lbl, br_rc, res_.f_caption, 0xE5E5EA, DWRITE_TEXT_ALIGNMENT_CENTER, false);
            add_hit(br_rc, id);
            bx -= w + 6.0f;
        };
        if (compact) tbtn(L"展开", 44.0f, HitId::TermExpand);
        else tbtn(L"导出", 44.0f, HitId::TermExport);
        tbtn(L"目录", 44.0f, HitId::TermOpenLogs);
        tbtn(L"清空", 44.0f, HitId::TermClear);
        tbtn(L"复制", 44.0f, HitId::TermCopy);

        // Terminal content
        const D2D1_RECT_F area = D2D1::RectF(r.left + 14.0f, r.top + bar_h + 8.0f, r.right - 14.0f, r.bottom - 10.0f);
        const float line_h = 17.0f;
        const int vis_lines = std::max(1, static_cast<int>((area.bottom - area.top) / line_h));
        const int total = static_cast<int>(ui_.logs.size());
        ui_.term_max_scroll = std::max(0, total - vis_lines);
        ui_.term_scroll = std::clamp(ui_.term_scroll, 0, ui_.term_max_scroll);

        rt_->PushAxisAlignedClip(area, D2D1_ANTIALIAS_MODE_ALIASED);
        if (total == 0) {
            text(L"等待日志输出...", area, res_.f_mono, 0x8E8E93, DWRITE_TEXT_ALIGNMENT_LEADING);
        } else {
            const int end_idx = total - ui_.term_scroll;
            const int start_idx = std::max(0, end_idx - vis_lines);
            float y = area.top;
            for (int i = start_idx; i < end_idx; ++i) {
                const auto& line_s = ui_.logs[static_cast<size_t>(i)];
                uint32_t lc = 0xD4D4DC;
                if (line_s.find(L"[OK]") != std::wstring::npos) lc = 0x67E480;
                else if (line_s.find(L"[READY]") != std::wstring::npos) lc = 0x64D2FF;
                else if (line_s.find(L"[WARN]") != std::wstring::npos) lc = 0xFFD60A;
                else if (line_s.find(L"[ERR]") != std::wstring::npos) lc = 0xFF6961;
                else if (line_s.find(L"[TRIM]") != std::wstring::npos) lc = 0xBF94FF;
                else if (line_s.find(L"[INFO]") != std::wstring::npos) lc = 0xA1A1AA;
                text(line_s, D2D1::RectF(area.left, y, area.right, y + line_h), res_.f_mono, lc,
                     DWRITE_TEXT_ALIGNMENT_LEADING, true);
                y += line_h;
            }
        }
        rt_->PopAxisAlignedClip();

        // Thin macOS scrollbar
        if (ui_.term_max_scroll > 0) {
            const float track_h = area.bottom - area.top;
            const float thumb_h = std::max(24.0f, track_h * static_cast<float>(vis_lines) / static_cast<float>(total));
            const float frac = 1.0f - static_cast<float>(ui_.term_scroll) / static_cast<float>(ui_.term_max_scroll);
            const float ty = area.top + frac * (track_h - thumb_h);
            fill_rr(D2D1::RectF(r.right - 7.0f, ty, r.right - 3.0f, ty + thumb_h), 2.0f, 0xFFFFFF, 0.25f);
        }
    }

    void draw_scrollbar_light(const D2D1_RECT_F& area, int scroll, int max_scroll, float content_h) {
        if (max_scroll <= 0 || content_h <= 1.0f) return;
        const float track_h = area.bottom - area.top - 8.0f;
        if (track_h <= 20.0f) return;
        const float view_h = area.bottom - area.top;
        const float thumb_h = std::max(26.0f, track_h * std::clamp(view_h / content_h, 0.1f, 1.0f));
        const float frac = static_cast<float>(scroll) / static_cast<float>(max_scroll);
        const float ty = area.top + 4.0f + frac * (track_h - thumb_h);
        fill_rr(D2D1::RectF(area.right + 4.0f, ty, area.right + 8.0f, ty + thumb_h), 2.0f, 0x000000, 0.22f);
    }

    void draw_settings(const D2D1_RECT_F& body, bool preview_mode) {
        // Pinned footer bar (ALWAYS visible at any window height — never hidden below scroll!)
        constexpr float kFooterH = 50.0f;
        const D2D1_RECT_F scroll_area = D2D1::RectF(body.left, body.top, body.right, body.bottom - kFooterH);
        ui_.settings_area = scroll_area;
        const float content_h = 592.0f;
        const float view_h = scroll_area.bottom - scroll_area.top;
        ui_.settings_max_scroll = std::max(0, static_cast<int>(std::ceil(content_h - view_h)));
        ui_.settings_scroll = std::clamp(ui_.settings_scroll, 0, ui_.settings_max_scroll);

        rt_->PushAxisAlignedClip(scroll_area, D2D1_ANTIALIAS_MODE_ALIASED);
        float y = scroll_area.top - static_cast<float>(ui_.settings_scroll);
        const float L = body.left, R = body.right;

        auto group_title = [&](std::wstring_view t) {
            text(t, D2D1::RectF(L + 8.0f, y, R, y + 20.0f), res_.f_small_sb, Col::TextSecondary);
            y += 22.0f;
        };

        auto edit_box = [&](const D2D1_RECT_F& r, int edit_id, std::wstring_view fallback_val,
                            bool& show_flag, D2D1_RECT_F& out_rc) {
            const bool focused = (ui_.focused_edit == edit_id);
            fill_rr(r, 7.0f, 0xFFFFFF);
            stroke_rr(r, 7.0f, focused ? Col::Blue : Col::BorderStrong, focused ? 1.5f : 1.0f);
            if (preview_mode) {
                text(fallback_val, D2D1::RectF(r.left + 8.0f, r.top, r.right - 8.0f, r.bottom),
                     res_.f_small, Col::TextPrimary);
            } else {
                if (r.top >= scroll_area.top - 2.0f && r.bottom <= scroll_area.bottom + 2.0f) {
                    show_flag = true;
                    out_rc = r;
                }
            }
        };

        // Group 1: 服务与网络
        group_title(L"服务与网络");
        const float r1h = 39.0f;
        const float g1h = r1h * 3.0f;
        const D2D1_RECT_F g1 = D2D1::RectF(L, y, R, y + g1h);
        fill_card(g1, 12.0f);

        float ry = g1.top;
        text(L"监听地址", D2D1::RectF(L + 16.0f, ry, L + 110.0f, ry + r1h), res_.f_body, Col::TextPrimary);
        edit_box(D2D1::RectF(L + 116.0f, ry + 6.0f, L + 266.0f, ry + r1h - 6.0f), IDC_EDT_HOST,
                 ui_.cfg.host, ui_.show_host_edit, ui_.rc_host_edit);
        text(L"端口", D2D1::RectF(L + 286.0f, ry, L + 324.0f, ry + r1h), res_.f_body, Col::TextPrimary);
        edit_box(D2D1::RectF(L + 330.0f, ry + 6.0f, L + 412.0f, ry + r1h - 6.0f), IDC_EDT_PORT,
                 std::to_wstring(ui_.cfg.port), ui_.show_port_edit, ui_.rc_port_edit);
        text(L"冲突自动递增", D2D1::RectF(R - 144.0f, ry, R - 60.0f, ry + r1h), res_.f_small, Col::TextSecondary,
             DWRITE_TEXT_ALIGNMENT_TRAILING);
        draw_toggle(R - 16.0f, ry + r1h * 0.5f, ui_.tgl_anim[0].cur, HitId::TglAutoPort, true, 0);
        line(L + 16.0f, ry + r1h, R - 16.0f, ry + r1h, 0xECECEF);

        ry += r1h;
        text(L"上下文长度", D2D1::RectF(L + 16.0f, ry, L + 110.0f, ry + r1h), res_.f_body, Col::TextPrimary);
        const D2D1_RECT_F ctx_rc = D2D1::RectF(L + 116.0f, ry + 6.0f, L + 242.0f, ry + r1h - 6.0f);
        ui_.ctx_anchor = ctx_rc;
        fill_rr(ctx_rc, 7.0f, is_hot(HitId::CtxDropdown) ? Col::BgSurfaceHover : Col::BgSurface);
        stroke_rr(ctx_rc, 7.0f, ui_.ctx_popover ? Col::Blue : Col::BorderStrong, ui_.ctx_popover ? 1.5f : 1.0f);
        text(format_ctx_short(ui_.cfg.ctx_size) + L" (" + std::to_wstring(ui_.cfg.ctx_size) + L")",
             D2D1::RectF(ctx_rc.left + 10.0f, ctx_rc.top, ctx_rc.right - 22.0f, ctx_rc.bottom),
             res_.f_small, Col::TextPrimary);
        const float ccx = ctx_rc.right - 12.0f, ccy = (ctx_rc.top + ctx_rc.bottom) * 0.5f;
        color(Col::TextSecondary);
        rt_->DrawLine(D2D1::Point2F(ccx - 3.5f, ccy - 1.5f), D2D1::Point2F(ccx, ccy + 2.0f), br_, 1.4f);
        rt_->DrawLine(D2D1::Point2F(ccx, ccy + 2.0f), D2D1::Point2F(ccx + 3.5f, ccy - 1.5f), br_, 1.4f);
        add_hit(ctx_rc, HitId::CtxDropdown);

        text(L"API 别名", D2D1::RectF(L + 266.0f, ry, L + 332.0f, ry + r1h), res_.f_body, Col::TextPrimary);
        edit_box(D2D1::RectF(L + 336.0f, ry + 6.0f, L + 480.0f, ry + r1h - 6.0f), IDC_EDT_ALIAS,
                 ui_.cfg.alias, ui_.show_alias_edit, ui_.rc_alias_edit);
        line(L + 16.0f, ry + r1h, R - 16.0f, ry + r1h, 0xECECEF);

        // Dynamic CPU reservation row (adapts automatically to any host core count!)
        ry += r1h;
        text(L"桌面预留 CPU", D2D1::RectF(L + 16.0f, ry, L + 114.0f, ry + r1h), res_.f_body, Col::TextPrimary);
        const std::wstring cpu_dyn =
            (ui_.has_plan && ui_.plan.cpu.ok)
                ? (L"本机 " + std::to_wstring(ui_.plan.cpu.physical_cores) + L"C/" +
                   std::to_wstring(ui_.plan.cpu.logical_threads) + L"T → 推理 " +
                   std::to_wstring(ui_.plan.threads) + L"T (" +
                   format_hex_mask(ui_.plan.cpu.inference_mask) + L") · " +
                   format_reserved_cpus_short(ui_.plan.cpu))
                : L"按本机逻辑核数动态计算";
        text(cpu_dyn, D2D1::RectF(L + 116.0f, ry, R - 236.0f, ry + r1h), res_.f_small, Col::TextSecondary);
        static const wchar_t* const kCpuLbls[4] = {L"0", L"1", L"2 推荐", L"4"};
        static const HitId kCpuIds[4] = {HitId::CpuRes0, HitId::CpuRes1, HitId::CpuRes2, HitId::CpuRes4};
        const D2D1_RECT_F cpu_seg = D2D1::RectF(R - 228.0f, ry + 6.0f, R - 16.0f, ry + r1h - 6.0f);
        ui_.rc_cpu_track = cpu_seg;
        ui_.rc_cpu_seg = D2D1::RectF(cpu_seg.left - 3.0f, cpu_seg.top - 3.0f, cpu_seg.right + 3.0f, cpu_seg.bottom + 3.0f);
        draw_segmented_4(cpu_seg, kCpuLbls, ui_.cpu_res_anim.cur, kCpuIds);

        y += g1h + 12.0f;

        // Group 2: 优化与行为
        group_title(L"优化与行为 (Round 8 FINAL)");
        const float row_h = 38.0f;
        const float g2h = row_h * 7.0f;
        const D2D1_RECT_F g2 = D2D1::RectF(L, y, R, y + g2h);
        fill_card(g2, 12.0f);

        ry = g2.top;
        text(L"MTP=1 投机解码", D2D1::RectF(L + 16.0f, ry, R - 230.0f, ry + row_h), res_.f_body, Col::TextPrimary);
        const D2D1_RECT_F mtp_seg = D2D1::RectF(R - 220.0f, ry + 6.0f, R - 16.0f, ry + row_h - 6.0f);
        ui_.rc_mtp_track = mtp_seg;
        ui_.rc_mtp_seg = D2D1::RectF(mtp_seg.left - 3.0f, mtp_seg.top - 3.0f, mtp_seg.right + 3.0f, mtp_seg.bottom + 3.0f);
        draw_segmented_3(mtp_seg, L"自动", L"开启", L"关闭", ui_.mtp_anim.cur,
                         HitId::MtpSegAuto, HitId::MtpSegOn, HitId::MtpSegOff);
        line(L + 16.0f, ry + row_h, R - 16.0f, ry + row_h, 0xECECEF);

        struct ToggleRow { const wchar_t* title; const wchar_t* sub; int idx; HitId id; bool en; };
        const bool rank_match = model_matches_open_qwen4_rank(ui_.cfg.model_path);
        const ToggleRow rows[6] = {
            {L"禁用草稿后端采样", L"--no-spec-draft-backend-sampling", 1, HitId::TglNoBsamp, true},
            {L"启用内置 WebUI", L"关闭时自动追加 --no-webui（对齐无头 bench2）", 2, HitId::TglWebUI, true},
            {L"就绪后自动修剪工作集", L"EmptyWorkingSet 释放 mmap 占用的物理内存", 3, HitId::TglTrim, true},
            {L"热点专家表 (rank.csv)",
             rank_match ? L"匹配 OpenUncensored Qwen4-35B-A3B，启用静态专家缓存"
                        : L"当前模型非 OpenUncensored 35B，运行时自动禁用",
             4, HitId::TglRank, rank_match},
            {L"低于正常进程优先级", L"BELOW_NORMAL_PRIORITY_CLASS，保障桌面视频流畅", 5, HitId::TglBelowNormal, true},
            {L"关闭窗口最小化到托盘", L"仅在模型运行或加载中生效", 6, HitId::TglMinTray, true},
        };
        for (int i = 0; i < 6; ++i) {
            ry += row_h;
            text(rows[i].title, D2D1::RectF(L + 16.0f, ry + 2.0f, R - 76.0f, ry + 20.0f),
                 res_.f_body, rows[i].en ? Col::TextPrimary : Col::TextTertiary);
            text(rows[i].sub, D2D1::RectF(L + 16.0f, ry + 18.0f, R - 76.0f, ry + 35.0f),
                 res_.f_caption, Col::TextTertiary);
            draw_toggle(R - 16.0f, ry + row_h * 0.5f, ui_.tgl_anim[rows[i].idx].cur, rows[i].id, rows[i].en, rows[i].idx);
            if (i < 5) line(L + 16.0f, ry + row_h, R - 16.0f, ry + row_h, 0xECECEF);
        }

        y += g2h + 12.0f;

        // Group 3: 路径与运行库
        group_title(L"路径与运行库");
        const float prh = 39.0f;
        const float g3h = prh * 3.0f;
        const D2D1_RECT_F g3 = D2D1::RectF(L, y, R, y + g3h);
        fill_card(g3, 12.0f);

        auto path_row = [&](float top_y, const wchar_t* label, const std::wstring& val, int edit_id,
                            bool& show_f, D2D1_RECT_F& out_r, const wchar_t* btn1, HitId id1,
                            const wchar_t* btn2, HitId id2, bool sep) {
            text(label, D2D1::RectF(L + 16.0f, top_y, L + 116.0f, top_y + prh), res_.f_body, Col::TextPrimary);
            edit_box(D2D1::RectF(L + 120.0f, top_y + 6.0f, R - 164.0f, top_y + prh - 6.0f), edit_id, val, show_f, out_r);
            draw_pill_btn(D2D1::RectF(R - 156.0f, top_y + 6.0f, R - 86.0f, top_y + prh - 6.0f),
                          btn1, id1, Col::BgSurface, Col::BgSurfaceHover, Col::TextPrimary, true, true, 0, 7.0f);
            draw_pill_btn(D2D1::RectF(R - 78.0f, top_y + 6.0f, R - 16.0f, top_y + prh - 6.0f),
                          btn2, id2, Col::BgSurface, Col::BgSurfaceHover, Col::TextSecondary, true, true, 0, 7.0f);
            if (sep) line(L + 16.0f, top_y + prh, R - 16.0f, top_y + prh, 0xECECEF);
        };
        const std::wstring rt_disp = ui_.cfg.runtime_dir.empty()
                                         ? (L"(自动: " + (ui_.has_plan ? ui_.plan.runtime_source : (has_embedded_bundle() ? L"内置一体包" : L"runtime\\ / Round 8")) + L")")
                                         : ui_.cfg.runtime_dir;
        path_row(g3.top, L"运行库目录", rt_disp, IDC_EDT_RT, ui_.show_rt_edit, ui_.rc_rt_edit,
                 L"选择...", HitId::BtnBrowseRt, L"默认", HitId::BtnResetRt, true);
        path_row(g3.top + prh, L"视觉投影", ui_.cfg.mmproj_path, IDC_EDT_MMPROJ, ui_.show_mmproj_edit, ui_.rc_mmproj_edit,
                 L"选择...", HitId::BtnBrowseMmproj, L"清空", HitId::BtnClearMmproj, true);
        path_row(g3.top + prh * 2.0f, L"热点表 CSV", ui_.cfg.rank_csv_path, IDC_EDT_RANK, ui_.show_rank_edit, ui_.rc_rank_edit,
                 L"选择...", HitId::BtnBrowseRank, L"默认", HitId::BtnResetRank, false);

        rt_->PopAxisAlignedClip();
        draw_scrollbar_light(scroll_area, ui_.settings_scroll, ui_.settings_max_scroll, content_h);

        // Pinned footer (outside clip — NEVER hidden by window height!)
        const float fy = scroll_area.bottom;
        color(Col::BgWindow);
        rt_->FillRectangle(D2D1::RectF(L, fy, R, body.bottom + 8.0f), br_);
        line(L, fy + 2.0f, R, fy + 2.0f, Col::BorderStrong, 1.0f, 0.7f);
        const float by = fy + 13.0f;
        draw_pill_btn(D2D1::RectF(L, by, L + 114.0f, by + 34.0f), L"恢复默认配置", HitId::BtnResetDefaults,
                      Col::BgCard, Col::BgSurfaceHover, Col::TextSecondary, true, true, 0, 9.0f);
        draw_pill_btn(D2D1::RectF(R - 206.0f, by, R - 112.0f, by + 34.0f), L"预检计划", HitId::BtnDryRun,
                      Col::BgCard, Col::BgSurfaceHover, Col::TextPrimary, true, true, 0, 9.0f);
        draw_pill_btn(D2D1::RectF(R - 102.0f, by, R, by + 34.0f), L"保存配置", HitId::BtnSaveConfig,
                      Col::Blue, Col::BlueHover, 0xFFFFFF, true, false, 0, 9.0f);
    }

    void draw_diagnostics(const D2D1_RECT_F& body, bool worker_busy) {
        // Sub-segmented bar
        const D2D1_RECT_F seg = D2D1::RectF(body.left, body.top, body.left + 324.0f, body.top + 32.0f);
        draw_segmented_3(seg, L"自检清单", L"完整终端", L"命令行预览",
                         static_cast<float>(ui_.diag_sub),
                         HitId::DiagSub0, HitId::DiagSub1, HitId::DiagSub2);

        if (ui_.diag_sub == 0) {
            draw_pill_btn(D2D1::RectF(body.right - 148.0f, body.top, body.right, body.top + 32.0f),
                          worker_busy ? L"校验中..." : L"重新校验 SHA-256", HitId::DiagRecheck,
                          Col::Blue, Col::BlueHover, 0xFFFFFF, !worker_busy, false, 0, 8.0f);
        } else if (ui_.diag_sub == 2) {
            draw_pill_btn(D2D1::RectF(body.right - 178.0f, body.top, body.right - 94.0f, body.top + 32.0f),
                          L"复制 JSON", HitId::PreviewCopyJson,
                          Col::BgCard, Col::BgSurfaceHover, Col::TextPrimary, true, true, 0, 8.0f);
            draw_pill_btn(D2D1::RectF(body.right - 84.0f, body.top, body.right, body.top + 32.0f),
                          L"复制命令", HitId::PreviewCopyCmd,
                          Col::Blue, Col::BlueHover, 0xFFFFFF, true, false, 0, 8.0f);
        }

        const D2D1_RECT_F area = D2D1::RectF(body.left, body.top + 44.0f, body.right, body.bottom);
        ui_.diag_area = area;

        if (ui_.diag_sub == 1) {
            draw_terminal_card(area, false);
            return;
        }

        if (ui_.diag_sub == 0) {
            const float row_h = 40.0f;
            const float content_h = ui_.has_plan ? (static_cast<float>(ui_.plan.checks.size()) * row_h + 4.0f) : 100.0f;
            ui_.diag_max_scroll = std::max(0, static_cast<int>(std::ceil(content_h - (area.bottom - area.top))));
            ui_.diag_scroll = std::clamp(ui_.diag_scroll, 0, ui_.diag_max_scroll);

            fill_card(area, 12.0f);
            rt_->PushAxisAlignedClip(D2D1::RectF(area.left + 2, area.top + 2, area.right - 2, area.bottom - 2),
                                     D2D1_ANTIALIAS_MODE_ALIASED);
            float y = area.top - static_cast<float>(ui_.diag_scroll);
            if (!ui_.has_plan) {
                text(L"正在运行启动前完整性自检...", area, res_.f_body, Col::TextSecondary, DWRITE_TEXT_ALIGNMENT_CENTER);
            } else {
                for (size_t i = 0; i < ui_.plan.checks.size(); ++i) {
                    const auto& c = ui_.plan.checks[i];
                    uint32_t badge_bg = Col::GreenSoft, badge_fg = Col::GreenDark;
                    const wchar_t* sym = L"✓";
                    if (c.level == CheckLevel::Warn) { badge_bg = Col::AmberSoft; badge_fg = Col::AmberDark; sym = L"!"; }
                    else if (c.level == CheckLevel::Error) { badge_bg = Col::RedSoft; badge_fg = Col::Red; sym = L"×"; }

                    const D2D1_RECT_F badge = D2D1::RectF(area.left + 16.0f, y + 9.0f, area.left + 38.0f, y + 31.0f);
                    fill_rr(badge, 11.0f, badge_bg);
                    text(sym, badge, res_.f_small_sb, badge_fg, DWRITE_TEXT_ALIGNMENT_CENTER, false);
                    text(c.name, D2D1::RectF(area.left + 48.0f, y, area.left + 188.0f, y + row_h),
                         res_.f_body_sb, Col::TextPrimary);
                    text(c.detail, D2D1::RectF(area.left + 196.0f, y, area.right - 16.0f, y + row_h),
                         res_.f_small, Col::TextSecondary);
                    if (i + 1 < ui_.plan.checks.size()) {
                        line(area.left + 48.0f, y + row_h, area.right - 16.0f, y + row_h, 0xECECEF);
                    }
                    y += row_h;
                }
            }
            rt_->PopAxisAlignedClip();
            draw_scrollbar_light(area, ui_.diag_scroll, ui_.diag_max_scroll, content_h);
            return;
        }

        // Subtab 2: Command & Env preview
        std::wstring cmd_txt = ui_.has_plan ? ui_.plan.command_line() : L"(未生成)";
        std::wstring env_txt;
        if (ui_.has_plan) {
            for (const auto& [k, v] : ui_.plan.env) {
                env_txt += k + L"=" + v + L"\n";
            }
        }
        const float cmd_h = 148.0f;
        fill_card(D2D1::RectF(area.left, area.top, area.right, area.top + cmd_h), 12.0f);
        text(L"完整启动命令行（100% 兼容 Round 8 FINAL bench2）",
             D2D1::RectF(area.left + 16.0f, area.top + 10.0f, area.right - 16.0f, area.top + 30.0f),
             res_.f_small_sb, Col::TextSecondary);
        text(cmd_txt,
             D2D1::RectF(area.left + 16.0f, area.top + 34.0f, area.right - 16.0f, area.top + cmd_h - 12.0f),
             res_.f_mono_sm, Col::TextPrimary, DWRITE_TEXT_ALIGNMENT_LEADING, false);

        const D2D1_RECT_F env_card = D2D1::RectF(area.left, area.top + cmd_h + 12.0f, area.right, area.bottom);
        fill_card(env_card, 12.0f);
        text(L"注入环境变量 (" + std::to_wstring(ui_.has_plan ? ui_.plan.env.size() : 0) + L" 项，已自动剥离调试/关闭开关)",
             D2D1::RectF(env_card.left + 16.0f, env_card.top + 10.0f, env_card.right - 16.0f, env_card.top + 30.0f),
             res_.f_small_sb, Col::TextSecondary);
        rt_->PushAxisAlignedClip(D2D1::RectF(env_card.left + 12, env_card.top + 34, env_card.right - 12, env_card.bottom - 10),
                                 D2D1_ANTIALIAS_MODE_ALIASED);
        if (ui_.has_plan) {
            const float col_w = (env_card.right - env_card.left - 44.0f) * 0.5f;
            const size_t half = (ui_.plan.env.size() + 1) / 2;
            float ey = env_card.top + 36.0f;
            for (size_t i = 0; i < ui_.plan.env.size(); ++i) {
                const bool right_col = (i >= half);
                const size_t row = right_col ? (i - half) : i;
                const float x0 = env_card.left + 16.0f + (right_col ? (col_w + 12.0f) : 0.0f);
                const float y0 = ey + static_cast<float>(row) * 19.0f;
                const std::wstring kv = ui_.plan.env[i].first + L"=" + ui_.plan.env[i].second;
                text(kv, D2D1::RectF(x0, y0, x0 + col_w, y0 + 18.0f), res_.f_mono,
                     ui_.plan.env[i].second == L"1" ? Col::Blue : Col::TextSecondary);
            }
            if (!ui_.plan.unset_env_keys.empty()) {
                std::wstring stripped = L"已自动剥离环境变量 (" + std::to_wstring(ui_.plan.unset_env_keys.size()) + L" 项): ";
                for (size_t i = 0; i < ui_.plan.unset_env_keys.size(); ++i) {
                    if (i) stripped += L", ";
                    stripped += ui_.plan.unset_env_keys[i];
                }
                line(env_card.left + 16.0f, env_card.bottom - 38.0f, env_card.right - 16.0f, env_card.bottom - 38.0f, 0xECECEF);
                text(stripped, D2D1::RectF(env_card.left + 16.0f, env_card.bottom - 32.0f, env_card.right - 16.0f, env_card.bottom - 10.0f),
                     res_.f_caption, Col::TextTertiary, DWRITE_TEXT_ALIGNMENT_LEADING, true);
            }
        }
        rt_->PopAxisAlignedClip();
    }

    void draw_model_popover() {
        add_hit(D2D1::RectF(0, 0, W_, H_), HitId::PopoverBackdrop);
        const float item_h = 46.0f;
        const float footer_h = 40.0f;
        const size_t count = ui_.models.size();
        const float list_h = std::min(256.0f, std::max(48.0f, static_cast<float>(count) * item_h));
        const float pop_h = list_h + footer_h + 12.0f;
        const float pop_w = std::max(460.0f, ui_.model_anchor.right - ui_.model_anchor.left);
        const float px = ui_.model_anchor.left;
        const float py = std::min(H_ - pop_h - 12.0f, ui_.model_anchor.bottom + 6.0f);
        const D2D1_RECT_F pop = D2D1::RectF(px, py, std::min(W_ - 16.0f, px + pop_w), py + pop_h);

        fill_rr(D2D1::RectF(pop.left, pop.top + 8, pop.right, pop.bottom + 12), 13.0f, 0x000000, 0.10f);
        fill_rr(D2D1::RectF(pop.left, pop.top + 3, pop.right, pop.bottom + 5), 12.0f, 0x000000, 0.08f);
        fill_rr(pop, 12.0f, 0xFFFFFF);
        stroke_rr(pop, 12.0f, Col::BorderStrong, 1.0f);

        if (count == 0) {
            text(L"未扫描到 GGUF 模型，请点击下方按钮导入",
                 D2D1::RectF(pop.left, pop.top + 6.0f, pop.right, pop.bottom - footer_h - 6.0f),
                 res_.f_small, Col::TextSecondary, DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            const std::wstring cur_l = normalize_path_lower(ui_.cfg.model_path);
            float y = pop.top + 6.0f;
            for (size_t i = 0; i < count && y + item_h <= pop.bottom - footer_h - 4.0f; ++i) {
                const auto& m = ui_.models[i];
                const D2D1_RECT_F ir = D2D1::RectF(pop.left + 6.0f, y, pop.right - 6.0f, y + item_h - 2.0f);
                const bool selected = (normalize_path_lower(m.model_path) == cur_l);
                const bool hot = is_hot(HitId::ModelItemBase, static_cast<int>(i) + 1);
                if (hot) fill_rr(ir, 8.0f, Col::BlueSoft);
                else if (selected) fill_rr(ir, 8.0f, Col::BgSurface);

                text(selected ? L"✓" : L"", D2D1::RectF(ir.left + 6.0f, ir.top, ir.left + 26.0f, ir.bottom),
                     res_.f_body_sb, Col::Blue, DWRITE_TEXT_ALIGNMENT_CENTER, false);
                text(m.short_name, D2D1::RectF(ir.left + 28.0f, ir.top + 4.0f, ir.right - 12.0f, ir.top + 23.0f),
                     res_.f_body_sb, Col::TextPrimary);
                std::wstring meta = utf8_to_wide(format_double(static_cast<double>(m.total_size_bytes) / (1024.0 * 1024.0 * 1024.0), 1)) + L" GiB";
                if (m.shard_count > 1) meta += L" · " + std::to_wstring(m.shard_count) + L"分片";
                if (m.gguf.is_moe()) meta += L" · MoE";
                if (m.gguf.has_mtp()) meta += L" · MTP=1";
                if (!m.mmproj_path.empty()) meta += L" · 带视觉投影";
                if (m.matches_open_qwen4_rank) meta += L" · Round 8 标定";
                text(meta, D2D1::RectF(ir.left + 28.0f, ir.top + 22.0f, ir.right - 12.0f, ir.bottom - 3.0f),
                     res_.f_caption, Col::TextSecondary);
                add_hit(ir, HitId::ModelItemBase, static_cast<int>(i) + 1);
                y += item_h;
            }
        }

        // Explicit bottom action inside popover to import model from any folder
        const float sep_y = pop.bottom - footer_h - 4.0f;
        line(pop.left + 10.0f, sep_y, pop.right - 10.0f, sep_y, 0xECECEF);
        const D2D1_RECT_F imp = D2D1::RectF(pop.left + 6.0f, sep_y + 4.0f, pop.right - 6.0f, pop.bottom - 6.0f);
        fill_rr(imp, 8.0f, is_hot(HitId::BtnBrowseModel) ? Col::BlueSoft : 0xFFFFFF);
        text(L"+ 从其他文件夹导入 .gguf 模型...", imp, res_.f_small_sb, Col::Blue, DWRITE_TEXT_ALIGNMENT_CENTER, false);
        add_hit(imp, HitId::BtnBrowseModel);
    }

    void draw_ctx_popover() {
        add_hit(D2D1::RectF(0, 0, W_, H_), HitId::PopoverBackdrop);
        static constexpr int kOpts[] = {8192, 16384, 32768, 65536, 131072, 262144};
        const float item_h = 30.0f;
        const D2D1_RECT_F pop = D2D1::RectF(
            ui_.ctx_anchor.left, ui_.ctx_anchor.bottom + 4.0f,
            ui_.ctx_anchor.left + 150.0f, ui_.ctx_anchor.bottom + 4.0f + item_h * 6.0f + 10.0f);
        fill_rr(D2D1::RectF(pop.left, pop.top + 6, pop.right, pop.bottom + 9), 11.0f, 0x000000, 0.10f);
        fill_rr(pop, 10.0f, 0xFFFFFF);
        stroke_rr(pop, 10.0f, Col::BorderStrong, 1.0f);
        float y = pop.top + 5.0f;
        for (int i = 0; i < 6; ++i) {
            const D2D1_RECT_F ir = D2D1::RectF(pop.left + 5.0f, y, pop.right - 5.0f, y + item_h);
            const bool sel = (ui_.cfg.ctx_size == kOpts[i]);
            if (is_hot(HitId::CtxItemBase, kOpts[i])) fill_rr(ir, 6.0f, Col::BlueSoft);
            else if (sel) fill_rr(ir, 6.0f, Col::BgSurface);
            text((sel ? L"✓ " : L"   ") + format_ctx_short(kOpts[i]) + L"  (" + std::to_wstring(kOpts[i]) + L")",
                 D2D1::RectF(ir.left + 6.0f, ir.top, ir.right - 6.0f, ir.bottom),
                 sel ? res_.f_small_sb : res_.f_small, sel ? Col::Blue : Col::TextPrimary);
            add_hit(ir, HitId::CtxItemBase, kOpts[i]);
            y += item_h;
        }
    }

    void draw_toast() {
        const float tw = std::min(440.0f, measure_text_w(ui_.toast_text, res_.f_small_sb) + 34.0f);
        const D2D1_RECT_F tr = D2D1::RectF(W_ - tw - 28.0f, H_ - 62.0f, W_ - 28.0f, H_ - 26.0f);
        fill_rr(D2D1::RectF(tr.left, tr.top + 3.0f, tr.right, tr.bottom + 5.0f), 18.0f, 0x000000, 0.14f);
        fill_rr(tr, 18.0f, 0x1D1D1F, 0.92f);
        text(ui_.toast_text, tr, res_.f_small_sb, 0xFFFFFF, DWRITE_TEXT_ALIGNMENT_CENTER, true);
    }
};

struct AppState {
    HINSTANCE hInst = nullptr;
    HWND hwnd = nullptr;
    UINT dpi = 96;
    D2DResources d2d;
    UiModel ui;
    fs::path config_path;
    ServerHost host;

    HICON app_icon = nullptr;
    HICON tray_stopped = nullptr;
    HICON tray_starting = nullptr;
    HICON tray_running = nullptr;
    HICON tray_error = nullptr;
    bool tray_added = false;
    bool exiting = false;

    HFONT edit_font = nullptr;
    HFONT mono_edit_font = nullptr;
    HBRUSH edit_bg = nullptr;
    HBRUSH surface_edit_bg = nullptr;
    HBRUSH dark_edit_bg = nullptr;
    HWND edt_host = nullptr, edt_port = nullptr, edt_alias = nullptr;
    HWND edt_rt = nullptr, edt_mmproj = nullptr, edt_rank = nullptr;
    HWND edt_ov_url = nullptr, edt_ov_model = nullptr, edt_ov_key = nullptr;
    HWND edt_api_url = nullptr, edt_api_model = nullptr, edt_api_key = nullptr;
    HWND edt_api_chat = nullptr, edt_api_tpl = nullptr;
    bool suppress_edit_sync = false;
    bool pending_anim_only = false;
    bool pending_non_anim = false;
    bool missing_dep_prompted = false;

    std::mutex log_mu;
    std::deque<std::wstring> incoming_logs;

    std::mutex status_mu;
    ServerStatus incoming_status{};

    std::atomic<bool> worker_busy{false};
    std::thread worker_thread;

    // Back-buffer DIB for flicker-free software Direct2D rendering (0 GPU VRAM)
    HDC mem_dc = nullptr;
    HBITMAP mem_bmp = nullptr;
    int buf_w = 0, buf_h = 0;
    ID2D1DCRenderTarget* dc_rt = nullptr;

    void ensure_backbuffer(int pw, int ph) {
        if (pw <= 0 || ph <= 0) return;
        if (pw == buf_w && ph == buf_h && mem_dc && mem_bmp && dc_rt) return;
        if (mem_bmp) { DeleteObject(mem_bmp); mem_bmp = nullptr; }
        if (!mem_dc) mem_dc = CreateCompatibleDC(nullptr);
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = pw;
        bmi.bmiHeader.biHeight = -ph;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        mem_bmp = CreateDIBSection(mem_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (mem_bmp) SelectObject(mem_dc, mem_bmp);
        buf_w = pw;
        buf_h = ph;
        if (!dc_rt) {
            D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                static_cast<float>(dpi), static_cast<float>(dpi));
            d2d.d2d->CreateDCRenderTarget(&props, &dc_rt);
        }
        if (dc_rt) dc_rt->SetDpi(static_cast<float>(dpi), static_cast<float>(dpi));
    }

    void recreate_edit_font() {
        if (edit_font) DeleteObject(edit_font);
        if (mono_edit_font) DeleteObject(mono_edit_font);
        const int h = -MulDiv(12, static_cast<int>(dpi), 96);
        const int hm = -MulDiv(11, static_cast<int>(dpi), 96);
        edit_font = CreateFontW(h, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
        mono_edit_font = CreateFontW(hm, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                     OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                     FIXED_PITCH | FF_MODERN, L"Consolas");
        for (HWND e : {edt_host, edt_port, edt_alias, edt_rt, edt_mmproj, edt_rank}) {
            if (e) SendMessageW(e, WM_SETFONT, reinterpret_cast<WPARAM>(edit_font), TRUE);
        }
        for (HWND e : {edt_ov_url, edt_ov_model, edt_ov_key, edt_api_url, edt_api_model, edt_api_key, edt_api_chat, edt_api_tpl}) {
            if (e) SendMessageW(e, WM_SETFONT, reinterpret_cast<WPARAM>(mono_edit_font), TRUE);
        }
    }

    void push_log(const std::wstring& line) {
        std::lock_guard<std::mutex> lk(log_mu);
        if (incoming_logs.size() >= 1500) incoming_logs.pop_front();
        incoming_logs.push_back(L"[" + format_timestamp_hms() + L"] " + line);
        if (hwnd) PostMessageW(hwnd, WM_APP_LOG_READY, 0, 0);
    }

    void req_full_paint() {
        if (!hwnd) return;
        pending_non_anim = true;
        pending_anim_only = false;
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void req_rect_paint(const D2D1_RECT_F& r, bool anim_only) {
        if (!hwnd || r.right <= r.left || r.bottom <= r.top) return;
        if (!anim_only) {
            pending_non_anim = true;
            pending_anim_only = false;
        } else if (!pending_non_anim) {
            pending_anim_only = true;
        }
        invalidate_dip_rect(r);
    }

    void drain_logs() {
        std::deque<std::wstring> batch;
        {
            std::lock_guard<std::mutex> lk(log_mu);
            if (incoming_logs.empty()) return;
            batch.swap(incoming_logs);
        }
        for (auto& l : batch) {
            if (ui.logs.size() >= 1200) ui.logs.pop_front();
            ui.logs.push_back(std::move(l));
        }
        if ((ui.tab == 0 || (ui.tab == 3 && ui.diag_sub == 1)) && ui.term_area.right > ui.term_area.left) {
            req_rect_paint(ui.term_area, false);
        }
    }

    void show_toast(const std::wstring& msg) {
        ui.toast_text = msg;
        ui.toast_until = GetTickCount64() + 2600;
        SetTimer(hwnd, kTimerAnim, 16, nullptr);
        req_full_paint();
    }

    void set_banner(CheckLevel lvl, const std::wstring& msg) {
        ui.banner_level = lvl;
        ui.banner_text = msg;
        ui.banner_visible = !msg.empty();
    }

    void start_anim() {
        ui.trigger_anim_targets();
        SetTimer(hwnd, kTimerAnim, 15, nullptr);
    }

    void invalidate_dip_rect(const D2D1_RECT_F& r) {
        if (!hwnd) return;
        RECT px{};
        px.left = std::max(0, static_cast<int>(std::floor(r.left * dpi / 96.0f)) - 2);
        px.top = std::max(0, static_cast<int>(std::floor(r.top * dpi / 96.0f)) - 2);
        px.right = static_cast<int>(std::ceil(r.right * dpi / 96.0f)) + 2;
        px.bottom = static_cast<int>(std::ceil(r.bottom * dpi / 96.0f)) + 2;
        InvalidateRect(hwnd, &px, FALSE);
    }

    void sync_api_edits() {
        suppress_edit_sync = true;
        const std::wstring base = ui.effective_api_base();
        const std::wstring model = ui.effective_alias();
        const std::wstring key = ui.effective_api_key();
        const std::wstring chat = ui.effective_chat_url();
        const std::wstring tpl = ui.current_api_template();
        auto set_if_diff = [](HWND h, const std::wstring& v) {
            if (!h) return;
            const int n = GetWindowTextLengthW(h);
            if (n == static_cast<int>(v.size())) {
                std::wstring cur(static_cast<size_t>(n), L'\0');
                if (n > 0) GetWindowTextW(h, cur.data(), n + 1);
                if (cur == v) return;
            }
            SetWindowTextW(h, v.c_str());
        };
        set_if_diff(edt_ov_url, base);
        set_if_diff(edt_ov_model, model);
        set_if_diff(edt_ov_key, key);
        set_if_diff(edt_api_url, base);
        set_if_diff(edt_api_model, model);
        set_if_diff(edt_api_key, key);
        set_if_diff(edt_api_chat, chat);
        set_if_diff(edt_api_tpl, tpl);
        suppress_edit_sync = false;
    }

    void sync_edits_from_cfg() {
        suppress_edit_sync = true;
        SetWindowTextW(edt_host, ui.cfg.host.c_str());
        SetWindowTextW(edt_port, std::to_wstring(ui.cfg.port).c_str());
        SetWindowTextW(edt_alias, ui.cfg.alias.c_str());
        SetWindowTextW(edt_rt, ui.cfg.runtime_dir.c_str());
        SetWindowTextW(edt_mmproj, ui.cfg.mmproj_path.c_str());
        SetWindowTextW(edt_rank, ui.cfg.rank_csv_path.c_str());
        suppress_edit_sync = false;
        sync_api_edits();
    }

    std::wstring get_edit_text(HWND h) const {
        if (!h) return {};
        const int n = GetWindowTextLengthW(h);
        if (n <= 0) return {};
        std::wstring s(static_cast<size_t>(n), L'\0');
        GetWindowTextW(h, s.data(), n + 1);
        return s;
    }

    void read_edits_to_cfg() {
        const auto h = trim_wide(get_edit_text(edt_host));
        ui.cfg.host = h.empty() ? L"127.0.0.1" : h;
        const auto ps = trim_wide(get_edit_text(edt_port));
        const int p = _wtoi(ps.c_str());
        if (p >= 1024 && p <= 65535) ui.cfg.port = p;
        ui.cfg.alias = trim_wide(get_edit_text(edt_alias));
        ui.cfg.runtime_dir = trim_wide(get_edit_text(edt_rt));
        const auto mp = trim_wide(get_edit_text(edt_mmproj));
        if (mp != ui.cfg.mmproj_path) {
            ui.cfg.mmproj_path = mp;
            ui.cfg.mmproj_explicit = true;
        }
        const auto rk = trim_wide(get_edit_text(edt_rank));
        if (!rk.empty()) ui.cfg.rank_csv_path = rk;
    }

    void reposition_edits() {
        auto place = [&](HWND e, bool show, const D2D1_RECT_F& r, int pad_x = 7, int pad_y = 4) {
            if (!e) return;
            if (!show || ui.model_popover || ui.ctx_popover) {
                ShowWindow(e, SW_HIDE);
                return;
            }
            const int x = MulDiv(static_cast<int>(std::lround(r.left + pad_x)), static_cast<int>(dpi), 96);
            const int y = MulDiv(static_cast<int>(std::lround(r.top + pad_y)), static_cast<int>(dpi), 96);
            const int w = std::max(8, MulDiv(static_cast<int>(std::lround(r.right - r.left - pad_x * 2)), static_cast<int>(dpi), 96));
            const int h = std::max(8, MulDiv(static_cast<int>(std::lround(r.bottom - r.top - pad_y * 2)), static_cast<int>(dpi), 96));
            SetWindowPos(e, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        };
        place(edt_host, ui.show_host_edit, ui.rc_host_edit);
        place(edt_port, ui.show_port_edit, ui.rc_port_edit);
        place(edt_alias, ui.show_alias_edit, ui.rc_alias_edit);
        place(edt_rt, ui.show_rt_edit, ui.rc_rt_edit);
        place(edt_mmproj, ui.show_mmproj_edit, ui.rc_mmproj_edit);
        place(edt_rank, ui.show_rank_edit, ui.rc_rank_edit);
        place(edt_ov_url, ui.show_ov_url, ui.rc_ov_url, 2, 4);
        place(edt_ov_model, ui.show_ov_model, ui.rc_ov_model, 2, 4);
        place(edt_ov_key, ui.show_ov_key, ui.rc_ov_key, 2, 4);
        place(edt_api_url, ui.show_api_url, ui.rc_api_url, 7, 6);
        place(edt_api_model, ui.show_api_model, ui.rc_api_model, 7, 6);
        place(edt_api_key, ui.show_api_key, ui.rc_api_key, 7, 6);
        place(edt_api_chat, ui.show_api_chat, ui.rc_api_chat, 7, 6);
        place(edt_api_tpl, ui.show_api_tpl, ui.rc_api_tpl, 2, 2);
    }

    void update_tray() {
        HICON ico = tray_stopped;
        std::wstring tip = L"LocalLLM - 已停止";
        switch (ui.status.state) {
        case ServerState::Starting:
            ico = tray_starting;
            tip = L"LocalLLM - 加载中 (" + std::to_wstring(ui.status.loading_elapsed_sec) + L"s)";
            break;
        case ServerState::Running:
            ico = tray_running;
            tip = L"LocalLLM 运行中 :" + std::to_wstring(ui.status.port);
            if (ui.status.metrics.last_decode_tps > 0.0) {
                tip += L" · " + utf8_to_wide(format_double(ui.status.metrics.last_decode_tps, 1)) + L" t/s";
            }
            break;
        case ServerState::Stopping:
            ico = tray_starting;
            tip = L"LocalLLM - 停止中";
            break;
        case ServerState::Error:
            ico = tray_error;
            tip = L"LocalLLM - 异常退出";
            break;
        case ServerState::Stopped:
        default:
            break;
        }
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = kTrayIconId;
        nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
        nid.uCallbackMessage = WM_APP_TRAY;
        nid.hIcon = ico;
        wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);
        if (!tray_added) {
            Shell_NotifyIconW(NIM_ADD, &nid);
            tray_added = true;
        } else {
            Shell_NotifyIconW(NIM_MODIFY, &nid);
        }
    }

    void remove_tray() {
        if (!tray_added) return;
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = kTrayIconId;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        tray_added = false;
    }

    void run_worker(std::function<void()> fn) {
        if (worker_busy.exchange(true)) return;
        if (worker_thread.joinable()) worker_thread.join();
        worker_thread = std::thread([this, fn = std::move(fn)]() {
            fn();
            worker_busy.store(false);
            if (hwnd) PostMessageW(hwnd, WM_APP_WORKER_DONE, 0, 0);
        });
        InvalidateRect(hwnd, nullptr, FALSE);
    }

    void refresh_models(bool notify) {
        ui.models = scan_models_dir(ui.cfg.models_dir);
        if (notify) {
            push_log(L"[INFO] 扫描模型完成，共发现 " + std::to_wstring(ui.models.size()) + L" 个模型。");
            show_toast(L"已扫描到 " + std::to_wstring(ui.models.size()) + L" 个模型");
        }
    }

    void trigger_preflight(bool force_rehash = false, bool log_report = false) {
        read_edits_to_cfg();
        LauncherConfig snap = ui.cfg;
        uint32_t own_pid = ui.status.pid;
        run_worker([this, snap, force_rehash, log_report, own_pid]() {
            auto* heap = new LaunchPlan(build_launch_plan(snap, force_rehash, own_pid));
            if (log_report) {
                for (const auto& c : heap->checks) {
                    const wchar_t* tag = (c.level == CheckLevel::Ok) ? L"[OK] "
                                         : (c.level == CheckLevel::Warn) ? L"[WARN] "
                                                                         : L"[ERR] ";
                    push_log(std::wstring(tag) + c.name + L": " + c.detail);
                }
            }
            if (hwnd) PostMessageW(hwnd, WM_APP_PREFLIGHT, 0, reinterpret_cast<LPARAM>(heap));
        });
    }

    void trigger_start() {
        read_edits_to_cfg();
        std::string serr;
        save_config(config_path, ui.cfg, &serr);
        LauncherConfig snap = ui.cfg;
        run_worker([this, snap]() {
            auto plan = build_launch_plan(snap, true, 0);
            for (const auto& c : plan.checks) {
                const wchar_t* tag = (c.level == CheckLevel::Ok) ? L"[OK] "
                                     : (c.level == CheckLevel::Warn) ? L"[WARN] "
                                                                     : L"[ERR] ";
                push_log(std::wstring(tag) + c.name + L": " + c.detail);
            }
            auto* heap = new LaunchPlan(plan);
            if (hwnd) PostMessageW(hwnd, WM_APP_PREFLIGHT, 0, reinterpret_cast<LPARAM>(heap));
            if (!plan.can_launch) {
                push_log(L"[ERR] 启动已阻断：预检存在 " + std::to_wstring(plan.error_count) + L" 项错误。");
                return;
            }
            std::wstring err;
            if (!host.start(plan, snap, err)) {
                push_log(L"[ERR] " + err);
            }
        });
    }

    void trigger_stop() {
        run_worker([this]() { host.stop(true); });
    }

    void trigger_restart() {
        read_edits_to_cfg();
        LauncherConfig snap = ui.cfg;
        run_worker([this, snap]() {
            host.stop(true);
            auto plan = build_launch_plan(snap, false, 0);
            if (!plan.can_launch) {
                push_log(L"[ERR] 重启已取消：预检存在错误。");
                return;
            }
            std::wstring err;
            if (!host.start(plan, snap, err)) {
                push_log(L"[ERR] " + err);
            }
        });
    }

    void trigger_trim() {
        run_worker([this]() {
            std::wstring msg;
            if (!host.trim_now(msg)) push_log(L"[WARN] " + msg);
        });
    }

    void select_model_idx(int idx) {
        if (idx < 0 || static_cast<size_t>(idx) >= ui.models.size()) return;
        const auto& m = ui.models[static_cast<size_t>(idx)];
        ui.cfg.model_path = m.model_path;
        ui.cfg.mmproj_path = m.mmproj_path;
        ui.cfg.mmproj_explicit = false;
        if (!m.matches_open_qwen4_rank && ui.cfg.preset != PresetMode::Auto) {
            ui.cfg.preset = PresetMode::Auto;
            push_log(L"[INFO] 非 OpenUncensored 35B 模型，已自动切换为“通用自动模式”（关闭专属 rank.csv / --n-cpu-moe 30）。");
        }
        sync_edits_from_cfg();
        start_anim();
        trigger_preflight(false, false);
    }

    std::wstring all_logs_text() const {
        std::wstring out;
        for (const auto& l : ui.logs) {
            out += l;
            out += L"\r\n";
        }
        return out;
    }

    void handle_hit(HitId id, int param) {
        if (id == HitId::PopoverBackdrop) {
            ui.model_popover = ui.ctx_popover = false;
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
        if (id == HitId::ModelItemBase) {
            ui.model_popover = false;
            select_model_idx(param - 1);
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
        if (id == HitId::CtxItemBase) {
            ui.ctx_popover = false;
            ui.cfg.ctx_size = param;
            trigger_preflight(false, false);
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }

        ui.model_popover = ui.ctx_popover = false;
        switch (id) {
        case HitId::NavOverview: read_edits_to_cfg(); sync_api_edits(); ui.tab = 0; break;
        case HitId::NavApi: read_edits_to_cfg(); sync_api_edits(); ui.tab = 1; break;
        case HitId::NavSettings: sync_edits_from_cfg(); ui.tab = 2; break;
        case HitId::NavDiagnostics: read_edits_to_cfg(); ui.tab = 3; break;
        case HitId::ApiGoTab: read_edits_to_cfg(); sync_api_edits(); ui.tab = 1; break;
        case HitId::ApiCopyUrl: {
            const std::wstring u = ui.effective_api_base();
            copy_text_to_clipboard(hwnd, u);
            show_toast(L"已复制 Base URL: " + u);
            return;
        }
        case HitId::ApiCopyModel: {
            const std::wstring m = ui.effective_alias();
            copy_text_to_clipboard(hwnd, m);
            show_toast(L"已复制 Model ID: " + m);
            return;
        }
        case HitId::ApiCopyKey: {
            const std::wstring k = ui.effective_api_key();
            copy_text_to_clipboard(hwnd, k);
            show_toast(L"已复制 API Key: " + k);
            return;
        }
        case HitId::ApiCopyChatUrl: {
            const std::wstring u = ui.effective_chat_url();
            copy_text_to_clipboard(hwnd, u);
            show_toast(L"已复制 Chat 端点");
            return;
        }
        case HitId::ApiCopyAll: {
            LaunchPlan tmp;
            const LaunchPlan& ref = ui.has_plan ? ui.plan : tmp;
            if (!ui.has_plan) { tmp.host = ui.cfg.host; tmp.effective_port = ui.cfg.port; }
            copy_text_to_clipboard(hwnd, ref.format_api_credentials_text(ui.effective_alias()));
            show_toast(L"已复制全部 API 信息（地址 / 模型名 / Key）");
            return;
        }
        case HitId::ApiCopyAgentCoding: {
            LaunchPlan tmp;
            const LaunchPlan& ref = ui.has_plan ? ui.plan : tmp;
            if (!ui.has_plan) { tmp.host = ui.cfg.host; tmp.effective_port = ui.cfg.port; }
            copy_text_to_clipboard(hwnd, ref.format_agent_params_json(ui.effective_alias(), ui.cfg.ctx_size, ui.cfg.reasoning_on, true));
            show_toast(L"已复制编码 / Agent 推荐参数 JSON");
            return;
        }
        case HitId::ApiCopyAgentChat: {
            LaunchPlan tmp;
            const LaunchPlan& ref = ui.has_plan ? ui.plan : tmp;
            if (!ui.has_plan) { tmp.host = ui.cfg.host; tmp.effective_port = ui.cfg.port; }
            copy_text_to_clipboard(hwnd, ref.format_agent_params_json(ui.effective_alias(), ui.cfg.ctx_size, ui.cfg.reasoning_on, false));
            show_toast(L"已复制通用对话推荐参数 JSON");
            return;
        }
        case HitId::ApiTplSeg0:
            ui.api_tpl_idx = 0; sync_api_edits(); start_anim(); req_rect_paint(ui.rc_api_tpl_seg, true); return;
        case HitId::ApiTplSeg1:
            ui.api_tpl_idx = 1; sync_api_edits(); start_anim(); req_rect_paint(ui.rc_api_tpl_seg, true); return;
        case HitId::ApiTplSeg2:
            ui.api_tpl_idx = 2; sync_api_edits(); start_anim(); req_rect_paint(ui.rc_api_tpl_seg, true); return;
        case HitId::ApiCopyTemplate:
            copy_text_to_clipboard(hwnd, ui.current_api_template());
            show_toast(L"已复制当前接入模板");
            return;
        case HitId::BannerDismiss: ui.banner_visible = false; break;
        case HitId::BannerActionLogs: ui.tab = 3; ui.diag_sub = (ui.status.state == ServerState::Error) ? 1 : 0; break;
        case HitId::BannerActionRecheck: missing_dep_prompted = false; trigger_preflight(true, true); break;

        case HitId::BtnStart: trigger_start(); break;
        case HitId::BtnStop: trigger_stop(); break;
        case HitId::BtnRestart: trigger_restart(); break;
        case HitId::BtnTrim: trigger_trim(); break;
        case HitId::BtnDryRun: ui.tab = 3; ui.diag_sub = 0; trigger_preflight(false, true); break;
        case HitId::BtnWebUI: {
            const std::wstring url = ui.status.webui_url.empty()
                                         ? (L"http://" + ui.cfg.host + L":" + std::to_wstring(ui.cfg.port) + L"/")
                                         : ui.status.webui_url;
            ShellExecuteW(hwnd, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        }
        case HitId::BtnCopyApi: {
            LaunchPlan tmp;
            const LaunchPlan& ref = ui.has_plan ? ui.plan : tmp;
            if (!ui.has_plan) { tmp.host = ui.cfg.host; tmp.effective_port = ui.cfg.port; }
            copy_text_to_clipboard(hwnd, ref.format_api_credentials_text(ui.effective_alias()));
            show_toast(L"已复制全部 API 信息（地址 / 模型名 / Key）");
            return;
        }
        case HitId::BtnRefreshModels: refresh_models(true); break;
        case HitId::BtnBrowseModel: {
            const auto p = browse_file_dialog(hwnd, L"选择 GGUF 主模型文件", L"GGUF 模型 (*.gguf)\0*.gguf\0所有文件 (*.*)\0*.*\0");
            if (!p.empty()) {
                ui.cfg.model_path = p;
                if (!model_matches_open_qwen4_rank(p) && ui.cfg.preset != PresetMode::Auto) {
                    ui.cfg.preset = PresetMode::Auto;
                    ui.cfg.mmproj_path.clear();
                }
                sync_edits_from_cfg();
                trigger_preflight(false, false);
            }
            break;
        }
        case HitId::ModelDropdown: ui.model_popover = true; break;
        case HitId::CtxDropdown: ui.ctx_popover = true; break;
        case HitId::PresetSeg0:
            ui.cfg.preset = PresetMode::TextFast;
            ui.deferred_preflight = true;
            start_anim();
            req_rect_paint(ui.rc_preset_seg, true);
            req_rect_paint(ui.rc_preset_desc, true);
            return;
        case HitId::PresetSeg1:
            ui.cfg.preset = PresetMode::Vision;
            ui.deferred_preflight = true;
            start_anim();
            req_rect_paint(ui.rc_preset_seg, true);
            req_rect_paint(ui.rc_preset_desc, true);
            return;
        case HitId::PresetSeg2:
            ui.cfg.preset = PresetMode::Auto;
            ui.deferred_preflight = true;
            start_anim();
            req_rect_paint(ui.rc_preset_seg, true);
            req_rect_paint(ui.rc_preset_desc, true);
            return;

        case HitId::TermCopy:
            copy_text_to_clipboard(hwnd, all_logs_text());
            show_toast(L"已复制全部日志到剪贴板");
            break;
        case HitId::TermClear:
            ui.logs.clear();
            ui.term_scroll = 0;
            show_toast(L"日志已清空");
            break;
        case HitId::TermOpenLogs: {
            const fs::path ld = host.logs_dir();
            std::error_code ec;
            fs::create_directories(ld, ec);
            ShellExecuteW(hwnd, L"open", ld.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        }
        case HitId::TermExpand:
            ui.tab = 3;
            ui.diag_sub = 1;
            break;
        case HitId::TermExport: {
            const auto out = save_file_dialog(hwnd, L"导出日志", L"日志文件 (*.log;*.txt)\0*.log;*.txt\0所有文件 (*.*)\0*.*\0",
                                              (L"localllm_" + format_timestamp_file() + L".log").c_str());
            if (!out.empty()) {
                std::string err;
                if (write_utf8_file(out, wide_to_utf8(all_logs_text()), &err)) show_toast(L"日志已导出");
                else show_toast(L"导出失败: " + utf8_to_wide(err));
            }
            break;
        }

        case HitId::CpuRes0: ui.cfg.reserve_desktop_threads = 0; ui.deferred_preflight = true; start_anim(); req_rect_paint(ui.rc_cpu_seg, true); return;
        case HitId::CpuRes1: ui.cfg.reserve_desktop_threads = 1; ui.deferred_preflight = true; start_anim(); req_rect_paint(ui.rc_cpu_seg, true); return;
        case HitId::CpuRes2: ui.cfg.reserve_desktop_threads = 2; ui.deferred_preflight = true; start_anim(); req_rect_paint(ui.rc_cpu_seg, true); return;
        case HitId::CpuRes4: ui.cfg.reserve_desktop_threads = 4; ui.deferred_preflight = true; start_anim(); req_rect_paint(ui.rc_cpu_seg, true); return;
        case HitId::MtpSegAuto: ui.cfg.mtp_mode = TriMode::Auto; ui.deferred_preflight = true; start_anim(); req_rect_paint(ui.rc_mtp_seg, true); return;
        case HitId::MtpSegOn: ui.cfg.mtp_mode = TriMode::On; ui.deferred_preflight = true; start_anim(); req_rect_paint(ui.rc_mtp_seg, true); return;
        case HitId::MtpSegOff: ui.cfg.mtp_mode = TriMode::Off; ui.deferred_preflight = true; start_anim(); req_rect_paint(ui.rc_mtp_seg, true); return;
        case HitId::TglAutoPort: ui.cfg.auto_port_increment = !ui.cfg.auto_port_increment; start_anim(); req_rect_paint(ui.rc_tgl[0], true); return;
        case HitId::TglNoBsamp: ui.cfg.no_spec_draft_backend_sampling = !ui.cfg.no_spec_draft_backend_sampling; start_anim(); req_rect_paint(ui.rc_tgl[1], true); return;
        case HitId::TglWebUI: ui.cfg.enable_webui = !ui.cfg.enable_webui; start_anim(); req_rect_paint(ui.rc_tgl[2], true); return;
        case HitId::TglTrim: ui.cfg.enable_trim_own = !ui.cfg.enable_trim_own; start_anim(); req_rect_paint(ui.rc_tgl[3], true); return;
        case HitId::TglRank: ui.cfg.use_rank_profile = !ui.cfg.use_rank_profile; start_anim(); req_rect_paint(ui.rc_tgl[4], true); return;
        case HitId::TglBelowNormal: ui.cfg.below_normal_priority = !ui.cfg.below_normal_priority; start_anim(); req_rect_paint(ui.rc_tgl[5], true); return;
        case HitId::TglMinTray: ui.cfg.minimize_to_tray = !ui.cfg.minimize_to_tray; start_anim(); req_rect_paint(ui.rc_tgl[6], true); return;

        case HitId::BtnBrowseRt: {
            const auto p = browse_folder_dialog(hwnd, L"选择运行库目录（含 llama-server.exe 与 ggml-vulkan.dll）");
            if (!p.empty()) { ui.cfg.runtime_dir = p; sync_edits_from_cfg(); trigger_preflight(true, false); }
            break;
        }
        case HitId::BtnResetRt: ui.cfg.runtime_dir.clear(); sync_edits_from_cfg(); trigger_preflight(false, false); break;
        case HitId::BtnBrowseMmproj: {
            const auto p = browse_file_dialog(hwnd, L"选择视觉投影 mmproj 文件", L"GGUF (*.gguf)\0*.gguf\0所有文件 (*.*)\0*.*\0");
            if (!p.empty()) { ui.cfg.mmproj_path = p; ui.cfg.mmproj_explicit = true; sync_edits_from_cfg(); }
            break;
        }
        case HitId::BtnClearMmproj: ui.cfg.mmproj_path.clear(); ui.cfg.mmproj_explicit = true; sync_edits_from_cfg(); break;
        case HitId::BtnBrowseRank: {
            const auto p = browse_file_dialog(hwnd, L"选择 rank.csv 热点专家表", L"CSV (*.csv)\0*.csv\0所有文件 (*.*)\0*.*\0");
            if (!p.empty()) { ui.cfg.rank_csv_path = p; sync_edits_from_cfg(); trigger_preflight(false, false); }
            break;
        }
        case HitId::BtnResetRank:
            ui.cfg.rank_csv_path = kDefaultRankCsvPath;
            sync_edits_from_cfg();
            trigger_preflight(false, false);
            show_toast(L"已恢复默认 rank.csv 路径");
            break;
        case HitId::BtnResetDefaults:
            ui.cfg = LauncherConfig{};
            ui.sync_anims_immediate();
            sync_edits_from_cfg();
            trigger_preflight(false, false);
            show_toast(L"已恢复 Round 8 FINAL 默认配置");
            break;
        case HitId::BtnSaveConfig: {
            read_edits_to_cfg();
            std::string err;
            if (save_config(config_path, ui.cfg, &err)) {
                push_log(L"[INFO] 配置已保存: " + config_path.wstring());
                show_toast(L"配置已保存");
                trigger_preflight(false, false);
            } else {
                push_log(L"[ERR] 保存配置失败: " + utf8_to_wide(err));
                show_toast(L"保存失败");
            }
            break;
        }

        case HitId::DiagSub0: ui.diag_sub = 0; break;
        case HitId::DiagSub1: ui.diag_sub = 1; break;
        case HitId::DiagSub2: ui.diag_sub = 2; break;
        case HitId::DiagRecheck: missing_dep_prompted = false; trigger_preflight(true, true); break;
        case HitId::PreviewCopyCmd:
            if (ui.has_plan) {
                copy_text_to_clipboard(hwnd, ui.plan.command_line());
                show_toast(L"已复制启动命令行");
            }
            break;
        case HitId::PreviewCopyJson:
            if (ui.has_plan) {
                copy_text_to_clipboard(hwnd, utf8_to_wide(ui.plan.to_json().dump(2)));
                show_toast(L"已复制 JSON 启动计划");
            }
            break;
        default:
            break;
        }
        req_full_paint();
    }

    void show_tray_menu() {
        const bool active = (ui.status.state == ServerState::Starting || ui.status.state == ServerState::Running);
        const bool running = (ui.status.state == ServerState::Running);
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, IDM_TRAY_SHOW, L"打开 LocalLLM");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | (active ? MF_GRAYED : 0), IDM_TRAY_START, L"启动服务");
        AppendMenuW(menu, MF_STRING | (active ? 0 : MF_GRAYED), IDM_TRAY_STOP, L"停止服务");
        AppendMenuW(menu, MF_STRING | (active ? 0 : MF_GRAYED), IDM_TRAY_RESTART, L"重启服务");
        AppendMenuW(menu, MF_STRING | (running ? 0 : MF_GRAYED), IDM_TRAY_TRIM, L"修剪工作集内存");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | (running ? 0 : MF_GRAYED), IDM_TRAY_WEBUI, L"打开 WebUI");
        AppendMenuW(menu, MF_STRING, IDM_TRAY_COPY_API, L"复制 API 地址");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, IDM_TRAY_EXIT, L"退出并停止服务");

        POINT pt{};
        GetCursorPos(&pt);
        SetForegroundWindow(hwnd);
        TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, nullptr);
        PostMessageW(hwnd, WM_NULL, 0, 0);
        DestroyMenu(menu);
    }

    void render() {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        const int pw = rc.right - rc.left;
        const int ph = rc.bottom - rc.top;
        if (pw <= 0 || ph <= 0) return;

        ensure_backbuffer(pw, ph);
        if (!dc_rt || !mem_dc) return;

        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        const RECT dirty = ps.rcPaint;
        const bool partial = (dirty.right > dirty.left && dirty.bottom > dirty.top &&
                              (dirty.left > 0 || dirty.top > 0 || dirty.right < pw || dirty.bottom < ph));

        RECT bind_rc{0, 0, pw, ph};
        const bool use_anim_only = partial && pending_anim_only && !pending_non_anim;
        if (SUCCEEDED(dc_rt->BindDC(mem_dc, &bind_rc))) {
            dc_rt->BeginDraw();
            const float W = static_cast<float>(pw) * 96.0f / static_cast<float>(dpi);
            const float H = static_cast<float>(ph) * 96.0f / static_cast<float>(dpi);
            D2D1_RECT_F clip{};
            if (partial) {
                clip = D2D1::RectF(
                    static_cast<float>(dirty.left) * 96.0f / static_cast<float>(dpi),
                    static_cast<float>(dirty.top) * 96.0f / static_cast<float>(dpi),
                    static_cast<float>(dirty.right) * 96.0f / static_cast<float>(dpi),
                    static_cast<float>(dirty.bottom) * 96.0f / static_cast<float>(dpi));
                dc_rt->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_ALIASED);
            }
            Painter painter(dc_rt, d2d, ui, W, H);
            painter.paint(worker_busy.load(), false, partial ? &clip : nullptr, use_anim_only);
            if (partial) dc_rt->PopAxisAlignedClip();
            const HRESULT hr = dc_rt->EndDraw();
            if (hr == D2DERR_RECREATE_TARGET) safe_release(dc_rt);
        }

        if (!partial) {
            BitBlt(hdc, 0, 0, pw, ph, mem_dc, 0, 0, SRCCOPY);
        } else {
            BitBlt(hdc, dirty.left, dirty.top, dirty.right - dirty.left, dirty.bottom - dirty.top,
                   mem_dc, dirty.left, dirty.top, SRCCOPY);
        }
        EndPaint(hwnd, &ps);
        pending_anim_only = false;
        pending_non_anim = false;
        if (!partial) reposition_edits();
    }
};

AppState* g_app = nullptr;

LRESULT CALLBACK AppleWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    AppState* app = g_app;
    switch (msg) {
    case WM_CREATE:
        if (app) {
            app->hwnd = hwnd;
            app->dpi = query_window_dpi_safe(hwnd);
            apply_modern_window_chrome(hwnd);

            app->app_icon = LoadIconW(app->hInst, MAKEINTRESOURCEW(kAppIconResourceId));
            app->tray_stopped = create_tray_status_icon(Col::TextTertiary, 32);
            app->tray_starting = create_tray_status_icon(Col::Amber, 32);
            app->tray_running = create_tray_status_icon(Col::Green, 32);
            app->tray_error = create_tray_status_icon(Col::Red, 32);
            if (app->app_icon) {
                SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(app->app_icon));
                SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(app->app_icon));
            }

            app->edit_bg = CreateSolidBrush(RGB(255, 255, 255));
            app->surface_edit_bg = CreateSolidBrush(RGB(0xF2, 0xF2, 0xF7));
            app->dark_edit_bg = CreateSolidBrush(RGB(0x1C, 0x1C, 0x1E));
            auto mk_edit = [&](int id, DWORD extra = 0) {
                HWND e = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL | extra,
                                         0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                         app->hInst, nullptr);
                return e;
            };
            app->edt_host = mk_edit(IDC_EDT_HOST);
            app->edt_port = mk_edit(IDC_EDT_PORT, ES_NUMBER);
            app->edt_alias = mk_edit(IDC_EDT_ALIAS);
            app->edt_rt = mk_edit(IDC_EDT_RT);
            app->edt_mmproj = mk_edit(IDC_EDT_MMPROJ);
            app->edt_rank = mk_edit(IDC_EDT_RANK);
            app->edt_ov_url = mk_edit(IDC_EDT_OV_URL, ES_READONLY);
            app->edt_ov_model = mk_edit(IDC_EDT_OV_MODEL, ES_READONLY);
            app->edt_ov_key = mk_edit(IDC_EDT_OV_KEY, ES_READONLY);
            app->edt_api_url = mk_edit(IDC_EDT_API_URL, ES_READONLY);
            app->edt_api_model = mk_edit(IDC_EDT_API_MODEL, ES_READONLY);
            app->edt_api_key = mk_edit(IDC_EDT_API_KEY, ES_READONLY);
            app->edt_api_chat = mk_edit(IDC_EDT_API_CHAT, ES_READONLY);
            app->edt_api_tpl = CreateWindowExW(
                0, L"EDIT", L"", WS_CHILD | ES_MULTILINE | ES_READONLY | ES_AUTOHSCROLL | ES_AUTOVSCROLL | WS_VSCROLL,
                0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_EDT_API_TPL)),
                app->hInst, nullptr);
            SendMessageW(app->edt_rt, 0x1501 /* EM_SETCUEBANNER */, FALSE,
                         reinterpret_cast<LPARAM>(has_embedded_bundle()
                                                      ? L"(留空自动: 内置 Round 8 FINAL 一体包)"
                                                      : L"(留空自动: 同级 runtime\\ 或 Round 8 FINAL 目录)"));
            SendMessageW(app->edt_mmproj, 0x1501 /* EM_SETCUEBANNER */, FALSE,
                         reinterpret_cast<LPARAM>(L"(可选: 视觉投影 mmproj GGUF 路径)"));
            app->recreate_edit_font();
            app->sync_edits_from_cfg();
            app->ui.sync_anims_immediate();
            app->refresh_models(false);
            app->update_tray();
            app->push_log(has_embedded_bundle()
                              ? (L"[INFO] LocalLLM 一体包已就绪（内置 Round 8 FINAL · 0 GPU 显存渲染 · DPI=" +
                                 std::to_wstring(app->dpi) + L"）。")
                              : (L"[INFO] LocalLLM 启动器已就绪（Direct2D 软件渲染 · 0 GPU 显存占用 · DPI=" +
                                 std::to_wstring(app->dpi) + L"）。"));
            app->trigger_preflight(false, true);
            SetTimer(hwnd, kTimerSysRefresh, 5000, nullptr);
        }
        return 0;

    case WM_ERASEBKGND:
        return 1; // Double-buffered Direct2D prevents all flicker

    case WM_PAINT:
        if (app) app->render();
        return 0;

    case WM_SIZE:
        if (app && wParam != SIZE_MINIMIZED) app->req_full_paint();
        return 0;

    case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
        const UINT d = app ? app->dpi : 96u;
        mmi->ptMinTrackSize.x = MulDiv(920, static_cast<int>(d), 96);
        mmi->ptMinTrackSize.y = MulDiv(620, static_cast<int>(d), 96);
        return 0;
    }

    case WM_DPICHANGED:
        if (app) {
            app->dpi = HIWORD(wParam);
            if (app->dc_rt) app->dc_rt->SetDpi(static_cast<float>(app->dpi), static_cast<float>(app->dpi));
            app->recreate_edit_font();
            const auto* prc = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(hwnd, nullptr, prc->left, prc->top,
                         prc->right - prc->left, prc->bottom - prc->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_CTLCOLOREDIT:
        if (app) {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            SetTextColor(hdc, RGB(0x1D, 0x1D, 0x1F));
            SetBkColor(hdc, RGB(255, 255, 255));
            return reinterpret_cast<LRESULT>(app->edit_bg);
        }
        break;

    case WM_CTLCOLORSTATIC:
        if (app) {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            HWND ctl = reinterpret_cast<HWND>(lParam);
            if (ctl == app->edt_api_tpl) {
                SetTextColor(hdc, RGB(0xE5, 0xE5, 0xEA));
                SetBkColor(hdc, RGB(0x1C, 0x1C, 0x1E));
                return reinterpret_cast<LRESULT>(app->dark_edit_bg);
            }
            if (ctl == app->edt_ov_url || ctl == app->edt_ov_model || ctl == app->edt_ov_key ||
                ctl == app->edt_api_url || ctl == app->edt_api_model || ctl == app->edt_api_key ||
                ctl == app->edt_api_chat) {
                SetTextColor(hdc, RGB(0x1D, 0x1D, 0x1F));
                SetBkColor(hdc, RGB(0xF2, 0xF2, 0xF7));
                return reinterpret_cast<LRESULT>(app->surface_edit_bg);
            }
        }
        break;

    case WM_COMMAND:
        if (app) {
            const WORD id = LOWORD(wParam);
            const WORD code = HIWORD(wParam);
            if (code == EN_SETFOCUS) {
                app->ui.focused_edit = id;
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (code == EN_KILLFOCUS) {
                if (app->ui.focused_edit == id) app->ui.focused_edit = 0;
                app->read_edits_to_cfg();
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (code == EN_CHANGE && !app->suppress_edit_sync) {
                app->read_edits_to_cfg();
            } else {
                switch (id) {
                case IDM_TRAY_SHOW: ShowWindow(hwnd, SW_RESTORE); SetForegroundWindow(hwnd); break;
                case IDM_TRAY_START: app->trigger_start(); break;
                case IDM_TRAY_STOP: app->trigger_stop(); break;
                case IDM_TRAY_RESTART: app->trigger_restart(); break;
                case IDM_TRAY_TRIM: app->trigger_trim(); break;
                case IDM_TRAY_WEBUI: app->handle_hit(HitId::BtnWebUI, 0); break;
                case IDM_TRAY_COPY_API: app->handle_hit(HitId::BtnCopyApi, 0); break;
                case IDM_TRAY_EXIT: app->exiting = true; DestroyWindow(hwnd); break;
                default: break;
                }
            }
        }
        return 0;

    case WM_MOUSEMOVE:
        if (app) {
            const float x = static_cast<float>(static_cast<short>(LOWORD(lParam))) * 96.0f / static_cast<float>(app->dpi);
            const float y = static_cast<float>(static_cast<short>(HIWORD(lParam))) * 96.0f / static_cast<float>(app->dpi);
            HitId hit = HitId::None;
            int param = 0;
            D2D1_RECT_F new_rc{};
            for (auto it = app->ui.hits.rbegin(); it != app->ui.hits.rend(); ++it) {
                if (pt_in_rect(x, y, it->rc)) {
                    hit = it->id;
                    param = it->param;
                    new_rc = it->rc;
                    break;
                }
            }
            if (hit != app->ui.hover_id || param != app->ui.hover_param) {
                const HitId old_id = app->ui.hover_id;
                const int old_param = app->ui.hover_param;
                D2D1_RECT_F old_rc{};
                const bool had_old = app->ui.find_hit_rect(old_id, old_param, old_rc);
                app->ui.hover_id = hit;
                app->ui.hover_param = param;
                SetCursor(LoadCursorW(nullptr, (hit != HitId::None && hit != HitId::PopoverBackdrop) ? IDC_HAND : IDC_ARROW));
                // True dirty-rect hover: NEVER redraw full window when moving mouse!
                auto is_non_hover_ctl = [](HitId h) {
                    return h == HitId::None || h == HitId::PopoverBackdrop ||
                           h == HitId::PresetSeg0 || h == HitId::PresetSeg1 || h == HitId::PresetSeg2 ||
                           h == HitId::ApiTplSeg0 || h == HitId::ApiTplSeg1 || h == HitId::ApiTplSeg2 ||
                           h == HitId::CpuRes0 || h == HitId::CpuRes1 || h == HitId::CpuRes2 || h == HitId::CpuRes4 ||
                           h == HitId::MtpSegAuto || h == HitId::MtpSegOn || h == HitId::MtpSegOff ||
                           h == HitId::TglAutoPort || h == HitId::TglNoBsamp || h == HitId::TglWebUI ||
                           h == HitId::TglTrim || h == HitId::TglRank || h == HitId::TglBelowNormal || h == HitId::TglMinTray;
                };
                if (had_old && !is_non_hover_ctl(old_id)) app->req_rect_paint(old_rc, false);
                if (!is_non_hover_ctl(hit)) app->req_rect_paint(new_rc, false);
            }
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
        }
        return 0;

    case WM_MOUSELEAVE:
        if (app && app->ui.hover_id != HitId::None) {
            D2D1_RECT_F old_rc{};
            const bool had_old = app->ui.find_hit_rect(app->ui.hover_id, app->ui.hover_param, old_rc);
            app->ui.hover_id = HitId::None;
            app->ui.hover_param = -1;
            if (had_old) app->req_rect_paint(old_rc, false);
        }
        return 0;

    case WM_LBUTTONDOWN:
        if (app) {
            SetFocus(hwnd);
            const float x = static_cast<float>(static_cast<short>(LOWORD(lParam))) * 96.0f / static_cast<float>(app->dpi);
            const float y = static_cast<float>(static_cast<short>(HIWORD(lParam))) * 96.0f / static_cast<float>(app->dpi);
            for (auto it = app->ui.hits.rbegin(); it != app->ui.hits.rend(); ++it) {
                if (pt_in_rect(x, y, it->rc)) {
                    app->ui.down_id = it->id;
                    app->ui.down_param = it->param;
                    SetCapture(hwnd);
                    if (it->id != HitId::PopoverBackdrop) app->req_rect_paint(it->rc, false);
                    break;
                }
            }
        }
        return 0;

    case WM_LBUTTONUP:
        if (app) {
            if (GetCapture() == hwnd) ReleaseCapture();
            const HitId down = app->ui.down_id;
            const int dparam = app->ui.down_param;
            D2D1_RECT_F down_rc{};
            const bool has_down_rc = app->ui.find_hit_rect(down, dparam, down_rc);
            app->ui.down_id = HitId::None;
            app->ui.down_param = -1;
            if (down != HitId::None) {
                const float x = static_cast<float>(static_cast<short>(LOWORD(lParam))) * 96.0f / static_cast<float>(app->dpi);
                const float y = static_cast<float>(static_cast<short>(HIWORD(lParam))) * 96.0f / static_cast<float>(app->dpi);
                for (auto it = app->ui.hits.rbegin(); it != app->ui.hits.rend(); ++it) {
                    if (pt_in_rect(x, y, it->rc)) {
                        if (it->id == down && it->param == dparam) {
                            app->handle_hit(down, dparam);
                            return 0;
                        }
                        break;
                    }
                }
                if (has_down_rc) app->req_rect_paint(down_rc, false);
            }
        }
        return 0;

    case WM_MOUSEWHEEL:
        if (app) {
            POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            ScreenToClient(hwnd, &pt);
            const float x = static_cast<float>(pt.x) * 96.0f / static_cast<float>(app->dpi);
            const float y = static_cast<float>(pt.y) * 96.0f / static_cast<float>(app->dpi);
            const int delta = GET_WHEEL_DELTA_WPARAM(wParam) > 0 ? 1 : -1;
            if ((app->ui.tab == 0 || (app->ui.tab == 3 && app->ui.diag_sub == 1)) &&
                pt_in_rect(x, y, app->ui.term_area)) {
                app->ui.term_scroll = std::clamp(app->ui.term_scroll + delta * 3, 0, app->ui.term_max_scroll);
                app->req_rect_paint(app->ui.term_area, false);
            } else if (app->ui.tab == 2 && pt_in_rect(x, y, app->ui.settings_area)) {
                app->ui.settings_scroll = std::clamp(app->ui.settings_scroll - delta * 40, 0, app->ui.settings_max_scroll);
                app->req_full_paint();
            } else if (app->ui.tab == 3 && app->ui.diag_sub == 0 && pt_in_rect(x, y, app->ui.diag_area)) {
                app->ui.diag_scroll = std::clamp(app->ui.diag_scroll - delta * 46, 0, app->ui.diag_max_scroll);
                app->req_rect_paint(app->ui.diag_area, false);
            }
        }
        return 0;

    case WM_TIMER:
        if (app && wParam == kTimerAnim) {
            std::vector<D2D1_RECT_F> dirty_rects;
            const bool anim = app->ui.step_anims(dirty_rects);
            const bool toast_alive = (!app->ui.toast_text.empty() && GetTickCount64() < app->ui.toast_until);
            const bool had_toast = !app->ui.toast_text.empty();
            if (!toast_alive && had_toast) {
                app->ui.toast_text.clear();
                app->req_full_paint();
            }
            for (const auto& dr : dirty_rects) app->req_rect_paint(dr, true);
            if (!anim) {
                if (app->ui.deferred_preflight) {
                    app->ui.deferred_preflight = false;
                    app->trigger_preflight(false, false);
                }
                if (!toast_alive) {
                    KillTimer(hwnd, kTimerAnim);
                } else {
                    const ULONGLONG now = GetTickCount64();
                    const UINT rem = (app->ui.toast_until > now)
                                         ? static_cast<UINT>(std::min<ULONGLONG>(app->ui.toast_until - now + 16, 5000))
                                         : 50u;
                    SetTimer(hwnd, kTimerAnim, rem, nullptr);
                }
            }
        } else if (app && wParam == kTimerSysRefresh) {
            if (!app->host.is_busy() && !app->worker_busy.load() && app->ui.has_plan) {
                app->ui.plan.mem = query_system_memory();
                app->ui.plan.gpu = query_best_gpu_memory();
                app->req_full_paint();
            }
        }
        return 0;

    case WM_APP_LOG_READY:
        if (app) app->drain_logs();
        return 0;

    case WM_APP_STATUS:
        if (app) {
            {
                std::lock_guard<std::mutex> lk(app->status_mu);
                app->ui.status = app->incoming_status;
            }
            if (app->ui.status.state == ServerState::Error && !app->ui.status.last_error.empty()) {
                app->set_banner(CheckLevel::Error, app->ui.status.last_error);
            } else if (app->ui.status.state == ServerState::Running && app->ui.banner_level == CheckLevel::Error) {
                app->ui.banner_visible = false;
            }
            app->update_tray();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_APP_PREFLIGHT:
        if (app) {
            auto* plan = reinterpret_cast<LaunchPlan*>(lParam);
            if (plan) {
                app->ui.plan = std::move(*plan);
                app->ui.has_plan = true;
                delete plan;
                app->sync_api_edits();
                if (!app->ui.plan.external_deps.ok) {
                    if (!app->missing_dep_prompted) {
                        app->missing_dep_prompted = true;
                        const std::wstring tip =
                            L"启动前自检发现当前电脑缺少以下外部运行依赖，llama-server 将无法启动：\r\n\r\n" +
                            app->ui.plan.external_deps.summary +
                            L"\r\n\r\n安装完成后，请点击界面上的「重检」按钮重新检查。";
                        MessageBoxW(hwnd, tip.c_str(), L"LocalLLM — 缺少运行依赖", MB_ICONWARNING | MB_OK);
                    }
                } else {
                    app->missing_dep_prompted = false;
                }
                if (app->ui.plan.error_count > 0) {
                    std::wstring banner_msg = L"自检发现 " + std::to_wstring(app->ui.plan.error_count) + L" 项阻断错误";
                    for (const auto& c : app->ui.plan.checks) {
                        if (c.level == CheckLevel::Error) {
                            banner_msg += L" · " + c.name + L": " + c.detail;
                            break;
                        }
                    }
                    app->set_banner(CheckLevel::Error, banner_msg);
                } else if (app->ui.status.state != ServerState::Error && app->ui.banner_level == CheckLevel::Error) {
                    app->ui.banner_visible = false;
                }
                app->req_full_paint();
            }
        }
        return 0;

    case WM_APP_WORKER_DONE:
        if (app) {
            if (!app->worker_busy.load() && app->worker_thread.joinable()) app->worker_thread.join();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_APP_TRAY:
        if (app) {
            if (lParam == WM_LBUTTONDBLCLK || lParam == WM_LBUTTONUP) {
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
            } else if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
                app->show_tray_menu();
            }
        }
        return 0;

    case WM_CLOSE:
        if (app) {
            app->read_edits_to_cfg();
            if (!app->exiting && app->ui.cfg.minimize_to_tray && app->host.is_busy()) {
                ShowWindow(hwnd, SW_HIDE);
                app->push_log(L"[INFO] 窗口已最小化至系统托盘，服务继续运行。");
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;
        }
        break;

    case WM_DESTROY:
        if (app) {
            KillTimer(hwnd, kTimerAnim);
            KillTimer(hwnd, kTimerSysRefresh);
            app->read_edits_to_cfg();
            std::string serr;
            save_config(app->config_path, app->ui.cfg, &serr);
            app->remove_tray();
            if (app->worker_thread.joinable()) app->worker_thread.join();
            app->host.stop(false);
            safe_release(app->dc_rt);
            if (app->mem_bmp) DeleteObject(app->mem_bmp);
            if (app->mem_dc) DeleteDC(app->mem_dc);
            if (app->edit_font) DeleteObject(app->edit_font);
            if (app->mono_edit_font) DeleteObject(app->mono_edit_font);
            if (app->edit_bg) DeleteObject(app->edit_bg);
            if (app->surface_edit_bg) DeleteObject(app->surface_edit_bg);
            if (app->dark_edit_bg) DeleteObject(app->dark_edit_bg);
            if (app->tray_stopped) DestroyIcon(app->tray_stopped);
            if (app->tray_starting) DestroyIcon(app->tray_starting);
            if (app->tray_running) DestroyIcon(app->tray_running);
            if (app->tray_error) DestroyIcon(app->tray_error);
        }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int run_gui(HINSTANCE hInst, const fs::path& config_path, LauncherConfig initial_cfg,
            const std::wstring& startup_warning, int nCmdShow) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    AppState app;
    app.hInst = hInst;
    app.config_path = config_path;
    app.ui.cfg = std::move(initial_cfg);
    if (!startup_warning.empty()) {
        app.set_banner(CheckLevel::Warn, startup_warning);
        app.push_log(L"[WARN] " + startup_warning);
    }
    if (!app.d2d.init()) {
        MessageBoxW(nullptr, L"Direct2D / DirectWrite 初始化失败，请检查 Windows 图形组件。", L"LocalLLM", MB_ICONERROR);
        CoUninitialize();
        return 1;
    }

    HostCallbacks cb;
    cb.on_log = [&app](const std::wstring& line) { app.push_log(line); };
    cb.on_status = [&app](const ServerStatus& st) {
        {
            std::lock_guard<std::mutex> lk(app.status_mu);
            app.incoming_status = st;
        }
        if (app.hwnd) PostMessageW(app.hwnd, WM_APP_STATUS, 0, 0);
    };
    app.host.set_callbacks(std::move(cb));

    g_app = &app;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = AppleWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(kAppIconResourceId));
    wc.hIconSm = wc.hIcon;
    wc.lpszClassName = kMainWindowClass;
    RegisterClassExW(&wc);

    RECT work{};
    const UINT mon_dpi = query_monitor_dpi_at_cursor(&work);
    const int work_w = work.right - work.left;
    const int work_h = work.bottom - work.top;
    // Target spacious 1140x780 DIPs, clamped to <= 90% of monitor work area so it never clips!
    int win_w = std::min(MulDiv(1140, static_cast<int>(mon_dpi), 96), work_w * 90 / 100);
    int win_h = std::min(MulDiv(780, static_cast<int>(mon_dpi), 96), work_h * 90 / 100);
    win_w = std::max(win_w, std::min(work_w, MulDiv(920, static_cast<int>(mon_dpi), 96)));
    win_h = std::max(win_h, std::min(work_h, MulDiv(620, static_cast<int>(mon_dpi), 96)));
    const int wx = work.left + (work_w - win_w) / 2;
    const int wy = work.top + (work_h - win_h) / 2;

    HWND hwnd = CreateWindowExW(
        0,
        kMainWindowClass,
        L"LocalLLM",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        wx, wy, win_w, win_h,
        nullptr, nullptr, hInst, nullptr);
    if (!hwnd) {
        g_app = nullptr;
        CoUninitialize();
        return 1;
    }

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_app = nullptr;
    CoUninitialize();
    return static_cast<int>(msg.wParam);
}

bool render_ui_preview_png(const std::wstring& out_png_path, const LauncherConfig& cfg,
                           int dpi, int tab, int subtab, const std::wstring& state_name,
                           std::wstring& out_error) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    D2DResources d2d;
    if (!d2d.init()) {
        out_error = L"Direct2D init failed";
        CoUninitialize();
        return false;
    }

    IWICImagingFactory* wic = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                __uuidof(IWICImagingFactory), reinterpret_cast<void**>(&wic))) || !wic) {
        out_error = L"WIC factory init failed";
        CoUninitialize();
        return false;
    }

    constexpr float kDipW = 1120.0f;
    constexpr float kDipH = 740.0f;
    const UINT pxW = static_cast<UINT>(std::lround(kDipW * dpi / 96.0f));
    const UINT pxH = static_cast<UINT>(std::lround(kDipH * dpi / 96.0f));

    IWICBitmap* bmp = nullptr;
    ID2D1RenderTarget* rt = nullptr;
    bool ok = false;
    if (SUCCEEDED(wic->CreateBitmap(pxW, pxH, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &bmp)) && bmp) {
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            static_cast<float>(dpi), static_cast<float>(dpi));
        if (SUCCEEDED(d2d.d2d->CreateWicBitmapRenderTarget(bmp, props, &rt)) && rt) {
            UiModel ui;
            ui.cfg = cfg;
            ui.tab = std::clamp(tab, 0, 3);
            ui.api_tpl_idx = (ui.tab == 1) ? std::clamp(subtab, 0, 2) : 0;
            ui.diag_sub = (ui.tab == 3) ? std::clamp(subtab, 0, 2) : 0;
            ui.models = scan_models_dir(cfg.models_dir);
            ui.plan = build_launch_plan(cfg, false, 0);
            ui.has_plan = true;
            ui.sync_anims_immediate();

            ui.logs.push_back(L"[20:15:01] [INFO] LocalLLM 启动器已就绪（Direct2D 软件渲染 · 0 GPU 显存占用）。");
            ui.logs.push_back(L"[20:15:01] [OK] ggml-base.dll: Round 8 FINAL 校验通过 (45dcdabbd530ac10...)");
            ui.logs.push_back(L"[20:15:01] [OK] ggml-vulkan.dll: Round 8 FINAL 校验通过 (f8ff77b82a3fa7a8...)");
            ui.logs.push_back(L"[20:15:01] [OK] CPU 亲和性拓扑: 8C/16T | 推理掩码=0x3fff (14T) | 桌面保留核=[14,15] (0xc000)");
            ui.logs.push_back(L"[20:15:01] [OK] 主模型文件: OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf (34.75 GiB) | arch=qwen4exp MoE(256e/8) nextn=1");

            if (state_name == L"running") {
                ui.status.state = ServerState::Running;
                ui.status.pid = 111940;
                ui.status.port = cfg.port;
                ui.status.api_url = L"http://127.0.0.1:" + std::to_wstring(cfg.port) + L"/v1";
                ui.status.sys_avail_gib = 21.0;
                ui.status.gpu_used_gib = 13.79;
                ui.status.gpu_budget_gib = 15.13;
                ui.status.trim_done = true;
                ui.status.trim_before_gib = 9.84;
                ui.status.trim_after_gib = 21.00;
                ui.status.metrics.valid = true;
                ui.status.metrics.predicted_tokens_total = 1536;
                ui.status.metrics.last_decode_tps = 46.3;
                ui.status.metrics.has_mtp_stats = true;
                ui.status.metrics.mtp_accept_pct = 83.5;
                ui.logs.push_back(L"[20:15:18] [TRIM] PID=111940 工作集 10420 -> 384 MiB | 系统可用 9.84 -> 21.00 GiB (+11.16 GiB)");
                ui.logs.push_back(L"[20:15:18] [READY] 模型服务已就绪！API: http://127.0.0.1:8080/v1");
            } else if (state_name == L"error") {
                ui.status.state = ServerState::Error;
                ui.status.last_error = L"启动失败 (exit=1): failed to load model: vk::OutOfDeviceMemory";
                ui.banner_visible = true;
                ui.banner_level = CheckLevel::Error;
                ui.banner_text = ui.status.last_error;
                ui.logs.push_back(L"[20:15:09] [ERR] 启动失败 (exit=1): failed to load model: vk::OutOfDeviceMemory");
            } else if (state_name == L"starting") {
                ui.status.state = ServerState::Starting;
                ui.status.pid = 112004;
                ui.status.port = cfg.port;
                ui.status.loading_elapsed_sec = 14;
                ui.status.sys_avail_gib = 10.2;
                ui.status.gpu_used_gib = 11.4;
                ui.status.gpu_budget_gib = 15.13;
                ui.logs.push_back(L"[20:15:04] [INFO] 已拉起 llama-server.exe (PID=112004, 亲和=0x3fff, 线程=14, JobObject=KILL_ON_CLOSE)");
            }

            rt->BeginDraw();
            Painter painter(rt, d2d, ui, kDipW, kDipH);
            painter.paint(false, true);
            ok = SUCCEEDED(rt->EndDraw());
        }
    }

    if (ok) {
        std::error_code ec;
        const fs::path p(out_png_path);
        if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
        IWICStream* stream = nullptr;
        IWICBitmapEncoder* enc = nullptr;
        IWICBitmapFrameEncode* frame = nullptr;
        ok = SUCCEEDED(wic->CreateStream(&stream)) &&
             SUCCEEDED(stream->InitializeFromFilename(out_png_path.c_str(), GENERIC_WRITE)) &&
             SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
             SUCCEEDED(enc->Initialize(stream, WICBitmapEncoderNoCache)) &&
             SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) &&
             SUCCEEDED(frame->Initialize(nullptr)) &&
             SUCCEEDED(frame->SetSize(pxW, pxH)) &&
             SUCCEEDED(frame->WriteSource(bmp, nullptr)) &&
             SUCCEEDED(frame->Commit()) &&
             SUCCEEDED(enc->Commit());
        safe_release(frame);
        safe_release(enc);
        safe_release(stream);
        if (!ok) out_error = L"PNG encode failed";
    } else if (out_error.empty()) {
        out_error = L"Direct2D WIC render failed";
    }

    safe_release(rt);
    safe_release(bmp);
    safe_release(wic);
    CoUninitialize();
    return ok;
}

} // namespace ll
