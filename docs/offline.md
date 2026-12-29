# 双板三形态离线验收

适用于 [#42](https://github.com/FelixJI/RoomToneANC/issues/42)、[#65](https://github.com/FelixJI/RoomToneANC/issues/65) 与 [#66](https://github.com/FelixJI/RoomToneANC/issues/66)。只验合成数据、主机调度回放与无板构建。禁止根据本页刷机、启用声音、接入实际网络或签发台架通过。

## 从干净检出复跑

以根目录同一提交为准，先记录 `git rev-parse HEAD`。Linux 需要 Python 3、C++17 与 Docker。完整命令和依赖版本见 [required](../.github/workflows/ci.yml)。依次运行以下主机检查，再按[断网构建步骤](build.md)运行构建和负例。浏览器另按工作流准备 Playwright Core 1.51.1、Chromium、OpenSSL 和 NSS，使用临时用户目录和回环 TLS。不要关闭证书检查。

```sh
python3 .github/test_check_repository.py -v
python3 .github/check_repository.py
python3 tests/tracker/run.py
python3 tests/tracker/test_evidence.py -v
python3 tests/control/run.py
python3 tests/control/test_matrix.py -v
python3 tests/evaluate/run.py -v
python3 tests/evaluate/track.py -v
python3 tests/integration/run.py
```

只复算[静默声场演示](resonance.md#移动虚拟测点)时，沿用工作流中的 Playwright Core、`NODE_PATH` 和 `CHROME_BIN`，在根目录运行 `node tests/web/field.cjs`。测试直接打开本地页面，按一个周期的 128 个时刻独立叠加声压，复核三种视口的读数、触摸和键盘操作，无需启动服务。

[调度回放](../tests/integration/scheduled.cpp)与固件共用 [Scheduler::start、tick、process、stop](../firmware/runtime/scheduler.h)。主机替换分配、任务、时钟和外设，在按键扫描预热后从零开始。固件与主机共用[启动编排](../firmware/main/startup.h)，先做静音内存自检，再由[本机证据](../firmware/main/local_proof.h)核对当前轮次的按键释放、屏幕绘制回执与声路自检。仅主机替身提供模拟授权，固件始终不签发实物授权。

第 0 块显示静音，第 1 块通过保护检查后由串行任务在定时作业外执行 [AudioStart](../firmware/main/audio_start.h) 启动，第 2 块开始监听。缺少回执、自检或授权时不打开端口。启动自检失败或模拟总线打开失败时保持静音。通过模拟按键确认校准和控制，检查授权前的静音、校准探测及授权后的受控非零输出。另在调度队列仍有非零待播帧时复位，验证旧许可失效、校准清除、待播帧未写入及重新自检后只监听。

输入参数见[合成路径](runtime.md)。每形态启动后运行 225000 个 8 ms 块，合计 28800000 个样本。额外短回放覆盖单次、断号、急停和重新自检。三次编译使用同一工具链，临时目录保存 ADV 合成基准，逐块比较授权、模式、校准、切换时刻、原因、有效频率和模拟总线实际写入的每个样本。首差报场景与块号，结束移除临时基准。

第 3000 块撤源时同时断开模拟站点，检查旧会话失效、静音和重捕获。ADV 另延后消费写卡请求，超时停写，检查退出后无迟写及原文件不变。独立版在监听时请求维护，经本机确认、双工清空、一次性上传、内存槽选择后重新启动。Launcher 在远端申请同块按 Esc，清除待确认请求，另选退出并确认。重新载入时重复静音启动流程，首次采集仅监听，旧授权、校准和待写数据不能复用。

同一入口另跑故障分支。两独立版模拟站点在备用槽已写入 288 字节后断链，安装器返回 `interrupted`，活动槽仍为 0，继续调度 65 块检查静音和撤权。Launcher 拒绝维护和上传，在远端申请待处理时按 Esc，确认退出后注入外设释放失败，检查 `Cleanup failed` 提示、重复退出和迟到按键均不能恢复运行。测试清理后模拟人工重新载入，不代表已返回菜单。三形态均观察重启后前 300 块，检查无自动授权、无非零输出，重新配对后旧令牌的读取和控制均返回 403，新令牌可读。

普通回放和带 `--evidence` 的回放都核对实际编译形态。ADV 独立版写基准，Atom 独立版和 ADV Launcher 分别逐块比较。先核对双板每板 225000 块，再查三种形态各自的 90、93、110 Hz 场景、持续与单次撤源、断号和急停，共 12 条 V5。重启时还要核对活动槽、旧令牌拒绝和 300 块静音。单个进程的日志不能代表全部通过。只有命令返回 0 且出现最后的 `V8 three schedulers` 才完成这项模拟。

出现 `EVIDENCE_MISSING`、退出非零或缺少结束行时，停止使用本次结果并保持静音。按报错核对编译形态、比较角色、缺失场景和实际触发原因。修正后从头重跑，另选新路径。正常回放完成后可用 `python3 tests/integration/test_replay.py -v` 复查错角色、漏项、错配和排他写入。它会复用本机刚编译的测试程序。

需要机器复检时运行 `python3 tests/integration/run.py --evidence build/integration/recovery.json`。默认只打印结果。指定路径必须不存在，全部断言通过后才新建 `roomtone-recovery-v1` 合成报告，按 adv、atom、launcher 记录故障原因、活动槽（Launcher 为 null）、旧令牌拒绝与静音结果。提交来自本地 HEAD，`dirty=true` 仅供本地排查。失败时查看标准错误的场景、块号和断言原因，不沿用旧报告。

主机用模拟站点和内存存储，任务按确定顺序执行。按键和声路自检由虚拟板提供，未运行 FreeRTOS、真实 DMA 或引导器。回环浏览器、签名工具、资源故障与时间边界由独立用例补充。集成构建没有默认信任来源、已核实显示或可用声路，未在设备上运行。

## 生成分板报告

[#67](https://github.com/FelixJI/RoomToneANC/issues/67) 的 [报告入口](../host/evaluate/report.py) 在根目录运行。用下面第一条回放命令替换普通回放，已有本次同一干净提交的 recovery.json 时直接运行第二条。

```sh
python3 tests/integration/run.py --evidence build/integration/recovery.json
python3 -m host.evaluate report --commit "$(git rev-parse HEAD)" --recovery build/integration/recovery.json --templates
```

先读报告开头的 `action`、`next_step` 和 `stop_sources`。不要按返回 0 或搜索文本里的 FAIL 判定。复检规则里也会出现 FAIL。

- **STOP** 表示至少一份离线证据已判失败。停测并保持静音，保留失败记录。按 `source` 核对 `failures`，排查后另存复检结果。其余形态即使没有失败，也没有取得准入。
- **RECHECK** 表示证据不足。上面的模板示例即使联合回放全部符合预期也只会要求补证。按各形态的 `missing` 查缺项。离线报告不能批准上板，台架和现场实测均须另行授权。
- **无法判定** 表示输入不可信。整批拒绝，先停测并保持静音，核对原件、提交、形态与联合回放。没有部分报告，也不能沿用上次的结论。

用[两次预检的命令示例](evaluate.md#复检同一目标的多份记录)复走失败路径。第一个 ADV 急停超限，第二个达到边界，报告仍为 STOP，定位到 `--bench 1 adv #16` 的 `emergency`。序号从 1 开始，按命令行全部 `--bench` 的顺序计数，不在板内重排。`--recovery launcher` 等标签指联合回放里的形态。核对 `muted` 是否静音、`old_token_rejected` 是否拒绝旧令牌、`active_slot` 是否为预期槽位。Launcher 应为 null，不能自刷。

标准输出仅含 JSON。指定 `--output` 时在系统临时目录排他新建文件，行动提示写到标准错误。STOP 及失败位置总会在写出前提示，包括重定向、拒绝覆盖和新建失败。输入拒绝返回 1，参数错误或拒写返回 2。管道已断、写满或标准输出刷新失败时也按拒写处理，保留已判定的行动。不要使用残缺输出。若标准错误已关闭或无法写入，终端可能没有提示。可写的正文仍会生成，务必核对开头的行动和失败来源。不要把没有提示当作通过。

输出为匿名 JSON。variants 下的 adv、atom、launcher 分别记录板型、固件、配置和 V1–V17。每项 simulated 只评价 sources 指向的合成片段，missing 列出仍需补齐的证据。not_applicable 只排除明确列出的子项，例如 Launcher 无独立版写槽步骤，仍须验证禁止自刷。real 恒为 EVIDENCE_MISSING。形态内及整份报告按 FAIL、EVIDENCE_MISSING、SIMULATED_PASS 从差到好取最差，保留各条失败和缺项。退出码 0 仅表示计算完成。

- `--templates` 为三形态分别生成绑定同一提交的 #16、#7、#30 合成预检。V5、V6、V9、V10 复用[台架复检](evaluate.md)，保留原有待测项。可改用多份 `--bench` 记录。
- `--recovery` 读取一次联合故障回放。按形态核对静音（V11）、旧令牌（V14）、退出或中断（V16）、槽位及维护保护（V17）。这些子项单列为 subcheck，模拟通过时整项仍缺证据，失败则整项失败。只有三份均完整且符合预期才记录 V8 模拟通过，因为回放入口在三形态逐块比较全部完成后才签出该文件。报告只检查输入契约，无法验证手工改写的来源。
- 可省略任一类证据，未给出的形态和项目保留缺项。显式给出的文件不可读、重复键、提交或板型错配、重复回放形态、dirty 不为 false 均拒绝。V1–V4、V7、V12、V13、V15 没有导入专门结果，仍按下表另核，不能从本报告推断通过。

## 按提交核对

| 门槛 | 复核证据 | 仍缺的证据 |
| --- | --- | --- |
| V1、V2 | [跟踪](tracker.md)与[闭环](control.md)的识别、拒识、衰减与撤出 | 只限合成输入 |
| V3、V4 | [匿名功率复算](evaluate.md)拒绝无效组与配置混用 | 目标耳位、邻点和房间对照均 EVIDENCE_MISSING |
| V5、V6、V9、V10 | 按形态与模式用 last_before 确认触发前 128 点内有输出，再以 trigger、last、zero 核对 1600 样本急停与硬故障上限和 32000 样本撤源上限；30 分钟为虚拟时间 | 各板急停、尾音、有人值守稳定性、内存低水位、栈、CPU 和截止期均 EVIDENCE_MISSING |
| V7、V8 | 六份应用、工具链、版本、布局、入口反汇编与内存预算，负例恢复；有效频差 ≤0.001 Hz、样本差 ≤0.00001 | 不推断板间实测一致性 |
| V11–V13 | [模式](modes.md)的静默等待、跨界复现、撤权与人工恢复 | 实物按键与重新锁定待测 |
| V14、V15 | [临时站点](web.md)、[诊断](diagnostics.md)与回环双客户端 | 真实握手峰值、断链和慢卡并发待测 |
| V16、V17 | [Launcher](launcher.md)退出清理、[维护](update.md)故障注入与临时测试签验 | 实际切换、引导、掉电与 USB 恢复待测 |

## 分板检查与停止条件

先按[构建用途](evaluate.md#先核对构建用途)逐板生成绑定完整提交的 bench 模板。分开保存板型、形态、提交、相对时钟及配置，不使用个人信息或原始录音。由 Actions 对应提交的构建记录读取 size、compiler、idf、defaults、layout、memory.margin。默认版仅做静音内存自检。控制演练核对 `_integrated` 目标、`-Integrated.bin` 文件和大写版本前缀。内存保留线为 128 KiB，负余量即拒绝。用错包或旧模板须停测、保留原失败记录并重新核对。当前所有镜像均禁止上板。

| 形态与版本前缀 | 另获授权后先核对 | 停止与恢复 |
| --- | --- | --- |
| ADV 独立 adv- / ADV- | TCA8418 读回、屏幕偏移和背光、共享 I²C、GPIO43、声路、卡及电量证据 | 未核实则停用相应能力；双槽或回退不明时保持静音，核实 USB 备份，见 #16、#32 |
| AtomS3R V1B + A166 独立 a16- / A16- | 底座版本、按键、128×128 显示与 LP5562、采放方向和增益 | 接触、时钟、恢复条件不明即停止，单独核对 USB 与旧槽，见 #7、#32 |
| ADV Launcher lnc- / LNC- | 3.1.0 槽位、应用段、矩阵释放、队列排空、独立提示和非自有文件 | 清理或提示缺回执时禁止重用，不自刷，不声称已回菜单，见 #30 |

任何实测缺口均保持 EVIDENCE_MISSING。出现非预期输出、授权残留、断流未静音、超时、版本或布局不符时标记 NOT_ACCEPTED，停止该板后续步骤。修复后从相同配置的离线门禁和静音自检重新开始。现场准入另按[需求](requirements.md)逐板判断。
