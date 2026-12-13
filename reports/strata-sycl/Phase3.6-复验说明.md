# Phase 3.6 数据复验

## 只读原始数据，重建衍生表

在 phase36 目录执行下面的命令。脚本使用 Python 标准库，在此目录更新 CSV、audit36.json 与 SHA256SUMS.txt。不会启动推理，也不会读取模型权重。需要同一工作树的 Phase 2 输入与 compare.py、Phase 3 topGold 日志、Phase 3.5 的符号表和 audit.json。

```powershell
Set-Location -LiteralPath F:\LocalLLM\strata-sycl\phase36
py -3.14 -B -X utf8 recheck.py
```

| 入口 | 数据与校验 |
|---|---|
| [timeline.py](timeline.py) | 从 stdout.log 的原始 T 行逐项比对 JSON 与 EAGER，核对提示和正文、KV、MTP、PLE、显存和内存。产出 summary、questions、windows、resources 等表。含插桩和重放的速度不用于产品对比。 |
| [account.py](account.py) | 以 stderr.log 的正式窗口数和 host.csv 的位置边界定窗。nodes.csv 对应捕获顺序，ticks.csv 是设备原始时钟。逐段核对时间闭合，生成每轮的 classified、families、spans、windows36 或 marks。 |
| [cpu_account.py](cpu_account.py) 与 [pagebill.py](pagebill.py) | cpu.csv 为每层原始记录，时长列单位 ns。汇总 10 轮 CPU 的首遍、重复、页查询和预读，验证五题两种页面处理方式的对应任务。未开启页查询的实验不能用 missing=0 推断驻留。 |
| [gpubill.py](gpubill.py) | 比对 Phase 3.5 urGraph 的符号多重集，检查删去空路径后的节点顺序与形状，核对重放计数，折算 GB/s。 |
| [sparse.py](sparse.py) | 四轮模 4 交错采样，核查每个节点均采到 105 个正式窗口。扣除 82 个标记节点，前 40 段合计 1,484 个工作节点。 |
| [verify36.py](verify36.py) | 核验批次、token、逐层未驻留页计数，重算吞吐门槛，并对记录和计量代码生成 SHA-256 清单。 |

## 数据位置与实验边界

每个 runs 子目录里的 cmd.json、cfg.json 保存实参，memory.csv 保存 WDDM、工作集、可用内存、剩余提交量、F 卷和进程缺页采样。各目录的 host.csv 仅有 T=2，序号跳跃通常对应 T=1。跨轮匹配时一并验证题名、位置、任务数和路由。Windows 进程缺页计数包括软缺页。F 卷按相邻采样间秒数乘当前 Disk Read Bytes/sec 汇总，只选一个适配器的行，避免重计。

| 批次清单 | 主要目的 |
|---|---|
| [billing.json](billing.json) | O 为原图，S 为 Phase 3.5 精简图。profile 逐核设备事件，base 仅段首尾标记，edge 同时使用两者。 |
| [cross.json](cross.json) | group 用成组的全局时间戳，rep 测重复调用的边际时长，baseEnd 为回测。microS、microCode 计时作废。 |
| [singlebatch.json](singlebatch.json) | single 和 hot 是更正后的独立单列表重放，保存 bench.csv。five 是 CPU 五题预读组。 |
| [sparsebatch.json](sparsebatch.json) | 每轮选节点序号除以 4 余数相同的一组。 |
| [cold.json](cold.json) | 两题各 128 个输出，warm、back 不查询页，touch 先预读。 |
| [checkpages.json](checkpages.json) | 五题自然访问组 ws2、ws34，先查询驻留，不预读。 |

## 计时细节

使用共同的 4,876 GPU 槽、Phase 3 profile.bin、PCIe 0、STEPPED 41 段、PIPE 与 SPLIT 关闭、Level Zero V2、7 个 CPU 工作线程、上下文 4096、INT8 KV、温度 0。启用一个 MTP 草稿，spec=2、mtp-max-t=2、mtp-q4 proj、mtp-hnorm stream。PLE 为原 GGUF 的 Q5_0 表，使用 mmap。按进程开启 UR_L0_ENABLE_RELAXED_ALLOCATION_LIMITS=1。没有 kv-resident，未启用 QFUSE。无生产端口，使用子进程标准流。

[测量补丁](measure.patch) 从 Phase 3.5 serial.cpp 和当前 expert_source.cpp 生成旁路源文件，构建过程见 [build36.py](build36.py)。运行时 [bridge.cpp](bridge.cpp) 加载同目录的测量 DLL。事件逻辑见 [p36.cpp](p36.cpp)，组计时见 [micro.cpp](micro.cpp)，单次同步重放见 [single.inc](single.inc)，页面观测见 [ws.cpp](ws.cpp)。原始测量程序包含重放与工作区写入，仅适合离线诊断。正式测量关闭 SYCL 图 profiling，profile 和 sparse 两类使用 [Level Zero 事件时间戳](https://oneapi-src.github.io/level-zero-spec/level-zero/latest/core/api/apis/event.html)。本机设备时钟 19.2 MHz，事件使用 32 位时间戳，写全局时钟使用 36 位，均做回绕处理。全局时间覆盖被调度出去的时间，上下文时间作敏感性检查。

group 中在连续四个 HC 或三个专家调用首尾，以及各投影首尾写时间戳。边界各写两次，扣除两侧相邻读数差的均值。前 40 段和第 41 段分开。独立 bench 中 key 1、2、4、5、9 分别为 Q8、输出头、BF16、HC、单个 barrier 对照，11–50 为各层热专家。单次时长为 ns ÷ n，12 次热复用逐核重复而非重放独立路由。保留屏障对照，不从每层盲减。单独重放只用于测耗时。
