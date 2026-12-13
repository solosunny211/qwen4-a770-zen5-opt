@echo off
setlocal
cd /d "%~dp0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /EHsc /O2 /LD /I"C:\VulkanSDK\1.4.363.0\Include" xmx_evidence.cpp /link /out:xmx_evidence.dll
