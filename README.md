# Wireless Battery 定制版

[中文说明](README-CN.md) | [English](README-EN.md)

一款 Windows 任务栏工具：在任务栏显示无线设备的电量，以及 CPU、GPU 和物理内存的占用情况，并支持一键清理内存。

当前版本：**1.0.8-custom.6**

![任务栏小组件截图](docs/screenshot.png)

## 功能

- **无线设备电量**：读取 Logitech、Razer、SteelSeries、Corsair、HyperX 等多个品牌鼠标、耳机、键盘、手柄的电量。
- **硬件监控**：任务栏小组件和托盘图标显示 CPU、GPU、物理内存占用，以及系统温度和 NVIDIA GPU 温度。
- **一键清理内存**：左键单击即可清理（完整版安装，由 Windows 服务执行）；右键菜单可选择八项清理操作。
- **多语言界面**：内置 14 种语言。
- **两种安装方式**：完整版（带清理服务）或仅当前用户，可自选安装目录，升级自动沿用旧目录。

## 下载

请到本仓库的 **Releases** 页面下载最新版，日常使用推荐安装包（`WirelessBattery-Setup-X.Y.Z.exe`）。需要 Windows 10/11 x64（支持 x64 仿真的 Windows 11 ARM64 亦可）。

## 从源码构建

在 Windows 上安装 MinGW-w64，把 `g++` 和 `windres` 加入 PATH；制作安装包还需要 Inno Setup 6 或 7。在项目根目录运行：

```powershell
.\build.bat
.\installer\build-installer.ps1
```

生成的安装包和便携版位于 `dist` 目录。详细说明见 [中文说明](README-CN.md)。

## 来源与许可

本定制版基于 KrisGfx 的 [Wireless Device Battery Monitor](https://github.com/krisgfx9/Wireless-Device-Battery-Monitor)，内存清理功能借鉴了 Henry++ 的开源项目 [Mem Reduct](https://github.com/henrypp/memreduct)。

本项目采用 **GNU GPL v3 或后续版本**许可。第三方声明见 [installer/THIRD_PARTY_NOTICES.txt](installer/THIRD_PARTY_NOTICES.txt)。

## 作者

**Jerryblack** — [GitHub](https://github.com/Jerryblack7073)
