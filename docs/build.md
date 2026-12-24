# V7 双板构建与内部 RAM 预算

当前矩阵按三种形态各构建默认版与集成版。下文保留 v0.2 双板基线与 [#24 三形态布局](#24-增补三形态交付)。

## 调度配置

每个目标独立解包。省略 `ROOMTONE_INTEGRATED` 或显式设为 `OFF` 时仍只执行内存自检。仅 `idf.py -D ROOMTONE_INTEGRATED=ON` 选择集成路径，板型与形态参数见下文。CMake 会缓存选择，切换时使用全新构建目录。恢复默认版须从干净源码重新构建，不能只改文件名。

矩阵输出六份应用与一份清单。集成版键追加 `_integrated`，文件名以 `-Integrated.bin` 结尾，版本前缀为 `ADV-`、`A16-`、`LNC-`。构建检查反汇编 ELF 中的 `app_main`，核对仅集成版直接调用调度入口，并用默认镜像替换同板集成镜像验证拒绝路径。矩阵在三份集成构建中额外传入 `-D ROOMTONE_LOCAL_IO=1` 编入本机按键任务。显示未核实，无法确认选择。集成构建不授予真实声路或网络权限，禁止直接用于实机。

保护与采集处理任务分别使用原预留的 8 和 24 KiB 栈。集成版另扣 8 KiB 内部堆预算，覆盖交接缓冲、任务与队列控制块及对齐。DMA 仍按双向立体声计算，扣除后至少保留 128 KiB。此处只能证明静态预算，栈高水位、堆碎片和实际调度时延留待台架验证。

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

[required](../.github/workflows/ci.yml) 在一个作业里串行执行六个配置。[构建脚本](../.github/build_matrix.py) 核对归档中的完整提交号，为每板单独解包、生成 sdkconfig 并链接。检查 esp32s3、关闭 PSRAM、板级默认配置、ADV 禁用控制台、本板独有入口及 [I²S 与 I²C 符号](audio.md)。容器内 dist 只允许存在六份应用镜像及 manifest.json。下表列独立版基础名称，Launcher 见增补，集成版后缀见上文。构建记录打印到日志，退出即丢弃临时目录，无上传或烧录。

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
- 接入[控制与保护](runtime.md)后，音频栈由原来的 8 KiB 增至 24 KiB。跟踪器的汉宁窗和频谱临时数组共 600 + 241 个 double，合计 6728 B，约 6.57 KiB，还需容纳输入块、复数计算和嵌套调用。独立保护任务另预留 8 KiB。两板映射均须含 roomtone_audio、roomtone_protect 和 roomtone_process。
- 只有 ADV 链接[可选诊断](diagnostics.md)的 roomtone_diagnostics、roomtone_screen 和 roomtone_summary。显示与 SD 消费任务各预留 4 KiB，合计计入 diagnostic_stacks，即使默认不写卡也扣除。Atom 不链接这三个入口，诊断栈预算为零。实机启用前须在相同配置下重新核对时序、栈水位、急停及丢块情况。
- 按[双工传输](../firmware/main/transport.h)和[块长](../firmware/audio/duplex.h)计算 DMA 数据，收发 2 × 每向 3 块 × 128 帧 × 双槽 × 4 字节。
- 余量为容量减静态占用、全部栈预留和 DMA 数据。暂定保留 128 KiB，给未逐项计入的驱动、描述符、队列、任务控制块、堆开销和碎片留空间。任一板不足则失败。静态对象随映射自动计入，新增任务栈、堆缓冲或 DMA 布局变化须同步更新预算。保留线和栈预留是工程假设，仍需按 [V9](requirements.md) 测低水位、栈余量及分配结果。

## 离线故障回归

以下 12 项为 #14 原用例，required 保持只读挂载 `.github`，不得删减。
针对诊断入口，分别从 ADV 链接映射移除 roomtone_summary，向 Atom 映射插入同名入口。两项检查都须拦截，恢复原映射后再验证预算。

[测试脚本](../.github/test_build_matrix.py) 要求缺失或未知板型、注入 CMake 构建失败、缺文件、Atom 改名冒充 ADV、板型记录错配、镜像摘要损坏、同版本等长错配、旧提交和 Atom 栈预算超限 1 字节都返回非零并命中对应诊断。恢复后再检查完整清单和两板预算。任何反例误绿或恢复失败都会终止 required。主机测试、台架和现场证据各自独立。

## #24 增补：三形态交付

### 板型与形态选择

`ROOMTONE_BOARD` 仍只接受 `cardputer_adv`、`atoms3r_v1b_a166`，缺省即拒绝。新增 `ROOMTONE_VARIANT=standalone`（缺省）或 `launcher`；launcher 仅允许 `cardputer_adv`，Atom + launcher、未知 variant 与未知组合均 `FATAL_ERROR`。三项目目录与 manifest 键如下，版本前缀后仍接 27 字符提交编码。Launcher 是独立链接的镜像，不链接独立版自刷入口，禁止把独立镜像改名交付。

| 目录 / manifest 键 | 板型 | variant | 交付名 | 版本前缀 | 形态 |
|---|---|---|---|---|---|
| cardputer_adv | cardputer_adv | standalone | RoomToneANC-Cardputer-ADV.bin | adv- | USB 首装物料 + OTA 应用包 |
| atoms3r_v1b_a166 | atoms3r_v1b_a166 | standalone | RoomToneANC-AtomS3R-A166.bin | a16- | USB 首装物料 + OTA 应用包 |
| cardputer_adv_launcher | cardputer_adv | launcher | RoomToneANC-Cardputer-ADV-Launcher.bin | lnc- | 仅 Launcher 应用镜像 |

### 三种交付形态

- **USB 首装物料**（仅独立版）：bootloader、分区表、初始 otadata 和应用，位置取各 build 的 `flasher_args.json`。不交付 merged 镜像，不手工拼偏移。
- **独立 OTA 应用包**：上表两份独立 .bin，经本机确认的局域网 OTA 写入备用槽，不能用作整机首装。
- **Launcher 应用镜像**：仅 roomtone.bin 应用段，不含 bootloader、分区表、otadata、NVS 或其他应用数据，不假定固定偏移，由 Launcher 管理。

### 8 MiB 独立布局

两板独立版共用同一分区表：

| 分区 | 偏移 | 长度 | 用途 |
|---|---|---|---|
| nvs | 0x9000 | 0x4000 | 配置保留区，OTA 不擦除 |
| otadata | 0xd000 | 0x2000 | 双槽启动状态与回滚计数 |
| phy_init | 0xf000 | 0x1000 | 射频校准 |
| ota_0 | 0x10000 | 0x3f0000 | 应用槽 0 |
| ota_1 | 0x400000 | 0x3f0000 | 应用槽 1 |

bootloader 与分区表位置以 `flasher_args.json` 为准。应用槽末端 0x7f0000，8 MiB（0x800000）尾部留 64 KiB。[Cardputer ADV](https://docs.m5stack.com/en/core/Cardputer-Adv) 与 [AtomS3R](https://docs.m5stack.com/en/core/AtomS3R) 官方标称 8 MB，实物容量须在授权后台架用 esptool `flash_id` 核实，当前 UNVERIFIED。

**#24 产物仅供离线验证，禁止 USB 首装和 OTA。** 当前检查构建布局和回滚配置，[独立版维护](update.md)已接入首启确认，当前离线镜像未配签名信任，仍禁用写入。IDF v5.4.3 的[引导器源码](https://github.com/espressif/esp-idf/blob/v5.4.3/components/bootloader_support/src/bootloader_utility.c#L355-L465)将无 factory、初始空 otadata 的首次选择与已有 NEW 记录的升级分开处理。初始应用登记为 VALID，升级应用才需确认 PENDING_VERIFY。以下是后续目标流程，仍待实机验证。

- 回滚开启，`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`。新固件首启处于待验证态，静音自检通过后显式标记有效；标记前复位或自检失败即回退原槽。首个应用写入空 otadata 时没有回退目标，须提示 USB 恢复。
- 首装需另行授权，USB 一次性写入全部物料，保留 NVS，禁止整片擦除。初始 otadata 为空，由引导器选择 ota_0。先备份并核对旧数据位置，不明则停止。
- 旧布局迁移：OTA 前读取当前分区表，须与本表逐项一致（双槽偏移、长度、nvs 与 otadata）且项目名相同，否则拒绝更新并提示 USB 恢复。4 MiB 表、单 ota 表、Launcher 表或来源不明一律拒绝。

### Launcher 约束

操作与隔离见 [ADV Launcher](launcher.md)。

[Launcher 3.1.0](https://github.com/bmorcelli/Launcher/releases/tag/3.1.0) 按[上游应用导入说明](https://github.com/bmorcelli/Launcher/wiki/Obtaining-binaries-to-launch)核对，设备 的可用槽、应用头格式和实际空间余量均为 **UNVERIFIED**。最小空间按应用长度向上取整到 64 KiB，实际安装前须另验槽位。清单记录取整前后长度，不改分区、不自刷。

### 清单字段

沿用 esptool `image_info --version 2` 的 `Validation hash` 作摘要，不增加摘要算法。每条记录核验：

| 字段 | 来源 |
|---|---|
| 板型、variant、形态 | manifest 键、链接入口、默认配置与应用版本前缀 |
| 源码 SHA | 归档 pax comment = 完整提交号 |
| 工具链 | 编译器首行 + IDF v5.4.3 |
| 镜像内身份 | image_info 的 Chip、Project name、App version |
| 用途 | 独立版应用和 USB 物料引用，或 Launcher app-only。OTA 签名及激活由 #29 实现，当前产物不授予更新权限 |
| 长度 | 字节数，Launcher 另记 64 KiB 取整值 |
| 摘要 | Validation hash（valid） |
| 最小空间 | 独立版为应用长度，另核对 0x3f0000 槽；Launcher 取整长度 |

USB 物料逐项记录 `flasher_args.json` 内路径与偏移。原双板键 `cardputer_adv`、`atoms3r_v1b_a166` 字段不变，提供兼容视图；清单严格检查保留。

### 三形态共同复核

三项目均复核无 PSRAM、ADV 控制台关闭、内部 RAM、任务栈和 DMA 预算，方法同上。Launcher 链接映射不得出现 `esp_ota_begin`、`esp_ota_end`、`esp_ota_mark_app_valid_cancel_rollback`；独立版须含自刷入口（#29 已接入）。

### 新增离线故障

除原 12 项外，还注入 Atom 配 Launcher、未知形态、漏 Launcher 产物、同板改名双向互换、超槽、错误布局和缺失引导文件，各项均须非零退出并命中诊断。另注入错误闪存容量、USB 布局、初始 otadata 和 Launcher 回滚误开。恢复后全矩阵六镜像通过。主机未执行项与台架、现场证据分列。
