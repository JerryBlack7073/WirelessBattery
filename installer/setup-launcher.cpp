#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr int kInstallerResource = 101;
constexpr int kOptionsDialog = 102;
constexpr int kExplanation = 1001;
constexpr int kAdminCheckBox = 1002;
// The AppId in WirelessBattery.iss determines this key in each install scope.
constexpr wchar_t kUninstallKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\{7E0B5C2A-3F4D-4C8E-9B61-2D5A8F1C4E93}_is1";

enum class InstallMode : INT_PTR { Error = -1, Cancel, Full, MonitoringOnly };

struct Options {
    InstallMode mode = InstallMode::Full;
    bool hasInstallMode = false;
    bool hasDirectory = false;
    bool help = false;
    bool unattended = false;
};

Options ReadOptions() {
    int count = 0;
    wchar_t** args = CommandLineToArgvW(GetCommandLineW(), &count);
    Options options;
    for (int i = 1; i < count; ++i) {
        const wchar_t* arg = args[i];
        if (_wcsicmp(arg, L"/ALLUSERS") == 0) {
            options.mode = InstallMode::Full;
            options.hasInstallMode = true;
        } else if (_wcsicmp(arg, L"/CURRENTUSER") == 0) {
            options.mode = InstallMode::MonitoringOnly;
            options.hasInstallMode = true;
        } else if (_wcsnicmp(arg, L"/DIR=", 5) == 0) {
            options.hasDirectory = true;
        } else if (_wcsicmp(arg, L"/HELP") == 0 || wcscmp(arg, L"/?") == 0) {
            options.help = true;
            options.unattended = true;
        } else if (_wcsicmp(arg, L"/SILENT") == 0 || _wcsicmp(arg, L"/VERYSILENT") == 0) {
            options.unattended = true;
        }
    }
    LocalFree(args);
    return options;
}

bool IsRegularFile(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           !(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

std::wstring NormalizeInstallDirectory(std::wstring stored) {
    std::replace(stored.begin(), stored.end(), L'/', L'\\');
    if (stored.size() < 4 || stored[1] != L':' || stored[2] != L'\\' ||
        stored.find_first_of(L"\"<>|?*") != std::wstring::npos) return {};

    std::wstring path(32768, L'\0');
    const DWORD length = GetFullPathNameW(stored.c_str(), static_cast<DWORD>(path.size()), path.data(), nullptr);
    if (length < 4 || length >= path.size()) return {};
    path.resize(length);
    while (path.size() > 3 && path.back() == L'\\') path.pop_back();
    if (path.size() == 3) return {};

    const UINT drive = GetDriveTypeW(path.substr(0, 3).c_str());
    if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE) return {};
    // Only suggest existing local paths when carrying a setting across privilege modes.
    for (std::wstring parent = path; parent.size() > 3; parent.resize(parent.find_last_of(L'\\'))) {
        const DWORD attributes = GetFileAttributesW(parent.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return {};
    }
    return IsRegularFile(path + L"\\WirelessBattery.exe") ? path : std::wstring{};
}

std::wstring ReadInstalledDirectory(HKEY root, REGSAM view) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, kUninstallKey, 0, KEY_QUERY_VALUE | view, &key) != ERROR_SUCCESS) return {};
    std::wstring directory(32768, L'\0');
    DWORD bytes = static_cast<DWORD>(directory.size() * sizeof(wchar_t));
    const LSTATUS result = RegGetValueW(key, nullptr, L"Inno Setup: App Path", RRF_RT_REG_SZ,
                                       nullptr, directory.data(), &bytes);
    RegCloseKey(key);
    if (result != ERROR_SUCCESS) return {};
    directory.resize(wcslen(directory.c_str()));
    return NormalizeInstallDirectory(std::move(directory));
}

struct Installation {
    std::wstring directory;
    REGSAM view = 0;
};

Installation FindInstallation(HKEY root) {
    for (const REGSAM view : {KEY_WOW64_64KEY, KEY_WOW64_32KEY}) {
        auto directory = ReadInstalledDirectory(root, view);
        if (!directory.empty()) return {std::move(directory), view};
    }
    return {};
}

