# Intel Arc A770 16GB + Ryzen 7 9700X × Qwen4-35B-A3B：`llama.cpp` Vulkan 终极收官与双引擎同题对决报告

> **硬件与软件口径**：Windows 11 · Intel Arc A770 16GB（`acm-g10` / Xe1，驱动 `32.0.101.9175`）· AMD Ryzen 7 9700X（8C/16T Zen 5, 512-bit AVX-512/VNNI）· 32 GB DDR5 · NVMe SSD  
> **模型与满配生产环境**：`OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf`（`qwen4exp` 40+1 层混合架构）+ `mmproj-f16` 视觉（858 MiB）+ `131,072` 上下文 + `q8_0` KV + 内置 `blk.40` MTP（`n_max=1`）+ MCP 工具代理（`:8080` + `:8081`）  
> **源码基线**：`llama.cpp b13024`（commit `2ed8d0971`）

---

## 一、终局核心结论（打破 `35–37 tok/s` 常规上限！）

此前我们通过 `llama.cpp` Phase-2 与 `Strata` Windows SYCL Phase 3.6 双引擎独立交叉实测，一度认为 A770-16GB + 9700X 上跑 `Uncensored Q4_K_M` 的常规稳态上限就在 **`35–37 tok/s`**。

本轮收官冲刺把 Strata 底层拆账挖出的真实带宽上限与架构启发反向移植回 `llama.cpp` Vulkan + Zen 5，通过 **WDDM 显存防逐出止血 + 3 刀单变量 Vulkan 算子手术 + `A770 GPU // 9700X CPU` 跨设备异步重叠 + 可选静态画像混合缓存**，**在满配 131K 上下文 + F16 视觉 + 零 WDDM 逐出前提下，将端到端稳态解码从 `33.70 tok/s` 直接拉升至 `39.59–40.22 tok/s`（`+17.5% ~ +19.1%`）**，不仅全面打破此前的 `35–37 tok/s` 天花板，更在 **短/中/长五题、真 64K、真 128K 四针大海捞针** 全线反超不含视觉模块的 `Strata` Windows SYCL！

### 1.1 同机同模型五题镜像 ABBA 终局总表（`A B C C B A` 干净内存热态复验）

统一口径：Strata Phase 2/3 同一批 5 题（`code` / `zh` / `en` / `logic` / `doc`，各 `220 tok`，`cache_prompt=false`），全满配（`131K + mmproj-f16 + q8_0 KV + MTP n_max=1 + draft_ubatch=256 + 256 MiB maxalloc + PRIO=1`），`Available RAM >= 10.7 GiB`：

| 档位 / 引擎版本 | `temp=0.0` 合并解码 (`tok/s`) | 相对 Phase-2 增益 | `temp=1.05` 生产采样 (`tok/s`) | 2K 文档 Prefill (`tok/s`) | `code` / `zh` / `en` / `logic` / `doc` (`temp=0`) | 与基线贪婪一致 | 整卡 Ded / 进程 Shr (MiB) |
|---|---:|---:|---:|---:|---|---|---:|
| **Phase-2 现役基线** (`base_nc23`) | `33.70` `[33.77, 33.64]` | 基准 | `31.44` `[31.51, 31.36]` | `568.6` | `34.7 / 31.2 / 32.1 / 35.9 / 35.2` | 5/5 | `15,750 / 394` |
| **终版主力 `3C`** (`ncmoe=23` + 算子手术 + `GPU//CPU` 异步重叠，**默认生产**) | **`39.59`** `[39.57, 39.61]` | **`+5.89 (+17.46%)`** | **`36.73`** `[36.77, 36.70]` (**`+16.86%`**) | **`577.1`** (`+8.5`) | **`40.5 / 36.7 / 37.6 / 42.3 / 41.6`** | **5/5（`0.0000e+00` 零误差）** | `15,769 / 394` |
| **终版可选 `3A`** (`ncmoe=30 + 3000M` 静态 `rank.csv` + 异步重叠) | **`39.88`** `[39.89, 39.87]` *(三方对决峰 `40.22`)* | **`+6.17 (+18.32%)`** | `36.09` `[36.11, 36.07]` (`+14.81%`) | **`579.0`** (`+10.4`) | `40.0 / 37.3 / 36.6 / 44.3 / 42.3` | 0/5*（跨设备浮点微差） | **`15,741 / 393`** |

