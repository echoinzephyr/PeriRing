# 环电 PeriRing 2.0 原生守护进程（`native/`）

本目录包含 PeriRing 2.0 的 **C++20 / Win32 / Direct2D 常驻托盘守护进程（`PeriRing.exe`）** 与 **核心协议库（`periring_core`）**，通过本地安全 Named Pipe IPC 按需拉起根目录的 WinUI 3 Fluent 面板（`BatteryDisplay.exe`），关闭面板后 UI 进程自动退出，确保后台静默 0% CPU 与极低私有内存占用。

[项目总览 README](../README.md) / [English README](README.md) / [自定义设备规则](data/README.md) / [参与贡献](CONTRIBUTING.md)

## 核心职责

- **零外部运行库依赖的后台常驻**：仅依赖 Windows 系统 DLL，承担全部 115+ 品牌 / 597 条规则 / 5 大公模平台 / 星闪（NearLink）/ 蓝牙 GATT / AirPods TWS / XInput 手柄电量采集。
- **双形态任务栏图标与毫秒悬停卡**：原生 Direct2D 渲染聚合圆环（分段 / 同心 / 点阵）与单设备独立数字徽章、多屏 DPI 感知悬停卡片与支持键盘导航的右键菜单。
- **安全本地 IPC 与按需 UI 调度**：启用 `PIPE_REJECT_REMOTE_CLIENTS`、当前用户 SID DACL 与 128-bit 随机令牌握手，支持点击托盘按需拉起 WinUI 3 面板与 300ms 关闭防抖。
- **事件驱动与原生更新**：`RegisterDeviceNotificationW` 热插拔监听、锁屏暂停、全屏游戏免打扰（`SHQueryUserNotificationState`），以及 WinHTTP + CNG SHA-256 自更新。

## 构建与测试

```powershell
# MinGW-w64 + Ninja
cmake -S native -B native/build-sw -G Ninja -DCMAKE_BUILD_TYPE=Release -DPR_BUILD_TESTS=ON
cmake --build native/build-sw --parallel
ctest --test-dir native/build-sw --output-on-failure

# Visual Studio 2022 (MSVC)
cmake -S native -B native/build-msvc -G "Visual Studio 17 2022" -A x64 -DPR_BUILD_TESTS=ON
cmake --build native/build-msvc --config Release --parallel
ctest --test-dir native/build-msvc -C Release --output-on-failure
```

## 开源协议

遵循 GNU General Public License v3.0（[LICENSE](../LICENSE)）。
