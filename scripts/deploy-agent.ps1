#requires -Version 5.1
# Windows x64. Only "probe" is read-only. All paths are based on the repository.
[CmdletBinding()]
param(
    [ValidateSet('probe','setup','verify','safe-mode','rollback')]
    [string]$Action = 'probe',
    [string]$ModelPath, [string]$MmprojPath,
    [string]$OfficialRuntimeDir, [string]$OfficialZip, [switch]$AutoDownload,
    [string]$PrebuiltZip, [switch]$AutoTune, [switch]$Json
)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$root = Split-Path -Parent $PSScriptRoot
$runtime = Join-Path $root 'runtime-opt-vulkan'
$backup = Join-Path $root 'backup-stock'
$config = Join-Path $root 'config.json'
$manager = Join-Path $PSScriptRoot 'llm-manager.ps1'
$variants = 'skylakex','cannonlake','cascadelake','cooperlake','icelake','zen4','sapphirerapids'
$dlls = @('ggml-base.dll','ggml-vulkan.dll','ggml.dll','llama.dll') + @($variants | ForEach-Object { "ggml-cpu-$_.dll" })
$script:failure = 90

function Fail([int]$Code, [string]$Message) {
    $script:failure = $Code
    throw $Message
}

function Resolve-InputPath([string]$Path) {
    if (![IO.Path]::IsPathRooted($Path)) { $Path = Join-Path $root $Path }
    [IO.Path]::GetFullPath($Path)
}