bool SameDirectory(const std::wstring& left, const std::wstring& right) {
    return !left.empty() && !right.empty() && _wcsicmp(left.c_str(), right.c_str()) == 0;
}

std::wstring FullInstallDirectory(const Installation& user, const Installation& machine) {
    // Older installers could append this folder when browsing to the per-user installation.
    if (!user.directory.empty() &&
        (machine.directory.empty() || SameDirectory(machine.directory, user.directory + L"\\Wireless Battery")))
        return user.directory;
    return machine.directory;
}

void RetirePreviousUserRegistration(const Installation& previous) {
    if (previous.directory.empty()) return;
    const auto installed = FindInstallation(HKEY_LOCAL_MACHINE);
    if (SameDirectory(installed.directory, previous.directory) &&
        IsRegularFile(installed.directory + L"\\WirelessBattery.full-install") &&
        SameDirectory(ReadInstalledDirectory(HKEY_CURRENT_USER, previous.view), previous.directory)) {
        RegDeleteKeyExW(HKEY_CURRENT_USER, kUninstallKey, previous.view, 0);
    }
}

INT_PTR CALLBACK InstallOptions(HWND dialog, UINT message, WPARAM control, LPARAM language) {
    if (message == WM_INITDIALOG) {
        const bool chinese = language != 0;
        if (chinese) SetWindowTextW(dialog, L"Wireless Battery 安装选项");
        SetDlgItemTextW(dialog, kExplanation, chinese
            ? L"管理员权限用于安装开机启动的内存清理服务。安装授权后，清理时无需再次确认。"
              L"取消勾选只安装电量显示和硬件监控。"
            : L"Administrator permission installs a memory cleanup service that starts with Windows. "
              L"Clear the check box to install battery and hardware monitoring only.");
        SetDlgItemTextW(dialog, kAdminCheckBox, chinese
            ? L"使用管理员权限安装完整功能（推荐）"
            : L"Install all features with administrator permission (recommended)");
        SetDlgItemTextW(dialog, IDOK, chinese ? L"继续安装" : L"Continue setup");
        SetDlgItemTextW(dialog, IDCANCEL, chinese ? L"取消" : L"Cancel");
        CheckDlgButton(dialog, kAdminCheckBox, BST_CHECKED);
        return TRUE;
    }
    if (message == WM_COMMAND && LOWORD(control) == IDOK) {
        const InstallMode selected = IsDlgButtonChecked(dialog, kAdminCheckBox) == BST_CHECKED
            ? InstallMode::Full : InstallMode::MonitoringOnly;
        EndDialog(dialog, static_cast<INT_PTR>(selected));
        return TRUE;
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(control) == IDCANCEL)) {
        EndDialog(dialog, static_cast<INT_PTR>(InstallMode::Cancel));
        return TRUE;
    }
    return FALSE;
}

struct InstallerFile {
    std::wstring directory;
    std::wstring path;
    HANDLE directoryHandle = INVALID_HANDLE_VALUE;
    HANDLE fileHandle = INVALID_HANDLE_VALUE;

    ~InstallerFile() {
        if (fileHandle != INVALID_HANDLE_VALUE) CloseHandle(fileHandle);
        if (!path.empty()) DeleteFileW(path.c_str());
        if (directoryHandle != INVALID_HANDLE_VALUE) CloseHandle(directoryHandle);
        if (!directory.empty()) RemoveDirectoryW(directory.c_str());
    }
};

