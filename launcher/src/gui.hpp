#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "config.hpp"

#include <windows.h>
#include <filesystem>
#include <string>

namespace ll {

inline constexpr const wchar_t* kMainWindowClass = L"LocalLLMLauncherAppleD2DClass";
inline constexpr int kAppIconResourceId = 101;

int run_gui(HINSTANCE hInst, const std::filesystem::path& config_path,
            LauncherConfig initial_cfg, const std::wstring& startup_warning, int nCmdShow);

// Renders a high-DPI software PNG preview of the exact UI scene (0 GPU VRAM, no model loaded).
bool render_ui_preview_png(const std::wstring& out_png_path, const LauncherConfig& cfg,
                           int dpi, int tab, int subtab, const std::wstring& state_name,
                           std::wstring& out_error);

} // namespace ll
