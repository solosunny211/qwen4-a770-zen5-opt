# =====================================================================
#  Qwen4-35B-A3B-Uncensored (bartowski Q4_K_M + mmproj-f16) 本地模型一站式管理脚本
#  硬件: Intel Arc A770 16GB / Ryzen 7 9700X / 32GB RAM / NVMe SSD
#  运行时: llama.cpp b13024 (默认自编译 A770 算子优化版 Vulkan; 兼容官方 Vulkan / SYCL)
#
#  用法:
#    双击 llm-manager.bat            打开中文菜单
#    powershell -File llm-manager.ps1 -Action start|stop|status|params|test|speed|docs|log|devices|web
# =====================================================================
param([string]$Action = '')

# ---------------- 基础路径与默认配置 ----------------
$Script:BaseDir = if ((Split-Path -Leaf $PSScriptRoot) -eq 'scripts') { Split-Path -Parent $PSScriptRoot } else { $PSScriptRoot }
$Script:ModelPath     = "$Script:BaseDir\models\OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf"
$Script:RuntimeSYCL      = "$Script:BaseDir\runtime-b13024"
$Script:RuntimeVulkan    = "$Script:BaseDir\runtime-b13024-vulkan"
$Script:RuntimeVulkanOpt = "$Script:BaseDir\runtime-opt-vulkan"
$Script:ConfigPath    = "$Script:BaseDir\config.json"
$Script:PidFile       = "$Script:BaseDir\server.pid"
$Script:LogFile       = "$Script:BaseDir\server.log"
$Script:OutLog        = "$Script:BaseDir\server-out.log"
$Script:LastCmdFile   = "$Script:BaseDir\last-cmd.txt"
$Script:ProxyScript   = "$Script:BaseDir\mcp\mcp-tool-proxy.js"
$Script:ProxyPidFile  = "$Script:BaseDir\proxy.pid"
$Script:ProxyLogFile  = "$Script:BaseDir\proxy.log"
$Script:ProxyOutLog   = "$Script:BaseDir\proxy-out.log"

$Script:DefaultConfig = [ordered]@{
    # ---- 模型与服务端参数 ----
    model            = "$Script:BaseDir\models\OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf"
    mmproj           = ''
    backend          = 'vulkan'        # vulkan(推荐, 自编译A770优化版) 或 sycl
    runtime_dir      = "$Script:BaseDir\runtime-opt-vulkan"  # 留空=自动选 runtime-opt-vulkan / runtime-b13024
    host             = '127.0.0.1'     # 监听地址(改 0.0.0.0 可供局域网访问)
    port             = 8080            # 监听端口
    api_key          = ''              # API密钥(留空=不鉴权; 设置后客户端需带 Authorization: Bearer <密钥>)
    alias            = 'qwen4-35b-a3b-uncensored'  # 客户端调用时的模型名
    # ---- 性能与内存参数 ----
    ngl              = 99              # GPU卸载层数(99=全部非专家层上卡)
    ctx              = 131072          # 上下文长度(Qwen4混合线性+稀疏注意力KV极小, 原生支持1M)
    cache_k          = 'q8_0'          # KV缓存K量化(留空=f16; q8_0省一半显存)
    cache_v          = 'q8_0'          # KV缓存V量化(留空=f16; q8_0省一半显存)
    threads          = 8               # Decode CPU线程数(9700X 8物理核最优)
    threads_batch    = 8               # Prefill CPU线程数(Zen 5 AVX512-VNNI优化版单核已满载, 8物理核独占L1D最优)
    cpu_mask         = ''              # Decode 绑核掩码(留空=由Windows调度器动态避让桌面/驱动中断; 设0x5555可硬绑8物理核)
    cpu_mask_batch   = ''              # Prefill 绑核掩码(留空=动态调度; 设0x5555可硬绑8物理核)
    poll             = 50              # Decode 线程自旋阈值(0-100; 50平衡延迟与Vulkan驱动调度)
    poll_batch       = 50              # Prefill 线程自旋阈值(0-100)
    batch            = 2048            # 逻辑批处理大小
    ubatch           = 1024            # 物理批处理大小
    parallel         = 1               # 并行请求数(开MTP必须为1)
    flash_attn       = $true           # Flash Attention(长上下文推荐开启)
    no_op_offload    = $true           # --no-op-offload (Vulkan ncmoe<41 必开, 避免路由断言并提速Prefill)
    vk_device         = 'Vulkan0'
    vk_a770_xmx       = $false         # deploy-agent 仅对目标卡和达标驱动开启
    vk_force_stream_k = $true          # GGML_VK_FORCE_STREAM_K=1 (Vulkan专用, Prefill Stream-K 加速)
    vk_disable_mmvq  = $false          # GGML_VK_DISABLE_MMVQ (自编译优化版已内置修复, 无需再开)
    vk_max_alloc_mib = 256             # GGML_VK_FORCE_MAX_ALLOCATION_SIZE(MiB; 256防Intel驱动32.0.101.9175+碎片显存巨块逐出, 0=默认)
    vk_memory_priority = $true         # GGML_VK_ENABLE_MEMORY_PRIORITY=1 (Vulkan显存高驻留优先级, 抑制WDDM逐出)
    vk_overlap_gpu_cpu = $true         # GGML_SCHED_OVERLAP_GPU_CPU=1 (A770 GPU ffn_shexp // 9700X CPU MoE 跨设备异步重叠, +8%提速且0 ULP位精确)
    trim_ws_on_ready = $true           # 模型加载就绪后调用 EmptyWorkingSet 释放已拷贝至显存的 mmap 死页, 释放约8-9GiB可用内存
    immediate_cl     = $false          # Level Zero即时命令列表(SYCL专用)
    sycl_graph       = $true           # GGML_SYCL_ENABLE_GRAPH(SYCL+ncmoe时降低decode launch开销)
    sycl_sparse_fa   = $true           # GGML_SYCL_SPARSE_FA(Qwen4 QSA稀疏注意力加速)
    sycl_dynamic_precision = 'F16'     # GGML_SYCL_DYNAMIC_PRECISION(SYCL专用)
    mlock            = $false          # 锁定内存不换页(必须false! 否则逼浏览器写页面文件)
    jinja            = $true           # Jinja模板/函数调用(Agent工具调用必须开启)
    # ---- Qwen4 专属加载参数 (20B n-gram 嵌入表按需从 NVMe SSD 懒加载) ----
    load_mode        = 'mmap'          # auto / mmap / none (lazy_mode 需要 mmap)
    lazy_mode        = 'on'            # on / auto / off (按需从SSD读取 per_layer_token_embd, 省约13GiB内存)
    override_tensor  = ''              # 可选 -ot 规则, 如 per_layer_token_embd=CPU (留空=默认)
    fit              = 'off'           # off=严格按配置参数执行, 防止SYCL报0MiB空闲时被自动缩ctx
    # ---- 思考模式 ----
    reasoning        = 'off'           # 思考/推理: on / off(直出正文,更快) / auto
    reasoning_effort = ''              # Qwen4 模板档位: 留空=默认, 可选 off / low / medium / high / xhigh
    reasoning_budget = -1              # 思考token预算: -1=不限制, 0=立即结束, >0=最大思考token数(如1024)
    # ---- 采样默认值(传给服务端, 对所有客户端生效) ----
    temperature      = 1.05            # 生成温度(写作1.05; 严谨/事实可降到0.4~0.7)
    top_p            = 0.95            # 核采样
    typical_p        = 0.92            # 局部典型采样(写作防平淡; 1.0=关闭)
    top_k            = 20              # 前K采样(Qwen4推荐20)
    min_p            = 0.0             # 最小概率阈值
    repeat_penalty   = 1.05            # 重复惩罚(短窗口局部防口吃; <=1.1)
    repeat_last_n    = 512             # token级惩罚窗口(必须短! 避免误伤标点)
    presence_penalty = 0.0             # 在场惩罚(长窗口会毁标点, 默认关)
    frequency_penalty= 0.0             # 频率惩罚(默认关)
    max_tokens       = 16000           # 管理脚本对话测试的默认最大生成长度
    # ---- 抗复读/抗烂梗 ----
    dry_multiplier     = 1.0           # DRY 采样强度(序列匹配, 治块级循环)
    dry_base           = 1.75          # DRY base
    dry_allowed_length = 2             # DRY 允许的重复长度
    dry_penalty_last_n = 8192          # DRY 窗口(序列匹配不伤孤立标点)
    xtc_probability    = 0.0           # XTC(会砍标点/虚词, 保持0)
    xtc_threshold      = 0.1           # XTC 阈值
    # ---- MoE 专家层卸载 ----
    cmoe               = $false        # 全部专家放 CPU(--cpu-moe; 极限省显存模式)
    ncmoe              = 21            # A770 16GB 纯文本 21，启用视觉 23
    moe_cache_mib      = 0             # GPU 端 MoE 专家缓存 MiB(--moe-cache-mib, 0=关; 可选3A混合档: ncmoe=30, moe_cache_mib=3000)
    moe_cache_cpu_share = 1.0          # MoE 缓存未命中走 CPU 比例(--moe-cache-cpu-share; 静态画像模式需为 1.0)
    moe_cache_profile  = ''            # 可选静态专家热度排序 CSV(LLAMA_MOE_CACHE_PROFILE, 如 strata-sycl\phase3\rank.csv; 留空=关闭)
    # ---- MTP 投机解码 (bartowski Qwen4 内置 Q4_0 MTP 头; 优化版 Vulkan+Zen5 CPU 实测 34.4-36.0 t/s) ----
    mtp                = $true         # 开 --spec-type draft-mtp (需 parallel=1)
    mtp_draft_n_max    = 1             # 每步最多草稿 token 数(Qwen4单层MTP实测1最优, 3会反降速)
    cache_k_draft      = 'q8_0'        # MTP 草稿上下文 KV K 量化(-ctkd; q8_0 省120MiB显存, 留空=默认f16)
    cache_v_draft      = 'q8_0'        # MTP 草稿上下文 KV V 量化(-ctvd; q8_0 省30MiB显存, 留空=默认f16)
    mtp_draft_ubatch   = 256           # MTP 草稿上下文物理批大小(--spec-draft-n-ubatch; 256比1024省415MiB显存且零降速, 0=默认)
    # ---- MCP 联网搜索(需 Node; 详见 MCP联网搜索.md) ----
    mcp                = $false         # 开 --mcp-servers-config + --ui-mcp-proxy
    mcp_config         = "$Script:BaseDir\mcp\mcp-servers.json"
    # ---- 工具循环代理(方案B): 让任何客户端都能真正用上 MCP 工具 ----
    proxy              = $false         # 随服务一起启动 node mcp\mcp-tool-proxy.js
    proxy_port         = 8081          # 客户端 Base URL 用 http://127.0.0.1:8081/v1
    proxy_max_iter     = 5             # 代理的工具循环最大轮数
    # ---- 网页界面默认设置 ----
    ui_config          = "$PSScriptRoot\ui-config.json"
    # ---- 槽位缓存落盘: 重启后恢复对话 KV ----
    slot_save          = $true         # 停止服务时自动保存, 启动时自动恢复
    slot_dir           = "$Script:BaseDir\slots"
    slot_name          = 'default.slot'
    # ---- 附加参数(供算子优化/临时实验直接透传给 llama-server) ----
    extra_args         = ''
}

