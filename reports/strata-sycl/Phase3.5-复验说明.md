# Phase 3.5 复验

所有命令均在本机实验根目录 `F:\LocalLLM\strata-sycl` 的 PowerShell 执行。依赖既有 Phase 1 构建和 Phase 2、3 的本地模型、分词器与画像。无网络下载，无服务端口。已有原始数据可直接重算。

## 从记录重算

```powershell
Set-Location -LiteralPath F:\LocalLLM\strata-sycl\phase35
py -3.14 -B -X utf8 graph_audit.py urGraph
py -3.14 -B -X utf8 graph_audit.py urTrim
py -3.14 -B -X utf8 audit.py
py -3.14 -B -X utf8 view.py
py -3.14 -B -X utf8 reports.py
py -3.14 -B -X utf8 gemini.py
```

- [汇总](../../evidence/strata-sycl/phase35/summary.csv)和[逐题](../../evidence/strata-sycl/phase35/questions.csv)来自 `results.py`。重新读出每一条 T 行，核对 JSON、DONE、原始输入长度、可见文本、thinking 和未复用提示。same 为相同位置的 ID 数，first 从 1 起。old_same 跨专家布局，仅供排查。以 ref 指向的同布局 EAGER 为准。
- [缓存实际容量](../../evidence/strata-sycl/phase35/tiers.csv)按 stderr 回读，不从命令行反推主存可用空间。最终五题仅调低 CPU 缓存和显存预留，仍与相同 4,876 槽、相同画像顺序的 topGold 逐 ID 比对。CPU 缓存限额影响从文件还是从主存读取冷专家。
- [窗口](../../evidence/strata-sycl/phase35/windows.csv)、[时间区间](../../evidence/strata-sycl/phase35/spans.csv)和[分段](../../evidence/strata-sycl/phase35/by_segment.csv)由 `timeline.py`生成。按提示长度减一找到解码起点，按每题正式窗口数截取，跳过热身、录图和短提示计算。用窗口数作权重，复核窗口总时长与 DONE 的差异。spans 的 invalid 是违反时序的段数。剔除整窗的严格统计另见 [audit.json](../../evidence/strata-sycl/phase35/audit.json)。
- 核验（`audit.py`）额外核对 EAGER 设置、模型与布局参数、命令行以及内存保护。参考运行自身不计入对照成功数。[rejected.csv](../../evidence/strata-sycl/phase35/rejected.csv) 单列验收中止项，qfusePlain 的两题已从原始输出独立复核。两次 UR 跟踪只做热身，无正式题，排除在吞吐统计外。
- [资源](../../evidence/strata-sycl/phase35/resources.csv)按实验进程占用最多的适配器统计，整卡峰值和进程峰值可能出现在不同采样点。WS 取进程计数器峰值。每约 240 ms 采样，不能排除采样间隙内的瞬态。内存保护要求连续五次达到阈值，见 `meter.py`。晚间自 fuseA 起增加 F 盘逻辑磁盘读取计数，`disk.csv` 为正式题期间对每秒读取字节数积分的近似 MiB，包含预填充和同盘其他活动，不能当成进程独占读数。
- [runtime.json](../../evidence/strata-sycl/phase35/runtime.json)、`timing.json`、[prefill.json](../../evidence/strata-sycl/phase35/prefill.json)、`variants.json`、`isolate.json`、`confirm.json`、[full.json](../../evidence/strata-sycl/phase35/full.json) 和 `negativeControls.json` 保留运行顺序与覆盖参数。confirm 在 trimFullA 发现布局变化后中断，后续五题和 QFUSE 原版复核按 full 执行。实际参数见各目录 cmd.json。早期诊断的 STRATA35 开关见 timing.json 和 stderr 的 p35 diag 行。预填充的两道题见 原始题库（`../phase2/inputs.json`） 和 补充题（`extra.json`）。
- [Q8 微测](../../evidence/strata-sycl/phase35/fold.csv)每个形状均按先后互换测试，每次图中连续执行 48 次相同投影，前 5 轮预热，后 25 轮取中位数。数值采用两种实现输出的有限性和逐位比较。热缓存下的重复矩阵时间单列，不能替换真实整模时间。
- 原图（`runs/urGraph/audit.json`）与实验图（`runs/urTrim/audit.json`）由 `graph_audit.py` 按 UR 句柄和名称关联，推理期间不开跟踪。跟踪采集使用单独的 18 token 预热请求。replays 包含图初始化和提示处理，不代表正式解码窗数。静态比对使用 Phase 1 保留模块表（`../phase2/fp64.csv`），该表早于 SG16 筛除。实验新增的两个 fold16 符号在原表不存在，明确记为 unknown。

## 复跑一组

同名目录不会覆盖。以下示例使用全新标签。机器上需有足够显存和系统提交余量。实验不操作已有推理进程。

```powershell
Set-Location -LiteralPath F:\LocalLLM\strata-sycl
powershell.exe -NoProfile -ExecutionPolicy Bypass -File phase2/env.ps1 ../phase35/replay35.py trim1 replayTrim01
```

可用同一方式选择 ctl1、foldA、pfM2048、mark 等实验。执行后在 phase35 目录重算 audit.py。重跑 QFUSE 负例预计触发 token mismatch，不能用来部署。原始批次的失败结果保留，以便复查。

## 补丁及二进制

[诊断补丁](../../patches/strata-sycl/phase35-timing.patch)和[候选补丁](../../patches/strata-sycl/phase35-candidate.patch)都以本机已打 Phase 1 补丁的源码为基底，分别应用。二者各自修改 verify.cpp。实验实际构建采用复制源文件、替换临时静态库成员、单独 AOT 链接，保留原始可执行文件。补丁在本机源码目录用 git apply --check 核验。若需重新构建，可在没有测试运行时执行下面两条命令，会更新 phase35 下的诊断和实验二进制。

```powershell
Set-Location -LiteralPath F:\LocalLLM\strata-sycl
powershell.exe -NoProfile -ExecutionPolicy Bypass -File phase2/env.ps1 ../phase35/instrument.py link
powershell.exe -NoProfile -ExecutionPolicy Bypass -File phase2/env.ps1 ../phase35/candidate.py
```

strata35.exe 专供单卡 41 段计时。variant35.exe 默认关闭全部候选功能。STRATA35_FOLD=1 仅改选定 Q8_0 形状和 1、2 列。STRATA35_SERIAL=1 仅为 41 段、无分流、同步主机计划的单卡实验，启用后检查主机发布标志和 PCIe 计数。未验证并发请求、多卡或其他模型。两个二进制均未接入生产。