> **为什么默认生产定型为 `3C` 而非 `3A`？**  
> 1. **真实生产采样（`temp=1.05`）下 `3C` 反而净胜 `3A` `+0.64 t/s`**（`36.73` vs `36.09 t/s`）；  
> 2. **0 ULP 位精确等价**：`3C` 对 Phase-2 基线在 `short / long / vision×3`（含 non-MTP 与 MTP）全部 `240/240` token 逐位零差异（`max_logprob_diff = 0.0000e+00`）；  
> 3. **零分布偏移与零外部依赖**：`3C` 不依赖特定模型的离线 `rank.csv`，对 `code`、`en` 以及真 64K 长台账均领先 `3A`，且冷启动快 `2.5 s`，开箱兼容任意 MoE 模型。`3A` 静态画像能力完整保留在 `llama.dll` 与配置项中作为可选开关。

---

## 二、视频收官素材：`llama.cpp` Vulkan 终版 vs `Strata` Windows SYCL 终极同题对决

同一台主机、同一份 `OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf`、同一批五题与同一份 **65,275 / 130,800 tok 仓库季度台账四针大海捞针**（松柏 `714628/37`、星湖 `283941/68`、玉泉 `965172/42`、白塔 `431859/56`，合计 **`203`**）：

| 对决维度 | `llama.cpp` Phase-2 基线 | **`llama.cpp` 终版 `3C`（生产默认）** | **`llama.cpp` 终版 `3A`（静态画像可选）** | `Strata 0.1.78` Windows SYCL Phase 3 |
|---|---:|---:|---:|---:|
| **生产功能完整性** | 131K + F16 视觉 + WebUI + MCP | **131K + F16 视觉 + WebUI + MCP** | **131K + F16 视觉 + WebUI + MCP** | 纯文本 CLI（无视觉 / 无 MCP） |
| **短/中五题解码 (`temp=0`, MTP=1)** | `33.70 tok/s` | **`39.59 tok/s`**（`+3.10` vs Strata） | **`39.88–40.22 tok/s`**（`+3.4–3.7` vs Strata） | `36.49–36.72 tok/s` *(4K 无视觉)* |
| **2K 文档预填充 (`doc_pp`)** | `568.6 tok/s` | **`577.1 tok/s`**（**`1.63×`** vs Strata） | **`579.0–582.7 tok/s`**（**`1.65×`**） | `353.6 tok/s` *(Phase 3.5 优化后)* |
| **真 64K (`65,275` tok) 预填充** | — | `292.77 tok/s` (`223.0 s`) | `289.76 tok/s` (`225.3 s`) | **`384.42 tok/s`** (`169.8 s`, 无视觉) |
| **真 64K (`65,275` tok) 解码** | — | **`39.05 tok/s`** (`96.4%` 接受) | `38.17 tok/s` (`96.4%` 接受) | `36.35 tok/s` (`96.4%` 接受) |
| **真 64K 四针检索 + 求和 `203`** | — | **PASS (`4/4 + 203`)** | **PASS (`4/4 + 203`)** | **PASS (`4/4 + 203`)** |
| **真 128K (`130,800` tok) 预填充** | — | `229.68 tok/s` (`569.5 s`) | `228.83 tok/s` (`571.6 s`) | **`369.26 tok/s`** (`354.2 s`, 无视觉) |
| **真 128K (`130,800` tok) 解码** | — | **`34.65 tok/s`** (`94.6%` 接受) | **`35.72 tok/s`** (`91.2%` 接受) | `34.48 tok/s` (`96.4%` 接受) |
| **真 128K 四针检索 + 求和 `203`** | — | **PASS (`4/4 + 203`)** | **PASS (`4/4 + 203`)** | **PASS (`4/4 + 203`)** |
| **128K 运行最低可用主存 (`32 GB`)** | — | **`10.34 GiB`**（`WS 12.49 GiB`） | `9.98 GiB`（`WS 12.64 GiB`） | `9.99 GiB`（`WS 12.33 GiB`） |
| **长尾文件缺页卡顿** | 无 | **无（0 重分配）** | **无（0 重分配）** | 32 GB 下冷专家偶尔长尾 `567 ms` |