function Get-Config {
    $cfg = @{}
    foreach ($k in $Script:DefaultConfig.Keys) { $cfg[$k] = $Script:DefaultConfig[$k] }
    if (Test-Path -LiteralPath $Script:ConfigPath) {
        try {
            $loaded = Get-Content -LiteralPath $Script:ConfigPath -Raw -Encoding UTF8 | ConvertFrom-Json
            foreach ($p in $loaded.PSObject.Properties) { $cfg[$p.Name] = $p.Value }
        } catch { Write-Host "  [警告] 配置文件读取失败，使用默认配置: $_" -ForegroundColor Yellow }
    }
    foreach ($key in 'model','mmproj','runtime_dir','slot_dir','ui_config','mcp_config','moe_cache_profile') {
        if ($cfg[$key] -and ![IO.Path]::IsPathRooted($cfg[$key])) {
            $cfg[$key] = [IO.Path]::GetFullPath((Join-Path $Script:BaseDir $cfg[$key]))
        }
    }
    return $cfg
}

function Save-Config($cfg) {
    $cfg | ConvertTo-Json | Set-Content -LiteralPath $Script:ConfigPath -Encoding UTF8
    Write-Host "  配置已保存到 $Script:ConfigPath" -ForegroundColor Green
}

function Get-RuntimeDir($cfg) {
    if ($cfg.runtime_dir -and (Test-Path -LiteralPath $cfg.runtime_dir)) { return $cfg.runtime_dir }
    if ($cfg.backend -eq 'vulkan') {
        if (Test-Path -LiteralPath $Script:RuntimeVulkanOpt) { return $Script:RuntimeVulkanOpt }
        return $Script:RuntimeVulkan
    }
    return $Script:RuntimeSYCL
}

function Get-ServerPid {
    if (Test-Path -LiteralPath $Script:PidFile) {
        $procId = Get-Content -LiteralPath $Script:PidFile -ErrorAction SilentlyContinue
        if ($procId) {
            $p = Get-Process -Id $procId -ErrorAction SilentlyContinue
            $runtime = Get-RuntimeDir (Get-Config)
            if ($p -and $p.Path -eq (Join-Path $runtime 'llama-server.exe')) { return $p.Id }
        }
    }
    return $null
}

function Test-ServerHealth($cfg) {
    try {
        $r = Invoke-WebRequest -Uri "http://$($cfg.host):$($cfg.port)/health" -UseBasicParsing -TimeoutSec 3
        return ($r.StatusCode -eq 200)
    } catch { return $false }
}