function Initialize-HardwareProbe {
    if ('QwenHardware' -as [type]) { return }
    if (![Environment]::Is64BitProcess -or $env:PROCESSOR_ARCHITECTURE -ne 'AMD64') {
        Fail 10 'Use native x64 Windows PowerShell 5.1 on Windows x64.'
    }
    # .NET Framework 4.x lacks System.Runtime.Intrinsics. Two fixed x64 leaf functions,
    # no files or external binaries. Enable execute only after writing, then free.
    Add-Type -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Runtime.InteropServices;
public static class QwenHardware {
    [DllImport("kernel32.dll", SetLastError=true)]
    static extern IntPtr VirtualAlloc(IntPtr p, UIntPtr bytes, uint type, uint protect);
    [DllImport("kernel32.dll", SetLastError=true)]
    static extern bool VirtualProtect(IntPtr p, UIntPtr bytes, uint protect, out uint old);
    [DllImport("kernel32.dll")] static extern bool VirtualFree(IntPtr p, UIntPtr size, uint type);
    [DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();
    [DllImport("kernel32.dll")] static extern bool FlushInstructionCache(IntPtr h, IntPtr p, UIntPtr bytes);
    [DllImport("kernel32.dll", SetLastError=true)]
    static extern bool GetLogicalProcessorInformationEx(int relation, IntPtr buffer, ref int length);
    delegate void CpuId(uint leaf, uint sub, [Out, MarshalAs(UnmanagedType.LPArray, SizeConst=4)] uint[] result);
    delegate ulong Xgetbv();
    public static ulong[] ReadFeatures() {
        // Windows x64 ABI. Save RBX, query ECX:EDX leaf/subleaf and store all four registers via R8.
        byte[] code = {
            0x53,0x89,0xc8,0x89,0xd1,0x0f,0xa2,0x41,0x89,0x00,0x41,0x89,0x58,0x04,
            0x41,0x89,0x48,0x08,0x41,0x89,0x50,0x0c,0x5b,0xc3,
            // XGETBV(0), combine EDX:EAX
            0x31,0xc9,0x0f,0x01,0xd0,0x48,0xc1,0xe2,0x20,0x48,0x09,0xd0,0xc3 };
        UIntPtr n = (UIntPtr)code.Length;
        IntPtr p = VirtualAlloc(IntPtr.Zero,n,0x3000,4);
        if (p == IntPtr.Zero) throw new Win32Exception();
        try {
            Marshal.Copy(code,0,p,code.Length);
            uint old;
            if (!VirtualProtect(p,n,0x20,out old) || !FlushInstructionCache(GetCurrentProcess(),p,n))
                throw new Win32Exception();
            var read = (CpuId)Marshal.GetDelegateForFunctionPointer(p,typeof(CpuId));
            uint[] zero=new uint[4], one=new uint[4], seven=new uint[4], sub=new uint[4];
            read(0,0,zero);
            if (zero[0]>=1) read(1,0,one);
            if (zero[0]>=7) {
                read(7,0,seven);
                if (seven[0]>=1) read(7,1,sub);
            }
            ulong xcr0=0;
            if ((one[2] & 0x0c000000U)==0x0c000000U)
                xcr0=((Xgetbv)Marshal.GetDelegateForFunctionPointer(IntPtr.Add(p,24),typeof(Xgetbv)))();
            return new ulong[] { one[2],seven[1],seven[2],seven[3],sub[0],xcr0 };
        } finally { VirtualFree(p,UIntPtr.Zero,0x8000); }
    }
    // One logical processor per fastest physical core, in group 0 for the Windows CPU mask.
    public static ulong[] Topology() {
        int len=0;
        GetLogicalProcessorInformationEx(0,IntPtr.Zero,ref len);
        if (len<48) return new ulong[3];
        IntPtr buf=Marshal.AllocHGlobal(len);
        try {
            if (!GetLogicalProcessorInformationEx(0,buf,ref len)) return new ulong[3];
            int best=-1, count=0, total=0;
            ulong mask=0;
            for(int off=0;off+48<=len;) {
                int size=Marshal.ReadInt32(buf,off+4);
                if(size<48 || off+size>len) break;
                int level=Marshal.ReadByte(buf,off+9);
                if(level>best) {best=level;count=0;total=0;mask=0;}
                if(level==best) {
                    total++;
                    if (Marshal.ReadInt16(buf,off+40)==0 && count<12) {
                        ulong group=(ulong)Marshal.ReadInt64(buf,off+32);
                        if (group!=0) {mask |= group & (~group+1UL); count++;}
                    }
                }
                off+=size;
            }
            return new ulong[]{(ulong)total,mask,(ulong)count};
        } finally {Marshal.FreeHGlobal(buf);}
    }
}
"@
}

function Get-CpuPlan {
    $script:failure = 10
    Initialize-HardwareProbe
    $cpus = @(Get-CimInstance Win32_Processor)
    $cores = [int]($cpus | Measure-Object NumberOfCores -Sum).Sum
    $logical = [int]($cpus | Measure-Object NumberOfLogicalProcessors -Sum).Sum
    $topo = [QwenHardware]::Topology()
    $fast = if ($topo[0]) { [int]$topo[0] } else { $cores }
    $threads = [Math]::Max(6,[Math]::Min(12,$fast))
    $maskHint = if ($topo[1]) { '0x{0:X}' -f $topo[1] } else { '' }
    # Leave cpu_mask empty on <=12-core homogeneous CPUs so Windows avoids core-0 GPU submission interrupts under GPU//CPU async overlap;
    # enforce P-core / 1-thread-per-core mask only on hybrid P+E CPUs ($fast < $cores) or >12-core multi-CCD / Xeon systems.
    $mask = if ((($fast -lt $cores) -or ($cores -gt 12)) -and $maskHint) { $maskHint } else { '' }
    $ecx,$ebx7,$ecx7,$edx7,$eax71,$xcr0 = [QwenHardware]::ReadFeatures()
    $f = [ordered]@{
        ssse3    = [bool]($ecx -band 512)
        fma      = [bool]($ecx -band 4096)
        sse42    = [bool]($ecx -band 1048576)
        popcnt   = [bool]($ecx -band 8388608)
        xsave    = [bool]($ecx -band 67108864)
        osxsave  = [bool]($ecx -band 134217728)
        avx      = [bool]($ecx -band 268435456)
        f16c     = [bool]($ecx -band 536870912)
        bmi1     = [bool]($ebx7 -band 8)
        avx2     = [bool]($ebx7 -band 32)
        bmi2     = [bool]($ebx7 -band 256)
        avx512f  = [bool]($ebx7 -band 65536)
        avx512dq = [bool]($ebx7 -band 131072)
        avx512cd = [bool]($ebx7 -band 268435456)
        avx512bw = [bool]($ebx7 -band 1073741824)
        avx512vl = [bool]($ebx7 -band 2147483648L)
        vbmi     = [bool]($ecx7 -band 2)
        vnni     = [bool]($ecx7 -band 2048)
        avx_vnni = [bool]($eax71 -band 16)
        bf16     = [bool]($eax71 -band 32)
        amx_tile = [bool]($edx7 -band 16777216)
        amx_int8 = [bool]($edx7 -band 33554432)
        xcr0     = '0x{0:X}' -f $xcr0
        ymm      = ($xcr0 -band 6) -eq 6
        zmm      = ($xcr0 -band 0xE6) -eq 0xE6
        tiles    = ($xcr0 -band 0x60000) -eq 0x60000
    }
    $avx = $f.sse42 -and $f.avx -and $f.xsave -and $f.osxsave -and $f.ymm
    $avx2 = $avx -and $f.fma -and $f.f16c -and $f.avx2 -and $f.bmi2
    $wide = $avx2 -and $f.ssse3 -and $f.bmi1 -and $f.zmm -and $f.avx512f -and $f.avx512cd -and
            $f.avx512dq -and $f.avx512bw -and $f.avx512vl
    $rank = [ordered]@{}
    if ($wide) {
        $rank.skylakex = 192
        if ($f.vbmi) { $rank.cannonlake = 448 }
        if ($f.vnni) {
            $rank.cascadelake = 1216
            if ($f.vbmi) { $rank.icelake = 1472 }
            if ($f.bf16) { $rank.cooperlake = 1728 }
            if ($f.vbmi -and $f.bf16) {
                $rank.zen4 = 1984
                if ($f.amx_tile -and $f.amx_int8 -and $f.tiles -and $f.popcnt) { $rank.sapphirerapids = 4032 }
            }
        }
    } else {
        $rank.x64 = 1
        if ($f.sse42) { $rank.sse42 = 5 }
        if ($avx) {
            $rank.sandybridge = 21
            if ($f.f16c) { $rank.ivybridge = 23 }
            if ($f.f16c -and $f.fma) { $rank.piledriver = 24 }
            if ($avx2) {
                $rank.haswell = 64
                if ($f.avx_vnni) { $rank.alderlake = 128 }
            }
        }
    }
    $best = $rank.GetEnumerator() | Sort-Object Value -Descending | Select-Object -First 1
    [ordered]@{
        name = ($cpus[0].Name).Trim()
        physical_cores = $cores
        logical_processors = $logical
        performance_cores = $fast
        threads = $threads
        cpu_mask = $mask
        physical_mask_hint = $maskHint
        topology_available = [bool]$topo[0]
        features = $f
        scores = $rank
        expected_dll = "ggml-cpu-$($best.Key).dll"
        score = $best.Value
        optimized = $wide
        fallback = if (!$wide) { 'Use the matching stock b13024 CPU DLL. Keep the official fallback files.' } else { $null }
        unsafe_stock_avx = $f.avx -and !$f.ymm
    }
}


function Get-GpuList {
    # AdapterRAM in Win32_VideoController is only 32 bits. Read the 64-bit driver value first.
    foreach ($gpu in Get-CimInstance Win32_VideoController) {
        if ($gpu.ConfigManagerErrorCode -ne 0 -or !$gpu.PNPDeviceID) { continue }
        $id = $gpu.PNPDeviceID
        $bytes = 0L
        $source = 'unknown'
        try {
            $key = (Get-ItemProperty -LiteralPath "HKLM:\SYSTEM\CurrentControlSet\Enum\$id" -Name Driver).Driver
            $props = Get-ItemProperty -LiteralPath "HKLM:\SYSTEM\CurrentControlSet\Control\Class\$key"
            $bytes = [int64]$props.'HardwareInformation.qwMemorySize'
            if ($bytes -gt 0) { $source = 'driver_qword' }
        } catch { $bytes = 0L }
        if ($bytes -le 0 -and $gpu.AdapterRAM) {
            $bytes = [int64]$gpu.AdapterRAM
            $source = 'WMI_32bit_lower_bound'
        }
        $deviceId = if ($id -match 'DEV_([0-9A-Fa-f]{4})') { '0x' + $Matches[1].ToLowerInvariant() } else { '' }
        $target = $id -match 'VEN_8086&DEV_56A0' -and $bytes -ge 15GB -and $bytes -lt 17GB
        $driverOk = $false
        try { $driverOk = [version]$gpu.DriverVersion -ge [version]'32.0.101.9150' } catch {}
        $integrated = $gpu.Name -match 'UHD Graphics|HD Graphics|Iris|Intel.*\(TM\) Graphics|Radeon\(TM\) Graphics|Radeon.*\d{3,4}M\b|Arc.*\d{3}V\b|Basic Display'
        [pscustomobject][ordered]@{
            name = $gpu.Name
            device_id = $deviceId
            dedicated_bytes = $bytes
            dedicated_gib = [Math]::Round($bytes / 1GB,2)
            vram_source = $source
            driver = $gpu.DriverVersion
            is_a770_16gb = $target
            driver_ok = if ($target) { $driverOk } else { $null }
            integrated_hint = $integrated
        }
    }
}

function Get-HardwarePlan([bool]$Vision) {
    $cpu = Get-CpuPlan
    $script:failure = 11
    $os = Get-CimInstance Win32_OperatingSystem
    $total = [int64]$os.TotalVisibleMemorySize * 1KB
    if (!$total) { Fail 11 'Cannot read system memory.' }
    $low = $total -lt 28GB
    $cards = @(Get-GpuList | Sort-Object -Property @{Expression='is_a770_16gb';Descending=$true},@{Expression='integrated_hint';Ascending=$true},@{Expression='dedicated_bytes';Descending=$true})
    if (!$cards.Count) { Fail 11 'No active display adapter. Install a Vulkan driver.' }
    $gpu = $cards[0]
    $v = $gpu.dedicated_bytes
    $xmx = $gpu.is_a770_16gb -and $gpu.driver_ok
    $cmoe = $false
    $ctx = 131072
    $kv = 'q8_0'
    if ($gpu.integrated_hint -or $v -lt 8GB) {
        $tier = 'cpu-moe'
        $textLayers = $visionLayers = 0
        $cmoe = $true
        $ctx = 32768
        $kv = 'q4_0'
    } elseif ($v -lt 11GB) {
        $tier = '8-10GiB'
        $textLayers = if ($v -lt 9GB) { 37 } elseif ($v -lt 10GB) { 36 } else { 34 }
        $visionLayers = 37
        $ctx = 32768
        $kv = 'q4_0'
    } elseif ($v -lt 15GB) {
        $tier = '11-14GiB'
        $textLayers = if ($v -lt 12GB) { 31 } else { 29 }
        $visionLayers = 31
        $ctx = 65536
    } elseif ($v -ge 24GB) {
        $tier = '24GiB+'
        $textLayers = if ($v -ge 28GB) { 0 } else { 4 }
        $visionLayers = if ($v -ge 28GB) { 0 } else { 6 }
    } else {
        $tier = if ($gpu.is_a770_16gb) { 'A770-16GB' } else { '15-23GiB' }
        $textLayers = 21
        $visionLayers = 23
    }
    $warning = $null
    if ($low) {
        $ctx = 32768
        $kv = 'q4_0'
        $Vision = $false
        $warning = 'LOW RAM (<28 GiB): ctx=32768, K4V4, mmproj disabled, working-set trim forced. Close memory-heavy applications.'
    }
    $plan = [ordered]@{
        threads = $cpu.threads
        threads_batch = $cpu.threads
        cpu_mask = $cpu.cpu_mask
        cpu_mask_batch = $cpu.cpu_mask
        ctx = $ctx
        cache_k = $kv
        cache_v = $kv
        cache_k_draft = $kv
        cache_v_draft = $kv
        cmoe = $cmoe
        ncmoe = if ($Vision) { $visionLayers } else { $textLayers }
        mtp = $true
        mtp_draft_n_max = 1
        mtp_draft_ubatch = 256
        vk_max_alloc_mib = 256
        vk_memory_priority = $true
        vk_a770_xmx = $xmx
        vk_overlap_gpu_cpu = $true
        trim_ws_on_ready = $true
        no_op_offload = $true
        proxy = $false
        mcp = $false
    }
    [ordered]@{
        cpu = $cpu
        gpu = $gpu
        adapters = $cards
        ram = [ordered]@{ total_gib = [Math]::Round($total/1GB,2); available_gib = [Math]::Round($os.FreePhysicalMemory/1MB,2) }
        tier = $tier
        low_ram_warning = $warning
        driver_warning = if ($gpu.is_a770_16gb -and !$xmx) { 'Update Intel driver to 32.0.101.9150 or newer. XMX disabled.' } else { $null }
        gpu_policy = if ($xmx) { 'A770 16GB XMX + dual queue, multi-column, Q8_0 and GPU/CPU overlap' }
                     else { 'Generic multi-column, Q8_0 and GPU/CPU overlap only. A770 XMX and dual queue disabled.' }
        mmproj_enabled = $Vision
        ncmoe_text = $textLayers
        ncmoe_with_mmproj = if (!$low) { $visionLayers } else { $null }
        moe_args = if ($cmoe) { '--cpu-moe' } else { "--n-cpu-moe $($plan.ncmoe)" }
        recommended = $plan
    }
}


# Pinned to the official Windows Vulkan x64 b13024 package. Auxiliary CLI tools
# are optional in a directory supplied by the caller. Never copy unknown DLLs.
$stock = @{
    'ggml-base.dll' = '39b8e5940bc4e14bef3c72fbef7e0bd798e37c32ff8a83851775d1449e729552'
    'ggml-cpu-alderlake.dll' = 'd6c88b1914f9bf25a80c88842deb31be5a079c32ad73b41578c6f277473c616b'
    'ggml-cpu-cannonlake.dll' = 'ad77e2575f33e87052d68a7f149e52581c98c610bfcff7b3a888c1cedbf21829'
    'ggml-cpu-cascadelake.dll' = 'fb4274aed4071fc1c7ab78c6fdcff8b54dd74f1847c5fa6684e900d51ee5880f'
    'ggml-cpu-cooperlake.dll' = '5c968dc7226239fd9772d10cd932f02599660729a3f605a543210b76da11cd3a'
    'ggml-cpu-haswell.dll' = '4b31fa35680371cc91f7f772cac5d156ff5f9b04d55e733bc2e88dda48f55512'
    'ggml-cpu-icelake.dll' = 'c955b0b0e4a56de5187c329cd1bd5a17b9a522bebd13c886512bb648aa7ea4c4'
    'ggml-cpu-ivybridge.dll' = 'ec137ef6a29bcbd0bccf1d5dcd39823bb2537ff25b670d677331c8f190a4a4c9'
    'ggml-cpu-piledriver.dll' = '13853aa7091293f91eaa67a47ea4271392d26b7291cffd2c51eed59beee5e63b'
    'ggml-cpu-sandybridge.dll' = '82acd858f697d7b7aedbfbbf1e74023d8a45d0e6a5c645ffd2bd177e67515849'
    'ggml-cpu-sapphirerapids.dll' = 'a62f1110d17e7ffa7f6f31d6acb03b0ddb44f17cb46d1d646851462dfed443f2'
    'ggml-cpu-skylakex.dll' = '9c5a640afd1d88cc3d2fb36910f55824195bdb1d2164a0e5cd975892aa3c0c85'
    'ggml-cpu-sse42.dll' = '7fbaa5d71f9dd5132c3ed33edeb7364de26f2c7fa856f52aae5bf8214b417923'
    'ggml-cpu-x64.dll' = '635c9fc9769c873e183b7fa2662d1dd2a4ccc8210281e3b77f07dc9cd1a38727'
    'ggml-cpu-zen4.dll' = 'b99931437efd190aca8e89191218ed2d5c96241a6641dacfc241aa56df12c169'
    'ggml-rpc-server.exe' = 'fddf764e2c17bf9475b8d6e784404c2273c41fdc3667dd078fbd68a0c7c40edc'
    'ggml-rpc.dll' = '22ff32589c231a872efb04cf8306db530bb27ec485980f377bbddc9e55dfffcb'
    'ggml-vulkan.dll' = '1fa3f5706f7cfc4070f7fc32bc9356f7dcd70b107d307b21282639f99d0dd672'
    'ggml.dll' = '20b543b58832e8060d8d3d074e8395fc73c8bdb95bd31303eff4ae2d49659fa9'
    'libomp.dll' = '1e4222f195d84e7355109d778e751dfe3c085e42c947f7fe3d7853181329dd40'
    'LICENSE-LLVM-OpenMP' = 'fdad1758a9e1f9d5a81e18879b3406772115edc92c24bfa36b70c654f325e8e4'
    'llama-batched-bench-impl.dll' = 'c7fd23374ad032c699064acbb3c2c7793e1bd4ad7c3842a7348612ff40201038'
    'llama-batched-bench.exe' = '9d5d7c532c460d506b47a399f073ccb9910e0417e59d45b5b65801052240db72'
    'llama-bench-impl.dll' = 'a75bf82ed658f35b77de748b57c29a11f6ad62a52125a7f0356ea5c4f85c1c2a'
    'llama-bench.exe' = 'e6aee8a575924aee5079b2cd50668cab26f6244f245c74ba1aff72a281d299d4'
    'llama-cli-impl.dll' = 'fb26868b8db5d5c9a1f7a1766bdd4291dd825963c37f92e79cadd9e4a161a2b4'
    'llama-cli.exe' = 'c657bd296f2d6e42ee51d7d233e403201412dd364eb573db8a0b4e5b59432fd4'
    'llama-common.dll' = 'b9b72d997b683dec55405da281cae3406a511fe86948e8c0ff60c6c55c134634'
    'llama-completion-impl.dll' = '1318566184ac33d78acdce49351d4fe1c7c08962c8bfac531e39ed5f8a82fcdd'
    'llama-completion.exe' = '35f56c5b959460882cd395e928498f0d2cec0b4ed36b043c3ed538d629055281'
    'llama-connect.exe' = 'b3d08d4e2fdc4e27722903bf7716c47b2caad6fa9790d211f172acaf0055a82b'
    'llama-fit-params-impl.dll' = '3aedccb20e73a01fbbbe5a2f3a4d7c6e9745d4a18522e817b87834d7ecd53c92'
    'llama-fit-params.exe' = '5eaac52a89341926a0a5c7244341966e8b8d2f460490af16d05f1313810ae37a'
    'llama-gemma3-cli.exe' = 'bc6085c6691a3d7583a1ff3034d22c0bbf4f17de5d4713c24326ccee09bb3854'
    'llama-gguf-split.exe' = 'f4890982ddb9fd2dae4d827a4416f40cba52c42cefebd7ca4e2bb3c6808bf4ec'
    'llama-imatrix.exe' = '12ba28277f9d9471dd5f8649b5259ffb537d27683cfe15b8f9f9988c6866e452'
    'llama-llava-cli.exe' = 'bc6085c6691a3d7583a1ff3034d22c0bbf4f17de5d4713c24326ccee09bb3854'
    'llama-minicpmv-cli.exe' = 'bc6085c6691a3d7583a1ff3034d22c0bbf4f17de5d4713c24326ccee09bb3854'
    'llama-mtmd-cli.exe' = '8090d409f4c178ccbdbadbd2bb5cef5aeffce4f267c478d9635d98294e1ccc15'
    'llama-mtmd-debug.exe' = 'a747cb57955d749ad80ff85079ed8dfd2aab2333b343b233dda81275d915c4b3'
    'llama-perplexity-impl.dll' = '1eb46dfe440122caf70c4208ed491f220bb171a25bb86f2ff25531e056e65e94'
    'llama-perplexity.exe' = 'e9686ef6e617b4898e075cdc3f55499b14aa7953890725e51b9375e7d463eb15'
    'llama-quantize-impl.dll' = 'fa4260b3816b935ea89ebcd8cfe8489c9b7df44ed868df57fc4b49ee8d0d395f'
    'llama-quantize.exe' = 'ffc4fca6e0daae9b8ac428127a24665194619d8158ec51691b67f420582828ad'
    'llama-qwen2vl-cli.exe' = 'bc6085c6691a3d7583a1ff3034d22c0bbf4f17de5d4713c24326ccee09bb3854'
    'llama-results.exe' = 'b1322f842046e50b782510d28ae329b4c841e5fabfbc1c862584e849f2e7f532'
    'llama-server-impl.dll' = 'e89fc10290bba1c8ab2128e72b95313847bbc55bd8e8e43b65c2b05475c6e34f'
    'llama-server.exe' = '0a354d21b0fe7077695ce5d23e1cca0a90db6022e5c4e9446c52eb1558363c7f'
    'llama-tokenize.exe' = '3ae6cb820315c1713d788729efff715593dba3ca38f5dc3a1e91e7d9306b7b01'
    'llama-tts.exe' = '4ac16004d9a5449a87976875abab11341738e4e1ba914883aceac9b99a4bd1eb'
    'llama.dll' = '573583a4efdd7c247123536a96f481e6652786243662066a912c6e5344b4b26c'
    'llama.exe' = '96f39beb1ebe9676b2b3157697306b2473df2b1f8311887788ae98f5a8e4a9ca'
    'mtmd.dll' = 'f66bd5f4b588db518f0d530ad943a5c1ea926c54459aee6e56fe5a547f11b686'
}
$required = $dlls + @('llama-server.exe','llama-server-impl.dll','llama-common.dll','mtmd.dll','libomp.dll',
    'ggml-cpu-x64.dll','ggml-cpu-sse42.dll','ggml-cpu-sandybridge.dll','ggml-cpu-ivybridge.dll',
    'ggml-cpu-piledriver.dll','ggml-cpu-haswell.dll','ggml-cpu-alderlake.dll')
$manifestHash = 'aae5dc06879a34ea67e72cb36064e352ac57824137d3049abe3f9f1a19b057ba'

function Assert-Hash([string]$Path,[string]$Expected,[int]$Code) {
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { Fail $Code "Missing file: $Path" }
    if ((Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -ne $Expected) {
        Fail $Code "SHA256 mismatch: $Path"
    }
}

function Expand-CheckedZip([string]$Path,[string]$Dest,[string[]]$Names,[bool]$Overlay) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = [IO.Compression.ZipFile]::OpenRead($Path)
    try {
        $seen = @{}
        foreach ($part in $archive.Entries) {
            if (!$part.Name) { continue }
            # Write only a whitelisted basename. Never use archive directory components.
            $name = $part.Name
            if ($name -notin $Names) {
                if ($Overlay) { Fail 22 "Unexpected prebuilt file: $name" }
                continue
            }
            if ($seen[$name] -or $part.Length -gt 512MB) { Fail $script:failure "Invalid ZIP entry: $name" }
            $seen[$name] = $true
            [IO.Compression.ZipFileExtensions]::ExtractToFile($part,(Join-Path $Dest $name))
        }
    } finally { $archive.Dispose() }
}

function Read-Overlay([string]$Dest) {
    $script:failure = 22
    if (!$PrebuiltZip) { Fail 22 'Supply -PrebuiltZip from the matching repository release.' }
    $names = $dlls + @('README.txt','SHA256SUMS.txt')
    Expand-CheckedZip (Resolve-InputPath $PrebuiltZip) $Dest $names $true
    $sums = Join-Path $Dest 'SHA256SUMS.txt'
    Assert-Hash $sums $manifestHash 22
    $hashes = @{}
    foreach ($line in Get-Content -LiteralPath $sums -Encoding ASCII) {
        if ($line -notmatch '^([a-fA-F0-9]{64})  ([-a-zA-Z0-9.]+\.dll)$') { Fail 22 'Invalid SHA256SUMS.txt.' }
        $name = $Matches[2]
        $hash = $Matches[1]
        if ($name -notin $dlls -or $hashes[$name]) { Fail 22 "Unexpected checksum entry: $name" }
        Assert-Hash (Join-Path $Dest $name) $hash 22
        $hashes[$name] = $hash
    }
    if ($hashes.Count -ne $dlls.Count) { Fail 22 'Require all 11 prebuilt DLLs.' }
    return $hashes
}

function Get-OfficialFiles([string]$Dest) {
    $script:failure = 21
    if (([int][bool]$OfficialRuntimeDir + [int][bool]$OfficialZip + [int][bool]$AutoDownload) -ne 1) {
        Fail 21 'Select one of -OfficialRuntimeDir, -OfficialZip or -AutoDownload.'
    }
    if ($OfficialRuntimeDir) {
        $folder = Resolve-InputPath $OfficialRuntimeDir
        if ($folder.TrimEnd('\') -eq $runtime) { Fail 21 'Select a separate unmodified official runtime directory.' }
        foreach ($n in $stock.Keys) {
            $source = Join-Path $folder $n
            if (Test-Path -LiteralPath $source -PathType Leaf) {
                [IO.File]::Copy($source,(Join-Path $Dest $n))
            }
        }
    } else {
        if ($AutoDownload) {
            $script:failure = 24
            $zip = Join-Path $stage 'official.zip'
            $url = 'https://github.com/ggml-org/llama.cpp/releases/download/b13024/llama-b13024-bin-win-vulkan-x64.zip'
            [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
            Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile $zip -TimeoutSec 600 | Out-Null
        } else { $zip = Resolve-InputPath $OfficialZip }
        $script:failure = 21
        Expand-CheckedZip $zip $Dest @($stock.Keys) $false
    }
    foreach ($n in $stock.Keys) {
        $file = Join-Path $Dest $n
        if ($n -in $required -or (Test-Path -LiteralPath $file)) { Assert-Hash $file $stock[$n] 21 }
    }
}

function Get-ModelFile {
    if ($ModelPath) {
        $path = Resolve-InputPath $ModelPath
    } else {
        $found = @(Get-ChildItem -LiteralPath (Join-Path $root 'models') -Filter '*.gguf' -File -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -notmatch 'mmproj|projector' -and ($_.Name -notmatch '-\d{5}-of-\d{5}\.gguf$' -or $_.Name -match '-00001-of-') })
        if ($found.Count -ne 1) { Fail 20 "Found $($found.Count) model candidates. Supply -ModelPath." }
        $path = $found[0].FullName
    }
    if (!(Test-Path -LiteralPath $path -PathType Leaf) -or $path -notlike '*.gguf' -or [IO.Path]::GetFileName($path) -match 'mmproj|projector') {
        Fail 20 'Supply an existing main GGUF with -ModelPath.'
    }
    return $path
}

function Get-VulkanDevice([string]$Dir,$Gpu) {
    # Vulkan numbering can differ from Windows display order on multi-adapter systems.
    $script:failure = 25
    $start = [Diagnostics.ProcessStartInfo]::new()
    $start.FileName = Join-Path $Dir 'llama-server.exe'
    $start.Arguments = '--list-devices'
    $start.WorkingDirectory = $Dir
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    # Device enumeration needs no A770-specific execution path.
    $start.EnvironmentVariables['GGML_VK_A770_XMX'] = '0'
    $start.EnvironmentVariables['GGML_VK_A770_XE_FA'] = '0'
    $p = [Diagnostics.Process]::Start($start)
    try {
        $stdout = $p.StandardOutput.ReadToEndAsync()
        $stderr = $p.StandardError.ReadToEndAsync()
        if (!$p.WaitForExit(45000)) {
            $p.Kill()
            $p.WaitForExit()
            Fail 25 'Vulkan enumeration timed out.'
        }
        if ($p.ExitCode -ne 0) { Fail 25 'Device enumeration failed. Check the x64 VC++ runtime and Vulkan driver.' }
        $listing = $stdout.Result + [Environment]::NewLine + $stderr.Result
    } finally { $p.Dispose() }
    $devices = @([regex]::Matches($listing,'(?im)^\s*(Vulkan\d+):\s*(.+?)\s+\((\d+) MiB,'))
    if (!$devices.Count) { Fail 25 'No Vulkan device reported by llama-server.' }
    foreach ($dev in $devices) {
        $name = $dev.Groups[2].Value.Trim()
        if ($Gpu.is_a770_16gb) {
            $mib = [int]$dev.Groups[3].Value
            if ($name -match '\bA770\b' -and $mib -ge 15360 -and $mib -lt 17408) { return $dev.Groups[1].Value }
        } elseif ($name -eq $Gpu.name) { return $dev.Groups[1].Value }
    }
    if ($devices.Count -eq 1 -and !$Gpu.is_a770_16gb -and $Gpu.dedicated_gib -le ([int]$devices[0].Groups[3].Value / 1024 + 1)) {
        return $devices[0].Groups[1].Value
    }
    Fail 25 'Cannot uniquely match the selected GPU to a Vulkan device.'
}

function Save-Settings($Settings) {
    $newFile = Join-Path $root ('.config-' + [guid]::NewGuid().ToString('N') + '.tmp')
    try {
        [IO.File]::WriteAllText($newFile,($Settings | ConvertTo-Json -Depth 10),[Text.UTF8Encoding]::new($false))
        if ([IO.File]::Exists($config)) { [IO.File]::Replace($newFile,$config,($config + '.previous')) }
        else { [IO.File]::Move($newFile,$config) }
    } finally {
        if ([IO.File]::Exists($newFile)) { [IO.File]::Delete($newFile) }
    }
}

function Read-Settings {
    $script:failure = 26
    if (!(Test-Path -LiteralPath $config -PathType Leaf)) { Fail 26 'Missing config.json. Run setup first.' }
    $cfg = Get-Content -LiteralPath $config -Encoding UTF8 -Raw | ConvertFrom-Json
    if (!$cfg.runtime_dir -or (Resolve-InputPath $cfg.runtime_dir) -ne $runtime -or $cfg.host -notin @('127.0.0.1','localhost')) {
        Fail 26 'Require the repository runtime-opt-vulkan and a loopback host.'
    }
    return $cfg
}

function Get-ManagedServer {
    $file = Join-Path $root 'server.pid'
    if (Test-Path -LiteralPath $file -PathType Leaf) {
        $number = (Get-Content -LiteralPath $file -TotalCount 1)
        if ($number -match '^\d+$') {
            $proc = Get-Process -Id ([int]$number) -ErrorAction SilentlyContinue
            if ($proc -and $proc.Path -eq (Join-Path $runtime 'llama-server.exe')) { return $proc }
        }
    }
}

function Stop-ManagedServer {
    $proc = Get-ManagedServer
    if ($proc) {
        & $manager -Action stop *> $null
        if (!$proc.WaitForExit(15000)) { Fail 23 'Managed server did not stop.' }
    }
}

function Assert-Idle {
    if (Get-Process -Name 'llama-server' -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq (Join-Path $runtime 'llama-server.exe') }) {
        Fail 23 'Stop the server in this repository before replacing DLLs.'
    }
}


function New-StagingDirectory {
    $path = Join-Path $root ('.agent-' + [guid]::NewGuid().ToString('N'))
    [IO.Directory]::CreateDirectory($path).FullName
}

function Remove-StagingDirectory([string]$Path) {
    $full = [IO.Path]::GetFullPath($Path)
    if ([IO.Path]::GetDirectoryName($full) -eq $root -and [IO.Path]::GetFileName($full) -match '^\.agent-[0-9a-f]{32}$') {
        Remove-Item -LiteralPath $full -Recurse -Force -ErrorAction SilentlyContinue
    }
}

function Assert-StockBackup {
    foreach ($n in $dlls) { Assert-Hash (Join-Path $backup $n) $stock[$n] 40 }
}

function Set-RuntimeFiles([string]$From,$Hashes,$Settings) {
    # Save the previous set until all replacements and the configuration commit succeed.
    Assert-Idle
    $previous = Join-Path $stage 'previous'
    [void][IO.Directory]::CreateDirectory($previous)
    $done = @()
    try {
        foreach ($n in $dlls) {
            $dest = Join-Path $runtime $n
            $saved = Join-Path $previous $n
            $next = Join-Path $stage $n
            [IO.File]::Copy((Join-Path $From $n),$next)
            Assert-Hash $next $Hashes[$n] 23
            if ([IO.File]::Exists($dest)) { [IO.File]::Replace($next,$dest,$saved) }
            else { [IO.File]::Move($next,$dest) }
            $done += $n
            Assert-Hash $dest $Hashes[$n] 23
        }
        if ($Settings) { Save-Settings $Settings }
    } catch {
        foreach ($n in $done) {
            $saved = Join-Path $previous $n
            $dest = Join-Path $runtime $n
            if ([IO.File]::Exists($saved)) { [IO.File]::Copy($saved,$dest,$true) }
            else { [IO.File]::Delete($dest) }
        }
        throw
    }
}

function Install-Runtime {
    $script:failure = 20
    $model = Get-ModelFile
    $hw = Get-HardwarePlan ([bool]$MmprojPath)
    if ($hw.cpu.unsafe_stock_avx) { Fail 10 'AVX exposed without OS YMM state. Correct the VM CPU/XSAVE configuration before starting any stock AVX DLL.' }
    $projector = ''
    if ($hw.mmproj_enabled) {
        $projector = Resolve-InputPath $MmprojPath
        if (!(Test-Path -LiteralPath $projector -PathType Leaf) -or $projector -notlike '*.gguf' -or $projector -eq $model) {
            Fail 20 'Supply a valid -MmprojPath or omit it for text.'
        }
    }
    Assert-Idle
    $script:failure = 23
    $stage = New-StagingDirectory
    try {
        $engine = Join-Path $stage 'runtime'
        $overlay = Join-Path $stage 'overlay'
        [void][IO.Directory]::CreateDirectory($engine)
        [void][IO.Directory]::CreateDirectory($overlay)
        $hashes = Read-Overlay $overlay
        Get-OfficialFiles $engine
        if (Test-Path -LiteralPath $backup) {
            Assert-StockBackup
        } else {
            $copy = Join-Path $stage 'stock'
            [void][IO.Directory]::CreateDirectory($copy)
            foreach ($n in $dlls) {
                [IO.File]::Copy((Join-Path $engine $n),(Join-Path $copy $n))
                Assert-Hash (Join-Path $copy $n) $stock[$n] 40
            }
            [IO.Directory]::Move($copy,$backup)
        }
        $script:failure = 23
        foreach ($n in $dlls) {
            [IO.File]::Copy((Join-Path $overlay $n),(Join-Path $engine $n),$true)
            Assert-Hash (Join-Path $engine $n) $hashes[$n] 22
        }
        $cfg = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'config.example.json') -Raw -Encoding UTF8 | ConvertFrom-Json
        foreach ($k in $hw.recommended.Keys) { $cfg.$k = $hw.recommended[$k] }
        $cfg.model = $model
        $cfg.mmproj = $projector
        $cfg.runtime_dir = 'runtime-opt-vulkan'
        $cfg.vk_device = Get-VulkanDevice $engine $hw.gpu
        $script:failure = 23
        if (Test-Path -LiteralPath $runtime) {
            foreach ($n in $required) {
                if ($n -notin $dlls) { Assert-Hash (Join-Path $runtime $n) $stock[$n] 21 }
            }
            Set-RuntimeFiles $engine $hashes $cfg
        } else {
            [IO.Directory]::Move($engine,$runtime)
            try { Save-Settings $cfg }
            catch { [IO.Directory]::Move($runtime,$engine); throw }
        }
        [ordered]@{
            runtime=$runtime; config=$config; backup=$backup; verified_dlls=$hashes.Count
            model=$model; mmproj=$projector; device=$cfg.vk_device; cpu_dll=$hw.cpu.expected_dll
            tier=$hw.tier; recommended=$hw.recommended; low_ram_warning=$hw.low_ram_warning
            driver_warning=$hw.driver_warning; next='scripts\llm-manager.ps1 -Action start'
        }
    } finally { Remove-StagingDirectory $stage }
}

function Enable-SafeMode {
    $cfg = Read-Settings
    $script:failure = 23
    $running = [bool](Get-ManagedServer)
    if ($running) { Stop-ManagedServer }
    $cfg | Add-Member -NotePropertyName vk_a770_xmx -NotePropertyValue $false -Force
    $cfg | Add-Member -NotePropertyName vk_overlap_gpu_cpu -NotePropertyValue $false -Force
    Save-Settings $cfg
    if ($running) {
        & $manager -Action start *> $null
        $null = Wait-HealthyServer $cfg
    }
    [ordered]@{ GGML_VK_A770_XMX=0; GGML_SCHED_OVERLAP_GPU_CPU=0; restarted=$running; config=$config }
}

function Restore-Stock {
    $script:failure = 40
    Assert-StockBackup
    if (!(Test-Path -LiteralPath $runtime -PathType Container)) { Fail 40 'Runtime directory is missing.' }
    $script:failure = 23
    Stop-ManagedServer
    $stage = New-StagingDirectory
    try {
        Set-RuntimeFiles $backup $stock $null
        [ordered]@{ restored=$dlls; runtime=$runtime; state='stopped'; backup=$backup }
    } finally { Remove-StagingDirectory $stage }
}


function Wait-HealthyServer($Cfg) {
    $script:failure = 30
    $proc = Get-ManagedServer
    if (!$proc) { Fail 30 'Start the local llm-manager.ps1 -Action start first. Check server.log.' }
    $url = "http://127.0.0.1:$($Cfg.port)/health"
    for ($i=0; $i -lt 60; $i++) {
        if ($proc.HasExited) { break }
        try {
            $state = Invoke-RestMethod -Uri $url -TimeoutSec 3 -UseBasicParsing
            if ($state.status -eq 'ok') {
                $owner = @(Get-NetTCPConnection -LocalPort $Cfg.port -State Listen -ErrorAction Stop |
                    Where-Object { $_.OwningProcess -eq $proc.Id -and $_.LocalAddress -in @('127.0.0.1','::1') })
                if ($owner.Count) { return $proc }
                break
            }
        } catch { $lastHealthError = $_.Exception.Message }
        Start-Sleep -Seconds 2
    }
    Fail 30 "Managed process does not own a healthy loopback listener. Check server.log and the configured port. $lastHealthError"
}

function Read-LoadedBackends($Proc,$Cfg,$CpuPlan) {
    $script:failure = 31
    $log = Join-Path $root 'server.log'
    $lines = Get-Content -LiteralPath $log -TotalCount 2000 -Encoding UTF8
    $info = $lines -join [Environment]::NewLine
    $cpuLine = [regex]::Match($info,'(?im)loaded CPU backend from [^\r\n]*?(ggml-cpu-[\w-]+\.dll)\s*$')
    $device = [regex]::Match($info,'(?im)using device (Vulkan\d+)\s+\((.+?)\)\s+\([^\r\n]*\)\s+-')
    if (!$device.Success -or $device.Groups[1].Value -ne $Cfg.vk_device) {
        Fail 31 "Cannot confirm $($Cfg.vk_device) from the active model's server.log. Check -lv 4."
    }
    $gpuName = $device.Groups[2].Value
    if ($Cfg.vk_a770_xmx -and $gpuName -notmatch '\bA770\b') { Fail 31 "Unexpected XMX device: $gpuName" }
    $Proc.Refresh()
    $modules = @($Proc.Modules | Where-Object { $_.ModuleName -like 'ggml-cpu-*.dll' })
    if ($modules.Count -ne 1 -or $modules[0].FileName -ne (Join-Path $runtime $CpuPlan.expected_dll)) {
        Fail 31 "CPU module mismatch. Expected $($CpuPlan.expected_dll), found $($modules.ModuleName -join ', ')."
    }
    $loaded = $modules[0].ModuleName
    if ($cpuLine.Success -and $loaded -ne $cpuLine.Groups[1].Value) { Fail 31 'CPU DLL in log differs from process module.' }
    [ordered]@{
        cpu_dll = $loaded
        cpu_evidence = if ($cpuLine.Success) { 'server.log + process' } else { 'process (early backend line absent)' }
        vulkan_device = $device.Groups[1].Value
        vulkan_name = $gpuName
        xmx_dual_queue = $info -match 'A770 XMX[^\r\n]*dual_queue=1'
    }
}

function Get-ProcessVram([int]$ProcessId) {
    $script:failure = 33
    $rows = @(Get-CimInstance -ClassName Win32_PerfFormattedData_GPUPerformanceCounters_GPUProcessMemory |
        Where-Object { $_.Name -like "pid_$($ProcessId)_*" })
    if (!$rows.Count) { Fail 33 'No per-process WDDM memory counters. Do not infer zero usage.' }
    $ded = ($rows | Measure-Object -Property DedicatedUsage -Sum).Sum
    $shr = ($rows | Measure-Object -Property SharedUsage -Sum).Sum
    if ($null -eq $ded -or $null -eq $shr) { Fail 33 'Missing WDDM memory fields.' }
    [pscustomobject]@{ dedicated_mib=[Math]::Round($ded/1MB,1); shared_mib=[Math]::Round($shr/1MB,1) }
}

function Invoke-ShortRequest($Cfg, [int]$Predict = 32, [string]$PromptText = 'List five small prime numbers in ascending order.') {
    $script:failure = 32
    $body = @{prompt=$PromptText; n_predict=$Predict; temperature=0; cache_prompt=$false; stream=$false} | ConvertTo-Json -Compress
    $headers = @{}
    if ($Cfg.api_key) { $headers.Authorization = 'Bearer ' + $Cfg.api_key }
    $req = @{
        Uri="http://127.0.0.1:$($Cfg.port)/completion"
        Method='Post'; Body=$body; Headers=$headers; ContentType='application/json'
        UseBasicParsing=$true; TimeoutSec=180
    }
    $reply = Invoke-RestMethod @req
    if ($reply.timings.predicted_n -lt 1 -or $reply.timings.predicted_per_second -le 0 -or $reply.timings.prompt_per_second -le 0) {
        Fail 32 'The short request did not return usable token timings.'
    }
    [ordered]@{
        pp_tok_s=[Math]::Round([double]$reply.timings.prompt_per_second,2)
        tg_tok_s=[Math]::Round([double]$reply.timings.predicted_per_second,2)
        predicted_tokens=$reply.timings.predicted_n
    }
}

function Test-Deployment {
    $cfg = Read-Settings
    $cpuPlan = Get-CpuPlan
    $attempts = @()
    for ($retry=0; $retry -le 3; $retry++) {
        $proc = Wait-HealthyServer $cfg
        $actual = Read-LoadedBackends $proc $cfg $cpuPlan
        # Fault in lazy mmap CPU expert/PLE pages on the exact deterministic trajectory before sampling VRAM & steady-state speed.
        $warmup = Invoke-ShortRequest $cfg 32
        $before = Get-ProcessVram $proc.Id
        $speed = Invoke-ShortRequest $cfg 32
        Start-Sleep -Milliseconds 1100
        $after = Get-ProcessVram $proc.Id
        # Shared also includes host buffers (~0.75-1.4 GiB normal on 131K+vision+desktop; real eviction is ~1.9-2.6+ GiB).
        $pressure = ($after.shared_mib -ge 1536 -or ($after.shared_mib - $before.shared_mib) -ge 512)
        $attempts += [ordered]@{
            pid=$proc.Id; ncmoe=$cfg.ncmoe; cmoe=$cfg.cmoe; warmup_speed=$warmup; speed=$speed
            before=$before; after=$after; possible_eviction=$pressure
        }
        $report = [ordered]@{
            health='ok'; backend=$actual; warmup_speed=$warmup; speed=$speed; vram=$after; attempts=$attempts
            ncmoe=$cfg.ncmoe; possible_eviction=$pressure; retries=$retry
        }
        if (!$pressure) { return $report }
        if (!$AutoTune -or $retry -eq 3 -or $cfg.cmoe -or ([int]$cfg.ncmoe + 2) -gt 40) {
            $script:diagnostics = $report
            Fail 34 'Shared VRAM suggests memory pressure. Inspect the samples, close other GPU apps and retry verify -AutoTune.'
        }
        $script:failure = 23
        $previousLayers = $cfg.ncmoe
        Stop-ManagedServer
        $cfg.ncmoe = [int]$cfg.ncmoe + 2
        try {
            Save-Settings $cfg
            & $manager -Action start *> $null
            $null = Wait-HealthyServer $cfg
        } catch {
            $reason = $_.Exception.Message
            Stop-ManagedServer
            $cfg.ncmoe = $previousLayers
            Save-Settings $cfg
            Fail 30 "AutoTune restart failed. Previous ncmoe restored, server stopped. $reason"
        }
    }
}


try {
    $result = switch ($Action) {
        'probe'     { Get-HardwarePlan ([bool]$MmprojPath) }
        'setup'     { Install-Runtime }
        'verify'    { Test-Deployment }
        'safe-mode' { Enable-SafeMode }
        'rollback'  { Restore-Stock }
    }
    $exitCode = 0
    $reply = [ordered]@{ ok=$true; code=0; action=$Action; result=$result }
} catch {
    $exitCode = $script:failure
    $reply = [ordered]@{ ok=$false; code=$exitCode; action=$Action; error=$_.Exception.Message; line=$_.InvocationInfo.ScriptLineNumber; result=$script:diagnostics }
}
if ($Json) {
    [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
    $reply | ConvertTo-Json -Depth 12 -Compress
} else {
    if ($reply.result.low_ram_warning) { Write-Warning $reply.result.low_ram_warning }
    $reply | ConvertTo-Json -Depth 12
}
exit $exitCode
