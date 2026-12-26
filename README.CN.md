# Pico2W DualSense 5 Bridge
[English](./README.md)
> 将 Pico2W 变成 DS5 手柄的无线适配器

# 关于本 Fork

**本仓库是 [awalol/DS5Dongle](https://github.com/awalol/DS5Dongle) 的 Fork。**
上游项目实现了 DualSense 蓝牙转 USB 的核心功能；本 Fork 在保留上游功能的基础上，
主要增加了以下特点：

- 单击 BOOTSEL，可在原生 DualSense 与 Xbox 360 兼容 XInput 模式之间实时切换。
- 面向 Windows 的固定 XInput 映射：PS 键映射为 Xbox Guide，触摸板任意位置点击
  映射为 Back/View。
- BOOTSEL 多击控制：扫描/切换手柄、重启、进入刷机模式、切换 USB 模式和清除配对。
- Windows PowerShell 7 一键构建及环境清理脚本，固定依赖版本并支持 UTF-8 输出。
- 为 Pico2W、Pico W 和 Waveshare RP2350B-Plus-W 提供 CI 编译及发布固件。

感谢上游作者及贡献者完成原始项目和核心固件。

# 功能特点
 - 支持HD震动
 - 支持在运行时切换为 Windows 10/11 可识别的 Xbox 360 兼容 XInput 手柄

# 使用方法
1. 按住 Pico 上的BOOTSEL进入刷机
2. 将 .uf2 文件拖入进去
3. 将 DS5 手柄进入蓝牙配对模式
4. Enjoy it

***你可能需要在控制器处于匹配模式时重新插拔 pico***

- 手柄连接到pico以后，系统才会显示设备

# BOOTSEL 按键功能

固件运行时，Pico2W 板载的 BOOTSEL 按键支持以下操作：

- 单击：在原生 DualSense 模式和 Xbox 360 兼容 XInput 模式之间切换
- 双击：扫描/切换已配对的手柄
- 三击：正常重启 Pico
- 四击：重启并进入 BOOTSEL 刷机模式
- 长按约 1.5 秒：清除所有已保存的手柄配对

单击切换后，Pico 会断开并重新枚举 USB 设备，但不会断开当前蓝牙手柄。
板载 LED 闪烁一次表示已切换到原生 DualSense 模式，闪烁两次表示已切换到
XInput 模式。

XInput 模式适用于需要 Xbox 手柄的 Windows 10/11 游戏，支持常规按键、方向键、
摇杆、模拟扳机、Guide 键和双马达震动。触摸板无论按在左侧还是右侧，点击都会
映射为 Xbox Back/View 键；该模式不提供触摸位置数据、陀螺仪、手柄音频、
自适应扳机和网页配置。XInput 输入端点会沿用已保存的回报率设置（250 Hz、
500 Hz、1000 Hz 或实时），且只发送有变化的新数据：实时模式在数据到达时立即
发送，固定回报率在主机下一次轮询前一刻发送最新状态。追求最低延迟请选实时。
由于 XInput 模式下无法使用网页配置，请先在原生 DualSense 模式中设置回报率。XInput 选择只在当前手柄连接期间有效；手柄断开、切换手柄、
重启或断电后都会自动恢复原生 DualSense 模式，再次单击也可立即切回。XInput
模式不支持“按 PS 键唤醒”和“放回底座使电脑休眠”。该模式仅面向 Windows PC，不能让适配器连接 Xbox
主机。

# Pico 配置调整
你可以通过网页调整Pico的内部设置

- 用于正式固件: https://ds5.awalol.eu.org
- 用于测试固件: https://ds5-dev.awalol.eu.org

**忽略音量调节**（`lock_volume`）支持三种模式：

- `0`：关闭。
- `1`：游戏/软件——忽略 HID 输出报文中的音量、静音修改，仍可通过系统 USB Audio 调节。
- `2`：UAC（系统音量）——忽略 USB Audio 的音量、静音修改（包括 Windows 设备音量），
  游戏/软件的 HID 控制仍然生效。

两种忽略模式均覆盖扬声器、耳机和麦克风。请先设置好设备音量和静音状态，再选择忽略 UAC 调节。
USB Audio 查询会返回最后一次接受的 USB Audio 值。Windows 滑块可能仍会移动，因为主机
可能缓存自己请求的值。忽略 UAC 调节无法阻止游戏或 Windows 应用音量混合器在音频到达适配器之前
对音频采样进行衰减。

### 用玩家指示灯显示电量

运行 `python tools/config_tool.py set player_light_battery=1` 开启并保存到 Flash。
触摸板下方的白灯每盏代表约 20% 电量，采用左右对称的灯型：

| 手柄上报电量 | 玩家指示灯（● 亮，○ 灭） |
| --- | --- |
| 0–20% | ○○●○○ |
| 21–40% | ○●○●○ |
| 41–60% | ○●●●○ |
| 61–80% | ●●○●● |
| 81–100% | ●●●●● |

充电时继续显示电量，充满后五灯全亮。开启后游戏不能覆盖电量显示，RGB 灯条不受影响。
设为 `player_light_battery=0`（默认）可恢复游戏对玩家指示灯的控制。

### 触摸板分区映射

在网页的「按键映射 → 触摸板分区」中选择触摸或点击，再选左上、左下、右上或右下，
指定输出按键后保存到 Flash。两种事件共 8 项，默认均未映射。

- **触摸**：手指接触时持续输出所在区域的按键，滑动跨区时切换，抬起时释放。支持双指。
- **点击**：指物理按下触摸板，不是轻点。按住时，已设置的分区点击取代同区触摸和整板点击；
  没有匹配的分区点击时，整板点击仍按原设置输出。触摸坐标仍会传给游戏。
- 「仅鼠标」模式下，鼠标启用时不触发分区映射。按 PS + 触摸板可暂时关闭鼠标。

### Pico W 版本

Pico W 由于性能问题，只能支持震动，不支持扬声器。
你可以通过开启 `-DPICO_W_BUILD=ON` 编译项去开启 Pico W 固件编译，或者在 Github Action 下载预编译的固件

### USB 唤醒支持

标准固件已经内置 PS 键唤醒功能，不再需要单独的 `feat/usb-wake` 分支或
`ds5-bridge-wake.uf2`。该功能默认关闭，可在网页配置中打开“按 PS 键从睡眠中唤醒
PC”。启用后，原生 DualSense 模式会增加 HID 键盘接口并声明 USB 远程唤醒能力；
XInput 模式不提供该功能。

极为建议在使用该功能前阅读  #60 和 #61

### 社区分支
https://github.com/MarcelineVPQ/DS5Dongle-OLED-Edition
https://github.com/zurce/DS5Dongle-OLED

# 当前问题:
- 声音可能有点小卡顿

# 性能

音频编解码、重采样以及蓝牙/USB 热路径现在从 RAM 执行。完整音频路径可在默认的
150 MHz 时钟下运行，不再需要旧版本使用的 320 MHz、1.2 V 超频设置。

# 未来计划
请查看[DS5Dongle plan](https://github.com/users/awalol/projects/5)

# 编译

### Windows 11（PowerShell 7，无需 WSL）

如果已经克隆仓库，请在仓库根目录运行：

```powershell
pwsh .\tools\build-windows.ps1
```

也可以只下载 [`tools/build-windows.ps1`](tools/build-windows.ps1)，然后在其所在目录运行：

```powershell
pwsh .\build-windows.ps1 -Repo https://github.com/ahdiua/DS5Dongle.git
```

脚本会准备 CMake、Ninja、Python、Git、ARM GNU 工具链、Pico SDK 和 TinyUSB，
并将依赖环境放在 `%USERPROFILE%\.ds5-build`。生成的 `ds5-bridge.uf2` 会复制到
脚本目录和桌面。重复运行时会复用已经安装的依赖。

### Windows 构建环境清理

默认清理当前仓库的 `build` 目录，以及清理脚本旁生成的 UF2：

```powershell
pwsh .\tools\clean-windows.ps1
```

预览完整清理（包括 `%USERPROFILE%\.ds5-build` 依赖环境和桌面固件副本）：

```powershell
pwsh .\tools\clean-windows.ps1 -All -WhatIf
```

确认预览无误后去掉 `-WhatIf` 即可执行。可用 `-Desktop` 仅增加桌面 UF2 清理，
或用 `-Dependencies` 增加 `.ds5-build` 清理；`-All` 同时启用两者。如果托管的
DS5Dongle 克隆中有未提交文件，脚本会拒绝删除，只有确认要丢弃这些文件时才使用
`-Force`。通过 `winget` 安装的系统级工具不会被卸载。

### 其他平台

需要 Pico SDK **2.3.1**，并把 SDK 里的 TinyUSB 子模块切换到 `98741b55`（SDK 自带的子模块仍指向 0.18.0，版本太旧）：

```sh
git -C <sdk>/lib/tinyusb fetch --depth 1 origin 98741b55959564746998d0453c32d87064629d7c
git -C <sdk>/lib/tinyusb checkout --detach 98741b55959564746998d0453c32d87064629d7c
```

然后初始化本仓库的子模块并编译：

```sh
git submodule update --init --recursive
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DPICO_SDK_PATH=<sdk>
cmake --build build --target ds5-bridge
```

Windows 下可直接运行 `tools\build-windows.ps1`，macOS 下运行 `tools/build-macos.sh`——两个脚本都会自动准备上述版本的 SDK 与 TinyUSB。

# 致谢
 - [rafaelvaloto/Pico_W-Dualsense](https://github.com/rafaelvaloto/Pico_W-Dualsense) - 灵感来源
 - [egormanga/SAxense](https://github.com/egormanga/SAxense) - 震动报文
 - [https://controllers.fandom.com/wiki/Sony_DualSense](https://controllers.fandom.com/wiki/Sony_DualSense) - 数据报文结构
 - [Paliverse/DualSenseX](https://github.com/Paliverse/DualSenseX) - 扬声器数据包报文
