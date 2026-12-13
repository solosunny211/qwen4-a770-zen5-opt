# Phase 3.5　A770 上的 32 ms 等待和预填充瓶颈

2026 年 12 月 13 日 · Windows · Intel Arc A770 16 GB · Ryzen 7 9700X · 32 GiB 主存 · Strata SYCL 0.1.78 · acm-g10 · Qwen4 35B A3B Q4_K_M 原模型

[吞吐推演与预填充图表](Phase3.5-窗口时间与吞吐.html) · 转发给 Gemini 的短报告（`给Gemini的实验回报.md`） · [复验说明](Phase3.5-复验说明.md) · [逐题数据](../../evidence/strata-sycl/phase35/questions.csv) · [窗口分解](../../evidence/strata-sycl/phase35/windows.csv) · [资源](../../evidence/strata-sycl/phase35/resources.csv)

**结论**　31.56 ms 等待中约 29.28 ms 与命令图内区间重叠。没有证据支持 18–20 ms 都耗在图外的 Windows 提交和 fence。图内究竟有多少时间属于运算、访存或调度空隙，现有标记无法分离。优先保留 V2、41 段、单草稿、PCIe 0，维持原来显存布局的基准。剔除 QFUSE。没有达到 65 tok/s，也没有证据支持删除 flat 或替换生产后端。

**实测变化最大的是预填充。** 固定 3,225 个热专家，2,025 token 文档由 154.43 提到 353.58 tok/s，4,474 token 文档由 161.43 提到 394.61 tok/s。建议不同长度分开选分块并核验实际槽位。解码实验另用 4,876 槽。

## 五题交错复验

同一 variant35.exe，关闭或只打开 SERIAL，顺序为对照、精简、精简、对照。输入为代码、中文、英文、逻辑和 2,025 token 文档，各输出 220。每轮均有 617 个正式窗口、75.02% GPU 专家命中、485/612 草稿接受，均与相同 4,876 槽的 EAGER topGold（`../phase3/runs/topGold/`） 在 1,100 个位置上全同。

| 运行 | 解码 tok/s | 窗口 ms | wait ms | CPU 专家 ms | F 盘读 MiB 约 | ID |
|---|---:|---:|---:|---:|---:|---:|
| ctl1 | 32.40 | 55.02 | 32.42 | 13.56 | 5,085 | 1,100/1,100 |
| trim1 | 34.50 | 51.67 | 31.39 | 11.38 | 5,084 | 1,100/1,100 |
| trim2 | 31.48 | 56.64 | 31.08 | 16.81 | 5,124 | 1,100/1,100 |
| ctl2 | 28.60 | 62.33 | 31.71 | 21.93 | 5,057 | 1,100/1,100 |

按 token 总数除以实耗秒数，**对照 30.38，精简 32.92 tok/s，差 +8.35%**。平均 wait 从 32.07 到 31.23 ms，差 0.83 ms。CPU 专家从 17.74 到 14.10 ms。两组各两轮，存在 CPU 和文件读取波动，不将端到端差值全部归功于删节点。精简版先保留为研究补丁。Phase 3 三轮 36.49 tok/s 仍是不同主存条件下的历史记录。

第一组 controlFullA 受系统提交余量影响，主存缓存实际为 3.03 GiB。下一次 trimFullA 报 4,854 槽，检查在请求生成前拦截，保留 失败记录（`logs/trimFullA.log`）。这两次未进入上表。新组统一请求及实得 2 GiB、1,109 个 CPU 专家，预留改为 832 MiB。先前主诊断请求 3.4 GiB，预留 1,152 MiB。旧 topGold 参考为 3.4 GiB、1,536 MiB 预留。GPU 专家前缀、画像、上下文、KV 和权重一致。主存缓存改变文件读取量，参考运行用于 ID 比对，不作为 ABBA 性能对照。详见 [tiers.csv](../../evidence/strata-sycl/phase35/tiers.csv) 与 [full.json](../../evidence/strata-sycl/phase35/full.json)。F 盘读数包含整盘活动和预填充。

## 1　32 ms 的口径

Phase 3 topA 日志（`../phase3/runs/topA/stderr.log`）里的 **47.15 ms 总耗时、32.03 ms 等待、6.35 ms CPU、4.13 ms 草稿**对应中文单题。代码题的 CPU 专家就用了 15.29 ms。五题、1,100 个输出、617 个正式窗口按窗口数加权如下。

| 每窗指标 | 五题结果 |
|---|---:|
| 实际产出 | 1.783 token |
| 总时长 | 49.00 ms |
| GPU-reach wait | 32.44 ms |
| 逐层主机 | 8.27 ms，含 CPU 专家 7.75 ms |
| verify 里其余开销 | 4.00 ms，含分段提交、末段等 |
| 草稿 | 4.16 ms |
| 剩余提交输出及舍入 | 约 0.13 ms |

