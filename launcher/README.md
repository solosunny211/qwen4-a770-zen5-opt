# LocalLLM All-in-One（Round 8 FINAL 一体化独立版 v3.0）

基于 `F:\LocalLLM` 第八轮最终验证成果（Round 8 FINAL：Intel Arc A770 16GB + Qwen3 / Qwen3.5 / Qwen4 GGUF + `MTP=1` + 双 `Q8_0` KV）构建的**原生 C++20 + Win32 + Direct2D 单文件一体化 EXE**。

- **零外部运行库散落依赖**：内置全部 **32 个** Round 8 FINAL 文件（`llama-server.exe` + 30 个 `.dll` + `rank.csv`，原始 `94.39 MiB` 经 Windows 原生 LZMS 无损压缩至 `27.33 MiB`，最终单文件 EXE 为 **`28.14 MiB`**）。
- **边界说明**：`.gguf` 大模型权重（单个通常 `32–35 GiB`）受 PE 可执行文件体积限制无法塞入 EXE，仍由用户在本机目录选择或通过界面 `+ 导入 .gguf` 加载。
- **独立目录与红线隔离**：本工程完全位于 `F:\LocalLLM\launcher-exe\` 下，未修改 `llama.cpp-src`、`runtime-opt-vulkan`、`models`、`phase4` 或任何 Git 仓库；不包含游戏进程拦截/守卫逻辑，仅防重复启动多个 `llama-server.exe`。

## 核心特性（v3.0）

1. **一体化内嵌与首次自动释放校验**
   - 内嵌载荷以 `RCDATA #201` 存放在 EXE 中，首次启动时通过 `CreateDecompressor(COMPRESS_ALGORITHM_LZMS)` 释放到 `%LOCALAPPDATA%\LocalLLM-Launcher\bundle\<bundle_id>\`（若该目录不可写则自动回退到 `%TEMP%\LocalLLM-Launcher\bundle\<bundle_id>\`）。
   - 自动校验压缩包整体 SHA-256 与每个文件 SHA-256，校验通过写入 `.ready` 标记；后续启动直接走缓存（约 `70 ms` 完成预检）。
   - 如需临时指定外部运行库目录，仍可在 `运行参数` 或 CLI `--runtime <dir>` 覆盖，优先级：`--runtime` / 手动配置 > 同级 `runtime\` > **内置一体包** > Round 8 外部目录。

2. **现代 Apple 风格界面与零掉帧渲染**
   - 软件光栅化 Direct2D + DirectWrite（**`0 MiB` 独立显存占用**、`0%` GPU 算力占用），原生 Per-Monitor V2 DPI 自适应（已于 `120 DPI` / `125%` 实际桌面缩放验收）。
   - **真脏矩形局部重绘（防掉帧优化）**：
     - 悬停（`WM_MOUSEMOVE`）、离开、按下仅重绘单个按钮区域，绝不触发整窗重绘；
     - 滑块/开关动画（`WM_TIMER`）走 `anim_only` 极速路径，跳过侧边栏、标题栏、卡片阴影、终端文字与命中表重建；
     - 切换模式或 CPU 预留核数时，DXGI/磁盘预检延后至动画结束后异步执行，彻底消除点击卡顿与掉帧；
     - 日志流仅脏绘终端卡片区域。
   - 实测 GUI 空闲资源：`Private ≈ 30.06 MiB`、`Working Set ≈ 48.30 MiB`、`CPU` 启动预检总耗时约 `109 ms`。

3. **完整可见的 API 接入信息与 Agent 推荐参数**
   - `概览与启动` 页直接常驻显示 **`Base URL` / `Model ID` / `API Key` (`sk-local`)**，均为原生只读可框选 `EDIT` 文本框，支持鼠标选中 `Ctrl+C`、单项一键复制、`复制全部` 及直达 `Agent 参数 →`。
   - 新增独立 **`API 与接入`** 页面：
     - 完整凭据 2×2 卡片（`Base URL`、`Model ID`、`API Key`、`Chat 端点`）；
     - 双栏推荐参数卡片（`编码 / Agent 工具调用（推荐）` 与 `通用对话 / 长文本写作`），参数与当前 `ctx_size` / `reasoning` 实时同步，附 `--jinja`、`--parallel 1`、`parallel_tool_calls: false` 等关键说明；
     - 深色可框选模板区，一键切换 `OpenAI JSON` | `curl 测试` | `Python SDK` 并复制模板。

4. **动态 CPU 亲和性与完整生命周期托管**
   - 通过 `GetLogicalProcessorInformationEx` 动态识别任意主机物理核/SMT 拓扑，按“桌面预留线程数（`0 / 1 / 2 推荐 / 4`，默认 `2`，CLI `--reserve-cpus 0..8`）”动态计算推理掩码与线程数（在 8C/16T 的 Ryzen 7 9700X 上默认推理 `14T / 0x3fff`，预留最后 2 线程 `14,15` 给桌面；换到 6C/12T 或 12C/24T 会自动重算，无写死核号）。
   - `Job Object (KILL_ON_JOB_CLOSE)` 强绑定子进程，启动器退出绝不残留占卡进程；就绪后自动调用 `K32EmptyWorkingSet` 修剪 mmap 工作集释放物理内存。

## 运行模式说明

| 界面名称 | CLI `--preset` | 策略说明 |
|---|---|---|
| 文字对话优先 | `text` | 视觉投影留在 CPU（`--no-mmproj-offload`），为 35B MoE 专家缓存腾出 `3768 MiB` 显存；纯文字生成最快，仍支持慢速识图 |
| 图片/多模态优先 | `vision` | 视觉投影放上 GPU 加速识图，MoE 专家缓存自动降为 `3000 MiB` |
| 其他模型兼容 | `auto` | 自动关闭专属 `rank.csv` 与 `--n-cpu-moe 30`，保留底层 Vulkan 优化；适合 Qwen3 / Dense 或其他非 OpenUncensored 35B 模型 |

## 目录结构

```text
F:\LocalLLM\launcher-exe\
├── LocalLLM-Launcher.exe   # 最终单文件一体化程序（28.14 MiB，直接复制这一份即可）
├── build.cmd               # 一键编译（打包 LZMS 载荷 + 编译 EXE + 运行 63+21 项测试）
├── package.cmd             # 生成独立分发包 dist\LocalLLM-Launcher\
├── tools\
│   └── pack_payload.cpp    # 将 31 个运行库文件 + rank.csv 打包并 LZMS 压缩
├── res\
│   ├── app.ico             # 多分辨率高清图标（16..256px）
│   ├── app.manifest        # Per-Monitor V2 DPI / UTF-8 / LongPath
│   └── app.rc              # 资源脚本（含 RCDATA #201 内嵌载荷与 v3.0 版本信息）
├── src\                    # 原生 C++20 源码（bundle/config/sysinfo/launch_plan/server_host/gui/main）
└── tests\                  # 核心单元测试（63 项）+ Mock 服务 E2E 生命周期测试（21 项）
```

## 构建与常用命令

```cmd
:: 常规构建并运行全部单元与端到端测试（复用已生成的 build\payload.pak）
build.cmd

