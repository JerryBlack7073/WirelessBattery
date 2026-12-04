# Wireless Battery 定制版

Wireless Battery 定制版是一款 Windows 任务栏工具：在任务栏显示无线设备的电量，以及 CPU、GPU 和物理内存的占用情况，并支持一键清理内存。

当前版本：**1.0.8-custom.6**

## 本分支相对上游的改动

- 在任务栏小组件和托盘图标上显示 CPU、GPU 和物理内存占用。
- 新增系统温度和 NVIDIA GPU 温度显示。
- 新增一键清理内存：左键单击即可执行，由 Windows 服务完成，右键菜单可选择八项清理操作。该功能借鉴了开源项目 [Mem Reduct](https://github.com/henrypp/memreduct)。
- 安装器提供「完整版」和「仅当前用户」两种安装方式，可以自选安装目录；升级时默认沿用检测到的旧目录。

## 下载

请到本仓库的 **Releases** 页面下载最新版，日常使用推荐安装包。

发布包为 x64 版本，需要能运行 x64 应用的 Windows 10 或 Windows 11。支持 x64 仿真的 Windows 11 ARM64 也满足安装器的架构要求。 [Inno Setup 架构说明](https://jrsoftware.org/inno-setup/documentation/topic_archidentifiers.htm)

| 文件 | 用途 |
| --- | --- |
| `WirelessBattery-Setup-X.Y.Z.exe` | Windows 安装包。安装完整版后可使用「清理内存」。 |
| `WirelessBattery-X.Y.Z-portable.zip` | 便携版。解压后运行 `WirelessBattery.exe`，可查看电量和硬件监控；「清理内存」为禁用状态。 |
| `WirelessBattery-X.Y.Z-source.zip` | 本定制版的项目代码、构建文件和安装脚本。 |
| `headsetcontrol-X.Y.Z.tar.gz` | 随包附带的 HeadsetControl 对应源码，文件名使用该工具自己的版本号。HeadsetControl 负责读取部分受支持耳机的电量。 |

## 安装与升级

1. 双击安装包。勾选「使用管理员权限安装完整功能（推荐）」，并在安装时完成管理员授权。之后 Windows 会在开机时自动启动清理服务，由该服务执行清理。
2. 选择程序安装目录。检测到旧版本时，安装器会默认沿用旧目录，直接覆盖升级。
3. 安装完成后，从开始菜单打开 **Wireless Battery**。是否随登录启动，可以在安装时设置，也可以在右键菜单中切换「开机启动」。

便携版和「仅当前用户」安装都不能清理内存：右键菜单中的「清理内存（请在安装时选择完整功能）」为灰色，左键单击小组件或托盘图标时会显示以下提示。

> 请使用安装包并勾选「安装完整功能」以启用内存清理。

完整版连接不到清理服务时，会显示以下提示。

> 无法连接内存清理服务。请重新运行安装包并勾选完整功能以修复安装。

**卸载完整版：** 卸载器会先停止清理服务，确认已停止后再删除。如果停止或删除失败，会显示 Windows 返回的错误并中止卸载。

**Windows 安全提示：** 安装包目前没有代码签名，SmartScreen 可能显示信誉警告，安全软件也可能误报。遇到提醒时，请先在本仓库的 Releases 页面核对下载来源和版本。如果安全软件报告威胁，可以把文件提交给安全软件厂商复核，也可以从公开源码自行构建。 [SmartScreen 说明](https://learn.microsoft.com/en-us/windows/security/operating-system-security/virus-and-threat-protection/microsoft-defender-smartscreen/) · [向微软提交文件复核](https://www.microsoft.com/en-us/wdsi/filesubmission)

## 支持的设备

可以读取 Logitech、Razer、SteelSeries、Corsair、HyperX 等多个品牌设备的电量，包括鼠标、耳机、键盘和手柄。具体型号请查看上游的设备表。 [上游支持的设备](docs/upstream-readme.md#supported-devices)

## 日常使用

- **查看电量和占用率：** 在任务栏小组件或托盘图标上查看电量。右键打开对应的子菜单，可以切换「显示 CPU 占用」「显示 GPU 占用」和「显示内存占用」。
- **查看温度：** 在 CPU 子菜单中开启「显示系统温度」，数值取自 Windows 上报的 ACPI 热区中最高的有效读数。它与其他软件读取的 CPU 核心温度可能相差几度到十几度，差值因设备和采样时间而异。在 GPU 子菜单中可以开启「显示 GPU 温度」，该读数依赖 NVIDIA 显卡驱动。 [微软 ACPI 热区说明](https://learn.microsoft.com/en-us/windows-hardware/design/device-experiences/design-guide)
- **清理内存：** 完整安装后，左键单击小组件或托盘图标即可执行，也可以在右键菜单中选择「清理内存」。每次清理完成后，需等待至少 5 秒才能再次执行。清理完成后，通知会显示清理前后的可用内存变化。

在右键菜单的「内存清理选项」中，可以选择要执行的清理操作。八项操作在菜单中的顺序如下：

1. 工作集
2. 系统文件缓存
3. 低优先级待机列表
4. 已修改文件缓存
5. 注册表缓存
6. 合并内存列表
7. 已修改页面列表（可能短暂卡顿）
8. 完整待机列表（可能短暂卡顿）

## 从源码构建

在 Windows 上安装 MinGW-w64，并把 `g++` 和 `windres` 加入 PATH。制作安装包还需要 Inno Setup 6 或 7。在项目根目录运行：

```powershell
.\build.bat
.\installer\build-installer.ps1
```

生成的安装包和便携版位于 `dist` 目录。可以用 `-Version` 参数指定打包版本。

## 来源与许可

本定制版基于 KrisGfx 的 **Wireless Device Battery Monitor**，原版的设备支持列表和说明随源码一并保留。 [上游项目](https://github.com/krisgfx9/Wireless-Device-Battery-Monitor) · [上游 README](docs/upstream-readme.md)

内存清理功能借鉴了 Henry++ 的开源项目 **Mem Reduct**，该项目采用 GPL-3.0 许可证。本项目与 Mem Reduct 及其作者没有隶属关系。 [Mem Reduct 项目主页](https://github.com/henrypp/memreduct)

如果你想支持上游开发，可以通过作者的原渠道： [为上游仓库点 Star](https://github.com/krisgfx9/Wireless-Device-Battery-Monitor) · [Ko-fi](https://ko-fi.com/krisgfx) · [PayPal](https://www.paypal.com/paypalme/krisgfx) · [GitHub Sponsors](https://github.com/sponsors/krisgfx9)

本项目采用 GNU GPL v3 或后续版本许可。HeadsetControl 的版权与源码信息见第三方声明。 [项目许可证](LICENSE) · [第三方声明](installer/THIRD_PARTY_NOTICES.txt)

## 作者

本定制版由 **Jerryblack** 开发维护：[GitHub](https://github.com/Jerryblack7073)