日志中 CPU 属于 per-layer host，stage 与其他计时可能重叠。不同口径不相加。以 verify.cpp（`../src/engine/sycl/src/core/verify.cpp#L2807`） 为准，前 40 次 `cs_->wait()` 计入 st_wait。`ext_oneapi_graph` 提交在计时区外，最后第 41 段由窗口同步另等。内置阶段统计还有一处易误读，stamp 16（`../src/engine/sycl/src/core/verify.cpp#L1648`） 到 stamp 17（`../src/engine/sycl/src/core/verify.cpp#L1741`） 跨过主机路由交接，hc-read1+router 不能全当成 GPU 路由算子。

### 标记法和事件法

[诊断版](../../patches/strata-sycl/phase35-timing.patch)记录主机提交前后、等待前后、图头尾。A770 的 gpu_stamp（`../src/engine/sycl/src/kernels/cuda/verify_kernels.dp.cpp#L3002`） 在设备端读取独立线程更新的主机映射时钟。每段加两个标记，主机写钟线程被抢占时读数可能停滞。代码和中文各生成 192 token，一轮共 216 窗。

| 方法 | 提交调用 ms | 前 40 段 wait ms | 图内跨度 ms | 备注 |
|---|---:|---:|---:|---|
| 仅主机计时，三轮 | 1.84 | 31.25 | 未测 | 三轮合计 648 窗 |
| 图首尾标记 | 1.90 | 31.56 | 29.28 | 214 个有效窗口 |
| SYCL 图事件 profiling | 2.00 | 37.10 | 35.20 | 8,640 段有效，测量明显增负 |
| 仅改为 event.wait | 1.81 | 31.37 | 未测 | 34.72 tok/s |
| event.wait 加标记 | 1.87 | 32.84 | 29.15 | 全部有效，少数完成通知较迟 |

标记全样本 8,640 个区间中 5 个时序异常，严格统计整窗剔除 2 个窗口。[原始统计](../../evidence/strata-sycl/phase35/spans.csv)全部保留，[过滤后](../../evidence/strata-sycl/phase35/audit.json)以每窗前 40 段之和计，从发起调用到首标记 3.74 ms（已含 1.90 ms 提交），两标记之间 29.28 ms，末标记至主机返回 0.44 ms。**与 wait 的交集 29.28 ms，占 92.8%，其余约 2.28 ms。** 未剔除前为 29.27 / 31.63 ms，结论一致。末段额外等待约 1.94 ms，单独统计。

区间内包含访存、核间停顿、同步、调度及可能的抢占，无法从这些数据反演纯算术时间或精确 WDDM 成本。区间外也不能全部算成可优化的驱动耗时。图事件打开后吞吐降至 31.23 tok/s，设备跨度的绝对值不直接套回常规模式。用事件等待替换整队列等待，结果落在对照波动内。

若只替换 topA 五题的等待时间，其余保持原测，吞吐约为 `1000 × 1.7828 / (49.0041 − 32.4398 + 新等待毫秒数)`。降至 18 或 15 ms 得 51.58 或 56.48 tok/s。65 tok/s 要求约 10.86 ms。该推算固定了草稿接受率、CPU 等开销，无实测承诺。不同 GPU、系统、量化和窗口长度的外部结果不作本机基准。

## 2　Level Zero 与分段

| 运行时 | 两题解码 tok/s | 等待 ms/窗 | 40 个轻节点微测 μs/图 |
|---|---:|---:|---:|
| V2 默认，六轮合并 | 33.91 | 31.70 | 136.3 |
| V1 默认 | 30.69 | 35.59 | 197.8 |
| V1 Immediate 0 | 29.40 | 36.19 | 196.8 |
| V1 Immediate 1 | 30.34 | 37.86 | 330.0 |
| V1 Immediate 2 | 30.28 | 37.98 | 310.6 |

V1 同时设 `SYCL_UR_USE_LEVEL_ZERO_V2=0` 和 `UR_LOADER_USE_LEVEL_ZERO_V2=0`，Immediate 同时设 SYCL PI 和 UR 的对应变量。独立探针的调试记录验证 V2 默认为 immediate，V1 默认和 0 为 regular，1、2 为 immediate。开关见 [runtime.json](../../evidence/strata-sycl/phase35/runtime.json)。原版 V2 六轮范围 32.74–35.17 tok/s。含 stages 的 11 轮 4,224 个 ID 全同。早期微测构建与个别运行存在短时重叠，所以采用交错基线，V1 各档只筛查一次，不给精细排名。

