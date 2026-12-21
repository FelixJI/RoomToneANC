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
2. `Action::tick` 同步读取一块，检查代号、序号和输入，再写一块数字零，最后释放借用。每方向单声道 16 kHz，每块 128 点、8 ms。首块序号和首采样计数均为零，仅完整成功才递增。读写超时各 16 ms，短传输或队列溢出锁止。真实序号由本代同步读计数产生，溢出中断只置标志，不移交帧。
3. `Action::reset` 停止 TX 后停止 RX，归还已借块、清空公共帧和暂存，销毁 DMA 通道及队列。故障自动走相同撤出路径，保留完成计数，拒绝 tick 和 start，人工复位才清除锁止与计数。禁用或清理失败报告 cleanup，复位重试成功前不能重开。重复复位不会重复释放。

`digital_clear` 仅确认没有在途 DMA 和可复播的帧。运行中即使提交零块也为假。[IDF 驱动](https://github.com/espressif/esp-idf/blob/v5.4.3/components/esp_driver_i2s/i2s_common.c)重新分配零初始化的 DMA 环，TX 启用发送后清零。旧环销毁不承诺释放后的 RAM 已安全擦除。物理静音和声学尾音须独立验证。

## 主机回归与边界

[假总线测试](../tests/audio/test.cpp)对每种板级配置注入编解码器逐次写失败与 RX 已就绪但 TX 时钟启动失败，检查禁用、清空和故障锁止。每板各连续 7500 块不读取状态，逐块比对输入、零输出、序号与采样计数。轨迹中 O/R/W/F/D/C 分别代表初始化、读、写、释放、禁用、清空。正常块 RWF，初始化失败 ODC，旧代首块 RDFC，断流 RDC，写失败 RWDFC。清理失败时还检查再次复位和禁止重启。

主机注入的处理耗时超过 8000 µs 会锁止。真实后端只检测传输错误、超时和溢出，尚无板上处理耗时、任务挂起独立保护、DMA 时序、物理静音或现场证据。
