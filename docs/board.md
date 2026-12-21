# AtomS3R 与 A166 的免焊接口

本次只构建 [静音固件与模拟音频接口](audio.md)。目标为 ESP32-S3，首选 C126-V1B。固件不配置以下总线，不发出探测音。数字零值测试不能证明上电瞬态、功放静音或麦克风通路正常。

## 版本与引脚

[M5Stack 型号表及修订记录](https://docs.m5stack.com/en/core/AtomS3R)将 C126 与 C126-V1B 列为 AtomS3R，V1B 移除了 BMM150。旧 C126 仅作为候选，未单独验证显示、底座和启动时序。两版底部引脚按同一份资料核对，实物兼容性均待测。

按 [A166 总线表与原理图](https://docs.m5stack.com/en/atom/Atomic_Audio-3.5_Base)和 [AtomS3R 配套示例](https://docs.m5stack.com/en/arduino/projects/atomic/atomic_audio-3.5_base)对照，方向以主控为准。

| 信号 | GPIO | 方向和用途 |
| --- | --- | --- |
| SDA / SCL | 38 / 39 | I²C 控制，ES8311 地址 0x18，PI4IOE5V6408 地址 0x43 |
| BCK / WS | 8 / 6 | 主控输出位时钟和帧同步，收发共享 |
| DIN | 7 | 从 ES8311 ASDOUT 接收 |
| DOUT | 5 | 送至 ES8311 DSDIN |

## 时钟和待测项

[厂商驱动](https://github.com/m5stack/M5Atomic-EchoBase/blob/0d4e074127903d5d2b2a466c7d766584c32f7da8/src/M5EchoBase.cpp)使用 16 位双槽标准 I²S，由 SCK 提供编解码器时钟，无独立 MCLK 引脚。示例按 44.1 kHz 分时录放。项目模拟每方向单声道 16 kHz，每块 128 点。若按双槽各 16 位传输，预期位时钟为 512 kHz。实物阶段仍须确认时钟分频、有效槽、同步全双工和复位静音，不能直接沿用示例音量或自动回放。

A166 的 CTIA 插座接外部音箱时，麦克风拨码应为 ON 以保留板载麦克风。OFF 会在插入后切换到外部麦克风。插入检测、板载扬声器关闭、模拟接地与实际尾音均待单独授权验证。
