[CmdletBinding()]
param([switch]$Large,[switch]$Controls)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$out = Join-Path $root 'probe-build'
$log = Join-Path $root 'logs'
if ($Controls) {
    $out = Join-Path $root 'probe-controls'
    $log = Join-Path $log 'controls'
}
$work = Join-Path $root 'tmp'
$cache = Join-Path $work 'sycl-cache'
foreach ($d in @($out, $log, $work, $cache)) {
    New-Item -Path $d -ItemType Directory -Force | Out-Null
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
    function Invoke-ProbeStep([string]$Name,[string]$File,[string[]]$Arguments) {
        $target = Join-Path $log ("probe-" + $Name + ".log")
        Write-Host "$Name > $File $Arguments"
        $ErrorActionPreference = 'Continue'
        & $File @Arguments 2>&1 | ForEach-Object {
            if ($_ -is [System.Management.Automation.ErrorRecord]) { $_.Exception.Message } else { "$_" }
        } | Tee-Object -FilePath $target
        if ($LASTEXITCODE -ne 0) { throw "$File returned $LASTEXITCODE. See $target" }
    }
    Get-Command icx.exe,ocloc.exe,sycl-ls.exe,cmake.exe,ninja.exe,cl.exe,dumpbin.exe |
        Select-Object Name,Source,Version | Format-List | Out-String |
        Tee-Object -FilePath (Join-Path $log 'probe-tools.log')
    Invoke-ProbeStep 'icx' 'icx.exe' @('--version')
    Invoke-ProbeStep 'ocloc' 'ocloc.exe' @('--version')
    Invoke-ProbeStep 'ids' 'ocloc.exe' @('ids','acm-g10')
    Invoke-ProbeStep 'devices' 'sycl-ls.exe' @()
    $all = if ($Controls) { 'ON' } else { 'OFF' }
    Invoke-ProbeStep 'configure' 'cmake.exe' @('-S',$PSScriptRoot,'-B',$out,'-G','Ninja',"-DPROBE_CONTROLS=$all",
        '-DCMAKE_C_COMPILER=icx','-DCMAKE_CXX_COMPILER=icx','-DCMAKE_BUILD_TYPE=Release','-DCMAKE_EXPORT_COMPILE_COMMANDS=ON')
    Invoke-ProbeStep 'compile' 'cmake.exe' @('--build',$out,'--parallel','2','--verbose')
    $asm = & dumpbin.exe /DISASM .\vnni_probe.exe |
        Select-String -Pattern '(vpdpbusd|vpermb).*zmm' | ForEach-Object { $_.Line }
    $asm | Tee-Object -FilePath (Join-Path $log 'probe-instructions.log')
    $testArgs = @('--test-dir',$out,'--no-tests=error','-V','-j','1')
    if ($Large) {
        $os = Get-CimInstance Win32_OperatingSystem
        $adapters = @(Get-CimInstance Win32_PerfFormattedData_GPUPerformanceCounters_GPUAdapterMemory)
        if (($os.FreePhysicalMemory * 1KB) -lt 8GB -or $adapters.Count -eq 0 -or
            ($adapters | Measure-Object DedicatedUsage -Maximum).Maximum -gt 9GB) {
            throw 'Large probe skipped because the system has insufficient available RAM or dedicated GPU memory.'
        }
    } else { $testArgs += @('-E','_large$') }
    Invoke-ProbeStep 'tests' 'ctest.exe' $testArgs
} finally {
    Pop-Location
}
