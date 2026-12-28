# 两板音频接口

[静音固件](audio.md)按目标编入一种后端，上电不启动音频。以下为原理图、官方驱动和代码对照，尚无实物证据。

## Cardputer ADV

仅支持 `cardputer_adv`。按 [M5Stack 官方 Audio 引脚表](https://docs.m5stack.com/en/core/Cardputer-Adv)和 [ADV v1.0 原理图第 3 页](https://m5stack-doc.oss-cn-shenzhen.aliyuncs.com/1178/Sch_M5CardputerAdv_v1.0_2025_06_20_17_19_58.pdf)独立配置 [ADV 板级路由](../firmware/board/cardputer_adv/board.h)。方向以 Stamp-S3A 为准。

| 信号 | GPIO | 方向和用途 |
| --- | --- | --- |
| SDA / SCL | 8 / 9 | I²C 控制 U6 ES8311，7 位地址 0x18 |
| SCLK / LRCK | 41 / 43 | 共享位时钟和帧同步输出，无独立 MCLK |
| ASDOUT | 46 | 主控输入，接收左槽 |
| DSDIN | 42 | 主控输出，双槽数字零 |

- 板载 U8 模拟 MEMS 连接 MIC1P/MIC1N。参照 [M5Unified 的 ADV 麦克风回调](https://github.com/m5stack/M5Unified/blob/fb20bf98cf73416bf15e004cd4b2237972900f7d/src/M5Unified.inl)，0x01 取 0xBA，启用 ADC 侧时钟，0x14 取 0x10，PGA 最低，0x17 取 0xBF。双 32 位槽使用下述四倍频。
- U5 NS4150B 功放由 J7 插座的 HP_DET 电路控制 AMP_EN，主控没有独立的功放控制脚。固件不访问 A166 扩展器。两路上游均保持静音，显式写入并读回 0x12 = 0x02 使 DAC 掉电，0x13 = 0x40 保持耳机驱动关闭。厂商说明插线会关闭扬声器功放，插拔瞬态、扬声器实际关闭与板载麦连续性仍须本板验证。无 A166 麦克风拨码。
- GPIO43 用于 LRCK。[ADV 配置](../firmware/board/cardputer_adv/sdkconfig.defaults)关闭 IDF 控制台，避免 UART0 TX 占用。复位至应用接管前的 ROM 波形待实测。

## AtomS3R 与 A166

`atoms3r_v1b_a166` 首选 C126-V1B。[M5Stack 型号表及修订记录](https://docs.m5stack.com/en/core/AtomS3R)将 C126 与 C126-V1B 列为 AtomS3R，V1B 移除了 BMM150。旧 C126 仅作为候选，未单独验证显示、底座和启动时序。两版底部引脚按同一份资料核对，实物兼容性均待测。

按 [A166 总线表与原理图](https://docs.m5stack.com/en/atom/Atomic_Audio-3.5_Base)和 [AtomS3R 配套示例](https://docs.m5stack.com/en/arduino/projects/atomic/atomic_audio-3.5_base)对照，方向以主控为准。

| 信号 | GPIO | 方向和用途 |
| --- | --- | --- |
| SDA / SCL | 38 / 39 | I²C 控制，ES8311 地址 0x18，PI4IOE5V6408 地址 0x43 |
| BCK / WS | 8 / 6 | 主控输出位时钟和帧同步，收发共享 |
| DIN | 7 | 从 ES8311 ASDOUT 接收 |
| DOUT | 5 | 送至 ES8311 DSDIN |

## 共用时钟与槽位

- [M5Stack 总线实现](https://github.com/m5stack/M5Atomic-EchoBase/blob/0d4e074127903d5d2b2a466c7d766584c32f7da8/src/M5EchoBase.cpp)以 SCK 作为编解码器时钟，无独立 MCLK 引脚。示例主机使用 16 位双槽，但编解码器按 32 位配置。16 kHz 下双 16 位槽对应的 512 kHz 缺少[厂商分频表](https://github.com/m5stack/M5Atomic-EchoBase/blob/0d4e074127903d5d2b2a466c7d766584c32f7da8/src/es8311.cpp)支持。
- [共享 I²S 驱动](../firmware/main/transport.h)两板均用 Philips 标准双 32 位槽，WS 16 kHz，BCK 为 16000 × 2 × 32 = 1.024 MHz。I²S0 一次创建 TX/RX，先使能 RX，再由 TX 提供共享时钟。按 WS 低的左槽取有符号 32 位样本，除以 2³¹ 转为单声道。右槽丢弃，TX 双槽均零。串行字长不代表 ADC 精度。
- 按 [ES8311 寄存器表第 15–21、25 页](https://download.kamami.pl/p1199750-ES8311.DS.pdf)与上述厂商驱动，[A166 配置](../firmware/board/atoms3r.h)先按扩展器静音值把输出锁存器置零，再配置方向和驱动。[两板共用初始化](../firmware/board/es8311.h)将ES8311 复位延时至少 20 ms，设从模式，写 0x31 双静音位、0x32 最低音量。0x01 选 BCK，0x02 将 1.024 MHz 乘四至 4.096 MHz，按厂商 16 kHz 系数设置 0x03–0x08。0x09 和 0x0A 均设 0x10，正常 WS 极性，DAC 选左槽。两板在 RX 与 TX 启动后重写并核对 0x0D，确认时钟运行时的模拟电路配置。开启模拟麦克风与 ADC，PGA 和额外数字增益均设 0 dB，省略示例中的 DAC、耳机驱动上电和功放解静音。配置写入和读回必须成功，复位命令只检查写入结果。

### Atom 静音测量工具的 VMID 检查

[独立测量工具](../tools/bench/atom_mic/README.md)复用上面的 A166 准备步骤，时钟启动前仍需完整读回 0x0D = 0x01。[工具专用的静音配置](../tools/bench/atom_mic/main/muted.h)还写入并核对 0x12 = 0x02 和 0x13 = 0x40，保持 DAC 关闭及输出开关的复位配置。Atom 和 ADV 的主固件仍使用原来的启动和读回规则。

[ES8311 寄存器表第 18–20 页](https://download.kamami.pl/p1199750-ES8311.DS.pdf#page=18)列出 VMIDSEL 的充电与正常工作编码。工具启动 RX、TX 后再写一次 0x0D = 0x01，最多读三次。仅完整字节 0x02 通过。读到 0x01 时等待一个 1 kHz 调度节拍后再读，不重复写。读写失败、其他值或第三次仍未就绪均停止并清理。轮询次数是本工具的实验上限。手册没有保证该寄存器会自动切换或在此期限内完成。须另行验证硬件读回和停机行为，不能据此确认模拟静音。

## 台架待测

须另行授权后用逻辑分析仪确认两时钟、左槽确有有效麦克风数据、首块对齐、双向连续性和复位波形。分板核对功放控制、A166 扩展器极性、实际增益、功放静音与启动瞬态。寄存器读回不能证明模拟路径静音。

A166 的 CTIA 插座接外部音箱时，麦克风拨码应为 ON 以保留板载麦克风。OFF 会在插入后切换到外部麦克风。插入检测、板载扬声器关闭、模拟接地与实际尾音均待单独授权验证。
