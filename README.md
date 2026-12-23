# Intel Arc A770 16GB + Ryzen 7 9700X (Zen 5) × Qwen4-35B-A3B 深度优化实录（v2.0 · Round 8 FINAL）

> **Windows 懒人一键运行（v2.0 推荐）** · 前往 [Releases](https://github.com/solosunny211/qwen4-a770-zen5-opt/releases) 下载单文件一体化原生程序 **`LocalLLM-Launcher.exe`**（`28.14 MiB`，内置全部 32 个 Round 8 FINAL 运行库与 `rank.csv`，零外部散落依赖，自带 Apple 风格 Direct2D 界面、动态 CPU 亲和性留核、加载后自动修剪内存、一键复制 OpenAI/Agent API 参数）。源码见 [launcher/](launcher/README.md)。
>
> **命令行 / Agent 自动部署** · 如需旧版 PowerShell 自动化部署流程，见 [AGENT_DEPLOY.md](AGENT_DEPLOY.md) 与 [AGENTS.md](AGENTS.md)。

本仓库完整归档了在 **Windows 11 + Intel Arc A770 16GB (`acm-g10` / Xe1, 560 GB/s) + AMD Ryzen 7 9700X (8C/16T Zen 5, 512-bit AVX-512/VNNI) + 32 GB DDR5 + NVMe SSD** 上，针对 **`Qwen4-35B-A3B-Uncensored` (`Q4_K_M`, 40+1 层混合架构 `qwen4exp`, 256 选 8 MoE + 13.43 GiB PLE + 131K 上下文 + `MTP=1` + 双 `Q8_0` KV)** 进行的 **Phase 1–4 全套底层优化（A770 Vulkan Shader 与算子融合、Compute 队列独占、Zen 5 AVX-512 微核、异构 GPU/CPU 异步重叠、显存精算瘦身，以及 Strata SYCL 移植探索）** 的全部源码补丁、原生 Windows 一体化启动器源码、技术报告与原始实测数据。全套优化保持对 **Qwen3 / Qwen3.5 / Qwen4（Dense / MoE、纯文本 / 多模态）通用 GGUF 兼容**。

> **免责与仓库范围**：Git 仓库仅包含源码补丁、原生启动器源码、技术报告、测试脚本、40×256 专家热度画像与原始 CSV/JSON 证据，不包含模型权重（`.gguf`）或预编译二进制文件（预编译 `LocalLLM-Launcher.exe` 与 DLL 包请从 Releases 获取或按脚本自行编译）。

---

## 一、最新终极成果总览（v2.0 · Phase 4 Round 8 FINAL）

统一实测口径：`OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf`、`ctx=131072`、双 `Q8_0` KV、FlashAttention ON、`MTP n_max=1`、视觉模型驻留 CPU（`--no-mmproj-offload`，仍保留识图能力）、9700X 硬锁 14 线程（保留 14/15 核给桌面）、8 题无探针同口径实测：

| 演进阶段 | 解码 `legacy` | 净解码 `decode` | 端到端 `request` | **单窗耗时 `ms/win`** | 独立显存峰值 | 共享显存 | 3D 引擎占比（桌面流畅度） | IGCL 显存总带宽（中位 / 峰值） |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 初始纯文本（1623 专家） | 43.55 tok/s | 43.32 tok/s | 36.58 tok/s | 43.011 ms | 13.417 GiB | 0.362 GiB | ~39% | — |
| Round 2 基线（A0 2044 专家） | 44.757 tok/s | 44.524 tok/s | 37.594 tok/s | 42.160 ms | 14.168 GiB | 0.362 GiB | 38.59% | 99.7 / 118.8 GB/s |
| Round 5 瘦身版（`-b/ub 512` + 异步预录） | 45.395 tok/s | 45.158 tok/s | 37.800 tok/s | 41.568 ms | 13.789 GiB | 0.219 GiB | 38.95% | — |
| Round 6 全开版（Compute Q1 + 预提交） | 45.680 tok/s | 45.443 tok/s | 38.268 tok/s | 41.308 ms | 13.791 GiB | 0.219 GiB | **1.12%** | 103.2 / 125.8 GB/s |
| **Round 8 FINAL（全套 A770 Shader + 算子融合）** | **46.318 tok/s** | **46.076 tok/s** | **39.243 tok/s** | **39.955 ms** | **13.788 GiB** | **0.219 GiB** | **0.93%** | **104.7 / 128.2 GB/s** |
| **相对 Round 2 基线累计提升** | **+1.560 tok/s** | **+1.552 tok/s** | **+1.649 tok/s** | **-2.206 ms** | **-388.92 MiB** | **-147.25 MiB** | **38.6% → 0.93%** | **`+5.0 / +9.4 GB/s`** |

**v2.0 核心亮点**（详见 [Phase4-Round8-A770终极优化与算子融合收官报告.md](reports/llama-cpp/Phase4-Round8-A770终极优化与算子融合收官报告.md)）：
1. **单窗耗时破 40 ms 大关（`39.955 ms/win`）**：
   - `R8-2` 单次合批 `MUL_MAT_ID`（13 种 GGUF 类型，5,496 次命中，0 ULP）+ Intel Xe1 Q4_K 零屏障 `wg=16`（gate/up 快 `1.40×`）+ Q6_K 无屏障 `subgroupShuffle`（down6k 快 `1.24×`，0 ULP）；
   - `R8-3` 手写 `MOE_WEIGHTED_SUM` 将最多 18 个 MoE 汇总节点融合为 1 次 `vec4` dispatch（全层近 100% 覆盖、`0` 次跳过、双重防缓冲重叠锁、实机 122 MB logits **0 ULP 逐位一致**）；
   - `R8-4` 寄存器缓存 `vec4 RMS_NORM / RMS_NORM_MUL`（11,321 次命中），单次显存读完成归一化与权重乘；
   - 按同等 814 验证窗折算，单窗算力等价 **`47.23 tok/s`**，端到端 `request` 飙升至 **`39.243 tok/s`**。
2. **边跑 35B 边刷微博/看视频彻底不卡**：
   - 解码全部走 Vulkan Compute 队列 Q1（`q0_cbs = 0`），**3D 引擎占比从 39% 压到 `0.93%`**；
   - 显存瘦身参数（`-b 512 -ub 512 --spec-draft-n-ubatch 128`）零代码回收 **`389 MiB` 独立显存 + `147 MiB` 共享显存**（总独立显存稳在 `13.79 GiB`）；
   - CPU 硬锁 14 线程并保留最后 2 个逻辑核给桌面（等效中位占用仅 `6.49` 核），加载完成后自动修剪工作集把系统可用内存从 `9.84 GiB` 释回 `21.00 GiB`；
   - 整卡满频 `2400 MHz` 仅 **`117.4 W` 功耗 / `56°C` 核心温度**。
3. **原生单文件一体化 Windows 启动器（`LocalLLM-Launcher.exe` v3.0）**：
   - 原生 C++20 + Win32 + 软件 Direct2D（自身 **`0 MiB` 显存占用**、零掉帧脏矩形局部重绘、Per-Monitor V2 DPI 自适应）；
   - 内置 LZMS 无损压缩载荷（`llama-server.exe` + 30 DLL + `rank.csv`），支持 `文字对话优先` / `图片多模态优先` / `其他模型兼容` 三档一键切换、动态拓扑留核、`Job Object` 零僵尸进程托管、以及开箱即用的 `API 与接入`（OpenAI / Agent 推荐参数与模板复制）。

---

## 二、v1.0 历史里程碑回顾（Phase 1–3 与 Strata SYCL 探索）

### 1. `llama.cpp b13024` 生产基线构建（GPU 视觉满载 + 真 64K / 128K 四针大海捞针）
在开启 `mmproj-f16` (858 MiB) 驻留 GPU + 131K 上下文下，通过 v1 三份基础补丁（A770 XMX/双队列/多列权重复用/Q8_0 合并读 + Zen 5 AVX-512/VNNI 七变体 + `GPU // CPU` 异步重叠与静态缓存），将五题稳态解码从初始 `17.2–19.9 tok/s` 推至 **`39.59–40.22 tok/s`**，并在 **真 64K (`39.05 t/s`) / 真 128K (`35.72 t/s`)** 四针大海捞针测试中全对通过。完整报告见 [Vulkan终极优化与双引擎对决收官报告.md](reports/llama-cpp/Vulkan终极优化与双引擎对决收官报告.md)。

### 2. `Niko1221/Strata` Windows SYCL（A770 `acm-g10` 原生 AOT 移植）
完成了 Strata SYCL 在 A770 (`acm-g10`) 上的完整 AOT 移植（攻克 `ocloc 2026.2` 39 个 SG16 XMX 除零崩溃、适配 11 个混合量化层、生成 40×256 `profile.bin` 与 `rank.csv`、实测稳态 `36.5–36.7 tok/s` 并抓出上游 `STRATA_QFUSE=1` 静默错算 Bug），其拆出的 `lm_head 398 GB/s` 连续带宽标杆与异构等待账单直接反向赋能了 `llama.cpp` Vulkan 主力线。全部补丁、报告与原始数据完整保留在 `patches/strata-sycl/`、`reports/strata-sycl/` 与 `evidence/strata-sycl/`。

---

## 三、仓库目录导航

```text
.
├── README.md                            # 项目总览（当前 v2.0 Round 8 FINAL）
├── AGENTS.md / AGENT_DEPLOY.md          # 旧版 PowerShell 自动化部署协议与提示词
├── launcher/                            # 【v2.0 新增】原生 C++20 Win32 + Direct2D 一体化启动器完整源码
│   ├── README.md                        # 启动器特性、构建与 CLI/GUI 说明
│   ├── build.cmd / package.cmd          # VS2022 一键编译、打包 LZMS 载荷与 63+21 项自测
│   ├── src/                             # bundle / config / sysinfo / launch_plan / server_host / gui / main
│   ├── res/                             # app.ico / app.manifest / app.rc
│   ├── tools/pack_payload.cpp           # LZMS 载荷打包工具
│   └── tests/                           # 单元测试 + Mock 服务 E2E 生命周期测试
├── patches/
│   ├── llama-cpp/
│   │   ├── vulkan-a770-qwen4-opt.patch             # v1: A770 Vulkan 融合 + XMX + 双队列 + 多列权重复用 + Q8_0 合并读
│   │   ├── cpu-zen5-qwen4-opt.patch                # v1: AVX-512 七变体 + OSXSAVE 检查 + _nc 多列点积
│   │   ├── hetero-overlap-static-cache.patch       # v1: GPU // CPU 跨设备异步重叠 + 静态 rank.csv 缓存
│   │   ├── phase4-round8-final.patch               # 【v2.0】Phase 4 → Round 8 FINAL 完整 12 文件补丁（Compute Q1 预提交 + R8 Shader 融合）
│   │   ├── round8-shaders-relative-to-round6.patch # 【v2.0】Round 8 Shader 增量 7 文件补丁（便于代码审查）
│   │   ├── round8-gen-shaders.py                   # 【v2.0】glslc + spirv-val 校验编译器（含 _stage 防误包含断言）
│   │   └── round8-tests/                           # 【v2.0】A770 硬件单元测试与 0-ULP 校验源码
│   └── strata-sycl/
│       ├── phase1-a770.patch / phase35-*.patch / phase36-measure.patch
│       ├── profile.bin                  # 40×256 Qwen4-35B-A3B 专家热度画像 (82 KB)
│       └── rank.csv                     # 10,240 个专家完整排序与字节大小明细
├── reports/
│   ├── llama-cpp/
│   │   ├── Phase4-Round8-A770终极优化与算子融合收官报告.md  # 【v2.0】46.32 tok/s / 39.96 ms / 3D 0.93% 终极收官报告
│   │   ├── Vulkan终极优化与双引擎对决收官报告.md            # v1: 39.6–40.2 t/s + 真 64K/128K 双引擎对决
│   │   ├── 算子优化交接基线.md / CPU与异构优化交接报告.md / 生产部署说明.md
│   └── strata-sycl/                     # Strata Phase 1 → Phase 3.6 完整研究报告
├── evidence/
│   ├── llama-cpp/
│   │   ├── phase4-round8/               # 【v2.0】Round 2/5/6/7/8 原始 JSON/CSV 实测数据与 IGCL 传感器日志
│   │   ├── vk-final/ / vulkan-xmx-layer/ / validation/ / cpu-zen5-scripts/
│   └── strata-sycl/                     # Strata Phase 1/3/3.5/3.6 原始实测数据
└── scripts/                             # 旧版 PowerShell 运维脚本（deploy-agent.ps1 / llm-manager.ps1）
```

---

## 四、源码开发者复现指引

### 1. 应用 `llama.cpp` 全部补丁至 Round 8 FINAL（基线 `b13024` / commit `2ed8d0971`）
```powershell
git checkout 2ed8d0971
# 1) 应用 v1 基础三件套
git apply patches/llama-cpp/vulkan-a770-qwen4-opt.patch
git apply patches/llama-cpp/cpu-zen5-qwen4-opt.patch
git apply patches/llama-cpp/hetero-overlap-static-cache.patch
# 2) 叠加 v2.0 Phase 4 → Round 8 FINAL 完整补丁（12 文件）
git apply patches/llama-cpp/phase4-round8-final.patch
```
- 需安装 Vulkan SDK (`glslc` + `spirv-val`) 与 VS 2022 MSVC；使用 `patches/llama-cpp/round8-gen-shaders.py` 编译生成 `r8-shaders.hpp / r8-shaders.cpp` 后与 `ggml-vulkan.cpp` 一并链接。
- 推荐运行核心环境变量与参数见 [Phase4-Round8-A770终极优化与算子融合收官报告.md](reports/llama-cpp/Phase4-Round8-A770终极优化与算子融合收官报告.md) 或直接查阅 [round8_bench2_launch.json](evidence/llama-cpp/phase4-round8/round8_bench2_launch.json)。

### 2. 编译一体化 Windows 启动器
```cmd
cd launcher
build.cmd
package.cmd
```
- 详见 [launcher/README.md](launcher/README.md)；支持 `LocalLLM-Launcher.exe --dry-run --json` 离线验证命令行、环境变量、DLL SHA-256 与动态 CPU 留核掩码。

### 3. 应用 `Strata` A770 SYCL 补丁（基线 commit `7db50583baa0cb355bcb156cd51651260c771546`）
```powershell
git checkout 7db50583baa0cb355bcb156cd51651260c771546
git apply patches/strata-sycl/phase1-a770.patch
git apply patches/strata-sycl/phase35-candidate.patch
```
- 需 Intel oneAPI 2026.2 (`icx` + `ocloc`)；Windows 运行必设 `UR_L0_ENABLE_RELAXED_ALLOCATION_LIMITS=1`，**切勿启用 `--kv-resident`、`STRATA_QFUSE=1` 或 `--pcie-frac 0.10` + MTP**。
