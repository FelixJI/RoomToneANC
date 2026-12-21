# Launcher 形态操作与恢复

仅适用 `cardputer_adv_launcher`（Cardputer ADV），Atom 无此形态。产物、清单与 64 KiB 取整见 [build.md 增补](build.md#24-增补三形态交付)，约束见 [implementation.md 7.3](implementation.md#73-安装换版与恢复)。

## 固定版本与安装格式

- Launcher 固定 [3.1.0](https://github.com/bmorcelli/Launcher/blob/3.1.0/README.md)。启动画面按 **Sel (Enter)** 进入选单，无操作则自动启动已安装应用。
- ADV 键盘为 TCA8418（地址 0x34，SDA 8、SCL 9、INT 11），见上游 [CardputerADV.md](https://github.com/bmorcelli/Launcher/blob/3.1.0/boards/m5stack-cardputer/CardputerADV.md) 与 [interface.cpp](https://github.com/bmorcelli/Launcher/blob/3.1.0/boards/m5stack-cardputer/interface.cpp)。普通 Cardputer 的按键行为不得套用到 ADV。
- 安装格式仅 `RoomToneANC-Cardputer-ADV-Launcher.bin`（`lnc-` 前缀，仅应用段），经上游 WebUI 或 SD 导入。实际槽位、应用头与空间余量 UNVERIFIED，导入前待测。

## 操作

1. 以下为待台架核验的操作。首次安装前先备份并核实上游 USB 恢复方案，再导入镜像，不改分区、不整片擦除。
2. 开机后松开所有键。启动画面按 Enter 进入选单，选中 RoomToneANC 后 Enter 启动，不操作则自动进入。
3. 进入应用时先静音自检，旧授权与校准一律清空，开机、自动选中、应用重入、软件复位均相同。启动键未释放不得启用。无卡、未知布局、无可用配置区或读写失败均安全降级，无法确认音频路径时禁止输出。
4. 任一模式先按 **Esc 急停**（不同时触发菜单或重启），松开后按 9，松开并等到 Exit? Enter 画面完成，再按 Enter。

## 退出序列

停止后撤销等待与远端会话、停止新命令、清空控制与 DMA、确认数字静音、释放总线和已占外设，然后显示手动重启和启动选单的操作提示。释放或静音确认失败则留在安全锁止。

## 返回选单与恢复

- 无经验证的一键返回接口，实物 UNVERIFIED。软件菜单只提示手动重启并在启动画面按 Enter，不执行复位。普通重启不等于已返回选单。
- 台架需验证用户能选中其他应用并重新进入 RoomToneANC，每次重新自检与授权，其他应用数据不变。复核 GPIO43 与 UART（控制台关闭）、复位瞬态和由启动器带入的按键。
- 停用时在选单改选其他应用，恢复时重新选择已安装的 RoomToneANC，缺失时再核对槽位并重新导入。USB 恢复方案未核实前标 UNVERIFIED。

## 隔离边界

仅使用会话 RAM，禁用整区擦除、全局 NVS 清理和独立版自刷。不写 Launcher 注册表、启动选择、其他槽、凭据或公共文件。独立 ADV 与 Atom 不链接此返回逻辑。向 Web 提供能力标志与退出通知，不依赖 Web 上线。

## 离线复核

[保护适配](../firmware/main/launcher.h)要求调用方确认按键矩阵释放且 FIFO 已排空，path_verified 须来自本轮自检，默认均为假。启动不读卡、不尝试发现或修复配置区。Esc 后沿用锁止态，在独立的退出确认后立即停止接单。所有者用 roomtone_launcher_finish(nullptr) 获取阶段和提示，revoke 为真须作废外部会话。停机时仅所有者调用一次带钩子的入口，先撤权、排空票据并等待工作任务退出，随后重建工作对象，调用双工 reset 销毁 DMA、释放音频总线并复核静音，最后释放其余外设。任何失败均无选单提示。硬件挂起、软件复位和 ROM 在 GPIO43 上的瞬态不能靠应用的控制台配置排除。

仓库根执行 [required](../.github/workflows/ci.yml) 中 ADV Launcher 的 C++17 命令。[回放](../tests/launcher/test.cpp)核对上电按住、软件复位、自检缺失、Esc 与退出竞争、七种释放失败（包括排空后仍有在途访问）及五类模拟写入口的哨兵。[链接检查](../.github/build_matrix.py)比对三形态入口和自刷符号。上电仍只做内存自检，未连接硬件调度器、屏幕或实际启动选单。
