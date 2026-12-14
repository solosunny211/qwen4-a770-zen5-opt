# 在 Windows 上部署 Qwen4 预编译包

使用 Windows x64、Windows PowerShell 5.1、可用的 Vulkan 驱动和 x64 Visual C++ 运行库。脚本无需 Python、Node.js、CMake、Vulkan SDK 或 oneAPI。推荐本仓测过的 Qwen4-35B-A3B Q4_K_M，带内置 MTP 头。其他模型的专家层数、显存需求和 MTP 支持可能不同。

## 直接复制给豆包、DeepSeek、Trae 或 Cursor

```text
请在这个仓库根目录读 AGENTS.md，按其中的四步在 Windows 本地部署。
使用官方 llama.cpp b13024 Windows Vulkan x64 和本仓对应 Release 的预编译 ZIP。
不要编译 C++，不要无参运行 llm-manager.bat 或 llm-manager.ps1，不要替换其他目录中的运行时。
请用 64 位 Windows PowerShell 5.1 调 scripts/deploy-agent.ps1，所有动作加 -Json。
先 probe，告诉我 CPU 命中的 DLL、显卡型号、专用显存、驱动和内存降级提示。
主 GGUF 在 models 里。若有多个候选，先让我指定。默认纯文本，只有我给出配套 mmproj 才启用视觉。
优先使用我提供的官方 ZIP 或原版文件夹。缺少时使用 -AutoDownload 获取官方包。
从本仓 Release 获取匹配的预编译 ZIP。缺包或校验失败时停下并告诉我缺什么，不要跳过校验。
setup 成功后，用 llm-manager.ps1 -Action start 启动，再 verify。保留原版 DLL 备份。
请只监听本机，不开 MCP 和代理。若返回 34，可再执行一次 verify -AutoTune，禁止无限调参。
最后给我实际加载的 CPU DLL、Vulkan 设备、短测 pp/tg、专用和共享显存、配置路径、API 地址和回滚命令。
失败请按 AGENTS.md 的错误码处理，说明失败步骤和原因，不要声称部署完成。
```

## 准备两个包和模型

