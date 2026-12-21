# AtomS3R 与 A166 的免焊接口

[静音固件](audio.md)编入 ESP32-S3 的实际收发后端，首选 C126-V1B。上电不启动总线。以下均为资料与代码对照，尚无实物证据。

## 版本与引脚

[M5Stack 型号表及修订记录](https://docs.m5stack.com/en/core/AtomS3R)将 C126 与 C126-V1B 列为 AtomS3R，V1B 移除了 BMM150。旧 C126 仅作为候选，未单独验证显示、底座和启动时序。两版底部引脚按同一份资料核对，实物兼容性均待测。

按 [A166 总线表与原理图](https://docs.m5stack.com/en/atom/Atomic_Audio-3.5_Base)和 [AtomS3R 配套示例](https://docs.m5stack.com/en/arduino/projects/atomic/atomic_audio-3.5_base)对照，方向以主控为准。

| 信号 | GPIO | 方向和用途 |
| --- | --- | --- |
| SDA / SCL | 38 / 39 | I²C 控制，ES8311 地址 0x18，PI4IOE5V6408 地址 0x43 |
| BCK / WS | 8 / 6 | 主控输出位时钟和帧同步，收发共享 |
| DIN | 7 | 从 ES8311 ASDOUT 接收 |
| DOUT | 5 | 送至 ES8311 DSDIN |

## 时钟与槽位

- [M5Stack 总线实现](https://github.com/m5stack/M5Atomic-EchoBase/blob/0d4e074127903d5d2b2a466c7d766584c32f7da8/src/M5EchoBase.cpp)以 SCK 作为编解码器时钟，无独立 MCLK 引脚。示例主机使用 16 位双槽，但编解码器按 32 位配置。16 kHz 下双 16 位槽对应的 512 kHz 缺少[厂商分频表](https://github.com/m5stack/M5Atomic-EchoBase/blob/0d4e074127903d5d2b2a466c7d766584c32f7da8/src/es8311.cpp)支持。
- [A166 后端](../firmware/main/a166.cpp)两端均用 Philips 标准双 32 位槽，WS 16 kHz，BCK 为 16000 × 2 × 32 = 1.024 MHz。I²S0 一次创建 TX/RX，先使能 RX，再由 TX 提供共享时钟。按 WS 低的左槽取有符号 32 位样本，除以 2³¹ 转为单声道。右槽丢弃，TX 双槽均零。串行字长不代表 ADC 精度。
- 按 [ES8311 寄存器表第 15–21、25 页](https://download.kamami.pl/p1199750-ES8311.DS.pdf)与上述厂商驱动，[初始化表](../firmware/board/atoms3r.h)先按扩展器静音值把输出锁存器置零，再配置方向和驱动。ES8311 复位延时至少 20 ms，设从模式，写 0x31 双静音位、0x32 最低音量。0x01 选 BCK，0x02 将 1.024 MHz 乘四至 4.096 MHz，按厂商 16 kHz 系数设置 0x03–0x08。0x09 和 0x0A 均设 0x10，正常 WS 极性，DAC 选左槽。开启模拟麦克风与 ADC，PGA 和额外数字增益均设 0 dB，省略示例中的 DAC、耳机驱动上电和功放解静音。配置写入和读回必须成功，复位命令只检查写入结果。

## 台架待测

须另行授权后用逻辑分析仪确认两时钟、左槽确有有效麦克风数据、首块对齐、双向连续性和复位波形。核对扩展器极性、实际增益、功放静音与启动瞬态。寄存器读回不能证明模拟路径静音。

A166 的 CTIA 插座接外部音箱时，麦克风拨码应为 ON 以保留板载麦克风。OFF 会在插入后切换到外部麦克风。插入检测、板载扬声器关闭、模拟接地与实际尾音均待单独授权验证。
