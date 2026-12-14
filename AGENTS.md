99% 的 Windows 用户严禁从头编译 C++ 源码，直接用官方 `llama.cpp b13024` Vulkan x64 包、本仓 Release 预编译 ZIP 和 `scripts/deploy-agent.ps1`。

# Windows Agent 部署协议

严禁无参运行交互式 `llm-manager.bat` 或 `llm-manager.ps1`。不要改源码、套补丁、替用户下载模型或开启 MCP、代理、外网监听。
在仓库根目录打开 **64 位 Windows PowerShell 5.1**。使用同一个会话，逐步执行。任一步失败就停在该步，按下表处理。
把本仓 [Release](https://github.com/solosunny211/qwen4-a770-zen5-opt/releases) 的预编译 ZIP 放在根目录，主 GGUF 放在 `models\`。详细选项见 [AGENT_DEPLOY.md](AGENT_DEPLOY.md)。

## 1. 探测硬件

```powershell
$ps = @('-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-File')
$agent = '.\scripts\deploy-agent.ps1'
$manager = '.\scripts\llm-manager.ps1'
$pkg = '.\qwen4-a770-zen5-opt-b13024-win64-prebuilt.zip'
powershell.exe @ps $agent -Action probe -Json
```

检查 `ok`、`result.cpu.expected_dll`、`result.gpu`、`result.low_ram_warning`。低内存时接受降级。不要手填其他机器的核掩码。

## 2. 校验、备份并生成配置

```powershell
powershell.exe @ps $agent -Action setup -AutoDownload -PrebuiltZip $pkg -Json
```

`-AutoDownload` 只获取官方运行时。离线时把这个开关替换成 `-OfficialZip .\llama-b13024-bin-win-vulkan-x64.zip` 或 `-OfficialRuntimeDir .\official`，三选一。
模型不在默认目录时加 `-ModelPath 'D:\Models\model.gguf'`。视觉另加 `-MmprojPath 'D:\Models\mmproj.gguf'`。仅在 `ok=true` 且 `verified_dlls=11` 后继续。

## 3. 启动本机服务

```powershell
powershell.exe @ps $manager -Action start
```

## 4. 验证实际后端和速度

```powershell
powershell.exe @ps $agent -Action verify -Json
```

仅在 `ok=true` 时报告成功。记录 CPU DLL、Vulkan 名称、`pp_tok_s`、`tg_tok_s`、专用和共享显存、降级项。默认 API 为 `http://127.0.0.1:8080/v1`。

## 错误码与修复命令

以下命令沿用第 1 步变量。把示例模型路径换成实际文件。每次只处理当前错误，禁止无限重试。

| code | 处理方法 | 命令 |
|---|---|---|
| 10 | 回到原生 x64 PowerShell。若虚拟机暴露 AVX 却无 YMM，先修复虚拟机的 CPU 状态支持。 | `powershell.exe @ps $agent -Action probe -Json` |
| 11 | 检查显卡和系统内存是否可读，恢复设备驱动或 CIM 后重跑第 1 步。 | `Get-CimInstance Win32_VideoController` |
| 20 | 明确指定唯一的主 GGUF，去掉无效的视觉参数。 | `powershell.exe @ps $agent -Action setup -AutoDownload -PrebuiltZip $pkg -ModelPath 'D:\Models\model.gguf' -Json` |
| 21 | 换用未覆盖的官方 b13024 包。 | `powershell.exe @ps $agent -Action setup -AutoDownload -PrebuiltZip $pkg -Json` |
| 22 | 重新取得与脚本匹配的 Release ZIP，严禁跳过 SHA-256 校验。 | `(Get-FileHash -Algorithm SHA256 $pkg).Hash -eq '3A44DF2A0B084DDEBC21490807050DCDF6EF2D02BEF0E1880744AD6D6AC104EB'`，仅为 True 时重跑第 2 步 |
| 23 | 停止本仓服务、释放 DLL 文件占用。 | `powershell.exe @ps $manager -Action stop`，再执行失败步骤 |
| 24 | 官方下载失败，改用已下载的官方 ZIP。 | `powershell.exe @ps $agent -Action setup -OfficialZip .\llama-b13024-bin-win-vulkan-x64.zip -PrebuiltZip $pkg -Json` |
| 25 | 检查 Vulkan 驱动和 x64 VC++ 运行库，确保选定显卡可见。 | `powershell.exe @ps $agent -Action probe -Json`，修复后重跑第 2 步 |
| 26 | 配置丢失或不属于本仓。保留原文件后重新生成。 | `powershell.exe @ps $agent -Action setup -AutoDownload -PrebuiltZip $pkg -Json` |
| 30 | 查看启动日志，确认端口未被占用后重做第 3 步。 | `Get-Content .\server.log -Tail 40` |
| 31 | 检查实际加载记录，停服后按第 2 至 4 步恢复完整配套包。 | `Select-String -Path .\server.log -Pattern 'using device','loaded CPU','A770 XMX'` |
| 32 | 切换安全模式，若服务已停止则先启动，再验证。 | `powershell.exe @ps $agent -Action safe-mode -Json` |
| 33 | 检查 WDDM 计数器，无法读取时禁止自动调参。 | `Get-CimInstance Win32_PerfFormattedData_GPUPerformanceCounters_GPUProcessMemory` |
| 34 | 关闭其他占显存程序后允许一次有限重试。仍失败则保留样本并停止。 | `powershell.exe @ps $agent -Action verify -AutoTune -Json` |
| 40 | 备份校验失败，禁止强行覆盖。在干净仓库用原包重做第 2 步。 | `Get-ChildItem .\backup-stock -File` |
| 90 | 记录 JSON 的错误行，核对 PowerShell 版本和本仓脚本。 | `$PSVersionTable.PSVersion` |

用户要求还原官方 DLL 时运行 `powershell.exe @ps $agent -Action rollback -Json`。它会停止本仓服务，恢复 11 个 DLL 并保持停服。