本机小图（`probe.cpp`）每组 450 次，V2 的 1、20、40 个轻节点分别为 82.1、109.5、136.3 μs，40 节点开启图剖析后为 225.1 μs。每组均校验计数结果。该数含执行和主机往返，不能简单乘 41 当作生产图的可消除开销。相关规范见 [Intel SYCL 环境变量](https://github.com/intel/llvm/blob/sycl/sycl/doc/EnvironmentVariables.md) 和 [SYCL 图剖析扩展](https://github.com/intel/llvm/blob/sycl/sycl/doc/extensions/experimental/sycl_ext_oneapi_graph.asciidoc)。

### 保留同步点，删掉已经完成的工作

40 层均可能需要 CPU 计算冷专家。当前层结果参与下一层路由，合并跨层边界需要改变数据依赖的处理方式。Phase 3 的 [81 段与辅助线程记录](Phase3-扫参记录.md)未显示管线稳定获益。本轮保留 41 段，用 [候选补丁](../../patches/strata-sycl/phase35-candidate.patch) 的 `STRATA35_SERIAL=1` 在单卡、无拆段、同步主机计划路径省去重复轮询和空 PCIe 分组。主机依然检查路由序号、完成 CPU 计算与 copy 队列等待、发布计划和行、检查 41 段及 PCIe 组数为零。其他模式未获验收。

基线实录（`runs/urGraph/audit.json`）与精简图加 SG16 实录（`runs/urTrim/audit.json`）的双 token 录图内核数从 1,827 降至 1,507，单 token 从 1,816 降至 1,496。每窗少 320 个内核节点，含 120 个重复标志等待。SG16 是一对一替换，未删节点。节点减少 17.5% 不等于耗时下降 17.5%。

## 3　SG16、BMG 和 FP64

- **SG16 定点测试。** 原始 Q8 路径（`../src/engine/sycl/src/kernels/cuda/native_mmvq.dp.cpp#L2495`）显式要求 32 lane，含固定 XOR 规约和块步长。只改 CMake 默认不会改变这条显式路径。实验让一个物理 lane 保留两个逻辑 lane 的独立累加，再按原先 16、8、4、2、1 顺序合并。全局默认保持 32。Phase 1 排除的 SG16 XMX 变体仍关闭，本次只改非 XMX 的 Q8_0 投影。
- **[微测](../../evidence/strata-sycl/phase35/fold.csv) 20 组共 120,597 个 float 输出逐位相等。** 双列 2048×8192 为 39.87→36.48 μs，2048×512 为 6.25→6.49 μs。256×8192 提速约 36%，但 整模日志（`runs/foldA/stderr.log`） 确认本轮选中的是 2048×8192、512×2048。双 token 图只替换了 253 个 wide32 调用中的 82 个，单 token 替换 81/252。foldA 与 foldB 各 384/384，wait 分别为 31.70、34.10 ms，对照 A/B/C 为 31.46、31.25、31.68 ms，无稳定收益。不推广到全局。
- **GRF 和 BMG。** 将每子组行数调到 2 后，强制 LARGE_GRF 为 0、1 的 wait 为 33.91、33.01 ms，两组均 384/384。未用寄存器计数器证明占用率减半。提到的 BMG 条件（`../src/engine/sycl/src/kernels/cuda/native_mmvq.dp.cpp#L4156`）针对 IQ4、特定输入宽度、部分要求四列，实录热点为 Wide32Q8。有关 1、2 列的 Q8 路径另看 launch_wide32（`../src/engine/sycl/src/kernels/cuda/native_mmvq.dp.cpp#L2521`）。保留架构检查。
- **软件 FP64。** 原始单独热身跟踪把 UR 创建的 77 个内核符号与 2,559 个 SPIR-V 入口（`../phase2/fp64.csv`）同名比对，全部命中，均未落入 23 个含 FP64 的模块。双 token 41 段共 49 种符号，单 token 47 种。参见 [内核明细](../../evidence/strata-sycl/phase35/urGraph-kernels.csv)。结合 [Phase 2 EAGER 的 71,936 次内核事件](Phase2-技术记录.md)，当前短路径未见 FP64 热点。静态表早于 SG16 筛除，非最终机器码级审计，新增 fold16 两符号也不在旧表内。保留兼容参数，不外推所有上下文。

## 4　预填充分块

[四档对照](../../evidence/strata-sycl/phase35/prefill.json)固定 8,192 上下文、3,225 个相同位置的 GPU 热专家、同一份画像、3.4 GiB CPU 专家缓存、禁借专家区。预留 1,536 MiB，避免 4,096 分块挤占短测的热专家。输入长度是按模板渲染后的 ID 数。每档各有一次 EAGER 和一次 STEPPED 单草稿，表为后者的实际预填充。

| 最大分块 | 2,025 token 文档 | 秒 | 4,474 token 文档 | 秒 | 逐 ID 匹配 |
|---:|---:|---:|---:|---:|---:|
| 512 | 154.43 | 13.11 | 161.43 | 27.72 | 224/224 |
| 1,024 | 242.59 | 8.35 | 248.77 | 17.98 | 224/224 |
| 2,048 | **353.58** | **5.73** | 343.40 | 13.03 | 224/224 |
| 4,096 | 346.34 | 5.85 | **394.61** | **11.34** | 224/224 |

两题的最佳观察值比 512 提速 2.29×、2.44×。2K 输入在两档较大上限均只需一块，2% 左右差异不足以说明有稳定优劣。4K+ 实际省 16.38 秒。四档 EAGER 也互相比较了各题的 112 个输出，全部一致。不能把这张表和 4,876 槽短测的解码速度拼成一套配置。

按本机 GGUF 头，0–9 层和 39 层的 gate/up 量化不同。prefill.cpp（`../src/engine/sycl/src/prefill/prefill.cpp#L5392`）的 mixed_gu 会让这 11 层不走该融合分支。12/14 只打印 gate 和 down，单靠两个数字无法判断 up。跳过和成功两种日志各只打印一次，实际可见 同进程两种日志（`runs/pfM4096/stderr.log`），不能据此计算覆盖时间或将全部差距归因于 XMX。历史 [Phase 2 Vulkan 纯文本同题](Phase2-验收报告.md)的文档 PP 为 561.72 tok/s。本轮未重跑 Vulkan，未做 Phase 4 的同场对决。

## 5　正确性、资源与决策

50 轮正式整模运行中，有 4 轮新建 EAGER 参考，46 轮与 EAGER 逐位置比较。完整通过 42 轮，共 **18,044 个匹配 ID**，含重复题。其中另有 4 轮、768 个待比位置未能整轮通过，不混入成功数。此外 qfusePlain 已生成两段各 64 个 ID，中文反复输出 thinking 标签，验收脚本中止。该组不计入正常结束轮次，独立从 stdout 查得 6/128。两种被拦截的运行详见 [rejected.csv](../../evidence/strata-sycl/phase35/rejected.csv)。未把两个跟踪热身、微测或未通过布局检查的启动算作正式测试。温度 0，提示不复用，检查可见正文和 thinking 标签。原始文件、汇总和计数见 [核验](../../evidence/strata-sycl/phase35/audit.json)、[逐题 ID 计数与摘要](../../evidence/strata-sycl/phase35/questions.csv)。

| 负例与单变量对照 | 同位置匹配 | 首个不同位置，从 1 起 |
|---|---:|---|
| fuseA | 29/384 | code@6 zh@10 |
| lfuse | 128/128 | 一致 |
| qdedup | 128/128 | 一致 |
| qfuse | 21/128 | code@6 zh@10 |
| fuseStock | 21/128 | code@6 zh@10 |
| qfuseStock | 21/128 | code@6 zh@10 |
| qfusePlain | 6/128 | code@4 zh@3 |
| plainOff | 128/128 | 一致 |
| mtpOff | 128/128 | 一致 |

fuseA 为实验二进制三项同开，fuseStock 为原版同开。qfuse 为实验二进制单开，qfuseStock 为原版单开加单草稿，qfusePlain 为原版单开无草稿。plainOff、mtpOff 为同一原版在 2 GiB CPU 缓存下分别关闭 QFUSE 的无草稿和单草稿对照。LFUSE、QDEDUP 单开短测通过，64 个 token 的前缀不足以支持上线。**QFUSE 单开即足以产生分歧**，目前仅定位到开关和路径，不能判定具体是哪条浮点指令或哪种并发错误。禁止用这些不等价结果做加速宣传。原有 PCIe 分流 10% 加 MTP 排除项仍保留。

按约 240 ms 采样，正式运行中整卡 Dedicated / Shared 峰值分别为 15.18 GiB / 596.1 MiB，推理进程正式区间分别为 13.54 GiB / 130.0 MiB，进程 WS 峰值 10.99 GiB。单轮进程 Shared 最大波幅约 4.44 MiB。最少可用物理内存 9.41 GiB，最少提交余量 3.10 GiB。没有触发持续显存回落伴 Shared 爬升的保护，不能证明采样间隔内绝无瞬态逐出。

**优先级。** 下一轮优先看图内热点的独立时长，包括 VRAM 专家分组、Q8 投影和相邻内核间隙。对冷专家记录实际读取时延，控制主存文件缓存状态。长文分块按可留出的显存复验，避免为提高 PP 挤掉热槽。本轮没有新模型、没有系统级驱动调整、没有启动生产服务或更改其目录，保留 flat。全程本地标准输入输出，PLE 为 mmap，启用 UR_L0_ENABLE_RELAXED_ALLOCATION_LIMITS=1，未传 --kv-resident。未进入 Phase 4。
