# RoomToneANC

针对约 100 Hz 间歇嗡声的枕边窄带主动降噪原型。使用一只误差麦克风和一台现有有源音箱，目标是在一个耳位获得可重复的改善，同时检查周边是否增噪。

**当前仅做离线验证。** [无板静音构建](docs/audio.md)与[底座接口](docs/board.md)尚无实物验证或现场降噪结论。先在电脑上验证跟踪、失锁与静音，再接入 AtomS3R、Atomic Audio-3.5 Base 和有线音箱。不要以固定频率持续试播。

| 从这里开始 | 用途 |
| --- | --- |
| [三形态离线验收](docs/offline.md) | 复跑主机与无板构建，核对分板实测缺口和停止条件 |
| [需求规格](docs/requirements.md) | 范围、用户操作、V1–V10 基线与 V11–V17 扩展门槛 |
| [实施方案](docs/implementation.md) | 选型、接线、算法、保护和试验步骤 |
| [测量记录表](docs/measurements.csv) | 按耳位和对照点填写每组关–开–关数据 |
| [主机跟踪器](docs/tracker.md) | 生成合成信号，复核逐窗频率、拒识和失锁时序 |
| [虚拟闭环](docs/control.md) | 复算次级通道辨识误差、配对衰减和失配退出时序 |
| [双板构建](docs/build.md) | 复现固件构建，核对目标、内部 RAM 预算和异常拦截 |
| [按键与显示](docs/ui.md) | 查看两板的校准选择、启用确认和急停操作 |
| [运行与保护](docs/runtime.md) | 核对数字静音、故障锁止和双板回放证据 |
| [ADV 可选诊断](docs/diagnostics.md) | 查看频谱、电量、匿名摘要字段和写卡故障回放 |
| [GitHub Issues](https://github.com/FelixJI/RoomToneANC/issues) | AI Flow 目标、任务、前置依赖和执行状态 |
| [协作规则](AGENTS.md) | 变更、验证、隐私与合并要求 |

v0.3 的模式、Launcher、Web 和 OTA 扩展见实施方案第 7 节，实物均待验证。v0.2 基线支持 Cardputer ADV 和 AtomS3R V1B + A166。两种固件共用降噪算法，各自校准和验收。上面的 Atom 接线是其中一条路径。

首次现场验证须有人值守，从静音开始，保持可直接关闭音箱。原始录音、房间照片、住址和设备凭据请留在本地。