:: 若运行库或 rank.csv 有更新，重新打包内嵌载荷并完整构建
build.cmd repack

:: 生成独立分发目录（仅含 LocalLLM-Launcher.exe 与 README.md，无外部 runtime\）
package.cmd
```

CLI 参数（可配合 `--dry-run --json` 验证而不启动模型）：

```cmd
LocalLLM-Launcher.exe --dry-run
LocalLLM-Launcher.exe --dry-run --preset vision --reserve-cpus 2 --json
LocalLLM-Launcher.exe --headless --port 8080
LocalLLM-Launcher.exe --help
```

## 已验证哈希清单（Round 8 FINAL 内嵌载荷）

- `ggml-base.dll`: `45dcdabbd530ac10d8f656b80d643d9a578321819941c80c0a29a0294f0d7bbd`
- `ggml-vulkan.dll`: `f8ff77b82a3fa7a858a7329d10017f5fa3f05c0be76301613c35e8c230a7ee01`
- `llama-server.exe`: `0a354d21b0fe7077695ce5d23e1cca0a90db6022e5c4e9446c52eb1558363c7f`
- `ggml-cpu-zen4.dll`: `3f1625d629abaedcddbbd9eee140c1a57f32a7896c85c464bfcf5c9f6da35ea3`
- `rank.csv`: `cb05f0eddf3ef295abc6e7a152b2fc88c38ea41d5d13b0bd87973d7a2ea8755e`
