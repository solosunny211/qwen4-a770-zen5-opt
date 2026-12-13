[CmdletBinding()]
param([string]$Targets="native_arithmetic_parity,strata,native_expert_parity,quantize_act_parity",[int]$Jobs=5,[switch]$Configure,[switch]$Test,[switch]$Jit)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$device = "acm-g10"
if ($Jit) { $device = "" }
$tag = if ($Jit) { "jit" } else { "a770" }
$out = Join-Path $root "build-$tag"
$log = Join-Path $root 'logs'
$source = Join-Path $root 'src/engine/sycl'
$work = Join-Path $root 'tmp'
$cache = Join-Path $work 'sycl-cache'
foreach ($d in @($out, $log, $work, $cache)) {
    New-Item -Path $d -ItemType Directory -Force | Out-Null
}
$env:NEOReadDebugKeys = '1'
$env:IGC_EnableDPEmulation = '1'
$env:OverrideDefaultFP64Settings = '1'
$env:TMP = $work
$env:TEMP = $work
$env:SYCL_CACHE_DIR = $cache
$env:SYCL_CACHE_PERSISTENT = '0'
$env:UR_L0_ENABLE_RELAXED_ALLOCATION_LIMITS = '1'
$env:SYCL_UR_USE_LEVEL_ZERO_V2 = '1'
$env:UR_LOADER_USE_LEVEL_ZERO_V2 = '1'
$env:ZE_FLAT_DEVICE_HIERARCHY = 'FLAT'
$env:ZES_ENABLE_SYSMAN = '1'
$env:ONEAPI_DEVICE_SELECTOR = 'level_zero:gpu'
$env:PYTHONDONTWRITEBYTECODE = '1'
$env:VSCMD_SKIP_SENDTELEMETRY = '1'
Push-Location -LiteralPath $out
try {
    $setup = Join-Path $PSScriptRoot 'toolchain-env.cmd'
    $vars = & $setup
    if ($LASTEXITCODE -ne 0) { throw "Could not initialize MSVC/oneAPI, exit $LASTEXITCODE" }
    foreach ($line in $vars) {
        if ($line -match '^([^=]+)=(.*)$') {
            [System.Environment]::SetEnvironmentVariable($Matches[1],$Matches[2],'Process')
        }
    }
    & icx /nologo /std:c++20 /EHsc /O2 /fp:precise -fsycl -fsycl-device-code-split=per_kernel -foffload-fp32-prec-div -foffload-fp32-prec-sqrt -fsycl-targets=spir64_gen -Xsycl-target-backend=spir64_gen "-device acm-g10 -options -cl-fp32-correctly-rounded-divide-sqrt -options -cl-intel-greater-than-4GB-buffer-required -internal_options -cl-intel-fp64-gen-emu" ..\tools\fp64_probe.cpp /Fe:fp64_emu.exe
    if ($LASTEXITCODE -eq 0) { & .\fp64_emu.exe; Write-Host "probe exit $LASTEXITCODE" }
    & ctest -R '^native_arithmetic_parity' --output-on-failure
} finally { Pop-Location }
