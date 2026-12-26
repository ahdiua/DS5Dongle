# XInput 格斗游戏设置与时序验证

## 建议设置

1. 使用标准固件，以原生 DualSense 身份连接。在网页选择「实时」并保存到 Flash。也可以安装 `hidapi` 后执行下面的命令。
2. 单击 BOOTSEL，等 LED 闪两次、Windows 识别 Xbox 360 手柄后再启动游戏。只改配置而继续使用原生身份时，需要重连 USB。
3. 游戏原生支持 XInput 时，先在该游戏的控制器设置中关闭 Steam Input。用训练模式的输入历史检查快速换向、斜方向、轻点、双击和同时按键。对照测试只改一个设置。

```powershell
python tools/config_tool.py set polling_rate_mode=3
python tools/config_tool.py get
```

固件保留原有设置。新配置默认 500 Hz。固定 1000 Hz（`2`）和实时（`3`）都在全速 USB 的 `0x81 IN` 上请求 1 ms 轮询。固定 500 和 250 Hz 分别请求 2 和 4 ms。不要用马达和指示灯的 `0x02 OUT` 间隔来判断输入速度。可用 [USBView](https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/usbview) 核对端点和 [Windows 全速轮询周期表](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/usbspec/ns-usbspec-_usb_endpoint_descriptor)。

## 哪些状态会在途中消失

主机取走已提交的报告之前，固件不能替换它。实时档在端点空闲时立即提交。如果端点忙，数字按键在等待期间按下又松开，固件可以保留一次中间变化，最长保留 2 ms。补发之后下一包追上最新状态。方向和动作键取同一份历史按键组合，避免把两次输入合成为误触。若只需补方向、但新状态已有动作键，优先发新状态。纯摇杆移动不会排队。

固定档在预估轮询前取最新输入。开始等待时就确定本轮截止时间，主循环跨过窗口后立刻补交。即使蓝牙持续送来相同按键值，固件也会把每个新蓝牙帧视为新输入。一个 USB 周期中有多次变化时，较早的状态仍可能被覆盖。

## 可重复的主机测试

在仓库根目录运行。需要 Python 3 和支持 C++20 的 g++。

```powershell
python -B -m unittest discover -s tests -v
python tests/test_xinput.py --benchmark
```

第一条包含固定相位、时钟偏差、提交失败、按键顺序、USB 挂起恢复和输出端点恢复等回归。第二条把真实 XInput 驱动、描述符和节拍器接到模拟 USB 端点。模拟主循环每 20 µs 运行一次，扫描 64 个 USB 相位，每相位重复 128 轮。每轮依次送入 ↓、↘、→+A、松开，以及单独的一次 A 轻点。每个动作只持续一个蓝牙输入帧，刻意测试最短状态。

下表采用蓝牙帧间隔 1.25 ± 0.10 ms、逐帧到达的场景。每个动作共 8,192 次。从蓝牙帧可供主循环读取开始计时，到模拟主机取走包含该状态的 USB 报告为止。只统计确实送达的四种非零状态的分位数，漏掉的状态另列。

| 设置 | P50 | P99 | 漏掉 ↘ | 漏掉单帧 A |
|---|---:|---:|---:|---:|
| 250 Hz | 0.842 ms | 1.510 ms | 68.19% | 68.38% |
| 500 Hz | 0.855 ms | 1.508 ms | 37.52% | 38.83% |
| 1000 Hz | 0.508 ms | 1.000 ms | 0 | 0 |
| 实时 | 0.508 ms | 1.000 ms | 0 | 0 |

这些比例只描述特意压缩到一帧的输入。间隔改成 4 ms 并逐帧到达时，四档均保留了全部测试动作。把中立、↓、↘、→+A、松开压在同一次蓝牙处理内时，实时档保住了 →+A 和松开，两个较早方向没有送达。单次保护无法还原完整的积压序列。游戏若在两次读取之间错过一个短状态，USB 已交付也无法保证游戏记录它。

## Windows 实测

切入 XInput 后持续转动摇杆，先测 20 秒再测几分钟。默认选择首个在线槽位，多手柄可指定 `--slot 0` 至 `--slot 3`。

```powershell
python tools/xinput_timing.py --duration 20
```

工具只统计 [XInputGetState](https://learn.microsoft.com/en-us/windows/win32/api/xinput/nf-xinput-xinputgetstate) 的状态编号变化和采样循环空档。静止或重复状态会拉长变化间隔。若两行都出现长空档，先排查本地调度。若只有状态变化出现长空档，再对照有线手柄、相邻 USB 端口、无线环境与不同固件。工具独立于游戏进程，无法直接观察 [Steam 游戏内手柄模拟](https://partner.steamgames.com/doc/features/steam_controller/steam_input_gamepad_emulation_bestpractices?l=english)。

固件默认不输出 UART 日志，并采用上游关闭 CYW43 信道评估的设置。干扰较大时可用 `-DENABLE_AFH_ASSESSMENT=ON` 编译对照版。性能测试请关闭 `ENABLE_UART`、`WAKE_DEBUG` 和 `ENABLE_VERBOSE`。分别参考上游的 [UART 观察](https://github.com/awalol/DS5Dongle/commit/488984c790fb31a9aab4f16ead6a834390a03799) 和 [AFH 观察](https://github.com/awalol/DS5Dongle/commit/96917926f2db7a3884c9422961721c405b80c0e5)。

要测按键到画面的总延迟，应在同一台电脑、同一训练场景、相同显示与帧率设置下，用高速摄影或硬件触发分别记录输入和画面。上面的驱动仿真没有计入物理按键扫描、无线传输、Windows 驱动、游戏采样或显示延迟。
