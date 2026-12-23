@echo off
setlocal
cd /d "%~dp0"

set "VCVARS="
if exist "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if "%VCVARS%"=="" if exist "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if "%VCVARS%"=="" if exist "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"
if "%VCVARS%"=="" if exist "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"

if "%VCVARS%"=="" (
    echo [ERR] VS2022 BuildTools vcvars64.bat not found
    exit /b 1
)

call "%VCVARS%" >nul
if errorlevel 1 (
    echo [ERR] Failed to initialize MSVC environment
    exit /b 1
)

if not exist "build" mkdir "build"
if not exist "build\tools" mkdir "build\tools"
if not exist "build\tests" mkdir "build\tests"

echo [1/5] Checking/building embedded Round 8 FINAL LZMS payload...
cl /nologo /std:c++20 /O2 /W4 /EHsc /utf-8 /MT /DNDEBUG ^
    /DUNICODE /D_UNICODE ^
    /Fo"build\tools\\" ^
    /Fe"build\tools\pack_payload.exe" ^
    tools\pack_payload.cpp ^
    /link /SUBSYSTEM:CONSOLE ^
    kernel32.lib bcrypt.lib cabinet.lib
if errorlevel 1 exit /b 1

if /I "%~1"=="repack" (
    if exist "build\payload.pak" del /f /q "build\payload.pak"
)
if not exist "build\payload.pak" (
    echo     Packing 32 Round 8 FINAL files into build\payload.pak...
    "build\tools\pack_payload.exe"
    if errorlevel 1 exit /b 1
) else (
    echo     Reusing existing build\payload.pak - pass "repack" to rebuild payload.
)

echo [2/5] Compiling resources (manifest + HD app.ico + embedded payload + v3.0)...
rc /nologo /DEMBED_BUNDLE /fo "build\app.res" "res\app.rc"
if errorlevel 1 exit /b 1

echo [3/5] Compiling LocalLLM-Launcher.exe (All-in-One C++20 /MT /O2 /W4 Direct2D)...
cl /nologo /std:c++20 /O2 /W4 /EHsc /utf-8 /MT /DNDEBUG ^
    /DUNICODE /D_UNICODE ^
    /I"src" ^
    /Fo"build\\" ^
    /Fe"LocalLLM-Launcher.exe" ^
    src\config.cpp src\sysinfo.cpp src\bundle.cpp src\launch_plan.cpp src\server_host.cpp src\gui.cpp src\main.cpp ^
    build\app.res ^
    /link /SUBSYSTEM:WINDOWS /ENTRY:wWinMainCRTStartup /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA ^
    kernel32.lib user32.lib gdi32.lib shell32.lib comctl32.lib comdlg32.lib ^
    advapi32.lib ole32.lib winhttp.lib ws2_32.lib bcrypt.lib cabinet.lib dxgi.lib ^
    d2d1.lib dwrite.lib dwmapi.lib windowscodecs.lib iphlpapi.lib
if errorlevel 1 exit /b 1

if /I "%~1"=="notest" goto :done

echo [4/5] Compiling unit tests and mock server...
cl /nologo /std:c++20 /O2 /W4 /EHsc /utf-8 /MT /DNDEBUG ^
    /DUNICODE /D_UNICODE ^
    /I"src" ^
    /Fo"build\tests\\" ^
    /Fe"build\tests\test_core.exe" ^
    src\config.cpp src\sysinfo.cpp src\bundle.cpp src\launch_plan.cpp src\server_host.cpp tests\test_core.cpp ^
    /link /SUBSYSTEM:CONSOLE ^
    kernel32.lib user32.lib advapi32.lib winhttp.lib ws2_32.lib bcrypt.lib cabinet.lib dxgi.lib iphlpapi.lib
if errorlevel 1 exit /b 1

cl /nologo /std:c++20 /O2 /W4 /EHsc /utf-8 /MT /DNDEBUG ^
    /DUNICODE /D_UNICODE ^
    /Fo"build\tests\\" ^
    /Fe"build\tests\mock_llama_server.exe" ^
    tests\mock_llama_server.cpp ^
    /link /SUBSYSTEM:CONSOLE ^
    kernel32.lib ws2_32.lib
if errorlevel 1 exit /b 1

cl /nologo /std:c++20 /O2 /W4 /EHsc /utf-8 /MT /DNDEBUG ^
    /DUNICODE /D_UNICODE ^
    /I"src" ^
    /Fo"build\tests\\" ^
    /Fe"build\tests\test_e2e.exe" ^
    src\config.cpp src\sysinfo.cpp src\bundle.cpp src\launch_plan.cpp src\server_host.cpp tests\test_e2e.cpp ^
    /link /SUBSYSTEM:CONSOLE ^
    kernel32.lib user32.lib advapi32.lib winhttp.lib ws2_32.lib bcrypt.lib cabinet.lib dxgi.lib iphlpapi.lib
if errorlevel 1 exit /b 1

echo [5/5] Running unit tests and E2E mock lifecycle tests...
"build\tests\test_core.exe"
if errorlevel 1 exit /b 1
"build\tests\test_e2e.exe"
if errorlevel 1 exit /b 1

:done
echo.
echo [OK] All-in-One Build complete: %CD%\LocalLLM-Launcher.exe
exit /b 0
