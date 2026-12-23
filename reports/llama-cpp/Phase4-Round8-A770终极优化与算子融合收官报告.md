# Phase 4 / Round 8 FINAL 收官报告：Intel Arc A770 16GB + Ryzen 7 9700X 终极优化、Vulkan Shader 算子融合与桌面零卡顿工程

- **基线硬件**：Windows 11 + Intel Arc A770 16GB (`acm-g10` / Xe1, 560 GB/s) + AMD Ryzen 7 9700X (8C/16T Zen 5, 推理锁 14 核 `0x3fff`、保留 `14, 15` 核给桌面) + 32 GB DDR5
- **实测模型**：`OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf`（40+1 层混合架构 `qwen4exp`，256 选 8 MoE + 13.43 GiB PLE，128K 容量，双 `Q8_0` KV，FlashAttention ON，`MTP=1` 投机解码），全系 Qwen3 / Qwen3.5 / Qwen4 GGUF 通用兼容
- **最终产物**：
  - 完整补丁：[phase4-round8-final.patch](../../patches/llama-cpp/phase4-round8-final.patch)（12 文件，基于 `b13024` + v1 三补丁可零冲突应用）
  - Round 8 Shader 增量补丁：[round8-shaders-relative-to-round6.patch](../../patches/llama-cpp/round8-shaders-relative-to-round6.patch)（7 文件）
  - 最终已验证 DLL 哈希（摘要 `b8ee3ee6a55c23f0`）：
    - `ggml-base.dll`: `45dcdabbd530ac10d8f656b80d643d9a578321819941c80c0a29a0294f0d7bbd`
    - `ggml-vulkan.dll`: `f8ff77b82a3fa7a858a7329d10017f5fa3f05c0be76301613c35e8c230a7ee01`
  - 原始验收与 8 题测速证据：[round8_summary_final.json](../../evidence/llama-cpp/phase4-round8/round8_summary_final.json)、[round8_correctness_final.json](../../evidence/llama-cpp/phase4-round8/round8_correctness_final.json)、[round8_bench2_meter.csv](../../evidence/llama-cpp/phase4-round8/round8_bench2_meter.csv)

---

## 一、全流程实机演进总账（同一套 8 题无探针测速口径）

所有数据均由同一套无探针 1 预热 + 8 题正式测速脚本（每题 192 tokens，`cache_n=0`，视觉模型驻留 CPU `--no-mmproj-offload`，`MTP=1`，双 `Q8_0` KV，锁 14 线程）测得：

| 阶段 | 核心改动 | `legacy` 解码 (tok/s) | 净解码 `decode` | 端到端 `request` | **单窗耗时 `ms/win`** | 独立显存峰值 | 共享显存 | 3D 引擎占比（桌面余量） | IGCL 显存总带宽（中位 / 峰值） |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 初始纯文本（1623 专家） | 视觉迁 CPU，缓存 3000 MiB | 43.55 | 43.32 | 36.58 | 43.011 ms | 13.417 GiB | 0.362 GiB | ~39% | — |
| **Round 2 基线（A0 2044）** | 热点专家缓存扩至 `3768 MiB`（2044 专家，命中 64.33%） | 44.757 | 44.524 | 37.594 | 42.160 ms | 14.168 GiB | 0.362 GiB | 38.59% | 99.7 / 118.8 GB/s |
| **Round 5 瘦身版** | `-b 512 -ub 512 --spec-draft-n-ubatch 128` + 异步冷专家预录制 | 45.395 | 45.158 | 37.800 | 41.568 ms | 13.789 GiB | 0.219 GiB | 38.95% | — |
| **Round 6 全开版** | Compute 队列 Q1 独占 + 预提交管线 + 零主机同步等待 | 45.680 | 45.443 | 38.268 | 41.308 ms | 13.791 GiB | 0.219 GiB | **1.12%** | 103.2 / 125.8 GB/s |
| **Round 8 FINAL** | 全套 A770 Vulkan Shader + 算子融合（`R8-1/2/3/4`） | **46.318** | **46.076** | **39.243** | **39.955 ms** | **13.788 GiB** | **0.219 GiB** | **0.93%** | **104.7 / 128.2 GB/s** |
| **相对 Round 6 净变化** | — | **+0.637** | **+0.634** | **+0.975** | **-1.354 ms** | **-2.46 MiB** | `0.0 MiB` | **-0.19%** | `+1.5 / +2.4 GB/s` |
| **相对 Round 2 基线累计** | — | **+1.560** | **+1.552** | **+1.649** | **-2.206 ms** | **-388.92 MiB** | **-147.25 MiB** | **38.6% → 0.93%** | **`+5.0 / +9.4 GB/s`** |