### 演进里程碑全景（从初始默认到终极封板）

| 阶段 | 关键技术 | 2K Prefill (`tok/s`) | 五题稳态 Decode (`tok/s`) | 累计倍率 |
|---|---|---:|---:|---:|
| **起点**：默认 SYCL（无 MTP） | 官方默认 | `117–137` | `17.2–19.9` | `1.00×` |
| **Phase-1**：A770 Vulkan XMX + 双队列 | 302 融合 + 硬件 FP16 XMX + CCS/RCS | `488.2` | `33.7–35.0` | `1.8×` |
| **Phase-2**：Zen 5 512-bit VNNI + 显存回收 | `_nc` 多列微核 + `-ctkd/v q8_0` + `draft256` | `568.6` | `33.70` *(干净热态四轮基线)* | `1.8×` |
| **Step 2A**：Vulkan 算子定点手术 (`s3b2`) | `NUM_COLS>=2` 权重提升 + `SIGMOID_MUL` 恢复 + `Q8_0` 128-GRF 止血与 32-bit 合并读 | `577.9` | **`36.89`**（`+3.19`） | `2.0×` |
| **Step 3C（终版默认）**：跨设备异步重叠 | `A770 GPU ffn_shexp // 9700X CPU MoE` 真双硬件并行（`0 ULP` 位精确） | **`577.1`** | **`39.59`**（峰 `39.94`，`+5.89`） | **`2.15×`** |
| **Step 3A（可选档）**：静态 `rank.csv` 混合缓存 | `ncmoe=30 + 3000M` 分层静态预填（`slot_map_dev` 驻留显存、`0` 重分配） | **`579.0–582.7`** | **`39.88–40.22`**（`+6.17`） | **`2.17×`** |

---

## 三、本轮合入的 5 项高收益优化详解（逐刀单变量实证）

### 1. 驱动 `32.0.101.9175` 碎片显存巨块逐出根治（零代码）
- **问题定位**：升级 Intel 驱动 `32.0.101.9175` 后，日常桌面占用 `1.6–1.8 GiB` 显存时，Vulkan 默认 4 GiB 巨块分配器导致整块缓冲被 WDDM 静默驱逐到系统共享显存，吞吐瞬间腰斩。
- **解法**：在 `llm-manager.ps1` 中集成 `GGML_VK_FORCE_MAX_ALLOCATION_SIZE=268435456`（`256 MiB` 切片）+ `GGML_VK_ENABLE_MEMORY_PRIORITY=1`，并在 `/health` 就绪后执行 `EmptyWorkingSet` 释放 Windows mmap 遗留的 GPU 权重死页（可用物理内存从 `1.5 GiB` 恢复至 **`10.3–10.9 GiB`**，彻底消除磁盘硬缺页噪声）。

