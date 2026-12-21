# 静音启动与无板验证

首选板型为 [AtomS3R C126-V1B](board.md)，ESP-IDF v5.4.3，目标 esp32s3。旧 C126 未单独验证。固件入口保持初始化失败的静音状态，未启动 I²S、编解码器、功放、显示或串口回调。应用未向设备写音频，无法据此推断物理线路静音。

## 从干净检出复现

在仓库根目录使用 Linux、C++17 与 Docker。先准备官方镜像，构建在容器临时目录完成，不连接设备。

```sh
c++ -std=c++17 -Wall -Wextra -Werror -Ifirmware/audio tests/audio/test.cpp -o /tmp/audio-test
/tmp/audio-test
docker pull espressif/idf:v5.4.3
docker run --rm --network none -v "${PWD}:/src:ro" espressif/idf:v5.4.3 bash -ec 'cp -r /src/firmware /tmp/fw; cd /tmp/fw; idf.py build'
```

已有同版本 ESP-IDF 环境也可在干净的 firmware 目录运行 `idf.py build`。CI 在 required 中执行上述测试与交叉编译，日志中的目标和项目构建结果用于确认无板构建。

## 模拟契约

[SilentDuplex](../firmware/audio/duplex.h) 由单个时钟任务独占。每个 8 ms 节拍同时接收和交付各 128 点单声道归一化浮点数据。首块序号、首采样计数从零开始。输出固定为零。帧仅借用至下次调用，状态按值复制。显示和串口只能消费另行传递的快照，接口不依赖它们返回，也不保证跨线程访问安全。

- 上电、复位或重新初始化先清空唯一帧和计数。初始化成功仍只模拟静音采放。
- 时钟调用者向 tick 传入实耗微秒或空指针。超过 8000 µs、缺输入、跳号或重复、削顶或非有限值都清空输入输出，保留已完成计数，锁存第一个故障，直到显式复位或重新初始化。没有待播队列或动态缓冲。
- [主机断言](../tests/audio/test.cpp)检查故障后拒绝下一帧，重新启动从零开始。模拟一分钟不读取状态，逐块验证输入、输出、序号与采样计数。

这里的超时依赖调用者报告。任务本身挂起时的独立保护、真实 DMA、编解码器静音和声学尾音尚未验证。
