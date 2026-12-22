# 局域网面板的离线接入

三形态[内嵌网页](../firmware/web/index.html)无需 CDN。网络默认关闭，应用启动只执行内存自检。集成版已编入本机菜单和低优先级站点任务。主机仅验证模拟站点和回环，缺独立信任源时保持关闭。不要连接或更新设备。

## 临时输入和撤销

仅供独立授权后的台架操作。两板均需先完成本机自检、显示核实，处于监听状态。ADV 选择扫描码 61 的 USB setup 或 65 的 Clear network，见[键盘说明](ui.md)，释放后按 Enter。Atom 从状态页短按六次选 USB setup，七次选 Clear network。看清选项后另长按 800 ms 确认。未收到本机绘制回执的请求无效。

本机确认 USB setup 后，独占的 USB Serial/JTAG 端口在 60 秒内接收三行可打印 ASCII，每行用 LF 结束。依次是 1–32 字节的网络名、8–63 字节的口令、以 https:// 开头的预期 IPv4 地址。禁止使用带日志或回显的终端。该端口不能输入信任根、密钥或放行标志。只有独立平台策略 roomtone_local_trust 核实链、名称、地址、私钥、熵源和资源独占并提供临时材料，才允许使用站点。当前构建没有该策略，不打开端口或无线电。

成功后在本机状态页查看配对码。清除操作、地址变化、断链和锁止均先撤销会话。关闭忙时[所有者](../firmware/web/owner.h)持续重试至 off 并释放站点、端口和临时材料，期间拒绝新请求。重连须重新本机确认。配对码仅在显示任务合成，不传入共享状态报告。

仅集成版加载 [station.defaults](../firmware/station.defaults)。关闭 SoftAP、无线与 PHY 部分 IRAM 优化，非中断 FreeRTOS 函数按 IDF 选项移入闪存，使用体积优化。静态预算额外预留 6144 字节站点栈，实际握手内存、缓存未命中和 8 ms 时序仍待台架。默认版只执行内存自检，不启动菜单任务。固件使用 IDF v5.4.3 HTTPS 默认安全端口 443，地址不含端口。主机临时端口仅用于回环隔离。

## 所有权与信任

[本机接口](../firmware/web/service.h)由唯一低优先级本机配置任务使用。只有本机能选择 Start，传入本轮 SSID、口令、受信 HTTPS 地址、临时证书、私钥、与保护任务同源的 16 kHz 时钟和站点适配。join 必须以 RAM 存储接入指定的受保护局域网、禁用共享 NVS 和自动恢复凭据，成功须保持无线电可用，leave 断开并清除瞬态凭据。[站点适配](../firmware/web/station.h)仅使用 RAM，禁用 Wi-Fi 和 PHY 的 NVS 存储。配置任务须先验证证书链、名称与本机地址一致才置 verified，双方只信任预置的独立信任来源，禁止跳过浏览器证书告警。地址、权限或身份无法验证时不开放服务。私钥与配置只借用至关闭完成，配置任务负责销毁。禁止记录请求体、身份和请求头。

- 本机 Address 查看地址，Pair 获取仅本机显示的一次性 8 位码，60 秒或 5 次尝试后失效。浏览器同源 POST /pair 获取 192 位随机会话令牌，仅存页面内存，5 分钟后失效。新配对废止旧授权。Revoke 立即撤销访问，Close 或 Disconnect 停止服务，忙时必须重试到 off。退出、复位或内存门禁触发的端口禁用也要求所有者执行 Close。Launcher 版[退出](launcher.md)先关端口，quiesce 必须等服务停止。
- 每次读写用 X-Session，一般请求体最多 32 字节，独立上传使用单独的限长流。GET /state 不执行操作。POST /command 严格匹配 Origin 和递增 X-Sequence。仅停止可越过一条在途普通命令，推进序号使后到的旧命令失效。每次只接受一个配对会话和一个待确认动作，冲突后重读状态，不重发命令。没有跨域授权。静态代码和服务端均不把凭据放入 URL。参照 [OWASP 会话管理](https://cheatsheetseries.owasp.org/cheatsheets/Session_Management_Cheat_Sheet.html)和[来源校验](https://cheatsheetseries.owasp.org/cheatsheets/Cross-Site_Request_Forgery_Prevention_Cheat_Sheet.html)。
- 仅监听或取消撤销等待，活动中走停止保护。停止无需确认。单次和持续只在已校准的监听状态显示 Web: Single? 或 Web: Repeat?，等显示回执后 ADV 另按 Enter 或 Atom 另长按 800 ms。15 秒或会话到期失效。撤销、连接释放、设备按键或故障优先，断网不撤销已由人确认的本机控制。网页停止不承诺急停时延。
- 数值口径见[双板界面](ui.md)。限幅显示当前输出占上限比例，麦克风相对电平单位 dBFS。仅主动导出次数、取整时长、掉块、故障与至多 16 个趋势点，不含时刻、身份、版本或音频。Launcher 只提示回启动器，独立版[维护](update.md)另行确认，仅受信构建可用。

## 资源与复现

[HTTPS 适配](../firmware/web/https.cpp)使用 [IDF 5.4.3 HTTPS server](https://docs.espressif.com/projects/esp-idf/en/v5.4.3/esp32s3/api-reference/protocols/esp_https_server.html)。两个套接字、2 s 收发超时、12 KiB 任务栈，启动及处理请求时低于 128 KiB 内部堆则禁用。动态 TLS、Wi-Fi 峰值和握手期间的资源竞争仍须在台架验证。保护端只读原子事件和非阻塞写入单份标量报告，慢读时覆盖或跳过。每秒最多两次状态读取，过期 1 s 拒绝返回快照。

仓库根按 [CI](../.github/workflows/ci.yml) 的 C++17 Web 步骤和 python3 tests/integration/run.py 检验三形态、慢读、冲突、时效及退出。主机端口常驻 416 B，响应区 2052 B，关闭不分配额外状态。浏览器测试以本机 Chromium 和 playwright-core 执行 node tests/web/browser.cjs，该双视口用例的临时密钥只留内存。回环 HTTPS 单独检查受信和不受信，两个视口拦截所有浏览器请求并使用合成响应，C++ 另以模拟传输运行 HTTP 处理器、Guard 与配对服务。新增 Linux 回环测试 tests/web/loop.cjs 使用独立临时 HOME、NSS 数据库和一次性测试 CA。浏览器发出真实 HTTPS 请求，动态路由经私有管道交给 tests/web/loop.cpp 和固件处理器，校准结果由主机模拟。测试结束清除临时目录。运行方法见 CI 的 Web 步骤，需 OpenSSL 和 libnss3-tools。均不代表板上 TLS 已联调。