### 2. 手术 1：`mul_mat_vec.comp` 编译期特化 `#ifdef MUL_MAT_VEC_MULTI_COL`（**`+2.57 tok/s / +7.79%`**）
- **根因**：原版 `mul_mat_vec.comp` 将 `for (uint j = 0; j < NUM_COLS; ++j)` 写在最外层，导致 MTP `n >= 2` 验证步对每个 `Q8_0` / `F32` / `Q4_K` / `Q6_K` 权重解量化并读取 GDDR6 达 `NUM_COLS` 次。
- **解法**：遵守 Phase-1 铁律（绝不在共用 shader 里写运行期 `if (NUM_COLS > 1)`），新增独立编译变体 `MUL_MAT_VEC_MULTI_COL`（`vulkan-shaders-gen.cpp` 生成 96 个 `*_multicol*.spv`，`ggml-vulkan.cpp` 仅在 `i > 0` 即 `NUM_COLS >= 2` 时绑定），保证 **372/372 个 `NUM_COLS == 1` 基线 SPIR-V 一字节未改**！
- **实测**：`lm_head n=2` 从 `2.075 ms -> 1.526 ms`；4 轮 ABBA `32.98 -> 35.55 tok/s`（`+2.57 t/s`，5/5 逐字符一致）。

### 3. 手术 1b：恢复 `n >= 2` 断裂的 30 处 GDN `SIGMOID_MUL` 融合（`+0.06 tok/s`，图更干净）
- **根因**：Qwen4 GDN 的 `z_2d = ggml_view_4d(z, 128, 32, n, 1, ...)` 在 `n >= 2` 时为行连续而非全连续，`ggml_vk_can_fuse_unary_mul` 的 `ggml_is_contiguous_1` 误拒导致 30 处融合断裂。
- **解法**：`ggml-vulkan.cpp` 放宽为 `ggml_is_contiguous_rows`（经 16 组 `2d/4d × norm/swap × n=1..4` 逐元素校验全绿，`nmse=2.4e-15`），真 MTP 步 `SIGMOID_MUL` 次数从 `52 -> 82` 完整恢复。

### 4. 手术 3：`Q8_0` 128-GRF 溢出悬崖修复 + 32-bit `data_a_u32` 合并读取（**`+0.98 tok/s / +2.74%`**，追平 Strata `lm_head` 带宽！）
- **根因**：独立微基准 `bench_q8_vk.py` 抓出 A770 在 `rm_q8 = 4` 下于 `n=3, 4` 触发 **3.6×–5.3× 128-GRF 寄存器溢出悬崖**（`lm_head n=4` 高达 `6.297 ms`），同时 `Q8_0` 内循环做了 4 次非合并 16-bit 读与 4 次 `unpack8`。
- **解法**：
  1. `ggml-vulkan.cpp` 将 Intel `rm_q8` 改为 `i < 2 ? 2*rm_stdq : 1*rm_stdq`（`n=1,2` 保 4 行、`n>=3` 降 2 行防溢出）；
  2. `mul_mat_vec_iface.glsl` + `mul_mat_vec.comp` 新增 `A_U32` 绑定，在 `Q8_0` `K_PER_ITER==8` 路径用 2 次无条件合并 32-bit 读取 + 2 次 `unpack8` 替代 4 次 16-bit 读（偶数块带 OOB 安全 16-bit 尾字）。
- **实测**：
  - `lm_head n=1` 实测 **`1.392 ms（388.2 GB/s`**, 追平 Strata SYCL 的 `1.363 ms`！）；`lm_head n=2 = 1.419 ms（380.8 GB/s）`；`lm_head n=4` 从 `6.297 -> 1.930 ms`（**`3.26×` 提速**）；
  - 真 MTP `n=2` GPU 总耗时从 `30.584 -> 27.37 ms`（峰 `26.89 ms`，`-10.5%`）；
  - 4 轮 ABBA `35.91 -> 36.89 tok/s`（`+0.98 t/s`，`verify_vk_ops` 零误差 `nmse=0.000e+00`）。