1. 从[本仓 Releases](https://github.com/solosunny211/qwen4-a770-zen5-opt/releases)下载 `qwen4-a770-zen5-opt-b13024-win64-prebuilt.zip`，保留原名，放在仓库根目录。若对应版本还未发布，请使用维护者提供的同版 ZIP，或等待发布。
2. 官方包可用 `-AutoDownload` 获取，也可提前下载[官方 Windows Vulkan x64 b13024 ZIP](https://github.com/ggml-org/llama.cpp/releases/download/b13024/llama-b13024-bin-win-vulkan-x64.zip)。不要用其他构建号、CPU、SYCL、CUDA 或 ARM64 包。
3. 把主模型放进仓库下的 `models\`，也可传绝对路径。扫描只检查该目录下的 GGUF，会排除常见视觉投影器和多分片模型的后续分片。扫描结果须唯一。投影器单独指定。

本版预编译 ZIP 共 18,652,002 字节。用 `Get-FileHash -Algorithm SHA256 .\qwen4-a770-zen5-opt-b13024-win64-prebuilt.zip` 核对整包，预期值为 `3A44DF2A0B084DDEBC21490807050DCDF6EF2D02BEF0E1880744AD6D6AC104EB`。

## 四步命令

在仓库根目录逐条执行。每次检查退出码 `$LASTEXITCODE` 和 JSON 的 `ok` 字段。错误处理见 [AGENTS.md](AGENTS.md)。

```powershell
$ps = @('-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-File')
$agent = '.\scripts\deploy-agent.ps1'
$manager = '.\scripts\llm-manager.ps1'
$pkg = '.\qwen4-a770-zen5-opt-b13024-win64-prebuilt.zip'

powershell.exe @ps $agent -Action probe -Json
powershell.exe @ps $agent -Action setup -AutoDownload -PrebuiltZip $pkg -Json
powershell.exe @ps $manager -Action start
powershell.exe @ps $agent -Action verify -Json
```

已有官方 ZIP 或解压目录时，用下列任意一条替换上面的 `setup`。示例里的模型和投影器路径请换成自己的文件。相对路径以仓库根目录为准。

```powershell
powershell.exe @ps $agent -Action setup -OfficialZip .\llama-b13024-bin-win-vulkan-x64.zip -PrebuiltZip $pkg -ModelPath 'D:\Models\model.gguf' -Json
powershell.exe @ps $agent -Action setup -OfficialRuntimeDir .\official -PrebuiltZip $pkg -ModelPath 'D:\Models\model.gguf' -MmprojPath 'D:\Models\mmproj.gguf' -Json
```

- `probe` 只读。加 `-MmprojPath` 可以预览视觉档。它读取 CPUID、XGETBV、物理核心拓扑和驱动显存容量。线程数按高性能物理核数限制在 6 至 12；`<=12` 核同构全大核 CPU 默认留空 `cpu_mask`（由 Windows 动态避让 0 号核显卡提交中断以发挥 `GPU//CPU` 异步重叠满血吞吐），大小核异构或 `>12` 核多 CCD / 至强处理器自动按第 0 处理器组高性能物理核生成单线程掩码。
- `setup` 先核对 b13024 文件指纹、预编译包内 `SHA256SUMS.txt` 的固定指纹及 11 个 DLL 的 SHA-256。在仓库根目录创建 `runtime-opt-vulkan\`、`backup-stock\` 和 `config.json`。原版来源目录只读，重复执行会保留已验证的备份。已有配置的上一版保存在 `config.json.previous`。重配前先停止服务。
- `start` 在 `127.0.0.1:8080` 启动，日志写到根目录 `server.log`。OpenAI 兼容地址为 `http://127.0.0.1:8080/v1`，默认模型别名为 `qwen4-35b-a3b-uncensored`。预编译 ZIP 本身不含可执行文件或模型。
- `verify` 检查本仓进程、监听端口和 `/health`，从日志确认实际使用的 Vulkan 设备，交叉检查进程加载的 CPU DLL。若日志漏掉早期后端行，`cpu_evidence` 会说明采用进程模块。每次尝试先跑一遍同轨迹 32 token 预热请求完成 `mmap` 惰性专家与 PLE 权重页换入（记录于 `warmup_speed`），再重新从头计算（`cache_prompt=false`）测量零缺页热态短测速度（记录于 `speed` 的 `pp_tok_s` 和 `tg_tok_s`）。短测不能直接等同长文多题基准。

## CPU 如何选 DLL

以下变体名均对应 `ggml-cpu-<变体名>.dll`。基础条件包括 AVX2、FMA、F16C、BMI、AVX-512 F/CD/BW/DQ/VL 和系统启用的寄存器状态。按实际指令集和操作系统状态取最高可用分，厂商和型号只作参考。

| 变体 | 分数 | 基础条件外还需 | 常见处理器 |
|---|---:|---|---|
| sapphirerapids | 4032 | VNNI、VBMI、BF16、AMX-TILE、AMX-INT8，系统允许 Tile 状态 | 支持这些能力的 Xeon W、Sapphire / Emerald / Granite Rapids |
| zen4 | 1984 | VNNI、VBMI、BF16 | Zen 4 双泵、Zen 5 全宽，以及同能力的 Intel CPU |
| cooperlake | 1728 | VNNI、BF16 | Cooper Lake |
| icelake | 1472 | VNNI、VBMI | Ice Lake、Tiger Lake、Rocket Lake，包括 11700K / 11900K |
| cascadelake | 1216 | VNNI | Cascade Lake、Cascade Lake-X，包括 10900X / 10980XE |
| cannonlake | 448 | VBMI | Cannon Lake |
| skylakex | 192 | 无 | Skylake-X、Skylake-SP，包括 7820X 至 9980XE |

评分入口在 OSXSAVE 允许时才读取 XCR0。YMM 需要 `0x6`，ZMM 和掩码需要 `0xE6`，AMX 另需 `0x60000`。不满足的优化 DLL 返回 0。Skylake-X 和 Cannon Lake 在 Q4_K / Q6_K 点积中用相邻乘加实现多列计算，8×16 VNNI 微核仍只在 VNNI 机器启用。

**没有可用 AVX-512 时保留官方回退。** 支持 AVX-VNNI 的常见机器选官方 `alderlake`，常见 AVX2 机器选 `haswell`，更早的 CPU 按能力继续回退。不要删除官方低阶 DLL。虚拟机若暴露 AVX 却未提供 YMM 状态，部署器会阻止启动旧版 AVX 后端，请先纠正虚拟机配置。缺少 `VCOMP140.dll` 或 `VCRUNTIME140.dll` 时修复 Microsoft Visual C++ x64 运行库。

## 显存和内存速查

`ncmoe` 表示留在 CPU 的专家层数。下表是该模型的起始参数。显存不足时优先增加这个数字。只有 Intel `8086:56a0` 的 A770 16GB 且驱动至少 `32.0.101.9150` 才开启专属 XMX 双队列。其他显卡使用通用多列、Q8_0 和 GPU/CPU 异步重叠路径。

| 条件 | 纯文本 / 视觉 ncmoe | ctx | K / V |
|---|---|---:|---|
| A770 16GB，系统内存至少 28 GiB | 21 / 23 | 131072 | q8_0 / q8_0 |
| 其他 15 至不足 24 GiB | 21 / 23 | 131072 | q8_0 / q8_0 |
| 24 GiB 及以上 | 4 / 6，28 GiB 起 0 / 0 | 131072 | q8_0 / q8_0 |
| 11 至不足 15 GiB | 12 GiB 选 29 / 31，低于 12 选 31 / 31 | 65536 | q8_0 / q8_0 |
| 8 至不足 11 GiB | 纯文本 37、36 或 34，视觉 37 | 32768 | q4_0 / q4_0 |
| 不足 8 GiB 或识别为核显 | `--cpu-moe`，其余层仍需可用 Vulkan 设备 | 32768 | q4_0 / q4_0 |
| **系统总内存不足 28 GiB，覆盖上面各档** | **采用相应纯文本档，禁用视觉** | **32768** | **q4_0 / q4_0** |

默认开启一步 MTP、草稿 ubatch 256、256 MiB 显存切片、`GGML_VK_ENABLE_MEMORY_PRIORITY=1` 和就绪后收缩工作集。低内存时检查 `low_ram_warning`。若 `vram_source` 为 `WMI_32bit_lower_bound`，只能读到显存下界，会采用保守档。小显存和低内存两项叠加时仍可能无法装入模型。

## 显存压力、安全模式和回滚

进程共享显存包含正常的主机缓冲（131K + 视觉 + 日常桌面下常见 750–1450 MiB；真实逐出通常冲至 1900–2600+ MiB）。短测后达到 1536 MiB 或比请求前增加至少 512 MiB 时，脚本以 `possible_eviction=true` 标注疑似显存压力。该指标不能单独证明发生 WDDM 逐出。先关闭占显存的应用并查看前后采样。明确需要自动重试时执行下列命令。

```powershell
powershell.exe @ps $agent -Action verify -AutoTune -Json
```

每次将 `ncmoe` 增加 2 并重启本仓服务，最多重试 3 次，不超过 40 层。全 CPU 专家档不再增加。重启失败会恢复上一档设置并停服。计数器不可读时不自动调整。

按需选择一条维护命令。安全模式写入配置，关闭 `GGML_VK_A770_XMX`、`GGML_VK_A770_XE_FA`、`GGML_SCHED_OVERLAP_GPU_CPU` 及对应的共享专家重叠开关。服务正在运行时会重启。回滚先校验备份，再停服还原 11 个原版 DLL，保留模型和配置。恢复优化时重新执行第 2 至 4 步。

```powershell
powershell.exe @ps $agent -Action safe-mode -Json
powershell.exe @ps $manager -Action stop
powershell.exe @ps $agent -Action rollback -Json
```
