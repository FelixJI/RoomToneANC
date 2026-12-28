# AtomS3R V1B + A166 地址和按键自检

这是[静音测量](../atom_mic/README.md)的独立前置检查，只允许离线构建和主机回放。实物验证仍待 [#7](https://github.com/FelixJI/RoomToneANC/issues/7) 另行授权。

使用 ESP-IDF v5.4.3 在本目录的干净工作副本运行 `idf.py -DIDF_TARGET=esp32s3 build`。目标是实验性的纯 RAM 应用 `build/atom_probe.bin`，不可用于闪存、OTA 或 Launcher。

程序只探测两个 I²C 地址并检查 GPIO41，不写器件寄存器，不初始化显示屏，不启动 I²S。先看到 `I2C OK PRESS`，再出现 `PASS I2C + KEY` 表示 0x18 和 0x43 各应答一次，按键完成稳定的释放、按下和再释放。[主机测试](../../../tests/audio/atom_probe.cpp)覆盖地址无应答、上电按住和按键抖动等情形。即使自检通过，器件身份、功放静音、麦克风拨码和声路仍需独立验证。