### 5. Step 3C & 3A：`A770 GPU // 9700X CPU` 跨设备异步重叠（**`+2.88 tok/s / +8.06%`**）+ 可选静态 `rank.csv` 分层缓存
- **3C 跨设备异步重叠架构**（`ggml-backend.cpp` + `llama-graph.h/cpp` + `qwen4exp.cpp`）：
  - 原版在 CPU MoE 层执行 `[GPU Attn+Router] -> 阻塞同步 -> [CPU MoE（GPU全程空转）] -> [GPU ffn_shexp + ADD]`；
  - 改造后在 `qwen4exp.cpp` 中将与 Router 独立的 `ffn_shexp` 展开顺序移至 Router 之后、CPU MoE 之前；并在 `ggml_backend_sched_split_graph` Pass 5.5 自动将不馈送下一 CPU split 的 GPU 尾段切分为独立 `S_b`（严格保护 `TOPK_MOE` 融合不分裂）；
  - `ggml_backend_sched_prefetch_inputs` 随即在 `S_b` 前将 `{cur, ids, weights}` 异步 DMA 至 `Vulkan_Host` 锁页内存并立刻提交 `S_b`，从而实现 **A770 GPU 算 `ffn_shexp`（+ 缓存热专家）与 9700X CPU 算冷专家的真双硬件并行**！
  - 单变量 4 轮热态 ABBA 净胜 **`+2.88 tok/s`（`35.78 -> 38.66 tok/s`，`+8.06%`，单轮破 `39.92`）**，且 **`0` 图重分配、`0.0000e+00` 零误差位精确**！
- **3A 静态 `rank.csv` 混合分层缓存**（`llama-moe-cache.cpp` + `mul_mat_vec.comp` `expert_skip` 早退）：
  - 启动期按 `rank.csv` 热度在预算内一次性预填每层独立 GPU bank（每张量 `<= 144 MiB < 256 MiB`，完美兼容 WDDM 切片），`slot_map_dev` 常驻显存、`n_zero=0`、`expert == -1` 在 `mul_mat_vec.comp` 入口直接早退零访存、运行时 `0` 次 PCIe 专家上传与 `0` 次 LRU；
  - 同步定位并根治 `ids` 在 `n=1 ↔ n=2` 切换因 `ggml_is_contiguous` 差异导致的 `37` 次图重分配（统一 `ggml_cont` 后降至 `0` 次）；
  - 与 3C 异步重叠叠加后，在 `ncmoe=30 + 3000M` 处创下 **`40.22 tok/s`**（`logic=44.41`, `doc=42.61`, `128K=35.72 tok/s`）的最高峰值（保留为可选参数 `moe_cache_profile`）。

---

## 四、已验证否决 / 回退项完整记录（严守单变量止损红线）

