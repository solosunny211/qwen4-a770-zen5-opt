# Arc A770 的 Strata 原生构建与专家数值验证

2026-12-13 · Windows 11 · Arc A770 16 GB · Ryzen 7 9700X · Phase 1

**原生引擎已构建。** 主程序为 `build-a770/strata.exe`，版本 0.1.78，模型族 qwen4exp，几何 q4_lite。AOT 目标为 acm-g10。编译基线为 Strata `7db50583baa0cb355bcb156cd51651260c771546`，本地修改见 [Phase 1 补丁](../../patches/strata-sycl/phase1-a770.patch)。补丁与基线的正向检查和对当前工作目录的反向检查均通过。

**目前验证到专家算子。** 本轮使用现有 OpenUncensored Q4_K_M 的真实权重，未写回 GGUF，未生成整模型 pack，未执行整模型推理。没有端到端命令图回放、首 token、吞吐、命中率、MTP 接受率或长上下文结果。未更改生产目录、模型管理脚本、配置文件、服务或驱动。补丁尚未推送到上游。

## 1. 运行与验证结果

| 检验 | 结果 | 记录 |
|---|---|---|
| AOT 构建和身份检查 | 0.1.78，qwen4exp，q4_lite | 主程序构建（`logs/build6.log`） |
| 算术和激活量化 CTest | 8 组 CPU 加 1 组 GPU，全通过 | 最终验证（`logs/phase1-final.log`） |
| CPU 指令分派 | 默认 AVX-512、VNNI、VBMI 均启用，编译对象含 ZMM VPDPBUSD | CTest 明细（`build-a770/Testing/Temporary/LastTest.log`） · 反汇编（`logs/cpu-vnni-asm.log`） |
| 索引读取 | 40 层、120 个张量、10,240 个主干专家，原始专家总计 19,633,537,024 字节。8 项错误输入全部被拒绝 | [索引测试](../../evidence/strata-sycl/phase1-tools/test-mixed-index.py) · [反向测试](../../evidence/strata-sycl/phase1-tools/test-index-errors.py) |
| 真实 CPU 输出与独立 ggml 量化运算 | 10,240 个专家，62,914,560 个输出值逐位一致。输入与中间激活量化字节一致 | 逐层对照（`logs/cpu-oracle/results.json`） |
| GPU 分组专家与浮点参考 | 10,240 个专家全部低于 3% 门槛，最大相对误差约 1.93% | 最终全量汇总（`logs/experts-build-a770-final/results.json`） |
| 11 层混合专家预填充反量化 | 2,816 个专家，合并与分开两种调用合计比较 14,763,950,080 个 FP16 值，零差异 | 最终全量测试日志（`logs/final-all.log`） |
| CPU 专家与浮点参考 | 10,236 个低于 3%，4 个超限，均为 gate 与 up 同型的层。全量脚本原样返回非零 | 超限案例与复算（`logs/cpu-oracle/results.json`） |

每个专家用 3 组确定性输入。输入由测试程序使用层号作为随机种子生成，维度 2048，中间宽度 512。浮点参考用 ggml 展开原始三个张量，再用双精度累加点积。相对误差是三组输出绝对差之和除以参考输出绝对值之和。该测试衡量算子误差，不能代替真实提示词的质量测试。

每组 CPU CTest 做 5,971,968 次有限浮点逐位比较，其中 1,105,920 次覆盖新增的三种量化组合。窗口宽度覆盖 1 至 8。各组会重复部分输入。GPU 激活量化另外检查 5 种 Q8_0 和 4 种 Q8_K 分布。

最终重链后，第二轮 AOT 全量测试与第一轮的 256 份分专家日志逐字节相同。AOT 和 JIT 的六层抽测输出在日志显示精度下相同。两种构建的完整输出张量没有逐位互比。见复查记录（`logs/phase1-checks.json`）、JIT 最终构建（`logs/jit-final.log`）和文件 SHA-256（`phase1-sha256.txt`）。

### 仍然超出原始浮点门槛的四个样本

| 主干层 | 专家号 | CPU 对浮点 | GPU 对浮点 | CPU 对独立 ggml 量化点积 |
|---:|---:|---:|---:|---|
| 22 | 139 | 3.808% | 1.93% | 逐位相同 |
| 32 | 44 | 3.616% | 1.47% | 逐位相同 |
| 32 | 56 | 3.128% | 1.29% | 逐位相同 |
| 35 | 103 | 3.021% | 1.26% | 逐位相同 |

