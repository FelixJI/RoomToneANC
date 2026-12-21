# 静音启动与无板验证

[Cardputer ADV 与 AtomS3R C126-V1B + A166](board.md) 使用 ESP-IDF v5.4.3，目标 esp32s3，关闭 PSRAM。固件保留真实驱动符号，`app_main` 默认不启动总线、采集或播放。没有开声或自动回放路径。

## 从干净检出复现

在仓库根目录使用 Linux、C++17 与已有的官方镜像。容器断网，只读挂载源码，在临时目录构建。

```sh
c++ -std=c++17 -Wall -Wextra -Werror -Ifirmware/audio -Ifirmware/board tests/audio/test.cpp -o /tmp/audio-test
/tmp/audio-test
docker run --pull never --rm --network none -v "${PWD}:/src:ro" espressif/idf:v5.4.3 bash -ec '
  for board in cardputer_adv atoms3r_v1b_a166; do
    mkdir "/tmp/$board"
    cp -r /src/firmware /src/dsp "/tmp/$board/"
    cd "/tmp/$board/firmware"
    idf.py -D ROOMTONE_BOARD="$board" build
  done'
```

干净构建必须显式选择板型。[required](../.github/workflows/ci.yml) 检查缺失与未知目标均配置失败，两板分别关闭 PSRAM，ADV 关闭控制台。各自的 roomtone.map 必须保留本板入口、I²S 读写及 I²C 读回符号，并排除另一板入口。

## 单任务接口

[Duplex](../firmware/audio/duplex.h) 仅依赖 C++17。主机假总线和 [双板共享驱动](../firmware/main/transport.h) 都实现 open、read、write、release、disable、clear。每次 open 创建新代，单个任务独占端口。显示、SD 与串口只消费另行复制的状态，不能跨线程操作端口。

[Atom 入口](../firmware/board/a166.h) `atoms3r::a166_run_muted` 与 [ADV 入口](../firmware/board/cardputer_adv/board.h) `cardputer_adv::cardputer_adv_run_muted` 均接收 [audio::Action 和 audio::Snapshot&](../firmware/audio/port.h)，每次执行一个动作，返回本次操作是否成功，交付状态副本与借用至下次调用的只读帧。

1. 明确授权后才可调用 `Action::start`。后端初始化时分配每方向 3 个 1024 字节 DMA 块，实时阶段使用固定缓冲。初始化失败同样撤出。
2. `Action::tick` 同步读取一块，检查代号、序号和输入，再写一块数字零，最后释放借用。每方向单声道 16 kHz，每块 128 点、8 ms。首块序号和首采样计数均为零，仅完整成功才递增。`open` 在启动时钟后预热一个周期，之后读取超时 2 ms，提交零等待（FreeRTOS 1 kHz），均短于一个保护周期；短传输、超时或队列溢出锁止。真实序号由本代同步读计数产生，溢出中断只置标志，不移交帧。
3. `Action::reset` 停止 TX 后停止 RX，归还已借块、清空公共帧和暂存，销毁 DMA 通道及队列。故障自动走相同撤出路径，保留完成计数，拒绝 tick 和 start，人工复位才清除锁止与计数。禁用或清理失败报告 cleanup，复位重试成功前不能重开。重复复位不会重复释放。

`digital_clear` 仅确认没有在途 DMA 和可复播的帧。运行中即使提交零块也为假。[IDF 驱动](https://github.com/espressif/esp-idf/blob/v5.4.3/components/esp_driver_i2s/i2s_common.c)重新分配零初始化的 DMA 环，TX 启用发送后清零。旧环销毁不承诺释放后的 RAM 已安全擦除。物理静音和声学尾音须独立验证。

## 主机回归与边界

[假总线测试](../tests/audio/test.cpp)对每种板级配置注入编解码器逐次写失败与 RX 已就绪但 TX 时钟启动失败，检查禁用、清空和故障锁止。每板各连续 7500 块不读取状态，逐块比对输入、零输出、序号与采样计数。轨迹中 O/R/W/F/D/C 分别代表初始化、读、写、释放、禁用、清空。正常块 RWF，初始化失败 ODC，旧代首块 RDFC，断流 RDC，写失败 RWDFC。清理失败时还检查再次复位和禁止重启。

主机注入的处理耗时超过 8000 µs 会锁止。真实后端只检测传输错误、超时和溢出，尚无板上处理耗时、任务挂起独立保护、DMA 时序、物理静音或现场证据。

## 授权输出接入点（#45）

默认后端不变：`run_muted` 以 `session = 0` 打开端口，任何非零块都不会写入 TX。集成路径新增 [output.h](../firmware/audio/output.h) 的 `Permit` 与 `run_output`，串行所有者在**同一次** `tick(permit, offer)` 里读帧、复核并写块，不排队、不预播：

- `Permit{session, first, deadline, active, epoch}` 由保护所有者从当前块 Ticket 派生（[scheduler.h](../firmware/runtime/scheduler.h)），随 Request 值拷贝。`start(session)` 绑定授权会话；相对帧 0 由该请求的绝对 `first` 绑定一次，之后只接受 `first == origin + frame.first_sample`，首次监听不从零开始也能对齐。
- 读返回后、提交前重新核对：保护任务在任何 Locked/Muted 刻度调用 `*_revoke_output()` 原子递增代次，签发时读入 `epoch`；阻塞读期间被撤权、或请求在槽内期间已撤权（签发代次落后）都锁止（gap），旧块绝不写入。非零块达到或超过 `deadline` 锁止（timeout）；无时钟的总线一律拒绝非零块。会话、时间、NaN/饱和外或未激活的 offer 写零并记 `refusal`。
- TX 写入前按板型转为 32 位立体声，两槽同一样本，±1 以外饱和不回绕，非有限值拒绝，转换兜底为零。
- 反馈：`Status` 的 `applied_blocks`、`applied_peak`、`applied_first` 只在总线确认成功后更新，`denied/refusal` 覆盖拒绝、撤权、迟到与提交失败（`written`）；Guard 收到 `output_denied` 即锁止。均为数字证据，不代表声学输出。

硬件仍禁用：`IdFPort::compute` 只在 Scheduler 产生请求时调用 `roomtone_audio_output`，而 `Signals.ready` 没有已核实的适配器，Guard 停留在 Muted，不会发出请求也不会调用 `Action::start`。#46 需提供已核实的路径/面板就绪信号与显式启动授权，接线点为 `roomtone_audio_output`、`*_run_output` 与 `*_revoke_output`，均已在固件入口中定义。

主机反例见 [假总线测试](../tests/audio/test.cpp) 的 `authorized` 与 `no_clock`：旧块、他会话、相对当绝对、读中撤权、迟到、NaN、提交失败、短写、跨代重开与默认 session 0 均写零或锁止，并检查最终写入值、轨迹与计数。
保护和串行任务固定在核 0。转换完成后，仅在最终复核与单次零等待写入期间暂停本核任务切换，中断保持可用。跨核生命周期撤权由 IPC 同步交给核 0。撤权先完成则拒绝写入，提交先完成则恢复调度后复核代次，变化即禁用并清理。未取得 DMA 描述符时不等待、不重试。提交耗时、调度抖动与线上清空时间仍须台架核对。
