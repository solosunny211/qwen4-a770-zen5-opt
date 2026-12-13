# Phase 3 复验说明

测试目录为 `F:\LocalLLM\strata-sycl\phase3`。沿用上一阶段的 A770 原生构建、trunk.gguf、pack、mtp 和本机唯一的 Q4_K_M 原模型。所有请求经本地 stdin、stdout，未监听网络端口。每个进程先单独生成 18 个 token 预热。正式题关闭 thinking 和提示词复用，温度 0。每题从原始 stdout 的 T 行回读 token ID，核对 DONE、输入长度、输出长度、可见正文和 thinking 标签。每条命令与生效环境保存在 runs 下各目录的 cmd.json。

## 从证据重算

在 PowerShell 中运行以下命令。只读取现有结果并更新 CSV，不启动推理。

```powershell
Set-Location -LiteralPath F:\LocalLLM\strata-sycl\phase3
py -3.14 -B -X utf8 audit.py
```

- [checks.csv](../../evidence/strata-sycl/phase3/checks.csv) 逐组列出对照组、是否同布局、匹配位置数、第一次分歧和主要开关。reference 是基准自身，pass 要求同布局 plain EAGER 且全部 ID 通过。review 行需要单独看差异。
- [summary.csv](../../evidence/strata-sycl/phase3/summary.csv) 提供每组总量和速度。[questions.csv](../../evidence/strata-sycl/phase3/questions.csv) 列出每题速度、输出摘要及与 Phase 2 固定布局的比较。first 从 1 开始计数，same 表示相同位置上 ID 相等的个数。发生第一次分歧后，后续输入历史随之改变，不能把不匹配数直接当作独立的计算错误数。
- [resources.csv](../../evidence/strata-sycl/phase3/resources.csv) 使用 MiB，`memory.csv` 使用 GiB。每轮原始 memory.csv 保留适配器、进程 ID 和逐样本时间。以进程 Dedicated 最大的适配器识别 A770，跨进程重启时取各自计数器。整卡峰值和进程 WS、Private 峰值包含加载，进程 Dedicated 与 Shared 的区间取正式请求。早期记录缺少系统可用内存列的留空。
- 速度等于总 token 数除以累计耗时。PP 使用输入量和预填充计时，TG 使用实际生成量和解码计时，不计加载和预热。命中率为总命中数除以含 PCIe 的路由总数。MTP 统计含草稿核验工作，命中率和接受率分母不同。文件读取指引擎发起的逻辑专家访问，Windows 文件缓存可直接满足请求，无法据此推断 NVMe 实际读取量。
- 内存监测约每 0.24 秒采样。保护逻辑见 `meter.py`。在持续低系统可用内存、提交余量过低或持续出现进程 Dedicated 明显下降同时 Shared 明显上升时停止该轮。映射和锁页本身会占 Shared。计数器可以发现持续性异常，不能证明采样间隔中从未逐出页面。未使用 ETW 逐页事件跟踪。

## 画像与对照

1. 训练题（`train.json`） 和 五道保留题（`../phase2/inputs.json`） 分开。先用原固定布局、无草稿的 STEPPED 运行 `run.py` 的 train 模式。每条训练题输出 160 个 token。
2. `profile_build.py` 检查原始 route.bin（`runs/corpus/route.bin`） 的层号、每层 8 个唯一专家、范围及原布局的精确命中数。短提示也可能经过 verifier，逐题按实际路径去掉提示和预热。仅保留生成时的 12 × 160 × 40 × 8 次选择。
3. 调用仓库 make_profile.py，设置 `--no-base --n-layer 40 --n-expert 256`。生成后核验所有正反索引和频次排序，输出 [rank.csv](../../patches/strata-sycl/rank.csv)、[profile.json](../../evidence/strata-sycl/phase3/profile.json)。实际命中率以保留题在线记录为准。留一估计每次去掉整道训练题，按其余训练题重排，再在该题路由上计算覆盖率。
4. 分配预算以 3,088,384 字节为单位。按热度顺序实际填入的是各层真实长度对齐后的专家，命令参数的数值不等于最终槽位数。更换 profile、槽位、KV 或预填充分块时，重新选取同布局 plain EAGER 比较。固定布局沿用 Phase 2 的 gold01。短测对照取对应参考的等长前缀。
5. 开启 STEPPED 时强制 `UR_L0_ENABLE_RELAXED_ALLOCATION_LIMITS=1`，所有模式都令 `STRATA_LOOKAHEAD=0`，保持非驻留 KV，PLE 使用 mmap。所有 MTP 运行均有 `--mtp-q4 proj --mtp-hnorm stream`。当前 harness 的 `--spec` 是含当前 token 的总窗口，2、3、4 分别对应最多 1、2、3 枚草稿。

## 如何复跑

保留原始 runs 和 logs，在 phase3 中新建不同名称的批次 JSON。复制已有批次时为每个 name 使用新名字，按需要更新 ref。batch.py 以独占创建方式保存每轮日志，从而保护已存在的结果。在同一时刻只运行一个测试进程。以下示例在已有 gold 的机器上重复代码和中文两题。

```powershell
Set-Location -LiteralPath F:\LocalLLM\strata-sycl
$tag = 'repeat' + (Get-Date -Format yyyyMMddHHmmss)
$item = @{name=$tag;cases=@('code','zh');n=192;mode='mtp1';ref='gold'}
ConvertTo-Json -InputObject @($item) -Depth 6 | Set-Content -Encoding ascii -LiteralPath "phase3\$tag.json"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File phase2/env.ps1 ../phase3/batch.py $tag
Set-Location -LiteralPath phase3
py -3.14 -B -X utf8 audit.py
```

`make_flat.py` 是可选的本地重排步骤，只有 flat=true 的批次需要它。它会从既有主干复制出 19,633,537,024 字节专家文件和配套权重，另占约 19 GiB。现有副本通过 `flat-check.json` 记录摘要。不会下载模型。重建脚本拒绝覆盖已存在的专家文件。
