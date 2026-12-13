[CmdletBinding()]
param([string]$Targets="native_arithmetic_parity,strata,native_expert_parity,quantize_act_parity",[int]$Jobs=5,[switch]$Configure,[switch]$Test,[switch]$Jit,[switch]$VerifyModel,[switch]$SkipBuild,[switch]$AuditCpu,[switch]$Sweep,
      [string]$Model="", [int]$Expert=7, [string]$Layers="39,0,4,10,31,35")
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
if ($Jit) {
    # Keep the embedded divide/sqrt and large-address flags. Emulation applies only to the DG2 JIT process.
    $env:SYCL_PROGRAM_APPEND_COMPILE_OPTIONS = "$env:SYCL_PROGRAM_APPEND_COMPILE_OPTIONS -ze-opt-fp64-gen-emu".Trim()
}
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
    if ($Configure -or !(Test-Path 'build.ninja')) {
        $extra = @()
        if ($Jit) { $extra = @('-DCMAKE_EXE_LINKER_FLAGS=-fsycl-max-parallel-link-jobs=4') }
        & cmake -S $source -B $out -G Ninja -DCMAKE_C_COMPILER=icx -DCMAKE_CXX_COMPILER=icx -DCMAKE_BUILD_TYPE=Release "-DSTRATA_SYCL_AOT=$device" -DSTRATA_GEOMETRY=q4_lite -DSTRATA_Q4S=OFF -DSTRATA_SYCL_NO_ONEMKL=ON -DSTRATA_SYCL_PARITY=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON @extra
        if ($LASTEXITCODE) { throw 'CMake configuration failed' }
    }
    if (!$SkipBuild) {
        $list = $Targets.Split(',')
        & ninja -j $Jobs -k 3 @list
        if ($LASTEXITCODE) { throw 'Build failed' }
    }
    if ($Test) {
        & py -3.14 -B (Join-Path $PSScriptRoot 'test-mixed-index.py')
        if ($LASTEXITCODE) { throw 'Index test failed' }
        $env:STRATA_TEST_MIXED_INDEX = Join-Path $work 'mixed-index'

        & ctest -R '^(native_arithmetic_parity.*|quantize_act_parity)$' --output-on-failure --no-tests=error
        if ($LASTEXITCODE) { throw 'Tests failed' }
        & py -3.14 -B (Join-Path $PSScriptRoot 'test-index-errors.py') (Join-Path $out 'native_arithmetic_parity.exe')
        if ($LASTEXITCODE) { throw 'Negative index test failed' }
    }
    if ($AuditCpu) {
        & icx /nologo /EHsc /std:c++20 /MD /O2 /fp:precise -DSTRATA_NATIVE_EXPERTS=1 -DSTRATA_OWN_CPU_QUANT=1 -Istrata_geometry -I..\src\engine\sycl\include -I..\src\engine\include -I..\src\engine\third_party\strata-ggml\ggml\include ..\tools\oracle.cpp strata_kernels_cpu.lib ggml\src\ggml-cpu.lib ggml\src\ggml-base.lib strata_quant.lib advapi32.lib /Fe:oracle.exe
        if ($LASTEXITCODE) { throw 'Could not link the independent ggml CPU reference' }
        & py -3.14 -B (Join-Path $PSScriptRoot 'sweep-cpu.py')
        if ($LASTEXITCODE) { throw 'Native CPU and ggml differ' }
    }
    if ($VerifyModel) {
        if (!$Model) {
            $Model = Join-Path (Split-Path -Parent $root) 'models\OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf'
        }
        if (!(Test-Path -LiteralPath $Model -PathType Leaf)) {throw "Missing GGUF $Model"}
        $env:Q4KQ_PARITY_EMBD = '2048'
        $env:Q4KQ_PARITY_FF = '512'
        $env:STRATA_TEST_EXPERT = "$Expert"
        $ids = $Layers.Split(',')
        & .\native_expert_parity.exe $Model @ids
        if ($LASTEXITCODE) { throw "Real GGUF parity failed, exit $LASTEXITCODE" }
    }
    if ($Test -and (Test-Path .\strata.exe)) {
        foreach ($arg in @('--version','--families','--geometry')) {
            & .\strata.exe $arg
            if ($LASTEXITCODE) { throw "strata $arg failed" }
        }
    }
    if ($Sweep) {
        & py -3.14 -B (Join-Path $PSScriptRoot 'sweep-experts.py')
        if ($LASTEXITCODE) { throw 'At least one expert exceeded the upstream threshold. See results.json and individual logs.' }
    }
} finally {
    Pop-Location
}
