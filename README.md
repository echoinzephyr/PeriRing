# 环电 PeriRing

<img src="Assets/periring.png" width="96" alt="环电 PeriRing 图标">

[![CI](https://img.shields.io/github/actions/workflow/status/echoinzephyr/PeriRing/ci.yml?branch=main&logo=github&label=CI)](https://github.com/echoinzephyr/PeriRing/actions/workflows/ci.yml)
[![Native CI](https://img.shields.io/github/actions/workflow/status/echoinzephyr/PeriRing/native-ci.yml?branch=main&logo=cplusplus&label=Native%20CI)](https://github.com/echoinzephyr/PeriRing/actions/workflows/native-ci.yml)
[![Release](https://img.shields.io/github/v/release/echoinzephyr/PeriRing?label=release&color=248A71)](https://github.com/echoinzephyr/PeriRing/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/echoinzephyr/PeriRing/total?label=downloads&color=38A991)](https://github.com/echoinzephyr/PeriRing/releases)
![Platform](https://img.shields.io/badge/platform-Windows%2010%2F11%20x64-0078D6)
![Architecture](https://img.shields.io/badge/C%2B%2B20%20Daemon-WinUI%203%20On--Demand-248A71)
[![License](https://img.shields.io/github/license/echoinzephyr/PeriRing?label=license&color=007EC6)](LICENSE)

**用一圈，掌握外设电量。**

环电 PeriRing 是一款面向 Windows 10/11 的轻量级任务栏外设电量监控工具，支持 2.4G 无线接收器、星闪（NearLink）、蓝牙 / BLE 与手柄外设。v0.2 采用 **「原生 C++20 托盘常驻 + 按需拉起 WinUI 3 Fluent 面板」双进程架构**：静默驻留任务栏时仅运行极轻量的原生守护进程（0% CPU、低私有内存占用、不加载 .NET 与 GPU 驱动），点击托盘时即时唤起原汁原味的 WinUI 3 Acrylic 浮层，关闭面板后自动退出 UI 进程并彻底回收内存。

[下载最新版本](https://github.com/echoinzephyr/PeriRing/releases/latest) / [设备支持列表](SUPPORTED-DEVICES.md) / [自定义设备规则](native/data/README.md) / [更新记录](CHANGELOG.md) / [提交新设备适配](https://github.com/echoinzephyr/PeriRing/issues/new/choose)

---

## 核心特性

- **双进程内存隔离架构**
  - **常驻进程 `PeriRing.exe`（C++20 / Win32 / Direct2D 软渲）**：承担全部硬件扫描、热插拔事件监听、聚合圆环与固定任务栏图标、毫秒级悬停气泡、右键菜单与系统提醒。
  - **按需面板 `BatteryDisplay.exe`（.NET 10 / WinUI 3 / Fluent UI）**：左键点击托盘或打开设置时通过安全本地 Named Pipe（当前用户 SID 鉴权 + 随机 128-bit 令牌）按需拉起；失去焦点或按 `Esc` 淡出关闭后立即退出进程，100% 归还内存。
- **双形态任务栏显示**
  - **聚合圆环图标**（分段圆环 / 同心圆环 / 环形点阵）：多台外设共享一个高 DPI 矢量托盘图标，不占任务栏空间；同心圆环可选各圈分色。
  - **单设备独立固定到任务栏**：一键将任意常用外设以高 DPI 数字百分比徽章独立固定到任务栏，抬眼直读。
- **广泛的外设与协议覆盖**
  - 内置 **115+ 品牌 / 597 条设备与协议规则 / 5 大公模平台**（CompX / Nordic / Telink / Realtek / Sinowealth），支持罗技、雷蛇、海盗船、赛睿、HyperX、华硕 ROG/TUF、Keychron、迈从、ATK/VGN/VXE、Pulsar、WLmouse、LAMZU、Glorious、NZXT、索尼 DualSense/DS4、Xbox/XInput、飞智、AirPods/TWS 蓝牙耳机及 **星闪（NearLink）** 外设。
  - 支持在数据目录放置 `custom-devices.json` 零编译自行扩展新设备规则。
- **深度电量分析与多模关联**
  - 内置可交互的 **24 小时 / 7 天** 电量趋势曲线（低电量阈值参考线、充电段配色与悬停读数浮标）、上次充电时间、平均耗电率与保守续航参考。
  - 支持将同一物理外设的 USB / 2.4G / 蓝牙多模条目关联为同一主设备（带智能关联推荐），共享别名、排序与连续历史曲线。
  - 支持自定义设备名称、自定义图标类别与单设备独立低电量阈值。
- **贴心提醒与专注免打扰**
  - 支持低电量提醒（全局与单设备独立阈值）、**100% 充满电提醒**，以及**全屏游戏免打扰**（`SHQueryUserNotificationState` 自动抑制游戏内弹窗并缓和后台扫描）。
  - 事件驱动 USB / 蓝牙热插拔监听（`RegisterDeviceNotificationW`）与锁屏自动暂停轮询。

---

## 界面预览

<table>
  <tr><th>设备浮层（WinUI 3 Fluent）</th><th>设备详情、多模关联与 7 天曲线</th></tr>
  <tr>
    <td valign="top"><img src="docs/images/devices.png" width="340" alt="设备浮层：连接方式、电量、固定开关与手动刷新"></td>
    <td valign="top"><img src="docs/images/device-detail.png" width="340" alt="设备详情：别名、自定义图标、多模关联与最近 7 天电量趋势"></td>
  </tr>
</table>

<details>
  <summary>展开查看设备排序、设置、提醒与免打扰、更新与诊断</summary>
  <table>
    <tr><th>设备开关与排序</th><th>设置</th><th>提醒与免打扰</th></tr>
    <tr>
      <td valign="top"><img src="docs/images/device-order.png" width="270" alt="设备显示开关、拖动排序与上下移动"></td>
      <td valign="top"><img src="docs/images/settings.png" width="270" alt="托盘样式预览卡片与常规设置"></td>
      <td valign="top"><img src="docs/images/battery-alerts.png" width="270" alt="低电量提醒、充满电提醒、全屏免打扰与测试通知"></td>
    </tr>
    <tr><th>检查更新</th><th>诊断与日志</th><th></th></tr>
    <tr>
      <td valign="top"><img src="docs/images/updates.png" width="270" alt="自动更新开关、下载进度与校验安装"></td>
      <td valign="top"><img src="docs/images/diagnostics.png" width="270" alt="Debug 模式、导出脱敏诊断包与清理数据"></td>
      <td></td>
    </tr>
  </table>
</details>

---

## 双进程工作原理

```mermaid
flowchart LR
    subgraph Daemon["常驻托盘进程 PeriRing.exe (C++20 / Win32)"]
        Core["periring_core\nHID / 2.4G / 星闪 / 蓝牙 / 历史 / 更新"]
        Tray["托盘图标渲染 + 毫秒悬停卡 + 右键菜单"]
        IPC["安全本地 Named Pipe 服务端"]
        Core <--> Tray
        Core <--> IPC
    end

    subgraph Panel["按需浮层进程 BatteryDisplay.exe (WinUI 3)"]
        Client["IpcFlyoutController"]
        UI["WinUI 3 Acrylic 7 页浮层"]
        Client <--> UI
    end

    IPC <== "点击托盘按需拉起 / 关窗即退出" ==> Client
```

| 状态 | 运行中的进程 | 体验与资源表现 |
|---|---|---|
| 后台静默驻留 | 仅 `PeriRing.exe` | 0% CPU，不加载 .NET / WinUI 3 / GPU 驱动 |
| 鼠标悬停 / 右键托盘 | 仅 `PeriRing.exe` | C++ Direct2D 悬停卡与右键菜单毫秒级响应 |
| 左键点击展开面板 | `PeriRing.exe` + `BatteryDisplay.exe` | 完整 WinUI 3 Fluent Acrylic 交互面板与中文 IME |
| 点击外部 / 按 Esc 关闭 | 仅 `PeriRing.exe` | `BatteryDisplay.exe` 淡出后立即退出，内存完全回收 |

---

## 下载与运行

1. 从 [Releases](https://github.com/echoinzephyr/PeriRing/releases/latest) 下载 `PeriRing-v版本号-win-x64.zip`。
2. 完整解压到一个可写目录，运行其中的 **`PeriRing.exe`**（开机自启同样注册 `PeriRing.exe`）。
3. 若任务栏折叠了新图标，点击通知区域 **^** 将环电拖到常驻区即可。

> 请保留整个解压目录（含同级按需面板 `BatteryDisplay.exe` 及运行库），以便点击托盘时按需拉起 WinUI 3 面板；从 v0.1.x 自动更新或误点旧快捷方式启动 `BatteryDisplay.exe` 时会自动无缝切换到原生 `PeriRing.exe` 并迁移开机自启项。

### 运行环境要求

| 组件 | 要求 |
|---|---|
| 操作系统 | Windows 10 2004 或 Windows 11（x64） |
| WinUI 3 面板前置运行库 | [.NET 10 Desktop Runtime (x64)](https://dotnet.microsoft.com/download/dotnet/10.0) 与 [Windows App Runtime 2.6 (x64)](https://learn.microsoft.com/windows/apps/windows-app-sdk/downloads)（未安装时原生托盘图标、悬停卡与右键菜单仍可独立运行） |

### 数据目录与便携模式

- **默认安装模式**：配置、电量缓存、7 天历史与诊断日志保存在 `%LOCALAPPDATA%\PeriRing`。
- **便携模式**：在 `PeriRing.exe` 同级目录放置 `portable.txt` 文件，所有数据自动保存在程序旁边的 `data\` 目录中。

---

## 日常操作

| 操作 | 说明 |
|---|---|
| 悬停托盘图标 | 毫秒弹出 C++ 原生悬停卡片，展示设备图标、迷你电量条、充电标记、精确百分比与 TWS 左/右/仓电量 |
| 左键点击主托盘图标 | 按需拉起或收起 WinUI 3 设备浮层 |
| 左键点击独立固定图标 | 直接打开对应设备的详情页与 7 天电量曲线 |
| 右键点击托盘图标 | 快速刷新、设备排序、快速切换设备在托盘中的显示/隐藏、切换托盘样式、全屏免打扰、开机自启、切换中英文、设置、退出 |
| 浮层顶部图钉 | 保持浮层常开；未固定时失去焦点或按 `Esc` 自动收起并退出 UI 进程 |
| 拖动浮层边缘 | 自由调整窗口大小，尺寸自动同步保存 |

### 托盘图标样式与状态配色

- **分段圆环（默认）**：1–5 台设备均分为多段弧线；超过 5 台时显示优先级最高的 3 段弧 + 其余设备圆点。
- **同心圆环**：1–3 台设备由外向内一圈对应一台，超过 3 台汇总到圆心点；可选开启「同心圆环分色」。
- **环形点阵**：外圈 8 枚钟面圆点按在线设备最低电量顺时针点亮。
- **状态配色**：充电中为**绿色**，低于阈值且未充电为**红色**，扫描异常时在中心显示红色 `!`。

---

## 自定义设备扩展（零编译）

如果你的 2.4G / USB 外设尚未内置，可在数据目录（`%LOCALAPPDATA%\PeriRing\custom-devices.json` 或便携模式 `data\custom-devices.json`）中按 JSON 规则声明 VID / PID 与协议，保存后下一次扫描自动生效，无需重新编译。详细格式与示例见 [native/data/README.md](native/data/README.md)。

---

## 从源码构建与测试

### 1. 构建 C++20 守护进程并运行核心 + IPC 测试

支持 Visual Studio 2022（MSVC）或 MSYS2 MinGW-w64 + Ninja：

```powershell
# MSVC (Visual Studio 2022)
cmake -S native -B native/build-msvc -G "Visual Studio 17 2022" -A x64 -DPR_BUILD_TESTS=ON
cmake --build native/build-msvc --config Release --parallel
ctest --test-dir native/build-msvc -C Release --output-on-failure

# 或 MinGW-w64 + Ninja
cmake -S native -B native/build-sw -G Ninja -DCMAKE_BUILD_TYPE=Release -DPR_BUILD_TESTS=ON
cmake --build native/build-sw --parallel
ctest --test-dir native/build-sw --output-on-failure
```

### 2. 构建 WinUI 3 面板并组装双进程目录

```powershell
# 一键编译 WinUI 3 面板并自动组装同级 PeriRing.exe 到 dist/
.\build.ps1 -PublishDirectory .\dist
```

### 3. 打包发布压缩包（含全量包、增量补丁与 SHA256）

```powershell
.\tools\Package-Release.ps1
```

---

## 项目结构

```text
.
├── native/                     # C++20 常驻守护进程 PeriRing.exe
│   ├── include/periring_core.h # 稳定 C ABI 核心接口
│   ├── data/devices.json       # 115+ 品牌 / 597 条设备协议目录
│   ├── src/
│   │   ├── core/               # 扫描调度、提醒引擎、脱敏诊断、WinHTTP 自更新
│   │   ├── protocols/          # HID / 2.4G / 星闪 / 蓝牙 GATT / AirPods / 手柄适配
│   │   ├── storage/            # JSON 解析、配置、缓存与 7 天电量日志
│   │   ├── i18n/               # 简体中文 / English 词典
│   │   └── ui/                 # TrayHost、TrayRenderer、HoverCard、ContextMenu、Named Pipe IPC
│   ├── tests/                  # 936 项 C++ 核心、协议、存储与 IPC 自动化测试
│   └── installer/              # Inno Setup 安装脚本与 winget 清单
├── ui/                         # .NET 10 / WinUI 3 按需浮层面板 ui\BatteryDisplay.exe
│   ├── BatteryDisplay.csproj   # 极简 WinUI 3 工程（零后台扫描与托盘代码）
│   ├── IFlyoutController.cs    # 面板控制器接口抽象
│   ├── IpcFlyoutController.cs  # Named Pipe IPC 客户端（关窗即退出）
│   ├── FlyoutWindow*.cs        # Fluent Acrylic 7 页浮层、折线图、多模关联与设置
│   └── Program.cs              # --ipc-pipe 按需启动与旧入口自动移交
├── tools/                      # 双进程发布打包脚本
├── docs/                       # 界面预览截图与硬件实测验证记录
└── .github/workflows/          # GitHub Actions 统一 CI 与原生双架构 CI
```

---

## 隐私与安全

- 所有设备识别、电量历史与诊断日志仅保存在本机，不上传任何遥测数据。
- 脱敏诊断包对设备实例路径和名称执行哈希脱敏，不记录键盘按键或鼠标移动事件。
- Named Pipe IPC 启用 `PIPE_REJECT_REMOTE_CLIENTS`、当前用户 SID 访问控制与每次启动随机生成的 128-bit 令牌校验。
- 在线更新仅通过 HTTPS 请求 GitHub Releases，并强制校验 SHA-256 摘要与新版本启动健康检查。

---

## 开源协议与致谢

本项目源代码遵循 [GNU General Public License v3.0](LICENSE)。第三方协议参考与开源致谢见 [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md)，欢迎通过 [CONTRIBUTING.md](native/CONTRIBUTING.md) 或提交 Issue 协助适配更多无线外设。