> **关键硬件指标补充（Round 8 FINAL 8 题实测，来自 `meter.csv` IGCL 传感器）**：
> - GPU 满频运行 **`2400 MHz`**（无降频），整卡中位功耗 **`117.4 W`**（TDP 225 W 的一半），核心温度 **`56°C`** / 显存温度 **`58°C`**；
> - GPU 整卡活跃率 **`74.2%`**（P95 `83.4%`），Compute 引擎中位 **`71.5%`**、3D 引擎仅 **`0.93%`**（桌面浏览器/刷微博/视频独享 99% 3D 引擎）；
> - 等效 CPU 占用中位 **`6.49` 核**（峰值 `12.19` 核，硬锁 `0–13` 核、保留 `14/15` 核给桌面）；
> - `own_trim` 加载后自动修剪进程工作集，将系统可用物理内存从 `9.84 GiB` 释回 **`21.00 GiB`**；
> - 若按 Round 6 同等 814 验证窗折算，Round 8 FINAL 的 `39.955 ms/win` 硬件单窗算力等价 **`47.23 tok/s`**（本次实测 8 题因 FP32 路由微调多走了 16 个验证窗 `830 vs 814`，吃完 16 个窗的耗时后依然净赢 `+0.637 tok/s`，8 题中 7 题净胜 Round 6、8 题全胜基线）。

---

## 二、核心技术突破拆解

### 1. 显存精算与零代码瘦身（Round 5，实省 `-388.9 MiB` 独立显存 + `-147.3 MiB` 共享显存）
通过离线显存账本（[round5_audit-01-vram.json](../../evidence/llama-cpp/phase4-round8/round5_audit-01-vram.json)）逐张量核算 `ggml_dyn_tallocr` 计算缓冲与 `h_nextn`：
- 发现 QSA 层的 `sel`、`score`、`im2col`、`pool_mask` 与 `h_nextn`（`4 × 8192 × (b + 1)`）在默认 `-b 2048 -ub 1024 --spec-draft-n-ubatch 256` 下占用了大量冗余峰值；
- 调整为 **`-b 512 -ub 512 --spec-draft-n-ubatch 128`** 后，实测计算缓冲从 `~700+ MiB` 压至 `353.27 / 104.21 MiB`，`h_nextn` 从 `64 MiB` 压至 **`16.03 MiB`**，零解码损失、全系 Qwen-VL causal 视觉无损，且彻底根除 1.8 GiB 桌面常驻显存下的 WDDM 驱逐风险。

### 2. Compute 队列 Q1 独占 + 预提交管线（Round 6，3D 占比 `38.95% → 1.12%`）
- 通过真实 Vulkan 设备时间戳探针（`stamp.bin`）发现，早先热段与合并段之间存在同队列提交间隙和主机等待；
- Round 6 将解码提交全部路由至 Compute 队列 Q1（`q0_cbs = 0`、`q1_cbs = 2376`），在 CPU 冷专家结束前提前预提交合并 CB（`presubmitted_before_cpu_done = 1182 / 1188`），实测 A/B 对比关闭预提交（`GGML_VK_MOE_NO_PRESUBMIT=1`）拉开 **`+1.582 tok/s` / `-1.482 ms/win`** 的净优势，并将 3D 引擎占比压到 `~1%`。

### 3. Round 8：手写 A770 Vulkan Shader 与全链路算子融合（仅 7 文件增量，单窗再省 `-1.354 ms`）
实测 L01..L28 稳态 GPU 活跃耗时从 Round 6 **`15.409 ms` → `14.692 ms`（`-0.717 ms/win`）**，叠加 L00、L29..L39 与 MTP 层后整窗实省 **`-1.354 ms/win`**：

1. **`R8-2` 单次合批 `MUL_MAT_ID` + Intel Xe1 专用微调（覆盖 13 种 GGUF 类型）**
   - **`R8-2a`**：将 `nei1 > 1` 的多 token `MUL_MAT_ID` 从 `nei1` 次循环 dispatch 合批为 **1 次 dispatch**（`groups_y = nei0 * nei1`），减少描述符申请与命令发射开销，实测命中 **`5,496` 次**，A770 `memcmp` **0 ULP 逐位一致**，并修复了 `scale_idx` 广播边界（`cur_expert_i0` 对齐上游 `scale->ne[2] == 1`）；
   - **`R8-2b`**：Intel Xe1 上 Q4_K `MUL_MAT_ID` 改用零共享内存、零 `barrier()` 的 `wg=16 / rows=4` 规约（`DMMV_WG_SIZE_SUBGROUP`），实测命中 **`4,566` 次**，MoE `gate/up` (`512×2048`) 单算子提速 **`1.40×`**；
   - **`R8-2c`**：`mul_mat_vec_q6_k.comp` 改用无 `barrier()`、无 SLM 的 `subgroupShuffle` 传递块 scale，**0 ULP 逐位一致**，MoE `down6k` 单算子提速 **`1.24×`**。