| 否决项 | 测试表现与否决根因 | 处置 |
|---|---|---|
| **手术 2 (`s2` `groups_y` 打包 + `MUL_MAT_ID_MUL` 融合)** | 4 轮 ABBA 倒退 `-0.21 t/s`（`36.42 -> 36.22`）：`div/mod` 增加 live VGPR 并破坏 L2 专家访存局部性 | 彻底回退 |
| **手术 2b (仅 `MUL_MAT_ID_MUL` `scale_offset` 融合)** | 4 轮 ABBA `-0.05 t/s`（`36.33 -> 36.28`），无净收益 | 彻底回退 |
| **手术 3 变体 (`rm_q8=1` / 动态 `unroll_count` / `FORCE_MMVQ`)** | `rm_q8=1` 使 `lm_head n=4` 慢 27%；非常量 `unroll_count` 破坏 `[[unroll]]` 使 `n=3` 慢 44%；DP4A `MMVQ` 慢于合并 u32 路径 | 立即回退 |
| **MSVC `_M_X64` `_mm_pause()` + `-Cb 0x5555`** | 4 轮 ABBA 使 Decode 暴跌 **`-2.08 t/s` (`-5.79%`)**：Zen 5 上 `PAUSE` 延迟达 65–140 周期，拖慢 69 次/步线程屏障唤醒 | 彻底回退，保持 Phase-2 原版 CPU DLL |
| **动态多步 MTP (`n_max=2/3` + `--spec-draft-p-min`)** | `temp=0` 与 `temp=1.05` 镜像 ABBA 全败于 `n_max=1`（`34.21` vs `33.81 / 32.27`）：`common/speculative.cpp:2340` 对首枚草稿 `i==0` 同样截断，拖垮 `zh/en` | 维持 `mtp_draft_n_max=1` |
| **Step 2B (`128K` 量化 KV `dequant_transpose -> xe_fa_prefill`)** | Qwen4 10 层 QSA 展开 `dequant_kv_sz` 高达 `4.0 GiB`，撞死 `256 MiB` 限制且上游 PR 25494 已记录 Xe1 退化 | 叫停跳过 |
| **Step 3B 全 40 层全局静态缓存 (`ncmoe=40 + 7750M`)** | 镜像三方对决 `38.84 t/s`（比 `3C` 低 **`-0.95 t/s`**）：`23 -> 40` 增加 `+17` 次 WDDM GPU↔CPU 同步税，抵消命中率收益 | 否决作为默认档 |
| **混合 KV `K4V4` / `K8V4` 压 `ncmoe=22`** | 桌面常驻下 `nc22_k4v4` 共享显存仍冲至 `1,910 MiB`、`2K pp` 跌至 `239.9 t/s` | 维持 `ncmoe=23 + K8V8` 为默认生产档 |

---

## 五、全套验收门禁与补丁清单

| 验收门禁 | 覆盖范围 | 实测结果 |
|---|---|---|
| **算子逐元素对拍 (`verify_vk_ops.py`)** | `mmv` + `mmid`（含 `-1` 跳槽）+ `smul` 共 85 张量 + 16 组 strided 视图 | **ALL PASS**（相对基线 Vulkan `nmse=0.000e+00`） |
| **矩阵精度门禁 (`matmul.py`)** | `F16 / Q4_0 / Q8_0 / Q4_K / Q6_K` × `small / ragged / prefill`（15 组合） | **15/15 PASS**（已部署生产目录复验通过） |
| **端到端贪婪与视觉等价 (`step4_greedy_verify.py`)** | `--reasoning off`，`short / long / vision×3`，non-MTP & MTP（240 tok） | **`3C` 240/240 全匹配，`max_logprob_diff = 0.0000e+00`** |
| **真 64K / 128K 四针大海捞针 (`step4_longctx_needle.py`)** | `65,275` & `130,800` tok 仓库台账，`3C` 与 `3A` 双跑 | **4/4 全部 `PASS (4/4 + 203)`** |
| **生产全链路闭环 (`step4_prod_e2e.py`)** | `llm-manager.ps1 start` → `:8080/health` + `:8081/proxy/status` → MCP 文本 + 视觉推理 → `stop` | **ALL PASS** |

### 3 份正交源码补丁（均基于 `llama.cpp b13024` / `2ed8d0971`，零文件冲突）
1. `patches/llama-cpp/vulkan-a770-qwen4-opt.patch`（9 文件，`ggml/src/ggml-vulkan/`）：Phase-1 XMX + CCS/RCS + 融合 + Step 2A `MUL_MAT_VEC_MULTI_COL` + `SIGMOID_MUL` 恢复 + `Q8_0` 128-GRF/u32 合并读 + `expert_skip` 早退；
2. `patches/llama-cpp/cpu-zen5-qwen4-opt.patch`（8 文件，`ggml/src/ggml-cpu/`）：Phase-2 Zen 5 512-bit AVX512-VNNI + `_nc` 多列微核 + 双桶无锁专家并行；
3. `patches/llama-cpp/hetero-overlap-static-cache.patch`（5 文件，`ggml-backend.cpp` + `src/`）：Step 3C `GPU // CPU` 跨设备异步重叠 + Step 3A 可选静态 `rank.csv` 分层缓存（默认关闭）。
