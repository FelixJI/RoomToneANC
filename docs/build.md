# V7 双板构建与内部 RAM 预算

在仓库根目录用 Linux、干净检出和已有的 ESP-IDF v5.4.3 镜像复现。源码取自 HEAD，未提交改动不会进入固件。

```sh
set -eu
export GITHUB_SHA="$(git rev-parse HEAD)"
mkdir -p build
git archive --format=tar --output=build/source.tar "$GITHUB_SHA" firmware dsp
docker run --pull never --rm --network none -v "${PWD}/.github:/checks:ro" \
  -v "${PWD}/build/source.tar:/source.tar:ro" -e GITHUB_SHA \
  espressif/idf:v5.4.3 bash -ec '
    cd "$(mktemp -d)"
    python3 /checks/build_matrix.py "$GITHUB_SHA" /source.tar
    python3 /checks/test_build_matrix.py "$GITHUB_SHA"'
```

[required](../.github/workflows/ci.yml) 在一个作业里串行执行两个目标。[构建脚本](../.github/build_matrix.py) 核对归档中的完整提交号，为每板单独解包、生成 sdkconfig 并链接。检查 esp32s3、关闭 PSRAM、板级默认配置、ADV 禁用控制台、本板独有入口及 [I²S 与 I²C 符号](audio.md)。容器内 dist 只允许存在以下两份应用镜像及 manifest.json。构建记录打印到日志，退出即丢弃临时目录，无上传或烧录。

| 板型 | 固件名 | 应用版本前缀 |
|---|---|---|
| cardputer_adv | RoomToneANC-Cardputer-ADV.bin | adv- |
| atoms3r_v1b_a166 | RoomToneANC-AtomS3R-A166.bin | a16- |

前缀后接完整 Git 提交号的 20 字节经 URL 安全 Base64 编码、去掉填充后的 27 个字符，合计 31 字节。用 esptool 的 image_info 核对最终文件内芯片、项目、版本及 ESP-IDF，并要求 IDF 自带镜像摘要有效。逐字节对照本次链接映射所在目录的构建输出，防止混入同版本等长旧镜像。清单另记录编译器、配置、字节数和预算。

## 按板核算

下表为接入控制器前的静音构建基线（18d4759），单位为字节。当前版本以构建日志和清单里的 memory 字段为准。每次检查重新读取 roomtone.map 和生成的配置。

| 板型 | DRAM 容量 | 静态占用 | 系统任务栈 | 音频栈预留 | DMA 数据 | 余量 | 超出保留线的可用额度 |
|---|---:|---:|---:|---:|---:|---:|---:|
| ADV | 341760 | 58592 | 17152 | 8192 | 6144 | 251680 | 120608 |
| Atom | 341760 | 58840 | 17152 | 8192 | 6144 | 251432 | 120360 |

- 从 dram0_0_seg 取起点和长度。静态占用按 _heap_low_start 减起点计算，覆盖共享指令区占位、数据、BSS、对齐和已链接的静态缓冲。独立 IRAM、RTC RAM、PSRAM 均不计入可用额度。
- 保守合计主任务 3584、ESP 定时器 3584、FreeRTOS 定时器 2048、系统事件 2304、每核空闲 1536 和 IPC 1280。即使任务未启动仍预留。
- 接入[控制与保护](runtime.md)后，音频栈由原来的 8 KiB 增至 24 KiB。跟踪器的汉宁窗和频谱临时数组合计约 6 KiB，还需容纳输入块、复数计算和嵌套调用。独立保护任务另预留 8 KiB。两板映射均须含 roomtone_audio、roomtone_protect 和 roomtone_process。
- 只有 ADV 链接[可选诊断](diagnostics.md)的 roomtone_diagnostics、roomtone_screen 和 roomtone_summary。显示与 SD 消费任务各预留 4 KiB，合计计入 diagnostic_stacks，即使默认不写卡也扣除。Atom 不链接这三个入口，诊断栈预算为零。实机启用前须在相同配置下重新核对时序、栈水位、急停及丢块情况。
- 按[双工传输](../firmware/main/transport.h)和[块长](../firmware/audio/duplex.h)计算 DMA 数据，收发 2 × 每向 3 块 × 128 帧 × 双槽 × 4 字节。
- 余量为容量减静态占用、全部栈预留和 DMA 数据。暂定保留 128 KiB，给未逐项计入的驱动、描述符、队列、任务控制块、堆开销和碎片留空间。任一板不足则失败。静态对象随映射自动计入，新增任务栈、堆缓冲或 DMA 布局变化须同步更新预算。保留线和栈预留是工程假设，仍需按 [V9](requirements.md) 测低水位、栈余量及分配结果。

## 离线故障回归

针对诊断入口，分别从 ADV 链接映射移除 roomtone_summary，向 Atom 映射插入同名入口。两项检查都须拦截，恢复原映射后再验证预算。

[测试脚本](../.github/test_build_matrix.py) 要求缺失或未知板型、注入 CMake 构建失败、缺文件、Atom 改名冒充 ADV、板型记录错配、镜像摘要损坏、同版本等长错配、旧提交和 Atom 栈预算超限 1 字节都返回非零并命中对应诊断。恢复后再检查完整清单和两板预算。任何反例误绿或恢复失败都会终止 required。主机测试、台架和现场证据各自独立。
