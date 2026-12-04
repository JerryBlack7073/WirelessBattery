[简体中文](README.md) | English

# Wireless Battery Custom Build

Wireless Battery Custom Build is a Windows taskbar tool. It shows the battery level of your wireless devices along with CPU, GPU and physical memory usage, and can clean memory with one click.

Current version: **1.0.8-custom.6**

## What this fork adds to upstream

- CPU, GPU and physical memory usage on the taskbar widget and in the tray icons.
- System temperature and NVIDIA GPU temperature.
- One-click memory cleaning: left-click to run it. A Windows service does the work, and the right-click menu lets you choose among eight cleaning operations. This feature is inspired by the open-source project [Mem Reduct](https://github.com/henrypp/memreduct).
- The installer offers a full edition and a current-user-only edition. You can choose the install folder, and upgrades default to the folder of the existing installation.

## Download

Get the latest version from this repository's **Releases** page. For everyday use, choose the installer.

The release packages are x64 builds and need Windows 10 or Windows 11 that can run x64 apps. Windows 11 on ARM64 with x64 emulation also meets the installer's architecture requirement. [Inno Setup architecture identifiers](https://jrsoftware.org/inno-setup/documentation/topic_archidentifiers.htm)

| File | Purpose |
| --- | --- |
| `WirelessBattery-Setup-X.Y.Z.exe` | Windows installer. Install the full edition to use **Clean memory**. |
| `WirelessBattery-X.Y.Z-portable.zip` | Portable build. Extract it and run `WirelessBattery.exe` to see battery levels and hardware monitoring. **Clean memory** is disabled. |
| `WirelessBattery-X.Y.Z-source.zip` | Project code, build files and installer scripts of this custom build. |
| `headsetcontrol-X.Y.Z.tar.gz` | Corresponding source code of the bundled HeadsetControl tool, named after that tool's own version. HeadsetControl reads the battery level of some supported headsets. |

## Install and upgrade

1. Double-click the installer. Keep **Install all features with administrator permission (recommended)** checked and approve the administrator prompt during setup. Windows then starts the cleanup service at boot, and the service performs the cleaning.
2. Choose the install folder. When an earlier version is detected, the installer defaults to its folder and upgrades in place.
3. When setup finishes, open **Wireless Battery** from the Start menu. You can choose at setup whether it starts when you sign in, and you can toggle **Start with Windows** later from the right-click menu.

The portable build and the current-user-only install cannot clean memory. In those copies, the right-click item **Clean memory (choose the full edition during setup)** is grayed out, and left-clicking the widget or a tray icon shows this message:

> Use the installer and check "Install all features" to enable memory cleaning.

If the full edition cannot reach the cleanup service, it shows this message:

> Cannot connect to the memory cleanup service. Run the installer again and select the full edition to repair the installation.

**Uninstalling the full edition:** the uninstaller stops the cleanup service first and removes it only after confirming that it has stopped. If stopping or removing the service fails, it shows the Windows error and cancels the uninstall.

**Windows security warnings:** the installer is not code-signed, so SmartScreen may show a reputation warning and antivirus software may report a false positive. If you get a warning, check the download source and version on this repository's Releases page first. If your security software reports a threat, you can submit the file to the vendor for review, or build it yourself from the public source. [About SmartScreen](https://learn.microsoft.com/en-us/windows/security/operating-system-security/virus-and-threat-protection/microsoft-defender-smartscreen/) · [Submit a file to Microsoft for review](https://www.microsoft.com/en-us/wdsi/filesubmission)

## Supported devices

The app reads the battery level of devices from many brands, including Logitech, Razer, SteelSeries, Corsair and HyperX: mice, headsets, keyboards and controllers. See the upstream device table for specific models. [Upstream supported devices](docs/upstream-readme.md#supported-devices)

## Everyday use

- **Battery and usage:** check battery levels on the taskbar widget or in the tray icons. Open the matching submenu with a right-click to toggle **Show CPU usage**, **Show GPU usage** and **Show memory usage**.
- **Temperatures:** turn on **Show system temperature** in the CPU submenu. The value is the highest valid reading among the ACPI thermal zones that Windows reports. It can differ from the CPU core temperature that other tools read, by anywhere from a few degrees to more than ten, depending on the device and when the sample was taken. In the GPU submenu you can turn on **Show GPU temperature**, which relies on the NVIDIA graphics driver. [Microsoft ACPI thermal zone documentation](https://learn.microsoft.com/en-us/windows-hardware/design/device-experiences/design-guide)
- **Clean memory:** after a full install, left-click the widget or a tray icon to run it, or choose **Clean memory** from the right-click menu. After each run, wait at least 5 seconds before running it again. When it finishes, a notification shows how much available memory changed.

Open **Memory cleanup options** in the right-click menu to choose which operations to run. The eight operations appear in the menu in this order:

1. Working set
2. System file cache
3. Low-priority standby list
4. Modified file cache
5. Registry cache
6. Combine memory lists
7. Modified page list (may cause a brief stutter)
8. Full standby list (may cause a brief stutter)

## Build from source

Install MinGW-w64 on Windows and add `g++` and `windres` to your PATH. Building the installer also needs Inno Setup 6 or 7. From the project root, run:

```powershell
.\build.bat
.\installer\build-installer.ps1
```

The installer and the portable build end up in the `dist` folder. Use the `-Version` parameter to set the package version.

## Credits and license

This custom build is based on KrisGfx's **Wireless Device Battery Monitor**. The original device support list and documentation are kept with the source. [Upstream project](https://github.com/krisgfx9/Wireless-Device-Battery-Monitor) · [Upstream README](docs/upstream-readme.md)

The memory cleaning feature is inspired by **Mem Reduct**, an open-source project by Henry++ released under the GPL-3.0 license. This project is not affiliated with Mem Reduct or its author. [Mem Reduct on GitHub](https://github.com/henrypp/memreduct)

To support upstream development, use the author's original channels: [Star the upstream repository](https://github.com/krisgfx9/Wireless-Device-Battery-Monitor) · [Ko-fi](https://ko-fi.com/krisgfx) · [PayPal](https://www.paypal.com/paypalme/krisgfx) · [GitHub Sponsors](https://github.com/sponsors/krisgfx9)

This project is licensed under the GNU GPL v3 or later. Copyright and source information for HeadsetControl is in the third-party notices. [Project license](LICENSE) · [Third-party notices](installer/THIRD_PARTY_NOTICES.txt)

## Author

This customized edition is developed and maintained by **Jerryblack**: [GitHub](https://github.com/Jerryblack7073)