# ---------------- 功能: 启动服务 ----------------
function Start-Server {
    $cfg = Get-Config
    $existing = Get-ServerPid
    if ($existing) { Write-Host "  服务已在运行 (PID $existing)。如需重启请先停止。" -ForegroundColor Yellow; return }

    if (-not $cfg.model) { $cfg.model = $Script:ModelPath }
    if (-not (Test-Path -LiteralPath $cfg.model)) {
        Write-Host "  [错误] 找不到模型文件: $cfg.model" -ForegroundColor Red; return
    }

    $runtime = Get-RuntimeDir $cfg
    $exe = Join-Path $runtime 'llama-server.exe'
    if (-not (Test-Path $exe)) { Write-Host "  [错误] 找不到运行时: $exe" -ForegroundColor Red; return }

    # 环境变量 (按后端隔离设置)
    if ($cfg.backend -eq 'sycl') {
        Remove-Item Env:GGML_VK_FORCE_STREAM_K -ErrorAction SilentlyContinue
        Remove-Item Env:GGML_VK_DISABLE_MMVQ -ErrorAction SilentlyContinue
        $syclCache = Join-Path $Script:BaseDir '.sycl-cache'
        if (-not (Test-Path $syclCache)) { New-Item -ItemType Directory -Path $syclCache -Force | Out-Null }
        $env:SYCL_CACHE_PERSISTENT = '1'
        $env:SYCL_CACHE_DIR = $syclCache
        $env:ONEAPI_DEVICE_SELECTOR = 'level_zero:0'
        if ($cfg.immediate_cl) { $env:SYCL_PI_LEVEL_ZERO_USE_IMMEDIATE_COMMANDLISTS = '1' }
        else { Remove-Item Env:SYCL_PI_LEVEL_ZERO_USE_IMMEDIATE_COMMANDLISTS -ErrorAction SilentlyContinue }
        if ($cfg.sycl_graph) { $env:GGML_SYCL_ENABLE_GRAPH = '1' }
        else { $env:GGML_SYCL_ENABLE_GRAPH = '0' }
        if ($cfg.sycl_sparse_fa) { $env:GGML_SYCL_SPARSE_FA = '1' }
        else { $env:GGML_SYCL_SPARSE_FA = '0' }
        if ($cfg.sycl_dynamic_precision) { $env:GGML_SYCL_DYNAMIC_PRECISION = "$($cfg.sycl_dynamic_precision)" }
        else { Remove-Item Env:GGML_SYCL_DYNAMIC_PRECISION -ErrorAction SilentlyContinue }
    } else {
        Remove-Item Env:ONEAPI_DEVICE_SELECTOR -ErrorAction SilentlyContinue
        Remove-Item Env:SYCL_PI_LEVEL_ZERO_USE_IMMEDIATE_COMMANDLISTS -ErrorAction SilentlyContinue
        Remove-Item Env:GGML_SYCL_ENABLE_GRAPH -ErrorAction SilentlyContinue
        Remove-Item Env:GGML_SYCL_SPARSE_FA -ErrorAction SilentlyContinue
        Remove-Item Env:GGML_SYCL_DYNAMIC_PRECISION -ErrorAction SilentlyContinue
        $env:GGML_VK_A770_XMX = if ($cfg.vk_a770_xmx) { '1' } else { '0' }
        $env:GGML_VK_A770_XE_FA = $env:GGML_VK_A770_XMX
        if ($cfg.vk_force_stream_k) { $env:GGML_VK_FORCE_STREAM_K = '1' }
        else { Remove-Item Env:GGML_VK_FORCE_STREAM_K -ErrorAction SilentlyContinue }
        if ($cfg.vk_disable_mmvq) { $env:GGML_VK_DISABLE_MMVQ = '1' }
        else { Remove-Item Env:GGML_VK_DISABLE_MMVQ -ErrorAction SilentlyContinue }
        if ($cfg.vk_max_alloc_mib -and [int]$cfg.vk_max_alloc_mib -gt 0) {
            $env:GGML_VK_FORCE_MAX_ALLOCATION_SIZE = "$([int64]$cfg.vk_max_alloc_mib * 1024 * 1024)"
        } else { Remove-Item Env:GGML_VK_FORCE_MAX_ALLOCATION_SIZE -ErrorAction SilentlyContinue }
        if ($cfg.vk_memory_priority) { $env:GGML_VK_ENABLE_MEMORY_PRIORITY = '1' }
        else { Remove-Item Env:GGML_VK_ENABLE_MEMORY_PRIORITY -ErrorAction SilentlyContinue }
        if ($null -eq $cfg.vk_overlap_gpu_cpu -or $cfg.vk_overlap_gpu_cpu) {
            $env:GGML_SCHED_OVERLAP_GPU_CPU = '1'
            $env:LLAMA_QWEN4_OVERLAP_SHEXP  = '1'
        } else {
            $env:GGML_SCHED_OVERLAP_GPU_CPU = '0'
            $env:LLAMA_QWEN4_OVERLAP_SHEXP  = '0'
        }
        if ($cfg.moe_cache_profile -and (Test-Path -LiteralPath $cfg.moe_cache_profile)) {
            $env:LLAMA_MOE_CACHE_PROFILE = $cfg.moe_cache_profile
            $env:LLAMA_MOE_CACHE_STATIC_MAX_BATCH = '1024'
        } else {
            Remove-Item Env:LLAMA_MOE_CACHE_PROFILE -ErrorAction SilentlyContinue
            Remove-Item Env:LLAMA_MOE_CACHE_STATIC_MAX_BATCH -ErrorAction SilentlyContinue
        }
    }

    # 组装命令行
    $serverArgs = @(
        '-lv', '4',
        '-m', $cfg.model,
        '-ngl', $cfg.ngl,
        '-c', $cfg.ctx,
        '-t', $cfg.threads,
        '-b', $cfg.batch,
        '-ub', $cfg.ubatch,
        '--host', $cfg.host,
        '--port', $cfg.port,
        '--alias', $cfg.alias,
        '--parallel', $cfg.parallel,
        '--metrics'
    )
    if ($cfg.backend -eq 'vulkan' -and $cfg.vk_device) { $serverArgs += @('--device', $cfg.vk_device) }
    if ($cfg.threads_batch -and [int]$cfg.threads_batch -gt 0) { $serverArgs += @('-tb', [int]$cfg.threads_batch) }
    if ($cfg.cpu_mask)       { $serverArgs += @('-C', $cfg.cpu_mask) }
    if ($cfg.cpu_mask_batch) { $serverArgs += @('-Cb', $cfg.cpu_mask_batch) }
    if ($null -ne $cfg.poll -and [int]$cfg.poll -ge 0)             { $serverArgs += @('--poll', [int]$cfg.poll) }
    if ($null -ne $cfg.poll_batch -and [int]$cfg.poll_batch -ge 0) { $serverArgs += @('--poll-batch', [int]$cfg.poll_batch) }
    if ($cfg.no_op_offload) { $serverArgs += '--no-op-offload' }
    if ($cfg.load_mode)  { $serverArgs += @('--load-mode', $cfg.load_mode) }
    if ($cfg.lazy_mode)  { $serverArgs += @('--lazy-mode', $cfg.lazy_mode) }
    if ($cfg.fit)        { $serverArgs += @('--fit', $cfg.fit) }
    if ($cfg.override_tensor) { $serverArgs += @('-ot', $cfg.override_tensor) }
    if ($cfg.flash_attn) { $serverArgs += @('--flash-attn', 'on') }
    if ($cfg.mlock)      { $serverArgs += '--mlock' }
    if ($cfg.jinja)      { $serverArgs += '--jinja' }
    if ($cfg.reasoning)  { $serverArgs += @('--reasoning', $cfg.reasoning) }
    if ($cfg.reasoning_effort) { $serverArgs += @('--reasoning-effort', $cfg.reasoning_effort) }
    if ($null -ne $cfg.reasoning_budget -and [int]$cfg.reasoning_budget -ge 0) {
        $serverArgs += @('--reasoning-budget', [int]$cfg.reasoning_budget)
    }
    if ($cfg.cache_k)    { $serverArgs += @('--cache-type-k', $cfg.cache_k) }
    if ($cfg.cache_v)    { $serverArgs += @('--cache-type-v', $cfg.cache_v) }

    # ---- 采样器默认值: 关键! 不传这些, 服务端就用 llama.cpp 默认(repeat_penalty=1.0 即关闭) ----
    if ($null -ne $cfg.temperature)    { $serverArgs += @('--temp', $cfg.temperature) }
    if ($null -ne $cfg.top_p)          { $serverArgs += @('--top-p', $cfg.top_p) }
    if ($cfg.typical_p -and $cfg.typical_p -lt 1.0) { $serverArgs += @('--typical', $cfg.typical_p) }
    if ($null -ne $cfg.top_k)          { $serverArgs += @('--top-k', $cfg.top_k) }
    if ($null -ne $cfg.min_p)          { $serverArgs += @('--min-p', $cfg.min_p) }
    if ($null -ne $cfg.repeat_penalty) { $serverArgs += @('--repeat-penalty', $cfg.repeat_penalty) }
    if ($null -ne $cfg.repeat_last_n)  { $serverArgs += @('--repeat-last-n', $cfg.repeat_last_n) }
    if ($null -ne $cfg.presence_penalty)  { $serverArgs += @('--presence-penalty', $cfg.presence_penalty) }
    if ($null -ne $cfg.frequency_penalty) { $serverArgs += @('--frequency-penalty', $cfg.frequency_penalty) }
    if ($cfg.dry_multiplier -gt 0) {
        $serverArgs += @('--dry-multiplier', $cfg.dry_multiplier, '--dry-base', $cfg.dry_base,
                         '--dry-allowed-length', $cfg.dry_allowed_length, '--dry-penalty-last-n', $cfg.dry_penalty_last_n)
    }
    if ($cfg.xtc_probability -gt 0) {
        $serverArgs += @('--xtc-probability', $cfg.xtc_probability, '--xtc-threshold', $cfg.xtc_threshold)
    }

    # ---- MoE 专家层卸载: 20B+ MoE 进 16GB 显卡的前提 ----
    if ($cfg.cmoe)            { $serverArgs += '--cpu-moe' }
    elseif ($cfg.ncmoe -gt 0) { $serverArgs += @('--n-cpu-moe', $cfg.ncmoe) }
    if ($cfg.moe_cache_mib -and [int]$cfg.moe_cache_mib -gt 0) {
        $serverArgs += @('--moe-cache-mib', [int]$cfg.moe_cache_mib)
        if ($null -ne $cfg.moe_cache_cpu_share -and [double]$cfg.moe_cache_cpu_share -gt 0) {
            $serverArgs += @('--moe-cache-cpu-share', "$($cfg.moe_cache_cpu_share)")
        }
    }
    # ---- MTP 投机解码 (需模型自带 MTP 头, 且 parallel 必须为 1) ----
    if ($cfg.mtp) {
        $serverArgs += @('--spec-type', 'draft-mtp', '--spec-draft-n-max', $cfg.mtp_draft_n_max)
        if ($cfg.cache_k_draft) { $serverArgs += @('-ctkd', $cfg.cache_k_draft) }
        if ($cfg.cache_v_draft) { $serverArgs += @('-ctvd', $cfg.cache_v_draft) }
        if ($cfg.mtp_draft_ubatch -and [int]$cfg.mtp_draft_ubatch -gt 0) {
            $serverArgs += @('--spec-draft-n-ubatch', [int]$cfg.mtp_draft_ubatch)
        }
    }

    # ---- 视觉投影器: 让模型能看图(需对应的 mmproj 文件) ----
    if ($cfg.mmproj) {
        if (Test-Path -LiteralPath $cfg.mmproj) {
            $serverArgs += @('-mm', $cfg.mmproj)
        } else {
            Write-Host "  [警告] 找不到视觉投影器 $($cfg.mmproj) —— 本次不启用看图能力" -ForegroundColor Yellow
        }
    }

    # ---- MCP 联网搜索: 拉起 mcp-servers.json 里定义的 MCP 服务器(如 web-search) ----
    if ($cfg.mcp) {
        if (Test-Path -LiteralPath $cfg.mcp_config) {
            $serverArgs += @('--mcp-servers-config', $cfg.mcp_config, '--ui-mcp-proxy')
        } else {
            Write-Host "  [警告] 找不到 MCP 配置 $($cfg.mcp_config) —— 本次不启用联网搜索" -ForegroundColor Yellow
        }
    }

    # ---- 网页界面默认设置(界面自己的工具循环上限 agenticMaxTurns 等) ----
    if ($cfg.ui_config -and (Test-Path -LiteralPath $cfg.ui_config)) {
        $serverArgs += @('--ui-config-file', $cfg.ui_config)
    }

    # ---- 槽位缓存落盘: 让对话 KV 能跨重启恢复 ----
    if ($cfg.slot_save) {
        if (-not (Test-Path -LiteralPath $cfg.slot_dir)) { New-Item -ItemType Directory -Path $cfg.slot_dir -Force | Out-Null }
        $serverArgs += @('--slot-save-path', $cfg.slot_dir)
    }

    if ($cfg.api_key)    { $serverArgs += @('--api-key', $cfg.api_key) }
    if ($cfg.extra_args) {
        $extra = ($cfg.extra_args -split '\s+') | Where-Object { $_ -ne '' }
        if ($extra) { $serverArgs += $extra }
    }

    # Start-Process 会拼接参数。保护含空格路径，并隐藏日志中的密钥。
    $cmdLine = ($serverArgs | ForEach-Object {
        $arg = [string]$_
        if ($arg -match '\s|"') { '"' + ($arg -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"' }
        else { $arg }
    }) -join ' '
    $display = if ($cfg.api_key) { $cmdLine.Replace([string]$cfg.api_key, '***') } else { $cmdLine }
    "$exe $display" | Set-Content -LiteralPath $Script:LastCmdFile -Encoding UTF8

    Write-Host "  后端: $($cfg.backend) ($runtime) | 显卡卸载: $($cfg.ngl) 层 | 上下文: $($cfg.ctx)" -ForegroundColor Cyan
    Write-Host "  加载模式: load=$($cfg.load_mode) lazy=$($cfg.lazy_mode) | MoE: cmoe=$($cfg.cmoe) ncmoe=$($cfg.ncmoe) no_op_offload=$($cfg.no_op_offload) | MTP=$($cfg.mtp)" -ForegroundColor Cyan
    Write-Host "  正在启动服务 (Vulkan 通常 15-20 秒就绪, SYCL 首次需编译内核)..." -ForegroundColor Cyan

    $p = Start-Process -FilePath $exe -ArgumentList $cmdLine -WorkingDirectory $runtime -WindowStyle Hidden -ErrorAction Stop `
        -RedirectStandardError $Script:LogFile -RedirectStandardOutput $Script:OutLog -PassThru
    $p.Id | Set-Content -LiteralPath $Script:PidFile
    Write-Host "  已启动进程 PID $($p.Id)" -ForegroundColor Green

    # 等待就绪
    foreach ($i in 1..60) {
        Start-Sleep -Seconds 3
        if (Test-ServerHealth $cfg) {
            if ($cfg.trim_ws_on_ready) {
                try {
                    if (-not ('LlmWin32Psapi' -as [type])) {
                        Add-Type -TypeDefinition 'using System; using System.Runtime.InteropServices; public class LlmWin32Psapi { [DllImport("psapi.dll")] public static extern bool EmptyWorkingSet(IntPtr hProcess); }'
                    }
                    $gp = Get-Process -Id $p.Id -ErrorAction SilentlyContinue
                    if ($gp) { [void][LlmWin32Psapi]::EmptyWorkingSet($gp.Handle) }
                } catch {}
            }
            Write-Host "  ✔ 服务就绪!  网页界面: http://$($cfg.host):$($cfg.port)/" -ForegroundColor Green
            Write-Host "  ✔ OpenAI接口: http://$($cfg.host):$($cfg.port)/v1  (模型名: $($cfg.alias))" -ForegroundColor Green
            Restore-Slot $cfg
            Start-Proxy $cfg
            return
        }
        $proc = Get-Process -Id $p.Id -ErrorAction SilentlyContinue
        if (-not $proc) {
            Write-Host "  [错误] 进程已退出，请查看日志 ($Script:LogFile):" -ForegroundColor Red
            Get-Content -LiteralPath $Script:LogFile -Tail 15 | ForEach-Object { Write-Host "    $_" }
            return
        }
        Write-Host "    加载中... ($($i*3) 秒)" -ForegroundColor DarkGray
    }
    Write-Host "  [警告] 等待超时，进程仍在加载，可稍后用【查看状态】确认。" -ForegroundColor Yellow
}

# ---------------- 功能: 槽位缓存保存/恢复(免重新预填充) ----------------
function Get-SlotFilePath($cfg) { return (Join-Path $cfg.slot_dir $cfg.slot_name) }

function Save-Slot($cfg) {
    if (-not $cfg.slot_save) { return }
    $f = Get-SlotFilePath $cfg
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    try {
        $body = @{ filename = $cfg.slot_name } | ConvertTo-Json
        $null = Invoke-WebRequest "http://$($cfg.host):$($cfg.port)/slots/0?action=save" -Method Post `
            -ContentType 'application/json' -Body $body -UseBasicParsing -TimeoutSec 900
        $sw.Stop()
        if (Test-Path $f) {
            Write-Host ("  已保存对话缓存 -> {0}  ({1:N1} MB, 用时 {2:N1} 秒)" -f $f, ((Get-Item $f).Length / 1MB), $sw.Elapsed.TotalSeconds) -ForegroundColor Green
        } else {
            Write-Host "  [警告] 保存接口返回成功但文件不存在: $f" -ForegroundColor Yellow
        }
    } catch {
        Write-Host "  [警告] 保存对话缓存失败(不影响停止服务): $($_.Exception.Message)" -ForegroundColor Yellow
    }
}

function Restore-Slot($cfg) {
    if (-not $cfg.slot_save) { return }
    $f = Get-SlotFilePath $cfg
    if (-not (Test-Path $f)) {
        Write-Host "  (无历史对话缓存可恢复, 首次启动属正常)" -ForegroundColor DarkGray
        return
    }
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    try {
        $body = @{ filename = $cfg.slot_name } | ConvertTo-Json
        $null = Invoke-WebRequest "http://$($cfg.host):$($cfg.port)/slots/0?action=restore" -Method Post `
            -ContentType 'application/json' -Body $body -UseBasicParsing -TimeoutSec 900
        $sw.Stop()
        Write-Host ("  ✔ 已恢复对话缓存 ({0:N1} MB, 用时 {1:N1} 秒) —— 重载同一段对话无需重新预填充" -f ((Get-Item $f).Length / 1MB), $sw.Elapsed.TotalSeconds) -ForegroundColor Green
    } catch {
        Write-Host "  [警告] 恢复对话缓存失败: $($_.Exception.Message)" -ForegroundColor Yellow
    }
}

# ---------------- 功能: 工具循环代理(方案B) ----------------
function Get-ProxyPid {
    if (Test-Path -LiteralPath $Script:ProxyPidFile) {
        $v = Get-Content -LiteralPath $Script:ProxyPidFile -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($v -match '^[0-9]+$') {
            $node = Get-CimInstance Win32_Process -Filter "ProcessId=$v AND Name='node.exe'" -ErrorAction SilentlyContinue
            if ($node -and $node.CommandLine.Contains($Script:ProxyScript)) { return [int]$v }
        }
    }
    return $null
}

function Start-Proxy($cfg) {
    if (-not $cfg.proxy) { return }
    if (-not (Test-Path -LiteralPath $Script:ProxyScript)) {
        Write-Host "  [警告] 找不到代理脚本 $Script:ProxyScript —— 跳过工具循环代理" -ForegroundColor Yellow
        return
    }
    $alive = Get-ProxyPid
    if ($alive) {
        Write-Host "  ✔ 工具循环代理已在运行 (PID $alive, 端口 $($cfg.proxy_port))" -ForegroundColor Green
        return
    }
    $env:PROXY_PORT = "$($cfg.proxy_port)"
    $env:UPSTREAM   = "http://$($cfg.host):$($cfg.port)"
    $env:MCP_CONFIG = $cfg.mcp_config
    $env:MAX_ITER   = "$($cfg.proxy_max_iter)"
    $pp = Start-Process -FilePath 'node' -ArgumentList @($Script:ProxyScript) -WindowStyle Hidden `
        -RedirectStandardError $Script:ProxyLogFile -RedirectStandardOutput $Script:ProxyOutLog -PassThru
    $pp.Id | Set-Content -LiteralPath $Script:ProxyPidFile
    foreach ($i in 1..15) {
        Start-Sleep -Seconds 1
        try {
            if ((Invoke-WebRequest "http://127.0.0.1:$($cfg.proxy_port)/proxy/status" -UseBasicParsing -TimeoutSec 3).StatusCode -eq 200) {
                Write-Host "  ✔ 工具循环代理就绪 (PID $($pp.Id))" -ForegroundColor Green
                Write-Host "  ✔ 带联网搜索的接口: http://127.0.0.1:$($cfg.proxy_port)/v1   ← 客户端填这个" -ForegroundColor Green
                return
            }
        } catch {}
        if (-not (Get-Process -Id $pp.Id -ErrorAction SilentlyContinue)) {
            Write-Host "  [警告] 代理进程已退出，日志: $Script:ProxyLogFile" -ForegroundColor Yellow
            return
        }
    }
    Write-Host "  [警告] 代理启动超时，可用【查看状态】确认。" -ForegroundColor Yellow
}

function Stop-Proxy {
    $alive = Get-ProxyPid
    if ($alive) {
        Stop-Process -Id $alive -Force -ErrorAction SilentlyContinue
        Write-Host "  已停止工具循环代理 (PID $alive)" -ForegroundColor Green
    }
    Remove-Item -LiteralPath $Script:ProxyPidFile -ErrorAction SilentlyContinue
}

# ---------------- 功能: 停止服务 ----------------
function Stop-Server {
    $cfg = Get-Config
    $procId = Get-ServerPid
    if ($procId) {
        if (Test-ServerHealth $cfg) { Save-Slot $cfg }
        Stop-Process -Id $procId -Force -ErrorAction SilentlyContinue
        Write-Host "  已停止服务 (PID $procId)" -ForegroundColor Green
    } else {
        Write-Host "  未找到本目录启动的服务。" -ForegroundColor Yellow
    }
    Remove-Item -LiteralPath $Script:PidFile -ErrorAction SilentlyContinue
    if ($cfg.proxy) { Stop-Proxy }
}

# ---------------- 功能: 查看状态 ----------------
function Show-Status {
    $cfg = Get-Config
    $procId = Get-ServerPid
    Write-Host ""
    Write-Host "  ======== 服务状态 ========" -ForegroundColor Cyan
    if ($procId) {
        $proc = Get-Process -Id $procId -ErrorAction SilentlyContinue
        $memMB = if ($proc) { [math]::Round($proc.WorkingSet64 / 1MB) } else { 0 }
        Write-Host "  进程: 运行中 (PID $procId, 内存 ${memMB} MB)" -ForegroundColor Green
    } else {
        Write-Host "  进程: 未运行" -ForegroundColor Yellow
    }
    if (Test-ServerHealth $cfg) {
        Write-Host "  接口: 就绪  http://$($cfg.host):$($cfg.port)/" -ForegroundColor Green
        try {
            $props = Invoke-WebRequest -Uri "http://$($cfg.host):$($cfg.port)/props" -UseBasicParsing -TimeoutSec 3 | ConvertFrom-Json
            Write-Host "  模型: $($props.model_path)"
            Write-Host "  上下文: $($props.default_generation_settings.n_ctx) | GPU层数: $($props.total_slots)"
        } catch { }
    } else {
        Write-Host "  接口: 未就绪" -ForegroundColor Yellow
    }
    $rt = Get-RuntimeDir $cfg
    Write-Host "  后端: $($cfg.backend) ($rt) | 监听: $($cfg.host):$($cfg.port) | 模型名: $($cfg.alias)" -ForegroundColor Cyan
    $moeTxt = if ($cfg.cmoe) { 'cmoe(专家全在CPU)' } elseif ($cfg.ncmoe -gt 0) { "ncmoe=$($cfg.ncmoe)(前N层专家在CPU)" } else { '关闭(专家全在GPU)' }
    $cacheTxt = if ($cfg.moe_cache_mib -gt 0) { " + GPU缓存 $($cfg.moe_cache_mib)MiB" } else { '' }
    Write-Host "  ngl=$($cfg.ngl) ctx=$($cfg.ctx) threads=$($cfg.threads)/tb=$($cfg.threads_batch) mask=$($cfg.cpu_mask)/$($cfg.cpu_mask_batch) poll=$($cfg.poll)/$($cfg.poll_batch) batch=$($cfg.batch)/ub=$($cfg.ubatch) parallel=$($cfg.parallel) load=$($cfg.load_mode) lazy=$($cfg.lazy_mode)" -ForegroundColor Cyan
    Write-Host "  reasoning=$($cfg.reasoning) effort='$($cfg.reasoning_effort)' budget=$($cfg.reasoning_budget) | ot='$($cfg.override_tensor)'" -ForegroundColor Cyan
    $draftTxt = if ($cfg.mtp) { " (草稿上限 $($cfg.mtp_draft_n_max), draftKV=$($cfg.cache_k_draft)/$($cfg.cache_v_draft), draftUb=$($cfg.mtp_draft_ubatch))" } else { '' }
    Write-Host "  MoE专家卸载=$moeTxt$cacheTxt | no_op_offload=$($cfg.no_op_offload) | MTP投机解码=$($cfg.mtp)$draftTxt" -ForegroundColor Cyan
    if ($cfg.backend -eq 'sycl') {
        Write-Host "  SYCL优化: graph=$($cfg.sycl_graph) sparse_fa=$($cfg.sycl_sparse_fa) immediate_cl=$($cfg.immediate_cl) dyn_prec=$($cfg.sycl_dynamic_precision)" -ForegroundColor Cyan
    } else {
        Write-Host "  Vulkan优化: stream_k=$($cfg.vk_force_stream_k) disable_mmvq=$($cfg.vk_disable_mmvq)" -ForegroundColor Cyan
    }
    if ($cfg.mcp) {
        $mcpOk = Test-Path -LiteralPath $cfg.mcp_config
        Write-Host "  MCP联网搜索=开启 $(if ($mcpOk) { '✓' } else { '(配置缺失!)' })  $($cfg.mcp_config)" -ForegroundColor $(if ($mcpOk) { 'Cyan' } else { 'Yellow' })
    } else {
        Write-Host "  MCP联网搜索=关闭" -ForegroundColor DarkGray
    }
    $proxyAlive = Get-ProxyPid
    if ($proxyAlive) {
        Write-Host "  工具循环代理=运行中 (PID $proxyAlive)  http://127.0.0.1:$($cfg.proxy_port)/v1  ← 客户端填这个" -ForegroundColor Green
    } elseif ($cfg.proxy) {
        Write-Host "  工具循环代理=未运行 (已启用但进程不在, 重启服务即可)" -ForegroundColor Yellow
    } else {
        Write-Host "  工具循环代理=关闭" -ForegroundColor DarkGray
    }
    if ($cfg.mmproj -and (Test-Path -LiteralPath $cfg.mmproj)) {
        Write-Host "  视觉(mmproj)=已启用  $(Split-Path $cfg.mmproj -Leaf)" -ForegroundColor Cyan
    } else {
        Write-Host "  视觉(mmproj)=未启用(模型看不到图片)" -ForegroundColor DarkGray
    }
    if ($cfg.slot_save) {
        $sf = Get-SlotFilePath $cfg
        if (Test-Path $sf) {
            Write-Host ("  对话缓存(槽位)={0}  {1:N1} MB  更新于 {2}" -f $cfg.slot_name, ((Get-Item $sf).Length / 1MB), (Get-Item $sf).LastWriteTime.ToString('MM-dd HH:mm')) -ForegroundColor Cyan
        } else {
            Write-Host "  对话缓存(槽位)=尚无(停止服务时会自动保存)" -ForegroundColor DarkGray
        }
    } else {
        Write-Host "  对话缓存(槽位)=关闭(重启后需重新预填充)" -ForegroundColor DarkGray
    }
}

# ---------------- 功能: 参数调整 ----------------
function Set-Parameters {
    $cfg = Get-Config
    function Read-Value($name, $current, $desc) {
        $input = Read-Host "  $desc [$current] (回车保持不变)"
        if ([string]::IsNullOrWhiteSpace($input)) { return $current }
        return $input
    }
    Write-Host ""
    Write-Host "  ======== 参数调整 (回车保持当前值) ========" -ForegroundColor Cyan
    $cfg.backend   = Read-Value 'backend' $cfg.backend '推理后端 (sycl/vulkan)'
    $cfg.runtime_dir = Read-Value 'runtime_dir' $cfg.runtime_dir '自定义运行时目录 (留空=自动选 b13024)'
    $cfg.host      = Read-Value 'host' $cfg.host '监听地址 (0.0.0.0=允许局域网)'
    $cfg.port      = [int](Read-Value 'port' $cfg.port '监听端口')
    $cfg.api_key   = Read-Value 'api_key' $cfg.api_key 'API密钥 (留空=不鉴权)'
    $cfg.alias     = Read-Value 'alias' $cfg.alias '客户端调用的模型名'
    $cfg.ngl       = [int](Read-Value 'ngl' $cfg.ngl 'GPU卸载层数 (99=全部)')
    $cfg.ctx       = [int](Read-Value 'ctx' $cfg.ctx '上下文长度 (显存不足调低)')
    $cfg.threads       = [int](Read-Value 'threads' $cfg.threads 'Decode CPU线程数 (9700X建议8)')
    $cfg.threads_batch = [int](Read-Value 'threads_batch' $cfg.threads_batch 'Prefill CPU线程数 (9700X建议12)')
    $cfg.batch         = [int](Read-Value 'batch' $cfg.batch '批处理大小 (建议2048)')
    $cfg.ubatch        = [int](Read-Value 'ubatch' $cfg.ubatch '物理批处理大小 (建议1024)')
    $cfg.parallel      = [int](Read-Value 'parallel' $cfg.parallel '并行请求数 (开MTP必须为1)')
    $nopo = Read-Value 'no_op_offload' $(if ($cfg.no_op_offload) { 'on' } else { 'off' }) '关闭小算子回退 no_op_offload (on/off; Vulkan+ncmoe必开on)'
    $cfg.no_op_offload = ($nopo -eq 'on')
    $cm = Read-Value 'cmoe' $(if ($cfg.cmoe) { 'on' } else { 'off' }) 'MoE专家全放CPU cmoe (on/off; 极限省显存时用)'
    $cfg.cmoe = ($cm -eq 'on')
    $cfg.ncmoe     = [int](Read-Value 'ncmoe' $cfg.ncmoe '只把前N层专家放CPU ncmoe (0=关; A770 16GB 纯文本21，视觉23)')
    $cfg.moe_cache_mib = [int](Read-Value 'moe_cache_mib' $cfg.moe_cache_mib 'GPU端MoE专家缓存 MiB (0=关)')
    $cfg.lazy_mode = Read-Value 'lazy_mode' $cfg.lazy_mode 'SSD按需懒加载 lazy_mode (on/auto/off; Qwen4强烈推荐on)'
    $cfg.override_tensor = Read-Value 'override_tensor' $cfg.override_tensor '张量覆盖 -ot (留空=默认; 例 per_layer_token_embd=CPU)'
    $mt = Read-Value 'mtp' $(if ($cfg.mtp) { 'on' } else { 'off' }) 'MTP投机解码 mtp (on/off; 优化版Vulkan强烈推荐on)'
    $cfg.mtp = ($mt -eq 'on')
    $cfg.mtp_draft_n_max = [int](Read-Value 'mtp_draft_n_max' $cfg.mtp_draft_n_max 'MTP每步草稿token上限 (Qwen4单层MTP实测1最优)')
    $mp = Read-Value 'mcp' $(if ($cfg.mcp) { 'on' } else { 'off' }) 'MCP联网搜索 (on/off; 需 Node, 见 MCP联网搜索.md)'
    $cfg.mcp = ($mp -eq 'on')
    $cfg.mcp_config = Read-Value 'mcp_config' $cfg.mcp_config 'MCP 服务器配置文件路径'
    $px = Read-Value 'proxy' $(if ($cfg.proxy) { 'on' } else { 'off' }) '工具循环代理 proxy (on/off; 开=任何客户端都能联网搜索)'
    $cfg.proxy = ($px -eq 'on')
    $cfg.proxy_port = [int](Read-Value 'proxy_port' $cfg.proxy_port '代理监听端口 (客户端 Base URL 用这个)')
    $cfg.proxy_max_iter = [int](Read-Value 'proxy_max_iter' $cfg.proxy_max_iter '工具循环最大轮数')
    $ss = Read-Value 'slot_save' $(if ($cfg.slot_save) { 'on' } else { 'off' }) '对话缓存落盘 slot_save (on/off; 重启后免重新预填充)'
    $cfg.slot_save = ($ss -eq 'on')
    $cfg.slot_dir  = Read-Value 'slot_dir' $cfg.slot_dir '槽位缓存目录'
    $cfg.slot_name = Read-Value 'slot_name' $cfg.slot_name '槽位缓存文件名'
    $cfg.mmproj = Read-Value 'mmproj' $cfg.mmproj '视觉投影器 mmproj 路径 (留空=不让模型看图)'
    $fa = Read-Value 'flash_attn' $(if ($cfg.flash_attn) { 'on' } else { 'off' }) 'Flash Attention (on/off)'
    $cfg.flash_attn = ($fa -eq 'on')
    $ic = Read-Value 'immediate_cl' $(if ($cfg.immediate_cl) { 'on' } else { 'off' }) 'Level Zero即时命令列表 (on/off)'
    $cfg.immediate_cl = ($ic -eq 'on')
    $sg = Read-Value 'sycl_graph' $(if ($cfg.sycl_graph) { 'on' } else { 'off' }) 'SYCL命令图加速 GGML_SYCL_ENABLE_GRAPH (on/off; SYCL+ncmoe推荐on)'
    $cfg.sycl_graph = ($sg -eq 'on')
    $sf = Read-Value 'sycl_sparse_fa' $(if ($cfg.sycl_sparse_fa) { 'on' } else { 'off' }) 'SYCL稀疏FA GGML_SYCL_SPARSE_FA (on/off; Qwen4 QSA推荐on)'
    $cfg.sycl_sparse_fa = ($sf -eq 'on')
    $ml = Read-Value 'mlock' $(if ($cfg.mlock) { 'on' } else { 'off' }) '锁定内存 mlock (on/off)'
    $cfg.mlock = ($ml -eq 'on')
    $cfg.reasoning = Read-Value 'reasoning' $cfg.reasoning '思考模式 reasoning (on/off/auto; off=写作直出正文)'
    $cfg.reasoning_effort = Read-Value 'reasoning_effort' $cfg.reasoning_effort '思考强度 reasoning_effort (留空/off/low/medium/high/xhigh)'
    $cfg.reasoning_budget = [int](Read-Value 'reasoning_budget' $cfg.reasoning_budget '思考token上限 reasoning_budget (-1=不限, 0=关, 如1024)')
    $cfg.temperature    = [double](Read-Value 'temperature' $cfg.temperature '默认温度 temperature')
    $cfg.top_p          = [double](Read-Value 'top_p' $cfg.top_p '默认top_p')
    $cfg.top_k          = [int](Read-Value 'top_k' $cfg.top_k '默认top_k')
    $cfg.min_p          = [double](Read-Value 'min_p' $cfg.min_p '默认min_p')
    $cfg.repeat_penalty = [double](Read-Value 'repeat_penalty' $cfg.repeat_penalty '重复惩罚 repeat_penalty (建议1.05; >1.1会压坏中文)')
    $cfg.repeat_last_n  = [int](Read-Value 'repeat_last_n' $cfg.repeat_last_n '重复惩罚回看窗口 repeat_last_n')
    $cfg.dry_multiplier = [double](Read-Value 'dry_multiplier' $cfg.dry_multiplier 'DRY抗复读强度 dry_multiplier (0=关闭, 建议0.8)')
    $cfg.xtc_probability = [double](Read-Value 'xtc_probability' $cfg.xtc_probability 'XTC抗烂梗概率 xtc_probability (0=关闭, 建议0.5)')
    $cfg.max_tokens     = [int](Read-Value 'max_tokens' $cfg.max_tokens '默认最大生成token数')
    Save-Config $cfg
    Write-Host "  提示: 部分参数(端口/后端/上下文等)需重启服务才生效。" -ForegroundColor Yellow
}

# ---------------- 功能: 对话测试 ----------------
function Invoke-ChatTest {
    $cfg = Get-Config
    if (-not (Test-ServerHealth $cfg)) { Write-Host "  服务未运行，请先启动。" -ForegroundColor Red; return }
    $question = Read-Host "  请输入问题"
    if ([string]::IsNullOrWhiteSpace($question)) { $question = '用一句话介绍你自己。' }
    $body = @{
        model       = $cfg.alias
        messages    = @(@{ role = 'user'; content = $question })
        temperature = $cfg.temperature
        top_p       = $cfg.top_p
        top_k       = $cfg.top_k
        min_p       = $cfg.min_p
        repeat_penalty = $cfg.repeat_penalty
        max_tokens  = $cfg.max_tokens
    } | ConvertTo-Json -Depth 5
    $bytes = [System.Text.Encoding]::UTF8.GetBytes($body)
    Write-Host "  生成中..." -ForegroundColor DarkGray
    $r = Invoke-WebRequest -Uri "http://$($cfg.host):$($cfg.port)/v1/chat/completions" -Method Post `
        -ContentType 'application/json; charset=utf-8' -Body $bytes -UseBasicParsing -TimeoutSec 1800
    $j = $r.Content | ConvertFrom-Json
    if ($j.choices[0].message.reasoning_content) {
        Write-Host "  [思考] $($j.choices[0].message.reasoning_content)" -ForegroundColor DarkGray
    }
    Write-Host ""
    Write-Host "  [回答] $($j.choices[0].message.content)" -ForegroundColor Green
    Write-Host "  [速度] 生成 $([math]::Round($j.timings.predicted_per_second,1)) t/s | 提示 $([math]::Round($j.timings.prompt_per_second,1)) t/s" -ForegroundColor Cyan
}

# ---------------- 功能: 一键测速 ----------------
function Invoke-Benchmark {
    $cfg = Get-Config
    if (-not (Test-ServerHealth $cfg)) { Write-Host "  服务未运行，请先启动。" -ForegroundColor Red; return }
    Write-Host "  正在测速 (生成128个token)..." -ForegroundColor DarkGray
    $body = @{
        model = $cfg.alias
        messages = @(@{ role = 'user'; content = '请详细介绍一下人工智能的发展历史。' })
        max_tokens = 128
        temperature = 0.7
    } | ConvertTo-Json -Depth 5
    $bytes = [System.Text.Encoding]::UTF8.GetBytes($body)
    $t0 = Get-Date
    $r = Invoke-WebRequest -Uri "http://$($cfg.host):$($cfg.port)/v1/chat/completions" -Method Post `
        -ContentType 'application/json; charset=utf-8' -Body $bytes -UseBasicParsing -TimeoutSec 600
    $j = $r.Content | ConvertFrom-Json
    Write-Host ""
    Write-Host "  ======== 测速结果 ========" -ForegroundColor Cyan
    Write-Host "  生成速度: $([math]::Round($j.timings.predicted_per_second,1)) token/s ($($j.timings.predicted_n) tokens)"
    Write-Host "  提示处理: $([math]::Round($j.timings.prompt_per_second,1)) token/s ($($j.timings.prompt_n) tokens)"
    if ($j.timings.draft_n -gt 0) {
        $acc = [math]::Round(100.0 * $j.timings.draft_n_accepted / $j.timings.draft_n, 1)
        Write-Host "  MTP投机: 接受 $($j.timings.draft_n_accepted) / $($j.timings.draft_n) (${acc}%)"
    }
    Write-Host "  总耗时: $([math]::Round(((Get-Date) - $t0).TotalSeconds,1)) 秒"
    Write-Host "  (调参建议: 改immediate_cl开关/flash_attn后重启测速对比)" -ForegroundColor DarkGray
}

# ---------------- 功能: 查看日志 ----------------
function Show-Log {
    if (-not (Test-Path -LiteralPath $Script:LogFile)) { Write-Host "  暂无日志。" -ForegroundColor Yellow; return }
    Write-Host "  ======== 服务日志 (最后30行) ========" -ForegroundColor Cyan
    Get-Content -LiteralPath $Script:LogFile -Tail 30 -Encoding UTF8 | ForEach-Object { Write-Host "  $_" }
}

# ---------------- 功能: 查看显卡设备 ----------------
function Show-Devices {
    $cfg = Get-Config
    $runtime = Get-RuntimeDir $cfg
    $devExe = Join-Path $runtime 'sycl-ls.exe'
    if ($cfg.backend -eq 'sycl' -and (Test-Path $devExe)) {
        Write-Host "  ======== SYCL 设备 (sycl-ls) ========" -ForegroundColor Cyan
        & $devExe 2>&1 | ForEach-Object { Write-Host "  $_" }
    }
    $cliExe = Join-Path $runtime 'llama-cli.exe'
    if (Test-Path $cliExe) {
        Write-Host "  ======== llama.cpp 可见设备 ($($cfg.backend)) ========" -ForegroundColor Cyan
        & $cliExe --list-devices 2>&1 | ForEach-Object { Write-Host "  $_" }
    }
}

# ---------------- 功能: 打开网页界面 ----------------
function Open-WebUI {
    $cfg = Get-Config
    $url = "http://$($cfg.host):$($cfg.port)/"
    Write-Host "  网页界面地址: $url" -ForegroundColor Cyan
    if (Test-ServerHealth $cfg) {
        Write-Host "  服务状态: 就绪 ✓" -ForegroundColor Green
    } else {
        Write-Host "  [提示] 服务未就绪，页面上会显示连接失败 —— 请先用菜单 1) 启动服务" -ForegroundColor Yellow
    }
    # 依次尝试三种方式打开默认浏览器(URL 关联损坏时前一种会静默失败)
    $opened = $false
    try { Start-Process $url -ErrorAction Stop; $opened = $true } catch { }
    if (-not $opened) { try { Start-Process 'explorer.exe' -ArgumentList $url -ErrorAction Stop; $opened = $true } catch { } }
    if (-not $opened) { try { Start-Process 'cmd.exe' -ArgumentList "/c start `"`" `"$url`"" -WindowStyle Hidden -ErrorAction Stop; $opened = $true } catch { } }
    if ($opened) {
        Write-Host "  已请求系统用默认浏览器打开" -ForegroundColor Green
    } else {
        Write-Host "  [失败] 无法自动调起浏览器(可能是默认浏览器关联损坏)" -ForegroundColor Yellow
        Write-Host "         请手动复制下面的地址，粘贴到浏览器地址栏:" -ForegroundColor Yellow
    }
    Write-Host "  >>> $url" -ForegroundColor Cyan
}

# ---------------- 功能: API 接口文档 ----------------
function Show-ApiDocs {
$docs = @'

  =================================================================
   llama-server (b13024) API 接口完整说明
   服务地址默认: http://127.0.0.1:8080
   若设置了 api_key，所有请求需带请求头:
     Authorization: Bearer <你的API密钥>
  =================================================================

  【一、管理与状态接口】
   GET  /                  网页聊天界面(浏览器直接打开)
   GET  /health            健康检查; 就绪返回 {"status":"ok"}
                           参数 max_parallel_n=N 检查是否有N个空闲槽位
   GET  /props             服务属性(模型路径、默认生成参数等)
   GET  /slots             所有请求槽位状态(busy/idle、当前任务)
   POST /slots/{id}?action=stop   强制中断指定槽位的生成
   GET  /metrics           Prometheus 监控指标
   GET  /v1/models         OpenAI 模型列表(本服务只有一个模型)

  【二、对话接口 /v1/chat/completions】(OpenAI 兼容, 推荐)
   请求体(JSON):
     model             模型名(用配置里的alias即可)
     messages          消息数组 [{role: system|user|assistant|tool, content: "..."}]
     max_tokens        最大生成长度(默认512)
     stream            true=流式返回(SSE), false=一次性返回
     temperature       温度 0-2, 越高越发散(默认0.7)
     top_p             核采样 0-1 (默认0.9)
     top_k             前K采样 0-100 (默认40)
     min_p             最小概率阈值 0-1 (默认0)
     repeat_penalty    重复惩罚 1.0=关闭 (默认1.1)
     presence_penalty  在场惩罚 -2~2
     frequency_penalty 频率惩罚 -2~2
     seed              随机种子(-1=随机); 固定可复现
     stop              停止词数组 ["<|eot|>"]
     response_format   {type:"json_object"} 或 {type:"json_schema", json_schema:{...}} 强制JSON输出
     logit_bias        词元偏置 {"1234": -100} 禁用/鼓励某些词
     reasoning_format  思考内容呈现方式 (deepseek|raw|none)
     chat_template     自定义Jinja聊天模板(覆盖模型内置)
     tools / tool_choice  函数调用定义(需 --jinja)
     top_logprobs      返回候选词概率(0-20)
   响应: OpenAI格式, choices[0].message.content 为回答,
         可能另有 reasoning_content 为思考过程(可忽略);
         timings 字段含 prompt_per_second / predicted_per_second 速度

  【三、补全接口 /v1/completions】(OpenAI 兼容)
     model, prompt(字符串或词元数组), max_tokens, stream,
     temperature, top_p, top_k, min_p, repeat_penalty, seed, stop,
     suffix(FIM补全), echo(是否回显prompt), logprobs

  【四、原生补全接口 /completion】(llama.cpp专有, 参数更全)
     prompt            提示词(字符串或词元数组)
     n_predict         生成长度(-1=到停止词)
     n_keep            保留的提示词token数(不被重复惩罚)
     samplers          采样器顺序, 如 "top_k;top_p;temperature"
     dynatemp_range / dynatemp_exponent   动态温度范围/指数
     smoothing_factor  平滑因子
     xtc_probability / xtc_threshold      XTC采样
     top_n_sigma       Top-n-sigma 采样
     mirostat / mirostat_tau / mirostat_eta  Mirostat 自适应采样(0/1/2)
     repeat_last_n     重复惩罚回看窗口(默认64)
     ignore_eos        忽略结束符强制生成
     grammar           GBNF语法约束字符串
     json_schema       JSON Schema约束
     cache_prompt      复用提示词缓存(加速多轮)
     timings_per_token 逐token计时(SSE事件)
     image_data        图片(多模态, [{data:"base64", id:1}])
     response_fields   自定义返回字段

  【五、嵌入与工具接口】
   POST /v1/embeddings   OpenAI嵌入 {model, input: "文本或数组", encoding_format}
   POST /embedding       原生嵌入 {content: "..."}
   POST /tokenize        {content, add_special, with_pieces} 文本转词元
   POST /detokenize      {tokens: [...]} 词元转文本
   POST /infill          代码补全(FIM) {input_prefix, input_suffix, input_extra}

  【六、多模态(该模型支持图片输入)】
   chat消息中 content 用数组:
     [{"type":"text","text":"描述这张图"},
      {"type":"image_url","image_url":{"url":"data:image/png;base64,..."}}]
   或 /completion 的 image_data: [{"data": "<base64>", "id": 1}]
   配套 mmproj 文件需与模型放在同目录并在启动时用 --mmproj 指定

  【七、客户端推荐】
   Open WebUI / Cherry Studio / NextChat / LangChain / LlamaIndex
   只需填: API地址 http://127.0.0.1:8080/v1, 模型名 <alias>, 密钥 <api_key或留空>
'@
    Write-Host $docs
}

# ---------------- 菜单 ----------------
function Show-Menu {
    $cfg = Get-Config
    Write-Host ""
    Write-Host "  ╔══════════════════════════════════════════════════╗" -ForegroundColor Cyan
    Write-Host "  ║   本地大模型管理 - Qwen4-35B-A3B Uncensored      ║" -ForegroundColor Cyan
    Write-Host "  ║   Intel Arc A770 | llama.cpp b13024 ($($cfg.backend.PadRight(6)))     ║" -ForegroundColor Cyan
    Write-Host "  ╚══════════════════════════════════════════════════╝" -ForegroundColor Cyan
    $running = Get-ServerPid
    $health = Test-ServerHealth $cfg
    $state = if ($health) { "运行中 http://$($cfg.host):$($cfg.port)/" } elseif ($running) { "加载中 (PID $running)" } else { "未运行" }
    Write-Host "  当前服务状态: $state" -ForegroundColor $(if ($health) { 'Green' } else { 'Yellow' })
    Write-Host ""
    Write-Host "   1) 启动服务 (API + 网页界面)"
    Write-Host "   2) 停止服务"
    Write-Host "   3) 查看状态"
    Write-Host "   4) 参数调整 (显卡/上下文/端口/采样等)"
    Write-Host "   5) 对话测试"
    Write-Host "   6) 一键测速"
    Write-Host "   7) 打开网页界面"
    Write-Host "   8) API 接口完整文档"
    Write-Host "   9) 查看服务日志"
    Write-Host "   0) 查看显卡设备"
    Write-Host "   Q) 退出"
    Write-Host ""
}

# ---------------- 自我重载: 脚本文件更新后无需手动 Q 重开菜单 ----------------
$Script:ScriptPath = $PSCommandPath
$Script:SelfStamp  = $null
function Get-ScriptStamp {
    $f = Get-Item $Script:ScriptPath -ErrorAction SilentlyContinue
    if (-not $f) { return '' }
    return "$($f.LastWriteTimeUtc.Ticks)|$($f.Length)"
}
function Test-ScriptUpdated {
    if (-not $Script:SelfStamp) { $Script:SelfStamp = Get-ScriptStamp; return $false }
    return ((Get-ScriptStamp) -ne $Script:SelfStamp)
}

# ---------------- 入口 ----------------
# 被"."点源(即自我重载)时只重定义函数, 不执行调度 —— 否则会无限递归
if ($MyInvocation.InvocationName -eq '.') { return }

switch ($Action.ToLower()) {
    'start'   { Start-Server }
    'stop'    { Stop-Server }
    'status'  { Show-Status }
    'params'  { Set-Parameters }
    'test'    { Invoke-ChatTest }
    'speed'   { Invoke-Benchmark }
    'docs'    { Show-ApiDocs }
    'log'     { Show-Log }
    'devices' { Show-Devices }
    'web'     { Open-WebUI }
    default {
        while ($true) {
            # 每次回到菜单前检查脚本是否被更新过 —— 是则就地重载函数定义
            if (Test-ScriptUpdated) {
                Write-Host ""
                Write-Host "  [重载] 检测到 llm-manager.ps1 已被更新，正在载入最新版本..." -ForegroundColor Yellow
                try {
                    . $Script:ScriptPath
                    $Script:SelfStamp = Get-ScriptStamp
                    Write-Host "  [重载] 完成 ✓ 菜单已是最新代码（本次启动参数请重按 1）" -ForegroundColor Green
                } catch {
                    Write-Host "  [重载] 失败: $($_.Exception.Message) —— 继续使用当前版本，必要时按 Q 重开" -ForegroundColor Yellow
                }
                Start-Sleep -Milliseconds 800
            }
            Show-Menu
            $choice = Read-Host "  请选择功能 (输入数字后回车)"
            switch ($choice.Trim().ToUpper()) {
                '1' { Start-Server }
                '2' { Stop-Server }
                '3' { Show-Status }
                '4' { Set-Parameters }
                '5' { Invoke-ChatTest }
                '6' { Invoke-Benchmark }
                '7' { Open-WebUI }
                '8' { Show-ApiDocs }
                '9' { Show-Log }
                '0' { Show-Devices }
                'Q' { Write-Host "  再见!"; return }
                default { Write-Host "  无效选项，请重新输入。" -ForegroundColor Yellow }
            }
        }
    }
}