[独立 CPU 程序](../../evidence/strata-sycl/phase1-tools/oracle.cpp)直接读取 GGUF 的 gate、up、down，用 ggml 自己的激活量化和点积重算。上述四例在 ggml 上复现同样误差，提示是当前激活量化相对浮点计算的差异。没有调整阈值、修改数据或排除这四例。CPU 和 GPU 使用不同的激活量化格式，后续仍需检查专家放置变化能否改变贪心输出。

## 2. 源码修改

- verify.cpp（`src/engine/sycl/src/core/verify.cpp`） 统一共享专家的分叉与等待条件。分段录制失败时结束录制、释放已生成的图并清除回调。流水线用 C++20 的 jthread 保证异常退出时等待工作线程。无主机循环的设备计划在提交之前收集 PLE 行，只有 stepped_ar 路径设置对应标志。
- 批量路由原本已有 256 选 8 的快速路径。新增 `STRATA_ROUTE8_WINDOW=1` 仅用于多 token 窗口的可选对照，默认关闭。没有引用其他显卡的速度增益作为本机结论。
- iq_pack.py（`src/terminal/tools/iq_pack.py`） 增加显式开关 `--sycl-mixed-gu`，写入本地扩展 v7。索引列为层号、gate/up/down 类型、层起点、专家字节数、三个 GGUF 绝对偏移。限单文件、40 层、256 专家、2048×512 的已核对组合。不开开关保留原行为。旧引擎不应读取该扩展索引。
- CPU 专家（`src/engine/src/kernels/cpu/native_expert.cpp`） 按投影选择点积和行宽。第 39 层 Q6_K 与 Q8_0 投影使用两份激活，共 4512 字节，池步幅 4544 字节。其他混合层共用 Q8_K。三路权重读取、缓存和临时缓冲尺寸按真实字节数计算。
- SYCL 专家（`src/engine/sycl/src/kernels/cuda/iq_kernels.dp.cpp`） 新增 Q4_K/Q6_K 与 Q6_K/Q8_0 的分组计算。混合层预填充先按投影反量化到 FP16，再进入既有矩阵乘法，避开只接受同型权重的快速分支。29 个同型主干层保留原分派。
- 此构建关闭 Q4S 和 oneMKL。仅针对 GGUF 单卡路线进行了验证。未验证多卡、远端专家或其他机型。

## 3. A770 的编译条件

使用 IntelLLVM 2026.2 和 Windows 驱动 32.0.101.9175。保留 Phase 0 已验证的大于 4 GiB 寻址、除法和平方根精度参数。AOT 需把 `-internal_options -cl-intel-fp64-gen-emu` 传给 ocloc。三项模拟环境变量单独使用仍会遇到双精度编译错误。独立模拟实验（`logs/emu2.log`）记录了成功的编译和运行。双精度模拟的性能成本尚未测量。

第一次完整 AOT 链接有 39 个 Intel 编译器内部除零错误。矩阵内核单独重编（`logs/matrix-errors.log`）覆盖 47 个模块，39 个 SG16 变体失败、8 个 DG2 SG8 变体通过。纯 SG8 构建排除 16 个 IQ3、16 个 IQ4、6 个可选 QSA 注意力变体和 1 个实验矩阵内核。保留 SG8 XMX，QSA 使用原有备用路径。

另建 JIT 对照版（`build-jit/strata.exe`）。JIT 首次量化自测异常退出，测试进程追加 `SYCL_PROGRAM_APPEND_COMPILE_OPTIONS=-ze-opt-fp64-gen-emu` 后通过。构建脚本只修改当前进程的环境。JIT 只抽测专家 7 的第 39、0、4、10、31、35 层。JIT 复验（`logs/jit-verified.log`）。

## 4. 本机复现

在 Windows PowerShell 里切到本目录。构建脚本用独立进程加载 MSVC 和 oneAPI，依赖本机已经安装的 Python 3.14、Ninja 和 CMake。

```powershell
Set-Location 'F:\LocalLLM\strata-sycl'
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\build-phase1.ps1 -Configure -Test -VerifyModel -AuditCpu
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\build-phase1.ps1 -Jit -Configure -Test -VerifyModel
```

全量算子扫描会重新读取所有主干专家，报告保留 3% 原门槛。含上述四个样本时预期退出码为 1。请结合结果文件区分超限样本和进程错误。

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tools\build-phase1.ps1 -SkipBuild -Sweep
```

## 5. 进入整模型验证前的边界

下一阶段需要准备独立的主干和稠密权重，原 GGUF 继续提供 PLE。小型稠密张量的 BF16 兼容转换要保留转换清单。不要把本轮的临时索引当作完整 pack。先验证无草稿 EAGER，再检查 STEPPED 实际图段、逐 token 输出、无主机 PLE 与 MTP。AOT 与 JIT 单测结果都无法证明整模型已正确运行。
