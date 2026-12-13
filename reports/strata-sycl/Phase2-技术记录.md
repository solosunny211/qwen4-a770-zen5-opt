# Phase 2 运行条件与排查记录

## 使用的模型与程序

- 测试使用 [Phase 1](../Phase1-A770构建与数值验证.md) 的单卡 Windows Level Zero 原生 acm-g10 AOT 引擎 0.1.78，Strata 源码基于 `7db50583baa0cb355bcb156cd51651260c771546`，strata.exe 的 SHA-256 为 `43777855318AF5C60FB837AD38F6A99EA6CDAE9FF1CDF919CF52791A62B4ACD0`。
- 只读使用本机 OpenUncensored_Qwen4-35B-A3B-Uncensored-Q4_K_M.gguf，37,308,183,424 字节。见 [GGUF 头与张量记录](../logs/gguf-header.json)。主干拆分 1,021 个张量、320 次切分，输出 22,741,082,016 字节。引擎从包加载 740 MiB，并原生加载 251 个投影，合计 1,440.75 MiB 原生投影。两者是不同的加载统计。
- [稠密权重转换](logs/pack2.log)涉及 381 个张量，140 个精确，241 个经 BF16 舍入，最大绝对误差 0.00781。详见 [逐张量清单](pack/compat-bf16.json)。主干专家保留原始量化块，原 GGUF 的 per_layer_token_embd.weight 为 Q5_0，160,003,584 行，每行 128 元素，共 14,080,315,392 字节。PLE 按 mmap 读取。
- [blk.40](logs/mtp.log) 单独提取为 452,984,832 字节原生 Q4_0 专家和 67,713,024 字节稠密文件。引擎以 `--mtp-q4 proj --mtp-hnorm stream` 加载，9 个投影按 Q4_0，日志报告总占用 524 MiB。hnorm 解析见 [generate.cpp 第 4668 行](../src/engine/sycl/src/program/generate.cpp#L4668)，解码使用点在 [mtp.cpp 第 1229 行](../src/engine/sycl/src/core/mtp.cpp#L1229)。
- 所有 SYCL 运行固定 `UR_L0_ENABLE_RELAXED_ALLOCATION_LIMITS=1`，不传 `--kv-resident`，INFO 报告 kv_resident=0。每次均使用 `--ple-io mmap`，只通过子进程标准输入输出交互。Strata 的最大上下文为 4,096，提示处理块为 512，KV 为 int8。

## 专家缓存

按 [主干索引](pack/native_experts.txt) 统计，以下字节数都已是 256 的整数倍。

| gate/up/down | 层数 | 每个专家字节数 | 每层槽位数 |
|---|---:|---:|---:|
| Q4_K/Q4_K/Q4_K | 27 | 1,769,472 | 112 |
| Q4_K/Q6_K/Q4_K | 5 | 2,039,808 | 112 |
| Q4_K/Q4_K/Q6_K | 2 | 2,039,808 | 112 |
| Q4_K/Q6_K/Q6_K | 5 | 2,310,144 | 112 |
| Q6_K/Q8_0/Q8_0 | 1 | 3,088,384 | 112 |

本轮 native + 非空排序表路径在 [generate.cpp](../src/engine/sycl/src/program/generate.cpp#L5246) 中用最大单专家大小乘 `--expert-cache 2782` 确定**预算**，并取可用空间限制。随后按排序表依次读取每个专家的大小，按 256 字节对齐，交给 [open_sized](../src/engine/sycl/src/core/expert_cache.cpp#L776) 计算偏移。池内为变长槽位，实际分配 4,480 个，合计 8,589,672,448 字节，INFO 以整数 MiB 显示为 8191。若全按第 39 层宽度留槽，这份预算只能给 2,782 个槽位，少约 37.9%。这是反事实对照。本次没有这项损失。不能把这个结论外推到无排序表的其它路径或固定尺寸的暂存区。

第 39 层大小为 3.088 MB 或 2.945 MiB，普通层为 1.769 MB 或 1.688 MiB。撤下第 39 层 112 个已驻留专家可释放约 329.9 MiB，至多换入 195 个普通专家，净增加 83 个槽，同时失去这一层所有 GPU 命中。单凭槽位数无法推定收益。当前没有为消除全局对齐浪费而单独建池或强制这一层走 CPU 的理由。

## 等价和时间

1. 由 [inputs.py](inputs.py) 在内存去掉 Jinja generation 标记，关闭 thinking，保留模板末尾空的 `<think></think>`。独立编解码并保存[相同提示 ID](inputs.json)。每个进程先做 34 输入、18 输出的预热，正式五题的提示分别为 66、61、68、95、2,025 个 token。每题生成 220 个 token，检查正文、缓存复用和思考标记。输出是固定长度片段，不推断程序有完整结尾。
2. [首次整模型预热](runs/smoke02/stderr.log) 在第 0 层 flag A 等待 500,000 次后超时，CPU 耗时 8 ms，窗口被丢弃。改用 7 个物理核工作线程加一个主线程，有界上限 `STRATA_SPIN_MAX=10000000`。初次失败不计分。EAGER 启用 VERIFY_EAGER，STEPPED 明确移除该变量并设置 VERIFY_STEPPED=1。见 [命令图捕获](../src/engine/sycl/src/core/verify.cpp#L2207) 与 [分段回放](../src/engine/sycl/src/core/verify.cpp#L2779)。T=1 的正式解码图有 81 段。没有以预热或单看环境变量认定图已启用。
3. 原生路径[要求 --spec 至少为 2](../src/engine/sycl/src/program/generate.cpp#L3167)。[实传 --spec 1](runs/spec1check/stderr.log) 返回 2。窗口包含一个当前 token。纯 plain 关闭 MTP、suffix 和 lookup chain，T=1，实际零提议。lookup 单独设置 suffix-draft 4，MTP 四档实际窗口为 2 至 5，均关闭 suffix 和 lookup chain。
4. 所有正式结果按原始 ID 数组与 gold01 比较。非空、字数、首差与完整数组分开检查。五题合计吞吐按各自原生计时口径，Strata 取 1,100、llama.cpp 取 1,095 除以五题解码秒数之和，PP 取 2,315 除以五题提示处理秒数。装载、热身、退出不计入。Strata 使用 DONE，Vulkan 使用原生 completion timings。llama.cpp 不计随提示返回的首个 token，见 [n_gen_steps](../../llama.cpp-src/tools/server/server-common.h#L508)。各题只有一个正式样本时不声称小于几个百分点的差异有统计意义。
5. 第一组依次为 gold01 → step01 → look01 → step02。前三轮 CPU 专家副本分别为 1,856、1,847、1,779 MiB。最后一轮随可用提交额度自动增到 4,622 MiB，计入等价性检查，单列速度。后续使用 `--resident-budget-gib 1.80` 和 `STRATA_UNBUFFERED_LOAD=0`，保留文件缓存和 4 GiB 系统提交余量检查。相邻交替顺序为 m1 → step03 → m2 → ab2 → m3 → ab3 → m4 → step04 → swap。ab2 和 ab3 是 220 输出的代码单题控制，其余是完整五题。
6. 使用 [PDH 和 PSAPI](monitor.py) 约每 0.24 秒采集整卡及进程的 Dedicated、Shared、WS、Private Bytes。监控覆盖启动和退出。总 Dedicated 包含桌面。Shared 可能包含程序主动使用的主机内存，缺少 WDDM 页迁移事件时无法排除短暂换页。WS 包含文件映射，不能与 Private Bytes 或显存峰值简单相加。

## 参考答案的边界

使用 [validate.py](validate.py) 对排班题的 120 种排列独立检查，周一至周五只有丁、乙、甲、戊、丙。EAGER 开头给出的两种排班都不满足约束。[逻辑题原文](runs/gold01/4-logic.json)保留这个错误。文档题第 001 期和 055 期的降雨量、蓄水量、支渠用水量均在[参考片段](runs/gold01/5-doc.json)中正确引用。逐 token 等价衡量的是执行路径与本机 EAGER greedy 序列的一致性。它无法验证答案普遍正确、各步 logits 逐位相同或和其它引擎完全等价。

## FP64 检查

用 [spv.py](spv.py) 检查 Phase 1 编译时保留的 2,559 个分内核 SPIR-V 模块。这批模块早于 SG16 筛除，不能将总数当作最终设备二进制内核数。[静态结果](fp64.csv)中 23 个模块有 64 位浮点类型和运算。其中 2 个是 ucprobe 测试，剩下 21 个包含 18 个有名入口、router_top10_variant 和同一 launch_sycl_fast 调用位置的 2 个模板实例，合计对应 20 个源代码调用位置。可见 Q8_0 精确量化、通用路由、PLE、GDN、MoE combine、shared expert 和 QSA 的部分实现确实含 double。

[第一次诊断](runs/prof01/stderr.log)退出时未打印表。[复测](runs/prof02/stderr.log#L49)设置 STRATA_KPROF_EVERY=40，在运行中打印前 40 次解码 flush。共 71,936 个内核事件，47 个发射位置，包含热身和代码题，正式代码样本的 24 个 token 与参考前缀相同。按 [sites.py](sites.py) 把文件和行号与[候选调用点](fp64-sites.csv)对照，交集为零。实际走的是 native_router_topk、native_moe_combine、native_qsa_gate_apply、native_ple_postops、native_quantize_q8_1 等路径。可观测的 EAGER plain 解码没有发现软件 FP64 热点。保留 AOT 兼容参数。不能据此断言所有条件分支、图回放、MTP 草稿图或长上下文都不执行 FP64。

EAGER 样本的 wait_flag_ge 平均每窗口发射 120 次，占记录到的 GPU 内核时间之和 70.6%，约 97.47 ms/窗口。分母是事件时长加总。并行队列会重叠，不能把它当作整步墙钟占比或 STEPPED 的时间分布。KPROF 独立测量，不反推无计时器时的净收益。

## CPU 与 GPU 专家换位

[固定排序](fixed.strp)按专家编号轮转层号。每层放 0 到 111 号，共 4,480 个 GPU 专家。没有使用路由 trace。[换位排序](moved.strp)仅在第 0、4、10、39 层分别交换 7 和 210 号，合计 4 对，槽位和总字节数不变。代码题 GPU 命中从 30,204 增到 30,238，220 个 token 全同，证明同一输出下放置确实改变了参与计算的路径。

| 题目 | 首次分叉，从 1 起 | 原始 → 换位 ID | 同位置相同 |
|---|---:|---:|---:|
| 代码 | 无 | — | 220 |
| 中文 | 8 | 96986 → 95772 | 9 |
| 英文 | 22 | 4433 → 18661 | 55 |
| 逻辑 | 85 | 107943 → 98715 | 112 |
| 文档 | 15 | 96001 → 96177 | 19 |

[换位 STEPPED](runs/swap/2-zh.json)与[换位 EAGER](runs/swapE/1-zh.json)的中文题同为 31,546 次 GPU 命中，220 个 ID 相同。恢复[原布局](runs/restore/1-zh.json)后与 [gold01](runs/gold01/2-zh.json) 重新全部相同。换位导致的分歧可独立于推测解码和 STEPPED 重现，符合引擎关于 CPU、GPU 舍入差异的提示。未比较分叉步的完整 logits，无法将分歧归因到某一个算子。改放置后应重新建立相同布局下的 EAGER 参考，并用旧参考另记跨布局漂移。

## Vulkan 实验

[隔离脚本](vulkan.py)使用当前 runtime-opt-vulkan 的副本。llama-server-impl.dll 在原目录和副本的 SHA-256 同为 E89FC10290BBA1C8AB2128E72B95313847BBC55BD8E8E43B65C2B05475C6E34F。保留 GPU offload、23 层 CPU MoE、Vulkan Stream-K、单草稿 MTP 与 q8_0 KV，禁用 MCP，测试端口仅为 127.0.0.1 的 8090。通过 curl.exe --noproxy '*' 请求 /completion，直接发相同的提示 ID，明确关闭复用和随机采样，取消重复及 DRY 惩罚。

- [vk01](runs/vk01/stderr.log)保留 131,072 上限与视觉投影，完成代码和中文各 220 个 token，分别 11.79 和 7.32 tok/s。中文题一度降到 3.97 tok/s。内存压力持续，采样时[可用物理内存 455 MiB，读入 24,210 页/秒](runs/vk01/pressure.json)，第三题开始后停止本次隔离进程。该轮不计入五题比较。未尝试填满 131K。
- [vk4k](runs/vk4k/stderr.log)保留同一视觉投影、上下文上限改为 4,096。中文和英文出现停顿，逻辑题恢复到 32.08 tok/s。进程 Shared 在正式请求中约 0.28–1.12 GiB。与首次 131K 实验相比，4K 的两次复测均直接调用 Python，没有额外加载 oneAPI 环境脚本。不能将全部速度差异归因于上下文长度。
- [vktext](runs/vktext/stderr.log)与 vk4k 相比仅去掉视觉投影参数，同题同顺序。两个对照来自不同进程，文件缓存温度及当时桌面负载可能不同。没有改动生产配置。
