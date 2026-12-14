# Intel Arc A770 16GB + Ryzen 7 9700X (Zen 5) × Qwen4-35B-A3B 深度优化实录

> **Windows 快速部署** · 直接看 [四步安装与可复制的 Agent 提示词](AGENT_DEPLOY.md) 或 [Agent 非交互操作清单](AGENTS.md)。准备 [官方 b13024 Windows Vulkan x64](https://github.com/ggml-org/llama.cpp/releases/download/b13024/llama-b13024-bin-win-vulkan-x64.zip)、[本仓 Release 预编译 ZIP](https://github.com/solosunny211/qwen4-a770-zen5-opt/releases) 和主 GGUF。无需编译源码。
>
> 在仓库根目录先执行只读探测 `powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File .\scripts\deploy-agent.ps1 -Action probe -Json`。七个 AVX-512 变体按 CPUID 与 XCR0 自动选择，其他 CPU 保留官方后端。默认纯文本、仅本机监听，关闭 MCP 和代理。

本仓库完整归档了在 **Windows 11 + Intel Arc A770 16GB (`acm-g10` / Xe1) + AMD Ryzen 7 9700X (8C/16T Zen 5, 512-bit AVX-512/VNNI) + 32 GB DDR5 + NVMe SSD** 上，针对 **`Qwen4-35B-A3B-Uncensored` (`Q4_K_M`, 40+1 层混合架构 `qwen4exp`, 256 选 8 MoE + 13.43 GiB NVMe PLE + F16 视觉 `mmproj` + 131K 上下文)** 进行的**双引擎（`llama.cpp` Vulkan+Zen5 与 `Strata` Windows SYCL）系统级算子优化、硬件取证、逐 token 等价校验与瓶颈拆账**的全部源码补丁、报告和原始实测数据。

> **免责与仓库范围**：本仓库仅包含源码补丁、技术报告、测试脚本、40×256 专家热度画像与原始 CSV/JSON 证据，不包含任何模型权重（`.gguf`）或预编译二进制文件。

---

## 一、核心成果总览

### 1. 生产主力：`llama.cpp b13024`（A770 Vulkan XMX + Q8_0/多列核手术 + Zen 5 VNNI + `GPU // CPU` 跨设备异步重叠）

统一生产口径：`ctx=131072` + `mmproj-f16` (858 MiB) + `MTP n_max=1` + `q8_0 KV` + `256 MiB` 切片 + 显存高优先级，日常 1.6–1.8 GiB 桌面显存负载下 **零 WDDM 逐出**：

| 真实 `llama-server` 端到端指标 | 初始默认 SYCL | Phase-1（A770 XMX） | Phase-2（+Zen 5 VNNI） | **终版 `3C`（生产默认：`GPU//CPU` 重叠）** | **终版 `3A`（可选静态画像 `nc30+3000M`）** |
|---|---:|---:|---:|---:|---:|
| 2K 文档 Prefill（`doc_pp`） | 117–137 t/s | 488.2 t/s | 568.6 t/s | **`577.1 t/s`** | **`579.0–582.7 t/s`** |
| 五题稳态 Decode（`temp=0.0`, MTP=1） | 17.2–19.9 t/s *(无 MTP)* | 33.7–35.0 t/s | 33.70 t/s | **`39.59 t/s`**（`+17.5%`，峰 `39.94`） | **`39.88–40.22 t/s`**（`+18.3%`） |
| 生产采样 Decode（`temp=1.05`, MTP=1） | — | — | 31.44 t/s | **`36.73 t/s`**（`+16.9%`） | `36.09 t/s`（`+14.8%`） |
| 真 64K（`65,275` tok）四针大海捞针 | — | — | — | **`292.8 / 39.05 t/s` (`4/4+203`)** | `289.8 / 38.17 t/s` (`4/4+203`) |
| 真 128K（`130,800` tok）四针大海捞针 | — | — | — | **`229.7 / 34.65 t/s` (`4/4+203`)** | **`228.8 / 35.72 t/s` (`4/4+203`)** |
| 正确性与显存 | `ncmoe=24` | 1.6G 桌面逐出 | 零逐出 | **240/240 token `0.0000e+00` 零误差 + 零逐出** | 零重分配 + 零逐出 |

> 完整单变量拆解、否决项记录与 **Vulkan vs Strata 同机同题（含真 64K / 128K）终极对决表** 详见 [Vulkan终极优化与双引擎对决收官报告.md](reports/llama-cpp/Vulkan终极优化与双引擎对决收官报告.md)。

**关键技术突破**：
- **A770 Vulkan 补丁**（`patches/llama-cpp/vulkan-a770-qwen4-opt.patch`，9 文件）：
  1. 302 次/token 算子融合（含 `HC_POST_GATE`、`MUL_MAT_VEC + SCALE`、恢复 `n >= 2` 断裂的 30 处 GDN `SIGMOID_MUL`、`topk_moe` 去动态索引）；
  2. **CCS/RCS 双队列自动路由器**（规避驱动 `32.0.101.9150+` 在 CCS 跑 SIMD8 XMX 慢 4.4×/TDR 缺陷与 IGC `local_size_x < 32` 删 `barrier()` 缺陷）；
  3. **编译期特化 `MUL_MAT_VEC_MULTI_COL`**（96 个独立 `*_multicol*.spv`，`NUM_COLS==1` 零字节改动，`n>=2` 权重只读一次，`+2.57 t/s`）；
  4. **`Q8_0` 128-GRF 溢出悬崖止血 + 32-bit `data_a_u32` 合并读取**（`lm_head n=1` 达 **`1.392 ms / 388.2 GB/s`** 追平 Strata SYCL，`n=4` 提速 **`3.26×`**，`+0.98 t/s`）及 `MUL_MAT_ID` `expert_skip` 早退；
  5. 配合 `GGML_VK_FORCE_MAX_ALLOCATION_SIZE=268435456`（`256 MiB`）+ `GGML_VK_ENABLE_MEMORY_PRIORITY=1` 根治新驱动碎片显存巨块逐出。
- **AVX-512 CPU 补丁**（`patches/llama-cpp/cpu-zen5-qwen4-opt.patch`，9 文件）：
  1. 4 路 `vpdpbusd` Tiled 微核 + 16×16 in-lane 转置 + 512-bit AVX-512 `quantize_row_q8_K` + 双桶无锁专家并行与 48 KB L1D 热面板；
  2. 为 `Q4_K` / `Q6_K` 补齐原生 512-bit AVX512-VNNI 多列权重复用点积 `_nc`（单次读权重复用 `nc=1..4` 个 token，**0 ULP 位精确**）；
  3. 单算子提速 **`+32% ~ +90%`**（`Q6_K` `1024 tok` 达 **2.42 TFLOP/s**，`tok=64` 顶满 `55 GB/s` DDR5 墙）；
  4. 七个 AVX-512 变体加入 OSXSAVE / XCR0 检查。Skylake-X、Cannon Lake 使用无 VNNI 的 Q4_K / Q6_K 点积。性能表沿用 9700X 基线。
  5. 配合 `-ctkd q8_0 -ctvd q8_0 --spec-draft-n-ubatch 256` 从 `blk.40` 草稿上下文无损回收 `564.7 MiB` 显存。
- **异构跨设备异步重叠 + 静态画像缓存补丁**（`patches/llama-cpp/hetero-overlap-static-cache.patch`，5 文件）：
  1. **Step 3C（默认开启 `GGML_SCHED_OVERLAP_GPU_CPU=1`）**：在 `ggml_backend_sched_split_graph` Pass 5.5 自动将不馈送下一 CPU split 的 GPU 尾段（`ffn_shexp` / 缓存热专家）切出并与 CPU MoE 异步重叠执行，纯 `ncmoe=23` 净提速 **`+2.88 t/s (+8.06%)`** 且 **`0.0000e+00` 位精确、零重分配**；
  2. **Step 3A（可选 `LLAMA_MOE_CACHE_PROFILE=rank.csv`）**：启动期按 `rank.csv` 一次性预填每层独立 GPU bank（`< 256 MiB`），`slot_map_dev` 常驻显存、`0` 运行期 PCIe 上传、`0` 图重分配，在 `ncmoe=30 + 3000M` 创下 **`40.22 t/s`** 峰值。

---

### 2. 探索研究：`Niko1221/Strata` Windows SYCL（A770 `acm-g10` 原生 AOT 移植、混合量化专家与 32 ms 瓶颈拆账）

针对社区关注度极高的 `Strata` 引擎（官方 `v0.2.29` Windows Intel 包仅支持 `bmg-g31` B70/B65 32GB），完成了 A770 (`acm-g10`) 的完整源码级移植与 Phase 1 → Phase 3.6 全流程实机验证：

- **Phase 1（攻克官方卡死的 A770 AOT 编译与混合专家适配）**：
  - 用 SPIR-V 二分定位 `ocloc 2026.2` 的 `IGC: Divide by zero` 精准来自 **39 个 SG16 XMX 变体**，保留 8 个 DG2 原生 SG8 XMX；
  - 用 `-internal_options -cl-intel-fp64-gen-emu` + `-options -cl-intel-greater-than-4GB-buffer-required` 打通 A770 原生 AOT 构建；
  - 适配现有 `Q4_K_M` 全部 11 个混合量化层（含 Layer 39 `Q6_K/Q8_0/Q8_0`），**10,240/10,240 真实专家 GPU 校验通过** + **62,914,560 独立 `ggml` CPU 复算零差异**；
  - 合入 Issue #7869 Bug 1（`sh_fork` stepped-graph 修复）与 Bug 2（`mirror_no_host` PLE 修复）。
- **Phase 2–3（40×256 专家画像 + 41 段 STEPPED + 真 128K 大海捞针）**：
  - 采集 614,400 次独立路由生成 `profile.bin`，将 GPU 热点命中率从 `43.68% → 75.02%`，五题稳态解码从 `23.01 → 36.49–36.72 tok/s`（2K 文档双草稿 **`46.00 tok/s`**，实测 **130,800 tok 满 128K 上下文 `34.48 tok/s`** 且四针检索合计 `203` 全部算对）；
  - 实锤发现两条高危雷区并淘汰：**全进程 `0x5555` 与 STEPPED 辅助线程争用暴跌至 `2.55 tok/s`**、**`--pcie-frac 0.10` + MTP 稳定静默错算（`168/384`）**。
- **Phase 3.5–3.6（硬核插桩拆透 32 ms 瓶颈 & 抓出上游 `STRATA_QFUSE=1` 错算 Bug）**：
  - Prefill 分块优化至 `2048/4096`，2K/4.5K 文档分别提升至 **`353.58 / 394.61 tok/s`**（2.3–2.4×，896/896 逐 token 一致）；
  - `STRATA35_SERIAL=1` 删减 **320 个冗余图节点**（`1,827 → 1,507`）；
  - 抓出原版即复现的严重静默错算开关 **`STRATA_QFUSE=1`**（无草稿 `6/128` 并触发 thinking 标签复读）；
  - 稀疏采样 + 独立重放拆清前 40 段 `28.53 ms` 真实构成：**HC 7.15 ms (`89.5 GB/s`) + GPU 热专家 5.64 ms (`117.3 GB/s`) + Q8_0 投影 5.49 ms（`lm_head` `1.36 ms @ 398 GB/s`）+ 杂项 3.57 ms + GDN 2.32 ms + QSA 1.64 ms + BF16 1.01 ms + 核间间隙 1.77 ms**；
  - **结论**：Strata SYCL 路线在 A770-16GB + 9700X + 32GB 上的单引擎稳态 Decode 停在 **`36.5–36.7 tok/s`**（图内无 10 ms 级单点肥肉，且 32 GB 内存容不下剩余 9.5 GiB 冷专家会产生文件缺页长尾 `+4.9~7.8 ms`、慢窗 `567 ms`）；但其拆出的 **`lm_head 398 GB/s` 连续带宽标杆、多列权重复用思路与异构等待账单** 直接启发我们将优化反向移植回 `llama.cpp`，最终在满配视觉 + 131K 生产环境下冲破天花板达到 **`39.59–40.22 tok/s`**。因此暂停 Strata 路线、保留完整补丁与画像回馈社区。

---

## 二、仓库目录导航

```text
.
├── AGENTS.md                            # 给部署 Agent 的 4 步命令与错误码
├── AGENT_DEPLOY.md                      # 一键提示词、硬件档位和恢复方法
├── patches/
│   ├── llama-cpp/
│   │   ├── vulkan-a770-qwen4-opt.patch       # A770 Vulkan 融合 + XMX + 双队列 + 多列权重复用 + Q8_0 u32 合并读
│   │   ├── cpu-zen5-qwen4-opt.patch          # AVX-512 七变体 + OSXSAVE 检查 + _nc 多列点积
│   │   └── hetero-overlap-static-cache.patch # A770 GPU // 9700X CPU 跨设备异步重叠 + 可选静态 rank.csv 分层缓存
│   └── strata-sycl/
│       ├── phase1-a770.patch             # A770 acm-g10 AOT + 混合专家 + Issue #7869 Bug 1/2 (基线 7db50583)
│       ├── phase35-candidate.patch       # 320 节点精简命令图 (STRATA35_SERIAL=1) + 定点 SG16
│       ├── phase35-timing.patch          # 命令图首尾设备标记与提交计时插桩
│       ├── phase36-measure.patch         # 稀疏单核拆账与冷专家缺页测量补丁
│       ├── profile.bin                   # 40×256 Qwen4-35B-A3B 专家热度画像 (82 KB)
│       └── rank.csv                      # 10,240 个专家完整排序与字节大小明细
├── reports/
│   ├── llama-cpp/
│   │   ├── Vulkan终极优化与双引擎对决收官报告.md  # 终极收官报告（39.6–40.2 t/s + 真 64K/128K 双引擎同题对决）
│   │   ├── 算子优化交接基线.md                   # Vulkan Stage 1-6 + XMX + 双队列完整报告
│   │   ├── CPU与异构优化交接报告.md               # Zen 5 CPU 改造 + WDDM 显存回收终版报告
│   │   └── 生产部署说明.md                       # 历史生产配置记录，当前部署以 AGENT_DEPLOY.md 为准
│   └── strata-sycl/
│       ├── Phase1-A770构建与数值验证.md
│       ├── Phase2-验收报告.md / Phase2-技术记录.md
│       ├── Phase3-验收报告.md / Phase3-扫参记录.md / Phase3-长上下文.md / Phase3-测量口径.md
│       ├── Phase3.5-诊断报告.md / Phase3.5-复验说明.md / Phase3.5-窗口时间与吞吐.html
│       └── Phase3.6-图内拆账与去留裁决.md / Phase3.6-复验说明.md
├── evidence/
│   ├── llama-cpp/
│   │   ├── vk-final/                     # 终极收官阶段 ABBA 复测、真 64K/128K 四针与终局对决原始 JSON 证据
│   │   ├── vulkan-xmx-layer/             # 自研 SPIR-V 硬件 XMX 取证层源码 (xmx_evidence.cpp)
│   │   ├── validation/                   # matmul.py (15 组合逐元素精度校验) & greedy.py (含视觉/MTP)
│   │   └── cpu-zen5-scripts/             # Zen 5 微基准、边界位精确校验与交替 A/B 脚本
│   └── strata-sycl/
│       ├── phase1-tools/                 # 一键构建脚本、ggml oracle.cpp 与矩阵/VNNI 探针
│       ├── phase3/                       # 74 组正式实验 CSV/JSON 证据
│       ├── phase35/                      # 50 轮图剖析、QFUSE 复现与 UR 实录内核表
│       └── phase36/                      # 稀疏核拆账、有效带宽与冷专家缺页配对数据
└── scripts/
    ├── deploy-agent.ps1                  # 探测、部署、验证、安全模式与回滚
    ├── llm-manager.ps1                   # 本机服务启停，默认仅监听 127.0.0.1:8080
    ├── llm-manager.bat                   # 双击启动入口
    ├── config.example.json               # 相对路径示例，默认纯文本，关闭 MCP 和代理
    └── ui-config.json
```

---

## 三、仅供源码开发者的补丁应用指引

### 1. 应用 `llama.cpp` 补丁（基线 `b13024` / commit `2ed8d0971`）
```powershell
git checkout 2ed8d0971
git apply patches/llama-cpp/vulkan-a770-qwen4-opt.patch
git apply patches/llama-cpp/cpu-zen5-qwen4-opt.patch
git apply patches/llama-cpp/hetero-overlap-static-cache.patch
```
- Vulkan 构建需安装 Vulkan SDK (`glslc`) 与 VS 2022 MSVC；增量编译 `ggml-vulkan` / `ggml-base` / `llama` 仅需约 10–16 秒。
- 运行建议配置 `GGML_VK_FORCE_MAX_ALLOCATION_SIZE=268435456` 与 `GGML_VK_ENABLE_MEMORY_PRIORITY=1`（防止 Intel Windows 驱动 `32.0.101.9175+` 碎片显存巨块逐出）；`GGML_SCHED_OVERLAP_GPU_CPU=1` 已默认启用（设为 `0` 可关闭对比）。
- 仅在自行重建 Zen 4 / Zen 5 变体时显式开启 `-DGGML_AVX512_BF16=ON` 和 `-DGGML_AVX512=ON -DGGML_AVX512_VNNI=ON -DGGML_AVX512_VBMI=ON`（注意 MSVC `/arch:AVX512` 不会自动定义 VNNI/VBMI 宏）。

### 2. 应用 `Strata` A770 SYCL 补丁（基线 commit `7db50583baa0cb355bcb156cd51651260c771546`）
```powershell
git checkout 7db50583baa0cb355bcb156cd51651260c771546
git apply patches/strata-sycl/phase1-a770.patch
# 可选：叠加 Phase 3.5 命令图精简补丁 (STRATA35_SERIAL=1)
git apply patches/strata-sycl/phase35-candidate.patch
```
- 需 Intel oneAPI 2026.2 (`icx` + `ocloc`)；Windows 运行必设 `UR_L0_ENABLE_RELAXED_ALLOCATION_LIMITS=1`，**切勿启用 `--kv-resident`、`STRATA_QFUSE=1` 或 `--pcie-frac 0.10` + MTP**。
