# Qwen4-35B-A3B-Uncensored 第二阶段：Zen 5 CPU 算子与 CPU/GPU 异构协同优化交接报告

> 更新日期：2026-12-08  
> 适用机型：AMD Ryzen 7 9700X (8C/16T Zen 5, 512-bit AVX-512 / VNNI / VBMI / BF16) + Intel Arc A770 16GB (`16,258 MiB`) + 32 GB DDR5 + NVMe SSD  
> 适用模型：`OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf`（40+1 层 `qwen4exp`, 256 选 8 MoE, `ffn_hidden=512`）+ `mmproj-f16` + MTP `n_max=1` + MCP 代理  
> 现役状态：**Phase-1 Vulkan XMX DLL 零改动完整保留；Phase-2 Zen 5 位精确 `ggml-cpu-zen4.dll` 与零溢出生产配置已通过全量验收并部署上线。**

---

## 1. 交付产物与备份位置

| 产物 / 文件 | 路径 | SHA-256（前 12 位） | 说明 |
|---|---|---|---|
| **现役 Zen 5 优化 CPU DLL** | `F:\LocalLLM\runtime-opt-vulkan\ggml-cpu-zen4.dll` | `4E1D35F44B8A` | MSVC 14.44 + AVX512-VNNI/VBMI/BF16；`ggml_backend_score() = 1984`；全算子与整模型位精确（`0.000000`） |
| **独立 CPU 源码补丁** | `F:\LocalLLM\cpu-zen5-qwen4-opt.patch` | `01C97013F523` | 仅含 `ggml/src/ggml-cpu/` 下 8 个文件（`+1270 / -181` 行），与 `vulkan-a770-qwen4-opt.patch` 完全正交，已验证 `git apply --check --reverse` 通过 |
| **现役 Phase-1 Vulkan DLL** | `F:\LocalLLM\runtime-opt-vulkan\ggml-vulkan.dll` | `343002E8C0B4` | 与基线备份完全一致，零回归 |
| **原版基线备份** | `F:\LocalLLM\cpu-zen5\baseline\ggml-cpu-zen4.dll` | `B99931437EFD` | 原版 `llama.cpp b13024` Clang 编译件，一键回退用 |
| **独立 CPU 构建目录** | `F:\LocalLLM\llama.cpp-build-cpu\` | — | 不污染 `llama.cpp-build-vk`；增量重编耗时 ~3 秒 |
| **生产配置与管理脚本** | `F:\LocalLLM\config.json`、`F:\LocalLLM\llm-manager.ps1` | — | 已合入 `ncmoe=23`、MTP 草稿显存回收（`-ctkd q8_0 -ctvd q8_0 --spec-draft-n-ubatch 256`）与 Zen 5 物理核独占绑核（`-t 8 -tb 8 -C 0x5555 -Cb 0x5555 --poll 50 --poll-batch 50`） |
| **全部评测脚本与原始日志** | `F:\LocalLLM\cpu-zen5\scripts\`、`F:\LocalLLM\cpu-zen5\logs\` | — | 含逐元素微基准、边界测试、贪婪校验、多轮交替 `llama-server` A/B JSON |

---

## 2. 根因剖析与四大关键突破

### 突破 A：Zen 5 全宽 512-bit AVX512-VNNI + 零溢出专家并行 `MUL_MAT_ID`（`cpu-zen5-qwen4-opt.patch`）
针对 `ggml/src/ggml-cpu/` 进行了 3 个阶段的系统级改造，**全部保持与原版 Clang `ggml-cpu-zen4.dll` 逐 bit 等价（`nmse = 0.00e+00`）**：
1. **Stage 3.1 — Tiled Prefill 微核重写 + AVX-512 激活量化（`tiled-kernel.cpp`, `arch/x86/quants.c`, `ggml-cpu.c`）**：
   - 重写 `tiled_run_micro_vnni_8x16`：用 `_mm512_broadcastd_epi32(_mm_loadu_si32(p))` 消除 MSVC 标量跨域广播与 64 次寄存器搬运，展开 4 路独立 `vpdpbusd` 累加链（依赖深度 32 -> 8 cycles，0 ZMM 溢出）；保留精确 `_mm512_add_ps(..., _mm512_mul_ps(...))` 尾声确保与原版位精确。
   - 重写 `tiled_repack_src1` 为无溢出的 lane 内 `unpack32/unpack64 + shuffle_i32x4` 16×16 转置；VNNI 路径剔除无效 AVX2 `ACTBIAS` 求和。
   - 新增 512-bit AVX-512 `quantize_row_q8_K`，并将 `MUL_MAT_ID` 的 `from_float` 改为按行并行（消除 `down_exps ne10=512` 时 10/12 线程空转与 292B 伪共享）。
2. **Stage 3.2 — 双桶专家并行调度 + 单线程整专家 L1D 热面板（`ggml-cpu.c`, `tiled.h`, `tiled.cpp`）**：
   - Qwen4 每专家仅 512 行，原版按行跨线程切分每层触发数百次全线程池 barrier 且重复解包 `src1`。改造为按活跃专家动态无锁队列（`atomic_fetch_add` 按 `cne1` 降序分发），超高热专家自动回落到重专家桶；新增 `ggml_compute_forward_mul_mat_id_tiled_st`，`PANEL_ROWS=32` 驻留 Zen 5 48 KB L1D，将 `src1` 解包/转置次数在 `gate_up` 降低 8×、在 `down` 降低 32×；同步将 `Q4_K`/`Q6_K` `tiled_unpack_src0` 升级为 512-bit AVX-512。
3. **Stage 3.3 — 512-bit AVX512-VNNI `vec_dot` 与多列权重复用 `_nc`（`quants.h`, `arch/x86/quants.c`, `ggml-cpu.c`）**：
   - 为 `Q4_K` 和 `Q6_K`（`Q4_K_M` 中大量 `ffn_down_exps` 为 `Q6_K`）新增原生 512-bit `_mm512_dpbusd_epi32` 单列与多列（`nc=1..4`）点积内核，单个权重块只解包一次复用至最多 4 个 token；通过先将 16 路精确 `int32` 折叠为 8 路 `sumi256` 再转 FP32 累加到 `__m256 acc`，**兼得 512-bit VNNI 满血吞吐与 0 ULP 位精确**。
4. **MSVC 打包与后端评分修复（`CMakeLists.txt`, `llamafile/sgemm.cpp`）**：
   - 修复上游 MSVC 漏设 `GGML_AVX512_VBMI` / `GGML_AVX2` 等宏导致 `ggml_backend_score()` 仅 1673（输给 `cooperlake.dll` 1728）的缺陷，恢复满分 **`1984`**；修复 `sgemm.cpp` 3 处 MSVC `(__m512bh)` 强转。

### 突破 B：MTP 草稿上下文显存回收 + WDDM 隐性显存悬崖根治（零代码高 ROI）
- **定位隐藏显存黑洞**：原生产 `llama-server`（`ncmoe=22 + 131K + mmproj-f16 + MTP`）的 `blk.40` 草稿上下文默认使用 F16 KV（`320 MiB`）与 `ubatch=1024`（`571 MiB` 计算缓冲），总 Vulkan 缓冲高达 **`15,526 MiB`**。只要 Windows 桌面 + 浏览器 + IDE 占用达到日常的 `~1.5–1.6 GiB` 专用显存，WDDM 就会把 `616 MiB` 主 Vulkan 计算缓冲逐出到系统共享内存（`Shr` 从 `1,300` 飙升至 `1,933–2,570 MiB`），导致 Prefill 直接腰斩（`500 -> 256 t/s`）！
- **根治方案**：
  - 添加 **`-ctkd q8_0 -ctvd q8_0 --spec-draft-n-ubatch 256`**，零精度/接受率损失地从 `blk.40` 回收 **`564.7 MiB`** 显存（草稿 KV `320 -> 170 MiB`，草稿计算缓冲 `571 -> 156 MiB`）。
  - 配合 **`ncmoe=23`**（再省 `432 MiB`，`buf = 14,115 MiB`，较旧生产 **`-1,411 MiB`**），即使桌面常驻 `1.65 GiB` 显存，`Dedicated = 15.27–15.48 GiB`、`Shared = 1,318–1,425 MiB`，**100% 杜绝 WDDM 计算缓冲逐出**；系统 RAM 同步下降 **`-1.23 GiB`**（`24.27 -> 23.04 GiB`）。
  - *注：若关闭浏览器/IDE 使桌面空闲显存降至 `< 800 MiB`，可按需手动将 `config.json` 中 `ncmoe` 调回 `22` 或 `21`（已内置草稿显存回收）以换取额外 ~`+0.6–0.8 t/s` Decode。*

### 突破 C：Zen 5 物理核独占绑核（`-t 8 -tb 8 -C 0x5555 -Cb 0x5555 --poll 50 --poll-batch 50`）
- 优化前原版 AVX2 代码吃不满 Zen 5 单核端口，因此 `-tb 12` 靠 SMT 超线程补吞吐；
- 升级至本版 512-bit AVX512-VNNI + L1D 热面板内核后，**单线程即可吃满单个 Zen 5 物理核的 512-bit 执行端口与 48 KB L1D 缓存**。实测 `-tb 8 -C 0x5555 -Cb 0x5555` 在 Short / Medium / Long / Vision 全部 4 类负载上全面击败 `-tb 12` 与 `-tb 16`（`M(2340)` 额外 `+19–23 t/s`），同时为 Windows 与 Intel Vulkan 驱动线程留出 8 个空闲逻辑核。

### 突破 D：Step 4 Vulkan FWHT 队列切换核查（已证伪并回退）
- 按计划排查了 `ggml-vulkan.cpp:16613`（排除 FWHT 避免 MTP `n=2` 下 Split 22 从 RCS 切到 CCS）。经 `vk_perf_step4_new.log` 与 3 轮交替 `llama-bench` 验证，Split 22 的 `MUL_MAT_VEC` 在 RCS 上为 `12.54 ms`，挪到 CCS 后变慢至 `14.88 ms`（`+2.34 ms/tok`，`tg128` 稳定回退 `-0.56` 至 `-0.89 t/s`）。已彻底回退，`ggml-vulkan.dll` 零改动。

---

## 3. 性能实测对比（微基准 + 端到端交替 A/B）

### A. CPU MoE 单算子微基准（`bench_mmid_cpu.py`, 12T，vs 原版 Clang `ggml-cpu-zen4.dll`）

| 算子形态 | `tok` | 原版 Clang (`ms`) | **本版 Zen 5 (`ms`)** | 加速比 | 算力 / 带宽 | 逐元素误差 (`nmse / max`) |
|---|---:|---:|---:|---:|---:|---:|
| `gate_up Q4_K` | 512 | 6.93 | **4.68** | **+48%** | 1,837 GFLOP/s | **`0.00e+00 / 0.00e+00`** |
| `gate_up Q4_K` | 1024 | 10.33 | **6.67** | **+55%** | **2,578 GFLOP/s** | **`0.00e+00 / 0.00e+00`** |
| `gate_up Q6_K` | 512 | 10.12 | **5.41** | **+87%** | 1,588 GFLOP/s | **`0.00e+00 / 0.00e+00`** |
| `gate_up Q6_K` | 1024 | 13.45 | **7.09** | **+90%** | **2,423 GFLOP/s** | **`0.00e+00 / 0.00e+00`** |
| `down Q4_K` | 64 (8T) | 3.19 | **2.41** | **+32%** | 54.9 GB/s (DDR5 顶墙) | **`0.00e+00 / 0.00e+00`** |
| `down Q4_K` | 1024 | 11.21 | **8.46** | **+33%** | 2,032 GFLOP/s | **`0.00e+00 / 0.00e+00`** |
| `down Q6_K` | 64 (8T) | 4.14 | **3.49** | **+19%** | 55.0 GB/s (DDR5 顶墙) | **`0.00e+00 / 0.00e+00`** |
| `down Q6_K` | 512 | 10.13 | **6.53** | **+55%** | 1,315 GFLOP/s | **`0.00e+00 / 0.00e+00`** |
| `down Q6_K` | 1024 | 13.45 | **8.79** | **+53%** | 1,955 GFLOP/s | **`0.00e+00 / 0.00e+00`** |
| `down Q6_K` | 1 (热态) | 0.0384 | **0.025** | **+54%** | 272 GB/s (L3 命中) | **`0.00e+00 / 0.00e+00`** |

### B. 真实生产 `llama-server` 端到端交替 A/B（`ctx=131072 + mmproj-f16 + MTP n_max=1 + --reasoning off + STREAM_K=1`，桌面常驻 `1.60 GiB` 显存下实测）

| 方案（来源日志） | 短提示 `pp` (`49 tok`) | 中提示 `pp` (`2,340 tok`) | 长提示 `pp` (`4,684 tok`) | 视觉 `pp` (`118 tok`) | MTP `tg` 范围 | Vulkan 总缓冲 | 专用 / 共享显存峰值 | 进程内存 WS |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 旧生产基线（Phase-1 干净桌面历史值，`ncmoe=22`） | 93.77 t/s (`44 tok`) | 488.18 t/s (`1,378 tok`) | 527.09 t/s (`4,197 tok`) | 131.17 t/s (`138 tok`) | 33.7–35.0 t/s | 15,526 MiB | 14,201 / 1,930 MiB | ~24.3 GiB |
| 旧生产基线（当前 1.6G 桌面同场，`step5_3` 2 轮均值） | 90.7 t/s | 256.4 t/s *(WDDM 逐出)* | 253.4 t/s *(WDDM 逐出)* | 95.5 t/s | 30.3–32.2 t/s | 15,526 MiB | 15,283 / **2,570 MiB** | 24.27 GiB |
| 零溢出同点原版 Clang（`base_nc23+d256`, `step5_5` 2 轮均值） | 124.2 t/s | 505.2 t/s | 513.6 t/s | 125.4 t/s | 30.8–35.7 t/s | 14,115 MiB | 15,482 / 1,320 MiB | 23.07 GiB |
| **本版上线配置（Zen 5 DLL + `nc23+d256` + `tb8 pin`, `step5_5` / `test_nc23`）** | **136.5–140.9 t/s** | **555.6–576.5 t/s** | **565.3–581.5 t/s** | **138.2–140.1 t/s** | **33.1–36.0 t/s** | **14,115 MiB (`-1,411`)** | **15,443–15,478 / 1,318 MiB (`-612`)** | **23.04 GiB (`-1.23G`)** |

> **端到端净收益总结**：
> - 相比**同点零溢出原版 Clang CPU DLL**（纯 CPU 算子 + 物理核绑核贡献）：短提示 **`+11.7%`**（峰值 `+19.3%`）、中提示 **`+10.0%`**（峰值 `+14.4%`）、长提示 **`+11.6%`**（峰值 `+12.7%`）、MTP Decode 高达 **`35.2–36.0 t/s`**。
> - 相比**旧生产 Phase-1 基线**：在日常桌面 1.6 GiB 显存占用下**彻底根治 WDDM 共享显存溢出**（Prefill 从 `254 -> 573 t/s`, **`+126%`**）；即使对比 Phase-1 干净桌面基线也全面超越（短 `+48%`、中 `+16%`、长 `+10%`、视觉 `+6%`、Decode `+1 t/s`），且 **Vulkan 显存省 `1,411 MiB`、共享显存省 `612 MiB`、内存省 `1.23 GiB`**。

---

## 4. 正确性与红线验收记录

1. **单算子与极端边界测试（`verify_edge_cases.py`）**：
   - 覆盖 `Q4_K` & `Q6_K`、`gate_up` / `down` / 非 16 对齐 `ragged_m` / 极端倾斜路由 `skewed` / `masked_neg1`、`nth=1/8/12`、`tok=1,3,5,7,15,17,33` 全部用例 **100% 通过，且全部达到 `nmse=0.00e+00, max=0.00e+00` 位精确**。
2. **全模型 `llama-server` 贪婪逐 token 校验（`step5_1_greedy.py`, `--reasoning off`）**：
   - `NEW ncmoe=22` vs `BASE ncmoe=22`：`short`、`long`（1,171 tok）、`vision` / `vision-2` / `vision-3`（126 tok）全部 **24/24 逐 token 一致且 `max_abs_chosen_logprob_delta = 0.000000`**！
   - `NEW ncmoe=21 + MTP n_max=1 + draft256` vs `BASE ncmoe=21 + MTP n_max=1 + draft256`：全部 5 项 **24/24 逐 token 一致且 `max_abs_chosen_logprob_delta = 0.000000`**，且 `vision` 3 次 100% 确定性。
3. **生产服务全链路验证**：
   - `llm-manager.ps1 -Action start` 6 秒就绪，`:8080/health`、`8081/proxy/status`（`web-search` 7 工具就绪）与实测推理通过，实测显存水位 `Dedicated = 15,268.8 MiB / Shared = 1,425.0 MiB`，零溢出；全部红线参数（`mlock=false`、`load_mode=mmap`、`lazy_mode=on`、`moe_cache_mib=0`、`xtc_probability=0`、`repeat_last_n=512`、`dry_penalty_last_n=8192`）原样保留。

---

## 5. 已测试并否决的方向（避免后续重复踩坑）

| 否决方向 | 实测结论 |
|---|---|
| `--moe-cache-mib` + `--moe-cache-cpu-share` | Step 2.3 全量扫参 10 组配置，`tg` 均从 `34.1–34.5 t/s` 暴跌至 `13.4–25.5 t/s`（Qwen4 256 专家高度分散，PCIe 动态换入开销远大于收益），保持 `moe_cache_mib = 0`。 |
| `-ot` 按 `Q6_K` 或纯 `Q4_K` 层手动重排 | Step 2.2 实测打乱层序会破坏连续 Vulkan 计算图与显存对齐，收益为负，不启用。 |
| `CPU_REPACK`（`--no-host 1` / `--repack`） | Step 1 实测对 MoE `MUL_MAT_ID` 反降速 `-36%` 至 `-54%` 且多占 `+7.17 GiB` 物理内存，严禁开启。 |
| `ggml-vulkan.cpp:16613` 排除 FWHT 队列切换 | Step 4 实测 Split 22 `MUL_MAT_VEC` 迁入 CCS 后耗时 `+2.34 ms/tok`，`tg128` 稳定回退 `-0.6` 至 `-0.9 t/s`，已回退。 |
| `--poll 100` 持续满旋 | 在 Windows + Vulkan 下饿死驱动线程并触发热功耗墙降频，保持 `--poll 50 --poll-batch 50`。 |

---

## 6. 一键重编、回退与后续可选空间

```powershell
# 增量重编 Zen 5 ggml-cpu.dll (约 3 秒)
cmd.exe /c 'call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul && cmake --build F:\LocalLLM\llama.cpp-build-cpu --target ggml-cpu -j 12'
Copy-Item -Force F:\LocalLLM\llama.cpp-build-cpu\bin\ggml-cpu.dll F:\LocalLLM\runtime-opt-vulkan\ggml-cpu-zen4.dll

# 一键回退至原版 Clang ggml-cpu-zen4.dll
Copy-Item -Force F:\LocalLLM\cpu-zen5\baseline\ggml-cpu-zen4.dll F:\LocalLLM\runtime-opt-vulkan\ggml-cpu-zen4.dll

# 启停生产服务 (:8080 主服务 + :8081 MCP 代理)
powershell -NoProfile -ExecutionPolicy Bypass -File F:\LocalLLM\llm-manager.ps1 -Action start
powershell -NoProfile -ExecutionPolicy Bypass -File F:\LocalLLM\llm-manager.ps1 -Action stop
```

> **后续可选增幅**：本补丁完全兼容 LLVM/`clang-cl`；若未来安装 LLVM，可用 `clang-cl -march=znver5` 编译同一份 `cpu-zen5-qwen4-opt.patch`，预计还可榨出约 `3%–6%` 的 Zen 5 排程微调红利（当前 MSVC 版已凭借算法与 VNNI 重写大幅超越原版 Clang 件）。
