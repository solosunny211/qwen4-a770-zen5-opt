# Intel Arc A770 16GB + Ryzen 7 9700X (Zen 5) × Qwen4-35B-A3B 深度优化实录

本仓库完整归档了在 **Windows 11 + Intel Arc A770 16GB (`acm-g10` / Xe1) + AMD Ryzen 7 9700X (8C/16T Zen 5, 512-bit AVX-512/VNNI) + 32 GB DDR5 + NVMe SSD** 上，针对 **`Qwen4-35B-A3B-Uncensored` (`Q4_K_M`, 40+1 层混合架构 `qwen4exp`, 256 选 8 MoE + 13.43 GiB NVMe PLE + F16 视觉 `mmproj` + 131K 上下文)** 进行的**双引擎（`llama.cpp` Vulkan+Zen5 与 `Strata` Windows SYCL）系统级算子优化、硬件取证、逐 token 等价校验与瓶颈拆账**的全部源码补丁、报告和原始实测数据。

> **免责与仓库范围**：本仓库仅包含源码补丁、技术报告、测试脚本、40×256 专家热度画像与原始 CSV/JSON 证据（总计约 1.2 MB），不包含任何模型权重（`.gguf`）或预编译二进制文件。

---

## 一、核心成果总览

### 1. 生产主力：`llama.cpp b13024`（A770 Vulkan 硬件 XMX + CCS/RCS 双队列 + Zen 5 512-bit VNNI）

统一生产口径：`ctx=131072` + `mmproj-f16` (858 MiB) + `MTP n_max=1` + `q8_0 KV` + 日常 1.6 GiB 桌面显存负载下 **零 WDDM 共享显存逐出**：

| 真实 `llama-server` 端到端指标 | 初始默认 SYCL | Stage 6（无 XMX） | Phase-1（A770 XMX） | **Phase-2 终版（A770 XMX + Zen 5 VNNI + 零逐出）** |
|---|---:|---:|---:|---:|
| 短提示 Prefill（~45–49 tok） | — | 50.9 t/s | 93.8 t/s | **136.5–140.9 t/s** |
| 中提示 Prefill（1.4K–2.3K tok） | 117–137 t/s | 304.0 t/s | 488.2 t/s（桌面负载下掉至 256） | **555.6–576.5 t/s**（~4.4× vs 起点） |
| 长提示 Prefill（4.2K–4.7K tok） | — | 340.6 t/s | 527.1 t/s（桌面负载下掉至 253） | **565.3–581.5 t/s** |
| 视觉看图 Prefill（~120–138 tok） | — | 81.3 t/s | 131.2 t/s | **138.2–140.1 t/s** |
| 生成速度（MTP Decode） | 17.2–19.9 t/s（无 MTP） | 29.6–35.2 t/s | 33.7–35.0 t/s | **33.1–36.0 t/s**（~1.9×） |
| 显存 / 内存表现 | `ncmoe=24` | 易逼近显存红线 | 1.6G 桌面触发 WDDM 逐出 | **省 1,411 MiB Vulkan 缓冲 + 省 1.23 GiB RAM，零逐出** |

**关键技术突破**：
- **A770 Vulkan 补丁**（`patches/llama-cpp/vulkan-a770-qwen4-opt.patch`，7 文件 `+302/-40`）：
  1. 302 次/token 算子融合（补齐 3 节点 `HC_POST_GATE`、新增 `MUL_MAT_VEC + SCALE`、修复 `SIGMOID + MUL` 融合保护、`topk_moe` 去动态索引）；
  2. 定位并根治 Intel Windows 驱动 `32.0.101.9150` 在 **CCS 队列（QF 1）** 执行 `SIMD8` `dpas.8x8` XMX 慢 4.4× 且大工作组 TDR 卡死的根因，实现 **CCS/RCS 双队列自动路由器**（Prefill/XMX/`xe_fa` 走 RCS，Decode 走低延迟 CCS）；
  3. 规避 Intel Xe1 IGC 在 `RequiredSubgroupSize=8` 且 `local_size_x < 32` 时误删 `barrier()` 的编译器缺陷；
  4. 支持运行期一键回退：`GGML_VK_A770_XMX=off`、`GGML_VK_A770_XE_FA=off`。
- **Zen 5 CPU 补丁**（`patches/llama-cpp/cpu-zen5-qwen4-opt.patch`，8 文件 `+1270/-181`）：
  1. 4 路 `vpdpbusd` Tiled 微核 + 16×16 in-lane 转置 + 512-bit AVX-512 `quantize_row_q8_K` + 双桶无锁专家并行与 48 KB L1D 热面板；
  2. 为 `Q4_K` / `Q6_K` 补齐原生 512-bit AVX512-VNNI 多列权重复用点积 `_nc`（单次读权重复用 `nc=1..4` 个 token，**0 ULP 位精确**）；
  3. 单算子提速 **`+32% ~ +90%`**（`Q6_K` `1024 tok` 达 **2.42 TFLOP/s**，`tok=64` 顶满 `55 GB/s` DDR5 墙）；
  4. 配合 `-ctkd q8_0 -ctvd q8_0 --spec-draft-n-ubatch 256` 从 `blk.40` 草稿上下文无损回收 `564.7 MiB` 显存，搭配 `-t 8 -tb 8 -C 0x5555 -Cb 0x5555 --poll 50` 物理核独占绑核。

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
  - **结论**：双引擎独立交叉证实，在 A770-16GB + 9700X + 32GB 上跑 `Uncensored Q4_K_M` 的真实稳态 Decode 工程上限就在 **`35–37 tok/s`**；图内无 10 ms 级单点肥肉，且 32 GB 内存容不下剩余 9.5 GiB 冷专家会产生文件缺页长尾（`+4.9~7.8 ms`，慢窗 `567 ms`）。因此暂停 Strata 路线、保留完整补丁回馈社区，生产环境继续采用综合全面胜出的 **`llama.cpp` Vulkan XMX + Zen 5 VNNI**。