2. **`R8-3` 融合 `MOE_WEIGHTED_SUM`（最多 18 个图节点 → 1 次 `vec4` dispatch，0 ULP 逐位一致）**
   - 将 `[ADD_merge] + MUL_weights + 8×VIEW + 7×ADD + [ADD_shared_expert]` 融合成单次 `vec4` 读/写内核；
   - 实测 2 题验证命中 **`moe_sum_merge = 1,496`**（理论 50 主图 × 30 混合层 = 1,500）、**`moe_sum_direct = 583`**（理论 50 × 10 纯 GPU 层 + 86 MTP = 586）、**`moe_sum_extra = 1,446`**、**`moe_sum_skip = 0`**，接近 100% 全层覆盖；
   - **双重防重叠安全锁**：① 在 `ggml-backend.cpp` 增加 `resolve_keep` 配合 `ggml_vk_graph_optimize` 的 `add_alloc_dep` / `in_moe_sum_pattern`，防止跨后端 split 拷贝被图分配器提前别名覆写；② 运行时全输入 `ggml_vk_tensors_overlap` 兜底检查 + `!r8::cur_moe_sum.matched` 互斥守卫防误触 `ADD_RMS_NORM_PARTIALS`。
3. **`R8-4` 寄存器缓存 `vec4 RMS_NORM` / `RMS_NORM_MUL` 融合**
   - 一次 `vec4` 载入驻留寄存器，完成平方和归约 + 归一化 + 权重乘，省掉二次全局显存读取，实测命中 **`11,321` 次**（覆盖 128/256/2048 维全部规范层，非 16B 对齐自动安全回退，零干扰上游 `ADD_RMS_NORM_PARTIALS`）。
4. **`R8-1` Q6_K Dense `rows=2` + `subgroupShuffle`**：在 Qwen4 上 `output.weight` 已走更快的 `MMVQ Q8_1` 路径（`q6k_r2 = 0`），保留为其他非 MMVQ Q6_K Dense 模型的通用加速兜底。

---

## 三、关键排雷与实测否决记录

1. **`glslc` 头文件搜索顺序陷阱**：`glslc` 优先在输入 `.comp` 所在目录搜索 `#include`，导致编译上游 `.comp` 时误包含上游 `mul_mat_vec_base.glsl`。我们在 [round8-gen-shaders.py](../../patches/llama-cpp/round8-gen-shaders.py) 中通过 `_stage/` 目录隔离 + `-E` 预处理硬断言（强制校验存在 `gl_WorkGroupID.y / p.nei0`）彻底根治。
2. **FP32 归约结合律与 256 专家 MoE 蝴蝶效应的完整硬件取证**：
   - 在 35B 实机验收中，`q1` 最后一个词由“潮湿土壤”变为同义词“湿润土壤”，`q3` 全程一字不差。通过控制变量（`v2` vs `v4` 关 `MOE_SUM` 122 MB logits **0 bit 差异**）+ 本地 A770 逐位 `memcmp` 硬件测试，确认 `R8-2a / R8-2c / R8-3` 全部 **0 ULP 逐位一致**，唯一差异来自 `R8-2b`（`wg=64 → wg=16`）与 `R8-4`（`vec4` 累加）合法的 **`1.19e-6 ~ 1.43e-6`** IEEE-754 FP32 加法结合律差异，经 40 层 × 256 专家边界路由器放大为单个同义词替换，全词表 30,543,360 个 logit **0 NaN/Inf**，8/8 题回答质量全部正常。
3. **已被实测否决的路线（不建议重复尝试）**：
   - **直接开启 `--backend-sampling` + `GGML_VK_MAX_NODES_PER_SUBMIT=512`**（[round6_summary_bs.json](../../evidence/llama-cpp/phase4-round8/round6_summary_bs.json)）：反降 **`-0.309 tok/s`**（`45.680 → 45.371 tok/s`），因通用 GPU 采样链在 A770 上开销高于收益；
   - **合并 MTP 单次 `draft()`（`LLAMA_MTP_SINGLE_PASS=1`）**（[round7_summary.json](../../evidence/llama-cpp/phase4-round8/round7_summary.json)）：虽达成 123/123 0-ULP，但实测反降 **`-0.324 tok/s`**（`45.680 → 45.356 tok/s`），因破坏了双次小图的 CPU/GPU 重叠窗口。