bool PrepareInstaller(HINSTANCE instance, InstallerFile& file) {
    const HRSRC resource = FindResourceW(instance, MAKEINTRESOURCEW(kInstallerResource), RT_RCDATA);
    if (!resource) return false;
    const DWORD size = SizeofResource(instance, resource);
    const void* payload = LockResource(LoadResource(instance, resource));
    if (!size || !payload) return false;

    wchar_t temp[MAX_PATH]{};
    const DWORD length = GetTempPathW(ARRAYSIZE(temp), temp);
    GUID id{};
    wchar_t name[40]{};
    if (!length || length >= ARRAYSIZE(temp) || FAILED(CoCreateGuid(&id)) ||
        !StringFromGUID2(id, name, ARRAYSIZE(name))) return false;

    const std::wstring directory = std::wstring(temp) + L"WirelessBattery-" + name;
    if (!CreateDirectoryW(directory.c_str(), nullptr)) return false;
    file.directory = directory;
    file.directoryHandle = CreateFileW(directory.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    BY_HANDLE_FILE_INFORMATION directoryInfo{};
    if (file.directoryHandle == INVALID_HANDLE_VALUE ||
        !GetFileInformationByHandle(file.directoryHandle, &directoryInfo) ||
        (directoryInfo.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;

    const std::wstring path = directory + L"\\WirelessBatterySetup.exe";
    const HANDLE output = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
    if (output == INVALID_HANDLE_VALUE) return false;
    file.path = path;
    DWORD written = 0;
    const bool saved = WriteFile(output, payload, size, &written, nullptr) && written == size;
    CloseHandle(output);
    if (!saved) return false;

    // Confirm the embedded bytes and keep the file locked against writes and replacement until Setup exits.
    file.fileHandle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    BY_HANDLE_FILE_INFORMATION payloadInfo{};
    if (file.fileHandle == INVALID_HANDLE_VALUE ||
        !GetFileInformationByHandle(file.fileHandle, &payloadInfo) ||
        (payloadInfo.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        payloadInfo.nFileSizeHigh != 0 || payloadInfo.nFileSizeLow != size) return false;
    std::vector<char> bytes(size);
    DWORD read = 0;
    return ReadFile(file.fileHandle, bytes.data(), size, &read, nullptr) && read == size &&
           std::memcmp(bytes.data(), payload, size) == 0;
}

bool RunInstaller(const InstallerFile& installer, const std::wstring& args, DWORD& exitCode) {
    std::wstring command = L"\"" + installer.path + L"\" " + args;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(installer.path.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                        nullptr, nullptr, &startup, &process)) return false;
    CloseHandle(process.hThread);
    const bool completed = WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0 &&
                           GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hProcess);
    return completed;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR commandLine, int) {
    const bool chinese = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE;
    const Options options = ReadOptions();
    InstallMode mode = options.mode;
    if (!options.hasInstallMode && !options.unattended) {
        mode = static_cast<InstallMode>(DialogBoxParamW(instance, MAKEINTRESOURCEW(kOptionsDialog),
                                                       nullptr, InstallOptions, chinese));
        if (mode == InstallMode::Cancel) return 2;
        if (mode == InstallMode::Error) {
            MessageBoxW(nullptr, chinese ? L"无法显示安装选项。" : L"Could not show setup options.",
                        L"Wireless Battery", MB_OK | MB_ICONERROR);
            return 1;
        }
    }

    std::wstring args = commandLine ? commandLine : L"";
    if (!options.hasInstallMode) args += mode == InstallMode::Full ? L" /ALLUSERS" : L" /CURRENTUSER";
    // Read the initiating user's record before Inno can request a different admin account.
    Installation previousUser;
    if (mode == InstallMode::Full && !options.help) {
        previousUser = FindInstallation(HKEY_CURRENT_USER);
        if (!options.hasDirectory) {
            const auto directory = FullInstallDirectory(previousUser, FindInstallation(HKEY_LOCAL_MACHINE));
            if (!directory.empty()) args += L" \"/DIR=" + directory + L"\"";
        }
    }
    InstallerFile installer;
    DWORD code = 1;
    if (PrepareInstaller(instance, installer) && RunInstaller(installer, args, code)) {
        if (code == 0 && mode == InstallMode::Full && !options.help)
            RetirePreviousUserRegistration(previousUser);
        return static_cast<int>(code);
    }
    if (!options.unattended)
        MessageBoxW(nullptr,
                    chinese ? L"无法启动安装程序。请重新下载安装包。"
                            : L"Could not launch Setup. Download the installer again.",
                    L"Wireless Battery", MB_OK | MB_ICONERROR);
    return 1;
}