---

## 二、仓库目录导航

```text
.
├── patches/
│   ├── llama-cpp/
│   │   ├── vulkan-a770-qwen4-opt.patch   # Phase-1 A770 Vulkan 算子融合 + XMX + 双队列 (基线 b13024 / 2ed8d0971)
│   │   └── cpu-zen5-qwen4-opt.patch      # Phase-2 Zen 5 AVX512-VNNI + 双桶专家并行 (与 Vulkan 补丁正交)
│   └── strata-sycl/
│       ├── phase1-a770.patch             # A770 acm-g10 AOT + 混合专家 + Issue #7869 Bug 1/2 (基线 7db50583)
│       ├── phase35-candidate.patch       # 320 节点精简命令图 (STRATA35_SERIAL=1) + 定点 SG16
│       ├── phase35-timing.patch          # 命令图首尾设备标记与提交计时插桩
│       ├── phase36-measure.patch         # 稀疏单核拆账与冷专家缺页测量补丁
│       ├── profile.bin                   # 40×256 Qwen4-35B-A3B 专家热度画像 (82 KB)
│       └── rank.csv                      # 10,240 个专家完整排序与字节大小明细
├── reports/
│   ├── llama-cpp/
│   │   ├── 算子优化交接基线.md            # Vulkan Stage 1-6 + XMX + 双队列完整报告
│   │   ├── CPU与异构优化交接报告.md        # Zen 5 CPU 改造 + WDDM 显存回收终版报告
│   │   └── 生产部署说明.md                # 服务部署与日常操作指南
│   └── strata-sycl/
│       ├── Phase1-A770构建与数值验证.md
│       ├── Phase2-验收报告.md / Phase2-技术记录.md
│       ├── Phase3-验收报告.md / Phase3-扫参记录.md / Phase3-长上下文.md / Phase3-测量口径.md
│       ├── Phase3.5-诊断报告.md / Phase3.5-复验说明.md / Phase3.5-窗口时间与吞吐.html
│       └── Phase3.6-图内拆账与去留裁决.md / Phase3.6-复验说明.md
├── evidence/
│   ├── llama-cpp/
│   │   ├── vulkan-xmx-layer/             # 自研 SPIR-V 硬件 XMX 取证层源码 (xmx_evidence.cpp)
│   │   ├── validation/                   # matmul.py (15 组合逐元素精度校验) & greedy.py (含视觉/MTP)
│   │   └── cpu-zen5-scripts/             # Zen 5 微基准、边界位精确校验与交替 A/B 脚本
│   └── strata-sycl/
│       ├── phase1-tools/                 # 一键构建脚本、ggml oracle.cpp 与矩阵/VNNI 探针
│       ├── phase3/                       # 74 组正式实验 CSV/JSON 证据
│       ├── phase35/                      # 50 轮图剖析、QFUSE 复现与 UR 实录内核表
│       └── phase36/                      # 稀疏核拆账、有效带宽与冷专家缺页配对数据
└── scripts/
    ├── llm-manager.ps1                   # Windows 一键管理脚本 (:8080 主服务 + :8081 MCP 代理)
    ├── llm-manager.bat                   # 双击启动入口
    ├── config.example.json               # 脱敏生产配置示例 (需按本机路径修改 model/mmproj)
    └── ui-config.json
```

---

## 三、补丁快速应用指引

### 1. 应用 `llama.cpp` 补丁（基线 `b13024` / commit `2ed8d0971`）
```powershell
git checkout 2ed8d0971
git apply patches/llama-cpp/vulkan-a770-qwen4-opt.patch
git apply patches/llama-cpp/cpu-zen5-qwen4-opt.patch
```
- Vulkan 构建需安装 Vulkan SDK (`glslc`) 与 VS 2022 MSVC；增量编译 `ggml-vulkan` 仅需约 10–16 秒。
- CPU 构建请显式开启 `-DGGML_AVX512=ON -DGGML_AVX512_VNNI=ON -DGGML_AVX512_VBMI=ON`（注意 MSVC `/arch:AVX512` 不会自动定义 VNNI/VBMI 宏）。

### 2. 应用 `Strata` A770 SYCL 补丁（基线 commit `7db50583baa0cb355bcb156cd51651260c771546`）
```powershell
git checkout 7db50583baa0cb355bcb156cd51651260c771546
git apply patches/strata-sycl/phase1-a770.patch
# 可选：叠加 Phase 3.5 命令图精简补丁 (STRATA35_SERIAL=1)
git apply patches/strata-sycl/phase35-candidate.patch
```
- 需 Intel oneAPI 2026.2 (`icx` + `ocloc`)；Windows 运行必设 `UR_L0_ENABLE_RELAXED_ALLOCATION_LIMITS=1`，**切勿启用 `--kv-resident`、`STRATA_QFUSE=1` 或 `--pcie-frac 0.10` + MTP**。
